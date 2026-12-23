#include <string.h>

#include "OpenDoor.h"
#include "genwrap.h"
#include "packedio.h"
#include "ansi.h"
#include "ega.h"
#include "pterm_ui.h"

static const unsigned drink_strength[] = {1, 2, 5, 10};

struct tavern_visit {
    unsigned intoxication, threshold, last_warning;
    bool draw_pending;
    const char *notice;
};

static int draw_tavern(struct session *session, const char *notice)
{
    struct pit417_text *screen = &session->screen;
    if (!pit417_menu_load(screen, 9) || screen->action_count < PIT417_TAVERN_DRINKS)
        return 0;
    for (unsigned i = 0; i < PIT417_TAVERN_DRINKS; ++i) {
        snprintf(screen->actions[i].label, sizeof screen->actions[i].label, "%s",
            session->game.tavern_drink_names[i]);
    }
    int prompt_column = pit417_ansi_draw_menu(session, 23, 40, NULL, NULL);
    if (!prompt_column)
        return 0;
    if (screen->menu_type != 2) {
        for (unsigned i = 0; i < PIT417_TAVERN_DRINKS; ++i) {
            char price[20];
            int32_t value = session->pterm ? (int32_t)drink_strength[i] : session->game.tavern_drink_prices[i];
            if (value < 0)
                strcpy(price, "Unavailable");
            else
                snprintf(price, sizeof price, "%3ld %s", (long)value, session->game.abbreviation);
            int column = 40 - (int)strlen(price);
            if (column > 32)
                column = 32;
            pit417_text_write(screen, 1, 17 + i, column, price, 0, false, screen->menu_type == 1 ? 15 : 31);
        }
    }
    if (session->ega) {
        for (unsigned i = 0; i < PIT417_TAVERN_DRINKS; ++i) {
            char label[20];
            int32_t price = session->pterm ? (int32_t)drink_strength[i] : session->game.tavern_drink_prices[i];
            snprintf(label, sizeof label, "%ld %s", (long)price, session->game.abbreviation);
            pit417_ega_option_label(session->ega, i, session->game.tavern_drink_names[i]);
            pit417_ega_label(session->ega, 1, i < 2 ? 110 : 248, 141 + 11 * (int)(i % 2), 0, label, 14, 8);
        }
        if (notice)
            pit417_ega_label(session->ega, 1, 9, 122, 267, notice, 15, 8);
    }
    if (notice)
        pit417_text_write(screen, 1, 2, 41, notice, 39, true, 52);
    pit417_ansi_show(screen);
    return prompt_column;
}

static bool debit(struct session *session, uint32_t amount)
{
    char *balance = session->player.bytes + PIT417_PROFILE_CASH;
    uint32_t cash = read_le32(balance);
    if (amount > cash)
        return false;
    write_le32(balance, cash - amount);
    return pit417_save_session_player(session) == PIT417_PLAYER_OK;
}

static bool dismiss(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen))
        pit417_ansi_show(screen);
    if (!session->pterm)
        od_clear_keybuffer();
    return pit417_dismiss(session, 17, 59);
}

static unsigned offer_answer(struct session *session, const char *choices)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen))
        pit417_ansi_show(screen);
    if (session->pterm) {
        pit417_screen_cursor(screen, 17, 59);
        int key = pit417_pterm_answer(session->pterm, choices);
        if (key < 0)
            return 0;
        return key == choices[0] ? 1 : 2;
    }
    for (;;) {
        int key = pit417_ansi_key_at(17, 59);
        if (!key)
            return 0;
        unsigned action = pit417_menu_selection(screen, key);
        if (action == 1 || action == 2)
            return action;
        if (key == 27)
            return 2;
    }
}

static bool tip_bartender(struct session *session, struct tavern_visit *visit)
{
    if (read_le32(session->player.bytes + PIT417_PROFILE_CASH) == 0) {
        visit->notice = "You don't have any tip money!";
        return true;
    }
    unsigned advice = 1 + xp_random(8);
    struct pit417_text *screen = &session->screen;
    bool visible = pit417_text_visible(screen);
    if (visible && (!pit417_menu_load(screen, 14 + advice) || screen->row_count < 4
        || !pit417_game_scene(screen, false, 46)))
        return false;
    if (!debit(session, 1) || (session->pterm && !pit417_pterm_send_byte(session->pterm, advice)))
        return false;
    if (visible) {
        pit417_text_write(screen, 1, 10, 14, screen->menu_rows[0], 56, true, 79);
        for (unsigned i = 1; i <= 3; ++i)
            pit417_text_write(screen, 1, 11 + i, 14, screen->menu_rows[i], 56, true, 78);
        if (session->ega) {
            static const int y[] = {62, 77, 90, 103};
            for (unsigned i = 0; i < sizeof y / sizeof y[0]; ++i)
                pit417_ega_label(session->ega, 1, 69, y[i], 501, screen->menu_rows[i], i ? 14 : 15, 8);
        }
    }
    return dismiss(session);
}

static bool salesman(struct session *session, struct tavern_visit *visit)
{
    static const char *const descriptions[] = {"Hand Weapon", "Range Weapon", "Armor"};
    enum pit417_catalog category = xp_random(3);
    unsigned item = 7 + xp_random(19);
    struct equipment equipment;
    if (!pit417_load_equipment(&session->game, category, item, &equipment))
        return false;
    if (equipment.value < 0) {
        visit->notice = "This item has an invalid price.";
        return !session->pterm;
    }
    uint32_t price = (uint32_t)equipment.value / 2;
    if (!price)
        price = 1;
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    if (link) {
        if (!pit417_pterm_send_word(link, category) || !pit417_pterm_send_word(link, item)
            || !pit417_pterm_send_dword(link, price) || !pit417_pterm_send_string(link, equipment.name))
            return false;
    }
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 41))
            return false;
        char line[39];
        snprintf(line, sizeof line, "I'll trade you this %s", descriptions[category]);
        pit417_text_write(screen, 1, 12, 22, line, 38, true, 78);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 326, 89, 237, line, 14, 8);
        snprintf(line, sizeof line, "for yours and %lu %s", (unsigned long)price, session->game.currency);
        pit417_text_write(screen, 1, 13, 22, line, 38, true, 78);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 326, 102, 237, line, 14, 8);
        snprintf(line, sizeof line, "It is a %s.\"", equipment.name);
        pit417_text_write(screen, 1, 14, 22, line, 38, true, 78);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 326, 115, 237, line, 14, 8);
    }
    unsigned answer = offer_answer(session, "AR");
    if (!answer)
        return false;
    if (answer == 2 || read_le32(session->player.bytes + PIT417_PROFILE_CASH) < price)
        return true;
    if (pit417_text_visible(screen) && !pit417_game_scene(screen, false, 42))
        return false;
    pit417_equip(&session->player, category, item);
    if (!debit(session, price))
        return false;
    if (session->ega) {
        pit417_ega_show(session);
        pit417_ega_effect(session, 61);
        pit417_ega_effect(session, 32);
    }
    return (!link || pit417_pterm_send_equipment(session)) && dismiss(session);
}

static void draw_theft_target(struct pit417_text *screen, int target)
{
    int column = 25 + target;
    int first = column < 31 ? column : 31;
    int last = column > 31 ? column : 31;
    pit417_text_write(screen, 1, 12, column, "\xb3", 0, false, 31);
    for (int col = first; col <= last; ++col) {
        unsigned glyph = 0xc4;
        if (column == 31)
            glyph = 0xb3;
        else if (col == column)
            glyph = column < 31 ? 0xc0 : 0xd9;
        else if (col == 31)
            glyph = column < 31 ? 0xbf : 0xda;
        char cell[2] = {0};
        cell[0] = (char)glyph;
        pit417_text_write(screen, 1, 13, col, cell, 0, false, 79);
    }
}

static int theft_stop(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    if (!session->ega)
        od_sleep(1500);
    od_clear_keybuffer();
    pit417_screen_cursor(screen, 12, 26);
    tODInputEvent input;
    if (pit417_ansi_input(&input, 0, GETIN_NORMAL))
        return 1;
    tODMilliSec delay = od_control.baud && !od_control.od_force_local ? 400 : 50;
    for (int position = 1; position < 31; ++position) {
        pit417_text_write(screen, 1, 12, 25 + position, "\xb1", 0, false, 75);
        if (session->ega)
            pit417_ega_fill(session->ega, 1, 277, 136, 278 + 6 * position, 142, 4);
        pit417_ansi_show(screen);
        if (position < 30) {
            if (pit417_ansi_input(&input, delay, GETIN_NORMAL))
                return position + 1;
        } else {
            od_sleep(delay);
        }
    }
    return 31;
}

static int pterm_theft_stop(struct session *session, unsigned target)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    if (!pit417_pterm_send_byte(link, target) || !pit417_pterm_flush(link))
        return -1;
    od_sleep(1500);
    if (!pit417_pterm_send_byte(link, 1))
        return -1;
    pit417_screen_cursor(screen, 12, 26);
    for (int position = 1; position < 31; ++position) {
        int key = pit417_pterm_poll_key(link, 0);
        if (key < 0)
            return -1;
        if (key > 0)
            return position;
        if (screen->operator_view) {
            pit417_text_write(screen, 1, 12, 25 + position, "\xb1", 0, false, 75);
            if (session->ega)
                pit417_ega_fill(session->ega, 1, 277, 136, 278 + 6 * position, 142, 4);
            pit417_ansi_show(screen);
        }
        od_sleep(50);
    }
    return 31;
}

static bool theft(struct session *session, unsigned encounter)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    bool visible = pit417_text_visible(screen);
    if (visible) {
        if (!pit417_game_scene(screen, false, 42 + encounter) || screen->row_count < 4)
            return false;
        for (unsigned i = 0; i < 2; ++i)
            pit417_text_write(screen, 1, 9 + i, 22, screen->menu_rows[i], 38, true, 79);
    }
    int target = 6 + xp_random(20);
    if (visible) {
        draw_theft_target(screen, target);
        if (session->ega) {
            struct pit417_ega *ega = session->ega;
            int x = 278 + 6 * target;
            pit417_ega_fill(ega, 1, 277, 135, 458, 142, 0);
            pit417_ega_fill(ega, 1, 278, 139, 458, 139, 9);
            for (int tick = 278; tick <= 458; tick += 2) {
                bool major = (tick - 278) % 10 == 0;
                pit417_ega_fill(ega, 1, tick, major ? 136 : 138, tick, major ? 142 : 140, 9);
            }
            pit417_ega_fill(ega, 1, x, 136, x, 142, 11);
            pit417_ega_fill(ega, 1, 266, 147, x, 147, 14);
            pit417_ega_fill(ega, 1, 266, 148, x, 148, 8);
            for (int i = 0; i < 3; ++i)
                pit417_ega_fill(ega, 1, x - i, 143 + i, x + i + 1, 143 + i, 14);
        }
        pit417_ansi_show(screen);
    }
    int stop = link ? pterm_theft_stop(session, target) : theft_stop(session);
    if (stop < 0)
        return false;
    unsigned difference = stop < target ? target - stop : stop - target;
    bool lost = difference > 2;
    if (lost) {
        if (encounter == 1)
            write_le32(session->player.bytes + PIT417_PROFILE_CASH, 0);
        else
            pit417_equip(&session->player, encounter == 2 ? PIT417_RANGED : PIT417_MELEE, 0);
        if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
            return false;
    }
    if (link && (!pit417_pterm_send_word(link, difference)
        || (lost && encounter != 1 && !pit417_pterm_send_equipment(session))))
        return false;
    if (visible) {
        pit417_text_write(screen, 1, 12, 22, screen->menu_rows[lost ? 3 : 2], 38, true, 75);
        pit417_text_write(screen, 1, 13, 26, "", 31, false, 79);
        pit417_text_write(screen, 1, 14, 26, "", 31, false, 79);
        if (session->ega) {
            pit417_ega_fill(session->ega, 1, 171, 135, 468, 148, 7);
            pit417_ega_label(session->ega, 1, 167, 138, 306, screen->menu_rows[lost ? 3 : 2], 11, 8);
        }
    }
    return dismiss(session);
}

static bool stranger(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 47) || screen->row_count < 4)
            return false;
        for (unsigned i = 0; i < 3; ++i)
            pit417_text_write(screen, 1, 9 + i, 22, screen->menu_rows[i], 38, true, 79);
        pit417_text_write(screen, 1, 13, 22, screen->menu_rows[3], 38, true, 75);
    }
    unsigned answer = offer_answer(session, "YN");
    if (answer != 1)
        return answer == 2;

    unsigned roll = 1 + xp_random(100);
    bool alley = roll <= 1;
    if (link) {
        if (!pit417_pterm_send_word(link, roll))
            return false;
    }
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, alley ? 48 : 49) || screen->row_count < 6)
            return false;
        for (unsigned i = 0; i < 5; ++i)
            pit417_text_write(screen, 1, 8 + i, 22, screen->menu_rows[i], 38, true, 79);
        pit417_text_write(screen, 1, 14, 22, screen->menu_rows[5], 38, true, 75);
    }
    if (!dismiss(session))
        return false;
    if (alley) {
        session->departing = true;
        return true;
    }
    return pit417_hire_assassins(session);
}

static bool blackout(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen) && (!pit417_game_scene(screen, false, 50) || screen->row_count < 7))
        return false;
    for (enum pit417_catalog category = PIT417_MELEE; category <= PIT417_ARMOR; ++category)
        pit417_equip(&session->player, category, 0);
    write_le32(session->player.bytes + PIT417_PROFILE_CASH, 0);
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return false;
    if (link && !pit417_pterm_send_equipment(session))
        return false;
    if (pit417_text_visible(screen)) {
        for (unsigned i = 0; i < 7; ++i)
            pit417_text_write(screen, 1, 8 + i, 23, screen->menu_rows[i], 36, true, 79);
    }
    return dismiss(session);
}

static bool send_tavern_catalog(struct session *session)
{
    char names[PIT417_TAVERN_DRINKS][13], prices[4 * PIT417_TAVERN_DRINKS];
    for (unsigned i = 0; i < PIT417_TAVERN_DRINKS; ++i) {
        memcpy(names[i], session->game.tavern_drink_names[i], sizeof names[i]);
        /* Both graphics clients debit the fixed prices locally. */
        write_le32(prices + 4 * i, drink_strength[i]);
    }
    const struct pit417_pterm *link = session->pterm;
    if (!pit417_pterm_send(link, (const char *)names, sizeof names)
        || !pit417_pterm_send(link, prices, sizeof prices))
        return false;
    session->pterm_tavern_catalog = true;
    return true;
}

bool pit417_tavern(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    static const char *const warnings[] = {"That hit the spot!", "You're feeling good now!",
        "The room is spinning!", "You're getting sick!"};
    struct tavern_visit visit = {0};
    bool checkpoint = true;
    if (link && !session->pterm_tavern_catalog && !send_tavern_catalog(session))
        return false;
    for (;;) {
        int column = 0;
        if (pit417_text_visible(&session->screen) && !(column = draw_tavern(session, visit.notice)))
            return false;
        if (checkpoint && !pit417_page_check(session))
            return false;
        checkpoint = false;
        const char *choices = "1234T+-Q";
        if (link && column)
            pit417_screen_cursor(&session->screen, PIT417_PROMPT_ROW, column);
        int key = link ? pit417_pterm_answer(link, choices)
            : pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
        if (key <= 0)
            return false;
        unsigned action = link ? strchr(choices, key) - choices + 1
            : pit417_menu_selection(&session->screen, key);
        if (key == 27 || action == 8)
            return true;
        if (action && action <= PIT417_TAVERN_DRINKS) {
            unsigned drink = action - 1;
            int32_t price = link ? (int32_t)drink_strength[drink] : session->game.tavern_drink_prices[drink];
            uint32_t cash = read_le32(session->player.bytes + PIT417_PROFILE_CASH);
            if (price < 0) {
                visit.notice = "This drink has an invalid price.";
            } else if ((uint32_t)price > cash || (link && drink >= 2 && (uint32_t)price == cash)) {
                visit.notice = "You can't afford that!";
            } else {
                visit.intoxication += drink_strength[drink];
                visit.threshold += drink_strength[drink] + 2;
                visit.draw_pending = true;
                if (!debit(session, (uint32_t)price))
                    return false;
            }
        } else if (action == 5) {
            if (!tip_bartender(session, &visit))
                return false;
        } else if (action == 6 || action == 7) {
            if (!pit417_ansi_bank(session, action == 6))
                return false;
        }

        if (action >= 1 && action <= 7) {
            if (pit417_text_visible(&session->screen) && session->online && !draw_tavern(session, visit.notice))
                return false;
            if (!pit417_page_check(session))
                return false;
        }

        if (!visit.draw_pending)
            continue;
        visit.draw_pending = false;
        if (visit.intoxication >= 30)
            return blackout(session);
        if (pit417_text_visible(&session->screen) && !session->online && action >= 5 && action <= 7
            && !draw_tavern(session, visit.notice))
            return false;
        unsigned band = visit.intoxication < 5 ? 1 : visit.intoxication < 10 ? 2
            : visit.intoxication < 20 ? 3 : 4;
        if (visit.last_warning < band) {
            visit.last_warning = band;
            visit.notice = warnings[band - 1];
            visit.draw_pending = true;
            if (pit417_text_visible(&session->screen)) {
                pit417_text_write(&session->screen, 1, 2, 41, visit.notice, 39, true, 52);
                if (session->ega)
                    pit417_ega_field(session->ega, 7, 121, 269, 0, 15, visit.notice);
                pit417_ansi_show(&session->screen);
            }
        }
        unsigned roll = 1 + xp_random(100);
        if (link && !pit417_pterm_send_word(link, roll))
            return false;
        if (roll >= visit.threshold)
            continue;
        visit.threshold = 0;
        checkpoint = true;
        unsigned encounter = xp_random(5);
        if (link && !pit417_pterm_send_byte(link, encounter))
            return false;
        if (encounter == 0) {
            if (!salesman(session, &visit))
                return false;
        } else if (encounter <= 3) {
            if (!theft(session, encounter))
                return false;
        } else {
            if (!stranger(session))
                return false;
            if (session->departing)
                return true;
        }
    }
}
