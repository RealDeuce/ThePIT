#include "pterm.h"

#include "OpenDoor.h"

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
    od_disp(data, (INT)size, FALSE);
    return true;
}

const struct pit417_pterm pit417_pterm_opendoors = {
    .milliseconds = session_ms, .read_byte = read_remote_byte, .write_bytes = write_remote_bytes
};
