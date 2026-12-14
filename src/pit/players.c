#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "dirwrap.h"
#include "filewrap.h"
#include "genwrap.h"
#include "packedio.h"
#include "players.h"

/* DOS 4.17 uses compatibility opens in single-line mode.
 * Multiline uses shared opens with byte-range locks. */
static FILE *open_player_file(const char *name, const char *mode, bool multiline)
{
#ifdef __DOS__
    return _fsopen(name, mode, multiline ? SH_DENYNO : SH_COMPAT);
#else
    (void)multiline;
    return pit417_open(NULL, name, mode);
#endif
}

static FILE *open_profile_reader(bool multiline)
{
    /* Read exactly the locked record. Read-ahead can cross into another
     * writer's range and cache stale bytes for the next record. */
    FILE *file = open_player_file("PLAYER.DAT", "rb", multiline);
    if (file && multiline && setvbuf(file, NULL, _IONBF, 0) != 0) {
        fclose(file);
        return NULL;
    }
    return file;
}

static bool lock_range(FILE *file, long offset, long length)
{
    if (length == 0)
        return true;
    for (unsigned attempt = 0; attempt < 100; ++attempt) {
        if (lock(fileno(file), offset, length) == 0)
            return true;
        if ((errno != EACCES && errno != EAGAIN && errno != EINTR) || attempt == 99)
            return false;
        SLEEP(10);
    }
    return false;
}

static FILE *lock_opened(FILE *file, long offset, long length)
{
    if (file && !lock_range(file, offset, length)) {
        int error = errno;
        fclose(file);
        errno = error;
        return NULL;
    }
    return file;
}

FILE *pit417_open_locked(const char *name, const char *mode, bool multiline, long offset, long length)
{
    return lock_opened(open_player_file(name, mode, multiline), offset, length);
}

/* O_CREAT without O_TRUNC or O_APPEND lets the lock owner initialize or
 * repair a shared table without an unlocked truncate or a second open. */
FILE *pit417_open_shared_table(const char *directory, const char *name, bool create, long length)
{
    char path[PIT417_PATH_SIZE];
    if (!pit417_path(path, directory, name, create))
        return NULL;
    int flags = O_RDWR | O_BINARY | (create ? O_CREAT : 0);
#ifdef __unix__
    int fd = open(path, flags, 0666);
#else
    int share = SH_DENYNO;
#ifdef __DOS__
    if (!length)
        share = SH_COMPAT;
#endif
    int fd = sopen(path, flags, share, S_IREAD | S_IWRITE);
#endif
    if (fd < 0)
        return NULL;
    FILE *file = fdopen(fd, "r+b");
    if (!file) {
        int error = errno;
        close(fd);
        errno = error;
        return NULL;
    }
    return lock_opened(file, 0, length);
}

static void unlock_range(FILE *file, long offset, long length)
{
    if (length)
        unlock(fileno(file), offset, length);
}

bool pit417_close_locked(FILE *file, long offset, long length)
{
#ifdef __DOS__
    bool flushed = fflush(file) == 0;
    bool unlocked = !length || unlock(fileno(file), offset, length) == 0;
    return fclose(file) == 0 && flushed && unlocked;
#else
    /* fclose flushes before the OS releases this descriptor's locks. */
    (void)offset;
    (void)length;
    return fclose(file) == 0;
#endif
}

static long header_lock_size(bool multiline)
{
#ifdef __DOS__
    return multiline ? PIT417_HEADER_SIZE : 0;
#else
    (void)multiline;
    return PIT417_HEADER_SIZE;
#endif
}

static FILE *lock_header(struct pit417_header *header, bool multiline)
{
    /* Keep one interlock from slot allocation through publication. */
    long length = header_lock_size(multiline);
    FILE *file = pit417_open_locked("PITDAT.DAT", "r+b", multiline, 0, length);
    if (!file)
        return NULL;

    /* The original log rollover changes the dates without updating the CRC.
     * Validate the header structure and cross-check slots with the tables. */
    if (setvbuf(file, NULL, _IONBF, 0) == 0
        && fread(header->bytes, 1, sizeof header->bytes, file) == sizeof header->bytes
        && fgetc(file) == EOF && !ferror(file)
        && memcmp(header->bytes, "PITDAT", 6) == 0 && read_le16(header->bytes + 6) == 400
        && read_le16(header->bytes + PIT417_HEADER_PLAYERS) <= INT16_MAX)
        return file;
    pit417_close_locked(file, 0, length);
    return NULL;
}

static bool fixed_equal(const char *field, const char *login)
{
    return strnicmp(field, login, PIT417_PLAYER_NAME_SIZE) == 0;
}

static bool read_shared_profile_image(FILE *file, unsigned number, bool multiline,
    struct pit417_profile *profile)
{
    long offset = (number - 1L) * PIT417_PROFILE_SIZE;
    long length = multiline ? PIT417_PROFILE_SIZE : 0;
    if (!lock_range(file, offset, length))
        return false;
    bool loaded = pit417_read_profile_image(file, number, profile);
    unlock_range(file, offset, length);
    return loaded;
}

static bool read_shared_profile(FILE *file, unsigned number, bool multiline,
    struct pit417_profile *profile)
{
    return read_shared_profile_image(file, number, multiline, profile)
        && pit417_check_record(profile->bytes, sizeof profile->bytes);
}

static enum pit417_player_result check_alias(FILE *data, unsigned count, unsigned self,
    const char *alias, bool multiline, bool require_checksum)
{
    for (unsigned slot = 1; slot <= count; ++slot) {
        if (slot == self)
            continue;
        struct pit417_profile other;
        if (!read_shared_profile_image(data, slot, multiline, &other)
            || (require_checksum && !pit417_check_record(other.bytes, sizeof other.bytes)))
            return PIT417_PLAYER_ERROR;
        if (fixed_equal(other.bytes + PIT417_PROFILE_ALIAS, alias))
            return PIT417_PLAYER_ALIAS_TAKEN;
    }
    return PIT417_PLAYER_OK;
}

enum pit417_player_result pit417_check_player_alias(bool multiline, const char *alias)
{
    if (!*alias)
        return PIT417_PLAYER_ALIAS_TAKEN;

    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;

    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    enum pit417_player_result result = PIT417_PLAYER_OK;
    if (count) {
        FILE *players = open_profile_reader(multiline);
        result = PIT417_PLAYER_ERROR;
        if (players) {
            result = check_alias(players, count, 0, alias, multiline, true);
            fclose(players);
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

/* List rows have a 36-byte login and a one-based profile slot. */
static enum pit417_player_result find_index(FILE *list, const char *login,
    unsigned count, unsigned *number)
{
    if (fseek(list, 0, SEEK_END) != 0 || ftell(list) != 2L + PIT417_PLAYER_INDEX_SIZE * (long)count
        || fseek(list, 2, SEEK_SET) != 0)
        return PIT417_PLAYER_ERROR;
    for (unsigned i = 0; i < count; ++i) {
        char row[PIT417_PLAYER_INDEX_SIZE];
        if (fread(row, 1, sizeof row, list) != sizeof row)
            return PIT417_PLAYER_ERROR;
        if (fixed_equal(row, login)) {
            *number = read_le16(row + PIT417_PLAYER_NAME_SIZE);
            return *number > 0 && *number <= count ? PIT417_PLAYER_OK : PIT417_PLAYER_ERROR;
        }
    }
    return PIT417_PLAYER_NOT_FOUND;
}

enum pit417_player_result pit417_find_player(bool multiline, const char *login,
    struct pit417_profile *profile, struct pit417_header *snapshot)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    if (snapshot)
        *snapshot = header;

    enum pit417_player_result result = PIT417_PLAYER_NOT_FOUND;
    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    if (count > 0) {
        result = PIT417_PLAYER_ERROR;
        long list_lock = multiline ? 2 : 0;
        FILE *list = pit417_open_locked("PLAYER.LST", "rb", multiline, 0, list_lock);
        if (list) {
            unsigned number;
            result = find_index(list, login, count, &number);
            pit417_close_locked(list, 0, list_lock);
            if (result == PIT417_PLAYER_OK) {
                FILE *players = open_profile_reader(multiline);
                if (!players)
                    result = PIT417_PLAYER_ERROR;
                else {
                    if (!read_shared_profile_image(players, number, multiline, profile)
                        || !fixed_equal(profile->bytes + PIT417_PROFILE_LOGIN, login))
                        result = PIT417_PLAYER_ERROR;
                    else if (!pit417_check_record(profile->bytes, sizeof profile->bytes))
                        result = PIT417_PLAYER_BAD_CHECKSUM;
                    fclose(players);
                }
            }
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

enum pit417_player_result pit417_get_player(bool multiline, unsigned number, struct pit417_profile *profile)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    enum pit417_player_result result = PIT417_PLAYER_NOT_FOUND;
    if (number && number <= read_le16(header.bytes + PIT417_HEADER_PLAYERS)) {
        FILE *players = open_profile_reader(multiline);
        result = PIT417_PLAYER_ERROR;
        if (players) {
            if (read_shared_profile(players, number, multiline, profile))
                result = PIT417_PLAYER_OK;
            fclose(players);
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static FILE *open_table(const char *filename, size_t record_size, unsigned count,
    size_t header_size, long *original_size, bool multiline)
{
    FILE *file = open_player_file(filename, "r+b", multiline);
    if (!file && count == 0 && errno == ENOENT)
        file = open_player_file(filename, "wb+", multiline);
    if (!file)
        return NULL;
    long length = multiline ? (long)header_size : 0;
    if (!lock_range(file, 0, length)) {
        fclose(file);
        return NULL;
    }
    if (setvbuf(file, NULL, _IONBF, 0) == 0 && fseek(file, 0, SEEK_END) == 0) {
        *original_size = ftell(file);
        if (*original_size == (long)header_size + (long)count * (long)record_size
            || (*original_size == 0 && count == 0))
            return file;
    }
    pit417_close_locked(file, 0, length);
    return NULL;
}

bool pit417_read_ranks(bool multiline, unsigned first, unsigned limit, struct pit417_rank_page *page)
{
    if (first == 0 || limit == 0 || limit > PIT417_RANK_PAGE_ROWS || !page->rows)
        return false;
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return false;
    page->total = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    page->count = first <= page->total ? page->total - first + 1 : 0;
    if (page->count > limit)
        page->count = limit;
    if (!page->total) {
        page->revision = 0;
        pit417_close_locked(guard, 0, header_lock_size(multiline));
        return true;
    }
    long size;
    FILE *rank = open_table("RANK.DAT", PIT417_RANK_SIZE, page->total, 2, &size, multiline);
    FILE *players = page->count ? open_profile_reader(multiline) : NULL;
    char revision[2];
    bool result = rank && fseek(rank, 0, SEEK_SET) == 0
        && fread(revision, 1, sizeof revision, rank) == sizeof revision;
    if (result)
        page->revision = read_le16(revision);
    if (result && page->count) {
        result = players && fseek(rank, 2 + (first - 1L) * PIT417_RANK_SIZE, SEEK_SET) == 0;
        for (unsigned i = 0; result && i < page->count; ++i) {
            struct pit417_rank_row *row = &page->rows[i];
            result = fread(row->rank, 1, sizeof row->rank, rank) == sizeof row->rank;
            if (result) {
                unsigned number = read_le16(row->rank);
                result = number > 0 && number <= page->total
                    && read_shared_profile(players, number, multiline, &row->player);
            }
        }
    }
    if (players)
        fclose(players);
    if (rank)
        pit417_close_locked(rank, 0, multiline ? 2 : 0);
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static bool append(FILE *file, long offset, const char *record, size_t size, bool header)
{
    return fseek(file, offset, SEEK_SET) == 0
        && (!header || fwrite("\0", 1, 2, file) == 2)
        && fwrite(record, 1, size, file) == size && fflush(file) == 0;
}

static bool overwrite(FILE *file, long offset, const char *bytes, size_t size)
{
    clearerr(file);
    return fseek(file, offset, SEEK_SET) == 0
        && fwrite(bytes, 1, size, file) == size && fflush(file) == 0;
}

static bool read_log_count(FILE *file, char count[2], unsigned *usable)
{
    if (fread(count, 1, 2, file) != 2 || fseek(file, 0, SEEK_END) != 0)
        return false;
    long end = ftell(file);
    if (end < 2)
        return false;
    long rows = (end - 2) / PIT417_LOG_RECORD_SIZE;
    unsigned advertised = read_le16(count);
    if (advertised > INT16_MAX)
        return false;
    *usable = rows < advertised ? (unsigned)rows : advertised;
    return true;
}

bool pit417_read_log(bool multiline, bool today, unsigned first, bool lookahead,
    struct pit417_log_page *page)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return false;
    memcpy(page->date, header.bytes + (today ? PIT417_HEADER_CURRENT_LOG : PIT417_HEADER_PREVIOUS_LOG),
        sizeof page->date);
    page->count = page->total = 0;
    long length = multiline ? 2 : 0;
    FILE *file = pit417_open_locked(today ? "TODAY.LOG" : "YESTR.LOG", "rb", multiline, 0, length);
    bool result = !file && errno == ENOENT;
    if (file) {
        char count[2];
        if (read_log_count(file, count, &page->total) && first < page->total
            && fseek(file, 2 + (long)first * PIT417_LOG_RECORD_SIZE, SEEK_SET) == 0) {
            unsigned rows = page->total - first;
            unsigned limit = PIT417_LOG_PAGE_ROWS + (lookahead ? 1 : 0);
            if (rows > limit)
                rows = limit;
            page->count = (unsigned)fread(page->lines, PIT417_LOG_RECORD_SIZE, rows, file);
        }
        result = true;
        pit417_close_locked(file, 0, length);
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static uint32_t log_date(const char *date)
{
    return 10000UL * read_le16(date + 2) + 100UL * (uint8_t)date[0] + (uint8_t)date[1];
}

static int log_exists(const char *path)
{
    struct stat status;
    if (stat(path, &status) == 0)
        return S_ISREG(status.st_mode) ? 1 : -1;
    return errno == ENOENT ? 0 : -1;
}

static bool create_empty_log(const char *path)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, S_IREAD | S_IWRITE);
    if (fd < 0)
        return false;
    bool result = write(fd, "\0", 2) == 2;
    if (close(fd) != 0)
        result = false;
    if (!result)
        unlink(path);
    return result;
}

/* The header interlock protects the date and both log names for the entire rotation. */
static bool rotate_log(FILE *guard, const struct pit417_header *header, const char date[4])
{
    char today[PIT417_PATH_SIZE], previous[PIT417_PATH_SIZE];
    char staged[PIT417_PATH_SIZE], backup[PIT417_PATH_SIZE];
    if (!pit417_path(today, NULL, "TODAY.LOG", true) || !pit417_path(previous, NULL, "YESTR.LOG", true)
        || !pit417_path(staged, NULL, "TODAY.NEW", true) || !pit417_path(backup, NULL, "YESTR.BAK", true))
        return false;
    int had_today = log_exists(today), had_previous = log_exists(previous);
    if (had_today < 0 || had_previous < 0 || log_exists(backup) != 0 || !create_empty_log(staged))
        return false;

    bool backed_up = had_previous && rename(previous, backup) == 0;
    if (had_previous && !backed_up) {
        unlink(staged);
        return false;
    }
    bool rolled_today = had_today && rename(today, previous) == 0;
    bool created_previous = !had_today && create_empty_log(previous);
    bool reset_today = (rolled_today || created_previous) && rename(staged, today) == 0;
    if (reset_today) {
        struct pit417_header updated = *header;
        memcpy(updated.bytes + PIT417_HEADER_PREVIOUS_LOG, header->bytes + PIT417_HEADER_CURRENT_LOG, 4);
        memcpy(updated.bytes + PIT417_HEADER_CURRENT_LOG, date, 4);
        pit417_checksum_record(updated.bytes, sizeof updated.bytes);
        if (overwrite(guard, 0, updated.bytes, sizeof updated.bytes)) {
            if (backed_up)
                unlink(backup);
            return true;
        }
        overwrite(guard, 0, header->bytes, sizeof header->bytes);
        unlink(today);
    }
    if (rolled_today && rename(previous, today) != 0)
        return false;
    if (created_previous)
        unlink(previous);
    if (backed_up)
        rename(backup, previous);
    unlink(staged);
    return false;
}

bool pit417_append_log(bool multiline, const struct tm *when, const char *text, uint8_t color)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return false;
    char date[4];
    date[0] = when->tm_mon + 1;
    date[1] = when->tm_mday;
    write_le16(date + 2, when->tm_year + 1900);
    const char *current = header.bytes + PIT417_HEADER_CURRENT_LOG;
    bool result = false;
    if (log_date(date) > log_date(current) && !rotate_log(guard, &header, date))
        goto done;

    long length = multiline ? 2 : 0;
    FILE *file = pit417_open_locked("TODAY.LOG", "r+b", multiline, 0, length);
    if (!file && errno == ENOENT) {
        char path[PIT417_PATH_SIZE];
        if (pit417_path(path, NULL, "TODAY.LOG", true) && create_empty_log(path))
            file = pit417_open_locked("TODAY.LOG", "r+b", multiline, 0, length);
    }
    if (file) {
        char original[2];
        unsigned usable;
        if (setvbuf(file, NULL, _IONBF, 0) == 0 && read_log_count(file, original, &usable)) {
            if (usable == INT16_MAX) {
                result = true;
            } else {
                char row[PIT417_LOG_RECORD_SIZE] = {0}, count[2];
                if (usable != read_le16(original)) {
                    write_le16(count, usable);
                    if (!overwrite(file, 0, count, sizeof count)) {
                        overwrite(file, 0, original, sizeof original);
                        pit417_close_locked(file, 0, length);
                        goto done;
                    }
                    memcpy(original, count, sizeof original);
                }
                snprintf(row, PIT417_LOG_TEXT_SIZE, "%s", text);
                row[PIT417_LOG_TEXT_SIZE] = (char)color;
                write_le16(count, usable + 1);
                if (overwrite(file, 2 + (long)usable * PIT417_LOG_RECORD_SIZE, row, sizeof row)) {
                    result = overwrite(file, 0, count, sizeof count);
                    if (!result)
                        overwrite(file, 0, original, sizeof original);
                }
            }
        }
        pit417_close_locked(file, 0, length);
    }
done:
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static bool ranks_before(const char *score_and_wins, const char *other)
{
    int32_t score = (int32_t)read_le32(score_and_wins);
    int32_t other_score = (int32_t)read_le32(other);
    return score > other_score || (score == other_score
        && (int32_t)read_le32(score_and_wins + 4) > (int32_t)read_le32(other + 4));
}

static bool read_immortals(FILE *file, struct pit417_immortals *table)
{
    return fread(table->bytes, 1, sizeof table->bytes, file) == sizeof table->bytes
        && fgetc(file) == EOF && !ferror(file)
        && read_le16(table->bytes) <= PIT417_IMMORTAL_CAPACITY;
}

bool pit417_read_immortals(bool multiline, struct pit417_immortals *table)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return false;
    long lock_size = multiline ? 2 : 0;
    FILE *file = pit417_open_locked("IMMORTAL.DAT", "rb", multiline, 0, lock_size);
    bool result = false;
    if (file) {
        result = read_immortals(file, table);
        pit417_close_locked(file, 0, lock_size);
    } else if (errno == ENOENT) {
        memset(table, 0, sizeof *table);
        result = true;
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static bool insert_immortal(struct pit417_immortals *table, const struct pit417_profile *earned)
{
    const char *player = earned->bytes;
    unsigned count = read_le16(table->bytes);
    unsigned pos = 0;
    char *row = table->bytes + 2;
    for (; pos < count; ++pos, row += PIT417_IMMORTAL_ROW_SIZE) {
        if (ranks_before(player + PIT417_PROFILE_SCORE, row + 36))
            break;
    }
    if (pos == PIT417_IMMORTAL_CAPACITY)
        return false;
    unsigned end = count == PIT417_IMMORTAL_CAPACITY ? count - 1 : count;
    if (end > pos)
        memmove(row + PIT417_IMMORTAL_ROW_SIZE, row, (end - pos) * PIT417_IMMORTAL_ROW_SIZE);
    memcpy(row, player + PIT417_PROFILE_ALIAS, PIT417_PLAYER_NAME_SIZE);
    memcpy(row + 36, player + PIT417_PROFILE_SCORE, 12);
    write_le16(table->bytes, end + 1);
    return true;
}

/* Called under the player header lock, after staging the profile and ordinary rank updates. */
static bool save_immortal(bool multiline, const struct pit417_profile *earned)
{
    struct pit417_immortals original = {0};
    struct pit417_immortals updated;
    long lock_size = multiline ? 2 : 0;
    FILE *file = pit417_open_locked("IMMORTAL.DAT", "r+b", multiline, 0, lock_size);
    if (file) {
        bool result = false;
        if (setvbuf(file, NULL, _IONBF, 0) == 0 && read_immortals(file, &original)) {
            updated = original;
            if (!insert_immortal(&updated, earned)) {
                result = true;
            } else {
                result = overwrite(file, 0, updated.bytes, sizeof updated.bytes);
                if (!result)
                    overwrite(file, 0, original.bytes, sizeof original.bytes);
            }
        }
        pit417_close_locked(file, 0, lock_size);
        return result;
    }
    if (errno != ENOENT)
        return false;
    char path[PIT417_PATH_SIZE];
    if (!pit417_path(path, NULL, "IMMORTAL.DAT", true))
        return false;
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, S_IREAD | S_IWRITE);
    if (fd < 0)
        return false;
    insert_immortal(&original, earned);
    bool written = write(fd, original.bytes, sizeof original.bytes) == sizeof original.bytes;
    if (close(fd) != 0)
        written = false;
    if (!written)
        unlink(path);
    return written;
}

static bool battle_path(char path[PIT417_PATH_SIZE], unsigned number, const char *ext, bool create)
{
    char name[13];
    snprintf(name, sizeof name, "BTL%04u.%s", number, ext);
    return pit417_path(path, "BATTLE", name, create);
}

static enum pit417_player_result read_battle_file(bool multiline, unsigned number,
    struct pit417_battle_save *battle)
{
    char path[PIT417_PATH_SIZE];
    if (!battle_path(path, number, "PIT", false))
        return errno == ENOENT ? PIT417_PLAYER_NOT_FOUND : PIT417_PLAYER_ERROR;
#ifdef __DOS__
    FILE *file = _fsopen(path, "rb", multiline ? SH_DENYNO : SH_COMPAT);
    if (!file && errno == ENOENT && battle_path(path, number, "PBB", false))
        file = _fsopen(path, "rb", multiline ? SH_DENYNO : SH_COMPAT);
#else
    (void)multiline;
    FILE *file = fopen(path, "rb");
#endif
    if (!file)
        return errno == ENOENT ? PIT417_PLAYER_NOT_FOUND : PIT417_PLAYER_ERROR;
    bool read = fread(battle->actors, 1, sizeof battle->actors, file) == sizeof battle->actors
        && fread(battle->player, 1, sizeof battle->player, file) == sizeof battle->player
        && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && read ? PIT417_PLAYER_OK : PIT417_PLAYER_ERROR;
}

static bool match_online_profile(const struct pit417_profile *previous, struct pit417_profile *updated,
    const struct pit417_profile *on_disk);

enum pit417_player_result pit417_read_battle(bool multiline, const struct pit417_profile *previous,
    struct pit417_battle_save *battle)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    unsigned number = read_le16(previous->bytes + PIT417_PROFILE_NUMBER);
    if (number > 0 && number <= read_le16(header.bytes + PIT417_HEADER_PLAYERS)) {
        FILE *players = open_profile_reader(multiline);
        struct pit417_profile on_disk;
        if (players) {
            if (read_shared_profile(players, number, multiline, &on_disk)) {
                if (memcmp(previous->bytes, on_disk.bytes, sizeof on_disk.bytes) == 0
                    || (multiline && match_online_profile(previous, NULL, &on_disk)))
                    result = read_battle_file(multiline, number, battle);
                else
                    result = PIT417_PLAYER_CHANGED;
            }
            fclose(players);
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static bool publish_battle(unsigned number, const struct pit417_battle_save *battle)
{
    char folder[PIT417_PATH_SIZE], temp[PIT417_PATH_SIZE], path[PIT417_PATH_SIZE];
    if (!pit417_path(folder, NULL, "BATTLE", true))
        return false;
    MKDIR(folder);
    if (!battle_path(temp, number, "PBT", true) || !battle_path(path, number, "PIT", true))
        return false;
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, S_IREAD | S_IWRITE);
    if (fd < 0)
        return false;
    bool written = write(fd, battle->actors, sizeof battle->actors) == sizeof battle->actors
        && write(fd, battle->player, sizeof battle->player) == sizeof battle->player;
    if (close(fd) != 0)
        written = false;
    if (written) {
#ifdef _WIN32
        written = MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#elif defined(__DOS__)
        struct stat status;
        if (stat(path, &status) != 0) {
            written = errno == ENOENT && rename(temp, path) == 0;
        } else {
            char backup[PIT417_PATH_SIZE];
            written = S_ISREG(status.st_mode) && battle_path(backup, number, "PBB", true)
                && rename(path, backup) == 0;
            if (written) {
                written = rename(temp, path) == 0;
                if (written)
                    remove(backup);
                else
                    rename(backup, path);
            }
        }
#else
        written = rename(temp, path) == 0;
#endif
    }
    if (!written)
        remove(temp);
    return written;
}

static void discard_battle(unsigned number)
{
    char path[PIT417_PATH_SIZE];
    if (battle_path(path, number, "PIT", false))
        unlink(path);
#ifdef __DOS__
    if (battle_path(path, number, "PBB", false))
        unlink(path);
#endif
}

enum rank_update { KEEP_RANK, PROFILE_RANK, ONLINE_RANK, OFFLINE_RANK };

/* Update one row while preserving the order and status of the other players. */
static bool update_rank(char *rows, size_t size, const struct pit417_profile *profile, enum rank_update status)
{
    unsigned number = read_le16(profile->bytes + PIT417_PROFILE_NUMBER);
    char *end = rows + size, *old = NULL;
    for (char *row = rows + 2; row < end; row += PIT417_RANK_SIZE) {
        if (read_le16(row) == number) {
            if (old)
                return false;
            old = row;
        }
    }
    if (!old)
        return false;
    char entry[PIT417_RANK_SIZE];
    memcpy(entry, old, sizeof entry);
    memcpy(entry + 2, profile->bytes + PIT417_PROFILE_SCORE, 12);
    if (status == ONLINE_RANK)
        entry[14] = 4;
    else if (status == OFFLINE_RANK || (status == PROFILE_RANK && entry[14] != 4))
        entry[14] = profile->bytes[PIT417_PROFILE_STATE];
    end -= sizeof entry;
    memmove(old, old + sizeof entry, end - old);
    char *pos = rows + 2;
    while (pos < end && !ranks_before(entry + 2, pos + 2))
        pos += sizeof entry;
    memmove(pos + sizeof entry, pos, end - pos);
    memcpy(pos, entry, sizeof entry);
    return true;
}

static bool rank_changed(const struct pit417_profile *previous, const struct pit417_profile *updated)
{
    return previous->bytes[PIT417_PROFILE_STATE] != updated->bytes[PIT417_PROFILE_STATE]
        || memcmp(previous->bytes + PIT417_PROFILE_SCORE, updated->bytes + PIT417_PROFILE_SCORE, 12) != 0;
}

static enum pit417_player_result save_ranked_profile(FILE *players, long offset, unsigned count,
    const struct pit417_profile *previous, const struct pit417_profile *profile, bool multiline,
    enum rank_update status, const struct pit417_battle_save *battle, const struct pit417_profile *earned)
{
    long rank_size;
    FILE *rank = open_table("RANK.DAT", PIT417_RANK_SIZE, count, 2, &rank_size, multiline);
    if (!rank)
        return PIT417_PLAYER_ERROR;
    size_t size = (size_t)rank_size;
    char *original = malloc(2 * size);
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    if (!original || fseek(rank, 0, SEEK_SET) != 0 || fread(original, 1, size, rank) != size)
        goto done;

    char *updated = original + size;
    unsigned number = read_le16(profile->bytes + PIT417_PROFILE_NUMBER);
    memcpy(updated, original, size);
    if (!update_rank(updated, size, profile, status))
        goto done;
    write_le16(updated, read_le16(original) + 1);

    if (overwrite(players, offset, profile->bytes, sizeof profile->bytes)) {
        if (overwrite(rank, 0, updated, size)) {
            if (earned)
                result = save_immortal(multiline, earned) ? PIT417_PLAYER_OK : PIT417_PLAYER_ERROR;
            else if (!battle || publish_battle(number, battle))
                result = PIT417_PLAYER_OK;
            else
                result = PIT417_PLAYER_BATTLE_ERROR;
        }
        if (result != PIT417_PLAYER_OK && !overwrite(rank, 0, original, size))
            result = PIT417_PLAYER_ERROR;
    }
    if (result != PIT417_PLAYER_OK && !overwrite(players, offset, previous->bytes, sizeof previous->bytes))
        result = PIT417_PLAYER_ERROR;

done:
    free(original);
    pit417_close_locked(rank, 0, multiline ? 2 : 0);
    return result;
}

/* An offline defender can receive new contracts while its fight is in progress. */
static bool match_profile(const struct pit417_profile *previous, struct pit417_profile *updated,
    const struct pit417_profile *on_disk)
{
    if (memcmp(previous->bytes, on_disk->bytes, sizeof on_disk->bytes) == 0)
        return true;
    const size_t start = PIT417_PROFILE_ASSASSINS;
    const size_t end = start + PIT417_ASSASSIN_TYPES;
    if (previous->bytes[PIT417_PROFILE_STATE] != 3
        || updated->bytes[PIT417_PROFILE_STATE] == 3
        || memcmp(previous->bytes + start, updated->bytes + start, PIT417_ASSASSIN_TYPES) != 0
        || memcmp(previous->bytes, on_disk->bytes, start) != 0
        || memcmp(previous->bytes + end, on_disk->bytes + end, PIT417_PROFILE_SIZE - 2 - end) != 0)
        return false;
    memcpy(updated->bytes + start, on_disk->bytes + start, PIT417_ASSASSIN_TYPES);
    return true;
}

/* A page can reach a living caller, or a taunt can arrive while the defeated player signs in. */
static bool match_online_profile(const struct pit417_profile *previous, struct pit417_profile *updated,
    const struct pit417_profile *on_disk)
{
    if (memcmp(previous->bytes, on_disk->bytes, sizeof on_disk->bytes) == 0)
        return true;
    const size_t start = previous->bytes[PIT417_PROFILE_STATE] == 0 ? PIT417_PROFILE_TAUNT : PIT417_PROFILE_KILLER;
    const size_t end = PIT417_PROFILE_TAUNT + PIT417_PLAYER_NAME_SIZE;
    const size_t length = end - start;
    if (previous->bytes[PIT417_PROFILE_STATE] == 3
        || (updated && memcmp(previous->bytes + start, updated->bytes + start, length) != 0)
        || memcmp(previous->bytes, on_disk->bytes, start) != 0
        || memcmp(previous->bytes + end, on_disk->bytes + end, PIT417_PROFILE_SIZE - 2 - end) != 0)
        return false;
    if (updated)
        memcpy(updated->bytes + start, on_disk->bytes + start, length);
    return true;
}

/* Validate both snapshots and publish their changes under the same header lock. */
enum pit417_player_result pit417_save_pair(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *player, const struct pit417_profile *previous_rival, struct pit417_profile *rival,
    const uint16_t *rank_revision)
{
    unsigned number = read_le16(previous->bytes + PIT417_PROFILE_NUMBER);
    unsigned rival_number = read_le16(previous_rival->bytes + PIT417_PROFILE_NUMBER);
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;

    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    long offset = (number - 1L) * PIT417_PROFILE_SIZE;
    long rival_offset = (rival_number - 1L) * PIT417_PROFILE_SIZE;
    long length = multiline ? PIT417_PROFILE_SIZE : 0, rank_length = multiline ? 2 : 0;
    FILE *players = NULL, *rank = NULL;
    char *original = NULL;
    bool rival_locked = false;
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    if (!number || number > count || !rival_number || rival_number > count || number == rival_number
        || number != read_le16(player->bytes + PIT417_PROFILE_NUMBER)
        || rival_number != read_le16(rival->bytes + PIT417_PROFILE_NUMBER))
        goto done;
    players = pit417_open_locked("PLAYER.DAT", "r+b", multiline, offset, length);
    if (!players || setvbuf(players, NULL, _IONBF, 0) != 0 || !lock_range(players, rival_offset, length))
        goto done;
    rival_locked = true;
    struct pit417_profile on_disk, rival_on_disk;
    if (!pit417_read_profile(players, number, &on_disk) || !pit417_read_profile(players, rival_number, &rival_on_disk))
        goto done;
    if (!(multiline ? match_online_profile(previous, player, &on_disk)
                    : memcmp(previous->bytes, on_disk.bytes, sizeof on_disk.bytes) == 0)
        || !match_profile(previous_rival, rival, &rival_on_disk)) {
        result = PIT417_PLAYER_CHANGED;
        goto done;
    }

    bool player_rank_changed = rank_changed(previous, player), rival_rank_changed = rank_changed(previous_rival, rival);
    bool ranked = player_rank_changed || rival_rank_changed;
    long rank_size = 0;
    size_t size = 0;
    char *updated = NULL;
    if (ranked || rank_revision) {
        rank = open_table("RANK.DAT", PIT417_RANK_SIZE, count, 2, &rank_size, multiline);
        if (!rank)
            goto done;
    }
    if (rank_revision) {
        char revision[2];
        if (fseek(rank, 0, SEEK_SET) != 0 || fread(revision, 1, sizeof revision, rank) != sizeof revision)
            goto done;
        if (*rank_revision != read_le16(revision)) {
            result = PIT417_PLAYER_CHANGED;
            goto done;
        }
    }
    if (ranked) {
        size = (size_t)rank_size;
        original = malloc(2 * size);
        if (!original || fseek(rank, 0, SEEK_SET) != 0 || fread(original, 1, size, rank) != size)
            goto done;
        updated = original + size;
        memcpy(updated, original, size);
        if ((player_rank_changed && !update_rank(updated, size, player,
                previous->bytes[PIT417_PROFILE_STATE] != player->bytes[PIT417_PROFILE_STATE] ? PROFILE_RANK : KEEP_RANK))
            || (rival_rank_changed && !update_rank(updated, size, rival,
                previous_rival->bytes[PIT417_PROFILE_STATE] != rival->bytes[PIT417_PROFILE_STATE] ? PROFILE_RANK : KEEP_RANK)))
            goto done;
        write_le16(updated, read_le16(original) + 1);
    }

    pit417_checksum_record(player->bytes, sizeof player->bytes);
    pit417_checksum_record(rival->bytes, sizeof rival->bytes);
    if (overwrite(players, offset, player->bytes, sizeof player->bytes)
        && overwrite(players, rival_offset, rival->bytes, sizeof rival->bytes)) {
        if (!ranked || overwrite(rank, 0, updated, size)) {
            result = PIT417_PLAYER_OK;
            goto done;
        }
        overwrite(rank, 0, original, size);
    }
    overwrite(players, offset, on_disk.bytes, sizeof on_disk.bytes);
    overwrite(players, rival_offset, rival_on_disk.bytes, sizeof rival_on_disk.bytes);

done:
    free(original);
    if (rank)
        pit417_close_locked(rank, 0, rank_length);
    if (players) {
        if (rival_locked)
            unlock_range(players, rival_offset, length);
        pit417_close_locked(players, offset, length);
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

enum pit417_player_result pit417_create_player(bool multiline, struct pit417_profile *profile)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;

    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    long list_size, data_size, rank_size, profile_lock = 0;
    long table_lock = multiline ? 2 : 0;
    FILE *list = NULL, *data = NULL, *rank = NULL;

    if (count >= INT16_MAX)
        goto done;
    list = open_table("PLAYER.LST", PIT417_PLAYER_INDEX_SIZE, count, 2, &list_size, multiline);
    data = open_table("PLAYER.DAT", PIT417_PROFILE_SIZE, count, 0, &data_size, multiline);
    rank = open_table("RANK.DAT", PIT417_RANK_SIZE, count, 2, &rank_size, multiline);
    if (!list || !data || !rank)
        goto done;

    if (count > 0) {
        unsigned current;
        const char *login = profile->bytes + PIT417_PROFILE_LOGIN;
        result = find_index(list, login, count, &current);
        if (result == PIT417_PLAYER_OK) {
            result = PIT417_PLAYER_CHANGED;
            goto done;
        }
        if (result != PIT417_PLAYER_NOT_FOUND)
            goto done;
        result = check_alias(data, count, 0, profile->bytes + PIT417_PROFILE_ALIAS, multiline, true);
        if (result != PIT417_PLAYER_OK)
            goto done;
        result = PIT417_PLAYER_ERROR;
    }

    if (multiline) {
        if (!lock_range(data, data_size, PIT417_PROFILE_SIZE))
            goto done;
        profile_lock = PIT417_PROFILE_SIZE;
    }

    char rank_revision[2] = {0};
    if (rank_size > 0 && (fseek(rank, 0, SEEK_SET) != 0
        || fread(rank_revision, 1, sizeof rank_revision, rank) != sizeof rank_revision))
        goto done;
    char rank_updated[2];
    write_le16(rank_updated, read_le16(rank_revision) + 1);

    char list_record[PIT417_PLAYER_INDEX_SIZE] = {0};
    char rank_record[PIT417_RANK_SIZE] = {0};
    unsigned number = count + 1;
    write_le16(profile->bytes + PIT417_PROFILE_NUMBER, number);
    pit417_checksum_record(profile->bytes, sizeof profile->bytes);
    memcpy(list_record, profile->bytes + PIT417_PROFILE_LOGIN, PIT417_PLAYER_NAME_SIZE);
    write_le16(list_record + PIT417_PLAYER_NAME_SIZE, number);
    write_le16(rank_record, number);
    memcpy(rank_record + 2, profile->bytes + PIT417_PROFILE_SCORE, 12);
    rank_record[14] = 1;  /* Active and offline. */

    struct pit417_header updated = header;
    write_le16(updated.bytes + PIT417_HEADER_PLAYERS, number);
    write_le16(updated.bytes + PIT417_HEADER_REVISION,
        read_le16(header.bytes + PIT417_HEADER_REVISION) + 1);
    pit417_checksum_record(updated.bytes, sizeof updated.bytes);

    if (append(data, data_size, profile->bytes, sizeof profile->bytes, false)
        && append(list, list_size, list_record, sizeof list_record, list_size == 0)
        && append(rank, rank_size, rank_record, sizeof rank_record, rank_size == 0)
        && overwrite(rank, 0, rank_updated, sizeof rank_updated)) {
        if (overwrite(guard, 0, updated.bytes, sizeof updated.bytes)) {
            result = PIT417_PLAYER_OK;
            goto done;
        }
        overwrite(guard, 0, header.bytes, sizeof header.bytes);
    }
    if (rank_size > 0)
        overwrite(rank, 0, rank_revision, sizeof rank_revision);
    chsize(fileno(data), data_size);
    chsize(fileno(list), list_size);
    chsize(fileno(rank), rank_size);

done:
    if (rank)
        pit417_close_locked(rank, 0, table_lock);
    if (data)
        pit417_close_locked(data, data_size, profile_lock);
    if (list)
        pit417_close_locked(list, 0, table_lock);
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

static enum pit417_player_result save_player(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *profile, enum rank_update status, const struct pit417_battle_save *battle,
    const struct pit417_profile *earned)
{
    unsigned number = read_le16(previous->bytes + PIT417_PROFILE_NUMBER);
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;

    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    if (number > 0 && number <= count
        && read_le16(profile->bytes + PIT417_PROFILE_NUMBER) == number) {
        long offset = (number - 1L) * PIT417_PROFILE_SIZE;
        long length = multiline ? PIT417_PROFILE_SIZE : 0;
        FILE *file = pit417_open_locked("PLAYER.DAT", "r+b", multiline, offset, length);
        if (file) {
            struct pit417_profile on_disk;
            if (setvbuf(file, NULL, _IONBF, 0) == 0 && pit417_read_profile(file, number, &on_disk)) {
                if (!match_profile(previous, profile, &on_disk)
                    && !(multiline && match_online_profile(previous, profile, &on_disk))) {
                    result = PIT417_PLAYER_CHANGED;
                } else {
                    const char *alias = profile->bytes + PIT417_PROFILE_ALIAS;
                    result = PIT417_PLAYER_OK;
                    if (!fixed_equal(previous->bytes + PIT417_PROFILE_ALIAS, alias))
                        result = check_alias(file, count, number, alias, multiline, true);
                    if (result == PIT417_PLAYER_OK) {
                        pit417_checksum_record(profile->bytes, sizeof profile->bytes);
                        bool status_changed = previous->bytes[PIT417_PROFILE_STATE]
                            != profile->bytes[PIT417_PROFILE_STATE];
                        if (status == KEEP_RANK && status_changed)
                            status = multiline ? PROFILE_RANK : OFFLINE_RANK;
                        if (earned || status != KEEP_RANK || memcmp(previous->bytes + PIT417_PROFILE_SCORE,
                            profile->bytes + PIT417_PROFILE_SCORE, 12) != 0) {
                            result = save_ranked_profile(file, offset, count, &on_disk, profile,
                                multiline, status, battle, earned);
                        } else if (!overwrite(file, offset, profile->bytes, sizeof profile->bytes)) {
                            overwrite(file, offset, on_disk.bytes, sizeof on_disk.bytes);
                            result = PIT417_PLAYER_ERROR;
                        }
                        if (result == PIT417_PLAYER_OK && status_changed
                            && previous->bytes[PIT417_PROFILE_STATE] == 2)
                            discard_battle(number);
                    }
                }
            }
            pit417_close_locked(file, offset, length);
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

enum pit417_player_result pit417_save_player(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *profile)
{
    return save_player(multiline, previous, profile, KEEP_RANK, NULL, NULL);
}

enum pit417_player_result pit417_arrive_player(const struct pit417_profile *previous,
    struct pit417_profile *profile, unsigned node)
{
    write_le16(profile->bytes + PIT417_PROFILE_NODE, node);
    return save_player(true, previous, profile, ONLINE_RANK, NULL, NULL);
}

enum pit417_player_result pit417_store_page(unsigned recipient, unsigned sender, const char *message)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, true);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    if (recipient && recipient <= read_le16(header.bytes + PIT417_HEADER_PLAYERS)) {
        long offset = (recipient - 1L) * PIT417_PROFILE_SIZE;
        FILE *file = pit417_open_locked("PLAYER.DAT", "r+b", true, offset, PIT417_PROFILE_SIZE);
        if (file) {
            struct pit417_profile original;
            if (setvbuf(file, NULL, _IONBF, 0) == 0 && pit417_read_profile(file, recipient, &original)) {
                if (original.bytes[PIT417_PROFILE_STATE] == 0 || original.bytes[PIT417_PROFILE_STATE] == 3) {
                    result = PIT417_PLAYER_CHANGED;
                } else {
                    struct pit417_profile updated = original;
                    write_le16(updated.bytes + PIT417_PROFILE_KILLER, sender);
                    memset(updated.bytes + PIT417_PROFILE_TAUNT, 0, PIT417_PLAYER_NAME_SIZE);
                    snprintf(updated.bytes + PIT417_PROFILE_TAUNT, PIT417_PLAYER_NAME_SIZE, "%.35s", message);
                    pit417_checksum_record(updated.bytes, sizeof updated.bytes);
                    if (overwrite(file, offset, updated.bytes, sizeof updated.bytes))
                        result = PIT417_PLAYER_OK;
                    else
                        overwrite(file, offset, original.bytes, sizeof original.bytes);
                }
            }
            pit417_close_locked(file, offset, PIT417_PROFILE_SIZE);
        }
    }
    pit417_close_locked(guard, 0, header_lock_size(true));
    return result;
}

enum pit417_player_result pit417_depart_player(bool multiline, const struct pit417_profile *previous,
    struct pit417_profile *profile, const struct pit417_battle_save *battle)
{
    write_le16(profile->bytes + PIT417_PROFILE_NODE, 0);
    return save_player(multiline, previous, profile, OFFLINE_RANK, battle, NULL);
}

enum pit417_player_result pit417_promote_player(bool multiline, const struct pit417_profile *previous,
    const struct pit417_profile *earned, struct pit417_profile *reset)
{
    return save_player(multiline, previous, reset, KEEP_RANK, NULL, earned);
}

bool pit417_read_roster(bool multiline, struct pit417_player_roster *roster)
{
    memset(roster, 0, sizeof *roster);
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return false;
    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    roster->revision = read_le16(header.bytes + PIT417_HEADER_REVISION);
    bool ok = count == 0;
    if (count) {
        long size, lock = multiline ? 2 : 0;
        FILE *list = open_table("PLAYER.LST", PIT417_PLAYER_INDEX_SIZE, count, 2, &size, multiline);
        FILE *data = open_profile_reader(multiline);
        roster->entries = calloc(count, sizeof *roster->entries);
        ok = list && data && roster->entries && fseek(list, 2, SEEK_SET) == 0;
        for (unsigned i = 0; ok && i < count; ++i) {
            char row[PIT417_PLAYER_INDEX_SIZE];
            ok = fread(row, 1, sizeof row, list) == sizeof row;
            if (ok) {
                unsigned number = read_le16(row + PIT417_PLAYER_NAME_SIZE);
                ok = number > 0 && number <= count && !roster->entries[number - 1].number;
                if (ok) {
                    struct pit417_player_entry *entry = &roster->entries[number - 1];
                    entry->number = number;
                    memcpy(entry->login, row, PIT417_PLAYER_NAME_SIZE);
                    entry->valid = read_shared_profile(data, number, multiline, &entry->profile)
                        && fixed_equal(entry->profile.bytes + PIT417_PROFILE_LOGIN, entry->login);
                }
            }
        }
        if (data)
            fclose(data);
        if (list)
            pit417_close_locked(list, 0, lock);
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    if (ok)
        roster->count = count;
    else {
        free(roster->entries);
        roster->entries = NULL;
    }
    return ok;
}

static bool find_login_row(FILE *list, unsigned count, unsigned number,
    const char *login, const char *new_login, long *offset, char row[PIT417_PLAYER_INDEX_SIZE])
{
    *offset = -1;
    if (fseek(list, 2, SEEK_SET) != 0)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        char candidate[PIT417_PLAYER_INDEX_SIZE];
        if (fread(candidate, 1, sizeof candidate, list) != sizeof candidate)
            return false;
        if (read_le16(candidate + PIT417_PLAYER_NAME_SIZE) == number) {
            if (*offset >= 0 || !fixed_equal(candidate, login))
                return false;
            *offset = 2 + i * (long)sizeof candidate;
            memcpy(row, candidate, sizeof candidate);
        } else if (fixed_equal(candidate, new_login))
            return false;
    }
    return *offset >= 0;
}

enum pit417_player_result pit417_edit_player(bool multiline,
    const struct pit417_profile *previous, struct pit417_profile *profile)
{
    unsigned number = read_le16(previous->bytes + PIT417_PROFILE_NUMBER);
    if (!number || read_le16(profile->bytes + PIT417_PROFILE_NUMBER) != number
        || !profile->bytes[PIT417_PROFILE_LOGIN] || !profile->bytes[PIT417_PROFILE_ALIAS]
        || !memchr(profile->bytes + PIT417_PROFILE_LOGIN, 0, PIT417_PLAYER_NAME_SIZE)
        || !memchr(profile->bytes + PIT417_PROFILE_ALIAS, 0, PIT417_PLAYER_NAME_SIZE))
        return PIT417_PLAYER_ERROR;

    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    enum pit417_player_result result = PIT417_PLAYER_CHANGED;
    long offset = (number - 1L) * PIT417_PROFILE_SIZE;
    long profile_lock = multiline ? PIT417_PROFILE_SIZE : 0, list_lock = multiline ? 2 : 0;
    FILE *players = NULL, *list = NULL;
    char original[PIT417_PLAYER_INDEX_SIZE];
    long index_offset = -1;

    if (number > count)
        goto done;
    result = PIT417_PLAYER_ERROR;
    players = pit417_open_locked("PLAYER.DAT", "r+b", multiline, offset, profile_lock);
    struct pit417_profile on_disk;
    if (!players || setvbuf(players, NULL, _IONBF, 0) != 0
        || !pit417_read_profile(players, number, &on_disk))
        goto done;
    if (memcmp(previous->bytes, on_disk.bytes, sizeof on_disk.bytes) != 0) {
        result = PIT417_PLAYER_CHANGED;
        goto done;
    }

    const char *alias = profile->bytes + PIT417_PROFILE_ALIAS;
    if (!fixed_equal(previous->bytes + PIT417_PROFILE_ALIAS, alias)) {
        result = check_alias(players, count, number, alias, multiline, false);
        if (result != PIT417_PLAYER_OK)
            goto done;
    }
    result = PIT417_PLAYER_ERROR;
    const char *login = previous->bytes + PIT417_PROFILE_LOGIN;
    const char *updated_login = profile->bytes + PIT417_PROFILE_LOGIN;
    if (memcmp(login, updated_login, PIT417_PLAYER_NAME_SIZE) != 0) {
        long size;
        list = open_table("PLAYER.LST", PIT417_PLAYER_INDEX_SIZE, count, 2, &size, multiline);
        if (!list || !find_login_row(list, count, number, login, updated_login, &index_offset, original))
            goto done;
        char updated[PIT417_PLAYER_INDEX_SIZE];
        memcpy(updated, updated_login, PIT417_PLAYER_NAME_SIZE);
        write_le16(updated + PIT417_PLAYER_NAME_SIZE, number);
        if (!overwrite(list, index_offset, updated, sizeof updated)) {
            overwrite(list, index_offset, original, sizeof original);
            goto done;
        }
    }

    pit417_checksum_record(profile->bytes, sizeof profile->bytes);
    result = save_ranked_profile(players, offset, count, previous, profile, multiline, OFFLINE_RANK, NULL, NULL);
    if (result != PIT417_PLAYER_OK && index_offset >= 0)
        overwrite(list, index_offset, original, sizeof original);
    if (result == PIT417_PLAYER_OK && previous->bytes[PIT417_PROFILE_STATE] == 2
        && profile->bytes[PIT417_PROFILE_STATE] != 2)
        discard_battle(number);

done:
    if (list)
        pit417_close_locked(list, 0, list_lock);
    if (players)
        pit417_close_locked(players, offset, profile_lock);
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

/* Retain the original inodes and their locks while replacing player tables. */
struct compact_table {
    const char *name;
    size_t row_size, header_size;
    long size;
    FILE *file, *backup;
};

static bool copy_table(FILE *source, FILE *destination, long size)
{
    clearerr(source);
    clearerr(destination);
    if (fseek(source, 0, SEEK_SET) != 0 || fseek(destination, 0, SEEK_SET) != 0)
        return false;
    char bytes[1024];
    while (size > 0) {
        size_t chunk = size > (long)sizeof bytes ? sizeof bytes : (size_t)size;
        if (fread(bytes, 1, chunk, source) != chunk || fwrite(bytes, 1, chunk, destination) != chunk)
            return false;
        size -= (long)chunk;
    }
    return fflush(destination) == 0;
}

static void remap_profile(char row[PIT417_PROFILE_SIZE], const uint16_t *slots,
    unsigned count, unsigned target)
{
    unsigned killer = read_le16(row + PIT417_PROFILE_KILLER);
    unsigned new_killer = killer <= count ? slots[killer] : 0;
    if (target != read_le16(row + PIT417_PROFILE_NUMBER) || killer != new_killer) {
        bool valid = pit417_check_record(row, PIT417_PROFILE_SIZE);
        write_le16(row + PIT417_PROFILE_NUMBER, target);
        write_le16(row + PIT417_PROFILE_KILLER, new_killer);
        pit417_checksum_record(row, PIT417_PROFILE_SIZE);
        if (!valid)
            row[PIT417_PROFILE_SIZE - 2] ^= 1;
    }
}

static bool compact_table(struct compact_table *table, const uint16_t *slots, unsigned count,
    unsigned remaining, unsigned number_offset, bool profiles, bool *seen)
{
    char row[PIT417_PROFILE_SIZE], header[2];
    FILE *source = table->backup, *destination = table->file;
    if (fseek(source, 0, SEEK_SET) != 0 || fseek(destination, 0, SEEK_SET) != 0)
        return false;
    if (table->header_size) {
        if (fread(header, 1, sizeof header, source) != sizeof header)
            return false;
        write_le16(header, read_le16(header) + count - remaining);
        if (fwrite(header, 1, sizeof header, destination) != sizeof header)
            return false;
    }
    memset(seen, 0, (count + 1) * sizeof *seen);
    for (unsigned i = 1; i <= count; ++i) {
        if (fread(row, 1, table->row_size, source) != table->row_size)
            return false;
        unsigned number = profiles ? i : read_le16(row + number_offset);
        if (!number || number > count || seen[number])
            return false;
        seen[number] = true;
        unsigned target = slots[number];
        if (!target)
            continue;
        if (profiles) {
            if (read_le16(row) != number)
                return false;
            remap_profile(row, slots, count, target);
        } else
            write_le16(row + number_offset, target);
        if (fwrite(row, 1, table->row_size, destination) != table->row_size)
            return false;
    }
    return fflush(destination) == 0
        && chsize(fileno(destination), (long)table->header_size + remaining * (long)table->row_size) == 0;
}

struct battle_move {
    char original[PIT417_PATH_SIZE], stage[PIT417_PATH_SIZE], destination[PIT417_PATH_SIZE];
    bool published;
};

static bool stage_battle_moves(struct battle_move **moves, size_t *used,
    const uint16_t *slots, unsigned count)
{
    static const char *const extensions[] = {"PIT", "PBB"};
    size_t capacity = 0;
    for (unsigned number = 1; number <= count; ++number) {
        if (slots[number] == number)
            continue;
        for (size_t i = 0; i < sizeof extensions / sizeof *extensions; ++i) {
            char original[PIT417_PATH_SIZE], name[13];
            struct stat info;
            if (!battle_path(original, number, extensions[i], false) || stat(original, &info) != 0) {
                if (errno == ENOENT)
                    continue;
                return false;
            }
            if (!S_ISREG(info.st_mode))
                return false;
            if (*used == capacity) {
                size_t next = capacity ? capacity * 2 : 8;
                void *buffer = realloc(*moves, next * sizeof **moves);
                if (!buffer)
                    return false;
                *moves = buffer;
                capacity = next;
            }
            struct battle_move *move = &(*moves)[*used];
            strcpy(move->original, original);
            move->published = false;
            move->destination[0] = '\0';
            if (slots[number] && !battle_path(move->destination, slots[number], extensions[i], true))
                return false;
            snprintf(name, sizeof name, "PED%04u.%s", number, extensions[i]);
            if (!pit417_path(move->stage, "BATTLE", name, true) || stat(move->stage, &info) == 0
                || errno != ENOENT || rename(original, move->stage) != 0)
                return false;
            ++*used;
        }
    }
    return true;
}

static bool publish_battle_moves(struct battle_move *moves, size_t count)
{
    for (size_t i = 0; i < count; ++i) {
        struct battle_move *move = &moves[i];
        if (move->destination[0]) {
            struct stat info;
            if (stat(move->destination, &info) == 0 || errno != ENOENT
                || rename(move->stage, move->destination) != 0)
                return false;
            move->published = true;
        }
    }
    return true;
}

static bool finish_battle_moves(struct battle_move *moves, size_t count, bool success)
{
    bool ok = true;
    if (success) {
        for (size_t i = 0; i < count; ++i) {
            if (!moves[i].published && unlink(moves[i].stage) != 0)
                ok = false;
        }
    } else {
        for (size_t i = 0; i < count; ++i) {
            if (moves[i].published && rename(moves[i].destination, moves[i].stage) != 0)
                ok = false;
        }
        for (size_t i = 0; i < count; ++i) {
            if (rename(moves[i].stage, moves[i].original) != 0)
                ok = false;
        }
    }
    return ok;
}

enum pit417_player_result pit417_delete_players(bool multiline,
    const struct pit417_player_roster *roster, const bool *marked)
{
    struct pit417_header header;
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return PIT417_PLAYER_ERROR;
    unsigned count = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    enum pit417_player_result result = PIT417_PLAYER_CHANGED;
    struct compact_table tables[] = {
        {"PLAYER.DAT", PIT417_PROFILE_SIZE, 0, 0, NULL, NULL},
        {"PLAYER.LST", PIT417_PLAYER_INDEX_SIZE, 2, 0, NULL, NULL},
        {"RANK.DAT", PIT417_RANK_SIZE, 2, 0, NULL, NULL}
    };
    uint16_t *slots = NULL;
    bool *seen = NULL;
    struct battle_move *moves = NULL;
    size_t move_count = 0;
    long profile_lock = 0;

    if (count != roster->count || read_le16(header.bytes + PIT417_HEADER_REVISION) != roster->revision)
        goto done;
    result = PIT417_PLAYER_ERROR;
    slots = calloc(count + 1, sizeof *slots);
    seen = calloc(count + 1, sizeof *seen);
    if (!slots || !seen)
        goto done;
    unsigned remaining = 0;
    for (unsigned i = 1; i <= count; ++i) {
        if (!marked[i])
            slots[i] = ++remaining;
    }
    if (remaining == count) {
        result = PIT417_PLAYER_OK;
        goto done;
    }

    for (size_t i = 0; i < sizeof tables / sizeof *tables; ++i) {
        struct compact_table *table = &tables[i];
        table->file = open_table(table->name, table->row_size, count, table->header_size,
            &table->size, multiline);
        if (!table->file)
            goto done;
        if (!i && multiline) {
            if (!lock_range(table->file, 0, table->size))
                goto done;
            profile_lock = table->size;
        }
        table->backup = tmpfile();
        if (!table->backup || !copy_table(table->file, table->backup, table->size))
            goto done;
    }
    /* The in-memory roster may have been displayed while another editor saved. */
    if (fseek(tables[0].backup, 0, SEEK_SET) != 0)
        goto done;
    for (unsigned i = 1; i <= count; ++i) {
        struct pit417_profile original;
        if (fread(original.bytes, 1, sizeof original.bytes, tables[0].backup) != sizeof original.bytes)
            goto done;
        if (marked[i] && memcmp(original.bytes, roster->entries[i - 1].profile.bytes,
            sizeof original.bytes) != 0) {
            result = PIT417_PLAYER_CHANGED;
            goto done;
        }
    }

    if (!stage_battle_moves(&moves, &move_count, slots, count))
        goto done;

    struct pit417_header updated = header;
    write_le16(updated.bytes + PIT417_HEADER_PLAYERS, remaining);
    write_le16(updated.bytes + PIT417_HEADER_REVISION, roster->revision + count - remaining);
    pit417_checksum_record(updated.bytes, sizeof updated.bytes);
    if (compact_table(&tables[0], slots, count, remaining, 0, true, seen)
        && compact_table(&tables[1], slots, count, remaining, PIT417_PLAYER_NAME_SIZE, false, seen)
        && compact_table(&tables[2], slots, count, remaining, 0, false, seen)
        && publish_battle_moves(moves, move_count)
        && overwrite(guard, 0, updated.bytes, sizeof updated.bytes)) {
        result = PIT417_PLAYER_OK;
    } else {
        for (size_t i = 0; i < sizeof tables / sizeof *tables; ++i) {
            struct compact_table *table = &tables[i];
            copy_table(table->backup, table->file, table->size);
            chsize(fileno(table->file), table->size);
        }
        overwrite(guard, 0, header.bytes, sizeof header.bytes);
    }

done:
    if (!finish_battle_moves(moves, move_count, result == PIT417_PLAYER_OK))
        result = PIT417_PLAYER_BATTLE_ERROR;
    free(moves);
    free(seen);
    free(slots);
    for (size_t i = 0; i < sizeof tables / sizeof *tables; ++i) {
        if (tables[i].backup)
            fclose(tables[i].backup);
        if (tables[i].file)
            pit417_close_locked(tables[i].file, 0, i ? (multiline ? 2 : 0) : profile_lock);
    }
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return result;
}

struct rebuild_file {
    const char *name;
    long row_size, header_size;
    FILE *file, *backup, *output;
    long size, locked;
    bool created, modified;
};

static bool inspect_rebuild_file(struct rebuild_file *table, bool multiline)
{
    table->file = open_player_file(table->name, "r+b", multiline);
    if (!table->file)
        return errno == ENOENT;
    struct stat info;
    if (setvbuf(table->file, NULL, _IONBF, 0) != 0
        || fstat(fileno(table->file), &info) != 0 || !S_ISREG(info.st_mode)
        || fseek(table->file, 0, SEEK_END) != 0)
        return false;
    table->size = ftell(table->file);
    if (table->size < 0 || table->size >= table->header_size + (INT16_MAX + 1L) * table->row_size)
        return false;
    long length = multiline ? (table->header_size ? table->header_size : table->size) : 0;
    if (!lock_range(table->file, 0, length))
        return false;
    table->locked = length;
    table->backup = tmpfile();
    return table->backup && copy_table(table->file, table->backup, table->size);
}

static bool publish_rebuild_file(struct rebuild_file *table, long size)
{
    if (!table->file) {
        char path[PIT417_PATH_SIZE];
        if (!pit417_path(path, NULL, table->name, true))
            return false;
        int fd = open(path, O_RDWR | O_BINARY | O_CREAT | O_EXCL, S_IREAD | S_IWRITE);
        if (fd < 0)
            return false;
        table->created = true;
        table->file = fdopen(fd, "r+b");
        if (!table->file) {
            close(fd);
            return false;
        }
    }
    table->modified = true;
    return copy_table(table->output, table->file, size)
        && chsize(fileno(table->file), size) == 0;
}

static bool finish_rebuild_file(struct rebuild_file *table, bool success)
{
    bool ok = true;
    if (!success && table->modified && !table->created) {
        ok = copy_table(table->backup, table->file, table->size);
        if (chsize(fileno(table->file), table->size) != 0)
            ok = false;
    }
    if (table->file)
        pit417_close_locked(table->file, 0, table->locked);
    if (!success && table->created) {
        char path[PIT417_PATH_SIZE];
        ok = pit417_path(path, NULL, table->name, false) && unlink(path) == 0 && ok;
    }
    if (table->backup)
        fclose(table->backup);
    if (table->output)
        fclose(table->output);
    return ok;
}

static bool rebuild_name_valid(const char name[PIT417_PLAYER_NAME_SIZE])
{
    const char *end = memchr(name, 0, PIT417_PLAYER_NAME_SIZE);
    if (!end || end == name)
        return false;
    for (const char *p = name; p < end; ++p) {
        if ((unsigned char)*p < ' ' || (unsigned char)*p > '~')
            return false;
    }
    return true;
}

static int compare_rebuilt_ranks(const void *a, const void *b)
{
    const char *left = a, *right = b;
    if (ranks_before(left + 2, right + 2))
        return -1;
    if (ranks_before(right + 2, left + 2))
        return 1;
    return (int)read_le16(left) - (int)read_le16(right);
}

const char *pit417_rebuild_players(bool multiline, struct pit417_rebuild_report *report)
{
    enum { PROFILES, NAMES, RANKS, FILE_COUNT };
    struct rebuild_file files[FILE_COUNT] = {
        {.name = "PLAYER.DAT", .row_size = PIT417_PROFILE_SIZE},
        {.name = "PLAYER.LST", .row_size = PIT417_PLAYER_INDEX_SIZE, .header_size = 2},
        {.name = "RANK.DAT", .row_size = PIT417_RANK_SIZE, .header_size = 2}
    };
    struct pit417_header header;
    memset(report, 0, sizeof *report);
    FILE *guard = lock_header(&header, multiline);
    if (!guard)
        return "Cannot open or lock the 4.17 PITDAT.DAT.";

    const char *error = "Cannot read or stage the player files.";
    struct battle_move *moves = NULL;
    size_t move_count = 0;
    uint16_t *slots = NULL;
    char (*ranks)[PIT417_RANK_SIZE] = NULL;
    report->recorded = read_le16(header.bytes + PIT417_HEADER_PLAYERS);
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if (!inspect_rebuild_file(&files[i], multiline))
            goto done;
    }
    if (report->recorded && files[PROFILES].size < PIT417_PROFILE_SIZE) {
        error = "PITDAT lists players but PLAYER.DAT has no complete profile.";
        goto done;
    }
    unsigned count = (unsigned)(files[PROFILES].size / PIT417_PROFILE_SIZE);
    unsigned last_slot = count > report->recorded ? count : report->recorded;
    unsigned indexed = files[NAMES].size >= 2
        ? (unsigned)((files[NAMES].size - 2) / PIT417_PLAYER_INDEX_SIZE) : 0;
    slots = calloc(last_slot + 1, sizeof *slots);
    ranks = malloc((count ? count : 1) * sizeof *ranks);
    if (!slots || !ranks)
        goto done;
    if (count && fseek(files[PROFILES].backup, 0, SEEK_SET) != 0)
        goto done;
    if (indexed && fseek(files[NAMES].backup, 2, SEEK_SET) != 0)
        goto done;

    for (unsigned slot = 1; slot <= count; ++slot) {
        char row[PIT417_PROFILE_SIZE], index[PIT417_PLAYER_INDEX_SIZE] = {0};
        if (fread(row, 1, sizeof row, files[PROFILES].backup) != sizeof row
            || (slot <= indexed && fread(index, 1, sizeof index, files[NAMES].backup) != sizeof index))
            goto done;
        const char *login = row + PIT417_PROFILE_LOGIN;
        struct pit417_rebuild_row *entry = &report->accounts[(slot - 1) % PIT417_REBUILD_ROWS];
        snprintf(entry->login, sizeof entry->login, "%.36s", rebuild_name_valid(index) ? index : login);
        ++report->examined;
        if (!pit417_check_record(row, sizeof row))
            entry->action = PIT417_REBUILD_CHECKSUM;
        else if (!rebuild_name_valid(login) || (rebuild_name_valid(index)
            && strncmp(login, index, PIT417_PLAYER_NAME_SIZE) != 0))
            entry->action = PIT417_REBUILD_NAME;
        else {
            entry->number = slots[slot] = ++report->retained;
            if (read_le16(row) != slot || (slot <= indexed
                && read_le16(index + PIT417_PLAYER_NAME_SIZE) != slot)) {
                entry->action = PIT417_REBUILD_NUMBER;
                ++report->rebuilt;
            }
            report->ranked[(entry->number - 1) % PIT417_REBUILD_ROWS] = *entry;
        }
        if (!slots[slot])
            ++report->deleted;
    }

    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        if ((files[i].file || report->retained > 0) && !(files[i].output = tmpfile()))
            goto done;
    }
    if (files[NAMES].output && fwrite("\0\0", 1, 2, files[NAMES].output) != 2)
        goto done;
    if (count && fseek(files[PROFILES].backup, 0, SEEK_SET) != 0)
        goto done;
    for (unsigned slot = 1; slot <= count; ++slot) {
        char row[PIT417_PROFILE_SIZE], index[PIT417_PLAYER_INDEX_SIZE];
        if (fread(row, 1, sizeof row, files[PROFILES].backup) != sizeof row)
            goto done;
        unsigned number = slots[slot];
        if (!number)
            continue;
        remap_profile(row, slots, last_slot, number);
        if ((uint8_t)row[PIT417_PROFILE_STATE] > 2)
            row[PIT417_PROFILE_STATE] = 1;
        pit417_checksum_record(row, sizeof row);
        memcpy(index, row + PIT417_PROFILE_LOGIN, PIT417_PLAYER_NAME_SIZE);
        write_le16(index + PIT417_PLAYER_NAME_SIZE, number);
        if (fwrite(row, 1, sizeof row, files[PROFILES].output) != sizeof row
            || fwrite(index, 1, sizeof index, files[NAMES].output) != sizeof index)
            goto done;
        char *rank = ranks[number - 1];
        write_le16(rank, number);
        memcpy(rank + 2, row + PIT417_PROFILE_SCORE, 12);
        rank[14] = row[PIT417_PROFILE_STATE];
    }
    if (files[RANKS].output) {
        char revision[2];
        write_le16(revision, report->retained);
        qsort(ranks, report->retained, sizeof *ranks, compare_rebuilt_ranks);
        if (fwrite(revision, 1, sizeof revision, files[RANKS].output) != sizeof revision
            || fwrite(ranks, sizeof *ranks, report->retained, files[RANKS].output) != report->retained)
            goto done;
    }

    error = "Cannot stage the saved battles.";
    if (!stage_battle_moves(&moves, &move_count, slots, last_slot))
        goto done;
    error = "Cannot replace the player data, name index, or rankings.";
    for (unsigned i = 0; i < FILE_COUNT; ++i) {
        struct rebuild_file *table = &files[i];
        long size = table->header_size + report->retained * table->row_size;
        if (table->output && !publish_rebuild_file(table, size))
            goto done;
    }
    error = "Cannot publish the saved battles or the game header.";
    if (!publish_battle_moves(moves, move_count))
        goto done;
    struct pit417_header updated = header;
    write_le16(updated.bytes + PIT417_HEADER_PLAYERS, report->retained);
    write_le16(updated.bytes + PIT417_HEADER_REVISION, read_le16(header.bytes + PIT417_HEADER_REVISION) + 1);
    pit417_checksum_record(updated.bytes, sizeof updated.bytes);
    if (overwrite(guard, 0, updated.bytes, sizeof updated.bytes))
        error = NULL;
    else if (!overwrite(guard, 0, header.bytes, sizeof header.bytes))
        error = "Cannot restore PITDAT.DAT after a write failure.";

done:
    {
        bool success = error == NULL;
        bool restored = finish_battle_moves(moves, move_count, success);
        for (unsigned i = 0; i < FILE_COUNT; ++i) {
            if (!finish_rebuild_file(&files[i], success))
                restored = false;
        }
        if (!restored)
            error = success ? "Rebuild complete. A saved battle backup could not be removed."
                : "Rebuild failed and some original files could not be restored.";
    }
    free(moves);
    free(slots);
    free(ranks);
    pit417_close_locked(guard, 0, header_lock_size(multiline));
    return error;
}
