#ifndef PIT417_LIVE_H
#define PIT417_LIVE_H

#include "data.h"

enum {
    LIVE_RECORD_SIZE = 96,
    LIVE_SEQUENCE = 0, LIVE_IDENTITIES = 2, LIVE_OPEN_ROW = 10, LIVE_OPEN_COL = 12,
    LIVE_FIRST = 14, LIVE_SLOT_SIZE = 40, LIVE_TURN = 94,
    LIVE_STATUS = 0, LIVE_ACTION = 2, LIVE_RESULT = 4, LIVE_DIRECTION = 6,
    LIVE_ROW = 8, LIVE_COL = 10, LIVE_DAMAGE = 12, LIVE_TARGET_ROW = 14,
    LIVE_TARGET_COL = 16, LIVE_HEALTH = 18,
    /* Words 10–18 are the equipment and inventory handoff in status E. */
    LIVE_ACK = 20, LIVE_LEVEL = 22, LIVE_MAX_HEALTH = 24,
    LIVE_LOOT_MELEE = 20, LIVE_LOOT_RANGED = 22, LIVE_LOOT_ARMOR = 24, LIVE_LOOT_MAGIC = 26,
    LIVE_ITEM = 38
};

struct pit417_live {
    unsigned node[2], player[2], local;
};

struct pit417_live_record {
    char bytes[LIVE_RECORD_SIZE];
};

enum pit417_live_result { LIVE_ERROR, LIVE_CHANGED, LIVE_OK };

bool pit417_live_create(const struct pit417_live *match, const unsigned health[2]);
bool pit417_live_load(const struct pit417_live *match, struct pit417_live_record *record);
enum pit417_live_result pit417_live_publish(const struct pit417_live *match, struct pit417_live_record *record);
enum pit417_live_result pit417_live_ack_weapon(const struct pit417_live *match, uint16_t sequence,
    const struct pit417_profile *player);
bool pit417_live_interrupt(const struct pit417_live *match, char status);
bool pit417_live_remove(const struct pit417_live *match);

static inline char *pit417_live_slot(struct pit417_live_record *record, unsigned index)
{
    return record->bytes + LIVE_FIRST + index * LIVE_SLOT_SIZE;
}

#endif
