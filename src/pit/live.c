#include <errno.h>
#include <string.h>
#include <sys/stat.h>

#include "dirwrap.h"
#include "filewrap.h"
#include "genwrap.h"
#include "packedio.h"
#include "live.h"
#include "players.h"

static void battle_name(const struct pit417_live *match, char name[13])
{
    snprintf(name, 13, "MB%03u%03u.BTL", match->node[0], match->node[1]);
}

static FILE *open_battle(const struct pit417_live *match, bool create)
{
    char name[13];
    battle_name(match, name);
    FILE *file = pit417_open_shared_table("BATTLE", name, create, 2);
    if (file && setvbuf(file, NULL, _IONBF, 0) != 0) {
        pit417_close_locked(file, 0, 2);
        return NULL;
    }
    return file;
}

static bool read_record(FILE *file, const struct pit417_live *match, struct pit417_live_record *record)
{
    if (fseek(file, 0, SEEK_SET) != 0 || fread(record->bytes, 1, sizeof record->bytes, file) != sizeof record->bytes
        || fgetc(file) != EOF || ferror(file))
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        const char *fields = record->bytes + LIVE_IDENTITIES + 4 * i;
        if (read_le16(fields) != match->node[i] || read_le16(fields + 2) != match->player[i])
            return false;
    }
    return read_le16(record->bytes + LIVE_TURN) <= 1;
}

static bool write_record(FILE *file, const struct pit417_live_record *record)
{
    clearerr(file);
    return fseek(file, 0, SEEK_SET) == 0
        && fwrite(record->bytes, 1, sizeof record->bytes, file) == sizeof record->bytes && fflush(file) == 0;
}

bool pit417_live_create(const struct pit417_live *match, const unsigned health[2])
{
    char folder[PIT417_PATH_SIZE];
    if (!pit417_path(folder, NULL, "BATTLE", true))
        return false;
    if (MKDIR(folder) != 0) {
        struct stat status;
        if (stat(folder, &status) != 0 || !S_ISDIR(status.st_mode))
            return false;
    }
    FILE *file = open_battle(match, true);
    if (!file)
        return false;
    struct pit417_live_record record = {{0}};
    for (unsigned i = 0; i < 2; ++i) {
        char *fields = record.bytes + LIVE_IDENTITIES + 4 * i;
        write_le16(fields, match->node[i]);
        write_le16(fields + 2, match->player[i]);
        char *slot = pit417_live_slot(&record, i);
        write_le16(slot + LIVE_STATUS, 'W');
        write_le16(slot + LIVE_HEALTH, health[i]);
    }
    write_le16(record.bytes + LIVE_TURN, 1);
    long size = filelength(fileno(file));
    struct pit417_live_record previous;
    bool existing = size == sizeof previous.bytes;
    bool ok = size >= 0 && (!existing || fread(previous.bytes, 1, sizeof previous.bytes, file) == sizeof previous.bytes);
    if (ok) {
        ok = write_record(file, &record);
        if (ok && size > (long)sizeof record.bytes)
            ok = chsize(fileno(file), sizeof record.bytes) == 0;
        if (!ok) {
            if (existing)
                write_record(file, &previous);
            else
                chsize(fileno(file), 0);
        }
    }
    return pit417_close_locked(file, 0, 2) && ok;
}

bool pit417_live_load(const struct pit417_live *match, struct pit417_live_record *record)
{
    FILE *file = open_battle(match, false);
    if (!file)
        return false;
    bool ok = read_record(file, match, record);
    pit417_close_locked(file, 0, 2);
    return ok;
}

static bool publish(FILE *file, struct pit417_live_record *record, const struct pit417_live_record *original)
{
    write_le16(record->bytes + LIVE_SEQUENCE, read_le16(original->bytes + LIVE_SEQUENCE) + 1);
    if (write_record(file, record))
        return true;
    write_record(file, original);
    return false;
}

enum pit417_live_result pit417_live_publish(const struct pit417_live *match, struct pit417_live_record *record)
{
    FILE *file = open_battle(match, false);
    if (!file)
        return LIVE_ERROR;
    struct pit417_live_record original;
    enum pit417_live_result result = LIVE_ERROR;
    if (read_record(file, match, &original)) {
        if (read_le16(record->bytes + LIVE_SEQUENCE) != read_le16(original.bytes + LIVE_SEQUENCE))
            result = LIVE_CHANGED;
        else if (publish(file, record, &original))
            result = LIVE_OK;
    }
    pit417_close_locked(file, 0, 2);
    return result;
}

enum pit417_live_result pit417_live_ack_weapon(const struct pit417_live *match, uint16_t sequence,
    const struct pit417_profile *player)
{
    FILE *file = open_battle(match, false);
    if (!file)
        return LIVE_ERROR;
    struct pit417_live_record original;
    enum pit417_live_result result = LIVE_ERROR;
    if (read_record(file, match, &original)) {
        if (read_le16(original.bytes + LIVE_SEQUENCE) != sequence) {
            result = LIVE_CHANGED;
        } else {
            struct pit417_live_record updated = original;
            char *slot = pit417_live_slot(&updated, match->local);
            write_le16(slot + LIVE_ACK, sequence);
            memcpy(slot + LIVE_HEALTH, player->bytes + PIT417_PROFILE_HEALTH, 2);
            memcpy(slot + LIVE_LEVEL, player->bytes + PIT417_PROFILE_LEVEL, 2);
            memcpy(slot + LIVE_MAX_HEALTH, player->bytes + PIT417_PROFILE_MAX_HEALTH, 2);
            if (write_record(file, &updated))
                result = LIVE_OK;
            else
                write_record(file, &original);
        }
    }
    pit417_close_locked(file, 0, 2);
    return result;
}

bool pit417_live_interrupt(const struct pit417_live *match, char status)
{
    FILE *file = open_battle(match, false);
    if (!file)
        return false;
    struct pit417_live_record original;
    bool ok = read_record(file, match, &original);
    if (ok) {
        struct pit417_live_record record = original;
        char *slot = pit417_live_slot(&record, match->local);
        unsigned previous = read_le16(slot + LIVE_STATUS);
        unsigned action = read_le16(slot + LIVE_ACTION), result = read_le16(slot + LIVE_RESULT);
        if (previous == 'W' || previous == 'D' || (previous == 'R' && !(action == 'M' && result == 2))) {
            write_le16(slot + LIVE_STATUS, status);
            ok = publish(file, &record, &original);
        }
    }
    pit417_close_locked(file, 0, 2);
    return ok;
}

bool pit417_live_remove(const struct pit417_live *match)
{
    char name[13], path[PIT417_PATH_SIZE];
    battle_name(match, name);
    if (!pit417_path(path, "BATTLE", name, false))
        return errno == ENOENT || errno == ENOTDIR;
    /* The invitation lock serializes create/remove. Drain the current
     * record writer before removing its name. Windows requires a close
     * before unlink, and a queued reader can briefly own the next handle. */
    FILE *file = open_battle(match, false);
    if (!file)
        return errno == ENOENT || errno == ENOTDIR;
#ifdef __unix__
    bool ok = unlink(path) == 0 || errno == ENOENT;
    pit417_close_locked(file, 0, 2);
    return ok;
#else
    pit417_close_locked(file, 0, 2);
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        if (unlink(path) == 0 || errno == ENOENT)
            return true;
        if (errno != EACCES)
            return false;
        SLEEP(10);
    }
    return false;
#endif
}
