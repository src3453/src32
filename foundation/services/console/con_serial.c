/* The console's serial line: dev.conserial, the kernel's end of the UART
 * (doc/spec_SLINK.md §7.1). */
#include "con_uart.h"
#include <foundation/sys.h>

/* How long a write waits for a SLINK host that has stopped taking output. */
#define STALL_TICKS 50u

static fnd_handle line;
static uint8_t input[128];
static uint32_t count, next;
static int stalled;

static int ready(void) {
    if (line) return 1;
    int32_t ch = fnd_sys_svc_lookup("dev.conserial");
    if (ch < 0) return 0;
    uint32_t args[4] = {FND_OPEN_READ | FND_OPEN_WRITE, 0, 0, 0};
    fnd_msg rep;
    fnd_status st = fnd_call((fnd_handle)ch, FND_DEV_OPEN, args, 0, 0, 0, 0, &rep);
    fnd_sys_handle_close((uint32_t)ch);
    if (st != FND_OK || !(rep.flags & FND_MSG_XFER_HANDLE) || !rep.a3) return 0;
    line = (fnd_handle)rep.a3;
    return 1;
}

int32_t con_serial_getc(void) {
    if (next == count) {
        if (!ready()) return -1;
        uint32_t args[4] = {sizeof input, 0, 0, 0};
        fnd_msg rep;
        count = next = 0;
        if (fnd_call(line, FND_ST_READ, args, 0, 0, input, sizeof input, &rep) != FND_OK) return -1;
        count = rep.len;
        if (!count) return -1;
    }
    return input[next++];
}

/* The screen must not stop for the serial line: output is dropped once a write
 * has waited STALL_TICKS, until the line takes bytes again. */
void con_serial_write(const uint8_t *data, uint32_t len) {
    if (!ready()) return;
    for (uint32_t waited = 0; len;) {
        uint32_t args[4] = {0, 0, 0, 0};
        fnd_msg rep;
        if (fnd_call(line, FND_ST_WRITE, args, data, len, 0, 0, &rep) != FND_OK) return;
        if (rep.a0) {
            data += rep.a0;
            len -= rep.a0;
            stalled = 0;
            waited = 0;
        } else {
            if (stalled || waited++ >= STALL_TICKS) {
                stalled = 1;
                return;
            }
            fnd_sys_sleep(1);
        }
    }
}
