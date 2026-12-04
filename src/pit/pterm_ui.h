#ifndef PIT417_PTERM_GAME_H
#define PIT417_PTERM_GAME_H

#include "data.h"
#include "pterm.h"

struct session;

bool pit417_pterm_startup(const struct pit417_pterm *, const struct pit417_game *,
    const struct pit417_header *, bool multiline, unsigned player_number);
bool pit417_pterm_login_updates(const struct pit417_pterm *, const struct pit417_profile *);
int pit417_pterm_answer(const struct pit417_pterm *, const char *choices);
bool pit417_pterm_send_equipment(struct session *);

#endif
