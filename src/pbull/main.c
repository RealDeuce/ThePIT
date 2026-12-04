#include <ctype.h>
#include <stdio.h>

#include "genwrap.h"
#include "bulletin.h"
#include "version.h"

static void usage(void)
{
    puts("PIT BULLETIN CREATOR v" PIT_VERSION "\n"
        "     Copyright 1990-94 (c) by Midas Touch Software.\n"
        "     Copyright 1990-94 (c) by James R. Berry.\n"
        "     GPL version 2 or later. See COPYING.\n\n"
        "USAGE: PBULL <[Options]> <[Output File]>\n\n"
        " Options: /ANSI    : Creates ANSI Top-10 Listing.\n"
        "          /NOCOLOR : Creates Non-colored Ansi Top-10 Listing.\n"
        "          /NOANSI  : Creates Non-Ansi Top-10 Listing.\n\n"
        "SAMPLE: PBULL /ANSI C:\\BULLETIN\\PIT.ANS");
}

int main(int argc, char **argv)
{
    static const char *const options[PIT417_BULLETIN_COUNT] = {"/ANSI", "/NOCOLOR", "/NOANSI"};
    static const char *const descriptions[PIT417_BULLETIN_COUNT] = {
        "FULL-COLOR ANSI", "NON-COLOR ANSI", "NON-ANSI"
    };
    if (argc != 3) {
        usage();
        return 1;
    }
    unsigned mode = 0;
    while (mode < PIT417_BULLETIN_COUNT && stricmp(argv[1], options[mode]) != 0)
        ++mode;
    if (mode == PIT417_BULLETIN_COUNT) {
        fputs("[ERROR]: Invalid Parameter \nCommand Line: ", stdout);
        for (const unsigned char *p = (const unsigned char *)argv[1]; *p; ++p)
            putchar(toupper(*p));
        putchar('\n');
        return 1;
    }
    bool multiline;
    if (!pit417_load_multiline(&multiline)) {
        fputs("Cannot read the 4.17 PITNODE.LST. Run PBULL from your 4.17 game directory.\n", stderr);
        return 1;
    }
    const char *error = pit417_write_bulletin(mode, argv[2], multiline);
    if (error) {
        fprintf(stderr, "%s: %s\n", error, argv[2]);
        return 1;
    }
    printf("\n<[ Creating %s Top-10 Listing ]>\n", descriptions[mode]);
    return 0;
}
