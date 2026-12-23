#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "genwrap.h"
#include "music.h"
#include "packedio.h"
#include "ansi.h"
#include "combat.h"
#include "ega.h"
#include "pterm_ui.h"

enum {
    ARENA_TOP = 3, ARENA_BOTTOM = 12,
    ARENA_LEFT = 44, ARENA_RIGHT = 75, ARENA_ENEMY_LEFT = 60,
    ARENA_ACTORS = 20, ARENA_MELEE_SLOTS = 12,
    ARENA_SCORE_MAX = 999999999, ARENA_MESSAGE_SIZE = 67,
    ARENA_MESSAGE_WIDTH = 39, LOOT_TEXT_SIZE = 34
};

enum {
    BATTLE_HEADER = 0x14, ACTOR_SIZE = 0x13d,
    ACTOR_DESCRIPTOR = 0x02, ACTOR_ROW = 0x8d, ACTOR_COL = 0x8e,
    ACTOR_INITIATIVE = 0x8f, ACTOR_ATTACKS = 0x91, ACTOR_HEALTH = 0x93,
    ACTOR_CASH = 0x95, ACTOR_SCORE = 0x99, ACTOR_CURSOR = 0x9d,
    ACTOR_FACING = 0x9e, ACTOR_PHASE = 0x9f, ACTOR_CELL = 0xa0,
    ACTOR_MELEE = 0xa1, ACTOR_RANGED = 0xcc, ACTOR_ARMOR = 0xfc, ACTOR_MODS = 0x11c,
    DEFEATED_COUNT = 0x18d8, DEFEATED_POSITIONS = 0x18da,
    PLAYER_MELEE = 0x15, PLAYER_RANGED = 0x40, PLAYER_ARMOR = 0x70
};

enum arena_outcome {
    ARENA_VICTORY, ARENA_ESCAPE, ARENA_MERCY,
    ARENA_ENEMY_DEFEAT, ARENA_STATUS_DEFEAT, ARENA_POISON_DEFEAT, ARENA_DISEASE_DEFEAT
};

enum item_action { ITEM_USED, ITEM_CANCELED, ITEM_PARALYZED, ITEM_DEFEAT, ITEM_FAILED };
enum loot_choice { LOOT_FAILED, LOOT_LEAVE, LOOT_TAKE };
enum { LIVE_LOOT_MILLISECONDS = 30000 };

struct position {
    int row, col;
};

struct actor {
    struct position pos;
    struct equipment melee[ARENA_MELEE_SLOTS], ranged, armor;
    struct equipment held;
    char packed[ACTOR_SIZE];
    char name[21];
    int level, health, max_health, initiative;
    unsigned attacks, attacks_left, melee_cursor, moves, healing, strategy;
    uint16_t powers;
    uint8_t glyph, color;
};

struct arena {
    struct session *session;
    struct actor actors[ARENA_ACTORS];
    struct equipment melee, ranged, armor;
    char modifiers[PIT417_COMBAT_MODS_SIZE];
    struct position player, opening;
    struct pit417_battle_save save;
    struct pit417_profile *loot_peer, loot_saved;
    const struct actor *caption_survivor;
    struct position defeated[ARENA_ACTORS];
    uint8_t defeated_sprite[ARENA_ACTORS];
    unsigned player_steps;
    bool aim, entrance;
    struct pit417_cell fallen[ARENA_BOTTOM - ARENA_TOP + 1][ARENA_RIGHT - ARENA_LEFT + 1];
    unsigned active, count, focus, attacks_left, defeated_count, live_paralysis;
    int initiative, escaped_health;
    uint32_t loot_started;
    bool mercy, ambush, live_peer_visible, keep_enemy_bar, wire_failed;
    uint8_t message_attribute;
    char message[ARENA_MESSAGE_SIZE];
};

static const struct position directions[10] = {
    {0, 0}, {1, -1}, {1, 0}, {1, 1}, {0, -1}, {0, 0},
    {0, 1}, {-1, -1}, {-1, 0}, {-1, 1}
};

static void hit_flash(const struct arena *arena, struct position p, bool critical);
static void animate_missile(const struct arena *arena, struct position from, struct position end,
    unsigned index, unsigned style);

static void set_combat_message(struct arena *arena, uint8_t attribute, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(arena->message, sizeof arena->message, format, args);
    va_end(args);
    arena->message_attribute = attribute;
}

static enum pit417_live_result commit_live_loot(struct arena *arena)
{
    struct session *session = arena->session;
    FILE *nodes = pit417_multiline_lock_nodes(session);
    if (!nodes)
        return LIVE_ERROR;
    enum pit417_live_result result = LIVE_CHANGED;
    if (pit417_multiline_match_active(nodes, session->live)) {
        enum pit417_player_result saved = pit417_save_pair(true, &session->saved, &session->player,
            &arena->loot_saved, arena->loot_peer, NULL);
        result = saved == PIT417_PLAYER_OK ? LIVE_OK : saved == PIT417_PLAYER_CHANGED ? LIVE_CHANGED : LIVE_ERROR;
    }
    pit417_multiline_unlock_nodes(nodes);
    if (result == LIVE_OK) {
        session->saved = session->player;
        arena->loot_saved = *arena->loot_peer;
    } else {
        session->player = session->saved;
        *arena->loot_peer = arena->loot_saved;
        arena->loot_started = pit417_ansi_session_milliseconds() - LIVE_LOOT_MILLISECONDS;
    }
    return result;
}

static bool same_tile(struct position a, struct position b)
{
    return a.row == b.row && a.col == b.col;
}

static bool interior(struct position pos)
{
    return pos.row > ARENA_TOP && pos.row < ARENA_BOTTOM
        && pos.col > ARENA_LEFT && pos.col < ARENA_RIGHT;
}

static struct position position_at(int row, int col)
{
    struct position pos;
    pos.row = row;
    pos.col = col;
    return pos;
}

static struct position step(struct position from, struct position delta)
{
    return position_at(from.row + delta.row, from.col + delta.col);
}

static int sign(int value)
{
    return (value > 0) - (value < 0);
}

static int distance(struct position a, struct position b)
{
    int rows = abs(a.row - b.row), cols = abs(a.col - b.col);
    return rows > cols ? rows : cols;
}

static int actor_at(const struct arena *arena, struct position pos)
{
    for (unsigned i = 0; i < arena->count; ++i) {
        if (arena->actors[i].health > 0 && same_tile(arena->actors[i].pos, pos))
            return (int)i;
    }
    return -1;
}

static bool open_tile(const struct arena *arena, struct position pos, bool allow_opening)
{
    return (interior(pos) || (allow_opening && same_tile(pos, arena->opening)))
        && !same_tile(pos, arena->player)
        && (arena->session->live ? !same_tile(pos, arena->actors[0].pos) : actor_at(arena, pos) < 0);
}

static bool decode_actor(const struct pit417_game *game, struct actor *actor)
{
    const char *record = actor->packed + ACTOR_DESCRIPTOR;
    memcpy(actor->name, record, sizeof actor->name - 1);
    actor->name[sizeof actor->name - 1] = '\0';
    actor->level = (int16_t)read_le16(record + 0x16);
    actor->health = actor->max_health = (int16_t)read_le16(record + 0x18);
    actor->attacks = (uint8_t)record[0x1a];
    actor->powers = read_le16(record + 0x29);
    actor->healing = (uint8_t)record[0x2b];
    actor->strategy = (uint8_t)record[0x2c];
    actor->moves = (uint8_t)record[0x2d];
    actor->color = (uint8_t)record[0x85];
    actor->glyph = record[0x86] ? (uint8_t)record[0x86] : 'E';
    if (actor->health <= 0 || actor->level <= 0 || actor->attacks > ARENA_MELEE_SLOTS)
        return false;

    for (unsigned i = 0; i < actor->attacks; ++i) {
        if (!pit417_load_equipment(game, PIT417_MELEE, (uint8_t)record[0x1b + i], &actor->melee[i]))
            return false;
    }
    return true;
}

static bool prepare_actor(const struct pit417_game *game, struct actor *actor)
{
    const char *record = actor->packed + ACTOR_DESCRIPTOR;
    if (!decode_actor(game, actor))
        return false;
    if (actor->attacks)
        actor->held = actor->melee[actor->attacks - 1];
    return pit417_load_equipment(game, PIT417_RANGED, (uint8_t)record[0x27], &actor->ranged)
        && pit417_load_equipment(game, PIT417_ARMOR, (uint8_t)record[0x28], &actor->armor)
        && pit417_combat_mods(game, actor->packed + ACTOR_MODS, record + 0x2e,
            actor->powers, &actor->armor);
}

static bool load_actor(const struct pit417_game *game, unsigned type, struct actor *actor)
{
    write_le16(actor->packed, type);
    return pit417_read_catalog(game, PIT417_ENEMY, type, actor->packed + ACTOR_DESCRIPTOR, PIT417_ENEMY_SIZE)
        && prepare_actor(game, actor);
}

static bool pterm_actor_equipment(const struct pit417_pterm *link, const struct actor *actor)
{
    const struct equipment *ranged = &actor->ranged;
    char ballistics[5];
    ballistics[0] = ranged->range;
    ballistics[1] = ranged->firing_rate;
    memcpy(ballistics + 2, ranged->record + 0x28, 3);
    return pit417_pterm_send_string(link, actor->held.name)
        && pit417_pterm_send_byte(link, (uint8_t)actor->held.record[0x25])
        && pit417_pterm_send_string(link, ranged->name)
        && pit417_pterm_send(link, ballistics, sizeof ballistics)
        && pit417_pterm_send_string(link, actor->armor.name)
        && pit417_pterm_send(link, actor->packed + ACTOR_MODS, PIT417_COMBAT_MODS_SIZE);
}

static bool pterm_combatants(const struct arena *arena)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (!pit417_pterm_send_byte(link, arena->count))
        return false;
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *actor = &arena->actors[i];
        unsigned type = read_le16(actor->packed);
        if (!pit417_pterm_send_word(link, type))
            return false;
        if (i && type == read_le16(arena->actors[i - 1].packed))
            continue;
        if (!pit417_pterm_send(link, actor->packed + ACTOR_DESCRIPTOR, PIT417_ENEMY_SIZE)
            || !pterm_actor_equipment(link, actor))
            return false;
    }
    return pit417_pterm_send(link, arena->modifiers, sizeof arena->modifiers);
}

static bool pterm_position(const struct pit417_pterm *link, struct position pos)
{
    char position[2];
    position[0] = pos.row;
    position[1] = pos.col;
    return pit417_pterm_send(link, position, sizeof position);
}

static bool pterm_attempt(const struct pit417_pterm *link, const struct pit417_hit_attempt *attempt)
{
    return pit417_pterm_send_word(link, attempt->threshold) && pit417_pterm_send_word(link, attempt->roll)
        && pit417_pterm_send_word(link, attempt->modifier);
}

static bool pterm_damage(const struct pit417_pterm *link, const struct pit417_damage *damage)
{
    char packed[22];
    write_le16(packed, damage->base);
    write_le16(packed + 2, damage->critical);
    write_le16(packed + 4, damage->bonus);
    for (unsigned bit = 0; bit < 5; ++bit)
        packed[6 + bit] = (damage->statuses & (1U << bit)) != 0;
    for (unsigned i = 0; i < 3; ++i)
        write_le16(packed + 11 + 2 * i, damage->element[i]);
    write_le16(packed + 17, damage->drain_levels);
    write_le16(packed + 19, damage->drain_health);
    packed[21] = damage->instant_death;
    return pit417_pterm_send(link, packed, sizeof packed);
}

static bool arena_overcomes_resistance(struct arena *arena, const char *mods, enum pit417_modifier resistance)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (!link)
        return pit417_overcomes_resistance(mods, resistance);
    int roll = pit417_roll_sum(1, 100);
    if (!arena->wire_failed && !pit417_pterm_send_word(link, roll))
        arena->wire_failed = true;
    return roll >= pit417_modifier_word(mods, resistance);
}

static int arena_elemental_bonus(struct arena *arena, const struct pit417_damage *damage, const char *mods)
{
    if (!arena->session->pterm)
        return pit417_elemental_bonus(damage, mods);
    int bonus = damage->bonus;
    for (unsigned i = 0; i < 3; ++i) {
        if (damage->element[i] && arena_overcomes_resistance(arena, mods, MOD_COLD + 2 * i))
            bonus += damage->element[i];
    }
    return bonus;
}

static bool pterm_enemy_damage(struct arena *arena, struct actor *actor, const struct pit417_damage *damage)
{
    if (!pterm_damage(arena->session->pterm, damage))
        return false;
    const char *mods = actor->packed + ACTOR_MODS;
    /* The PTERM receiver requests the fear roll only for strategy zero. */
    if ((damage->statuses & DAMAGE_PARALYSIS) && arena_overcomes_resistance(arena, mods, MOD_PARALYSIS)
        && !arena->session->live) {
        actor->initiative = 0;
        actor->attacks_left = 0;
    }
    if ((damage->statuses & DAMAGE_FEAR) && !actor->strategy)
        arena_overcomes_resistance(arena, mods, MOD_FEAR);
    return !arena->wire_failed;
}

static bool load_profile_actor(const struct pit417_game *game, struct actor *actor,
    const struct pit417_profile *profile, bool avenger)
{
    static const uint8_t appearance[] = {0x23, 0x18, 0x04, 0x01, 0xea, 0x19, 0x2e};
    const char *player = profile->bytes;
    char *record = actor->packed + ACTOR_DESCRIPTOR;
    snprintf(record, 21, "%.20s", avenger ? "DARK AVENGER" : player + PIT417_PROFILE_ALIAS);
    memcpy(record + 0x16, player + PIT417_PROFILE_LEVEL, 2);
    memcpy(record + 0x18, player + (avenger ? PIT417_PROFILE_MAX_HEALTH : PIT417_PROFILE_HEALTH), 2);
    unsigned attacks = (uint8_t)player[PIT417_PROFILE_ATTACKS];
    if (attacks > ARENA_MELEE_SLOTS)
        return false;
    record[0x1a] = attacks;
    memset(record + 0x1b, (uint8_t)player[PIT417_PROFILE_MELEE], attacks);
    record[0x27] = player[PIT417_PROFILE_RANGED];
    record[0x28] = player[PIT417_PROFILE_ARMOR];
    record[0x2c] = 2;
    record[0x2d] = player[PIT417_PROFILE_MOVES];
    memcpy(record + 0x2e, player + PIT417_PROFILE_MAGIC, PIT417_MAGIC_ITEMS / 8);
    snprintf(record + 0x3a, 36, "%.35s", avenger ? "DIE!" : player + PIT417_PROFILE_ATTACK_TEXT);
    snprintf(record + 0x5e, 36, "%.35s", avenger ? "HUNH?" : player + PIT417_PROFILE_LOSS_TEXT);
    memcpy(record + 0x82, appearance, sizeof appearance);
    if (!prepare_actor(game, actor))
        return false;
    if (!avenger) {
        write_le32(actor->packed + ACTOR_CASH, read_le32(player + PIT417_PROFILE_CASH));
        uint32_t level = actor->level;
        write_le32(actor->packed + ACTOR_SCORE, 2 * level * level);
    }
    return true;
}

static bool build_roster(struct arena *arena, unsigned group)
{
    const struct pit417_game *game = &arena->session->game;
    uint16_t candidates[sizeof game->enemy_groups];
    uint8_t generation[sizeof game->enemy_groups];
    unsigned remaining = 0;
    int32_t levels = 0;
    for (unsigned i = 0; i < sizeof game->enemy_groups; ++i) {
        if (game->enemy_groups[i] != group)
            continue;
        char record[PIT417_ENEMY_SIZE];
        if (!pit417_read_catalog(game, PIT417_ENEMY, i, record, sizeof record))
            return false;
        levels += (int16_t)read_le16(record + 0x16);
        candidates[remaining] = i;
        generation[remaining++] = (uint8_t)record[0x14];
    }
    if (remaining == 0)
        return false;
    int average = levels / (int32_t)remaining;
    if (average <= 0)
        return false;
    unsigned level = read_le16(arena->session->player.bytes + PIT417_PROFILE_LEVEL);
    unsigned desired = (level - 1) / average;
    if (desired == 0)
        desired = 1;
    if (desired > ARENA_ACTORS)
        desired = ARENA_ACTORS;

    while (arena->count < desired && remaining) {
        unsigned choice = xp_random(remaining);
        unsigned type = candidates[choice], kind = generation[choice];
        --remaining;
        memmove(candidates + choice, candidates + choice + 1,
            (remaining - choice) * sizeof candidates[0]);
        memmove(generation + choice, generation + choice + 1, remaining - choice);
        if (kind > 1)
            continue;
        unsigned first = arena->count;
        if (!load_actor(game, type, &arena->actors[first]))
            return false;
        ++arena->count;
        if (kind == 1) {
            while (arena->count < desired)
                arena->actors[arena->count++] = arena->actors[first];
        }
    }
    arena->active = arena->count;
    return arena->count == desired;
}

static void place_actors(struct arena *arena)
{
    struct position tiles[(ARENA_BOTTOM - ARENA_TOP - 1) * (ARENA_RIGHT - ARENA_ENEMY_LEFT)];
    unsigned available = 0;
    for (int row = ARENA_TOP + 1; row < ARENA_BOTTOM; ++row) {
        for (int col = ARENA_ENEMY_LEFT; col < ARENA_RIGHT; ++col)
            tiles[available++] = position_at(row, col);
    }
    for (unsigned i = 0; i < arena->count; ++i) {
        unsigned choice = xp_random(available);
        arena->actors[i].pos = tiles[choice];
        --available;
        memmove(tiles + choice, tiles + choice + 1, (available - choice) * sizeof tiles[0]);
    }
    arena->player.row = ARENA_TOP + 1 + xp_random(ARENA_BOTTOM - ARENA_TOP - 1);
    arena->player.col = ARENA_LEFT + 1 + xp_random(ARENA_ENEMY_LEFT - ARENA_LEFT - 1);
    arena->opening.col = ARENA_LEFT + xp_random(ARENA_RIGHT - ARENA_LEFT + 1);
    if (arena->opening.col == ARENA_LEFT || arena->opening.col == ARENA_RIGHT)
        arena->opening.row = ARENA_TOP + xp_random(ARENA_BOTTOM - ARENA_TOP + 1);
    else
        arena->opening.row = xp_random(2) ? ARENA_BOTTOM : ARENA_TOP;
}

static bool within_arena(struct position p)
{
    return p.row >= ARENA_TOP && p.row <= ARENA_BOTTOM
        && p.col >= ARENA_LEFT && p.col <= ARENA_RIGHT;
}

static void mark_defeated(struct arena *arena, struct position p, bool visible, uint8_t color, uint8_t sprite)
{
    if (visible) {
        struct pit417_cell *cell = &arena->fallen[p.row - ARENA_TOP][p.col - ARENA_LEFT];
        cell->character = '_';
        cell->attribute = color;
    }
    if (arena->defeated_count < ARENA_ACTORS) {
        arena->defeated_sprite[arena->defeated_count] = sprite;
        arena->defeated[arena->defeated_count++] = p;
    }
}

static bool restore_battle(struct arena *arena)
{
    const char *header = arena->save.actors, *player = arena->save.player;
    arena->count = read_le16(header);
    unsigned corpses = read_le16(header + DEFEATED_COUNT);
    if (!arena->count || arena->count > ARENA_ACTORS || corpses > ARENA_ACTORS)
        return false;
    arena->opening = position_at(read_le16(header + 8), read_le16(header + 10));
    arena->player = position_at(read_le16(player), read_le16(player + 2));
    if (!within_arena(arena->opening) || interior(arena->opening) || !within_arena(arena->player))
        return false;
    arena->initiative = (int16_t)read_le16(player + 4);
    arena->attacks_left = (uint8_t)player[6];
    arena->player_steps = (player[0x14] ? 2 : 0) + (player[0x13] != 0);
    pit417_decode_equipment(PIT417_MELEE, player + PLAYER_MELEE, &arena->melee);
    pit417_decode_equipment(PIT417_RANGED, player + PLAYER_RANGED, &arena->ranged);
    pit417_decode_equipment(PIT417_ARMOR, player + PLAYER_ARMOR, &arena->armor);

    for (unsigned i = 0; i < arena->count; ++i) {
        struct actor *actor = &arena->actors[i];
        char *record = actor->packed;
        memcpy(record, header + BATTLE_HEADER + ACTOR_SIZE * i, ACTOR_SIZE);
        struct position p = position_at((uint8_t)record[ACTOR_ROW], (uint8_t)record[ACTOR_COL]);
        if (!within_arena(p) || same_tile(p, arena->player) || actor_at(arena, p) >= 0
            || !decode_actor(&arena->session->game, actor))
            return false;
        actor->pos = p;
        actor->initiative = (int16_t)read_le16(record + ACTOR_INITIATIVE);
        actor->attacks_left = read_le16(record + ACTOR_ATTACKS);
        actor->health = (int16_t)read_le16(record + ACTOR_HEALTH);
        actor->melee_cursor = (uint8_t)record[ACTOR_CURSOR];
        if (actor->health <= 0 || actor->attacks_left > actor->attacks || actor->melee_cursor > actor->attacks)
            return false;
        pit417_decode_equipment(PIT417_MELEE, record + ACTOR_MELEE, &actor->held);
        pit417_decode_equipment(PIT417_RANGED, record + ACTOR_RANGED, &actor->ranged);
        pit417_decode_equipment(PIT417_ARMOR, record + ACTOR_ARMOR, &actor->armor);
    }
    for (unsigned i = 0; i < corpses; ++i) {
        const char *entry = header + DEFEATED_POSITIONS + 2 * i;
        struct position p = position_at((uint8_t)entry[0], (uint8_t)entry[1]);
        if (!within_arena(p))
            return false;
        mark_defeated(arena, p, true, 8, UINT8_MAX);
    }
    arena->active = arena->count;
    return true;
}

static bool rebuild_player_modifiers(struct arena *arena)
{
    return pit417_combat_mods(&arena->session->game, arena->modifiers,
        arena->session->player.bytes + PIT417_PROFILE_MAGIC, 0, &arena->armor);
}

static void new_round(struct arena *arena)
{
    for (unsigned i = 0; i < arena->count; ++i) {
        struct actor *actor = &arena->actors[i];
        if (actor->health <= 0)
            continue;
        actor->initiative = pit417_adjust_percent(pit417_roll_sum(actor->moves, 4),
            pit417_modifier_word(actor->packed + ACTOR_MODS, MOD_MOVEMENT));
        actor->attacks_left = actor->attacks;
        actor->melee_cursor = 0;
        actor->health += actor->healing;
        if (actor->health > actor->max_health)
            actor->health = actor->max_health;
    }
    const char *player = arena->session->player.bytes;
    int rate = (int8_t)player[PIT417_PROFILE_MOVES];
    arena->initiative = pit417_adjust_percent(rate > 0 ? pit417_roll_sum(rate, 4) : 0,
        pit417_modifier_word(arena->modifiers, MOD_MOVEMENT));
    arena->attacks_left = (uint8_t)player[PIT417_PROFILE_ATTACKS];
    unsigned confused = (uint8_t)arena->save.player[7];
    if (confused) {
        arena->save.player[7] = confused - 1;
        set_combat_message(arena, 52, "You are DIZZY...");
    }
}

static bool pterm_round(const struct arena *arena)
{
    const struct pit417_pterm *link = arena->session->pterm;
    char records[4 * ARENA_ACTORS];
    size_t used = 0;
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *actor = &arena->actors[i];
        if (actor->health <= 0)
            continue;
        write_le16(records + used, actor->initiative);
        write_le16(records + used + 2, actor->health);
        used += 4;
    }
    return pit417_pterm_send(link, records, used) && pit417_pterm_send_word(link, arena->initiative);
}

static bool refresh_round(struct arena *arena)
{
    new_round(arena);
    return !arena->session->pterm || pterm_round(arena);
}

static int read_key(struct pit417_text *screen, int row, int col, tODMilliSec timeout)
{
    pit417_screen_cursor(screen, row, col);
    tODInputEvent input;
    if (!pit417_ansi_input(&input, timeout, GETIN_NORMAL))
        return -1;
    if (input.EventType == EVENT_CHARACTER)
        return toupper((unsigned char)input.chKeyPress);
    switch (input.chKeyPress) {
    case OD_KEY_UP: return '8';
    case OD_KEY_DOWN: return '2';
    case OD_KEY_LEFT: return '4';
    case OD_KEY_RIGHT: return '6';
    case OD_KEY_HOME: return '7';
    case OD_KEY_PGUP: return '9';
    case OD_KEY_END: return '1';
    case OD_KEY_PGDN: return '3';
    default: return 0;
    }
}

static unsigned projectiles(const struct arena *arena)
{
    const char *player = arena->session->player.bytes;
    switch (arena->ranged.projectile) {
    case 1: case 4: return 1;
    case 2: return read_le16(player + PIT417_PROFILE_BULLETS);
    case 3: return read_le16(player + PIT417_PROFILE_ARROWS);
    default: return 0;
    }
}

static void spend_projectile(struct arena *arena)
{
    unsigned type = arena->ranged.projectile;
    if (type == 2 || type == 3) {
        unsigned field = type == 2 ? PIT417_PROFILE_BULLETS : PIT417_PROFILE_ARROWS;
        write_le16(arena->session->player.bytes + field, projectiles(arena) - 1);
    }
}

static void draw_tile(struct pit417_text *screen, struct position pos, uint8_t glyph, uint8_t color)
{
    struct pit417_cell *cell = &screen->pages[1][pos.row - 1][pos.col - 1];
    cell->character = glyph;
    cell->attribute = color;
}

static void draw_health_bar(struct pit417_text *screen, int row, const char *label,
    uint8_t color, int health, int scale)
{
    int length = health > 0 ? health * 29 / scale : 0;
    if (health > 0)
        length = length > 0 ? length + 1 : 2;
    pit417_text_write(screen, 1, row, 41, label, 9, false, color);
    for (int i = 0; i < 30; ++i)
        draw_tile(screen, position_at(row, 50 + i), i < length ? 0xdb : ' ', color);
}

static bool enemy_visible(const struct arena *arena, const struct actor *actor)
{
    return !arena->session->player.bytes[PIT417_PROFILE_BLIND]
        && (!actor->packed[ACTOR_MODS + MOD_INVISIBLE] || arena->modifiers[MOD_SEE_INVISIBLE]);
}

static void refresh_live_peer_visibility(struct arena *arena)
{
    arena->live_peer_visible = enemy_visible(arena, &arena->actors[0]);
}

static void focus_enemy(struct arena *arena, unsigned index)
{
    arena->focus = index;
    arena->keep_enemy_bar = false;
    arena->escaped_health = 0;
    arena->caption_survivor = NULL;
}

static void ega_sprite(struct pit417_ega *screen, struct position tile, bool missile, unsigned id, unsigned cell)
{
    pit417_ega_sprite(screen, (tile.col - ARENA_LEFT) * 20, (tile.row - ARENA_TOP) * 10, missile, id, cell);
}

static void ega_health_bar(struct pit417_ega *screen, int x, int hp, int maximum, unsigned color)
{
    if (hp <= 0)
        return;
    int height = hp * 37 / maximum;
    if (height < 1)
        height = 1;
    pit417_ega_fill(screen, 1, x, height >= 37 ? 106 : 143 - height, x + 5, 143, color);
}

static void draw_ega_arena(const struct arena *arena, bool defeat)
{
    const struct session *session = arena->session;
    struct pit417_ega *screen = session->ega;
    const char *player = session->player.bytes;
    const struct actor *actor = &arena->actors[arena->focus];
    const char *desc = actor->packed + ACTOR_DESCRIPTOR;
    int health = defeat ? 0 : (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    int max_health = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    bool blind = player[PIT417_PROFILE_BLIND] != 0;
    char label[48];
    pit417_ega_set_menu(screen, 36);
    pit417_ega_scene(screen, false, 64);
    pit417_ega_scene(screen, false, 65);
    if (!blind && !arena->entrance) {
        struct position wall = arena->opening;
        int col = wall.col == ARENA_LEFT ? 0 : wall.col == ARENA_RIGHT ? 2 : 1;
        int row = wall.row == ARENA_BOTTOM ? 0 : wall.row == ARENA_TOP ? 2 : 1;
        int id = 1 + row * 3 + col;
        int x = col == 0 || id == 5 ? 0 : col == 1 ? 20 * (wall.col - ARENA_LEFT) : id == 6 ? 614 : 600;
        int y = row == 2 || id == 5 ? 0 : row == 0 ? 80 : 10 * (wall.row - ARENA_TOP);
        snprintf(label, sizeof label, "OPEN%02d.PCC", id);
        pit417_ega_image(screen, 1, x, y, label);
        for (unsigned i = 0; i < arena->defeated_count; ++i)
            ega_sprite(screen, arena->defeated[i], false, arena->defeated_sprite[i], 14);
    }
    pit417_ega_copy_page(screen, 1, 2);
    int scale = max_health > 0 ? max_health : 1;
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *enemy = &arena->actors[i];
        if (enemy->max_health > scale)
            scale = enemy->max_health;
        bool visible = session->live ? arena->live_peer_visible : enemy_visible(arena, enemy);
        if (!arena->entrance && enemy->health > 0 && visible)
            ega_sprite(screen, enemy->pos, false, (uint8_t)enemy->packed[ACTOR_DESCRIPTOR + 0x87],
                3 * ((uint8_t)enemy->packed[ACTOR_FACING] % 4) + (uint8_t)enemy->packed[ACTOR_CELL] % 3);
    }
    static const unsigned step_cells[] = {0, 1, 0, 2};
    if (!arena->entrance)
        ega_sprite(screen, arena->player, false, 67, defeat ? 14
            : 3 * ((uint8_t)arena->save.player[0x12] % 4) + step_cells[arena->player_steps % 4]);
    if (defeat || arena->entrance) {
        pit417_ega_fill(screen, 1, 207, 146, 430, 171, 7);
    } else if (arena->aim) {
        pit417_ega_keypad(screen);
    } else {
        if (arena->attacks_left) {
            pit417_ega_option(screen, 0, 15);
            if (projectiles(arena))
                pit417_ega_option(screen, 1, 15);
            if (pit417_count_magic(&session->player))
                pit417_ega_option(screen, 2, 15);
        }
        if (arena->mercy)
            pit417_ega_option(screen, 3, 15);
    }
    pit417_ega_font(screen, "CHG9.FNT");
    snprintf(label, sizeof label, "%.35s", player + PIT417_PROFILE_ALIAS);
    pit417_ega_label(screen, 1, 8, 106, 191, label, 15, 15);
    pit417_ega_label(screen, 1, 440, 106, 191, actor->name, 15, 15);
    if (arena->caption_survivor)
        snprintf(label, sizeof label, "\"%.35s\"", arena->caption_survivor->packed + ACTOR_DESCRIPTOR + 0x3a);
    else if (actor->health > 0 && (!session->live || arena->active))
        snprintf(label, sizeof label, "%.35s", desc + 0x3a);
    else
        snprintf(label, sizeof label, "\"%.35s\"", desc + 0x5e);
    pit417_ega_label(screen, 1, 325, 175, 308, label, 15, 15);
    const char *own[3], *enemy[3];
    own[0] = arena->melee.name;
    own[1] = arena->ranged.name;
    own[2] = arena->armor.name;
    enemy[0] = actor->attacks ? actor->held.name : "";
    enemy[1] = actor->ranged.name;
    enemy[2] = actor->armor.name;
    for (int i = 0; i < 3; ++i) {
        pit417_ega_label(screen, 1, 62, 119 + i * 11, 0, own[i], 11, 11);
        pit417_ega_label(screen, 1, 494, 119 + i * 11, 0, enemy[i], 11, 11);
    }
    pit417_projectile_status(session, arena->ranged.projectile, label, sizeof label);
    pit417_ega_label(screen, 1, 62, 152, 0, label, 11, 11);
    snprintf(label, sizeof label, "%4d", health);
    pit417_ega_label(screen, 1, 62, 163, 0, label, 12, 12);
    snprintf(label, sizeof label, "%4d", max_health);
    pit417_ega_label(screen, 1, 96, 163, 0, label, 14, 14);
    snprintf(label, sizeof label, "%3u", read_le16(player + PIT417_PROFILE_LEVEL));
    pit417_ega_label(screen, 1, 174, 163, 0, label, 15, 15);
    if (arena->message_attribute) {
        unsigned color = arena->message_attribute & 15;
        pit417_ega_label(screen, 1, 9, 175, 308, arena->message, color, color);
    }
    ega_health_bar(screen, 313, health, scale, 14);
    ega_health_bar(screen, 322, arena->escaped_health ? arena->escaped_health : actor->health,
        scale, actor->color == 3 ? 11 : actor->color & 15);
    pit417_ega_hero(screen, 209, 107, arena->armor.rating >= 20, health == max_health);
    pit417_ega_portrait(screen, 334, 107, (uint8_t)desc[0x88]);
}

static void ega_animation(const struct arena *arena, struct position tile, bool hit,
    unsigned id, unsigned cell, unsigned frames, bool original)
{
    struct session *session = arena->session;
    struct pit417_ega *screen = session->ega;
    int x = (tile.col - ARENA_LEFT) * 20, y = (tile.row - ARENA_TOP) * 10;
    pit417_ega_copy_page(screen, 1, 0);
    for (unsigned i = 0; i < frames; ++i) {
        pit417_ega_restore(screen, original ? 0 : 2, x, y, 20, 10);
        pit417_ega_sprite(screen, x, y, hit, id, cell + i);
        pit417_ega_show(session);
        od_sleep(55);
    }
    pit417_ega_restore(screen, 0, x, y, 20, 10);
}

static void ega_attack(const struct arena *arena, const struct actor *enemy,
    struct position target, const struct equipment *weapon, bool ranged)
{
    struct session *session = arena->session;
    if (!session->ega)
        return;
    static const unsigned poses[9] = {6, 3, 7, 0, 0, 1, 4, 2, 5};
    struct position from = enemy ? enemy->pos : arena->player;
    int dy = sign(target.row - from.row), dx = sign(target.col - from.col);
    bool visible = !enemy || (session->live ? arena->live_peer_visible : enemy_visible(arena, enemy));
    unsigned sound = (uint8_t)weapon->record[ranged ? 0x2a : 0x25];
    if (ranged)
        pit417_ega_effect(session, sound);
    if (visible) {
        unsigned id = enemy ? (uint8_t)enemy->packed[ACTOR_DESCRIPTOR + 0x87] : 67;
        ega_animation(arena, from, false, id, (ranged ? 39 : 15) + 3 * poses[(dy + 1) * 3 + dx + 1], 3, false);
        if (!ranged)
            pit417_ega_effect(session, sound);
    }
}

static void draw_arena(struct arena *arena, bool defeat)
{
    struct session *session = arena->session;
    struct pit417_text *screen = &session->screen;
    if (!pit417_text_visible(screen))
        return;
    const struct actor *actor = &arena->actors[arena->focus];
    const char *player = session->player.bytes;
    bool blind = player[PIT417_PROFILE_BLIND] != 0;
    char field[38];

    for (int row = ARENA_TOP + 1; row < ARENA_BOTTOM; ++row) {
        for (int col = ARENA_LEFT + 1; col < ARENA_RIGHT; ++col) {
            struct position tile = position_at(row, col);
            struct pit417_cell corpse = arena->fallen[row - ARENA_TOP][col - ARENA_LEFT];
            if (corpse.character && !blind)
                draw_tile(screen, tile, corpse.character, corpse.attribute);
            else
                draw_tile(screen, tile, 0xfa, 8);
        }
    }
    draw_tile(screen, arena->opening, 0xfa, 8);
    int health = defeat ? 0 : (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    int max_health = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int scale = max_health > 0 ? max_health : 1;
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *enemy = &arena->actors[i];
        if (enemy->max_health > scale)
            scale = enemy->max_health;
        /* Live item casts change the visibility flags before the next glyph draw. */
        bool visible = session->live ? arena->live_peer_visible : enemy_visible(arena, enemy);
        if (enemy->health > 0 && visible)
            draw_tile(screen, enemy->pos, enemy->glyph, enemy->color);
    }
    draw_tile(screen, arena->player, 0xea, 14);
    draw_health_bar(screen, 13, "YOU", 62, health, scale);
    if (!arena->keep_enemy_bar)
        draw_health_bar(screen, 14, "ENEMY", 48 + (actor->color == 3 ? 11 : actor->color),
            arena->escaped_health ? arena->escaped_health : actor->health, scale);

    pit417_text_write(screen, 1, 3, 15, arena->melee.name, 17, false, 30);
    pit417_text_write(screen, 1, 4, 15, arena->ranged.name, 17, false, 30);
    pit417_text_write(screen, 1, 5, 15, arena->armor.name, 17, false, 30);
    snprintf(field, sizeof field, "%d[%d]", health, max_health);
    pit417_text_write(screen, 1, 6, 27, field, 12, false, 28);
    unsigned projectile = arena->ranged.projectile;
    if (projectile >= 1 && projectile <= 3) {
        snprintf(field, sizeof field, "%-3u%c", projectiles(arena),
            session->game.projectile_abbr[projectile - 1]);
        pit417_text_write(screen, 1, 6, 15, field, 6, false, 30);
    } else {
        pit417_text_write(screen, 1, 6, 15, "N/A ", 0, false, 30);
    }
    pit417_text_write(screen, 1, 9, 2, actor->name, 37, true, 110);
    const char *melee = actor->attacks ? actor->held.name : "";
    pit417_text_write(screen, 1, 10, 15, melee, 17, false, 79);
    pit417_text_write(screen, 1, 11, 15, actor->ranged.name, 17, false, 79);
    pit417_text_write(screen, 1, 12, 15, actor->armor.name, 17, false, 79);
    const char *descriptor = actor->packed + ACTOR_DESCRIPTOR;
    if (arena->caption_survivor)
        snprintf(field, sizeof field, "\"%.35s\"", arena->caption_survivor->packed + ACTOR_DESCRIPTOR + 0x3a);
    else if (actor->health > 0 && (!session->live || arena->active))
        snprintf(field, sizeof field, "%.35s", descriptor + 0x3a);
    else
        snprintf(field, sizeof field, "\"%.35s\"", descriptor + 0x5e);
    pit417_text_write(screen, 1, 13, 2, field, 37, true, 110);
    if (arena->message_attribute) {
        char caption[ARENA_MESSAGE_WIDTH + 1];
        snprintf(caption, sizeof caption, "%.*s", ARENA_MESSAGE_WIDTH, arena->message);
        pit417_text_write(screen, 1, 2, 41, caption, ARENA_MESSAGE_WIDTH, true, arena->message_attribute);
    }
    if (session->ega)
        draw_ega_arena(arena, defeat);
    uint8_t marker = screen->menu_type == 1 ? 15 : 31;
    pit417_text_write(screen, 1, 17, 4, arena->attacks_left ? "*" : " ", 0, false, marker);
    pit417_text_write(screen, 1, 18, 4, arena->attacks_left && projectiles(arena) ? "*" : " ",
        0, false, marker);
    pit417_text_write(screen, 1, 19, 4,
        arena->attacks_left && pit417_count_magic(&session->player) ? "*" : " ", 0, false, marker);
    pit417_text_write(screen, 1, 20, 4, arena->mercy ? "*" : " ", 0, false, marker);
    pit417_ansi_show(screen);
}

static int32_t arena_cash(const struct actor *actor)
{
    int32_t override = (int32_t)read_le32(actor->packed + ACTOR_CASH);
    if (override)
        return override;
    static const uint8_t power_cash[] = {15, 15, 25, 25};
    static const uint8_t health_cash[] = {125, 150, 175, 200};
    /* A live peer's displayed level and maximum can change after entry. */
    const char *descriptor = actor->packed + ACTOR_DESCRIPTOR;
    uint64_t level = read_le16(descriptor + 0x16), health = read_le16(descriptor + 0x18);
    uint64_t award = level * health + 5 * level * level;
    for (unsigned i = 0; i < sizeof power_cash; ++i) {
        if (actor->powers & (1U << (4 + i)))
            award += level * power_cash[i];
        if (actor->powers & (1U << (9 + i)))
            award += health * health_cash[i];
    }
    return award > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : (uint32_t)award;
}

static int32_t arena_score(const struct actor *actor)
{
    int32_t override = (int32_t)read_le32(actor->packed + ACTOR_SCORE);
    if (override)
        return override;
    static const uint16_t powers[] = {0, 100, 125, 150, 175};
    static const uint8_t leveled[] = {50, 50, 100, 100};
    static const uint16_t scaled[] = {15, 20, 25, 100, 150, 500};
    uint64_t level = actor->level, health = actor->max_health;
    uint64_t award = level < 25 ? health * level + 25 * level * level : 5 * level * level;
    if (actor->attacks > 1)
        award += (actor->attacks - 1) * level * 500;
    if (actor->moves > 3)
        award += (actor->moves - 3) * level * 250;
    award += actor->healing * health * 100;
    unsigned grade = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if (actor->powers & (1U << i))
            grade = i + 1;
        if (actor->powers & (1U << (i + 4)))
            award += level * leveled[i];
    }
    award += level * powers[grade];
    for (unsigned i = 0; i < sizeof scaled / sizeof scaled[0]; ++i) {
        if (actor->powers & (1U << (i + 9)))
            award += health * scaled[i];
    }
    if (actor->powers & 0x8000)
        award += level * 1000;
    return award > ARENA_SCORE_MAX ? ARENA_SCORE_MAX : (uint32_t)award;
}

enum { SCORE_AT_LEVEL_10 = 64000, SCORE_PER_LEVEL_AFTER_10 = 100000 };

static unsigned level_from_score(int32_t score, bool demo)
{
    if (score >= SCORE_AT_LEVEL_10)
        return demo ? 10 : 10 + (score - SCORE_AT_LEVEL_10) / SCORE_PER_LEVEL_AFTER_10;
    unsigned level = 1;
    for (int32_t threshold = 250; threshold < score; threshold *= 2)
        ++level;
    return level;
}

static uint32_t level_threshold(int level, bool demo)
{
    if (level < 2)
        return 0;
    if (level < 10)
        return 250UL << (level - 2);
    return SCORE_AT_LEVEL_10 + (demo ? 0 : (uint32_t)(level - 10) * SCORE_PER_LEVEL_AFTER_10);
}

static void retain_peaks(struct arena *arena)
{
    const char *profile = arena->session->player.bytes;
    char *record = arena->save.player;
    unsigned level = read_le16(profile + PIT417_PROFILE_LEVEL);
    unsigned health = read_le16(profile + PIT417_PROFILE_MAX_HEALTH);
    if (level > read_le16(record + 0x90))
        write_le16(record + 0x90, level);
    if (health > read_le16(record + 0x92))
        write_le16(record + 0x92, health);
}

static void loot_field(struct pit417_text *screen, int row, int col, const char *label, const char *value)
{
    bool highlighted = screen->menu_type != 1;
    pit417_text_write(screen, 1, row, col, label, 15, false, highlighted ? 30 : 9);
    pit417_text_write(screen, 1, row, col + 17, value, 17, false, highlighted ? 31 : 9);
}

static void loot_equipment(struct pit417_text *screen, int col, enum pit417_catalog category,
    const struct equipment *equipment)
{
    char value[28];
    if (category == PIT417_ARMOR) {
        snprintf(value, sizeof value, "%d%%", equipment->rating);
        loot_field(screen, 18, col, "ARMOR DEFENSE", value);
        loot_field(screen, 19, col, "SPECIAL EFFECTS", read_le16(equipment->record + 0x19) ? "YES" : "NO");
    } else {
        snprintf(value, sizeof value, "%d to %d Health",
            (int16_t)equipment->minimum_damage, (int16_t)equipment->rating);
        loot_field(screen, 18, col, "WEAPON DAMAGE", value);
        if (category == PIT417_RANGED) {
            snprintf(value, sizeof value, "%u Square(s)", equipment->range);
            loot_field(screen, 19, col, "WEAPON RANGE", value);
        }
        loot_field(screen, category == PIT417_RANGED ? 20 : 19, col, "SPECIAL EFFECTS",
            equipment->aura ? "YES" : "NO");
    }
}

static tODMilliSec loot_time(const struct arena *arena)
{
    if (!arena->session->live || !arena->loot_peer)
        return OD_NO_TIMEOUT;
    uint32_t elapsed = pit417_ansi_session_milliseconds() - arena->loot_started;
    return elapsed >= LIVE_LOOT_MILLISECONDS ? 0 : LIVE_LOOT_MILLISECONDS - elapsed;
}

static void ega_loot_field(struct pit417_ega *screen, bool owned, int row, const char *name, const char *value)
{
    int x = owned ? 330 : 39, y = 73 + row * 11;
    pit417_ega_button(screen, 1, x, y, x + 109, y + 10, 0, 14, 7, name);
    pit417_ega_fill(screen, 1, x + 114, y, x + 268, y + 10, 0);
    pit417_ega_label(screen, 1, x + 117, y + 1, 0, value, 15, 8);
}

static void ega_trade_items(struct pit417_ega *screen, bool owned, enum pit417_catalog category,
    const char *name, const struct equipment *equipment)
{
    ega_loot_field(screen, owned, 0, owned ? "YOU OWN" : "YOU FOUND", name);
    if (category == PIT417_MAGIC) {
        ega_loot_field(screen, owned, 1, "SPECIAL EFFECT", owned ? "None" : "Unknown");
        ega_loot_field(screen, owned, 2, "ITEM VALUE", owned ? "None" : "Unknown");
        return;
    }
    char value[31];
    if (category == PIT417_ARMOR)
        snprintf(value, sizeof value, "%d%%", equipment->rating);
    else
        snprintf(value, sizeof value, "%d to %d Health", equipment->minimum_damage, equipment->rating);
    ega_loot_field(screen, owned, 1, category == PIT417_ARMOR ? "ARMOR DEFENSE" : "WEAPON DAMAGE", value);
    if (category == PIT417_RANGED) {
        snprintf(value, sizeof value, "%u Square(s)", equipment->range);
        ega_loot_field(screen, owned, 2, "WEAPON RANGE", value);
    }
    ega_loot_field(screen, owned, category == PIT417_RANGED ? 3 : 2, "SPECIAL EFFECTS",
        equipment->aura ? "YES" : "NO");
}

static enum loot_choice loot_offer(struct arena *arena, enum pit417_catalog category, const char *name,
    const struct equipment *found, const struct equipment *owned)
{
    const struct pit417_pterm *link = arena->session->pterm;
    struct pit417_text *screen = &arena->session->screen;
    if (!link && !loot_time(arena))
        return LOOT_LEAVE;
    int row = category == PIT417_RANGED ? 20 : 19;
    if (pit417_text_visible(screen)) {
        static const char *const titles[] = {
            "TRADE HAND WEAPON", "TRADE RANGE WEAPON", "TRADE ARMOR", "TRADE MAGIC/TECH"
        };
        pit417_text_copy(screen, 3, 1, 15, 1, PIT417_PROMPT_ROW, 80);
        struct pit417_ega *ega = arena->session->ega;
        if (ega)
            pit417_ega_copy_page(ega, 1, 0);
        if (!pit417_game_scene(screen, false, 69))
            return LOOT_FAILED;
        if (ega) {
            pit417_ega_copy_page(ega, 0, 1);
            pit417_ega_button(ega, 1, category == PIT417_MELEE ? 31 : 152, 55,
                category == PIT417_MELEE ? 606 : 485, 65, 0, 14, 7, titles[category]);
            ega_trade_items(ega, false, category, name, found);
            ega_trade_items(ega, true, category, owned ? owned->name : "NO", owned);
        }
        pit417_text_menu_title(screen, titles[category]);
        loot_field(screen, 17, 3, "YOU FOUND", name);
        loot_field(screen, 17, 42, "YOU OWN", owned ? owned->name : "NO");
        if (category == PIT417_MAGIC) {
            loot_field(screen, 18, 3, "SPECIAL EFFECT", "Unknown");
            loot_field(screen, 19, 3, "ITEM VALUE", "Unknown");
            loot_field(screen, 18, 42, "SPECIAL EFFECT", "None");
            loot_field(screen, 19, 42, "ITEM VALUE", "None");
        } else {
            loot_equipment(screen, 3, category, found);
            loot_equipment(screen, 42, category, owned);
        }
        pit417_ansi_show(screen);
    }
    if (link) {
        pit417_screen_cursor(screen, row, 76);
        if (!pit417_pterm_flush(link))
            return LOOT_FAILED;
        for (;;) {
            unsigned remain = loot_time(arena);
            int key = remain == OD_NO_TIMEOUT ? pit417_pterm_key(link, false)
                : remain ? pit417_pterm_poll_key(link, remain) : 0;
            if (!key)
                key = pit417_pterm_timeout_key(link, 'l');
            if (key < 0)
                return LOOT_FAILED;
            if (!key)
                return LOOT_LEAVE;
            key = toupper((unsigned char)key);
            if (key == 'T' || key == 'L')
                return key == 'T' ? LOOT_TAKE : LOOT_LEAVE;
        }
    }
    od_clear_keybuffer();
    for (;;) {
        tODMilliSec remaining = loot_time(arena);
        if (!remaining)
            return LOOT_LEAVE;
        int key = read_key(&arena->session->screen, row, 76, remaining);
        if (key < 0)
            return arena->session->live ? LOOT_LEAVE : LOOT_FAILED;
        if (key == 'T')
            return loot_time(arena) ? LOOT_TAKE : LOOT_LEAVE;
        if (key == 'L')
            return LOOT_LEAVE;
    }
}

static bool offer_equipment(struct arena *arena, enum pit417_catalog category, unsigned id,
    const struct equipment *found, struct equipment *owned, bool *offered, char line[LOOT_TEXT_SIZE])
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    static const unsigned sizes[] = {PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE};
    if (link && !pit417_pterm_send_byte(link, found != NULL))
        return false;
    if (!found)
        return true;
    if (link && ((category == PIT417_MELEE && !pit417_pterm_send_byte(link, id))
        || !pit417_pterm_send(link, found->record, sizes[category])))
        return false;
    bool summary = session->player.bytes[PIT417_PROFILE_STATUS_WINDOW] != 0;
    if (summary) {
        snprintf(line, LOOT_TEXT_SIZE, "You found: %-17s", found->name);
        pit417_text_write(&session->screen, 1, 5 + category, 23, line, 0, false, 94);
    }
    enum loot_choice choice = loot_offer(arena, category, found->name, found, owned);
    if (choice == LOOT_FAILED)
        return false;
    *offered = true;
    if (choice == LOOT_TAKE) {
        static const unsigned fields[] = {PIT417_PROFILE_MELEE, PIT417_PROFILE_RANGED, PIT417_PROFILE_ARMOR};
        if (arena->loot_peer)
            pit417_equip(arena->loot_peer, category, (uint8_t)session->player.bytes[fields[category]]);
        pit417_equip(&session->player, category, id);
        if (session->live) {
            enum pit417_live_result saved = commit_live_loot(arena);
            if (saved != LIVE_OK)
                return saved == LIVE_CHANGED && (!link || pit417_pterm_send(link, owned->record, sizes[category]));
        }
        *owned = *found;
        if (link && !pit417_pterm_send(link, found->record, sizes[category]))
            return false;
        if (summary) {
            snprintf(line, LOOT_TEXT_SIZE, "You take : %-17s", found->name);
            pit417_text_write(&session->screen, 1, 5 + category, 23, line, 0, false, 94);
        }
    }
    return true;
}

static bool offer_actor_loot(struct arena *arena, struct actor *actor, bool *offered,
    char equipment[3][LOOT_TEXT_SIZE])
{
    struct session *session = arena->session;
    const char *player = session->player.bytes;
    char *record = actor->packed + ACTOR_DESCRIPTOR;
    struct equipment candidate, best;
    int best_id = -1, best_damage = 0;
    for (unsigned slot = 0; slot < actor->attacks; ++slot) {
        unsigned id = (uint8_t)record[0x1b + slot];
        if (!pit417_load_equipment(&session->game, PIT417_MELEE, id, &candidate))
            return false;
        int damage = (int16_t)candidate.rating;
        if (candidate.record[0x26] && damage >= best_damage) {
            best_id = id;
            best_damage = damage;
            best = candidate;
        }
    }
    bool melee_offer = best_id >= 0 && best_id != (uint8_t)player[PIT417_PROFILE_MELEE]
        && (best.effect > arena->melee.effect || read_le16(best.record + 0x23)
            || best_damage > (int16_t)arena->melee.rating);
    if (!offer_equipment(arena, PIT417_MELEE, best_id, melee_offer ? &best : NULL, &arena->melee,
            offered, equipment[PIT417_MELEE]))
        return false;

    unsigned ranged = (uint8_t)record[0x27];
    bool ranged_offer = false;
    if (actor->ranged.record[0x2b] && ranged != (uint8_t)player[PIT417_PROFILE_RANGED]) {
        if (!pit417_load_equipment(&session->game, PIT417_RANGED, ranged, &candidate))
            return false;
        ranged_offer = candidate.range > arena->ranged.range || candidate.effect > arena->ranged.effect
            || read_le16(candidate.record + 0x26) || (int16_t)candidate.rating > (int16_t)arena->ranged.rating;
    }
    if (!offer_equipment(arena, PIT417_RANGED, ranged, ranged_offer ? &candidate : NULL, &arena->ranged,
            offered, equipment[PIT417_RANGED]))
        return false;

    unsigned armor = (uint8_t)record[0x28];
    bool armor_offer = false;
    if (actor->armor.record[0x1b] && armor != (uint8_t)player[PIT417_PROFILE_ARMOR]) {
        if (!pit417_load_equipment(&session->game, PIT417_ARMOR, armor, &candidate))
            return false;
        armor_offer = read_le16(candidate.record + 0x19) || candidate.rating > arena->armor.rating;
    }
    if (!offer_equipment(arena, PIT417_ARMOR, armor, armor_offer ? &candidate : NULL, &arena->armor,
            offered, equipment[PIT417_ARMOR]))
        return false;

    char *inventory = record + 0x2e;
    for (unsigned item = 0; item < PIT417_MAGIC_ITEMS; ++item) {
        unsigned bit = 1U << (item % 8);
        if (!((uint8_t)inventory[item / 8] & bit) || pit417_has_magic(&session->player, item))
            continue;
        char descriptor[PIT417_MAGIC_SIZE], name[19];
        if (!pit417_read_catalog(&session->game, PIT417_MAGIC, item, descriptor, sizeof descriptor))
            return false;
        if (session->pterm && (!pit417_pterm_send_byte(session->pterm, item)
            || !pit417_pterm_send(session->pterm, descriptor, sizeof descriptor)))
            return false;
        snprintf(name, sizeof name, "%.18s", descriptor);
        enum loot_choice choice = loot_offer(arena, PIT417_MAGIC, name, NULL, NULL);
        if (choice == LOOT_FAILED)
            return false;
        *offered = true;
        if (choice == LOOT_TAKE) {
            if (!pit417_set_magic(&session->player, item, true))
                return false;
            if (arena->loot_peer && !pit417_set_magic(arena->loot_peer, item, false))
                return false;
            if (session->live) {
                enum pit417_live_result saved = commit_live_loot(arena);
                if (saved == LIVE_ERROR)
                    return false;
                if (saved == LIVE_CHANGED)
                    break;
            }
            inventory[item / 8] = (uint8_t)inventory[item / 8] & ~bit;
        }
    }
    return !session->pterm || pit417_pterm_send_byte(session->pterm, PIT417_MAGIC_ITEMS);
}

static bool show_rewards(struct arena *arena, struct actor *actor, bool escaped,
    int32_t score, int32_t cash, int level_change, int health_change)
{
    struct session *session = arena->session;
    struct pit417_text *screen = &session->screen;
    bool summary = session->player.bytes[PIT417_PROFILE_STATUS_WINDOW] != 0;
    bool offered = false;
    char equipment[3][LOOT_TEXT_SIZE] = {{0}};
    const struct pit417_pterm *link = session->pterm;
    if (link && (!pit417_pterm_send_dword(link, score) || (!escaped && !pit417_pterm_send_dword(link, cash))
        || !pit417_pterm_send_word(link, read_le16(session->player.bytes + PIT417_PROFILE_LEVEL))))
        return false;
    bool visible = pit417_text_visible(screen);
    if (visible) {
        draw_arena(arena, false);
        pit417_text_copy(screen, 1, 3, 1, 1, PIT417_PROMPT_ROW, 80);
        if (session->ega)
            pit417_ega_copy_page(session->ega, 1, 3);
        if (summary && !pit417_game_scene(screen, false, escaped ? 67 : 68))
            return false;
    }
    if (!escaped && !offer_actor_loot(arena, actor, &offered, equipment))
        return false;
    if (offered && !rebuild_player_modifiers(arena))
        return false;
    if (link && ((offered && !pit417_pterm_send(link, arena->modifiers, sizeof arena->modifiers))
        || (level_change && !pit417_pterm_send_word(link, health_change))))
        return false;
    if (summary && visible) {
        if (session->ega) {
            pit417_ega_copy_page(session->ega, 3, 1);
            pit417_ega_draw(session, escaped ? 67 : 68, false);
            if (!escaped) {
                for (unsigned i = 0; i < sizeof equipment / sizeof equipment[0]; ++i)
                    pit417_ega_label(session->ega, 1, 192, 68 + 10 * (int)i, 0, equipment[i], 11, 8);
            }
        }
        char line[40];
        if (!escaped) {
            snprintf(line, sizeof line, "You find %ld gold pieces.", (long)cash);
            pit417_text_write(screen, 1, 8, 23, line, 0, false, 94);
            if (session->ega)
                pit417_ega_label(session->ega, 1, 192, 98, 0, line, 14, 8);
        }
        snprintf(line, sizeof line, "Your SCORE increases %ld pts.", (long)score);
        pit417_text_write(screen, 1, escaped ? 12 : 9, 23, line, 0, false, 94);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 192, escaped ? 87 : 108, 0, line, 14, 8);
        if (level_change) {
            snprintf(line, sizeof line, "You gain %d level(s)...", level_change);
            pit417_text_write(screen, 1, escaped ? 13 : 10, 23, line, 0, false, 94);
            if (session->ega)
                pit417_ega_label(session->ega, 1, 192, escaped ? 98 : 119, 0, line, 14, 8);
        }
        pit417_text_copy(screen, 3, 1, 15, 1, PIT417_PROMPT_ROW, 80);
        pit417_ansi_show(screen);
        if (!link) {
            od_clear_keybuffer();
            if (session->live && arena->loot_peer)
                read_key(screen, 22, 77, loot_time(arena));
            else
                pit417_dismiss(session, 22, 77);
        }
    }
    if (link && summary && !pit417_dismiss(session, 22, 77))
        return false;
    if (visible)
        pit417_text_copy(screen, 3, 1, 1, 1, PIT417_PROMPT_ROW, 80);
    /* The next Arena draw refreshes the combat fields after a trade. */
    return true;
}

static int award_score(struct arena *arena, int32_t score)
{
    char *player = arena->session->player.bytes;
    int32_t total = (int32_t)(read_le32(player + PIT417_PROFILE_SCORE) + (uint32_t)score);
    if (total > ARENA_SCORE_MAX)
        total = ARENA_SCORE_MAX;
    unsigned old_level = read_le16(player + PIT417_PROFILE_LEVEL);
    unsigned new_level = level_from_score(total, arena->session->demo);
    write_le16(player + PIT417_PROFILE_LEVEL, new_level);
    pit417_set_turn_limits(&arena->session->player);
    if (new_level > old_level) {
        int max = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        int health = read_le16(player + PIT417_PROFILE_HEALTH);
        int increase = pit417_roll_sum(new_level - old_level, 10);
        if (increase > INT16_MAX - max)
            increase = INT16_MAX - max;
        write_le16(player + PIT417_PROFILE_MAX_HEALTH, max + increase);
        write_le16(player + PIT417_PROFILE_HEALTH, health + increase);
    }
    retain_peaks(arena);
    write_le32(player + PIT417_PROFILE_SCORE, (uint32_t)total);
    return (int)new_level - (int)old_level;
}

static bool award_actor(struct arena *arena, unsigned index, bool escaped)
{
    struct actor *actor = &arena->actors[index];
    struct session *session = arena->session;
    char *player = session->player.bytes;
    int32_t score = arena_score(actor), cash = escaped ? 0 : arena_cash(actor);
    int maximum = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int level_change = award_score(arena, score);
    int health_change = read_le16(player + PIT417_PROFILE_MAX_HEALTH) - maximum;
    int64_t money = (int64_t)read_le32(player + PIT417_PROFILE_CASH) + cash;
    write_le32(player + PIT417_PROFILE_CASH,
        money > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : money < 0 ? 0 : money);
    write_le32(player + PIT417_PROFILE_WINS, read_le32(player + PIT417_PROFILE_WINS) + 1);
    /* Finish the award before a loot prompt or a music cue can end the session. */
    focus_enemy(arena, index);
    if (escaped)
        arena->escaped_health = actor->health;
    actor->health = 0;
    --arena->active;
    if (!arena->active)
        player[PIT417_PROFILE_STATE] = 1;
    if (!escaped) {
        bool visible = enemy_visible(arena, actor);
        unsigned sprite = (uint8_t)actor->packed[ACTOR_DESCRIPTOR + 0x87];
        if (session->ega) {
            pit417_ega_effect(session, (uint8_t)actor->packed[ACTOR_DESCRIPTOR + 0x84]);
            if (visible)
                ega_animation(arena, actor->pos, false, sprite, 12, 3, false);
        }
        mark_defeated(arena, actor->pos, visible, actor->color, visible ? sprite : UINT8_MAX);
        if (visible && (!session->ega || session->pterm))
            pit417_ansi_music(session, MUSIC_WIN);
    } else {
        set_combat_message(arena, 52, "%s escaped. You gain %ld points.",
            actor->name, (long)score);
    }
    /* The retreat path has already spent the actor's initiative for this turn. */
    arena->keep_enemy_bar = actor->initiative + escaped != (int)actor->moves;
    if (!show_rewards(arena, actor, escaped, score, cash, level_change, health_change))
        return false;
    arena->keep_enemy_bar = true;
    if (arena->active > 1) {
        for (unsigned i = 0; i < arena->count; ++i) {
            if (arena->actors[i].health > 0) {
                arena->caption_survivor = &arena->actors[i];
                break;
            }
        }
    }
    return true;
}

static struct position dominant_step(const struct arena *arena, struct position from,
    struct position target, bool allow_opening, bool avoid_line)
{
    int rows = target.row - from.row, cols = target.col - from.col;
    int dy = rows < 0 ? -1 : 1, dx = cols < 0 ? -1 : 1;
    struct position next;
    if (abs(rows) > abs(cols)) {
        next = step(from, position_at(dy, 0));
        if (avoid_line || !open_tile(arena, next, allow_opening)) {
            next.col += dx;
            if (!open_tile(arena, next, allow_opening))
                next.col -= 2 * dx;
        }
    } else if (abs(cols) > abs(rows)) {
        next = step(from, position_at(0, dx));
        if (avoid_line || !open_tile(arena, next, allow_opening)) {
            next.row += dy;
            if (!open_tile(arena, next, allow_opening))
                next.row -= 2 * dy;
        }
    } else {
        next = step(from, position_at(dy, dx));
    }
    return open_tile(arena, next, allow_opening) ? next : from;
}

static struct position approach_step(const struct arena *arena, struct position from, bool alternate)
{
    struct position target = arena->player;
    int rows = target.row - from.row, cols = target.col - from.col;
    int dy = rows < 0 ? -1 : 1, dx = cols < 0 ? -1 : 1;
    if (alternate && abs(rows) != abs(cols)) {
        struct position next = from;
        if (abs(rows) > abs(cols)) {
            next.col += sign(cols);
            if (!open_tile(arena, next, false)) {
                next.row += dy;
                if (!open_tile(arena, next, false))
                    next.row -= 2 * dy;
            }
        } else {
            next.row += sign(rows);
            if (!open_tile(arena, next, false)) {
                next.col += dx;
                if (!open_tile(arena, next, false))
                    next.col -= 2 * dx;
            }
        }
        if (open_tile(arena, next, false))
            return next;
    } else if (!alternate && (rows == 0 || cols == 0) && projectiles(arena)
        && distance(from, target) < arena->ranged.range) {
        struct position next = dominant_step(arena, from, target, false, true);
        if (!same_tile(next, from))
            return next;
    }
    return dominant_step(arena, from, target, false, false);
}

static void move_enemy(struct actor *actor, struct position next)
{
    struct position old = actor->pos;
    if (same_tile(old, next))
        return;
    if (next.row > old.row)
        actor->packed[ACTOR_FACING] = next.col < old.col ? 0 : 2;
    else if (next.row < old.row)
        actor->packed[ACTOR_FACING] = next.col > old.col ? 1 : 3;
    else
        actor->packed[ACTOR_FACING] = next.col > old.col;
    actor->pos = next;

    int cell = actor->packed[ACTOR_PHASE] ? 2 : 1;
    if (actor->packed[ACTOR_CELL] == cell) {
        actor->packed[ACTOR_CELL] = 0;
        actor->packed[ACTOR_PHASE] = !actor->packed[ACTOR_PHASE];
    } else {
        actor->packed[ACTOR_CELL] = cell;
    }
}

static bool enemy_has_shot(const struct arena *arena, const struct actor *actor, int range)
{
    int rows = arena->player.row - actor->pos.row, cols = arena->player.col - actor->pos.col;
    int tiles = distance(actor->pos, arena->player);
    if (tiles < 2 || tiles > range || (rows && cols && abs(rows) != abs(cols)))
        return false;
    struct position delta = position_at(sign(rows), sign(cols));
    struct position tile = step(actor->pos, delta);
    while (!same_tile(tile, arena->player)) {
        if (!open_tile(arena, tile, false))
            return false;
        tile = step(tile, delta);
    }
    return true;
}

static void combat_notice(struct arena *arena, const char *message)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (link) {
        if (!arena->session->live && !arena->wire_failed && pit417_pterm_key(link, false) < 0)
            arena->wire_failed = true;
        return;
    }
    set_combat_message(arena, 62, "%s", message);
    draw_arena(arena, false);
    od_clear_keybuffer();
    pit417_ansi_key_at(22, 77);
}

static void magic_notice(struct arena *arena, const char *message)
{
    if (arena->session->live) {
        int length = strcspn(message, "<");
        if (length && message[length - 1] == ' ')
            --length;
        set_combat_message(arena, 62, "%.*s", length, message);
        return;
    }
    combat_notice(arena, message);
    arena->message[0] = '\0';
}

static int damage_player(struct arena *arena, const struct pit417_damage *damage)
{
    char *player = arena->session->player.bytes;
    char *mods = arena->modifiers;
    unsigned statuses = damage->statuses;
    if (arena->session->pterm && !pterm_damage(arena->session->pterm, damage)) {
        arena->wire_failed = true;
        return 0;
    }
    if ((statuses & DAMAGE_POISON) && !player[PIT417_PROFILE_POISON])
        player[PIT417_PROFILE_POISON] = arena_overcomes_resistance(arena, mods, MOD_POISON);
    if ((statuses & DAMAGE_DISEASE) && !player[PIT417_PROFILE_DISEASE])
        player[PIT417_PROFILE_DISEASE] = arena_overcomes_resistance(arena, mods, MOD_DISEASE);
    if ((statuses & DAMAGE_PARALYSIS) && arena_overcomes_resistance(arena, mods, MOD_PARALYSIS)) {
        arena->initiative = 0;
        arena->attacks_left = 0;
        combat_notice(arena, "YOU ARE PARALYZED! <Press Any Key>");
    }
    if ((statuses & DAMAGE_BLINDNESS) && !player[PIT417_PROFILE_BLIND]
        && arena_overcomes_resistance(arena, mods, MOD_BLINDNESS)) {
        player[PIT417_PROFILE_BLIND] = 1;
        combat_notice(arena, "YOU ARE BLINDED! <Press Any Key>");
    }
    if ((statuses & DAMAGE_FEAR) && !arena->save.player[0x94])
        arena->save.player[0x94] = arena_overcomes_resistance(arena, mods, MOD_FEAR);

    int bonus = arena_elemental_bonus(arena, damage, mods);
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    if (damage->drain_levels && !mods[MOD_LEVEL_DRAIN]) {
        int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL) - damage->drain_levels;
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH) - damage->drain_health;
        health -= damage->drain_health;
        if (level < 1)
            health = level = 0;
        write_le16(player + PIT417_PROFILE_LEVEL, level);
        write_le32(player + PIT417_PROFILE_SCORE, level_threshold(level, arena->session->demo));
        write_le16(player + PIT417_PROFILE_MAX_HEALTH, maximum > 0 ? maximum : 0);
        write_le16(player + PIT417_PROFILE_HEALTH, health > 0 ? health : 0);
        combat_notice(arena, "LEVEL DRAINED! <Press Any Key>");
    }
    int applied = pit417_resolve_damage(damage, bonus, health > 0 ? health : 0, mods);
    health -= applied;
    write_le16(player + PIT417_PROFILE_HEALTH, health > 0 ? health : 0);
    if (damage->instant_death && !mods[MOD_INSTANT_DEATH])
        combat_notice(arena, "INSTANT KILL... <Press Any Key>");
    return applied;
}

static int damage_enemy(struct arena *arena, struct actor *actor, const struct pit417_damage *damage)
{
    char *mods = actor->packed + ACTOR_MODS;
    if (arena->session->pterm) {
        if (!pterm_enemy_damage(arena, actor, damage))
            return -1;
    } else {
        if ((damage->statuses & DAMAGE_PARALYSIS) && pit417_overcomes_resistance(mods, MOD_PARALYSIS)) {
            actor->initiative = 0;
            actor->attacks_left = 0;
        }
        if ((damage->statuses & DAMAGE_FEAR) && actor->strategy != 0
            && pit417_overcomes_resistance(mods, MOD_FEAR)) {
            actor->strategy = 0;
            actor->packed[ACTOR_DESCRIPTOR + 0x2c] = 0;
        }
    }
    int bonus = arena_elemental_bonus(arena, damage, mods);
    if (damage->drain_levels && !mods[MOD_LEVEL_DRAIN])
        bonus += damage->drain_health;
    return arena->wire_failed ? -1 : pit417_resolve_damage(damage, bonus, actor->health, mods);
}

static bool enemy_attack(struct arena *arena, struct actor *actor,
    const struct equipment *weapon, bool ranged)
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    char *player = session->player.bytes;
    const char *mods = actor->packed + ACTOR_MODS;
    unsigned shots = ranged ? weapon->firing_rate + (uint8_t)mods[MOD_EXTRA_SHOTS] : 1;
    if (link && !ranged && actor->attacks > 1 && (!pit417_pterm_send_string(link, weapon->name)
        || !pit417_pterm_send_byte(link, (uint8_t)weapon->record[0x25])))
        return false;
    draw_arena(arena, false);
    for (unsigned i = 0; i < shots; ++i) {
        ega_attack(arena, actor, arena->player, weapon, ranged);
        if (ranged) {
            if (!session->ega || session->pterm)
                pit417_ansi_music(session, MUSIC_FIRE);
            animate_missile(arena, actor->pos, arena->player,
                (uint8_t)weapon->record[0x28], (uint8_t)weapon->record[0x29]);
        }
        int hit = pit417_roll_hit(weapon, actor->level, session->game.enemy_hit,
            arena->armor.rating, mods, arena->modifiers, false, NULL);
        if (link && !pit417_pterm_send_byte(link, hit))
            return false;
        if (!session->ega || session->pterm)
            pit417_ansi_music(session, hit ? MUSIC_HIT : MUSIC_MISS);
        if (!hit)
            continue;
        hit_flash(arena, arena->player, true);
        int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL);
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        struct pit417_damage damage;
        pit417_weapon_damage(&damage, weapon, ranged, hit, actor->level, level, level, maximum, mods);
        damage_player(arena, &damage);
        if (arena->wire_failed)
            return false;
        draw_arena(arena, false);
    }
    --actor->attacks_left;
    return true;
}

static bool enemy_turn(struct arena *arena, unsigned index)
{
    struct actor *actor = &arena->actors[index];
    const struct pit417_pterm *link = arena->session->pterm;
    int cutoff = actor->max_health / 10;
    bool retreating = actor->strategy == 0 || (actor->strategy <= 7 && (actor->strategy & 1)
        && actor->health <= (cutoff > 0 ? cutoff : 1));
    --actor->initiative;
    focus_enemy(arena, index);
    if (retreating) {
        set_combat_message(arena, 63, "%s is Retreating...", actor->name);
        draw_arena(arena, false);
        move_enemy(actor, dominant_step(arena, actor->pos, arena->opening, true, false));
        if (arena->session->ega) {
            draw_arena(arena, false);
            pit417_ega_effect(arena->session, (uint8_t)actor->packed[ACTOR_DESCRIPTOR + 0x82]);
        }
        if (link && !pterm_position(link, actor->pos))
            return false;
        if (same_tile(actor->pos, arena->opening)) {
            if (link) {
                for (unsigned next = index + 1; next < arena->count; ++next) {
                    if (arena->actors[next].health > 0) {
                        --arena->actors[next].initiative;
                        break;
                    }
                }
            }
            return award_actor(arena, index, true);
        }
        draw_arena(arena, false);
    } else if (actor->attacks_left) {
        bool armed = actor->packed[ACTOR_DESCRIPTOR + 0x27] != 0;
        if (armed && enemy_has_shot(arena, actor, actor->ranged.range)) {
            return enemy_attack(arena, actor, &actor->ranged, true);
        } else if (distance(arena->player, actor->pos) == 1) {
            if (actor->attacks > 1) {
                if (actor->melee_cursor >= actor->attacks)
                    actor->melee_cursor = 0;
                actor->held = actor->melee[actor->melee_cursor++];
            }
            return enemy_attack(arena, actor, &actor->held, false);
        } else {
            move_enemy(actor, approach_step(arena, actor->pos, armed && xp_random(2) == 0));
            if (arena->session->ega) {
                draw_arena(arena, false);
                pit417_ega_effect(arena->session, (uint8_t)actor->packed[ACTOR_DESCRIPTOR + 0x82]);
            }
            if (link && !pterm_position(link, actor->pos))
                return false;
            draw_arena(arena, false);
        }
    }
    return true;
}

static int read_attack_direction(struct arena *arena, tODMilliSec timeout)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (link) {
        if (arena->session->ega) {
            arena->aim = true;
            draw_arena(arena, false);
            arena->aim = false;
        }
        if (!pit417_pterm_flush(link)) {
            arena->wire_failed = true;
            return 0;
        }
        uint32_t started = pit417_ansi_session_milliseconds();
        for (;;) {
            uint32_t elapsed = pit417_ansi_session_milliseconds() - started;
            int key = timeout == OD_NO_TIMEOUT ? pit417_pterm_key(link, false)
                : elapsed < timeout ? pit417_pterm_poll_key(link, timeout - elapsed) : 0;
            if (!key)
                key = pit417_pterm_timeout_key(link, 'c');
            if (key < 0) {
                arena->wire_failed = true;
                return 0;
            }
            if (!key || toupper((unsigned char)key) == 'C')
                return 0;
            if (key >= '1' && key <= '9' && key != '5')
                return key - '0';
        }
    }
    static const char prompt[] = "Which direction: <1-4><6-9><C>ancel?";
    pit417_text_write(&arena->session->screen, 1, PIT417_PROMPT_ROW, 1, prompt, 39, false, 11);
    arena->aim = true;
    draw_arena(arena, false);
    arena->aim = false;
    for (;;) {
        int key = read_key(&arena->session->screen, PIT417_PROMPT_ROW, 36, timeout);
        if (key < 0 || key == 27 || key == 'C')
            return 0;
        if (key >= '1' && key <= '9' && key != '5')
            return key - '0';
        if (timeout != OD_NO_TIMEOUT && key != '5')
            return 0;
    }
}

static int read_direction(struct arena *arena)
{
    return read_attack_direction(arena, OD_NO_TIMEOUT);
}

static int trace_target(const struct arena *arena, int direction, unsigned range, struct position *tile)
{
    *tile = arena->player;
    for (unsigned dist = 1; dist <= range; ++dist) {
        *tile = step(*tile, directions[direction]);
        if (!interior(*tile))
            break;
        int target = actor_at(arena, *tile);
        if (target >= 0)
            return target;
    }
    return -1;
}

static bool player_attack(struct arena *arena, bool ranged, int direction)
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    const struct equipment *weapon = ranged ? &arena->ranged : &arena->melee;
    set_combat_message(arena, 52, "%s: %s...", ranged ? "FIRING" : "SWINGING", weapon->name);
    draw_arena(arena, false);
    struct position tile;
    int target = trace_target(arena, direction, ranged ? weapon->range : 1, &tile);
    ega_attack(arena, NULL, step(arena->player, directions[direction]), weapon, ranged);
    --arena->attacks_left;
    if (target < 0 || (ranged && distance(arena->player, tile) == 1)) {
        if (ranged) {
            if (target < 0)
                animate_missile(arena, arena->player, tile,
                    (uint8_t)weapon->record[0x28], (uint8_t)weapon->record[0x29]);
            spend_projectile(arena);
        }
        set_combat_message(arena, 52, "%s", !ranged ? "There is NO ONE THERE!"
            : target < 0 ? "You MISSED by a mile..." : "The Enemy BLOCKED your shot...");
        draw_arena(arena, false);
        return true;
    }

    focus_enemy(arena, target);
    struct actor *actor = &arena->actors[target];
    int level = read_le16(session->player.bytes + PIT417_PROFILE_LEVEL);
    unsigned shots = ranged ? weapon->firing_rate + (uint8_t)arena->modifiers[MOD_EXTRA_SHOTS] : 1;
    for (unsigned i = 0; i < shots && (!ranged || projectiles(arena)); ++i) {
        if (ranged) {
            animate_missile(arena, arena->player, tile,
                (uint8_t)weapon->record[0x28], (uint8_t)weapon->record[0x29]);
            spend_projectile(arena);
        }
        struct pit417_hit_attempt attempt;
        int result = pit417_roll_hit(weapon, level, session->game.player_hit, actor->armor.rating,
            arena->modifiers, actor->packed + ACTOR_MODS, true, &attempt);
        if (link && !pterm_attempt(link, &attempt))
            return false;
        if (result)
            hit_flash(arena, actor->pos, result == 2);
        if (!session->ega || session->pterm)
            pit417_ansi_music(session, result ? MUSIC_HIT : MUSIC_MISS);
        if (!result) {
            set_combat_message(arena, 52, "You MISSED...");
            draw_arena(arena, false);
            continue;
        }
        struct pit417_damage damage;
        pit417_weapon_damage(&damage, weapon, ranged, result, level, level, actor->level,
            actor->max_health, arena->modifiers);
        int applied = damage_enemy(arena, actor, &damage);
        if (applied < 0)
            return false;
        set_combat_message(arena, 52, "YOU HIT doing %d pts. of damage.", applied);
        if (applied >= actor->health)
            return award_actor(arena, target, false);
        actor->health -= applied;
        draw_arena(arena, false);
    }
    return true;
}

static void restore_tile(const struct pit417_text *screen, struct position p)
{
    pit417_ansi_show_cell(screen, p.row, p.col, screen->pages[1][p.row - 1][p.col - 1]);
}

static void hit_flash(const struct arena *arena, struct position p, bool critical)
{
    if (!pit417_text_visible(&arena->session->screen))
        return;
    if (arena->session->ega) {
        pit417_ega_effect(arena->session, 18);
        ega_animation(arena, p, true, 20, 0, 8, true);
        return;
    }
    static const uint8_t colors[] = {15, 14, 4};
    const struct session *session = arena->session;
    struct pit417_cell star = {'*', 0};
    for (unsigned i = critical ? 0 : sizeof colors - 1; i < sizeof colors; ++i) {
        star.attribute = colors[i];
        pit417_ansi_show_cell(&session->screen, p.row, p.col, star);
        if (!session->remote)
            od_sleep(critical ? 3 : 25);
        else if (session->screen.operator_view)
            od_kernel();
    }
    restore_tile(&session->screen, p);
}

static void animate_missile(const struct arena *arena, struct position from, struct position end,
    unsigned index, unsigned style)
{
    if (!pit417_text_visible(&arena->session->screen))
        return;
    int last = distance(from, end);
    if (!last || style > 3)
        return;
    struct session *session = arena->session;
    if (session->ega) {
        if (last < 2 || session->player.bytes[PIT417_PROFILE_BLIND])
            return;
        static const unsigned poses[9] = {5, 6, 7, 3, 0, 4, 0, 1, 2};
        int dx = sign(end.col - from.col), dy = sign(end.row - from.row);
        if (dx && dy && abs(end.col - from.col) != abs(end.row - from.row))
            return;
        int x = (from.col - ARENA_LEFT) * 20, y = (from.row - ARENA_TOP) * 10;
        bool beam = style == 3;
        int first = beam || style == 0 ? 2 : 1;
        int count = beam ? (last - 1) * 2 : last - first + 1;
        pit417_ega_copy_page(session->ega, 1, 0);
        for (int i = 0; i < count * (beam ? 2 : 1); ++i) {
            int offset = (i % count + first) * (beam ? 10 : 20);
            int px = x + dx * offset, py = y + dy * (offset / 2);
            if (i < count) {
                unsigned cell = style == 0 ? 0 : style == 1 ? (unsigned)i % 8 : poses[(dy + 1) * 3 + dx + 1];
                pit417_ega_sprite(session->ega, px, py, true, index, cell);
            } else {
                pit417_ega_restore(session->ega, 0, px, py, 20, 10);
            }
            pit417_ega_show(session);
            od_sleep(55);
            if (!beam)
                pit417_ega_restore(session->ega, 0, px, py, 20, 10);
        }
        pit417_ega_copy_page(session->ega, 0, 1);
        pit417_ega_show(session);
        return;
    }
    const struct pit417_text *screen = &session->screen;
    uint8_t missile[9];
    FILE *file = pit417_open(NULL, "PITMSL.ADF", "rb");
    if (!file)
        return;
    bool loaded = fseek(file, index * 9L, SEEK_SET) == 0
        && fread(missile, 1, sizeof missile, file) == sizeof missile;
    fclose(file);
    if (!loaded)
        return;
    int direction = 5 - 3 * sign(end.row - from.row) + sign(end.col - from.col);
    if (style == 3)
        --last;
    struct position p = from;
    unsigned directional = direction < 5 ? direction - 1 : direction - 2;
    struct pit417_cell cell;
    cell.attribute = missile[8];
    for (int i = 1; i <= last; ++i) {
        p = step(p, directions[direction]);
        if (style == 0 && i == 1)
            continue;
        unsigned frame = style == 0 ? 0 : style == 1 ? (i - 1) % 8 : directional;
        cell.character = missile[frame];
        pit417_ansi_show_cell(screen, p.row, p.col, cell);
        if (!session->remote)
            od_sleep(3);
        else if (screen->operator_view)
            od_kernel();
        if (style != 3)
            restore_tile(screen, p);
    }
    if (style == 3) {
        p = from;
        for (int i = 1; i <= last; ++i) {
            p = step(p, directions[direction]);
            restore_tile(screen, p);
        }
        restore_tile(screen, end);
    }
}

static bool magic_hit_enemy(struct arena *arena, unsigned target, int base, uint16_t effects)
{
    struct actor *actor = &arena->actors[target];
    struct pit417_damage damage;
    focus_enemy(arena, target);
    hit_flash(arena, actor->pos, true);
    if (!arena->session->ega || arena->session->pterm)
        pit417_ansi_music(arena->session, MUSIC_HIT);
    pit417_magic_damage(&damage, base, effects, actor->level, actor->max_health, arena->modifiers);
    int applied = damage_enemy(arena, actor, &damage);
    if (applied < 0)
        return false;
    set_combat_message(arena, 52, "YOU HIT doing %d pts. of damage.", applied);
    if (applied >= actor->health)
        return award_actor(arena, target, false);
    actor->health -= applied;
    return true;
}

static enum item_action aim_magic(struct arena *arena, const char *item,
    const char *name, uint16_t effects, bool damaging)
{
    int direction = read_direction(arena);
    if (!direction)
        return ITEM_CANCELED;
    pit417_text_write(&arena->session->screen, 1, PIT417_PROMPT_ROW, 1, "", 80, false, 7);
    set_combat_message(arena, 52, "FIRING: %s...", name);
    draw_arena(arena, false);
    struct position tile;
    int target = trace_target(arena, direction, (uint8_t)item[0x5d], &tile);
    if (target < 0) {
        animate_missile(arena, arena->player, tile, (uint8_t)arena->ranged.record[0x28],
            (uint8_t)arena->ranged.record[0x29]);
        set_combat_message(arena, 52, "You MISSED by a mile...");
    } else if (abs(arena->player.row - tile.row) == 1 || abs(arena->player.col - tile.col) == 1) {
        set_combat_message(arena, 52, "The Enemy BLOCKED your shot...");
    } else {
        animate_missile(arena, arena->player, tile, (uint8_t)item[0x5e], (uint8_t)item[0x5f]);
        if (!magic_hit_enemy(arena, target, damaging ? pit417_magic_amount(item) : 0, effects))
            return ITEM_FAILED;
    }
    return ITEM_USED;
}

static enum item_action magic_hit_player(struct arena *arena, const char *item, uint16_t effects)
{
    const char *player = arena->session->player.bytes;
    unsigned source = 0;
    while (arena->actors[source].health <= 0)
        ++source;
    struct pit417_damage damage;
    hit_flash(arena, arena->player, true);
    if (!arena->session->ega || arena->session->pterm)
        pit417_ansi_music(arena->session, MUSIC_HIT);
    pit417_magic_damage(&damage, pit417_magic_amount(item), effects,
        (int16_t)read_le16(player + PIT417_PROFILE_LEVEL),
        (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH), arena->actors[source].packed + ACTOR_MODS);
    damage_player(arena, &damage);
    return read_le16(player + PIT417_PROFILE_HEALTH) ? ITEM_USED : ITEM_DEFEAT;
}

static void teleport_player(struct arena *arena)
{
    enum { ROWS = ARENA_BOTTOM - ARENA_TOP - 1, COLS = ARENA_RIGHT - ARENA_LEFT - 1 };
    /* Preserve the two coordinate rolls, with a finite fallback if every roll is blocked. */
    for (unsigned attempt = 0; attempt < ROWS * COLS; ++attempt) {
        int row = ARENA_TOP + pit417_roll_sum(1, ROWS);
        int col = ARENA_LEFT + pit417_roll_sum(1, COLS);
        struct position tile = position_at(row, col);
        if (open_tile(arena, tile, false)) {
            arena->player = tile;
            return;
        }
    }
    for (int row = ARENA_TOP + 1; row < ARENA_BOTTOM; ++row) {
        for (int col = ARENA_LEFT + 1; col < ARENA_RIGHT; ++col) {
            struct position tile = position_at(row, col);
            if (open_tile(arena, tile, false)) {
                arena->player = tile;
                return;
            }
        }
    }
}

static void magic_change_level(struct arena *arena, int roll, bool gain)
{
    char *player = arena->session->player.bytes;
    int old_level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL);
    int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    int change = gain ? roll : -roll;
    int level = (int16_t)(old_level + change);
    int delta = old_level ? (int16_t)((int32_t)(maximum / old_level) * change) : 0;
    maximum = (int16_t)(maximum + delta);
    health = level ? (int16_t)(health + delta) : 0;
    if (!gain) {
        if (health == 0)
            health = 1;
        if (maximum < 10)
            maximum = health = 10;
    }
    write_le16(player + PIT417_PROFILE_LEVEL, level);
    write_le16(player + PIT417_PROFILE_HEALTH, health);
    write_le16(player + PIT417_PROFILE_MAX_HEALTH, maximum);
    write_le32(player + PIT417_PROFILE_SCORE, level_threshold(level, arena->session->demo));
    if (gain) {
        char message[ARENA_MESSAGE_SIZE];
        snprintf(message, sizeof message, "YOU GAINED %d LEVELS! <Any Key>", roll);
        magic_notice(arena, message);
    } else {
        magic_notice(arena, "LEVEL DRAINED! <Press Any Key>");
    }
}

static enum item_action apply_magic(struct arena *arena, const char *item)
{
    const struct pit417_pterm *link = arena->session->pterm;
    char *player = arena->session->player.bytes;
    unsigned effect = (uint8_t)item[0x12];
    if (!item[0x14] || pit417_apply_magic_modifier(arena->modifiers, item))
        return ITEM_USED;
    switch (effect) {
    case 11: arena->initiative = 0; break;
    case 16: arena->save.player[7] = 1; break;
    case 17: return aim_magic(arena, item, "Confusion", 0, false);
    case 18: case 19:
        player[PIT417_PROFILE_BLIND] = effect == 18;
        magic_notice(arena, effect == 18 ? "YOU ARE BLINDED! <Press Any Key>"
            : "BLINDNESS CURED! <Press Any Key>");
        break;
    case 21: return aim_magic(arena, item, "Blindness", DAMAGE_BLINDNESS, false);
    case 22: player[PIT417_PROFILE_DISEASE] = 1; break;
    case 23:
        player[PIT417_PROFILE_DISEASE] = 0;
        magic_notice(arena, "DISEASE CURED! <Press Any Key>");
        break;
    case 25: return aim_magic(arena, item, "Diseased", DAMAGE_DISEASE, false);
    case 26:
        arena->initiative = 0;
        magic_notice(arena, "YOU ARE PARALYZED! <Press Any Key>");
        return ITEM_PARALYZED;
    case 29: return aim_magic(arena, item, "Paralysis", DAMAGE_PARALYSIS, false);
    case 30: case 31:
        player[PIT417_PROFILE_POISON] = effect == 30;
        magic_notice(arena, effect == 30 ? "YOU ARE POISONED!<Press Any Key>"
            : "POISON CURED! <Press Any Key>");
        break;
    case 33: return aim_magic(arena, item, "Poisonous", DAMAGE_POISON, false);
    case 34: case 35: arena->save.player[0x94] = effect == 34; break;
    case 37: return aim_magic(arena, item, "Fear", DAMAGE_FEAR, false);
    case 38: return magic_hit_player(arena, item, 1U << 5);
    case 42: return magic_hit_player(arena, item, 1U << 6);
    case 46: return magic_hit_player(arena, item, 1U << 7);
    case 40: return aim_magic(arena, item, "Cold", 1U << 5, true);
    case 44: return aim_magic(arena, item, "Flame", 1U << 6, true);
    case 48: return aim_magic(arena, item, "Electric", 1U << 7, true);
    case 41: case 45: case 49: case 53: {
        unsigned effects = effect == 53 ? 0 : 1U << (5 + (effect - 41) / 4);
        for (unsigned i = 0; i < arena->count; ++i) {
            if (arena->actors[i].health > 0
                && !magic_hit_enemy(arena, i, pit417_magic_amount(item), effects))
                return ITEM_FAILED;
        }
        break;
    }
    case 50:
        arena->save.player[7] = 1;
        teleport_player(arena);
        if (link && (!pit417_pterm_send_byte(link, arena->player.row)
            || !pit417_pterm_send_byte(link, arena->player.col)))
            return ITEM_FAILED;
        break;
    case 51: return aim_magic(arena, item, "Explosive", 0, true);
    case 52: case 57: return magic_hit_player(arena, item, 0);
    case 55: {
        int outcome = pit417_roll_sum(1, 3);
        if (link && !pit417_pterm_send_byte(link, outcome))
            return ITEM_FAILED;
        if (outcome == 1) {
            magic_notice(arena, "There is no effect... <Any Key>");
        } else if (outcome == 2) {
            magic_notice(arena, "A bright note sounds... <Any Key>");
            unsigned target = xp_random(arena->active);
            if (link && !pit417_pterm_send_byte(link, target))
                return ITEM_FAILED;
            for (unsigned i = 0; i < arena->count; ++i) {
                if (arena->actors[i].health > 0 && target-- == 0) {
                    if (!magic_hit_enemy(arena, i, pit417_magic_amount(item), 0))
                        return ITEM_FAILED;
                    break;
                }
            }
        } else {
            magic_notice(arena, "A sour note sounds... <Any Key>");
            return magic_hit_player(arena, item, 0);
        }
        break;
    }
    case 56: case 58: {
        int max = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        int pct = (int16_t)read_le16(item + 0x15);
        int divisor = pct ? 100 / pct : 100;
        if (!divisor)
            divisor = pct > 0 ? 1 : -1;
        int amount = effect == 56 ? max / divisor : pit417_magic_amount(item);
        if (link && effect == 58 && !pit417_pterm_send_word(link, amount))
            return ITEM_FAILED;
        int health = (int16_t)(read_le16(player + PIT417_PROFILE_HEALTH) + amount);
        write_le16(player + PIT417_PROFILE_HEALTH, health > max ? max : health);
        break;
    }
    case 59: case 60: {
        int amount = pit417_magic_amount(item);
        if (link && !pit417_pterm_send_word(link, amount))
            return ITEM_FAILED;
        magic_change_level(arena, amount, effect == 59);
        break;
    }
    case 61: return aim_magic(arena, item, "Level Drain", 1U << 9, true);
    case 62: {
        int max = (int16_t)read_le16(arena->save.player + 0x92);
        write_le16(player + PIT417_PROFILE_LEVEL, read_le16(arena->save.player + 0x90));
        write_le16(player + PIT417_PROFILE_MAX_HEALTH, max);
        if ((int16_t)read_le16(player + PIT417_PROFILE_HEALTH) > max)
            write_le16(player + PIT417_PROFILE_HEALTH, max);
        break;
    }
    }
    return ITEM_USED;
}

static bool choose_combat_item(struct arena *arena, bool timed, int *selected)
{
    struct session *session = arena->session;
    struct pit417_text *screen = &session->screen;
    pit417_text_copy(screen, 1, 3, 1, 1, PIT417_PROMPT_ROW, 80);
    bool chose = pit417_choose_arena_item(session, timed, selected);
    pit417_text_copy(screen, 3, 1, 1, 1, PIT417_PROMPT_ROW, 80);
    return chose && pit417_menu_load(screen, 37);
}

static enum item_action use_item(struct arena *arena)
{
    struct session *session = arena->session;
    int selected;
    if (!choose_combat_item(arena, false, &selected))
        return ITEM_FAILED;
    if (selected < 0)
        return ITEM_CANCELED;
    char item[PIT417_MAGIC_SIZE];
    if (!pit417_read_catalog(&session->game, PIT417_MAGIC, selected, item, sizeof item))
        return ITEM_FAILED;
    if (session->pterm && !pit417_pterm_send(session->pterm, item, sizeof item))
        return ITEM_FAILED;
    /* Commit the selection before aiming or dismissing an effect can interrupt the call. */
    arena->attacks_left = 0;
    arena->mercy = false;
    if (item[0x1d] && !pit417_set_magic(&session->player, selected, false))
        return ITEM_FAILED;
    set_combat_message(arena, 52, "%.31s", item + 0x1e);
    draw_arena(arena, false);
    return apply_magic(arena, item);
}

bool pit417_release_rival(struct session *session)
{
    if (!session->rival_active)
        return true;
    struct pit417_profile restored = session->rival_saved;
    restored.bytes[PIT417_PROFILE_STATE] = 1;
    if (pit417_save_player(session->config.multiline, &session->rival_saved, &restored) != PIT417_PLAYER_OK)
        return false;
    session->rival_active = false;
    return true;
}

static bool settle_rival(struct arena *arena, enum arena_outcome outcome)
{
    struct session *session = arena->session;
    char *rival = session->rival.bytes, *player = session->player.bytes;
    if (outcome == ARENA_VICTORY) {
        rival[PIT417_PROFILE_STATE] = 0;
        write_le16(rival + PIT417_PROFILE_HEALTH, 1);
        write_le16(rival + PIT417_PROFILE_KILLER, read_le16(player + PIT417_PROFILE_NUMBER));
        write_le32(rival + PIT417_PROFILE_CASH, 0);
        write_le32(rival + PIT417_PROFILE_LOSSES, read_le32(rival + PIT417_PROFILE_LOSSES) + 1);
        rival[PIT417_PROFILE_TAUNT] = '\0';
    } else if (outcome == ARENA_ESCAPE || outcome == ARENA_MERCY || outcome == ARENA_ENEMY_DEFEAT) {
        write_le32(rival + PIT417_PROFILE_WINS, read_le32(rival + PIT417_PROFILE_WINS) + 1);
        if (outcome == ARENA_ENEMY_DEFEAT) {
            const struct actor *actor = &arena->actors[0];
            uint64_t cash = (uint64_t)read_le32(rival + PIT417_PROFILE_CASH) + read_le32(player + PIT417_PROFILE_CASH);
            write_le32(rival + PIT417_PROFILE_CASH, cash > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : (uint32_t)cash);
            write_le32(player + PIT417_PROFILE_CASH, 0);
            memset(player + PIT417_PROFILE_MAGIC_COUNT, 0, 1 + PIT417_MAGIC_ITEMS / 8);
            struct equipment melee;
            if (!pit417_load_equipment(&session->game, PIT417_MELEE, (uint8_t)rival[PIT417_PROFILE_MELEE], &melee))
                return false;
            if ((int16_t)melee.rating < (int16_t)arena->melee.rating)
                player[PIT417_PROFILE_MELEE] = rival[PIT417_PROFILE_MELEE];
            if ((int16_t)actor->ranged.rating < (int16_t)arena->ranged.rating)
                player[PIT417_PROFILE_RANGED] = rival[PIT417_PROFILE_RANGED];
            if (actor->armor.rating < arena->armor.rating)
                player[PIT417_PROFILE_ARMOR] = rival[PIT417_PROFILE_ARMOR];
        }
    }
    if (pit417_save_pair(session->config.multiline, &session->saved, &session->player,
            &session->rival_saved, &session->rival, NULL) != PIT417_PLAYER_OK)
        return false;
    session->saved = session->player;
    session->rival_active = false;
    if (outcome == ARENA_VICTORY && session->logged_arrival) {
        char alias[PIT417_PLAYER_NAME_SIZE + 1];
        snprintf(alias, sizeof alias, "%.36s", rival + PIT417_PROFILE_ALIAS);
        pit417_ansi_log_event(session, "killed", alias);
    }
    return true;
}

static bool settle_battle(struct arena *arena, enum arena_outcome outcome)
{
    struct session *session = arena->session;
    char *player = session->player.bytes;
    player[PIT417_PROFILE_STATE] = 1;
    if (outcome == ARENA_ESCAPE || outcome == ARENA_MERCY || outcome == ARENA_ENEMY_DEFEAT)
        write_le32(player + PIT417_PROFILE_LOSSES,
            read_le32(player + PIT417_PROFILE_LOSSES) + arena->active);
    if (outcome >= ARENA_ENEMY_DEFEAT) {
        unsigned recovery = read_le16(player + PIT417_PROFILE_MAX_HEALTH) / 3;
        write_le16(player + PIT417_PROFILE_HEALTH, recovery ? recovery : 1);
        if (outcome == ARENA_ENEMY_DEFEAT && (uint8_t)player[PIT417_PROFILE_POISON] > 1)
            player[PIT417_PROFILE_POISON] = 1;
        session->arena_defeated = true;
        session->departing = true;
    }
    if (session->rival_active) {
        if (!settle_rival(arena, outcome))
            return false;
    } else if (pit417_save_session_player(session) != PIT417_PLAYER_OK) {
        return false;
    }
    session->active_arena = NULL;
    if (session->logged_arrival) {
        if (outcome == ARENA_POISON_DEFEAT || outcome == ARENA_DISEASE_DEFEAT) {
            pit417_ansi_log_event(session, "defeated by", outcome == ARENA_POISON_DEFEAT ? "POISON" : "DISEASE");
        } else if (outcome == ARENA_ESCAPE || outcome == ARENA_MERCY || outcome == ARENA_ENEMY_DEFEAT) {
            const struct actor *opponent = &arena->actors[arena->focus];
            if (opponent->health <= 0) {
                for (unsigned i = 0; i < arena->count; ++i) {
                    if (arena->actors[i].health > 0) {
                        opponent = &arena->actors[i];
                        break;
                    }
                }
            }
            pit417_ansi_log_event(session, outcome == ARENA_ENEMY_DEFEAT ? "defeated by" : "retreated from",
                opponent->name);
        }
    }
    return true;
}

static bool finish_battle(struct arena *arena, enum arena_outcome outcome,
    char notice[ARENA_MESSAGE_SIZE])
{
    struct session *session = arena->session;
    bool comment = session->rival_active && outcome == ARENA_VICTORY;
    /* PTERM can request a save decision until the mercy notice is dismissed. */
    bool pending_mercy = session->pterm && outcome == ARENA_MERCY;
    if (!pending_mercy && !settle_battle(arena, outcome))
        return false;
    if (comment) {
        char taunt[PIT417_PLAYER_NAME_SIZE] = "";
        struct pit417_text *screen = &session->screen;
        bool accepted;
        if (!pit417_show_scene(screen, false, 102))
            return false;
        if (session->pterm) {
            accepted = pit417_pterm_edit_field(session, taunt, sizeof taunt, false, 12, 38, 35, 31);
        } else {
            od_clear_keybuffer();
            unsigned edit = session->ega ? pit417_ega_edit(session, taunt, sizeof taunt - 1, false, 250, 95, 322, 14, 9)
                : pit417_ansi_edit_line(screen, taunt, 12, 38, sizeof taunt - 1, false, 30, 31);
            accepted = edit == EDIT_RETURN_ACCEPT;
        }
        if (accepted && taunt[0]) {
            struct pit417_profile commented = session->rival;
            memcpy(commented.bytes + PIT417_PROFILE_TAUNT, taunt, strlen(taunt) + 1);
            if (pit417_save_player(session->config.multiline, &session->rival, &commented) == PIT417_PLAYER_ERROR)
                return false;
        }
    }

    if (outcome >= ARENA_ENEMY_DEFEAT) {
        struct pit417_text *screen = &session->screen;
        if (outcome == ARENA_ENEMY_DEFEAT && (!session->ega || session->pterm))
            pit417_ansi_music(session, MUSIC_DEATH);
        unsigned menu = 38 + xp_random(6);
        if (session->pterm && !pit417_pterm_send_byte(session->pterm, menu))
            return false;
        if (pit417_text_visible(screen)) {
            draw_arena(arena, true);
            if (session->ega)
                pit417_ega_set_menu(session->ega, menu);
            if (!pit417_menu_load(screen, menu) || !pit417_show_scene(screen, false, 70))
                return false;
        }
        if (!session->pterm)
            od_clear_keybuffer();
        return pit417_dismiss(session, 19, 64);
    }
    if (outcome == ARENA_ESCAPE)
        set_combat_message(arena, 52, "You retreated from the Arena.");
    if (outcome == ARENA_MERCY) {
        set_combat_message(arena, 52, "Your Opponent(s) let you go...<Any Key>");
        draw_arena(arena, false);
        if (session->pterm)
            return pit417_dismiss(session, 22, 77) && settle_battle(arena, outcome);
        pit417_ansi_key_at(22, 77);
    } else if (outcome == ARENA_ESCAPE) {
        strcpy(notice, arena->message);
    }
    return true;
}

static bool battle(struct arena *arena, char notice[ARENA_MESSAGE_SIZE])
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    char *player = session->player.bytes;
    bool repeat_input = false;
    for (;;) {
        if ((int16_t)read_le16(player + PIT417_PROFILE_LEVEL) > pit417_immortal_cutoff(session))
            return pit417_ansi_promote(session);
        if (link && !pit417_pterm_send_byte(link, 0))
            return false;
        bool exhausted = false;
        if (!repeat_input) {
            for (;;) {
                int best = arena->initiative, next = -1;
                exhausted = true;
                for (unsigned i = 0; i < arena->count; ++i) {
                    const struct actor *actor = &arena->actors[i];
                    if (actor->health <= 0 || actor->initiative <= 0)
                        continue;
                    exhausted = false;
                    if (actor->initiative > best) {
                        best = actor->initiative;
                        next = i;
                    }
                }
                if (next < 0)
                    break;
                if (!enemy_turn(arena, next))
                    return false;
                if (!arena->active)
                    return finish_battle(arena, ARENA_VICTORY, notice);
                if (read_le16(player + PIT417_PROFILE_HEALTH) == 0)
                    return finish_battle(arena, ARENA_ENEMY_DEFEAT, notice);
            }
            if (arena->initiative <= 0 && !refresh_round(arena))
                return false;
        }
        repeat_input = false;
        int key;
        int prompt_column = 0;
        if (pit417_text_visible(&session->screen)) {
            pit417_text_write(&session->screen, 1, PIT417_PROMPT_ROW, 1, "", 80, false, 7);
            prompt_column = pit417_ansi_prompt(&session->screen, session->config.show_time);
            draw_arena(arena, false);
        }
        if (link) {
            if (prompt_column)
                pit417_screen_cursor(&session->screen, PIT417_PROMPT_ROW, prompt_column);
            key = pit417_pterm_poll_key(link, 10000);
            if (!key)
                key = pit417_pterm_timeout_key(link, ' ');
            if (key < 0)
                return false;
            key = key ? toupper((unsigned char)key) : ' ';
        } else {
            key = read_key(&session->screen, PIT417_PROMPT_ROW, prompt_column, 10000);
        }
        if (arena->save.player[0x94]) {
            struct position next = dominant_step(arena, arena->player, arena->opening, true, false);
            set_combat_message(arena, 52, "You are AFRAID...");
            if (link || !same_tile(next, arena->player))
                key = '5' - 3 * (next.row - arena->player.row) + next.col - arena->player.col;
            if (link && !pit417_pterm_send_word(link, key))
                return false;
        }
        if (arena->save.player[7]) {
            key = '1' + xp_random(9);
            if (link && !pit417_pterm_send_word(link, key))
                return false;
        }
        unsigned action = link ? (key == 'A' ? 1 : key == 'F' ? 2 : key == 'U' ? 3 : key == 'B' ? 4 : 0)
            : pit417_menu_selection(&session->screen, key);
        unsigned active_before = arena->active;
        if (action == 1 || action == 2) {
            if (!arena->attacks_left || (action == 2 && !arena->ranged.projectile)) {
                repeat_input = link != NULL;
                continue;
            }
            int dir = read_direction(arena);
            if (arena->wire_failed)
                return false;
            if (!dir) {
                arena->mercy = false;
                repeat_input = link != NULL;
                continue;
            }
            if (action == 2 && !projectiles(arena)) {
                arena->mercy = false;
                repeat_input = link != NULL;
                set_combat_message(arena, 52, "You have run out of MISSLES...");
                continue;
            }
            if (!player_attack(arena, action == 2, dir))
                return false;
            arena->mercy = false;
        } else if (action == 3) {
            if (!arena->attacks_left) {
                repeat_input = link != NULL;
                continue;
            }
            enum item_action result = use_item(arena);
            arena->mercy = false;
            if (result == ITEM_FAILED || arena->wire_failed)
                return false;
            if (result == ITEM_DEFEAT)
                return finish_battle(arena, ARENA_ENEMY_DEFEAT, notice);
            if (result == ITEM_CANCELED || result == ITEM_PARALYZED) {
                repeat_input = result == ITEM_CANCELED;
                continue;
            }
        } else if (action == 4 && arena->mercy) {
            int roll = pit417_roll_sum(1, 100);
            if (link && !pit417_pterm_send_word(link, roll))
                return false;
            if (roll < 6)
                return finish_battle(arena, ARENA_MERCY, notice);
        } else if (key == '5' || key == ' ' || key < 0) {
            set_combat_message(arena, 52, "PASSED your move...");
        } else if (key >= '1' && key <= '9') {
            struct position next = step(arena->player, directions[key - '0']);
            if (!open_tile(arena, next, true)) {
                repeat_input = link != NULL;
                continue;
            }
            arena->player = next;
            ++arena->player_steps;
            struct position delta = directions[key - '0'];
            static const unsigned faces[9] = {3, 3, 1, 0, 0, 1, 0, 2, 2};
            arena->save.player[0x12] = faces[(delta.row + 1) * 3 + delta.col + 1];
            if (session->ega) {
                draw_arena(arena, false);
                pit417_ega_effect(session, 35);
            }
            if (same_tile(next, arena->opening))
                return finish_battle(arena, ARENA_ESCAPE, notice);
        } else {
            if (!link)
                continue;
            if (action == 4) {
                repeat_input = true;
                continue;
            }
            if (exhausted) {
                if (!refresh_round(arena))
                    return false;
                continue;
            }
        }
        if (!arena->active)
            return finish_battle(arena, ARENA_VICTORY, notice);
        if (active_before != arena->active)
            continue;
        if (--arena->initiative < 0 && !refresh_round(arena))
            return false;
        int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        int regen = pit417_modifier_word(arena->modifiers, MOD_HEALTH);
        if (regen) {
            health = (int16_t)(health + regen);
            if (health > maximum)
                health = maximum;
            else if (health < 0)
                health = 0;
            else
                set_combat_message(arena, 52, regen > 0 ? "You are REGENERATING..." : "You are DEGENERATING...");
        }
        int poison = (uint8_t)player[PIT417_PROFILE_POISON];
        bool disease = player[PIT417_PROFILE_DISEASE] != 0;
        if (poison) {
            set_combat_message(arena, 52, "You are POISONED...");
            draw_arena(arena, false);
        }
        health -= poison;
        bool lethal_poison = poison && health <= 0;
        if (disease && !lethal_poison)
            set_combat_message(arena, 52, "You have a DISEASE...");
        health -= disease;
        write_le16(player + PIT417_PROFILE_HEALTH, health > 0 ? health : 0);
        if (health <= 0) {
            enum arena_outcome defeat = lethal_poison ? ARENA_POISON_DEFEAT
                : disease ? ARENA_DISEASE_DEFEAT : ARENA_STATUS_DEFEAT;
            return finish_battle(arena, defeat, notice);
        }
        if (player[PIT417_PROFILE_BLIND])
            set_combat_message(arena, 52, "You are BLIND...");
    }
}

static bool pterm_saved_battle(const struct arena *arena)
{
    const struct pit417_pterm *link = arena->session->pterm;
    char header[4];
    write_le16(header, arena->count);
    write_le16(header + 2, arena->opening.row);
    if (!pit417_pterm_send(link, header, sizeof header))
        return false;
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *actor = &arena->actors[i];
        char fields[7];
        write_le16(fields, read_le16(actor->packed));
        write_le16(fields + 2, actor->pos.row);
        write_le16(fields + 4, actor->pos.col);
        fields[6] = actor->melee_cursor;
        if (!pit417_pterm_send(link, fields, sizeof fields)
            || !pit417_pterm_send(link, actor->packed + ACTOR_DESCRIPTOR, PIT417_ENEMY_SIZE)
            || !pit417_pterm_send_word(link, actor->initiative)
            || !pit417_pterm_send_word(link, actor->attacks_left)
            || !pit417_pterm_send_word(link, actor->health)
            || !pit417_pterm_send(link, actor->packed + ACTOR_CASH, 4)
            || !pit417_pterm_send(link, actor->packed + ACTOR_SCORE, 4)
            || !pterm_actor_equipment(link, actor))
            return false;
    }
    if (!pit417_pterm_send_byte(link, arena->defeated_count))
        return false;
    for (unsigned i = 0; i < arena->defeated_count; ++i) {
        if (!pterm_position(link, arena->defeated[i]))
            return false;
    }
    return pit417_pterm_send(link, arena->save.player, sizeof arena->save.player)
        && pit417_pterm_send(link, arena->modifiers, sizeof arena->modifiers);
}

static bool pterm_open_battle(struct arena *arena, bool resumed)
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    if (!(resumed ? pterm_saved_battle(arena) : pterm_combatants(arena)))
        return false;
    pit417_ansi_music(session, MUSIC_FIGHT);
    if (!resumed) {
        char positions[2 * ARENA_ACTORS];
        for (unsigned i = 0; i < arena->count; ++i) {
            positions[2 * i] = arena->actors[i].pos.row;
            positions[2 * i + 1] = arena->actors[i].pos.col;
        }
        if (!pit417_pterm_send(link, positions, 2 * arena->count))
            return false;
    }
    return pterm_position(link, arena->player) && pit417_pterm_send_byte(link, arena->opening.row)
        && pit417_pterm_send_byte(link, arena->opening.col) && (resumed || pterm_round(arena));
}

static bool draw_battle_entry(struct session *session);

static bool run_battle(struct arena *arena, bool resumed, char notice[ARENA_MESSAGE_SIZE])
{
    struct session *session = arena->session;
    arena->mercy = true;
    session->active_arena = arena;
    bool ready = true;
    if (session->pterm)
        ready = pterm_open_battle(arena, resumed)
            && (!session->screen.operator_view || draw_battle_entry(session));
    else if (!session->ega)
        pit417_ansi_music(session, MUSIC_FIGHT);
    if (ready && session->ega) {
        arena->entrance = true;
        draw_arena(arena, false);
        pit417_ega_effect(session, 52);
        arena->entrance = false;
    }
    bool result = ready && battle(arena, notice);
    session->active_arena = NULL;
    return result;
}

static bool equip_player(struct arena *arena)
{
    struct session *session = arena->session;
    return pit417_equipped(session, PIT417_MELEE, &arena->melee)
        && pit417_equipped(session, PIT417_RANGED, &arena->ranged)
        && pit417_equipped(session, PIT417_ARMOR, &arena->armor)
        && rebuild_player_modifiers(arena);
}

static void start_battle(struct arena *arena)
{
    place_actors(arena);
    new_round(arena);
    arena->save.player[0x12] = 1;
    write_le16(arena->save.actors + 6, UINT16_MAX);
    write_le16(arena->save.actors + 0x10, UINT16_MAX);
    write_le16(arena->save.actors + 0x12, UINT16_MAX);
    retain_peaks(arena);
}

static bool draw_battle_entry(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    struct pit417_cell title[PIT417_COLUMNS];
    bool keep_title = session->live || session->rival_active;
    if (keep_title)
        memcpy(title, screen->pages[session->live ? 4 : 1][14], sizeof title);
    pit417_text_clear(screen);
    if (!pit417_scene(screen, false, 20) || !pit417_scene(screen, false, 25)
        || !pit417_menu_load(screen, 36) || screen->row_count < 2 || !pit417_game_scene(screen, false, 64)
        || !pit417_ansi_stats(session))
        return false;
    if (keep_title)
        memcpy(screen->pages[1][14], title, sizeof title);
    else
        pit417_text_menu_title(screen, screen->menu_rows[1]);
    return pit417_game_scene(screen, false, 65);
}

static void position_live_arena(struct pit417_live_record *record)
{
    char *peer = pit417_live_slot(record, 1), *local = pit417_live_slot(record, 0);
    write_le16(peer + LIVE_ROW, ARENA_TOP + 1 + xp_random(8));
    write_le16(peer + LIVE_COL, ARENA_ENEMY_LEFT + xp_random(15));
    write_le16(local + LIVE_ROW, ARENA_TOP + 1 + xp_random(8));
    write_le16(local + LIVE_COL, ARENA_LEFT + 1 + xp_random(15));
    write_le16(peer + LIVE_DIRECTION, 1);
    write_le16(local + LIVE_DIRECTION, 1);
    int col = ARENA_LEFT + xp_random(ARENA_RIGHT - ARENA_LEFT + 1);
    int row = col == ARENA_LEFT || col == ARENA_RIGHT
        ? ARENA_TOP + xp_random(ARENA_BOTTOM - ARENA_TOP + 1)
        : (xp_random(2) ? ARENA_TOP : ARENA_BOTTOM);
    write_le16(record->bytes + LIVE_OPEN_ROW, row);
    write_le16(record->bytes + LIVE_OPEN_COL, col);
}

static bool load_live_positions(struct arena *arena, struct pit417_live_record *record, unsigned local)
{
    char *own = pit417_live_slot(record, local), *peer = pit417_live_slot(record, 1 - local);
    arena->opening = position_at(read_le16(record->bytes + LIVE_OPEN_ROW), read_le16(record->bytes + LIVE_OPEN_COL));
    arena->player = position_at(read_le16(own + LIVE_ROW), read_le16(own + LIVE_COL));
    struct position peer_position = position_at(read_le16(peer + LIVE_ROW), read_le16(peer + LIVE_COL));
    if (!same_tile(peer_position, arena->actors[0].pos)) {
        arena->actors[0].pos = peer_position;
        refresh_live_peer_visibility(arena);
    }
    arena->actors[0].health = (int16_t)read_le16(peer + LIVE_HEALTH);
    if (read_le16(peer + LIVE_LEVEL))
        arena->actors[0].level = (int16_t)read_le16(peer + LIVE_LEVEL);
    if (read_le16(peer + LIVE_MAX_HEALTH))
        arena->actors[0].max_health = (int16_t)read_le16(peer + LIVE_MAX_HEALTH);
    return within_arena(arena->opening) && !interior(arena->opening)
        && within_arena(arena->player) && within_arena(arena->actors[0].pos)
        && !same_tile(arena->player, arena->actors[0].pos);
}

static bool live_stopped(unsigned status)
{
    return status == 'H' || status == 'T' || status == 'P';
}

static char live_escape_award(struct arena *arena)
{
    struct actor *peer = &arena->actors[0];
    arena->active = 0;
    arena->live_peer_visible = false;
    int32_t score = arena_score(peer);
    const char *player = arena->session->player.bytes;
    int maximum = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int level_change = award_score(arena, score);
    int health_change = read_le16(player + PIT417_PROFILE_MAX_HEALTH) - maximum;
    set_combat_message(arena, 52, "%s escaped. You gain %ld points.", peer->name, (long)score);
    if (pit417_save_session_player(arena->session) != PIT417_PLAYER_OK
        || !show_rewards(arena, peer, true, score, 0, level_change, health_change))
        return 0;
    return 'W';
}

static int live_move(struct arena *arena, int key)
{
    if (key == '5') {
        set_combat_message(arena, 52, "PASSED your move...");
        return 0;
    }
    if (key < '1' || key > '9')
        return 8;
    struct position next = step(arena->player, directions[key - '0']);
    if (!open_tile(arena, next, true))
        return 8;
    arena->player = next;
    if (same_tile(next, arena->opening))
        return 2;
    return 0;
}

static void live_stage(struct arena *arena, const struct pit417_live *match, struct pit417_live_record *record,
    char status, char action, int result, int direction, bool handoff)
{
    const char *player = arena->session->player.bytes;
    char *own = pit417_live_slot(record, match->local);
    write_le16(own + LIVE_STATUS, status);
    write_le16(own + LIVE_ACTION, action);
    write_le16(own + LIVE_RESULT, result);
    write_le16(own + LIVE_DIRECTION, direction);
    write_le16(own + LIVE_ROW, arena->player.row);
    write_le16(own + LIVE_COL, arena->player.col);
    write_le16(own + LIVE_DAMAGE, 0);
    write_le16(own + LIVE_HEALTH, read_le16(player + PIT417_PROFILE_HEALTH));
    write_le16(own + LIVE_LEVEL, read_le16(player + PIT417_PROFILE_LEVEL));
    write_le16(own + LIVE_MAX_HEALTH, read_le16(player + PIT417_PROFILE_MAX_HEALTH));
    write_le16(own + LIVE_ITEM, 0);
    if (handoff)
        write_le16(record->bytes + LIVE_TURN, match->local);
}

static enum pit417_live_result publish_live_pass(struct arena *arena, const struct pit417_live *match,
    struct pit417_live_record *record)
{
    live_stage(arena, match, record, 'R', 'M', 8, 0, true);
    return pit417_live_publish(match, record);
}

static bool pterm_live_ready(const struct pit417_pterm *link, bool ready)
{
    return pit417_pterm_event(link, 0x0f) && pit417_pterm_send_byte(link, ready);
}

static bool pterm_live_setup(const struct arena *arena, struct pit417_live_record *record, unsigned local)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (!local)
        return pterm_position(link, arena->actors[0].pos) && pterm_position(link, arena->player)
            && pterm_position(link, arena->opening);
    const char *own = pit417_live_slot(record, local), *peer = pit417_live_slot(record, 1 - local);
    char snapshot[8];
    snapshot[0] = arena->opening.row;
    snapshot[1] = arena->opening.col;
    snapshot[2] = arena->actors[0].pos.row;
    snapshot[3] = arena->actors[0].pos.col;
    snapshot[4] = read_le16(peer + LIVE_DIRECTION);
    snapshot[5] = arena->player.row;
    snapshot[6] = arena->player.col;
    snapshot[7] = read_le16(own + LIVE_DIRECTION);
    return pterm_live_ready(link, true) && pit417_pterm_send(link, snapshot, sizeof snapshot);
}

static bool pterm_live_opponent(const struct pit417_pterm *link, const char *peer)
{
    unsigned status = read_le16(peer + LIVE_STATUS);
    unsigned action = read_le16(peer + LIVE_ACTION);
    if (!pterm_live_ready(link, true) || !pit417_pterm_send_word(link, read_le16(peer + LIVE_HEALTH))
        || !pit417_pterm_send_byte(link, status))
        return false;
    if (status == 'D' || live_stopped(status))
        return true;
    if (!pit417_pterm_send_byte(link, action))
        return false;
    if (action == 'M') {
        unsigned result = read_le16(peer + LIVE_RESULT);
        struct position pos = position_at(read_le16(peer + LIVE_ROW), read_le16(peer + LIVE_COL));
        return pit417_pterm_send_byte(link, result) && ((result != 0 && result != 2) || pterm_position(link, pos));
    }
    return true;
}

static enum pit417_live_result live_wait_for_shot(const struct pit417_live *match,
    struct pit417_live_record *record)
{
    uint16_t sequence = read_le16(record->bytes + LIVE_SEQUENCE);
    uint32_t start = pit417_ansi_session_milliseconds();
    for (;;) {
        od_kernel();
        if (!pit417_live_load(match, record))
            return LIVE_ERROR;
        const char *peer = pit417_live_slot(record, 1 - match->local);
        if (read_le16(record->bytes + LIVE_SEQUENCE) != sequence || live_stopped(read_le16(peer + LIVE_STATUS)))
            return LIVE_CHANGED;
        if (read_le16(peer + LIVE_ACK) == sequence)
            return LIVE_OK;
        if (pit417_ansi_session_milliseconds() - start >= 15000)
            return pit417_live_interrupt(match, 'P') ? LIVE_CHANGED : LIVE_ERROR;
        od_sleep(50);
    }
}

static void flash_live_peer(struct arena *arena, bool critical)
{
    const struct actor *peer = &arena->actors[0];
    refresh_live_peer_visibility(arena);
    draw_tile(&arena->session->screen, peer->pos, arena->live_peer_visible ? peer->glyph : 0xfa,
        arena->live_peer_visible ? peer->color : 8);
    hit_flash(arena, peer->pos, critical);
}

static enum pit417_live_result live_weapon(struct arena *arena, const struct pit417_live *match,
    struct pit417_live_record *record, bool ranged)
{
    const struct equipment *weapon = ranged ? &arena->ranged : &arena->melee;
    struct actor *peer = &arena->actors[0];
    /* PTERM 4.17 asks for a direction on Fire even without a ranged weapon. */
    int direction = read_attack_direction(arena, 2000);
    if (arena->wire_failed)
        return LIVE_ERROR;
    unsigned rounds = projectiles(arena);
    if (!direction || (ranged && !rounds)) {
        if (direction)
            set_combat_message(arena, 52, "You have run out of MISSLES...");
        return publish_live_pass(arena, match, record);
    }
    set_combat_message(arena, 52, "%s: %s...", ranged ? "FIRING" : "SWINGING", weapon->name);
    draw_arena(arena, false);
    struct position tile;
    bool target = trace_target(arena, direction, ranged ? weapon->range : 1, &tile) == 0;
    ega_attack(arena, NULL, step(arena->player, directions[direction]), weapon, ranged);
    if (target && ranged && distance(arena->player, tile) == 1) {
        set_combat_message(arena, 52, "The Enemy BLOCKED your shot...");
        enum pit417_live_result result = publish_live_pass(arena, match, record);
        if (result == LIVE_OK)
            spend_projectile(arena);
        return result;
    }
    unsigned limit = ranged && target ? weapon->firing_rate + (uint8_t)arena->modifiers[MOD_EXTRA_SHOTS] : 1;
    if (ranged && (weapon->projectile == 2 || weapon->projectile == 3) && rounds < limit)
        limit = rounds;
    if (!limit)
        return publish_live_pass(arena, match, record);
    int level = (int16_t)read_le16(arena->session->player.bytes + PIT417_PROFILE_LEVEL);
    char *peer_mods = peer->packed + ACTOR_MODS;
    for (unsigned shot = 0; shot < limit; ++shot) {
        if (ranged)
            animate_missile(arena, arena->player, tile, (uint8_t)weapon->record[0x28], (uint8_t)weapon->record[0x29]);
        struct pit417_hit_attempt attempt;
        int hit = target ? pit417_roll_hit(weapon, level, arena->session->game.player_hit,
            peer->armor.rating, arena->modifiers, peer_mods, true, &attempt) : -1;
        if (target && arena->session->pterm && !pterm_attempt(arena->session->pterm, &attempt))
            return LIVE_ERROR;
        int amount = 0;
        if (hit > 0) {
            struct pit417_damage damage;
            flash_live_peer(arena, hit == 2);
            pit417_weapon_damage(&damage, weapon, ranged, hit, level, level, peer->level, peer->max_health,
                arena->modifiers);
            if (arena->session->pterm && !pterm_enemy_damage(arena, peer, &damage))
                return LIVE_ERROR;
            int bonus = arena_elemental_bonus(arena, &damage, peer_mods);
            if (damage.drain_levels && !peer_mods[MOD_LEVEL_DRAIN])
                bonus += damage.drain_health;
            amount = pit417_resolve_damage(&damage, bonus, peer->health > 0 ? peer->health : 0, peer_mods);
            if (!arena->session->ega || arena->session->pterm)
                pit417_ansi_music(arena->session, MUSIC_HIT);
            set_combat_message(arena, 52, "YOU HIT doing %d pts. of damage.", amount);
        } else if (hit == 0) {
            if (!arena->session->ega || arena->session->pterm)
                pit417_ansi_music(arena->session, MUSIC_MISS);
            set_combat_message(arena, 52, "You MISSED...");
        } else {
            set_combat_message(arena, 52, "%s", ranged ? "You MISSED by a mile..." : "You Missed...");
        }
        if (arena->wire_failed)
            return LIVE_ERROR;
        bool last = shot + 1 == limit || (arena->session->pterm && hit > 0 && amount >= peer->health);
        live_stage(arena, match, record, 'R', ranged ? 'F' : 'A', hit, '0' + direction, last);
        char *own = pit417_live_slot(record, match->local);
        char *other = pit417_live_slot(record, 1 - match->local);
        write_le16(own + LIVE_DAMAGE, amount);
        write_le16(own + LIVE_TARGET_ROW, tile.row);
        write_le16(own + LIVE_TARGET_COL, tile.col);
        write_le16(other + LIVE_ACK, read_le16(record->bytes + LIVE_SEQUENCE));
        enum pit417_live_result result = pit417_live_publish(match, record);
        if (result != LIVE_OK)
            return result;
        if (ranged)
            spend_projectile(arena);
        draw_arena(arena, false);
        if (last)
            break;
        if (arena->session->pterm && !pit417_pterm_flush(arena->session->pterm))
            return LIVE_ERROR;
        result = live_wait_for_shot(match, record);
        if (result != LIVE_OK)
            return result;
        peer->health = (int16_t)read_le16(other + LIVE_HEALTH);
        if (read_le16(other + LIVE_LEVEL))
            peer->level = (int16_t)read_le16(other + LIVE_LEVEL);
        if (read_le16(other + LIVE_MAX_HEALTH))
            peer->max_health = (int16_t)read_le16(other + LIVE_MAX_HEALTH);
    }
    return LIVE_OK;
}

static void live_defend(struct arena *arena, const struct pit417_damage *damage, unsigned amount)
{
    char *player = arena->session->player.bytes;
    const char *mods = arena->modifiers;
    unsigned statuses = damage->statuses;
    if ((statuses & DAMAGE_POISON) && !player[PIT417_PROFILE_POISON] && arena_overcomes_resistance(arena, mods, MOD_POISON)) {
        player[PIT417_PROFILE_POISON] = 1;
        set_combat_message(arena, 62, "YOU ARE POISONED!");
    }
    if ((statuses & DAMAGE_DISEASE) && !player[PIT417_PROFILE_DISEASE] && arena_overcomes_resistance(arena, mods, MOD_DISEASE)) {
        player[PIT417_PROFILE_DISEASE] = 1;
        set_combat_message(arena, 62, "YOU ARE DISEASED!");
    }
    if ((statuses & DAMAGE_PARALYSIS) && arena_overcomes_resistance(arena, mods, MOD_PARALYSIS)) {
        arena->live_paralysis = 3;
        set_combat_message(arena, 62, "YOU ARE PARALYZED!");
    }
    if ((statuses & DAMAGE_BLINDNESS) && !player[PIT417_PROFILE_BLIND] && arena_overcomes_resistance(arena, mods, MOD_BLINDNESS)) {
        player[PIT417_PROFILE_BLIND] = 1;
        refresh_live_peer_visibility(arena);
        set_combat_message(arena, 62, "YOU ARE BLINDED!");
    }
    if ((statuses & DAMAGE_FEAR) && !arena->save.player[0x94])
        arena->save.player[0x94] = arena_overcomes_resistance(arena, mods, MOD_FEAR);
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    if (damage->drain_levels && !mods[MOD_LEVEL_DRAIN]) {
        int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL) - damage->drain_levels;
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH) - damage->drain_health;
        health = level > 0 ? health - damage->drain_health : 0;
        write_le16(player + PIT417_PROFILE_LEVEL, level > 0 ? level : 0);
        write_le16(player + PIT417_PROFILE_MAX_HEALTH, maximum > 0 ? maximum : 0);
        write_le32(player + PIT417_PROFILE_SCORE, level_threshold(level, arena->session->demo));
        pit417_set_turn_limits(&arena->session->player);
        set_combat_message(arena, 62, "YOU ARE LEVEL DRAINED!");
    }
    if (damage->instant_death && !mods[MOD_INSTANT_DEATH])
        set_combat_message(arena, 62, "INSTANT KILL...");
    health -= (int)amount;
    write_le16(player + PIT417_PROFILE_HEALTH, health > 0 ? health : 0);
}

static enum pit417_live_result receive_live_weapon(struct arena *arena, const struct pit417_live *match,
    struct pit417_live_record *record)
{
    const char *other = pit417_live_slot(record, 1 - match->local);
    bool ranged = read_le16(other + LIVE_ACTION) == 'F';
    const struct actor *peer = &arena->actors[0];
    const struct equipment *weapon = ranged ? &peer->ranged : &peer->held;
    int hit = (int16_t)read_le16(other + LIVE_RESULT);
    unsigned amount = read_le16(other + LIVE_DAMAGE);
    struct position impact = position_at(read_le16(other + LIVE_TARGET_ROW), read_le16(other + LIVE_TARGET_COL));
    int rows = abs(impact.row - peer->pos.row), cols = abs(impact.col - peer->pos.col);
    if (hit < -1 || hit > 2 || amount > INT16_MAX
        || (ranged && (!within_arena(impact) || (rows && cols && rows != cols))))
        return LIVE_ERROR;
    const struct pit417_pterm *link = arena->session->pterm;
    if (link) {
        char result[4];
        result[0] = hit;
        result[1] = read_le16(other + LIVE_DIRECTION);
        result[2] = impact.row;
        result[3] = impact.col;
        if (!pit417_pterm_send(link, result, ranged ? 4 : 2))
            return LIVE_ERROR;
    }
    unsigned direction = read_le16(other + LIVE_DIRECTION);
    if (direction >= '1' && direction <= '9' && direction != '5')
        ega_attack(arena, peer, step(peer->pos, directions[direction - '0']), weapon, ranged);
    if (ranged) {
        if (!arena->session->ega || arena->session->pterm)
            pit417_ansi_music(arena->session, MUSIC_FIRE);
        animate_missile(arena, peer->pos, impact, (uint8_t)weapon->record[0x28], (uint8_t)weapon->record[0x29]);
    }
    char *player = arena->session->player.bytes;
    if (hit > 0 && (link || read_le16(player + PIT417_PROFILE_HEALTH) > 0)) {
        struct pit417_damage damage;
        int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL);
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        hit_flash(arena, arena->player, true);
        if (!arena->session->ega || arena->session->pterm)
            pit417_ansi_music(arena->session, MUSIC_HIT);
        pit417_weapon_damage(&damage, weapon, ranged, hit, peer->level, level, level, maximum, peer->packed + ACTOR_MODS);
        if (link && !pterm_damage(link, &damage))
            return LIVE_ERROR;
        live_defend(arena, &damage, amount);
        if (arena->wire_failed || (link && !pit417_pterm_send_word(link, amount)))
            return LIVE_ERROR;
    } else if (hit == 0 && (!arena->session->ega || arena->session->pterm)) {
        pit417_ansi_music(arena->session, MUSIC_MISS);
    }
    return pit417_live_ack_weapon(match, read_le16(record->bytes + LIVE_SEQUENCE), &arena->session->player);
}

enum magic_target { MAGIC_SELF, MAGIC_PEER, MAGIC_RAY };

struct magic_attack {
    unsigned selector;
    enum magic_target target;
    uint16_t effects;
    bool damaging;
    const char *name;
};

static const struct magic_attack *live_magic_attack(unsigned selector, int outcome)
{
    static const struct magic_attack attacks[] = {
        {17, MAGIC_RAY, 0, false, "Confusion"},
        {21, MAGIC_RAY, DAMAGE_BLINDNESS, false, "Blindness"},
        {25, MAGIC_RAY, DAMAGE_DISEASE, false, "Diseased"},
        {29, MAGIC_RAY, DAMAGE_PARALYSIS, false, "Paralysis"},
        {33, MAGIC_RAY, DAMAGE_POISON, false, "Poisonous"},
        {37, MAGIC_RAY, DAMAGE_FEAR, false, "Fear"},
        {38, MAGIC_SELF, 1U << 5, true, NULL},
        {40, MAGIC_RAY, 1U << 5, true, "Cold"},
        {41, MAGIC_PEER, 1U << 5, true, NULL},
        {42, MAGIC_SELF, 1U << 6, true, NULL},
        {44, MAGIC_RAY, 1U << 6, true, "Flame"},
        {45, MAGIC_PEER, 1U << 6, true, NULL},
        {46, MAGIC_SELF, 1U << 7, true, NULL},
        {48, MAGIC_RAY, 1U << 7, true, "Electric"},
        {49, MAGIC_PEER, 1U << 7, true, NULL},
        {51, MAGIC_RAY, 0, true, "Explosive"},
        {52, MAGIC_SELF, 0, true, NULL},
        {53, MAGIC_PEER, 0, true, NULL},
        {57, MAGIC_SELF, 0, true, NULL},
        {61, MAGIC_RAY, 1U << 9, true, "Level Drain"}
    };
    /* The Horn's damaging outcomes follow the direct damage paths. */
    if (selector == 55)
        selector = outcome == 2 ? 53 : outcome == 3 ? 52 : 0;
    for (unsigned i = 0; i < sizeof attacks / sizeof attacks[0]; ++i)
        if (attacks[i].selector == selector)
            return &attacks[i];
    return NULL;
}

static bool live_magic_modifier(char *mods, const char *item)
{
    unsigned selector = (uint8_t)item[0x12];
    if (selector == 54)
        return true;
    if (selector == 9 || selector == 10) {
        int percent = (int16_t)read_le16(item + 0x15);
        write_le16(mods + MOD_DAMAGE_TAKEN,
            pit417_modifier_word(mods, MOD_DAMAGE_TAKEN) + (selector == 9 ? percent : -percent));
        return true;
    }
    return pit417_apply_magic_modifier(mods, item);
}

static bool live_magic_local(struct arena *arena, const char *item)
{
    const struct pit417_pterm *link = arena->session->pterm;
    if (live_magic_modifier(arena->modifiers, item))
        return true;
    unsigned selector = (uint8_t)item[0x12];
    switch (selector) {
    case 11:
        arena->live_paralysis = 3;
        break;
    case 16:
        arena->save.player[7] = 3;
        break;
    case 26:
        arena->live_paralysis = 3;
        set_combat_message(arena, 52, "YOU ARE PARALYZED!");
        break;
    case 27:
        arena->live_paralysis = 0;
        set_combat_message(arena, 52, "PARALYSIS CURED!");
        break;
    case 50:
        teleport_player(arena);
        arena->save.player[7] = 3;
        if (link && (!pit417_pterm_send_byte(link, arena->player.row)
            || !pit417_pterm_send_byte(link, arena->player.col)))
            return false;
        break;
    case 55:
        break;
    default:
        if (apply_magic(arena, item) == ITEM_FAILED)
            return false;
        if (selector == 18 || selector == 19)
            refresh_live_peer_visibility(arena);
        break;
    }
    return true;
}

static void live_magic_missile(const struct arena *arena, const struct equipment *weapon,
    struct position from, struct position impact, const char *item, int hit)
{
    unsigned missile = (uint8_t)(hit ? item[0x5e] : weapon->record[0x28]);
    unsigned style = (uint8_t)(hit ? item[0x5f] : weapon->record[0x29]);
    animate_missile(arena, from, impact, missile, style);
}

static int live_roll_magic(struct arena *arena, const char *item, const struct magic_attack *attack,
    struct pit417_damage *damage)
{
    struct actor *peer = &arena->actors[0];
    bool self = attack->target == MAGIC_SELF;
    const char *player = arena->session->player.bytes;
    char *peer_mods = peer->packed + ACTOR_MODS;
    char *defender = self ? arena->modifiers : peer_mods;
    const char *attacker = self ? peer_mods : arena->modifiers;
    int level = self ? (int16_t)read_le16(player + PIT417_PROFILE_LEVEL) : peer->level;
    int maximum = self ? (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH) : peer->max_health;
    int health = self ? (int16_t)read_le16(player + PIT417_PROFILE_HEALTH) : peer->health;
    int base = attack->damaging ? pit417_magic_amount(item) : 0;
    pit417_magic_damage(damage, base, attack->effects, level, maximum, attacker);
    if (arena->session->pterm) {
        if (self) {
            damage_player(arena, damage);
            return 0;
        }
        if (!pterm_enemy_damage(arena, peer, damage)) {
            arena->wire_failed = true;
            return 0;
        }
    }
    int bonus = arena_elemental_bonus(arena, damage, defender);
    if (damage->drain_levels && !defender[MOD_LEVEL_DRAIN])
        bonus += damage->drain_health;
    return pit417_resolve_damage(damage, bonus, health > 0 ? health : 0, defender);
}

static void live_magic_hit(struct arena *arena, bool self)
{
    if (self)
        hit_flash(arena, arena->player, true);
    else
        flash_live_peer(arena, true);
    if (!arena->session->ega || arena->session->pterm)
        pit417_ansi_music(arena->session, MUSIC_HIT);
}

static enum pit417_live_result live_use_item(struct arena *arena, const struct pit417_live *match,
    struct pit417_live_record *record)
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    int selected;
    if (!choose_combat_item(arena, true, &selected))
        return LIVE_ERROR;
    if (selected < 0)
        return publish_live_pass(arena, match, record);
    char item[PIT417_MAGIC_SIZE];
    if (!pit417_read_catalog(&session->game, PIT417_MAGIC, selected, item, sizeof item))
        return LIVE_ERROR;
    if (link && !pit417_pterm_send(link, item, sizeof item))
        return LIVE_ERROR;
    if (item[0x1d] && (!pit417_set_magic(&session->player, selected, false)
        || pit417_save_session_player(session) != PIT417_PLAYER_OK))
        return LIVE_ERROR;

    struct actor *peer = &arena->actors[0];
    struct position impact = peer->pos;
    struct pit417_damage damage = {0};
    unsigned selector = (uint8_t)item[0x12];
    int result = 0, direction = 0, amount = 0;
    char action = 'U';
    set_combat_message(arena, 52, "%.31s", item + 0x1e);
    draw_arena(arena, false);
    if (item[0x14]) {
        if (selector == 55) {
            result = pit417_roll_sum(1, 3);
            if (link && !pit417_pterm_send_byte(link, result))
                return LIVE_ERROR;
            set_combat_message(arena, 52, "%s", result == 2 ? "A bright note sounds..." :
                result == 3 ? "A sour note sounds..." : "There is no effect...");
        }
        const struct magic_attack *attack = live_magic_attack(selector, result);
        if (!attack) {
            if (!live_magic_local(arena, item))
                return LIVE_ERROR;
            if (selector == 50)
                action = 'M';
        } else if (attack->target == MAGIC_RAY) {
            direction = read_attack_direction(arena, 2000);
            if (arena->wire_failed)
                return LIVE_ERROR;
            if (!direction) {
                action = 'M';
            } else {
                set_combat_message(arena, 52, "FIRING: %s Missle...", attack->name);
                draw_arena(arena, false);
                result = trace_target(arena, direction, (uint8_t)item[0x5d], &impact) == 0;
                if (result && distance(arena->player, impact) == 1) {
                    set_combat_message(arena, 52, "The Enemy BLOCKED your shot...");
                    action = 'M';
                    result = direction = 0;
                } else {
                    live_magic_missile(arena, &arena->ranged, arena->player, impact, item, result);
                    if (!result)
                        set_combat_message(arena, 52, "You MISSED by a mile...");
                }
            }
        }
        if (attack && (attack->target != MAGIC_RAY || (action == 'U' && result))) {
            bool self = attack->target == MAGIC_SELF;
            if (selector == 55)
                draw_arena(arena, false);
            live_magic_hit(arena, self);
            amount = live_roll_magic(arena, item, attack, &damage);
            if (arena->wire_failed)
                return LIVE_ERROR;
            if (self) {
                if (!link)
                    live_defend(arena, &damage, amount);
                amount = 0;
            } else {
                set_combat_message(arena, 52, "YOU HIT doing %d pts. of damage.", amount);
            }
        }
    } else {
        action = 'M';
    }

    live_stage(arena, match, record, 'R', action, result, direction ? '0' + direction : 0, true);
    if (action == 'U') {
        char *own = pit417_live_slot(record, match->local);
        write_le16(own + LIVE_ITEM, selected);
        write_le16(own + LIVE_DAMAGE, amount);
        write_le16(own + LIVE_TARGET_ROW, impact.row);
        write_le16(own + LIVE_TARGET_COL, impact.col);
    }
    return pit417_live_publish(match, record);
}

static bool receive_live_item(struct arena *arena, const char *other)
{
    const struct pit417_pterm *link = arena->session->pterm;
    char item[PIT417_MAGIC_SIZE];
    if (!pit417_read_catalog(&arena->session->game, PIT417_MAGIC, read_le16(other + LIVE_ITEM), item, sizeof item)
        || (link && !pit417_pterm_send(link, item, sizeof item)))
        return false;
    set_combat_message(arena, 62, "Opponent uses Magic Item...");
    if (!item[0x14])
        return true;
    struct actor *peer = &arena->actors[0];
    if (live_magic_modifier(peer->packed + ACTOR_MODS, item))
        return true;
    unsigned selector = (uint8_t)item[0x12];
    int result = read_le16(other + LIVE_RESULT);
    if (selector == 55 && link && !pit417_pterm_send_byte(link, result))
        return false;
    if (selector == 55 && (result == 2 || result == 3))
        set_combat_message(arena, 62, "%s", result == 2 ? "A bright note sounds..." : "A sour note sounds...");
    const struct magic_attack *attack = live_magic_attack(selector, result);
    if (!attack || attack->target == MAGIC_SELF)
        return true;
    unsigned amount = read_le16(other + LIVE_DAMAGE);
    if (amount > INT16_MAX)
        return false;
    if (attack->target == MAGIC_RAY) {
        struct position impact = position_at(read_le16(other + LIVE_TARGET_ROW), read_le16(other + LIVE_TARGET_COL));
        int rows = abs(impact.row - peer->pos.row), cols = abs(impact.col - peer->pos.col);
        if (result > 1 || !within_arena(impact) || (rows && cols && rows != cols))
            return false;
        if (link) {
            char aimed[4];
            aimed[0] = result;
            aimed[1] = read_le16(other + LIVE_DIRECTION);
            aimed[2] = impact.row;
            aimed[3] = impact.col;
            if (!pit417_pterm_send(link, aimed, sizeof aimed))
                return false;
        }
        animate_missile(arena, peer->pos, impact, (uint8_t)item[0x5e], (uint8_t)item[0x5f]);
        if (!result) {
            pit417_ansi_music(arena->session, MUSIC_MISS);
            return true;
        }
    }
    char *player = arena->session->player.bytes;
    if (link || read_le16(player + PIT417_PROFILE_HEALTH)) {
        live_magic_hit(arena, true);
        struct pit417_damage damage;
        int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL);
        int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        pit417_magic_damage(&damage, pit417_magic_amount(item), attack->effects, level, maximum,
            peer->packed + ACTOR_MODS);
        if (link && !pterm_damage(link, &damage))
            return false;
        live_defend(arena, &damage, amount);
        if (arena->wire_failed || (link && !pit417_pterm_send_word(link, amount)))
            return false;
    }
    return true;
}

static bool live_health_tick(struct session *session)
{
    char *player = session->player.bytes;
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    int remaining = health - (player[PIT417_PROFILE_POISON] != 0) - (player[PIT417_PROFILE_DISEASE] != 0);
    if (remaining < 0)
        remaining = 0;
    if (remaining == health)
        return false;
    write_le16(player + PIT417_PROFILE_HEALTH, remaining);
    return true;
}

static char live_defeat(struct arena *arena, const struct pit417_live *match, struct pit417_live_record *record)
{
    struct session *session = arena->session;
    const struct pit417_pterm *link = session->pterm;
    char *player = session->player.bytes;
    unsigned maximum = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    unsigned half = maximum / 2;
    write_le16(player + PIT417_PROFILE_HEALTH, half ? half : 1);
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return 0;
    session->live_defeated = true;
    live_stage(arena, match, record, 'D', 0, 0, 0, true);
    enum pit417_live_result published = pit417_live_publish(match, record);
    char notice = 'E';
    if (published == LIVE_ERROR)
        return 0;
    if (published == LIVE_OK) {
        set_combat_message(arena, 62, "ENEMY IS TAKING YOUR STUFF...");
        draw_arena(arena, true);
        if (link && !pit417_pterm_flush(link))
            return 0;
        uint32_t start = pit417_ansi_session_milliseconds();
        for (;;) {
            od_kernel();
            if (!pit417_live_load(match, record))
                return 0;
            const char *winner = pit417_live_slot(record, 1 - match->local);
            unsigned status = read_le16(winner + LIVE_STATUS);
            if (status == 'E') {
                bool reloaded = true;
                if (link) {
                    FILE *nodes = pit417_multiline_lock_nodes(session);
                    reloaded = nodes && pit417_multiline_reload_defeated(session, nodes);
                    if (nodes)
                        pit417_multiline_unlock_nodes(nodes);
                }
                if (link && (!reloaded || !pterm_live_ready(link, true)
                    || !pit417_pterm_send_word(link, read_le16(winner + LIVE_HEALTH))
                    || !pit417_pterm_send_byte(link, 'E')
                    || !pit417_pterm_send_byte(link, (uint8_t)player[PIT417_PROFILE_MELEE])
                    || !pit417_pterm_send_byte(link, (uint8_t)player[PIT417_PROFILE_RANGED])
                    || !pit417_pterm_send_byte(link, (uint8_t)player[PIT417_PROFILE_ARMOR])
                    || !pit417_pterm_send(link, player + PIT417_PROFILE_MAGIC, PIT417_MAGIC_ITEMS / 8)
                    || !pit417_pterm_send_equipment(session)))
                    return 0;
                notice = 'L';
                break;
            }
            if (live_stopped(status) || pit417_ansi_session_milliseconds() - start >= LIVE_LOOT_MILLISECONDS)
                break;
            od_sleep(100);
        }
    }
    if (link && notice == 'E' && !pterm_live_ready(link, false))
        return 0;
    return notice;
}

static char live_victory(struct arena *arena, const struct pit417_live *match)
{
    struct session *session = arena->session;
    unsigned loser_id = match->player[1 - match->local];
    if (pit417_get_player(true, loser_id, &arena->loot_saved) != PIT417_PLAYER_OK)
        return 0;
    struct pit417_profile loser = arena->loot_saved;
    arena->loot_peer = &loser;
    arena->loot_started = pit417_ansi_session_milliseconds();
    struct actor *peer = &arena->actors[0];
    memcpy(peer->packed + ACTOR_DESCRIPTOR + 0x2e, loser.bytes + PIT417_PROFILE_MAGIC, PIT417_MAGIC_ITEMS / 8);
    char *player = session->player.bytes;
    unsigned half = read_le16(player + PIT417_PROFILE_MAX_HEALTH) / 2;
    if (read_le16(player + PIT417_PROFILE_HEALTH) < half)
        write_le16(player + PIT417_PROFILE_HEALTH, half);
    int32_t score = arena_score(peer), cash = arena_cash(peer);
    int maximum = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int level_change = award_score(arena, score);
    int health_change = read_le16(player + PIT417_PROFILE_MAX_HEALTH) - maximum;
    int64_t balance = (int64_t)read_le32(player + PIT417_PROFILE_CASH) + cash;
    write_le32(player + PIT417_PROFILE_CASH, balance > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : balance < 0 ? 0 : balance);
    write_le32(loser.bytes + PIT417_PROFILE_CASH, 0);
    enum pit417_live_result settled = commit_live_loot(arena);
    if (settled != LIVE_OK)
        return settled == LIVE_CHANGED ? 'E' : 0;
    peer->health = 0;
    arena->active = 0;
    bool visible = enemy_visible(arena, peer);
    unsigned sprite = (uint8_t)peer->packed[ACTOR_DESCRIPTOR + 0x87];
    if (session->ega) {
        pit417_ega_effect(session, (uint8_t)peer->packed[ACTOR_DESCRIPTOR + 0x84]);
        if (visible)
            ega_animation(arena, peer->pos, false, sprite, 12, 3, false);
    }
    mark_defeated(arena, peer->pos, visible, peer->color, visible ? sprite : UINT8_MAX);
    if (visible && (!session->ega || session->pterm))
        pit417_ansi_music(session, MUSIC_WIN);
    if (!show_rewards(arena, peer, false, score, cash, level_change, health_change))
        return 0;

    struct pit417_live_record record;
    if (!pit417_live_load(match, &record))
        return 0;
    live_stage(arena, match, &record, 'E', 0, 0, 0, true);
    char *own = pit417_live_slot(&record, match->local);
    write_le16(own + LIVE_LOOT_MELEE, (uint8_t)loser.bytes[PIT417_PROFILE_MELEE]);
    write_le16(own + LIVE_LOOT_RANGED, (uint8_t)loser.bytes[PIT417_PROFILE_RANGED]);
    write_le16(own + LIVE_LOOT_ARMOR, (uint8_t)loser.bytes[PIT417_PROFILE_ARMOR]);
    memcpy(own + LIVE_LOOT_MAGIC, loser.bytes + PIT417_PROFILE_MAGIC, PIT417_MAGIC_ITEMS / 8);
    return pit417_live_publish(match, &record) == LIVE_ERROR ? 0 : 'W';
}

static char run_live_turns(struct arena *arena, const struct pit417_live *match)
{
    struct session *session = arena->session;
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    struct pit417_live_record record;
    if (!pit417_live_load(match, &record))
        return 0;
    if (match->local == 0 && !read_le16(record.bytes + LIVE_SEQUENCE)) {
        position_live_arena(&record);
        enum pit417_live_result placed = pit417_live_publish(match, &record);
        if (placed == LIVE_ERROR)
            return 0;
    }
    bool have_sequence = false, showing_paralysis = false, opposing_wait = false;
    uint16_t previous = 0;
    uint32_t wait_started = pit417_ansi_session_milliseconds();
    for (;;) {
        /* A duel can wait on the peer without polling the terminal. */
        if (link && !pit417_pterm_flush(link))
            return 0;
        od_kernel();
        if (!pit417_live_load(match, &record))
            return 0;
        const char *other = pit417_live_slot(&record, 1 - match->local);
        unsigned peer_status = read_le16(other + LIVE_STATUS);
        if (live_stopped(peer_status) || live_stopped(read_le16(pit417_live_slot(&record, match->local) + LIVE_STATUS))) {
            if (link && ((!opposing_wait && have_sequence && !pit417_pterm_send_byte(link, 0))
                || !pterm_live_ready(link, false)))
                return 0;
            return 'E';
        }
        uint16_t sequence = read_le16(record.bytes + LIVE_SEQUENCE);
        if (read_le16(record.bytes + LIVE_OPEN_ROW) && (!have_sequence || sequence != previous)) {
            bool opening = !have_sequence;
            previous = sequence;
            have_sequence = true;
            wait_started = pit417_ansi_session_milliseconds();
            if (!load_live_positions(arena, &record, match->local))
                return 0;
            unsigned action = read_le16(other + LIVE_ACTION);
            bool mine = read_le16(record.bytes + LIVE_TURN) != match->local;
            if (link) {
                if (opening && !pterm_live_setup(arena, &record, match->local))
                    return 0;
                /* The second slot's opening snapshot already includes any earlier move. */
                bool received = opposing_wait || (opening && mine && (action == 'A' || action == 'F'
                    || action == 'U' || peer_status == 'D'
                    || (action == 'M' && read_le16(other + LIVE_RESULT) == 2)));
                if (received && ((!opposing_wait && !pit417_pterm_send_byte(link, 0))
                    || !pterm_live_opponent(link, other)))
                    return 0;
                opposing_wait = false;
            }
            if (peer_status == 'D')
                return live_victory(arena, match);
            if (action == 'M' && read_le16(other + LIVE_RESULT) == 2)
                return live_escape_award(arena);
            if (action == 'A' || action == 'F') {
                enum pit417_live_result received = receive_live_weapon(arena, match, &record);
                if (received == LIVE_ERROR)
                    return 0;
                if (received == LIVE_CHANGED)
                    continue;
            } else if (action == 'U' && !receive_live_item(arena, other)) {
                return 0;
            }
            if (mine) {
                if (link && !pit417_pterm_send_byte(link, 1))
                    return 0;
                arena->attacks_left = 1;
                if (!read_le16(arena->session->player.bytes + PIT417_PROFILE_HEALTH))
                    return live_defeat(arena, match, &record);
                bool paralyzed = arena->live_paralysis != 0;
                if (paralyzed)
                    set_combat_message(arena, 52, "You are PARALYZED...");
                else if (showing_paralysis)
                    arena->message[0] = '\0';
                showing_paralysis = paralyzed;
                int column = 0;
                if (pit417_text_visible(screen)) {
                    pit417_text_write(screen, 1, PIT417_PROMPT_ROW, 1, "", 80, false, 7);
                    column = pit417_ansi_prompt(screen, session->config.show_time);
                    pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column - 1);
                    draw_arena(arena, false);
                }
                int key = 0;
                if (paralyzed) {
                    --arena->live_paralysis;
                    if (!link)
                        od_clear_keybuffer();
                } else if (link) {
                    key = pit417_pterm_poll_key(link, 2000);
                    /* Space advances both clients past the signed FE timeout bug. */
                    if (!key)
                        key = pit417_pterm_timeout_key(link, ' ');
                    if (key < 0)
                        return 0;
                    key = toupper((unsigned char)key);
                } else {
                    key = read_key(&session->screen, PIT417_PROMPT_ROW, column, 2000);
                }
                if (arena->save.player[0x94]) {
                    struct position next = dominant_step(arena, arena->player, arena->opening, true, false);
                    set_combat_message(arena, 52, "You are AFRAID...");
                    draw_arena(arena, false);
                    if (link || !same_tile(next, arena->player))
                        key = '5' - 3 * (next.row - arena->player.row) + next.col - arena->player.col;
                    if (link && !pit417_pterm_send_word(link, key))
                        return 0;
                }
                if (arena->save.player[7]) {
                    --arena->save.player[7];
                    key = '1' + xp_random(9);
                    if (link && !pit417_pterm_send_byte(link, key))
                        return 0;
                }
                unsigned selected = link ? (key == 'A' ? 1 : key == 'F' ? 2 : key == 'U' ? 3 : 0)
                    : pit417_menu_selection(screen, key);
                enum pit417_live_result published;
                int result = 8;
                if (selected == 1 || selected == 2) {
                    published = live_weapon(arena, match, &record, selected == 2);
                } else if (selected == 3) {
                    published = live_use_item(arena, match, &record);
                } else {
                    if (key == ' ')
                        key = '5';
                    result = live_move(arena, key);
                    live_stage(arena, match, &record, 'R', 'M', result, key >= '1' && key <= '9' ? key - '0' : 0, true);
                    published = pit417_live_publish(match, &record);
                }
                if (published == LIVE_ERROR)
                    return 0;
                if (published == LIVE_CHANGED)
                    continue;
                if (result == 2)
                    return 'L';
                bool health_changed = live_health_tick(arena->session);
                previous = read_le16(record.bytes + LIVE_SEQUENCE);
                bool combat_action = selected >= 1 && selected <= 3;
                if (pit417_text_visible(screen) && combat_action) {
                    pit417_text_write(screen, 1, PIT417_PROMPT_ROW, 1, "", 80, false, 7);
                    column = pit417_ansi_prompt(screen, arena->session->config.show_time);
                }
                if (pit417_text_visible(screen) && key >= '1' && key <= '9') {
                    pit417_screen_cursor(screen, arena->player.row, arena->player.col);
                    draw_arena(arena, false);
                } else if (pit417_text_visible(screen) && (combat_action || health_changed)) {
                    draw_arena(arena, false);
                    pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column - (link ? 0 : 1));
                    if (!link)
                        od_disp_emu("\x1b[C", TRUE);
                }
                wait_started = pit417_ansi_session_milliseconds();
                if (link) {
                    if (!pit417_pterm_send_byte(link, 0))
                        return 0;
                    opposing_wait = true;
                }
            } else {
                if (link) {
                    if (!pit417_pterm_send_byte(link, 0))
                        return 0;
                    opposing_wait = true;
                }
                if (!pit417_text_visible(screen))
                    continue;
                if (opening)
                    pit417_ansi_prompt(screen, arena->session->config.show_time);
                else if ((action == 'A' || action == 'F') && (int16_t)read_le16(other + LIVE_RESULT) > 0)
                    pit417_screen_cursor(screen, 13, 80);
                draw_arena(arena, false);
                if (opening)
                    pit417_screen_cursor(screen, 14, 80);
                if (link)
                    continue;
            }
        }
        if (pit417_ansi_session_milliseconds() - wait_started >= 15000) {
            if (!pit417_live_interrupt(match, 'P'))
                return 0;
            if (link && !pterm_live_ready(link, false))
                return 0;
            return 'E';
        }
        od_sleep(100);
    }
}

char pit417_multiline_arena(struct session *session, const struct pit417_live *match,
    const struct pit417_profile *peer)
{
    struct arena *arena = calloc(1, sizeof *arena);
    if (!arena)
        return 0;
    arena->session = session;
    arena->count = arena->active = 1;
    char result = 0;
    if (load_profile_actor(&session->game, &arena->actors[0], peer, false) && equip_player(arena)
        && (!session->pterm || pterm_combatants(arena))
        && (!pit417_text_visible(&session->screen) || draw_battle_entry(session))) {
        retain_peaks(arena);
        if (session->ega) {
            pit417_ega_show(session);
            pit417_ega_effect(session, 52);
        }
        if (!session->ega || session->pterm)
            pit417_ansi_music(session, MUSIC_FIGHT);
        result = run_live_turns(arena, match);
    }
    free(arena);
    return result;
}

enum pit417_player_result pit417_offline_challenge(struct session *session,
    const struct pit417_rank_row *target, uint16_t revision)
{
    struct arena *arena = calloc(1, sizeof *arena);
    if (!arena)
        return PIT417_PLAYER_ERROR;
    arena->session = session;
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    if (load_profile_actor(&session->game, &arena->actors[0], &target->player, false) && equip_player(arena)) {
        struct pit417_profile challenger = session->player, reserved = target->player;
        ++challenger.bytes[PIT417_PROFILE_CHALLENGES];
        reserved.bytes[PIT417_PROFILE_STATE] = 3;
        result = pit417_save_pair(session->config.multiline, &session->saved, &challenger,
            &target->player, &reserved, &revision);
        if (result == PIT417_PLAYER_OK) {
            session->saved = session->player = challenger;
            session->rival_saved = reserved;
            session->rival = target->player;
            arena->loot_peer = &session->rival;
            session->rival_active = true;
            arena->count = arena->active = 1;
            start_battle(arena);
            char notice[ARENA_MESSAGE_SIZE];
            const struct pit417_pterm *link = session->pterm;
            bool ready = link ? pit417_pterm_send_byte(link, 0)
                && pit417_pterm_send_word(link, read_le16(target->rank))
                && pit417_pterm_send_byte(link, (uint8_t)target->rank[14])
                && pit417_pterm_send_byte(link, (uint8_t)target->player.bytes[PIT417_PROFILE_STATE])
                : draw_battle_entry(session);
            if (!ready || !run_battle(arena, false, notice))
                result = PIT417_PLAYER_ERROR;
            if (!pit417_release_rival(session))
                result = PIT417_PLAYER_ERROR;
        }
    }
    free(arena);
    return result;
}

static bool build_assassins(struct arena *arena, uint8_t pending[PIT417_ASSASSIN_TYPES])
{
    for (unsigned slot = PIT417_ASSASSIN_TYPES; slot-- > 0;) {
        unsigned type = arena->session->game.assassin_ids[slot];
        while (pending[slot] && arena->count < ARENA_ACTORS) {
            if (!load_actor(&arena->session->game, type, &arena->actors[arena->count]))
                return false;
            --pending[slot];
            ++arena->count;
        }
    }
    return true;
}

static bool enter_ambush(struct session *session, bool avenger)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_ansi_draw_menu(session, 21, 30, NULL, NULL) || !pit417_game_scene(screen, false, 104))
            return false;
        const char *message = avenger ? "A SHADOWY MAN ATTACKS YOU!" : "YOU ARE ATTACKED BY ASSASSINS!";
        pit417_text_write(screen, 1, 11, 24, message, 36, true, 79);
        pit417_ansi_show(screen);
        if (!session->pterm)
            od_clear_keybuffer();
    }
    if (!pit417_dismiss(session, 15, 64))
        return false;

    struct arena *arena = calloc(1, sizeof *arena);
    if (!arena)
        return false;
    arena->session = session;
    arena->ambush = true;
    char *counts = session->player.bytes + PIT417_PROFILE_ASSASSINS;
    uint8_t pending[PIT417_ASSASSIN_TYPES];
    memcpy(pending, counts, sizeof pending);
    bool ready;
    if (avenger) {
        arena->count = 1;
        ready = load_profile_actor(&session->game, &arena->actors[0], &session->player, true);
    } else {
        ready = build_assassins(arena, pending);
    }
    bool result = false;
    if (ready && equip_player(arena) && (session->pterm || draw_battle_entry(session))) {
        memcpy(counts, pending, sizeof pending);
        arena->active = arena->count;
        start_battle(arena);
        char notice[ARENA_MESSAGE_SIZE];
        result = run_battle(arena, false, notice);
    }
    free(arena);
    return result;
}

bool pit417_ambushes(struct session *session, bool *village_redraw)
{
    const char *player = session->player.bytes;
    bool avenger = false;
    if ((int16_t)read_le16(player + PIT417_PROFILE_LEVEL) > 9) {
        struct pit417_rank_row first;
        struct pit417_rank_page page;
        page.rows = &first;
        if (!pit417_read_ranks(session->config.multiline, 1, 1, &page))
            return false;
        avenger = page.count && read_le16(first.rank) == read_le16(player + PIT417_PROFILE_NUMBER)
            && pit417_roll_sum(1, 100) < 6;
    }
    if (session->pterm && !pit417_pterm_send_byte(session->pterm, avenger))
        return false;
    if (avenger) {
        *village_redraw = true;
        if (!enter_ambush(session, true))
            return false;
    }
    if (session->departing)
        return true;
    bool assassins = pit417_count_assassins(&session->player) != 0;
    if (session->pterm && !pit417_pterm_send_byte(session->pterm, assassins))
        return false;
    if (!assassins)
        return true;
    *village_redraw = true;
    return enter_ambush(session, false);
}

/* Build the roster before changing the lobby so an invalid group can be dismissed. */
static bool enter_battle(struct session *session, unsigned group, char notice[ARENA_MESSAGE_SIZE])
{
    struct arena *arena = calloc(1, sizeof *arena);
    if (!arena)
        return false;
    arena->session = session;
    struct pit417_text *screen = &session->screen;
    bool result = false;
    if (!build_roster(arena, group)) {
        strcpy(notice, "This group cannot field a complete Arena roster.");
        result = session->pterm == NULL;
    } else if (equip_player(arena) && (session->pterm || pit417_game_scene(screen, false, 65))) {
        start_battle(arena);
        result = run_battle(arena, false, notice);
    }
    free(arena);
    return result;
}

static void pack_battle(struct arena *arena)
{
    char *header = arena->save.actors, *player = arena->save.player;
    write_le16(header, arena->active);
    write_le16(header + 8, arena->opening.row);
    write_le16(header + 10, arena->opening.col);
    unsigned count = 0;
    unsigned scale = read_le16(arena->session->player.bytes + PIT417_PROFILE_MAX_HEALTH);
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *actor = &arena->actors[i];
        if (actor->health <= 0)
            continue;
        if ((unsigned)actor->max_health > scale)
            scale = actor->max_health;
        char *packed = header + BATTLE_HEADER + ACTOR_SIZE * count++;
        memcpy(packed, actor->packed, ACTOR_SIZE);
        packed[ACTOR_ROW] = actor->pos.row;
        packed[ACTOR_COL] = actor->pos.col;
        write_le16(packed + ACTOR_INITIATIVE, actor->initiative);
        write_le16(packed + ACTOR_ATTACKS, actor->attacks_left);
        write_le16(packed + ACTOR_HEALTH, actor->health);
        packed[ACTOR_CURSOR] = actor->melee_cursor;
        memcpy(packed + ACTOR_MELEE, actor->held.record, PIT417_MELEE_SIZE);
        memcpy(packed + ACTOR_RANGED, actor->ranged.record, PIT417_RANGED_SIZE);
        memcpy(packed + ACTOR_ARMOR, actor->armor.record, PIT417_ARMOR_SIZE);
    }
    write_le16(header + 0x0e, scale);
    write_le16(header + DEFEATED_COUNT, arena->defeated_count);
    for (unsigned i = 0; i < arena->defeated_count; ++i) {
        header[DEFEATED_POSITIONS + 2 * i] = arena->defeated[i].row;
        header[DEFEATED_POSITIONS + 2 * i + 1] = arena->defeated[i].col;
    }
    write_le16(player, arena->player.row);
    write_le16(player + 2, arena->player.col);
    write_le16(player + 4, arena->initiative);
    player[6] = arena->attacks_left;
    player[9] = arena->attacks_left != 0;
    player[0x0a] = arena->attacks_left && projectiles(arena);
    player[0x0b] = arena->attacks_left && pit417_count_magic(&arena->session->player);
    player[0x0c] = arena->mercy;
    if (arena->session->ega) {
        static const uint8_t cells[] = {0, 1, 0, 2};
        unsigned phase = arena->player_steps % 4;
        player[0x13] = cells[phase];
        player[0x14] = phase >= 2;
    }
    memcpy(player + PLAYER_MELEE, arena->melee.record, PIT417_MELEE_SIZE);
    memcpy(player + PLAYER_RANGED, arena->ranged.record, PIT417_RANGED_SIZE);
    memcpy(player + PLAYER_ARMOR, arena->armor.record, PIT417_ARMOR_SIZE);
}

bool pit417_arena_has_save_decision(const struct session *session)
{
    return session->active_arena && !session->active_arena->ambush && !session->rival_active;
}

const struct pit417_battle_save *pit417_interrupt_arena(struct session *session)
{
    struct arena *arena = session->active_arena;
    if (!arena)
        return NULL;
    session->active_arena = NULL;
    char *player = session->player.bytes;
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    if (arena->active && health <= 0) {
        if (!settle_battle(arena, ARENA_ENEMY_DEFEAT)) {
            fputs("Cannot settle the 4.17 Arena defeat.\n", stderr);
            session->player = session->saved;
        }
        return NULL;
    }
    if (session->rival_active) {
        /* A completed blow stands if the connection drops during loot. */
        if (!arena->active && !settle_rival(arena, ARENA_VICTORY))
            session->player = session->saved;
        return NULL;
    }
    if (arena->ambush || !arena->active)
        return NULL;
    int maximum = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int level = (int16_t)read_le16(player + PIT417_PROFILE_LEVEL);
    int enemy_levels = 0;
    uint32_t score = read_le32(player + PIT417_PROFILE_SCORE);
    for (unsigned i = 0; i < arena->count; ++i) {
        const struct actor *actor = &arena->actors[i];
        if (actor->health > 0) {
            enemy_levels += actor->level;
            score += arena_score(actor);
        }
    }
    if (level <= pit417_immortal_cutoff(session) && level / 2 > enemy_levels && health > maximum / 3) {
        if ((int32_t)score > ARENA_SCORE_MAX)
            score = ARENA_SCORE_MAX;
        write_le32(player + PIT417_PROFILE_SCORE, (uint32_t)score);
        write_le16(player + PIT417_PROFILE_LEVEL, level_from_score((int32_t)score, session->demo));
        player[PIT417_PROFILE_STATE] = 1;
        return NULL;
    }
    pack_battle(arena);
    player[PIT417_PROFILE_STATE] = 2;
    return &arena->save;
}

bool pit417_resume_arena(struct session *session)
{
    struct arena *arena = calloc(1, sizeof *arena);
    if (!arena)
        return false;
    arena->session = session;
    enum pit417_player_result loaded = pit417_read_battle(session->config.multiline,
        &session->saved, &arena->save);
    struct pit417_text *screen = &session->screen;
    bool result = false;
    if (loaded == PIT417_PLAYER_NOT_FOUND) {
        if (session->pterm) {
            session->player.bytes[PIT417_PROFILE_STATE] = 1;
            result = pit417_save_session_player(session) == PIT417_PLAYER_OK
                && pit417_pterm_send_byte(session->pterm, 0);
        } else if ((int16_t)read_le16(session->player.bytes + PIT417_PROFILE_LEVEL) > pit417_immortal_cutoff(session)) {
            result = pit417_ansi_promote(session);
        } else {
            session->player.bytes[PIT417_PROFILE_STATE] = 1;
            result = pit417_save_session_player(session) == PIT417_PLAYER_OK;
        }
    } else if (loaded == PIT417_PLAYER_OK && restore_battle(arena) && rebuild_player_modifiers(arena)) {
        bool ready = !session->pterm || pit417_pterm_send_byte(session->pterm, 1);
        if (ready && pit417_text_visible(screen)) {
            ready = pit417_ansi_draw_menu(session, 21, 30, NULL, NULL) && pit417_game_scene(screen, false, 104);
            if (ready) {
                pit417_text_write(screen, 1, 11, 24, "YOU HAVE A BATTLE TO CONTINUE", 36, true, 79);
                if (session->ega)
                    pit417_ega_label(session->ega, 1, 196, 83, 246, "YOU HAVE A BATTLE TO CONTINUE", 15, 8);
                pit417_ansi_show(screen);
                if (!session->pterm)
                    od_clear_keybuffer();
            }
        }
        if (ready && pit417_dismiss(session, 15, 64) && (session->pterm || draw_battle_entry(session))) {
            char notice[ARENA_MESSAGE_SIZE];
            result = run_battle(arena, true, notice);
        }
    }
    free(arena);
    return result;
}

static int draw_arena_lobby(struct session *session, const char *notice, bool menu_requested)
{
    struct pit417_text *screen = &session->screen;
    pit417_text_clear(screen);
    if (!pit417_scene(screen, false, 20) || !pit417_scene(screen, false, 25)
        || !pit417_menu_load(screen, 36) || screen->row_count < 2 || screen->action_count < 12
        || !pit417_ansi_stats(session))
        return 0;
    for (unsigned i = 0; i < 12; ++i)
        snprintf(screen->actions[i].label, sizeof screen->actions[i].label,
            "%s", session->game.group_names[i]);
    if (!pit417_scene(screen, false, 64) || !pit417_ega_menu(session, 64, notice))
        return 0;
    if (session->ega) {
        for (unsigned i = 0; i < 12; ++i)
            pit417_ega_option_label(session->ega, i, session->game.group_names[i]);
    }
    pit417_text_menu_title(screen, screen->menu_rows[1]);
    if (screen->menu_type == 2 && !menu_requested) {
        for (int row = 16; row <= 22; ++row)
            pit417_text_write(screen, 1, row, 1, "", 80, false, 7);
    }
    if (*notice)
        pit417_text_write(screen, 1, 22, 1, notice, 0, false, 15);
    int column = pit417_ansi_prompt(screen, session->config.show_time);
    pit417_ansi_show(screen);
    return column;
}

static bool pterm_arena_lobby(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char notice[ARENA_MESSAGE_SIZE] = "";
    while (!session->departing) {
        if (screen->operator_view) {
            int column = draw_arena_lobby(session, notice, false);
            if (!column)
                return false;
            pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
        }
        if (!pit417_page_check(session))
            return false;
        notice[0] = '\0';
        int key = pit417_pterm_answer(link, "ABCDEFGHIJKL*O+-Q");
        if (key < 0)
            return false;
        if (key == 'Q')
            break;
        if (key == '*') {
            if (!pit417_ansi_healer(session, true))
                return false;
        } else if (key == 'O') {
            if (!pit417_ansi_options(session))
                return false;
        } else if (key == '+' || key == '-') {
            if (!pit417_ansi_bank(session, key == '+'))
                return false;
        } else {
            if (!enter_battle(session, key - 'A' + 1, notice))
                return false;
        }
    }
    return true;
}

bool pit417_arena(struct session *session)
{
    if (session->pterm)
        return pterm_arena_lobby(session);
    struct pit417_text *screen = &session->screen;
    char notice[ARENA_MESSAGE_SIZE] = "";
    bool checkpoint = true, menu_requested = false;
    while (!session->departing) {
        int prompt_column = draw_arena_lobby(session, notice, menu_requested);
        if (!prompt_column)
            return false;
        if (checkpoint && !pit417_page_check(session))
            return false;
        notice[0] = '\0';
        int key = pit417_ansi_key_at(PIT417_PROMPT_ROW, prompt_column);
        if (!key)
            return false;
        unsigned action = key == '?' ? 63 : pit417_menu_selection(screen, key);
        if (key == 27 || action == 17)
            break;
        if (action != 0)
            menu_requested = action == 63;
        checkpoint = action >= 1 && action <= 16;
        if (action >= 1 && action <= 12) {
            if (!enter_battle(session, action, notice))
                return false;
        } else if (action == 13) {
            if (!pit417_ansi_healer(session, true))
                return false;
        } else if (action == 14) {
            if (!pit417_ansi_options(session))
                return false;
        } else if (action == 15 || action == 16) {
            if (!pit417_ansi_bank(session, action == 15))
                return false;
        }
    }
    return true;
}
