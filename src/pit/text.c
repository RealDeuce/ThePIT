#include <string.h>

#include "packedio.h"
#include "data.h"
#include "text.h"

enum { TLF_SCENES = 120, MNU_ENTRIES = 100 };

static bool read_bytes(FILE *file, void *bytes, size_t size)
{
    return fread(bytes, 1, size, file) == size;
}

static bool read_entry(FILE *file, unsigned limit, unsigned index, char entry[6])
{
    char count_field[2];
    if (fseek(file, 0, SEEK_SET) != 0 || !read_bytes(file, count_field, sizeof count_field))
        return false;
    unsigned count = read_le16(count_field);
    return count <= limit && index < count
        && fseek(file, 2 + 6L * index, SEEK_SET) == 0 && read_bytes(file, entry, 6);
}

bool pit417_text_open(struct pit417_text *text)
{
    memset(text, 0, sizeof *text);
    text->resources[0] = pit417_open(NULL, "PIT.TLF", "rb");
    text->resources[1] = pit417_open(NULL, "PIT.RLF", "rb");
    text->resources[2] = pit417_open(NULL, "INSTRUCT.TLF", "rb");
    text->menus = pit417_open(NULL, "PIT.MNU", "rb");
    if (!text->resources[0] || !text->resources[1] || !text->resources[2] || !text->menus) {
        pit417_text_close(text);
        return false;
    }
    pit417_text_clear(text);
    return true;
}

void pit417_text_close(struct pit417_text *text)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (text->resources[i])
            fclose(text->resources[i]);
        text->resources[i] = NULL;
    }
    if (text->menus)
        fclose(text->menus);
    text->menus = NULL;
}

bool pit417_menu_load(struct pit417_text *text, unsigned menu)
{
    char entry[6], action[41];
    FILE *file = text->menus;
    if (!read_entry(file, MNU_ENTRIES, menu, entry))
        return false;
    uint32_t offset = read_le32(entry);
    unsigned rows = (unsigned char)entry[4], actions = (unsigned char)entry[5];
    if (offset < 602 || offset > INT32_MAX || rows > 7 || actions > 30
        || fseek(file, offset, SEEK_SET) != 0)
        return false;
    for (unsigned i = 0; i < rows; ++i) {
        if (!read_bytes(file, text->menu_rows[i], 57))
            return false;
        text->menu_rows[i][57] = '\0';
    }
    for (unsigned i = 0; i < actions; ++i) {
        if (!read_bytes(file, action, sizeof action))
            return false;
        text->actions[i].selection = read_le16(action);
        text->actions[i].key = read_le16(action + 10);
        memcpy(text->actions[i].label, action + 12, 25);
        text->actions[i].label[25] = '\0';
    }
    text->row_count = rows;
    text->action_count = actions;
    return true;
}

unsigned pit417_menu_selection(const struct pit417_text *text, unsigned key)
{
    for (unsigned i = 0; i < text->action_count; ++i) {
        if (key == text->actions[i].key)
            return text->actions[i].selection;
    }
    return 0;
}

static void put_cell(struct pit417_text *text, int page, int row, int column, int ch, uint8_t attr)
{
    if (row < 1 || row > PIT417_ROWS || column < 1 || column > PIT417_COLUMNS)
        return;
    if (page < 0)
        page = 0;
    if (page > 4)
        return;
    struct pit417_cell *cell = &text->pages[page][row - 1][column - 1];
    if (ch >= 0)
        cell->character = (uint8_t)ch;
    cell->attribute = attr;
}

static void fill(struct pit417_text *text, int page, int top, int left, int bottom, int right,
    int ch, uint8_t attr)
{
    if (top < 1)
        top = 1;
    if (left < 1)
        left = 1;
    if (bottom > PIT417_ROWS)
        bottom = PIT417_ROWS;
    if (right > PIT417_COLUMNS)
        right = PIT417_COLUMNS;
    for (int row = top; row <= bottom; ++row) {
        for (int col = left; col <= right; ++col)
            put_cell(text, page, row, col, ch, attr);
    }
}

void pit417_text_clear(struct pit417_text *text)
{
    for (int page = 0; page < 5; ++page)
        fill(text, page, 1, 1, PIT417_ROWS, PIT417_COLUMNS, ' ', 7);
}

void pit417_text_write(struct pit417_text *text, int page, int row, int column,
    const char *string, int width, bool center, uint8_t attr)
{
    int length = (int)strlen(string);
    int lead = center && width > length ? (width - length) / 2 : 0;
    if (width > length)
        fill(text, page, row, column, row, column + width - 1, ' ', attr);
    for (int i = 0; i < length; ++i)
        put_cell(text, page, row, column + lead + i, (unsigned char)string[i], attr);
}

void pit417_text_copy(struct pit417_text *text, int source, int destination,
    int top, int left, int bottom, int right)
{
    if (destination < 0)
        destination = 0;
    if (source < 0 || source > 4 || destination > 4 || source == destination
        || top < 1 || left < 1 || bottom > PIT417_ROWS || right > PIT417_COLUMNS
        || top > bottom || left > right)
        return;
    for (int row = top - 1; row < bottom; ++row)
        memcpy(text->pages[destination][row] + left - 1, text->pages[source][row] + left - 1,
            (right - left + 1) * sizeof(struct pit417_cell));
}

static void shadow(struct pit417_text *text, int page, int top, int left, int bottom, int right)
{
    fill(text, page, bottom + 1, left + 2, bottom + 1, right, -1, 8);
    fill(text, page, top + 1, right + 1, bottom + 1, right + 2, -1, 8);
}

void pit417_text_box(struct pit417_text *text, int page, int top, int left, int bottom, int right,
    unsigned style, bool shaded, uint8_t attr)
{
    static const uint8_t glyph[4][3][3] = {
        {{0xda, 0xc4, 0xbf}, {0xb3, ' ', 0xb3}, {0xc0, 0xc4, 0xd9}},
        {{0xc9, 0xcd, 0xbb}, {0xba, ' ', 0xba}, {0xc8, 0xcd, 0xbc}},
        {{0xdb, 0xdf, 0xdb}, {0xdd, ' ', 0xde}, {0xdb, 0xdc, 0xdb}},
        {{0xdb, 0xdf, 0xdb}, {0xdb, ' ', 0xdb}, {0xdb, 0xdc, 0xdb}},
    };
    if (style > 3 || top < 1 || left < 1 || bottom > PIT417_ROWS || right > PIT417_COLUMNS
        || top > bottom || left > right)
        return;
    for (int row = top; row <= bottom; ++row) {
        int y = row == top ? 0 : row == bottom ? 2 : 1;
        for (int col = left; col <= right; ++col) {
            int x = col == left ? 0 : col == right ? 2 : 1;
            put_cell(text, page, row, col, glyph[style][y][x], attr);
        }
    }
    if (shaded)
        shadow(text, page, top, left, bottom, right);
}

void pit417_text_hotkey(struct pit417_text *text, int page, int row, int column,
    char key, uint8_t key_attr, const char *label, uint8_t label_attr)
{
    char button[4] = "< >";
    button[1] = key;
    pit417_text_write(text, page, row, column, button, 0, false, key_attr);
    if (*label == key) {
        ++label;
    } else {
        put_cell(text, page, row, column + 3, ' ', label_attr);
        ++column;
    }
    pit417_text_write(text, page, row, column + 3, label, 0, false, label_attr);
}

void pit417_text_menu_title(struct pit417_text *text, const char *title)
{
    fill(text, 1, 15, 1, 15, PIT417_COLUMNS, 0xfe, 27);
    char label[PIT417_COLUMNS + 1];
    snprintf(label, sizeof label, "[ %s ]", title);
    int column = (PIT417_COLUMNS - (int)strlen(label)) / 2;
    pit417_text_write(text, 1, 15, column, label, 0, false, 27);
    pit417_text_write(text, 1, 15, column + 2, title, 0, false, 31);
}

bool pit417_scene(struct pit417_text *text, bool instructions, unsigned scene)
{
    FILE *file = text->resources[instructions ? 2 : text->menu_type == 1 ? 1 : 0];
    return pit417_tlf_scene(text, file, scene);
}

bool pit417_tlf_scene(struct pit417_text *text, FILE *file, unsigned scene)
{
    static const uint8_t sizes[] = {11, 13, 11, 7, 2, 10, 2, 2, 7, 10, 10, 10, 10, 1, 10, 10, 10};
    char entry[6];
    if (!read_entry(file, TLF_SCENES, scene, entry))
        return false;
    uint32_t offset = read_le32(entry + 2);
    unsigned commands = read_le16(entry);
    if (offset < 2 + 6 * (scene + 1) || offset > INT32_MAX || commands > INT16_MAX
        || fseek(file, offset, SEEK_SET) != 0)
        return false;

    for (unsigned i = 0; i < commands; ++i) {
        int op = fgetc(file);
        char arg[13] = {0}, string[256];
        if (op < 0 || (unsigned)op >= sizeof sizes || !read_bytes(file, arg, sizes[op]))
            return false;

        int page = (int8_t)arg[0];
        int row = (int16_t)read_le16(arg + 1), col = (int16_t)read_le16(arg + 3);
        int arg5 = (int16_t)read_le16(arg + 5), arg7 = (int16_t)read_le16(arg + 7);
        uint8_t attr = arg[9];
        if (op >= 9 && op <= 12) {
            if (arg7 < 1 || (size_t)arg7 >= sizeof string || !read_bytes(file, string, arg7))
                return false;
            for (int j = 0; j < arg7; ++j)
                string[j] ^= 0xa0;
            if (string[arg7 - 1] != '\0')
                return false;
        }

        switch (op) {
        case 0:
            fill(text, page, row, col, arg5, arg7, (uint8_t)arg[9], arg[10]);
            break;
        case 1:
            pit417_text_box(text, page, row, col, arg5, arg7, (uint8_t)arg[11], arg[12] != 0, arg[10]);
            break;
        case 2:
            shadow(text, page, row, col, arg5, arg7);
            break;
        case 3:
            row = (int16_t)read_le16(arg);
            fill(text, 0, row, (int16_t)read_le16(arg + 2),
                row + (int16_t)read_le16(arg + 4) - 1, PIT417_COLUMNS, ' ', arg[6]);
            break;
        case 4:
            fill(text, page, 1, 1, PIT417_ROWS, PIT417_COLUMNS, ' ', 7);
            break;
        case 5:
            pit417_text_copy(text, page, (int8_t)arg[1], (int16_t)read_le16(arg + 2),
                (int16_t)read_le16(arg + 4), (int16_t)read_le16(arg + 6),
                (int16_t)read_le16(arg + 8));
            break;
        case 8:
            if (arg[5])
                put_cell(text, page, row, col, (uint8_t)arg[5], arg[6]);
            break;
        case 9: case 10: case 11:
            pit417_text_write(text, page, row, col, string, op == 9 ? 0 : arg5, op == 10, attr);
            break;
        case 12:
            pit417_text_hotkey(text, page, row, col, arg[5], arg[6], string, attr);
            break;
        case 13:
            if (!pit417_menu_load(text, (uint8_t)arg[0]))
                return false;
            break;
        case 14: case 15:
            if ((unsigned)arg7 >= text->row_count)
                return false;
            pit417_text_write(text, page, row, col, text->menu_rows[arg7],
                op == 14 ? 0 : arg5, op == 15, attr);
            break;
        case 16:
            if (arg7 < 1 || (unsigned)arg7 > text->action_count)
                return false;
            const struct pit417_action *action = &text->actions[arg7 - 1];
            pit417_text_hotkey(text, page, row, col, (char)action->key, arg[6], action->label, attr);
            break;
        default:
            break;
        }
    }
    return true;
}
