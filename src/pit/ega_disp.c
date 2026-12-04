#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "ega.h"
#include "ega_disp.h"

#ifdef ODPLAT_DOS32
#include <graph.h>
#include <i86.h>
#include "packedio.h"
#endif

struct pit417_ega_display {
    bool mouse, software_pointer;
    unsigned buttons;
    int x, y;
    struct pit417_ega_pointer pointer;
#ifdef ODPLAT_DOS32
    /* Watcom image header followed by four bitplanes per scanline. */
    char image[6 + PIT417_EGA_WIDTH * PIT417_EGA_HEIGHT / 2];
    uint8_t shown[PIT417_EGA_HEIGHT][PIT417_EGA_WIDTH];
    bool first_frame;
#else
    tODBitmap *bitmap;
#endif
};

#ifdef ODPLAT_DOS32
static unsigned mouse_call(unsigned function, unsigned lower, unsigned upper)
{
    union REGS regs = {0};
    regs.w.ax = function;
    regs.w.cx = lower;
    regs.w.dx = upper;
    int386(0x33, &regs, &regs);
    return regs.w.ax;
}
#endif

struct pit417_ega_display *pit417_ega_display_open(struct pit417_ega *screen, bool mouse)
{
    struct pit417_ega_display *display = calloc(1, sizeof *display);
    if (!display)
        return NULL;
    display->mouse = mouse;
    display->x = display->y = -1;
    display->software_pointer = mouse && pit417_ega_load_pointer(screen, &display->pointer);
#ifdef ODPLAT_DOS32
    if (od_control.od_silent_mode || !_setvideomode(_HRES16COLOR)) {
        free(display);
        return NULL;
    }
    display->first_frame = true;
    write_le16(display->image + 4, 4);
    if (display->mouse) {
        display->mouse = mouse_call(0, 0, 0) == 0xffff;
        if (display->mouse) {
            mouse_call(7, 0, PIT417_EGA_WIDTH - 1);
            mouse_call(8, 0, PIT417_EGA_HEIGHT - 1);
            if (!display->software_pointer)
                mouse_call(1, 0, 0);
            union REGS regs = {0};
            regs.w.ax = 3;
            int386(0x33, &regs, &regs);
            display->x = regs.w.cx;
            display->y = regs.w.dx;
            display->buttons = regs.w.bx;
        }
    }
#else
    const tODBitmapMode mode = {PIT417_EGA_WIDTH, PIT417_EGA_HEIGHT, 4, 3, OD_BITMAP_INDEX8, 16};
    if (od_local_bitmap_open(&mode, &display->bitmap) != OD_BITMAP_OK) {
        free(display);
        return NULL;
    }
    if (display->software_pointer)
        display->software_pointer = od_local_bitmap_set_pointer_visible(display->bitmap, FALSE) == OD_BITMAP_OK;
#endif
    return display;
}

void pit417_ega_display_close(struct pit417_ega_display **display)
{
    if (!*display)
        return;
#ifdef ODPLAT_DOS32
    if ((*display)->mouse)
        mouse_call(0, 0, 0);
    _setvideomode(_DEFAULTMODE);
#else
    od_local_bitmap_close((*display)->bitmap);
#endif
    free(*display);
    *display = NULL;
}

static bool present_pixels(struct pit417_ega_display *display, const uint8_t *pixels)
{
#ifdef ODPLAT_DOS32
    static const uint32_t expand[16] = {
        0, 0x00000001UL, 0x00000100UL, 0x00000101UL,
        0x00010000UL, 0x00010001UL, 0x00010100UL, 0x00010101UL,
        0x01000000UL, 0x01000001UL, 0x01000100UL, 0x01000101UL,
        0x01010000UL, 0x01010001UL, 0x01010100UL, 0x01010101UL
    };
    int left = 0, right = PIT417_EGA_WIDTH, top = 0, bottom = PIT417_EGA_HEIGHT;
    if (!display->first_frame) {
        left = right;
        right = 0;
        top = bottom;
        bottom = 0;
        for (int y = 0; y < PIT417_EGA_HEIGHT; ++y) {
            const uint8_t *current = pixels + PIT417_EGA_WIDTH * y;
            const uint8_t *shown = display->shown[y];
            if (memcmp(current, shown, PIT417_EGA_WIDTH) == 0)
                continue;
            if (top == PIT417_EGA_HEIGHT)
                top = y;
            bottom = y + 1;
            for (int x = 0; x < left; x += 8) {
                if (memcmp(current + x, shown + x, 8) != 0) {
                    left = x;
                    break;
                }
            }
            for (int x = PIT417_EGA_WIDTH - 8; x >= right; x -= 8) {
                if (memcmp(current + x, shown + x, 8) != 0) {
                    right = x + 8;
                    break;
                }
            }
        }
        if (bottom == 0)
            return true;
    }

    int width = right - left;
    write_le16(display->image, width);
    write_le16(display->image + 2, bottom - top);
    unsigned char *row = (unsigned char *)display->image + 6;
    for (int y = top; y < bottom; ++y) {
        const uint8_t *current = pixels + PIT417_EGA_WIDTH * y + left;
        memcpy(display->shown[y] + left, current, (size_t)width);
        for (int x = 0; x < width / 8; ++x) {
            uint32_t bits = 0;
            for (unsigned n = 0; n < 8; ++n)
                bits = (bits << 1) | expand[*current++];
            /* Watcom expects the planes in descending order in each row. */
            for (int plane = 0; plane < 4; ++plane)
                row[plane * (width / 8) + x] = (unsigned char)(bits >> (24 - plane * 8));
        }
        row += width / 2;
    }
    if (display->mouse && !display->software_pointer)
        mouse_call(2, 0, 0);
    _putimage(left, top, display->image, _GPSET);
    if (display->mouse && !display->software_pointer)
        mouse_call(1, 0, 0);
    display->first_frame = _grstatus() != _GROK;
    return !display->first_frame;
#else
    static const tODBitmapColor palette[16] = {
        {0, 0, 0}, {0, 0, 170}, {0, 170, 0}, {0, 170, 170},
        {170, 0, 0}, {170, 0, 170}, {170, 85, 0}, {170, 170, 170},
        {85, 85, 85}, {85, 85, 255}, {85, 255, 85}, {85, 255, 255},
        {255, 85, 85}, {255, 85, 255}, {255, 255, 85}, {255, 255, 255}
    };
    const tODBitmapFrame frame = {
        pixels, (DWORD)PIT417_EGA_WIDTH * PIT417_EGA_HEIGHT, PIT417_EGA_WIDTH, palette
    };
    return od_local_bitmap_present(display->bitmap, &frame) == OD_BITMAP_OK;
#endif
}

bool pit417_ega_present(struct pit417_ega_display *display, struct pit417_ega *screen, bool show_pointer)
{
    pit417_ega_pointer_pixels background;
    bool overlay = display->mouse && display->software_pointer && show_pointer;
    /* The pointer belongs to the presented frame. Saved and copied pages stay clean. */
    if (overlay)
        pit417_ega_overlay_pointer(screen, &display->pointer, display->x, display->y, background);
    bool ok = present_pixels(display, pit417_ega_pixels(screen, 1));
    if (overlay)
        pit417_ega_restore_pointer(screen, display->x, display->y, background);
    return ok;
}

static bool read_mouse_event(struct pit417_ega_display *display, struct pit417_ega_event *event,
    int x, int y, unsigned buttons)
{
    if (!display->mouse)
        return false;
    event->click = (buttons & ~display->buttons & 1) != 0;
    event->moved = display->software_pointer && (x != display->x || y != display->y);
    event->x = display->x = x;
    event->y = display->y = y;
    display->buttons = buttons;
    return event->click || event->moved;
}

static uint32_t bitmap_time(void)
{
    DWORD seconds;
    WORD milliseconds;
    od_get_time(&seconds, &milliseconds);
    return (uint32_t)seconds * 1000 + milliseconds;
}

int pit417_ega_read_event(struct pit417_ega_display *display, struct pit417_ega_event *event, uint32_t timeout)
{
    memset(event, 0, sizeof *event);
    uint32_t started = timeout && timeout != UINT32_MAX ? bitmap_time() : 0;
    uint32_t left = timeout;
#ifdef ODPLAT_DOS32
    for (;;) {
        tODInputEvent input;
        tODMilliSec delay = display->mouse && left > 30 ? 30 : left;
        if (od_get_input(&input, delay, GETIN_NORMAL)) {
            if (input.EventType == EVENT_CHARACTER) {
                event->key = (unsigned char)input.chKeyPress;
                return 1;
            }
            if (input.EventType == EVENT_EXTENDED_KEY) {
                event->key = (unsigned char)input.chKeyPress << 8;
                return 1;
            }
        } else if (!display->mouse) {
            return timeout == UINT32_MAX ? -1 : 0;
        }
        if (display->mouse) {
            union REGS regs = {0};
            regs.w.ax = 3;
            int386(0x33, &regs, &regs);
            if (read_mouse_event(display, event, regs.w.cx, regs.w.dx, regs.w.bx))
                return 1;
        }
        if (!timeout)
            return 0;
        if (timeout != UINT32_MAX) {
            uint32_t elapsed = bitmap_time() - started;
            if (elapsed >= timeout)
                return 0;
            left = timeout - elapsed;
        }
    }
#else
    for (;;) {
        tODBitmapEvent input;
        int result = od_local_bitmap_wait(display->bitmap, &input, left);
        if (result != OD_BITMAP_OK)
            return result == OD_BITMAP_TIMEOUT ? 0 : -1;
        switch (input.type) {
        case OD_BITMAP_CHARACTER:
            event->key = input.data.key;
            return 1;
        case OD_BITMAP_EXTENDED_KEY:
            event->key = input.data.key << 8;
            return 1;
        case OD_BITMAP_CLOSE:
            event->closed = true;
            return 1;
        case OD_BITMAP_MOUSE_MOVE:
        case OD_BITMAP_MOUSE_BUTTON:
            if (read_mouse_event(display, event, input.data.mouse.x, input.data.mouse.y, input.data.mouse.buttons))
                return 1;
            break;
        default:
            break;
        }
        if (timeout && timeout != UINT32_MAX) {
            uint32_t elapsed = bitmap_time() - started;
            if (elapsed >= timeout)
                return 0;
            left = timeout - elapsed;
        }
    }
#endif
}
