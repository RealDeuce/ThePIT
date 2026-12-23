#include "pterm.h"

#include <stdlib.h>
#include <string.h>

#include "packedio.h"
#include "term.h"

enum {
    PTERM_START = 0x18,
    PTERM_END = 0x04,
    PTERM_ACK = 0x06,
    PTERM_NAK = 0x15,
    PTERM_RETRY_LIMIT = 3,
    PTERM_BASE_VERSION = 415,
    PTERM_PACKET_VERSION = 421,
    PTERM_ESCAPE = 0x10,
    PTERM_RAW = 0x8000
};

struct pit417_pterm_packet {
    char *bytes;
    size_t used, capacity;
    uint32_t crc;
    uint8_t sequence;
    bool failed;
};

static const int packet_ack[] = {PTERM_ACK, 0x16};
static const int packet_nak[] = {PTERM_NAK, 0x19};

static uint32_t now(const struct pit417_pterm *link)
{
    return link->milliseconds(link->context);
}

static int read_before(const struct pit417_pterm *link, uint32_t start)
{
    uint32_t elapsed = now(link) - start;
    if (elapsed >= PIT417_PTERM_WAIT_MS)
        return -1;
    return link->read_byte(link->context, PIT417_PTERM_WAIT_MS - elapsed);
}

/* Keep the escaped wire image so retries need no game state or re-encoding. */
static void packet_octet(struct pit417_pterm_packet *packet, uint8_t byte)
{
    if (byte == PTERM_START || byte == PTERM_END || byte == PTERM_ESCAPE) {
        packet->bytes[packet->used++] = PTERM_ESCAPE;
        byte ^= 0x20;
    }
    packet->bytes[packet->used++] = (char)byte;
}

static void packet_data(struct pit417_pterm_packet *packet, const char *data, size_t size)
{
    for (size_t i = 0; i < size; ++i) {
        uint8_t byte = (uint8_t)data[i];
        packet->crc ^= byte;
        for (int bit = 0; bit < 8; ++bit)
            packet->crc = (packet->crc >> 1) ^ ((packet->crc & 1) ? 0xedb88320U : 0);
        packet_octet(packet, byte);
    }
}

static bool append_entry(struct pit417_pterm_packet *packet, const char *data, size_t size, bool raw)
{
    if (packet->failed)
        return false;
    if (size > PIT417_PTERM_MAX_PAYLOAD) {
        packet->failed = true;
        return false;
    }
    /* Reserve both delimiters, sequence, length, payload and CRC even
     * when every interior byte needs quoting. No packet length field. */
    size_t extra = 2 + 2 * (1 + 2 + size + 4);
    if (packet->capacity - packet->used < extra) {
        if (packet->capacity > SIZE_MAX / 2) {
            packet->failed = true;
            return false;
        }
        size_t capacity = packet->capacity ? 2 * packet->capacity : 16384;
        char *bytes = realloc(packet->bytes, capacity);
        if (!bytes) {
            packet->failed = true;
            return false;
        }
        packet->bytes = bytes;
        packet->capacity = capacity;
    }
    if (!packet->used) {
        packet->bytes[packet->used++] = PTERM_START;
        packet->crc = UINT32_MAX;
        packet_data(packet, (const char *)&packet->sequence, 1);
    }
    char length[2];
    write_le16(length, (uint16_t)size | (raw ? PTERM_RAW : 0));
    packet_data(packet, length, sizeof length);
    packet_data(packet, data, size);
    return true;
}

static int packet_reply(const struct pit417_pterm *link)
{
    unsigned sequence = link->packet->sequence;
    uint32_t start = now(link), wait = PIT417_PTERM_WAIT_MS;
    if (link->queued_ms)
        wait += link->queued_ms(link->packet->used);
    int previous = -1;
    for (;;) {
        uint32_t elapsed = now(link) - start;
        if (elapsed >= wait)
            return -1;
        int byte = link->read_byte(link->context, wait - elapsed);
        if (byte < 0)
            return -1;
        if (byte == previous && (byte == packet_ack[sequence] || byte == packet_nak[sequence]))
            return byte;
        previous = byte;
    }
}

bool pit417_pterm_flush(const struct pit417_pterm *link)
{
    struct pit417_pterm_packet *packet = link->packet;
    if (!packet)
        return true;
    if (packet->failed || !packet->used)
        return !packet->failed;

    char crc[4];
    write_le32(crc, ~packet->crc);
    for (size_t i = 0; i < sizeof crc; ++i)
        packet_octet(packet, (uint8_t)crc[i]);
    packet->bytes[packet->used++] = PTERM_END;
    for (unsigned attempt = 0; attempt < PTERM_RETRY_LIMIT; ++attempt) {
        if (!link->write_bytes(link->context, packet->bytes, packet->used))
            break;
        if (packet_reply(link) == packet_ack[packet->sequence]) {
            packet->sequence ^= 1;
            packet->used = 0;
            return true;
        }
    }
    packet->failed = true;
    return false;
}

bool pit417_pterm_raw(const struct pit417_pterm *link, const char *data, size_t size)
{
    return link->packet ? append_entry(link->packet, data, size, true)
        : link->write_bytes(link->context, data, size);
}

static bool find_byte(const struct pit417_pterm *link, int marker)
{
    uint32_t start = now(link);
    int byte;
    do {
        byte = read_before(link, start);
    } while (byte >= 0 && byte != marker);
    return byte == marker;
}

static bool read_bytes(const struct pit417_pterm *link, char *data, size_t size)
{
    uint32_t start = now(link);
    for (size_t i = 0; i < size; ++i) {
        int byte = read_before(link, start);
        if (byte < 0)
            return false;
        data[i] = (char)byte;
    }
    return true;
}

static int wait_for_timed_key_ack(const struct pit417_pterm *link, uint32_t started, int *crossed_key)
{
    /* A legacy client already sending a key waits for our ACK. SyncTERM
     * instead accepts the announcement and ACKs it, dropping its key. */
    char fields[6];
    if (read_before(link, started) != PTERM_START || !read_bytes(link, fields, sizeof fields)
        || read_le16(fields) != 1 || fields[5] != PTERM_END
        || read_le16(fields + 3) != GET_CRC16(1, fields + 2))
        return 0;
    uint32_t wait_started = now(link);
    uint32_t elapsed;
    while ((elapsed = now(link) - wait_started) < PIT417_PTERM_WAIT_MS / 2) {
        int byte = link->read_byte(link->context, PIT417_PTERM_WAIT_MS / 2 - elapsed);
        if (byte < 0)
            break;
        if (byte == PTERM_ACK && read_before(link, started) == PTERM_ACK)
            return 1;
    }
    const char ack[] = {PTERM_ACK, PTERM_ACK};
    if (!link->write_bytes(link->context, ack, sizeof ack))
        return -1;
    *crossed_key = (uint8_t)fields[2];
    return 1;
}

static int read_reply(const struct pit417_pterm *link, int *crossed_key)
{
    uint32_t start = now(link);
    int byte;
    while ((byte = read_before(link, start)) >= 0) {
        if (crossed_key && byte == PIT417_PTERM_PREFIX) {
            int response = wait_for_timed_key_ack(link, start, crossed_key);
            if (response)
                return response > 0 ? PTERM_ACK : -1;
            continue;
        }
        if (byte != PTERM_ACK && byte != PTERM_NAK)
            continue;
        if (read_before(link, start) == byte)
            return byte;
    }
    return -1;
}

static bool retire_frame(const struct pit417_pterm *link)
{
    struct pit417_pterm_window *window = link->window;
    unsigned length = window->lengths[window->head];
    int reply = read_reply(link, NULL);
    /* A NAK leaves the receiver expecting this record. If another
     * followed it, PTERM may already have consumed that one in its
     * place. Only the last frame can be replayed unambiguously. */
    for (unsigned attempt = 1; reply == PTERM_NAK && window->count == 1
            && attempt < PTERM_RETRY_LIMIT; ++attempt) {
        if (!link->write_bytes(link->context, window->last_frame, length))
            break;
        reply = read_reply(link, NULL);
    }
    if (reply != PTERM_ACK) {
        window->failed = true;
        return false;
    }
    window->bytes -= length;
    window->head = (window->head + 1) % PIT417_PTERM_WINDOW_RECORDS;
    --window->count;
    return true;
}

bool pit417_pterm_drain(const struct pit417_pterm *link)
{
    if (link->packet)
        return pit417_pterm_flush(link);
    struct pit417_pterm_window *window = link->window;
    if (!window)
        return true;
    while (window->count && !window->failed)
        retire_frame(link);
    return !window->failed;
}

static bool send_record(const struct pit417_pterm *link, const char *data, size_t size, int *crossed_key)
{
    if (size > PIT417_PTERM_MAX_PAYLOAD)
        return false;
    size_t length = size + 6;
    struct pit417_pterm_window *window = crossed_key ? NULL : link->window;
    char single[PIT417_PTERM_MAX_PAYLOAD + 6];
    char *frame = single;
    if (window) {
        if (window->failed)
            return false;
        while (window->count == PIT417_PTERM_WINDOW_RECORDS
            || window->bytes + length > PIT417_PTERM_WINDOW_BYTES) {
            if (!retire_frame(link))
                return false;
        }
        frame = window->last_frame;
    }
    frame[0] = PTERM_START;
    write_le16(frame + 1, (uint16_t)size);
    if (size)
        memcpy(frame + 3, data, size);
    write_le16(frame + 3 + size, GET_CRC16(size, data));
    frame[5 + size] = PTERM_END;
    if (window) {
        if (!link->write_bytes(link->context, frame, length)) {
            window->failed = true;
            return false;
        }
        window->lengths[(window->head + window->count) % PIT417_PTERM_WINDOW_RECORDS] = (uint16_t)length;
        window->bytes += length;
        ++window->count;
        return true;
    }
    for (unsigned attempt = 0; attempt < PTERM_RETRY_LIMIT; ++attempt) {
        if (!link->write_bytes(link->context, frame, length))
            return false;
        if (read_reply(link, crossed_key) == PTERM_ACK)
            return true;
    }
    return false;
}

bool pit417_pterm_send(const struct pit417_pterm *link, const char *data, size_t size)
{
    if (link->packet)
        return append_entry(link->packet, data, size, false);
    return send_record(link, data, size, NULL);
}

bool pit417_pterm_send_byte(const struct pit417_pterm *link, uint8_t value)
{
    char data = (char)value;
    return pit417_pterm_send(link, &data, 1);
}

bool pit417_pterm_send_word(const struct pit417_pterm *link, uint16_t value)
{
    char data[2];
    write_le16(data, value);
    return pit417_pterm_send(link, data, sizeof data);
}

bool pit417_pterm_send_dword(const struct pit417_pterm *link, uint32_t value)
{
    char data[4];
    write_le32(data, value);
    return pit417_pterm_send(link, data, sizeof data);
}

bool pit417_pterm_send_string(const struct pit417_pterm *link, const char *data)
{
    size_t size = strlen(data) + 1;
    if (size <= PIT417_PTERM_MAX_PAYLOAD)
        return pit417_pterm_send(link, data, size);

    char truncated[PIT417_PTERM_MAX_PAYLOAD];
    memcpy(truncated, data, sizeof truncated - 1);
    truncated[sizeof truncated - 1] = '\0';
    return pit417_pterm_send(link, truncated, sizeof truncated);
}

bool pit417_pterm_announce_byte(const struct pit417_pterm *link, uint8_t value)
{
    const char prefix = PIT417_PTERM_PREFIX;
    if (link->packet)
        return pit417_pterm_raw(link, &prefix, 1) && pit417_pterm_send_byte(link, value);
    return pit417_pterm_drain(link) && link->write_bytes(link->context, &prefix, 1)
        && pit417_pterm_send_byte(link, value) && pit417_pterm_drain(link);
}

int pit417_pterm_timeout_key(const struct pit417_pterm *link, uint8_t value)
{
    int key = pit417_pterm_poll_key(link, 0);
    if (key)
        return key;
    if (link->packet)
        return pit417_pterm_announce_byte(link, value) && pit417_pterm_flush(link) ? 0 : -1;
    const char prefix = PIT417_PTERM_PREFIX, data = (char)value;
    if (!link->write_bytes(link->context, &prefix, 1) || !send_record(link, &data, 1, &key))
        return -1;
    return key;
}

bool pit417_pterm_event(const struct pit417_pterm *link, uint8_t event)
{
    return pit417_pterm_announce_byte(link, 0x06) && pit417_pterm_send_byte(link, event)
        && (link->packet || pit417_pterm_drain(link));
}

bool pit417_pterm_receive(const struct pit417_pterm *link, char *data,
    size_t capacity, size_t expected, size_t *received)
{
    if (expected > capacity || expected > PIT417_PTERM_MAX_PAYLOAD || !pit417_pterm_drain(link))
        return false;

    unsigned failures = 0;
    while (failures < PTERM_RETRY_LIMIT) {
        char length[2];
        bool have_length = find_byte(link, PTERM_START)
            && read_bytes(link, length, sizeof length);
        size_t size = have_length ? read_le16(length) : 0;
        char body[PIT417_PTERM_MAX_PAYLOAD + 3];
        bool valid = false;
        if (size > PIT417_PTERM_MAX_PAYLOAD || size > capacity
            || (expected && (!have_length || size != expected))) {
            find_byte(link, PTERM_END);
            ++failures;
        } else if (have_length && read_bytes(link, body, size + 3)) {
            valid = body[size + 2] == PTERM_END
                && read_le16(body + size) == GET_CRC16(size, body);
        }
        char pair[2];
        pair[0] = pair[1] = valid ? PTERM_ACK : PTERM_NAK;
        if (!link->write_bytes(link->context, pair, sizeof pair))
            return false;
        if (valid) {
            if (size)
                memcpy(data, body, size);
            if (received)
                *received = size;
            return true;
        }
        ++failures;
    }
    return false;
}

static int read_key(const struct pit417_pterm *link, bool *raw, uint32_t wait_ms)
{
    if (!pit417_pterm_drain(link))
        return -1;
    uint32_t start = now(link);
    for (;;) {
        uint32_t remaining = wait_ms;
        if (wait_ms && wait_ms != UINT32_MAX) {
            uint32_t elapsed = now(link) - start;
            if (elapsed >= wait_ms)
                return 0;
            remaining -= elapsed;
        }
        /* Stock PIT polls serial input before its local keyboard or clock. */
        int key = link->read_byte(link->context, link->poll_local_key ? 0 : remaining);
        if (key < 0 && link->poll_local_key) {
            int local = link->poll_local_key(link->context, raw);
            /* The operator or clock may have issued an event during the poll. */
            if (!pit417_pterm_flush(link))
                return -1;
            if (local) {
                if (local > 0 && link->key_activity)
                    link->key_activity(link->context);
                return local;
            }
            if (!remaining)
                return 0;
            if (remaining > 250)
                remaining = 250;
            key = link->read_byte(link->context, remaining);
            if (key < 0)
                continue;
        }
        if (key < 0) {
            return wait_ms == UINT32_MAX ? -1 : 0;
        }
        if (key == PIT417_PTERM_PREFIX) {
            char framed;
            if (!pit417_pterm_receive(link, &framed, 1, 1, NULL))
                return -1;
            key = (unsigned char)framed;
        } else if (!*raw) {
            continue;
        }
        if (key) {
            if (link->key_activity)
                link->key_activity(link->context);
            return key;
        }
    }
}

int pit417_pterm_key(const struct pit417_pterm *link, bool raw)
{
    return read_key(link, &raw, UINT32_MAX);
}

int pit417_pterm_poll_key(const struct pit417_pterm *link, uint32_t wait_ms)
{
    bool raw = false;
    return read_key(link, &raw, wait_ms);
}

bool pit417_pterm_text_key(const struct pit417_pterm *link, int key)
{
    if (key >= 0x20 && key <= 0x7e)
        return true;
    if (!link || link->version != PTERM_PACKET_VERSION)
        return false;
    /* CP437 Latin letters, including AE and sharp S. Keep Greek and
     * symbols out regardless of the host locale. */
    return (key >= 0x80 && key <= 0x9a) || (key >= 0xa0 && key <= 0xa5) || key == 0xe1;
}

bool pit417_pterm_edit_line_echo(const struct pit417_pterm *link, char *text, size_t capacity,
    bool digits, void (*echo)(void *, const char *, size_t), void *context)
{
    size_t length = strlen(text);
    if (length >= capacity)
        return false;
    bool raw = true;
    int key;
    if (echo)
        echo(context, text, length);
    while ((key = read_key(link, &raw, UINT32_MAX)) >= 0) {
        if (key == '\r')
            return true;
        size_t previous = length;
        if (key == '\b') {
            if (length)
                text[--length] = '\0';
        } else if (length + 1 < capacity && (digits ? key >= '0' && key <= '9'
            : pit417_pterm_text_key(link, key))) {
            text[length++] = (char)key;
            text[length] = '\0';
        }
        if (echo && length != previous)
            echo(context, text, length);
    }
    return false;
}

bool pit417_pterm_edit_line(const struct pit417_pterm *link, char *text, size_t capacity, bool digits)
{
    return pit417_pterm_edit_line_echo(link, text, capacity, digits, NULL, NULL);
}

enum pit417_pterm_activation pit417_pterm_activate(struct pit417_pterm *link)
{
    link->version = 0;
    char request;
    if (!pit417_pterm_receive(link, &request, 1, 1, NULL))
        return PIT417_PTERM_FAILED;
    if (request != PIT417_PTERM_PREFIX)
        return PIT417_PTERM_ANSI;

    /* The advisory word and string do not select a mode. DOS terminals
     * consume the second status without testing it, then offer 415. */
    char word[2], advisory[PIT417_PTERM_MAX_PAYLOAD];
    if (!pit417_pterm_receive(link, word, sizeof word, sizeof word, NULL)
        || !pit417_pterm_receive(link, advisory, sizeof advisory, 0, NULL)
        || !pit417_pterm_send_byte(link, 'Y')
        || !pit417_pterm_send_byte(link, 'X'))
        return PIT417_PTERM_FAILED;

    uint16_t previous = 0;
    for (;;) {
        if (!pit417_pterm_receive(link, word, sizeof word, sizeof word, NULL))
            return PIT417_PTERM_FAILED;
        uint16_t version = read_le16(word);
        if (previous && version >= previous)
            return PIT417_PTERM_FAILED;
        if (version == PTERM_BASE_VERSION || version == PTERM_PACKET_VERSION) {
            if (!pit417_pterm_send_byte(link, 'Y'))
                return PIT417_PTERM_FAILED;
            if (version == PTERM_PACKET_VERSION) {
                link->packet = calloc(1, sizeof *link->packet);
                if (!link->packet)
                    return PIT417_PTERM_FAILED;
            }
            link->version = version;
            return PIT417_PTERM_ACTIVE;
        }
        if (!pit417_pterm_send_byte(link, 'N'))
            return PIT417_PTERM_FAILED;
        if (version <= PTERM_BASE_VERSION)
            return PIT417_PTERM_REJECTED;
        previous = version;
    }
}

void pit417_pterm_close(struct pit417_pterm *link)
{
    if (link->packet) {
        free(link->packet->bytes);
        free(link->packet);
        link->packet = NULL;
    }
}
