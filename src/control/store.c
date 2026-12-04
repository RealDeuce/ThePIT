#include "store.h"

#include <string.h>

#include "packedio.h"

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

static bool reset_player_nodes(void)
{
    static const char empty[3 + 501 * 4 + 500 * 56];
    return pit417_editor_write_file(NULL, "MLTNODE.LST", empty, 4 + 501 * 27, true, NULL)
        && pit417_editor_write_file(NULL, "CHATNODE.LST", empty, sizeof empty, true, NULL);
}

bool control_reset_data(enum control_reset operation)
{
    if (operation == CONTROL_RESET_NODES)
        return reset_player_nodes();
    if (operation == CONTROL_RESET_IMMORTALS)
        return pit417_editor_remove_file(NULL, "IMMORTAL.DAT");

    static const char *const files[] = {
        "PLAYER.LST", "PLAYER.DAT", "RANK.DAT", "TODAY.LOG", "YESTR.LOG"
    };
    char header[27];
    if (!pit417_editor_read_record(NULL, "PITDAT.DAT", header, sizeof header, "PITDAT", 400, true))
        return false;
    memset(header + 8, 0, 4);
    const char cleared_date[] = {1, 1, 80, 0};
    memcpy(header + 12, cleared_date, sizeof cleared_date);
    memcpy(header + 16, cleared_date, sizeof cleared_date);
    memset(header + 21, 0, 4);
    pit417_checksum_record(header, sizeof header);
    if (!reset_player_nodes())
        return false;
    for (size_t i = 0; i < sizeof files / sizeof *files; ++i) {
        if (!pit417_editor_remove_file(NULL, files[i]))
            return false;
    }
    return pit417_editor_write_file(NULL, "PITDAT.DAT", header, sizeof header, true, NULL);
}
