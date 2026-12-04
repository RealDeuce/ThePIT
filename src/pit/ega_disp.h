#ifndef PIT417_EGA_DISPLAY_H
#define PIT417_EGA_DISPLAY_H

#include <stdbool.h>
#include <stdint.h>

struct pit417_ega_display;
struct pit417_ega;

struct pit417_ega_event {
    int key, x, y;
    bool click, moved, closed;
};

struct pit417_ega_display *pit417_ega_display_open(struct pit417_ega *screen, bool mouse);
void pit417_ega_display_close(struct pit417_ega_display **display);
bool pit417_ega_present(struct pit417_ega_display *display, struct pit417_ega *screen, bool show_pointer);
/* Returns 1 for an event, 0 on timeout, or -1 on failure. UINT32_MAX waits indefinitely. */
int pit417_ega_read_event(struct pit417_ega_display *display, struct pit417_ega_event *event, uint32_t timeout);

#endif
