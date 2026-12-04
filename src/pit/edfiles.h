#ifndef PIT417_EDITOR_FILES_H
#define PIT417_EDITOR_FILES_H

#include "data.h"

enum {
    PIT_EDITOR_FILENAME_SIZE = 13,
    PIT_EDITOR_CONFIG_SIZE = 341,
    PIT_EDITOR_CONFIG_TITLE_SIZE = 26,
    PIT_EDITOR_GAME_TITLE_SIZE = 26
};

struct pit417_editor_catalog_entry {
    char name[PIT_EDITOR_FILENAME_SIZE];
    char description[PIT_EDITOR_GAME_TITLE_SIZE + 1];
};

bool pit417_editor_filename(const char *name, const char *extension);
bool pit417_editor_read_record(const char *directory, const char *name, char *bytes,
    size_t size, const char *signature, unsigned version, bool checksum);
bool pit417_editor_write_file(const char *directory, const char *name, const char *bytes,
    size_t size, bool replace, const char *original);
bool pit417_editor_remove_file(const char *directory, const char *name);
bool pit417_editor_list_catalog(bool games, struct pit417_editor_catalog_entry **entries,
    size_t *count);

#endif
