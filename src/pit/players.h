#ifndef PIT417_PLAYERS_H
#define PIT417_PLAYERS_H

#include <time.h>

#include "data.h"

enum pit417_player_result {
    PIT417_PLAYER_ERROR,
    PIT417_PLAYER_OK,
    PIT417_PLAYER_NOT_FOUND,
    PIT417_PLAYER_ALIAS_TAKEN,
    PIT417_PLAYER_CHANGED,
    PIT417_PLAYER_BATTLE_ERROR,
    PIT417_PLAYER_BAD_CHECKSUM
};

enum {
    PIT417_BATTLE_ACTORS_SIZE = 0x1902,
    PIT417_BATTLE_PLAYER_SIZE = 154,
    PIT417_IMMORTAL_ROW_SIZE = 48,
    PIT417_IMMORTAL_CAPACITY = 10,
    PIT417_RANK_PAGE_ROWS = 12,
    PIT417_LOG_TEXT_SIZE = 76,
    PIT417_LOG_RECORD_SIZE = PIT417_LOG_TEXT_SIZE + 1,
    PIT417_LOG_PAGE_ROWS = 11
};

struct pit417_battle_save {
    char actors[PIT417_BATTLE_ACTORS_SIZE], player[PIT417_BATTLE_PLAYER_SIZE];
};

struct pit417_immortals {
    char bytes[2 + PIT417_IMMORTAL_ROW_SIZE * PIT417_IMMORTAL_CAPACITY];
};

struct pit417_rank_row {
    char rank[PIT417_RANK_SIZE];
    struct pit417_profile player;
};

struct pit417_rank_page {
    struct pit417_rank_row *rows;
    unsigned total, count;
    uint16_t revision;
};

struct pit417_log_page {
    char lines[PIT417_LOG_PAGE_ROWS + 1][PIT417_LOG_RECORD_SIZE];
    char date[4];
    unsigned count, total;
};

struct pit417_player_entry {
    struct pit417_profile profile;
    char login[PIT417_PLAYER_NAME_SIZE + 1];
    unsigned number;
    bool valid;
};

struct pit417_player_roster {
    struct pit417_player_entry *entries;
    unsigned count;
    uint16_t revision;
};

bool pit417_read_roster(bool multiline, struct pit417_player_roster *roster);
enum pit417_player_result pit417_edit_player(bool multiline,
    const struct pit417_profile *previous, struct pit417_profile *profile);
/* Marks are indexed by the one-based player number. */
enum pit417_player_result pit417_delete_players(bool multiline,
    const struct pit417_player_roster *roster, const bool *marked);

enum pit417_rebuild_action {
    PIT417_REBUILD_KEEP, PIT417_REBUILD_NUMBER, PIT417_REBUILD_CHECKSUM, PIT417_REBUILD_NAME
};

enum { PIT417_REBUILD_ROWS = 4 };

struct pit417_rebuild_row {
    char login[PIT417_PLAYER_NAME_SIZE + 1];
    unsigned number;
    enum pit417_rebuild_action action;
};

struct pit417_rebuild_report {
    unsigned recorded, examined, rebuilt, deleted, retained;
    struct pit417_rebuild_row accounts[PIT417_REBUILD_ROWS], ranked[PIT417_REBUILD_ROWS];
};

/* Rebuild offline. Returns an error message or NULL on success. */
const char *pit417_rebuild_players(bool multiline, struct pit417_rebuild_report *report);

enum pit417_player_result pit417_find_player(bool multiline, const char *login,
    struct pit417_profile *profile, struct pit417_header *snapshot);
enum pit417_player_result pit417_check_player_alias(bool multiline, const char *alias);
enum pit417_player_result pit417_get_player(bool multiline, unsigned number, struct pit417_profile *profile);
enum pit417_player_result pit417_create_player(bool multiline, struct pit417_profile *profile);
enum pit417_player_result pit417_save_player(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *profile);
enum pit417_player_result pit417_arrive_player(const struct pit417_profile *previous,
    struct pit417_profile *profile, unsigned node);
enum pit417_player_result pit417_store_page(unsigned recipient, unsigned sender, const char *message);
enum pit417_player_result pit417_depart_player(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *profile, const struct pit417_battle_save *battle);
enum pit417_player_result pit417_read_battle(bool multiline, const struct pit417_profile *previous,
    struct pit417_battle_save *battle);
bool pit417_read_immortals(bool multiline, struct pit417_immortals *table);
/* page->rows must have room for limit entries. */
bool pit417_read_ranks(bool multiline, unsigned first, unsigned limit, struct pit417_rank_page *page);
FILE *pit417_open_locked(const char *name, const char *mode, bool multiline, long offset, long length);
FILE *pit417_open_locked_in(const char *directory, const char *name, const char *mode, long length);
void pit417_close_locked(FILE *file, long offset, long length);
enum pit417_player_result pit417_save_pair(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *player, const struct pit417_profile *previous_rival, struct pit417_profile *rival,
    const uint16_t *rank_revision);
bool pit417_read_log(bool multiline, bool today, unsigned first, bool lookahead,
    struct pit417_log_page *page);
bool pit417_append_log(bool multiline, const struct tm *when, const char *text, uint8_t color);
enum pit417_player_result pit417_promote_player(bool multiline, const struct pit417_profile *previous,
    const struct pit417_profile *earned, struct pit417_profile *reset);

#endif
