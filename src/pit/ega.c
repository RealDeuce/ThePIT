/* The PIT! four-page EGA renderer, adapted from SyncTERM's PIT terminal.
 * Copyright (c) 2026 Stephen Hurd; SPDX-License-Identifier: BSD-2-Clause */
#include <stdlib.h>
#include <string.h>

#include "data.h"
#include "ega.h"
#include "packedio.h"

struct ega_data {
    const uint8_t *data;
    size_t size;
};

enum ega_asset {
    GAME_SCENES, INSTRUCTION_SCENES, FONT_LIBRARY, IMAGE_LIBRARY,
    MENU_LIBRARY, PORTRAIT_LIBRARY, ACTOR_LIBRARY, MISSILE_LIBRARY, CARD_LIBRARY, REEL_LIBRARY, ASSET_COUNT
};

struct ega_button {
    int left, top, right, bottom;
    unsigned key;
};

struct ega_picture {
    const uint8_t *source;
    uint8_t *pixels;
    int width, height;
};

struct pit417_ega {
    uint8_t pixels[PIT417_EGA_PAGES][PIT417_EGA_HEIGHT][PIT417_EGA_WIDTH];
    struct ega_data assets[ASSET_COUNT];
    struct ega_picture pictures[16];
    unsigned next_picture;
    struct ega_data font;
    unsigned menu;
    unsigned text_mode, shadow_fg, shadow_bg;
    int shadow_depth;
    bool pointer_hidden, menu_hits;
    struct ega_button buttons[32];
    unsigned button_count;
};

static const struct ega_data empty;

static struct ega_data slice(struct ega_data data, size_t offset, size_t size)
{
    if (!data.data || offset > data.size || size > data.size - offset)
        return empty;
    struct ega_data result;
    result.data = data.data + offset;
    result.size = size;
    return result;
}

static unsigned word(const uint8_t *data)
{
    return read_le16((const char *)data);
}

static uint32_t dword(const uint8_t *data)
{
    return read_le32((const char *)data);
}

static int coord(const uint8_t *data)
{
    unsigned value = word(data);
    return value < 0x8000 ? (int)value : (int)value - 0x10000;
}

struct pit417_ega *pit417_ega_create(void)
{
    return calloc(1, sizeof(struct pit417_ega));
}

void pit417_ega_destroy(struct pit417_ega *screen)
{
    if (!screen)
        return;
    for (unsigned i = 0; i < ASSET_COUNT; ++i)
        free((void *)screen->assets[i].data);
    for (unsigned i = 0; i < sizeof screen->pictures / sizeof screen->pictures[0]; ++i)
        free(screen->pictures[i].pixels);
    free(screen);
}

static struct ega_data asset(struct pit417_ega *screen, enum ega_asset id)
{
    static const char *const names[] = {
        "PIT.GLF", "INSTRUCT.GLF", "PITFNT.NDF", "PITPCX.NDF", "PIT.MNU", "PITFAC.NDF",
        "PITICN.NDF", "PITMSL.NDF", "PITCRD.NDF", "PITBAR.NDF"
    };
    if (screen->assets[id].data)
        return screen->assets[id];
    FILE *file = pit417_open(NULL, names[id], "rb");
    if (!file)
        return empty;
    long size = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    uint8_t *data = size > 0 && (uintmax_t)size <= SIZE_MAX ? malloc((size_t)size) : NULL;
    bool ok = data && fseek(file, 0, SEEK_SET) == 0
        && fread(data, 1, (size_t)size, file) == (size_t)size;
    if (fclose(file) != 0)
        ok = false;
    if (!ok) {
        free(data);
        return empty;
    }
    screen->assets[id].data = data;
    screen->assets[id].size = (size_t)size;
    return screen->assets[id];
}

static struct ega_data ndf_entry(struct ega_data library, const char *name)
{
    if (library.size < 10 || word(library.data + 6) != 400)
        return empty;
    unsigned count = word(library.data + 8);
    for (unsigned i = 0; i < count; ++i) {
        struct ega_data row = slice(library, 10 + 23 * i, 23);
        if (!row.data)
            break;
        if (strncmp((const char *)row.data, name, 13) == 0)
            return slice(library, dword(row.data + 17), dword(row.data + 13));
    }
    return empty;
}

static bool font_ready(struct pit417_ega *screen)
{
    if (!screen->font.size)
        screen->font = ndf_entry(asset(screen, FONT_LIBRARY), "MENU9.FNT");
    return screen->font.size >= 258 && 256u * screen->font.data[1] <= screen->font.size - 258;
}

static void
pixel(struct pit417_ega *s, unsigned p, int x, int y, unsigned c)
{
    if ((unsigned)x < PIT417_EGA_WIDTH && (unsigned)y < PIT417_EGA_HEIGHT && c < 16)
        s->pixels[p & 3][y][x] = (uint8_t)c;
}

static int
smaller(int a, int b)
{
    return a < b ? a : b;
}

static int
larger(int a, int b)
{
    return a > b ? a : b;
}

static void
rectangle(struct pit417_ega *s, unsigned p, int x, int y, int x2, int y2, unsigned c, bool fill)
{
    if (x2 < 0 || y2 < 0 || x >= PIT417_EGA_WIDTH || y >= PIT417_EGA_HEIGHT || c >= 16)
        return;
    int left = larger(0, smaller(x, x2)), right = smaller(PIT417_EGA_WIDTH - 1, larger(x, x2));
    int top = larger(0, smaller(y, y2)), bottom = smaller(PIT417_EGA_HEIGHT - 1, larger(y, y2));
    for (int row = top; row <= bottom; ++row) {
        uint8_t *dest = s->pixels[p & 3][row];
        if (fill || row == top || row == bottom)
            memset(dest + left, c, (size_t)(right - left + 1));
        else
            dest[left] = dest[right] = (uint8_t)c;
    }
}

static bool decode_picture(struct ega_picture *picture, struct ega_data image)
{
    const uint8_t *data = image.data;
    if (image.size < 128 || data[0] != 10 || data[2] != 1 || data[3] != 1 || data[65] != 4)
        return false;
    int width = (int)word(data + 8) - (int)word(data + 4) + 1;
    int height = (int)word(data + 10) - (int)word(data + 6) + 1;
    unsigned stride = word(data + 66);
    if (!stride || width <= 0 || width > PIT417_EGA_WIDTH || width > (int)stride * 8
            || height <= 0 || height > PIT417_EGA_HEIGHT || stride > 256)
        return false;
    uint8_t *pixels = malloc((size_t)width * height);
    if (!pixels)
        return false;

    size_t pos = 128;
    uint8_t planar[4 * 256];
    for (int y = 0; y < height; ++y) {
        for (size_t n = 0; n < 4 * stride;) {
            if (pos >= image.size) {
                free(pixels);
                return false;
            }
            unsigned v = data[pos++], count = 1;
            if (v >= 192) {
                count = v & 63;
                if (!count || pos >= image.size || count > 4 * stride - n) {
                    free(pixels);
                    return false;
                }
                v = data[pos++];
            }
            memset(planar + n, v, count);
            n += count;
        }
        for (int x = 0; x < width; ++x) {
            unsigned color = 0;
            for (unsigned plane = 0; plane < 4; ++plane)
                if (planar[plane * stride + (unsigned)x / 8] & (128u >> (x & 7)))
                    color |= 1u << plane;
            pixels[y * width + x] = (uint8_t)color;
        }
    }
    free(picture->pixels);
    picture->source = data;
    picture->pixels = pixels;
    picture->width = width;
    picture->height = height;
    return true;
}

static bool draw_picture(struct pit417_ega *screen, unsigned page, int x, int y, struct ega_data image,
    unsigned op)
{
    unsigned slots = sizeof screen->pictures / sizeof screen->pictures[0];
    struct ega_picture *picture = NULL;
    if (!image.data)
        return false;
    for (unsigned i = 0; i < slots; ++i) {
        if (screen->pictures[i].source == image.data) {
            picture = &screen->pictures[i];
            break;
        }
    }
    if (!picture) {
        picture = &screen->pictures[screen->next_picture++ % slots];
        if (!decode_picture(picture, image))
            return false;
    }
    int left = larger(0, -x), right = smaller(picture->width, PIT417_EGA_WIDTH - x);
    if (right <= left)
        return true;
    for (int row = larger(0, -y); row < smaller(picture->height, PIT417_EGA_HEIGHT - y); ++row) {
        uint8_t *dest = &screen->pixels[page & 3][y + row][x + left];
        const uint8_t *source = picture->pixels + row * picture->width + left;
        if (!(op & 3)) {
            memcpy(dest, source, (size_t)(right - left));
            continue;
        }
        for (int col = 0; col < right - left; ++col) {
            if ((op & 3) == 1)
                dest[col] &= source[col];
            else if ((op & 3) == 2)
                dest[col] |= source[col];
            else
                dest[col] ^= source[col];
        }
    }
    return true;
}

static void
stamp(struct pit417_ega *s, unsigned p, int x, int y, uint8_t ch, unsigned fg, unsigned bg)
{
    const uint8_t *f      = s->font.data;
    unsigned       height = f[1], width = f[2 + ch];
    for (unsigned row = 0; row < height; ++row) {
        unsigned bits = f[258 + ch * height + row];
        for (unsigned col = 0; col < width && col < 8; ++col)
            pixel(s, p, x + (int)col, y + (int)row, bits & (128u >> col) ? fg : bg);
    }
}

static void
text_run(struct pit417_ega *s, unsigned p, int x, int y, const uint8_t *text, size_t n, unsigned fg, unsigned bg,
    int hotkey, unsigned highlight)
{
    if (!font_ready(s))
        return;
    const uint8_t *f = s->font.data;
    for (size_t i = 0; i < n && text[i]; ++i) {
        unsigned width  = f[2 + text[i]];
        bool     button = hotkey >= 0;
        bool     hit    = hotkey == text[i];
        if (s->text_mode == 1 && width) {
            int depth = button && !hit ? 2 : s->shadow_depth;
            for (int dx = depth; dx > 0; --dx)
                stamp(s, p, x + dx, y, text[i], s->shadow_fg, s->shadow_bg);
        }
        stamp(s, p, x, y, text[i], s->text_mode == 1 && hit ? highlight : fg,
            s->text_mode == 1 && button ? 255 : bg);
        if (hit && width)
            hotkey = 256;
        x += (int)width + 1;
        if (width < ((f[0] + 0x60u) & 255)) {
            int      col   = x - (s->text_mode == 1 && !button);
            unsigned extra = s->text_mode == 1 ? s->shadow_bg : bg;
            rectangle(s, p, col, y, col, y + f[1] - 1, extra, true);
        }
    }
}

static void
put_text(struct pit417_ega *s, unsigned p, int x, int y, const uint8_t *text, size_t n, unsigned fg, unsigned bg)
{
    text_run(s, p, x, y, text, n, fg, bg, -1, 0);
}

static int
text_width(struct pit417_ega *s, const uint8_t *t, size_t n)
{
    int width = s->text_mode == 1 ? s->shadow_depth : 0;
    for (size_t i = 0; i < n; ++i)
        width += 1 + s->font.data[2 + t[i]];
    return width;
}

static void
aligned_text(struct pit417_ega *s, unsigned page, int x, int y, int width, bool right, const uint8_t *text,
    size_t length, unsigned fg, unsigned bg)
{
    if (!font_ready(s))
        return;
    int used = s->text_mode == 1 ? s->shadow_depth : 0;
    size_t fit = 0;
    while (fit < length && used + 1 + s->font.data[2 + text[fit]] <= width) {
        used += 1 + s->font.data[2 + text[fit]];
        ++fit;
    }
    int pad = width - used;
    put_text(s, page, x + (right ? pad : pad / 2), y, text, fit, fg, bg);
}

static unsigned
fill_color(unsigned style)
{
    return style < 15 ? style : 7;
}

static void
shape(struct pit417_ega *s, unsigned op, unsigned p, int x, int y, int r, int b, unsigned t, unsigned style)
{
    unsigned fill  = fill_color(style);
    unsigned light = style == 16 ? 8 : (style > 0 && style < 8 ? style + 8 : 15);
    unsigned dark  = style == 16 ? 15 : (style == 8 ? 0 : 8);
    if (op == 0x14) {
        for (unsigned side = 0; side < 4; ++side) {
            bool vertical = side > 1;
            for (int k = 0; k < (int)(vertical ? 2 * t : t); ++k) {
                int x1 = vertical && side == 3 ? r - k : x + k;
                int x2 = vertical ? x1 : r - k;
                int y1 = vertical ? y + k / 2 : side == 1 ? b - k : y + k;
                int y2 = vertical ? b - k / 2 : y1;
                rectangle(s, p, x1, y1, x2, y2, side & 1 ? dark : light, true);
                pixel(s, p, x1, y1, 0);
                pixel(s, p, x2, y2, 0);
            }
        }
        int thick = (int)t;
        rectangle(s, p, x + 2 * thick, y + thick, r - 2 * thick, b - thick, fill, true);
    }
    else if (op == 0x15) {
        int thick = (int)t, e = thick + thick / 2;
        for (int i = r + 2; i <= r + e + 1; i += 2)
            rectangle(s, p, i, y + thick, i, b + thick, 0, true);
        for (int i = r; i >= x + e + 1; i -= 2)
            rectangle(s, p, i, b + 1, i, b + thick, 0, true);
    }
    else if (op == 0x16) {
        rectangle(s, p, x, y, x + 1, b, dark, true);
        rectangle(s, p, x, y, r, y, dark, true);
        rectangle(s, p, x + 2, y + 1, r, b, fill, true);
    }
    else {
        if (op == 0x1a)
            light = dark = 7;
        rectangle(s, p, x + 1, y, r - 1, y, light, true);
        rectangle(s, p, x, y, x, b, light, true);
        rectangle(s, p, x + 1, y + 1, x + 1, b - 1, light, true);
        rectangle(s, p, x + 1, b, r - 1, b, dark, true);
        rectangle(s, p, r, y, r, b, dark, true);
        rectangle(s, p, r - 1, y + 1, r - 1, b, dark, true);
        if (op == 0x18)
            rectangle(s, p, x + 2, y + 1, r - 2, b - 1, fill, true);
    }
}

static void
button(struct pit417_ega *s, unsigned p, int x, int y, int r, int b, unsigned key, unsigned hi, unsigned fg,
    unsigned style, const uint8_t *text, size_t length)
{
    uint8_t label[258];
    if (!font_ready(s))
        return;
    size_t n = 0;
    while (n < length && text[n] && n < 255)
        ++n;
    if (key && !memchr(text, (int)key, n)) {
        label[0] = (uint8_t)key;
        label[1] = ' ';
        memcpy(label + 2, text, n);
        text = label;
        n += 2;
    }
    shape(s, 0x18, p, x, y, r, b, 0, style);
    int left = x + 2 + larger(0, (r - x - 3 - text_width(s, text, n)) / 2);
    int top  = y + 1 + larger(0, (b - y - 1 - s->font.data[1]) / 2);
    text_run(s, p, left, top, text, n, fg, fill_color(style), (int)key, hi);
    shape(s, 0x19, p, x, y, r, b, 0, style);
}

static struct ega_data menu_row(struct pit417_ega *screen, unsigned index, bool option)
{
    struct ega_data menu = asset(screen, MENU_LIBRARY);
    struct ega_data slot = slice(menu, 2 + 6 * screen->menu, 6);
    if (!slot.data || screen->menu >= word(menu.data) || index >= slot.data[option ? 5 : 4])
        return empty;
    size_t offset = dword(slot.data);
    if (offset > menu.size)
        return empty;
    struct ega_data rows = slice(menu, offset, menu.size - offset);
    return option ? slice(rows, 57u * slot.data[4] + 41u * index, 41)
        : slice(rows, 57u * index, 57);
}

static size_t string_length(const uint8_t *text, size_t limit)
{
    const uint8_t *nul = memchr(text, 0, limit);
    return nul ? (size_t)(nul - text) : limit;
}

static bool scene_button(struct pit417_ega *screen, unsigned page, int x, int y,
    int right, int bottom, unsigned key, unsigned highlight, unsigned fg, unsigned style,
    const uint8_t *label, size_t length)
{
    if (key) {
        if (screen->button_count == sizeof screen->buttons / sizeof screen->buttons[0])
            return false;
        struct ega_button *hit = &screen->buttons[screen->button_count++];
        hit->left = x;
        hit->top = y;
        hit->right = right;
        hit->bottom = bottom;
        hit->key = key;
    }
    button(screen, page, x, y, right, bottom, key, highlight, fg, style, label, length);
    return true;
}

bool pit417_ega_layer(struct pit417_ega *screen, bool instructions, unsigned index)
{
    static const uint8_t lengths[] = {
        6, 10, 10, 10, 10, 2, 1, 1, 2, 14, 14, 8, 2, 1, 1, 3, 2,
        9, 11, 11, 12, 12, 10, 15, 10, 10, 10, 1, 1, 9, 11, 15, 8
    };
    /* One plus the length-word offset for commands with an appended string. */
    static const uint8_t trailing[sizeof lengths] = {
        [0x0b] = 6, [0x0c] = 1, [0x11] = 6, [0x12] = 8, [0x13] = 8, [0x17] = 12
    };
    struct ega_data lib = asset(screen, instructions ? INSTRUCTION_SCENES : GAME_SCENES);
    if (lib.size < 2 || index >= 119 || index + 1 >= word(lib.data))
        return false;
    struct ega_data slot = slice(lib, 2 + 6 * index, 12);
    if (!slot.data)
        return false;
    size_t at = dword(slot.data + 2), end = dword(slot.data + 8);
    if (end > lib.size || at > end)
        return false;

    unsigned commands = word(slot.data);
    for (unsigned command = 0; command < commands; ++command) {
        if (at == end)
            return false;
        unsigned op = lib.data[at++];
        if (op >= sizeof lengths || lengths[op] > end - at)
            return false;
        const uint8_t *a = lib.data + at;
        unsigned extra = trailing[op] ? word(a + trailing[op] - 1) : 0;
        at += lengths[op];
        if (extra > end - at || (extra && lib.data[at + extra - 1]))
            return false;
        const uint8_t *text = lib.data + at;
        at += extra;
        unsigned p = a[0] & 3;
        int x = lengths[op] >= 3 ? coord(a + 1) : 0;
        int y = lengths[op] >= 5 ? coord(a + 3) : 0;
        int right = lengths[op] >= 7 ? coord(a + 5) : 0;
        int bottom = lengths[op] >= 9 ? coord(a + 7) : 0;
        switch (op) {
        case 0x00:
            pixel(screen, p, x, y, a[5] & 15);
            break;
        case 0x01: case 0x02: case 0x03: case 0x04:
            rectangle(screen, p, x, y, op == 2 ? x : right, op == 1 ? y : bottom, a[9] & 15, op != 3);
            break;
        case 0x05:
            memset(screen->pixels[p], a[1] & 15, sizeof screen->pixels[p]);
            break;
        case 0x06: case 0x07:
            /* The caller presents the completed software page. */
            break;
        case 0x08: {
            unsigned to = a[1] & 3;
            pit417_ega_copy_page(screen, p, to);
            break;
        }
        case 0x09: case 0x0a: case 0x0e: case 0x10:
            /* These settings are consumed by stock GLF without affecting drawing. */
            break;
        case 0x0b: {
            if (!extra)
                break;
            struct ega_data image = ndf_entry(asset(screen, IMAGE_LIBRARY), (const char *)text);
            if (!draw_picture(screen, p, x, y, image, a[7]))
                return false;
            break;
        }
        case 0x0c:
            if (extra) {
                screen->font = ndf_entry(asset(screen, FONT_LIBRARY), (const char *)text);
                if (!screen->font.size || !font_ready(screen))
                    return false;
            }
            break;
        case 0x0d:
            screen->text_mode = a[0];
            break;
        case 0x0f:
            screen->shadow_fg = a[0];
            screen->shadow_bg = a[1];
            screen->shadow_depth = a[2] < 128 ? a[2] : (int)a[2] - 256;
            break;
        case 0x11:
            put_text(screen, p, x, y, text, extra, a[7], a[8]);
            break;
        case 0x12: case 0x13:
            aligned_text(screen, p, x, y, word(a + 5), op == 0x13,
                text, string_length(text, extra), a[9], a[10]);
            break;
        case 0x14: case 0x15:
            shape(screen, op, p, x, y, right, bottom, word(a + 9), a[11]);
            break;
        case 0x16: case 0x18: case 0x19: case 0x1a:
            shape(screen, op, p, x, y, right, bottom, 0, a[9]);
            break;
        case 0x17:
            if (!scene_button(screen, p, x, y, right, bottom, a[9], a[10], a[13], a[14], text, extra))
                return false;
            break;
        case 0x1b:
            pit417_ega_set_pointer(screen, a[0] != 0);
            break;
        case 0x1c:
            screen->menu = a[0];
            screen->menu_hits = true;
            if (!asset(screen, MENU_LIBRARY).data)
                return false;
            break;
        case 0x1d: case 0x1e: {
            struct ega_data title = menu_row(screen, word(a + (op == 0x1e ? 7 : 5)), false);
            if (!title.data)
                break;
            if (op == 0x1e)
                aligned_text(screen, p, x, y, word(a + 5), false, title.data,
                    string_length(title.data, 55), a[9], a[10]);
            else
                put_text(screen, p, x, y, title.data, 55, a[7], a[8]);
            break;
        }
        case 0x1f: {
            if (!word(a + 11))
                break;
            struct ega_data option = menu_row(screen, a[9], true);
            if (!option.data)
                break;
            const uint8_t *m = option.data;
            if (!scene_button(screen, p, coord(m + 2), coord(m + 4), coord(m + 6), coord(m + 8),
                    m[10], a[10], a[13], word(m + 39), m + 12, 25))
                return false;
            break;
        }
        case 0x20: {
            char name[16];
            snprintf(name, sizeof name, "FACE%02u.PCC", word(a + 5));
            struct ega_data image = ndf_entry(asset(screen, PORTRAIT_LIBRARY), name);
            if (image.data && !draw_picture(screen, p, x, y, image, 0))
                return false;
            break;
        }
        }
    }
    return at == end;
}

bool pit417_ega_scene(struct pit417_ega *screen, bool instructions, unsigned index)
{
    screen->button_count = 0;
    screen->menu_hits = false;
    return pit417_ega_layer(screen, instructions, index);
}

const uint8_t *pit417_ega_pixels(const struct pit417_ega *screen, unsigned page)
{
    return &screen->pixels[page & 3][0][0];
}

void pit417_ega_copy_page(struct pit417_ega *screen, unsigned from, unsigned to)
{
    from &= 3;
    to &= 3;
    if (from != to)
        memcpy(screen->pixels[to], screen->pixels[from], sizeof screen->pixels[from]);
}

void pit417_ega_fill(struct pit417_ega *screen, unsigned page, int x, int y,
    int right, int bottom, unsigned color)
{
    rectangle(screen, page, x, y, right, bottom, color, true);
}

bool pit417_ega_font(struct pit417_ega *screen, const char *name)
{
    screen->font = ndf_entry(asset(screen, FONT_LIBRARY), name);
    return screen->font.size && font_ready(screen);
}

void pit417_ega_label(struct pit417_ega *screen, unsigned page, int x, int y, int width,
    const char *text, unsigned color, unsigned shadow)
{
    screen->shadow_fg = shadow;
    const uint8_t *bytes = (const uint8_t *)text;
    size_t length = strlen(text);
    if (width)
        aligned_text(screen, page, x, y, width, false, bytes, length, color, 255);
    else
        put_text(screen, page, x, y, bytes, length, color, 255);
}

void pit417_ega_panel(struct pit417_ega *screen, int x, int y, int right, int bottom, unsigned style)
{
    shape(screen, 0x18, 1, x, y, right, bottom, 0, style);
}

bool pit417_ega_image(struct pit417_ega *screen, unsigned page, int x, int y, const char *name)
{
    struct ega_data image = ndf_entry(asset(screen, IMAGE_LIBRARY), name);
    return draw_picture(screen, page, x, y, image, 0);
}

static bool load_pointer_picture(struct ega_data images, const char *name, pit417_ega_pointer_pixels pixels)
{
    struct ega_picture picture = {0};
    if (!decode_picture(&picture, ndf_entry(images, name)))
        return false;
    bool ok = picture.width == PIT417_EGA_POINTER_WIDTH && picture.height == PIT417_EGA_POINTER_HEIGHT;
    if (ok)
        memcpy(pixels, picture.pixels, sizeof(pit417_ega_pointer_pixels));
    free(picture.pixels);
    return ok;
}

bool pit417_ega_load_pointer(struct pit417_ega *screen, struct pit417_ega_pointer *pointer)
{
    struct ega_data images = asset(screen, IMAGE_LIBRARY);
    return load_pointer_picture(images, "ARROW7M.PCC", pointer->mask)
        && load_pointer_picture(images, "ARROW7X.PCC", pointer->ink);
}

void pit417_ega_set_pointer(struct pit417_ega *screen, bool visible)
{
    screen->pointer_hidden = !visible;
}

bool pit417_ega_pointer_visible(const struct pit417_ega *screen)
{
    return !screen->pointer_hidden;
}

void pit417_ega_overlay_pointer(struct pit417_ega *screen, const struct pit417_ega_pointer *pointer,
    int x, int y, pit417_ega_pointer_pixels background)
{
    if ((unsigned)x >= PIT417_EGA_WIDTH || (unsigned)y >= PIT417_EGA_HEIGHT)
        return;
    int width = smaller(PIT417_EGA_POINTER_WIDTH, PIT417_EGA_WIDTH - x);
    int height = smaller(PIT417_EGA_POINTER_HEIGHT, PIT417_EGA_HEIGHT - y);
    for (int row = 0; row < height; ++row) {
        uint8_t *pixels = &screen->pixels[1][y + row][x];
        memcpy(background[row], pixels, (size_t)width);
        for (int col = 0; col < width; ++col)
            pixels[col] = (pixels[col] & pointer->mask[row][col]) | pointer->ink[row][col];
    }
}

void pit417_ega_restore_pointer(struct pit417_ega *screen, int x, int y, pit417_ega_pointer_pixels background)
{
    if ((unsigned)x >= PIT417_EGA_WIDTH || (unsigned)y >= PIT417_EGA_HEIGHT)
        return;
    int width = smaller(PIT417_EGA_POINTER_WIDTH, PIT417_EGA_WIDTH - x);
    int height = smaller(PIT417_EGA_POINTER_HEIGHT, PIT417_EGA_HEIGHT - y);
    for (int row = 0; row < height; ++row)
        memcpy(&screen->pixels[1][y + row][x], background[row], (size_t)width);
}

bool pit417_ega_button(struct pit417_ega *screen, unsigned page, int x, int y, int right, int bottom,
    unsigned key, unsigned color, unsigned style, const char *label)
{
    return scene_button(screen, page, x, y, right, bottom, key, 14, color, style,
        (const uint8_t *)label, strlen(label));
}

bool pit417_ega_art(struct pit417_ega *screen, enum pit417_ega_library library, int x, int y, const char *name,
    unsigned operation)
{
    static const enum ega_asset assets[] = {IMAGE_LIBRARY, CARD_LIBRARY, REEL_LIBRARY};
    struct ega_data image = ndf_entry(asset(screen, assets[library]), name);
    return draw_picture(screen, 1, x, y, image, operation);
}

struct pit417_ega_saved {
    uint8_t pixels[PIT417_EGA_HEIGHT][PIT417_EGA_WIDTH];
    struct ega_data font;
    unsigned menu, text_mode, shadow_fg, shadow_bg;
    int shadow_depth;
    bool pointer_hidden, menu_hits;
    struct ega_button buttons[32];
    unsigned button_count;
};

struct pit417_ega_saved *pit417_ega_popup(struct pit417_ega *screen, unsigned scene)
{
    struct pit417_ega_saved *saved = malloc(sizeof *saved);
    if (!saved)
        return NULL;
    memcpy(saved->pixels, screen->pixels[1], sizeof saved->pixels);
    saved->font = screen->font;
    saved->menu = screen->menu;
    saved->text_mode = screen->text_mode;
    saved->shadow_fg = screen->shadow_fg;
    saved->shadow_bg = screen->shadow_bg;
    saved->shadow_depth = screen->shadow_depth;
    saved->pointer_hidden = screen->pointer_hidden;
    saved->menu_hits = screen->menu_hits;
    saved->button_count = screen->button_count;
    memcpy(saved->buttons, screen->buttons, sizeof saved->buttons);

    /* The operator dialogs draw on page zero in the original GLF. */
    pit417_ega_copy_page(screen, 1, 0);
    if (!pit417_ega_scene(screen, false, scene)) {
        pit417_ega_close_popup(screen, saved);
        return NULL;
    }
    pit417_ega_copy_page(screen, 0, 1);
    return saved;
}

void pit417_ega_close_popup(struct pit417_ega *screen, struct pit417_ega_saved *saved)
{
    if (!saved)
        return;
    if (screen) {
        memcpy(screen->pixels[1], saved->pixels, sizeof saved->pixels);
        screen->font = saved->font;
        screen->menu = saved->menu;
        screen->text_mode = saved->text_mode;
        screen->shadow_fg = saved->shadow_fg;
        screen->shadow_bg = saved->shadow_bg;
        screen->shadow_depth = saved->shadow_depth;
        screen->pointer_hidden = saved->pointer_hidden;
        screen->menu_hits = saved->menu_hits;
        screen->button_count = saved->button_count;
        memcpy(screen->buttons, saved->buttons, sizeof saved->buttons);
    }
    free(saved);
}

void pit417_ega_clock(struct pit417_ega *screen, unsigned minutes)
{
    struct ega_data font = screen->font;
    unsigned mode = screen->text_mode, shadow_fg = screen->shadow_fg, shadow_bg = screen->shadow_bg;
    int depth = screen->shadow_depth;
    if (pit417_ega_font(screen, "MENU9.FNT")) {
        char label[18];
        snprintf(label, sizeof label, "%3u Mins", minutes > 999 ? 999 : minutes);
        screen->text_mode = 1;
        screen->shadow_depth = 2;
        screen->shadow_bg = 255;
        rectangle(screen, 1, 449, 188, 505, 197, 4, true);
        pit417_ega_label(screen, 1, 449, 188, 0, label, 15, 8);
    }
    screen->font = font;
    screen->text_mode = mode;
    screen->shadow_fg = shadow_fg;
    screen->shadow_bg = shadow_bg;
    screen->shadow_depth = depth;
}

void pit417_ega_set_menu(struct pit417_ega *screen, unsigned menu)
{
    screen->menu = menu;
    screen->menu_hits = false;
}

void pit417_ega_portrait(struct pit417_ega *screen, int x, int y, unsigned id)
{
    char name[16];
    snprintf(name, sizeof name, "FACE%02u.PCC", id);
    struct ega_data portrait = ndf_entry(asset(screen, PORTRAIT_LIBRARY), name);
    draw_picture(screen, 1, x, y, portrait, 0);
}

void pit417_ega_hero(struct pit417_ega *screen, int x, int y, bool armored, bool healthy)
{
    char name[16];
    snprintf(name, sizeof name, "HERO%u.PCC", (armored ? 3u : 1u) + !healthy);
    pit417_ega_image(screen, 1, x, y, name);
}

void pit417_ega_sprite(struct pit417_ega *screen, int x, int y, bool missile, unsigned id, unsigned cell)
{
    struct ega_data library = asset(screen, missile ? MISSILE_LIBRARY : ACTOR_LIBRARY);
    if (library.size < 10 || word(library.data + 6) != 400 || id >= word(library.data + 8))
        return;
    struct ega_data entry = slice(library, 10 + 23 * id, 23);
    if (!entry.data)
        return;
    struct ega_data frames = slice(library, dword(entry.data + 17), dword(entry.data + 13));
    enum { FRAME_SIZE = 248, WIDTH = 20, HEIGHT = 10, PLANE = 30 };
    if (cell >= frames.size / FRAME_SIZE)
        return;
    const uint8_t *frame = frames.data + FRAME_SIZE * cell;
    if (word(frame) != WIDTH || word(frame + 2) != HEIGHT)
        return;

    for (int dy = 0; dy < HEIGHT; ++dy) {
        for (int dx = 0; dx < WIDTH; ++dx) {
            if ((unsigned)(x + dx) >= PIT417_EGA_WIDTH || (unsigned)(y + dy) >= PIT417_EGA_HEIGHT)
                continue;
            uint8_t *pixel = &screen->pixels[1][y + dy][x + dx];
            unsigned bit = 128u >> (dx % 8);
            for (unsigned plane = 0; plane < 4; ++plane) {
                size_t off = 4 + PLANE * plane + 3 * dy + dx / 8;
                if (!(frame[off] & bit))
                    *pixel &= (uint8_t)~(1u << plane);
                if (frame[off + 4 * PLANE] & bit)
                    *pixel |= (uint8_t)(1u << plane);
            }
        }
    }
}

void pit417_ega_restore(struct pit417_ega *screen, unsigned page, int x, int y, int width, int height)
{
    if ((page & 3) == 1 || x < 0 || y < 0 || width <= 0 || height <= 0
            || width > PIT417_EGA_WIDTH - x || height > PIT417_EGA_HEIGHT - y)
        return;
    for (int row = y; row < y + height; ++row)
        memcpy(&screen->pixels[1][row][x], &screen->pixels[page & 3][row][x], (size_t)width);
}

void pit417_ega_option_label(struct pit417_ega *screen, unsigned index, const char *label)
{
    struct ega_data option = menu_row(screen, index, true);
    if (!option.data)
        return;
    const uint8_t *m = option.data;
    button(screen, 1, coord(m + 2), coord(m + 4), coord(m + 6), coord(m + 8), m[10], 14, 15,
        word(m + 39), (const uint8_t *)label, strlen(label));
}

void pit417_ega_keypad(struct pit417_ega *screen)
{
    /* Number-pad directions around the centre mark in the Arena controls. */
    static const struct {
        int dx, dy;
        unsigned key;
    } directions[] = {
        {-1, -1, '7'}, {0, -1, '8'}, {1, -1, '9'}, {-1, 0, '4'},
        {1, 0, '6'}, {-1, 1, '1'}, {0, 1, '2'}, {1, 1, '3'}
    };
    pit417_ega_font(screen, "MENU9.FNT");
    for (unsigned i = 0; i < sizeof directions / sizeof directions[0]; ++i) {
        int dx = directions[i].dx, dy = directions[i].dy;
        int x = 239 + 16 * dx, y = 158 + 8 * dy;
        for (int step = 2; step < 6; ++step) {
            pixel(screen, 1, 239 + 2 * dx * step, 158 + dy * step, 14);
            pixel(screen, 1, 240 + 2 * dx * step, 159 + dy * step, 8);
        }
        pixel(screen, 1, 239 + 8 * dx - 2 * dy, 158 + 4 * dy + dx, 14);
        pixel(screen, 1, 239 + 8 * dx + 2 * dy, 158 + 4 * dy - dx, 14);
        char label[2];
        label[0] = (char)directions[i].key;
        label[1] = '\0';
        pit417_ega_label(screen, 1, x - 3, y - 3, 0, label, 14, 8);
    }
    pit417_ega_button(screen, 1, 269, 153, 425, 164, 'C', 15, 4, "CANCEL");
}

void pit417_ega_arrows(struct pit417_ega *screen, int left, int upper, int lower)
{
    static const char arrow[][11] = {
        "    +#    ", "   +**#   ", "  +****#  ", " +******# ", "+********#",
        "###****   ", "  +****#  ", "  +****#  ", "  ######  "
    };
    for (int y = 0; y < 9; ++y) {
        for (int x = 0; x < 10; ++x) {
            char c = arrow[y][x];
            if (c == ' ')
                continue;
            unsigned color = c == '+' ? 6 : c == '*' ? 14 : 8;
            pixel(screen, 1, left + x, upper + y, color);
            pixel(screen, 1, left + x, lower - y, color);
        }
    }
    rectangle(screen, 1, left + 7, lower - 5, left + 9, lower - 5, 8, true);
}

void pit417_ega_option(struct pit417_ega *screen, unsigned index, unsigned color)
{
    struct ega_data option = menu_row(screen, index, true);
    if (!option.data)
        return;
    const uint8_t *m = option.data;
    scene_button(screen, 1, coord(m + 2), coord(m + 4), coord(m + 6), coord(m + 8),
        m[10], 14, color, word(m + 39), m + 12, 25);
}

int pit417_ega_text_width(struct pit417_ega *screen, const char *text, size_t length)
{
    return font_ready(screen) ? text_width(screen, (const uint8_t *)text, length) : 0;
}

int pit417_ega_click(struct pit417_ega *screen, int x, int y)
{
    if (screen->pointer_hidden)
        return 0;
    for (unsigned i = screen->button_count; i > 0; --i) {
        const struct ega_button *button = &screen->buttons[i - 1];
        if (x >= button->left && x <= button->right && y >= button->top && y <= button->bottom)
            return button->key;
    }
    if (screen->menu_hits) {
        for (unsigned i = 0;; ++i) {
            struct ega_data option = menu_row(screen, i, true);
            if (!option.data)
                break;
            const uint8_t *m = option.data;
            if (m[10] && x >= coord(m + 2) && y >= coord(m + 4)
                    && x <= coord(m + 6) && y <= coord(m + 8))
                return m[10];
        }
    }
    return 0;
}
