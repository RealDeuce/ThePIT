#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "combat.h"
#include "ega.h"
#include "pterm_ui.h"

enum rank_action { RANK_VIEW, RANK_CHALLENGE, RANK_HIRE };

static void draw_rank(struct session *session, int row, unsigned position,
    const struct pit417_rank_row *entry, bool hire)
{
    struct pit417_text *screen = &session->screen;
    struct pit417_ega *ega = session->ega;
    int y = 32 + 10 * (row - 3);
    static const char *const labels[] = {"DEAD", "ALIVE", "BUSY", "COMBAT"};
    static const uint8_t colors[] = {7, 14, 4, 12};
    const char *player = entry->player.bytes;
    unsigned status = (uint8_t)entry->rank[14];
    uint8_t attr = status ? 14 : 7;
    char text[37];
    snprintf(text, sizeof text, "%5u", position);
    pit417_text_write(screen, 1, row, 2, text, 0, false, attr);
    if (ega)
        pit417_ega_label(ega, 1, 25, y, 0, text, attr, 8);
    snprintf(text, sizeof text, "%.36s", player + PIT417_PROFILE_ALIAS);
    pit417_text_write(screen, 1, row, 10, text, 0, false, attr);
    if (ega)
        pit417_ega_label(ega, 1, 80, y, 0, text, attr, 8);
    snprintf(text, sizeof text, "%7lu", (unsigned long)read_le32(entry->rank + 6));
    pit417_text_write(screen, 1, row, 48, text, 0, false, attr);
    if (ega)
        pit417_ega_label(ega, 1, 399, y, 0, text, attr, 8);
    snprintf(text, sizeof text, "%7lu", (unsigned long)read_le32(entry->rank + 10));
    pit417_text_write(screen, 1, row, 58, text, 0, false, attr);
    if (ega)
        pit417_ega_label(ega, 1, 470, y, 0, text, attr, 8);
    if (hire && (status == 1 || status == 2)) {
        unsigned total = pit417_count_assassins(&entry->player);
        if (total > 0 && total < PIT417_ASSASSIN_LIMIT)
            snprintf(text, sizeof text, "%u SENT", total);
        else
            strcpy(text, total ? "MAXIMIZED" : "NONE SENT");
        attr = total >= PIT417_ASSASSIN_LIMIT ? 12 : total ? 11 : 14;
    } else if (status < sizeof colors) {
        strcpy(text, labels[status]);
        attr = colors[status];
    } else {
        if (status == 4)
            snprintf(text, sizeof text, "NODE %u", (unsigned)read_le16(player + PIT417_PROFILE_NODE));
        else
            strcpy(text, "ERROR");
        attr = 12;
    }
    pit417_text_write(screen, 1, row, 71, text, 0, false, attr);
    if (ega)
        pit417_ega_label(ega, 1, 541, y, 0, text, attr, 8);
}

static bool rank_notice(struct session *session, const char *message, const char *instruction)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 81))
            return false;
        pit417_text_write(screen, 1, 11, 27, message, 0, false, 79);
        pit417_text_write(screen, 1, 12, 27, instruction, 0, false, 79);
        if (session->ega) {
            pit417_ega_label(session->ega, 1, 198, 83, 242, message, 15, 8);
            pit417_ega_label(session->ega, 1, 198, 94, 242, instruction, 15, 8);
        }
        pit417_ansi_show(screen);
    }
    if (!session->pterm)
        od_clear_keybuffer();
    return pit417_dismiss(session, 16, 60);
}

static bool pay_to_view(struct session *session, uint32_t price)
{
    char *cash = session->player.bytes + PIT417_PROFILE_CASH;
    write_le32(cash, read_le32(cash) - price);
    return pit417_save_session_player(session) == PIT417_PLAYER_OK;
}

static bool show_paid_view(struct session *session, const char *rival, uint32_t price)
{
    static const unsigned gear[] = {PIT417_PROFILE_MELEE, PIT417_PROFILE_RANGED, PIT417_PROFILE_ARMOR};
    struct equipment equipment[3];
    for (enum pit417_catalog kind = PIT417_MELEE; kind <= PIT417_ARMOR; ++kind) {
        if (!pit417_load_equipment(&session->game, kind, (uint8_t)rival[gear[kind]], &equipment[kind]))
            return false;
    }

    char text[37];
    snprintf(text, sizeof text, "%.36s", rival + PIT417_PROFILE_ALIAS);
    const struct pit417_pterm *link = session->pterm;
    if (link) {
        if (!pay_to_view(session, price) || !pit417_pterm_send_string(link, text))
            return false;
        for (enum pit417_catalog kind = PIT417_MELEE; kind <= PIT417_ARMOR; ++kind) {
            if (!pit417_pterm_send_string(link, equipment[kind].name))
                return false;
        }
        if (!pit417_pterm_send(link, rival + PIT417_PROFILE_WINS, 4)
            || !pit417_pterm_send(link, rival + PIT417_PROFILE_LOSSES, 4)
            || !pit417_pterm_send(link, rival + PIT417_PROFILE_CASH, 4))
            return false;
    }

    struct pit417_text *screen = &session->screen;
    if (!pit417_text_visible(screen))
        return pit417_dismiss(session, 16, 60);
    if (!pit417_game_scene(screen, false, 84))
        return false;
    pit417_text_write(screen, 1, 8, 23, text, 37, true, 110);
    struct pit417_ega *ega = session->ega;
    if (ega) {
        pit417_ega_font(ega, "CHG9.FNT");
        pit417_ega_panel(ega, 158, 43, 479, 53, 4);
        pit417_ega_label(ega, 1, 160, 45, 318, text, 15, 15);
    }
    for (enum pit417_catalog kind = PIT417_MELEE; kind <= PIT417_ARMOR; ++kind) {
        pit417_text_write(screen, 1, 9 + kind, 36, equipment[kind].name, 0, false, 79);
        if (ega)
            pit417_ega_label(ega, 1, 236, 59 + kind * 11, 0, equipment[kind].name, 11, 11);
    }
    int32_t wins = (int32_t)read_le32(rival + PIT417_PROFILE_WINS);
    int32_t losses = (int32_t)read_le32(rival + PIT417_PROFILE_LOSSES);
    int64_t total = (int64_t)wins + losses;
    snprintf(text, sizeof text, "%ld", (long)wins);
    pit417_text_write(screen, 1, 12, 36, text, 0, false, 79);
    if (ega)
        pit417_ega_label(ega, 1, 236, 92, 0, text, 11, 11);
    snprintf(text, sizeof text, "%ld", (long)losses);
    pit417_text_write(screen, 1, 12, 51, text, 0, false, 79);
    if (ega)
        pit417_ega_label(ega, 1, 236, 103, 0, text, 11, 11);
    float percentage = wins > 0 && total > 0 ? (float)(100.0 * wins / total) : 0.0f;
    snprintf(text, sizeof text, "%05.2f%%", (double)percentage);
    pit417_text_write(screen, 1, 13, 36, text, 0, false, 79);
    if (ega) {
        snprintf(text, sizeof text, "%3.0f%%", (double)percentage);
        pit417_ega_label(ega, 1, 236, 114, 0, text, 11, 11);
    }
    snprintf(text, sizeof text, "%ld %s", (long)(int32_t)read_le32(rival + PIT417_PROFILE_CASH),
        session->game.abbreviation);
    pit417_text_write(screen, 1, 14, 36, text, 0, false, 79);
    if (ega)
        pit417_ega_label(ega, 1, 236, 125, 0, text, 11, 11);
    if (!link && !pay_to_view(session, price))
        return false;
    pit417_ansi_show(screen);
    if (!link)
        od_clear_keybuffer();
    return pit417_dismiss(session, 16, 60);
}

static bool offer_view(struct session *session, const char *rival)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen) && !pit417_game_scene(screen, false, 83))
        return false;
    int level = (int16_t)read_le16(rival + PIT417_PROFILE_LEVEL);
    uint32_t price = (uint32_t)(level > 0 ? level : 0) * (10 + pit417_roll_sum(1, 10));
    if (pit417_text_visible(screen)) {
        char text[37];
        snprintf(text, sizeof text, " you %lu %s(s).'", (unsigned long)price, session->game.currency);
        pit417_text_write(screen, 1, 14, 24, text, 0, false, 78);
        if (session->ega) {
            char label[64];
            snprintf(label, sizeof label, "Well that will cost you %lu %s(s).'",
                (unsigned long)price, session->game.currency);
            pit417_ega_label(session->ega, 1, 164, 134, 0, label, 14, 8);
        }
        pit417_ansi_show(screen);
    }
    if (link) {
        if (!pit417_pterm_send_dword(link, price))
            return false;
        pit417_screen_cursor(screen, 18, 63);
        for (;;) {
            int key = pit417_pterm_answer(link, "AR");
            if (key < 0)
                return false;
            if (key == 'R')
                return true;
            if (price <= read_le32(session->player.bytes + PIT417_PROFILE_CASH))
                return show_paid_view(session, rival, price);
        }
    }
    for (;;) {
        int key = pit417_ansi_key_at(18, 63);
        unsigned action = pit417_menu_selection(screen, key);
        if (!key)
            return false;
        if (key == 27 || action == 2)
            return true;
        if (action == 1 && price <= read_le32(session->player.bytes + PIT417_PROFILE_CASH))
            return show_paid_view(session, rival, price);
    }
}

static enum pit417_player_result offer_assassins(struct session *session,
    const struct pit417_profile *target, uint16_t revision)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    bool visible = pit417_text_visible(screen);
    if (visible && (!pit417_game_scene(screen, false, 88) || screen->action_count < PIT417_ASSASSIN_TYPES + 1))
        return PIT417_PLAYER_ERROR;
    char text[PIT417_PLAYER_NAME_SIZE + 1];
    snprintf(text, sizeof text, "%.36s", target->bytes + PIT417_PROFILE_ALIAS);
    if (link) {
        if (!pit417_pterm_send_string(link, text))
            return PIT417_PLAYER_ERROR;
    }
    if (visible) {
        pit417_text_write(screen, 1, 9, 28, text, 0, false, 79);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 163, 25, 0, text, 15, 8);
    }
    for (unsigned i = 0; i < PIT417_ASSASSIN_TYPES; ++i) {
        char enemy[PIT417_ENEMY_SIZE];
        if (!pit417_read_catalog(&session->game, PIT417_ENEMY, session->game.assassin_ids[i],
                enemy, sizeof enemy))
            return PIT417_PLAYER_ERROR;
        if (link) {
            snprintf(text, sizeof text, "%.20s", enemy);
            if (!pit417_pterm_send_string(link, text) || !pit417_pterm_send_byte(link, (uint8_t)enemy[0x88]))
                return PIT417_PLAYER_ERROR;
        }
        if (!visible)
            continue;
        snprintf(text, sizeof text, "<%c>%.20s", screen->actions[i].key, enemy);
        pit417_text_write(screen, 1, 11 + i, 21, text, 0, false, 79);
        text[3] = '\0';
        pit417_text_write(screen, 1, 11 + i, 21, text, 0, false, 78);
        int32_t price = session->game.assassin_prices[i];
        if (price < 0)
            strcpy(text, "Unavailable");
        else
            snprintf(text, sizeof text, "%ld %s", (long)price, session->game.abbreviation);
        pit417_text_write(screen, 1, 11 + i, 49, text, 0, false, 75);
        if (session->ega) {
            int x = 95 + 229 * (int)(i / 2), y = 43 + 56 * (int)(i % 2);
            pit417_ega_portrait(session->ega, x, y, (uint8_t)enemy[0x88]);
            pit417_ega_label(session->ega, 1, x + 157, y + 15, 0, text, 14, 8);
            snprintf(text, sizeof text, "%.20s", enemy);
            pit417_ega_option_label(session->ega, i, text);
        }
    }
    if (visible)
        pit417_ansi_show(screen);
    if (link)
        pit417_screen_cursor(screen, 17, 60);
    for (;;) {
        const char *choices = "1234C";
        int key = link ? pit417_pterm_answer(link, choices) : pit417_ansi_key_at(17, 60);
        if (key <= 0)
            return PIT417_PLAYER_ERROR;
        unsigned action = link ? strchr(choices, key) - choices + 1 : pit417_menu_selection(screen, key);
        if (key == 27 || action == PIT417_ASSASSIN_TYPES + 1)
            return PIT417_PLAYER_OK;
        if (!action || action > PIT417_ASSASSIN_TYPES)
            continue;
        unsigned slot = action - 1;
        int32_t price = session->game.assassin_prices[slot];
        uint32_t cash = read_le32(session->player.bytes + PIT417_PROFILE_CASH);
        if (price < 0 || (uint32_t)price >= cash)
            continue;
        struct pit417_profile purchaser = session->player, updated = *target;
        write_le32(purchaser.bytes + PIT417_PROFILE_CASH, cash - (uint32_t)price);
        ++updated.bytes[PIT417_PROFILE_ASSASSINS + slot];
        enum pit417_player_result result = pit417_save_pair(session->config.multiline,
            &session->saved, &purchaser, target, &updated, &revision);
        if (result == PIT417_PLAYER_OK)
            session->saved = session->player = purchaser;
        return result;
    }
}

static bool choose_rank(struct session *session, uint16_t displayed_revision, enum rank_action action,
    bool *reload)
{
    struct pit417_text *screen = &session->screen;
    const char *player = session->player.bytes;
    struct pit417_rank_row row;
    struct pit417_rank_page selection;
    selection.rows = &row;
    if (action == RANK_CHALLENGE && (uint8_t)player[PIT417_PROFILE_CHALLENGES] >= PIT417_DAILY_CHALLENGES)
        return rank_notice(session, "You can't challenge more than", "three players per day.");
    pit417_text_copy(screen, 1, 2, 1, 1, PIT417_PROMPT_ROW, 80);
    if (session->ega)
        pit417_ega_copy_page(session->ega, 1, 2);
    for (;;) {
        if (session->ega)
            pit417_ega_copy_page(session->ega, 2, 1);
        pit417_text_copy(screen, 2, 1, 1, 1, PIT417_PROMPT_ROW, 80);
        if (!pit417_game_scene(screen, false, action == RANK_HIRE ? 87 : action == RANK_CHALLENGE ? 85 : 82))
            return false;
        pit417_ansi_show(screen);
        char rank[5] = "";
        unsigned edited = session->ega ? pit417_ega_edit(session, rank, 4, true, 299, 159, 42, 14, 0)
            : pit417_ansi_edit_line(screen, rank, 20, 38, 4, true, 14, 14);
        if (edited != EDIT_RETURN_ACCEPT)
            return !session->ega || edited == EDIT_RETURN_CANCEL;
        unsigned position = (unsigned)strtoul(rank, NULL, 10);
        if (!position)
            return true;
        if (!pit417_read_ranks(session->config.multiline, position, 1, &selection))
            return false;
        if (selection.revision != displayed_revision) {
            *reload = true;
            return rank_notice(session, "The rankings have changed.", "Select a rank from the new list.");
        }
        const struct pit417_rank_row *entry = &row;
        const char *rival = entry->player.bytes;
        const char *refusal = NULL, *instruction = "Try again...";
        if (!selection.count)
            refusal = "That player does not EXIST.";
        else if (read_le16(rival + PIT417_PROFILE_NUMBER) == read_le16(player + PIT417_PROFILE_NUMBER)) {
            if (action == RANK_HIRE) {
                refusal = "Assassinate yourself? Are you";
                instruction = "nuts? Try again...";
            } else {
                refusal = action == RANK_CHALLENGE ? "You can't challenge YOURSELF." : "Why would you view YOURSELF?";
            }
        } else if (rival[PIT417_PROFILE_STATE] == 0)
            refusal = action == RANK_HIRE ? "That player is already DEAD." : action == RANK_CHALLENGE
                ? "You can't fight DEAD players." : "You can't view a DEAD player.";
        else if (action == RANK_HIRE) {
            if (entry->rank[14] == 4 || read_le16(rival + PIT417_PROFILE_NODE)) {
                refusal = "We cannot attack a player";
                instruction = "while they are ONLINE.";
            } else if (pit417_count_assassins(&entry->player) >= PIT417_ASSASSIN_LIMIT) {
                refusal = "All Assassins have already";
                instruction = "been sent to kill that player.";
            }
        } else if (action == RANK_CHALLENGE) {
            int level = (int16_t)read_le16(rival + PIT417_PROFILE_LEVEL);
            if (level <= 0 || (int16_t)read_le16(player + PIT417_PROFILE_LEVEL) / 2 > level) {
                refusal = "You can't fight that WEAKLING.";
            } else if (entry->rank[14] == 4 || read_le16(rival + PIT417_PROFILE_NODE)) {
                refusal = "That player is ONLINE. Enter";
                instruction = "MULTILINE CHAT/ARENA to fight.";
            } else if (rival[PIT417_PROFILE_STATE] != 1) {
                refusal = "Player is already in BATTLE.";
            }
        }
        if (refusal) {
            if (!rank_notice(session, refusal, instruction))
                return false;
        } else {
            pit417_text_copy(screen, 2, 1, 1, 1, PIT417_PROMPT_ROW, 80);
            if (action == RANK_VIEW)
                return offer_view(session, rival);
            enum pit417_player_result result = action == RANK_HIRE
                ? offer_assassins(session, &entry->player, selection.revision)
                : pit417_offline_challenge(session, entry, selection.revision);
            if (result == PIT417_PLAYER_CHANGED)
                return rank_notice(session, "The rankings have changed.", "Select a rank from the new list.");
            return result == PIT417_PLAYER_OK;
        }
    }
}

static int prepare_rank_menu(struct session *session, bool hire, bool menu)
{
    struct pit417_text *screen = &session->screen;
    pit417_text_clear(screen);
    if (!pit417_game_scene(screen, false, hire ? 86 : 80) || !screen->row_count)
        return 0;
    pit417_text_menu_title(screen, screen->menu_rows[0]);
    if (!menu) {
        for (int row = 16; row <= 22; ++row)
            pit417_text_write(screen, 1, row, 1, "", 80, false, 7);
    }
    return pit417_ansi_prompt(screen, session->config.show_time);
}

static void show_rank_page(struct session *session, const struct pit417_rank_page *page,
    unsigned first, bool hire)
{
    if (session->ega)
        pit417_ega_font(session->ega, "CHG9.FNT");
    for (unsigned i = 0; i < page->count; ++i)
        draw_rank(session, 3 + i, first + i, &page->rows[i], hire);
    pit417_ansi_show(&session->screen);
}

static bool send_rank_page(struct session *session, struct pit417_rank_page *page, unsigned first, bool hire)
{
    const struct pit417_pterm *link = session->pterm;
    if (!pit417_read_ranks(session->config.multiline, first, PIT417_RANK_PAGE_ROWS, page))
        return false;
    if (!pit417_pterm_send_word(link, page->total)
        || !pit417_pterm_send_word(link, first + page->count - 1)
        || !pit417_pterm_send_word(link, first))
        return false;
    for (unsigned i = 0; i < page->count; ++i) {
        const struct pit417_rank_row *entry = &page->rows[i];
        char name[PIT417_PLAYER_NAME_SIZE + 1];
        snprintf(name, sizeof name, "%.36s", entry->player.bytes + PIT417_PROFILE_ALIAS);
        if (!pit417_pterm_send(link, entry->rank, sizeof entry->rank)
            || !pit417_pterm_send_string(link, name)
            || !pit417_pterm_send(link, entry->player.bytes + PIT417_PROFILE_NODE, 2)
            || (hire && !pit417_pterm_send_word(link, pit417_count_assassins(&entry->player))))
            return false;
    }
    return true;
}

static bool send_rank_target(const struct pit417_pterm *link, enum rank_action action,
    const struct pit417_rank_row *target, unsigned number, unsigned status, unsigned assassins)
{
    if (!pit417_pterm_send_word(link, number))
        return false;
    if (action == RANK_VIEW)
        return pit417_pterm_send_byte(link, status);
    if (!pit417_pterm_send_byte(link, (uint8_t)target->rank[14]))
        return false;
    if (action == RANK_HIRE)
        return pit417_pterm_send_byte(link, status) && pit417_pterm_send_word(link, assassins);
    return pit417_pterm_send(link, target->player.bytes + PIT417_PROFILE_LEVEL, 2)
        && pit417_pterm_send_byte(link, status);
}

static bool pterm_choose_rank(struct session *session, struct pit417_rank_page *page,
    unsigned first, enum rank_action action)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    struct pit417_rank_row row, fresh;
    struct pit417_rank_page selection = {0}, refreshed = {0};
    selection.rows = &row;
    refreshed.rows = &fresh;
    const char *player = session->player.bytes;
    bool hire = action == RANK_HIRE;
    if (screen->operator_view)
        pit417_text_copy(screen, 1, 2, 1, 1, PIT417_PROMPT_ROW, 80);
    if (session->ega)
        pit417_ega_copy_page(session->ega, 1, 2);
    for (;;) {
        if (session->ega)
            pit417_ega_copy_page(session->ega, 2, 1);
        if (screen->operator_view)
            pit417_text_copy(screen, 2, 1, 1, 1, PIT417_PROMPT_ROW, 80);
        char rank[5] = "";
        if (!pit417_show_scene(screen, false, hire ? 87 : action == RANK_CHALLENGE ? 85 : 82)
            || !pit417_pterm_edit_field(session, rank, sizeof rank, true, 20, 38, 4, 14))
            return false;
        unsigned position = (unsigned)strtoul(rank, NULL, 10);
        if (!position)
            return true;
        if (position > page->total) {
            if (!rank_notice(session, "That player does not EXIST.", "Try again..."))
                return false;
            continue;
        }
        if (!pit417_read_ranks(session->config.multiline, position, 1, &selection) || !selection.count)
            return false;
        const char *rival = row.player.bytes;
        unsigned number = read_le16(rival + PIT417_PROFILE_NUMBER);
        unsigned state = (uint8_t)rival[PIT417_PROFILE_STATE];
        unsigned assassins = pit417_count_assassins(&row.player);
        if (!send_rank_target(link, action, &row, number, state, assassins))
            return false;
        const char *refusal = NULL, *instruction = "Try again...";
        if (number == read_le16(player + PIT417_PROFILE_NUMBER)) {
            refusal = hire ? "Assassinate yourself? Are you" : action == RANK_CHALLENGE
                ? "You can't challenge YOURSELF." : "Why would you view YOURSELF?";
            if (hire)
                instruction = "nuts? Try again...";
        } else if (state == 0) {
            refusal = hire ? "That player is already DEAD." : action == RANK_CHALLENGE
                ? "You can't fight DEAD players." : "You can't view a DEAD player.";
        } else if (hire && row.rank[14] == 4) {
            refusal = "We cannot attack a player";
            instruction = "while they are ONLINE.";
        } else if (hire && assassins >= PIT417_ASSASSIN_LIMIT) {
            refusal = "All Assassins have already";
            instruction = "been sent to kill that player.";
        } else if (action == RANK_CHALLENGE) {
            int minimum = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL) / 2;
            if ((int16_t)read_le16(rival + PIT417_PROFILE_LEVEL) < minimum) {
                refusal = "You can't fight that WEAKLING.";
            } else if (row.rank[14] == 4) {
                refusal = "That player is ONLINE. Enter";
                instruction = "MULTILINE CHAT/ARENA to fight.";
            } else if (state != 1) {
                refusal = "Player is already in BATTLE.";
            }
        }
        if (refusal) {
            if (!rank_notice(session, refusal, instruction))
                return false;
            continue;
        }
        if (action == RANK_VIEW)
            return offer_view(session, rival);
        if (!pit417_read_ranks(session->config.multiline, position, 1, &refreshed))
            return false;
        bool changed = !refreshed.count || selection.revision != page->revision
            || refreshed.revision != selection.revision
            || memcmp(fresh.player.bytes, row.player.bytes, sizeof row.player.bytes) != 0;
        if (!changed && action == RANK_CHALLENGE) {
            if ((uint8_t)player[PIT417_PROFILE_CHALLENGES] >= PIT417_DAILY_CHALLENGES) {
                return pit417_pterm_send_byte(link, 0) && pit417_pterm_send_word(link, number)
                    && pit417_pterm_send_byte(link, (uint8_t)fresh.rank[14]) && pit417_pterm_send_byte(link, 3)
                    && rank_notice(session, "You can't challenge more than", "three players per day.");
            }
            enum pit417_player_result result = pit417_offline_challenge(session, &fresh, refreshed.revision);
            if (result == PIT417_PLAYER_OK)
                return session->departing || send_rank_page(session, page, first, false);
            if (result != PIT417_PLAYER_CHANGED)
                return false;
            changed = true;
        }
        if (!pit417_pterm_send_byte(link, changed))
            return false;
        if (changed)
            return send_rank_page(session, page, first, false)
                && rank_notice(session, "The rankings have changed.", "Select a rank from the new list.");
        if (hire) {
            if (offer_assassins(session, &fresh.player, refreshed.revision) != PIT417_PLAYER_OK)
                return false;
            return send_rank_page(session, page, first, true);
        }
        return false;
    }
}

static bool send_assassin_catalog(struct session *session)
{
    char types[2 * PIT417_ASSASSIN_TYPES], prices[4 * PIT417_ASSASSIN_TYPES];
    for (unsigned i = 0; i < PIT417_ASSASSIN_TYPES; ++i) {
        write_le16(types + 2 * i, session->game.assassin_ids[i]);
        write_le32(prices + 4 * i, (uint32_t)session->game.assassin_prices[i]);
    }
    if (!pit417_pterm_send(session->pterm, types, sizeof types)
        || !pit417_pterm_send(session->pterm, prices, sizeof prices))
        return false;
    session->pterm_assassin_catalog = true;
    return true;
}

static bool pterm_rankings(struct session *session, bool hire)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    struct pit417_rank_row rows[PIT417_RANK_PAGE_ROWS];
    struct pit417_rank_page page = {0};
    page.rows = rows;
    unsigned first = 1;
    if (hire) {
        if (!session->pterm_assassin_catalog && !send_assassin_catalog(session))
            return false;
    } else if (!pit417_page_check(session)) {
        return false;
    }
    if (!send_rank_page(session, &page, first, hire))
        return false;
    for (;;) {
        if (screen->operator_view) {
            int column = prepare_rank_menu(session, hire, screen->menu_type != 2);
            if (!column)
                return false;
            show_rank_page(session, &page, first, hire);
            pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
        }
        int key = pit417_pterm_answer(link, hire ? "TBPNAQ" : "TBPNVCQ");
        if (key < 0)
            return false;
        if (key == 'Q')
            return true;
        if (key == 'V' || key == 'C' || key == 'A') {
            enum rank_action action = hire ? RANK_HIRE : key == 'V' ? RANK_VIEW : RANK_CHALLENGE;
            if (!pterm_choose_rank(session, &page, first, action))
                return false;
            if (session->departing)
                return true;
        } else {
            unsigned next = first;
            if (key == 'T')
                next = 1;
            else if (key == 'B')
                next = page.total > PIT417_RANK_PAGE_ROWS ? page.total - (PIT417_RANK_PAGE_ROWS - 1) : 1;
            else if (key == 'P')
                next = first > PIT417_RANK_PAGE_ROWS ? first - PIT417_RANK_PAGE_ROWS : 1;
            else if (first + PIT417_RANK_PAGE_ROWS <= page.total)
                next = first + PIT417_RANK_PAGE_ROWS;
            if ((next != first || key == 'T' || key == 'B')
                && !send_rank_page(session, &page, next, hire))
                return false;
            first = next;
        }
        if (!hire && !pit417_page_check(session))
            return false;
    }
}

static bool rankings(struct session *session, bool hire)
{
    enum { ROWS = PIT417_RANK_PAGE_ROWS };
    struct pit417_text *screen = &session->screen;
    struct pit417_rank_row rows[ROWS];
    struct pit417_rank_page page;
    page.rows = rows;
    unsigned first = 1;
    bool menu = screen->menu_type != 2;
    bool opening = true, check_after_draw = false, reload = true;
    while (!session->departing) {
        int column = prepare_rank_menu(session, hire, menu);
        if (!column)
            return false;
        if (opening && !hire && session->online) {
            pit417_ansi_show(screen);
            if (!pit417_page_check(session))
                return false;
        }
        opening = false;
        if (reload && !pit417_read_ranks(session->config.multiline, first, ROWS, &page))
            return false;
        if (first > page.total && first != 1) {
            first = 1;
            continue;
        }
        show_rank_page(session, &page, first, hire);
        if (check_after_draw && !pit417_page_check(session))
            return false;
        unsigned action;
        for (;;) {
            int key = pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
            if (!key)
                return false;
            if (key == 27)
                return true;
            action = pit417_menu_selection(screen, key);
            if (key == '?' || action == 63) {
                if (!menu) {
                    menu = true;
                    column = prepare_rank_menu(session, hire, menu);
                    if (!column)
                        return false;
                    show_rank_page(session, &page, first, hire);
                }
            } else if ((action == 3 && first == 1) || (action == 4 && first + ROWS > page.total)) {
                if (!hire && !pit417_page_check(session))
                    return false;
            } else if (action) {
                break;
            }
        }
        check_after_draw = !hire && action >= 1 && action <= 6;
        reload = true;
        switch (action) {
        case 1: first = 1; break;
        case 2: first = page.total > ROWS ? page.total - (ROWS - 1) : 1; break;
        case 3: first = first > ROWS ? first - ROWS : 1; break;
        case 4: first += ROWS; break;
        case 5: case 6: {
            if (hire && action == 6)
                return true;
            enum rank_action selection = hire ? RANK_HIRE : action == 6 ? RANK_CHALLENGE : RANK_VIEW;
            reload = selection != RANK_VIEW;
            if (!choose_rank(session, page.revision, selection, &reload))
                return false;
            break;
        }
        case 7: return true;
        }
    }
    return true;
}

bool pit417_rankings(struct session *session)
{
    return session->pterm ? pterm_rankings(session, false) : rankings(session, false);
}

bool pit417_hire_assassins(struct session *session)
{
    return session->pterm ? pterm_rankings(session, true) : rankings(session, true);
}
