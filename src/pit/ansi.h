#ifndef PIT417_ANSI_H
#define PIT417_ANSI_H

#include "players.h"
#include "live.h"
#include "pterm.h"
#include "text.h"

enum { PIT417_PROMPT_ROW = 23, PIT417_GAME_ROWS = 24 };

struct arena;
struct pit417_ega;
struct pit417_ega_display;

struct session {
    struct pit417_config config;
    struct pit417_game game;
    struct pit417_text screen;
    struct pit417_cell status_row[PIT417_COLUMNS];
    struct pit417_profile saved, player;
    struct pit417_profile rival_saved, rival;
    struct arena *active_arena;
    struct pit417_ega *ega;
    struct pit417_ega_display *ega_display;
    const struct pit417_live *live;
    struct pit417_pterm pterm_link;
    struct pit417_pterm_window pterm_window;
    const struct pit417_pterm *pterm;
    bool have_profile, remote, logged_arrival, rival_active;
    uint16_t reserved_pit_minutes;
    bool graphics_display, ega_saved_operator_view;
    bool ega_dismiss, ega_editing, ega_footer;
    bool first_login_today, finished;
    bool departing, arena_defeated, no_music, demo;
    bool online, in_chat, live_defeated;
    bool pterm_handoff;
    bool pterm_ended, pterm_end_failed, pterm_idle_notice;
    uint32_t pterm_last_key;
    uint16_t pterm_drop_key, pterm_more_time_key, pterm_less_time_key;
    uint16_t pterm_shell_key, pterm_chat_key, pterm_status_keys[9];
    uint16_t pterm_operator_keys[64];
    unsigned pterm_operator_count;
    int pterm_dialog_minutes;
    uint8_t pterm_dialog, pterm_end_event;
    uint8_t departure_event;
    bool pterm_chat_local_key, pterm_text_input;
    uint8_t pterm_weapon_catalogs;
    bool pterm_tavern_catalog, pterm_assassin_catalog;
};

static inline int pit417_immortal_cutoff(const struct session *session)
{
    return session->demo ? 10 : 500;
}

struct equipment {
    char record[PIT417_RANGED_SIZE];
    char name[19];
    int rating, minimum_damage, damage_bonus, attack_bonus;
    int32_t value;
    uint8_t projectile, range, firing_rate, effect;
    bool aura;
};

bool pit417_load_equipment(const struct pit417_game *game, enum pit417_catalog category,
    unsigned item, struct equipment *equipment);
void pit417_decode_equipment(enum pit417_catalog category, const char *record, struct equipment *equipment);
bool pit417_equipped(struct session *session, enum pit417_catalog category, struct equipment *equipment);
void pit417_equip(struct pit417_profile *player, enum pit417_catalog category, unsigned item);
void pit417_projectile_status(const struct session *session, unsigned projectile, char *text, size_t size);
enum pit417_player_result pit417_save_session_player(struct session *session);
void pit417_set_turn_limits(struct pit417_profile *profile);
void pit417_normalize_profile(struct pit417_profile *profile);
void pit417_ansi_music(const struct session *session, unsigned track);
bool pit417_ansi_stats(struct session *session);
int pit417_ansi_draw_menu(struct session *session, unsigned background, unsigned scene,
    const char *title, const char *message);
int pit417_ansi_prompt(struct pit417_text *screen, bool show_time);
void pit417_ansi_show(struct pit417_text *screen);
void pit417_ansi_show_cell(const struct pit417_text *screen, int row, int col, struct pit417_cell cell);
void pit417_screen_cursor(struct pit417_text *screen, int row, int column);
bool pit417_game_scene(struct pit417_text *screen, bool instructions, unsigned scene);
bool pit417_show_scene(struct pit417_text *screen, bool instructions, unsigned scene);
bool pit417_dismiss(struct session *session, int row, int column);
bool pit417_pterm_edit_field(struct session *session, char *text, size_t capacity, bool digits,
    int row, int column, unsigned width, uint8_t attribute);
uint32_t pit417_ansi_session_milliseconds(void);
uint32_t pit417_remaining_seconds(void);
int pit417_ansi_key_at(int row, int col);
int pit417_ansi_key(void);
int pit417_ansi_answer(const char *choices);
#ifdef _INC_OPENDOOR
bool pit417_ansi_input(tODInputEvent *event, tODMilliSec timeout, WORD flags);
#endif
int pit417_ansi_list_key_at(int row, int col);
unsigned pit417_ansi_edit_line(struct pit417_text *screen, char *text, int row, int column,
    unsigned width, bool digits, uint8_t normal, uint8_t editing);
bool pit417_ansi_bank(struct session *session, bool deposit);
bool pit417_ansi_healer(struct session *session, bool alternate);
bool pit417_ansi_options(struct session *session);
bool pit417_ansi_promote(struct session *session);

bool pit417_magic_shop(struct session *session);
bool pit417_choose_arena_item(struct session *session, bool timed, int *selected);
bool pit417_tavern(struct session *session);
bool pit417_hire_assassins(struct session *session);
bool pit417_gambling(struct session *session);
bool pit417_rankings(struct session *session);
bool pit417_ansi_log(struct session *session);
bool pit417_ansi_log_event(struct session *session, const char *action, const char *subject);
bool pit417_arena(struct session *session);
enum pit417_player_result pit417_offline_challenge(struct session *session,
    const struct pit417_rank_row *target, uint16_t revision);
bool pit417_release_rival(struct session *session);
bool pit417_arena_has_save_decision(const struct session *session);
const struct pit417_battle_save *pit417_interrupt_arena(struct session *session);
bool pit417_resume_arena(struct session *session);
bool pit417_ambushes(struct session *session, bool *village_redraw);
enum pit417_player_result pit417_multiline_arrive(struct session *session);
FILE *pit417_multiline_lock_nodes(const struct session *session);
bool pit417_multiline_page_pending(const struct session *session, FILE *nodes, bool *pending);
void pit417_multiline_unlock_nodes(FILE *file);
bool pit417_multiline_match_active(FILE *nodes, const struct pit417_live *match);
bool pit417_multiline_reload_defeated(struct session *session, FILE *file);
bool pit417_multiline_depart(struct session *session, FILE *file, int remaining, bool forced);
bool pit417_multiline_chat(struct session *session);
char pit417_multiline_arena(struct session *session, const struct pit417_live *match,
    const struct pit417_profile *peer);
bool pit417_page_check(struct session *session);

#endif
