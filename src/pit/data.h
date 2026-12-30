#ifndef PIT417_DATA_H
#define PIT417_DATA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

enum {
    PIT417_NODE_MAX = 500,
    PIT417_BULLETIN_COUNT = 3,
    PIT417_BULLETIN_PATH_SIZE = 51,
    PIT417_HEADER_SIZE = 27,
    PIT417_GAME_HEADER_SIZE = 1064,
    PIT417_PROFILE_SIZE = 293,
    PIT417_PLAYER_NAME_SIZE = 36,
    PIT417_PLAYER_INDEX_SIZE = 38,
    PIT417_RANK_SIZE = 15,
    PIT417_MAGIC_CLASSES = 6,
    PIT417_MAGIC_SLOTS = 16,
    PIT417_MAGIC_STOCK = 4,
    PIT417_MAGIC_ITEMS = PIT417_MAGIC_CLASSES * PIT417_MAGIC_SLOTS,
    PIT417_SHOP_ITEMS = 7,
    PIT417_TAVERN_DRINKS = 4,
    PIT417_ASSASSIN_TYPES = 4,
    PIT417_ASSASSIN_LIMIT = 20,
    PIT417_DAILY_BETS = 50,
    PIT417_DAILY_CHALLENGES = 3,
    PIT417_MONEY_MAX = 99999999
};

enum pit417_catalog {
    PIT417_MELEE, PIT417_RANGED, PIT417_ARMOR, PIT417_MAGIC, PIT417_ENEMY,
    PIT417_CATALOG_COUNT
};

enum {
    PIT417_MELEE_SIZE = 43,
    PIT417_RANGED_SIZE = 48,
    PIT417_ARMOR_SIZE = 32,
    PIT417_MAGIC_SIZE = 102,
    PIT417_ENEMY_SIZE = 139
};

/* Stored at offset 0x56 in each .CFG. Append new types to preserve existing indices. */
enum pit417_drop_type {
    PIT417_DOOR_SYS, PIT417_CALLINFO, PIT417_PCBOARD, PIT417_DORINFO_NODE,
    PIT417_DORINFO1, PIT417_SFDOORS, PIT417_GTUSER, PIT417_CHAIN,
    PIT417_CHAIN_NODE, PIT417_DOOR32, PIT417_BBSDEV, PIT417_DOORDROP,
    PIT417_WILDCAT, PIT417_DROP_COUNT
};

extern const char *const pit417_door_files[PIT417_DROP_COUNT];
const char *pit417_drop_env(unsigned type);

struct pit417_config {
    unsigned node, node_max;
    bool multiline;
    char game_name[13];
    char drop_path[52];
    uint8_t drop_type, baud, flow, fifo;
    uint16_t gt_com;
    uint16_t base[8], irq[8];
    uint16_t max_minutes;
    bool fossil, show_time, hangup_penalty, game_down;
    bool ansi_only, mouse;
    uint8_t monitor, sound_device;
    uint16_t sound_port;
    uint32_t down_start, down_end;
    uint8_t bulletin_active[PIT417_BULLETIN_COUNT];
    char bulletin_path[PIT417_BULLETIN_COUNT][PIT417_BULLETIN_PATH_SIZE + 1];
};

struct pit417_game {
    FILE *file;
    uint32_t table_offsets[PIT417_CATALOG_COUNT];
    char currency[13], abbreviation[5];
    char projectile_names[3][14];
    char projectile_abbr[3];
    int32_t projectile_prices[3];
    uint8_t equipment_shop_ids[3][PIT417_SHOP_ITEMS];
    char tavern_drink_names[PIT417_TAVERN_DRINKS][14];
    int32_t tavern_drink_prices[PIT417_TAVERN_DRINKS];
    uint16_t assassin_ids[PIT417_ASSASSIN_TYPES];
    int32_t assassin_prices[PIT417_ASSASSIN_TYPES];
    int32_t starting_cash;
    int16_t player_hit, enemy_hit;
    uint8_t healer_item;
    uint8_t opaque_option;
    char group_names[12][16];
    uint8_t enemy_groups[500];
    char magic_class_names[PIT417_MAGIC_CLASSES][18];
    uint8_t magic_shop_ids[PIT417_MAGIC_CLASSES][PIT417_MAGIC_STOCK];
};

struct pit417_header {
    char bytes[PIT417_HEADER_SIZE];
};

struct pit417_profile {
    char bytes[PIT417_PROFILE_SIZE];
};

/* Byte offsets into the original records. Unchanged fields stay in the image. */
enum {
    PIT417_HEADER_REVISION = 0x08, PIT417_HEADER_PLAYERS = 0x0a,
    PIT417_HEADER_PREVIOUS_LOG = 0x0c, PIT417_HEADER_CURRENT_LOG = 0x10,
    PIT417_PROFILE_NUMBER = 0x00, PIT417_PROFILE_ALIAS = 0x02,
    PIT417_PROFILE_LOGIN = 0x26, PIT417_PROFILE_STATE = 0x4a,
    PIT417_PROFILE_LEVEL = 0x4b, PIT417_PROFILE_MAX_HEALTH = 0x4d,
    PIT417_PROFILE_HEALTH = 0x4f, PIT417_PROFILE_ATTACKS = 0x51,
    PIT417_PROFILE_MOVES = 0x52, PIT417_PROFILE_MELEE = 0x53,
    PIT417_PROFILE_RANGED = 0x54, PIT417_PROFILE_BULLETS = 0x55,
    PIT417_PROFILE_ARROWS = 0x57, PIT417_PROFILE_ARMOR = 0x59,
    PIT417_PROFILE_MAGIC_COUNT = 0x5a, PIT417_PROFILE_MAGIC = 0x5b,
    PIT417_PROFILE_SCORE = 0x67, PIT417_PROFILE_WINS = 0x6b,
    PIT417_PROFILE_LOSSES = 0x6f, PIT417_PROFILE_CASH = 0x73,
    PIT417_PROFILE_BANK = 0x77, PIT417_PROFILE_POISON = 0x7b,
    PIT417_PROFILE_DISEASE = 0x7c, PIT417_PROFILE_BLIND = 0x7d,
    PIT417_PROFILE_ATTACK_TEXT = 0x7e, PIT417_PROFILE_LOSS_TEXT = 0xa2,
    PIT417_PROFILE_CHALLENGES = 0xc6, PIT417_PROFILE_LOGINS = 0xc7,
    PIT417_PROFILE_MINUTES = 0xc9, PIT417_PROFILE_DAY = 0xcb,
    PIT417_PROFILE_MONTH = 0xcc, PIT417_PROFILE_YEAR = 0xcd,
    PIT417_PROFILE_COLOR = 0xcf, PIT417_PROFILE_MUSIC = 0xd0,
    PIT417_PROFILE_GRAPHICS_MUSIC = 0xd1, PIT417_PROFILE_SOUND = 0xd2,
    PIT417_PROFILE_STATUS_WINDOW = 0xd3, PIT417_PROFILE_MENU_TYPE = 0xd4,
    PIT417_PROFILE_MOUSE = 0xd5, PIT417_PROFILE_JOYSTICK = 0xd6,
    PIT417_PROFILE_ASSASSINS = 0xd7, PIT417_PROFILE_HUNGUP = 0xdb,
    PIT417_PROFILE_PENALTY = 0xdc, PIT417_PROFILE_NODE = 0xdd,
    PIT417_PROFILE_KILLER = 0xdf, PIT417_PROFILE_TAUNT = 0xe1,
    PIT417_PROFILE_HANDS_OFFER = 0x105, PIT417_PROFILE_BETS = 0x106
};

/* Paths are relative to the installation directory. Resolve DOS names on Unix. */
enum { PIT417_PATH_SIZE = 28 };
bool pit417_path(char path[PIT417_PATH_SIZE], const char *directory, const char *name, bool create);
FILE *pit417_open(const char *directory, const char *name, const char *mode);
bool pit417_load_multiline(bool *multiline);
bool pit417_load_config(struct pit417_config *config, unsigned node, const char **error);
bool pit417_load_editor_config(struct pit417_config *config, const char **error);
bool pit417_load_game(struct pit417_game *game, const char *name, const char **error);
bool pit417_read_catalog(const struct pit417_game *game, enum pit417_catalog catalog,
    unsigned index, char *record, size_t size);
bool pit417_check_record(const char *bytes, size_t size);
void pit417_checksum_record(char *bytes, size_t size);
bool pit417_read_profile_image(FILE *file, unsigned number, struct pit417_profile *profile);
bool pit417_read_profile(FILE *file, unsigned number, struct pit417_profile *profile);
bool pit417_has_magic(const struct pit417_profile *profile, unsigned item);
bool pit417_set_magic(struct pit417_profile *profile, unsigned item, bool owned);
unsigned pit417_count_magic(const struct pit417_profile *profile);
unsigned pit417_count_assassins(const struct pit417_profile *profile);

#endif
