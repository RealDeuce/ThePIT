#include <stdio.h>

#include "ega.h"

/* Draw a filled rectangle and an outline on page 1, then copy it to page 2. */
static const unsigned char scene[] = {
    2, 0, 3, 0, 14, 0, 0, 0, 0, 0, 39, 0, 0, 0,
    4, 1, 2, 0, 2, 0, 12, 0, 12, 0, 4,
    0x1a, 1, 2, 0, 2, 0, 12, 0, 12, 0, 7,
    8, 1, 2
};

static bool write_scene(size_t size)
{
    FILE *file = fopen("PIT.GLF", "wb");
    if (!file)
        return false;
    bool written = fwrite(scene, 1, size, file) == size;
    return fclose(file) == 0 && written;
}

static bool check_picture(struct pit417_ega *screen)
{
    static const unsigned char library[] = {
        'P', 'I', 'T', 'P', 'C', 'X', 0x90, 1, 3, 0,
        'C', 'H', 'E', 'C', 'K', '.', 'P', 'C', 'C', 0, 0, 0, 0,
        132, 0, 0, 0, 79, 0, 0, 0, 0, 0,
        'A', 'R', 'R', 'O', 'W', '7', 'M', '.', 'P', 'C', 'C', 0, 0,
        192, 0, 0, 0, 211, 0, 0, 0, 0, 0,
        'A', 'R', 'R', 'O', 'W', '7', 'X', '.', 'P', 'C', 'C', 0, 0,
        192, 0, 0, 0, 147, 1, 0, 0, 0, 0
    };
    unsigned char pcc[132] = {10, 0, 1, 1};
    pcc[8] = 7;
    pcc[65] = 4;
    pcc[66] = 1;
    pcc[128] = 0x80;
    pcc[129] = 0x40;
    pcc[130] = 0x20;
    pcc[131] = 0x10;
    /* Solid cursor pixel at the left edge, with transparent neighbors. */
    unsigned char mask[192] = {10, 0, 1, 1};
    unsigned char ink[192] = {10, 0, 1, 1};
    mask[8] = ink[8] = 15;
    mask[10] = ink[10] = 7;
    mask[65] = ink[65] = 4;
    mask[66] = ink[66] = 2;
    for (unsigned row = 128; row < sizeof mask; row += 8) {
        for (unsigned col = 0; col < 8; ++col)
            mask[row + col] = 0x7f;
        ink[row + 2] = 0x80;
    }
    FILE *file = fopen("PITPCX.NDF", "wb");
    if (!file)
        return false;
    bool written = fwrite(library, 1, sizeof library, file) == sizeof library
        && fwrite(pcc, 1, sizeof pcc, file) == sizeof pcc
        && fwrite(mask, 1, sizeof mask, file) == sizeof mask
        && fwrite(ink, 1, sizeof ink, file) == sizeof ink;
    if (fclose(file) != 0 || !written)
        return false;

    const uint8_t *pixels = pit417_ega_pixels(screen, 1);
    int offset = 6 * PIT417_EGA_WIDTH + 6;
    return pit417_ega_image(screen, 1, 6, 6, "CHECK.PCC")
        && pixels[offset] == 1 && pixels[offset + 1] == 2
        && pixels[offset + 2] == 4 && pixels[offset + 3] == 8
        && pit417_ega_art(screen, PIT417_EGA_ART, 6, 6, "CHECK.PCC", 3)
        && pixels[offset] == 0 && pixels[offset + 3] == 0
        && pit417_ega_image(screen, 1, -2, 0, "CHECK.PCC")
        && pixels[0] == 4 && pixels[1] == 8;
}

static bool check_pointer(struct pit417_ega *screen)
{
    struct pit417_ega_pointer pointer;
    if (!pit417_ega_load_pointer(screen, &pointer))
        return false;

    int right = PIT417_EGA_WIDTH - 1, bottom = PIT417_EGA_HEIGHT - 1;
    pit417_ega_fill(screen, 1, 0, 0, right, bottom, 4);
    const uint8_t *pixels = pit417_ega_pixels(screen, 1);
    pit417_ega_pointer_pixels background;
    pit417_ega_overlay_pointer(screen, &pointer, 6, 0, background);
    bool ok = pixels[6] == 2 && pixels[7] == 4;
    pit417_ega_restore_pointer(screen, 6, 0, background);
    ok = ok && pixels[6] == 4;

    size_t last = (size_t)bottom * PIT417_EGA_WIDTH + right;
    pit417_ega_overlay_pointer(screen, &pointer, right, bottom, background);
    ok = ok && pixels[last] == 2;
    pit417_ega_restore_pointer(screen, right, bottom, background);
    pit417_ega_overlay_pointer(screen, &pointer, -1, 0, background);
    pit417_ega_restore_pointer(screen, -1, 0, background);
    return ok && pixels[0] == 4 && pixels[last] == 4;
}

int main(void)
{
    if (!write_scene(sizeof scene))
        return 1;
    struct pit417_ega *screen = pit417_ega_create();
    bool ok = screen && pit417_ega_scene(screen, false, 0);
    if (ok) {
        const uint8_t *copy = pit417_ega_pixels(screen, 2);
        ok = copy[2 * PIT417_EGA_WIDTH + 2] == 7
            && copy[6 * PIT417_EGA_WIDTH + 6] == 4
            && copy[6 * PIT417_EGA_WIDTH + 1] == 0
            && !pit417_ega_scene(screen, false, 1)
            && check_picture(screen) && check_pointer(screen);
    }
    pit417_ega_destroy(screen);

    screen = pit417_ega_create();
    ok = ok && screen && write_scene(sizeof scene - 1)
        && !pit417_ega_scene(screen, false, 0);
    pit417_ega_destroy(screen);
    remove("PIT.GLF");
    remove("PITPCX.NDF");
    if (!ok)
        fputs("EGA scene or picture check failed.\n", stderr);
    return ok ? 0 : 1;
}
