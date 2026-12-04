#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "genwrap.h"
#include "packedio.h"
#include "ansi.h"
#include "ega.h"
#include "pterm_ui.h"
#include "xpbeep.h"

enum game_kind { BLACKJACK, STUD, ROULETTE, CRAPS, BANDIT };
enum { MAX_WAGER = 25000, HAND_SIZE = 5, DECK_SIZE = 52, WHEEL_POCKETS = 38, BALL_POSITIONS = 12, EGA_BALL_POSITIONS = 24 };

struct blackjack_hand {
    uint8_t player[HAND_SIZE], dealer[HAND_SIZE];
    unsigned player_count, dealer_count;
    bool active, insurance_available, insured;
};

struct roulette_wheel {
    uint8_t pockets[WHEEL_POCKETS];
    uint8_t row[BALL_POSITIONS], column[BALL_POSITIONS];
    uint16_t x[EGA_BALL_POSITIONS], y[EGA_BALL_POSITIONS];
    unsigned pocket, ball, number;
    bool even;
};

struct gambling_game {
    struct session *session;
    enum game_kind kind;
    uint32_t wager;
    const char *result, *detail;
    union {
        struct blackjack_hand blackjack;
        struct { uint8_t cards[HAND_SIZE]; bool dealt; } stud;
        struct roulette_wheel wheel;
        struct { unsigned left, right; char point[16]; } craps;
        unsigned reels[3];
    } state;
};

static uint32_t cash_on_hand(const struct gambling_game *game)
{
    return read_le32(game->session->player.bytes + PIT417_PROFILE_CASH);
}

/* Insurance and the hand result use separately capped adjustments. */
static void adjust_cash(struct gambling_game *game, int32_t change)
{
    int32_t cash = (int32_t)cash_on_hand(game) + change;
    if (cash < 0)
        cash = 0;
    if (cash > PIT417_MONEY_MAX)
        cash = PIT417_MONEY_MAX;
    write_le32(game->session->player.bytes + PIT417_PROFILE_CASH, cash);
}

static unsigned card_rank(unsigned card)
{
    return card % 13 + 1;
}

static void shuffle_deck(uint8_t shuffled[DECK_SIZE])
{
    uint8_t remaining[DECK_SIZE];
    for (unsigned i = 0; i < DECK_SIZE; ++i)
        remaining[i] = i;
    for (unsigned i = 0; i < DECK_SIZE; ++i) {
        unsigned length = DECK_SIZE - i;
        unsigned ordinal = xp_random(length);
        shuffled[i] = remaining[ordinal];
        memmove(remaining + ordinal, remaining + ordinal + 1, length - ordinal - 1);
    }
}

static unsigned blackjack_total(const uint8_t *cards, unsigned count)
{
    unsigned total = 0;
    bool ace = false;
    for (unsigned i = 0; i < count; ++i) {
        unsigned rank = card_rank(cards[i]);
        ace |= rank == 1;
        total += rank > 10 ? 10 : rank;
    }
    return ace && total <= 11 ? total + 10 : total;
}

enum poker_rank { HIGH_CARD, ONE_PAIR, TWO_PAIR, THREE_KIND, STRAIGHT,
    FLUSH, FULL_HOUSE, FOUR_KIND, STRAIGHT_FLUSH, ROYAL_FLUSH };

static enum poker_rank poker_rank(const uint8_t cards[HAND_SIZE])
{
    unsigned count[14] = {0};
    bool flush = true;
    for (unsigned i = 0; i < HAND_SIZE; ++i) {
        ++count[card_rank(cards[i])];
        flush &= cards[i] / 13 == cards[0] / 13;
    }
    unsigned pairs = 0, largest = 0, lowest = 0, highest = 0;
    for (unsigned rank = 1; rank <= 13; ++rank) {
        if (count[rank] == 0)
            continue;
        if (lowest == 0)
            lowest = rank;
        highest = rank;
        pairs += count[rank] == 2;
        if (count[rank] > largest)
            largest = count[rank];
    }
    bool high_ace = count[1] && count[10] && count[11] && count[12] && count[13];
    bool straight = largest == 1 && highest - lowest == HAND_SIZE - 1;
    if (flush && high_ace)
        return ROYAL_FLUSH;
    if (flush && straight)
        return STRAIGHT_FLUSH;
    if (largest == 4)
        return FOUR_KIND;
    if (largest == 3 && pairs)
        return FULL_HOUSE;
    if (flush)
        return FLUSH;
    if (straight || high_ace)
        return STRAIGHT;
    if (largest == 3)
        return THREE_KIND;
    if (pairs == 2)
        return TWO_PAIR;
    return pairs == 1 ? ONE_PAIR : HIGH_CARD;
}

static int reel_multiplier(const unsigned reels[3])
{
    bool match_first = reels[0] == reels[1] || reels[0] == reels[2];
    bool match_last = reels[1] == reels[2];
    if (!match_first && !match_last)
        return -1;
    unsigned symbol = match_first ? reels[0] : reels[1];
    if (match_first && match_last)
        return symbol == 0 ? 25 : symbol == 10 ? 20 : symbol == 1 ? 15 : 10;
    return symbol == 0 ? 5 : symbol == 10 ? 3 : symbol == 1 ? 2 : 1;
}

static bool load_wheel(struct roulette_wheel *wheel)
{
    char raw[220];
    FILE *file = pit417_open(NULL, "ROULETTE.NDF", "rb");
    if (!file)
        return false;
    bool read = fread(raw, 1, sizeof raw, file) == sizeof raw && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0 || !read)
        return false;
    for (unsigned i = 0; i < WHEEL_POCKETS; ++i) {
        unsigned pocket = read_le16(raw + 2 * i);
        if (pocket > 36)
            return false;
        wheel->pockets[i] = pocket;
    }
    for (unsigned i = 0; i < BALL_POSITIONS; ++i) {
        unsigned row = read_le16(raw + 172 + 4 * i), column = read_le16(raw + 174 + 4 * i);
        if (row < 1 || row > 14 || column < 41 || column > 80)
            return false;
        wheel->row[i] = row;
        wheel->column[i] = column;
    }
    for (unsigned i = 0; i < EGA_BALL_POSITIONS; ++i) {
        unsigned x = read_le16(raw + 76 + 4 * i), y = read_le16(raw + 78 + 4 * i);
        if (x > PIT417_EGA_WIDTH - 12 || y > PIT417_EGA_HEIGHT - 6)
            return false;
        wheel->x[i] = x;
        wheel->y[i] = y;
    }
    wheel->number = 1;
    wheel->even = true;
    return true;
}

static void draw_card_back(struct pit417_text *screen, int row, unsigned slot)
{
    int column = 49 + 5 * (int)slot;
    for (int i = 0; i < 3; ++i)
        pit417_text_write(screen, 1, row + i, column, "\xb0\xb0\xb0", 0, false, 0x71);
}

static void draw_card(struct pit417_text *screen, int row, unsigned slot, unsigned id)
{
    static const char *const faces[] = {"A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
    int column = 49 + 5 * (int)slot;
    unsigned suit = id / 13 + 3;
    uint8_t attr = suit < 5 ? 0x74 : 0x70;
    const char *face = faces[card_rank(id) - 1];
    char symbol[2] = "";
    symbol[0] = (char)suit;
    for (int i = 0; i < 3; ++i)
        pit417_text_write(screen, 1, row + i, column, "", 3, false, attr);
    pit417_text_write(screen, 1, row, column, face, 0, false, attr);
    pit417_text_write(screen, 1, row + 1, column + 1, symbol, 0, false, attr);
    pit417_text_write(screen, 1, row + 2, column + 3 - (int)strlen(face), face, 0, false, attr);
}

static void draw_blackjack(struct gambling_game *game)
{
    struct pit417_text *screen = &game->session->screen;
    const struct blackjack_hand *hand = &game->state.blackjack;
    if (hand->dealer_count <= 1)
        draw_card_back(screen, 4, hand->dealer_count);
    if (!hand->player_count)
        draw_card_back(screen, 8, 0);
    for (unsigned slot = 0; slot < hand->dealer_count; ++slot)
        draw_card(screen, 4, slot, hand->dealer[slot]);
    for (unsigned slot = 0; slot < hand->player_count; ++slot)
        draw_card(screen, 8, slot, hand->player[slot]);

    static const uint8_t rows[] = {17, 17, 18, 19, 20, 21, 17};
    static const uint8_t columns[] = {3, 27, 27, 27, 27, 27, 55};
    static const uint8_t widths[] = {22, 26, 26, 26, 26, 26, 25};
    uint8_t key_attr = screen->menu_type == 1 ? 9 : 30;
    uint8_t label_attr = screen->menu_type == 1 ? 9 : 27;
    for (unsigned i = 0; i < 7; ++i) {
        bool visible = i < 2 || i == 6 ? !hand->active : hand->active;
        if (i == 5)
            visible = hand->active && hand->insurance_available;
        pit417_text_write(screen, 1, rows[i], columns[i], "", widths[i], false,
            screen->menu_type == 1 ? 9 : 25);
        if (visible)
            pit417_text_hotkey(screen, 1, rows[i], columns[i], (char)screen->actions[i].key,
                key_attr, screen->actions[i].label, label_attr);
    }
}

static void draw_roulette(struct gambling_game *game)
{
    struct pit417_text *screen = &game->session->screen;
    struct roulette_wheel *wheel = &game->state.wheel;
    char digits[4];
    snprintf(digits, sizeof digits, "%-2u", wheel->number);
    pit417_text_write(screen, 1, 13, 57, digits, 0, false, 0x6f);
    pit417_text_write(screen, 1, 13, 75, wheel->even ? "EVEN" : "ODD ", 0, false, 0x6f);
    snprintf(digits, sizeof digits, "%-2u", (unsigned)wheel->pockets[wheel->pocket]);
    pit417_text_write(screen, 1, 10, 49, digits, 0, false, 0x0f);
    pit417_text_write(screen, 1, wheel->row[wheel->ball], wheel->column[wheel->ball], "\xfe", 0, false, 0x7f);
}

static void draw_die(struct pit417_text *screen, unsigned side, unsigned face)
{
    static const char pips[6][3][4] = {
        {"   ", " o ", "   "}, {"  o", "   ", "o  "}, {"  o", " o ", "o  "},
        {"o o", "   ", "o o"}, {"o o", " o ", "o o"}, {"o o", "o o", "o o"}
    };
    int column = side ? 63 : 51;
    pit417_text_write(screen, 1, side ? 6 : 2, column, "", 5, false, 0x2e);
    for (int row = 0; row < 3; ++row) {
        pit417_text_write(screen, 1, 3 + row, column, "", 5, false, 0x70);
        pit417_text_write(screen, 1, 3 + row, column + 1, pips[face - 1][row], 0, false, 0x70);
    }
}

static void draw_reel(struct pit417_text *screen, unsigned reel, unsigned symbol)
{
    static const char symbols[20][4] = {"BAR", " \x03 ", " \x04 ", " \x05 ", " \x06 ", " \x10 ",
        " \x11 ", " \x1e ", " \x1f ", " ? ", " 7 ", " \xa8 ", " \x9b ", " \x9c ", " \x9d ",
        " \x9f ", " < ", " > ", " & ", " * "};
    static const uint8_t attrs[] = {0x1e, 0x74, 0x74, 0x70, 0x70, 0x72, 0x73, 0x75, 0x76, 0x7b,
        0x1e, 0x78, 0x79, 0x7a, 0x7c, 0x7d, 0x7e, 0x7f, 0x71, 0x75};
    int column = 62 + 5 * (int)reel;
    if (symbol == 20) {
        static const uint8_t busy[] = {0x75, 0x72, 0x74};
        for (int row = 0; row < 3; ++row)
            pit417_text_write(screen, 1, 3 + row, column, "\xf0\xf0\xf0", 0, false, busy[row]);
        return;
    }
    for (int row = 3; row <= 5; ++row)
        pit417_text_write(screen, 1, row, column, "", 3, false, 0x70);
    pit417_text_write(screen, 1, 4, column, symbols[symbol], 0, false, attrs[symbol]);
}

static void ega_card(struct session *session, int x, int y, unsigned id, bool deal)
{
    char name[20] = "COVER.PCC";
    if (id < DECK_SIZE)
        snprintf(name, sizeof name, "CARD%u_%02u.PCC", 3 + id / 13, 1 + id % 13);
    pit417_ega_art(session->ega, PIT417_EGA_CARDS, x, y, name, 0);
    if (deal) {
        pit417_ega_show(session);
        pit417_ega_effect(session, 49);
    }
}

static void ega_reel(struct pit417_ega *screen, unsigned i, unsigned symbol)
{
    char name[16] = "BUSY.PCC";
    if (symbol < 20)
        snprintf(name, sizeof name, "BAR%02u.PCC", symbol);
    pit417_ega_art(screen, PIT417_EGA_REELS, 392 + (int)i * 54, 9, name, 0);
}

static void ega_dice(const struct gambling_game *game, bool rolling)
{
    static const uint8_t masks[6][2][4] = {
        {{0, 0, 7, 17},  {23, 0, 30, 17}},
        {{0, 0, 18, 11}, {23, 6, 30, 17}},
        {{0, 0, 7, 11},  {23, 6, 30, 17}},
        {{0, 6, 30, 11}},
        {{0, 6, 7, 11},  {23, 6, 30, 11}},
        {{11, 6, 18, 11}}
    };
    struct pit417_ega *screen = game->session->ega;
    pit417_ega_image(screen, 1, rolling ? 327 : 333, rolling ? 13 : 20, rolling ? "CRAP2.PCC" : "CRAP3.PCC");
    if (rolling)
        return;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned face = i ? game->state.craps.right : game->state.craps.left;
        int x = 344 + 66 * (int)i;
        for (unsigned j = 0; j < (face == 4 || face == 6 ? 1u : 2u); ++j) {
            const uint8_t *r = masks[face - 1][j];
            pit417_ega_fill(screen, 1, x + r[0], 27 + r[1], x + r[2], 27 + r[3], 15);
        }
    }
}

static void ega_ball(struct pit417_ega *screen, const struct roulette_wheel *wheel)
{
    unsigned i = wheel->ball;
    pit417_ega_art(screen, PIT417_EGA_ART, wheel->x[i], wheel->y[i], "BALL_M.PCC", 1);
    pit417_ega_art(screen, PIT417_EGA_ART, wheel->x[i], wheel->y[i], "BALL_I.PCC", 2);
    char number[4];
    snprintf(number, sizeof number, "%-2u", (unsigned)wheel->pockets[wheel->pocket]);
    pit417_ega_fill(screen, 1, 407, 46, 429, 55, 0);
    pit417_ega_label(screen, 1, 411, 47, 0, number, 15, 8);
}

static void draw_ega_casino(const struct gambling_game *game)
{
    struct session *session = game->session;
    struct pit417_ega *screen = session->ega;
    char text[24];
    snprintf(text, sizeof text, "%lu %s", (unsigned long)game->wager, session->game.abbreviation);
    pit417_ega_field(screen, 68, 75, 85, 0, 14, text);
    snprintf(text, sizeof text, "%u", (uint8_t)session->player.bytes[PIT417_PROFILE_BETS]);
    pit417_ega_field(screen, 68, 86, 85, 0, 14, text);
    pit417_ega_field(screen, 6, 51, 152, 4, 15, game->result ? game->result : "");
    pit417_ega_field(screen, 6, 62, 152, 5, 14, game->detail ? game->detail : "");

    switch (game->kind) {
    case BLACKJACK: {
        const struct blackjack_hand *hand = &game->state.blackjack;
        for (unsigned i = 0; i < hand->player_count; ++i)
            ega_card(session, 255 + 77 * (int)i, 53, hand->player[i], false);
        for (unsigned i = 0; i < hand->dealer_count; ++i)
            ega_card(session, 255 + 77 * (int)i, 3, hand->dealer[i], false);
        if (!hand->player_count)
            ega_card(session, 255, 53, DECK_SIZE, false);
        if (hand->dealer_count <= 1)
            ega_card(session, 255 + 77 * (int)hand->dealer_count, 3, DECK_SIZE, false);
        if (hand->active) {
            pit417_ega_fill(screen, 1, 5, 118, 139, 128, 7);
            pit417_ega_fill(screen, 1, 143, 118, 277, 128, 7);
            pit417_ega_fill(screen, 1, 143, hand->insurance_available ? 173 : 162, 277, 183, 7);
        } else {
            pit417_ega_fill(screen, 1, 5, 129, 277, 172, 7);
        }
        break;
    }
    case STUD:
        if (game->state.stud.dealt) {
            for (unsigned i = 0; i < HAND_SIZE; ++i)
                ega_card(session, 242 + 77 * (int)i, 52, game->state.stud.cards[i], false);
        }
        break;
    case ROULETTE:
        pit417_ega_copy_page(screen, 1, 2);
        ega_ball(screen, &game->state.wheel);
        snprintf(text, sizeof text, "%-2u", game->state.wheel.number);
        pit417_ega_label(screen, 1, 501, 77, 0, text, 15, 8);
        pit417_ega_label(screen, 1, 501, 88, 0, game->state.wheel.even ? "EVEN" : "ODD", 15, 8);
        break;
    case CRAPS:
        ega_dice(game, false);
        break;
    case BANDIT:
        for (unsigned i = 0; i < 3; ++i)
            ega_reel(screen, i, game->state.reels[i]);
        break;
    }
}

static int draw_game(struct gambling_game *game)
{
    struct session *session = game->session;
    struct pit417_text *screen = &session->screen;
    int prompt_column = pit417_ansi_draw_menu(session, 24, 73 + game->kind, NULL, NULL);
    if (!prompt_column)
        return 0;
    switch (game->kind) {
    case BLACKJACK:
        if (screen->action_count < 7)
            return 0;
        draw_blackjack(game);
        break;
    case STUD:
        if (game->state.stud.dealt) {
            for (unsigned slot = 0; slot < HAND_SIZE; ++slot)
                draw_card(screen, 8, slot, game->state.stud.cards[slot]);
        }
        break;
    case ROULETTE:
        draw_roulette(game);
        break;
    case CRAPS:
        draw_die(screen, 0, game->state.craps.left);
        draw_die(screen, 1, game->state.craps.right);
        /* The stock panel says 2, 3, and 12 lose. The first roll sets a point. */
        pit417_text_write(screen, 1, 7, 42, "A first roll of 7 or 11 wins.", 37, false, 46);
        pit417_text_write(screen, 1, 8, 42, "Any other first roll sets a point.", 37, false, 46);
        pit417_text_write(screen, 1, 9, 42, "Roll the point again before a 7", 37, false, 46);
        pit417_text_write(screen, 1, 10, 42, "to win.", 37, false, 46);
        break;
    case BANDIT:
        for (unsigned i = 0; i < 3; ++i)
            draw_reel(screen, i, game->state.reels[i]);
        break;
    }

    char value[18];
    snprintf(value, sizeof value, "%lu %s", (unsigned long)game->wager, session->game.abbreviation);
    pit417_text_write(screen, 1, 14, 52, value, 13, false, 27);
    int bets = (int8_t)session->player.bytes[PIT417_PROFILE_BETS];
    snprintf(value, sizeof value, "%d", bets);
    pit417_text_write(screen, 1, 14, 76, value, 4, false, 27);
    pit417_text_write(screen, 1, 12, 41, game->result ? game->result : "", 39, true, 79);
    if (game->kind != ROULETTE)
        pit417_text_write(screen, 1, 13, 41, game->detail ? game->detail : "", 39, true, 110);
    else if (game->detail)
        pit417_text_write(screen, 1, 11, 41, game->detail, 39, true, 110);
    if (session->ega)
        draw_ega_casino(game);
    return prompt_column;
}

enum wager_result { WAGER_ERROR, WAGER_CANCELLED, WAGER_ACCEPTED };

static enum wager_result edit_wager(struct gambling_game *game)
{
    struct pit417_text *screen = &game->session->screen;
    const struct pit417_pterm *link = game->session->pterm;
    char input[6] = "";
    const char *message = game->wager ? "" : "PLACE YOUR BET!";
    if (game->wager)
        snprintf(input, sizeof input, "%lu", (unsigned long)game->wager);
    bool visible = pit417_text_visible(screen);
    struct pit417_ega *ega = game->session->ega;
    if (ega)
        pit417_ega_copy_page(ega, 1, 3);
    if (visible && !pit417_game_scene(screen, false, 72))
        return WAGER_ERROR;
    enum wager_result result;
    for (;;) {
        if (visible) {
            pit417_text_write(screen, 1, 15, 29, message, 26, true, 15);
            if (ega)
                pit417_ega_field(ega, 225, 108, 190, 0, 15, message);
            pit417_ansi_show(screen);
        }
        if (link) {
            if (!pit417_pterm_edit_field(game->session, input, sizeof input, true, 13, 44, 5, 31))
                return WAGER_ERROR;
        } else {
            unsigned edit = ega ? pit417_ega_edit(game->session, input, 5, true, 278, 91, 140, 15, 1)
                : pit417_ansi_edit_line(screen, input, 13, 44, 5, true, 30, 31);
            if (edit != EDIT_RETURN_ACCEPT) {
                result = edit == EDIT_RETURN_CANCEL ? WAGER_CANCELLED : WAGER_ERROR;
                break;
            }
        }
        if (!link && !input[0])
            continue;
        char *end;
        unsigned long value = strtoul(input, &end, 10);
        if (*end)
            continue;
        if (value > MAX_WAGER)
            message = "THE MAXIMUM BET IS 25,000!";
        else if (value > cash_on_hand(game))
            message = "YOU DON'T HAVE THAT MUCH!";
        else {
            game->wager = value;
            result = WAGER_ACCEPTED;
            break;
        }
    }
    if (ega)
        pit417_ega_copy_page(ega, 3, 1);
    return result;
}

static enum wager_result begin_round(struct gambling_game *game)
{
    if (!game->wager || game->wager > cash_on_hand(game)) {
        enum wager_result edit = edit_wager(game);
        if (edit != WAGER_ACCEPTED)
            return edit;
    }
    if (!game->wager)
        return WAGER_CANCELLED;
    char *bets = game->session->player.bytes + PIT417_PROFILE_BETS;
    if ((int8_t)*bets <= 0) {
        struct pit417_text *screen = &game->session->screen;
        if (!pit417_show_scene(screen, false, 106))
            return WAGER_ERROR;
        if (!game->session->pterm)
            od_clear_keybuffer();
        return pit417_dismiss(game->session, 16, 52) ? WAGER_CANCELLED : WAGER_ERROR;
    }
    --*bets;
    if (pit417_save_session_player(game->session) != PIT417_PLAYER_OK)
        return WAGER_ERROR;
    game->result = game->detail = NULL;
    return WAGER_ACCEPTED;
}

static bool finish_blackjack(struct gambling_game *game, const char *result, int32_t change)
{
    struct blackjack_hand *hand = &game->state.blackjack;
    hand->active = hand->insurance_available = hand->insured = false;
    game->result = result;
    adjust_cash(game, change);
    return pit417_save_session_player(game->session) == PIT417_PLAYER_OK;
}

static bool send_cards(const struct pit417_pterm *link, const uint8_t cards[HAND_SIZE])
{
    char packed[2 * HAND_SIZE];
    for (unsigned i = 0; i < HAND_SIZE; ++i)
        write_le16(packed + 2 * i, cards[i]);
    return pit417_pterm_send(link, packed, sizeof packed);
}

static bool deal_blackjack(struct gambling_game *game)
{
    uint8_t deck[DECK_SIZE];
    shuffle_deck(deck);
    struct blackjack_hand *hand = &game->state.blackjack;
    hand->player_count = 2;
    hand->dealer_count = 1;
    hand->active = true;
    hand->insured = false;
    for (unsigned slot = 0; slot < HAND_SIZE; ++slot) {
        hand->player[slot] = deck[2 * slot];
        hand->dealer[slot] = deck[2 * slot + 1];
    }
    hand->insurance_available = card_rank(hand->dealer[0]) == 1;
    struct session *session = game->session;
    if (session->ega) {
        pit417_ega_menu(session, 73, NULL);
        ega_card(session, 255, 3, DECK_SIZE, true);
        ega_card(session, 255, 53, DECK_SIZE, true);
        ega_card(session, 255, 53, hand->player[0], true);
        ega_card(session, 255, 3, hand->dealer[0], true);
        ega_card(session, 332, 53, hand->player[1], true);
        ega_card(session, 332, 3, DECK_SIZE, true);
    }
    const struct pit417_pterm *link = game->session->pterm;
    if (link && (!send_cards(link, hand->player) || !send_cards(link, hand->dealer)))
        return false;
    if (blackjack_total(hand->player, hand->player_count) == 21)
        return finish_blackjack(game, "BLACK JACK!", game->wager + game->wager / 2);
    return true;
}

static bool settle_with_dealer(struct gambling_game *game, unsigned player_total, int32_t stake, bool doubled)
{
    struct blackjack_hand *hand = &game->state.blackjack;
    unsigned total = blackjack_total(hand->dealer, hand->dealer_count);
    while (total < 17 && hand->dealer_count < HAND_SIZE) {
        unsigned i = hand->dealer_count++;
        if (game->session->ega)
            ega_card(game->session, 255 + 77 * (int)i, 3, hand->dealer[i], true);
        total = blackjack_total(hand->dealer, hand->dealer_count);
    }
    if (total > 21)
        return finish_blackjack(game, "DEALER BUSTED!", stake);
    if (hand->insured) {
        int32_t insurance = doubled ? stake : (int32_t)(game->wager + game->wager / 2);
        adjust_cash(game, total == 21 ? insurance : -insurance);
        if (!doubled)
            game->detail = total == 21 ? "INSURANCE GAINED!" : "INSURANCE LOST!";
    }
    if (total > player_total)
        return finish_blackjack(game, "YOU LOST!", -stake);
    if (total == player_total && !doubled)
        return finish_blackjack(game, "ITS A STANDOFF!", 0);
    return finish_blackjack(game, "YOU WON!", stake);
}

static bool blackjack_action(struct gambling_game *game, unsigned action)
{
    struct blackjack_hand *hand = &game->state.blackjack;
    int32_t stake = game->wager;
    unsigned total = blackjack_total(hand->player, hand->player_count);
    switch (action) {
    case 3:
        game->detail = "CARD DEALT...";
        hand->insurance_available = false;
        if (game->session->ega && hand->player_count < HAND_SIZE)
            ega_card(game->session, 255 + 77 * (int)hand->player_count, 53,
                hand->player[hand->player_count], true);
        total = blackjack_total(hand->player, ++hand->player_count);
        if (total > 21)
            return finish_blackjack(game, "YOU BUSTED!", -stake);
        if (hand->player_count == HAND_SIZE)
            return finish_blackjack(game, "FIVE CARD CHARLEY!", stake + stake / 2);
        break;
    case 4:
        game->detail = "STANDING PAT...";
        return settle_with_dealer(game, total, stake, false);
    case 5:
        stake *= hand->insured ? 3 : 2;
        if ((uint32_t)stake > cash_on_hand(game)) {
            game->detail = hand->insured ? "NO GOLD FOR 3X BET!" : "NO GOLD FOR 2X BET!";
            break;
        }
        game->detail = "DOUBLED DOWN...";
        if (game->session->ega && hand->player_count < HAND_SIZE)
            ega_card(game->session, 255 + 77 * (int)hand->player_count, 53,
                hand->player[hand->player_count], true);
        total = blackjack_total(hand->player, ++hand->player_count);
        if (total > 21)
            return finish_blackjack(game, "YOU BUSTED!", -stake);
        return settle_with_dealer(game, total, stake, true);
    case 6:
        if (hand->insurance_available) {
            if ((uint32_t)(stake + stake / 2) <= cash_on_hand(game)) {
                hand->insured = true;
                hand->insurance_available = false;
                game->detail = "YOU'RE INSURED!";
            } else {
                game->detail = "CAN'T AFFORD 1.5X BET!";
            }
        }
        break;
    }
    return true;
}

static int play_stud(struct gambling_game *game)
{
    static const char *const names[] = {"", "ONE PAIR", "TWO PAIR", "THREE OF A KIND", "STRAIGHT",
        "FLUSH", "FULL HOUSE", "FOUR OF A KIND", "STRAIGHT FLUSH", "ROYAL FLUSH"};
    static const int payout[] = {-1, 0, 1, 2, 4, 7, 9, 24, 49, 74};
    uint8_t deck[DECK_SIZE];
    shuffle_deck(deck);
    if (pit417_text_visible(&game->session->screen)) {
        for (unsigned slot = 0; slot < HAND_SIZE; ++slot)
            draw_card_back(&game->session->screen, 8, slot);
        pit417_ansi_show(&game->session->screen);
    }
    if (game->session->ega) {
        pit417_ega_effect(game->session, 48);
        pit417_ega_effect(game->session, 48);
        for (unsigned i = 0; i < HAND_SIZE; ++i)
            ega_card(game->session, 242 + 77 * (int)i, 52, DECK_SIZE, true);
        for (unsigned i = 0; i < HAND_SIZE; ++i)
            ega_card(game->session, 242 + 77 * (int)i, 52, deck[i], true);
    }
    memcpy(game->state.stud.cards, deck, HAND_SIZE);
    game->state.stud.dealt = true;
    enum poker_rank rank = poker_rank(game->state.stud.cards);
    game->result = rank == HIGH_CARD ? "YOU LOST!" : "YOU WON!";
    game->detail = names[rank];
    return payout[rank];
}

static bool pick_number(struct gambling_game *game)
{
    const struct pit417_pterm *link = game->session->pterm;
    struct pit417_text *screen = &game->session->screen;
    char input[4];
    snprintf(input, sizeof input, "%u", game->state.wheel.number);
    struct pit417_ega *ega = game->session->ega;
    if (ega)
        pit417_ega_label(ega, 1, 530, 77, 0, "<-[1-36]", 14, 8);
    if (pit417_text_visible(screen)) {
        pit417_text_write(screen, 1, 13, 60, "[1-36]", 20, false, 0x6e);
        pit417_ansi_show(screen);
    }
    for (;;) {
        if (link) {
            if (!pit417_pterm_edit_field(game->session, input, 3, true, 13, 57, 2, 31))
                return false;
        } else {
            unsigned edit = ega ? pit417_ega_edit(game->session, input, 2, true, 501, 77, 25, 15, 1)
                : pit417_ansi_edit_line(screen, input, 13, 57, 2, true, 30, 31);
            if (edit != EDIT_RETURN_ACCEPT)
                return edit == EDIT_RETURN_CANCEL;
        }
        char *end;
        unsigned long value = strtoul(input, &end, 10);
        if (!*end && value >= 1 && value <= 36) {
            game->state.wheel.number = value;
            return true;
        }
    }
}

static bool spin_wheel(struct gambling_game *game, int *multiplier)
{
    const struct pit417_pterm *link = game->session->pterm;
    struct pit417_text *screen = &game->session->screen;
    struct roulette_wheel *wheel = &game->state.wheel;
    bool remote = od_control.baud && !od_control.od_force_local;
    unsigned steps = remote && !link ? 11 + xp_random(10) : 20 + xp_random(19);
    if (link && !pit417_pterm_send_byte(link, steps))
        return false;
    struct pit417_ega *ega = game->session->ega;
    if (ega) {
        uint32_t start = pit417_ansi_session_milliseconds();
        for (unsigned tick = 0; tick < 3 * steps; ++tick) {
            pit417_ega_restore(ega, 2, wheel->x[wheel->ball], wheel->y[wheel->ball], 12, 6);
            wheel->ball = (wheel->ball + 1) % EGA_BALL_POSITIONS;
            if (tick % 3 == 2)
                wheel->pocket = (wheel->pocket + 1) % WHEEL_POCKETS;
            ega_ball(ega, wheel);
            pit417_ega_show(game->session);
            uint32_t elapsed = pit417_ansi_session_milliseconds() - start;
            uint32_t deadline = (tick + 1) * 56 / 3;
            if (elapsed < deadline)
                od_sleep(deadline - elapsed);
        }
    } else if (!pit417_text_visible(screen)) {
        wheel->pocket = (wheel->pocket + steps) % WHEEL_POCKETS;
        wheel->ball = (wheel->ball + 3 * steps) % BALL_POSITIONS;
    } else {
        pit417_text_copy(screen, 1, 2, 1, 1, 24, 80);
        pit417_text_write(screen, 2, wheel->row[wheel->ball], wheel->column[wheel->ball], " ", 0, false, 0x4f);
        for (unsigned i = 0; i < steps; ++i) {
            for (unsigned move = 0; move < 3; ++move) {
                int row = wheel->row[wheel->ball], column = wheel->column[wheel->ball];
                pit417_text_copy(screen, 2, 1, row, column, row, column);
                wheel->ball = (wheel->ball + 1) % BALL_POSITIONS;
                if (move == 2)
                    wheel->pocket = (wheel->pocket + 1) % WHEEL_POCKETS;
                draw_roulette(game);
                pit417_ansi_show(screen);
                od_sleep(18);
            }
        }
    }
    unsigned pocket = wheel->pockets[wheel->pocket];
    if (pocket && pocket == wheel->number) {
        game->result = "JACKPOT!";
        *multiplier = 10;
    } else if (pocket && wheel->even == (pocket % 2 == 0)) {
        game->result = "YOU WON!";
        *multiplier = 1;
    } else {
        game->result = "YOU LOST!";
        *multiplier = -1;
    }
    return true;
}

static int roll_dice(struct gambling_game *game)
{
    unsigned left = 1 + xp_random(6), right = 1 + xp_random(6);
    game->state.craps.left = left;
    game->state.craps.right = right;
    const struct pit417_pterm *link = game->session->pterm;
    char dice[2];
    dice[0] = (char)left;
    dice[1] = (char)right;
    if (link && !pit417_pterm_send(link, dice, sizeof dice))
        return -1;
    return left + right;
}

static void craps_delay(const struct session *session)
{
    if (session->pterm && session->screen.operator_view) {
        od_sleep(18);
        return;
    }
    if (session->remote || session->no_music)
        return;
    const char *player = session->player.bytes;
    if (player[PIT417_PROFILE_SOUND] || player[PIT417_PROFILE_MUSIC]) {
        xpbeep(250, 9);
        od_sleep(9);
    } else {
        od_sleep(18);
    }
}

static void draw_craps_roll(struct gambling_game *game)
{
    struct pit417_text *screen = &game->session->screen;
    if (game->session->ega) {
        pit417_ega_copy_page(game->session->ega, 1, 3);
        ega_dice(game, true);
        pit417_ega_show(game->session);
        od_sleep(31);
        pit417_ega_copy_page(game->session->ega, 3, 1);
        ega_dice(game, false);
        pit417_ega_show(game->session);
        od_sleep(29);
        return;
    }
    for (int row = 2; row <= 6; ++row) {
        pit417_text_write(screen, 1, row, 51, "", 5, false, row <= 4 ? 0x70 : 0x2e);
        pit417_text_write(screen, 1, row, 63, "", 5, false, row >= 4 ? 0x70 : 0x2e);
    }
    pit417_text_write(screen, 1, 2, 52, "o o", 0, false, 0x70);
    pit417_text_write(screen, 1, 3, 52, " o ", 0, false, 0x70);
    pit417_text_write(screen, 1, 4, 52, "o o", 0, false, 0x70);
    pit417_text_write(screen, 1, 4, 64, "o o", 0, false, 0x70);
    pit417_text_write(screen, 1, 6, 64, "o o", 0, false, 0x70);
    pit417_ansi_show(screen);
    craps_delay(game->session);
    draw_die(screen, 0, game->state.craps.left);
    draw_die(screen, 1, game->state.craps.right);
    pit417_ansi_show(screen);
    craps_delay(game->session);
}

static bool play_craps(struct gambling_game *game, int *multiplier)
{
    struct session *session = game->session;
    struct pit417_text *screen = &session->screen;
    unsigned previous_left = game->state.craps.left, previous_right = game->state.craps.right;
    int point = roll_dice(game);
    if (point < 0)
        return false;
    bool won = point == 7 || point == 11;
    if (session->ega)
        draw_craps_roll(game);
    else
        craps_delay(session);
    if (won && !session->ega) {
        game->state.craps.left = previous_left;
        game->state.craps.right = previous_right;
    } else if (!won) {
        snprintf(game->state.craps.point, sizeof game->state.craps.point, "POINT: %2d", point);
        game->detail = game->state.craps.point;
        if (session->ega)
            pit417_ega_field(session->ega, 6, 62, 152, 5, 14, game->detail);
        else if (pit417_text_visible(screen)) {
            pit417_text_write(screen, 1, 13, 41, game->detail, 39, true, 110);
            draw_die(screen, 0, game->state.craps.left);
            draw_die(screen, 1, game->state.craps.right);
            pit417_ansi_show(screen);
            craps_delay(session);
        }
        int roll;
        do {
            roll = roll_dice(game);
            if (roll < 0)
                return false;
            if (pit417_text_visible(screen))
                draw_craps_roll(game);
        } while (roll != point && roll != 7);
        won = roll == point;
    }
    game->result = won ? "YOU WON!" : "YOU LOST!";
    *multiplier = won ? 1 : -1;
    return true;
}

static int pull_handle(struct gambling_game *game)
{
    struct session *session = game->session;
    struct pit417_text *screen = &session->screen;
    if (session->ega) {
        pit417_ega_copy_page(session->ega, 1, 3);
        pit417_ega_image(session->ega, 1, 493, 20, "BANDIT2.PCC");
        for (int i = 2; i >= 0; --i) {
            ega_reel(session->ega, (unsigned)i, 20);
            pit417_ega_show(session);
            od_sleep(i == 2 ? 24 : 6);
        }
        pit417_ega_copy_page(session->ega, 3, 1);
        for (unsigned i = 0; i < 3; ++i)
            ega_reel(session->ega, i, 20);
    } else if (pit417_text_visible(screen)) {
        pit417_text_copy(screen, 1, 2, 3, 76, 7, 79);
        for (int row = 3; row <= 7; ++row)
            pit417_text_write(screen, 1, row, 76, "", 4, false, 0x2e);
        pit417_text_write(screen, 1, 5, 76, "\xda\xc4\xc4\xbf", 0, false, 0x4e);
        pit417_text_write(screen, 1, 6, 76, "\xc1\xc2\xc2\xd9", 0, false, 0x4e);
        pit417_text_write(screen, 1, 7, 76, "\xc4\xc4\xd9", 0, false, 0x4e);
        for (unsigned reel = 0; reel < 3; ++reel)
            draw_reel(screen, reel, 20);
        pit417_ansi_show(screen);
        if (!session->remote)
            od_sleep(25);
        pit417_text_copy(screen, 2, 1, 3, 76, 7, 79);
    }
    for (unsigned reel = 0; reel < 3; ++reel) {
        game->state.reels[reel] = (21 + xp_random(30)) % 20;
        if (session->ega) {
            ega_reel(session->ega, reel, game->state.reels[reel]);
            pit417_ega_show(session);
        } else if (pit417_text_visible(screen)) {
            draw_reel(screen, reel, game->state.reels[reel]);
            pit417_ansi_show(screen);
            if (!session->remote)
                od_sleep(3);
        }
    }
    int multiplier = reel_multiplier(game->state.reels);
    game->result = multiplier > 0 ? "JACK POT!" : "YOU LOST!";
    return multiplier;
}

static bool send_reels(const struct pit417_pterm *link, const unsigned reels[3])
{
    for (unsigned i = 0; i < 3; ++i) {
        if (!pit417_pterm_send_byte(link, reels[i]))
            return false;
    }
    return true;
}

static bool play_game(struct gambling_game *game)
{
    static const char *const pterm_keys[] = {"CPHSDIQ", "CDQ", "CNOESQ", "CRQ", "CPQ"};
    const struct pit417_pterm *link = game->session->pterm;
    struct pit417_text *screen = &game->session->screen;
    unsigned play = game->kind == ROULETTE ? 5 : 2;
    unsigned quit = game->kind == BLACKJACK ? 7 : play + 1;
    for (;;) {
        int key;
        unsigned action;
        int column = 0;
        if (pit417_text_visible(screen)) {
            column = draw_game(game);
            if (!column)
                return false;
            pit417_ansi_show(screen);
        }
        if (link) {
            const char *choices = pterm_keys[game->kind];
            if (column)
                pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
            key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            key = pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
            if (!key)
                return false;
            action = pit417_menu_selection(screen, key);
        }
        if (game->kind == BLACKJACK && game->state.blackjack.active) {
            if (!blackjack_action(game, action))
                return false;
            continue;
        }
        if (key == 27 || action == quit)
            return true;
        if (action == 1) {
            if (edit_wager(game) == WAGER_ERROR)
                return false;
        } else if (action == play) {
            enum wager_result result = begin_round(game);
            if (result == WAGER_ERROR)
                return false;
            if (result == WAGER_CANCELLED)
                continue;
            if (game->kind == BLACKJACK) {
                if (!deal_blackjack(game))
                    return false;
                continue;
            }
            if (pit417_text_visible(screen)) {
                if (!draw_game(game))
                    return false;
                pit417_ansi_show(screen);
            }
            int multiplier;
            switch (game->kind) {
            case STUD:
                multiplier = play_stud(game);
                if (link && !send_cards(link, game->state.stud.cards))
                    return false;
                break;
            case ROULETTE:
                if (!spin_wheel(game, &multiplier))
                    return false;
                break;
            case CRAPS:
                if (!play_craps(game, &multiplier))
                    return false;
                break;
            case BANDIT:
                multiplier = pull_handle(game);
                if (link && !send_reels(link, game->state.reels))
                    return false;
                break;
            default: return false;
            }
            adjust_cash(game, multiplier * (int32_t)game->wager);
            if (pit417_save_session_player(game->session) != PIT417_PLAYER_OK)
                return false;
        } else if (game->kind == ROULETTE) {
            if (action == 2) {
                if (!pick_number(game))
                    return false;
            } else if (action == 3 || action == 4) {
                game->state.wheel.even = action == 4;
            }
        }
    }
}

bool pit417_gambling(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    const char *message = NULL;
    bool checkpoint = true, alternate = false;
    for (;;) {
        int column = 0;
        if (pit417_text_visible(&session->screen)) {
            if (session->ega)
                pit417_ega_set_menu(session->ega, alternate ? 45 : 44);
            column = pit417_ansi_draw_menu(session, 24, 71, NULL, message);
            if (!column)
                return false;
            if (session->ega)
                pit417_ega_image(session->ega, 1, 0, 0, alternate ? "GAMBLE2.PCC" : "GAMBLE1.PCC");
            message = NULL;
            pit417_ansi_show(&session->screen);
        }
        if (checkpoint && !pit417_page_check(session))
            return false;
        const char *choices = "BFRCO+-Q ";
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
        checkpoint = action >= 1 && action <= 5;
        if (key == ' ' && (session->ega || link))
            alternate = !alternate;
        if (action >= 1 && action <= 5) {
            struct gambling_game game = {0};
            game.session = session;
            game.kind = action - 1;
            if (game.kind == ROULETTE && !load_wheel(&game.state.wheel)) {
                if (link)
                    return false;
                message = "Cannot read ROULETTE.NDF.";
                continue;
            }
            if (game.kind == CRAPS) {
                game.state.craps.left = 3;
                game.state.craps.right = 4;
            } else if (game.kind == BANDIT) {
                for (unsigned i = 0; i < 3; ++i)
                    game.state.reels[i] = xp_random(20);
                if (link && !send_reels(link, game.state.reels))
                    return false;
            }
            if (!play_game(&game))
                return false;
        } else if (action == 6 || action == 7) {
            if (!pit417_ansi_bank(session, action == 6))
                return false;
            /* DOS PTERM waits for a direct page flag here. SyncTERM is
             * already waiting for a key and discards an announced NUL. */
            if (link && session->config.multiline && !pit417_pterm_announce_byte(link, 0))
                return false;
        }
    }
}
