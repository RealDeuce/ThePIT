#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "OpenDoor.h"
#include "filewrap.h"
#include "packedio.h"
#include "ansi.h"
#include "ega.h"
#include "pterm_ui.h"

enum {
    NODE_HEADER = 4, NODE_SIZE = 27, NODE_SLOTS = PIT417_NODE_MAX + 1,
    NODE_FILE_SIZE = NODE_HEADER + NODE_SIZE * NODE_SLOTS,
    NODE_ONLINE = 0, NODE_CHAT = 1, NODE_ACTIVITY = 2, NODE_CHALLENGES = 3,
    NODE_PLAYER = 4, NODE_ALIAS = 6, NODE_ALIAS_WIDTH = 20,
    CHAT_HEADER = 3, CHAT_RING = CHAT_HEADER + 4 * NODE_SLOTS,
    CHAT_RECORD = 56, CHAT_SLOTS = 500, CHAT_FILE_SIZE = CHAT_RING + CHAT_RECORD * CHAT_SLOTS,
    CHAT_SOURCE = 1, CHAT_TARGET = 3, CHAT_BODY = 5, CHAT_WIDTH = 45,
    CHAT_ROWS = 11, CHAT_INPUT_ROW = 17, CHAT_INPUT_COL = 18,
    INVITATION_SIZE = 4, INVITATION_MILLISECONDS = 15000
};

struct chat_cursor {
    unsigned position;
    uint8_t generation;
};

struct chat_line {
    unsigned source;
    char alias[NODE_ALIAS_WIDTH + 1], text[51];
    uint8_t color;
};

struct chat_view {
    struct chat_cursor cursor;
    struct chat_line lines[CHAT_ROWS];
    unsigned count;
};

static bool read_at(FILE *file, long offset, char *bytes, size_t size)
{
    return fseek(file, offset, SEEK_SET) == 0 && fread(bytes, 1, size, file) == size;
}

static bool write_at(FILE *file, long offset, const char *bytes, size_t size)
{
    clearerr(file);
    return fseek(file, offset, SEEK_SET) == 0 && fwrite(bytes, 1, size, file) == size && fflush(file) == 0;
}

static FILE *open_table(const char *name, long size, long header, bool create)
{
    FILE *file = pit417_open_shared_table(NULL, name, create, header);
    if (!file)
        return NULL;
    long length = -1;
    if (setvbuf(file, NULL, _IONBF, 0) == 0 && fseek(file, 0, SEEK_END) == 0)
        length = ftell(file);
    if (length == 0 && create) {
        char zero[256] = {0};
        while (length < size) {
            size_t part = size - length < (long)sizeof zero ? (size_t)(size - length) : sizeof zero;
            if (fwrite(zero, 1, part, file) != part)
                break;
            length += (long)part;
        }
        if (length != size)
            chsize(fileno(file), 0);
    }
    if (length != size) {
        pit417_close_locked(file, 0, header);
        return NULL;
    }
    return file;
}

static FILE *open_nodes(bool create)
{
    return open_table("MLTNODE.LST", NODE_FILE_SIZE, NODE_HEADER, create);
}

static FILE *open_chat(bool create)
{
    return open_table("CHATNODE.LST", CHAT_FILE_SIZE, CHAT_HEADER, create);
}

static long node_offset(unsigned node)
{
    return NODE_HEADER + (long)node * NODE_SIZE;
}

static bool load_node(unsigned node, char row[NODE_SIZE], unsigned *channels)
{
    FILE *file = open_nodes(false);
    if (!file)
        return false;
    char header[NODE_HEADER];
    bool ok = node <= PIT417_NODE_MAX && read_at(file, node_offset(node), row, NODE_SIZE)
        && (!channels || read_at(file, 0, header, sizeof header));
    if (ok && channels)
        *channels = read_le16(header + 2);
    pit417_close_locked(file, 0, NODE_HEADER);
    return ok;
}

static bool save_node(FILE *file, unsigned node, const char *header, const char *old, const char *row)
{
    char updated[NODE_HEADER];
    for (unsigned flag = NODE_ONLINE; flag <= NODE_CHAT; ++flag) {
        int count = (int)read_le16(header + 2 * flag) + (row[flag] != 0) - (old[flag] != 0);
        if (count < 0 || count > NODE_SLOTS)
            return false;
        write_le16(updated + 2 * flag, count);
    }
    if (write_at(file, node_offset(node), row, NODE_SIZE) && write_at(file, 0, updated, sizeof updated))
        return true;
    write_at(file, node_offset(node), old, NODE_SIZE);
    write_at(file, 0, header, NODE_HEADER);
    return false;
}

enum pit417_player_result pit417_multiline_arrive(struct session *session)
{
    FILE *chat = open_chat(true);
    if (!chat)
        return PIT417_PLAYER_ERROR;
    pit417_close_locked(chat, 0, CHAT_HEADER);
    FILE *file = open_nodes(true);
    if (!file)
        return PIT417_PLAYER_ERROR;

    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    char header[NODE_HEADER], old[NODE_SIZE], row[NODE_SIZE];
    unsigned local = session->config.node;
    unsigned number = read_le16(session->player.bytes + PIT417_PROFILE_NUMBER);
    if (!read_at(file, 0, header, sizeof header) || !read_at(file, node_offset(local), old, sizeof old)
        || fseek(file, NODE_HEADER, SEEK_SET) != 0)
        goto done;
    unsigned online = 0, channels = 0;
    for (unsigned node = 0; node < NODE_SLOTS; ++node) {
        if (fread(row, 1, sizeof row, file) != sizeof row)
            goto done;
        if (row[NODE_ONLINE] && (node == local || read_le16(row + NODE_PLAYER) == number)) {
            result = PIT417_PLAYER_CHANGED;
            goto done;
        }
        online += row[NODE_ONLINE] != 0;
        channels += row[NODE_CHAT] != 0;
    }
    /* The node scan reconciles counts before publishing a new member. */
    char counted[NODE_HEADER];
    write_le16(counted, online);
    write_le16(counted + 2, channels);
    memset(row, 0, sizeof row);
    row[NODE_ONLINE] = 1;
    write_le16(row + NODE_PLAYER, number);
    snprintf(row + NODE_ALIAS, NODE_ALIAS_WIDTH + 1, "%.20s", session->player.bytes + PIT417_PROFILE_ALIAS);
    if (!save_node(file, local, counted, old, row))
        goto done;
    result = pit417_arrive_player(&session->saved, &session->player, local);
    if (result == PIT417_PLAYER_OK) {
        session->saved = session->player;
        session->online = true;
    } else {
        write_at(file, node_offset(local), old, sizeof old);
        write_at(file, 0, header, sizeof header);
    }

done:
    pit417_close_locked(file, 0, NODE_HEADER);
    return result;
}

static bool read_owned_node(FILE *file, const struct session *session, char row[NODE_SIZE])
{
    return read_at(file, node_offset(session->config.node), row, NODE_SIZE) && row[NODE_ONLINE]
        && read_le16(row + NODE_PLAYER) == read_le16(session->saved.bytes + PIT417_PROFILE_NUMBER);
}

static bool update_local_node(FILE *file, const struct session *session, bool online, bool chat,
    bool challenges, int activity)
{
    char header[NODE_HEADER], old[NODE_SIZE], row[NODE_SIZE];
    unsigned local = session->config.node;
    bool ok = read_at(file, 0, header, sizeof header) && read_owned_node(file, session, old);
    if (ok) {
        memcpy(row, old, sizeof row);
        row[NODE_ONLINE] = online;
        row[NODE_CHAT] = chat;
        row[NODE_CHALLENGES] = challenges;
        if (!online || activity >= 0)
            row[NODE_ACTIVITY] = activity >= 0 ? activity : 0;
        ok = save_node(file, local, header, old, row);
    }
    return ok;
}

static bool set_chat_membership(const struct session *session, bool chat, bool challenges, int activity)
{
    FILE *file = open_nodes(false);
    if (!file)
        return false;
    bool ok = update_local_node(file, session, true, chat, challenges, activity);
    pit417_close_locked(file, 0, NODE_HEADER);
    return ok;
}

static bool read_cursor(FILE *file, struct chat_cursor *cursor)
{
    char header[CHAT_HEADER];
    if (!read_at(file, 0, header, sizeof header))
        return false;
    cursor->position = read_le16(header);
    cursor->generation = (uint8_t)header[2];
    return cursor->position < CHAT_SLOTS;
}

static struct chat_cursor advance(struct chat_cursor cursor)
{
    if (++cursor.position == CHAT_SLOTS) {
        cursor.position = 0;
        ++cursor.generation;
    }
    return cursor;
}

static long chat_offset(struct chat_cursor cursor)
{
    return CHAT_RING + (long)CHAT_RECORD * cursor.position;
}

static bool publish_chat(unsigned node, unsigned target, char command, const char *body)
{
    FILE *file = open_chat(false);
    if (!file)
        return false;
    struct chat_cursor cursor;
    bool ok = read_cursor(file, &cursor);
    if (ok) {
        char previous[CHAT_RECORD], record[CHAT_RECORD] = {0};
        char old_head[CHAT_HEADER], head[CHAT_HEADER];
        write_le16(old_head, cursor.position);
        old_head[2] = cursor.generation;
        cursor = advance(cursor);
        write_le16(head, cursor.position);
        head[2] = cursor.generation;
        record[0] = command;
        write_le16(record + CHAT_SOURCE, node);
        write_le16(record + CHAT_TARGET, target);
        snprintf(record + CHAT_BODY, sizeof record - CHAT_BODY, "%.45s", body);
        long offset = chat_offset(cursor);
        ok = read_at(file, offset, previous, sizeof previous);
        if (ok && !(write_at(file, offset, record, sizeof record) && write_at(file, 0, head, sizeof head))) {
            write_at(file, offset, previous, sizeof previous);
            write_at(file, 0, old_head, sizeof old_head);
            ok = false;
        }
    }
    pit417_close_locked(file, 0, CHAT_HEADER);
    return ok;
}

static bool start_chat(struct session *session, struct chat_cursor *cursor, char notice, int activity)
{
    FILE *file = open_chat(false);
    if (!file)
        return false;
    bool ok = read_cursor(file, cursor);
    if (ok) {
        char box[INVITATION_SIZE] = {0};
        ok = write_at(file, CHAT_HEADER + INVITATION_SIZE * (long)session->config.node, box, sizeof box);
    }
    pit417_close_locked(file, 0, CHAT_HEADER);
    if (!ok || !set_chat_membership(session, true, true, activity))
        return false;
    session->in_chat = true;
    return publish_chat(session->config.node, 0, notice, "");
}

static bool release_invitation(struct session *session, FILE *nodes, char reason);

FILE *pit417_multiline_lock_nodes(const struct session *session)
{
    FILE *file = session->online ? open_nodes(false) : NULL;
    char row[NODE_SIZE];
    /* CONTROL may have cleared this slot, or another player claimed it. */
    if (file && !read_owned_node(file, session, row)) {
        pit417_close_locked(file, 0, NODE_HEADER);
        return NULL;
    }
    return file;
}

bool pit417_multiline_page_pending(const struct session *session, FILE *nodes, bool *pending)
{
    char row[NODE_SIZE];
    if (!read_owned_node(nodes, session, row))
        return false;
    *pending = row[NODE_ACTIVITY] == 'P';
    return true;
}

void pit417_multiline_unlock_nodes(FILE *file)
{
    pit417_close_locked(file, 0, NODE_HEADER);
}

bool pit417_multiline_reload_defeated(struct session *session, FILE *file)
{
    if (!session->live_defeated)
        return true;
    struct pit417_profile profile;
    unsigned number = read_le16(session->saved.bytes + PIT417_PROFILE_NUMBER);
    if (!file || pit417_get_player(true, number, &profile) != PIT417_PLAYER_OK)
        return false;
    session->saved = session->player = profile;
    pit417_normalize_profile(&session->player);
    session->live_defeated = false;
    return true;
}

bool pit417_multiline_depart(struct session *session, FILE *file, int remaining, bool forced)
{
    if (!session->online)
        return true;
    if (!file)
        return false;
    if (session->live)
        pit417_live_interrupt(session->live, forced ? 'H' : 'T');
    bool ok = release_invitation(session, file, forced ? 'H' : remaining <= 0 ? 'T' : '@');
    bool cleared = update_local_node(file, session, false, false, false, 0);
    pit417_close_locked(file, 0, NODE_HEADER);
    if (!cleared)
        return false;
    session->online = false;
    bool chat = session->in_chat;
    session->in_chat = false;
    bool notified = !chat || publish_chat(session->config.node, 0, forced ? 'H' : remaining <= 0 ? 'T' : 'X', "");
    return ok && notified;
}

static void append_line(struct chat_view *view, unsigned node, const char *alias, const char *text, uint8_t color)
{
    if (view->count == CHAT_ROWS) {
        memmove(view->lines, view->lines + CHAT_ROWS - 2, 2 * sizeof view->lines[0]);
        view->count = 2;
    }
    struct chat_line *line = &view->lines[view->count++];
    line->source = node;
    snprintf(line->alias, sizeof line->alias, "%.20s", alias);
    snprintf(line->text, sizeof line->text, "%.50s", text);
    line->color = color;
}

static bool show_chat_notice(struct chat_view *view, const char *record)
{
    unsigned node = read_le16(record + CHAT_SOURCE);
    unsigned target = read_le16(record + CHAT_TARGET);
    if (node > PIT417_NODE_MAX)
        return true;
    char text[51], row[NODE_SIZE];
    uint8_t color = 3;
    switch (record[0]) {
    case 'E': strcpy(text, "<Enters Multiline Chat>"); color = 4; break;
    case 'X': strcpy(text, "<Exits Multiline Chat>"); color = 2; break;
    case 'H': strcpy(text, "<HUNG UP - Exits Game...>"); color = 7; break;
    case 'T': strcpy(text, "<OUT OF TIME - Exits Game...>"); color = 7; break;
    case '*': strcpy(text, "<Enters Multiline Arena>"); color = 5; break;
    case 'W': strcpy(text, "<Wins Battle>"); color = 15; break;
    case 'L': strcpy(text, "<Loses Battle>"); color = 7; break;
    case 'C': snprintf(text, sizeof text, "<Challenge [%03u] to Combat>", target); break;
    case 'D': snprintf(text, sizeof text, "<Decline Challenge by [%03u]>", target); break;
    case 'A': snprintf(text, sizeof text, "<Accept Challenge by [%03u]>", target); color = 11; break;
    case '@': snprintf(text, sizeof text, "<Cancel Challenge to [%03u]>", target); break;
    case 'M': snprintf(text, sizeof text, "%.45s", record + CHAT_BODY); color = 9; break;
    default: return true;
    }
    if (!load_node(node, row, NULL))
        return false;
    append_line(view, node, row + NODE_ALIAS, text, color);
    return true;
}

static bool read_invitation(struct session *session, char box[INVITATION_SIZE]);
static bool receive_challenge(struct session *session, struct chat_view *view, unsigned peer);

static bool send_chat_notice(struct session *session, struct chat_view *view, const char *record)
{
    unsigned source = read_le16(record + CHAT_SOURCE);
    if (source > PIT417_NODE_MAX)
        return true;
    char row[NODE_SIZE], name[NODE_ALIAS_WIDTH + 1];
    unsigned channels;
    if (!load_node(source, row, &channels))
        return false;
    snprintf(name, sizeof name, "%.20s", row + NODE_ALIAS);
    const struct pit417_pterm *link = session->pterm;
    unsigned type = (uint8_t)record[0];
    bool incoming = false;
    if (type == 'C' && read_le16(record + CHAT_TARGET) == session->config.node) {
        char box[INVITATION_SIZE];
        if (!read_invitation(session, box))
            return false;
        incoming = box[0] == 'C' && read_le16(box + 2) == source;
    }
    if ((incoming && !pit417_pterm_event(link, 0x0e))
        || !pit417_pterm_event(link, 0x14) || !pit417_pterm_send_byte(link, incoming ? 'C' : 0)
        || !pit417_pterm_send_byte(link, type)
        || !pit417_pterm_send(link, record + CHAT_TARGET, 2)
        || !pit417_pterm_send_word(link, source)
        || !pit417_pterm_send_string(link, name))
        return false;
    if (type == 'M') {
        char message[CHAT_WIDTH + 1];
        snprintf(message, sizeof message, "%.45s", record + CHAT_BODY);
        return pit417_pterm_send_string(link, message);
    }
    if (incoming)
        return pit417_pterm_send_word(link, source) && pit417_pterm_send_string(link, name)
            && receive_challenge(session, view, source);
    return !strchr("EXWLHT*", type) || pit417_pterm_send_word(link, channels);
}

static bool poll_chat(struct session *session, struct chat_view *view, bool *redraw)
{
    FILE *file = open_chat(false);
    if (!file)
        return false;
    char records[CHAT_ROWS][CHAT_RECORD];
    unsigned count = 0;
    struct chat_cursor writer;
    bool ok = read_cursor(file, &writer);
    bool skipped = false;
    if (ok) {
        unsigned generations = (uint8_t)(writer.generation - view->cursor.generation);
        int distance = (int)(generations * CHAT_SLOTS + writer.position) - (int)view->cursor.position;
        skipped = distance < 0 || distance > CHAT_SLOTS;
        unsigned pending = skipped ? 1 : (unsigned)distance;
        while (ok && count < CHAT_ROWS && count < pending) {
            view->cursor = skipped ? writer : advance(view->cursor);
            ok = read_at(file, chat_offset(view->cursor), records[count], CHAT_RECORD);
            ++count;
        }
    }
    pit417_close_locked(file, 0, CHAT_HEADER);
    if (count)
        *redraw = true;
    if (ok && skipped) {
        if (session->pterm) {
            /* Both clients read this notice through the normal event handler. */
            char notice[CHAT_RECORD] = {'S'};
            write_le16(notice + CHAT_SOURCE, session->config.node);
            ok = send_chat_notice(session, view, notice);
        }
        if (pit417_text_visible(&session->screen)) {
            append_line(view, session->config.node, session->player.bytes + PIT417_PROFILE_ALIAS,
                "[ SKIPPING AHEAD ]...", 4);
        }
    }
    for (unsigned i = 0; ok && i < count; ++i) {
        if (!records[i][0])
            continue;
        if (pit417_text_visible(&session->screen))
            ok = show_chat_notice(view, records[i]);
        if (ok && session->pterm)
            ok = send_chat_notice(session, view, records[i]);
    }
    if (ok && skipped && session->pterm) {
        char box[INVITATION_SIZE];
        if (!read_invitation(session, box))
            return false;
        if (box[0] == 'C') {
            /* The addressed notice may have been overwritten. */
            char notice[CHAT_RECORD] = {'C'};
            memcpy(notice + CHAT_SOURCE, box + 2, 2);
            write_le16(notice + CHAT_TARGET, session->config.node);
            ok = send_chat_notice(session, view, notice);
        }
    }
    return ok;
}

static int draw_chat(struct session *session, const struct chat_view *view)
{
    char node[NODE_SIZE];
    unsigned channels;
    if (!load_node(session->config.node, node, &channels))
        return 0;
    struct pit417_text *screen = &session->screen;
    pit417_text_clear(screen);
    if (!pit417_game_scene(screen, false, 95) || screen->row_count < 2)
        return 0;
    pit417_text_menu_title(screen, screen->menu_rows[1]);
    char text[35];
    snprintf(text, sizeof text, "%-3u", channels);
    pit417_text_write(screen, 1, 13, 32, text, 0, false, 14);
    pit417_text_write(screen, 1, 13, 48, "Reading Msgs...", 0, false, 14);
    pit417_text_write(screen, 1, 13, 78, node[NODE_CHALLENGES] ? "Y" : "N", 0, false, 14);
    if (session->ega) {
        pit417_ega_label(session->ega, 1, 224, 126, 0, text, 14, 8);
        pit417_ega_label(session->ega, 1, 340, 126, 0, "Reading Msgs...", 14, 8);
        pit417_ega_label(session->ega, 1, 588, 126, 0, node[NODE_CHALLENGES] ? "Y" : "N", 14, 8);
        pit417_ega_font(session->ega, "CHG9.FNT");
    }
    for (unsigned i = 0; i < view->count; ++i) {
        const struct chat_line *line = &view->lines[i];
        snprintf(text, sizeof text, "[%03u] %-20s : ", line->source, line->alias);
        pit417_text_write(screen, 1, i + 1, 1, text, 0, false, 15);
        pit417_text_write(screen, 1, i + 1, 30, line->text, 51, false, line->color);
        if (session->ega && i < 11) {
            int y = 9 + 10 * (int)i;
            snprintf(text, sizeof text, "[%03u] %-20.20s", line->source, line->alias);
            pit417_ega_label(session->ega, 1, 18, y, 0, text, 15, 15);
            pit417_ega_label(session->ega, 1, 263, y, 0, line->text, line->color & 15, line->color & 15);
        }
    }
    return pit417_ansi_prompt(screen, session->config.show_time);
}

static bool edit_message(struct pit417_text *screen, int row, int column, char *text, unsigned width, uint8_t attribute)
{
    unsigned length = (unsigned)strlen(text);
    od_set_attrib(attribute);
    pit417_screen_cursor(screen, row, column + length);
    for (;;) {
        unsigned char key = pit417_ansi_key();
        if (!key)
            return false;
        if (key == '\r')
            return true;
        if (key == '\b' && length) {
            --length;
            text[length] = '\0';
            pit417_screen_cursor(screen, row, column + length);
            od_putch(' ');
            pit417_screen_cursor(screen, row, column + length);
        } else if (key >= ' ' && key <= '~' && length < width) {
            text[length++] = (char)key;
            text[length] = '\0';
            od_putch((char)key);
            screen->cursor_column = column + length;
        }
    }
}

static bool can_page(const struct session *session, unsigned node, const char *row)
{
    return node != session->config.node && row[NODE_ONLINE] && !row[NODE_CHAT] && row[NODE_ACTIVITY] == 0;
}

static enum pit417_player_result publish_page(struct session *session, unsigned target, unsigned recipient,
    const char *message)
{
    FILE *file = open_nodes(false);
    if (!file)
        return PIT417_PLAYER_ERROR;
    char header[NODE_HEADER], old[NODE_SIZE], row[NODE_SIZE];
    enum pit417_player_result result = PIT417_PLAYER_ERROR;
    if (read_at(file, 0, header, sizeof header) && read_at(file, node_offset(target), old, sizeof old)) {
        if (!can_page(session, target, old) || recipient != read_le16(old + NODE_PLAYER)) {
            result = PIT417_PLAYER_CHANGED;
        } else {
            memcpy(row, old, sizeof row);
            row[NODE_ACTIVITY] = 'P';
            row[NODE_CHALLENGES] = 0;
            if (save_node(file, target, header, old, row)) {
                unsigned sender = read_le16(session->player.bytes + PIT417_PROFILE_NUMBER);
                result = pit417_store_page(recipient, sender, message);
                if (result != PIT417_PLAYER_OK && !save_node(file, target, header, row, old))
                    result = PIT417_PLAYER_ERROR;
            }
        }
    }
    pit417_close_locked(file, 0, NODE_HEADER);
    return result;
}

static bool page_unavailable(struct session *session)
{
    if (!pit417_show_scene(&session->screen, false, 99))
        return false;
    if (!session->pterm)
        od_clear_keybuffer();
    return pit417_dismiss(session, 18, 63);
}

static bool send_page(struct session *session, unsigned target, bool *delivered)
{
    struct pit417_text *screen = &session->screen;
    const struct pit417_pterm *link = session->pterm;
    char row[NODE_SIZE];
    *delivered = false;
    if (!load_node(target, row, NULL))
        return false;
    if (!can_page(session, target, row)) {
        return (!link || pit417_pterm_send_byte(link, 0)) && page_unavailable(session);
    }
    unsigned recipient = read_le16(row + NODE_PLAYER);
    struct pit417_profile profile;
    if (pit417_get_player(true, recipient, &profile) != PIT417_PLAYER_OK)
        return false;
    if (profile.bytes[PIT417_PROFILE_STATE] == 0 || profile.bytes[PIT417_PROFILE_STATE] == 3) {
        return (!link || pit417_pterm_send_byte(link, 0)) && page_unavailable(session);
    }
    char alias[PIT417_PLAYER_NAME_SIZE + 1], message[PIT417_PLAYER_NAME_SIZE];
    snprintf(alias, sizeof alias, "%.36s", profile.bytes + PIT417_PROFILE_ALIAS);
    snprintf(message, sizeof message, "%.35s", profile.bytes + PIT417_PROFILE_TAUNT);
    if (pit417_text_visible(screen)) {
        if (!pit417_game_scene(screen, false, 100))
            return false;
        pit417_text_write(screen, 1, 11, 28, alias, 0, false, 79);
        pit417_text_write(screen, 1, 13, 28, message, sizeof message - 1, false, 14);
        if (session->ega) {
            pit417_ega_button(session->ega, 1, 190, 82, 530, 98, 0, 14, 7, alias);
            pit417_ega_label(session->ega, 1, 199, 103, 0, message, 14, 8);
        }
        pit417_ansi_show(screen);
    }
    if (link) {
        if (!pit417_pterm_send_byte(link, 1) || !pit417_pterm_send_string(link, alias)
            || !pit417_pterm_edit_field(session, message, sizeof message, false, 13, 28, 35, 14))
            return false;
    } else if (session->ega) {
        unsigned edit = pit417_ega_edit(session, message, sizeof message - 1, false, 199, 103, 324, 14, 0);
        if (edit != EDIT_RETURN_ACCEPT)
            return edit == EDIT_RETURN_CANCEL;
    } else if (!edit_message(screen, 13, 28, message, sizeof message - 1, 14)) {
        return false;
    }
    enum pit417_player_result result = publish_page(session, target, recipient, message);
    *delivered = result == PIT417_PLAYER_OK;
    return *delivered || (result == PIT417_PLAYER_CHANGED && (link || page_unavailable(session)));
}

static bool send_page_row(struct session *session, unsigned node)
{
    const struct pit417_pterm *link = session->pterm;
    char row[NODE_SIZE];
    if (!load_node(node, row, NULL) || !pit417_pterm_send(link, row, 3))
        return false;
    if (node == session->config.node || !row[NODE_ONLINE] || row[NODE_CHAT] || row[NODE_ACTIVITY] == 'P')
        return true;
    char name[NODE_ALIAS_WIDTH + 1];
    snprintf(name, sizeof name, "%.20s", row + NODE_ALIAS);
    return pit417_pterm_send_string(link, name);
}

enum { PAGE_ROWS = 5 };

static bool draw_page_list(struct session *session, unsigned first, unsigned last, unsigned selected)
{
    struct pit417_text *screen = &session->screen;
    pit417_text_copy(screen, 4, 1, 1, 1, PIT417_PROMPT_ROW, 80);
    if (!pit417_game_scene(screen, false, 98))
        return false;
    if (session->ega)
        pit417_ega_arrows(session->ega, 126, 63, 116);
    for (int line = 11; line < 11 + PAGE_ROWS; ++line) {
        pit417_text_write(screen, 1, line, 21, "", 3, false, 59);
        pit417_text_write(screen, 1, line, 27, "", 35, false, 59);
    }
    for (unsigned node = first; node <= last; ++node) {
        char row[NODE_SIZE], number[5], alias[NODE_ALIAS_WIDTH + 1];
        if (!load_node(node, row, NULL))
            return false;
        snprintf(number, sizeof number, "%-3u", node);
        snprintf(alias, sizeof alias, "%.20s", row + NODE_ALIAS);
        const char *label = alias;
        if (node == session->config.node)
            label = "[<YOU ARE HERE>-------]";
        else if (!row[NODE_ONLINE])
            label = "[<INACTIVE NODE>------]";
        else if (row[NODE_CHAT])
            label = "[<IN CHAT MODE>-------]";
        else if (row[NODE_ACTIVITY] == 'P')
            label = "[ USER HAS BEEN PAGED ]";
        if (session->ega) {
            int y = 72 + 10 * (int)(node - first);
            unsigned color = node - first == selected ? 4 : 0;
            pit417_ega_fill(session->ega, 1, 149, y, 190, y + 9, color);
            pit417_ega_fill(session->ega, 1, 196, y, 516, y + 9, color);
            pit417_ega_label(session->ega, 1, 156, y, 0, number, 15, 8);
            pit417_ega_label(session->ega, 1, 199, y, 0, label, label == alias ? 14 : 11, 8);
        }
        int line = 11 + node - first;
        pit417_text_write(screen, 1, line, 21, number, 3, false, 63);
        pit417_text_write(screen, 1, line, 27, label, 35, false, can_page(session, node, row) ? 62 : 59);
    }
    return true;
}

static bool pterm_page_list(struct session *session)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    unsigned maximum = session->config.node_max;
    unsigned first = 0, current = 0, previous = 0;
    bool rebuild = true, highlight = true;
    if (!pit417_pterm_send_word(link, maximum))
        return false;
    if (screen->operator_view)
        pit417_text_copy(screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
    for (;;) {
        unsigned last = first + PAGE_ROWS - 1;
        if (last > maximum)
            last = maximum;
        if (rebuild) {
            for (unsigned node = first; node <= last; ++node) {
                if (!send_page_row(session, node))
                    return false;
            }
        }
        if (current > last - first) {
            previous = current;
            current = last - first;
        }
        if (highlight) {
            if (previous != current && previous <= last - first && !send_page_row(session, first + previous))
                return false;
            if (!send_page_row(session, first + current))
                return false;
        }
        rebuild = highlight = false;

        if (screen->operator_view) {
            if (!draw_page_list(session, first, last, current))
                return false;
            pit417_text_write(screen, 1, 11 + current, 18, ">", 0, false, 14);
            pit417_ansi_show(screen);
            pit417_screen_cursor(screen, 11 + current, 19);
        }
        int key = pit417_pterm_answer(link, "82TBPNSQ");
        if (key < 0)
            return false;
        switch (key) {
        case 'Q':
            return true;
        case '8':
            if (current) {
                previous = current--;
                highlight = true;
            }
            break;
        case '2':
            if (first + current < last) {
                previous = current++;
                highlight = true;
            }
            break;
        case 'T':
            previous = current;
            first = current = 0;
            rebuild = highlight = true;
            break;
        case 'B':
            previous = current;
            first = maximum >= PAGE_ROWS ? maximum - (PAGE_ROWS - 1) : 0;
            current = maximum - first;
            rebuild = highlight = true;
            break;
        case 'P':
            if (first) {
                first = first >= PAGE_ROWS ? first - PAGE_ROWS : 0;
                rebuild = highlight = true;
            }
            break;
        case 'N':
            if (first + PAGE_ROWS <= maximum) {
                first += PAGE_ROWS;
                rebuild = highlight = true;
            }
            break;
        case 'S': {
            bool delivered;
            if (!send_page(session, first + current, &delivered))
                return false;
            break;
        }
        }
    }
}

static bool page_list(struct session *session)
{
    if (session->pterm)
        return pterm_page_list(session);

    struct pit417_text *screen = &session->screen;
    unsigned first = 0, selected = 0, maximum = session->config.node_max;
    int cursor_row = 20, cursor_column = 66;
    bool refresh = true;
    pit417_text_copy(screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
    for (;;) {
        unsigned last = first + PAGE_ROWS - 1;
        if (last > maximum)
            last = maximum;
        if (selected > last - first)
            selected = last - first;
        if ((refresh || session->ega) && !draw_page_list(session, first, last, selected))
            return false;
        pit417_text_write(screen, 1, 11 + selected, 18, ">", 0, false, 14);
        pit417_ansi_show(screen);
        int key = pit417_ansi_list_key_at(cursor_row, cursor_column);
        if (key < 0)
            return false;
        if (key == 27)
            return true;
        unsigned action = pit417_menu_selection(screen, key), previous = selected;
        refresh = action >= 3 && action <= 6;
        switch (action) {
        case 1: if (selected) --selected; break;
        case 2: if (first + selected < last) ++selected; break;
        case 3: first = selected = 0; break;
        case 4: first = maximum >= PAGE_ROWS ? maximum - (PAGE_ROWS - 1) : 0; selected = maximum - first; break;
        case 5:
            refresh = first != 0;
            if (refresh)
                first = first >= PAGE_ROWS ? first - PAGE_ROWS : 0;
            break;
        case 6:
            refresh = first + PAGE_ROWS <= maximum;
            if (refresh)
                first += PAGE_ROWS;
            break;
        case 7: {
            bool delivered;
            pit417_text_copy(screen, 1, 3, 8, 17, 18, 66);
            if (!send_page(session, first + selected, &delivered))
                return false;
            pit417_text_copy(screen, 3, 1, 8, 17, 18, 66);
            cursor_row = delivered ? 15 : 18;
            cursor_column = delivered ? 67 : 63;
            break;
        }
        case 8: return true;
        }
        if (selected > maximum - first)
            selected = maximum - first;
        if (refresh || previous != selected) {
            if (!refresh && previous != selected)
                pit417_text_write(screen, 1, 11 + previous, 18, " ", 0, false, 14);
            cursor_row = 11 + selected;
            cursor_column = 19;
        }
    }
}

bool pit417_page_check(struct session *session)
{
    if (!session->online || session->in_chat || session->departing)
        return true;
    char node[NODE_SIZE];
    if (!load_node(session->config.node, node, NULL))
        return false;
    if (session->pterm && !pit417_pterm_send_byte(session->pterm, (uint8_t)node[NODE_ACTIVITY]))
        return false;
    if (node[NODE_ACTIVITY] != 'P')
        return true;
    unsigned number = read_le16(session->player.bytes + PIT417_PROFILE_NUMBER);
    struct pit417_profile recipient, sender;
    if (pit417_get_player(true, number, &recipient) != PIT417_PLAYER_OK)
        return false;
    unsigned source = read_le16(recipient.bytes + PIT417_PROFILE_KILLER);
    char sender_name[PIT417_PLAYER_NAME_SIZE + 1] = "Unknown player";
    enum pit417_player_result loaded = pit417_get_player(true, source, &sender);
    if (loaded == PIT417_PLAYER_OK)
        snprintf(sender_name, sizeof sender_name, "%.36s", sender.bytes + PIT417_PROFILE_ALIAS);
    else if (loaded != PIT417_PLAYER_NOT_FOUND)
        return false;
    char message[PIT417_PLAYER_NAME_SIZE];
    snprintf(message, sizeof message, "%.35s", recipient.bytes + PIT417_PROFILE_TAUNT);
    struct pit417_text *screen = &session->screen;
    bool visible = pit417_text_visible(screen);
    if (visible) {
        pit417_text_copy(screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
        if (session->ega)
            pit417_ega_copy_page(session->ega, 1, 3);
        if (!pit417_game_scene(screen, false, 105))
            return false;
        pit417_text_write(screen, 1, 12, 28, sender_name, 0, false, 79);
        pit417_text_write(screen, 1, 13, 28, message, 0, false, 75);
        if (session->ega) {
            pit417_ega_label(session->ega, 1, 199, 82, 326, sender_name, 15, 8);
            pit417_ega_label(session->ega, 1, 199, 99, 326, message, 11, 8);
        }
        pit417_ansi_show(screen);
    }
    if (session->pterm && (!pit417_pterm_send_string(session->pterm, message)
        || !pit417_pterm_send_string(session->pterm, sender_name)))
        return false;
    if (!session->pterm)
        od_clear_keybuffer();
    if (!pit417_dismiss(session, 17, 67))
        return false;
    if (visible) {
        pit417_text_copy(screen, 4, 1, 1, 1, PIT417_PROMPT_ROW, 80);
        if (session->ega)
            pit417_ega_copy_page(session->ega, 3, 1);
        pit417_ansi_show(screen);
    }

    FILE *file = open_nodes(false);
    if (!file)
        return false;
    char header[NODE_HEADER], old[NODE_SIZE];
    unsigned local = session->config.node;
    bool ok = read_at(file, 0, header, sizeof header) && read_at(file, node_offset(local), old, sizeof old)
        && old[NODE_ONLINE] && old[NODE_ACTIVITY] == 'P' && read_le16(old + NODE_PLAYER) == number;
    if (ok) {
        memcpy(node, old, sizeof node);
        node[NODE_ACTIVITY] = 0;
        node[NODE_CHALLENGES] = 0;
        ok = save_node(file, local, header, old, node);
    }
    pit417_close_locked(file, 0, NODE_HEADER);
    return ok;
}

struct invitation_pair {
    unsigned node[2];
    char presence[2][NODE_SIZE], box[2][INVITATION_SIZE];
};

static long invitation_offset(unsigned node)
{
    return CHAT_HEADER + INVITATION_SIZE * (long)node;
}

static bool read_invitation(struct session *session, char box[INVITATION_SIZE])
{
    FILE *file = open_chat(false);
    if (!file)
        return false;
    bool ok = read_at(file, invitation_offset(session->config.node), box, INVITATION_SIZE);
    pit417_close_locked(file, 0, CHAT_HEADER);
    return ok;
}

static bool read_pair(FILE *nodes, FILE *chat, struct invitation_pair *pair)
{
    for (unsigned i = 0; i < 2; ++i) {
        unsigned node = pair->node[i];
        if (node > PIT417_NODE_MAX || !read_at(nodes, node_offset(node), pair->presence[i], NODE_SIZE)
            || !read_at(chat, invitation_offset(node), pair->box[i], INVITATION_SIZE))
            return false;
    }
    return true;
}

/* The caller keeps the node lock through settlement so neither side can change matches. */
bool pit417_multiline_match_active(FILE *nodes, const struct pit417_live *match)
{
    FILE *chat = open_chat(false);
    if (!chat)
        return false;
    struct invitation_pair pair;
    pair.node[0] = match->node[0];
    pair.node[1] = match->node[1];
    bool ok = read_pair(nodes, chat, &pair);
    pit417_close_locked(chat, 0, CHAT_HEADER);
    if (!ok)
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        const char *row = pair.presence[i], *box = pair.box[i];
        if (!row[NODE_ONLINE] || row[NODE_ACTIVITY] != 'F'
            || read_le16(row + NODE_PLAYER) != match->player[i]
            || box[0] != 'F' || (uint8_t)box[1] != i || read_le16(box + 2) != match->node[1 - i])
            return false;
    }
    return true;
}

static bool write_pair(FILE *nodes, FILE *chat, const struct invitation_pair *pair,
    const struct invitation_pair *old)
{
    for (unsigned i = 0; i < 2; ++i) {
        unsigned node = pair->node[i];
        if (!write_at(nodes, node_offset(node), pair->presence[i], NODE_SIZE)
            || !write_at(chat, invitation_offset(node), pair->box[i], INVITATION_SIZE)) {
            for (unsigned j = 0; j <= i; ++j) {
                write_at(nodes, node_offset(pair->node[j]), old->presence[j], NODE_SIZE);
                write_at(chat, invitation_offset(pair->node[j]), old->box[j], INVITATION_SIZE);
            }
            return false;
        }
    }
    return true;
}

/* The slot index gives the destination. Record its Arena side and the full peer node. */
static void set_invitation(char box[INVITATION_SIZE], char state, unsigned side, unsigned peer)
{
    box[0] = state;
    box[1] = (char)side;
    write_le16(box + 2, peer);
}

static bool terminal_invitation(char state)
{
    return state == 'D' || state == '@' || state == 'H' || state == 'T';
}

static bool release_invitation(struct session *session, FILE *nodes, char reason)
{
    FILE *chat = open_chat(false);
    if (!chat)
        return false;
    unsigned local = session->config.node;
    char box[INVITATION_SIZE];
    bool ok = read_at(chat, invitation_offset(local), box, sizeof box);
    unsigned peer = ok ? read_le16(box + 2) : local;
    if (ok && box[0] && peer <= PIT417_NODE_MAX && peer != local) {
        struct invitation_pair old;
        old.node[0] = local;
        old.node[1] = peer;
        ok = read_pair(nodes, chat, &old);
        if (ok) {
            struct invitation_pair pair = old;
            bool attached = old.box[1][0] && read_le16(old.box[1] + 2) == local;
            memset(pair.box[0], 0, INVITATION_SIZE);
            char *row = pair.presence[0];
            /* A detached fighter stays unavailable until chat reentry or departure. */
            bool in_arena = row[NODE_ACTIVITY] == 'F' && !row[NODE_CHAT];
            if (row[NODE_ACTIVITY] != 'P' && !in_arena)
                row[NODE_ACTIVITY] = 0;
            if (attached && reason && !terminal_invitation(old.box[1][0]))
                pair.box[1][0] = reason;
            ok = write_pair(nodes, chat, &pair, &old);
            unsigned side = (uint8_t)old.box[0][1];
            if (ok && side < 2 && !attached) {
                struct pit417_live match = {0};
                match.node[side] = local;
                match.node[1 - side] = peer;
                if (!pit417_live_remove(&match))
                    fputs("Cannot remove the 4.17 live battle file.\n", stderr);
            }
        }
    }
    pit417_close_locked(chat, 0, CHAT_HEADER);
    return ok;
}

static bool end_invitation(struct session *session, char reason)
{
    FILE *nodes = open_nodes(false);
    if (!nodes)
        return false;
    bool ok = release_invitation(session, nodes, reason);
    pit417_close_locked(nodes, 0, NODE_HEADER);
    return ok;
}

static bool leave_chat(struct session *session)
{
    FILE *nodes = open_nodes(false);
    if (!nodes)
        return false;
    bool ok = release_invitation(session, nodes, '@')
        && update_local_node(nodes, session, true, false, false, -1);
    pit417_close_locked(nodes, 0, NODE_HEADER);
    if (!ok)
        return false;
    session->in_chat = false;
    return publish_chat(session->config.node, 0, 'X', "");
}

/* Return the requested state, a terminal reason, or zero on failure to read or write. */
static char advance_invitation(struct session *session, unsigned peer, unsigned player,
    char local_state, char peer_state, char next, const unsigned *health)
{
    FILE *nodes = open_nodes(false);
    if (!nodes)
        return 0;
    FILE *chat = open_chat(false);
    char result = 0;
    unsigned local = session->config.node;
    struct invitation_pair old;
    old.node[0] = local;
    old.node[1] = peer;
    if (chat && read_pair(nodes, chat, &old)) {
        const char *own_row = old.presence[0], *peer_row = old.presence[1];
        if (!own_row[NODE_ONLINE] || !own_row[NODE_CHAT] || !peer_row[NODE_ONLINE] || !peer_row[NODE_CHAT]
            || read_le16(peer_row + NODE_PLAYER) != player
            || read_le16(own_row + NODE_PLAYER) != read_le16(session->player.bytes + PIT417_PROFILE_NUMBER)
            || old.box[0][0] != local_state || old.box[1][0] != peer_state
            || (local_state && read_le16(old.box[0] + 2) != peer)
            || (peer_state && read_le16(old.box[1] + 2) != local)
            || (!local_state && (own_row[NODE_ACTIVITY] || peer_row[NODE_ACTIVITY]
                || !peer_row[NODE_CHALLENGES]))) {
            result = read_le16(old.box[0] + 2) == peer && terminal_invitation(old.box[0][0])
                ? old.box[0][0] : '@';
        } else {
            struct invitation_pair pair = old;
            if (next == 'C') {
                pair.presence[0][NODE_ACTIVITY] = 'C';
                pair.presence[1][NODE_ACTIVITY] = 'R';
                set_invitation(pair.box[0], 'W', 0, peer);
                set_invitation(pair.box[1], 'C', 1, local);
            } else {
                pair.box[0][0] = pair.box[1][0] = next;
                if (next == 'F')
                    pair.presence[0][NODE_ACTIVITY] = pair.presence[1][NODE_ACTIVITY] = 'F';
            }
            if ((!health || pit417_live_create(session->live, health)) && write_pair(nodes, chat, &pair, &old))
                result = next;
        }
    }
    if (chat)
        pit417_close_locked(chat, 0, CHAT_HEADER);
    pit417_close_locked(nodes, 0, NODE_HEADER);
    return result;
}

static bool challenge_prompt(struct session *session, unsigned scene)
{
    struct pit417_text *screen = &session->screen;
    pit417_text_copy(screen, 4, 1, 1, 1, PIT417_PROMPT_ROW, 80);
    if (session->ega)
        pit417_ega_copy_page(session->ega, 2, 1);
    return pit417_game_scene(screen, false, scene);
}

static void challenge_name(struct pit417_text *screen, unsigned node, const char *presence)
{
    char text[30];
    snprintf(text, sizeof text, "[%03u] %.20s", node, presence + NODE_ALIAS);
    pit417_text_write(screen, 1, 12, 33, text, 26, false, 63);
}

static void challenge_fields(struct pit417_text *screen, unsigned node, const char *presence)
{
    for (int row = 12; row <= 14; ++row)
        pit417_text_write(screen, 1, row, 22, "", 38, false, 59);
    pit417_text_write(screen, 1, 16, 22, "", 38, false, 59);
    pit417_text_write(screen, 1, 12, 23, "OPPONENT: ", 0, false, 62);
    challenge_name(screen, node, presence);
}

static void challenge_status(struct pit417_text *screen, unsigned node, const char *presence,
    const char *response, const char *status)
{
    challenge_fields(screen, node, presence);
    pit417_text_write(screen, 1, 13, 23, "RESPONSE: ", 0, false, 62);
    pit417_text_write(screen, 1, 14, 23, "STATUS  : ", 0, false, 62);
    pit417_text_write(screen, 1, 13, 33, response, 0, false, 63);
    pit417_text_write(screen, 1, 14, 33, status, 0, false, 63);
}

static bool invitation_notice(struct session *session, unsigned peer, const char *presence,
    const char *message)
{
    struct pit417_text *screen = &session->screen;
    if (!session->pterm)
        od_clear_keybuffer();
    if (pit417_text_visible(screen)) {
        challenge_status(screen, peer, presence, message, "Failure");
        pit417_text_write(screen, 1, 16, 33, "<Press Any Key>", 0, false, 62);
        if (session->ega) {
            pit417_ega_field(session->ega, 160, 122, 318, 7, 15, message);
            pit417_ega_button(session->ega, 1, 165, 139, 472, 153, 0, 14, 4, "PRESS ANY KEY");
        }
        pit417_ansi_show(screen);
    }
    return pit417_dismiss(session, 16, 60);
}

static void draw_challenge_confirmation(struct session *session, unsigned peer, const char *presence)
{
    struct pit417_text *screen = &session->screen;
    if (session->ega) {
        char name[28];
        snprintf(name, sizeof name, "[%03u] %.20s", peer, presence + NODE_ALIAS);
        pit417_ega_label(session->ega, 1, 205, 125, 0, name, 15, 8);
        pit417_ega_button(session->ega, 1, 165, 139, 313, 153, 'Y', 15, 2, "Yes");
        pit417_ega_button(session->ega, 1, 324, 139, 472, 153, 'N', 15, 4, "No");
    }
    challenge_fields(screen, peer, presence);
    pit417_text_write(screen, 1, 14, 24, "IS THIS WHO YOU WISH TO CHALLENGE?", 0, false, 52);
    pit417_text_hotkey(screen, 1, 16, 32, 'Y', 62, "Yes", 63);
    pit417_text_hotkey(screen, 1, 16, 45, 'N', 62, "No", 63);
    pit417_ansi_show(screen);
    pit417_screen_cursor(screen, 16, 60);
}

static void draw_challenge_wait(struct session *session, unsigned peer, const char *presence, bool issued)
{
    struct pit417_text *screen = &session->screen;
    if (session->ega) {
        pit417_ega_fill(session->ega, 1, 160, 122, 478, 156, 7);
        pit417_ega_label(session->ega, 1, 164, 125, 310,
            issued ? "Awaiting response..." : "Waiting for Verification", 15, 8);
        if (issued)
            pit417_ega_button(session->ega, 1, 165, 139, 472, 153, 'C', 15, 4, "Cancel Challenge");
    }
    challenge_status(screen, peer, presence, issued ? "Challenge Issued" : "None",
        issued ? "Awaiting response..." : "Waiting for Verification");
    if (issued)
        pit417_text_hotkey(screen, 1, 16, 32, 'C', 62, "Cancel Challenge", 63);
    else
        pit417_text_write(screen, 1, 16, 33, "<Please Wait...>", 0, false, 62);
    pit417_ansi_show(screen);
    pit417_screen_cursor(screen, 16, 60);
}

static const char *invitation_result(char reason)
{
    switch (reason) {
    case 'D': return "Challenge was Declined";
    case 'T': return "Challenge Timed Out";
    case 'H': return "Opponent left the game.";
    default: return "Challenge Canceled";
    }
}

static char invitation_state(struct session *session, unsigned peer)
{
    char box[INVITATION_SIZE];
    if (!read_invitation(session, box))
        return 0;
    return box[0] && read_le16(box + 2) == peer ? box[0] : '@';
}

static char expire_invitation(struct session *session, unsigned peer, char expected)
{
    FILE *nodes = open_nodes(false);
    if (!nodes)
        return 0;
    /* Recheck under the same lock used to confirm and release a challenge. */
    char state = invitation_state(session, peer);
    if (state && state != expected && !terminal_invitation(state))
        state = release_invitation(session, nodes, 'T') ? 't' : 0;
    pit417_close_locked(nodes, 0, NODE_HEADER);
    return state;
}

/* Wait by servicing OpenDoors input and rechecking the addressed mailbox. */
static char wait_invitation(struct session *session, unsigned peer, char expected, const char *keys)
{
    if (session->pterm && !pit417_pterm_flush(session->pterm))
        return 0;
    uint32_t started = pit417_ansi_session_milliseconds();
    for (;;) {
        char state = invitation_state(session, peer);
        if (!state || state == expected || terminal_invitation(state))
            return state;
        uint32_t elapsed = pit417_ansi_session_milliseconds() - started;
        if (elapsed >= INVITATION_MILLISECONDS)
            return expire_invitation(session, peer, expected);
        uint32_t remaining = INVITATION_MILLISECONDS - elapsed;
        unsigned wait = remaining < 100 ? remaining : 100;
        int key = 0;
        if (session->pterm) {
            key = pit417_pterm_poll_key(session->pterm, wait);
            if (key < 0)
                return 0;
        } else {
            tODInputEvent input;
            if (pit417_ansi_input(&input, wait, GETIN_NORMAL) && input.EventType == EVENT_CHARACTER)
                key = (unsigned char)input.chKeyPress;
        }
        if (key && strchr(keys, toupper((unsigned char)key)))
            return (char)tolower((unsigned char)key);
    }
}

static bool send_challenge_result(const struct pit417_pterm *link, char result)
{
    return pit417_pterm_event(link, 0x13) && pit417_pterm_send_byte(link, result);
}

static bool close_challenge(struct session *session, unsigned peer, const char *presence, char state)
{
    const struct pit417_pterm *link = session->pterm;
    if (link) {
        if (state != 't' && !end_invitation(session, state == 'c' ? '@' : !state ? 'H' : 0))
            return false;
        if (state == 'c')
            return publish_chat(session->config.node, peer, '@', "");
        /* Stock PTERM has dialogs for D and T after the wait event. */
        return state && send_challenge_result(link, state == 'D' ? 'D' : 'T')
            && invitation_notice(session, peer, presence, invitation_result(state == 't' ? 'T' : state));
    }
    if (state == 't')  /* The expiry path already released this caller's reservation. */
        return invitation_notice(session, peer, presence, invitation_result('T'));
    char reason = state == 'c' ? '@' : !state ? 'H' : 0;
    if (!end_invitation(session, reason))
        return false;
    if (state == 'c')
        return publish_chat(session->config.node, peer, '@', "");
    return state && invitation_notice(session, peer, presence, invitation_result(reason ? reason : state));
}

static bool send_chat_status(struct session *session, bool activity, bool challenges);

static bool start_live_arena(struct session *session, struct chat_view *view, unsigned peer_node,
    const struct pit417_live *match, const struct pit417_profile *peer)
{
    char notice = 0;
    if (set_chat_membership(session, false, false, 'F')) {
        session->in_chat = false;
        if (publish_chat(session->config.node, peer_node, '*', ""))
            notice = pit417_multiline_arena(session, match, peer);
    }
    FILE *nodes = pit417_multiline_lock_nodes(session);
    if (notice && session->live_defeated
        && (!pit417_multiline_reload_defeated(session, nodes)
            || pit417_save_session_player(session) != PIT417_PLAYER_OK))
        notice = 0;
    if (!notice || !nodes)
        pit417_live_interrupt(match, 'P');
    bool ended = nodes && release_invitation(session, nodes, notice ? 0 : 'H');
    if (nodes)
        pit417_multiline_unlock_nodes(nodes);
    session->live = NULL;
    if (!notice || !ended)
        return false;
    view->count = 0;
    return start_chat(session, &view->cursor, notice, 0)
        && (!session->pterm || send_chat_status(session, true, true));
}

static bool ready_challenge(struct session *session, struct chat_view *view, unsigned peer_node,
    unsigned number, bool initial, const char *presence)
{
    if (pit417_save_session_player(session) != PIT417_PLAYER_OK)
        return close_challenge(session, peer_node, presence, 0);
    struct pit417_profile peer;
    if (pit417_get_player(true, number, &peer) != PIT417_PLAYER_OK)
        return close_challenge(session, peer_node, presence, 0);
    struct pit417_live match;
    match.local = initial ? 0 : 1;
    match.node[match.local] = session->config.node;
    match.node[1 - match.local] = peer_node;
    match.player[match.local] = read_le16(session->player.bytes + PIT417_PROFILE_NUMBER);
    match.player[1 - match.local] = number;
    session->live = &match;
    char reply;
    if (initial) {
        unsigned health[2];
        health[0] = read_le16(session->player.bytes + PIT417_PROFILE_HEALTH);
        health[1] = read_le16(peer.bytes + PIT417_PROFILE_HEALTH);
        reply = advance_invitation(session, peer_node, number, 'A', 'A', 'R', health);
        if (reply == 'R') {
            if (session->pterm && !send_challenge_result(session->pterm, 'A'))
                reply = 0;
            if (reply && pit417_text_visible(&session->screen)) {
                if (!challenge_prompt(session, 96))
                    reply = 0;
                else
                    draw_challenge_wait(session, peer_node, presence, false);
            }
            if (reply == 'R')
                reply = wait_invitation(session, peer_node, 'F', "");
        }
    } else {
        reply = wait_invitation(session, peer_node, 'R', "");
        if (reply == 'R') {
            struct pit417_live_record record;
            reply = pit417_live_load(&match, &record)
                ? advance_invitation(session, peer_node, number, 'R', 'R', 'F', NULL) : 0;
        }
    }
    bool ok;
    if (reply == 'F' && (!session->pterm || send_challenge_result(session->pterm, 'R')))
        ok = start_live_arena(session, view, peer_node, &match, &peer);
    else
        ok = close_challenge(session, peer_node, presence, reply == 'F' ? 0 : reply);
    session->live = NULL;
    return ok;
}

static bool pterm_issue_challenge(struct session *session, struct chat_view *view)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    char row[NODE_SIZE];
    unsigned peer;
    for (;;) {
        if (screen->operator_view) {
            if (!challenge_prompt(session, 96))
                return false;
            pit417_ansi_show(screen);
        }
        char number[4] = "";
        if (!pit417_pterm_edit_field(session, number, sizeof number, true, 16, 47, 3, 14))
            return false;
        peer = (unsigned)strtoul(number, NULL, 10);
        if (!peer)
            return true;
        if (peer == session->config.node || peer > PIT417_NODE_MAX)
            continue;
        if (!load_node(peer, row, NULL) || !pit417_pterm_send(link, row, 2))
            return false;
        if (row[NODE_ONLINE] && row[NODE_CHAT])
            break;
    }
    char availability[2];
    availability[0] = row[NODE_ACTIVITY];
    availability[1] = row[NODE_CHALLENGES];
    if (!pit417_pterm_send(link, availability, sizeof availability)
        || !pit417_pterm_send_string(link, row + NODE_ALIAS))
        return false;
    if (!availability[1] || availability[0] == 'B' || availability[0] == 'C')
        return invitation_notice(session, peer, row, availability[1] ? "Opponent is busy." : "Challenge Mode is OFF");

    if (screen->operator_view)
        draw_challenge_confirmation(session, peer, row);
    int answer = pit417_pterm_answer(link, "YN");
    if (answer != 'Y')
        return answer == 'N';
    unsigned player = read_le16(row + NODE_PLAYER);
    char issued = advance_invitation(session, peer, player, 0, 0, 'C', NULL);
    if (!issued)
        return false;
    if (issued != 'C' && !load_node(peer, row, NULL))
        return false;
    char confirmed[2];
    confirmed[0] = issued == 'C';
    confirmed[1] = issued == 'C' ? 0 : row[NODE_ACTIVITY];
    if (!pit417_pterm_send(link, confirmed, sizeof confirmed))
        return false;
    if (issued != 'C')
        return invitation_notice(session, peer, row, "Opponent is unavailable.");
    if (!publish_chat(session->config.node, peer, 'C', ""))
        return false;
    if (screen->operator_view)
        draw_challenge_wait(session, peer, row, true);
    char reply = wait_invitation(session, peer, 'A', "C");
    return reply == 'A' ? ready_challenge(session, view, peer, player, true, row)
        : close_challenge(session, peer, row, reply);
}

static bool issue_challenge(struct session *session, struct chat_view *view)
{
    if (session->ega)
        pit417_ega_copy_page(session->ega, 1, 2);
    if (session->pterm)
        return pterm_issue_challenge(session, view);
    struct pit417_text *screen = &session->screen;
    char row[NODE_SIZE];
    unsigned peer;
    for (;;) {
        if (!challenge_prompt(session, 96))
            return false;
        pit417_ansi_show(screen);
        char field[4] = "";
        unsigned edit = session->ega ? pit417_ega_edit(session, field, 3, true, 369, 124, 35, 14, 0)
            : pit417_ansi_edit_line(screen, field, 16, 47, 3, true, 11, 14);
        if (edit != EDIT_RETURN_ACCEPT)
            return true;
        char *end;
        peer = (unsigned)strtoul(field, &end, 10);
        if (end == field)
            return true;
        if (peer == session->config.node || peer > session->config.node_max)
            continue;
        if (!load_node(peer, row, NULL))
            return false;
        if (row[NODE_ONLINE] && row[NODE_CHAT])
            break;
    }
    if (!row[NODE_CHALLENGES])
        return invitation_notice(session, peer, row, "Challenge Mode is OFF");
    if (row[NODE_ACTIVITY])
        return invitation_notice(session, peer, row, "Opponent is busy.");
    draw_challenge_confirmation(session, peer, row);
    if (pit417_ansi_answer("YN") != 'Y')
        return true;
    unsigned player = read_le16(row + NODE_PLAYER);
    char issued = advance_invitation(session, peer, player, 0, 0, 'C', NULL);
    if (issued != 'C')
        return issued && invitation_notice(session, peer, row, "Opponent is unavailable.");
    if (!publish_chat(session->config.node, peer, 'C', ""))
        return false;
    draw_challenge_wait(session, peer, row, true);
    char reply = wait_invitation(session, peer, 'A', "C");
    if (reply == 'A')
        return ready_challenge(session, view, peer, player, true, row);
    return close_challenge(session, peer, row, reply);
}

static bool receive_challenge(struct session *session, struct chat_view *view, unsigned peer)
{
    char row[NODE_SIZE];
    struct pit417_text *screen = &session->screen;
    if (!load_node(peer, row, NULL))
        return false;
    if (pit417_text_visible(screen)) {
        if (session->ega)
            pit417_ega_copy_page(session->ega, 1, 2);
        if (!challenge_prompt(session, 97))
            return false;
        challenge_name(screen, peer, row);
        if (session->ega) {
            char name[28];
            snprintf(name, sizeof name, "[%03u] %.20s", peer, row + NODE_ALIAS);
            pit417_ega_label(session->ega, 1, 260, 80, 0, name, 15, 8);
        }
        pit417_ansi_show(screen);
        pit417_screen_cursor(screen, 18, 63);
    }
    if (session->pterm) {
        int choice = pit417_pterm_answer(session->pterm, "AD");
        if (choice == 'D')
            return end_invitation(session, 'D') && publish_chat(session->config.node, peer, 'D', "");
        if (choice != 'A')
            return false;
        unsigned number = read_le16(row + NODE_PLAYER);
        char reply = advance_invitation(session, peer, number, 'C', 'W', 'A', NULL);
        if (reply == 'A' && screen->operator_view)
            draw_challenge_wait(session, peer, row, false);
        return reply == 'A' ? ready_challenge(session, view, peer, number, false, row)
            : close_challenge(session, peer, row, reply);
    }
    char reply = wait_invitation(session, peer, 'A', "AD");
    if (reply == 'a') {
        unsigned number = read_le16(row + NODE_PLAYER);
        reply = advance_invitation(session, peer, number, 'C', 'W', 'A', NULL);
        if (reply == 'A') {
            if (!publish_chat(session->config.node, peer, 'A', "")
                || !challenge_prompt(session, 97))
                return false;
            draw_challenge_wait(session, peer, row, false);
            return ready_challenge(session, view, peer, number, false, row);
        }
    } else if (reply == 'd') {
        return end_invitation(session, 'D') && publish_chat(session->config.node, peer, 'D', "");
    }
    return close_challenge(session, peer, row, reply);
}

static bool send_chat_status(struct session *session, bool activity, bool challenges)
{
    char node[NODE_SIZE];
    unsigned channels;
    const struct pit417_pterm *link = session->pterm;
    return load_node(session->config.node, node, &channels) && pit417_pterm_send_word(link, channels)
        && (!activity || pit417_pterm_send_byte(link, (uint8_t)node[NODE_ACTIVITY]))
        && (!challenges || pit417_pterm_send_byte(link, node[NODE_CHALLENGES] != 0));
}

static bool pterm_chat(struct session *session, struct chat_view *view)
{
    const struct pit417_pterm *link = session->pterm;
    struct pit417_text *screen = &session->screen;
    bool redraw = true;
    if (!pit417_pterm_send_word(link, session->config.node) || !send_chat_status(session, true, true))
        return false;
    for (;;) {
        if (redraw && screen->operator_view) {
            int column = draw_chat(session, view);
            if (!column)
                return false;
            pit417_text_copy(screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
            pit417_ansi_show(screen);
            pit417_screen_cursor(screen, view->count ? view->count : PIT417_PROMPT_ROW, view->count ? 80 : column);
        }
        redraw = false;
        int key = pit417_pterm_poll_key(link, 0);
        if (key == 0) {
            if (!poll_chat(session, view, &redraw))
                return false;
            char box[INVITATION_SIZE];
            if (!read_invitation(session, box))
                return false;
            if (terminal_invitation(box[0]) && !end_invitation(session, 0)) {
                return false;
            }
            if (redraw && screen->operator_view)
                continue;
            key = pit417_pterm_poll_key(link, 100);
        }
        if (key < 0)
            return false;
        switch (toupper((unsigned char)key)) {
        case 'Q':
            return leave_chat(session);
        case 'M': {
            char message[CHAT_WIDTH + 1] = "";
            if (!pit417_pterm_edit_field(session, message, sizeof message, false, 17, 18, CHAT_WIDTH, 11)
                || (message[0] && !publish_chat(session->config.node, 0, 'M', message)))
                return false;
            redraw = true;
            break;
        }
        case 'P':
            if (!page_list(session) || !send_chat_status(session, false, false))
                return false;
            redraw = true;
            break;
        case 'T': {
            char own[NODE_SIZE];
            if (!load_node(session->config.node, own, NULL)
                || !set_chat_membership(session, true, !own[NODE_CHALLENGES], -1)
                || !send_chat_status(session, false, true))
                return false;
            redraw = true;
            break;
        }
        case '*':
            if (!pit417_ansi_healer(session, false) || !send_chat_status(session, false, false))
                return false;
            redraw = true;
            break;
        case 'C':
            if (!issue_challenge(session, view))
                return false;
            redraw = true;
            break;
        }
    }
}

bool pit417_multiline_chat(struct session *session)
{
    struct chat_view view = {0};
    if (!start_chat(session, &view.cursor, 'E', -1))
        return false;
    if (session->pterm)
        return pterm_chat(session, &view);
    bool redraw = true;
    for (;;) {
        if (!poll_chat(session, &view, &redraw))
            return false;
        if (redraw) {
            int column = draw_chat(session, &view);
            if (!column)
                return false;
            pit417_ansi_show(&session->screen);
            if (view.count)
                pit417_screen_cursor(&session->screen, view.count, 80);
            else
                pit417_screen_cursor(&session->screen, PIT417_PROMPT_ROW, column);
            redraw = false;
        }
        char box[INVITATION_SIZE];
        if (!read_invitation(session, box))
            return false;
        if (box[0] == 'C') {
            pit417_text_copy(&session->screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
            if (!receive_challenge(session, &view, read_le16(box + 2)))
                return false;
            redraw = true;
            continue;
        }
        if (terminal_invitation(box[0]) && !end_invitation(session, 0))
            return false;
        tODInputEvent input;
        if (!pit417_ansi_input(&input, 250, GETIN_NORMAL) || input.EventType != EVENT_CHARACTER)
            continue;
        int key = toupper((unsigned char)input.chKeyPress);
        unsigned action = pit417_menu_selection(&session->screen, key);
        if (key == 27 || action == 6)
            return leave_chat(session);
        redraw = true;
        switch (action) {
        case 1: {
            char message[CHAT_WIDTH + 1] = "";
            if (session->ega) {
                unsigned edit = pit417_ega_edit(session, message, CHAT_WIDTH, false, 126, 140, 427, 11, 0);
                if (edit == EDIT_RETURN_CANCEL)
                    break;
                if (edit != EDIT_RETURN_ACCEPT)
                    return false;
            } else if (!edit_message(&session->screen, CHAT_INPUT_ROW, CHAT_INPUT_COL, message, CHAT_WIDTH, 11)) {
                return false;
            }
            if (message[0] && !publish_chat(session->config.node, 0, 'M', message))
                return false;
            break;
        }
        case 2:
            if (!page_list(session))
                return false;
            break;
        case 3:
            pit417_text_copy(&session->screen, 1, 4, 1, 1, PIT417_PROMPT_ROW, 80);
            if (!issue_challenge(session, &view))
                return false;
            break;
        case 4: {
            char own[NODE_SIZE];
            if (!load_node(session->config.node, own, NULL)
                || !set_chat_membership(session, true, !own[NODE_CHALLENGES], -1))
                return false;
            break;
        }
        case 5:
            if (!pit417_ansi_healer(session, false))
                return false;
            break;
        }
    }
}
