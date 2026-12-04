#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "genwrap.h"
#include "packedio.h"
#include "edfiles.h"
#include "audio.h"

enum {
    TITLE = 0x08, GENRE = 0x22, CURRENCY_OFFSET = 0x23, ABBREVIATION = 0x2f,
    SOUND_CARD = 0x33, SOUND_IRQ = 0x34, SOUND_ADDRESS = 0x35,
    SHOP_MELEE = 0x37, PROJECTILE_NAMES = 0x3e, PROJECTILE_SYMBOLS = 0x65,
    PROJECTILE_PRICES = 0x68, SHOP_RANGED = 0x74, SHOP_ARMOR = 0x7b,
    DRINK_NAMES = 0x82, DRINK_PRICES = 0xb6, HEALER = 0xc6, MAGIC_TYPES = 0xc8,
    SHOP_MAGIC = 0x12e, GROUP_NAMES = 0x146, ENEMY_GROUPS = 0x1fa,
    ASSASSINS = 0x3ee, ASSASSIN_PRICES = 0x3f6, STARTING_MONEY = 0x406,
    PLAYER_HIT = 0x40a, ENEMY_HIT = 0x40c, GROUP_COUNT = 12,
    NAME_WIDTH = 18, VISIBLE = 10
};

enum definition {
    DEF_ARMOR, DEF_FACE, DEF_WEAPON, DEF_ICON, DEF_MAGIC, DEF_MISSILE, DEF_SOUND, DEF_COUNT
};

struct definition_table {
    char *data;
    unsigned count;
};

static const struct {
    const char *name;
    unsigned width, label_width;
} definitions[] = {
    {"ARMOR.DFX", 27, 11}, {"GFXFACE.DFX", 19, 19}, {"WEAPON.DFX", 27, 11},
    {"ICON.DFX", 21, 20}, {"MAGIC.DFX", 31, 29}, {"MSLTYPE.DFX", 21, 21}, {"SOUNDFX.DFX", 17, 17}
};

static const unsigned catalog_size[] = {
    PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE, PIT417_MAGIC_SIZE, PIT417_ENEMY_SIZE
};
static const unsigned catalog_count[] = {250, 250, 250, PIT417_MAGIC_ITEMS, 500};

struct game_editor {
    struct pit417_editor ui;
    struct definition_table defs[DEF_COUNT];
    char *game, *original;
    size_t size;
    uint32_t tables[PIT417_CATALOG_COUNT];
    unsigned current[PIT417_CATALOG_COUNT];
    char name[PIT_EDITOR_FILENAME_SIZE];
};

static const struct pit417_editor_menu main_menu = {2, 7, 7, 31, 12};

static void field(struct game_editor *app, int row, int col, int width, const char *value, uint8_t color)
{
    pit417_editor_field(&app->ui, row, col, width, value, color);
}

static void scene(struct game_editor *app, unsigned number)
{
    pit417_editor_scene(&app->ui, number);
}

static int key(struct game_editor *app)
{
    return pit417_editor_input(&app->ui, 25, 80);
}

static void background(struct game_editor *app)
{
    scene(app, 1);
    app->ui.text.pages[PIT_EDITOR_PAGE][24][19].character = '8';
}

static void notice(struct game_editor *app, const char *line)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, 10);
    for (int row = 11; row <= 14; ++row)
        field(app, row, 24, 33, row == 12 ? line : "", PIT_EDITOR_RED);
    field(app, 16, 24, 33, "        <Press Any Key>", PIT_EDITOR_RED);
    key(app);
    pit417_editor_restore_screen(&app->ui, back);
}

static bool read_definitions(struct game_editor *app)
{
    FILE *file = pit417_open(NULL, "PITEDIT.DFX", "rb");
    if (!file)
        return false;
    char header[10];
    bool ok = fread(header, 1, sizeof header, file) == sizeof header
        && !memcmp(header, "PITEDT", 6) && read_le16(header + 6) == 400
        && read_le16(header + 8) <= 100 && fseek(file, 0, SEEK_END) == 0;
    long size = ok ? ftell(file) : 0;
    ok = ok && size >= 2310;
    for (unsigned i = 0; ok && i < read_le16(header + 8); ++i) {
        char entry[23];
        ok = fseek(file, 10 + 23L * i, SEEK_SET) == 0 && fread(entry, 1, sizeof entry, file) == sizeof entry;
        if (!ok)
            break;
        for (unsigned d = 0; d < DEF_COUNT; ++d) {
            if (strncmp(entry, definitions[d].name, 13) != 0)
                continue;
            uint32_t length = read_le32(entry + 13), offset = read_le32(entry + 17);
            unsigned width = definitions[d].width;
            ok = !app->defs[d].data && length && length % width == 0 && length / width <= 256
                && offset >= 2310 && offset <= (unsigned long)size && length <= (unsigned long)size - offset;
            if (ok) {
                app->defs[d].data = malloc(length);
                ok = app->defs[d].data && fseek(file, offset, SEEK_SET) == 0
                    && fread(app->defs[d].data, 1, length, file) == length;
                app->defs[d].count = length / width;
            }
            break;
        }
    }
    for (unsigned d = 0; d < DEF_COUNT; ++d)
        ok = ok && app->defs[d].data != NULL;
    return fclose(file) == 0 && ok;
}

static const char *definition_row(const struct game_editor *app, enum definition type, unsigned index)
{
    if (index >= app->defs[type].count)
        return NULL;
    return app->defs[type].data + definitions[type].width * index;
}

static void decode_label(char *label, const char *data, unsigned width)
{
    unsigned length = 0;
    while (length < width && (uint8_t)data[length] != 0xa0) {
        label[length] = (char)((uint8_t)data[length] ^ 0xa0);
        ++length;
    }
    while (length && label[length - 1] == ' ')
        --length;
    label[length] = '\0';
}

static void definition_name(const struct game_editor *app, enum definition type, unsigned index,
    char text[32])
{
    const char *record = definition_row(app, type, index);
    if (record)
        decode_label(text, record, definitions[type].label_width);
    else
        snprintf(text, 32, "Index %u", index);
}

static char *record_at(const struct game_editor *app, enum pit417_catalog kind, unsigned id)
{
    return id < catalog_count[kind] ? app->game + app->tables[kind] + id * catalog_size[kind] : NULL;
}

static const char *catalog_name(const struct game_editor *app, enum pit417_catalog kind, unsigned index)
{
    const char *record = record_at(app, kind, index);
    return record && *record ? record : "<Empty Slot>";
}

static const char *group_name(const struct game_editor *app, unsigned group)
{
    return group > 0 && group <= GROUP_COUNT ? app->game + GROUP_NAMES + (group - 1) * 15 : "NONE";
}

static bool load_game(struct game_editor *app, const char *name)
{
    struct pit417_game game;
    const char *error;
    if (!pit417_load_game(&game, name, &error)) {
        notice(app, error);
        return false;
    }
    long size = ftell(game.file);
    char *bytes = size > 0 && size <= INT32_MAX ? malloc((size_t)size) : NULL;
    char *original = bytes ? malloc((size_t)size) : NULL;
    bool ok = original && fseek(game.file, 0, SEEK_SET) == 0
        && fread(bytes, 1, (size_t)size, game.file) == (size_t)size;
    if (fclose(game.file) != 0)
        ok = false;
    if (!ok) {
        free(bytes);
        free(original);
        notice(app, "Cannot read game file.");
        return false;
    }
    free(app->game);
    free(app->original);
    memcpy(original, bytes, (size_t)size);
    app->game = bytes;
    app->original = original;
    app->size = (size_t)size;
    memcpy(app->tables, game.table_offsets, sizeof app->tables);
    memset(app->current, 0, sizeof app->current);
    strcpy(app->name, name);
    return true;
}

static bool game_dirty(const struct game_editor *app)
{
    return app->game && memcmp(app->game, app->original, app->size) != 0;
}

static bool save_game(struct game_editor *app, const char *name, bool replace)
{
    const char *original = stricmp(name, app->name) == 0 ? app->original : NULL;
    uint16_t checksum = read_le16(app->game + PIT417_GAME_HEADER_SIZE - 2);
    pit417_checksum_record(app->game, PIT417_GAME_HEADER_SIZE);
    if (!pit417_editor_write_file("GAME", name, app->game, app->size, replace, original)) {
        write_le16(app->game + PIT417_GAME_HEADER_SIZE - 2, checksum);
        notice(app, "Could not save the game file.");
        return false;
    }
    memcpy(app->original, app->game, app->size);
    if (name != app->name)
        strcpy(app->name, name);
    return true;
}

static bool save_changes(struct game_editor *app, bool quitting)
{
    if (!game_dirty(app))
        return true;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, quitting ? 9 : 8);
    char line[40];
    snprintf(line, sizeof line, "%s has changed. Do you", app->name);
    field(app, 12, 22, 38, line, PIT_EDITOR_CYAN);
    int choice = pit417_editor_yes_no(&app->ui);
    pit417_editor_restore_screen(&app->ui, back);
    return choice == 0 || (choice == 1 && save_game(app, app->name, true));
}

static bool confirm_file(struct game_editor *app, const char *name, bool overwrite)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, overwrite ? 10 : 4);
    char question[32];
    snprintf(question, sizeof question, overwrite ? "%s ALREADY EXISTS!" : "Delete %s?", name);
    if (overwrite)
        pit417_editor_center(&app->ui, 9, 23, 35, question, 0x4e);
    else
        pit417_editor_center(&app->ui, 11, 30, 22, question, 0x4e);
    bool accepted = pit417_editor_yes_no(&app->ui) == 1;
    pit417_editor_restore_screen(&app->ui, back);
    return accepted;
}

static int find_file(const struct pit417_editor_catalog_entry *entries, size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i) {
        if (stricmp(entries[i].name, name) == 0)
            return (int)i;
    }
    return 0;
}

static void new_filename(struct game_editor *app, char target[PIT_EDITOR_FILENAME_SIZE])
{
    char stem[9];
    size_t length = strcspn(app->name, ".");
    memcpy(stem, app->name, length);
    stem[length] = '\0';
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, 7);
    if (pit417_editor_edit_line(&app->ui, 14, 35, stem, 8, 0, PIT_EDITOR_BLUE)) {
        for (char *p = stem; *p; ++p)
            *p = (char)toupper((unsigned char)*p);
        snprintf(target, PIT_EDITOR_FILENAME_SIZE, "%s.PIT", stem);
        if (!pit417_editor_filename(target, "PIT")) {
            *target = '\0';
            notice(app, "Enter a DOS game basename.");
        }
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static bool browse_files(struct game_editor *app, bool saving)
{
    struct pit417_editor_catalog_entry *entries;
    size_t count;
    if (!pit417_editor_list_catalog(true, &entries, &count)) {
        notice(app, "Cannot read the GAME directory.");
        return false;
    }
    int selected = find_file(entries, count, app->name);
    int first = 0;
    bool loaded = false;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        if (selected < first)
            first = selected;
        if (selected >= first + VISIBLE)
            first = selected - VISIBLE + 1;
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *back, sizeof *back);
        scene(app, saving ? 6 : 3);
        for (int i = 0; i < VISIBLE && first + i < (int)count; ++i) {
            const struct pit417_editor_catalog_entry *entry = &entries[first + i];
            field(app, 8 + i, 20, 14, entry->name, first + i == selected ? PIT_EDITOR_RED : 0x34);
            field(app, 8 + i, 36, 25, entry->description, PIT_EDITOR_CYAN);
        }
        if (!count)
            field(app, 8, 20, 28, "No 4.17 game files found", PIT_EDITOR_CYAN);
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (!saving && pressed == PIT_EDITOR_ENTER && count && load_game(app, entries[selected].name)) {
            loaded = true;
            break;
        }
        if (!saving && pressed == (PIT_EDITOR_EXT | OD_KEY_DELETE) && count) {
            const char *name = entries[selected].name;
            if (confirm_file(app, name, false)) {
                if (!pit417_editor_remove_file("GAME", name)) {
                    notice(app, "Could not delete game file.");
                } else {
                    --count;
                    memmove(entries + selected, entries + selected + 1, (count - (size_t)selected) * sizeof *entries);
                    if (selected > 0 && selected == (int)count)
                        --selected;
                }
            }
        }
        if (saving && (pressed == PIT_EDITOR_ENTER || pressed == (PIT_EDITOR_EXT | OD_KEY_F2))) {
            char target[PIT_EDITOR_FILENAME_SIZE] = "";
            if (pressed == PIT_EDITOR_ENTER && count)
                strcpy(target, entries[selected].name);
            else if (pressed != PIT_EDITOR_ENTER)
                new_filename(app, target);
            if (*target) {
                FILE *existing = pit417_open("GAME", target, "rb");
                bool exists = existing != NULL;
                if (existing)
                    fclose(existing);
                if ((!exists || confirm_file(app, target, true)) && save_game(app, target, exists)) {
                    free(entries);
                    if (!pit417_editor_list_catalog(true, &entries, &count))
                        break;
                    selected = find_file(entries, count, target);
                }
            }
        }
        selected = pit417_editor_move(pressed, selected, (int)count, VISIBLE);
    }
    free(entries);
    pit417_editor_restore_screen(&app->ui, back);
    return loaded;
}

static void string_edit(struct game_editor *app, int row, int col, char *field_bytes, size_t size,
    uint8_t attr)
{
    char text[52];
    memcpy(text, field_bytes, size);
    text[size] = '\0';
    size_t capacity = size == 1 ? 1 : size - 1;
    if (pit417_editor_edit_line(&app->ui, row, col, text, capacity, 0, attr)) {
        size_t length = strlen(text);
        memcpy(field_bytes, text, length);
        if (length < size)
            field_bytes[length] = '\0';
    }
}

static long number_at(const char *bytes, int size)
{
    switch (size) {
    case 1: return (uint8_t)*bytes;
    case -1: return (int8_t)*bytes;
    case 2: return read_le16(bytes);
    case -2: return (int16_t)read_le16(bytes);
    default: return (int32_t)read_le32(bytes);
    }
}

static void store_number(char *bytes, int size, long value)
{
    if (size == 1 || size == -1)
        *bytes = (char)value;
    else if (size == 2 || size == -2)
        write_le16(bytes, (uint16_t)value);
    else
        write_le32(bytes, (uint32_t)value);
}

static void number_text(struct game_editor *app, int row, int col, int width, long number, uint8_t color)
{
    char label[20];
    snprintf(label, sizeof label, "%ld", number);
    field(app, row, col, width, label, color);
}

static bool number_edit(struct game_editor *app, int row, int col, int width,
    char *bytes, int size, long minimum, long maximum, uint8_t attr)
{
    char text[20], *end;
    snprintf(text, sizeof text, "%ld", number_at(bytes, size));
    if (!pit417_editor_edit_line(&app->ui, row, col, text, (size_t)width, minimum < 0 ? 0 : 10, attr))
        return false;
    long value = strtol(text, &end, 10);
    if (*end || value < minimum || value > maximum)
        return false;
    store_number(bytes, size, value);
    return true;
}

static void toggle(char *value)
{
    *value = !*value;
}

static struct pit417_editor_menu make_menu(unsigned view, int row, int left, int right, int count)
{
    struct pit417_editor_menu menu;
    menu.scene = view;
    menu.row = row;
    menu.left = left;
    menu.right = right;
    menu.count = count;
    return menu;
}

static int choose(struct game_editor *app, unsigned view, int row, int left, int right, int count, int current)
{
    const struct pit417_editor_menu menu = make_menu(view, row, left, right, count);
    return pit417_editor_choose(&app->ui, &menu, current);
}

static void choose_byte(struct game_editor *app, unsigned view, int row, int left, int right, int count, char *value)
{
    int selection = choose(app, view, row, left, right, count, (uint8_t)*value);
    if (selection >= 0)
        *value = (char)selection;
}

struct list_view {
    unsigned scene;
    int row, column, page, width;
};

static const struct list_view catalog_views[] = {
    {23, 8, 3, 10, 20}, {31, 8, 3, 10, 19}, {36, 8, 5, 10, 18},
    {41, 8, 6, 10, 17}, {51, 8, 12, 10, 22}
};

static const struct list_view definition_views[] = {
    {33, 8, 20, 10, 10}, {50, 8, 31, 10, 20}, {18, 8, 20, 10, 11},
    {48, 9, 25, 10, 20}, {40, 8, 16, 10, 29}, {29, 8, 29, 10, 24},
    {22, 7, 31, 10, 20}
};

static const char *const missile_styles[] = {
    "Single Object", "Spinning Object", "Directional Arrow", "Beam/Breath Weapon"
};
static const char *const icon_colors[] = {
    "Grey", "Red", "Green", "Cyan", "Purple", "Yellow", "Blue", "Brown"
};

static const char *const attacks[] = {
    "Immediate Retreat", "Hand Attack | Retreat if 10% Health", "Hand Attack | No Retreat",
    "Zig-Zag Hit | Retreat if 10% Health", "Zig-Zag Hit | No Retreat",
    "Long Range | Retreat if 10% Health", "Long Range | No Retreat",
    "Hit & Run | Retreat if 10% Health", "Hit & Run | No Retreat", "Berserk"
};

static uint8_t ubyte(const char *bytes, unsigned offset)
{
    return (uint8_t)bytes[offset];
}

static void list_position(int *first, int selected, int visible)
{
    if (selected < *first)
        *first = selected;
    if (selected >= *first + visible)
        *first = selected - visible + 1;
}

static unsigned first_set(unsigned value)
{
    unsigned bit = 0;
    while (!(value & 1) && value) {
        ++bit;
        value >>= 1;
    }
    return bit;
}

static void effects_name(char text[32], unsigned bits)
{
    static const char *const names[] = {
        "Poison", "Disease", "Paralysis", "Blindness", "Fear", "Cold Damage", "Fire Damage",
        "Electric Damage", "Level Drain I", "Level Drain II", "Level Drain III", "Level Drain IV",
        "Level Drain V", "Instant Kill"
    };
    unsigned count = 0;
    for (unsigned set = bits; set; set &= set - 1)
        ++count;
    if (count > 1)
        snprintf(text, 32, "%u Effects", count);
    else if (count && first_set(bits) < sizeof names / sizeof *names)
        strcpy(text, names[first_set(bits)]);
    else
        strcpy(text, "No Effects");
}

static const char *value_type(unsigned type)
{
    static const char *const types[] = {"None", "Percentage", "Set Value", "Random Value"};
    return type < 4 ? types[type] : "?";
}

static void catalog_details(struct game_editor *app, enum pit417_catalog kind, unsigned index,
    int row, const char *record, const char *inventory)
{
    char label[32];
    const uint8_t color = PIT_EDITOR_RED;
    switch (kind) {
    case PIT417_MELEE:
    case PIT417_RANGED: {
        bool range = kind == PIT417_RANGED;
        unsigned base = range ? 0x15 : 0x12;
        definition_name(app, DEF_WEAPON, ubyte(record, base), label);
        field(app, row, range ? 24 : 26, 11, label, color);
        effects_name(label, read_le16(record + base + 17));
        field(app, row, 38, 16, label, color);
        if (range)
            number_text(app, row, 56, 2, ubyte(record, 0x13), color);
        snprintf(label, sizeof label, "%+d%%", (int)(int16_t)read_le16(record + base + 9));
        field(app, row, range ? 61 : 58, 6, label, color);
        snprintf(label, sizeof label, "%u-%u", (unsigned)read_le16(record + base + 1),
            (unsigned)read_le16(record + base + 3));
        field(app, row, range ? 69 : 67, 6, label, color);
        number_text(app, row, range ? 77 : 76, 3, (int16_t)read_le16(record + base + 15), color);
        break;
    }
    case PIT417_ARMOR:
        definition_name(app, DEF_ARMOR, ubyte(record, 0x12), label);
        field(app, row, 27, 11, label, color);
        number_text(app, row, 41, 5, (int16_t)read_le16(record + 0x17), color);
        effects_name(label, read_le16(record + 0x19));
        field(app, row, 48, 28, label, color);
        break;
    case PIT417_MAGIC:
        definition_name(app, DEF_MAGIC, ubyte(record, 0x12), label);
        if (inventory) {
            field(app, row, 25, 16, app->game + MAGIC_TYPES + (index / PIT417_MAGIC_SLOTS) * 17, color);
            field(app, row, 43, 28, label, color);
            unsigned bit = 1u << (index % 8);
            field(app, row, 74, 3, ubyte(inventory, index / 8) & bit ? "Yes" : "No", color);
        } else {
            field(app, row, 25, 30, label, color);
            number_text(app, row, 56, 11, read_le32(record + 0x62), color);
            field(app, row, 69, 6, record[0x14] ? "Used" : "Auto", color);
        }
        break;
    case PIT417_ENEMY:
        field(app, row, 36, 15, group_name(app, ubyte(app->game, ENEMY_GROUPS + index)), color);
        number_text(app, row, 55, 5, read_le16(record + 0x16), color);
        number_text(app, row, 63, 6, read_le16(record + 0x18), color);
        break;
    default:
        break;
    }
}

static int catalog_picker(struct game_editor *app, enum pit417_catalog kind,
    unsigned offset, unsigned count, unsigned current, char *inventory)
{
    static const struct list_view inventory_view = {46, 8, 4, 10, 19};
    struct list_view view = inventory ? inventory_view : catalog_views[kind];
    int selected = current >= offset && current - offset < count ? (int)(current - offset) : 0;
    int first = selected > (int)count - view.page ? (int)count - view.page : selected;
    if (first < 0)
        first = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int choice = -1;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *back, sizeof *back);
        scene(app, view.scene);
        list_position(&first, selected, view.page);
        for (int i = 0; i < view.page && first + i < (int)count; ++i) {
            unsigned index = offset + (unsigned)(first + i);
            const char *record = record_at(app, kind, index);
            int row = view.row + i;
            field(app, row, view.column, view.width, catalog_name(app, kind, index),
                first + i == selected ? PIT_EDITOR_CYAN : 0x43);
            if (*record)
                catalog_details(app, kind, index, row, record, inventory);
        }
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            unsigned id = offset + (unsigned)selected;
            if (inventory)
                inventory[id / 8] ^= (char)(1u << (id % 8));
            else {
                choice = (int)id;
                break;
            }
        }
        selected = pit417_editor_move(pressed, selected, (int)count, view.page);
    }
    pit417_editor_restore_screen(&app->ui, back);
    return choice;
}

static void pick_reference(struct game_editor *app, enum pit417_catalog kind, unsigned offset,
    unsigned count, char *bytes, int size)
{
    int choice = catalog_picker(app, kind, offset, count, (unsigned)number_at(bytes, size), NULL);
    if (choice >= 0)
        store_number(bytes, size, choice);
}

static void definition_details(struct game_editor *app, enum definition type,
    int row, const char *def)
{
    char text[24];
    if (type == DEF_WEAPON || type == DEF_ARMOR) {
        decode_label(text, def + 12, 12);
        field(app, row, 32, 16, text, PIT_EDITOR_RED);
        unsigned bonus = ubyte(def, 25) ^ 0xa0;
        snprintf(text, sizeof text, "+%u%%", bonus);
        field(app, row, 49, 6, bonus ? text : "----", PIT_EDITOR_RED);
        if (type == DEF_WEAPON) {
            snprintf(text, sizeof text, "+%u", ubyte(def, 26));
            field(app, row, 57, 4, ubyte(def, 26) ? text : "---", PIT_EDITOR_RED);
        }
    } else if (type == DEF_MAGIC) {
        field(app, row, 47, 12, value_type(ubyte(def, 29)), PIT_EDITOR_RED);
        field(app, row, 61, 7, def[30] == 2 ? "Both" : "Used", PIT_EDITOR_RED);
    } else if (type == DEF_ICON) {
        unsigned color = ubyte(def, 20) ^ 0xa0;
        field(app, row, 49, 7, color < sizeof icon_colors / sizeof *icon_colors ? icon_colors[color] : "", 0x6f);
    }
}

static int definition_picker(struct game_editor *app, enum definition type, unsigned current)
{
    const struct list_view view = definition_views[type];
    int count = (int)app->defs[type].count;
    int selected = current < (unsigned)count ? (int)current : 0;
    int first = selected;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int choice = -1;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *back, sizeof *back);
        scene(app, view.scene);
        list_position(&first, selected, view.page);
        for (int i = 0; i < view.page && first + i < count; ++i) {
            unsigned id = (unsigned)(first + i);
            char name[32];
            definition_name(app, type, id, name);
            uint8_t attr = first + i == selected ? PIT_EDITOR_CYAN : view.scene == 48 || view.scene == 50
                ? 0x63 : 0x43;
            field(app, view.row + i, view.column, view.width, name, attr);
            definition_details(app, type, view.row + i, definition_row(app, type, id));
        }
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            choice = selected;
            break;
        }
        if (type == DEF_SOUND && (pressed == 'p' || pressed == 'P')) {
            /* The editor's card list omits the node configuration's None entry. */
            enum pit417_sound_device device = PIT417_SOUND_PC_SPEAKER + ubyte(app->game, SOUND_CARD);
            const char *error = pit417_play_effect((unsigned)selected,
                device, read_le16(app->game + SOUND_ADDRESS));
            if (error)
                notice(app, error);
        }
        selected = pit417_editor_move(pressed, selected, count, view.page);
    }
    pit417_editor_restore_screen(&app->ui, back);
    return choice;
}

static void pick_definition(struct game_editor *app, enum definition type, char *value)
{
    int selected = definition_picker(app, type, (uint8_t)*value);
    if (selected >= 0)
        *value = (char)selected;
}

static void named_value(struct game_editor *app, int row, int column, int width,
    enum definition type, unsigned value, uint8_t color)
{
    char text[32];
    definition_name(app, type, value, text);
    field(app, row, column, width, text, color);
}

static const char *projectile_name(const struct game_editor *app, unsigned value)
{
    if (value == 0)
        return "None";
    if (value == 4)
        return "Special";
    return value < 4 ? app->game + PROJECTILE_NAMES + (value - 1) * 13 : "?";
}

static void projectile_picker(struct game_editor *app, char *value)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, 54);
    for (unsigned i = 1; i <= 3; ++i)
        field(app, 10 + (int)i, 23, 13, projectile_name(app, i), 0x43);
    const struct pit417_editor_menu menu = {54, 10, 22, 35, 5};
    int selected = (uint8_t)*value <= 4 ? (uint8_t)*value : 0;
    for (;;) {
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            *value = (char)selected;
            break;
        }
        selected = pit417_editor_move(pressed, selected, 5, 5);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void bit_settings(struct game_editor *app, unsigned view, int row, int left, int right,
    int count, int value_column, char *bytes)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    const struct pit417_editor_menu menu = make_menu(view, row, left, right, count);
    int selected = 0;
    for (;;) {
        scene(app, view);
        unsigned value = read_le16(bytes);
        for (int i = 0; i < count; ++i)
            field(app, row + i, value_column, 8, value & (1u << i) ? "Active" : "Inactive", PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            write_le16(bytes, value ^ (1u << selected));
        selected = pit417_editor_move(pressed, selected, count, count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void combined_bonus(char *bytes)
{
    long total = number_at(bytes, -2) + number_at(bytes + 2, -2);
    if (total < INT16_MIN)
        total = INT16_MIN;
    if (total > INT16_MAX)
        total = INT16_MAX;
    store_number(bytes + 4, -2, total);
}

static void edit_bonus(struct game_editor *app, unsigned view, char *bytes)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, view);
    int col = view == 20 ? 48 : 51;
    bool damage = view == 20 || view == 27;
    int width = damage ? 6 : 4;
    number_text(app, 12, col, width, number_at(bytes + 2, -2), PIT_EDITOR_RED);
    number_text(app, 14, col, width, number_at(bytes + 4, -2), PIT_EDITOR_RED);
    if (number_edit(app, 11, col, width, bytes, -2, damage ? -9999 : -99, damage ? 9999 : 999, PIT_EDITOR_BLUE))
        combined_bonus(bytes);
    pit417_editor_restore_screen(&app->ui, back);
}

static void pair_edit(struct game_editor *app, int row, int col, int second, int width,
    char *bytes, long minimum, long maximum)
{
    char saved[4];
    memcpy(saved, bytes, sizeof saved);
    if (!number_edit(app, row, col, width, bytes, -2, minimum, maximum, PIT_EDITOR_YELLOW_ON_RED))
        return;
    if (!number_edit(app, row, second, width, bytes + 2, -2, minimum, maximum, PIT_EDITOR_YELLOW_ON_RED)
        || number_at(bytes, -2) > number_at(bytes + 2, -2))
        memcpy(bytes, saved, sizeof saved);
}

static void show_bonus(struct game_editor *app, int row, int column, const char *bytes, const char *suffix)
{
    char text[32];
    snprintf(text, sizeof text, "%+d%s TOTAL [%+d%s]", (int)(int16_t)read_le16(bytes),
        suffix, (int)(int16_t)read_le16(bytes + 4), suffix);
    field(app, row, column, 22, text, PIT_EDITOR_CYAN);
}

static void edit_grade(struct game_editor *app, enum pit417_catalog kind, char *grade)
{
    int selection = definition_picker(app, kind == PIT417_ARMOR ? DEF_ARMOR : DEF_WEAPON, (uint8_t)*grade);
    if (selection < 0)
        return;
    const char *def = definition_row(app, kind == PIT417_ARMOR ? DEF_ARMOR : DEF_WEAPON, (unsigned)selection);
    *grade = (char)selection;
    unsigned bonus = ubyte(def, 25) ^ 0xa0;
    if (kind == PIT417_ARMOR) {
        write_le16(grade + 3, (uint16_t)bonus);
        combined_bonus(grade + 1);
    } else {
        write_le16(grade + 7, (uint16_t)bonus);
        write_le16(grade + 13, ubyte(def, 26));
        combined_bonus(grade + 5);
        combined_bonus(grade + 11);
    }
}

static void show_price(struct game_editor *app, int row, int col, int width, const char *bytes, uint8_t color)
{
    char text[32];
    snprintf(text, sizeof text, "%ld %.12s", number_at(bytes, 4), app->game + CURRENCY_OFFSET);
    field(app, row, col, width, text, color);
}

static void equipment_fields(struct game_editor *app, enum pit417_catalog kind, char *p)
{
    const uint8_t color = PIT_EDITOR_CYAN;
    char text[32];
    if (kind == PIT417_ARMOR) {
        field(app, 9, 41, 18, p, color);
        named_value(app, 10, 41, 21, DEF_ARMOR, ubyte(p, 0x12), color);
        show_bonus(app, 11, 41, p + 0x13, "%");
        effects_name(text, read_le16(p + 0x19));
        field(app, 12, 41, 21, text, color);
        field(app, 13, 41, 21, p[0x1b] ? "Yes" : "No", color);
        show_price(app, 14, 41, 21, p + 0x1c, color);
        return;
    }
    bool ranged = kind == PIT417_RANGED;
    unsigned base = ranged ? 0x15 : 0x12;
    field(app, ranged ? 5 : 8, 41, 18, p, color);
    if (ranged) {
        field(app, 6, 41, 21, projectile_name(app, ubyte(p, 0x12)), color);
        number_text(app, 7, 41, 6, ubyte(p, 0x13), color);
        number_text(app, 8, 41, 6, ubyte(p, 0x14), color);
    }
    named_value(app, 9, 41, 21, DEF_WEAPON, ubyte(p, base), color);
    show_bonus(app, 10, 41, p + base + 5, "%");
    snprintf(text, sizeof text, "%u to %u Health", (unsigned)read_le16(p + base + 1),
        (unsigned)read_le16(p + base + 3));
    field(app, 11, 41, 21, text, color);
    show_bonus(app, 12, 41, p + base + 11, "");
    effects_name(text, read_le16(p + base + 17));
    field(app, 13, 41, 21, text, color);
    if (ranged) {
        named_value(app, 14, 41, 21, DEF_MISSILE, ubyte(p, 0x28), color);
        unsigned style = ubyte(p, 0x29);
        field(app, 15, 41, 21, style < 4 ? missile_styles[style] : "?", color);
    }
    unsigned sound = ranged ? 0x2a : 0x25;
    named_value(app, ranged ? 16 : 14, 41, 21, DEF_SOUND, ubyte(p, sound), color);
    field(app, ranged ? 17 : 15, 41, 21, p[sound + 1] ? "Yes" : "No", color);
    show_price(app, ranged ? 18 : 16, 41, 21, p + sound + 2, color);
}

static void edit_equipment_field(struct game_editor *app, enum pit417_catalog kind, int row, char *p)
{
    if (kind == PIT417_ARMOR) {
        switch (row) {
        case 9: string_edit(app, row, 41, p, NAME_WIDTH, PIT_EDITOR_YELLOW_ON_RED); break;
        case 10: edit_grade(app, kind, p + 0x12); break;
        case 11: edit_bonus(app, 34, p + 0x13); break;
        case 12: bit_settings(app, 35, 8, 20, 49, 10, 53, p + 0x19); break;
        case 13: toggle(p + 0x1b); break;
        case 14: number_edit(app, row, 41, 8, p + 0x1c, 4, 0, PIT417_MONEY_MAX, PIT_EDITOR_YELLOW_ON_RED); break;
        }
        return;
    }
    bool ranged = kind == PIT417_RANGED;
    unsigned base = ranged ? 0x15 : 0x12;
    unsigned sound = ranged ? 0x2a : 0x25;
    if (row == (ranged ? 5 : 8)) {
        string_edit(app, row, 41, p, NAME_WIDTH, PIT_EDITOR_YELLOW_ON_RED);
        return;
    }
    if (row >= 14) {
        if (row == (ranged ? 16 : 14))
            pick_definition(app, DEF_SOUND, p + sound);
        else if (row == (ranged ? 17 : 15))
            toggle(p + sound + 1);
        else if (row == (ranged ? 18 : 16))
            number_edit(app, row, 41, 8, p + sound + 2, 4, 0, PIT417_MONEY_MAX, PIT_EDITOR_YELLOW_ON_RED);
        else if (row == 14)
            pick_definition(app, DEF_MISSILE, p + 0x28);
        else
            choose_byte(app, 30, 11, 30, 52, 4, p + 0x29);
        return;
    }
    switch (row) {
    case 6: projectile_picker(app, p + 0x12); break;
    case 7: number_edit(app, row, 41, 3, p + 0x13, 1, 0, 99, PIT_EDITOR_YELLOW_ON_RED); break;
    case 8: number_edit(app, row, 41, 2, p + 0x14, 1, 0, 99, PIT_EDITOR_YELLOW_ON_RED); break;
    case 9: edit_grade(app, kind, p + base); break;
    case 10: edit_bonus(app, ranged ? 26 : 19, p + base + 5); break;
    case 11: pair_edit(app, row, 41, 49, 4, p + base + 1, 0, 9999); break;
    case 12: edit_bonus(app, ranged ? 27 : 20, p + base + 11); break;
    case 13: bit_settings(app, 21, 7, 9, 25, 14, 64, p + base + 17); break;
    }
}

static int choose_hardware(struct game_editor *app, struct pit417_editor_menu menu,
    const unsigned *values, unsigned current)
{
    int index = 0;
    while (index < menu.count && values[index] != current)
        ++index;
    int choice = pit417_editor_choose(&app->ui, &menu, index);
    return choice < 0 ? -1 : (int)values[choice];
}

static const char *const sound_cards[] = {"PC Speaker", "Sound Blaster v1.5", "Sound Blaster Pro v2.x"};
static const char *const sound_card_summary[] = {"PC Speaker", "Snd Blaster v1.x", "Snd Blaster Pro"};

static void sound_settings(struct game_editor *app)
{
    static const unsigned irqs[] = {2, 3, 5, 7, 10};
    static const unsigned addresses[] = {0x210, 0x220, 0x230, 0x240, 0x250, 0x260, 0x280};
    const struct pit417_editor_menu menu = {13, 13, 15, 38, 3};
    const struct pit417_editor_menu irq_menu = {15, 10, 29, 51, 5};
    const struct pit417_editor_menu address_menu = {16, 9, 29, 51, 7};
    char *p = app->game;
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        unsigned card = ubyte(p, SOUND_CARD);
        field(app, 13, 41, 25, card < 3 ? sound_cards[card] : "?", PIT_EDITOR_RED);
        char irq[4];
        snprintf(irq, sizeof irq, "%02u", ubyte(p, SOUND_IRQ));
        field(app, 14, 50, 2, irq, PIT_EDITOR_RED);
        char address[7];
        snprintf(address, sizeof address, "%03XH", (unsigned)read_le16(p + SOUND_ADDRESS));
        field(app, 15, 50, 4, address, PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            int choice;
            switch (selected) {
            case 0:
                choose_byte(app, 14, 11, 29, 52, 3, p + SOUND_CARD);
                break;
            case 1:
                choice = choose_hardware(app, irq_menu, irqs, ubyte(p, SOUND_IRQ));
                if (choice >= 0)
                    p[SOUND_IRQ] = (char)choice;
                break;
            case 2:
                choice = choose_hardware(app, address_menu, addresses, read_le16(p + SOUND_ADDRESS));
                if (choice >= 0)
                    write_le16(p + SOUND_ADDRESS, (uint16_t)choice);
                break;
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void general_settings(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {11, 11, 18, 44, 4};
    char *p = app->game;
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        field(app, 11, 47, 14, "Fantasy", PIT_EDITOR_CYAN);
        field(app, 12, 47, 12, p + CURRENCY_OFFSET, PIT_EDITOR_CYAN);
        field(app, 13, 47, 4, p + ABBREVIATION, PIT_EDITOR_CYAN);
        unsigned card = ubyte(p, SOUND_CARD);
        field(app, 14, 47, 16, card < 3 ? sound_card_summary[card] : "?", PIT_EDITOR_CYAN);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: choose_byte(app, 12, 11, 28, 53, 1, p + GENRE); break;
            case 1: string_edit(app, 12, 47, p + CURRENCY_OFFSET, 12, PIT_EDITOR_BLUE); break;
            case 2: string_edit(app, 13, 47, p + ABBREVIATION, 4, PIT_EDITOR_BLUE); break;
            case 3: sound_settings(app); break;
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void hit_threshold(struct game_editor *app, bool enemy)
{
    char *bytes = app->game + (enemy ? ENEMY_HIT : PLAYER_HIT);
    int value = (int16_t)read_le16(bytes);
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, enemy ? 69 : 68);
        int row = value < 25 ? 17 : value > 75 ? 7 : 7 + (75 - value) / 5;
        field(app, row, 16, 3, "\xc4\xc4\x1a", 0x4e);
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            write_le16(bytes, (uint16_t)value);
            break;
        }
        if (pressed == (PIT_EDITOR_EXT | OD_KEY_UP) && value < 75)
            value += 5;
        if (pressed == (PIT_EDITOR_EXT | OD_KEY_DOWN) && value > 25)
            value -= 5;
        if (value > 75)
            value = 75;
        if (value < 25)
            value = 25;
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void startup_settings(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {66, 11, 18, 44, 3};
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        char text[24];
        snprintf(text, sizeof text, "%07ld %.4s", number_at(app->game + STARTING_MONEY, 4),
            app->game + ABBREVIATION);
        field(app, 11, 47, 14, text, PIT_EDITOR_CYAN);
        for (unsigned i = 0; i < 2; ++i) {
            snprintf(text, sizeof text, "%d%%", (int)(int16_t)read_le16(app->game + PLAYER_HIT + 2 * i));
            field(app, 12 + (int)i, 47, 6, text, PIT_EDITOR_CYAN);
        }
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER && selected == 0) {
            pit417_editor_screen *menu_screen = pit417_editor_save_screen(&app->ui);
            scene(app, 67);
            number_edit(app, 15, 39, 7, app->game + STARTING_MONEY, 4, 0, 9999999, PIT_EDITOR_SELECTED);
            pit417_editor_restore_screen(&app->ui, menu_screen);
        } else if (pressed == PIT_EDITOR_ENTER)
            hit_threshold(app, selected == 2);
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void projectile_settings(struct game_editor *app, unsigned type)
{
    const struct pit417_editor_menu menu = make_menu(53, 11, 25, 41, type == 1 ? 1 : 3);
    int selected = 0;
    char *name = app->game + PROJECTILE_NAMES + (type - 1) * 13;
    char *symbol = app->game + PROJECTILE_SYMBOLS + type - 1;
    char *price = app->game + PROJECTILE_PRICES + (type - 1) * 4;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        field(app, 11, 44, 13, name, PIT_EDITOR_RED);
        field(app, 12, 45, 1, symbol, PIT_EDITOR_RED);
        number_text(app, 13, 44, 8, number_at(price, 4), PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: string_edit(app, 11, 44, name, 13, PIT_EDITOR_BLUE); break;
            case 1: string_edit(app, 12, 45, symbol, 1, PIT_EDITOR_BLUE); break;
            case 2: number_edit(app, 13, 44, 8, price, 4, 0, PIT417_MONEY_MAX, PIT_EDITOR_BLUE); break;
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void projectiles(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {52, 10, 21, 41, 5};
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        for (unsigned i = 1; i <= 3; ++i)
            field(app, 10 + (int)i, 44, 13, projectile_name(app, i), PIT_EDITOR_CYAN);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER && selected > 0 && selected < 4)
            projectile_settings(app, (unsigned)selected);
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
}

static void magic_fields(struct game_editor *app, const char *p, unsigned slot)
{
    char title[48], text[36], name[18];
    memcpy(name, app->game + MAGIC_TYPES + (slot / PIT417_MAGIC_SLOTS) * 17, 17);
    name[17] = '\0';
    for (char *c = name; *c; ++c)
        *c = (char)toupper((unsigned char)*c);
    snprintf(title, sizeof title, "EDIT %s [ITEM #%02u]", name, slot % PIT417_MAGIC_SLOTS + 1);
    pit417_editor_center(&app->ui, 3, 14, 54, title, 0x3e);
    const uint8_t color = PIT_EDITOR_CYAN;
    field(app, 5, 37, 18, p, color);
    named_value(app, 6, 37, 30, DEF_MAGIC, ubyte(p, 0x12), color);
    field(app, 7, 37, 29, p[0x14] ? "Used Effect" : "Auto Effect", color);
    static const char unavailable[] = "[Not Applicable]";
    for (unsigned i = 1; i <= 3; ++i) {
        if ((uint8_t)p[0x13] != i)
            strcpy(text, unavailable);
        else if (i == 3)
            snprintf(text, sizeof text, "%ld to %ld", number_at(p + 0x19, -2), number_at(p + 0x1b, -2));
        else
            snprintf(text, sizeof text, "%ld%s", number_at(p + 0x13 + 2 * i, -2), i == 1 ? "%" : "");
        field(app, 7 + (int)i, 37, 29, text, (uint8_t)p[0x13] == i ? color : 0x3e);
    }
    field(app, 11, 37, 29, p[0x1d] ? "Yes" : "No", color);
    field(app, 12, 37, 30, p + 0x1e, color);
    field(app, 13, 37, 30, p + 0x3d, color);
    if (p[0x5c]) {
        snprintf(text, sizeof text, "%u Squares", ubyte(p, 0x5d));
        field(app, 14, 37, 29, text, color);
        named_value(app, 15, 37, 29, DEF_MISSILE, ubyte(p, 0x5e), color);
        unsigned style = ubyte(p, 0x5f);
        field(app, 16, 37, 29, style < 4 ? missile_styles[style] : "?", color);
        named_value(app, 17, 37, 29, DEF_SOUND, ubyte(p, 0x60), color);
    } else {
        for (int row = 14; row <= 17; ++row)
            field(app, row, 37, 29, unavailable, 0x3e);
    }
    field(app, 18, 37, 29, p[0x61] ? "Yes" : "No", color);
    show_price(app, 19, 37, 29, p + 0x62, color);
}

static bool aimed_effect(unsigned effect)
{
    static const unsigned aimed[] = {17, 21, 25, 29, 33, 37, 40, 44, 48, 51, 61};
    for (size_t i = 0; i < sizeof aimed / sizeof *aimed; ++i) {
        if (effect == aimed[i])
            return true;
    }
    return false;
}

static void effect_choice(struct game_editor *app, char *record)
{
    int effect = definition_picker(app, DEF_MAGIC, ubyte(record, 0x12));
    if (effect >= 0) {
        const char *def = definition_row(app, DEF_MAGIC, (unsigned)effect);
        record[0x12] = (char)effect;
        record[0x13] = def[29];
        if (def[30] == 1)
            record[0x14] = 1;
        record[0x5c] = aimed_effect((unsigned)effect);
    }
}

static void edit_magic_field(struct game_editor *app, int row, char *p)
{
    const char *def = definition_row(app, DEF_MAGIC, ubyte(p, 0x12));
    switch (row) {
    case 5: string_edit(app, row, 37, p, NAME_WIDTH, PIT_EDITOR_YELLOW_ON_RED); break;
    case 6: effect_choice(app, p); break;
    case 7: if (def && def[30] == 2) toggle(p + 0x14); break;
    case 8:
        if (p[0x13] == 1)
            number_edit(app, row, 37, 4, p + 0x15, -2, -100, 100, PIT_EDITOR_YELLOW_ON_RED);
        break;
    case 9:
        if (p[0x13] == 2)
            number_edit(app, row, 37, 6, p + 0x17, -2, INT16_MIN, INT16_MAX, PIT_EDITOR_YELLOW_ON_RED);
        break;
    case 10: if (p[0x13] == 3) pair_edit(app, row, 37, 47, 6, p + 0x19, INT16_MIN, INT16_MAX); break;
    case 11: toggle(p + 0x1d); break;
    case 12: string_edit(app, row, 37, p + 0x1e, 31, PIT_EDITOR_YELLOW_ON_RED); break;
    case 13: string_edit(app, row, 37, p + 0x3d, 31, PIT_EDITOR_YELLOW_ON_RED); break;
    case 14: if (p[0x5c]) number_edit(app, row, 37, 3, p + 0x5d, 1, 0, 99, PIT_EDITOR_YELLOW_ON_RED); break;
    case 15: if (p[0x5c]) pick_definition(app, DEF_MISSILE, p + 0x5e); break;
    case 16: if (p[0x5c]) choose_byte(app, 30, 11, 30, 52, 4, p + 0x5f); break;
    case 17: if (p[0x5c]) pick_definition(app, DEF_SOUND, p + 0x60); break;
    case 18: toggle(p + 0x61); break;
    case 19: number_edit(app, row, 37, 8, p + 0x62, 4, 0, PIT417_MONEY_MAX, PIT_EDITOR_YELLOW_ON_RED); break;
    }
}

static void enemy_fields(struct game_editor *app, const char *p, unsigned slot)
{
    const uint8_t color = PIT_EDITOR_CYAN;
    char label[37];
    field(app, 4, 35, 20, p, color);
    field(app, 5, 35, 15, group_name(app, ubyte(app->game, ENEMY_GROUPS + slot)), color);
    snprintf(label, sizeof label, "%u Levels", (unsigned)read_le16(p + 0x16));
    field(app, 6, 35, 18, label, color);
    snprintf(label, sizeof label, "%u Health", (unsigned)read_le16(p + 0x18));
    field(app, 7, 35, 18, label, color);
    snprintf(label, sizeof label, "%u Attacks/Turn", ubyte(p, 0x1a));
    field(app, 8, 35, 18, label, color);
    static const unsigned equipment[] = {0x1b, 0x27, 0x28};
    static const unsigned bonus_offsets[] = {0x1b, 0x1e, 0x17};
    for (int i = 0; i < 3; ++i) {
        unsigned item = ubyte(p, equipment[i]);
        field(app, 9 + i, 35, NAME_WIDTH, catalog_name(app, i, item), color);
        const char *w = record_at(app, i, item);
        snprintf(label, sizeof label, "%+d%%", w ? (int)(int16_t)read_le16(w + bonus_offsets[i]) : 0);
        field(app, 9 + i, 62, 5, label, color);
    }
    field(app, 12, 35, 28, read_le16(p + 0x29) ? "Powers Active" : "No Powers", color);
    snprintf(label, sizeof label, "%u Health/Turn", ubyte(p, 0x2b));
    field(app, 13, 35, 25, label, color);
    unsigned strategy = ubyte(p, 0x2c);
    field(app, 14, 35, 35, strategy < 10 ? attacks[strategy] : "?", color);
    number_text(app, 15, 35, 8, ubyte(p, 0x2d), color);
    unsigned items = 0;
    for (unsigned i = 0; i < 12; ++i)
        for (unsigned v = ubyte(p, 0x2e + i); v; v &= v - 1)
            ++items;
    snprintf(label, sizeof label, "%u Items", items);
    field(app, 16, 35, 19, label, color);
    field(app, 17, 35, 35, p + 0x3a, color);
    field(app, 18, 35, 33, p[0x14] ? "Pack Oriented Enemy" : "Solitary Enemy", color);
    named_value(app, 19, 35, 16, DEF_SOUND, ubyte(p, 0x82), color);
    field(app, 19, 51, 3, " / ", color);
    named_value(app, 19, 54, 16, DEF_SOUND, ubyte(p, 0x84), color);
    named_value(app, 20, 35, 35, DEF_ICON, ubyte(p, 0x87), color);
}

static void enemy_group(struct game_editor *app, char *group)
{
    const struct pit417_editor_menu menu = {44, 6, 30, 51, GROUP_COUNT + 1};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    scene(app, 44);
    for (unsigned i = 1; i <= GROUP_COUNT; ++i)
        field(app, 6 + (int)i, 31, 19, group_name(app, i), 0x43);
    int selected = (uint8_t)*group <= GROUP_COUNT ? (uint8_t)*group : 0;
    for (;;) {
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            *group = (char)selected;
            break;
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void enemy_attacks(struct game_editor *app, char *p)
{
    const struct pit417_editor_menu menu = {55, 7, 25, 36, 12};
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        int all = ubyte(p, 0x1a);
        for (int i = 0; i < menu.count; ++i)
            field(app, menu.row + i, 42, 14, i < all ? catalog_name(app, PIT417_MELEE, ubyte(p, 0x1b + i))
                : "(Inactive)", PIT_EDITOR_BLUE);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER && selected < all)
            pick_reference(app, PIT417_MELEE, 0, catalog_count[PIT417_MELEE], p + 0x1b + selected, 1);
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void enemy_phrases(struct game_editor *app, char *p)
{
    const struct pit417_editor_menu menu = {58, 12, 15, 29, 2};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        field(app, 12, 32, 35, p + 0x3a, PIT_EDITOR_RED);
        field(app, 13, 32, 35, p + 0x5e, PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            string_edit(app, menu.row + selected, 32, p + 0x3a + (unsigned)selected * 36, 36, PIT_EDITOR_BLUE);
        selected = pit417_editor_move(pressed, selected, 2, 2);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void enemy_sounds(struct game_editor *app, char *p)
{
    const struct pit417_editor_menu menu = {57, 12, 23, 38, 2};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        named_value(app, 12, 41, 16, DEF_SOUND, ubyte(p, 0x82), PIT_EDITOR_BLUE);
        named_value(app, 13, 41, 16, DEF_SOUND, ubyte(p, 0x84), PIT_EDITOR_BLUE);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            pick_definition(app, DEF_SOUND, p + 0x82 + 2 * selected);
        selected = pit417_editor_move(pressed, selected, 2, 2);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void ansi_icon(struct game_editor *app, char *record)
{
    unsigned glyph = ubyte(record, 0x86), color = ubyte(record, 0x85) & 15;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, 49);
        char symbol[2] = {0};
        symbol[0] = (char)glyph;
        field(app, 12, 42, 1, symbol, color);
        number_text(app, 12, 47, 3, glyph, 0x6f);
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            record[0x85] = (char)color;
            record[0x86] = (char)glyph;
            break;
        }
        switch (pressed) {
        case PIT_EDITOR_EXT | OD_KEY_UP: glyph = glyph == 255 ? 1 : glyph + 1; break;
        case PIT_EDITOR_EXT | OD_KEY_DOWN: glyph = glyph <= 1 ? 255 : glyph - 1; break;
        case PIT_EDITOR_EXT | OD_KEY_RIGHT: color = (color + 1) & 15; break;
        case PIT_EDITOR_EXT | OD_KEY_LEFT: color = (color + 15) & 15; break;
        default: break;
        }
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void enemy_icons(struct game_editor *app, char *p)
{
    const struct pit417_editor_menu menu = {47, 11, 16, 31, 3};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        named_value(app, 11, 39, 24, DEF_ICON, ubyte(p, 0x87), PIT_EDITOR_RED);
        char symbol[2] = {0};
        symbol[0] = p[0x86];
        field(app, 12, 39, 1, symbol, ubyte(p, 0x85) & 15);
        named_value(app, 13, 39, 24, DEF_FACE, ubyte(p, 0x88), PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            if (selected == 1)
                ansi_icon(app, p);
            else
                pick_definition(app, selected == 0 ? DEF_ICON : DEF_FACE, p + (selected == 0 ? 0x87 : 0x88));
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void edit_enemy_field(struct game_editor *app, int row, char *p, unsigned slot)
{
    switch (row) {
    case 4: string_edit(app, row, 35, p, 20, PIT_EDITOR_YELLOW_ON_RED); break;
    case 5: enemy_group(app, app->game + ENEMY_GROUPS + slot); break;
    case 6: number_edit(app, row, 35, 3, p + 0x16, 2, 0, 999, PIT_EDITOR_YELLOW_ON_RED); break;
    case 7: number_edit(app, row, 35, 4, p + 0x18, 2, 0, 9999, PIT_EDITOR_YELLOW_ON_RED); break;
    case 8: number_edit(app, row, 35, 2, p + 0x1a, 1, 0, 12, PIT_EDITOR_YELLOW_ON_RED); break;
    case 9: enemy_attacks(app, p); break;
    case 10: pick_reference(app, PIT417_RANGED, 0, catalog_count[PIT417_RANGED], p + 0x27, 1); break;
    case 11: pick_reference(app, PIT417_ARMOR, 0, catalog_count[PIT417_ARMOR], p + 0x28, 1); break;
    case 12: bit_settings(app, 56, 5, 20, 49, 16, 53, p + 0x29); break;
    case 13: number_edit(app, row, 35, 3, p + 0x2b, 1, 0, 255, PIT_EDITOR_YELLOW_ON_RED); break;
    case 14: choose_byte(app, 45, 8, 22, 58, 10, p + 0x2c); break;
    case 15: number_edit(app, row, 35, 2, p + 0x2d, 1, 0, 99, PIT_EDITOR_YELLOW_ON_RED); break;
    case 16: catalog_picker(app, PIT417_MAGIC, 0, PIT417_MAGIC_ITEMS, 0, p + 0x2e); break;
    case 17: enemy_phrases(app, p); break;
    case 18: toggle(p + 0x14); break;
    case 19: enemy_sounds(app, p); break;
    case 20: enemy_icons(app, p); break;
    }
}

static void edit_catalog(struct game_editor *app, enum pit417_catalog kind, unsigned offset, unsigned count)
{
    static const struct pit417_editor_menu menus[] = {
        {17, 8, 18, 38, 9}, {24, 5, 18, 38, 14}, {32, 9, 18, 38, 6},
        {39, 5, 14, 34, 15}, {43, 4, 10, 32, 17}
    };
    const struct pit417_editor_menu *menu = &menus[kind];
    unsigned current = app->current[kind];
    if (current < offset || current - offset >= count)
        current = offset;
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        char *record = record_at(app, kind, current);
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *back, sizeof *back);
        scene(app, menu->scene);
        if (kind == PIT417_ENEMY)
            enemy_fields(app, record, current);
        else if (kind == PIT417_MAGIC)
            magic_fields(app, record, current);
        else
            equipment_fields(app, kind, record);

        int pressed = pit417_editor_menu_key(&app->ui, menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            int row = menu->row + selected;
            if (kind == PIT417_ENEMY)
                edit_enemy_field(app, row, record, current);
            else if (kind == PIT417_MAGIC)
                edit_magic_field(app, row, record);
            else
                edit_equipment_field(app, kind, row, record);
        } else if (pressed == (PIT_EDITOR_EXT | OD_KEY_F1)) {
            int choice = catalog_picker(app, kind, offset, count, current, NULL);
            if (choice >= 0)
                current = (unsigned)choice;
        } else if (pressed == (PIT_EDITOR_EXT | OD_KEY_PGDN)) {
            current = offset + (current - offset + 1) % count;
        } else if (pressed == (PIT_EDITOR_EXT | OD_KEY_PGUP)) {
            current = offset + (current - offset + count - 1) % count;
        } else
            selected = pit417_editor_move(pressed, selected, menu->count, menu->count);
    }
    app->current[kind] = current;
    pit417_editor_restore_screen(&app->ui, back);
}

static void edit_named_fields(struct game_editor *app, const struct pit417_editor_menu *menu,
    char *bytes, unsigned size, int column)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu->scene);
        for (int i = 0; i < menu->count; ++i)
            field(app, menu->row + i, column, (int)size, bytes + i * size, PIT_EDITOR_CYAN);
        int pressed = pit417_editor_menu_key(&app->ui, menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            string_edit(app, menu->row + selected, column, bytes + selected * size, size, PIT_EDITOR_YELLOW_ON_RED);
        selected = pit417_editor_move(pressed, selected, menu->count, menu->count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void magic_menu(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {37, 9, 23, 45, 7};
    const struct pit417_editor_menu types_menu = {38, 10, 23, 37, PIT417_MAGIC_CLASSES};
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        for (int i = 0; i < PIT417_MAGIC_CLASSES; ++i) {
            char label[23];
            snprintf(label, sizeof label, "Edit %.17s", app->game + MAGIC_TYPES + i * 17);
            field(app, 10 + i, 24, 21, label, 0x1b);
        }
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER && !selected)
            edit_named_fields(app, &types_menu, app->game + MAGIC_TYPES, 17, 40);
        else if (pressed == PIT_EDITOR_ENTER)
            edit_catalog(app, PIT417_MAGIC, (unsigned)(selected - 1) * PIT417_MAGIC_SLOTS, PIT417_MAGIC_SLOTS);
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
}

static void edit_shop(struct game_editor *app, enum pit417_catalog kind, unsigned category)
{
    static const unsigned offsets[] = {SHOP_MELEE, SHOP_RANGED, SHOP_ARMOR};
    static const char *const heading[] = {"WEAPON SHOP: HAND WEAPONS", "WEAPON SHOP: RANGE WEAPONS", "WEAPON SHOP: ARMOR"};
    bool magic = kind == PIT417_MAGIC;
    const struct pit417_editor_menu menu = make_menu(magic ? 62 : 60, magic ? 10 : 9, 20, 27,
        magic ? PIT417_MAGIC_STOCK : PIT417_SHOP_ITEMS);
    char *items = app->game + (magic ? SHOP_MAGIC + category * PIT417_MAGIC_STOCK : offsets[kind]);
    int selected = 0;
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, menu.scene);
        if (magic) {
            char title[36];
            snprintf(title, sizeof title, "MAGIC/TECH SHOP: %.17s", app->game + MAGIC_TYPES + category * 17);
            pit417_editor_center(&app->ui, 8, 20, 41, title, 0x3e);
        } else
            pit417_editor_center(&app->ui, 7, 20, 41, heading[kind], 0x3e);
        for (int i = 0; i < menu.count; ++i)
            field(app, menu.row + i, 36, NAME_WIDTH, catalog_name(app, kind, ubyte(items, i)), PIT_EDITOR_CYAN);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            pick_reference(app, kind, magic ? category * PIT417_MAGIC_SLOTS : 0,
                magic ? PIT417_MAGIC_SLOTS : catalog_count[kind], items + selected, 1);
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void edit_healer(struct game_editor *app)
{
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    for (;;) {
        scene(app, 64);
        field(app, 12, 41, 17, catalog_name(app, PIT417_MAGIC, ubyte(app->game, HEALER)), PIT_EDITOR_CYAN);
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER)
            pick_reference(app, PIT417_MAGIC, 0, PIT417_MAGIC_ITEMS, app->game + HEALER, 1);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void edit_drinks(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {61, 11, 25, 33, PIT417_TAVERN_DRINKS};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        for (int i = 0; i < menu.count; ++i) {
            field(app, menu.row + i, 36, 13, app->game + DRINK_NAMES + i * 13, PIT_EDITOR_CYAN);
            number_text(app, menu.row + i, 49, 8, number_at(app->game + DRINK_PRICES + i * 4, 4), PIT_EDITOR_CYAN);
        }
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            string_edit(app, menu.row + selected, 36, app->game + DRINK_NAMES + selected * 13, 13, PIT_EDITOR_YELLOW_ON_RED);
            number_edit(app, menu.row + selected, 49, 8, app->game + DRINK_PRICES + selected * 4,
                4, 0, PIT417_MONEY_MAX, PIT_EDITOR_YELLOW_ON_RED);
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void edit_assassins(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {65, 10, 18, 29, PIT417_ASSASSIN_TYPES};
    pit417_editor_screen *back = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        for (int i = 0; i < menu.count; ++i) {
            unsigned enemy = read_le16(app->game + ASSASSINS + i * 2);
            field(app, menu.row + i, 32, NAME_WIDTH, catalog_name(app, PIT417_ENEMY, enemy), PIT_EDITOR_CYAN);
            number_text(app, menu.row + i, 54, 9, number_at(app->game + ASSASSIN_PRICES + i * 4, 4), PIT_EDITOR_CYAN);
        }
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            char *enemy = app->game + ASSASSINS + 2 * selected;
            int choice = catalog_picker(app, PIT417_ENEMY, 0, catalog_count[PIT417_ENEMY], read_le16(enemy), NULL);
            if (choice >= 0) {
                write_le16(enemy, (uint16_t)choice);
                number_edit(app, menu.row + selected, 54, 8, app->game + ASSASSIN_PRICES + selected * 4,
                    4, 0, PIT417_MONEY_MAX, PIT_EDITOR_YELLOW_ON_RED);
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, back);
}

static void shop_menu(struct game_editor *app)
{
    const struct pit417_editor_menu menu = {59, 6, 24, 57, 13};
    const struct pit417_editor_menu groups_menu = {63, 7, 25, 39, GROUP_COUNT};
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        for (int i = 0; i < PIT417_MAGIC_CLASSES; ++i)
            field(app, 11 + i, 42, 15, app->game + MAGIC_TYPES + 17 * i, 0x1b);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER) {
            if (selected < 3)
                edit_shop(app, selected, 0);
            else if (selected == 3)
                edit_healer(app);
            else if (selected == 4)
                edit_drinks(app);
            else if (selected < 11)
                edit_shop(app, PIT417_MAGIC, (unsigned)(selected - 5));
            else if (selected == 11)
                edit_named_fields(app, &groups_menu, app->game + GROUP_NAMES, 15, 41);
            else
                edit_assassins(app);
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
}

static void main_screen(struct game_editor *app)
{
    background(app);
    scene(app, main_menu.scene);
    char text[40];
    snprintf(text, sizeof text, "GAME\\%s", app->name);
    field(app, 7, 34, 38, text, PIT_EDITOR_BLUE);
    field(app, 8, 34, PIT_EDITOR_GAME_TITLE_SIZE, app->game + TITLE, PIT_EDITOR_BLUE);
    field(app, 10, 62, 12, app->game + CURRENCY_OFFSET, PIT_EDITOR_BLUE);
    snprintf(text, sizeof text, "%7ld %.4s Plyr[%u%%] Enemy[%u%%]",
        number_at(app->game + STARTING_MONEY, 4), app->game + ABBREVIATION,
        (unsigned)read_le16(app->game + PLAYER_HIT), (unsigned)read_le16(app->game + ENEMY_HIT));
    field(app, 11, 41, 32, text, PIT_EDITOR_BLUE);
}

static void run_editor(struct game_editor *app)
{
    background(app);
    scene(app, main_menu.scene);
    if (!browse_files(app, false))
        return;
    int selected = 0;
    for (;;) {
        main_screen(app);
        int pressed = pit417_editor_menu_key(&app->ui, &main_menu, selected);
        if (pressed == PIT_EDITOR_ESC && save_changes(app, true))
            return;
        if (pressed == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: if (save_changes(app, false)) browse_files(app, false); break;
            case 1:
                scene(app, 5);
                string_edit(app, 14, 28, app->game + TITLE, PIT_EDITOR_GAME_TITLE_SIZE, PIT_EDITOR_YELLOW_ON_RED);
                break;
            case 2: browse_files(app, true); break;
            case 3: general_settings(app); break;
            case 4: startup_settings(app); break;
            case 5: edit_catalog(app, PIT417_MELEE, 0, catalog_count[PIT417_MELEE]); break;
            case 6: projectiles(app); break;
            case 7: edit_catalog(app, PIT417_RANGED, 0, catalog_count[PIT417_RANGED]); break;
            case 8: edit_catalog(app, PIT417_ARMOR, 0, catalog_count[PIT417_ARMOR]); break;
            case 9: magic_menu(app); break;
            case 10: edit_catalog(app, PIT417_ENEMY, 0, catalog_count[PIT417_ENEMY]); break;
            case 11: shop_menu(app); break;
            }
        }
        selected = pit417_editor_move(pressed, selected, main_menu.count, main_menu.count);
    }
}

int main(void)
{
    static struct game_editor app;
    app.ui.scenes = pit417_open(NULL, "PITEDIT.TLF", "rb");
    bool valid = app.ui.scenes && read_definitions(&app);
    for (unsigned i = 0; valid && i < 70; ++i)
        valid = pit417_tlf_scene(&app.ui.text, app.ui.scenes, i);
    if (valid) {
        pit417_editor_init();
        scene(&app, 0);
        app.ui.text.pages[PIT_EDITOR_PAGE][9][37].character = '8';
        key(&app);
        run_editor(&app);
    } else
        fprintf(stderr, "Run PITEDIT from a 4.17 game directory containing PITEDIT.TLF and PITEDIT.DFX.\n");

    for (unsigned i = 0; i < DEF_COUNT; ++i)
        free(app.defs[i].data);
    if (app.ui.scenes)
        fclose(app.ui.scenes);
    free(app.game);
    free(app.original);
    if (valid)
        od_exit(0, FALSE);
    return valid ? 0 : 1;
}
