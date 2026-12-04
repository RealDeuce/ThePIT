#ifndef PIT417_BULLETIN_H
#define PIT417_BULLETIN_H

#include "data.h"

/* Order of the bulletin switches and their entries in PITCFG. */
enum pit417_bulletin_mode {
    PIT417_BULLETIN_ANSI, PIT417_BULLETIN_NOCOLOR, PIT417_BULLETIN_NOANSI
};

/* Returns an error message on failure, or NULL on success. */
const char *pit417_write_bulletin(enum pit417_bulletin_mode mode, const char *path,
    bool multiline);

#endif
