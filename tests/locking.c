#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bulletin.h"
#include "dirwrap.h"
#include "filewrap.h"
#include "live.h"
#include "players.h"
#include "store.h"

#ifdef _WIN32
#include <process.h>
#else
#include <sys/wait.h>
#endif

static const struct pit417_live match = {{1, 2}, {10, 20}, 0};
static const unsigned health[2] = {111, 222};

static bool add_players(const char *prefix, bool multiline)
{
    for (unsigned i = 0; i < 8; ++i) {
        struct pit417_profile profile = {{0}};
        snprintf(profile.bytes + PIT417_PROFILE_ALIAS, PIT417_PLAYER_NAME_SIZE, "%s%u", prefix, i);
        strcpy(profile.bytes + PIT417_PROFILE_LOGIN, profile.bytes + PIT417_PROFILE_ALIAS);
        if (pit417_create_player(multiline, &profile) != PIT417_PLAYER_OK)
            return false;
    }
    return true;
}

static bool probe(const char *action)
{
    if (strcmp(action, "players") == 0)
        return add_players("Child", true);
    if (strcmp(action, "ranges") == 0) {
        FILE *file = fopen("REGIONS", "r+b");
        if (!file)
            return false;
        int fd = fileno(file);
        bool ok = lock(fd, 2, 2) < 0 && (errno == EACCES || errno == EAGAIN)
            && lock(fd, 7, 2) == 0 && unlock(fd, 7, 2) == 0;
        fclose(file);
        return ok;
    }
    if (strcmp(action, "bulletin") == 0)
        return pit417_write_bulletin(PIT417_BULLETIN_NOANSI, "TOP.TXT", true) != NULL
            && pit417_write_bulletin(PIT417_BULLETIN_NOANSI, "TOP.TXT", false) != NULL;
    if (strcmp(action, "battle") == 0)
        return !pit417_live_create(&match, health) && !pit417_live_remove(&match);
    if (strcmp(action, "read-first") == 0) {
        struct pit417_profile profile;
        return pit417_get_player(true, 1, &profile) == PIT417_PLAYER_OK;
    }
    if (strcmp(action, "reset-nodes") == 0)
        return !control_reset_data(CONTROL_RESET_NODES);
    if (strcmp(action, "reset-immortals") == 0)
        return !control_reset_data(CONTROL_RESET_IMMORTALS);
    if (strcmp(action, "reset") == 0)
        return !control_reset_data(CONTROL_RESET_GAME);
    return false;
}

static bool contender(const char *exe, const char *action)
{
    bool create_players = strcmp(action, "players") == 0;
#ifdef _WIN32
    intptr_t child = _spawnl(_P_NOWAIT, exe, "locktest", action, (char *)NULL);
    if (child == -1)
        return false;
#else
    (void)exe;
    pid_t child = fork();
    if (child == 0)
        _exit(probe(action) ? 0 : 1);
    if (child < 0)
        return false;
#endif
    bool ok = !create_players || add_players("Parent", false);
    int result;
#ifdef _WIN32
    if (_cwait(&result, child, 0) == -1)
        return false;
#else
    int status;
    if (waitpid(child, &status, 0) != child || !WIFEXITED(status))
        return false;
    result = WEXITSTATUS(status);
#endif
    if (result != 0)
        fprintf(stderr, "Contender failed: %s\n", action);
    return ok && result == 0;
}

static bool write_file(const char *name, const char *data, size_t size)
{
    FILE *file = fopen(name, "wb");
    if (!file)
        return false;
    bool ok = fwrite(data, 1, size, file) == size;
    return fclose(file) == 0 && ok;
}

static bool contains(const char *path, const char *expected, size_t size)
{
    char bytes[128];
    FILE *file = fopen(path, "rb");
    if (!file)
        return false;
    bool ok = size <= sizeof bytes && fread(bytes, 1, size, file) == size
        && memcmp(bytes, expected, size) == 0 && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

static bool blocks_reset(const char *exe, const char *name, long offset, const char *action)
{
    FILE *owner = pit417_open_locked(name, "r+b", true, offset, 1);
    if (!owner)
        return false;
    bool blocked = contender(exe, action);
    pit417_close_locked(owner, offset, 1);
    return blocked;
}

static bool exercise(const char *exe)
{
    FILE *file = fopen("REGIONS", "w+b");
    if (!file)
        return false;
    bool ok = lock(fileno(file), 3, 4) == 0 && contender(exe, "ranges");
    fclose(file);
    char header[PIT417_HEADER_SIZE] = "PITDAT\220\001";
    pit417_checksum_record(header, sizeof header);
    if (!ok || !write_file("PITDAT.DAT", header, sizeof header))
        return false;

    file = _fsopen("TOP.TXT", "wb", SH_DENYWR);
    if (!file)
        return false;
    ok = fputs("original", file) >= 0 && fflush(file) == 0 && contender(exe, "bulletin");
    fclose(file);
    if (!ok || !contains("TOP.TXT", "original", 8)
        || pit417_write_bulletin(PIT417_BULLETIN_NOANSI, "TOP.TXT", false))
        return false;

    if (!pit417_live_create(&match, health))
        return false;
    file = pit417_open_shared_table("BATTLE", "MB001002.BTL", false, 2);
    if (!file)
        return false;
    ok = contender(exe, "battle");
    pit417_close_locked(file, 0, 2);
    struct pit417_live_record record;
    if (!ok || !pit417_live_load(&match, &record)
        || !pit417_live_create(&match, health) || !pit417_live_remove(&match))
        return false;

    if (!blocks_reset(exe, "PITDAT.DAT", 26, "reset"))
        return false;
    struct stat status;
    if (stat("MLTNODE.LST", &status) == 0 || errno != ENOENT
        || stat("CHATNODE.LST", &status) == 0 || errno != ENOENT
        || !control_reset_data(CONTROL_RESET_NODES)
        || stat("MLTNODE.LST", &status) != 0 || status.st_size != 13531
        || stat("CHATNODE.LST", &status) != 0 || status.st_size != 30007)
        return false;

    if (!write_file("PLAYER.DAT", "profile", 7) || !write_file("CHATNODE.LST", "chat", 4)
        || !write_file("MLTNODE.LST", "nodes", 5))
        return false;
    file = pit417_open_locked("PITDAT.DAT", "r+b", true, 0, sizeof header);
    if (!file)
        return false;
    ok = contender(exe, "reset");
    pit417_close_locked(file, 0, sizeof header);
    if (!ok || !contains("PLAYER.DAT", "profile", 7) || !contains("MLTNODE.LST", "nodes", 5)
        || !contains("CHATNODE.LST", "chat", 4))
        return false;
    /* Stock readers can hold only a file or profile lock, without PITDAT. */
    if (!blocks_reset(exe, "MLTNODE.LST", 3, "reset-nodes")
        || !blocks_reset(exe, "CHATNODE.LST", 2, "reset-nodes")
        || !blocks_reset(exe, "PLAYER.DAT", 4, "reset")
        || !contains("PLAYER.DAT", "profile", 7) || !contains("MLTNODE.LST", "nodes", 5)
        || !contains("CHATNODE.LST", "chat", 4) || !contains("PITDAT.DAT", header, sizeof header)
        || !write_file("IMMORTAL.DAT", "list", 4)
        || !blocks_reset(exe, "IMMORTAL.DAT", 1, "reset-immortals")
        || !contains("IMMORTAL.DAT", "list", 4)
        || !control_reset_data(CONTROL_RESET_IMMORTALS))
        return false;

    /* A reserved backup must abort the reset and restore any earlier moves. */
    if (!write_file("PLAYER.LST", "index", 5) || !write_file("RSTDATA.BAK", "saved", 5)
        || control_reset_data(CONTROL_RESET_GAME) || !contains("PLAYER.LST", "index", 5)
        || !contains("RSTDATA.BAK", "saved", 5) || remove("PLAYER.DAT") != 0
        || control_reset_data(CONTROL_RESET_GAME) || !contains("PLAYER.LST", "index", 5)
        || !contains("RSTDATA.BAK", "saved", 5) || remove("RSTDATA.BAK") != 0
        || !control_reset_data(CONTROL_RESET_GAME))
        return false;

    if (!contender(exe, "players"))
        return false;
    file = pit417_open_locked("PLAYER.DAT", "r+b", true, PIT417_PROFILE_SIZE, PIT417_PROFILE_SIZE);
    if (!file)
        return false;
    ok = contender(exe, "read-first");
    pit417_close_locked(file, PIT417_PROFILE_SIZE, PIT417_PROFILE_SIZE);
    if (!ok)
        return false;
    struct pit417_player_roster roster;
    if (!pit417_read_roster(true, &roster))
        return false;
    ok = roster.count == 16;
    for (unsigned i = 0; ok && i < roster.count; ++i)
        ok = roster.entries[i].valid && roster.entries[i].number == i + 1;
    free(roster.entries);
    if (!ok)
        return false;

    if (!write_file("EDIT.CFG", "old", 3) || !write_file("EDIT.$$$", "busy", 4)
        || pit417_editor_remove_file(NULL, "EDIT.CFG") || !contains("EDIT.CFG", "old", 3)
        || !contains("EDIT.$$$", "busy", 4)
        || pit417_editor_remove_file(NULL, "edit.GAM") || remove("EDIT.$$$") != 0)
        return false;
    return pit417_editor_write_file(NULL, "EDIT.CFG", "new", 3, true, "old")
        && !pit417_editor_write_file(NULL, "EDIT.CFG", "bad", 3, true, "old")
        && contains("EDIT.CFG", "new", 3) && pit417_editor_remove_file(NULL, "EDIT.CFG");
}

int main(int argc, char **argv)
{
    if (argc == 2)
        return probe(argv[1]) ? 0 : 1;
#ifdef _WIN32
    char exe[MAX_PATH];
    if (!_fullpath(exe, argv[0], sizeof exe))
        return 1;
#else
    const char *exe = argv[0];
#endif
    if (MKDIR("locking-fixture") != 0 || chdir("locking-fixture") != 0)
        return 1;
    bool ok = exercise(exe);
    const char *paths[] = {"REGIONS", "PITDAT.DAT", "TOP.TXT", "BATTLE/MB001002.BTL",
        "PLAYER.DAT", "PLAYER.LST", "RANK.DAT", "MLTNODE.LST", "CHATNODE.LST", "RSTDATA.BAK",
        "RSTNAMES.BAK", "IMMORTAL.DAT", "EDIT.CFG", "EDIT.$$$"};
    for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i)
        if (remove(paths[i]) != 0 && errno != ENOENT)
            ok = false;
    if (rmdir("BATTLE") != 0 && errno != ENOENT)
        ok = false;
    if (chdir("..") != 0 || rmdir("locking-fixture") != 0)
        ok = false;
    if (!ok)
        fputs("Shared file locking regression\n", stderr);
    return ok ? 0 : 1;
}
