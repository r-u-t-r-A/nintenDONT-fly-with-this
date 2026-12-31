/*
 * Phase 4 (NOT part of the phase 3 image): read-only probe.
 *
 * FPV_CMD_INFO reads RAM only:  u32 magic, wlc, band, pi, pi[0xe4]; u16 chanspec, 0
 * FPV_CMD_REGS reads phy registers 0x492 0x538 0x552 0x554 0x556: u16 x5, 0
 *
 * Offsets on A3, from static analysis only:
 *   wlc+0x20 = band, band+0x10 = pi   (e.g. 0x1A6434, right before wlc is passed to ROM 0x2C000)
 *   pi+0xFA  = chanspec               (getter at 0x1C9044)
 *   0x1C7BB6 = phy_reg_read(pi, reg)
 *   0x1C8842 / 0x1C885C = phy register lock / unlock
 *
 * FPV_CMD_REGS touches the 802.11 core. If that core has no clock (interface down or in
 * power save) the read may fault and crash the firmware: bring the interface up and turn
 * power save off first.
 */
#include "fpv_ioctl.h"

#define PHY_REG_READ  ((u16  (*)(void *pi, u32 reg))(0x1C7BB6 | 1))
#define PHYREG_ENTER  ((void (*)(void *pi))(0x1C8842 | 1))
#define PHYREG_EXIT   ((void (*)(void *pi))(0x1C885C | 1))

static u32 ram_word(u32 base, u32 off)
{
    /* Follow a pointer only if it is a word-aligned address in chip RAM. */
    if ((base & 3) || base < 0x180000 || base > 0x240000 - 0x1000)
        return 0;
    return *(volatile u32 *)(base + off);
}

__attribute__((section(".text.entry"), used))
int fpv_ioctl(void *wlc, int cmd, u8 *arg, int len, void *wlcif)
{
    static const u16 regs[5] = { 0x492, 0x538, 0x552, 0x554, 0x556 };
    u32 band, pi, i;

    if (cmd < FPV_CMD_MAGIC || cmd > FPV_CMD_REGS)
        return WLC_IOCTL(wlc, cmd, arg, len, wlcif);

    if (!arg || len < (cmd == FPV_CMD_MAGIC ? 4 : cmd == FPV_CMD_INFO ? 24 : 12))
        return BCME_BUFTOOSHORT;

    if (cmd == FPV_CMD_MAGIC) {
        put32(arg, FPV_MAGIC);
        return BCME_OK;
    }

    band = ram_word((u32)wlc, 0x20);
    pi = ram_word(band, 0x10);

    if (cmd == FPV_CMD_INFO) {
        put32(arg + 0, FPV_MAGIC);
        put32(arg + 4, (u32)wlc);
        put32(arg + 8, band);
        put32(arg + 12, pi);
        put32(arg + 16, ram_word(pi, 0xe4));
        put16(arg + 20, ram_word(pi, 0xf8) >> 16);
        put16(arg + 22, 0);
        return BCME_OK;
    }

    if (!ram_word(pi, 0xec) || !ram_word(pi, 0x38))
        return BCME_ERROR;
    PHYREG_ENTER((void *)pi);
    for (i = 0; i < 5; i++)
        put16(arg + 2 * i, PHY_REG_READ((void *)pi, regs[i]));
    PHYREG_EXIT((void *)pi);
    put16(arg + 10, 0);
    return BCME_OK;
}
