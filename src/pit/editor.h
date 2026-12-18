#ifndef PIT417_EDITOR_H
#define PIT417_EDITOR_H

#include "OpenDoor.h"
#include "text.h"

enum {
    PIT_EDITOR_PAGE = 1,
    PIT_EDITOR_ESC = 27, PIT_EDITOR_ENTER = 13, PIT_EDITOR_EXT = 0x100,
    PIT_EDITOR_BLUE = (D_BLUE << 4) | L_WHITE,
    PIT_EDITOR_CYAN = (D_CYAN << 4) | L_WHITE,
    PIT_EDITOR_RED = (D_RED << 4) | L_WHITE,
    PIT_EDITOR_YELLOW_ON_RED = (D_RED << 4) | L_YELLOW,
    PIT_EDITOR_YELLOW_ON_BLUE = (D_BLUE << 4) | L_YELLOW,
    PIT_EDITOR_SELECTED = (D_BROWN << 4) | L_YELLOW
};

typedef struct pit417_cell pit417_editor_screen[PIT417_ROWS][PIT417_COLUMNS];

struct pit417_editor {
    struct pit417_text text;
    pit417_editor_screen last;
    FILE *scenes;
};

struct pit417_editor_menu {
    unsigned scene;
    int row, left, right, count;
};

void pit417_editor_init(void);
void pit417_editor_version(struct pit417_editor *app, int row, int col);
void pit417_editor_field(struct pit417_editor *app, int row, int col, int width, const char *label,
    uint8_t attr);
void pit417_editor_center(struct pit417_editor *app, int row, int col, int width, const char *label,
    uint8_t attr);
void pit417_editor_scene(struct pit417_editor *app, unsigned index);
pit417_editor_screen *pit417_editor_save_screen(const struct pit417_editor *app);
void pit417_editor_restore_screen(struct pit417_editor *app, pit417_editor_screen *saved);
int pit417_editor_input(struct pit417_editor *app, int row, int column);
void pit417_editor_select_row(struct pit417_editor *app, int row, int col, int right, uint8_t attr);
int pit417_editor_move(int key, int selected, int count, int page);
int pit417_editor_menu_key(struct pit417_editor *app, const struct pit417_editor_menu *menu, int selected);
int pit417_editor_selection(struct pit417_editor *app, const struct pit417_editor_menu *menu, int current);
int pit417_editor_choose(struct pit417_editor *app, const struct pit417_editor_menu *menu, int current);
int pit417_editor_yes_no(struct pit417_editor *app);
bool pit417_editor_edit_line(struct pit417_editor *app, int row, int col, char *value,
    size_t capacity, int base, uint8_t attr);

#endif
