#include <ctype.h>
#include <string.h>

#include "OpenDoor.h"
#include "packedio.h"
#include "ansi.h"
#include "ega.h"
#include "pterm_ui.h"

enum magic_operation { BUY_MAGIC, SELL_MAGIC, IDENTIFY_MAGIC, USE_MAGIC };

struct magic_item {
    char name[19], description[33];
    char record[PIT417_MAGIC_SIZE];
    int32_t value;
};

static bool load_magic(const struct pit417_game *game, unsigned id, struct magic_item *item)
{
    const char *record = item->record;
    if (!pit417_read_catalog(game, PIT417_MAGIC, id, item->record, sizeof item->record))
        return false;
    memcpy(item->name, record, sizeof item->name - 1);
    item->name[sizeof item->name - 1] = '\0';
    memcpy(item->description, record + 0x3d, sizeof item->description - 1);
    item->description[sizeof item->description - 1] = '\0';
    item->value = (int32_t)read_le32(record + 0x62);
    return true;
}

static void write_upper_heading(struct pit417_text *screen, int row, int column, int width,
    const char *prefix, const char *category, const char *suffix, uint8_t attr)
{
    char heading[42];
    snprintf(heading, sizeof heading, "%s%s%s", prefix, category, suffix);
    for (char *c = heading; *c; ++c)
        *c = toupper((unsigned char)*c);
    pit417_text_write(screen, 1, row, column, heading, width, true, attr);
}

static bool magic_notice(struct session *session, const char *message)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 54))
            return false;
        if (session->ega)
            pit417_ega_label(session->ega, 1, 141, 84, 356, message, 14, 8);
        pit417_text_write(screen, 1, 11, 19, message, 43, true, 111);
        pit417_ansi_show(screen);
    }
    return pit417_dismiss(session, 14, 61);
}

static int item_prompt_key(struct pit417_text *screen, int row, int column, uint32_t start, unsigned duration)
{
    if (!duration) {
        int key = pit417_ansi_key_at(row, column);
        return key ? key : -1;
    }
    pit417_screen_cursor(screen, row, column);
    uint32_t elapsed = pit417_ansi_session_milliseconds() - start;
    tODInputEvent input;
    if (elapsed >= duration || !pit417_ansi_input(&input, duration - elapsed, GETIN_NORMAL))
        return 27;
    return input.EventType == EVENT_CHARACTER ? toupper((unsigned char)input.chKeyPress) : 0;
}

static int pterm_item_key(const struct pit417_pterm *link, const char *choices, unsigned timeout, char cancel)
{
    if (!timeout)
        return pit417_pterm_answer(link, choices);
    if (!pit417_pterm_flush(link))
        return -1;
    uint32_t started = pit417_ansi_session_milliseconds();
    for (;;) {
        uint32_t elapsed = pit417_ansi_session_milliseconds() - started;
        int key = elapsed < timeout ? pit417_pterm_poll_key(link, timeout - elapsed) : 0;
        if (!key)
            key = pit417_pterm_timeout_key(link, (uint8_t)tolower((unsigned char)cancel));
        if (key < 0)
            return key;
        if (key == 0)
            return cancel;
        key = toupper((unsigned char)key);
        if (strchr(choices, key))
            return key;
    }
}

static bool choose_category(struct session *session, enum magic_operation operation, unsigned timeout, int *category)
{
    static const unsigned menus[] = {28, 30, 33, 30};
    static const unsigned scenes[] = {52, 55, 61, 55};
    unsigned count = operation == BUY_MAGIC ? PIT417_MAGIC_CLASSES - 1 : PIT417_MAGIC_CLASSES;
    struct pit417_text *screen = &session->screen;
    bool buy_or_use = operation == BUY_MAGIC || operation == USE_MAGIC;
    int row = buy_or_use ? 17 : 16, column = buy_or_use ? 63 : 60;
    if (pit417_text_visible(screen)) {
        if (!pit417_menu_load(screen, menus[operation]) || screen->action_count < count + 1)
            return false;
        for (unsigned i = 0; i < count; ++i) {
            snprintf(screen->actions[i].label, sizeof screen->actions[i].label, "%s",
                session->game.magic_class_names[i]);
        }
        if (session->ega)
            pit417_ega_set_menu(session->ega, menus[operation]);
        if (!pit417_game_scene(screen, false, scenes[operation]))
            return false;
        if (session->ega) {
            for (unsigned i = 0; i < count; ++i)
                pit417_ega_option_label(session->ega, i, session->game.magic_class_names[i]);
            if (operation == USE_MAGIC)
                pit417_ega_button(session->ega, 1, 202, 69, 436, 79, 0, 14, 7, "USE ITEM");
        }
        if (operation == USE_MAGIC)
            pit417_text_write(screen, 1, 9, 22, "USE ITEM", 38, true, 78);
        pit417_ansi_show(screen);
    }
    if (session->pterm) {
        pit417_screen_cursor(screen, row, column);
        int key = pterm_item_key(session->pterm, operation == BUY_MAGIC ? "12345C" : "123456C", timeout, 'C');
        if (key < 0)
            return false;
        *category = key == 'C' ? -1 : key - '1';
        return true;
    }

    uint32_t start = timeout ? pit417_ansi_session_milliseconds() : 0;
    for (;;) {
        int key = item_prompt_key(screen, row, column, start, timeout);
        if (key < 0)
            return false;
        unsigned action = pit417_menu_selection(screen, key);
        if (action && action <= count) {
            *category = (int)action - 1;
            return true;
        }
        if (key == 27 || action == count + 1) {
            *category = -1;
            return true;
        }
    }
}

static bool buy_magic(struct session *session, unsigned category)
{
    struct magic_item stock[PIT417_MAGIC_STOCK];
    const uint8_t *ids = session->game.magic_shop_ids[category];
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    for (unsigned i = 0; i < PIT417_MAGIC_STOCK; ++i) {
        if (!load_magic(&session->game, ids[i], &stock[i]))
            return false;
    }
    if (link) {
        if (!pit417_pterm_send_byte(link, PIT417_MAGIC_STOCK))
            return false;
        for (unsigned i = 0; i < PIT417_MAGIC_STOCK; ++i) {
            char row[30] = {0};
            memcpy(row + 1, stock[i].name, sizeof stock[i].name);
            write_le32(row + 22, (uint32_t)stock[i].value);
            write_le32(row + 26, (uint32_t)stock[i].value);
            if (!pit417_pterm_send(link, row, sizeof row))
                return false;
        }
    }
    unsigned selected = 0;
    bool first = true;
    int cursor_row = 17, cursor_column = 74;
    for (;;) {
        int key;
        unsigned action;
        if (pit417_text_visible(screen)) {
            pit417_text_copy(screen, 2, 1, 1, 1, 24, 80);
            if (!pit417_ansi_stats(session) || !pit417_ega_menu(session, 51, NULL)
                    || !pit417_game_scene(screen, false, 53))
                return false;
            if (session->ega) {
                char title[44];
                snprintf(title, sizeof title, "BUY ITEM: %s", session->game.magic_class_names[category]);
                for (char *letter = title; *letter; ++letter)
                    *letter = toupper((unsigned char)*letter);
                pit417_ega_button(session->ega, 1, 82, 67, 566, 77, 0, 14, 7, title);
                pit417_ega_arrows(session->ega, 223, 89, 122);
            }
            write_upper_heading(screen, 9, 12, 59, "BUY ITEM: ", session->game.magic_class_names[category], "", 78);
            for (unsigned i = 0; i < PIT417_MAGIC_STOCK; ++i) {
                bool owned = pit417_has_magic(&session->player, ids[i]);
                char label[17];
                if (stock[i].value < 0)
                    strcpy(label, "Unavailable");
                else
                    snprintf(label, sizeof label, "%8ld %-3.3s", (long)stock[i].value, session->game.abbreviation);
                pit417_text_write(screen, 1, 12 + i, 41, stock[i].name, 0, false, owned ? 75 : 78);
                pit417_text_write(screen, 1, 12 + i, 59, label, 0, false, owned ? 75 : 79);
                if (session->ega) {
                    int y = 86 + 10 * (int)i;
                    pit417_ega_fill(session->ega, 1, 266, y, 548, y + 9, i == selected ? 4 : 0);
                    pit417_ega_label(session->ega, 1, 269, y + 1, 0, stock[i].name, 14, 14);
                    pit417_ega_label(session->ega, 1, 438, y + 1, 0, label, 14, 14);
                }
            }
            pit417_text_write(screen, 1, 12 + selected, 38, ">", 0, false, 14);
            pit417_ansi_show(screen);
            if (first) {
                first = false;
                pit417_ega_effect(session, 62);
            }
        }
        if (link) {
            const char *choices = "BQ82";
            pit417_screen_cursor(screen, cursor_row, cursor_column);
            key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            key = pit417_ansi_list_key_at(cursor_row, cursor_column);
            if (key < 0)
                return false;
            action = pit417_menu_selection(screen, key);
        }
        if (key == 27 || action == 2)
            return true;
        switch (action) {
        case 1: {
            char *balance = session->player.bytes + PIT417_PROFILE_CASH;
            uint32_t cash = read_le32(balance);
            int32_t value = stock[selected].value;
            unsigned id = ids[selected];
            const char *reason = NULL;
            if (pit417_has_magic(&session->player, id))
                reason = "YOU ALREADY OWN ONE OF THOSE!";
            else if (value < 0)
                reason = "THIS ITEM HAS AN INVALID PRICE.";
            else if ((uint32_t)value > cash)
                reason = "YOU DO NOT HAVE ENOUGH MONEY TO BUY THAT!";
            if (reason) {
                if (!magic_notice(session, reason))
                    return false;
                cursor_row = 17;
                cursor_column = 74;
            } else {
                if (!pit417_set_magic(&session->player, id, true))
                    return false;
                write_le32(balance, cash - (uint32_t)value);
                if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
                    return false;
                if (link && !pit417_pterm_send_equipment(session))
                    return false;
                cursor_row = 12 + selected;
                cursor_column = 74;
            }
            break;
        }
        case 3: case 4:
            selected = (selected + (action == 3 ? PIT417_MAGIC_STOCK - 1 : 1)) % PIT417_MAGIC_STOCK;
            cursor_row = 12 + selected;
            cursor_column = 39;
            break;
        }
    }
}

static void arena_item_heading(struct pit417_text *screen, const char *category)
{
    char title[41];
    snprintf(title, sizeof title, "SELECT %s MENU", category);
    for (char *c = title; *c; ++c)
        *c = toupper((unsigned char)*c);
    pit417_text_menu_title(screen, title);
}

static bool choose_owned_item(struct session *session, unsigned category, enum magic_operation operation,
    unsigned timeout, int *selected)
{
    struct pit417_text *screen = &session->screen;
    unsigned first = category * PIT417_MAGIC_SLOTS;
    unsigned count = 0;
    *selected = -1;
    for (unsigned slot = 0; slot < PIT417_MAGIC_SLOTS; ++slot)
        count += pit417_has_magic(&session->player, first + slot);
    bool use = operation == USE_MAGIC, identify = operation == IDENTIFY_MAGIC;
    if (!count)
        return use || magic_notice(session, "YOU DO NOT HAVE ANY OF THOSE!");
    if (session->pterm) {
        const struct pit417_pterm *link = session->pterm;
        for (unsigned slot = 0; slot < PIT417_MAGIC_SLOTS; ++slot) {
            if (!pit417_has_magic(&session->player, first + slot))
                continue;
            struct magic_item item;
            if (!load_magic(&session->game, first + slot, &item)
                || !pit417_pterm_send_string(link, item.name))
                return false;
        }
    }
    int column = 1;
    if (pit417_text_visible(screen)) {
        if (use) {
            pit417_text_copy(screen, 3, 1, 1, 1, PIT417_PROMPT_ROW, 80);
            if (session->ega)
                pit417_ega_copy_page(session->ega, 3, 1);
        } else if (!pit417_ega_menu(session, 51, NULL)) {
            return false;
        }
        if (!pit417_game_scene(screen, false, identify ? 62 : 56) || screen->action_count < PIT417_MAGIC_SLOTS + 1)
            return false;
        const char *category_name = session->game.magic_class_names[category];
        if (session->ega) {
            char title[44];
            snprintf(title, sizeof title, "%s %s", use ? "USE" : identify ? "IDENTIFY" : "SELL", category_name);
            for (char *letter = title; *letter; ++letter)
                *letter = toupper((unsigned char)*letter);
            pit417_ega_button(session->ega, 1, 51, 65, 587, 75, 0, 14, 7, title);
        }
        if (use)
            arena_item_heading(screen, category_name);
        else
            write_upper_heading(screen, 15, 1, 80, identify ? "IDENTIFY " : "SELL ", category_name, " MENU", 15);
        uint8_t key_attr = !use && screen->menu_type == 1 ? 9 : 30;
        uint8_t label_attr = !use && screen->menu_type == 1 ? 9 : 27;
        unsigned displayed = 0;
        for (unsigned slot = 0; slot < PIT417_MAGIC_SLOTS; ++slot) {
            unsigned id = first + slot;
            if (!pit417_has_magic(&session->player, id)) {
                screen->actions[slot].key = 0;
                continue;
            }
            struct magic_item item;
            if (!load_magic(&session->game, id, &item))
                return false;
            char label[17];
            snprintf(label, sizeof label, "%.*s", use ? 16 : 15, item.name);
            pit417_text_hotkey(screen, 1, 17 + displayed % 4, 3 + 19 * (displayed / 4),
                (char)screen->actions[slot].key, key_attr, label, label_attr);
            if (session->ega) {
                pit417_ega_option(session->ega, slot, 15);
                pit417_ega_option_label(session->ega, slot, label);
            }
            ++displayed;
        }
        column = pit417_ansi_prompt(screen, session->config.show_time);
        pit417_ansi_show(screen);
    }
    if (session->pterm)
        pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
    uint32_t start = timeout ? pit417_ansi_session_milliseconds() : 0;
    for (;;) {
        int key = session->pterm ? pterm_item_key(session->pterm, "ABCDEFGHIJKLMNOPQ", timeout, 'Q')
            : item_prompt_key(screen, PIT417_PROMPT_ROW, column, start, timeout);
        if (key < 0)
            return false;
        unsigned action = session->pterm ? key - 'A' + 1 : pit417_menu_selection(screen, key);
        if (key == 27 || action == PIT417_MAGIC_SLOTS + 1)
            return true;
        if (action && action <= PIT417_MAGIC_SLOTS && pit417_has_magic(&session->player, first + action - 1)) {
            *selected = (int)(first + action - 1);
            return true;
        }
    }
}

bool pit417_choose_arena_item(struct session *session, bool timed, int *selected)
{
    int category;
    if (session->ega)
        pit417_ega_copy_page(session->ega, 1, 3);
    *selected = -1;
    return choose_category(session, USE_MAGIC, timed ? 3000 : 0, &category)
        && (category < 0 || choose_owned_item(session, category, USE_MAGIC, timed ? 5000 : 0, selected));
}

static bool trade_owned_item(struct session *session, unsigned category, bool identify, unsigned id)
{
    struct magic_item item;
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    if (!load_magic(&session->game, id, &item))
        return false;
    bool healer_sale = !identify && id == session->game.healer_item;
    if (item.value < 0 && !healer_sale)
        return !link && magic_notice(session, "THIS ITEM HAS AN INVALID PRICE.");
    uint32_t quote = healer_sale ? 50UL * read_le16(session->player.bytes + PIT417_PROFILE_LEVEL)
        : (uint32_t)item.value / (identify ? 10 : 2);
    if (quote == 0)
        quote = 1;
    char message[49];
    if (link) {
        bool sent = identify ? pit417_pterm_send(link, item.record, sizeof item.record)
            : pit417_pterm_send_string(link, item.name) && pit417_pterm_send_dword(link, (uint32_t)item.value);
        if (!sent)
            return false;
    }
    if (pit417_text_visible(screen)) {
        if (!pit417_ega_menu(session, 51, NULL) || !pit417_game_scene(screen, false, identify ? 63 : 57))
            return false;
        write_upper_heading(screen, 9, 22, 38, identify ? "IDENTIFY ITEM: " : "SELL ITEM: ",
            session->game.magic_class_names[category], "", 78);
        snprintf(message, sizeof message, identify ? "studies the %s." : "%s and offers", item.name);
        pit417_text_write(screen, 1, 12, 22, message, 38, true, 79);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 141, identify ? 77 : 83, 356, message, 14, 8);
        snprintf(message, sizeof message, identify ? "for %lu %s(s)." : "%lu %s(s) for it.",
            (unsigned long)quote, session->game.currency);
        pit417_text_write(screen, 1, identify ? 14 : 13, 22, message, 38, true, 79);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 141, identify ? 99 : 94, 356, message, 14, 8);
        pit417_ansi_show(screen);
    }
    int row = identify ? 17 : 16;
    if (link) {
        pit417_screen_cursor(screen, row, 59);
        int key = pit417_pterm_answer(link, "AR");
        if (key < 0)
            return false;
        if (key == 'R')
            return true;
    } else {
        for (;;) {
            int key = pit417_ansi_key_at(row, 59);
            if (!key)
                return false;
            unsigned action = pit417_menu_selection(screen, key);
            if (key == 27 || action == 2)
                return true;
            if (action == 1)
                break;
        }
    }

    char *balance = session->player.bytes + PIT417_PROFILE_CASH;
    uint32_t cash = read_le32(balance);
    if (identify) {
        if (cash < quote)
            return magic_notice(session, "YOU CANNOT AFFORD THAT!");
        write_le32(balance, cash - quote);
    } else {
        if (!pit417_set_magic(&session->player, id, false))
            return false;
        cash += quote;
        write_le32(balance, cash > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : cash);
    }
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return false;
    if (identify && pit417_text_visible(screen)) {
        pit417_text_write(screen, 1, 11, 22, "The Shop Owner tells you that the", 38, true, 79);
        snprintf(message, sizeof message, "power of %s is:", item.name);
        pit417_text_write(screen, 1, 12, 22, message, 38, true, 79);
        pit417_text_write(screen, 1, 13, 22, "", 38, false, 79);
        pit417_text_write(screen, 1, 14, 22, item.description, 38, true, 75);
        pit417_text_write(screen, 1, 16, 22, "<Press Any Key>", 38, true, 78);
        if (session->ega) {
            pit417_ega_fill(session->ega, 1, 141, 64, 496, 111, 7);
            pit417_ega_button(session->ega, 1, 147, 120, 490, 130, 0, 14, 4, "PRESS ANY KEY");
            pit417_ega_label(session->ega, 1, 141, 66, 356, "The Shop Owner tells you that the", 14, 8);
            pit417_ega_label(session->ega, 1, 141, 77, 356, message, 14, 8);
            pit417_ega_label(session->ega, 1, 141, 99, 356, item.description, 11, 8);
        }
        pit417_ansi_show(screen);
    }
    return !identify || pit417_dismiss(session, 17, 59);
}

static bool magic_transaction(struct session *session, enum magic_operation operation)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen))
        pit417_text_copy(screen, 1, 2, 1, 1, 24, 80);
    int category;
    if (!choose_category(session, operation, 0, &category))
        return false;
    if (category < 0)
        return true;
    if (operation == BUY_MAGIC)
        return buy_magic(session, (unsigned)category);

    if (pit417_text_visible(screen))
        pit417_text_copy(screen, 2, 1, 1, 1, 24, 80);
    bool identify = operation == IDENTIFY_MAGIC;
    int item;
    if (!choose_owned_item(session, (unsigned)category, operation, 0, &item))
        return false;
    if (item < 0)
        return true;
    if (pit417_text_visible(screen))
        pit417_text_copy(screen, 2, 1, 1, 1, 24, 80);
    return trade_owned_item(session, (unsigned)category, identify, (unsigned)item);
}

static bool view_equipment(struct session *session, enum pit417_catalog category)
{
    struct equipment equipment;
    struct pit417_text *screen = &session->screen;
    if (!pit417_equipped(session, category, &equipment))
        return false;
    if (session->pterm) {
        static const unsigned sizes[] = {PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE};
        if (!pit417_pterm_send(session->pterm, equipment.record, sizes[category]))
            return false;
    }
    if (!pit417_text_visible(screen))
        return pit417_dismiss(session, 17, 59);
    if (!pit417_game_scene(screen, false, 58 + category))
        return false;
    pit417_text_write(screen, 1, 10, 42, equipment.name, 0, false, 79);
    if (session->ega)
        pit417_ega_label(session->ega, 1, 288, 69, 0, equipment.name, 15, 8);
    char value[26];
    if (category == PIT417_ARMOR)
        snprintf(value, sizeof value, "%d%%", equipment.rating);
    else
        snprintf(value, sizeof value, "%d to %d health", (int16_t)equipment.minimum_damage, (int16_t)equipment.rating);
    pit417_text_write(screen, 1, 11, 42, value, 0, false, 79);
    pit417_text_write(screen, 1, 12, 42, equipment.aura ? "Yes" : "No", 0, false, 79);
    if (session->ega) {
        pit417_ega_label(session->ega, 1, 288, 80, 0, value, 15, 8);
        pit417_ega_label(session->ega, 1, 288, 91, 0, equipment.aura ? "Yes" : "No", 15, 8);
    }
    if (category == PIT417_RANGED) {
        snprintf(value, sizeof value, "%u square(s)", (unsigned)equipment.range);
        pit417_text_write(screen, 1, 13, 42, value, 0, false, 79);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 288, 102, 0, value, 15, 8);
    }
    snprintf(value, sizeof value, "%ld %s", (long)equipment.value, session->game.abbreviation);
    pit417_text_write(screen, 1, category == PIT417_RANGED ? 14 : 13, 42, value, 0, false, 79);
    if (session->ega)
        pit417_ega_label(session->ega, 1, 288, category == PIT417_RANGED ? 113 : 102, 0, value, 15, 8);
    pit417_ansi_show(screen);
    return pit417_dismiss(session, 17, 59);
}

bool pit417_magic_shop(struct session *session)
{
    bool checkpoint = true;
    const struct pit417_pterm *link = session->pterm;
    for (;;) {
        int column = 0;
        if (pit417_text_visible(&session->screen)) {
            column = pit417_ansi_draw_menu(session, 22, 51, "MAGIC SHOP MENU", NULL);
            if (!column)
                return false;
            pit417_ansi_show(&session->screen);
        }
        if (checkpoint && !pit417_page_check(session))
            return false;
        const char *choices = "BSHRAI+-Q";
        if (link && column)
            pit417_screen_cursor(&session->screen, PIT417_PROMPT_ROW, column);
        int key = link ? pit417_pterm_answer(link, choices)
            : pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
        if (key <= 0)
            return false;
        unsigned action = link ? strchr(choices, key) - choices + 1
            : pit417_menu_selection(&session->screen, key);
        if (key == 27 || action == 9)
            return true;
        checkpoint = action >= 1 && action <= 8;
        switch (action) {
        case 1: case 2: case 6:
            if (!magic_transaction(session, action == 1 ? BUY_MAGIC : action == 2 ? SELL_MAGIC : IDENTIFY_MAGIC))
                return false;
            break;
        case 3: case 4: case 5:
            if (!view_equipment(session, action - 3))
                return false;
            break;
        case 7: case 8:
            if (!pit417_ansi_bank(session, action == 7))
                return false;
            break;
        }
    }
}
