#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "genwrap.h"
#include "packedio.h"
#include "store.h"
#include "editor.h"

enum {
    DESCRIPTION = 8, FOSSIL = 0x22, COM_BASE = 0x23, COM_IRQ = 0x33,
    BAUD = 0x53, FLOW = 0x54, FIFO = 0x55,
    DROP_TYPE = 0x56, GT_PORT = 0x57, DROP_PATH = 0x59,
    MAX_TIME = 0x8c, SHOW_TIME = 0x8e, DOWN = 0x8f,
    DOWN_START = 0x90, DOWN_END = 0x94,
    MONITOR = 0x98, ANSI_ONLY = 0x99, VIDEO = 0x9a, SNOW = 0x9b,
    MUSIC = 0x9c, SOUND = 0x9d, SB_IRQ = 0x9e, ADLIB_IRQ = 0xa2,
    MOUSE = 0xa6, JOYSTICK = 0xa7, HANGUP = 0xa8,
    BULLETIN_ACTIVE = 0xa9, BULLETIN_PATH = 0xac,
    LAN = 0x145, GAME_FILE = 0x146
};

struct control {
    struct pit417_editor ui;
    char nodes[CONTROL_NODE_SIZE];
    char original_nodes[CONTROL_NODE_SIZE];
    char config[PIT_EDITOR_CONFIG_SIZE];
    char original[PIT_EDITOR_CONFIG_SIZE];
    char name[PIT_EDITOR_FILENAME_SIZE];
};

static const struct pit417_editor_menu main_menu = {2, 10, 15, 44, 6};
static const struct pit417_editor_menu config_menu = {7, 7, 4, 34, 12};

static unsigned byte_at(const struct control *app, unsigned offset)
{
    return (unsigned char)app->config[offset];
}

static void background(struct control *app)
{
    pit417_editor_scene(&app->ui, 1);
    pit417_editor_version(&app->ui, 25, 16);
}

static int confirm(struct control *app, unsigned index, const char *title, const char *value)
{
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    pit417_editor_scene(&app->ui, index);
    if (index == 6)
        pit417_editor_center(&app->ui, 12, 30, 22, title, PIT_EDITOR_RED);
    else if (index == 13) {
        pit417_editor_center(&app->ui, 9, 23, 35, title, 0x4e);
    } else {
        pit417_editor_center(&app->ui, 9, 21, 39, title, PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 12, 22, 37, value, PIT_EDITOR_CYAN);
    }
    int answer = pit417_editor_yes_no(&app->ui);
    pit417_editor_restore_screen(&app->ui, parent);
    return answer;
}

static void message(struct control *app, const char *label)
{
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    pit417_editor_scene(&app->ui, 42);
    pit417_editor_center(&app->ui, 8, 21, 39, "CONTROL STATION", PIT_EDITOR_RED);
    pit417_editor_center(&app->ui, 11, 21, 39, label, PIT_EDITOR_RED);
    pit417_editor_center(&app->ui, 14, 21, 39, "", PIT_EDITOR_RED);
    pit417_editor_center(&app->ui, 16, 21, 39, "<Press Any Key to Continue>", PIT_EDITOR_RED);
    pit417_editor_input(&app->ui, 25, 80);
    pit417_editor_restore_screen(&app->ui, parent);
}

static void edit_string(struct control *app, int index, int row, int column,
    unsigned offset, size_t size, uint8_t attr)
{
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    char value[52], before[52];
    if (index >= 0)
        pit417_editor_scene(&app->ui, (unsigned)index);
    memcpy(value, app->config + offset, size - 1);
    value[size - 1] = '\0';
    strcpy(before, value);
    if (pit417_editor_edit_line(&app->ui, row, column, value, size - 1, 0, attr) && strcmp(value, before) != 0)
        strcpy(app->config + offset, value);
    pit417_editor_restore_screen(&app->ui, parent);
}

static bool edit_number(struct control *app, int row, int column, int width,
    unsigned *value, unsigned min, unsigned max, int base, uint8_t attr)
{
    char edit[16];
    if (base == 16)
        snprintf(edit, sizeof edit, "%0*X", width, *value);
    else
        snprintf(edit, sizeof edit, "%u", *value);
    if (!pit417_editor_edit_line(&app->ui, row, column, edit, (size_t)width, base, attr))
        return false;
    char *end;
    unsigned long number = strtoul(edit, &end, base);
    if (*end || number < min || number > max) {
        message(app, "Value outside the allowed range.");
        return false;
    }
    *value = (unsigned)number;
    return true;
}

static void edit_byte_choice(struct control *app, struct pit417_editor_menu menu, unsigned offset)
{
    int selected = pit417_editor_choose(&app->ui, &menu, (int)byte_at(app, offset));
    if (selected >= 0)
        app->config[offset] = (char)selected;
}

static void edit_word_choice(struct control *app, struct pit417_editor_menu menu, unsigned offset,
    const unsigned *values)
{
    unsigned current = read_le16(app->config + offset);
    int i = 0;
    while (i < menu.count && current != values[i])
        ++i;
    int selected = pit417_editor_choose(&app->ui, &menu, i);
    if (selected >= 0)
        write_le16(app->config + offset, (uint16_t)values[selected]);
}

static const char *const enabled[] = {"Inactive", "Active"};
static const char *const bool_label[] = {"No", "Yes"};
static const char *const baud_names[] = {
    "Auto-Detect", "Read From BBS Door File", "2400 Baud", "4800 Baud",
    "9600 Baud", "14400 Baud", "19200 Baud", "38400 Baud", "57600 Baud", "115200 Baud"
};
static const char *const flow_names[] = {"Auto-Detect", "None", "CTS/RTS Flow Control"};
static const char *const fifo_names[] = {"Default FIFO", "Off", "1 Byte", "4 Bytes", "8 Bytes", "14 Bytes"};
static const char *const monitors[] = {"Auto-Detect", "Monochrome", "CGA", "EGA", "VGA"};
static const char *const musics[] = {"None", "PC Speaker", "Adlib Compatible", "Sound Blaster v1.5", "Sound Blaster Pro"};
static const char *const effects[] = {"None", "PC Speaker", "Sound Blaster v1.5", "Sound Blaster Pro"};
static const char *const lan_names[] = {
    "None", "Network/Share", "Desqview", "OS/2", "Windows", "Lantastic LAN", "Novell Netware LAN"
};

#define COUNT(array) (sizeof(array) / sizeof *(array))
#define LABEL(array, index) ((index) < COUNT(array) ? (array)[index] : "Unknown")

static void fixed_field(struct control *app, int row, int column, int width,
    unsigned offset, unsigned size, uint8_t attr)
{
    char value[52];
    memcpy(value, app->config + offset, size);
    value[size] = '\0';
    pit417_editor_field(&app->ui, row, column, width, value, attr);
}

static void toggle(struct control *app, unsigned offset)
{
    app->config[offset] = !app->config[offset];
}

static void modem_ports(struct control *app)
{
    const struct pit417_editor_menu menu = {15, 9, 23, 35, 8};
    int selected = 0;
    for (;;) {
        pit417_editor_scene(&app->ui, menu.scene);
        for (int i = 0; i < menu.count; ++i) {
            char value[12];
            snprintf(value, sizeof value, "%04XH", (unsigned)read_le16(app->config + COM_BASE + 2 * i));
            pit417_editor_field(&app->ui, menu.row + i, 44, 5, value, PIT_EDITOR_RED);
            snprintf(value, sizeof value, "%u", (unsigned)read_le16(app->config + COM_IRQ + 2 * i));
            pit417_editor_field(&app->ui, menu.row + i, 55, 3, value, PIT_EDITOR_RED);
        }
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            return;
        if (key == PIT_EDITOR_ENTER) {
            char *base = app->config + COM_BASE + 2 * selected;
            char *irq = app->config + COM_IRQ + 2 * selected;
            unsigned address = read_le16(base), irq_number = read_le16(irq);
            if (edit_number(app, menu.row + selected, 44, 4, &address, 0, 0xffff, 16, PIT_EDITOR_BLUE)) {
                write_le16(base, (uint16_t)address);
                if (edit_number(app, menu.row + selected, 55, 2, &irq_number, 0, 99, 10, PIT_EDITOR_BLUE))
                    write_le16(irq, (uint16_t)irq_number);
            }
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
}

static void modem_settings(struct control *app)
{
    const struct pit417_editor_menu menu = {14, 10, 15, 35, 5};
    const struct pit417_editor_menu baud_menu = {16, 8, 26, 55, 10};
    const struct pit417_editor_menu flow_menu = {43, 11, 29, 51, 3};
    const struct pit417_editor_menu fifo_menu = {17, 10, 26, 55, 6};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, menu.scene);
        pit417_editor_field(&app->ui, 10, 38, 29, enabled[!!app->config[FOSSIL]], PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 12, 38, 29, LABEL(baud_names, byte_at(app, BAUD)), PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 13, 38, 29, LABEL(flow_names, byte_at(app, FLOW)), PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 14, 38, 29, LABEL(fifo_names, byte_at(app, FIFO)), PIT_EDITOR_CYAN);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: toggle(app, FOSSIL); break;
            case 1: modem_ports(app); break;
            case 2: edit_byte_choice(app, baud_menu, BAUD); break;
            case 3: edit_byte_choice(app, flow_menu, FLOW); break;
            case 4: edit_byte_choice(app, fifo_menu, FIFO); break;
            }
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

static int choose_door_file(struct pit417_editor *ui, int current)
{
    const struct pit417_editor_menu menu = {19, 8, 19, 33, PIT417_DROP_COUNT};
    pit417_editor_screen *parent = pit417_editor_save_screen(ui);
    pit417_editor_scene(ui, menu.scene);

    /* Move the divider and key legend below the extra choices, then use
     * the last of CONTROL.TLF's nine original entries as a template. */
    int footer = menu.row + menu.count;
    pit417_text_box(&ui->text, PIT_EDITOR_PAGE, 19, 18, footer + 2, 63, 3, true, 0x4c);
    struct pit417_cell (*page)[PIT417_COLUMNS] = ui->text.pages[PIT_EDITOR_PAGE];
    const size_t width = (63 - 18 + 1) * sizeof(struct pit417_cell);
    for (int i = 0; i < 2; ++i)
        memcpy(&page[footer + i - 1][18 - 1], &page[17 + i - 1][18 - 1], width);
    static const char *const labels[] = {"DOOR32", "BBSDEV", "DOORDROP", "WILDCAT v3/4"};
    for (int type = PIT417_DOOR32; type < PIT417_DROP_COUNT; ++type) {
        int row = menu.row + type;
        struct pit417_cell *entry = &page[row - 1][18 - 1];
        memcpy(entry, &page[16 - 1][18 - 1], width);
        pit417_editor_field(ui, row, 20, 14, labels[type - PIT417_DOOR32], 0x43);
        pit417_editor_field(ui, row, 47, 12, pit417_door_files[type], PIT_EDITOR_RED);
    }
    int selected = pit417_editor_selection(ui, &menu, current);
    pit417_editor_restore_screen(ui, parent);
    return selected;
}

static const char *door_label(unsigned type)
{
    return type == PIT417_WILDCAT ? "DOOR.SYS (Wildcat)" : LABEL(pit417_door_files, type);
}

static void door_settings(struct control *app)
{
    struct pit417_editor_menu menu = {18, 12, 17, 40, 2};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, menu.scene);
        unsigned current = byte_at(app, DROP_TYPE);
        pit417_editor_field(&app->ui, 12, 43, 21, door_label(current), PIT_EDITOR_CYAN);
        const char *env = pit417_drop_env(current);
        menu.count = env ? 1 : 2;
        if (env) {
            char label[22];
            snprintf(label, sizeof label, "Set by %s", env);
            pit417_editor_field(&app->ui, 13, 43, 21, label, PIT_EDITOR_CYAN);
        } else
            fixed_field(app, 13, 43, 21, DROP_PATH, 51, PIT_EDITOR_CYAN);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER && selected == 0) {
            int type = choose_door_file(&app->ui, (int)current);
            if (type >= 0 && type != PIT417_GTUSER)
                app->config[DROP_TYPE] = (char)type;
            if (type == PIT417_GTUSER) {
                pit417_editor_scene(&app->ui, 20);
                unsigned port = read_le16(app->config + GT_PORT);
                if (edit_number(app, 15, 44, 1, &port, 1, 8, 10, PIT_EDITOR_RED)) {
                    app->config[DROP_TYPE] = (char)type;
                    write_le16(app->config + GT_PORT, (uint16_t)port);
                }
            }
        } else if (key == PIT_EDITOR_ENTER) {
            edit_string(app, 21, 7, 15, DROP_PATH, 51, PIT_EDITOR_BLUE);
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

static void time_text(char text[9], uint32_t seconds)
{
    seconds %= 24 * 3600;
    snprintf(text, 9, "%02u:%02u:%02u", (unsigned)(seconds / 3600),
        (unsigned)(seconds / 60 % 60), (unsigned)(seconds % 60));
}

static void downtime(struct control *app)
{
    const struct pit417_editor_menu menu = {23, 11, 25, 37, 3};
    int selected = 0;
    for (;;) {
        pit417_editor_scene(&app->ui, menu.scene);
        char start[9], end[9];
        time_text(start, read_le32(app->config + DOWN_START));
        time_text(end, read_le32(app->config + DOWN_END));
        pit417_editor_field(&app->ui, 11, 40, 16, start, PIT_EDITOR_RED);
        pit417_editor_field(&app->ui, 12, 40, 16, end, PIT_EDITOR_RED);
        pit417_editor_field(&app->ui, 13, 40, 16, enabled[!!app->config[DOWN]], PIT_EDITOR_RED);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            return;
        if (key == PIT_EDITOR_ENTER && selected < 2) {
            char value[9];
            strcpy(value, selected == 0 ? start : end);
            if (pit417_editor_edit_line(&app->ui, menu.row + selected, 40, value, 8, 0, PIT_EDITOR_BLUE)) {
                unsigned hour, minutes, seconds;
                char extra;
                if (sscanf(value, "%2u:%2u:%2u%c", &hour, &minutes, &seconds, &extra) == 3
                    && hour < 24 && minutes < 60 && seconds < 60)
                    write_le32(app->config + (selected == 0 ? DOWN_START : DOWN_END),
                        hour * 3600 + minutes * 60 + seconds);
                else
                    message(app, "Enter time as HH:MM:SS.");
            }
        } else if (key == PIT_EDITOR_ENTER) {
            toggle(app, DOWN);
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
}

static void time_settings(struct control *app)
{
    const struct pit417_editor_menu menu = {22, 11, 14, 36, 3};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, menu.scene);
        unsigned minutes = read_le16(app->config + MAX_TIME);
        char value[34];
        snprintf(value, sizeof value, "%03u Mins [%02u Hrs+%02u Mins]",
            minutes, minutes / 60, minutes % 60);
        pit417_editor_field(&app->ui, 11, 39, 29, value, PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 12, 39, 29, bool_label[!!app->config[SHOW_TIME]], PIT_EDITOR_CYAN);
        char start[9], end[9];
        time_text(start, read_le32(app->config + DOWN_START));
        time_text(end, read_le32(app->config + DOWN_END));
        snprintf(value, sizeof value, "From %s to %s", start, end);
        pit417_editor_field(&app->ui, 13, 39, 29, app->config[DOWN] ? value : "Inactive", PIT_EDITOR_CYAN);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0:
                if (edit_number(app, 11, 39, 3, &minutes, 0, 999, 10, PIT_EDITOR_YELLOW_ON_RED))
                    write_le16(app->config + MAX_TIME, (uint16_t)minutes);
                break;
            case 1: toggle(app, SHOW_TIME); break;
            case 2: downtime(app); break;
            }
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

static void monitor_settings(struct control *app)
{
    const struct pit417_editor_menu menu = {24, 11, 16, 43, 4};
    const struct pit417_editor_menu monitor_type_menu = {25, 10, 29, 51, 5};
    int selected = 0;
    for (;;) {
        pit417_editor_scene(&app->ui, menu.scene);
        pit417_editor_field(&app->ui, 11, 46, 18, LABEL(monitors, byte_at(app, MONITOR)), PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 12, 46, 18, app->config[VIDEO] ? "BIOS" : "Direct", PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 13, 46, 18, bool_label[!!app->config[SNOW]], PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 14, 46, 18, bool_label[!!app->config[ANSI_ONLY]], PIT_EDITOR_CYAN);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            return;
        if (key == PIT_EDITOR_ENTER) {
            static const unsigned flags[] = {MONITOR, VIDEO, SNOW, ANSI_ONLY};
            if (selected == 0)
                edit_byte_choice(app, monitor_type_menu, MONITOR);
            else
                toggle(app, flags[selected]);
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
}

static void sound_card(struct control *app, bool adlib)
{
    const struct pit417_editor_menu adlib_menu = {29, 12, 23, 35, 2};
    const struct pit417_editor_menu sb_menu = {30, 12, 23, 35, 2};
    const struct pit417_editor_menu irq_menu = {31, 10, 29, 51, 5};
    const struct pit417_editor_menu adlib_address_menu = {32, 11, 29, 51, 4};
    const struct pit417_editor_menu sb_address_menu = {33, 9, 29, 51, 7};
    const struct pit417_editor_menu *menu = adlib ? &adlib_menu : &sb_menu;
    static const unsigned irqs[] = {2, 3, 5, 7, 10};
    static const unsigned adlib_addresses[] = {0x218, 0x288, 0x318, 0x388};
    static const unsigned sb_addresses[] = {0x210, 0x220, 0x230, 0x240, 0x250, 0x260, 0x280};
    unsigned offset = adlib ? ADLIB_IRQ : SB_IRQ;
    int selected = 0;
    for (;;) {
        pit417_editor_scene(&app->ui, menu->scene);
        char value[16];
        snprintf(value, sizeof value, "%u", (unsigned)read_le16(app->config + offset));
        pit417_editor_field(&app->ui, 12, 48, 10, value, PIT_EDITOR_RED);
        snprintf(value, sizeof value, "%03X Hex", (unsigned)read_le16(app->config + offset + 2));
        pit417_editor_field(&app->ui, 13, 48, 10, value, PIT_EDITOR_RED);
        int key = pit417_editor_menu_key(&app->ui, menu, selected);
        if (key == PIT_EDITOR_ESC)
            return;
        if (key == PIT_EDITOR_ENTER && selected == 0)
            edit_word_choice(app, irq_menu, offset, irqs);
        if (key == PIT_EDITOR_ENTER && selected == 1)
            edit_word_choice(app, adlib ? adlib_address_menu : sb_address_menu, offset + 2,
                adlib ? adlib_addresses : sb_addresses);
        selected = pit417_editor_move(key, selected, menu->count, menu->count);
    }
}

static void hardware_settings(struct control *app)
{
    const struct pit417_editor_menu menu = {26, 10, 17, 45, 6};
    const struct pit417_editor_menu music_menu = {27, 10, 29, 51, 5};
    const struct pit417_editor_menu effects_menu = {28, 11, 29, 51, 4};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, menu.scene);
        pit417_editor_field(&app->ui, 10, 48, 17, LABEL(musics, byte_at(app, MUSIC)), PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 11, 48, 17, LABEL(effects, byte_at(app, SOUND)), PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 14, 48, 17, app->config[MOUSE] ? "Auto-Detect" : "None", PIT_EDITOR_CYAN);
        pit417_editor_field(&app->ui, 15, 48, 17, enabled[!!app->config[JOYSTICK]], PIT_EDITOR_CYAN);
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: edit_byte_choice(app, music_menu, MUSIC); break;
            case 1: edit_byte_choice(app, effects_menu, SOUND); break;
            case 2: sound_card(app, false); break;
            case 3: sound_card(app, true); break;
            case 4: toggle(app, MOUSE); break;
            case 5: toggle(app, JOYSTICK); break;
            }
        }
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

static void bulletin_schedule(struct control *app)
{
    const struct pit417_editor_menu menu = {35, 12, 20, 32, PIT417_BULLETIN_COUNT};
    int selected = 0;
    for (;;) {
        pit417_editor_scene(&app->ui, menu.scene);
        for (int i = 0; i < menu.count; ++i) {
            unsigned mode = byte_at(app, BULLETIN_ACTIVE + (unsigned)i);
            pit417_editor_center(&app->ui, 12 + i, 34, 8, mode ? "YES" : "NO", PIT_EDITOR_RED);
            if (mode == 0) {
                pit417_editor_center(&app->ui, 12 + i, 43, 17, "\xc4\xc4\xc4\xc4INACTIVE\xc4\xc4\xc4\xc4", 0x4b);
            } else {
                pit417_editor_center(&app->ui, 12 + i, 43, 9, mode == 1 ? "[\xfb]" : "[ ]", PIT_EDITOR_RED);
                pit417_editor_center(&app->ui, 12 + i, 52, 8, mode == 2 ? "[\xfb]" : "[ ]", PIT_EDITOR_RED);
            }
        }
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            return;
        char *mode = app->config + BULLETIN_ACTIVE + selected;
        if (key == PIT_EDITOR_ENTER)
            *mode = !*mode;
        if (*mode && key == (PIT_EDITOR_EXT | OD_KEY_LEFT))
            *mode = 1;
        if (*mode && key == (PIT_EDITOR_EXT | OD_KEY_RIGHT))
            *mode = 2;
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
}

static void bulletin_settings(struct control *app)
{
    const struct pit417_editor_menu menu = {34, 11, 13, 38, 4};
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    int selected = 0;
    for (;;) {
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, menu.scene);
        for (int i = 0; i < PIT417_BULLETIN_COUNT; ++i) {
            pit417_editor_field(&app->ui, 11, 46 + 9 * i, i == 2 ? 3 : 4,
                app->config[BULLETIN_ACTIVE + i] ? "YES" : "NO", PIT_EDITOR_CYAN);
            fixed_field(app, 12 + i, 41, 26, BULLETIN_PATH + 51 * (unsigned)i, 51, PIT_EDITOR_CYAN);
        }
        int key = pit417_editor_menu_key(&app->ui, &menu, selected);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER && selected == 0)
            bulletin_schedule(app);
        if (key == PIT_EDITOR_ENTER && selected > 0)
            edit_string(app, 35 + selected, 14, 16, BULLETIN_PATH + 51 * (unsigned)(selected - 1),
                51, PIT_EDITOR_BLUE);
        selected = pit417_editor_move(key, selected, menu.count, menu.count);
    }
    pit417_editor_restore_screen(&app->ui, parent);
}

enum catalog_action { LOAD_NODE = 4, LOAD_CONFIG = 5, SAVE_AS = 11, SELECT_GAME = 40 };

static bool save_config(struct control *app, const char *name, bool replace);

static bool save_as_name(struct control *app, const char *name)
{
    char path[PIT417_PATH_SIZE];
    bool exists = false;
    if (pit417_path(path, "CONFIG", name, false)) {
        FILE *file = fopen(path, "rb");
        exists = file != NULL;
        if (file)
            fclose(file);
    }
    if (exists) {
        char title[32];
        snprintf(title, sizeof title, "%s ALREADY EXISTS!", name);
        if (confirm(app, 13, title, "") != 1)
            return false;
    }
    return save_config(app, name, exists);
}

static bool catalog_select(struct control *app, enum catalog_action action,
    char name[PIT_EDITOR_FILENAME_SIZE])
{
    pit417_editor_screen *parent = pit417_editor_save_screen(&app->ui);
    struct pit417_editor_catalog_entry *entries;
    size_t count;
    if (!pit417_editor_list_catalog(action == SELECT_GAME, &entries, &count)) {
        message(app, "Cannot read the file list.");
        pit417_editor_restore_screen(&app->ui, parent);
        return false;
    }

    int selected = 0, first = 0;
    if (action != LOAD_CONFIG) {
        for (size_t i = 0; i < count; ++i) {
            if (stricmp(entries[i].name, name) == 0)
                selected = (int)i;
        }
    }
    bool result = false;
    for (;;) {
        if (selected < first)
            first = selected;
        if (selected >= first + 10)
            first = selected - 9;
        memcpy(app->ui.text.pages[PIT_EDITOR_PAGE], *parent, sizeof *parent);
        pit417_editor_scene(&app->ui, action);
        bool games = action == SELECT_GAME;
        int row = games ? 8 : 9, col = games ? 21 : 20;
        for (int i = 0; i < 10 && first + i < (int)count; ++i) {
            const struct pit417_editor_catalog_entry *entry = &entries[first + i];
            pit417_editor_field(&app->ui, row + i, col, 13, entry->name,
                first + i == selected ? PIT_EDITOR_RED : 0x34);
            pit417_editor_field(&app->ui, row + i, col + (games ? 15 : 14), 26, entry->description, PIT_EDITOR_CYAN);
        }
        if (!count)
            pit417_editor_field(&app->ui, row, col, 29, "No files found", PIT_EDITOR_CYAN);
        int key = pit417_editor_input(&app->ui, 25, 80);
        if (key == PIT_EDITOR_ESC)
            break;
        if (key == PIT_EDITOR_ENTER && count && action != SAVE_AS) {
            strcpy(name, entries[selected].name);
            result = true;
            break;
        }
        if (action == SAVE_AS && (key == PIT_EDITOR_ENTER || key == (PIT_EDITOR_EXT | OD_KEY_F2))) {
            char target[PIT_EDITOR_FILENAME_SIZE] = "";
            if (key == PIT_EDITOR_ENTER && count) {
                strcpy(target, entries[selected].name);
            } else if (key == (PIT_EDITOR_EXT | OD_KEY_F2)) {
                char basename[9];
                size_t length = strcspn(app->name, ".");
                memcpy(basename, app->name, length);
                basename[length] = '\0';
                pit417_editor_screen *browser = pit417_editor_save_screen(&app->ui);
                pit417_editor_scene(&app->ui, 12);
                if (pit417_editor_edit_line(&app->ui, 14, 35, basename, 8, 0, PIT_EDITOR_BLUE)) {
                    for (char *p = basename; *p; ++p)
                        *p = (char)toupper((unsigned char)*p);
                    snprintf(target, sizeof target, "%s.CFG", basename);
                    if (!pit417_editor_filename(target, "CFG")) {
                        message(app, "Enter a DOS configuration basename.");
                        *target = '\0';
                    }
                }
                pit417_editor_restore_screen(&app->ui, browser);
            }
            if (*target && save_as_name(app, target)) {
                free(entries);
                if (!pit417_editor_list_catalog(false, &entries, &count)) {
                    message(app, "Cannot refresh the file list.");
                    break;
                }
                for (size_t i = 0; i < count; ++i) {
                    if (stricmp(entries[i].name, target) == 0)
                        selected = (int)i;
                }
            }
        }
        if (key == (PIT_EDITOR_EXT | OD_KEY_DELETE) && action == LOAD_CONFIG && count) {
            const char *filename = entries[selected].name;
            char title[24];
            snprintf(title, sizeof title, "Delete %s?", filename);
            if (confirm(app, 6, title, "") == 1) {
                if (control_delete_config(filename)) {
                    --count;
                    memmove(entries + selected, entries + selected + 1,
                        (count - (size_t)selected) * sizeof *entries);
                    if (selected > 0 && selected == (int)count)
                        --selected;
                } else
                    message(app, "Cannot delete the configuration.");
            }
        }
        selected = pit417_editor_move(key, selected, (int)count, 10);
    }
    free(entries);
    pit417_editor_restore_screen(&app->ui, parent);
    return result;
}

static bool open_config(struct control *app)
{
    char name[PIT_EDITOR_FILENAME_SIZE] = "";
    char config[PIT_EDITOR_CONFIG_SIZE];
    if (!catalog_select(app, LOAD_CONFIG, name))
        return false;
    if (!control_read_config(name, config)) {
        message(app, "Cannot read the configuration.");
        return false;
    }
    strcpy(app->name, name);
    memcpy(app->config, config, sizeof config);
    memcpy(app->original, config, sizeof config);
    return true;
}

static bool save_config(struct control *app, const char *name, bool replace)
{
    const char *expected = name == app->name ? app->original : NULL;
    if (!control_save_config(name, app->config, replace, expected)) {
        message(app, "Cannot write the configuration.");
        return false;
    }
    if (name != app->name)
        strcpy(app->name, name);
    memcpy(app->original, app->config, sizeof app->original);
    return true;
}

static bool save_pending(struct control *app, bool leaving)
{
    if (memcmp(app->config, app->original, sizeof app->config) == 0)
        return true;
    char label[40];
    snprintf(label, sizeof label, "%s has changed. Do you", app->name);
    int answer = confirm(app, leaving ? 9 : 8, "SAVE PIT CONFIGURATION", label);
    return answer == 0 || (answer == 1 && save_config(app, app->name, true));
}

static void save_as(struct control *app)
{
    char name[PIT_EDITOR_FILENAME_SIZE];
    strcpy(name, app->name);
    catalog_select(app, SAVE_AS, name);
}

static void compact_config(struct control *app)
{
    char value[52];
    snprintf(value, sizeof value, "CONFIG\\%s", app->name);
    pit417_editor_field(&app->ui, 7, 51, 25, value, PIT_EDITOR_BLUE);
    fixed_field(app, 8, 51, 25, DESCRIPTION, PIT_EDITOR_CONFIG_TITLE_SIZE, PIT_EDITOR_BLUE);

    static const char *const baud_summary[] = {"-Auto-", "-Door-", "2400", "4800",
        "9600", "14400", "19200", "38400", "57600", "115200"};
    static const char *const flow_summary[] = {"-Auto-", "-None-", "CTS/RTS"};
    snprintf(value, sizeof value, "%s/%s/%s/%s", app->config[FOSSIL] ? "Fossil" : "----",
        LABEL(baud_summary, byte_at(app, BAUD)), LABEL(flow_summary, byte_at(app, FLOW)),
        app->config[FIFO] ? "FIFO" : "----");
    pit417_editor_field(&app->ui, 10, 51, 25, value, PIT_EDITOR_BLUE);
    pit417_editor_field(&app->ui, 11, 51, 25, door_label(byte_at(app, DROP_TYPE)), PIT_EDITOR_BLUE);
    unsigned time = read_le16(app->config + MAX_TIME);
    snprintf(value, sizeof value, "%03u Mins [%02u Hrs+%02u Mins]", time, time / 60, time % 60);
    pit417_editor_field(&app->ui, 12, 51, 25, value, PIT_EDITOR_BLUE);

    static const char *const monitor_summary[] = {"Auto", "Mono", "CGA", "EGA", "VGA"};
    snprintf(value, sizeof value, "%s/%s/%s/%s", LABEL(monitor_summary, byte_at(app, MONITOR)),
        app->config[VIDEO] ? "BIOS" : "Direct", app->config[SNOW] ? "Snow" : "No-Snow",
        app->config[ANSI_ONLY] ? "ANSI" : "Graph");
    pit417_editor_field(&app->ui, 13, 51, 25, value, PIT_EDITOR_BLUE);
    snprintf(value, sizeof value, "%s/%s/%s/%s", app->config[MUSIC] ? "Music" : "-----",
        app->config[SOUND] ? "Sound" : "-----", app->config[MOUSE] ? "Mouse" : "-----",
        app->config[JOYSTICK] ? "Joystick" : "--------");
    pit417_editor_field(&app->ui, 14, 51, 26, value, PIT_EDITOR_BLUE);
    snprintf(value, sizeof value, "Hangup Penalty %s", enabled[!!app->config[HANGUP]]);
    pit417_editor_field(&app->ui, 15, 51, 25, value, PIT_EDITOR_BLUE);
    const char *bulletins = "No Bulletins Created";
    if (app->config[BULLETIN_ACTIVE] || app->config[BULLETIN_ACTIVE + 1]
        || app->config[BULLETIN_ACTIVE + 2]) {
        snprintf(value, sizeof value, "%s %s %s", app->config[BULLETIN_ACTIVE] ? "ANSI" : "",
            app->config[BULLETIN_ACTIVE + 1] ? "B&W ANSI" : "",
            app->config[BULLETIN_ACTIVE + 2] ? "ASCII" : "");
        bulletins = value;
    }
    pit417_editor_field(&app->ui, 16, 51, 25, bulletins, PIT_EDITOR_BLUE);
    pit417_editor_field(&app->ui, 17, 51, 25, LABEL(lan_names, byte_at(app, LAN)), PIT_EDITOR_BLUE);
    snprintf(value, sizeof value, "GAME\\%.12s", app->config + GAME_FILE);
    pit417_editor_field(&app->ui, 18, 51, 25, value, PIT_EDITOR_BLUE);
}

static void edit_config(struct control *app)
{
    const struct pit417_editor_menu lan_menu = {39, 9, 30, 51, 7};
    if (!open_config(app))
        return;
    int selected = 0;
    for (;;) {
        background(app);
        pit417_editor_scene(&app->ui, config_menu.scene);
        compact_config(app);
        int key = pit417_editor_menu_key(&app->ui, &config_menu, selected);
        if (key == PIT_EDITOR_ESC && save_pending(app, true))
            return;
        if (key == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: if (save_pending(app, false)) open_config(app); break;
            case 1: edit_string(app, 10, 14, 28, DESCRIPTION, PIT_EDITOR_CONFIG_TITLE_SIZE,
                PIT_EDITOR_YELLOW_ON_RED); break;
            case 2: save_as(app); break;
            case 3: modem_settings(app); break;
            case 4: door_settings(app); break;
            case 5: time_settings(app); break;
            case 6: monitor_settings(app); break;
            case 7: hardware_settings(app); break;
            case 8: toggle(app, HANGUP); break;
            case 9: bulletin_settings(app); break;
            case 10: edit_byte_choice(app, lan_menu, LAN); break;
            case 11: {
                char name[PIT_EDITOR_FILENAME_SIZE];
                memcpy(name, app->config + GAME_FILE, sizeof name - 1);
                name[sizeof name - 1] = '\0';
                if (catalog_select(app, SELECT_GAME, name)) {
                    memset(app->config + GAME_FILE, 0, sizeof name);
                    strcpy(app->config + GAME_FILE, name);
                }
                break;
            }
            }
        }
        selected = pit417_editor_move(key, selected, config_menu.count, config_menu.count);
    }
}

static void save_nodes(struct control *app)
{
    if (!control_save_nodes(app->nodes, app->original_nodes)) {
        message(app, "Cannot write PITNODE.LST.");
        if (!control_read_nodes(app->nodes))
            od_exit(1, FALSE);
    }
    memcpy(app->original_nodes, app->nodes, sizeof app->nodes);
}

static void edit_nodes(struct control *app)
{
    int max = read_le16(app->nodes + 9);
    int selected = max > 0 ? 1 : 0, first = 0;
    for (;;) {
        if (selected < first)
            first = selected;
        if (selected > first + 9)
            first = selected - 9;
        background(app);
        pit417_editor_scene(&app->ui, 3);
        for (int i = 0; i < 10 && first + i <= PIT417_NODE_MAX; ++i) {
            int row = 8 + i, node = first + i;
            char *entry = app->nodes + 11 + 14 * node;
            char label[8];
            if (node == 0)
                strcpy(label, "-LOCAL-");
            else
                snprintf(label, sizeof label, "%03d", node);
            pit417_editor_center(&app->ui, row, 10, 9, label, node <= max ? 0x1b : 0x19);
            bool assigned = false;
            if (node <= max) {
                char filename[PIT_EDITOR_FILENAME_SIZE], config[PIT_EDITOR_CONFIG_SIZE];
                memcpy(filename, entry + 1, sizeof filename - 1);
                filename[sizeof filename - 1] = '\0';
                if (*filename && control_read_config(filename, config)) {
                    char description[PIT_EDITOR_CONFIG_TITLE_SIZE + 1];
                    memcpy(description, config + DESCRIPTION, PIT_EDITOR_CONFIG_TITLE_SIZE);
                    description[PIT_EDITOR_CONFIG_TITLE_SIZE] = '\0';
                    pit417_editor_field(&app->ui, row, 21, 13, filename, PIT_EDITOR_BLUE);
                    pit417_editor_field(&app->ui, row, 37, 26, description, PIT_EDITOR_BLUE);
                    pit417_editor_center(&app->ui, row, 64, 8, bool_label[!!entry[0]], PIT_EDITOR_BLUE);
                    assigned = true;
                }
            }
            if (!assigned) {
                pit417_editor_center(&app->ui, row, 20, 15, "\xc4\xc4\xc4 None \xc4\xc4\xc4\xc4", 0x19);
                pit417_editor_center(&app->ui, row, 36, 27, "\xc4\xc4\xc4\xc4\xc4\xc4\xc4\xc4 None \xc4\xc4\xc4\xc4\xc4\xc4\xc4\xc4", 0x19);
                pit417_editor_center(&app->ui, row, 64, 8, "N/A", 0x19);
            }
        }
        pit417_editor_select_row(&app->ui, 8 + selected - first, 10, 18, PIT_EDITOR_SELECTED);
        int key = pit417_editor_input(&app->ui, 25, 80);
        if (key == PIT_EDITOR_ESC)
            return;
        char *entry = app->nodes + 11 + 14 * selected;
        if (key == '\t') {
            entry[0] = !entry[0];
            save_nodes(app);
        }
        if (key == PIT_EDITOR_ENTER) {
            char name[PIT_EDITOR_FILENAME_SIZE];
            memcpy(name, entry + 1, sizeof name - 1);
            name[sizeof name - 1] = '\0';
            if (catalog_select(app, LOAD_NODE, name)) {
                strcpy(entry + 1, name);
                save_nodes(app);
            }
        }
        selected = pit417_editor_move(key, selected, max + 1, 10);
    }
}

static void reset_menu(struct control *app)
{
    const struct pit417_editor_menu menu = {41, 11, 25, 56, 3};
    int operation = pit417_editor_choose(&app->ui, &menu, 0);
    if (operation < 0)
        return;
    static const char *const title[] = {
        "RESET ENTIRE GAME", "RESET PLAYER NODE LIST", "RESET IMMORTAL LIST"
    };
    static const char *const text[][3] = {
        {"This option will destroy all data", "files in this game. As a result the", "game will start over."},
        {"This option will clear the multinode", "player list. Occasionally errors will", "occur that require this."},
        {"This option will clear the immortal", "list that is created when a player", "succeeds in reaching 500th level."}
    };
    pit417_editor_scene(&app->ui, 42);
    pit417_editor_center(&app->ui, 8, 21, 39, title[operation], 0x4e);
    for (int i = 0; i < 3; ++i)
        pit417_editor_field(&app->ui, 10 + i, 22, 37, text[operation][i], 0x4e);
    if (pit417_editor_yes_no(&app->ui) == 1 && !control_reset_data((enum control_reset)operation))
        message(app, "Could not finish the reset.");
}

static void main_screen(struct control *app)
{
    int selected = 0;
    for (;;) {
        background(app);
        pit417_editor_scene(&app->ui, main_menu.scene);
        pit417_editor_field(&app->ui, 12, 47, 18, app->nodes[8] ? "MULTILINE PLAY" : "SINGLE LINE PLAY", PIT_EDITOR_BLUE);
        unsigned count = read_le16(app->nodes + 9);
        char label[20];
        snprintf(label, sizeof label, "%3u Nodes", count);
        pit417_editor_field(&app->ui, 13, 47, 18, label, PIT_EDITOR_BLUE);
        int key = pit417_editor_menu_key(&app->ui, &main_menu, selected);
        if (key == PIT_EDITOR_ESC || (key == PIT_EDITOR_ENTER && selected == 5))
            return;
        if (key == PIT_EDITOR_ENTER) {
            switch (selected) {
            case 0: edit_config(app); break;
            case 1: edit_nodes(app); break;
            case 2:
                app->nodes[8] = !app->nodes[8];
                if (!app->nodes[8])
                    write_le16(app->nodes + 9, 1);
                save_nodes(app);
                break;
            case 3:
                if (edit_number(app, 13, 47, 3, &count, 1, PIT417_NODE_MAX, 10, PIT_EDITOR_RED)) {
                    if (!app->nodes[8])
                        count = 1;
                    write_le16(app->nodes + 9, (uint16_t)count);
                    save_nodes(app);
                }
                break;
            case 4: reset_menu(app); break;
            }
        }
        selected = pit417_editor_move(key, selected, main_menu.count, main_menu.count);
    }
}

int main(void)
{
    static struct control app;
    app.ui.scenes = pit417_open(NULL, "CONTROL.TLF", "rb");
    if (!app.ui.scenes || !control_read_nodes(app.nodes)) {
        fprintf(stderr, "Run CONTROL from a 4.17 game directory containing CONTROL.TLF and PITNODE.LST.\n");
        if (app.ui.scenes)
            fclose(app.ui.scenes);
        return 1;
    }

    /* Validate the stock resources before entering the local console. */
    for (unsigned i = 0; i < 44; ++i) {
        if (!pit417_tlf_scene(&app.ui.text, app.ui.scenes, i)) {
            fprintf(stderr, "Cannot read the 4.17 CONTROL.TLF.\n");
            fclose(app.ui.scenes);
            return 1;
        }
    }
    memcpy(app.original_nodes, app.nodes, sizeof app.nodes);
    pit417_editor_init();

    pit417_editor_scene(&app.ui, 0);
    pit417_editor_version(&app.ui, 10, 35);
    pit417_editor_input(&app.ui, 25, 80);
    main_screen(&app);
    fclose(app.ui.scenes);
    od_exit(0, FALSE);
    return 0;
}
