#ifndef PIT417_EGA_H
#define PIT417_EGA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PIT417_EGA_WIDTH = 640, PIT417_EGA_HEIGHT = 200, PIT417_EGA_PAGES = 4 };
enum { PIT417_EGA_POINTER_WIDTH = 16, PIT417_EGA_POINTER_HEIGHT = 8 };

typedef uint8_t pit417_ega_pointer_pixels[PIT417_EGA_POINTER_HEIGHT][PIT417_EGA_POINTER_WIDTH];

struct pit417_ega_pointer {
    pit417_ega_pointer_pixels mask, ink;
};

struct pit417_ega;
struct pit417_ega_saved;
struct session;

struct pit417_ega *pit417_ega_create(void);
void pit417_ega_destroy(struct pit417_ega *screen);

/* A new scene replaces the hit map. Layers draw over the current scene. */
bool pit417_ega_scene(struct pit417_ega *screen, bool instructions, unsigned index);
bool pit417_ega_layer(struct pit417_ega *screen, bool instructions, unsigned index);
const uint8_t *pit417_ega_pixels(const struct pit417_ega *screen, unsigned page);
void pit417_ega_copy_page(struct pit417_ega *screen, unsigned from, unsigned to);
void pit417_ega_fill(struct pit417_ega *screen, unsigned page, int x, int y,
    int right, int bottom, unsigned color);
bool pit417_ega_font(struct pit417_ega *screen, const char *name);
void pit417_ega_label(struct pit417_ega *screen, unsigned page, int x, int y, int width,
    const char *text, unsigned color, unsigned shadow);
void pit417_ega_panel(struct pit417_ega *screen, int x, int y, int right, int bottom, unsigned style);
enum pit417_ega_library { PIT417_EGA_ART, PIT417_EGA_CARDS, PIT417_EGA_REELS };
bool pit417_ega_art(struct pit417_ega *screen, enum pit417_ega_library library, int x, int y, const char *name,
    unsigned operation);
struct pit417_ega_saved *pit417_ega_popup(struct pit417_ega *screen, unsigned scene);
void pit417_ega_close_popup(struct pit417_ega *screen, struct pit417_ega_saved *saved);
void pit417_ega_clock(struct pit417_ega *screen, unsigned minutes);
void pit417_ega_set_menu(struct pit417_ega *screen, unsigned menu);
bool pit417_ega_load_pointer(struct pit417_ega *screen, struct pit417_ega_pointer *pointer);
void pit417_ega_set_pointer(struct pit417_ega *screen, bool visible);
bool pit417_ega_pointer_visible(const struct pit417_ega *screen);
void pit417_ega_overlay_pointer(struct pit417_ega *screen, const struct pit417_ega_pointer *pointer,
    int x, int y, pit417_ega_pointer_pixels background);
void pit417_ega_restore_pointer(struct pit417_ega *screen, int x, int y, pit417_ega_pointer_pixels background);
bool pit417_ega_image(struct pit417_ega *screen, unsigned page, int x, int y, const char *name);
bool pit417_ega_button(struct pit417_ega *screen, unsigned page, int x, int y, int right, int bottom,
    unsigned key, unsigned color, unsigned style, const char *label);
void pit417_ega_portrait(struct pit417_ega *screen, int x, int y, unsigned id);
void pit417_ega_hero(struct pit417_ega *screen, int x, int y, bool armored, bool healthy);
void pit417_ega_sprite(struct pit417_ega *screen, int x, int y, bool missile, unsigned id, unsigned cell);
void pit417_ega_restore(struct pit417_ega *screen, unsigned page, int x, int y, int width, int height);
void pit417_ega_option_label(struct pit417_ega *screen, unsigned index, const char *label);
void pit417_ega_keypad(struct pit417_ega *screen);
void pit417_ega_arrows(struct pit417_ega *screen, int left, int upper, int lower);
void pit417_ega_option(struct pit417_ega *screen, unsigned index, unsigned color);
int pit417_ega_text_width(struct pit417_ega *screen, const char *text, size_t length);
int pit417_ega_click(struct pit417_ega *screen, int x, int y);

void pit417_ega_begin(struct session *session);
void pit417_ega_end(struct session *session);
bool pit417_ega_show(struct session *session);
bool pit417_ega_mouse_enabled(const struct session *session);
bool pit417_ega_draw(struct session *session, unsigned scene, bool clear);
void pit417_ega_footer(struct session *session, const char *login);
unsigned pit417_ega_edit(struct session *session, char *text, unsigned limit, bool digits,
    int x, int y, int width, unsigned color, unsigned background);
void pit417_ega_field(struct pit417_ega *screen, int x, int y, int width,
    unsigned background, unsigned color, const char *text);
bool pit417_ega_menu(struct session *session, unsigned scene, const char *message);
void pit417_ega_effect(const struct session *session, unsigned sample);
bool pit417_ega_village(struct pit417_ega *screen, struct session *session, unsigned menu);

#endif
