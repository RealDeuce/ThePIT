#include "edfiles.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "filewrap.h"
#include "genwrap.h"
#include "packedio.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__DOS__)
#include <dos.h>
#else
#include <dirent.h>
#endif

bool pit417_editor_filename(const char *name, const char *extension)
{
    const char *dot = strchr(name, '.');
    if (!dot || dot == name || dot - name > 8 || stricmp(dot + 1, extension) != 0)
        return false;
    for (const char *p = name; p < dot; ++p) {
        unsigned char c = (unsigned char)*p;
        if (c <= ' ' || c >= 127 || strchr("/\\:*?\"<>|+,;=[]", c))
            return false;
    }
    return true;
}

bool pit417_editor_read_record(const char *dir, const char *name, char *bytes, size_t size,
    const char *signature, unsigned version, bool checksum)
{
    FILE *file = pit417_open(dir, name, "rb");
    if (!file)
        return false;
    bool ok = fread(bytes, 1, size, file) == size && fgetc(file) == EOF && !ferror(file)
        && memcmp(bytes, signature, 6) == 0 && read_le16(bytes + 6) == version
        && (!checksum || pit417_check_record(bytes, size));
    return fclose(file) == 0 && ok;
}

static bool same_record(const char *path, const char *expected, size_t size)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    char chunk[512];
    bool same = true;
    while (size) {
        size_t length = size < sizeof chunk ? size : sizeof chunk;
        if (fread(chunk, 1, length, file) != length || memcmp(chunk, expected, length) != 0) {
            same = false;
            break;
        }
        expected += length;
        size -= length;
    }
    same = same && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && same;
}

#if defined(_WIN32) || defined(__DOS__)
struct editor_snapshot {
    const char *path;
    const char *bytes;
    size_t size;
};

static bool move_editor_file(const char *from, const char *to, bool replace,
    const struct editor_snapshot *snapshot)
{
    enum { sharing_retries = 8, retry_delay_ms = 250 };

    for (unsigned retry = 0; ; ++retry) {
#ifdef _WIN32
        if (MoveFileExA(from, to, replace ? MOVEFILE_REPLACE_EXISTING : 0))
            return true;
        bool busy = GetLastError() == ERROR_SHARING_VIOLATION;
#else
        enum { dos_access_denied = 5, dos_sharing_violation = 32 };
        (void)replace;
        if (rename(from, to) == 0)
            return true;
        int error = errno, dos_error = _doserrno;
        struct _DOSERROR extended;
        bool busy = dos_error == dos_sharing_violation
            || (dos_error == dos_access_denied && dosexterr(&extended) == dos_sharing_violation);
        errno = error;
        _doserrno = dos_error;
#endif
        if (!busy || retry == sharing_retries)
            return false;
        SLEEP(retry_delay_ms);
        if (snapshot && snapshot->bytes && !same_record(snapshot->path, snapshot->bytes, snapshot->size))
            return false;
    }
}
#endif

static bool staging_path(char temp[PIT417_PATH_SIZE], const char *dir, const char *name)
{
    char staging[13];
    const char *dot = strchr(name, '.');
    snprintf(staging, sizeof staging, "%.*s.$$$", dot ? (int)(dot - name) : 8, name);
    for (char *p = staging; *p; ++p)
        *p = (char)toupper((unsigned char)*p);
    return pit417_path(temp, dir, staging, true);
}

/* Reserve the stage before checking for concurrent edits of the original. */
bool pit417_editor_write_file(const char *dir, const char *name, const char *bytes,
    size_t size, bool replace, const char *original)
{
    char path[PIT417_PATH_SIZE], temp[PIT417_PATH_SIZE];
    struct stat status;
    if (!pit417_path(path, dir, name, true))
        return false;
    bool exists = stat(path, &status) == 0;
    if (exists ? !replace || !S_ISREG(status.st_mode) : errno != ENOENT)
        return false;
    if (!staging_path(temp, dir, name))
        return false;
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY,
        exists ? status.st_mode & 0777 : S_IREAD | S_IWRITE);
    if (fd < 0)
        return false;
    /* A different process may have published a DOS case variant while we
     * were reserving the staging name on a case-sensitive filesystem. */
    bool ok = pit417_path(path, dir, name, true);
    if (ok) {
        exists = stat(path, &status) == 0;
        ok = exists ? replace && S_ISREG(status.st_mode) : errno == ENOENT;
    }
    if (ok && original)
        ok = same_record(path, original, size);
    for (size_t remaining = size; ok && remaining;) {
        unsigned chunk = remaining < 16384 ? (unsigned)remaining : 16384;
        long written = write(fd, bytes, chunk);
        if (written > 0) {
            bytes += written;
            remaining -= (size_t)written;
        } else if (written == 0 || errno != EINTR)
            ok = false;
    }
    if (close(fd) != 0)
        ok = false;
    if (ok) {
#if defined(_WIN32) || defined(__DOS__)
        struct editor_snapshot snapshot;
        snapshot.path = path;
        snapshot.bytes = original;
        snapshot.size = size;
#endif
#ifdef _WIN32
        ok = move_editor_file(temp, path, replace, &snapshot);
#elif defined(__DOS__)
        if (exists) {
            char backup[PIT417_PATH_SIZE];
            char backup_name[13];
            snprintf(backup_name, sizeof backup_name, "%.*s.CBK", (int)strcspn(name, "."), name);
            ok = pit417_path(backup, dir, backup_name, true) && stat(backup, &status) != 0
                && errno == ENOENT && move_editor_file(path, backup, false, &snapshot);
            if (ok) {
                ok = move_editor_file(temp, path, false, NULL);
                if (ok)
                    remove(backup);
                else
                    move_editor_file(backup, path, false, NULL);
            }
        } else
            ok = move_editor_file(temp, path, false, NULL);
#else
        ok = replace ? rename(temp, path) == 0 : link(temp, path) == 0;
#endif
    }
    /* A successful rename hands the staging name to the next writer. */
#if !defined(_WIN32) && !defined(__DOS__)
    if (!replace || !ok)
#else
    if (!ok)
#endif
        remove(temp);
    return ok;
}

bool pit417_editor_remove_file(const char *dir, const char *name)
{
    char path[PIT417_PATH_SIZE], temp[PIT417_PATH_SIZE];
    if (!staging_path(temp, dir, name))
        return false;
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, S_IREAD | S_IWRITE);
    if (fd < 0)
        return false;
    bool ok = pit417_path(path, dir, name, false)
        ? unlink(path) == 0 || errno == ENOENT : errno == ENOENT;
    if (close(fd) != 0)
        ok = false;
    return remove(temp) == 0 && ok;
}

struct directory_search {
#ifdef _WIN32
    HANDLE handle;
    WIN32_FIND_DATAA entry;
    bool ready;
#elif defined(__DOS__)
    struct find_t entry;
    bool ready;
#else
    DIR *handle;
#endif
};

static bool directory_open(struct directory_search *search, const char *dir)
{
    char path[PIT417_PATH_SIZE];
    if (!pit417_path(path, NULL, dir, false))
        return false;
#if defined(_WIN32) || defined(__DOS__)
    struct stat status;
    if (stat(path, &status) != 0 || !S_ISDIR(status.st_mode))
        return false;
    strcat(path, "/*.*");
#endif
#ifdef _WIN32
    search->handle = FindFirstFileA(path, &search->entry);
    search->ready = search->handle != INVALID_HANDLE_VALUE;
    return search->ready || GetLastError() == ERROR_FILE_NOT_FOUND;
#elif defined(__DOS__)
    unsigned result = _dos_findfirst(path, _A_NORMAL | _A_RDONLY | _A_ARCH, &search->entry);
    search->ready = result == 0;
    return search->ready || result == 2 || result == 18;
#else
    search->handle = opendir(path);
    return search->handle != NULL;
#endif
}

static bool directory_next(struct directory_search *search, char name[PIT_EDITOR_FILENAME_SIZE])
{
#if defined(_WIN32) || defined(__DOS__)
    while (search->ready) {
#ifdef _WIN32
        const char *entry = search->entry.cFileName;
#else
        const char *entry = search->entry.name;
#endif
        bool short_name = strlen(entry) < PIT_EDITOR_FILENAME_SIZE;
        if (short_name)
            strcpy(name, entry);
#ifdef _WIN32
        search->ready = FindNextFileA(search->handle, &search->entry) != 0;
#else
        search->ready = _dos_findnext(&search->entry) == 0;
#endif
        if (short_name)
            return true;
    }
#else
    struct dirent *entry;
    while ((entry = readdir(search->handle)) != NULL) {
        if (strlen(entry->d_name) < PIT_EDITOR_FILENAME_SIZE) {
            strcpy(name, entry->d_name);
            return true;
        }
    }
#endif
    return false;
}

static void directory_close(struct directory_search *search)
{
#ifdef _WIN32
    if (search->handle != INVALID_HANDLE_VALUE)
        FindClose(search->handle);
#elif defined(__DOS__)
    (void)search;
#else
    closedir(search->handle);
#endif
}

static int compare_catalog(const void *a, const void *b)
{
    const struct pit417_editor_catalog_entry *left = a, *right = b;
    return stricmp(left->name, right->name);
}

bool pit417_editor_list_catalog(bool games, struct pit417_editor_catalog_entry **entries, size_t *count)
{
    struct directory_search search;
    const char *dir = games ? "GAME" : "CONFIG";
    *entries = NULL;
    *count = 0;
    if (!directory_open(&search, dir))
        return false;
    char name[PIT_EDITOR_FILENAME_SIZE];
    size_t capacity = 0;
    bool ok = true;
    while (directory_next(&search, name)) {
        if (!pit417_editor_filename(name, games ? "PIT" : "CFG"))
            continue;
        char bytes[PIT_EDITOR_CONFIG_SIZE];
        if (games) {
            struct pit417_game game;
            const char *error;
            if (!pit417_load_game(&game, name, &error))
                continue;
            bool have_description = fseek(game.file, 8, SEEK_SET) == 0
                && fread(bytes + 8, 1, PIT_EDITOR_GAME_TITLE_SIZE, game.file)
                == PIT_EDITOR_GAME_TITLE_SIZE;
            if (fclose(game.file) != 0 || !have_description)
                continue;
        } else if (!pit417_editor_read_record("CONFIG", name, bytes, sizeof bytes, "PITCFG", 415, true))
            continue;
        if (*count == capacity) {
            size_t next = capacity ? capacity * 2 : 16;
            void *larger = next > SIZE_MAX / sizeof **entries ? NULL
                : realloc(*entries, next * sizeof **entries);
            if (!larger) {
                ok = false;
                break;
            }
            *entries = larger;
            capacity = next;
        }
        struct pit417_editor_catalog_entry *entry = &(*entries)[(*count)++];
        strcpy(entry->name, name);
        size_t length = games ? PIT_EDITOR_GAME_TITLE_SIZE : PIT_EDITOR_CONFIG_TITLE_SIZE;
        memcpy(entry->description, bytes + 8, length);
        entry->description[length] = '\0';
    }
    directory_close(&search);
    if (!ok) {
        free(*entries);
        *entries = NULL;
        *count = 0;
    } else if (*count > 1) {
        qsort(*entries, *count, sizeof **entries, compare_catalog);
    }
    return ok;
}
