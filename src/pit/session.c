#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "OpenDoor.h"
#ifdef ODPLAT_NIX
#include <langinfo.h>
#include <locale.h>
#include <unistd.h>
#else
#include "ODStat.h"
#endif
#include "genwrap.h"
#include "music.h"
#include "packedio.h"
#include "ansi.h"
#include "bulletin.h"
#include "ega.h"
#include "ega_disp.h"
#include "pterm_ui.h"
#include "version.h"

static struct session *open_session;

enum {
    PTERM_TIME_EXPIRED = 0x06, PTERM_INACTIVE = 0x07,
    PTERM_SYSOP_HELP = 0x08, PTERM_SYSOP_STATUS = 0x09,
    PTERM_TIME_ADD = 0x0a, PTERM_TIME_SUBTRACT = 0x0b, PTERM_SYSOP_DROP = 0x0c,
    PTERM_SYSOP_CHAT = 0x0d, PTERM_CLOSE_CHAT = 256,
    PTERM_TIME_STEP_MINUTES = 5, PTERM_MAX_MINUTES = 720
};

static void queue_operator_key(struct session *session, uint16_t scan)
{
    if (session->pterm_operator_count < sizeof session->pterm_operator_keys / sizeof scan)
        session->pterm_operator_keys[session->pterm_operator_count++] = scan;
}

#ifndef ODPLAT_NIX
static const WORD operator_keys[] = {OD_KEY_F1 << 8, OD_KEY_F2 << 8, OD_KEY_F3 << 8,
    OD_KEY_F4 << 8, OD_KEY_F5 << 8, OD_KEY_F10 << 8};
static void service_ansi_operator(struct session *session);

static WORD keep_non_pit_key(WORD key)
{
    for (unsigned i = 0; i < sizeof operator_keys / sizeof operator_keys[0]; ++i)
        if (key == operator_keys[i])
            return 0;
    return key;
}

static void ODCALLBACK pit_personality(BYTE operation)
{
    if (operation == PEROP_INITIALIZE || operation == PEROP_DEINITIALIZE) {
        for (unsigned i = 0; i < sizeof operator_keys / sizeof operator_keys[0]; ++i) {
            if (operation == PEROP_INITIALIZE)
                ODStatAddKey(operator_keys[i]);
            else
                ODStatRemoveKey(operator_keys[i]);
        }
        return;
    }
    if (!open_session)
        return;
    if (operation == PEROP_CUSTOMKEY) {
        if (!keep_non_pit_key(od_control.od_last_hot))
            queue_operator_key(open_session, od_control.od_last_hot);
        return;
    }
    if (open_session->ega || (operation != PEROP_DISPLAY1 && operation != PEROP_UPDATE1))
        return;
    struct pit417_cell *row = open_session->status_row;
    char time[12];
    unsigned long minutes = pit417_remaining_seconds() / 60;
    snprintf(time, sizeof time, "%3lu mins", minutes > 999 ? 999UL : minutes);
    for (int i = 0; i < 8; ++i) {
        row[54 + i].character = time[i];
        row[54 + i].attribute = 0x4f;
    }
    ODScrnPutText(1, PIT417_ROWS, PIT417_COLUMNS, PIT417_ROWS, row);
}
#endif

enum launch_mode { LAUNCH_BBS, LAUNCH_LOCAL, LAUNCH_STDIO };

struct options {
    enum launch_mode mode;
    bool no_music, demo, local_text;
    unsigned node;
    const char *game_name, *drop_path;
};

static bool parse_options(struct options *options, int argc, char **argv)
{
    options->node = PIT417_NODE_MAX + 1;
    for (int i = 1; i < argc; ++i) {
        const char *arg = argv[i];
        if (!stricmp(arg, "/LOCAL")) {
            if (options->mode == LAUNCH_STDIO)
                return false;
            options->mode = LAUNCH_LOCAL;
#ifdef ODPLAT_NIX
        } else if (!stricmp(arg, "/STDIO")) {
            if (options->mode == LAUNCH_LOCAL)
                return false;
            options->mode = LAUNCH_STDIO;
#endif
        } else if (!stricmp(arg, "/NOMUSIC"))
            options->no_music = true;
        else if (!stricmp(arg, "/TEXT"))
            options->local_text = true;
        else if (!stricmp(arg, "/DEMO"))
            options->demo = true;
        else if (!strnicmp(arg, "/NODE", 5)) {
            const char *number = arg + 5;
            if (*number == '=')
                ++number;
            char *end;
            if (*number < '0' || *number > '9')
                return false;
            unsigned long node = strtoul(number, &end, 10);
            if (*end || node > PIT417_NODE_MAX)
                return false;
            options->node = (unsigned)node;
        } else if (!strnicmp(arg, "/GAME=", 6))
            options->game_name = arg + 6;
        else if (!strnicmp(arg, "/PATH=", 6))
            options->drop_path = arg + 6;
        else
            return false;
    }
    if (options->node > PIT417_NODE_MAX)
        options->node = options->mode == LAUNCH_BBS ? 1 : 0;
    return true;
}

static bool expand_drop_path(char *path, size_t size, const char *setting,
    const char *override, unsigned node)
{
    size_t length = 0;
    bool expanded = false;
    for (const char *p = setting; *p; ++p) {
        const char *part = p;
        size_t count = 1;
        char number[4];
        int token = *p == '%' ? toupper((unsigned char)p[1]) : 0;
        if (token == 'P' || token == 'N' || token == 'Z') {
            if (token == 'P')
                part = override ? override : "";
            else {
                snprintf(number, sizeof number, token == 'Z' ? "%03u" : "%u", node);
                part = number;
            }
            ++p;
            count = strlen(part);
            expanded = true;
        }
        if (count >= size - length)
            return false;
        memcpy(path + length, part, count);
        length += count;
    }
    path[length] = '\0';
    if (!expanded && override) {
        if (strlen(override) >= size)
            return false;
        strcpy(path, override);
    }
#ifdef ODPLAT_NIX
    if (expanded || !override) {
        for (char *p = path; *p; ++p)
            if (*p == '\\')
                *p = '/';
    }
#endif
    return true;
}

/* These original formats and numbered CHAIN files are absent in OpenDoors. */
static bool load_legacy_drop(const struct pit417_config *config, FILE *file)
{
    char record[1025];
    bool pcboard = config->drop_type == PIT417_PCBOARD;
    size_t bytes = fread(record, 1, pcboard ? 126 : sizeof record - 1, file);
    bool read = !ferror(file) && (pcboard || fgetc(file) == EOF) && !ferror(file);
    if (fclose(file) != 0 || !read)
        return false;
    record[bytes] = '\0';

    unsigned long baud;
    long port, minutes;
    if (pcboard) {
        if (bytes < 126)
            return false;
        od_control.user_num = read_le16(record + 23);
        record[23] = '\0';
        baud = strtoul(record + 18, NULL, 10);
        port = record[125] - '0';
        od_control.user_security = 10;
        minutes = (int16_t)read_le16(record + 109);
        snprintf(od_control.user_name, sizeof od_control.user_name, "%.25s", record + 84);
    } else {
        char *fields[21];
        bool gt = config->drop_type == PIT417_GTUSER;
        unsigned count = gt ? 9 : 21;
        char *p = record;
        for (unsigned i = 0; i < count; ++i) {
            fields[i] = p;
            char *end = strchr(p, gt ? ' ' : '\n');
            if (!end && i + 1 < count)
                return false;
            if (end) {
                *end = '\0';
                if (!gt && end > p && end[-1] == '\r')
                    end[-1] = '\0';
                p = end + 1;
            }
        }
        if (gt) {
            snprintf(od_control.user_name, sizeof od_control.user_name, "%s %s", fields[1], fields[2]);
            baud = strtoul(fields[4], NULL, 10);
            port = config->gt_com;
            minutes = strtol(fields[8], NULL, 10);
            od_control.user_security = strcmp(fields[3], "SY") == 0 ? 255 : 10;
        } else {
            snprintf(od_control.user_handle, sizeof od_control.user_handle, "%.35s", fields[1]);
            snprintf(od_control.user_name, sizeof od_control.user_name, "%.35s", fields[2]);
            baud = strtol(fields[14], NULL, 10) ? strtoul(fields[19], NULL, 10) : 0;
            port = strtol(fields[20], NULL, 10);
            od_control.user_num = (uint16_t)strtoul(fields[0], NULL, 10);
            od_control.user_security = (uint16_t)strtoul(fields[10], NULL, 10);
            double seconds = strtod(fields[15], NULL);
            if (!(seconds >= 0 && seconds < 60.0 * (INT16_MAX + 1L)))
                return false;
            minutes = (long)(seconds / 60);
        }
    }
    if ((!od_control.user_name[0] && !od_control.user_handle[0]) || minutes < 0 || minutes > INT16_MAX
        || baud > 115200 || (baud && (port < 1 || port > 8)))
        return false;
    od_control.od_info_type = CUSTOM;
    od_control.port = baud ? port - 1 : -1;
    od_control.od_force_local = baud == 0;
    od_control.baud = baud;
    od_control.user_timelimit = minutes;
    return true;
}

#ifdef ODPLAT_DOS32
static long configured_serial_port(unsigned drop_type)
{
    static const unsigned port_line[] = {1, 29, 0, 4, 4, 6, 0, 21, 0};
    if (od_control.od_info_type == CUSTOM)
        return od_control.port + 1;
    if (drop_type == PIT417_WILDCAT)
        drop_type = PIT417_DOOR_SYS;
    if (drop_type >= sizeof port_line / sizeof port_line[0])
        return 0;
    FILE *file = fopen(od_control.info_path, "r");
    if (!file)
        return 0;
    char text[128];
    long port = 0;
    for (unsigned line = 1; line <= port_line[drop_type]; ++line) {
        if (!fgets(text, sizeof text, file) || (!strchr(text, '\n') && !feof(file)))
            break;
        if (line == port_line[drop_type]) {
            const char *number = text;
            if (drop_type != PIT417_SFDOORS && drop_type != PIT417_CHAIN) {
                while (isspace((unsigned char)*number))
                    ++number;
                if (strnicmp(number, "COM", 3) != 0)
                    break;
                number += 3;
            }
            port = strtol(number, NULL, 10);
        }
    }
    fclose(file);
    return port;
}
#endif

static bool graphics_requested(const struct pit417_config *config, const struct options *options)
{
    unsigned monitor = config->monitor;
    return options->mode != LAUNCH_STDIO && !options->local_text && !config->ansi_only
        && (monitor == 0 || monitor == 3 || monitor == 4);
}

static void prefer_local_window(const struct pit417_config *config, const struct options *options)
{
    if (options->mode != LAUNCH_LOCAL || !graphics_requested(config, options)
            || getenv("OPENDOORS_LOCAL_DISPLAY"))
        return;
#ifdef ODPLAT_NIX
    /* A SyncTERM Shell connection uses the terminal protocol over its PTY. */
    const char *terminal = getenv("TERM");
    if (terminal && !stricmp(terminal, "syncterm"))
        return;
    const char *x11 = getenv("DISPLAY"), *wayland = getenv("WAYLAND_DISPLAY");
    const char *wayland_socket = getenv("WAYLAND_SOCKET");
    if ((x11 && *x11) || (wayland && *wayland) || (wayland_socket && *wayland_socket))
        setenv("OPENDOORS_LOCAL_DISPLAY", "window", 0);
#elif defined(ODPLAT_WIN32)
    _putenv("OPENDOORS_LOCAL_DISPLAY=window");
#endif
}

#ifdef ODPLAT_NIX
static bool local_display_uses_tty(void)
{
    /* Match the OpenDoors selection for an interactive local display. */
    const char *display = getenv("OPENDOORS_LOCAL_DISPLAY");
    return (!display || !strcmp(display, "tty"))
        && isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}
#endif

static const unsigned drop_formats[PIT417_DROP_COUNT] = {
    DOORSYS_GAP, CALLINFO, CUSTOM, DORINFO1, DORINFO1, SFDOORSDAT,
    CUSTOM, CHAINTXT, CUSTOM, DOOR32SYS, BBSDEVDRP, DOORDROPINI, DOORSYS_GAP
};

static bool select_drop_file(const struct pit417_config *config, const struct options *options)
{
    /* Only expose the selected launcher path to OpenDoors. */
    for (unsigned type = 0; type < PIT417_DROP_COUNT; ++type) {
        const char *env = pit417_drop_env(type);
        if (!env || (options->mode == LAUNCH_BBS && type == config->drop_type) || !getenv(env))
            continue;
#ifdef ODPLAT_WIN32
        if (_putenv_s(env, "") != 0)
#else
        if (unsetenv(env) != 0)
#endif
            return false;
    }
    if (options->mode != LAUNCH_BBS)
        return true;
    if (config->drop_type >= PIT417_DROP_COUNT)
        return false;

    const char *env = pit417_drop_env(config->drop_type);
    if (env) {
        const char *path = getenv(env);
        if (path && *path)
            return true;
        fprintf(stderr, "%s requires the BBS to set %s.\n", pit417_door_files[config->drop_type], env);
        return false;
    }

    char path[sizeof od_control.info_path];
    if (!expand_drop_path(path, sizeof path, config->drop_path, options->drop_path, config->node))
        return false;
    const char *name = pit417_door_files[config->drop_type];
    char numbered[16];
    if (config->drop_type == PIT417_DORINFO_NODE) {
        /* OpenDoors recognizes one node character, 0-9 or A-Z. */
        if (config->node > 35)
            return false;
        snprintf(numbered, sizeof numbered, "DORINFO%c.DEF", "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"[config->node]);
        name = numbered;
    } else if (config->drop_type == PIT417_CHAIN_NODE) {
        snprintf(numbered, sizeof numbered, "CHAIN%03u.TXT", config->node);
        name = numbered;
    }
    size_t length = strlen(path);
    const char *slash = length > 0 && path[length - 1] != '/' && path[length - 1] != '\\'
        ? "/" : "";
    if (length + strlen(slash) + strlen(name) >= sizeof od_control.info_path)
        return false;
    snprintf(od_control.info_path, sizeof od_control.info_path, "%s%s%s", path, slash, name);

    /* If the exact file is missing OpenDoors searches for other formats. */
    bool legacy = drop_formats[config->drop_type] == CUSTOM;
#ifdef ODPLAT_NIX
    char *filename = od_control.info_path + length + strlen(slash);
    if (!legacy)
        strlwr(filename);
#endif
    FILE *file = fopen(od_control.info_path, "rb");
#ifdef ODPLAT_NIX
    if (!file && errno == ENOENT) {
        if (legacy)
            strlwr(filename);
        else
            strcpy(filename, name);
        file = fopen(od_control.info_path, "rb");
    }
#endif
    if (!file) {
        perror(od_control.info_path);
        return false;
    }
    if (legacy)
        return load_legacy_drop(config, file);
    return fclose(file) == 0;
}

static bool init_door(const struct pit417_config *config, const struct options *options)
{
    prefer_local_window(config, options);
    od_control.od_force_local = options->mode == LAUNCH_LOCAL;
    od_control.od_node = config->node;
    /* Use ANSI for PIT without writing that choice back to the BBS. */
    od_control.user_ansi = TRUE;
    od_control.user_avatar = FALSE;
    od_control.user_rip = FALSE;
    if (!od_set_overrides(OD_OVERRIDE_GRAPHICS))
        return false;
    if (!select_drop_file(config, options))
        return false;
    if (options->mode == LAUNCH_LOCAL)
        od_control.od_disable |= DIS_NAME_PROMPT;
#ifdef ODPLAT_NIX
    if (options->mode == LAUNCH_STDIO || (od_control.od_force_local && local_display_uses_tty())) {
        /* The native tty renderer translates input and output. Use the
         * OpenDoors stdio transport so PTERM can exchange exact bytes. */
        od_control.od_force_local = FALSE;
        od_control.od_disable |= DIS_INFOFILE | DIS_NAME_PROMPT;
        od_control.od_silent_mode = TRUE;
        od_control.baud = 38400;
        od_control.user_timelimit = 60;
    }
#endif
    if (options->mode == LAUNCH_BBS) {
        /* Generic DOOR.SYS logins must keep using the primary alias. */
        if (config->drop_type != PIT417_WILDCAT)
            od_control.od_disable |= DIS_WILDCAT;
        if (config->flow == 2)
            od_control.od_com_flow_control = COM_RTSCTS_FLOW;
        else if (config->flow == 1)
            od_control.od_com_flow_control = COM_NO_FLOW;
#ifdef ODPLAT_DOS32
        static const DWORD rates[] = {0, 0, 2400, 4800, 9600, 14400, 19200, 38400, 57600, 115200};
        static const BYTE fifo_triggers[] = {0, 0, 1, 4, 8, 14};
        od_control.od_no_fossil = !config->fossil;
        if (config->baud == 0)
            od_control.od_disable |= DIS_BPS_SETTING;
        else if (config->baud >= 2 && config->baud < sizeof rates / sizeof rates[0]
            && !od_control.od_force_local)
            od_control.baud = rates[config->baud];
        if (config->fifo == 1)
            od_control.od_com_no_fifo = TRUE;
        else if (config->fifo >= 2 && config->fifo < sizeof fifo_triggers)
            od_control.od_com_fifo_trigger = fifo_triggers[config->fifo];
        long port = configured_serial_port(config->drop_type);
        if (port >= 1 && port <= 8) {
            od_control.od_com_address = config->base[port - 1];
            od_control.od_com_irq = config->irq[port - 1];
        }
#endif
    }
    strcpy(od_control.od_prog_name, "The PIT!");
    strcpy(od_control.od_prog_version, PIT_VERSION);
#ifndef ODPLAT_NIX
    if (!od_add_personality("ThePIT", 1, PIT417_GAME_ROWS, pit_personality))
        return false;
#endif
    od_init();
    if (options->mode == LAUNCH_BBS) {
        /* OpenDoors can search again if the file disappears during startup. */
        unsigned expected = drop_formats[config->drop_type];
        unsigned actual = od_control.od_info_type;
        if (expected != CUSTOM && actual != expected
            && !(expected == DOORSYS_GAP && (actual == DOORSYS_WILDCAT || actual == DOORSYS_DRWY))) {
            fprintf(stderr, "OpenDoors did not load %s.\n", pit417_door_files[config->drop_type]);
            od_control.od_info_type = NO_DOOR_FILE;
            od_exit(1, FALSE);
            return false;
        }
    }
#ifdef ODPLAT_NIX
    if (options->mode != LAUNCH_BBS && od_control.od_com_method == COM_STDIO && setlocale(LC_CTYPE, "")) {
        od_control.od_cp437_to_utf8_out = !stricmp(nl_langinfo(CODESET), "UTF-8");
        od_set_input_utf8(od_control.od_cp437_to_utf8_out);
    }
#endif
    od_control.od_no_ra_codes = TRUE;
#ifndef ODPLAT_NIX
    od_set_statusline(STATUS_NONE);
#endif
    return true;
}

static void start_operator_display(struct session *session)
{
#ifndef ODPLAT_NIX
    if (!session->remote || od_control.od_silent_mode)
        return;
    struct pit417_text *screen = &session->screen;
    pit417_text_clear(screen);
    if (!pit417_scene(screen, false, 0))
        return;
    char node[4];
    snprintf(node, sizeof node, "%03u", session->config.node);
    pit417_text_write(screen, 1, PIT417_ROWS, 3, node, 0, false, 0x4e);
    char caller[36];
    snprintf(caller, sizeof caller, "%.35s", od_control.user_name);
    pit417_text_write(screen, 1, PIT417_ROWS, 9, caller, 0, false, 0x4e);
    memcpy(session->status_row, screen->pages[1][PIT417_ROWS - 1], sizeof session->status_row);
    screen->operator_view = od_set_personality("ThePIT") != FALSE;
    if (screen->operator_view) {
        /* OpenDoors checks its default bindings before personality hotkeys. */
        memset(od_control.key_status, 0, sizeof od_control.key_status);
        od_control.key_chat = keep_non_pit_key(od_control.key_chat);
        od_control.key_dosshell = keep_non_pit_key(od_control.key_dosshell);
        od_control.key_drop2bbs = keep_non_pit_key(od_control.key_drop2bbs);
        od_control.key_hangup = keep_non_pit_key(od_control.key_hangup);
        od_control.key_moretime = keep_non_pit_key(od_control.key_moretime);
        od_control.key_lesstime = keep_non_pit_key(od_control.key_lesstime);
    }
#else
    (void)session;
#endif
}

static uint8_t mono_attr(uint8_t attr)
{
    if (attr < 0x40)
        return (attr & 0xf) < 9 ? 0x07 : 0x0f;
    if (attr < 0x80)
        return 0x70;
    if (attr < 0xa0)
        return (attr & 0xf) < 9 ? 0x87 : 0x8f;
    return 0xf0;
}

static void show_operator_rows(const struct pit417_text *screen, int top, int bottom,
    struct pit417_cell cells[][PIT417_COLUMNS])
{
#ifndef ODPLAT_NIX
    if (screen->operator_view)
        ODScrnPutText(1, top, PIT417_COLUMNS, bottom, cells[top - 1]);
#else
    (void)screen;
    (void)top;
    (void)bottom;
    (void)cells;
#endif
}

void pit417_ansi_show_cell(const struct pit417_text *screen, int row, int col, struct pit417_cell cell)
{
    if (screen->monochrome)
        cell.attribute = mono_attr(cell.attribute);
    if (!screen->local_only)
        od_puttext(col, row, col, row, &cell);
#ifndef ODPLAT_NIX
    if (screen->operator_view)
        ODScrnPutText(col, row, col, row, &cell);
#endif
}

void pit417_ansi_show(struct pit417_text *screen)
{
    if (open_session && screen == &open_session->screen && open_session->ega) {
        if (pit417_ega_show(open_session))
            return;
        pit417_ega_end(open_session);
    }
    pit417_text_copy(screen, 1, 0, 1, 1, PIT417_GAME_ROWS, PIT417_COLUMNS);
    if (screen->monochrome) {
        for (unsigned row = 0; row < PIT417_GAME_ROWS; ++row) {
            for (unsigned column = 0; column < PIT417_COLUMNS; ++column) {
                struct pit417_cell *cell = &screen->pages[0][row][column];
                cell->attribute = mono_attr(cell->attribute);
            }
        }
    }
    if (!screen->local_only && !od_puttext(1, 1, PIT417_COLUMNS, PIT417_GAME_ROWS, screen->pages[0]))
        od_puttext(1, 1, PIT417_COLUMNS, PIT417_PROMPT_ROW, screen->pages[0]);
    show_operator_rows(screen, 1, PIT417_GAME_ROWS, screen->pages[0]);
}

void pit417_screen_cursor(struct pit417_text *screen, int row, int column)
{
    screen->cursor_row = row;
    screen->cursor_column = column;
    if (open_session && screen == &open_session->screen && open_session->ega)
        return;
    if (!screen->local_only)
        od_set_cursor(row, column);
#ifndef ODPLAT_NIX
    if (screen->operator_view)
        ODScrnSetCursorPos(column < 1 ? 1 : column > PIT417_COLUMNS ? PIT417_COLUMNS : column,
            row < 1 ? 1 : row > PIT417_GAME_ROWS ? PIT417_GAME_ROWS : row);
#endif
}

bool pit417_game_scene(struct pit417_text *screen, bool instructions, unsigned scene)
{
    if (!pit417_scene(screen, instructions, scene))
        return false;
    if (open_session && screen == &open_session->screen && open_session->ega && !instructions)
        return pit417_ega_draw(open_session, scene, false);
    return true;
}

bool pit417_show_scene(struct pit417_text *screen, bool instructions, unsigned scene)
{
    if (!pit417_text_visible(screen))
        return true;
    if (!pit417_game_scene(screen, instructions, scene))
        return false;
    pit417_ansi_show(screen);
    return true;
}

bool pit417_dismiss(struct session *session, int row, int column)
{
    if (!session->pterm) {
        session->ega_dismiss = true;
        bool answered = pit417_ansi_key_at(row, column) != 0;
        session->ega_dismiss = false;
        return answered;
    }
    pit417_screen_cursor(&session->screen, row, column);
    return pit417_pterm_key(session->pterm, false) >= 0;
}

/* The PTERM editor consumes raw keystrokes. Its echo callback only updates the operator display. */
struct edit_field {
    struct session *session;
    struct pit417_text *screen;
    int row, column;
    unsigned width;
    uint8_t attribute;
};

static void echo_operator_field(void *context, const char *text, size_t length)
{
    struct edit_field *field = context;
    struct session *session = field->session;
    if (session->ega) {
        static const struct {
            int row, column, x, y, width;
            unsigned color, background;
        } fields[] = {
            {12, 41, 276, 75, 327, 15, 1},
            {14, 41, 276, 89, 327, 15, 1},
            {15, 41, 276, 103, 327, 15, 1},
            {12, 44, 334, 113, 81, 15, 9},
            {8, 31, 249, 34, 323, 14, 9},
            {9, 31, 249, 45, 323, 14, 9},
            {10, 31, 249, 56, 323, 14, 9},
            {8, 55, 401, 91, 48, 15, 9},
            {13, 44, 278, 91, 140, 15, 1},
            {13, 57, 501, 77, 25, 15, 1},
            {13, 28, 199, 103, 324, 14, 0},
            {16, 47, 369, 124, 35, 14, 0},
            {17, 18, 126, 140, 427, 11, 0},
            {20, 38, 299, 159, 42, 14, 0},
            {12, 38, 250, 95, 322, 14, 9}
        };
        for (unsigned i = 0; i < sizeof fields / sizeof fields[0]; ++i) {
            if (field->row != fields[i].row || field->column != fields[i].column)
                continue;
            int x = fields[i].x, y = fields[i].y, width = fields[i].width;
            char label[81];
            size_t fit = length < sizeof label ? length : sizeof label - 1;
            while (fit && pit417_ega_text_width(session->ega, text, fit) > width)
                --fit;
            memcpy(label, text, fit);
            label[fit] = '\0';
            pit417_ega_fill(session->ega, 1, x, y, x + width - 1, y + 8, fields[i].background);
            pit417_ega_label(session->ega, 1, x, y, 0, label, fields[i].color, 8);
            pit417_ega_show(session);
            break;
        }
        return;
    }
#ifndef ODPLAT_NIX
    if (length > field->width)
        length = field->width;
    struct pit417_cell cells[PIT417_COLUMNS];
    uint8_t attribute = field->screen->monochrome ? mono_attr(field->attribute) : field->attribute;
    for (unsigned i = 0; i < field->width; ++i) {
        cells[i].character = i < length ? text[i] : ' ';
        cells[i].attribute = attribute;
    }
    ODScrnPutText(field->column, field->row, field->column + field->width - 1, field->row, cells);
    pit417_screen_cursor(field->screen, field->row, field->column + length);
#else
    (void)context;
    (void)text;
    (void)length;
#endif
}

bool pit417_pterm_edit_field(struct session *session, char *text, size_t capacity, bool digits,
    int row, int column, unsigned width, uint8_t attribute)
{
    struct edit_field field;
    field.session = session;
    field.screen = &session->screen;
    field.row = row;
    field.column = column;
    field.width = width;
    field.attribute = attribute;
    session->pterm_text_input = !digits;
    bool accepted = pit417_pterm_edit_line_echo(session->pterm, text, capacity, digits,
        field.screen->operator_view ? echo_operator_field : NULL, &field);
    session->pterm_text_input = false;
    return accepted;
}

static void clear_startup_screen(struct pit417_text *screen)
{
    pit417_text_clear(screen);
    if (open_session && screen == &open_session->screen && open_session->ega) {
        pit417_ega_fill(open_session->ega, 1, 0, 0, 639, 187, 0);
        return;
    }
    if (screen->local_only) {
        pit417_ansi_show(screen);
        pit417_screen_cursor(screen, 1, 1);
    } else {
        od_set_attrib(7);
        od_clr_scr();
    }
}

static void show_load_status(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    if (!screen->operator_view || !pit417_scene(screen, false, 2))
        return;
    char field[40];
    pit417_text_write(screen, 1, 15, 25, "THE PIT V" PIT_VERSION " - GAME LOAD STATUS", 0, false, 0x4f);
    snprintf(field, sizeof field, "%.35s", od_control.user_name);
    pit417_text_write(screen, 1, 17, 24, field, 0, false, 0x4b);
    snprintf(field, sizeof field, "%03u [%s Play Active]", session->config.node,
        session->config.multiline ? "Multiline" : "Single Line");
    pit417_text_write(screen, 1, 18, 24, field, 0, false, 0x4b);
    bool serial = od_control.od_com_method != COM_SOCKET && od_control.od_com_method != COM_STDIO;
    const char *transport = od_control.od_com_method == COM_FOSSIL ? "Active" : serial ? "Inactive" : "  N/A";
    pit417_text_write(screen, 1, 20, 24, transport, 0, false, 0x4b);
    if (serial && od_control.port >= 0) {
        snprintf(field, sizeof field, "%d", (int)od_control.port + 1);
        pit417_text_write(screen, 1, 21, 24, field, 0, false, 0x4b);
#ifdef ODPLAT_DOS32
        snprintf(field, sizeof field, "IRQ %u", (unsigned)od_control.od_com_irq);
        pit417_text_write(screen, 1, 22, 24, field, 0, false, 0x4b);
        snprintf(field, sizeof field, "%04XH", (unsigned)(uint16_t)od_control.od_com_address);
        pit417_text_write(screen, 1, 23, 24, field, 0, false, 0x4b);
#endif
    } else {
        for (int row = 21; row <= 23; ++row)
            pit417_text_write(screen, 1, row, 24, "  N/A", 0, false, 0x4b);
    }
    if (serial && !(od_control.od_disable & DIS_BPS_SETTING)) {
        snprintf(field, sizeof field, "%lu Baud", (unsigned long)od_control.baud);
        pit417_text_write(screen, 1, 20, 56, field, 0, false, 0x4b);
    } else
        pit417_text_write(screen, 1, 20, 56, serial ? "Auto Detect" : "Socket", 0, false, 0x4b);
    if (serial)
        snprintf(field, sizeof field, "%lu Baud", (unsigned long)od_control.od_connect_speed);
    else
        snprintf(field, sizeof field, "N/A");
    pit417_text_write(screen, 1, 21, 56, field, 0, false, 0x4b);
    pit417_text_write(screen, 1, 22, 56, session->config.multiline ? "File Locking" : "None", 0, false, 0x4b);
#ifdef ODPLAT_WIN32
    pit417_text_write(screen, 1, 23, 56, "Windows", 0, false, 0x4b);
#endif
    show_operator_rows(screen, 14, PIT417_GAME_ROWS, screen->pages[1]);
}

static void show_connection_status(struct pit417_text *screen, unsigned scene)
{
    if (screen->operator_view && pit417_scene(screen, false, scene))
        show_operator_rows(screen, 5, 7, screen->pages[1]);
}

static bool show_ega_opening(struct session *session, const char *login)
{
    if (!pit417_ega_draw(session, 0, true))
        return false;
    pit417_ega_footer(session, login);
    if (!pit417_ega_draw(session, 2, false))
        return false;
    char label[54];
    pit417_ega_font(session->ega, "MENU9.FNT");
    pit417_ega_button(session->ega, 1, 21, 80, 619, 90, 0, 14, 4, "THE PIT v" PIT_VERSION " - GAME LOAD STATUS");
    pit417_ega_font(session->ega, "CHG9.FNT");
    pit417_ega_label(session->ega, 1, 163, 99, 0, login, 12, 12);
    snprintf(label, sizeof label, "%03u[%s Play Active]", session->config.node,
        session->config.multiline ? "Multiline" : "Single Line");
    pit417_ega_label(session->ega, 1, 163, 110, 0, label, 12, 12);
    for (int y = 131; y <= 164; y += 11)
        pit417_ega_label(session->ega, 1, 183, y, 0, "  N/A", 12, 12);
    pit417_ega_label(session->ega, 1, 485, 131, 0, "Local/Sysop Play Active", 12, 12);
    pit417_ega_label(session->ega, 1, 485, 142, 0, "Local/Sysop Play Active", 12, 12);
    pit417_ega_label(session->ega, 1, 485, 153, 0, "None", 12, 12);
    pit417_ega_label(session->ega, 1, 485, 164, 0,
        session->config.multiline ? "Internal File Locking" : "None", 12, 12);
    return pit417_ega_draw(session, 3, false) && pit417_ega_show(session);
}

static void show_opening(struct session *session, bool text_only)
{
    struct pit417_text *screen = &session->screen;
    if (text_only) {
        pit417_text_write(screen, 1, 2, 2, "Press <Space Bar> to continue.", 78, true, 0x1f);
        pit417_text_write(screen, 1, 3, 2, "", 78, false, 0x17);
    }
    if (text_only || !session->remote || screen->monochrome) {
        pit417_ansi_show(screen);
        pit417_screen_cursor(screen, 1, 1);
        return;
    }

    /* SyncTERM recognizes the 4.17 invitation by its exact ANSI sequence. */
    static const unsigned colors[] = {0, 4, 2, 6, 1, 5, 3, 7};
    unsigned previous = 256;
    for (unsigned row = 0; row < 4; ++row) {
        char line[PIT417_COLUMNS * 16 + 16];
        size_t length = snprintf(line, sizeof line, "\033[%u;1H", row + 1);
        for (unsigned col = 0; col < PIT417_COLUMNS; ++col) {
            struct pit417_cell cell = screen->pages[1][row][col];
            unsigned attr = cell.attribute;
            if (attr != previous) {
                length += snprintf(line + length, sizeof line - length, "\033[0;%s%s%u;%um",
                    attr & 8 ? "1;" : "", attr & 128 ? "5;" : "",
                    30 + colors[attr & 7], 40 + colors[(attr >> 4) & 7]);
                previous = attr;
            }
            line[length++] = cell.character ? cell.character : ' ';
        }
        line[length] = '\0';
        od_disp_emu(line, TRUE);
    }
    od_disp_emu("\033[1;1H\033[1;1H", TRUE);
}

static void print_message(const char *message)
{
    od_clr_scr();
    od_set_attrib(7);
    od_disp_emu(message, TRUE);
    od_disp_emu("\r\n", TRUE);
}

static void pterm_handoff(struct session *session, bool normal)
{
    static const char reset[] = "\033[0;37;40m";
    static const char clear[] = "\033[2J";
    static const char returning[] = "RETURNING YOU TO THE SYSTEM...\r\n";
    if (!od_carrier())
        return;
    od_disp(reset, sizeof reset - 1, FALSE);
    /* A zero time limit at login leaves PTERM's notice on the text screen. */
    if (session->departure_event != PTERM_TIME_EXPIRED)
        od_disp(clear, sizeof clear - 1, FALSE);
    if (normal)
        od_disp(returning, sizeof returning - 1, FALSE);
    if (session->departure_event == PTERM_TIME_EXPIRED)
        od_sleep(3000);
}

static void text_at(struct pit417_text *screen, int row, int col, const char *string, uint8_t attr)
{
    pit417_text_write(screen, 1, row, col, string, 0, false, attr);
}

#ifndef ODPLAT_NIX
static void draw_ansi_field(const char *text, unsigned length,
    int row, int column, unsigned width, uint8_t attribute)
{
    struct pit417_cell cells[PIT417_COLUMNS];
    for (unsigned i = 0; i < width; ++i) {
        cells[i].character = i < length ? text[i] : ' ';
        cells[i].attribute = attribute;
    }
    od_puttext(column, row, column + width - 1, row, cells);
    ODScrnPutText(column, row, column + width - 1, row, cells);
}

static unsigned edit_operator_ansi_field(struct pit417_text *screen, char *text, int row, int column,
    unsigned width, bool digits, uint8_t normal, uint8_t editing)
{
    /* Keep operator hotkeys responsive while the caller is in a field. */
    char input[36];
    unsigned length = strlen(text);
    if (length > width)
        length = width;
    memcpy(input, text, length);
    input[length] = '\0';
    unsigned cursor = length;
    bool insert = true;
    unsigned result = EDIT_RETURN_CANCEL;
    tODInputEvent event;
    do {
        draw_ansi_field(input, length, row, column, width, editing);
        pit417_screen_cursor(screen, row, column + cursor);
        if (!pit417_ansi_input(&event, OD_NO_TIMEOUT, GETIN_NORMAL))
            return result;
        unsigned char key = event.chKeyPress;
        if (event.EventType == EVENT_EXTENDED_KEY) {
            switch (key) {
            case OD_KEY_LEFT: if (cursor) --cursor; break;
            case OD_KEY_RIGHT: if (cursor < length) ++cursor; break;
            case OD_KEY_HOME: cursor = 0; break;
            case OD_KEY_END: cursor = length; break;
            case OD_KEY_INSERT: insert = !insert; break;
            case OD_KEY_DELETE:
                if (cursor < length) {
                    memmove(input + cursor, input + cursor + 1, length - cursor);
                    --length;
                }
                break;
            }
        } else if (key == 27) {
            break;
        } else if (key == '\r' || key == 26) {
            memcpy(text, input, length + 1);
            result = EDIT_RETURN_ACCEPT;
            break;
        } else if (key == 25) {
            input[0] = '\0';
            cursor = length = 0;
        } else if (key == '\b') {
            if (cursor) {
                --cursor;
                memmove(input + cursor, input + cursor + 1, length - cursor);
                --length;
            }
        } else if ((digits ? (key >= '0' && key <= '9') : (key >= ' ' && key != 127))
            && cursor < width && (!insert || length < width)) {
            if (cursor == length)
                input[++length] = '\0';
            else if (insert) {
                memmove(input + cursor + 1, input + cursor, length + 1 - cursor);
                ++length;
            }
            input[cursor++] = key;
        }
    } while (true);
    draw_ansi_field(text, strlen(text), row, column, width, normal);
    pit417_screen_cursor(screen, row, column + strlen(text));
    return result;
}
#endif

unsigned pit417_ansi_edit_line(struct pit417_text *screen, char *text, int row, int column,
    unsigned width, bool digits, uint8_t normal, uint8_t editing)
{
    char mask[36];
    if (width == 0 || width >= sizeof mask)
        return EDIT_RETURN_ERROR;
    memset(mask, digits ? '#' : '*', width);
    mask[width] = '\0';
    if (screen->monochrome) {
        normal = mono_attr(normal);
        editing = mono_attr(editing);
    }
#ifndef ODPLAT_NIX
    if (screen->operator_view)
        return edit_operator_ansi_field(screen, text, row, column, width, digits, normal, editing);
#endif
    return od_edit_str(text, mask, row, column, normal, editing, ' ',
        EDIT_FLAG_EDIT_STRING | EDIT_FLAG_KEEP_BLANK | EDIT_FLAG_ALLOW_CANCEL | EDIT_FLAG_SHOW_SIZE
        | (digits ? EDIT_FLAG_NORMAL : EDIT_FLAG_CP437));
}

static bool edit_signup_field(struct pit417_text *screen, char *text, int row)
{
    if (open_session->ega) {
        int y = row == 12 ? 75 : row == 14 ? 89 : 103;
        return pit417_ega_edit(open_session, text, 35, false, 276, y, 327, 15, 1) == EDIT_RETURN_ACCEPT;
    }
    if (pit417_ansi_edit_line(screen, text, row, 41, 35, false, 14, 14) != EDIT_RETURN_ACCEPT)
        return false;
    pit417_text_write(screen, 1, row, 41, text, 35, false, 30);
    pit417_ansi_show(screen);
    return true;
}

uint32_t pit417_ansi_session_milliseconds(void)
{
    tODMilliSec seconds = 0;
    WORD milliseconds = 0;
    od_get_time(&seconds, &milliseconds);
    return seconds * 1000 + milliseconds;
}

uint32_t pit417_remaining_seconds(void)
{
    tODMilliSec seconds, elapsed = 0;
    INT source = od_get_time_budget(&seconds, &elapsed, NULL);
    if (source > OD_TIME_UNLIMITED && !(od_control.od_disable & DIS_TIMEOUT))
        return seconds;

    /* PTERM handles minute expiry itself. OpenDoors omits that balance
     * from the budget but still enforces a launcher's exact deadline. */
    int minutes = od_control.user_timelimit;
    if (minutes <= 0)
        return 0;
    if (source > OD_TIME_UNLIMITED && seconds <= 60UL * minutes)
        return seconds;
    return 60UL * minutes - elapsed % 60;
}

int pit417_ansi_key_at(int row, int col)
{
    if (open_session)
        pit417_screen_cursor(&open_session->screen, row, col);
    else
        od_set_cursor(row, col);
    return toupper(pit417_ansi_key());
}

bool pit417_ansi_input(tODInputEvent *event, tODMilliSec timeout, WORD flags)
{
    if (open_session && open_session->ega && !open_session->remote) {
        struct session *session = open_session;
        uint32_t start = pit417_ansi_session_milliseconds();
        uint32_t wait = timeout;
        int minutes = od_control.user_timelimit;
        for (;;) {
            struct pit417_ega_event input;
            int received = pit417_ega_read_event(session->ega_display, &input, wait > 250 ? 250 : wait);
            unsigned key = received > 0 ? input.key : 0;
            if (received < 0 || input.closed || key == (OD_KEY_F5 << 8)) {
                if (received < 0 || input.closed)
                    pit417_ega_end(session);
                od_exit(0, FALSE);
                return false;
            }
            if (minutes != od_control.user_timelimit) {
                minutes = od_control.user_timelimit;
                pit417_ega_show(session);
            } else if (input.moved && pit417_ega_mouse_enabled(session)
                    && pit417_ega_pointer_visible(session->ega)) {
                pit417_ega_show(session);
            }
            if (received > 0 && !key && input.click && input.x >= 0 && input.y >= 0
                    && pit417_ega_mouse_enabled(session))
                key = session->ega_dismiss ? ' ' : pit417_ega_click(session->ega, input.x, input.y);
            if (key) {
                memset(event, 0, sizeof *event);
                event->EventType = key > UCHAR_MAX ? EVENT_EXTENDED_KEY : EVENT_CHARACTER;
                event->chKeyPress = key > UCHAR_MAX ? key >> 8 : key;
                return true;
            }
            if (timeout != OD_NO_TIMEOUT) {
                uint32_t elapsed = pit417_ansi_session_milliseconds() - start;
                if (elapsed >= timeout)
                    return false;
                wait = timeout - elapsed;
            }
        }
    }
#ifndef ODPLAT_NIX
    if (open_session && open_session->screen.operator_view && !open_session->screen.local_only) {
        uint32_t started = pit417_ansi_session_milliseconds();
        tODMilliSec wait = timeout;
        do {
            service_ansi_operator(open_session);
            bool received = od_get_input(event, wait > 50 ? 50 : wait, flags);
            service_ansi_operator(open_session);
            if (received)
                return true;
            if (timeout != OD_NO_TIMEOUT) {
                uint32_t elapsed = pit417_ansi_session_milliseconds() - started;
                if (elapsed >= timeout)
                    return false;
                wait = timeout - elapsed;
            }
        } while (true);
    }
#endif
    return od_get_input(event, timeout, flags) != FALSE;
}

int pit417_ansi_key(void)
{
    if (!open_session || (!open_session->screen.operator_view && !open_session->ega))
        return (unsigned char)od_get_key(TRUE);
    tODInputEvent input;
    while (pit417_ansi_input(&input, OD_NO_TIMEOUT, GETIN_RAW))
        if (input.EventType == EVENT_CHARACTER && input.chKeyPress != '\n')
            return (unsigned char)input.chKeyPress;
    return 0;
}

int pit417_ansi_answer(const char *choices)
{
    if (!open_session || (!open_session->screen.operator_view && !open_session->ega))
        return toupper((unsigned char)od_get_answer(choices));
    int key;
    while ((key = toupper(pit417_ansi_key())) != 0)
        if (strchr(choices, key))
            return key;
    return 0;
}

int pit417_ansi_list_key_at(int row, int col)
{
    pit417_screen_cursor(&open_session->screen, row, col);
    tODInputEvent input;
    if (!pit417_ansi_input(&input, OD_NO_TIMEOUT, GETIN_NORMAL))
        return -1;
    if (input.EventType == EVENT_CHARACTER)
        return toupper((unsigned char)input.chKeyPress);
    if (input.chKeyPress == OD_KEY_UP)
        return '8';
    if (input.chKeyPress == OD_KEY_DOWN)
        return '2';
    return 0;
}

static bool yes(int row, int col)
{
    pit417_screen_cursor(&open_session->screen, row, col);
    return pit417_ansi_answer("YN") == 'Y';
}

static int menu_style_for_key(int key)
{
    return key == 'R' ? 1 : key == 'N' ? 2 : 0;
}

int pit417_ansi_prompt(struct pit417_text *screen, bool show_time)
{
    char keys[75] = "<";
    for (unsigned i = 0; i < screen->action_count; ++i) {
        unsigned key = screen->actions[i].key;
        if (key < 32 || key > 126 || strchr(keys, key))
            continue;
        unsigned length = strlen(keys);
        keys[length] = key;
        keys[length + 1] = ',';
        keys[length + 2] = '\0';
    }
    size_t length = strlen(keys);
    if (length > 1)
        keys[length - 1] = '\0';
    strcat(keys, ">,<?>Menu? ");
    if (show_time) {
        char clock[20];
        unsigned long remaining = pit417_remaining_seconds();
        snprintf(clock, sizeof clock, "<TL:%02lu:%02lu:%02lu>", remaining / 3600,
            remaining / 60 % 60, remaining % 60);
        text_at(screen, PIT417_PROMPT_ROW, 1, clock, 15);
    }
    int column = show_time ? 14 : 1;
    text_at(screen, PIT417_PROMPT_ROW, column, keys, 11);
    return column + (int)strlen(keys);
}

static void put_name(char *field, const char *name)
{
    memset(field, 0, PIT417_PLAYER_NAME_SIZE);
    memcpy(field, name, strlen(name));
}

static void trim_alias(char *alias)
{
    size_t length = strlen(alias);
    while (length > 0 && strchr(" !#$%&*,.:;=@^|", (unsigned char)alias[length - 1]))
        alias[--length] = '\0';
}

enum pit417_player_result pit417_save_session_player(struct session *session)
{
    enum pit417_player_result result = pit417_save_player(session->config.multiline,
        &session->saved, &session->player);
    if (result == PIT417_PLAYER_OK)
        session->saved = session->player;
    return result;
}

static bool pterm_music(const struct pit417_pterm *link, unsigned track)
{
    if (link->packet) {
        const char *song = pit_song_sequence(track);
        return song && pit417_pterm_raw(link, song, strlen(song));
    }
    pit_play_song(track, false, true);
    return true;
}

void pit417_ansi_music(const struct session *session, unsigned track)
{
    const char *player = session->player.bytes;
    if (session->no_music || !player[PIT417_PROFILE_SOUND] || !player[PIT417_PROFILE_MUSIC])
        return;
    if (session->pterm) {
        pterm_music(session->pterm, track);
        return;
    }
    if (!session->remote) {
        if (session->ega)
            pit_play_ega_song(track);
        else
            pit_play_song(track, true, true);
        return;
    }

    static const char position[] = "\033[24;1H";
    static const char erase[] = "\033[24;1H\033[K";
    INT row = 1, column = 1;
    od_get_cursor(&row, &column);
    /* Keep ANSI music on the caller’s scratch row. */
    od_disp(position, sizeof position - 1, FALSE);
    pit_play_song(track, false, true);
    od_set_attrib(7);
    od_disp(erase, sizeof erase - 1, FALSE);
    od_set_cursor(row, column);
}

static void refresh_day(struct session *session, const struct tm *today, bool returning)
{
    char *profile = session->player.bytes;
    unsigned year = today->tm_year + 1900;
    unsigned month = today->tm_mon + 1, day = today->tm_mday;
    uint32_t date = 10000UL * year + 100 * month + day;
    uint32_t saved_date = 10000UL * read_le16(profile + PIT417_PROFILE_YEAR)
        + 100 * (uint8_t)profile[PIT417_PROFILE_MONTH] + (uint8_t)profile[PIT417_PROFILE_DAY];
    unsigned logins = read_le16(profile + PIT417_PROFILE_LOGINS);
    if (!returning || date > saved_date) {
        write_le16(profile + PIT417_PROFILE_YEAR, year);
        profile[PIT417_PROFILE_MONTH] = month;
        profile[PIT417_PROFILE_DAY] = day;
        logins = 0;
    }
    if (logins == 0) {
        profile[PIT417_PROFILE_CHALLENGES] = 0;
        profile[PIT417_PROFILE_HANDS_OFFER] = 0;
        profile[PIT417_PROFILE_BETS] = PIT417_DAILY_BETS;
        write_le16(profile + PIT417_PROFILE_MINUTES, session->config.max_minutes);
        if (returning) {
            session->first_login_today = true;
            uint32_t cash = read_le32(profile + PIT417_PROFILE_CASH);
            cash += 100UL * read_le16(profile + PIT417_PROFILE_LEVEL);
            write_le32(profile + PIT417_PROFILE_CASH, cash > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : cash);
        }
    }
    if (logins < INT16_MAX)
        write_le16(profile + PIT417_PROFILE_LOGINS, logins + 1);
}

void pit417_set_turn_limits(struct pit417_profile *profile)
{
    char *p = profile->bytes;
    int level = (int16_t)read_le16(p + PIT417_PROFILE_LEVEL);
    p[PIT417_PROFILE_ATTACKS] = level < 10 ? 1 : level < 50 ? 2 : level < 200 ? 3 : 4;
    p[PIT417_PROFILE_MOVES] = level < 50 ? 2 : level < 200 ? 3 : 4;
}

void pit417_normalize_profile(struct pit417_profile *profile)
{
    char *p = profile->bytes;
    int maximum = (int16_t)read_le16(p + PIT417_PROFILE_MAX_HEALTH);
    int health = (int16_t)read_le16(p + PIT417_PROFILE_HEALTH);
    if ((int16_t)read_le16(p + PIT417_PROFILE_LEVEL) < 1) {
        write_le16(p + PIT417_PROFILE_LEVEL, 1);
        write_le32(p + PIT417_PROFILE_SCORE, 0);
        maximum = 5;
        health = 5;
    }
    if (maximum < 8) {
        maximum = 10;
        health = maximum / 3;
    }
    write_le16(p + PIT417_PROFILE_MAX_HEALTH, maximum);
    write_le16(p + PIT417_PROFILE_HEALTH, health > maximum ? maximum : health);
    pit417_set_turn_limits(profile);
}

static void reset_progress(struct pit417_profile *profile, uint32_t starting_cash)
{
    char *p = profile->bytes;
    p[PIT417_PROFILE_STATE] = 1;
    write_le16(p + PIT417_PROFILE_LEVEL, 1);
    write_le16(p + PIT417_PROFILE_MAX_HEALTH, 10);
    write_le16(p + PIT417_PROFILE_HEALTH, 10);
    pit417_set_turn_limits(profile);
    memset(p + PIT417_PROFILE_MELEE, 0, PIT417_PROFILE_BLIND - PIT417_PROFILE_MELEE + 1);
    write_le32(p + PIT417_PROFILE_CASH, starting_cash);
    memset(p + PIT417_PROFILE_ASSASSINS, 0, PIT417_ASSASSIN_TYPES);
    p[PIT417_PROFILE_HUNGUP] = 0;
    write_le16(p + PIT417_PROFILE_KILLER, 0);
    p[PIT417_PROFILE_HANDS_OFFER] = 0;
    p[PIT417_PROFILE_BETS] = PIT417_DAILY_BETS;
}

static bool save_reset(struct session *session, bool promote)
{
    FILE *nodes = pit417_multiline_lock_nodes(session);
    bool pending = false;
    bool ok = !session->online || (nodes && pit417_multiline_page_pending(session, nodes, &pending));
    if (ok) {
        struct pit417_profile reset = session->player;
        reset_progress(&reset, session->game.starting_cash);
        /* The profile save merges any newer sender and text under the same node lock. */
        if (pending)
            memcpy(reset.bytes + PIT417_PROFILE_KILLER, session->player.bytes + PIT417_PROFILE_KILLER, 2);
        enum pit417_player_result result = promote
            ? pit417_promote_player(session->config.multiline, &session->saved, &session->player, &reset)
            : pit417_save_player(session->config.multiline, &session->saved, &reset);
        ok = result == PIT417_PLAYER_OK;
        if (ok)
            session->saved = session->player = reset;
    }
    if (nodes)
        pit417_multiline_unlock_nodes(nodes);
    return ok;
}

static void initialize_signup(struct session *session, const char *login, const struct tm *today)
{
    char *profile = session->player.bytes;
    reset_progress(&session->player, session->game.starting_cash);
    profile[PIT417_PROFILE_MUSIC] = 1;
    profile[PIT417_PROFILE_GRAPHICS_MUSIC] = 1;
    profile[PIT417_PROFILE_SOUND] = 1;
    profile[PIT417_PROFILE_MOUSE] = 1;
    profile[PIT417_PROFILE_PENALTY] = 1;
    put_name(profile + PIT417_PROFILE_LOGIN, login);
    refresh_day(session, today, false);
}

static void show_signup_menu_choices(struct pit417_text *screen, bool music)
{
    text_at(screen, 8, 41, music ? "YES, BBS Music Active" : "NO, BBS Music Inactive", 31);
    pit417_text_hotkey(screen, 1, 10, 41, 'E', 30, "Enhanced ANSI ", 31);
    pit417_text_hotkey(screen, 1, 10, 57, 'R', 30, "Regular or ", 31);
    pit417_text_hotkey(screen, 1, 10, 70, 'N', 30, "None", 31);
    struct pit417_ega *ega = open_session->ega;
    if (ega) {
        pit417_ega_fill(ega, 1, 275, 42, 602, 52, 7);
        pit417_ega_label(ega, 1, 276, 42, 0, music ? "YES, BBS Music Active" : "NO, BBS Music Inactive", 15, 8);
        pit417_ega_button(ega, 1, 275, 61, 378, 71, 'E', 15, 3, "ENHANCED");
        pit417_ega_button(ega, 1, 386, 61, 489, 71, 'R', 15, 2, "REGULAR");
        pit417_ega_button(ega, 1, 497, 61, 602, 71, 'N', 15, 4, "NONE");
    }
    pit417_ansi_show(screen);
}

static void show_signup_menu_choice(struct pit417_text *screen)
{
    static const char *const labels[] = {"ENHANCED ANSI MENUS", "REGULAR ANSI MENUS", "EXPERT MODE/NO MENUS"};
    pit417_text_write(screen, 1, 10, 41, labels[screen->menu_type], 35, false, 31);
    if (open_session->ega) {
        pit417_ega_fill(open_session->ega, 1, 275, 61, 602, 71, 7);
        pit417_ega_label(open_session->ega, 1, 275, 62, 0, labels[screen->menu_type], 15, 8);
    }
    pit417_ansi_show(screen);
}

static bool sign_up(struct session *session, const char *login, const struct tm *today)
{
    struct pit417_text *screen = &session->screen;
    char *profile = session->player.bytes;
    initialize_signup(session, login, today);
    clear_startup_screen(screen);
    if (!pit417_scene(screen, false, 8) || !pit417_ega_draw(session, 8, true))
        return false;
    pit417_ansi_show(screen);
    profile[PIT417_PROFILE_COLOR] = yes(24, 1);
    screen->monochrome = !profile[PIT417_PROFILE_COLOR];
    clear_startup_screen(screen);
    pit417_ansi_music(session, MUSIC_CHECK);
    if (!pit417_scene(screen, false, 9) || !pit417_ega_draw(session, 9, true))
        return false;
    pit417_ansi_show(screen);
    profile[PIT417_PROFILE_MUSIC] = yes(8, 41);

    show_signup_menu_choices(screen, profile[PIT417_PROFILE_MUSIC] != 0);
    pit417_screen_cursor(screen, 10, 76);
    int menu = pit417_ansi_answer("ERN");
    if (!menu)
        return false;
    screen->menu_type = menu_style_for_key(menu);
    profile[PIT417_PROFILE_MENU_TYPE] = screen->menu_type;
    show_signup_menu_choice(screen);

    char alias[36], attack[36] = {0}, loss[36] = {0};
    strcpy(alias, login);
    if (!edit_signup_field(screen, alias, 12) || !edit_signup_field(screen, attack, 14)
        || !edit_signup_field(screen, loss, 15))
        return false;
    put_name(profile + PIT417_PROFILE_ATTACK_TEXT, attack);
    put_name(profile + PIT417_PROFILE_LOSS_TEXT, loss);
    for (;;) {
        trim_alias(alias);
        if (session->ega) {
            struct pit417_ega_saved *check = pit417_ega_popup(session->ega, 10);
            if (check)
                pit417_ega_show(session);
            pit417_ega_close_popup(session->ega, check);
        }
        if (alias[0]) {
            put_name(profile + PIT417_PROFILE_ALIAS, alias);
            enum pit417_player_result result = pit417_create_player(session->config.multiline,
                &session->player);
            if (result == PIT417_PLAYER_OK) {
                session->saved = session->player;
                break;
            }
            if (result != PIT417_PLAYER_ALIAS_TAKEN)
                return false;
        }
        if (session->ega) {
            pit417_ega_label(session->ega, 1, 275, 122, 0, "Please choose a unique alias.", 15, 8);
        } else {
            text_at(screen, 17, 41, "Please choose a unique alias.", 15);
            pit417_ansi_show(screen);
        }
        strcpy(alias, login);
        if (!edit_signup_field(screen, alias, 12))
            return false;
    }
    if (!pit417_scene(screen, false, 11) || !pit417_ega_draw(session, 11, false))
        return false;
    od_clear_keybuffer();
    pit417_ansi_show(screen);
    return pit417_dismiss(session, 21, 78);
}

static const unsigned equipment_fields[] = {PIT417_PROFILE_MELEE, PIT417_PROFILE_RANGED, PIT417_PROFILE_ARMOR};

static const unsigned equipment_sizes[] = {PIT417_MELEE_SIZE, PIT417_RANGED_SIZE, PIT417_ARMOR_SIZE};

void pit417_decode_equipment(enum pit417_catalog category, const char *record, struct equipment *equipment)
{
    static const unsigned rating_offsets[] = {0x15, 0x18, 0x17};
    static const unsigned bonus_offsets[] = {0x21, 0x24};
    static const unsigned effect_offsets[] = {0x12, 0x15, 0x12};
    static const unsigned special_offsets[] = {0x23, 0x26, 0x19};
    unsigned size = equipment_sizes[category];
    memcpy(equipment->record, record, size);
    memcpy(equipment->name, record, sizeof equipment->name - 1);
    equipment->name[sizeof equipment->name - 1] = '\0';
    equipment->rating = (int16_t)read_le16(record + rating_offsets[category]);
    equipment->minimum_damage = 0;
    equipment->damage_bonus = 0;
    equipment->attack_bonus = 0;
    equipment->effect = (uint8_t)record[effect_offsets[category]];
    if (category != PIT417_ARMOR) {
        equipment->attack_bonus = (int16_t)read_le16(record + rating_offsets[category] + 6);
        equipment->damage_bonus = (int16_t)read_le16(record + bonus_offsets[category]);
        equipment->rating += equipment->damage_bonus;
        equipment->minimum_damage = (int16_t)read_le16(record + rating_offsets[category] - 2)
            + equipment->damage_bonus;
    }
    equipment->value = (int32_t)read_le32(record + size - 4);
    equipment->projectile = category == PIT417_RANGED ? (uint8_t)record[0x12] : 0;
    equipment->range = category == PIT417_RANGED ? (uint8_t)record[0x13] : 0;
    equipment->firing_rate = category == PIT417_RANGED ? (uint8_t)record[0x14] : 0;
    equipment->aura = equipment->effect != 0 || read_le16(record + special_offsets[category]) != 0;
}

bool pit417_load_equipment(const struct pit417_game *game, enum pit417_catalog category,
    unsigned item, struct equipment *equipment)
{
    char record[PIT417_RANGED_SIZE];
    if ((unsigned)category > PIT417_ARMOR
        || !pit417_read_catalog(game, category, item, record, equipment_sizes[category]))
        return false;
    pit417_decode_equipment(category, record, equipment);
    return true;
}

bool pit417_equipped(struct session *session, enum pit417_catalog category, struct equipment *equipment)
{
    return (unsigned)category <= PIT417_ARMOR && pit417_load_equipment(&session->game, category,
        (uint8_t)session->player.bytes[equipment_fields[category]], equipment);
}

bool pit417_pterm_send_equipment(struct session *session)
{
    for (enum pit417_catalog category = PIT417_MELEE; category <= PIT417_ARMOR; ++category) {
        struct equipment equipment;
        if (!pit417_equipped(session, category, &equipment)
            || !pit417_pterm_send(session->pterm, equipment.record, equipment_sizes[category]))
            return false;
    }
    return true;
}

static bool sign_up_pterm(struct session *session, const char *login, const struct tm *today)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char *profile = session->player.bytes;
    initialize_signup(session, login, today);
    if (!pit417_pterm_send_equipment(session))
        return false;

    clear_startup_screen(screen);
    if (!pit417_show_scene(screen, false, 8))
        return false;
    pit417_screen_cursor(screen, 24, 1);
    int answer = pit417_pterm_answer(link, "YN");
    if (answer < 0)
        return false;
    profile[PIT417_PROFILE_COLOR] = answer == 'Y';
    screen->monochrome = !profile[PIT417_PROFILE_COLOR];
    if (!session->no_music && !pterm_music(link, MUSIC_CHECK))
        return false;
    clear_startup_screen(screen);
    if (!pit417_show_scene(screen, false, 9))
        return false;
    pit417_screen_cursor(screen, 8, 41);
    answer = pit417_pterm_answer(link, "YN");
    if (answer < 0)
        return false;
    profile[PIT417_PROFILE_MUSIC] = answer == 'Y';
    if (screen->operator_view)
        show_signup_menu_choices(screen, profile[PIT417_PROFILE_MUSIC] != 0);
    pit417_screen_cursor(screen, 10, 76);
    answer = pit417_pterm_answer(link, "ERN");
    if (answer < 0)
        return false;
    screen->menu_type = profile[PIT417_PROFILE_MENU_TYPE] = menu_style_for_key(answer);
    if (screen->operator_view)
        show_signup_menu_choice(screen);

    char alias[PIT417_PLAYER_NAME_SIZE];
    for (;;) {
        /* The PTERM signup editor starts with an empty field. */
        alias[0] = '\0';
        if (!pit417_pterm_edit_field(session, alias, sizeof alias, false, 12, 41, 35, 14))
            return false;
        trim_alias(alias);
        enum pit417_player_result available = pit417_check_player_alias(session->config.multiline, alias);
        if (available != PIT417_PLAYER_OK && available != PIT417_PLAYER_ALIAS_TAKEN)
            return false;
        if (!pit417_pterm_event(link, 0x0f)
            || !pit417_pterm_send_word(link, available == PIT417_PLAYER_ALIAS_TAKEN))
            return false;
        if (available == PIT417_PLAYER_OK)
            break;
    }
    put_name(profile + PIT417_PROFILE_ALIAS, alias);

    if (!pit417_pterm_edit_field(session, profile + PIT417_PROFILE_ATTACK_TEXT, PIT417_PLAYER_NAME_SIZE,
            false, 14, 41, 35, 14)
        || !pit417_pterm_edit_field(session, profile + PIT417_PROFILE_LOSS_TEXT, PIT417_PLAYER_NAME_SIZE,
            false, 15, 41, 35, 14)
        || !pit417_show_scene(screen, false, 11) || !pit417_dismiss(session, 21, 78)
        || pit417_create_player(session->config.multiline, &session->player) != PIT417_PLAYER_OK)
        return false;
    session->saved = session->player;
    return pit417_pterm_send(link, profile, sizeof session->player.bytes);
}

void pit417_equip(struct pit417_profile *player, enum pit417_catalog category, unsigned item)
{
    player->bytes[equipment_fields[category]] = (char)item;
}

void pit417_projectile_status(const struct session *session, unsigned projectile, char *text, size_t size)
{
    if (projectile >= 1 && projectile <= 3) {
        unsigned field = projectile == 2 ? PIT417_PROFILE_BULLETS : PIT417_PROFILE_ARROWS;
        unsigned ammo = projectile == 1 ? 1 : read_le16(session->player.bytes + field);
        snprintf(text, size, "%-3u%c", ammo, session->game.projectile_abbr[projectile - 1]);
    } else {
        snprintf(text, size, "N/A ");
    }
}

bool pit417_ansi_stats(struct session *session)
{
    char *player = session->player.bytes;
    struct pit417_text *screen = &session->screen;
    char value[64];
    snprintf(value, sizeof value, "%.35s", player + PIT417_PROFILE_ALIAS);
    pit417_text_write(screen, 1, 2, 2, value, 37, true, 62);
    unsigned projectile = 0;
    for (enum pit417_catalog category = PIT417_MELEE; category <= PIT417_ARMOR; ++category) {
        struct equipment equipment;
        if (!pit417_equipped(session, category, &equipment))
            return false;
        snprintf(value, sizeof value, "%-17s", equipment.name);
        text_at(screen, 3 + category, 15, value, 30);
        if (category == PIT417_RANGED)
            projectile = equipment.projectile;
    }
    pit417_projectile_status(session, projectile, value, sizeof value);
    text_at(screen, 6, 15, value, 30);
    snprintf(value, sizeof value, "%d[%d]", (int16_t)read_le16(player + PIT417_PROFILE_HEALTH),
        (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH));
    text_at(screen, 6, 27, value, 28);
    snprintf(value, sizeof value, "%u", read_le16(player + PIT417_PROFILE_LEVEL));
    text_at(screen, 7, 15, value, 30);
    snprintf(value, sizeof value, "%lu", (unsigned long)read_le32(player + PIT417_PROFILE_SCORE));
    text_at(screen, 8, 15, value, 30);
    bool magic = pit417_count_magic(&session->player) != 0;
    snprintf(value, sizeof value, "%c %c %c %c ", magic ? 'M' : ' ',
        player[PIT417_PROFILE_POISON] ? 'P' : ' ', player[PIT417_PROFILE_DISEASE] ? 'D' : ' ',
        player[PIT417_PROFILE_BLIND] ? 'B' : ' ');
    text_at(screen, 8, 28, value, 23);
    snprintf(value, sizeof value, "%u", (uint8_t)player[PIT417_PROFILE_ATTACKS]);
    text_at(screen, 9, 15, value, 30);

    uint32_t wins = read_le32(player + PIT417_PROFILE_WINS);
    uint32_t losses = read_le32(player + PIT417_PROFILE_LOSSES);
    snprintf(value, sizeof value, "%lu", (unsigned long)wins);
    text_at(screen, 10, 15, value, 30);
    snprintf(value, sizeof value, "%lu", (unsigned long)losses);
    text_at(screen, 10, 30, value, 30);
    float percentage = wins ? (float)(100.0 * wins / ((double)wins + losses)) : 0.0f;
    snprintf(value, sizeof value, "%05.2f%%", (double)percentage);
    text_at(screen, 11, 15, value, 30);

    snprintf(value, sizeof value, "%-9lu %s", (unsigned long)read_le32(player + PIT417_PROFILE_CASH),
        session->game.currency);
    text_at(screen, 12, 15, value, 30);
    snprintf(value, sizeof value, "%-9lu %s", (unsigned long)read_le32(player + PIT417_PROFILE_BANK),
        session->game.currency);
    text_at(screen, 13, 15, value, 30);
    return true;
}

bool pit417_ansi_bank(struct session *session, bool deposit)
{
    char *player = session->player.bytes;
    unsigned source = deposit ? PIT417_PROFILE_CASH : PIT417_PROFILE_BANK;
    unsigned target = deposit ? PIT417_PROFILE_BANK : PIT417_PROFILE_CASH;
    uint32_t from = read_le32(player + source), to = read_le32(player + target);
    if (from > PIT417_MONEY_MAX || to > PIT417_MONEY_MAX)
        return false;
    uint32_t maximum = PIT417_MONEY_MAX - to;
    if (from < maximum)
        maximum = from;

    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 38))
            return false;
        const char *title = deposit ? "DEPOSIT MONEY INTO BANK" : "WITHDRAW MONEY FROM BANK";
        pit417_text_write(screen, 1, 10, 26, title, 27, true, 46);
        char value[16];
        snprintf(value, sizeof value, "%lu", (unsigned long)maximum);
        text_at(screen, 12, 35, value, 47);
        if (session->ega) {
            pit417_ega_button(session->ega, 1, 215, 94, 423, 104, 0, 14, 7, title);
            pit417_ega_label(session->ega, 1, 265, 112, 0, value, 14, 8);
        }
    }
    for (;;) {
        int key;
        unsigned action;
        if (pit417_text_visible(screen))
            pit417_ansi_show(screen);
        if (session->pterm) {
            pit417_screen_cursor(screen, 17, 56);
            key = pit417_pterm_answer(session->pterm, "ASC");
            if (key < 0)
                return false;
            action = key == 'A' ? 1 : key == 'S' ? 2 : 3;
        } else {
            key = pit417_ansi_key_at(17, 56);
            action = pit417_menu_selection(screen, key);
        }
        if (key == 27 || action == 3)
            return true;
        unsigned long amount = maximum;
        if (action == 2) {
            char input[9] = "";
            if (session->pterm) {
                if (!pit417_pterm_edit_field(session, input, sizeof input, true, 12, 44, 8, 30))
                    return false;
            } else {
                WORD edit = session->ega ? pit417_ega_edit(session, input, 8, true, 334, 113, 81, 15, 9)
                    : pit417_ansi_edit_line(screen, input, 12, 44, 8, true, 30, 30);
                if (edit != EDIT_RETURN_ACCEPT)
                    return edit == EDIT_RETURN_CANCEL;
            }
            char *end;
            amount = strtoul(input, &end, 10);
            if (*end || amount == 0 || amount > maximum) {
                text_at(screen, 12, 44, "        ", 46);
                if (session->ega)
                    pit417_ega_field(session->ega, 332, 112, 84, 0, 14, "");
                continue;
            }
        } else if (action != 1) {
            continue;
        }
        if (!amount)
            return true;
        write_le32(player + source, from - amount);
        write_le32(player + target, to + amount);
        return pit417_save_session_player(session) == PIT417_PLAYER_OK;
    }
}

static void option_values(struct session *session, const unsigned fields[10], unsigned selected)
{
    static const char *const menu_labels[] = {"ENHANCED", "REGULAR ", "NONE    "};
    struct pit417_text *screen = &session->screen;
    const char *player = session->player.bytes;
    for (unsigned i = 0; i < 10; ++i) {
        const char *field = player + fields[i];
        if (i < 3) {
            char text[36];
            snprintf(text, sizeof text, "%.35s", field);
            pit417_text_write(screen, 1, 8 + i, 31, text, 35, false, 79);
        } else {
            const char *label = i == 7 ? menu_labels[screen->menu_type] : *field ? "YES  " : "NO   ";
            text_at(screen, 8 + i, 60, label, 79);
        }
    }
    text_at(screen, 8 + selected, 13, ">", 14);
    if (session->ega) {
        pit417_ega_arrows(session->ega, 78, 52, 123);
        for (unsigned i = 0; i < 10; ++i) {
            const char *field = player + fields[i];
            char text[36];
            if (i < 3)
                snprintf(text, sizeof text, "%.35s", field);
            else
                snprintf(text, sizeof text, "%s", i == 7 ? menu_labels[screen->menu_type] : *field ? "YES" : "NO");
            pit417_ega_label(session->ega, 1, i < 3 ? 251 : 460, 34 + 11 * (int)i, 0, text, 15, 8);
        }
        pit417_ega_label(session->ega, 1, 109, 34 + 11 * (int)selected, 0, ">", 14, 8);
    }
}

static bool edit_option_text(struct session *session, unsigned selected, unsigned offset)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char *field = session->player.bytes + offset;
    char value[36];
    snprintf(value, sizeof value, "%.35s", field);
    for (;;) {
        if (link) {
            if (!pit417_pterm_edit_field(session, value, sizeof value, false, 8 + selected, 31, 35, 30))
                return false;
        } else {
            WORD edit = session->ega ? pit417_ega_edit(session, value, 35, false, 249,
                34 + 11 * (int)selected, 323, 14, 9)
                : pit417_ansi_edit_line(screen, value, 8 + selected, 31, 35, false, 30, 30);
            if (edit != EDIT_RETURN_ACCEPT)
                return edit == EDIT_RETURN_CANCEL;
        }
        enum pit417_player_result result = PIT417_PLAYER_ALIAS_TAKEN;
        if (selected == 0)
            trim_alias(value);
        if (selected != 0 || value[0]) {
            put_name(field, value);
            result = pit417_save_session_player(session);
            if (result == PIT417_PLAYER_ALIAS_TAKEN)
                memcpy(field, session->saved.bytes + offset, PIT417_PLAYER_NAME_SIZE);
        }
        bool rejected = result == PIT417_PLAYER_ALIAS_TAKEN;
        if (link && selected == 0 && (result == PIT417_PLAYER_OK || rejected)
            && (!pit417_pterm_event(link, 0x0f) || !pit417_pterm_send_word(link, rejected)))
            return false;
        if (!rejected)
            return result == PIT417_PLAYER_OK;
        if (pit417_text_visible(screen)) {
            pit417_text_write(screen, 1, 18, 15, "Please choose a unique alias.", 54, true, 79);
            if (session->ega)
                pit417_ega_field(session->ega, 65, 154, 508, 4, 15, "Please choose a unique alias.");
            pit417_ansi_show(screen);
        }
        snprintf(value, sizeof value, "%.35s", session->player.bytes + PIT417_PROFILE_LOGIN);
    }
}

static void show_option_choices(struct session *session, unsigned selected, int *column)
{
    struct pit417_text *screen = &session->screen;
    bool menu_style = selected == 7;
    pit417_text_write(screen, 1, 19, 15, "", 54, false, 76);
    if (menu_style) {
        pit417_text_hotkey(screen, 1, 19, 18, 'E', 78, "Enhanced Ansi", 79);
        pit417_text_hotkey(screen, 1, 19, 36, 'R', 78, "Regular Ansi", 79);
        pit417_text_hotkey(screen, 1, 19, 57, 'N', 78, "None", 79);
    } else {
        pit417_text_hotkey(screen, 1, 19, 32, 'Y', 78, "Yes", 79);
        pit417_text_hotkey(screen, 1, 19, 45, 'N', 78, "No", 79);
    }
    if (session->ega) {
        struct pit417_ega *ega = session->ega;
        pit417_ega_fill(ega, 1, 65, 154, 572, 165, 7);
        if (menu_style) {
            pit417_ega_button(ega, 1, 65, 154, 227, 164, 'E', 15, 7, "Enhanced ANSI");
            pit417_ega_button(ega, 1, 237, 154, 400, 164, 'R', 15, 7, "Regular ANSI");
            pit417_ega_button(ega, 1, 410, 154, 572, 164, 'N', 15, 7, "None");
        } else {
            pit417_ega_fill(ega, 1, 456, 33 + 11 * (int)selected, 493, 42 + 11 * (int)selected, 9);
            pit417_ega_label(ega, 1, 502, 34 + 11 * (int)selected, 0, "<--<<", 15, 8);
            pit417_ega_button(ega, 1, 65, 154, 313, 164, 'Y', 15, 7, "Yes");
            pit417_ega_button(ega, 1, 324, 154, 572, 164, 'N', 15, 7, "No");
        }
    }
    text_at(screen, 8 + selected, 60, menu_style ? "<\xc4\xc4<<   " : "<\xc4\xc4<<", 75);
    pit417_ansi_show(screen);
    *column = menu_style ? 68 : 65;
    pit417_screen_cursor(screen, 8 + selected, *column);
}

bool pit417_ansi_options(struct session *session)
{
    static const unsigned fields[] = {
        PIT417_PROFILE_ALIAS, PIT417_PROFILE_ATTACK_TEXT, PIT417_PROFILE_LOSS_TEXT,
        PIT417_PROFILE_COLOR, PIT417_PROFILE_MUSIC, PIT417_PROFILE_SOUND,
        PIT417_PROFILE_STATUS_WINDOW, PIT417_PROFILE_MENU_TYPE, PIT417_PROFILE_MOUSE,
        PIT417_PROFILE_JOYSTICK
    };
    struct pit417_text *screen = &session->screen;
    unsigned selected = 0;
    int cursor_column = 14;
    const struct pit417_pterm *link = session->pterm;
    for (;;) {
        unsigned action;
        if (pit417_text_visible(screen)) {
            if (!pit417_game_scene(screen, false, 94))
                return false;
            option_values(session, fields, selected);
            pit417_ansi_show(screen);
        }
        if (link) {
            /* These keys follow the action order in the Options menu. */
            const char *choices = "EQ82\r";
            pit417_screen_cursor(screen, 8 + selected, cursor_column);
            int key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            int key = pit417_ansi_list_key_at(8 + selected, cursor_column);
            if (key < 0)
                return false;
            if (key == 27)
                return true;
            action = pit417_menu_selection(screen, key);
        }
        switch (action) {
        case 2:
            return true;
        case 3:
            selected = (selected + 9) % 10;
            cursor_column = 14;
            break;
        case 4:
            selected = (selected + 1) % 10;
            cursor_column = 14;
            break;
        case 1:
        case 5: {
            unsigned offset = fields[selected];
            if (selected < 3) {
                if (!edit_option_text(session, selected, offset))
                    return false;
                cursor_column = 66;
                break;
            }
            bool menu_style = selected == 7;
            const char *choices = menu_style ? "ERN" : "YN";
            if (pit417_text_visible(screen))
                show_option_choices(session, selected, &cursor_column);
            int answer = link ? pit417_pterm_answer(link, choices)
                : pit417_ansi_answer(choices);
            if (answer <= 0)
                return false;
            char *player = session->player.bytes;
            player[offset] = menu_style ? menu_style_for_key(answer) : answer == 'Y';
            if (offset == PIT417_PROFILE_MUSIC)
                player[PIT417_PROFILE_GRAPHICS_MUSIC] = player[offset];
            if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
                return false;
            screen->monochrome = !player[PIT417_PROFILE_COLOR];
            if (menu_style)
                screen->menu_type = (uint8_t)player[offset];
            break;
        }
        }
    }
}

static void healer_price(struct pit417_text *screen, int row, uint32_t price,
    const char *unit, bool per_point)
{
    char label[26];
    if (per_point)
        snprintf(label, sizeof label, "%3lu %s/health", (unsigned long)price, unit);
    else
        snprintf(label, sizeof label, "%7lu %s", (unsigned long)price, unit);
    text_at(screen, row, 45, label, 79);
}

bool pit417_ansi_healer(struct session *session, bool alternate)
{
    static const char *const no_condition[] = {
        "You are not POISONED...", "You are not DISEASED...", "You are not BLIND..."
    };
    const char *waiting = "The healer patiently waits...";
    const char *message = waiting;
    const char *chanting = "The healer begins chanting...";
    const char *insufficient = "You do not have enough money!";
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char *player = session->player.bytes;
    uint32_t level = read_le16(player + PIT417_PROFILE_LEVEL);
    uint32_t point_cost = 2 * level, cure_cost = 5 * level, potion_cost = 100 * level;
    int cursor_row = 18, cursor_column = 63;
    bool first_frame = true;
    for (;;) {
        unsigned health = read_le16(player + PIT417_PROFILE_HEALTH);
        unsigned total = read_le16(player + PIT417_PROFILE_MAX_HEALTH);
        unsigned missing = total > health ? total - health : 0;
        int key;
        unsigned action;
        if (pit417_text_visible(screen)) {
            if (!pit417_game_scene(screen, false, 39))
                return false;
            const char *unit = session->game.abbreviation;
            pit417_text_write(screen, 1, 8, 21, message, 39, true, 79);
            healer_price(screen, 10, point_cost * missing, unit, false);
            healer_price(screen, 11, point_cost, unit, true);
            for (int row = 12; row <= 14; ++row)
                healer_price(screen, row, cure_cost, unit, false);
            healer_price(screen, 15, potion_cost, unit, false);
            if (session->ega) {
                struct pit417_ega *ega = session->ega;
                pit417_ega_field(ega, 187, 90, 264, 9, 15, message);
                for (unsigned i = 0; i < 6; ++i) {
                    unsigned long price = i == 0 ? point_cost * missing : i == 1 ? point_cost
                        : i == 5 ? potion_cost : cure_cost;
                    char value[32];
                    snprintf(value, sizeof value, i == 1 ? "%3lu %s/health" : "%7lu %s", price, unit);
                    pit417_ega_field(ega, 353, 104 + 11 * (int)i, 98, 0, 14, value);
                }
                if (first_frame) {
                    pit417_ega_show(session);
                    od_sleep(500);
                    first_frame = false;
                }
                pit417_ega_image(ega, 1, 193, 21, alternate ? "HEALER1.PCC" : "HEALER0.PCC");
            }
            pit417_ansi_show(screen);
        }
        if (link) {
            const char *choices = "ASPDBHQ";
            pit417_screen_cursor(screen, cursor_row, cursor_column);
            key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            key = pit417_ansi_key_at(cursor_row, cursor_column);
            action = pit417_menu_selection(screen, key);
        }
        if (key == 27 || action == 7)
            return true;
        if (!key)
            return false;
        if (!action)
            continue;

        uint32_t cash = read_le32(player + PIT417_PROFILE_CASH), cost = 0;
        message = chanting;
        switch (action) {
        case 1:
        case 2: {
            bool partial = action == 2;
            unsigned points = missing;
            if (!missing) {
                message = "You are already healed!";
                break;
            }
            if (cash < point_cost * (partial ? 1 : missing)) {
                message = insufficient;
                break;
            }
            if (partial) {
                unsigned limit = cash / point_cost < missing ? cash / point_cost : missing;
                if (limit > 9999)
                    limit = 9999;
                if (pit417_text_visible(screen)) {
                    char label[40];
                    snprintf(label, sizeof label, " Max Healable: %-4u  Heal Amount: ", limit);
                    pit417_text_write(screen, 1, 8, 21, label, 39, false, 78);
                    if (session->ega) {
                        pit417_ega_fill(session->ega, 1, 187, 90, 450, 99, 7);
                        pit417_ega_label(session->ega, 1, 189, 91, 0, "Max Healable:", 14, 8);
                        snprintf(label, sizeof label, "%-4u", limit);
                        pit417_ega_label(session->ega, 1, 279, 91, 0, label, 15, 8);
                        pit417_ega_label(session->ega, 1, 317, 91, 0, "Heal Amount:", 14, 8);
                    }
                    pit417_ansi_show(screen);
                }
                char input[5] = "";
                for (;;) {
                    if (link) {
                        if (!pit417_pterm_edit_field(session, input, sizeof input, true, 8, 55, 4, 30))
                            return false;
                    } else {
                        input[0] = '\0';
                        WORD edit = session->ega ? pit417_ega_edit(session, input, 4, true, 401, 91, 48, 15, 9)
                            : pit417_ansi_edit_line(screen, input, 8, 55, 4, true, 30, 30);
                        if (edit == EDIT_RETURN_ERROR)
                            return false;
                        if (edit == EDIT_RETURN_CANCEL) {
                            points = 0;
                            break;
                        }
                    }
                    char *end;
                    unsigned long amount = strtoul(input, &end, 10);
                    if (!*end && amount <= limit) {
                        points = amount;
                        break;
                    }
                }
                if (!points) {
                    message = waiting;
                    break;
                }
            }
            cost = point_cost * points;
            write_le16(player + PIT417_PROFILE_HEALTH, health + points);
            break;
        }
        case 3:
        case 4:
        case 5: {
            char *status = player + PIT417_PROFILE_POISON + action - 3;
            if (!*status)
                message = no_condition[action - 3];
            else if (cash < cure_cost)
                message = insufficient;
            else {
                *status = 0;
                cost = cure_cost;
            }
            break;
        }
        case 6: {
            unsigned item = session->game.healer_item;
            if (item >= PIT417_MAGIC_ITEMS)
                message = "The healing potion is unavailable.";
            else if (pit417_has_magic(&session->player, item))
                message = "You already have a HEALING POTION...";
            else if (cash < potion_cost)
                message = insufficient;
            else {
                pit417_set_magic(&session->player, item, true);
                cost = potion_cost;
                message = "You bought a HEALING POTION...";
            }
            break;
        }
        default:
            continue;
        }
        if (cost) {
            write_le32(player + PIT417_PROFILE_CASH, cash - cost);
            if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
                return false;
        }
        if (link && !screen->operator_view) {
            if (message == chanting)
                pit417_ansi_music(session, MUSIC_HEALER);
            continue;
        }
        cursor_row = 8;
        cursor_column = 60;
        if (message == chanting) {
            pit417_text_write(screen, 1, 8, 21, message, 39, true, 79);
            if (session->ega)
                pit417_ega_field(session->ega, 187, 90, 264, 9, 15, message);
            pit417_ansi_show(screen);
            if (session->ega)
                pit417_ega_effect(session, alternate ? 55 : 54);
            if (!session->ega || link)
                pit417_ansi_music(session, MUSIC_HEALER);
        }
        if (action <= 2 && (cost || message == waiting)) {
            if (cost && !session->in_chat) {
                char restored[16];
                snprintf(restored, sizeof restored, "%u[%u]",
                    (unsigned)read_le16(player + PIT417_PROFILE_HEALTH), total);
                pit417_text_write(screen, 1, 6, 27, restored, 10, false, 28);
            }
            message = waiting;
            cursor_row = 11;
            cursor_column = 61;
        }
    }
}

struct shop_offer {
    struct equipment equipment;
    unsigned item, quantity;
    uint32_t price, original_price;
    bool haggled;
};

static bool load_shop_offers(const struct pit417_game *game, enum pit417_catalog category,
    struct shop_offer offers[PIT417_SHOP_ITEMS], unsigned rows)
{
    static const unsigned lot_sizes[] = {1, 20, 100};
    for (unsigned i = 0; i < rows; ++i) {
        struct shop_offer *offer = &offers[i];
        if (category == PIT417_CATALOG_COUNT) {
            unsigned type = 1 + i % 2;
            int32_t unit = game->projectile_prices[type];
            if (unit < 0 || unit > INT32_MAX / (int32_t)lot_sizes[i / 2])
                return false;
            offer->item = type + 1;
            offer->quantity = lot_sizes[i / 2];
            offer->price = (uint32_t)unit * offer->quantity;
            snprintf(offer->equipment.name, sizeof offer->equipment.name, "%-12s [%3u]",
                game->projectile_names[type], offer->quantity);
        } else {
            offer->item = game->equipment_shop_ids[category][i];
            if (!pit417_load_equipment(game, category, offer->item, &offer->equipment) || offer->equipment.value < 0)
                return false;
            offer->price = offer->equipment.value;
        }
        offer->original_price = offer->price;
    }
    return true;
}

static bool shop_notice(struct session *session, unsigned scene, const char *message)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, scene))
            return false;
        if (message) {
            pit417_text_write(screen, 1, 11, 26, message, 30, true, 111);
            if (session->ega)
                pit417_ega_label(session->ega, 1, 141, 42, 356, message, 14, 8);
        }
        if (session->ega && scene == 37)
            pit417_ega_portrait(session->ega, 182, 109, 37);
        pit417_ansi_show(screen);
        if (scene == 34 || scene == 36)
            pit417_ega_effect(session, scene == 34 ? 59 : 60);
        if (session->ega && scene == 37) {
            static const unsigned samples[] = {56, 57, 26, 20, 28};
            for (unsigned i = 0; i < sizeof samples / sizeof samples[0]; ++i)
                pit417_ega_effect(session, samples[i]);
        }
    }
    return pit417_dismiss(session, 16, 55);
}

static bool purchase_equipment(struct session *session, enum pit417_catalog category,
    const struct shop_offer *offer)
{
    bool ammunition = category == PIT417_CATALOG_COUNT;
    enum pit417_catalog equipped_category = ammunition ? PIT417_RANGED : category;
    char *player = session->player.bytes;
    unsigned field = equipment_fields[equipped_category];
    unsigned equipped = (uint8_t)player[field];
    struct equipment current;
    if (!pit417_equipped(session, equipped_category, &current))
        return false;
    uint32_t cash = read_le32(player + PIT417_PROFILE_CASH);
    unsigned ammo = 0;
    const char *refusal = NULL;
    unsigned result = 0;
    if (ammunition) {
        field = offer->item == 2 ? PIT417_PROFILE_BULLETS : PIT417_PROFILE_ARROWS;
        ammo = read_le16(player + field);
        if (current.projectile != offer->item)
            refusal = "YOUR WEAPON CAN'T USE THOSE!";
        else if (ammo + offer->quantity > 999)
            refusal = "ONLY 999 CAN BE CARRIED!";
    } else if (equipped == offer->item) {
        result = 2;
        refusal = "YOU ALREADY OWN ONE!";
    } else if (current.rating > offer->equipment.rating) {
        result = 1;
        refusal = "WHY WOULD YOU WANT THAT?";
    }
    if (!refusal && offer->price > cash)
        refusal = "YOU DON'T HAVE ENOUGH MONEY!";
    const struct pit417_pterm *link = session->pterm;
    if (refusal) {
        if (link && !ammunition && !pit417_pterm_send_word(link, result))
            return false;
        return shop_notice(session, 33, refusal);
    }

    if (ammunition)
        write_le16(player + field, ammo + offer->quantity);
    else
        pit417_equip(&session->player, category, offer->item);
    write_le32(player + PIT417_PROFILE_CASH, cash - offer->price);
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return false;
    return !link || ammunition || (pit417_pterm_send_word(link, UINT16_MAX)
        && pit417_pterm_send_dword(link, cash - offer->price)
        && pit417_pterm_send_byte(link, offer->item)
        && pit417_pterm_send_equipment(session));
}

static bool send_projectiles(const struct pit417_pterm *link, const struct pit417_game *game)
{
    char names[3][13], prices[12];
    for (unsigned i = 0; i < 3; ++i) {
        memcpy(names[i], game->projectile_names[i], sizeof names[i]);
        write_le32(prices + 4 * i, (uint32_t)game->projectile_prices[i]);
    }
    return pit417_pterm_send(link, (const char *)names, sizeof names)
        && pit417_pterm_send(link, game->projectile_abbr, sizeof game->projectile_abbr)
        && pit417_pterm_send(link, prices, sizeof prices);
}

static bool send_weapon_catalog(struct session *session, enum pit417_catalog category,
    const struct shop_offer offers[PIT417_SHOP_ITEMS], unsigned attempts)
{
    const struct pit417_pterm *link = session->pterm;
    uint8_t mask = 1U << category;
    bool first = (session->pterm_weapon_catalogs & mask) == 0;
    if (category == PIT417_CATALOG_COUNT) {
        if ((first && !send_projectiles(link, &session->game)) || !pit417_pterm_send_byte(link, attempts))
            return false;
    } else {
        if (!pit417_pterm_send_byte(link, attempts))
            return false;
        if (first) {
            if (!pit417_pterm_send(link, (const char *)session->game.equipment_shop_ids[category], PIT417_SHOP_ITEMS))
                return false;
            for (unsigned row = 0; row < PIT417_SHOP_ITEMS; ++row) {
                if (!pit417_pterm_send_string(link, offers[row].equipment.name)
                    || !pit417_pterm_send_dword(link, offers[row].price))
                    return false;
            }
        }
    }
    session->pterm_weapon_catalogs |= mask;
    return true;
}

static bool buy_equipment(struct session *session, enum pit417_catalog category)
{
    static const char *const titles[] = {"BUY HAND WEAPON", "BUY RANGE WEAPON", "BUY ARMOR", "BUY PROJECTILES"};
    bool ammunition = category == PIT417_CATALOG_COUNT;
    unsigned rows = ammunition ? 6 : PIT417_SHOP_ITEMS;
    struct shop_offer offers[PIT417_SHOP_ITEMS] = {0};
    if (!load_shop_offers(&session->game, category, offers, rows))
        return false;
    unsigned selected = 0, attempts = 1 + xp_random(3);
    int cursor_row = 23, cursor_column = 80;
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    if (link) {
        if (!send_weapon_catalog(session, category, offers, attempts))
            return false;
    }
    if (pit417_text_visible(screen)) {
        pit417_text_copy(screen, 1, 2, 1, 1, 24, 80);
    }
    for (;;) {
        int key;
        unsigned action;
        if (pit417_text_visible(screen)) {
            pit417_text_copy(screen, 2, 1, 1, 1, 24, 80);
            if (!pit417_ansi_stats(session) || !pit417_ega_menu(session, 31, NULL)
                    || !pit417_game_scene(screen, false, 32))
                return false;
            const char *title = titles[ammunition ? 3 : category];
            if (session->ega) {
                pit417_ega_arrows(session->ega, 233, 33, 94);
                pit417_ega_button(session->ega, 1, 92, 10, 546, 20, 0, 14, 7, title);
            }
            pit417_text_menu_title(screen, title);
            for (unsigned i = 0; i < rows; ++i) {
                const struct shop_offer *offer = &offers[i];
                uint8_t name_color = screen->menu_type == 1 ? 9 : 30;
                uint8_t price_color = screen->menu_type == 1 ? 9 : 31;
                if (offer->haggled)
                    name_color = price_color = screen->menu_type == 1 ? 12 : 28;
                char label[25];
                snprintf(label, sizeof label, "%8lu %-3s", (unsigned long)offer->price, session->game.abbreviation);
                text_at(screen, 16 + i, 50, offer->equipment.name, name_color);
                text_at(screen, 16 + i, 68, label, price_color);
                if (session->ega) {
                    unsigned color = offer->haggled ? 11 : 14;
                    int y = 29 + 10 * (int)i;
                    pit417_ega_fill(session->ega, 1, 256, y, 538, y + 9, i == selected ? 4 : 0);
                    pit417_ega_label(session->ega, 1, 259, y + 1, 0, offer->equipment.name, color, color);
                    pit417_ega_label(session->ega, 1, 428, y + 1, 0, label, color, color);
                }
            }
            text_at(screen, 16 + selected, 47, ">", 14);
            pit417_ansi_show(screen);
        }
        if (link) {
            const char *choices = "BHQ82";
            pit417_screen_cursor(screen, cursor_row, cursor_column);
            key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            key = pit417_ansi_list_key_at(cursor_row, cursor_column);
            if (key < 0)
                return false;
            action = pit417_menu_selection(screen, key);
        }
        if (key == 27 || action == 3)
            return true;
        switch (action) {
        case 1:
            if (!purchase_equipment(session, category, &offers[selected]))
                return false;
            break;
        case 2: {
            if (!attempts)
                return shop_notice(session, 34, NULL);
            --attempts;
            struct shop_offer *offer = &offers[selected];
            unsigned roll = 1 + xp_random(3);
            if (link && !pit417_pterm_send_byte(link, roll))
                return false;
            if (roll == 1) {
                offer->haggled = true;
                uint32_t reduced = (uint32_t)((uint64_t)offer->price * 9 / 10);
                if (reduced > offer->original_price / 2)
                    offer->price = reduced;
            }
            break;
        }
        case 4: case 5:
            selected = (selected + (action == 4 ? rows - 1 : 1)) % rows;
            cursor_row = 16 + selected;
            cursor_column = 48;
            break;
        }
    }
}

static bool sell_equipment(struct session *session, enum pit417_catalog category)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char *player = session->player.bytes;
    unsigned field = equipment_fields[category];
    unsigned item = (uint8_t)player[field];
    struct equipment current;
    if (!pit417_equipped(session, category, &current)
        || (pit417_text_visible(screen) && !pit417_game_scene(screen, false, 35)))
        return false;
    bool hands = category == PIT417_MELEE && item == 0 && !player[PIT417_PROFILE_HANDS_OFFER];
    uint32_t price = hands ? 50 : current.value > 1 ? current.value / 2 : current.value == 1;
    char currency[sizeof session->game.currency];
    snprintf(currency, sizeof currency, "%s", session->game.currency);
    for (char *letter = currency; *letter; ++letter)
        *letter = tolower((unsigned char)*letter);
    char label[37];
    snprintf(label, sizeof label, " for the %s.\"", current.name);
    if (pit417_text_visible(screen))
        text_at(screen, 13, 25, label, 78);
    unsigned attempts = 3;
    for (;;) {
        int key;
        unsigned action;
        if (pit417_text_visible(screen)) {
            snprintf(label, sizeof label, "\"I offer %lu %s(s)", (unsigned long)price, currency);
            pit417_text_write(screen, 1, 12, 25, label, 32, false, 78);
            if (session->ega) {
                pit417_ega_effect(session, 58);
                pit417_ega_draw(session, 35, false);
                pit417_ega_label(session->ega, 1, 220, 91, 0, label, 14, 8);
                snprintf(label, sizeof label, " for the %s.\"", current.name);
                pit417_ega_label(session->ega, 1, 220, 101, 0, label, 14, 8);
            }
            pit417_ansi_show(screen);
        }
        if (link) {
            const char *choices = "AHR";
            pit417_screen_cursor(screen, 16, 55);
            key = pit417_pterm_answer(link, choices);
            if (key < 0)
                return false;
            action = strchr(choices, key) - choices + 1;
        } else {
            key = pit417_ansi_key_at(16, 55);
            action = pit417_menu_selection(screen, key);
        }
        if (key == 27 || action == 3)
            return true;
        if (action == 1) {
            uint32_t cash = read_le32(player + PIT417_PROFILE_CASH) + price;
            write_le32(player + PIT417_PROFILE_CASH, cash > PIT417_MONEY_MAX ? PIT417_MONEY_MAX : cash);
            pit417_equip(&session->player, category, 0);
            if (hands)
                player[PIT417_PROFILE_HANDS_OFFER] = 1;
            if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
                return false;
            if (hands) {
                if (!shop_notice(session, 37, NULL))
                    return false;
                session->departing = true;
            } else if (link && !pit417_pterm_send_equipment(session)) {
                return false;
            }
            return true;
        }
        if (action == 2) {
            if (!attempts)
                return shop_notice(session, 36, NULL);
            --attempts;
            unsigned roll = 1 + xp_random(3);
            if (link && !pit417_pterm_send_byte(link, roll))
                return false;
            if (roll == 1)
                price += price / 10;
        }
    }
}

static bool weapon_shop(struct session *session)
{
    static const enum pit417_catalog buy_categories[] = {PIT417_MELEE, PIT417_RANGED,
        PIT417_CATALOG_COUNT, PIT417_ARMOR};
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    bool checkpoint = true;
    for (;;) {
        int column = 0;
        if (pit417_text_visible(screen)) {
            column = pit417_ansi_draw_menu(session, 22, 31, NULL, NULL);
            if (!column)
                return false;
            pit417_ansi_show(screen);
        }
        if (checkpoint && !pit417_page_check(session))
            return false;
        const char *choices = "HRPA+-SMDQ";
        int key = link ? pit417_pterm_answer(link, choices)
            : pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
        if (key <= 0)
            return false;
        unsigned action = link ? strchr(choices, key) - choices + 1 : pit417_menu_selection(screen, key);
        if (key == 27 || action == 10)
            return true;
        checkpoint = action >= 1 && action <= 9;
        switch (action) {
        case 1: case 2: case 3: case 4:
            if (!buy_equipment(session, buy_categories[action - 1]))
                return false;
            break;
        case 5: case 6:
            if (!pit417_ansi_bank(session, action == 5))
                return false;
            break;
        case 7: case 8: case 9:
            if (!sell_equipment(session, action - 7))
                return false;
            if (session->departing)
                return true;
            break;
        }
    }
}

static int ega_instruction_key(struct session *session, struct pit417_ega *screen, bool chapter)
{
    struct pit417_ega_display *display = session->ega_display;
    bool mouse = pit417_ega_mouse_enabled(session);
    struct pit417_ega_event event;
    while (pit417_ega_read_event(display, &event, UINT32_MAX) > 0) {
        if (event.closed)
            return 0;
        if (event.key > 0 && event.key <= UCHAR_MAX)
            return toupper(event.key);
        if (!mouse)
            continue;
        if (event.moved && !pit417_ega_present(display, screen, true))
            return -1;
        if (!event.click)
            continue;
        if (!chapter) {
            int key = pit417_ega_click(screen, event.x, event.y);
            if (key)
                return toupper(key);
        } else if (event.y >= 153 && event.y <= 163) {
            if (event.x >= 58 && event.x <= 227)
                return 'N';
            if (event.x >= 235 && event.x <= 404)
                return 'P';
            if (event.x >= 412 && event.x <= 581)
                return 'C';
        }
    }
    return -1;
}

static void present_instruction_page(struct session *session, struct pit417_ega *ega,
    unsigned page, unsigned first, unsigned last)
{
    if (!session->ega_display || !ega)
        return;
    pit417_ega_copy_page(ega, 3, 1);
    bool ready = pit417_ega_scene(ega, true, 0);
    if (ready && page) {
        /* The original chapter frame keeps the index's shadow underneath. */
        ready = pit417_ega_scene(ega, true, 1) && pit417_ega_layer(ega, true, page);
        if (page == first)
            pit417_ega_fill(ega, 1, 235, 153, 404, 163, 7);
        if (page == last)
            pit417_ega_fill(ega, 1, 58, 153, 227, 163, 7);
    }
    pit417_ega_set_pointer(ega, true);
    if (!ready || !pit417_ega_present(session->ega_display, ega, pit417_ega_mouse_enabled(session))) {
        if (session->ega)
            pit417_ega_end(session);
        else
            pit417_ega_display_close(&session->ega_display);
    }
}

static bool browse_instructions(struct session *session, struct pit417_ega *ega)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    static const uint8_t chapters[][2] = {
        {2,7}, {8,15}, {16,22}, {23,26}, {27,29}, {30,30}, {31,31},
        {32,40}, {41,42}, {43,43}, {44,44}, {45,45}, {46,46}, {47,47}, {48,48}
    };
    for (;;) {
        int key;
        unsigned selection;
        present_instruction_page(session, ega, 0, 0, 0);
        if (!session->ega_display)
            ega = NULL;
        if (session->ega_display && !link) {
            key = ega_instruction_key(session, ega, false);
            if (key == 0)
                return true;
            selection = key >= 'A' && key <= 'O' ? key - 'A' + 1 : 0;
        } else {
            if (!pit417_show_scene(screen, true, 0))
                return false;
            if (link) {
                pit417_screen_cursor(screen, 20, 72);
                key = pit417_pterm_answer(link, "ABCDEFGHIJKLMNOQ");
                selection = key >= 'A' ? key - 'A' + 1 : 0;
            } else {
                key = pit417_ansi_key_at(20, 72);
                selection = pit417_menu_selection(screen, key);
            }
        }
        if (key <= 0)
            return false;
        if (key == 27 || key == 'Q' || selection == 16)
            return true;
        if (selection == 0 || selection > sizeof chapters / sizeof chapters[0])
            continue;
        unsigned first = chapters[selection - 1][0], last = chapters[selection - 1][1];
        unsigned page = first;
        while (true) {
            present_instruction_page(session, ega, page, first, last);
            if (!session->ega_display)
                ega = NULL;
            if (session->ega_display && !link) {
                key = ega_instruction_key(session, ega, true);
                if (key == 0)
                    return true;
            } else {
                if (pit417_text_visible(screen)) {
                    if (!pit417_scene(screen, true, 1) || !pit417_scene(screen, true, page))
                        return false;
                    if (page == first)
                        text_at(screen, 19, 36, "           ", 59);
                    if (page == last)
                        text_at(screen, 19, 17, "           ", 59);
                    pit417_ansi_show(screen);
                }
                pit417_screen_cursor(screen, page == first ? 21 : 17, page == first ? 76 : 72);
                key = link ? pit417_pterm_answer(link, "NPC") : toupper(pit417_ansi_key());
            }
            if (key <= 0)
                return false;
            if (key == 27 || key == 'C' || key == 'Q')
                break;
            if (key == 'N' && page < last)
                ++page;
            if (key == 'P' && page > first)
                --page;
        }
    }
}

static bool instructions(struct session *session)
{
    if (session->ega) {
        bool pointer_visible = pit417_ega_pointer_visible(session->ega);
        pit417_ega_copy_page(session->ega, 1, 3);
        bool result = browse_instructions(session, session->ega);
        if (session->ega) {
            pit417_ega_copy_page(session->ega, 3, 1);
            pit417_ega_set_pointer(session->ega, pointer_visible);
        }
        return result;
    }
    struct pit417_ega *ega = NULL;
    if (session->graphics_display && (!session->remote || session->pterm)) {
        ega = pit417_ega_create();
        if (ega && pit417_ega_village(ega, session, 30)) {
            pit417_ega_copy_page(ega, 1, 3);
            if (pit417_ega_scene(ega, true, 0))
                session->ega_display = pit417_ega_display_open(ega, !session->remote && session->config.mouse);
        }
    }
    bool result = browse_instructions(session, ega);
    pit417_ega_display_close(&session->ega_display);
    pit417_ega_destroy(ega);
    return result;
}

static bool confirm_reset(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    if (!pit417_game_scene(screen, false, 93))
        return false;
    pit417_ansi_show(screen);
    od_clear_keybuffer();
    for (;;) {
        int key = pit417_ansi_key_at(16, 61);
        unsigned action = pit417_menu_selection(screen, key);
        if (!key)
            return false;
        if (key == 27 || action == 2)
            return true;
        if (action == 1)
            return save_reset(session, false);
    }
}

static bool village(struct session *session, bool checkpoint)
{
    struct pit417_text *screen = &session->screen;
    bool menu_requested = false;
    clear_startup_screen(screen);
    for (;;) {
        int column = pit417_ansi_draw_menu(session, 21, 30, NULL, NULL);
        if (!column)
            return false;
        if (menu_requested && screen->menu_type == 2 && !pit417_scene(screen, false, 30))
            return false;
        pit417_ansi_show(screen);
        if (checkpoint && !pit417_page_check(session))
            return false;
        int key = pit417_ansi_key_at(PIT417_PROMPT_ROW, column);
        if (!key)
            return false;
        unsigned action = key == '?' ? 63 : pit417_menu_selection(screen, key);
        if (key == 27 || action == 15)
            return true;
        switch (action) {
        case 1:
            if (!weapon_shop(session))
                return false;
            break;
        case 2:
            if (!pit417_ansi_healer(session, false))
                return false;
            break;
        case 3:
            if (!pit417_tavern(session))
                return false;
            break;
        case 4:
            if (!pit417_magic_shop(session))
                return false;
            break;
        case 5:
            if (!pit417_arena(session))
                return false;
            break;
        case 6:
            if (!pit417_gambling(session))
                return false;
            break;
        case 7:
            if (!pit417_rankings(session))
                return false;
            break;
        case 8:
            if (session->config.multiline) {
                if (!pit417_multiline_chat(session))
                    return false;
            } else {
                if (!pit417_game_scene(screen, false, 78))
                    return false;
                od_clear_keybuffer();
                pit417_ansi_show(screen);
                if (!pit417_ansi_key_at(17, 61))
                    return false;
            }
            break;
        case 9:
            if (!pit417_ansi_log(session))
                return false;
            break;
        case 10:
            if (!confirm_reset(session))
                return false;
            break;
        case 11: case 12:
            if (!pit417_ansi_bank(session, action == 11))
                return false;
            break;
        case 13:
            if (!pit417_ansi_options(session))
                return false;
            break;
        case 14:
            if (!instructions(session))
                return false;
            break;
        }
        if (session->departing)
            return true;
        if (action != 0)
            menu_requested = action == 63 || (menu_requested && action == 8 && !session->config.multiline);
        checkpoint = action > 0 && action < 15;
    }
}

static bool pterm_village(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    bool menu_requested = false;
    for (;;) {
        if (screen->operator_view) {
            int column = pit417_ansi_draw_menu(session, 21, 30, NULL, NULL);
            if (!column || (menu_requested && screen->menu_type == 2 && !pit417_scene(screen, false, 30)))
                return false;
            pit417_ansi_show(screen);
            pit417_screen_cursor(screen, PIT417_PROMPT_ROW, column);
        }
        int key = pit417_pterm_answer(link, "*WTCMAG!LS+-OIX?");
        menu_requested = key == '?';
        switch (key) {
        case 'X':
            return true;
        case '+':
        case '-':
            if (!pit417_ansi_bank(session, key == '+') || !pit417_page_check(session))
                return false;
            break;
        case 'S': {
            if (!pit417_show_scene(screen, false, 93))
                return false;
            pit417_screen_cursor(screen, 16, 61);
            int choice = pit417_pterm_answer(link, "YN");
            if (choice < 0 || (choice == 'Y'
                && (!save_reset(session, false) || !pit417_pterm_send_equipment(session)))
                || !pit417_page_check(session))
                return false;
            break;
        }
        case '!':
            if (session->config.multiline) {
                if (!pit417_multiline_chat(session) || !pit417_page_check(session))
                    return false;
            } else if (!pit417_show_scene(screen, false, 78) || !pit417_dismiss(session, 17, 61)) {
                return false;
            }
            break;
        case 'O':
            if (!pit417_ansi_options(session) || !pit417_page_check(session))
                return false;
            break;
        case 'I':
            if (!instructions(session) || !pit417_page_check(session))
                return false;
            break;
        case 'L':
            if (!pit417_ansi_log(session) || !pit417_page_check(session))
                return false;
            break;
        case '*':
            if (!pit417_ansi_healer(session, false) || !pit417_page_check(session))
                return false;
            break;
        case 'M':
            if (!pit417_magic_shop(session) || !pit417_page_check(session))
                return false;
            break;
        case 'W':
            if (!weapon_shop(session) || (!session->departing && !pit417_page_check(session)))
                return false;
            if (session->departing)
                return true;
            break;
        case 'G':
            if (!pit417_gambling(session) || !pit417_page_check(session))
                return false;
            break;
        case 'A':
            if (!pit417_arena(session) || (!session->departing && !pit417_page_check(session)))
                return false;
            if (session->departing)
                return true;
            break;
        case 'T':
            if (!pit417_tavern(session) || (!session->departing && !pit417_page_check(session)))
                return false;
            if (session->departing)
                return true;
            break;
        case 'C':
            if (!pit417_rankings(session) || (!session->departing && !pit417_page_check(session)))
                return false;
            if (session->departing)
                return true;
            break;
        case '?':
            break;
        default:
            return false;
        }
    }
}

int pit417_ansi_draw_menu(struct session *session, unsigned background, unsigned menu,
    const char *title, const char *message)
{
    struct pit417_text *screen = &session->screen;
    pit417_text_clear(screen);
    if (!pit417_scene(screen, false, 20) || !pit417_scene(screen, false, background)
        || !pit417_scene(screen, false, menu) || !pit417_ansi_stats(session))
        return 0;
    if (!pit417_ega_menu(session, menu, message))
        return 0;
    if (!title) {
        if (screen->row_count < 2)
            return 0;
        title = screen->menu_rows[1];
    }
    pit417_text_menu_title(screen, title);
    if (screen->menu_type == 2) {
        for (int row = 16; row <= 22; ++row)
            pit417_text_write(screen, 1, row, 1, "", 80, false, 7);
    }
    if (message)
        text_at(screen, 22, 1, message, 15);
    return pit417_ansi_prompt(screen, session->config.show_time);
}

static bool reaches_demo_cap(const struct session *session, const struct pit417_profile *profile)
{
    return session->demo && (int16_t)read_le16(profile->bytes + PIT417_PROFILE_LEVEL) >= 8;
}

static bool ready_profile(const struct pit417_profile *profile, bool pterm)
{
    const char *p = profile->bytes;
    return (uint8_t)p[PIT417_PROFILE_STATE] <= (pterm ? 3 : 2)
        && read_le32(p + PIT417_PROFILE_CASH) <= PIT417_MONEY_MAX
        && read_le32(p + PIT417_PROFILE_BANK) <= PIT417_MONEY_MAX;
}

static bool wait_after_continue_prompt(struct session *session)
{
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        text_at(screen, 22, 1, "<PRESS ANY KEY>", 27);
        pit417_ansi_show(screen);
    }
    if (!session->pterm)
        od_set_attrib(7);
    return pit417_dismiss(session, 22, 16);
}

static bool demo_reset(struct session *session)
{
    if (!pit417_show_scene(&session->screen, false, 19))
        return false;
    if (!session->pterm)
        od_clear_keybuffer();
    return pit417_dismiss(session, 18, 72) && save_reset(session, false)
        && (!session->pterm || pit417_pterm_send_equipment(session));
}

static bool recover_health(struct session *session)
{
    char *player = session->player.bytes;
    int max = (int16_t)read_le16(player + PIT417_PROFILE_MAX_HEALTH);
    int health = (int16_t)read_le16(player + PIT417_PROFILE_HEALTH);
    bool defeated = player[PIT417_PROFILE_STATE] == 0;
    if (!defeated && health >= max / 8)
        return true;
    struct pit417_text *screen = &session->screen;
    if (pit417_text_visible(screen)) {
        clear_startup_screen(screen);
        if (!pit417_scene(screen, false, 26) || !pit417_ega_draw(session, 26, true))
            return false;
    }
    const char *summary = defeated ? "YOU WERE KILLED IN COMBAT..."
        : "YOU ARE NEAR DEATH AND BLEEDING...";
    char line[79];
    unsigned killer = read_le16(player + PIT417_PROFILE_KILLER);
    if (defeated && killer) {
        struct pit417_profile opponent;
        enum pit417_player_result found = pit417_get_player(session->config.multiline, killer, &opponent);
        if (found != PIT417_PLAYER_OK && found != PIT417_PLAYER_NOT_FOUND)
            return false;
        if (session->pterm) {
            char alias[PIT417_PLAYER_NAME_SIZE + 1] = "";
            if (found == PIT417_PLAYER_OK)
                snprintf(alias, sizeof alias, "%.36s", opponent.bytes + PIT417_PROFILE_ALIAS);
            if (!pit417_pterm_send_string(session->pterm, alias))
                return false;
        }
        if (pit417_text_visible(screen) && found == PIT417_PLAYER_OK) {
            const char *alias = opponent.bytes + PIT417_PROFILE_ALIAS;
            snprintf(line, sizeof line, "YOU WERE KILLED IN COMBAT BY: %.36s", alias);
            summary = line;
            char taunt[79];
            snprintf(taunt, sizeof taunt, "%.34s says,\"%.35s\"", alias, player + PIT417_PROFILE_TAUNT);
            pit417_text_write(screen, 1, 4, 2, taunt, 78, true, 28);
            if (session->ega)
                pit417_ega_label(session->ega, 1, 19, 24, 603, taunt, 12, 8);
        }
        write_le16(player + PIT417_PROFILE_KILLER, 0);
    }
    const char *result = defeated ? "YOU HAVE BEEN RESTORED TO LIFE!" : "YOU HAVE BEEN HEALED!";
    if (pit417_text_visible(screen)) {
        pit417_text_write(screen, 1, 2, 2, summary, 78, true, 30);
        pit417_text_write(screen, 1, 5, 2, "The priests of the Temple begin chanting...", 78, true, 27);
    }
    if (session->ega) {
        pit417_ega_label(session->ega, 1, 19, 14, 603, summary, 14, 8);
        pit417_ega_label(session->ega, 1, 19, 36, 603, "The priests of the Temple begin chanting...", 11, 8);
        if (!pit417_ega_show(session))
            return false;
        pit417_ega_effect(session, 54);  /* CHANT.VOC */
    }
    player[PIT417_PROFILE_STATE] = 1;
    write_le16(player + PIT417_PROFILE_HEALTH, max / 2);
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return false;
    if (session->pterm && (!pit417_pterm_send_word(session->pterm, max)
        || !pit417_pterm_send_word(session->pterm, max / 2)))
        return false;
    if (pit417_text_visible(screen)) {
        pit417_ansi_show(screen);
        if (!session->pterm && !session->ega)
            pit417_ansi_music(session, MUSIC_HEALER);
        pit417_text_write(screen, 1, 6, 2, result, 78, true, 31);
    }
    if (session->ega)
        pit417_ega_label(session->ega, 1, 19, 46, 603, result, 15, 8);
    return wait_after_continue_prompt(session);
}

bool pit417_ansi_promote(struct session *session)
{
    if (!save_reset(session, true))
        return false;
    session->active_arena = NULL;
    session->departing = true;

    if (session->pterm && (!pit417_pterm_send_byte(session->pterm, 1) || !pit417_pterm_send_equipment(session)))
        return false;

    struct pit417_text *screen = &session->screen;
    if (!pit417_show_scene(screen, false, 91))
        return false;
    if (!session->pterm)
        od_clear_keybuffer();
    if (!pit417_dismiss(session, 23, 70) || !pit417_show_scene(screen, false, 92))
        return false;
    if (!session->pterm)
        od_clear_keybuffer();
    return pit417_dismiss(session, 21, 68);
}

static bool show_immortals(struct session *session)
{
    struct pit417_immortals table;
    if (!pit417_read_immortals(session->config.multiline, &table))
        return false;
    unsigned count = read_le16(table.bytes);
    if (session->pterm) {
        if (!pit417_pterm_send_word(session->pterm, count))
            return false;
        for (unsigned i = 0; i < count; ++i) {
            const char *entry = table.bytes + 2 + i * PIT417_IMMORTAL_ROW_SIZE;
            if (!pit417_pterm_send(session->pterm, entry, PIT417_IMMORTAL_ROW_SIZE))
                return false;
        }
    }

    struct pit417_text *screen = &session->screen;
    if (!pit417_text_visible(screen))
        return pit417_dismiss(session, 22, 16);
    clear_startup_screen(screen);
    if (!pit417_scene(screen, false, count ? 16 : 17))
        return false;
    if (session->ega && !pit417_ega_draw(session, count ? 16 : 17, true))
        return false;
    for (unsigned i = 0; i < count; ++i) {
        const char *entry = table.bytes + 2 + i * PIT417_IMMORTAL_ROW_SIZE;
        char value[37];
        int row = 9 + i;
        snprintf(value, sizeof value, "%02u", i + 1);
        text_at(screen, row, 3, value, 30);
        snprintf(value, sizeof value, "%.36s", entry);
        text_at(screen, row, 7, value, 27);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 66, 37 + (int)i * 12, 0, value, 11, 11);
        snprintf(value, sizeof value, "%ld", (long)(int32_t)read_le32(entry + 36));
        text_at(screen, row, 51, value, 27);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 384, 37 + (int)i * 12, 62, value, 11, 11);
        int32_t wins = (int32_t)read_le32(entry + 40);
        int64_t bouts = (int64_t)wins + (int32_t)read_le32(entry + 44);
        float percentage = wins > 0 && bouts > 0 ? (float)(100.0 * wins / bouts) : 0.0f;
        snprintf(value, sizeof value, "%6.2f%%", (double)percentage);
        text_at(screen, row, 72, value, 27);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 553, 37 + (int)i * 12, 53, value, 11, 11);
    }
    return wait_after_continue_prompt(session);
}

static bool slow_logon(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    clear_startup_screen(screen);
    if (!pit417_show_scene(screen, false, 15))
        return false;
    bool immortals;
    if (link) {
        pit417_screen_cursor(screen, 12, 64);
        int choice = pit417_pterm_answer(link, "YN");
        if (choice < 0)
            return false;
        immortals = choice == 'Y';
    } else {
        immortals = yes(12, 64);
    }
    if (pit417_text_visible(screen)) {
        text_at(screen, 12, 64, immortals ? "YES" : "NO", 30);
        pit417_ansi_show(screen);
    }
    if (immortals && !show_immortals(session))
        return false;
    clear_startup_screen(screen);
    return pit417_show_scene(screen, false, 18) && pit417_dismiss(session, 16, 64);
}

static bool registration(struct session *session)
{
    const char *heading = session->demo ? "DEMO VERSION" : "In Memorandum";
    const char *second_line = session->demo ? "00000000" : "James Royal Berry (1967-1999)";
    const char *third_line = session->demo ? "00/00/00" : "Doug Rhea (1963-2021)";
    const struct pit417_pterm *link = session->pterm;
    /* DOS PTERM shares this handshake with newer clients. Its heading holds
     * 12 characters and its serial and date each hold 9, plus terminators. */
    if (link && (!pit417_pterm_send_string(link, session->demo ? heading : "In Memoriam")
        || !pit417_pterm_send_string(link, session->demo ? second_line : "J. Berry")
        || !pit417_pterm_send_string(link, session->demo ? third_line : "Doug Rhea")
        || !pit417_pterm_send_word(link, PIT_RELEASE_NUMBER)))
        return false;
    struct pit417_text *screen = &session->screen;
    if (session->ega) {
        if (!pit417_ega_draw(session, 13, true))
            return false;
        pit417_ega_label(session->ega, 1, 73, 55, 0, session->demo
            ? "THE PIT v" PIT_VERSION " (Demo Version)" : "THE PIT v" PIT_VERSION, 14, 8);
        if (!pit417_ega_font(session->ega, "CHG9.FNT"))
            return false;
        pit417_ega_label(session->ega, 1, 223, 94, 0, heading, 12, 12);
        pit417_ega_label(session->ega, 1, 223, 105, 0, second_line, 12, 12);
        pit417_ega_label(session->ega, 1, 223, 116, 0, third_line, 12, 12);
        if (!pit417_ega_show(session))
            return false;
    } else if (pit417_text_visible(screen)) {
        clear_startup_screen(screen);
        if (!pit417_scene(screen, false, 13) || !pit417_scene(screen, false, 14))
            return false;
        text_at(screen, 2, 3, session->demo ? "THE PIT v" PIT_VERSION " (Demo Version)"
            : "THE PIT v" PIT_VERSION "   ", 78);
        text_at(screen, 6, 22, heading, 75);
        text_at(screen, 7, 22, second_line, 75);
        text_at(screen, 8, 22, third_line, 75);
        pit417_ansi_show(screen);
    }
    bool fast;
    if (link) {
        pit417_screen_cursor(screen, 12, 59);
        int answer = pit417_pterm_answer(link, "YN");
        if (answer < 0)
            return false;
        fast = answer == 'Y';
    } else {
        fast = yes(12, 59);
    }
    if (session->ega)
        pit417_ega_effect(session, 65);  /* WELCOME.VOC */
    else if (pit417_text_visible(screen)) {
        text_at(screen, 12, 59, fast ? "YES" : "NO", 30);
        pit417_ansi_show(screen);
    }
    return fast || slow_logon(session);
}

static bool show_ansi_hangup_penalty(struct session *session, int lost_levels, int lost_health)
{
    struct pit417_text *screen = &session->screen;
    if (!pit417_text_visible(screen))
        return true;
    pit417_text_clear(screen);
    if (!pit417_game_scene(screen, false, 90))
        return false;
    char label[20];
    if (lost_levels) {
        snprintf(label, sizeof label, "%d", lost_levels);
        text_at(screen, 14, 23, label, 27);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 232, 103, 0, label, 15, 8);
    }
    if (lost_health) {
        snprintf(label, sizeof label, "%d", lost_health);
        text_at(screen, 15, 23, label, 27);
        if (session->ega)
            pit417_ega_label(session->ega, 1, 232, 114, 0, label, 15, 8);
    }
    for (enum pit417_catalog kind = PIT417_MELEE; kind <= PIT417_RANGED; ++kind) {
        if (session->player.bytes[equipment_fields[kind]]) {
            struct equipment item;
            if (!pit417_equipped(session, kind, &item))
                return false;
            text_at(screen, 16 + kind, 23, item.name, 27);
            if (session->ega)
                pit417_ega_label(session->ega, 1, 232, 125 + 11 * kind, 0, item.name, 15, 8);
        }
    }
    pit417_ansi_show(screen);
    return true;
}

static bool apply_hangup_penalty(struct session *session)
{
    char *p = session->player.bytes;
    bool penalized = p[PIT417_PROFILE_HUNGUP] && p[PIT417_PROFILE_PENALTY] && session->config.hangup_penalty;
    if (session->pterm && !pit417_pterm_send_byte(session->pterm, !penalized))
        return false;
    if (!p[PIT417_PROFILE_HUNGUP])
        return true;
    if (penalized) {
        int level = read_le16(p + PIT417_PROFILE_LEVEL);
        int maximum = read_le16(p + PIT417_PROFILE_MAX_HEALTH);
        int level_cap = level / 5;
        int lost_levels = 1 + xp_random(level_cap > 4 ? level_cap : 4);
        if (lost_levels >= level)
            lost_levels = level - 1;
        int per_level = maximum / level;
        int lost_health = (per_level > 0 ? per_level : 1) * lost_levels;
        if (maximum < 11)
            lost_health = 0;
        else if (lost_health == 0)
            lost_health = 1;

        if (session->pterm && (!pit417_pterm_send_word(session->pterm, lost_levels)
            || !pit417_pterm_send_word(session->pterm, lost_health)))
            return false;
        if (!show_ansi_hangup_penalty(session, lost_levels, lost_health))
            return false;
        if (!session->pterm)
            od_clear_keybuffer();
        if (!pit417_dismiss(session, 20, 76))
            return false;

        write_le16(p + PIT417_PROFILE_LEVEL, level - lost_levels);
        write_le16(p + PIT417_PROFILE_MAX_HEALTH, maximum - lost_health);
        write_le16(p + PIT417_PROFILE_HEALTH, maximum - lost_health);
        pit417_equip(&session->player, PIT417_MELEE, 0);
        pit417_equip(&session->player, PIT417_RANGED, 0);
        pit417_normalize_profile(&session->player);
        if (session->pterm && !pit417_pterm_send_equipment(session))
            return false;
    }
    p[PIT417_PROFILE_HUNGUP] = 0;
    return pit417_save_session_player(session) == PIT417_PLAYER_OK;
}

static void prepare_departure(struct session *session, int remaining, bool hangup)
{
    char *p = session->player.bytes;
    unsigned minutes = session->reserved_pit_minutes + (remaining > 0 ? remaining : 0);
    if (minutes < read_le16(p + PIT417_PROFILE_MINUTES))
        write_le16(p + PIT417_PROFILE_MINUTES, minutes);
    if (hangup)
        p[PIT417_PROFILE_HUNGUP] = 1;
    pit417_set_turn_limits(&session->player);
}

static bool save_departure(struct session *session, int remaining, bool hangup, bool forced)
{
    session->have_profile = false;
    const struct pit417_battle_save *battle = pit417_interrupt_arena(session);
    bool released = pit417_release_rival(session);
    FILE *node = pit417_multiline_lock_nodes(session);
    if (session->online && !node)
        return false;
    if (!pit417_multiline_reload_defeated(session, node)) {
        pit417_multiline_depart(session, node, remaining, hangup || (forced && remaining > 0));
        return false;
    }
    prepare_departure(session, remaining, hangup);
    enum pit417_player_result result = pit417_depart_player(session->config.multiline,
        &session->saved, &session->player, battle);
    if (result == PIT417_PLAYER_BATTLE_ERROR) {
        fputs("Cannot save the 4.17 battle.\n", stderr);
        if (session->saved.bytes[PIT417_PROFILE_STATE] == 2)
            session->player = session->saved;
        else
            session->player.bytes[PIT417_PROFILE_STATE] = 1;
        prepare_departure(session, remaining, hangup);
        result = pit417_depart_player(session->config.multiline,
            &session->saved, &session->player, NULL);
    }
    bool offline = pit417_multiline_depart(session, node, remaining, hangup || (forced && remaining > 0));
    if (result == PIT417_PLAYER_OK && session->logged_arrival)
        pit417_ansi_log_event(session, "exited", NULL);
    return released && result == PIT417_PLAYER_OK && offline;
}

static void write_departure_bulletins(const struct session *session)
{
    const struct pit417_config *config = &session->config;
    for (unsigned mode = 0; mode < PIT417_BULLETIN_COUNT; ++mode) {
        unsigned active = config->bulletin_active[mode];
        if (active != 2 && !(active == 1 && session->first_login_today))
            continue;
        char path[PIT417_BULLETIN_PATH_SIZE + 1];
        strcpy(path, config->bulletin_path[mode]);
#ifdef ODPLAT_NIX
        for (char *p = path; *p; ++p)
            if (*p == '\\')
                *p = '/';
#endif
        const char *error = pit417_write_bulletin(mode, path, config->multiline);
        if (error)
            fprintf(stderr, "PBULL: %s: %s\n", error, path);
    }
}

static bool finish_session(struct session *session, int remaining, bool hangup, bool forced)
{
    if (session->finished)
        return true;
    session->finished = true;
    bool saved = !session->have_profile || save_departure(session, remaining, hangup, forced);
    if (saved)
        write_departure_bulletins(session);
    return saved;
}

static unsigned pterm_operator_event(const struct session *session, uint16_t scan)
{
    if (!scan)
        return 0;
    if (scan == (OD_KEY_F1 << 8))
        return PTERM_SYSOP_HELP;
    if (scan == (OD_KEY_F2 << 8))
        return PTERM_SYSOP_STATUS;
    if (scan == (OD_KEY_F5 << 8) || scan == session->pterm_drop_key)
        return PTERM_SYSOP_DROP;
    if (scan == (OD_KEY_F3 << 8) || scan == session->pterm_more_time_key)
        return PTERM_TIME_ADD;
    if (scan == (OD_KEY_F4 << 8) || scan == session->pterm_less_time_key)
        return PTERM_TIME_SUBTRACT;
    if (scan == (OD_KEY_F10 << 8) || scan == session->pterm_chat_key)
        return PTERM_SYSOP_CHAT;
    return 0;
}

static unsigned pterm_local_character(const struct pit417_pterm *link, uint16_t scan)
{
    if (!(scan & 0xff)) {
        switch (scan >> 8) {
        case 0x47: return '7';
        case 0x48: return '8';
        case 0x49: return '9';
        case 0x4b: return '4';
        case 0x4d: return '6';
        case 0x4f: return '1';
        case 0x50: return '2';
        case 0x51: return '3';
        default: return 0;
        }
    }
    unsigned key = scan & 0xff;
    return pit417_pterm_text_key(link, key) || key == '\b' || key == '\r' || key == 27 ? key : 0;
}

struct pterm_chat_cursor {
    unsigned row, column;
};

static void show_operator_chat_key(struct pit417_text *dialog, struct pterm_chat_cursor *cursor,
    const struct pit417_pterm *link, bool local, int key)
{
    enum { CHAT_ROWS = 6 };
    unsigned width = dialog->local_only ? 70 : PIT417_COLUMNS;
    unsigned top = local ? 8 : 15;
    uint8_t attr = local ? 14 : 11;
    if (dialog->monochrome)
        attr = mono_attr(attr);
    struct pit417_cell (*rows)[PIT417_COLUMNS] = dialog->pages[0] + top - 1;
    struct pit417_cell *line = rows[cursor->row];
    unsigned changed = cursor->row;
    unsigned suffix = 0;
    struct pit417_cell word[PIT417_COLUMNS - 41];
    struct pit417_cell space;
    space.character = ' ';
    space.attribute = attr;
    if (key == '\b') {
        if (cursor->column)
            --cursor->column;
        line[cursor->column] = space;
    } else if (pit417_pterm_text_key(link, key)) {
        line[cursor->column].attribute = attr;
        line[cursor->column++].character = (uint8_t)key;
        if (cursor->column == width) {
            unsigned split = width - 1;
            while (split > 40 && line[split].character != ' ')
                --split;
            if (split > 40) {
                suffix = width - 1 - split;
                memcpy(word, line + split + 1, suffix * sizeof word[0]);
                for (unsigned col = split + 1; col < width; ++col)
                    line[col] = space;
            }
        }
    } else if (key != '\r') {
        return;
    }

    unsigned last = cursor->row;
    if (key == '\r' || cursor->column == width) {
        if (++cursor->row == CHAT_ROWS) {
            memcpy(rows[0], rows[CHAT_ROWS - 2], 2 * sizeof rows[0]);
            for (unsigned row = 2; row < CHAT_ROWS; ++row)
                pit417_text_write(dialog, 0, top + row, 1, "", PIT417_COLUMNS, false, attr);
            cursor->row = 2;
            changed = 0;
            last = CHAT_ROWS - 1;
        } else {
            last = cursor->row;
        }
        memcpy(rows[cursor->row], word, suffix * sizeof word[0]);
        cursor->column = suffix;
    }
    if (!dialog->local_only)
        od_puttext(1, top + changed, PIT417_COLUMNS, top + last, rows[changed]);
    show_operator_rows(dialog, top + changed, top + last, dialog->pages[0]);
    pit417_screen_cursor(dialog, top + cursor->row, cursor->column + 1);
}

#ifndef ODPLAT_NIX
struct operator_dialog {
    struct pit417_text text;
    struct pit417_cell local[PIT417_PROMPT_ROW][PIT417_COLUMNS];
    struct pit417_cell caller[PIT417_PROMPT_ROW][PIT417_COLUMNS];
    unsigned top, bottom;
    INT caller_row, caller_column;
};

static struct operator_dialog *open_operator_dialog(struct pit417_text *screen, unsigned event)
{
    if (!screen->operator_view)
        return NULL;
    struct operator_dialog *popup = calloc(1, sizeof *popup);
    if (!popup)
        return NULL;
    bool chat = event == PTERM_SYSOP_CHAT;
    unsigned top = popup->top = chat ? 7 : event == PTERM_SYSOP_HELP ? 5 : 9;
    unsigned bottom = popup->bottom = chat ? 23 : event == PTERM_SYSOP_HELP ? 21 : 17;
    struct pit417_text *dialog = &popup->text;
    dialog->operator_view = true;
    dialog->local_only = !chat || screen->local_only;
    dialog->monochrome = screen->monochrome;
    if (!ODScrnGetText(1, top, PIT417_COLUMNS, bottom, popup->local[top - 1])
        || (!dialog->local_only
            && !od_gettext(1, top, PIT417_COLUMNS, bottom, popup->caller[top - 1]))) {
        free(popup);
        return NULL;
    }
    od_get_cursor(&popup->caller_row, &popup->caller_column);
    memcpy(dialog->resources, screen->resources, sizeof dialog->resources);
    size_t size = (bottom - top + 1) * sizeof popup->local[0];
    struct pit417_cell (*background)[PIT417_COLUMNS] = dialog->local_only ? popup->local : popup->caller;
    memcpy(dialog->pages[0][top - 1], background[top - 1], size);
    if (chat)
        memcpy(dialog->pages[1][top - 1], background[top - 1], size);
    if (!pit417_scene(dialog, false, chat ? 29 : event == PTERM_SYSOP_HELP ? 28 : 27)) {
        free(popup);
        return NULL;
    }
    if (event == PTERM_SYSOP_STATUS) {
        /* The original values describe the 16-bit DOS allocator. */
        pit417_text_write(dialog, 0, 12, 43, "N/A", 0, false, 43);
        pit417_text_write(dialog, 0, 13, 43, "N/A", 0, false, 43);
    }
    if (dialog->monochrome) {
        for (unsigned row = top - 1; row < bottom; ++row) {
            for (unsigned col = 0; col < PIT417_COLUMNS; ++col) {
                struct pit417_cell *cell = &dialog->pages[0][row][col];
                if (cell->attribute != background[row][col].attribute
                    || cell->character != background[row][col].character)
                    cell->attribute = mono_attr(cell->attribute);
            }
        }
    }
    if (!dialog->local_only)
        od_puttext(1, top, PIT417_COLUMNS, bottom, dialog->pages[0][top - 1]);
    show_operator_rows(dialog, top, bottom, dialog->pages[0]);
    if (chat)
        pit417_screen_cursor(dialog, 8, 1);
    return popup;
}

static void close_operator_dialog(struct pit417_text *screen, struct operator_dialog *popup)
{
    if (!popup)
        return;
    if (!popup->text.local_only) {
        od_puttext(1, popup->top, PIT417_COLUMNS, popup->bottom, popup->caller[popup->top - 1]);
        od_set_cursor(popup->caller_row, popup->caller_column);
    }
    show_operator_rows(screen, popup->top, popup->bottom, popup->local);
    ODScrnSetCursorPos(screen->cursor_column ? screen->cursor_column : popup->caller_column,
        screen->cursor_row ? screen->cursor_row : popup->caller_row);
    free(popup);
}
#endif

static void draw_ega_operator_chat(struct session *session, const struct pit417_text *dialog, bool local)
{
    const int y = local ? 21 : 97;
    const unsigned row = local ? 7 : 14;
    pit417_ega_fill(session->ega, 1, 4, y, 635, y + 64, 0);
    for (unsigned i = 0; i < 6; ++i) {
        char line[71];
        for (unsigned col = 0; col < sizeof line - 1; ++col) {
            unsigned ch = dialog->pages[0][row + i][col].character;
            line[col] = ch ? (char)ch : ' ';
        }
        line[sizeof line - 1] = '\0';
        pit417_ega_label(session->ega, 1, 6, y + 10 * (int)i, 0, line, local ? 14 : 11, 8);
    }
    pit417_ega_show(session);
}

static bool show_pterm_dialog(struct session *session, unsigned event, bool raw)
{
    const struct pit417_pterm *link = session->pterm;
    bool chat = event == PTERM_SYSOP_CHAT;
    if (!pit417_pterm_event(link, event) || (!chat && !pit417_pterm_announce_byte(link, 0x0f)))
        return false;

    struct pit417_text *dialog = NULL, *chat_text = NULL;
    struct pit417_ega_saved *ega_popup = NULL;
    if (session->ega) {
        ega_popup = pit417_ega_popup(session->ega, chat ? 29 : event == PTERM_SYSOP_HELP ? 28 : 27);
        if (ega_popup) {
            if (event == PTERM_SYSOP_STATUS) {
                pit417_ega_label(session->ega, 1, 355, 84, 0, "N/A", 15, 8);
                pit417_ega_label(session->ega, 1, 355, 97, 0, "N/A", 15, 8);
            }
            pit417_ega_show(session);
            if (chat) {
                chat_text = calloc(1, sizeof *chat_text);
                if (chat_text)
                    chat_text->local_only = true;
                dialog = chat_text;
            }
        }
    }
#ifndef ODPLAT_NIX
    struct operator_dialog *popup = session->ega ? NULL : open_operator_dialog(&session->screen, event);
    if (popup)
        dialog = &popup->text;
#endif
    session->pterm_dialog = event;
    session->pterm_dialog_minutes = od_control.user_timelimit;
    int key;
    if (chat) {
        struct pterm_chat_cursor cursors[2] = {{0}};
        do {
            session->pterm_chat_local_key = false;
            key = pit417_pterm_key(link, true);
            if (dialog && key >= 0 && key != PTERM_CLOSE_CHAT) {
                bool local = session->pterm_chat_local_key;
                show_operator_chat_key(dialog, &cursors[local ? 0 : 1], link, local, key);
                if (chat_text && session->ega)
                    draw_ega_operator_chat(session, dialog, local);
            }
        } while (key >= 0 && key != PTERM_CLOSE_CHAT);
    } else {
        key = pit417_pterm_key(link, raw);
    }
    od_control.user_timelimit = session->pterm_dialog_minutes;
    session->pterm_dialog = 0;
    free(chat_text);
    if (ega_popup) {
        pit417_ega_close_popup(session->ega, ega_popup);
        pit417_ega_show(session);
    }
#ifndef ODPLAT_NIX
    close_operator_dialog(&session->screen, popup);
#endif
    return key >= 0 && (chat ? pit417_pterm_event(link, event) : pit417_pterm_announce_byte(link, 0x0f));
}

static unsigned next_operator_key(struct session *session)
{
    uint16_t scan = session->pterm_operator_keys[0];
    --session->pterm_operator_count;
    memmove(session->pterm_operator_keys, session->pterm_operator_keys + 1,
        session->pterm_operator_count * sizeof scan);
    return scan;
}

static void adjust_operator_time(unsigned event)
{
    int minutes = od_control.user_timelimit;
    minutes += event == PTERM_TIME_ADD ? PTERM_TIME_STEP_MINUTES : -PTERM_TIME_STEP_MINUTES;
    od_control.user_timelimit = minutes < 0 ? 0 : minutes > PTERM_MAX_MINUTES ? PTERM_MAX_MINUTES : minutes;
    od_control.od_update_status_now = TRUE;
}

#ifndef ODPLAT_NIX
static void show_ansi_operator_dialog(struct session *session, unsigned event)
{
    struct operator_dialog *popup = open_operator_dialog(&session->screen, event);
    if (!popup)
        return;

    bool chat = event == PTERM_SYSOP_CHAT;
    unsigned minutes = od_control.user_timelimit;
    bool timeout_disabled = (od_control.od_disable & DIS_TIMEOUT) != 0;
    BOOL inactivity_disabled = od_control.od_disable_inactivity;
    od_control.od_disable |= DIS_TIMEOUT;
    od_control.od_disable_inactivity = TRUE;

    struct pterm_chat_cursor cursors[2] = {{0}};
    od_clear_keybuffer();
    while (od_carrier()) {
        tODInputEvent key;
        bool received = od_get_input(&key, 50, GETIN_RAW) != FALSE;
        od_control.user_timelimit = minutes;
        if (session->pterm_operator_count) {
            unsigned scan = next_operator_key(session);
            if (scan == (OD_KEY_F10 << 8))
                break;
        }
        if (!received)
            continue;
        if (!chat)
            break;
        if (key.EventType != EVENT_CHARACTER)
            continue;
        bool local = !key.bFromRemote;
        show_operator_chat_key(&popup->text, &cursors[local ? 0 : 1], NULL, local, key.chKeyPress);
    }
    od_clear_keybuffer();
    if (!timeout_disabled)
        od_control.od_disable &= ~DIS_TIMEOUT;
    od_control.od_disable_inactivity = inactivity_disabled;
    od_control.od_update_status_now = TRUE;
    close_operator_dialog(&session->screen, popup);
}

static void service_ansi_operator(struct session *session)
{
    while (session->pterm_operator_count) {
        unsigned event = pterm_operator_event(session, next_operator_key(session));
        switch (event) {
        case PTERM_SYSOP_HELP:
        case PTERM_SYSOP_STATUS:
        case PTERM_SYSOP_CHAT:
            show_ansi_operator_dialog(session, event);
            break;
        case PTERM_TIME_ADD:
        case PTERM_TIME_SUBTRACT:
            adjust_operator_time(event);
            break;
        case PTERM_SYSOP_DROP:
            session->departure_event = event;
            od_exit(od_control.od_errorlevel[ERRORLEVEL_ENABLE]
                ? od_control.od_errorlevel[ERRORLEVEL_DROPTOBBS] : ERRORLEVEL_DROPTOBBS - 1, FALSE);
            return;
        }
    }
}
#endif

static int service_pterm_operator(struct session *session, bool *raw)
{
    while (session->pterm_operator_count && !session->pterm_end_event) {
        unsigned scan = next_operator_key(session);
        unsigned event = pterm_operator_event(session, scan);
        if (!event) {
            uint8_t key = (uint8_t)pterm_local_character(session->pterm, scan);
            /* Only mirror extended letters into text fields and chat. */
            bool text = session->pterm_dialog ? session->pterm_dialog == PTERM_SYSOP_CHAT
                : session->pterm_text_input;
            if (key >= 0x80 && !text)
                continue;
            /* Mirroring the raw dismissal submits the caller's open editor. */
            if (*raw && session->pterm_dialog && session->pterm_dialog != PTERM_SYSOP_CHAT)
                return key;
            session->pterm_chat_local_key = session->pterm_dialog == PTERM_SYSOP_CHAT;
            bool sent = *raw ? pit417_pterm_raw(session->pterm, (const char *)&key, 1)
                : pit417_pterm_announce_byte(session->pterm, key);
            return sent ? key : -1;
        }
        if (event == PTERM_SYSOP_DROP) {
            session->pterm_end_event = event;
            break;
        }
        if (session->pterm_dialog) {
            if (event == PTERM_SYSOP_CHAT)
                return session->pterm_dialog == PTERM_SYSOP_CHAT ? PTERM_CLOSE_CHAT : 27;
            continue;
        }
        if (event == PTERM_SYSOP_HELP || event == PTERM_SYSOP_STATUS || event == PTERM_SYSOP_CHAT) {
            if (!session->ega)
                pit417_ega_display_close(&session->ega_display);
            if (!show_pterm_dialog(session, event, *raw))
                return -1;
            if (event == PTERM_SYSOP_CHAT)
                *raw = false;
            continue;
        }
        adjust_operator_time(event);
        if (session->ega)
            pit417_ega_show(session);
        if (!pit417_pterm_event(session->pterm, event))
            return -1;
        if (od_control.user_timelimit == 0)
            break;
    }
    return 0;
}

static void record_pterm_activity(void *context)
{
    struct session *session = context;
    session->pterm_last_key = pit417_ansi_session_milliseconds();
    session->pterm_idle_notice = false;
}

static void queue_pterm_operator_key(struct session *session, uint16_t scan)
{
    if (pterm_operator_event(session, scan)
            || (!(od_control.od_disable & DIS_LOCAL_INPUT) && pterm_local_character(session->pterm, scan)))
        queue_operator_key(session, scan);
}

static int poll_pterm_local_key(void *context, bool *raw)
{
    struct session *session = context;
    if (session->pterm_ended)
        return -1;
#ifndef ODPLAT_DOS32
    if (session->ega_display) {
        struct pit417_ega_event event;
        int result = pit417_ega_read_event(session->ega_display, &event, 0);
        if (result < 0 || (result > 0 && event.closed)) {
            if (session->ega)
                pit417_ega_end(session);
            else
                pit417_ega_display_close(&session->ega_display);
        } else if (result > 0 && event.key) {
            queue_pterm_operator_key(session, (uint16_t)event.key);
        }
    }
#endif
    if (session->pterm_dialog)
        od_control.user_timelimit = session->pterm_dialog_minutes;
    int local = service_pterm_operator(session, raw);
    if (local)
        return local;
    uint32_t idle = pit417_ansi_session_milliseconds() - session->pterm_last_key;
    unsigned event = session->pterm_end_event;
    if (!event) {
        if (od_control.user_timelimit <= 0)
            event = PTERM_TIME_EXPIRED;
        else if (!session->pterm_dialog && idle >= 180000)
            event = PTERM_INACTIVE;
    }
    if (!event) {
        if (!session->pterm_dialog && idle >= 90000 && !session->pterm_idle_notice) {
            session->pterm_idle_notice = true;
            if (!pit417_pterm_event(session->pterm, 0x0e))
                return -1;
        }
        return 0;
    }

    session->pterm_end_event = event;
    session->pterm_ended = true;
    /* Original PTERM reads the decision only in ordinary and resumed Arena fights. */
    bool send_decision = pit417_arena_has_save_decision(session);
    bool saved = finish_session(session, od_control.user_timelimit, false, true);
    bool retained = session->player.bytes[PIT417_PROFILE_STATE] == 2;
    bool closed = pit417_pterm_event(session->pterm, event)
        && (!send_decision || pit417_pterm_send_byte(session->pterm, retained));
    session->pterm_end_failed = !saved || !closed;
    return -1;
}

static void ODCALLBACK pterm_operator_key(INT16 key)
{
    struct session *session = open_session;
    if (session)
        queue_pterm_operator_key(session, (uint16_t)key);
}

static void enable_pterm(struct session *session)
{
    session->pterm_link.poll_local_key = poll_pterm_local_key;
    session->pterm_link.key_activity = record_pterm_activity;
    if (!session->pterm_link.packet && pit417_pterm_reliable_stream())
        session->pterm_link.window = &session->pterm_window;
    session->pterm = &session->pterm_link;
    session->pterm_last_key = pit417_ansi_session_milliseconds();
    /* Keep OpenDoors' clock deduction and carrier handling. Send timeout
     * events from an application key wait so the caller can acknowledge. */
    od_control.od_disable |= DIS_TIMEOUT;
    od_control.od_disable_inactivity = TRUE;
    session->pterm_drop_key = od_control.key_drop2bbs;
    session->pterm_more_time_key = od_control.key_moretime;
    session->pterm_less_time_key = od_control.key_lesstime;
    session->pterm_shell_key = od_control.key_dosshell;
    session->pterm_chat_key = od_control.key_chat;
    memcpy(session->pterm_status_keys, od_control.key_status, sizeof session->pterm_status_keys);
    od_control.key_drop2bbs = 0;
    od_control.key_moretime = 0;
    od_control.key_lesstime = 0;
    od_control.key_chat = 0;
    /* OpenDoors personalities can intercept PIT's console keys. */
    if (pterm_operator_event(session, od_control.key_dosshell))
        od_control.key_dosshell = 0;
    for (unsigned i = 0; i < sizeof od_control.key_status / sizeof od_control.key_status[0]; ++i) {
        if (pterm_operator_event(session, od_control.key_status[i]))
            od_control.key_status[i] = 0;
    }
    od_control.od_local_input = pterm_operator_key;
}

static void show_departure(struct session *session, const char *reason)
{
    struct pit417_text *screen = &session->screen;
    if (!pit417_text_visible(screen) || !pit417_scene(screen, false, 66))
        return;

    /* Keep the completed handoff from being interrupted by a time limit. */
    od_control.od_disable |= DIS_TIMEOUT;
    od_control.od_disable_inactivity = TRUE;
    char minutes[16];
    snprintf(minutes, sizeof minutes, "%-3u", (unsigned)read_le16(session->player.bytes + PIT417_PROFILE_MINUTES));
    if (session->ega && pit417_ega_draw(session, 66, true)) {
        pit417_ega_label(session->ega, 1, 188, 61, 263, reason, 14, 8);
        pit417_ega_label(session->ega, 1, 274, 80, 0, minutes, 14, 8);
        if (!pit417_ega_show(session))
            return;
        for (int step = 1; step <= 31; ++step) {
            int end = 220 + 200 * step / 31;
            pit417_ega_fill(session->ega, 1, 220, 122, end, 128, 4);
            if (!pit417_ega_show(session))
                return;
            od_sleep(50);
        }
        pit417_ega_effect(session, 63);  /* EXIT01.VOC */
        pit417_ega_effect(session, 64);  /* EXIT02.VOC */
        return;
    }
    pit417_text_write(screen, 1, 9, 23, reason, 38, true, 62);
    text_at(screen, 11, 34, minutes, 14);
    pit417_ansi_show(screen);
    const struct pit417_cell block = {0xdb, 4};
    for (int column = 26; column <= 56; ++column) {
        pit417_ansi_show_cell(screen, 15, column, block);
        od_sleep(50);
    }
    pit417_screen_cursor(screen, 15, 57);
    od_sleep(1000);
}

static const char *departure_reason(const struct session *session, bool hangup)
{
    if (hangup)
        return "PLAYER HUNGUP...";
    unsigned event = session->pterm_end_event ? session->pterm_end_event : session->departure_event;
    if (event == PTERM_TIME_EXPIRED)
        return "YOU RAN OUT OF TIME...";
    if (event == PTERM_INACTIVE || event == PTERM_SYSOP_DROP)
        return "THE GAME TIMED OUT...";
    return session->arena_defeated ? "YOU WERE KILLED IN COMBAT" : "YOU ARE EXITING NORMALLY";
}

static void ODCALLBACK time_notice(char *message)
{
    if (open_session) {
        if (open_session->pterm_handoff)
            return;
#ifndef ODPLAT_NIX
        if (open_session->screen.operator_view && !open_session->ega && message == od_control.od_inactivity_warning)
            ODScrnDisplayString("\a");
#endif
    }
    if ((!open_session || !open_session->have_profile)
        && (message == od_control.od_no_time || message == od_control.od_inactivity_timeout))
        od_disp_str(message);
}

static void ODCALLBACK before_exit(void)
{
#ifdef ODPLAT_NIX
    /* OpenDoors restores the original stdio baud before this hook,
     * even when native local startup opened no communications object. */
    if (od_control.od_force_local && od_control.od_com_method == 0)
        od_control.baud = 0;
#endif
    if (!open_session)
        return;
    if (!open_session->ega)
        pit417_ega_display_close(&open_session->ega_display);
    if (!open_session->have_profile) {
        finish_session(open_session, 0, false, true);
        if (open_session->pterm_handoff)
            pterm_handoff(open_session, false);
        pit417_ega_end(open_session);
        return;
    }
    /* The snapshot includes withheld BBS minutes. Only carrier loss is a
     * player hangup, even if the sysop or inactivity timer drops the line. */
    const tODExitInfo *info = od_get_exit_info();
    int remaining = info->minutes_remaining - od_control.od_maxtime_deduction;
    bool hangup = open_session->remote && info->reason == OD_EXIT_CARRIER_LOST;
    if (!open_session->pterm_handoff) {
        switch (info->reason) {
        case OD_EXIT_TIME_EXPIRED:
        case OD_EXIT_DOOR_LIMIT:
            open_session->departure_event = PTERM_TIME_EXPIRED;
            break;
        case OD_EXIT_INACTIVITY:
            open_session->departure_event = PTERM_INACTIVE;
            break;
        case OD_EXIT_HANGUP:
        case OD_EXIT_RETURN_TO_BBS:
            open_session->departure_event = PTERM_SYSOP_DROP;
            break;
        }
    }
    bool saved = finish_session(open_session, remaining, hangup, true);
    if (!saved)
        fputs("Cannot save the 4.17 profile on departure.\n", stderr);
    if (open_session->pterm_handoff) {
        pterm_handoff(open_session, saved && !hangup);
    }
    if (hangup)
        open_session->screen.local_only = true;
    if (saved) {
        show_departure(open_session, departure_reason(open_session, hangup));
        pit417_ega_end(open_session);
        if (!open_session->screen.local_only)
            print_message("RETURNING YOU TO THE SYSTEM...");
    } else {
        pit417_ega_end(open_session);
        if (!open_session->screen.local_only)
            print_message("Cannot save the 4.17 profile on departure.");
    }
}

static enum pit417_pterm_activation read_opening(struct session *session, bool text_only)
{
    if (text_only || !session->remote)
        return pit417_ansi_answer(" ") ? PIT417_PTERM_ANSI : PIT417_PTERM_FAILED;

    tODInputEvent event;
    while (pit417_ansi_input(&event, OD_NO_TIMEOUT, GETIN_RAW)) {
        if (event.EventType != EVENT_CHARACTER)
            continue;
        if (event.chKeyPress == ' ')
            return PIT417_PTERM_ANSI;
        if (!event.bFromRemote || event.chKeyPress != PIT417_PTERM_PREFIX)
            continue;

        session->pterm_handoff = true;
        session->screen.local_only = true;
        show_connection_status(&session->screen, 4);
        session->pterm_link = pit417_pterm_opendoors;
        session->pterm_link.context = session;
        enum pit417_pterm_activation activation = pit417_pterm_activate(&session->pterm_link);
        if (activation == PIT417_PTERM_ACTIVE) {
            show_connection_status(&session->screen, 5);
            enable_pterm(session);
        } else if (activation == PIT417_PTERM_ANSI) {
            session->pterm_handoff = false;
            session->screen.local_only = false;
        } else {
            show_connection_status(&session->screen, 6);
            if (activation == PIT417_PTERM_REJECTED
                && pit417_pterm_key(&session->pterm_link, false) < 0)
                return PIT417_PTERM_FAILED;
        }
        return activation;
    }
    return PIT417_PTERM_FAILED;
}

static const char *play(struct session *session, const struct options *options)
{
    bool local = options->mode != LAUNCH_BBS;
    bool text_only = local && options->local_text;
    char login[36] = "";
    if (local) {
        pit417_ega_begin(session);
        clear_startup_screen(&session->screen);
        if (!pit417_scene(&session->screen, false, 1) || !pit417_ega_draw(session, 1, true))
            return "Cannot display the 4.17 local login scene.";
        pit417_ansi_show(&session->screen);
        do {
            unsigned edited = session->ega ? pit417_ega_edit(session, login, 35, false, 111, 108, 422, 14, 3)
                : pit417_ansi_edit_line(&session->screen, login, 14, 23, 35, false, 63, 63);
            if (edited != EDIT_RETURN_ACCEPT)
                return "A login name is required.";
        } while (!login[0]);
    } else {
        snprintf(login, sizeof login, "%.35s",
            od_control.user_handle[0] ? od_control.user_handle : od_control.user_name);
    }
    for (char *c = login; *c; ++c)
        *c = toupper((unsigned char)*c);
    size_t length = strlen(login);
    while (length && login[length - 1] == ' ')
        login[--length] = '\0';
    if (!login[0])
        return "A login name is required.";

    struct tm today;
    time_t now = time(NULL);
    if (!localtime_r(&now, &today))
        return "Cannot read the local date.";
    uint32_t seconds = today.tm_hour * 3600UL + today.tm_min * 60UL + today.tm_sec;
    uint32_t start = session->config.down_start, end = session->config.down_end;
    if (session->config.game_down && (start <= end
        ? seconds >= start && seconds <= end : seconds >= start || seconds <= end))
        return "The PIT is closed for this session.";

    clear_startup_screen(&session->screen);
    show_load_status(session);
    if (!pit417_scene(&session->screen, false, 3))
        return "Cannot display the 4.17 opening scene.";
    if (session->ega) {
        if (!show_ega_opening(session, login))
            return "Cannot display the 4.17 EGA opening scene.";
    } else {
        show_opening(session, text_only);
    }
    enum pit417_pterm_activation activation = read_opening(session, text_only);
    if (activation == PIT417_PTERM_FAILED)
        return "Cannot complete the 4.17 opening prompt.";
    if (activation == PIT417_PTERM_REJECTED)
        return NULL;
    if (activation == PIT417_PTERM_ANSI)
        od_set_attrib(7);
    else if (activation == PIT417_PTERM_ACTIVE) {
        pit417_ega_begin(session);
        if (session->ega) {
            pit417_ega_draw(session, 0, true);
            pit417_ega_footer(session, login);
            pit417_ega_draw(session, 5, false);
            pit417_ega_show(session);
        }
    }

    const struct pit417_pterm *link = session->pterm;
    struct pit417_header header;
    enum pit417_player_result result = pit417_find_player(session->config.multiline,
        login, &session->saved, link ? &header : NULL);
    bool returning = result == PIT417_PLAYER_OK || result == PIT417_PLAYER_BAD_CHECKSUM;
    if (!returning && result != PIT417_PLAYER_NOT_FOUND)
        return "Cannot read PITDAT.DAT or the 4.17 player files.";
    unsigned number = returning ? read_le16(session->saved.bytes + PIT417_PROFILE_NUMBER) : 0;
    if (link && !pit417_pterm_startup(link, &session->game, &header, session->config.multiline, number))
        return "Cannot send the 4.17 PTERM startup records.";

    if (result == PIT417_PLAYER_NOT_FOUND) {
        if (!(link ? sign_up_pterm(session, login, &today) : sign_up(session, login, &today)))
            return "Cannot create the 4.17 player record.";
    } else {
        if (link && (!pit417_pterm_send(link, session->saved.bytes, sizeof session->saved.bytes)
            || !pit417_pterm_send_word(link, result == PIT417_PLAYER_OK)))
            return "Cannot send the 4.17 PTERM profile.";
        if (result == PIT417_PLAYER_BAD_CHECKSUM) {
            if (link && pit417_show_scene(&session->screen, false, 89) && pit417_dismiss(session, 18, 70))
                return NULL;
            return "Cannot read PITDAT.DAT or the 4.17 player files.";
        }
        if (!link && session->saved.bytes[PIT417_PROFILE_STATE] == 3)
            return "Your character is already under attack.";
        if (!ready_profile(&session->saved, link != NULL))
            return "The 4.17 profile has an invalid status or balance.";
        session->player = session->saved;
        pit417_normalize_profile(&session->player);
        if (link && !pit417_pterm_send_equipment(session))
            return "Cannot send the 4.17 PTERM equipment.";
        refresh_day(session, &today, true);
        bool busy = session->player.bytes[PIT417_PROFILE_STATE] == 3;
        if ((!session->config.multiline || busy) && pit417_save_session_player(session) != PIT417_PLAYER_OK)
            return "Cannot update the 4.17 player record.";
        if (link && !pit417_pterm_login_updates(link, &session->player))
            return "Cannot send the 4.17 PTERM login updates.";
    }

    if (link) {
        uint16_t minutes = read_le16(session->player.bytes + PIT417_PROFILE_MINUTES);
        uint32_t seconds_left = pit417_remaining_seconds();
        if (seconds_left > 60UL * minutes)
            seconds_left = 60UL * minutes;
        if (!pit417_pterm_send_dword(link, seconds_left))
            return "Cannot send the 4.17 PTERM time limit.";
        if (seconds_left == 0) {
            session->departure_event = PTERM_TIME_EXPIRED;
            if (session->screen.operator_view) {
                clear_startup_screen(&session->screen);
                text_at(&session->screen, 1, 1, "<[ YOU HAVE NO TIME LEFT IN THE PIT! ]>", 15);
                text_at(&session->screen, 3, 1, "RETURNING YOU TO THE SYSTEM...", 14);
                if (session->ega) {
                    pit417_ega_label(session->ega, 1, 5, 3, 630, "YOU HAVE NO TIME LEFT IN THE PIT!", 15, 8);
                    pit417_ega_label(session->ega, 1, 5, 23, 630, "RETURNING YOU TO THE SYSTEM...", 14, 8);
                }
                pit417_ansi_show(&session->screen);
                pit417_screen_cursor(&session->screen, 4, 1);
            }
            return NULL;
        }
        if (session->config.multiline) {
            uint8_t state = session->player.bytes[PIT417_PROFILE_STATE];
            if (!pit417_pterm_send_byte(link, state))
                return "Cannot send the 4.17 PTERM multiline state.";
            if (state == 3) {
                struct pit417_text *screen = &session->screen;
                if (screen->operator_view && pit417_game_scene(screen, false, 104)) {
                    pit417_text_write(screen, 1, 11, 24, "YOUR SIMULATION IS BEING ATTACKED", 36, true, 0x4f);
                    if (session->ega)
                        pit417_ega_label(session->ega, 1, 196, 83, 246, "YOUR SIMULATION IS BEING ATTACKED", 15, 8);
                    pit417_ansi_show(screen);
                }
                return pit417_dismiss(session, 13, 57) ? NULL : "Cannot dismiss the 4.17 busy notice.";
            }
        }
    }

    if (session->config.multiline) {
        result = pit417_multiline_arrive(session);
        if (result == PIT417_PLAYER_CHANGED)
            return "This player or node is already online.";
        if (result != PIT417_PLAYER_OK)
            return "Cannot register the 4.17 node.";
    }
    session->have_profile = true;
    /* Count down the shorter allowance. Keep the excess for its owner:
     * OpenDoors restores BBS time on exit, and we restore PIT time on save. */
    int minutes = read_le16(session->player.bytes + PIT417_PROFILE_MINUTES);
    int available = od_control.user_timelimit > 0 ? od_control.user_timelimit : 0;
    if (available < minutes)
        session->reserved_pit_minutes = minutes - available;
    if (minutes == 0 || available == 0)
        return "Your time in The PIT has expired.";
    if (available > minutes) {
        od_control.od_maxtime_deduction += available - minutes;
        od_control.user_timelimit = minutes;
    }
    session->screen.menu_type = (uint8_t)session->player.bytes[PIT417_PROFILE_MENU_TYPE];
    session->screen.monochrome = !session->player.bytes[PIT417_PROFILE_COLOR];
    if (session->screen.menu_type > 2)
        session->screen.menu_type = 0;
    session->logged_arrival = pit417_ansi_log_event(session, "entered", NULL);

    if (!registration(session))
        return "Cannot complete 4.17 registration or slow logon.";
    if (link && !pit417_pterm_send_byte(link, session->demo))
        return "Cannot send the 4.17 PTERM demo flag.";
    if (reaches_demo_cap(session, &session->player) && !demo_reset(session))
        return "Cannot complete the 4.17 demo reset.";
    uint8_t state = session->player.bytes[PIT417_PROFILE_STATE];
    if (link && !pit417_pterm_send_byte(link, state))
        return "Cannot send the 4.17 PTERM player state.";
    bool village_redraw = state == 2;
    bool promote = (int16_t)read_le16(session->player.bytes + PIT417_PROFILE_LEVEL) > pit417_immortal_cutoff(session);
    if (village_redraw) {
        if (!pit417_resume_arena(session))
            return "Cannot resume the 4.17 Arena battle.";
    } else if (promote) {
        if (!pit417_ansi_promote(session))
            return "Cannot complete 4.17 Immortal promotion.";
    } else {
        if (link && !pit417_pterm_send_byte(link, 0))
            return "Cannot send the 4.17 PTERM Immortal status.";
        if (!apply_hangup_penalty(session))
            return "Cannot complete the 4.17 hangup-penalty check.";
        if (!recover_health(session))
            return "Cannot complete 4.17 Temple recovery.";
    }
    if (!session->departing) {
        if (!pit417_ambushes(session, &village_redraw))
            return "Cannot complete the 4.17 Village ambush.";
        if (!session->departing && !(link ? pterm_village(session) : village(session, village_redraw)))
            return "Cannot complete the 4.17 menu action.";
    }
    return NULL;
}

static void usage(FILE *stream)
{
    fputs("The PIT! " PIT_VERSION "\n"
          "Copyright 1990-92 by James R. Berry and Midas Touch Software\n"
          "GPL version 2 or later. See COPYING.\n"
          "Usage: PIT [/LOCAL"
#ifdef ODPLAT_NIX
          " | /STDIO"
#endif
          "] [/TEXT] [/NODE=n] [/PATH=directory] [/GAME=file] [/NOMUSIC] [/DEMO]\n",
        stream);
}

static void return_to_bbs(int status)
{
#ifdef ODPLAT_DOS32
    /* Allow the transmit buffer to drain before the serial driver closes. */
    if (!od_control.od_force_local && od_control.baud && od_carrier()) {
        tODMilliSec drain = 60 + (od_control.od_com_tx_buf * 10000UL
            + od_control.baud - 1) / od_control.baud;
        od_sleep(drain > 10000 ? 10000 : drain);
    }
#endif
    od_exit(status, FALSE);
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i) {
        if (!stricmp(argv[i], "/HELP") || !strcmp(argv[i], "?")) {
            usage(stdout);
            return 0;
        }
    }
    struct options options = {0};
    if (!parse_options(&options, argc, argv)) {
        usage(stderr);
        return 1;
    }
    struct session *session = calloc(1, sizeof *session);
    if (!session) {
        fputs("Cannot allocate the 4.17 session.\n", stderr);
        return 1;
    }
    session->no_music = options.no_music;
    session->demo = options.demo;
    const char *error = NULL;
    bool screen_open = false;
    if (pit417_load_config(&session->config, options.node, &error)) {
        if (pit417_load_game(&session->game,
                options.game_name ? options.game_name : session->config.game_name, &error)) {
            if (session->game.starting_cash < 0 || session->game.starting_cash > PIT417_MONEY_MAX)
                error = "The game file has an invalid starting cash amount.";
            else if (!(screen_open = pit417_text_open(&session->screen)))
                error = "Cannot open PIT.TLF, PIT.RLF, INSTRUCT.TLF, or PIT.MNU.";
        }
    }

    bool opened = false;
    if (!error) {
        xp_randomize();
        opened = init_door(&session->config, &options);
        if (!opened)
            error = "The configured drop-file path or format is unavailable in this build.";
        else {
            session->remote = !od_control.od_force_local && od_control.baud != 0;
            session->graphics_display = graphics_requested(&session->config, &options) && !od_control.od_silent_mode;
            open_session = session;
            start_operator_display(session);
            od_control.od_before_exit = before_exit;
            od_control.od_time_msg_func = time_notice;
            error = play(session, &options);
            if (session->pterm_ended)
                error = session->pterm_end_failed ? "Cannot complete the 4.17 PTERM departure." : NULL;
            if (session->pterm && !pit417_pterm_drain(session->pterm) && !error)
                error = "Cannot complete the 4.17 PTERM exchange.";
            if (error)
                session->player = session->saved;
            bool had_profile = session->have_profile;
            bool hangup = had_profile && session->remote && !od_carrier();
            if (!finish_session(session, od_control.user_timelimit, hangup, false) && !error)
                error = "Cannot save the 4.17 profile on departure.";
            if (session->pterm_handoff) {
                pterm_handoff(session, !error && !hangup);
                if (error)
                    fprintf(stderr, "%s\n", error);
            }
            if (hangup)
                session->screen.local_only = true;
            if (!error && (had_profile || (session->pterm_ended
                && read_le16(session->player.bytes + PIT417_PROFILE_NUMBER))))
                show_departure(session, departure_reason(session, hangup));
            od_control.od_time_msg_func = NULL;
            if (session->pterm) {
                od_control.od_local_input = NULL;
                od_control.key_drop2bbs = session->pterm_drop_key;
                od_control.key_moretime = session->pterm_more_time_key;
                od_control.key_lesstime = session->pterm_less_time_key;
                od_control.key_dosshell = session->pterm_shell_key;
                od_control.key_chat = session->pterm_chat_key;
                memcpy(od_control.key_status, session->pterm_status_keys, sizeof session->pterm_status_keys);
            }
            /* Keep the exit hook installed to restore native local mode
             * after this session's own cleanup. */
            pit417_ega_end(session);
            open_session = NULL;
        }
    }
    if (screen_open)
        pit417_text_close(&session->screen);
    if (session->game.file)
        fclose(session->game.file);
    bool used_pterm = session->pterm_handoff;
    pit417_pterm_close(&session->pterm_link);
    free(session);

    if (opened) {
        if (!used_pterm)
            print_message(error ? error : "RETURNING YOU TO THE SYSTEM...");
        return_to_bbs(error ? 1 : 0);
    } else if (error) {
        fprintf(stderr, "%s\n", error);
    }
    return error != NULL;
}
