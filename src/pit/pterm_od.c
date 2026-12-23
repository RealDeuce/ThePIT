#include "pterm.h"

#ifdef _WIN32
#include <winsock2.h>
#endif
#include "OpenDoor.h"
#ifdef ODPLAT_NIX
#include <sys/socket.h>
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

static bool serial_port(void)
{
    return od_control.od_com_method == COM_INTERNAL || od_control.od_com_method == COM_FOSSIL
        || od_control.od_com_method == COM_WIN32;
}

static uint32_t queued_ms(size_t bytes)
{
    if (!serial_port() || !od_control.baud)
        return 0;
    /* od_send() returns when the driver accepts the last byte. At
     * 2400 baud a full 3072-byte transmit queue takes 12.8 seconds. */
    if (bytes > od_control.od_com_tx_buf)
        bytes = od_control.od_com_tx_buf;
    return (bytes * 10000UL + od_control.baud - 1) / od_control.baud;
}

static bool write_remote_bytes(void *context, const char *data, size_t size)
{
    (void)context;
    if (!od_carrier())
        return false;
    /* Give slow serial links a fresh write deadline as they make
     * progress. Keep each OpenDoors count representable as an INT. */
    size_t limit = serial_port() ? 256 : 16384;
    while (size) {
        INT count = (INT)(size < limit ? size : limit);
#ifdef ODPLAT_WIN32
        /* The legacy DOOR32.DLL only supports uncounted writes. */
        if (od_control.od_com_method == COM_DOOR32 && !od_control.od_cp437_to_utf8_out) {
            od_disp(data, count, FALSE);
        } else
#endif
        {
            /* Never replay a packet after a partial write. */
            INT sent;
            if (od_send(data, count, &sent, PIT417_PTERM_WAIT_MS) != OD_SEND_OK)
                return false;
        }
        data += count;
        size -= count;
    }
    return true;
}

const struct pit417_pterm pit417_pterm_opendoors = {
    .milliseconds = session_ms, .read_byte = read_remote_byte, .write_bytes = write_remote_bytes,
    .queued_ms = queued_ms
};
