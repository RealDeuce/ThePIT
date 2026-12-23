#include "pterm.h"

#include <stdio.h>
#include <string.h>

static const char request[] = "\x18\x01\x00\x05\x0a\x1e\x04";
static const char reply_y[] = "\x18\x01\x00Y\x56\x1e\x04";

struct stream {
    const char *input;
    size_t remaining;
    char output[3 * (PIT417_PTERM_MAX_PAYLOAD + 6)];
    size_t size;
    uint32_t clock;
    size_t reply_after;
    unsigned local_polls, key_count;
    int local_key;
    bool raw_poll, resume_framed;
};

#define INPUT_BYTES(data) .input = (data), .remaining = sizeof(data) - 1

static void reset_stream(struct stream *stream, const char *input, size_t length)
{
    memset(stream, 0, sizeof *stream);
    stream->input = input;
    stream->remaining = length;
}

static uint32_t clock_ms(void *context)
{
    struct stream *stream = context;
    return stream->clock;
}

static int read_byte(void *context, uint32_t wait_ms)
{
    struct stream *stream = context;
    if (stream->size < stream->reply_after || !stream->remaining) {
        stream->clock += wait_ms;
        return -1;
    }
    --stream->remaining;
    return (unsigned char)*stream->input++;
}

static bool write_bytes(void *context, const char *data, size_t size)
{
    struct stream *stream = context;
    if (size > sizeof stream->output - stream->size)
        return false;
    memcpy(stream->output + stream->size, data, size);
    stream->size += size;
    return true;
}

static struct pit417_pterm connection(struct stream *stream)
{
    struct pit417_pterm link = {0};
    link.context = stream;
    link.milliseconds = clock_ms;
    link.read_byte = read_byte;
    link.write_bytes = write_bytes;
    return link;
}

static bool output_is(const struct stream *stream, const char *expected, size_t size)
{
    return stream->size == size && memcmp(stream->output, expected, size) == 0;
}

static bool send_retry(void)
{
    static const char replies[] = "\x00\x06\x15\x15\x15\x06\x06\x18";
    struct stream stream = {INPUT_BYTES(replies)};
    struct pit417_pterm link = connection(&stream);
    if (!pit417_pterm_send(&link, "Y", 1) || stream.remaining != 1
        || stream.size != 2 * (sizeof reply_y - 1))
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        if (memcmp(stream.output + i * (sizeof reply_y - 1), reply_y,
            sizeof reply_y - 1) != 0)
            return false;
    }

    reset_stream(&stream, NULL, 0);
    stream.clock = UINT32_MAX - 5000;
    return !pit417_pterm_send(&link, "Y", 1) && stream.clock == 24999
        && stream.size == 3 * (sizeof reply_y - 1);
}

static bool send_window(void)
{
    struct stream stream = {0};
    struct pit417_pterm link = connection(&stream);
    struct pit417_pterm_window window = {0};
    link.window = &window;
    char replies[2 * (PIT417_PTERM_WINDOW_RECORDS + 1) + 1];
    memset(replies, 6, sizeof replies);
    replies[sizeof replies - 1] = 'x';
    reset_stream(&stream, replies, sizeof replies);
    for (unsigned i = 0; i < PIT417_PTERM_WINDOW_RECORDS; ++i) {
        if (!pit417_pterm_send_byte(&link, i) || stream.remaining != sizeof replies)
            return false;
    }
    /* Advance one slot, then drain the rest before reading raw input. */
    if (!pit417_pterm_send_byte(&link, 42) || stream.remaining != sizeof replies - 2
        || pit417_pterm_key(&link, true) != 'x' || stream.remaining || window.count || window.bytes)
        return false;

    char payload[PIT417_PTERM_MAX_PAYLOAD] = {0};
    reset_stream(&stream, replies, 6);
    return pit417_pterm_send(&link, payload, sizeof payload)
        && pit417_pterm_send(&link, payload, PIT417_PTERM_WINDOW_BYTES - sizeof payload - 12)
        && stream.remaining == 6 && stream.size == PIT417_PTERM_WINDOW_BYTES
        && pit417_pterm_send_byte(&link, 1) && stream.remaining == 4
        && pit417_pterm_drain(&link) && !stream.remaining;
}

static bool window_replies(void)
{
    struct stream stream = {INPUT_BYTES("\x06\x06\x15\x15\x06\x06")};
    struct pit417_pterm link = connection(&stream);
    struct pit417_pterm_window window = {0};
    link.window = &window;
    if (!pit417_pterm_send_byte(&link, 5) || !pit417_pterm_send_byte(&link, 'Y')
        || !pit417_pterm_drain(&link) || stream.remaining || stream.size != 21
        || memcmp(stream.output, request, 7) || memcmp(stream.output + 7, reply_y, 7)
        || memcmp(stream.output + 14, reply_y, 7))
        return false;

    reset_stream(&stream, "\x15\x15\x06\x06", 4);
    if (!pit417_pterm_send_byte(&link, 5) || !pit417_pterm_send_byte(&link, 'Y')
        || pit417_pterm_drain(&link) || pit417_pterm_send_byte(&link, 5)
        || stream.remaining != 2 || stream.size != 14)
        return false;

    memset(&window, 0, sizeof window);
    reset_stream(&stream, NULL, 0);
    return pit417_pterm_send_byte(&link, 'Y') && !pit417_pterm_drain(&link)
        && stream.clock == PIT417_PTERM_WAIT_MS && output_is(&stream, reply_y, sizeof reply_y - 1);
}

static bool simultaneous_timed_key(void)
{
    static const char key[] = "\x05\x18\x01\x00" "a\x6e\x1e\x04";
    static const char pass[] = "\x05\x18\x01\x00\x20\x2f\x1e\x04";
    static const char native_reply[] = "\x05\x18\x01\x00" "a\x6e\x1e\x04\x06\x06";
    static const char legacy_reply[] = "\x05\x18\x01\x00\x20\x2f\x1e\x04\x06\x06";
    struct stream stream = {INPUT_BYTES(key), .reply_after = sizeof pass - 1};
    struct pit417_pterm link = connection(&stream);
    if (pit417_pterm_timeout_key(&link, ' ') != 'a' || stream.remaining
        || !output_is(&stream, legacy_reply, sizeof legacy_reply - 1))
        return false;
    reset_stream(&stream, native_reply, sizeof native_reply - 1);
    stream.reply_after = sizeof pass - 1;
    return pit417_pterm_timeout_key(&link, ' ') == 0 && !stream.remaining
        && output_is(&stream, pass, sizeof pass - 1);
}

static int poll_local_key(void *context, bool *raw)
{
    struct stream *stream = context;
    ++stream->local_polls;
    stream->raw_poll = *raw;
    if (stream->resume_framed) {
        static const char input[] = "99\r\x05\x18\x01\x00" "4\x3b\x1e\x04"
            "\x05\x18\x01\x00\x0d\x02\x1e\x04";
        *raw = false;
        stream->resume_framed = false;
        stream->input = input;
        stream->remaining = sizeof input - 1;
    }
    return stream->local_key;
}

static void record_key(void *context)
{
    struct stream *stream = context;
    ++stream->key_count;
}

static bool key_wait_priorities(void)
{
    static const char incoming[] = "\x05\x18\x01\x00" "a\x6e\x1e\x04" "1";
    struct stream stream = {INPUT_BYTES(incoming), .local_key = -1};
    struct pit417_pterm link = connection(&stream);
    link.poll_local_key = poll_local_key;
    link.key_activity = record_key;
    if (pit417_pterm_key(&link, false) != 'a' || pit417_pterm_key(&link, true) != '1'
        || stream.local_polls || stream.key_count != 2 || !output_is(&stream, "\x06\x06", 2))
        return false;
    stream.local_key = '2';
    if (pit417_pterm_key(&link, true) != '2' || stream.local_polls != 1
        || !stream.raw_poll || stream.key_count != 3)
        return false;
    stream.local_key = -1;
    return pit417_pterm_poll_key(&link, 0) == -1 && stream.local_polls == 2
        && !stream.raw_poll && stream.key_count == 3;
}

static bool resume_editor_after_chat(void)
{
    struct stream stream = {INPUT_BYTES("1"), .resume_framed = true};
    struct pit417_pterm link = connection(&stream);
    link.poll_local_key = poll_local_key;
    char amount[9] = "";
    return pit417_pterm_edit_line(&link, amount, sizeof amount, true)
        && strcmp(amount, "14") == 0 && !stream.remaining
        && output_is(&stream, "\x06\x06\x06\x06", 4);
}

static bool raw_and_framed_keys(void)
{
    /* Outside an editor, serial noise and a music object are consumed
     * before the announced key. Inside an editor, ESC is an ordinary byte
     * and ENQ still introduces a frame. */
    static const char input[] = "x\x1b[MABC\x0e\x05\x18\x01\x00" "a\x6e\x1e\x04"
        "\x1b\x18\x05\x18\x01\x00\x0d\x02\x1e\x04" "Z";
    struct stream stream = {INPUT_BYTES(input)};
    struct pit417_pterm link = connection(&stream);
    return pit417_pterm_key(&link, false) == 'a'
        && pit417_pterm_key(&link, true) == 0x1b
        && pit417_pterm_key(&link, true) == 0x18
        && pit417_pterm_key(&link, true) == '\r'
        && stream.remaining == 1 && output_is(&stream, "\x06\x06\x06\x06", 4);
}

static bool receive_retry(void)
{
    static const char bad_crc[] = "\x18\x01\x00\x05\xff\x1e\x04"
        "\x18\x01\x00\x05\x0a\x1e\x04" "x";
    static const char wrong_size[] = "\x18\x02\x00\x04"
        "\x18\x01\x00\x05\xff\x1e\x04"
        "\x18\x01\x00\x05\x0a\x1e\x04";
    struct stream stream = {INPUT_BYTES(bad_crc)};
    struct pit417_pterm link = connection(&stream);
    char data = 0;
    size_t size = 0;
    if (!pit417_pterm_receive(&link, &data, 1, 1, &size) || data != 5
        || size != 1 || stream.remaining != 1
        || !output_is(&stream, "\x15\x15\x06\x06", 4))
        return false;

    reset_stream(&stream, wrong_size, sizeof wrong_size - 1);
    data = 0;
    if (pit417_pterm_receive(&link, &data, 1, 1, NULL) || data != 0
        || stream.remaining != sizeof request - 1
        || !output_is(&stream, "\x15\x15\x15\x15", 4))
        return false;

    reset_stream(&stream, NULL, 0);
    return !pit417_pterm_receive(&link, &data, 1, 1, NULL)
        && stream.clock == 40000 && output_is(&stream, "\x15\x15\x15\x15", 4);
}

static bool receive_binary(void)
{
    char payload[PIT417_PTERM_MAX_PAYLOAD], decoded[sizeof payload];
    for (size_t i = 0; i < sizeof payload; ++i)
        payload[i] = (char)(unsigned char)i;
    struct stream sent = {INPUT_BYTES("\x06\x06")};
    struct pit417_pterm link = connection(&sent);
    if (!pit417_pterm_send(&link, payload, sizeof payload))
        return false;

    struct stream received;
    reset_stream(&received, sent.output, sent.size);
    link = connection(&received);
    size_t size = 0;
    if (!pit417_pterm_receive(&link, decoded, sizeof decoded, 0, &size)
        || size != sizeof payload || memcmp(payload, decoded, size) != 0
        || !output_is(&received, "\x06\x06", 2))
        return false;

    static const char invalid[] = "\x18\xff\xff\x04\x18\x01\x00\x05\x0a\x1e\x04";
    reset_stream(&received, invalid, sizeof invalid - 1);
    return pit417_pterm_receive(&link, decoded, sizeof decoded, 0, &size)
        && size == 1 && decoded[0] == 5 && output_is(&received, "\x15\x15\x06\x06", 4);
}

static bool negotiated_fields(struct pit417_pterm *link)
{
    /* Compare all extended input bytes with the protocol's letter list. */
    static const char latin[] = "\x80\x81\x82\x83\x84\x85\x86\x87\x88\x89\x8a\x8b\x8c\x8d\x8e\x8f"
        "\x90\x91\x92\x93\x94\x95\x96\x97\x98\x99\x9a\xa0\xa1\xa2\xa3\xa4\xa5\xe1";
    for (int key = 0; key <= 0xff; ++key) {
        bool allowed = (key >= ' ' && key <= '~')
            || (link->version == 421 && key >= 0x80 && strchr(latin, key));
        if (pit417_pterm_text_key(link, key) != allowed)
            return false;
    }

    /* Raw Greek alpha and box drawing must not displace an announced
     * e-acute or the raw sharp S immediately after it. */
    static const char keys[] = "A\x80\x7f\xe0\xc4\x05\x18\x01\x00\x82\x8d\xe1\x04\xe1\xff\r"
        "1\x82" "2\r";
    struct stream *stream = link->context;
    reset_stream(stream, keys, sizeof keys - 1);
    char text[10] = "", amount[4] = "";
    const char *expected = link->version == 421 ? "A\x80\x82\xe1" : "A";
    return pit417_pterm_edit_line(link, text, sizeof text, false)
        && !strcmp(text, expected) && pit417_pterm_edit_line(link, amount, sizeof amount, true)
        && !strcmp(amount, "12") && !stream->remaining && output_is(stream, "\x06\x06", 2);
}

#define ACK "\x06\x06"
#define NAK "\x15\x15"
#define PREAMBLE "\x18\x01\x00\x05\x0a\x1e\x04" \
    "\x18\x02\x00\x01\x00\xf0\xe3\x04" \
    "\x18\x02\x00\x50\x00\xf0\xb2\x04" ACK ACK
#define Y "\x18\x01\x00Y\x56\x1e\x04"
#define X "\x18\x01\x00X\x57\x1e\x04"
#define N "\x18\x01\x00N\x41\x1e\x04"
#define OFFER ACK ACK ACK Y X
#define V415 "\x18\x02\x00\x9f\x01\x01\x63\x04"
#define V417 "\x18\x02\x00\xa1\x01\x01\x5d\x04"
#define V421 "\x18\x02\x00\xa5\x01\x01\x59\x04"
#define V422 "\x18\x02\x00\xa6\x01\x01\x5a\x04"

static bool activate(void)
{
#define CASE(input, output, result, version) \
    {input "x", sizeof(input "x") - 1, output, sizeof(output) - 1, result, version}
    static const struct {
        const char *input;
        size_t length;
        const char *output;
        size_t size;
        enum pit417_pterm_activation result;
        unsigned version;
    } cases[] = {
        CASE(PREAMBLE V415 ACK, OFFER ACK Y, PIT417_PTERM_ACTIVE, 415),
        CASE(PREAMBLE V421 ACK, OFFER ACK Y, PIT417_PTERM_ACTIVE, 421),
        CASE(PREAMBLE V422 ACK V421 ACK, OFFER ACK N ACK Y, PIT417_PTERM_ACTIVE, 421),
        CASE(PREAMBLE V422 ACK V417 ACK V415 ACK, OFFER ACK N ACK N ACK Y, PIT417_PTERM_ACTIVE, 415),
        /* A transport NAK repeats the negative status for the same offer. */
        CASE(PREAMBLE V417 NAK ACK V415 ACK, OFFER ACK N N ACK Y, PIT417_PTERM_ACTIVE, 415),
        /* Do not select a version until the final Y is acknowledged. */
        CASE(PREAMBLE V421 NAK NAK NAK, OFFER ACK Y Y Y, PIT417_PTERM_FAILED, 0),
        CASE(PREAMBLE V417 ACK V417, OFFER ACK N ACK, PIT417_PTERM_FAILED, 0),
        CASE(PREAMBLE V417 ACK V421, OFFER ACK N ACK, PIT417_PTERM_FAILED, 0),
        CASE("\x18\x01\x00\x04\x0b\x1e\x04", ACK, PIT417_PTERM_ANSI, 0),
    };
    struct stream stream;
    struct pit417_pterm link = connection(&stream);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        reset_stream(&stream, cases[i].input, cases[i].length);
        if (pit417_pterm_activate(&link) != cases[i].result || link.version != cases[i].version
            || (link.packet != NULL) != (link.version == 421)
            || stream.remaining != 1 || !output_is(&stream, cases[i].output, cases[i].size)
            || (link.version && !negotiated_fields(&link))) {
            fprintf(stderr, "PTERM activation case %u failed\n", (unsigned)i);
            return false;
        }
        pit417_pterm_close(&link);
    }

    /* A version below the baseline ends negotiation with a dismissal key. */
    static const char invalid[] = PREAMBLE "\x18\x02\x00\x9e\x01\x01\x62\x04" ACK
        "\x05\x18\x01\x00\x0d\x02\x1e\x04" "x";
    static const char rejection[] = OFFER ACK N ACK;
    reset_stream(&stream, invalid, sizeof invalid - 1);
    return pit417_pterm_activate(&link) == PIT417_PTERM_REJECTED && !link.version
        && output_is(&stream, rejection, sizeof rejection - 3)
        && pit417_pterm_key(&link, false) == '\r' && stream.remaining == 1
        && output_is(&stream, rejection, sizeof rejection - 1);
}

/* 130 maximum-length records exceed 64 KiB even before escaping.
 * Check the complete write without keeping another copy on the stack. */
static bool large_packet(void *context, const char *data, size_t size)
{
    struct stream *stream = context;
    if (size != 2 + 130 * 1026 + 6 || memcmp(data, "\x18\x00", 2))
        return false;
    data += 2;
    for (unsigned record = 0; record < 130; ++record) {
        if (memcmp(data, "\x00\x02", 2))
            return false;
        data += 2;
        for (unsigned i = 0; i < 512; ++i, data += 2) {
            if (memcmp(data, "\x10\x38", 2))
                return false;
        }
    }
    ++stream->size;
    return !memcmp(data, "\x51\x10\x30\x92\x38\x04", 6);
}

static uint32_t queued_ms(size_t bytes)
{
    return (uint32_t)bytes * 5;
}

static bool packets(void)
{
#define ACK1 "\x16\x16"
#define NAK1 "\x19\x19"
#define QUOTED "\x18\x00\x03\x00\x10\x24\x10\x30\x10\x38\xa8\xf9\xc5\xa8\x04"
#define ALIAS "\x18\x01\x01\x80\x05\x01\x00\x06\x01\x00\x0f\x02\x00\x00\x00\xc1\xb4\x31\x27\x04"
#define FALLBACK "\x18\x01\x01\x80\x05\x01\x00\x20\x30\x0d\xd3\x4c\x04"
    struct stream stream = {INPUT_BYTES(PREAMBLE V421 ACK)};
    struct pit417_pterm link = connection(&stream);
    if (pit417_pterm_activate(&link) != PIT417_PTERM_ACTIVE)
        return false;
    bool ok = false;
    /* The first two examples in the specification. Skip stale replies,
     * replay identical bytes, then read the key following the ACK. */
    static const char replies[] = ACK1 NAK1 NAK ACK ACK NAK ACK1 "x";
    reset_stream(&stream, replies, sizeof replies - 1);
    if (!pit417_pterm_send(&link, "\x04\x10\x18", 3) || stream.size
        || !pit417_pterm_drain(&link) || !pit417_pterm_drain(&link)
        || !output_is(&stream, QUOTED QUOTED, sizeof(QUOTED QUOTED) - 1)
        || !pit417_pterm_event(&link, 0x0f) || !pit417_pterm_send_word(&link, 0)
        || stream.size != sizeof(QUOTED QUOTED) - 1 || pit417_pterm_key(&link, true) != 'x'
        || !output_is(&stream, QUOTED QUOTED ALIAS, sizeof(QUOTED QUOTED ALIAS) - 1))
        goto done;

    reset_stream(&stream, ACK, 2);
    link.write_bytes = large_packet;
    char data[512];
    memset(data, 0x18, sizeof data);
    for (unsigned i = 0; i < 130; ++i) {
        if (!pit417_pterm_send(&link, data, sizeof data) || stream.size)
            goto done;
    }
    if (!pit417_pterm_drain(&link) || stream.size != 1 || stream.remaining)
        goto done;
    link.write_bytes = write_bytes;

    /* Withhold the ACK until the timer causes a retransmission. */
    static const char crossed[] = "\x05\x18\x01\x00" "a\x6e\x1e\x04" ACK1;
    reset_stream(&stream, crossed, sizeof crossed - 1);
    stream.reply_after = sizeof(FALLBACK);
    link.queued_ms = queued_ms;
    if (pit417_pterm_timeout_key(&link, ' ') != 0 || stream.remaining
        || stream.clock != PIT417_PTERM_WAIT_MS + queued_ms(sizeof(FALLBACK) - 1)
        || !output_is(&stream, FALLBACK FALLBACK, sizeof(FALLBACK FALLBACK) - 1))
        goto done;
    /* An empty logical record is distinct from an empty packet. */
    reset_stream(&stream, ACK, 2);
    if (!pit417_pterm_send(&link, NULL, 0) || !pit417_pterm_flush(&link)
        || !output_is(&stream, "\x18\x00\x00\x00\x12\xd9\x41\xff\x04", 9))
        goto done;
    reset_stream(&stream, NAK1 NAK1 NAK1 ACK1, 8);
    ok = pit417_pterm_announce_byte(&link, ' ') && !pit417_pterm_drain(&link)
        && !pit417_pterm_send_byte(&link, 42) && !pit417_pterm_drain(&link)
        && stream.remaining == 2
        && output_is(&stream, FALLBACK FALLBACK FALLBACK, sizeof(FALLBACK FALLBACK FALLBACK) - 1);
done:
    pit417_pterm_close(&link);
    return ok;
}

int main(void)
{
    if (!packets()) {
        fputs("PTERM packet exchange failed\n", stderr);
        return 1;
    }
    if (!send_window() || !window_replies()) {
        fputs("PTERM send window failed\n", stderr);
        return 1;
    }
    if (!send_retry()) {
        fputs("PTERM send retry failed\n", stderr);
        return 1;
    }
    if (!simultaneous_timed_key()) {
        fputs("PTERM simultaneous key exchange failed\n", stderr);
        return 1;
    }
    if (!key_wait_priorities()) {
        fputs("PTERM remote and local input priority failed\n", stderr);
        return 1;
    }
    if (!resume_editor_after_chat()) {
        fputs("PTERM editor did not resume with framed input\n", stderr);
        return 1;
    }
    if (!raw_and_framed_keys()) {
        fputs("PTERM raw and framed key boundaries failed\n", stderr);
        return 1;
    }
    if (!receive_retry()) {
        fputs("PTERM receive retry failed\n", stderr);
        return 1;
    }
    if (!receive_binary()) {
        fputs("PTERM binary receive failed\n", stderr);
        return 1;
    }
    if (!activate()) {
        fputs("PTERM preamble or version exchange failed\n", stderr);
        return 1;
    }
    return 0;
}
