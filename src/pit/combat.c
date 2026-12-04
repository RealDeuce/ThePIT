#include <string.h>

#include "genwrap.h"
#include "combat.h"

static const enum pit417_modifier armor_fields[] = {
    MOD_POISON, MOD_DISEASE, MOD_PARALYSIS, MOD_BLINDNESS, MOD_FEAR, MOD_COLD,
    MOD_FIRE, MOD_ELECTRICITY, MOD_LEVEL_DRAIN, MOD_INSTANT_DEATH
};

static void add_modifier(char *mods, enum pit417_modifier field, int delta)
{
    write_le16(mods + field, pit417_modifier_word(mods, field) + delta);
}

bool pit417_apply_magic_modifier(char *mods, const char *item)
{
    static const unsigned resistance_effects[] = {32, 24, 28, 20, 36, 39, 43, 47};
    unsigned effect = (uint8_t)item[0x12];
    int percent = (int16_t)read_le16(item + 0x15);
    if (effect >= 1 && effect <= 10)
        add_modifier(mods, (effect - 1) & ~1U, (effect & 1) ? percent : -percent);
    else if (effect == 12 || effect == 13) {
        int set = (int16_t)read_le16(item + 0x17);
        add_modifier(mods, MOD_HEALTH, effect == 12 ? set : -set);
    } else if (effect == 14 || effect == 15) {
        mods[effect == 14 ? MOD_INVISIBLE : MOD_SEE_INVISIBLE] = 1;
    } else if (effect == 54) {
        unsigned shots = item[0x14] ? (uint8_t)item[0x17] : 1;
        mods[MOD_EXTRA_SHOTS] = (uint8_t)mods[MOD_EXTRA_SHOTS] + shots;
    } else {
        for (unsigned i = 0; i < sizeof resistance_effects / sizeof resistance_effects[0]; ++i) {
            if (effect == resistance_effects[i]) {
                add_modifier(mods, armor_fields[i], percent);
                return true;
            }
        }
        return false;
    }
    return true;
}

static void apply_immunities(char *mods, unsigned bits)
{
    for (unsigned i = 0; i < sizeof armor_fields / sizeof armor_fields[0]; ++i) {
        if (bits & (1U << i)) {
            enum pit417_modifier field = armor_fields[i];
            if (field >= MOD_LEVEL_DRAIN)
                mods[field] = 100;
            else
                write_le16(mods + field, 100);
        }
    }
}

bool pit417_combat_mods(const struct pit417_game *game, char mods[PIT417_COMBAT_MODS_SIZE],
    const char *inventory, uint16_t powers, const struct equipment *armor)
{
    memset(mods, 0, PIT417_COMBAT_MODS_SIZE);
    for (unsigned i = 0; i < PIT417_MAGIC_ITEMS; ++i) {
        if (!((uint8_t)inventory[i / 8] & (1U << (i % 8))))
            continue;
        char item[PIT417_MAGIC_SIZE];
        if (!pit417_read_catalog(game, PIT417_MAGIC, i, item, sizeof item))
            return false;
        if (!item[0x14])
            pit417_apply_magic_modifier(mods, item);
    }

    for (unsigned bit = 0; bit < 4; ++bit) {
        if (powers & (1U << bit)) {
            add_modifier(mods, MOD_DEFENSE, 55 + 5 * bit);
            break;
        }
    }
    /* Innate powers omit fear and move the remaining flags to the armor positions. */
    apply_immunities(mods, ((powers >> 4) & 0x0f) | ((powers >> 4) & 0x3e0));
    if (powers & 0x4000)
        add_modifier(mods, MOD_DAMAGE_TAKEN, -50);
    if (powers & 0x8000)
        mods[MOD_INVISIBLE] = 1;
    apply_immunities(mods, read_le16(armor->record + 0x19));
    return true;
}

int pit417_roll_sum(unsigned dice, unsigned sides)
{
    int sum = 0;
    for (unsigned i = 0; i < dice; ++i)
        sum += 1 + xp_random(sides);
    return sum;
}

int pit417_roll_hit(const struct equipment *weapon, int level, int threshold, int defense,
    const char *attacker, const char *defender, bool player, struct pit417_hit_attempt *attempt)
{
    int level_bonus = level > 10 ? 20 + (level - 10) / (player ? 4 : 3) : 2 * level;
    int bonus = pit417_adjust_percent((int16_t)(weapon->attack_bonus + level_bonus),
        pit417_modifier_word(attacker, MOD_ATTACK));
    defense = pit417_adjust_percent(defense, pit417_modifier_word(defender, MOD_DEFENSE));
    int roll = pit417_roll_sum(1, 100);
    if (attempt) {
        attempt->threshold = (int16_t)(threshold + defense);
        attempt->roll = roll;
        attempt->modifier = bonus;
    }
    if (roll < 6 || (roll <= 94 && (int16_t)(roll + bonus) < (int16_t)(threshold + defense)))
        return 0;
    return roll > 94 ? 2 : 1;
}

static int roll_interval(int dice, int low, int high)
{
    if (high <= low)
        return low;
    if (!dice)
        dice = 1;
    int width = (int16_t)(high - low);
    bool unit = width == 1 || width == -1;
    int scale = unit ? high : width;
    /* A signed one-step interval uses the upper bound as the scale. */
    int sum = 0;
    if (dice > 0 && scale > 0)
        sum = pit417_roll_sum(dice, scale);
    else if (scale <= 0) {
        for (int i = 0; i < dice; ++i)
            sum += (int)(float)(1.0 + xp_random(65536) * (double)scale / 65536.0);
    }
    return (int16_t)((unit ? 0 : low) + sum);
}

int pit417_magic_amount(const char *item)
{
    return roll_interval(1, (int16_t)read_le16(item + 0x19), (int16_t)read_le16(item + 0x1b));
}

static bool roll_effect(uint16_t effects, unsigned bit, int chance)
{
    return (effects & (1U << bit)) && pit417_roll_sum(1, 100) <= chance;
}

static void build_damage(struct pit417_damage *damage, int base, int bonus, bool critical,
    uint16_t effects, int chance, int player_level, int target_level, int target_maximum, const char *mods)
{
    memset(damage, 0, sizeof *damage);
    damage->base = (int16_t)base;
    damage->critical = critical;
    damage->bonus = (int16_t)(bonus
        + (int32_t)damage->base * pit417_modifier_word(mods, MOD_DAMAGE_DEALT) / 100);

    for (unsigned bit = 0; bit < 5; ++bit)
        if (roll_effect(effects, bit, chance))
            damage->statuses |= 1U << bit;
    for (unsigned i = 0; i < 3; ++i)
        if (roll_effect(effects, i + 5, chance))
            damage->element[i] = damage->base / 5;

    for (unsigned bit = 8; bit <= 12; ++bit) {
        if (!(effects & (1U << bit)))
            continue;
        if (roll_effect(effects, bit, chance)) {
            if (bit <= 9)
                damage->drain_levels = pit417_roll_sum(bit - 7, 4);
            else if (bit <= 11) {
                int count = player_level / (bit == 10 ? 4 : 2);
                damage->drain_levels = count ? count : 1;
            }
            if (target_level > 0)
                damage->drain_health = (int16_t)((target_maximum / target_level) * damage->drain_levels);
        }
        break;
    }
    damage->instant_death = roll_effect(effects, 13, chance);
}

void pit417_weapon_damage(struct pit417_damage *damage, const struct equipment *weapon, bool ranged,
    int hit, int level, int player_level, int target_level, int target_maximum, const char *mods)
{
    int low = weapon->minimum_damage - weapon->damage_bonus;
    int high = weapon->rating - weapon->damage_bonus;
    int dice = weapon->effect == 11 ? level : 1;
    uint16_t effects = read_le16(weapon->record + (ranged ? 0x26 : 0x23));
    build_damage(damage, roll_interval(dice, low, high), weapon->damage_bonus, hit == 2,
        effects, 20, player_level, target_level, target_maximum, mods);
}

void pit417_magic_damage(struct pit417_damage *damage, int base, uint16_t effects,
    int target_level, int target_maximum, const char *mods)
{
    /* Magic uses only the two-die level drain grade, which needs no caster level. */
    build_damage(damage, base, 0, false, effects, 100, 0, target_level, target_maximum, mods);
}

bool pit417_overcomes_resistance(const char *mods, enum pit417_modifier resistance)
{
    return pit417_roll_sum(1, 100) >= pit417_modifier_word(mods, resistance);
}

int pit417_elemental_bonus(const struct pit417_damage *damage, const char *mods)
{
    static const enum pit417_modifier elements[] = {MOD_COLD, MOD_FIRE, MOD_ELECTRICITY};
    int bonus = damage->bonus;
    for (unsigned i = 0; i < sizeof elements / sizeof elements[0]; ++i)
        if (damage->element[i] && pit417_overcomes_resistance(mods, elements[i]))
            bonus += damage->element[i];
    return bonus;
}

int pit417_resolve_damage(const struct pit417_damage *damage, int bonus, int health, char *mods)
{
    int total = (int16_t)(damage->base * (damage->critical ? 2 : 1) + bonus);
    total = total < 0 ? 0 : total > health ? health : total;
    int pct = pit417_modifier_word(mods, MOD_DAMAGE_TAKEN);
    if (pct) {
        pct = pct < -50 ? -50 : pct > 50 ? 50 : pct;
        write_le16(mods + MOD_DAMAGE_TAKEN, pct);
        /* The DOS resolver rounds both intermediates to single precision. */
        volatile float fraction = (float)pct / 100.0f;
        volatile float adjustment = (float)total * fraction;
        total = (int16_t)(total + (int)adjustment);
        if (total < 0)
            total = 0;
    }
    if (damage->instant_death && !mods[MOD_INSTANT_DEATH])
        total = health;
    return total;
}
