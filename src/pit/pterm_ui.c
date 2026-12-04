#include "pterm_ui.h"

#include <ctype.h>
#include <string.h>

#include "packedio.h"

bool pit417_pterm_startup(const struct pit417_pterm *link, const struct pit417_game *game,
    const struct pit417_header *header, bool multiline, unsigned player_number)
{
    char groups[12][15];
    char classes[PIT417_MAGIC_CLASSES][17];
    for (unsigned i = 0; i < sizeof groups / sizeof groups[0]; ++i)
        memcpy(groups[i], game->group_names[i], sizeof groups[i]);
    for (unsigned i = 0; i < PIT417_MAGIC_CLASSES; ++i)
        memcpy(classes[i], game->magic_class_names[i], sizeof classes[i]);
    char options[4];
    options[0] = (char)(uint8_t)game->player_hit;
    options[1] = (char)(uint8_t)game->enemy_hit;
    options[2] = (char)game->healer_item;
    options[3] = (char)game->opaque_option;

    /* The GLS chain at 32ce5 in PIT, followed by the player number in main. */
    return pit417_pterm_send_word(link, multiline)
        && pit417_pterm_send(link, header->bytes, sizeof header->bytes)
        && pit417_pterm_send_string(link, game->currency)
        && pit417_pterm_send_string(link, game->abbreviation)
        && pit417_pterm_send(link, (const char *)groups, sizeof groups)
        && pit417_pterm_send_dword(link, (uint32_t)game->starting_cash)
        && pit417_pterm_send(link, options, sizeof options)
        && pit417_pterm_send(link, (const char *)classes, sizeof classes)
        && pit417_pterm_send(link, (const char *)game->magic_shop_ids, sizeof game->magic_shop_ids)
        && pit417_pterm_send_word(link, player_number);
}

bool pit417_pterm_login_updates(const struct pit417_pterm *link, const struct pit417_profile *profile)
{
    const char *p = profile->bytes;
    char day[5];
    day[0] = p[PIT417_PROFILE_MONTH];
    day[1] = p[PIT417_PROFILE_DAY];
    day[2] = p[PIT417_PROFILE_CHALLENGES];
    day[3] = p[PIT417_PROFILE_HANDS_OFFER];
    day[4] = p[PIT417_PROFILE_BETS];
    return pit417_pterm_send(link, p + PIT417_PROFILE_YEAR, 2)
        && pit417_pterm_send(link, day, sizeof day)
        && pit417_pterm_send(link, p + PIT417_PROFILE_MINUTES, 2)
        && pit417_pterm_send(link, p + PIT417_PROFILE_CASH, 4);
}

int pit417_pterm_answer(const struct pit417_pterm *link, const char *choices)
{
    int key;
    while ((key = pit417_pterm_key(link, false)) >= 0) {
        key = toupper((unsigned char)key);
        if (strchr(choices, key))
            return key;
    }
    return -1;
}
