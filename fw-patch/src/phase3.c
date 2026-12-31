/* Phase 3: one new command returns a magic value, everything else goes to wlc_ioctl. */
#include "fpv_ioctl.h"

__attribute__((section(".text.entry"), used))
int fpv_ioctl(void *wlc, int cmd, u8 *arg, int len, void *wlcif)
{
    if (cmd == FPV_CMD_MAGIC) {
        if (!arg || len < 4)
            return BCME_BUFTOOSHORT;
        put32(arg, FPV_MAGIC);
        return BCME_OK;
    }
    return WLC_IOCTL(wlc, cmd, arg, len, wlcif);
}
