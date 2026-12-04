#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "filewrap.h"
#include "packedio.h"
#include "bulletin.h"
#include "players.h"

#ifdef __DOS__
#include <i86.h>
#endif

#define BORDER "\033[1;34;44m"
#define YELLOW "\033[1;33;44m"
#define WHITE "\033[1;37;44m"
#define RED "\033[1;31;44m"
#define RESET "\033[0m"
#define BLOCK "\xdb"
#define TITLE "T H E   P I T  -  TOP 10 LISTING"

enum { BULLETIN_ROWS = 10, BULLETIN_COLUMNS = 79, PERCENTAGE_SIZE = 24 };

static FILE *open_bulletin(const char *path, bool multiline)
{
    if (!multiline)
        return fopen(path, "wb");
#ifdef __unix__
    int fd = sopen(path, O_WRONLY | O_CREAT | O_TRUNC, SH_DENYWR, 0666);
    if (fd == -1)
        return NULL;
    FILE *file = fdopen(fd, "wb");
    if (!file)
        close(fd);
    return file;
#else
    return _fsopen(path, "wb", SH_DENYWR);
#endif
}

static bool divider(FILE *file, enum pit417_bulletin_mode mode, bool top, bool bottom)
{
    char line[BULLETIN_COLUMNS + 1];
    bool plain = mode == PIT417_BULLETIN_NOANSI;
    char joint = plain ? '+' : '\xdb';
    memset(line, plain ? (top ? '=' : '-') : (bottom ? '\xdc' : '\xdf'), BULLETIN_COLUMNS);
    line[0] = ' ';
    line[1] = line[BULLETIN_COLUMNS - 1] = joint;
    line[BULLETIN_COLUMNS] = '\0';
    if (!top)
        line[6] = line[44] = line[56] = line[68] = joint;
    if (mode == PIT417_BULLETIN_ANSI)
        return fprintf(file, " " BORDER "%s" RESET "\r\n", line + 1) >= 0;
    return fprintf(file, "%s\r\n", line) >= 0;
}

static bool write_header(FILE *file, enum pit417_bulletin_mode mode)
{
    static const char *const titles[PIT417_BULLETIN_COUNT] = {
        " " BORDER BLOCK YELLOW "                      " TITLE "                      " BORDER BLOCK RESET "\r\n"
        " " BORDER BLOCK "                                                                            " BLOCK RESET "\r\n",
        " " BLOCK "                      " TITLE "                      " BLOCK "\r\n"
        " " BLOCK "                                                                            " BLOCK "\r\n",
        " |                    " TITLE "                        |\r\n"
    };
    static const char *const headings[PIT417_BULLETIN_COUNT] = {
        " " BORDER BLOCK WHITE "RANK" BORDER BLOCK WHITE "                NAME                 "
        BORDER BLOCK WHITE "   WINS    " BORDER BLOCK WHITE "  LOSSES   " BORDER BLOCK WHITE " SUCCESS " BORDER BLOCK RESET "\r\n",
        " " BLOCK "RANK" BLOCK "                NAME                 "
        BLOCK "   WINS    " BLOCK "  LOSSES   " BLOCK " SUCCESS " BLOCK "\r\n",
        " |RANK|            NAME                     |   WINS    |  LOSSES   | SUCCESS |\r\n"
    };
    return divider(file, mode, true, false)
        && fputs(titles[mode], file) != EOF
        && divider(file, mode, false, false)
        && fputs(headings[mode], file) != EOF
        && divider(file, mode, false, false);
}

static void format_success(char text[PERCENTAGE_SIZE], int32_t wins, int32_t losses)
{
    /* The DOS calculation adds 32-bit counters and stores the result
     * of the percentage calculation at single precision. */
    int32_t total = (int32_t)((uint32_t)wins + (uint32_t)losses);
    float success = 0;
    if (wins > 0 && total != 0)
        success = (float)((double)wins / total * 100.0);

    /* The stock formatter rounds exact ties to even. The Watcom
     * floating-point formatter rounds them upward. */
    const char *sign = success < 0 ? "-" : "";
    double scaled = (success < 0 ? -(double)success : (double)success) * 100.0;
    uint64_t cents = (uint64_t)scaled;
    double fraction = scaled - (double)cents;
    if (fraction > 0.5 || (fraction == 0.5 && cents % 2 != 0))
        ++cents;
    snprintf(text, PERCENTAGE_SIZE, "%s%" PRIu64 ".%02u",
        sign, cents / 100, (unsigned)(cents % 100));
}

static bool write_row(FILE *file, enum pit417_bulletin_mode mode, unsigned position,
    const struct pit417_profile *player)
{
    static const char *const formats[PIT417_BULLETIN_COUNT] = {
        " " BORDER BLOCK RED " %2u " BORDER BLOCK WHITE " %-35.*s "
        BORDER BLOCK YELLOW "  %7ld  " BORDER BLOCK YELLOW "  %7ld  "
        BORDER BLOCK YELLOW " %6s%% " BORDER BLOCK RESET "\r\n",
        " " BLOCK " %2u " BLOCK " %-35.*s " BLOCK "  %7ld  " BLOCK "  %7ld  "
        BLOCK " %6s%% " BLOCK "\r\n",
        " | %2u | %-35.*s |  %7ld  |  %7ld  | %6s%% |\r\n"
    };
    const char *alias = "";
    int32_t wins = 0, losses = 0;
    if (player) {
        alias = player->bytes + PIT417_PROFILE_ALIAS;
        wins = (int32_t)read_le32(player->bytes + PIT417_PROFILE_WINS);
        losses = (int32_t)read_le32(player->bytes + PIT417_PROFILE_LOSSES);
    }
    char success[PERCENTAGE_SIZE];
    format_success(success, wins, losses);
    return fprintf(file, formats[mode], position, PIT417_PLAYER_NAME_SIZE,
        alias, (long)wins, (long)losses, success) >= 0;
}

const char *pit417_write_bulletin(enum pit417_bulletin_mode mode, const char *path,
    bool multiline)
{
#ifdef __DOS__
    if (multiline) {
        union REGS regs = {0};
        regs.w.ax = 0x1000;
        int386(0x2f, &regs, &regs);
        if (regs.h.al != 0xff)
            return "Invalid Multiline Setting - SHARE.EXE is not loaded";
    }
#endif
    struct pit417_rank_row rows[BULLETIN_ROWS];
    struct pit417_rank_page page = {0};
    page.rows = rows;
    if (!pit417_read_ranks(multiline, 1, BULLETIN_ROWS, &page))
        return "Cannot read the 4.17 rank and player records";

    FILE *file = open_bulletin(path, multiline);
    if (!file)
        return "Cannot open bulletin";
    bool ok = write_header(file, mode);
    for (unsigned i = 0; ok && i < BULLETIN_ROWS; ++i)
        ok = write_row(file, mode, i + 1, i < page.count ? &rows[i].player : NULL);
    if (ok)
        ok = divider(file, mode, false, true);
    if (fclose(file) != 0 || !ok)
        return "Cannot write bulletin";
    return NULL;
}
