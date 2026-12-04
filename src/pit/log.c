#include <string.h>
#include <time.h>

#include "genwrap.h"
#include "packedio.h"
#include "ansi.h"
#include "ega.h"
#include "pterm_ui.h"

bool pit417_ansi_log_event(struct session *session, const char *action, const char *subject)
{
    time_t now = time(NULL);
    struct tm when;
    if (localtime_r(&now, &when)) {
        const char *alias = session->player.bytes + PIT417_PROFILE_ALIAS;
        char line[PIT417_LOG_TEXT_SIZE];
        if (subject && strcmp(action, "killed") != 0) {
            snprintf(line, sizeof line, "   - %.36s %s %s.", alias, action, subject);
        } else {
            int hour = when.tm_hour;
            const char *period = hour > 12 ? "PM" : "AM";
            if (hour > 12)
                hour -= 12;
            if (subject) {
                snprintf(line, sizeof line, "   - %.36s %s %.36s at %02d:%02d:%02d %s.",
                    alias, action, subject, hour, when.tm_min, when.tm_sec, period);
            } else {
                snprintf(line, sizeof line, "%.36s %s THE PIT at %02d:%02d:%02d %s.",
                    alias, action, hour, when.tm_min, when.tm_sec, period);
            }
        }
        if (pit417_append_log(session->config.multiline, &when, line, subject ? 9 : 14))
            return true;
    }
    fputs("Cannot write the 4.17 battle log.\n", stderr);
    return false;
}

static int prepare_log_menu(struct session *session, bool menu)
{
    struct pit417_text *screen = &session->screen;
    if (!pit417_game_scene(screen, false, 79) || screen->row_count < 2)
        return 0;
    pit417_text_menu_title(screen, screen->menu_rows[1]);
    if (!menu) {
        for (int row = 16; row <= 22; ++row)
            pit417_text_write(screen, 1, row, 1, "", 80, false, 7);
    }
    pit417_text_write(screen, 1, PIT417_PROMPT_ROW, 1, "", 80, false, 7);
    return pit417_ansi_prompt(screen, session->config.show_time);
}

static void show_log_page(struct session *session, const struct pit417_log_page *page,
    bool today, unsigned first)
{
    struct pit417_text *screen = &session->screen;
    for (int row = 3; row <= 14; ++row)
        pit417_text_write(screen, 1, row, 1, "", 80, false, 7);
    char date[24];
    unsigned year = read_le16(page->date + 2);
    if (year > 1900)
        year -= 1900;
    snprintf(date, sizeof date, "%02u/%02u/%02u",
        (unsigned)(uint8_t)page->date[0], (unsigned)(uint8_t)page->date[1], year);
    pit417_text_write(screen, 1, 2, 7, date, 0, false, 79);
    if (session->ega) {
        pit417_ega_fill(session->ega, 1, 20, 30, 619, 150, 0);
        pit417_ega_font(session->ega, "CHG9.FNT");
        pit417_ega_label(session->ega, 1, 102, 19, 0, date, 14, 14);
    }
    for (unsigned i = 0; i < page->count; ++i) {
        char text[PIT417_LOG_TEXT_SIZE + 1];
        memcpy(text, page->lines[i], PIT417_LOG_TEXT_SIZE);
        text[PIT417_LOG_TEXT_SIZE] = '\0';
        unsigned color = (uint8_t)page->lines[i][PIT417_LOG_TEXT_SIZE];
        pit417_text_write(screen, 1, 3 + i, 1, text, 0, false, color);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 21, 31 + 10 * (int)i, 0, text, color & 15, color & 15);
    }
    const char *footer = page->count == PIT417_LOG_PAGE_ROWS && first + page->count < page->total
        ? "<More on Next Page>" : today ? "[End of Today's Log]" : "[End of Yesterday's Log]";
    pit417_text_write(screen, 1, 3 + page->count, 1, footer, 0, false, 4);
    if (session->ega)
        pit417_ega_label(session->ega, 1, 21, 31 + 10 * (int)page->count, 0, footer, 4, 4);
    pit417_ansi_show(screen);
}

static bool send_log_row(const struct pit417_pterm *link, const struct pit417_log_page *page,
    unsigned first, unsigned row)
{
    /* Report a missing log as empty. Stock PTERM mishandles open failures. */
    if (!pit417_pterm_send_byte(link, 1) || !pit417_pterm_send_word(link, page->total))
        return false;
    if (first + row >= page->total)
        return true;

    bool available = row < page->count;
    if (!pit417_pterm_send_byte(link, available))
        return false;
    if (!available)
        return true;
    char text[PIT417_LOG_TEXT_SIZE + 1];
    memcpy(text, page->lines[row], sizeof text - 1);
    text[sizeof text - 1] = '\0';
    return pit417_pterm_send_string(link, text)
        && pit417_pterm_send_byte(link, (uint8_t)page->lines[row][PIT417_LOG_TEXT_SIZE]);
}

static bool send_log_page(const struct pit417_pterm *link, const struct pit417_log_page *page,
    unsigned first)
{
    unsigned shown = page->count < PIT417_LOG_PAGE_ROWS ? page->count : PIT417_LOG_PAGE_ROWS;
    for (unsigned row = 0; row < shown; ++row) {
        if (!send_log_row(link, page, first, row))
            return false;
    }
    /* A short page has a failed row followed by lookahead at the same index. */
    return (shown == PIT417_LOG_PAGE_ROWS || send_log_row(link, page, first, shown))
        && send_log_row(link, page, first, shown);
}

static bool pterm_log(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    struct pit417_log_page page;
    bool today = true;
    unsigned first = 0;
    if (!pit417_page_check(session)
        || !pit417_read_log(session->config.multiline, today, first, true, &page)
        || !send_log_page(link, &page, first))
        return false;
    for (;;) {
        if (screen->operator_view) {
            int column = prepare_log_menu(session, screen->menu_type != 2);
            if (!column)
                return false;
            show_log_page(session, &page, today, first);
            pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
        }
        int key = pit417_pterm_answer(link, "TYNQ");
        if (key < 0)
            return false;
        if (key == 'Q')
            return true;
        if (key != 'N' || first + PIT417_LOG_PAGE_ROWS < page.total) {
            if (key == 'N') {
                first += PIT417_LOG_PAGE_ROWS;
            } else {
                today = key == 'T';
                first = 0;
            }
            if (!pit417_read_log(session->config.multiline, today, first, true, &page)
                || !send_log_page(link, &page, first))
                return false;
        }
        if (!pit417_page_check(session))
            return false;
    }
}

bool pit417_ansi_log(struct session *session)
{
    if (session->pterm)
        return pterm_log(session);

    struct pit417_text *screen = &session->screen;
    struct pit417_log_page page;
    bool today = true, menu = screen->menu_type != 2;
    bool opening = true, check_after_draw = false;
    unsigned first = 0;
    for (;;) {
        int column = prepare_log_menu(session, menu);
        if (!column)
            return false;
        if (opening && session->online) {
            pit417_ansi_show(screen);
            if (!pit417_page_check(session))
                return false;
        }
        opening = false;
        if (!pit417_read_log(session->config.multiline, today, first, false, &page))
            return false;
        show_log_page(session, &page, today, first);
        if (check_after_draw && !pit417_page_check(session))
            return false;
        check_after_draw = true;
        for (;;) {
            int key = pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
            if (!key)
                return false;
            unsigned action = pit417_menu_selection(screen, key);
            if (key == 27 || action == 4)
                return true;
            if (action == 1 || action == 2) {
                today = action == 1;
                first = 0;
                break;
            }
            if (action == 3 && first + PIT417_LOG_PAGE_ROWS < page.total) {
                first += PIT417_LOG_PAGE_ROWS;
                break;
            }
            if (action == 3 && !pit417_page_check(session))
                return false;
            if ((key == '?' || action == 63) && !menu) {
                menu = true;
                column = prepare_log_menu(session, menu);
                if (!column)
                    return false;
                show_log_page(session, &page, today, first);
            }
        }
    }
}
