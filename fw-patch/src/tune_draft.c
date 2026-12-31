/*
 * DRAFT, never run on a Switch: command TUNE, exact receive frequency 5645-5925 MHz.
 * Evidence and limits: notes/10-raceband.md. Tested only in an emulator.
 *
 * To use: #include this after the helpers of phase5.c / phase6.c (needs struct phy, phy_open,
 * enter, leave, ram_word, clear, copy), send command 0x718 to tune_cmd() and raise the
 * command limit in fpv_ioctl().
 *
 * How: the vendor's channel table was copied to the heap at boot. Its first row (channel 184,
 * 4920 MHz) is not in any country of this image. That row is overwritten with a row for the
 * wanted frequency, then the vendor's own channel function tunes to it. The firmware's
 * official channel does not change, so "mhz = 0" or any other normal channel goes back.
 */
#define FPV_CMD_TUNE    0x718

#define TUNE_MIN        5645u
#define TUNE_MAX        5925u
#define TUNE_MUTE       1               /* also call the ROM transmit mute; ROM code not seen */
#define ROWS            77u
#define ROW_5170        13u             /* rows 13-62: 5170-5825 MHz, ascending */
#define ROW_5825        62u
#define XTAL_HZ         37400000u

enum { ST_ASSOCIATED = 8, ST_NO_LOCK = 9, ST_NO_TABLE = 10 };

struct tune_req { u32 key; u16 mhz, flags; };           /* mhz 0: back to the official channel */
struct tune_rep {                       /* 36 bytes */
    u32 key, status;
    u16 before, after, official;        /* chanspecs: phy before and after, firmware's own */
    u16 mhz;                            /* 0 when back on the official channel */
    u16 lock;                           /* radio 0x91D; bit 8 = VCO calibration finished */
    u16 radio[5];                       /* read back: 0x8E4, 0x8EE, 0x8EF, 0x8CC, 0x8CD */
    u16 bw[2];                          /* phy 0x372, 0x375: bandwidth terms */
    u8 cal_before, cal_after;           /* periodic calibration mode */
    u16 pad;
};

#define radio_rd(p, reg)     ((u32 (*)(u32, u32))FN(0x1C7B6C))((p)->pi, reg)
#define phy_chanspec_set(p, c) ((void (*)(u32, u32))FN(0x1CAD58))((p)->pi, c)
#define percal_set(p, m)     ((int (*)(u32, u32, u32 *, u32))FN(0x1C9C70))((p)->pi, m, 0, 1)
#define rom_mute(p, on)      ((void (*)(u32, u32, u32))FN(0x45108))((p)->hw, on, 0)
#define PHY_CHANSPEC(p)      (*(v16 *)((p)->pi + 0xFA))
#define CAL_MODE(p)          (*(volatile u8 *)((p)->pi + 0x2A9))

/* Straight lines through the vendor's rows; each gives every row it was fitted to. */
static u32 line(int a, int b, u32 f)
{
    return (u32)((a * (int)f + b) >> 20);
}

/* Row layout: channel, MHz, 40 radio registers (order: 0x1B6528-0x1B6718), 6 phy registers. */
static void make_row(const v16 *rows, v16 *d, u32 label, u32 f)
{
    const v16 *s = rows + ROW_5170 * 48;
    u32 i, a, q;

    for (i = ROW_5170; i < ROW_5825; i++) {             /* nearest vendor row */
        if (2 * f <= (u32)s[1] + s[48 + 1])
            break;
        s += 48;
    }
    for (i = 2; i < 48; i++)
        d[i] = s[i];
    d[0] = label;
    d[1] = f;

    /* Divider = f x 16/3 / 37.4 MHz with 16 fraction bits, cut off; and a quarter of it. */
    a = (f * 5) << 17;
    q = ((a / 561) << 3) + ((a % 561) << 3) / 561;
    d[8] = q >> 16;
    d[9] = q;
    d[6] = q >> 18;
    d[7] = q >> 2;
    d[5] = 2 * line(350464, -582528, f) + 1;            /* VCO calibration count */
    d[24] = (f < 5750 ? 0x0C00 : 0x0D00) | line(19838, -822264, f);
    if (f >= 5700) {
        d[25] = line(-44673, 513358264, f) << 8 | line(-44621, 464902716, f);
        d[26] = line(-42432, 484271168, f) << 8 | line(-45232, 506448080, f);
    }
    if (f != s[1])
        d[29] = 0x36FF;                                 /* 0x36CC is for single channels */
    for (i = 0; i < 3; i++) {
        a = f + 10 - 10 * i;
        d[42 + i] = (2 * a + 2) / 5;
        d[45 + i] = (2621440 + a / 2) / a;
    }
}

static void tune(u32 wlc, const struct tune_req *q, struct tune_rep *a)
{
    static const u16 regs[5] = { 0x8E4, 0x8EE, 0x8EF, 0x8CC, 0x8CD };
    struct phy ph, *p = &ph;
    u32 rows, spec, i;

    a->status = ST_BAD_ARG;
    if (q->key != FPV_KEY || (q->flags & ~TUNE_MUTE))
        return;
    if (q->mhz && (q->mhz < TUNE_MIN || q->mhz > TUNE_MAX))
        return;
    if ((a->status = phy_open(wlc, p)) != ST_OK)
        return;
    a->status = ST_ASSOCIATED;
    if (ram_word(ram_word(wlc, 0), 0x3C) >> 24)
        return;
    a->status = ST_NO_TABLE;
    rows = ram_word(p->ac, 0xC4C);
    if (ram_word(p->pi, 0x188) != XTAL_HZ || ram_word(p->ac, 0xC50) != ROWS || !is_ram(rows) ||
        !is_ram(rows + ROWS * 96) || ram_word(rows, ROW_5170 * 96) != (5170u << 16 | 34) ||
        ram_word(rows, ROW_5825 * 96) != (5825u << 16 | 165))
        return;
    a->official = *(v16 *)(wlc + 0x468);

    /*
     * A label no country allows, so that a later normal "chanspec" is never mistaken for the
     * current one and skipped: odd below 149 (legal ones are even), even above.
     */
    spec = a->official;
    if (q->mhz) {
        i = (q->mhz - 5000u) / 5;
        spec = 0xD000 | (i < 147 ? i | 1 : (i + 1) & ~1u);
    } else if (!spec) {
        return;
    }
    if ((a->status = enter(p)) != ST_OK)
        return;

    a->before = PHY_CHANSPEC(p);
    a->cal_before = CAL_MODE(p);
    if (q->mhz) {
        percal_set(p, 0);               /* no periodic calibration: it plays test tones */
        make_row((v16 *)rows, (v16 *)rows, spec & 0xFF, q->mhz);
    }
    phy_chanspec_set(p, spec);
    if (!q->mhz && !CAL_MODE(p))
        CAL_MODE(p) = 2;                /* what the firmware's init stores (0x1F084C) */
    if (q->flags & TUNE_MUTE)
        rom_mute(p, q->mhz != 0);

    a->after = PHY_CHANSPEC(p);
    a->mhz = q->mhz;
    a->cal_after = CAL_MODE(p);
    a->lock = radio_rd(p, 0x91D);
    for (i = 0; i < 5; i++)
        a->radio[i] = radio_rd(p, regs[i]);
    a->bw[0] = phy_rd(p, 0x372);
    a->bw[1] = phy_rd(p, 0x375);
    a->status = a->lock & 0x100 ? ST_OK : ST_NO_LOCK;
    leave(p);
}

static __attribute__((noinline)) int tune_cmd(u32 wlc, u8 *arg, u32 len)
{
    struct tune_req q;
    struct tune_rep a;

    if (len < sizeof(a))
        return BCME_BUFTOOSHORT;
    copy((u8 *)&q, arg, sizeof(q));
    clear(&a, sizeof(a));
    a.key = FPV_KEY;
    tune(wlc, &q, &a);
    copy(arg, (u8 *)&a, sizeof(a));
    return BCME_OK;
}

_Static_assert(sizeof(struct tune_req) == 8 && sizeof(struct tune_rep) == 36, "layout");
