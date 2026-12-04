#ifndef PIT417_COMBAT_H
#define PIT417_COMBAT_H

#include "ansi.h"
#include "packedio.h"

enum pit417_modifier {
    MOD_DEFENSE = 0x00, MOD_ATTACK = 0x02, MOD_DAMAGE_DEALT = 0x04,
    MOD_DAMAGE_TAKEN = 0x06, MOD_MOVEMENT = 0x08, MOD_HEALTH = 0x0a,
    MOD_INVISIBLE = 0x0c, MOD_SEE_INVISIBLE = 0x0d,
    MOD_BLINDNESS = 0x0e, MOD_DISEASE = 0x10, MOD_PARALYSIS = 0x12,
    MOD_POISON = 0x14, MOD_FEAR = 0x16, MOD_COLD = 0x18, MOD_FIRE = 0x1a,
    MOD_ELECTRICITY = 0x1c, MOD_EXTRA_SHOTS = 0x1e, MOD_LEVEL_DRAIN = 0x1f,
    MOD_INSTANT_DEATH = 0x20, PIT417_COMBAT_MODS_SIZE = 33
};

enum {
    DAMAGE_POISON = 1 << 0, DAMAGE_DISEASE = 1 << 1, DAMAGE_PARALYSIS = 1 << 2,
    DAMAGE_BLINDNESS = 1 << 3, DAMAGE_FEAR = 1 << 4
};

struct pit417_damage {
    int16_t base, bonus, element[3], drain_levels, drain_health;
    unsigned statuses;
    bool critical, instant_death;
};

struct pit417_hit_attempt {
    int16_t threshold, roll, modifier;
};

static inline int16_t pit417_modifier_word(const char *mods, enum pit417_modifier field)
{
    return (int16_t)read_le16(mods + field);
}

static inline int16_t pit417_adjust_percent(int value, int percent)
{
    return (int16_t)(value + (int32_t)value * percent / 100);
}

bool pit417_combat_mods(const struct pit417_game *game, char mods[PIT417_COMBAT_MODS_SIZE],
    const char *inventory, uint16_t powers, const struct equipment *armor);
bool pit417_apply_magic_modifier(char *mods, const char *item);
int pit417_roll_sum(unsigned dice, unsigned sides);
int pit417_magic_amount(const char *item);
int pit417_roll_hit(const struct equipment *weapon, int level, int threshold, int defense,
    const char *attacker, const char *defender, bool player, struct pit417_hit_attempt *attempt);
void pit417_weapon_damage(struct pit417_damage *damage, const struct equipment *weapon, bool ranged,
    int hit, int level, int player_level, int target_level, int target_maximum, const char *mods);
void pit417_magic_damage(struct pit417_damage *damage, int base, uint16_t effects,
    int target_level, int target_maximum, const char *mods);
bool pit417_overcomes_resistance(const char *mods, enum pit417_modifier resistance);
int pit417_elemental_bonus(const struct pit417_damage *damage, const char *mods);
int pit417_resolve_damage(const struct pit417_damage *damage, int bonus, int health, char *mods);

#endif
