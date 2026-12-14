#include "store.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "filewrap.h"
#include "packedio.h"
#include "players.h"

bool control_read_nodes(char nodes[CONTROL_NODE_SIZE])
{
    return pit417_editor_read_record(NULL, "PITNODE.LST", nodes, CONTROL_NODE_SIZE, "PITNOD", 400, false)
        && read_le16(nodes + 9) <= PIT417_NODE_MAX;
}

bool control_read_config(const char *name, char config[PIT_EDITOR_CONFIG_SIZE])
{
    return pit417_editor_filename(name, "CFG")
        && pit417_editor_read_record("CONFIG", name, config, PIT_EDITOR_CONFIG_SIZE, "PITCFG", 415, true);
}

bool control_save_nodes(const char nodes[CONTROL_NODE_SIZE], const char original[CONTROL_NODE_SIZE])
{
    return pit417_editor_write_file(NULL, "PITNODE.LST", nodes, CONTROL_NODE_SIZE, true, original);
}

bool control_save_config(const char *name, char config[PIT_EDITOR_CONFIG_SIZE], bool replace,
    const char *original)
{
    char checked[PIT_EDITOR_CONFIG_SIZE];
    memcpy(checked, config, sizeof checked);
    pit417_checksum_record(checked, sizeof checked);
    if (!pit417_editor_filename(name, "CFG")
        || !pit417_editor_write_file("CONFIG", name, checked, sizeof checked, replace, original))
        return false;
    memcpy(config, checked, sizeof checked);
    return true;
}

bool control_delete_config(const char *name)
{
    return pit417_editor_filename(name, "CFG") && pit417_editor_remove_file("CONFIG", name);
}

/* A reset must keep the node, chat and player-header inodes in place:
 * other processes may already have opened them and be waiting for a lock. */
struct reset_table {
    FILE *file;
    char *original;
    long size;
    bool modified;
};

static bool snapshot_table(struct reset_table *table, const char *name, long lock_size)
{
    table->file = pit417_open_shared_table(NULL, name, false, lock_size);
    if (!table->file)
        return errno == ENOENT;
    if (fseek(table->file, 0, SEEK_END) != 0)
        return false;
    table->size = ftell(table->file);
    if (table->size < 0 || fseek(table->file, 0, SEEK_SET) != 0)
        return false;
    if (!table->size)
        return true;
    table->original = malloc((size_t)table->size);
    return table->original && fread(table->original, 1, table->size, table->file) == (size_t)table->size;
}

static bool write_image(FILE *file, const char *bytes, long size)
{
    clearerr(file);
    return fseek(file, 0, SEEK_SET) == 0
        && (!size || fwrite(bytes, 1, size, file) == (size_t)size)
        && fflush(file) == 0 && chsize(fileno(file), size) == 0;
}

struct reset_backup {
    const char *name, *backup;
    char path[PIT417_PATH_SIZE];
    bool moved;
#ifdef __unix__
    FILE *locked;
#endif
};

static bool stage_reset_backup(struct reset_backup *entry)
{
    struct stat status;
    char backup[PIT417_PATH_SIZE];
    if (entry->backup) {
        /* A backup can be the only copy after an interrupted reset. */
        if (!pit417_path(backup, NULL, entry->backup, true))
            return false;
#ifdef __unix__
        if (lstat(backup, &status) == 0 || errno != ENOENT)
#else
        if (stat(backup, &status) == 0 || errno != ENOENT)
#endif
            return false;
    }
    if (!pit417_path(entry->path, NULL, entry->name, false) || stat(entry->path, &status) != 0)
        return errno == ENOENT;
    if (!S_ISREG(status.st_mode))
        return false;
#ifdef __unix__
    /* POSIX rename/unlink ignore record locks. A 4.17 reader can hold
     * just one profile lock without holding the PITDAT interlock. */
    entry->locked = fopen(entry->path, "r+b");
    if (!entry->locked || lock(fileno(entry->locked), 0, 0) != 0)
        return false;
#endif
    if (!entry->backup)
        return pit417_editor_remove_file(NULL, entry->name);
    entry->moved = rename(entry->path, backup) == 0;
    return entry->moved;
}

bool control_reset_data(enum control_reset operation)
{
    enum { NODE_SIZE = 4 + 501 * 27, CHAT_SIZE = 3 + 501 * 4 + 500 * 56 };
    static const char empty[CHAT_SIZE];
    struct reset_table nodes = {0}, chat = {0};
    struct reset_backup backups[] = {
        {"PLAYER.LST", "RSTNAMES.BAK"}, {"PLAYER.DAT", "RSTDATA.BAK"},
        {"RANK.DAT", "RSTRANK.BAK"}, {"TODAY.LOG", "RSTTODAY.BAK"}, {"YESTR.LOG", "RSTYESTR.BAK"}
    };
    struct reset_backup immortals = {"IMMORTAL.DAT", NULL};
    struct reset_backup *files = operation == CONTROL_RESET_IMMORTALS ? &immortals : backups;
    size_t file_count = operation == CONTROL_RESET_IMMORTALS ? 1 : sizeof backups / sizeof *backups;
    FILE *guard = NULL;
    bool ok = false, header_modified = false;
    bool multiline = true;
#ifdef __DOS__
    if (!pit417_load_multiline(&multiline))
        return false;
#endif
    /* Match the door's node -> chat -> player lock order. */
    if (operation != CONTROL_RESET_IMMORTALS
        && (!snapshot_table(&nodes, "MLTNODE.LST", multiline ? 4 : 0)
            || !snapshot_table(&chat, "CHATNODE.LST", multiline ? 3 : 0)))
        goto done;

    char original[PIT417_HEADER_SIZE], header[PIT417_HEADER_SIZE];
    if (operation != CONTROL_RESET_NODES) {
        guard = pit417_open_locked("PITDAT.DAT", "r+b", multiline, 0, multiline ? sizeof header : 0);
        if (!guard && !(operation == CONTROL_RESET_IMMORTALS && errno == ENOENT))
            goto done;
        if (operation == CONTROL_RESET_IMMORTALS) {
            ok = stage_reset_backup(&immortals);
            goto done;
        }
        if (fread(original, 1, sizeof original, guard) != sizeof original || fgetc(guard) != EOF
            || ferror(guard) || memcmp(original, "PITDAT", 6) || read_le16(original + 6) != 400
            || !pit417_check_record(original, sizeof original))
            goto done;
        memcpy(header, original, sizeof header);
        memset(header + 8, 0, 4);
        const char cleared_date[] = {1, 1, 80, 0};
        memcpy(header + 12, cleared_date, sizeof cleared_date);
        memcpy(header + 16, cleared_date, sizeof cleared_date);
        memset(header + 21, 0, 4);
        pit417_checksum_record(header, sizeof header);
        for (size_t i = 0; i < file_count; ++i) {
            if (!stage_reset_backup(&backups[i]))
                goto done;
        }
    }

    if (nodes.file) {
        nodes.modified = true;
        if (!write_image(nodes.file, empty, NODE_SIZE))
            goto done;
    }
    if (chat.file) {
        chat.modified = true;
        if (!write_image(chat.file, empty, CHAT_SIZE))
            goto done;
    }
    if (guard) {
        header_modified = true;
        if (!write_image(guard, header, sizeof header))
            goto done;
    }
    /* Publish missing tables fully initialized. If the door created one
     * since the snapshot, leave its inode and any new sessions alone. */
    if ((!chat.file && !pit417_editor_write_file(NULL, "CHATNODE.LST", empty, CHAT_SIZE, false, NULL))
        || (!nodes.file && !pit417_editor_write_file(NULL, "MLTNODE.LST", empty, NODE_SIZE, false, NULL)))
        goto done;
    ok = true;

done:
    if (!ok) {
        if (header_modified)
            write_image(guard, original, sizeof original);
        if (nodes.modified)
            write_image(nodes.file, nodes.original, nodes.size);
        if (chat.modified)
            write_image(chat.file, chat.original, chat.size);
    }
    bool cleaned = true;
    for (size_t i = 0; i < file_count; ++i) {
        struct reset_backup *entry = &files[i];
        if (entry->moved && (ok ? remove(entry->backup) : rename(entry->backup, entry->path)) != 0)
            cleaned = false;
#ifdef __unix__
        if (entry->locked)
            fclose(entry->locked);
#endif
    }
    if (guard && !pit417_close_locked(guard, 0, multiline ? PIT417_HEADER_SIZE : 0))
        cleaned = false;
    if (chat.file && !pit417_close_locked(chat.file, 0, multiline ? 3 : 0))
        cleaned = false;
    if (nodes.file && !pit417_close_locked(nodes.file, 0, multiline ? 4 : 0))
        cleaned = false;
    free(chat.original);
    free(nodes.original);
    return ok && cleaned;
}
