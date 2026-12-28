#include <stdlib.h>
#include <string.h>

#include "editor.h"
#include "genwrap.h"
#include "packedio.h"
#include "players.h"

enum { ROWS = 10, MAX_LEVEL = 499 };

struct pedit {
    struct pit417_editor ui;
    struct pit417_game game;
    struct pit417_player_roster roster;
    struct pit417_player_entry **order;
    bool multiline;
};

static const char *const conditions[] = {
    "PLAYER IS DEAD", "PLAYER IS ALIVE", "PLAYER HAS A BATTLE PENDING",
    "PLAYER IS BEING CHALLENGED", "PLAYER IS ONLINE"
};

static const unsigned equipment_offsets[] = {
    PIT417_PROFILE_MELEE, PIT417_PROFILE_RANGED, PIT417_PROFILE_ARMOR
};
static const unsigned equipment_sizes[] = {
    PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE
};

static const unsigned system_flags[] = {
    PIT417_PROFILE_POISON, PIT417_PROFILE_DISEASE, PIT417_PROFILE_BLIND, PIT417_PROFILE_PENALTY
};
static const unsigned optional_flags[] = {
    PIT417_PROFILE_COLOR, PIT417_PROFILE_MUSIC, PIT417_PROFILE_GRAPHICS_MUSIC,
    PIT417_PROFILE_SOUND, PIT417_PROFILE_STATUS_WINDOW, PIT417_PROFILE_MENU_TYPE,
    PIT417_PROFILE_MOUSE, PIT417_PROFILE_JOYSTICK
};

static unsigned record_byte(const char *record, unsigned offset)
{
    return (uint8_t)record[offset];
}

static void field(struct pedit *app, int row, int col, int width, const char *value, uint8_t color)
{
    pit417_editor_field(&app->ui, row, col, width, value, color);
}

static void digits(struct pedit *app, int row, int col, int width, uint32_t value, uint8_t color)
{
    char text[16];
    snprintf(text, sizeof text, "%lu", (unsigned long)value);
    field(app, row, col, width, text, color);
}

static void scene(struct pedit *app, unsigned index)
{
    pit417_editor_scene(&app->ui, index);
}

static int key(struct pedit *app)
{
    return pit417_editor_input(&app->ui, 25, 80);
}

static void background(struct pedit *app)
{
    scene(app, 1);
    pit417_editor_version(&app->ui, 25, 18);
}

static void message(struct pedit *app, const char *text)
{
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    scene(app, 19);
    pit417_editor_center(&app->ui, 10, 26, 30, "PLAYER EDITOR", 0x4e);
    field(app, 12, 27, 28, text, PIT_EDITOR_RED);
    field(app, 13, 27, 28, "", PIT_EDITOR_RED);
    key(app);
    pit417_editor_restore_screen(&app->ui, parent);
}

static void date_text(char text[12], const char *p)
{
    snprintf(text, 12, "%02u/%02u/%02u", record_byte(p, PIT417_PROFILE_MONTH) % 100,
        record_byte(p, PIT417_PROFILE_DAY) % 100, read_le16(p + PIT417_PROFILE_YEAR) % 100);
}

static const char *condition_name(const char *p)
{
    unsigned state = record_byte(p, PIT417_PROFILE_STATE);
    return state < sizeof conditions / sizeof *conditions ? conditions[state] : "UNKNOWN";
}

static bool catalog_record(const struct pedit *app, enum pit417_catalog category, unsigned slot, char *record)
{
    unsigned size = category == PIT417_MAGIC ? PIT417_MAGIC_SIZE : equipment_sizes[category];
    return pit417_read_catalog(&app->game, category, slot, record, size);
}

static void equipment_name(struct pedit *app, enum pit417_catalog kind, int row, unsigned slot)
{
    char record[PIT417_MAGIC_SIZE], name[19] = "";
    if (catalog_record(app, kind, slot, record))
        memcpy(name, record, sizeof name - 1);
    field(app, row, 34, 38, name, PIT_EDITOR_CYAN);
}

static void profile_flags(struct pedit *app, const char *p)
{
    static const int system_columns[] = {38, 45, 54, 70};
    static const int optional_columns[] = {38, 45, 52, 58, 65};
    for (unsigned i = 0; i < sizeof system_columns / sizeof *system_columns; ++i)
        field(app, 19, system_columns[i], 1, p[system_flags[i]] ? "Y" : "N", PIT_EDITOR_CYAN);
    for (unsigned i = 0; i < sizeof optional_columns / sizeof *optional_columns; ++i)
        field(app, 20, optional_columns[i], 1, p[optional_flags[i]] ? "Y" : "N", PIT_EDITOR_CYAN);
    unsigned menus = record_byte(p, PIT417_PROFILE_MENU_TYPE);
    char mode[2] = "";
    mode[0] = menus < 3 ? "SRN"[menus] : '?';
    field(app, 20, 71, 1, mode, PIT_EDITOR_CYAN);
}

static void profile_fields(struct pedit *app, const char *p)
{
    char text[40], date[12];
    const uint8_t color = PIT_EDITOR_CYAN;
    field(app, 4, 34, PIT417_PLAYER_NAME_SIZE, p + PIT417_PROFILE_LOGIN, color);
    field(app, 5, 34, PIT417_PLAYER_NAME_SIZE, p + PIT417_PROFILE_ALIAS, color);
    field(app, 6, 34, 38, condition_name(p), color);
    digits(app, 7, 34, 3, read_le16(p + PIT417_PROFILE_LEVEL), color);
    digits(app, 8, 34, 8, read_le32(p + PIT417_PROFILE_SCORE), color);
    digits(app, 9, 44, 4, read_le16(p + PIT417_PROFILE_HEALTH), color);
    digits(app, 9, 63, 4, read_le16(p + PIT417_PROFILE_MAX_HEALTH), color);
    equipment_name(app, PIT417_MELEE, 10, record_byte(p, PIT417_PROFILE_MELEE));
    equipment_name(app, PIT417_RANGED, 11, record_byte(p, PIT417_PROFILE_RANGED));
    digits(app, 12, 44, 3, read_le16(p + PIT417_PROFILE_BULLETS), color);
    digits(app, 12, 63, 3, read_le16(p + PIT417_PROFILE_ARROWS), color);
    equipment_name(app, PIT417_ARMOR, 13, record_byte(p, PIT417_PROFILE_ARMOR));
    digits(app, 14, 44, 2, record_byte(p, PIT417_PROFILE_MAGIC_COUNT), color);
    digits(app, 15, 44, 8, read_le32(p + PIT417_PROFILE_WINS), color);
    digits(app, 15, 63, 8, read_le32(p + PIT417_PROFILE_LOSSES), color);
    digits(app, 16, 44, 8, read_le32(p + PIT417_PROFILE_CASH), color);
    digits(app, 16, 63, 8, read_le32(p + PIT417_PROFILE_BANK), color);
    field(app, 17, 34, 36, p + PIT417_PROFILE_ATTACK_TEXT, color);
    field(app, 18, 34, 36, p + PIT417_PROFILE_LOSS_TEXT, color);
    profile_flags(app, p);
    date_text(date, p);
    snprintf(text, sizeof text, "%4u", (unsigned)read_le16(p + PIT417_PROFILE_MINUTES));
    field(app, 21, 44, 4, text, color);
    field(app, 21, 64, 8, date, color);
}

static void edit_text(struct pedit *app, char *destination, int row, bool required)
{
    char text[36], original[36];
    memcpy(text, destination, sizeof text - 1);
    text[sizeof text - 1] = '\0';
    strcpy(original, text);
    if (!pit417_editor_edit_line(&app->ui, row, 34, text, sizeof text - 1, 0, PIT_EDITOR_YELLOW_ON_RED))
        return;
    if (required && !*text)
        message(app, "A name is required.");
    else if (strcmp(text, original) != 0) {
        memset(destination, 0, sizeof text);
        strcpy(destination, text);
    }
}

static bool edit_number(struct pedit *app, int row, int column, int width, uint32_t *value, uint8_t attr)
{
    char text[16];
    snprintf(text, sizeof text, "%lu", (unsigned long)*value);
    if (!pit417_editor_edit_line(&app->ui, row, column, text, (size_t)width, 10, attr))
        return false;
    *value = (uint32_t)strtoul(text, NULL, 10);
    return true;
}

static uint32_t minimum_score(unsigned level)
{
    if (level <= 1)
        return 0;
    /* DOS PIT and PTERM require one point past each threshold below level 10. */
    if (level < 10)
        return (UINT32_C(250) << (level - 2)) + 1;
    return 64000 + (level - 10) * UINT32_C(100000);
}

static void edit_level(struct pedit *app, char *p, bool score_edit)
{
    uint32_t entered = score_edit ? read_le32(p + PIT417_PROFILE_SCORE) : read_le16(p + PIT417_PROFILE_LEVEL);
    if (!edit_number(app, score_edit ? 8 : 7, 34, score_edit ? 8 : 3, &entered, PIT_EDITOR_YELLOW_ON_RED))
        return;
    unsigned level = 1;
    uint32_t score;
    if (score_edit) {
        uint32_t cap = minimum_score(MAX_LEVEL + 1) - 1;
        if (entered > cap)
            return;
        score = entered;
        while (level < MAX_LEVEL && score >= minimum_score(level + 1))
            ++level;
    } else {
        if (entered < 1 || entered > MAX_LEVEL)
            return;
        level = (unsigned)entered;
        score = minimum_score(level);
    }
    unsigned total = level * 10;
    write_le32(p + PIT417_PROFILE_SCORE, score);
    write_le16(p + PIT417_PROFILE_LEVEL, level);
    write_le16(p + PIT417_PROFILE_MAX_HEALTH, total);
    if (read_le16(p + PIT417_PROFILE_HEALTH) > total)
        write_le16(p + PIT417_PROFILE_HEALTH, total);
}

struct numeric_menu {
    struct pit417_editor_menu view;
    int column, width;
    unsigned offsets[2], size;
    uint32_t minimum[2], maximum[2];
};

static const struct numeric_menu numeric_menus[] = {
    {{8, 12, 23, 50, 2}, 53, 4, {PIT417_PROFILE_HEALTH, PIT417_PROFILE_MAX_HEALTH}, 2, {0, 1}, {4990, 4990}},
    {{11, 12, 23, 51, 2}, 54, 3, {PIT417_PROFILE_BULLETS, PIT417_PROFILE_ARROWS}, 2, {0, 0}, {999, 999}},
    {{14, 12, 21, 49, 2}, 52, 8, {PIT417_PROFILE_WINS, PIT417_PROFILE_LOSSES}, 4,
        {0, 0}, {99999999, 99999999}},
    {{15, 12, 21, 49, 2}, 52, 8, {PIT417_PROFILE_CASH, PIT417_PROFILE_BANK}, 4,
        {0, 0}, {PIT417_MONEY_MAX, PIT417_MONEY_MAX}}
};

static void edit_numbers(struct pedit *app, char *p, unsigned section)
{
    struct numeric_menu menu = numeric_menus[section];
    if (section == 0) {
        unsigned level = read_le16(p + PIT417_PROFILE_LEVEL);
        menu.minimum[1] = level ? level : 1;
        menu.maximum[1] = 10 * menu.minimum[1];
    }
    int selected = 0;
    for (;;) {
        scene(app, menu.view.scene);
        for (int i = 0; i < menu.view.count; ++i) {
            const char *position = p + menu.offsets[i];
            digits(app, menu.view.row + i, menu.column, menu.width,
                menu.size == 2 ? read_le16(position) : read_le32(position), PIT_EDITOR_RED);
        }
        int pressed = pit417_editor_menu_key(&app->ui, &menu.view, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER) {
            char *position = p + menu.offsets[selected];
            uint32_t value = menu.size == 2 ? read_le16(position) : read_le32(position);
            if (edit_number(app, menu.view.row + selected, menu.column, menu.width, &value, PIT_EDITOR_YELLOW_ON_BLUE)) {
                uint32_t max = !section && !selected ? read_le16(p + PIT417_PROFILE_MAX_HEALTH) : menu.maximum[selected];
                if (value > max)
                    value = max;
                if (value < menu.minimum[selected])
                    value = menu.minimum[selected];
                if (menu.size == 2)
                    write_le16(position, (uint16_t)value);
                else
                    write_le32(position, value);
                if (!section && selected == 1 && read_le16(p + PIT417_PROFILE_HEALTH) > value)
                    write_le16(p + PIT417_PROFILE_HEALTH, (uint16_t)value);
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.view.count, menu.view.count);
    }
}

static void flags(struct pedit *app, char *p, bool options)
{
    const struct pit417_editor_menu system_menu = {16, 11, 25, 49, 4};
    const struct pit417_editor_menu options_menu = {17, 9, 25, 49, 8};
    const struct pit417_editor_menu menu_type_menu = {20, 11, 28, 54, 3};
    const struct pit417_editor_menu *menu = options ? &options_menu : &system_menu;
    const unsigned *offsets = options ? optional_flags : system_flags;
    int selected = 0;
    for (;;) {
        scene(app, menu->scene);
        for (int i = 0; i < menu->count; ++i) {
            const char *labels[] = {"SUP", "REG", "NON"};
            unsigned value = record_byte(p, offsets[i]);
            const char *text = value ? "YES" : "NO";
            if (offsets[i] == PIT417_PROFILE_MENU_TYPE)
                text = value < 3 ? labels[value] : "?";
            field(app, menu->row + i, 53, 3, text, PIT_EDITOR_RED);
        }
        int pressed = pit417_editor_menu_key(&app->ui, menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER) {
            unsigned offset = offsets[selected];
            if (offset == PIT417_PROFILE_MENU_TYPE) {
                int choice = pit417_editor_choose(&app->ui, &menu_type_menu, (uint8_t)p[offset]);
                if (choice >= 0)
                    p[offset] = (char)choice;
            } else
                p[offset] = !p[offset];
        }
        selected = pit417_editor_move(pressed, selected, menu->count, menu->count);
    }
}

static void time_settings(struct pedit *app, char *p)
{
    const struct pit417_editor_menu menu = {18, 12, 14, 35, 2};
    int selected = 0;
    for (;;) {
        scene(app, menu.scene);
        digits(app, 12, 44, 4, read_le16(p + PIT417_PROFILE_MINUTES), PIT_EDITOR_RED);
        digits(app, 13, 44, 2, record_byte(p, PIT417_PROFILE_MONTH), PIT_EDITOR_RED);
        digits(app, 13, 53, 2, record_byte(p, PIT417_PROFILE_DAY), PIT_EDITOR_RED);
        digits(app, 13, 63, 4, read_le16(p + PIT417_PROFILE_YEAR), PIT_EDITOR_RED);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC)
            return;
        if (pressed == PIT_EDITOR_ENTER && selected == 0) {
            uint32_t minutes = read_le16(p + PIT417_PROFILE_MINUTES);
            if (edit_number(app, 12, 44, 4, &minutes, PIT_EDITOR_BLUE))
                write_le16(p + PIT417_PROFILE_MINUTES, (uint16_t)minutes);
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
}

static const char *item_effect(unsigned flags, bool armor)
{
    static const char *const names[] = {
        "Poison", "Disease", "Paralysis", "Blindness", "Fear", "Cold Damage",
        "Fire Damage", "Electric Damage", "Level Drain I", "Level Drain II", "Level Drain III",
        "Level Drain IV", "Level Drain V", "Instant Kill"
    };
    if (!flags)
        return "No Effects";
    if (flags & (flags - 1))
        return "Multiple Effects";
    for (unsigned i = 0; i < sizeof names / sizeof *names; ++i) {
        if (flags == (1u << i))
            return names[i];
    }
    return armor ? "Protection" : "Special Effect";
}

static void catalog_row(struct pedit *app, enum pit417_catalog kind, const char *record, int row,
    unsigned slot, bool current, const struct pit417_profile *profile)
{
    static const int start[] = {5, 3, 7, 6}, width[] = {18, 18, 18, 17};
    field(app, row, start[kind], width[kind], record, current ? PIT_EDITOR_CYAN : 0x43);
    static const char *const effects[] = {
        "No Effect",
        "Increase Defense Of Owner",
        "Decrease Defense Of Owner",
        "Increase Attack Of Owner",
        "Decrease Attack Of Owner",
        "Increase Damage On Enemy",
        "Decrease Damage On Enemy",
        "Increase Damage On Owner",
        "Decrease Damage On Owner",
        "Increase Movement Of Owner",
        "Decrease Movement Of Owner",
        "Lose All Moves This Turn",
        "Regenerate Health Each Turn",
        "Degenerate Health Each Turn",
        "Owner Is Invisible",
        "Owner Sees Invisible Enemy",
        "User Becomes Confused",
        "Confuse Enemy",
        "User Becomes Blind",
        "Cure Blindness",
        "Blindness Resistance",
        "Blind Enemy",
        "User Becomes Diseased",
        "Cure Disease",
        "Disease Resistance",
        "Disease Enemy",
        "User Becomes Paralyzed",
        "Cure Paralysis",
        "Paralysis Resistance",
        "Paralyze Enemy",
        "User Becomes Poisoned",
        "Cure Poison",
        "Poison Resistance",
        "Poison Enemy",
        "Cause Fear In User",
        "Cure Fear",
        "Fear Resistance",
        "Cause Fear In Enemy",
        "User Takes Cold Damage",
        "Cold Resistance",
        "Shoot Cold Projectile",
        "Cold Damage On All Enemies",
        "User Takes Fire Damage",
        "Fire Resistance",
        "Shoot Fire Projectile",
        "Fire Damage On All Enemies",
        "User Takes Electric Damage",
        "Electric Resistance",
        "Shoot Electric Projectile",
        "Electric Damage On Enemies",
        "Teleportation",
        "Shoot Magic Projectile",
        "Explosive Damage On User",
        "Explosive Damage On Enemies",
        "Owner Fires Extra Missle",
        "Random FX (Good/Bad/None)",
        "Increase Health Of User",
        "Decrease Health Of User",
        "Heal User Randomly",
        "Increase Levels Of User",
        "Decrease Levels Of User",
        "Decrease Levels Of Enemy",
        "User Regains Lost Levels",
    };
    if (kind == PIT417_MAGIC) {
        unsigned effect = record_byte(record, 0x12);
        field(app, row, 25, 16, app->game.magic_class_names[slot / PIT417_MAGIC_SLOTS], PIT_EDITOR_RED);
        field(app, row, 43, 28, effect < sizeof effects / sizeof *effects
            ? effects[effect] : record + 0x3d, PIT_EDITOR_RED);
        field(app, row, 73, 3, pit417_has_magic(profile, slot) ? "Yes" : "No", PIT_EDITOR_RED);
        return;
    }
    char label[20];
    if (kind == PIT417_ARMOR) {
        unsigned grade = record_byte(record, 0x12);
        snprintf(label, sizeof label, "%+d Armor", (int)(int8_t)grade);
        field(app, row, 27, 11, grade ? label : "None", PIT_EDITOR_RED);
        digits(app, row, 40, 6, read_le16(record + 0x17), PIT_EDITOR_RED);
        field(app, row, 48, 28, item_effect(read_le16(record + 0x19), true), PIT_EDITOR_RED);
        return;
    }

    bool range = kind == PIT417_RANGED;
    unsigned base = range ? 0x15 : 0x12;
    unsigned grade = record_byte(record, base);
    snprintf(label, sizeof label, "%+d Weapon", (int)(int8_t)grade);
    field(app, row, range ? 23 : 25, 10, grade ? label : "None", PIT_EDITOR_RED);
    field(app, row, range ? 36 : 38, 16, item_effect(read_le16(record + base + 0x11), false),
        PIT_EDITOR_RED);
    if (range)
        digits(app, row, 54, 2, record_byte(record, 0x13), PIT_EDITOR_RED);
    int attack = (int16_t)read_le16(record + base + 9);
    snprintf(label, sizeof label, "%+d%%", attack);
    field(app, row, range ? 58 : 56, 7, attack ? label : "\xc4\xc4\xc4\xc4\xc4\xc4", PIT_EDITOR_RED);
    unsigned minimum = read_le16(record + base + 1), maximum = read_le16(record + base + 3);
    snprintf(label, sizeof label, "%u-%u", minimum, maximum);
    field(app, row, range ? 67 : 65, 7, maximum ? label : "\xc4\xc4\xc4\xc4\xc4", PIT_EDITOR_RED);
    int bonus = (int16_t)read_le16(record + base + 0xf);
    snprintf(label, sizeof label, "%+d", bonus);
    field(app, row, range ? 76 : 74, 4, bonus ? label : "\xc4\xc4\xc4", PIT_EDITOR_RED);
}

static void catalog(struct pedit *app, struct pit417_profile *profile, enum pit417_catalog kind)
{
    static const unsigned scenes[] = {9, 10, 12, 13};
    unsigned current = kind == PIT417_MAGIC ? 0 : record_byte(profile->bytes, equipment_offsets[kind]);
    unsigned ids[250];
    int count = 0, selected = 0;
    unsigned limit = kind == PIT417_MAGIC ? PIT417_MAGIC_ITEMS : 250;
    char record[PIT417_MAGIC_SIZE];
    for (unsigned i = 0; i < limit; ++i) {
        if (!catalog_record(app, kind, i, record)) {
            message(app, "Cannot read the catalog.");
            return;
        }
        if (record[0]) {
            if (i == current)
                selected = count;
            ids[count++] = i;
        }
    }
    if (!count) {
        message(app, "The catalog is empty.");
        return;
    }

    int first = selected;
    if (first > count - ROWS)
        first = count > ROWS ? count - ROWS : 0;
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        scene(app, scenes[kind]);
        if (selected < first)
            first = selected;
        if (selected >= first + ROWS)
            first = selected - ROWS + 1;
        for (int row = 0; row < ROWS && first + row < count; ++row) {
            unsigned id = ids[first + row];
            if (catalog_record(app, kind, id, record))
                catalog_row(app, kind, record, 8 + row, id, selected == first + row, profile);
        }
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            break;
        if (pressed == PIT_EDITOR_ENTER) {
            unsigned item = ids[selected];
            if (kind == PIT417_MAGIC)
                pit417_set_magic(profile, item, !pit417_has_magic(profile, item));
            else {
                profile->bytes[equipment_offsets[kind]] = (char)item;
                break;
            }
        }
        selected = pit417_editor_move(pressed, selected, count, ROWS);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

static bool discard_edits(struct pedit *app, enum pit417_player_result result)
{
    scene(app, 19);
    const char *reason = result == PIT417_PLAYER_ALIAS_TAKEN ? "That alias is already used."
        : result == PIT417_PLAYER_CHANGED ? "The account changed on disk."
        : "Cannot save this account.";
    pit417_editor_center(&app->ui, 10, 26, 30, "PLAYER EDITOR", 0x4e);
    field(app, 12, 27, 28, reason, PIT_EDITOR_RED);
    field(app, 13, 27, 28, "Discard these changes?", PIT_EDITOR_RED);
    pit417_editor_center(&app->ui, 15, 26, 30, "<Y>es           <N>o", 0x4e);
    return pit417_editor_yes_no(&app->ui) == 1;
}

static bool edit_account(struct pedit *app, const struct pit417_profile *original)
{
    const struct pit417_editor_menu menu = {3, 4, 7, 31, 18};
    const struct pit417_editor_menu state_menu = {7, 10, 27, 55, 5};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    struct pit417_profile profile = *original;
    char *p = profile.bytes;
    bool saved = false;
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        scene(app, menu.scene);
        profile_fields(app, p);
        int pressed = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (pressed == PIT_EDITOR_ESC) {
            if (memcmp(original->bytes, p, PIT417_PROFILE_SIZE - 2) == 0)
                break;
            enum pit417_player_result result = pit417_edit_player(app->multiline, original, &profile);
            if (result == PIT417_PLAYER_OK) {
                saved = true;
                break;
            }
            if (discard_edits(app, result))
                break;
        }
        if (pressed == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: {
                pit417_editor_screen *form = pit417_editor_save_screen(&app->ui);
                scene(app, 6);
                int answer = pit417_editor_yes_no(&app->ui);
                pit417_editor_restore_screen(&app->ui, form);
                if (answer == 1)
                    edit_text(app, p + PIT417_PROFILE_LOGIN, 4, true);
                break;
            }
            case 1: edit_text(app, p + PIT417_PROFILE_ALIAS, 5, true); break;
            case 2: {
                int state = pit417_editor_choose(&app->ui, &state_menu, record_byte(p, PIT417_PROFILE_STATE));
                if (state >= 0)
                    p[PIT417_PROFILE_STATE] = (char)state;
                break;
            }
            case 3: edit_level(app, p, false); break;
            case 4: edit_level(app, p, true); break;
            case 5: edit_numbers(app, p, 0); break;
            case 6: catalog(app, &profile, PIT417_MELEE); break;
            case 7: catalog(app, &profile, PIT417_RANGED); break;
            case 8: edit_numbers(app, p, 1); break;
            case 9: catalog(app, &profile, PIT417_ARMOR); break;
            case 10: catalog(app, &profile, PIT417_MAGIC); break;
            case 11: edit_numbers(app, p, 2); break;
            case 12: edit_numbers(app, p, 3); break;
            case 13: edit_text(app, p + PIT417_PROFILE_ATTACK_TEXT, 17, false); break;
            case 14: edit_text(app, p + PIT417_PROFILE_LOSS_TEXT, 18, false); break;
            case 15: flags(app, p, false); break;
            case 16: flags(app, p, true); break;
            case 17: time_settings(app, p); break;
            }
        }
        selected = pit417_editor_move(pressed, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
    return saved;
}

static int compare_entries(const void *left, const void *right)
{
    const struct pit417_player_entry *a = *(const struct pit417_player_entry *const *)left;
    const struct pit417_player_entry *b = *(const struct pit417_player_entry *const *)right;
    int order = stricmp(a->login, b->login);
    return order ? order : (int)a->number - (int)b->number;
}

static bool load_roster(struct pedit *app)
{
    free(app->order);
    free(app->roster.entries);
    app->order = NULL;
    if (!pit417_read_roster(app->multiline, &app->roster))
        return false;
    if (!app->roster.count)
        return true;
    app->order = malloc(app->roster.count * sizeof *app->order);
    if (!app->order)
        return false;
    for (unsigned i = 0; i < app->roster.count; ++i)
        app->order[i] = &app->roster.entries[i];
    qsort(app->order, app->roster.count, sizeof *app->order, compare_entries);
    return true;
}

static void list_profiles(struct pedit *app, int selected, int first, const bool *marks)
{
    for (int i = 0; i < ROWS && first + i < (int)app->roster.count; ++i) {
        struct pit417_player_entry *entry = app->order[first + i];
        uint8_t color = selected == first + i ? (marks ? PIT_EDITOR_CYAN : PIT_EDITOR_SELECTED)
            : (marks ? 0x43 : 0x1b);
        int row = 8 + i;
        if (marks) {
            char date[12];
            const char *p = entry->profile.bytes;
            date_text(date, p);
            field(app, row, 6, 36, entry->login, color);
            field(app, row, 45, 1, marks[entry->number] ? "Y" : "N", 0x4f);
            field(app, row, 49, 8, entry->valid ? date : "--/--/--", 0x4f);
            if (entry->valid) {
                digits(app, row, 60, 5, read_le16(p + PIT417_PROFILE_LEVEL), 0x4f);
                uint64_t battles = (uint64_t)read_le32(p + PIT417_PROFILE_WINS) + read_le32(p + PIT417_PROFILE_LOSSES);
                digits(app, row, 68, 7, battles > UINT32_MAX ? UINT32_MAX : (uint32_t)battles, 0x4f);
            }
        } else {
            field(app, row, 3, 36, entry->login, color);
            if (first + i == selected)
                pit417_editor_select_row(&app->ui, row, 39, 39, color);
            field(app, row, 42, 36, entry->valid ? entry->profile.bytes + PIT417_PROFILE_ALIAS
                : "Corrupted account", PIT_EDITOR_BLUE);
        }
    }
}

static bool delete_accounts(struct pedit *app, bool *marked)
{
    scene(app, 23);
    for (unsigned i = 1; i <= app->roster.count; ++i) {
        if (marked[i]) {
            field(app, 12, 28, 35, app->roster.entries[i - 1].login, PIT_EDITOR_CYAN);
            digits(app, 13, 28, 5, i, PIT_EDITOR_CYAN);
            break;
        }
    }
    enum pit417_player_result result = pit417_delete_players(app->multiline, &app->roster, marked);
    if (result == PIT417_PLAYER_OK)
        return true;
    message(app, result == PIT417_PLAYER_CHANGED ? "The player list has changed."
        : result == PIT417_PLAYER_BATTLE_ERROR ? "Check the saved battle files."
        : "Could not delete accounts.");
    return result == PIT417_PLAYER_CHANGED || result == PIT417_PLAYER_BATTLE_ERROR;
}

static bool delete_menu(struct pedit *app, int selected, int first, bool corrupted)
{
    bool *marked = calloc(app->roster.count + 1, sizeof *marked);
    if (!marked) {
        message(app, "Cannot allocate player list.");
        return false;
    }
    bool saved = false;
    if (corrupted) {
        scene(app, 5);
        if (pit417_editor_yes_no(&app->ui) == 1) {
            marked[app->order[selected]->number] = true;
            saved = delete_accounts(app, marked);
        }
    } else {
        unsigned count = 0;
        pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
        for (;;) {
            if (selected < first)
                first = selected;
            if (selected >= first + ROWS)
                first = selected - ROWS + 1;
            memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
            scene(app, 21);
            list_profiles(app, selected, first, marked);
            int pressed = key(app);
            if (pressed == PIT_EDITOR_ESC)
                break;
            if (pressed == ' ') {
                unsigned number = app->order[selected]->number;
                marked[number] = !marked[number];
                if (marked[number])
                    ++count;
                else
                    --count;
            }
            if (pressed == (PIT_EDITOR_EXT | OD_KEY_DELETE)) {
                if (count == 0) {
                    scene(app, 22);
                    key(app);
                } else {
                    scene(app, 4);
                    char text[40];
                    snprintf(text, sizeof text, "You have marked %u accounts", count);
                    field(app, 11, 26, 30, text, PIT_EDITOR_CYAN);
                    if (pit417_editor_yes_no(&app->ui) == 1 && delete_accounts(app, marked)) {
                        saved = true;
                        break;
                    }
                }
            }
            selected = pit417_editor_move(pressed, selected, (int)app->roster.count, ROWS);
        }
        pit417_editor_restore_screen(&app->ui, parent);
    }
    free(marked);
    return saved;
}

static bool run_editor(struct pedit *app)
{
    if (!load_roster(app))
        return false;
    int selected = 0, first = 0;
    while (app->roster.count) {
        if (selected >= (int)app->roster.count)
            selected = (int)app->roster.count - 1;
        if (selected < first)
            first = selected;
        if (selected >= first + ROWS)
            first = selected - ROWS + 1;
        background(app);
        scene(app, 2);
        list_profiles(app, selected, first, NULL);
        int pressed = key(app);
        if (pressed == PIT_EDITOR_ESC)
            return true;
        struct pit417_player_entry *entry = app->order[selected];
        if (pressed == (PIT_EDITOR_EXT | OD_KEY_DELETE)
            || (pressed == PIT_EDITOR_ENTER && !entry->valid)) {
            if (delete_menu(app, selected, first, pressed == PIT_EDITOR_ENTER) && !load_roster(app))
                return false;
        } else if (pressed == PIT_EDITOR_ENTER) {
            unsigned number = entry->number;
            if (edit_account(app, &entry->profile)) {
                if (!load_roster(app))
                    return false;
                for (unsigned i = 0; i < app->roster.count; ++i) {
                    if (app->order[i]->number == number) {
                        selected = (int)i;
                        break;
                    }
                }
            }
        }
        selected = pit417_editor_move(pressed, selected, (int)app->roster.count, ROWS);
    }
    background(app);
    scene(app, 19);
    key(app);
    return true;
}

int main(void)
{
    static struct pedit app;
    struct pit417_config config;
    const char *error = "Run PEDIT from a 4.17 game directory containing PEDIT.TLF.";
    app.ui.scenes = pit417_open(NULL, "PEDIT.TLF", "rb");
    bool valid = app.ui.scenes && pit417_load_editor_config(&config, &error)
        && pit417_load_game(&app.game, config.game_name, &error);
    for (unsigned i = 0; valid && i < 25; ++i) {
        valid = pit417_tlf_scene(&app.ui.text, app.ui.scenes, i);
        if (!valid)
            error = "Cannot read the 4.17 PEDIT.TLF.";
    }
    if (!valid) {
        fprintf(stderr, "%s\n", error);
        if (app.ui.scenes)
            fclose(app.ui.scenes);
        if (app.game.file)
            fclose(app.game.file);
        return 1;
    }
    app.multiline = config.multiline;
    pit417_editor_init();
    scene(&app, 0);
    pit417_editor_version(&app.ui, 10, 36);
    key(&app);
    valid = run_editor(&app);
    if (!valid)
        message(&app, "Cannot read the player list.");
    free(app.order);
    free(app.roster.entries);
    fclose(app.game.file);
    fclose(app.ui.scenes);
    od_exit(valid ? 0 : 1, FALSE);
    return valid ? 0 : 1;
}
