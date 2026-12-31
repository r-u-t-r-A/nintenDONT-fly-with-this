/*
 * Phase 7: phase 6 plus a slower receive resampler (notes/9), so that a capture holds fewer samples a microsecond.
 * Phase 6: phase 5 plus one command, GRAB, for the live view: start a capture at a given
 * microsecond of the d11 timer and return samples packed to 8 + 8 bits, 4080 in one reply.
 *
 * All new commands take a key as their first word and answer with a header whose second
 * word is a status. The ioctl itself returns 0 even when the status is an error, because
 * the driver drops the reply data of a failed ioctl.
 *
 * Order in a capture, undone in reverse on every path: MAC suspend, phy register lock,
 * packet detection off, gain override, tap registers, collector pointers.
 */
#include "fpv_ioctl.h"

#define FPV_CMD_CAPTURE 0x713
#define FPV_CMD_READ    0x714
#define FPV_CMD_TIMING  0x715
#define FPV_CMD_GAIN    0x716

#define FPV_CMD_GRAB    0x717
#define GRAB_MAX        4080u           /* samples in one 8 KB reply */
#define WAIT_MAX        1000u           /* us; the MAC is stopped during the wait */

#define FPV_KEY         0x35565046u     /* "FPV5", first word of every request and reply */
#define BUF_WORDS       0x5000u         /* 20,480 words, below the d11 templates */
#define READ_MAX        1024u
#define TIME_WORDS      4096u
#define TIMEOUT_MAX     10000u          /* x 10 us = 100 ms; the driver gives up at 2 s */

enum { ST_OK, ST_TIMEOUT, ST_BAD_ARG, ST_NO_PHY, ST_NOT_UP, ST_MAC_ERR, ST_MAC_STUCK,
       ST_D11_DIFFERS,
       ST_NOT_RESTORED = 0x100 };       /* added to the others */

#define F_GAIN_INIT     1               /* hold the firmware's initial gains */
#define F_GAIN_GIVEN    2               /* hold the gains in the request */
#define F_HASH          4               /* hash the samples before letting wifi go on */

struct cap_req {                        /* 40 bytes */
    u32 key, start, count;
    u16 timeout, core;                  /* timeout in 10 us steps */
    u16 r19f, r467, r474, r178;         /* 0x19F without the core bits 10:8 */
    u16 flags;
    u8 gains[14];
};
#define NREG 24
struct cap_rep {                        /* 204 bytes */
    u32 key, status, start, stop, cur;
    u32 ticks, tsf0, tsf1, mhz, bmsize, hash;
    u8 gains[14];
    u16 done;
    u16 before[NREG], armed[NREG], after[NREG];
};
struct grab_req {                       /* 56 bytes */
    struct cap_req q;                   /* used only with do_cap */
    u32 rstart;                         /* first word to read */
    u16 n;                              /* samples to return, 0 for none */
    u8 step, shift;                     /* every step-th word; arithmetic right shift, then saturate to 8 bits */
    u32 when;                           /* start when the timer reaches this */
    u8 do_cap, at;                      /* capture first; honour when */
    u8 slow, limit;                     /* resampler ratio in halves: 0 or 2 as the firmware set it, 3 = 1.5x, 4 = 2x fewer samples;
                                         * but not above limit / 32, if given: near 3 the collector stops */
};
struct grab_rep { u32 key, status, tsf0, tsf1, rstart, n, late, mhz; };     /* then n x (I, Q) */
struct read_req { u32 key, start, count, burst; };
struct read_rep { u32 key, status, start, count; };     /* then count words */
struct time_req { u32 key, start; };
struct time_rep {                       /* 72 bytes */
    u32 key, status, words, mhz;
    u32 ticks[4], tsf[4];               /* firmware calls, single, burst, burst + store */
    u32 mismatches, first_mismatch, changes, now;
    u32 pmcr, tsf_now;
};
struct gain_rep {                       /* 52 bytes */
    u32 key, status;
    u8 gains[14];
    u16 total[2];
    u16 regs[10];
    u16 cached[2];
    u16 pad;
};

typedef volatile u16 v16;
typedef volatile u32 v32;

struct phy {
    u32 pi, ac, d11, sh, shim, hw;
};

#define FN(addr) ((addr) | 1)
#define phy_rd(p, reg)      ((u32 (*)(u32, u32))FN(0x1C7BB6))((p)->pi, reg)
#define phy_wr(p, reg, v)   ((void (*)(u32, u32, u32))FN(0x1C7BCC))((p)->pi, reg, v)
#define phyreg_enter(p)     ((void (*)(u32))FN(0x1C8842))((p)->pi)
#define phyreg_exit(p)      ((void (*)(u32))FN(0x1C885C))((p)->pi)
#define mac_suspend(p)      ((void (*)(u32))FN(0x1CC0D2))((p)->shim)
#define mac_enable(p)       ((void (*)(u32))FN(0x1CC0DE))((p)->shim)
#define deaf(p, on)         ((void (*)(u32, u32))FN(0x1BD108))((p)->pi, on)
#define reset_cca(p)        ((void (*)(u32))FN(0x1BAF40))((p)->pi)
#define set_start(p, w)     ((void (*)(u32, u32))FN(0x1C271C))((p)->pi, w)
#define get_start(p)        ((u32 (*)(u32))FN(0x1C26B6))((p)->pi)
#define get_stop(p)         ((u32 (*)(u32))FN(0x1C26CE))((p)->pi)
#define get_cur(p)          ((u32 (*)(u32))FN(0x1C26E6))((p)->pi)
#define collect_now(p, a)   ((u32 (*)(u32, void *))FN(0x1C2768))((p)->pi, a)
#define init_gains(p, g, t) ((void (*)(u32, u8 *, u16 *, u32))FN(0x1C1AF0))((p)->pi, g, t, 1)
#define gain_ovr(p, undo, g, s) \
    ((void (*)(u32, u32, const u8 *, u16 *))FN(0x1C1454))((p)->pi, undo, g, s)
#define port_addr(p, a)     ((void (*)(u32, u32))FN(0x1CC11A))((p)->shim, a)
#define port_word(p)        ((u32 (*)(u32))FN(0x1CC120))((p)->shim)

#define delay_us(n)         ((void (*)(u32))FN(0x8710))(n)

#define D16(p, off) (*(v16 *)((p)->d11 + (off)))
#define D32(p, off) (*(v32 *)((p)->d11 + (off)))
#define TSF(p)      D32(p, 0x180)       /* microseconds, counted by the d11 core */
#define BOOT_MHZ    (*(v32 *)0x180FF0)

static inline u32 cycles(void)
{
    u32 v;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(v) : : "memory");
    return v;
}

static inline u32 irq_off(void)
{
    u32 s;
    __asm__ volatile("mrs %0, cpsr\n\tcpsid if" : "=r"(s) : : "memory");
    return s;
}

static inline void irq_restore(u32 s)
{
    __asm__ volatile("msr cpsr_c, %0" : : "r"(s) : "memory");
}

static void copy(volatile u8 *d, const volatile u8 *s, u32 n)
{
    while (n--)
        *d++ = *s++;
}

static void clear(void *p, u32 n)
{
    volatile u8 *d = p;
    while (n--)
        *d++ = 0;
}

static int is_ram(u32 p)
{
    return !(p & 3) && p >= 0x180000 && p <= 0x240000 - 0x1000;
}

static u32 ram_word(u32 base, u32 off)
{
    return is_ram(base) ? *(v32 *)(base + off) : 0;
}

/* Find the phy and make sure the 802.11 core may be touched. No state is changed. */
static u32 phy_open(u32 wlc, struct phy *p)
{
    p->pi = ram_word(ram_word(wlc, 0x20), 0x10);
    p->ac = ram_word(p->pi, 0xE4);
    p->d11 = ram_word(p->pi, 0xEC);
    p->sh = ram_word(p->pi, 0x38);
    p->shim = ram_word(p->sh, 0x10);
    p->hw = ram_word(p->shim, 0);
    if (!is_ram(p->ac) || !is_ram(p->hw) || !p->d11)
        return ST_NO_PHY;
    if (ram_word(p->hw, 0x88) != p->d11)    /* both should be the 802.11 core's registers */
        return ST_D11_DIFFERS;
    if (!(ram_word(p->sh, 0x1C) & 0xFF) || !(ram_word(p->sh, 0x1C) & 0xFF00))
        return ST_NOT_UP;
    if (D32(p, 0x120) == 0xFFFFFFFFu)
        return ST_NOT_UP;
    return ST_OK;
}

/*
 * Suspend the MAC and take the phy register lock. If the MAC does not stop, the firmware
 * sets [hw+0x144]; its own watchdog then reinitialises the chip, and its "enable" does
 * nothing until that has happened. That flag must not be cleared here.
 */
static u32 enter(struct phy *p)
{
    if (ram_word(p->hw, 0x144))
        return ST_MAC_ERR;
    mac_suspend(p);
    if (ram_word(p->hw, 0x144)) {
        mac_enable(p);
        return ST_MAC_STUCK;
    }
    phyreg_enter(p);
    return ST_OK;
}

static void leave(struct phy *p)
{
    phyreg_exit(p);
    mac_enable(p);
}

static const u16 snap_phy[17] = {
    0x19F, 0x467, 0x474, 0x178, 0x722, 0x730, 0x731, 0x734, 0x922, 0x930, 0x931, 0x934,
    0x19E, 0x140, 0x339, 0x6D4, 0x8D4,
};
static const u16 snap_d11[4] = { 0x492, 0x538, 0x552, 0x554 };

static void snapshot(struct phy *p, u16 *r)
{
    u32 i;
    for (i = 0; i < 17; i++)
        r[i] = phy_rd(p, snap_phy[i]);
    for (i = 0; i < 4; i++)
        r[17 + i] = D16(p, snap_d11[i]);
    r[21] = *(v32 *)(p->hw + 0xF0);     /* MAC suspend depth */
    r[22] = *(v16 *)(p->ac + 0x0C);     /* packet detect hold-off depth */
    r[23] = *(volatile u8 *)(p->pi + 0x3E2);    /* phy register lock depth */
}

static int gains_ok(const u8 *g)
{
    static const u8 max[7] = { 7, 7, 15, 7, 7, 15, 1 };
    u32 i;
    for (i = 0; i < 14; i++)
        if (g[i] > max[i % 7])
            return 0;
    return 1;
}

static u32 hash_words(struct phy *p, u32 start, u32 count)
{
    u32 h = 0, i, s;
    for (i = 0; i < count; i++) {
        s = irq_off();
        port_addr(p, (start + i) << 2);
        h = ((h << 5) | (h >> 27)) ^ port_word(p);
        irq_restore(s);
    }
    return h;
}

/* The resampler's ratio, 2.24 fixed point, in the registers and order of 0x1B7516. */
static u32 ratio_get(struct phy *p)
{
    return (phy_rd(p, 0x199) >> 7 & 3) << 24 | (phy_rd(p, 0x19B) & 0xFF) << 16 | phy_rd(p, 0x19A);
}

static void ratio_set(struct phy *p, u32 r)
{
    phy_wr(p, 0x19A, r & 0xFFFF);
    phy_wr(p, 0x19B, (phy_rd(p, 0x19B) & ~0xFFu) | (r >> 16 & 0xFF));
    phy_wr(p, 0x199, (phy_rd(p, 0x199) & ~0x180u) | (r >> 24 & 3) << 7);
}

static void capture(u32 wlc, struct cap_req *q, struct cap_rep *a, const struct grab_req *g)
{
    struct phy ph, *p = &ph;
    u32 args[12];
    u32 work[3], i, t, port;
    u16 gsave[8], total[2];
    u16 *b = a->before;
    u32 ratio = 0, slow = g ? g->slow : 0;

    a->status = ST_BAD_ARG;
    if (q->key != FPV_KEY || !q->count || q->start >= BUF_WORDS || q->count > BUF_WORDS - q->start)
        return;
    if (!q->timeout || q->timeout > TIMEOUT_MAX || q->core > 1 || (q->r19f & 0x700))
        return;
    if ((q->flags & ~7u) || (q->flags & 3) == 3)
        return;
    if ((q->flags & F_GAIN_GIVEN) && !gains_ok(q->gains))
        return;

    if ((a->status = phy_open(wlc, p)) != ST_OK)
        return;
    if ((a->status = enter(p)) != ST_OK)
        return;

    snapshot(p, b);
    a->mhz = BOOT_MHZ;
    a->bmsize = D32(p, 0x15C);
    port = D32(p, 0x130);
    for (i = 0; i < 3; i++)
        work[i] = *(v32 *)(p->ac + 0x204 + 4 * i);

    deaf(p, 1);
    if (q->flags & 3) {
        init_gains(p, a->gains, total);
        if (q->flags & F_GAIN_GIVEN)
            copy(a->gains, q->gains, 14);
        gain_ovr(p, 0, a->gains, gsave);
    }

    if (slow > 2) {
        ratio = ratio_get(p);
        i = (ratio >> 1) * slow;
        if (g->limit && i > (u32)g->limit << 19)
            i = (u32)g->limit << 19;
        if (ratio >= 0x1000000 && i >= ratio && i < 0x4000000)
            ratio_set(p, i);
        else
            slow = 0;
    }
    phy_wr(p, 0x467, 0);
    phy_wr(p, 0x474, q->r474);
    phy_wr(p, 0x178, q->r178);
    phy_wr(p, 0x19F, q->r19f | (q->core << 8));
    set_start(p, q->start);
    *(v32 *)(p->ac + 0x204) = q->start + q->count;
    phy_wr(p, 0x467, q->r467);
    snapshot(p, a->armed);

    clear(args, sizeof(args));
    args[3] = q->timeout << 16;         /* +0x0E: polls of 10 us */
    args[4] = 4;                        /* +0x10: mode, anything but 13 */
    /* Bounded twice: a target too far off is ignored, and so is a timer that stands still. */
    if (g && g->at && g->when - TSF(p) <= WAIT_MAX)
        for (i = 0; i < 2 * WAIT_MAX && (int)(g->when - TSF(p)) > 0; i++)
            delay_us(1);
    a->tsf0 = TSF(p);
    t = cycles();
    i = collect_now(p, args);
    a->ticks = cycles() - t;
    a->tsf1 = TSF(p);
    a->start = get_start(p);
    a->stop = get_stop(p);
    a->cur = get_cur(p);
    /* The firmware also reports a timeout when it finishes on the very last poll. */
    a->done = i || a->cur == a->stop;
    a->status = a->done ? ST_OK : ST_TIMEOUT;

    phy_wr(p, 0x467, 0);
    phy_wr(p, 0x474, b[2]);
    phy_wr(p, 0x178, b[3]);
    phy_wr(p, 0x19F, b[0]);
    phy_wr(p, 0x467, b[1]);
    if (slow > 2) {
        ratio_set(p, ratio);
        a->mhz |= ratio >> 10 << 16;    /* the normal ratio, 2.14 */
    }
    if (q->flags & 3)
        gain_ovr(p, 1, 0, gsave);
    deaf(p, 0);
    reset_cca(p);
    D16(p, 0x552) = b[19];
    D16(p, 0x554) = b[20];
    D16(p, 0x538) = b[18];
    D16(p, 0x492) = b[17];
    for (i = 0; i < 3; i++)
        *(v32 *)(p->ac + 0x204 + 4 * i) = work[i];

    if ((q->flags & F_HASH) && a->done)
        a->hash = hash_words(p, q->start, q->count);
    D32(p, 0x130) = port;

    snapshot(p, a->after);
    for (i = 0; i < 13; i++)            /* what this code itself changed */
        if (a->after[i] != b[i])
            a->status |= ST_NOT_RESTORED;
    for (i = 17; i < NREG; i++)
        if (a->after[i] != b[i])
            a->status |= ST_NOT_RESTORED;
    if (g && g->slow > 2 && (!slow || ratio_get(p) != ratio))
        a->status |= slow ? ST_NOT_RESTORED : ST_BAD_ARG;
    leave(p);
}

/* Reads need the core awake (the lock does that) but not a stopped MAC. */
static void read_samples(u32 wlc, struct read_req *q, struct read_rep *a, u8 *out)
{
    struct phy ph, *p = &ph;
    u32 i, w, s, port;

    if ((a->status = phy_open(wlc, p)) != ST_OK)
        return;
    phyreg_enter(p);
    s = irq_off();
    port = D32(p, 0x130);
    if (q->burst)
        D32(p, 0x130) = q->start << 2;
    for (i = 0; i < q->count; i++) {
        if (q->burst) {
            w = D32(p, 0x134);
        } else {
            port_addr(p, (q->start + i) << 2);
            w = port_word(p);
        }
        put32(out + 4 * i, w);
    }
    D32(p, 0x130) = port;
    irq_restore(s);
    phyreg_exit(p);
    a->count = q->count;
}

static inline int sat8(int v, u32 sh)
{
    v >>= sh;
    __asm__("ssat %0, #8, %0" : "+r"(v));
    return v;
}

/* step 2 also reads the word after the last sample: harmless. */
static inline __attribute__((always_inline)) u8 *pack(v32 *data, u8 *out, u32 n, u32 sh, u32 step)
{
    do {
        u32 w = *data;
        if (step == 2)
            (void)*data;
        *out++ = sat8((short)w, sh);
        *out++ = sat8((int)w >> 16, sh);
    } while (--n);
    return out;
}

/*
 * step 3: every sample, shift 4, two at a time as the bytes I0 I1 Q0 Q1. Limiting to 12 bits and then dropping 4
 * is the same as sat8(v, 4). One store for two samples: the port read is then nearly all of the time.
 */
static inline __attribute__((always_inline)) u8 *pack_pairs(v32 *data, u8 *out, u32 n)
{
    u32 *o = (u32 *)out, a, b, m = 0x00FF00FF, odd = (u32)out & 3;
    do {
        a = *data;
        b = *data;
        __asm__("ssat16 %0, #12, %0" : "+r"(a));
        __asm__("ssat16 %0, #12, %0" : "+r"(b));
        a = (a >> 4 & m) | (b << 4 & m << 8);
        if (odd)
            put32((u8 *)o, a);
        else
            *o = a;
        o++;
    } while (n -= 2);
    return (u8 *)o;
}

/* 128 samples at a time with interrupts off; the address is set again for each block. */
static u32 read_packed(u32 wlc, const struct grab_req *g, u8 *out)
{
    struct phy ph, *p = &ph;
    v32 *data;
    u32 i, m, s, port, st, step = g->step, sh = g->shift;

    if ((st = phy_open(wlc, p)) != ST_OK)
        return st;
    data = &D32(p, 0x134);
    phyreg_enter(p);
    for (i = 0; i < g->n; i += m) {
        m = g->n - i > 128 ? 128 : g->n - i;
        s = irq_off();
        port = D32(p, 0x130);
        D32(p, 0x130) = (g->rstart + i * (step == 2 ? 2 : 1)) << 2;
        out = step == 3 ? pack_pairs(data, out, m) : step == 2 ? pack(data, out, m, sh, 2) : pack(data, out, m, sh, 1);
        D32(p, 0x130) = port;
        irq_restore(s);
    }
    phyreg_exit(p);
    return ST_OK;
}

static __attribute__((noinline)) int grab(u32 wlc, u8 *arg, u32 len)
{
    struct grab_req g;
    struct grab_rep a;
    struct cap_rep c;

    if (len < sizeof(a))
        return BCME_BUFTOOSHORT;
    clear(&g, sizeof(g));
    clear(&a, sizeof(a));
    copy((u8 *)&g, arg, len < sizeof(g) ? len : sizeof(g));
    a.key = FPV_KEY;
    a.rstart = g.rstart;
    a.status = ST_BAD_ARG;
    if (g.q.key == FPV_KEY && g.n <= GRAB_MAX && g.step >= 1 && g.step <= 3 && (g.step != 3 || (g.shift == 4 && !(g.n & 1))) && g.shift <= 8 &&
        g.do_cap <= 1 && g.at <= 1 && g.slow <= 4 && (g.n || g.do_cap) && g.rstart < BUF_WORDS &&
        (!g.n || (g.n - 1) * (u32)(g.step == 2 ? 2 : 1) < BUF_WORDS - g.rstart)) {
        if (len < sizeof(a) + 2 * g.n)
            return BCME_BUFTOOSHORT;
        a.status = ST_OK;
        if (g.do_cap) {
            clear(&c, sizeof(c));
            capture(wlc, &g.q, &c, &g);
            a.status = c.status;
            a.tsf0 = c.tsf0;
            a.tsf1 = c.tsf1;
            a.late = c.tsf0 - g.when;
            a.mhz = c.mhz;
        }
        if (a.status == ST_OK && g.n && (a.status = read_packed(wlc, &g, arg + sizeof(a))) == ST_OK)
            a.n = g.n;
    }
    copy(arg, (u8 *)&a, sizeof(a));
    return BCME_OK;
}

#include "tune_draft.c"

static void timing(u32 wlc, struct time_req *q, struct time_rep *a)
{
    struct phy ph, *p = &ph;
    u32 buf[64], i, j, pass, s, t, u, port, last = 0;
    v32 *data;

    a->status = ST_BAD_ARG;
    if (q->key != FPV_KEY || q->start > BUF_WORDS - TIME_WORDS)
        return;
    if ((a->status = phy_open(wlc, p)) != ST_OK)
        return;
    data = &D32(p, 0x134);
    phyreg_enter(p);
    port = D32(p, 0x130);

    for (pass = 0; pass < 4; pass++) {
        s = irq_off();
        u = TSF(p);
        t = cycles();
        if (pass == 0) {
            for (i = 0; i < TIME_WORDS; i++) {
                port_addr(p, (q->start + i) << 2);
                (void)port_word(p);
            }
        } else if (pass == 1) {
            for (i = 0; i < TIME_WORDS; i++) {
                D32(p, 0x130) = (q->start + i) << 2;
                (void)*data;
            }
        } else if (pass == 2) {
            D32(p, 0x130) = q->start << 2;
            for (i = 0; i < TIME_WORDS / 8; i++) {
                (void)*data; (void)*data; (void)*data; (void)*data;
                (void)*data; (void)*data; (void)*data; (void)*data;
            }
        } else {
            D32(p, 0x130) = q->start << 2;
            for (i = 0; i < TIME_WORDS / 64; i++)
                for (j = 0; j < 64; j += 8) {
                    v32 *o = buf + j;
                    o[0] = *data; o[1] = *data; o[2] = *data; o[3] = *data;
                    o[4] = *data; o[5] = *data; o[6] = *data; o[7] = *data;
                }
        }
        a->ticks[pass] = cycles() - t;
        a->tsf[pass] = TSF(p) - u;
        irq_restore(s);
    }

    /* Compare a burst with the firmware's own one-word reads, 64 words at a time. */
    a->first_mismatch = 0xFFFFFFFFu;
    for (i = 0; i < TIME_WORDS; i += 64) {
        s = irq_off();
        D32(p, 0x130) = (q->start + i) << 2;
        for (j = 0; j < 64; j++)
            buf[j] = *data;
        for (j = 0; j < 64; j++) {
            port_addr(p, (q->start + i + j) << 2);
            t = port_word(p);
            if (t != buf[j]) {
                if (!a->mismatches)
                    a->first_mismatch = i + j;
                a->mismatches++;
            }
            if (i + j && t != last)     /* constant data would match by accident */
                a->changes++;
            last = t;
        }
        irq_restore(s);
    }
    D32(p, 0x130) = port;
    a->words = TIME_WORDS;
    a->mhz = BOOT_MHZ;
    __asm__ volatile("mrc p15, 0, %0, c9, c12, 0" : "=r"(a->pmcr));
    a->tsf_now = TSF(p);
    a->now = cycles();
    phyreg_exit(p);
}

static void gain_read(u32 wlc, u32 key, struct gain_rep *a)
{
    static const u16 regs[10] = { 0x722, 0x730, 0x731, 0x734, 0x922, 0x930, 0x931, 0x934,
                                  0x6DC, 0x6DD };
    struct phy ph, *p = &ph;
    u32 i;

    a->status = ST_BAD_ARG;
    if (key != FPV_KEY)
        return;
    if ((a->status = phy_open(wlc, p)) != ST_OK)
        return;
    if ((a->status = enter(p)) != ST_OK)
        return;
    init_gains(p, a->gains, a->total);
    for (i = 0; i < 10; i++)
        a->regs[i] = phy_rd(p, regs[i]);
    a->cached[0] = *(v16 *)(p->ac + 0xC82);
    a->cached[1] = *(v16 *)(p->ac + 0xC84);
    leave(p);
}

/* Phase 4 commands, now refusing to touch the phy when the core has no clock. */
static int probe(u32 wlc, int cmd, u8 *arg, int len)
{
    static const u16 regs[5] = { 0x492, 0x538, 0x552, 0x554, 0x556 };
    struct phy ph;
    u32 band, pi, i;

    if (len < (cmd == FPV_CMD_INFO ? 24 : 12))
        return BCME_BUFTOOSHORT;
    band = ram_word(wlc, 0x20);
    pi = ram_word(band, 0x10);
    if (cmd == FPV_CMD_INFO) {
        put32(arg + 0, FPV_MAGIC);
        put32(arg + 4, wlc);
        put32(arg + 8, band);
        put32(arg + 12, pi);
        put32(arg + 16, ram_word(pi, 0xE4));
        put32(arg + 20, ram_word(pi, 0xF8) >> 16);
        return BCME_OK;
    }
    if (phy_open(wlc, &ph) != ST_OK)
        return BCME_ERROR;
    phyreg_enter(&ph);
    for (i = 0; i < 5; i++)
        put16(arg + 2 * i, phy_rd(&ph, regs[i]));
    phyreg_exit(&ph);
    put16(arg + 10, 0);
    return BCME_OK;
}

static __attribute__((noinline)) int fpv_commands(u32 wlc, int cmd, u8 *arg, u32 len)
{
    union {
        struct { struct cap_req q; struct cap_rep a; } c;
        struct { struct read_req q; struct read_rep a; } r;
        struct { struct time_req q; struct time_rep a; } t;
        struct { u32 key; struct gain_rep a; } g;
    } m;

    if (cmd == FPV_CMD_MAGIC) {
        put32(arg, FPV_MAGIC);
        return BCME_OK;
    }
    if (cmd <= FPV_CMD_REGS)
        return probe(wlc, cmd, arg, len);

    clear(&m, sizeof(m));
    switch (cmd) {
    case FPV_CMD_CAPTURE:
        if (len < sizeof(m.c.a))
            return BCME_BUFTOOSHORT;
        copy((u8 *)&m.c.q, arg, sizeof(m.c.q));
        m.c.a.key = FPV_KEY;
        capture(wlc, &m.c.q, &m.c.a, 0);
        copy(arg, (u8 *)&m.c.a, sizeof(m.c.a));
        break;
    case FPV_CMD_READ:
        if (len < sizeof(m.r.a))
            return BCME_BUFTOOSHORT;
        copy((u8 *)&m.r.q, arg, sizeof(m.r.q));
        m.r.a.key = FPV_KEY;
        m.r.a.start = m.r.q.start;
        if (m.r.q.key != FPV_KEY || !m.r.q.count || m.r.q.count > READ_MAX || m.r.q.burst > 1 ||
            m.r.q.start >= BUF_WORDS || m.r.q.count > BUF_WORDS - m.r.q.start)
            m.r.a.status = ST_BAD_ARG;
        else if (len < sizeof(m.r.a) + 4 * m.r.q.count)
            return BCME_BUFTOOSHORT;
        else
            read_samples(wlc, &m.r.q, &m.r.a, arg + sizeof(m.r.a));
        copy(arg, (u8 *)&m.r.a, sizeof(m.r.a));
        break;
    case FPV_CMD_TIMING:
        if (len < sizeof(m.t.a))
            return BCME_BUFTOOSHORT;
        copy((u8 *)&m.t.q, arg, sizeof(m.t.q));
        m.t.a.key = FPV_KEY;
        timing(wlc, &m.t.q, &m.t.a);
        copy(arg, (u8 *)&m.t.a, sizeof(m.t.a));
        break;
    default:
        if (len < sizeof(m.g.a))
            return BCME_BUFTOOSHORT;
        copy((u8 *)&m.g.key, arg, 4);
        m.g.a.key = FPV_KEY;
        gain_read(wlc, m.g.key, &m.g.a);
        copy(arg, (u8 *)&m.g.a, sizeof(m.g.a));
        break;
    }
    return BCME_OK;
}

_Static_assert(sizeof(struct cap_req) == 40 && sizeof(struct cap_rep) == 204, "layout");
_Static_assert(sizeof(struct grab_req) == 56 && sizeof(struct grab_rep) == 32, "layout");
_Static_assert(sizeof(struct time_rep) == 72 && sizeof(struct gain_rep) == 52, "layout");

__attribute__((section(".text.entry"), used))
int fpv_ioctl(void *wlc, int cmd, u8 *arg, int len, void *wlcif)
{
    if (cmd < FPV_CMD_MAGIC || cmd > FPV_CMD_TUNE)
        return WLC_IOCTL(wlc, cmd, arg, len, wlcif);
    if (!arg || len < 4)
        return BCME_BUFTOOSHORT;
    if (cmd == FPV_CMD_TUNE)
        return tune_cmd((u32)wlc, arg, len);
    if (cmd == FPV_CMD_GRAB)
        return grab((u32)wlc, arg, len);
    return fpv_commands((u32)wlc, cmd, arg, len);
}
