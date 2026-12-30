#include <errno.h>
#include <string.h>
#include "filewrap.h"
#include "genwrap.h"

#ifdef __unix__
#include <dirent.h>
#endif

#include "packedio.h"
#include "data.h"
#include "term.h"

#define NODE_ENTRY_SIZE 14
#define NODE_HEADER_SIZE 11
#define CONFIG_SIZE 341

const char *const pit417_door_files[PIT417_DROP_COUNT] = {
    "DOOR.SYS", "CALLINFO.BBS", "PCBOARD.SYS", "DORINFO#.DEF", "DORINFO1.DEF",
    "SFDOORS.DAT", "GTUSER.BBS", "CHAIN.TXT", "CHAIN###.TXT", "DOOR32.SYS", "BBSDEV.DRP",
    "DOORDROP.INI", "DOOR.SYS"
};

const char *pit417_drop_env(unsigned type)
{
    switch (type) {
    case PIT417_BBSDEV: return "BBSDEV_DRP";
    case PIT417_DOORDROP: return "DOORDROP_INI";
    default: return NULL;
    }
}

static bool invalid(const char **error, const char *message)
{
    *error = message;
    return false;
}

/* Configured names originate in fixed-width DOS filename fields. */
static bool dos_name(char *name, const char *field, size_t size)
{
    const char *end = memchr(field, '\0', size);
    if (!end || end == field || end - field > 12)
        return false;
    for (const char *p = field; p < end; ++p) {
        unsigned char c = *p;
        if (c <= ' ' || c >= 127 || strchr("/\\:*?\"<>|", c))
            return false;
    }
    if (field[0] == '.' || end[-1] == '.')
        return false;
    memcpy(name, field, end - field + 1);
    return true;
}

#ifdef __unix__
/* Prefer the exact spelling, then a unique case-independent match. */
static bool resolve_name(const char *directory, const char *name, char result[13])
{
    DIR *dir = opendir(directory);
    if (!dir)
        return false;

    unsigned matches = 0;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, name) == 0) {
            strcpy(result, name);
            closedir(dir);
            return true;
        }
        if (strlen(entry->d_name) <= 12 && stricmp(entry->d_name, name) == 0) {
            strcpy(result, entry->d_name);
            ++matches;
        }
    }
    closedir(dir);
    if (matches != 1) {
        errno = matches == 0 ? ENOENT : EINVAL;
        return false;
    }
    return true;
}
#endif

bool pit417_path(char path[PIT417_PATH_SIZE], const char *directory, const char *name, bool create)
{
    if (strlen(name) > 12 || (directory && strlen(directory) > 12)) {
        errno = EINVAL;
        return false;
    }
#ifdef __unix__
    char disk_directory[13], disk_name[13];
    if (directory) {
        if (!resolve_name(".", directory, disk_directory))
            return false;
        directory = disk_directory;
    }
    if (!resolve_name(directory ? directory : ".", name, disk_name)) {
        if (errno != ENOENT || !create)
            return false;
    } else {
        name = disk_name;
    }
#else
    (void)create;
#endif
    if (directory)
        snprintf(path, PIT417_PATH_SIZE, "%s/%s", directory, name);
    else
        snprintf(path, PIT417_PATH_SIZE, "%s", name);
    return true;
}

FILE *pit417_open(const char *directory, const char *name, const char *mode)
{
    char path[PIT417_PATH_SIZE];
    return pit417_path(path, directory, name, mode[0] != 'r') ? fopen(path, mode) : NULL;
}

static bool read_exact(FILE *file, char *bytes, size_t size)
{
    return fread(bytes, 1, size, file) == size;
}

static bool read_fixed(const char *directory, const char *name, char *bytes, size_t size)
{
    FILE *file = pit417_open(directory, name, "rb");
    if (!file)
        return false;
    bool ok = read_exact(file, bytes, size) && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

bool pit417_check_record(const char *bytes, size_t size)
{
    return size >= 2 && read_le16(bytes + size - 2) == GET_CRC16(size - 2, bytes);
}

void pit417_checksum_record(char *bytes, size_t size)
{
    if (size >= 2)
        write_le16(bytes + size - 2, GET_CRC16(size - 2, bytes));
}

static FILE *open_node_list(void)
{
#ifdef __DOS__
    return _fsopen("PITNODE.LST", "rb", SH_DENYNO);
#else
    return pit417_open(NULL, "PITNODE.LST", "rb");
#endif
}

static bool read_node_header(FILE *file, char header[NODE_HEADER_SIZE])
{
    return read_exact(file, header, NODE_HEADER_SIZE) && memcmp(header, "PITNOD", 6) == 0
        && read_le16(header + 6) == 400;
}

bool pit417_load_multiline(bool *multiline)
{
    char header[NODE_HEADER_SIZE];
    FILE *file = open_node_list();
    if (!file)
        return false;
    bool ok = read_node_header(file, header);
    if (fclose(file) != 0 || !ok)
        return false;
    *multiline = header[8] != 0;
    return true;
}

static bool load_config(struct pit417_config *config, unsigned node, bool require_active, const char **error)
{
    char header[NODE_HEADER_SIZE], entry[NODE_ENTRY_SIZE], filename[13];
    if (node > PIT417_NODE_MAX)
        return invalid(error, "Node number is outside 0 through 500.");

    FILE *file = open_node_list();
    if (!file)
        return invalid(error, errno == ENOENT
            ? "Cannot find PITNODE.LST. Run PIT from your 4.17 game directory."
            : "Cannot open PITNODE.LST.");
    bool ok = read_node_header(file, header)
        && fseek(file, 0, SEEK_END) == 0
        && ftell(file) == NODE_HEADER_SIZE + NODE_ENTRY_SIZE * (PIT417_NODE_MAX + 1L)
        && fseek(file, NODE_HEADER_SIZE + NODE_ENTRY_SIZE * (long)node, SEEK_SET) == 0
        && read_exact(file, entry, sizeof entry);
    if (fclose(file) != 0 || !ok)
        return invalid(error, "Invalid 4.17 PITNODE.LST.");
    if (read_le16(header + 9) > PIT417_NODE_MAX || node > read_le16(header + 9)
        || (require_active && !entry[0]) || !dos_name(filename, entry + 1, sizeof entry - 1))
        return invalid(error, "The selected node has no valid configuration.");

    char raw[CONFIG_SIZE];
    if (!read_fixed("CONFIG", filename, raw, sizeof raw))
        return invalid(error, "Cannot read the selected CONFIG file (expected 341 bytes).");
    if (memcmp(raw, "PITCFG", 6) != 0 || read_le16(raw + 6) != 415)
        return invalid(error, "The selected CONFIG file must be in format 4.15/4.17.");
    if (!dos_name(config->game_name, raw + 0x146, 13))
        return invalid(error, "The configured game filename is invalid.");

    config->node = node;
    config->node_max = read_le16(header + 9);
    config->multiline = header[8] != 0;
    memcpy(config->drop_path, raw + 0x59, 51);
    config->drop_path[51] = '\0';
    config->fossil = raw[0x22] != 0;
    for (int i = 0; i < 8; ++i) {
        config->base[i] = read_le16(raw + 0x23 + 2 * i);
        config->irq[i] = read_le16(raw + 0x33 + 2 * i);
    }
    config->baud = raw[0x53];
    config->flow = raw[0x54];
    config->fifo = raw[0x55];
    config->drop_type = raw[0x56];
    config->gt_com = read_le16(raw + 0x57);
    config->max_minutes = read_le16(raw + 0x8c);
    config->show_time = raw[0x8e] != 0;
    config->game_down = raw[0x8f] != 0;
    config->down_start = read_le32(raw + 0x90);
    config->down_end = read_le32(raw + 0x94);
    config->monitor = raw[0x98];
    config->ansi_only = raw[0x99] != 0;
    config->sound_device = raw[0x9d];
    config->sound_port = read_le16(raw + 0xa0);
    config->mouse = raw[0xa6] != 0;
    config->hangup_penalty = raw[0xa8] != 0;
    for (unsigned i = 0; i < PIT417_BULLETIN_COUNT; ++i) {
        config->bulletin_active[i] = raw[0xa9 + i];
        memcpy(config->bulletin_path[i], raw + 0xac + i * PIT417_BULLETIN_PATH_SIZE,
            PIT417_BULLETIN_PATH_SIZE);
        config->bulletin_path[i][PIT417_BULLETIN_PATH_SIZE] = '\0';
    }
    return true;
}

bool pit417_load_config(struct pit417_config *config, unsigned node, const char **error)
{
    return load_config(config, node, true, error);
}

bool pit417_load_editor_config(struct pit417_config *config, const char **error)
{
    return load_config(config, 0, false, error);
}

/* 4.17 uses fixed capacities, with byte offsets stored in the game header. */
static const unsigned record_size[PIT417_CATALOG_COUNT] = {
    PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE,
    PIT417_MAGIC_SIZE, PIT417_ENEMY_SIZE
};
static const unsigned record_count[PIT417_CATALOG_COUNT] = {250, 250, 250, PIT417_MAGIC_ITEMS, 500};

bool pit417_load_game(struct pit417_game *game, const char *name, const char **error)
{
    char header[PIT417_GAME_HEADER_SIZE], filename[13];
    game->file = NULL;
    if (!dos_name(filename, name, strlen(name) + 1))
        return invalid(error, "Invalid game filename.");

    FILE *file = pit417_open("GAME", filename, "rb");
    if (!file)
        return invalid(error, "Cannot open the selected GAME file.");
    bool ok = read_exact(file, header, sizeof header) && fseek(file, 0, SEEK_END) == 0;
    long length = ok ? ftell(file) : -1;
    if (length < PIT417_GAME_HEADER_SIZE || memcmp(header, "PITGAM", 6) != 0) {
        fclose(file);
        return invalid(error, "Invalid PITGAM header.");
    }
    if (read_le16(header + 6) != 415) {
        fclose(file);
        return invalid(error, "The selected game must be in format 4.15/4.17.");
    }
    uint32_t end = PIT417_GAME_HEADER_SIZE;
    for (unsigned i = 0; i < PIT417_CATALOG_COUNT; ++i) {
        uint32_t offset = read_le32(header + 0x40e + 4 * i);
        uint32_t size = record_size[i] * record_count[i];
        if (offset < end || offset > (uint32_t)length || size > (uint32_t)length - offset) {
            fclose(file);
            return invalid(error, "The game catalogs overlap or extend beyond the file.");
        }
        game->table_offsets[i] = offset;
        end = offset + size;
    }
    memcpy(game->currency, header + 0x23, 12);
    game->currency[12] = '\0';
    memcpy(game->abbreviation, header + 0x2f, 4);
    game->abbreviation[4] = '\0';
    memcpy(game->projectile_abbr, header + 0x65, sizeof game->projectile_abbr);
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(game->projectile_names[i], header + 0x3e + i * 13, 13);
        game->projectile_names[i][13] = '\0';
        game->projectile_prices[i] = (int32_t)read_le32(header + 0x68 + i * 4);
    }
    memcpy(game->equipment_shop_ids[PIT417_MELEE], header + 0x37, PIT417_SHOP_ITEMS);
    memcpy(game->equipment_shop_ids[PIT417_RANGED], header + 0x74, PIT417_SHOP_ITEMS);
    memcpy(game->equipment_shop_ids[PIT417_ARMOR], header + 0x7b, PIT417_SHOP_ITEMS);
    for (unsigned i = 0; i < PIT417_TAVERN_DRINKS; ++i) {
        memcpy(game->tavern_drink_names[i], header + 0x82 + i * 13, 13);
        game->tavern_drink_names[i][13] = '\0';
        game->tavern_drink_prices[i] = (int32_t)read_le32(header + 0xb6 + i * 4);
    }
    for (unsigned i = 0; i < PIT417_ASSASSIN_TYPES; ++i) {
        game->assassin_ids[i] = read_le16(header + 0x3ee + 2 * i);
        game->assassin_prices[i] = (int32_t)read_le32(header + 0x3f6 + 4 * i);
    }
    game->starting_cash = (int32_t)read_le32(header + 0x406);
    game->player_hit = (int16_t)read_le16(header + 0x40a);
    game->enemy_hit = (int16_t)read_le16(header + 0x40c);
    game->healer_item = header[0xc6];
    game->opaque_option = header[0xc7];
    for (int i = 0; i < 12; ++i) {
        memcpy(game->group_names[i], header + 0x146 + 15 * i, 15);
        game->group_names[i][15] = '\0';
    }
    memcpy(game->enemy_groups, header + 0x1fa, sizeof game->enemy_groups);
    for (int i = 0; i < PIT417_MAGIC_CLASSES; ++i) {
        memcpy(game->magic_class_names[i], header + 0xc8 + 17 * i, 17);
        game->magic_class_names[i][17] = '\0';
    }
    memcpy(game->magic_shop_ids, header + 0x12e, sizeof game->magic_shop_ids);
    game->file = file;
    return true;
}

bool pit417_read_catalog(const struct pit417_game *game, enum pit417_catalog catalog,
    unsigned index, char *record, size_t size)
{
    if ((unsigned)catalog >= PIT417_CATALOG_COUNT || index >= record_count[catalog]
        || size != record_size[catalog])
        return false;
    long offset = game->table_offsets[catalog] + index * (long)size;
    return fseek(game->file, offset, SEEK_SET) == 0 && read_exact(game->file, record, size);
}

unsigned pit417_count_assassins(const struct pit417_profile *profile)
{
    unsigned total = 0;
    for (unsigned i = 0; i < PIT417_ASSASSIN_TYPES; ++i)
        total += (uint8_t)profile->bytes[PIT417_PROFILE_ASSASSINS + i];
    return total;
}

bool pit417_read_profile_image(FILE *file, unsigned number, struct pit417_profile *profile)
{
    if (!number || number > INT16_MAX)
        return false;
    long offset = (number - 1L) * PIT417_PROFILE_SIZE;
#ifdef _WIN32
    /* Even unbuffered UCRT fread can read ahead on the last byte of a
     * 293-byte profile. Flush pending output and discard any input buffer
     * before reading exactly the locked range through the descriptor. */
    int fd = _fileno(file);
    if (fseek(file, 0, SEEK_END) != 0 || _lseek(fd, offset, SEEK_SET) != offset
        || _read(fd, profile->bytes, sizeof profile->bytes) != sizeof profile->bytes)
        return false;
#else
    if (fseek(file, offset, SEEK_SET) != 0 || !read_exact(file, profile->bytes, sizeof profile->bytes))
        return false;
#endif
    return read_le16(profile->bytes + PIT417_PROFILE_NUMBER) == number;
}

bool pit417_read_profile(FILE *file, unsigned number, struct pit417_profile *profile)
{
    return pit417_read_profile_image(file, number, profile)
        && pit417_check_record(profile->bytes, sizeof profile->bytes);
}

bool pit417_has_magic(const struct pit417_profile *profile, unsigned item)
{
    return item < PIT417_MAGIC_ITEMS
        && ((uint8_t)profile->bytes[PIT417_PROFILE_MAGIC + item / 8] & (1U << (item % 8))) != 0;
}

unsigned pit417_count_magic(const struct pit417_profile *profile)
{
    unsigned count = 0;
    for (unsigned item = 0; item < PIT417_MAGIC_ITEMS; ++item)
        count += pit417_has_magic(profile, item);
    return count;
}

bool pit417_set_magic(struct pit417_profile *profile, unsigned item, bool owned)
{
    if (item >= PIT417_MAGIC_ITEMS)
        return false;
    char *slot = profile->bytes + PIT417_PROFILE_MAGIC + item / 8;
    uint8_t mask = 1U << (item % 8);
    uint8_t bits = (uint8_t)*slot;
    *slot = (char)(owned ? bits | mask : bits & ~mask);
    profile->bytes[PIT417_PROFILE_MAGIC_COUNT] = (char)pit417_count_magic(profile);
    return true;
}
