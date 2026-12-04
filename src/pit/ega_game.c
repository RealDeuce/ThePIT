#include <stdio.h>
#include <string.h>

#include "OpenDoor.h"
#include "ansi.h"
#include "audio.h"
#include "ega.h"
#include "ega_disp.h"
#include "packedio.h"

void pit417_ega_begin(struct session *session)
{
    if (!session->graphics_display || (session->remote && !session->pterm))
        return;
    struct pit417_ega *screen = pit417_ega_create();
    if (!screen)
        return;
    if (pit417_ega_scene(screen, false, 1))
        session->ega_display = pit417_ega_display_open(screen, !session->remote && session->config.mouse);
    if (!session->ega_display) {
        pit417_ega_destroy(screen);
        return;
    }
    session->ega = screen;
    session->ega_saved_operator_view = session->screen.operator_view;
    if (session->remote)
        session->screen.operator_view = true;
}

void pit417_ega_end(struct session *session)
{
    pit417_ega_display_close(&session->ega_display);
    if (session->ega)
        session->screen.operator_view = session->ega_saved_operator_view;
    pit417_ega_destroy(session->ega);
    session->ega = NULL;
}

bool pit417_ega_mouse_enabled(const struct session *session)
{
    return !session->remote && session->config.mouse && !session->ega_editing
        && (!session->have_profile || session->player.bytes[PIT417_PROFILE_MOUSE]);
}

bool pit417_ega_show(struct session *session)
{
    if (!session->ega)
        return true;
    if (!session->ega_display)
        return false;
    if (session->ega_footer) {
        DWORD elapsed;
        od_get_time(&elapsed, NULL);
        int minutes = od_control.user_timelimit - (elapsed % 60 != 0);
        pit417_ega_clock(session->ega, minutes > 0 ? (unsigned)minutes : 0);
    }
    return pit417_ega_present(session->ega_display, session->ega,
        pit417_ega_mouse_enabled(session) && pit417_ega_pointer_visible(session->ega));
}

bool pit417_ega_draw(struct session *session, unsigned scene, bool clear)
{
    if (!session->ega)
        return true;
    if (clear)
        pit417_ega_fill(session->ega, 1, 0, 0, 639, 187, 0);
    return pit417_ega_scene(session->ega, false, scene);
}

void pit417_ega_footer(struct session *session, const char *login)
{
    session->ega_footer = true;
    char label[36];
    snprintf(label, sizeof label, "%03u", session->config.node);
    pit417_ega_label(session->ega, 1, 7, 188, 0, label, 14, 8);
    snprintf(label, sizeof label, "%.35s", login);
    pit417_ega_label(session->ega, 1, 40, 188, 0, label, 14, 8);
}

void pit417_ega_field(struct pit417_ega *screen, int x, int y, int width,
    unsigned background, unsigned color, const char *text)
{
    pit417_ega_fill(screen, 1, x, y, x + width - 1, y + 9, background);
    pit417_ega_label(screen, 1, x + 1, y + 1, width - 2, text, color, 8);
}

bool pit417_ega_menu(struct session *session, unsigned scene, const char *message)
{
    struct pit417_ega *screen = session->ega;
    if (!screen)
        return true;
    if (!pit417_ega_village(screen, session, scene))
        return false;
    if (message && *message)
        pit417_ega_field(screen, 5, 176, 271, 7, 15, message);
    return true;
}

void pit417_ega_effect(const struct session *session, unsigned sample)
{
    if (session->ega && !session->no_music && session->player.bytes[PIT417_PROFILE_SOUND])
        pit417_play_effect(sample, session->config.sound_device, session->config.sound_port);
}

unsigned pit417_ega_edit(struct session *session, char *text, unsigned limit, bool digits,
    int x, int y, int width, unsigned color, unsigned background)
{
    char current[81];
    if (!limit || limit >= sizeof current)
        return EDIT_RETURN_ERROR;
    size_t length = strlen(text), cursor = length;
    if (length > limit)
        return EDIT_RETURN_ERROR;
    memcpy(current, text, length + 1);
    unsigned result = EDIT_RETURN_ERROR;
    session->ega_editing = true;
    for (;;) {
        pit417_ega_fill(session->ega, 1, x, y, x + width - 1, y + 8, background);
        pit417_ega_label(session->ega, 1, x, y, 0, current, color, 0);
        int caret = x + pit417_ega_text_width(session->ega, current, cursor);
        if (caret < x + width)
            pit417_ega_fill(session->ega, 1, caret, y + 8,
                caret + 4 < x + width ? caret + 4 : x + width - 1, y + 8, color);
        tODInputEvent input;
        if (!pit417_ega_show(session) || !pit417_ansi_input(&input, OD_NO_TIMEOUT, GETIN_NORMAL))
            break;
        unsigned key = (unsigned char)input.chKeyPress;
        if (input.EventType == EVENT_EXTENDED_KEY) {
            switch (key) {
            case OD_KEY_HOME: cursor = 0; break;
            case OD_KEY_END: cursor = length; break;
            case OD_KEY_LEFT: if (cursor) --cursor; break;
            case OD_KEY_RIGHT: if (cursor < length) ++cursor; break;
            case OD_KEY_DELETE:
                if (cursor < length) {
                    memmove(current + cursor, current + cursor + 1, length - cursor);
                    --length;
                }
                break;
            }
        } else if (key == '\r') {
            memcpy(text, current, length + 1);
            result = EDIT_RETURN_ACCEPT;
            break;
        } else if (key == 27) {
            result = EDIT_RETURN_CANCEL;
            break;
        } else if (key == '\b' && cursor) {
            memmove(current + cursor - 1, current + cursor, length - cursor + 1);
            --length;
            --cursor;
        } else if (length < limit && (digits ? key >= '0' && key <= '9' : key >= ' ' && key != 127)) {
            memmove(current + cursor + 1, current + cursor, length - cursor + 1);
            current[cursor] = (char)key;
            if (pit417_ega_text_width(session->ega, current, length + 1) < width) {
                ++cursor;
                ++length;
            } else {
                memmove(current + cursor, current + cursor + 1, length - cursor + 1);
            }
        }
    }
    session->ega_editing = false;
    pit417_ega_fill(session->ega, 1, x, y, x + width - 1, y + 8, background);
    pit417_ega_label(session->ega, 1, x, y, 0, text, color, 0);
    return result;
}

/* Stock EGAPIT builds the player panel from scene 20 and paints its
 * changing values with CHG9.FNT before drawing the Village menu. */
bool pit417_ega_village(struct pit417_ega *screen, struct session *session, unsigned menu)
{
    struct equipment equipment[PIT417_ARMOR + 1];
    for (enum pit417_catalog category = PIT417_MELEE; category <= PIT417_ARMOR; ++category) {
        if (!pit417_equipped(session, category, &equipment[category]))
            return false;
    }
    pit417_ega_fill(screen, 1, 0, 0, 639, 187, 0);
    if (!pit417_ega_scene(screen, false, 0))
        return false;

    const char *player = session->player.bytes;
    char label[48];
    snprintf(label, sizeof label, "%03u", session->config.node);
    pit417_ega_label(screen, 1, 7, 188, 0, label, 14, 8);
    snprintf(label, sizeof label, "%.35s", player + PIT417_PROFILE_LOGIN);
    pit417_ega_label(screen, 1, 40, 188, 0, label, 14, 8);
    if (!pit417_ega_layer(screen, false, 20) || !pit417_ega_font(screen, "CHG9.FNT"))
        return false;

    snprintf(label, sizeof label, "%.35s", player + PIT417_PROFILE_ALIAS);
    pit417_ega_label(screen, 1, 291, 107, 231, label, 11, 0);
    for (enum pit417_catalog category = PIT417_MELEE; category <= PIT417_ARMOR; ++category) {
        snprintf(label, sizeof label, "%-17s", equipment[category].name);
        pit417_ega_label(screen, 1, 387, 120 + 11 * category, 0, label, 11, 11);
    }
    pit417_projectile_status(session, equipment[PIT417_RANGED].projectile, label, sizeof label);
    pit417_ega_label(screen, 1, 375, 153, 0, label, 11, 11);

    static const struct {
        int x, y;
        unsigned offset, bytes, color;
        const char *format;
    } numbers[] = {
        {462, 153, PIT417_PROFILE_HEALTH, 2, 12, "%4ld"},
        {496, 153, PIT417_PROFILE_MAX_HEALTH, 2, 14, "%4ld"},
        {568, 153, PIT417_PROFILE_LEVEL, 2, 11, "%3ld"},
        {626, 153, PIT417_PROFILE_ATTACKS, 1, 11, "%ld"},
        {342, 164, PIT417_PROFILE_SCORE, 4, 11, "%-8ld"},
        {460, 164, PIT417_PROFILE_WINS, 4, 11, "%8ld"},
        {577, 164, PIT417_PROFILE_LOSSES, 4, 11, "%8ld"},
        {441, 175, PIT417_PROFILE_CASH, 4, 14, "%-9ld"},
        {578, 175, PIT417_PROFILE_BANK, 4, 14, "%-9ld"}
    };
    for (unsigned i = 0; i < sizeof numbers / sizeof numbers[0]; ++i) {
        const char *field = player + numbers[i].offset;
        long value = numbers[i].bytes == 4 ? (int32_t)read_le32(field)
            : numbers[i].bytes == 2 ? (int16_t)read_le16(field) : (uint8_t)*field;
        snprintf(label, sizeof label, numbers[i].format, value);
        pit417_ega_label(screen, 1, numbers[i].x, numbers[i].y, 0, label, numbers[i].color, numbers[i].color);
    }
    double wins = read_le32(player + PIT417_PROFILE_WINS);
    double losses = read_le32(player + PIT417_PROFILE_LOSSES);
    snprintf(label, sizeof label, "%3.0f%%", wins + losses ? 100.0 * wins / (wins + losses) : 0.0);
    pit417_ega_label(screen, 1, 332, 175, 0, label, 11, 11);
    snprintf(label, sizeof label, "%c %c %c %c", pit417_count_magic(&session->player) ? 'M' : ' ',
        player[PIT417_PROFILE_POISON] ? 'P' : ' ', player[PIT417_PROFILE_DISEASE] ? 'D' : ' ',
        player[PIT417_PROFILE_BLIND] ? 'B' : ' ');
    pit417_ega_label(screen, 1, 291, 142, 0, label, 8, 8);

    pit417_ega_hero(screen, 534, 107, equipment[PIT417_ARMOR].rating >= 20,
        read_le16(player + PIT417_PROFILE_HEALTH) == read_le16(player + PIT417_PROFILE_MAX_HEALTH));
    switch (menu) {
    case 40:
        pit417_ega_set_menu(screen, 9);
        break;
    case 64:
        pit417_ega_set_menu(screen, 36);
        break;
    default:
        break;
    }
    return pit417_ega_layer(screen, false, menu);
}
