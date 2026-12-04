#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "packedio.h"
#include "data.h"
#include "players.h"
#include "text.h"

static const char empty_header[PIT417_HEADER_SIZE] = {
    'P','I','T','D','A','T', (char)0x90, 1, 0, 0, 0, 0,
    1, 1, 0x50, 0, 1, 1, 0x50, 0, 0, 0, 0, 0, 0, 0x53, 0x1e
};

static bool profiles(void)
{
    if (!pit417_check_record(empty_header, sizeof empty_header))
        return false;

    FILE *file = tmpfile();
    if (!file)
        return false;
    struct pit417_profile saved = {{0}}, loaded;
    write_le16(saved.bytes + PIT417_PROFILE_NUMBER, 2);
    memcpy(saved.bytes + PIT417_PROFILE_ALIAS, "The Challenger", 15);
    write_le32(saved.bytes + PIT417_PROFILE_BANK, 99999999);
    for (unsigned i = 0x107; i < 0x123; ++i)
        saved.bytes[i] = (char)i;
    pit417_checksum_record(saved.bytes, sizeof saved.bytes);
    bool ok = fseek(file, PIT417_PROFILE_SIZE, SEEK_SET) == 0
        && fwrite(saved.bytes, 1, sizeof saved.bytes, file) == sizeof saved.bytes
        && pit417_read_profile(file, 2, &loaded)
        && memcmp(saved.bytes, loaded.bytes, sizeof saved.bytes) == 0
        && !pit417_read_profile(file, 0, &loaded)
        && !pit417_read_profile(file, 1, &loaded)
        && !pit417_read_profile(file, 3, &loaded)
        && fseek(file, PIT417_PROFILE_SIZE + 0x110, SEEK_SET) == 0
        && fputc(0, file) == 0
        && !pit417_read_profile(file, 2, &loaded);
    fclose(file);
    return ok;
}

static bool ansi_scene(void)
{
    static struct pit417_text screen;
    /* One encoded string at row 2, column 3 of page 1. */
    const unsigned char scene[] = {
        1,0, 1,0, 8,0,0,0,
        9, 1, 2,0, 3,0, 0,0, 3,0, 0x1e, 'O'^0xa0, 'K'^0xa0, 0xa0
    };
    FILE *file = tmpfile();
    if (!file)
        return false;
    pit417_text_clear(&screen);
    bool ok = fwrite(scene, 1, sizeof scene, file) == sizeof scene
        && pit417_tlf_scene(&screen, file, 0)
        && screen.pages[1][1][2].character == 'O'
        && screen.pages[1][1][3].character == 'K'
        && screen.pages[1][1][3].attribute == 0x1e
        && !pit417_tlf_scene(&screen, file, 1);
    screen.resources[0] = file;
    if (ok) {
        pit417_text_copy(&screen, 1, 0, 2, 3, 2, 4);
        ok = screen.pages[0][1][3].character == 'K'
            && pit417_scene(&screen, false, 0)
            && fseek(file, -1, SEEK_END) == 0 && fputc(0, file) == 0
            && !pit417_scene(&screen, false, 0);
    }
    pit417_text_close(&screen);
    return ok;
}

static bool inventory(void)
{
    struct pit417_profile player = {{0}};
    player.bytes[PIT417_PROFILE_MAGIC_COUNT] = 9;
    player.bytes[PIT417_PROFILE_MAGIC + 6] = 4;
    player.bytes[PIT417_PROFILE_SCORE] = 42;
    return pit417_has_magic(&player, 50) && pit417_count_magic(&player) == 1
        && pit417_set_magic(&player, 95, true) && pit417_has_magic(&player, 95)
        && (uint8_t)player.bytes[PIT417_PROFILE_SCORE - 1] == 128
        && !pit417_set_magic(&player, 96, true) && !pit417_has_magic(&player, 96)
        && player.bytes[PIT417_PROFILE_SCORE] == 42
        && player.bytes[PIT417_PROFILE_MAGIC_COUNT] == 2
        && pit417_set_magic(&player, 50, false) && !pit417_has_magic(&player, 50)
        && player.bytes[PIT417_PROFILE_MAGIC_COUNT] == 1;
}

static bool contract_during_duel(bool multiline, const struct pit417_profile *player)
{
    struct pit417_profile target = {{0}};
    strcpy(target.bytes + PIT417_PROFILE_ALIAS, "The Defender");
    strcpy(target.bytes + PIT417_PROFILE_LOGIN, "DEFENDER");
    target.bytes[PIT417_PROFILE_STATE] = 1;
    if (pit417_create_player(multiline, &target) != PIT417_PLAYER_OK)
        return false;
    struct pit417_profile reserved = target;
    reserved.bytes[PIT417_PROFILE_STATE] = 3;
    struct pit417_profile challenger = *player;
    ++challenger.bytes[PIT417_PROFILE_CHALLENGES];
    if (pit417_save_pair(multiline, player, &challenger, &target, &reserved, NULL) != PIT417_PLAYER_OK)
        return false;
    struct pit417_profile hired = reserved;
    hired.bytes[PIT417_PROFILE_ASSASSINS] = 1;
    if (pit417_save_player(multiline, &reserved, &hired) != PIT417_PLAYER_OK)
        return false;
    struct pit417_profile settled = challenger;
    write_le32(settled.bytes + PIT417_PROFILE_WINS, 2);
    return pit417_save_pair(multiline, &challenger, &settled, &reserved, &target, NULL) == PIT417_PLAYER_OK
        && pit417_get_player(multiline, 2, &target) == PIT417_PLAYER_OK
        && target.bytes[PIT417_PROFILE_STATE] == 1 && target.bytes[PIT417_PROFILE_ASSASSINS] == 1;
}

static bool player_store(bool multiline, bool locking_available)
{
    static const char *const paths[] = {"PITDAT.DAT", "PLAYER.DAT", "PLAYER.LST", "RANK.DAT"};
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        FILE *existing = pit417_open(NULL, paths[i], "rb");
        if (existing) {
            fclose(existing);
            return false;
        }
        if (errno != ENOENT)
            return false;
    }
    FILE *file = fopen(paths[0], "wb");
    if (!file)
        return false;
    bool ok = fwrite(empty_header, 1, sizeof empty_header, file) == sizeof empty_header;
    if (fclose(file) != 0)
        ok = false;
    if (ok) {
        struct pit417_profile player = {{0}}, loaded;
        strcpy(player.bytes + PIT417_PROFILE_ALIAS, "The Challenger");
        strcpy(player.bytes + PIT417_PROFILE_LOGIN, "CHALLENGER");
        if (locking_available) {
            ok = pit417_find_player(multiline, "CHALLENGER", &loaded, NULL) == PIT417_PLAYER_NOT_FOUND
                && pit417_create_player(multiline, &player) == PIT417_PLAYER_OK
                && pit417_find_player(multiline, "CHALLENGER", &loaded, NULL) == PIT417_PLAYER_OK;
            if (ok) {
                write_le32(player.bytes + PIT417_PROFILE_SCORE, 31);
                write_le32(player.bytes + PIT417_PROFILE_WINS, 1);
                ok = pit417_save_player(multiline, &loaded, &player) == PIT417_PLAYER_OK
                    && pit417_save_player(multiline, &loaded, &player) == PIT417_PLAYER_CHANGED
                    && pit417_find_player(multiline, "CHALLENGER", &loaded, NULL) == PIT417_PLAYER_OK
                    && memcmp(player.bytes, loaded.bytes, sizeof player.bytes) == 0
                    && contract_during_duel(multiline, &player);
            }
        } else {
            ok = pit417_find_player(multiline, "CHALLENGER", &loaded, NULL) == PIT417_PLAYER_ERROR
                && pit417_create_player(multiline, &player) == PIT417_PLAYER_ERROR;
            file = fopen(paths[0], "rb");
            if (file) {
                char header[PIT417_HEADER_SIZE];
                ok = ok && fread(header, 1, sizeof header, file) == sizeof header
                    && memcmp(header, empty_header, sizeof header) == 0;
                fclose(file);
            } else {
                ok = false;
            }
            for (unsigned i = 1; ok && i < sizeof paths / sizeof paths[0]; ++i) {
                file = pit417_open(NULL, paths[i], "rb");
                ok = !file && errno == ENOENT;
                if (file)
                    fclose(file);
            }
        }
    }
    for (unsigned i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        if (remove(paths[i]) != 0 && errno != ENOENT)
            ok = false;
    }
    return ok;
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        bool multiline = !strcmp(argv[1], "multiline");
        bool unavailable = !strcmp(argv[1], "no-locks");
        if ((multiline || unavailable || !strcmp(argv[1], "single"))
            && player_store(multiline || unavailable, !unavailable))
            return 0;
        fputs("4.17 player storage regression\n", stderr);
        return 1;
    }
    if (argc != 1)
        return 1;
    if (!profiles()) {
        fputs("4.17 profile or header regression\n", stderr);
        return 1;
    }
    if (!ansi_scene()) {
        fputs("4.17 ANSI scene regression\n", stderr);
        return 1;
    }
    if (!inventory()) {
        fputs("4.17 magic inventory regression\n", stderr);
        return 1;
    }
    return 0;
}
