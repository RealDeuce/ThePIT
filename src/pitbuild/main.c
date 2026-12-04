#include <string.h>

#include "editor.h"
#include "players.h"
#include "version.h"

static const char title[] = "THE PIT v" PIT_VERSION " DATA FILE REBUILDER";

static void background(struct pit417_editor *ui)
{
    static const char pattern[] = "Pit Build ";
    pit417_text_clear(&ui->text);
    for (int row = 1; row < PIT417_ROWS; ++row) {
        char line[PIT417_COLUMNS + 1];
        for (int col = 0; col < PIT417_COLUMNS; ++col)
            line[col] = pattern[(col + 2 * (row - 1)) % (sizeof pattern - 1)];
        line[PIT417_COLUMNS] = '\0';
        pit417_editor_field(ui, row, 1, PIT417_COLUMNS, line, 0x18);
    }
    pit417_editor_field(ui, 25, 1, PIT417_COLUMNS, "", PIT_EDITOR_RED);
    pit417_editor_field(ui, 25, 2, (int)strlen(title), title, PIT_EDITOR_RED);
    pit417_editor_field(ui, 25, 35, 46, "- Copyright 1995 by Midas Touch Software", PIT_EDITOR_YELLOW_ON_RED);
}

static void rule(struct pit417_editor *ui, int row, int left, int right)
{
    char line[PIT417_COLUMNS + 1];
    int width = right - left + 1;
    memset(line, '\xcd', width);
    line[width] = '\0';
    pit417_editor_field(ui, row, left, width, line, 0x4c);
}

static void panel(struct pit417_editor *ui, int left, int right, int bottom, const char *heading)
{
    background(ui);
    pit417_text_box(&ui->text, PIT_EDITOR_PAGE, 6, left - 1, bottom, right + 1, 3, true, 0x4c);
    pit417_editor_center(ui, 7, left, right - left + 1, heading, PIT_EDITOR_YELLOW_ON_RED);
    rule(ui, 8, left, right);
}

static bool confirm(struct pit417_editor *ui)
{
    panel(ui, 12, 68, 19, title);
    static const char *const text[] = {
        "This program will examine your player data files. If it",
        "finds any corruption it will rebuild or delete specific",
        "accounts. It will also rebuild the player rankings.",
        "",
        "Close the door on all nodes before running PITBUILD.",
        "A caller saving during repair can corrupt the files.",
    };
    for (unsigned i = 0; i < sizeof text / sizeof *text; ++i)
        pit417_editor_field(ui, 9 + i, 13, 55, text[i], PIT_EDITOR_RED);
    rule(ui, 17, 12, 68);
    pit417_editor_center(ui, 18, 12, 57, "WOULD YOU LIKE TO CONTINUE (Y/N)?", PIT_EDITOR_YELLOW_ON_RED);
    return pit417_editor_yes_no(ui) == 1;
}

static void account_row(struct pit417_editor *ui, int row, const struct pit417_rebuild_row *account)
{
    static const char *const messages[] = {
        "", "ACCT MODIFIED: Invalid Number", "ACCT DELETED: Corrupt Record", "ACCT DELETED: Invalid Name"
    };
    char number[8];
    const char *label = messages[account->action];
    if (account->action == PIT417_REBUILD_KEEP) {
        snprintf(number, sizeof number, "%04u", account->number);
        label = number;
    }
    int width = (int)strlen(label);
    pit417_editor_field(ui, row, 7, width, label, PIT_EDITOR_YELLOW_ON_RED);
    pit417_editor_field(ui, row, 9 + width, 35, account->login, PIT_EDITOR_RED);
}

static void account_summary(struct pit417_editor *ui, const struct pit417_rebuild_report *report)
{
    panel(ui, 6, 75, 18, "EXAMINING PLAYER DATA FOR CORRUPTION");
    pit417_editor_field(ui, 9, 7, 19, "EXAMINING ACCOUNT", PIT_EDITOR_YELLOW_ON_RED);
    char counts[59];
    snprintf(counts, sizeof counts, "%04u (of %04u) Mod[%04u] Del[%04u] Total[%04u]",
        report->examined, report->recorded, report->rebuilt, report->deleted, report->retained);
    pit417_editor_field(ui, 9, 27, 48, counts, PIT_EDITOR_RED);
    rule(ui, 10, 6, 75);
    unsigned first = report->examined > PIT417_REBUILD_ROWS ? report->examined - PIT417_REBUILD_ROWS : 0;
    for (unsigned i = first; i < report->examined; ++i)
        account_row(ui, 11 + (int)(i - first), &report->accounts[i % PIT417_REBUILD_ROWS]);
    pit417_editor_field(ui, 15, 7, 36, "< D O N E >", PIT_EDITOR_YELLOW_ON_RED);
    rule(ui, 16, 6, 75);
    pit417_editor_center(ui, 17, 6, 70, "< P R E S S   A N Y   K E Y >", PIT_EDITOR_YELLOW_ON_RED);
    pit417_editor_input(ui, 25, 80);
}

static void rank_summary(struct pit417_editor *ui, const struct pit417_rebuild_report *report)
{
    panel(ui, 20, 63, 18, "REBUILDING THE RANKED LIST OF PLAYERS");
    pit417_editor_field(ui, 9, 21, 16, "RANKING ACCOUNT", PIT_EDITOR_YELLOW_ON_RED);
    char text[32];
    snprintf(text, sizeof text, "%04u (of %04u)", report->retained, report->retained);
    pit417_editor_field(ui, 9, 39, 23, text, PIT_EDITOR_YELLOW_ON_RED);
    rule(ui, 10, 20, 63);
    unsigned first = report->retained > PIT417_REBUILD_ROWS ? report->retained - PIT417_REBUILD_ROWS : 0;
    for (unsigned i = first; i < report->retained; ++i) {
        const struct pit417_rebuild_row *entry = &report->ranked[i % PIT417_REBUILD_ROWS];
        int row = 11 + (int)(i - first);
        snprintf(text, sizeof text, "%04u", entry->number);
        pit417_editor_field(ui, row, 22, 5, text, PIT_EDITOR_YELLOW_ON_RED);
        pit417_editor_field(ui, row, 28, 35, entry->login, PIT_EDITOR_RED);
    }
    pit417_editor_field(ui, 15, 21, 8, "<DONE>", PIT_EDITOR_YELLOW_ON_RED);
    rule(ui, 16, 20, 63);
    pit417_editor_center(ui, 17, 20, 44, "<PRESS ANY KEY>", PIT_EDITOR_YELLOW_ON_RED);
    pit417_editor_input(ui, 25, 80);
}

int main(void)
{
    static struct pit417_editor ui;
    bool multiline;
    if (!pit417_load_multiline(&multiline)) {
        fputs("Run PITBUILD from a 4.17 game directory containing PITNODE.LST.\n", stderr);
        return 1;
    }
    pit417_editor_init();
    int status = 0;
    if (confirm(&ui)) {
        struct pit417_rebuild_report report;
        const char *error = pit417_rebuild_players(multiline, &report);
        if (error) {
            status = 1;
            panel(&ui, 7, 74, 15, "PITBUILD");
            pit417_editor_center(&ui, 10, 7, 68, error, PIT_EDITOR_RED);
            pit417_editor_center(&ui, 14, 7, 68, "<PRESS ANY KEY>", PIT_EDITOR_YELLOW_ON_RED);
            pit417_editor_input(&ui, 25, 80);
        } else {
            account_summary(&ui, &report);
            rank_summary(&ui, &report);
        }
    }
    od_exit(status, FALSE);
    return status;
}
