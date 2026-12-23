#include "pterm.h"

#ifdef _WIN32
#include <winsock2.h>
#endif
#include "OpenDoor.h"
#ifdef ODPLAT_NIX
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#endif

bool pit417_pterm_reliable_stream(void)
{
#if defined(ODPLAT_NIX) || defined(ODPLAT_WIN32)
    /* Raw and Telnet sockets share COM_SOCKET. Local stream sockets
     * also guarantee ordered delivery, even without TCP options. */
    int type;
#ifdef ODPLAT_WIN32
    int size = sizeof type;
#else
    socklen_t size = sizeof type;
#endif
    return od_control.od_com_method == COM_SOCKET
        && getsockopt(od_control.od_open_handle, SOL_SOCKET, SO_TYPE, (char *)&type, &size) == 0
        && type == SOCK_STREAM;
#else
    return false;
#endif
}

void pit417_pterm_tcp_nodelay(void)
{
#if defined(ODPLAT_NIX) || defined(ODPLAT_WIN32)
    /* OpenDoors restores the inherited setting when it closes. */
    const int enabled = 1;
    (void)setsockopt(od_control.od_open_handle, IPPROTO_TCP, TCP_NODELAY,
        (const char *)&enabled, sizeof enabled);
#endif
}

static uint32_t session_ms(void *context)
{
    (void)context;
    DWORD seconds;
    WORD milliseconds;
    od_get_time(&seconds, &milliseconds);
    return (uint32_t)seconds * 1000 + milliseconds;
}

static int read_remote_byte(void *context, uint32_t wait_ms)
{
    (void)context;
    tODInputEvent event;
    if (!wait_ms || wait_ms == UINT32_MAX) {
        tODMilliSec wait = wait_ms ? OD_NO_TIMEOUT : 0;
        while (od_get_input(&event, wait, GETIN_RAW)) {
            if (event.bFromRemote)
                return (unsigned char)event.chKeyPress;
        }
    } else {
        DWORD seconds;
        WORD milliseconds;
        od_get_time(&seconds, &milliseconds);
        seconds += wait_ms / 1000;
        milliseconds += wait_ms % 1000;
        seconds += milliseconds / 1000;
        milliseconds %= 1000;
        while (od_get_input_until(&event, seconds, milliseconds, GETIN_RAW)) {
            if (event.bFromRemote)
                return (unsigned char)event.chKeyPress;
        }
    }
    return -1;
}

static bool write_remote_bytes(void *context, const char *data, size_t size)
{
    (void)context;
    if (!od_carrier())
        return false;
#ifdef ODPLAT_WIN32
    /* The legacy DOOR32.DLL only supports uncounted writes. Its CP437
     * sessions can still use od_disp(). DOOR32.SYS sockets use od_send(). */
    if (od_control.od_com_method == COM_DOOR32 && !od_control.od_cp437_to_utf8_out) {
        od_disp(data, (INT)size, FALSE);
        return true;
    }
#endif
    /* A timeout can leave a partial frame on the wire. Only a complete
     * write can proceed to the protocol's ACK and retry handling. */
    INT sent;
    return od_send(data, (INT)size, &sent, PIT417_PTERM_WAIT_MS) == OD_SEND_OK;
}

const struct pit417_pterm pit417_pterm_opendoors = {
    .milliseconds = session_ms, .read_byte = read_remote_byte, .write_bytes = write_remote_bytes
};
