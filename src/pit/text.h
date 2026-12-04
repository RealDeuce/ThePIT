#ifndef PIT417_TEXT_H
#define PIT417_TEXT_H

#include <stdbool.h>
#include <stdio.h>
#include <stdint.h>

#define PIT417_ROWS 25
#define PIT417_COLUMNS 80

struct pit417_cell {
    uint8_t character, attribute;
};

struct pit417_action {
    uint16_t selection, key;
    char label[26];
};

struct pit417_text {
    FILE *resources[3];
    FILE *menus;
    struct pit417_cell pages[5][PIT417_ROWS][PIT417_COLUMNS];
    char menu_rows[7][58];
    struct pit417_action actions[30];
    unsigned row_count, action_count;
    int menu_type;
    bool monochrome, operator_view, local_only;
    int cursor_row, cursor_column;
};

static inline bool pit417_text_visible(const struct pit417_text *screen)
{
    return !screen->local_only || screen->operator_view;
}

bool pit417_text_open(struct pit417_text *text);
void pit417_text_close(struct pit417_text *text);
void pit417_text_clear(struct pit417_text *text);
void pit417_text_write(struct pit417_text *text, int page, int row, int column,
    const char *string, int width, bool center, uint8_t attr);
void pit417_text_hotkey(struct pit417_text *text, int page, int row, int column,
    char key, uint8_t key_attr, const char *label, uint8_t label_attr);
void pit417_text_menu_title(struct pit417_text *text, const char *title);
void pit417_text_copy(struct pit417_text *text, int source, int destination,
    int top, int left, int bottom, int right);
void pit417_text_box(struct pit417_text *text, int page, int top, int left, int bottom, int right,
    unsigned style, bool shaded, uint8_t attr);
bool pit417_scene(struct pit417_text *text, bool instructions, unsigned scene);
/* The caller owns the TLF stream. */
bool pit417_tlf_scene(struct pit417_text *text, FILE *file, unsigned scene);
bool pit417_menu_load(struct pit417_text *text, unsigned menu);
unsigned pit417_menu_selection(const struct pit417_text *text, unsigned key);

#endif
