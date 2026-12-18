#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "version.h"

/* Keep the text attributes from the original editor scene. */
void pit417_editor_version(struct pit417_editor *app, int row, int col)
{
    for (size_t i = 0; i < sizeof PIT_VERSION - 1; ++i)
        app->text.pages[PIT_EDITOR_PAGE][row - 1][col - 1 + i].character = PIT_VERSION[i];
}

void pit417_editor_field(struct pit417_editor *app, int row, int col, int width, const char *label,
    uint8_t attr)
{
    char field[PIT417_COLUMNS + 1];
    snprintf(field, sizeof field, "%.*s", width, label);
    pit417_text_write(&app->text, PIT_EDITOR_PAGE, row, col, field, width, false, attr);
}

void pit417_editor_center(struct pit417_editor *app, int row, int col, int width, const char *label,
    uint8_t attr)
{
    pit417_text_write(&app->text, PIT_EDITOR_PAGE, row, col, label, width, true, attr);
}

void pit417_editor_scene(struct pit417_editor *app, unsigned index)
{
    if (!pit417_tlf_scene(&app->text, app->scenes, index))
        od_exit(1, FALSE);
}

pit417_editor_screen *pit417_editor_save_screen(const struct pit417_editor *app)
{
    pit417_editor_screen *saved = malloc(sizeof *saved);
    if (!saved) {
        od_exit(1, FALSE);
        exit(1);
    }
    memcpy(*saved, app->text.pages[PIT_EDITOR_PAGE], sizeof *saved);
    return saved;
}

void pit417_editor_restore_screen(struct pit417_editor *app, pit417_editor_screen *saved)
{
    memcpy(app->text.pages[PIT_EDITOR_PAGE], *saved, sizeof *saved);
    free(saved);
}

int pit417_editor_input(struct pit417_editor *app, int row, int column)
{
    /* TLF resources and od_puttext both use PC text attributes. */
    for (int y = 0; y < PIT417_ROWS; ++y) {
        struct pit417_cell *display = app->text.pages[PIT_EDITOR_PAGE][y];
        if (memcmp(display, app->last[y], sizeof app->last[y]) != 0) {
            if (!od_puttext(1, y + 1, PIT417_COLUMNS, y + 1, display))
                od_exit(1, FALSE);
            memcpy(app->last[y], display, sizeof app->last[y]);
        }
    }
    od_set_cursor(row, column);

    tODInputEvent event;
    while (od_get_input(&event, OD_NO_TIMEOUT, GETIN_NORMAL)) {
        if (event.EventType == EVENT_CHARACTER)
            return (unsigned char)event.chKeyPress;
        if (event.EventType == EVENT_EXTENDED_KEY)
            return PIT_EDITOR_EXT | (unsigned char)event.chKeyPress;
    }
    return PIT_EDITOR_ESC;
}

void pit417_editor_select_row(struct pit417_editor *app, int row, int col, int right, uint8_t attr)
{
    for (int x = col; x <= right; ++x)
        app->text.pages[PIT_EDITOR_PAGE][row - 1][x - 1].attribute = attr;
}

int pit417_editor_move(int key, int selected, int count, int page)
{
    if (!count)
        return 0;
    switch (key) {
    case PIT_EDITOR_EXT | OD_KEY_UP: return selected == 0 ? count - 1 : selected - 1;
    case PIT_EDITOR_EXT | OD_KEY_DOWN: return selected == count - 1 ? 0 : selected + 1;
    case PIT_EDITOR_EXT | OD_KEY_HOME: return 0;
    case PIT_EDITOR_EXT | OD_KEY_END: return count - 1;
    case PIT_EDITOR_EXT | OD_KEY_PGUP: return selected < page ? 0 : selected - page;
    case PIT_EDITOR_EXT | OD_KEY_PGDN: return selected + page >= count ? count - 1 : selected + page;
    default: return selected;
    }
}

int pit417_editor_menu_key(struct pit417_editor *app, const struct pit417_editor_menu *menu, int selected)
{
    int row = menu->row + selected;
    struct pit417_cell *cells = app->text.pages[PIT_EDITOR_PAGE][row - 1] + menu->left - 1;
    int width = menu->right - menu->left + 1;
    uint8_t previous[PIT417_COLUMNS];
    for (int x = 0; x < width; ++x)
        previous[x] = cells[x].attribute;

    uint8_t highlight = PIT_EDITOR_SELECTED;
    unsigned background = (previous[0] >> 4) & 7;
    if (background == D_CYAN)
        highlight = PIT_EDITOR_RED;
    else if (background == D_RED || background == D_BROWN)
        highlight = PIT_EDITOR_CYAN;
    pit417_editor_select_row(app, row, menu->left, menu->right, highlight);
    int key = pit417_editor_input(app, 25, 80);
    if (key != PIT_EDITOR_ENTER) {
        for (int x = 0; x < width; ++x)
            cells[x].attribute = previous[x];
    }
    return key;
}

int pit417_editor_selection(struct pit417_editor *app, const struct pit417_editor_menu *menu, int current)
{
    int selected = current >= 0 && current < menu->count ? current : 0;
    int key;
    do {
        key = pit417_editor_menu_key(app, menu, selected);
        selected = pit417_editor_move(key, selected, menu->count, menu->count);
    } while (key != PIT_EDITOR_ESC && key != PIT_EDITOR_ENTER);
    return key == PIT_EDITOR_ENTER ? selected : -1;
}

int pit417_editor_choose(struct pit417_editor *app, const struct pit417_editor_menu *menu, int current)
{
    pit417_editor_screen *parent = pit417_editor_save_screen(app);
    pit417_editor_scene(app, menu->scene);
    int selected = pit417_editor_selection(app, menu, current);
    pit417_editor_restore_screen(app, parent);
    return selected;
}

int pit417_editor_yes_no(struct pit417_editor *app)
{
    for (;;) {
        int key = pit417_editor_input(app, 25, 80);
        if (key == 'Y' || key == 'y')
            return 1;
        if (key == 'N' || key == 'n')
            return 0;
        if (key == PIT_EDITOR_ESC)
            return -1;
    }
}

bool pit417_editor_edit_line(struct pit417_editor *app, int row, int col, char *value,
    size_t capacity, int base, uint8_t attr)
{
    char edit[52];
    size_t length = strlen(value);
    if (length > capacity)
        length = capacity;
    size_t cursor = length;
    bool insert = false;
    memcpy(edit, value, length);
    edit[length] = '\0';
    for (;;) {
        pit417_editor_field(app, row, col, (int)capacity, edit, attr);
        int key = pit417_editor_input(app, row, col + (int)cursor);
        if (key == PIT_EDITOR_ESC)
            return false;
        if (key == PIT_EDITOR_ENTER) {
            strcpy(value, edit);
            return true;
        }
        switch (key) {
        case PIT_EDITOR_EXT | OD_KEY_LEFT:
            if (cursor > 0)
                --cursor;
            break;
        case PIT_EDITOR_EXT | OD_KEY_RIGHT:
            if (cursor < length)
                ++cursor;
            break;
        case PIT_EDITOR_EXT | OD_KEY_HOME:
            cursor = 0;
            break;
        case PIT_EDITOR_EXT | OD_KEY_END:
            cursor = length;
            break;
        case PIT_EDITOR_EXT | OD_KEY_INSERT:
            insert = !insert;
            break;
        case 8:
        case 127:
            if (!cursor)
                break;
            --cursor;
            /* Delete the character immediately before the old cursor. */
            /* fall through */
        case PIT_EDITOR_EXT | OD_KEY_DELETE:
            if (cursor < length) {
                memmove(edit + cursor, edit + cursor + 1, length - cursor);
                --length;
            }
            break;
        default:
            if (key < 32 || key >= PIT_EDITOR_EXT || cursor >= capacity
                || (base == 10 && !isdigit(key)) || (base == 16 && !isxdigit(key)))
                break;
            if (insert && length < capacity) {
                memmove(edit + cursor + 1, edit + cursor, length - cursor + 1);
                ++length;
            } else if (cursor == length) {
                edit[++length] = '\0';
            }
            edit[cursor++] = (char)key;
            break;
        }
    }
}

#ifdef ODPLAT_DOS32
static void ODCALL before_exit(void)
#else
static void before_exit(void)
#endif
{
#ifdef ODPLAT_NIX
    /* The pinned SDK restores a placeholder baud before calling this hook. */
    if (od_control.od_force_local && od_control.od_com_method == 0)
        od_control.baud = 0;
#endif
}

void pit417_editor_init(void)
{
#ifdef ODPLAT_NIX
    /* Let OpenDoors choose the window backend and handle terminal fallback. */
    if (getenv("DISPLAY") || getenv("WAYLAND_DISPLAY") || getenv("WAYLAND_SOCKET"))
        setenv("OPENDOORS_LOCAL_DISPLAY", "window", 0);
#endif
    od_control.od_force_local = TRUE;
    od_control.od_nocopyright = TRUE;
    od_control.od_disable_inactivity = TRUE;
    od_control.od_disable |= DIS_NAME_PROMPT | DIS_TIMEOUT;
    od_control.od_before_exit = before_exit;
    od_init();
    od_set_statusline(STATUS_NONE);
    memset(od_control.key_status, 0, sizeof od_control.key_status);
    od_control.key_chat = od_control.key_dosshell = od_control.key_drop2bbs = 0;
    od_control.key_hangup = od_control.key_moretime = od_control.key_lesstime = 0;
}
