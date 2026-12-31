/* Command numbers and return codes shared by the phase 3 and phase 4 handlers. */
#ifndef FPV_IOCTL_H
#define FPV_IOCTL_H

typedef unsigned char  u8;
typedef unsigned short u16;
typedef unsigned int   u32;

/* Broadcom's own numbers end near 319 (WLC_LAST); Nexmon uses 400-512 and 0x700-0x702. */
#define FPV_CMD_MAGIC   0x710   /* get, len >= 4: returns FPV_MAGIC, little endian */
#define FPV_CMD_INFO    0x711   /* get, len >= 24: phase 4, reads RAM only */
#define FPV_CMD_REGS    0x712   /* get, len >= 12: phase 4, reads phy registers */

#define FPV_MAGIC       0x33565046u     /* bytes 46 50 56 33, "FPV3" */

#define BCME_OK          0
#define BCME_ERROR      (-1)
#define BCME_BUFTOOSHORT (-14)

/* wlc_ioctl in ROM; bit 0 set for Thumb. Same value the firmware stores at 0x1E89D8. */
typedef int (*wlc_ioctl_fn)(void *wlc, int cmd, u8 *arg, int len, void *wlcif);
#define WLC_IOCTL ((wlc_ioctl_fn)0x14009)

/* The ioctl buffer's alignment is not guaranteed, so store bytes. */
static inline void put32(volatile u8 *p, u32 v)
{
    p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24;
}
static inline void put16(volatile u8 *p, u16 v)
{
    p[0] = v; p[1] = v >> 8;
}
#endif
