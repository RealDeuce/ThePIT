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

static bool activate(void)
{
#define ACK "\x06\x06"
#define PREAMBLE "\x18\x01\x00\x05\x0a\x1e\x04" \
    "\x18\x02\x00\x01\x00\xf0\xe3\x04" \
    "\x18\x02\x00\x50\x00\xf0\xb2\x04" ACK ACK
#define Y "\x18\x01\x00Y\x56\x1e\x04"
    static const char valid[] = PREAMBLE "\x18\x02\x00\x9f\x01\x01\x63\x04" ACK "x";
    static const char invalid[] = PREAMBLE "\x18\x02\x00\xa1\x01\x01\x5d\x04" ACK
        "\x05\x18\x01\x00\x0d\x02\x1e\x04" "x";
    static const char ansi[] = "\x18\x01\x00\x04\x0b\x1e\x04" "x";
    static const char success[] = ACK ACK ACK Y Y ACK Y;
    static const char rejection[] = ACK ACK ACK Y Y ACK "\x18\x01\x00N\x41\x1e\x04" ACK;
    struct stream stream = {INPUT_BYTES(valid)};
    struct pit417_pterm link = connection(&stream);
    if (pit417_pterm_activate(&link) != PIT417_PTERM_ACTIVE || stream.remaining != 1
        || !output_is(&stream, success, sizeof success - 1))
        return false;

    reset_stream(&stream, invalid, sizeof invalid - 1);
    if (pit417_pterm_activate(&link) != PIT417_PTERM_REJECTED
        || !output_is(&stream, rejection, sizeof rejection - 3)
        || pit417_pterm_key(&link, false) != '\r' || stream.remaining != 1
        || !output_is(&stream, rejection, sizeof rejection - 1))
        return false;

    reset_stream(&stream, ansi, sizeof ansi - 1);
    return pit417_pterm_activate(&link) == PIT417_PTERM_ANSI && stream.remaining == 1
        && output_is(&stream, ACK, 2);
}

int main(void)
{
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
