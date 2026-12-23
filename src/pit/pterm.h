#ifndef PIT417_PTERM_H
#define PIT417_PTERM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PIT417_PTERM_MAX_PAYLOAD 512
#define PIT417_PTERM_PREFIX 0x05
#define PIT417_PTERM_WAIT_MS 10000

/* DOS PTERM's 1024-byte receive ring needs one empty slot. Allow for
 * the two-byte reply to the caller's key ahead of the first record. */
enum { PIT417_PTERM_WINDOW_BYTES = 1024 - 1 - 2, PIT417_PTERM_WINDOW_RECORDS = 32 };

struct pit417_pterm_window {
    uint16_t lengths[PIT417_PTERM_WINDOW_RECORDS];
    char last_frame[PIT417_PTERM_MAX_PAYLOAD + 6];
    unsigned head, count, bytes;
    bool failed;
};

struct pit417_pterm {
    void *context;
    uint32_t (*milliseconds)(void *context);
    /* One byte or a negative value on timeout/disconnect. UINT32_MAX waits indefinitely. */
    int (*read_byte)(void *context, uint32_t wait_ms);
    bool (*write_bytes)(void *context, const char *data, size_t size);
    /* Optional time for queued serial output to reach the terminal. */
    uint32_t (*queued_ms)(size_t bytes);
    /* Return a local key, zero, or -1 to stop. A dialog can clear raw input. */
    int (*poll_local_key)(void *context, bool *raw);
    void (*key_activity)(void *context);
    struct pit417_pterm_window *window;
    struct pit417_pterm_packet *packet;
    uint16_t version; /* Negotiated wire version, zero until accepted. */
};

extern const struct pit417_pterm pit417_pterm_opendoors;
bool pit417_pterm_reliable_stream(void);

enum pit417_pterm_activation {
    PIT417_PTERM_FAILED,
    PIT417_PTERM_ANSI,
    PIT417_PTERM_REJECTED,
    PIT417_PTERM_ACTIVE
};

/* Flush sends a pending 421 packet. Drain also collects 415 window ACKs. */
bool pit417_pterm_flush(const struct pit417_pterm *);
bool pit417_pterm_drain(const struct pit417_pterm *);
bool pit417_pterm_raw(const struct pit417_pterm *, const char *, size_t);
bool pit417_pterm_send(const struct pit417_pterm *, const char *, size_t);
bool pit417_pterm_send_byte(const struct pit417_pterm *, uint8_t);
bool pit417_pterm_send_word(const struct pit417_pterm *, uint16_t);
bool pit417_pterm_send_dword(const struct pit417_pterm *, uint32_t);
bool pit417_pterm_send_string(const struct pit417_pterm *, const char *);
bool pit417_pterm_announce_byte(const struct pit417_pterm *, uint8_t);
/* Announce a fallback at the end of a key wait. A simultaneous legacy key
 * wins and is returned. Zero means the fallback was acknowledged. */
int pit417_pterm_timeout_key(const struct pit417_pterm *, uint8_t);
bool pit417_pterm_event(const struct pit417_pterm *, uint8_t);
/* A nonzero expected size selects the stock typed-frame receive. */
bool pit417_pterm_receive(const struct pit417_pterm *, char *, size_t capacity,
    size_t expected, size_t *received);
/* Returns -1 if the key exchange fails. Raw fields accept either form. */
int pit417_pterm_key(const struct pit417_pterm *, bool raw);
/* A timed key wait returns zero if no complete key was started. */
int pit417_pterm_poll_key(const struct pit417_pterm *, uint32_t wait_ms);
bool pit417_pterm_text_key(const struct pit417_pterm *, int key);
bool pit417_pterm_edit_line(const struct pit417_pterm *, char *, size_t capacity, bool digits);
bool pit417_pterm_edit_line_echo(const struct pit417_pterm *, char *, size_t capacity, bool digits,
    void (*echo)(void *, const char *, size_t), void *context);
/* The opening prompt has already consumed the raw activation byte. */
enum pit417_pterm_activation pit417_pterm_activate(struct pit417_pterm *);
/* Release packet storage after the final drain. */
void pit417_pterm_close(struct pit417_pterm *);

#endif
