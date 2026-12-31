/* TEST IMAGE, not for use: phase 7 with a READ that covers all of the packet memory (notes/9, section 3). */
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
#define DUMP_WORDS      0x20000u        /* test image: READ may go on to the end of the packet memory */
#define TIME_WORDS      4096u
#define TIMEOUT_MAX     10000u          /* x 10 us = 100 ms; the driver gives up at 2 s */

enum { ST_OK, ST_TIMEOUT, ST_BAD_ARG, ST_NO_PHY, ST_NOT_UP, ST_MAC_ERR, ST_MAC_STUCK,
       ST_D11_DIFFERS,
       ST_NOT_RESTORED = 0x100 };       /* added to the others */

#define F_GAIN_INIT     1               /* hold the firmware's initial gains */
#define F_GAIN_GIVEN    2               /* hold the gains in the request */
#define F_HASH          4               /* hash the samples before letting wifi go on */

#define F_OVER 0x100u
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
    if (q->key != FPV_KEY || !q->count)
        return;
    if (q->flags & F_OVER) {            /* over waiting frames: packet buffers only, never the templates below 0x8400 */
        if (q->start < 0x8400 || q->start >= 0x1C000 || q->count > 0x1C000 - q->start)
            return;
    } else if (q->start >= BUF_WORDS || q->count > BUF_WORDS - q->start)
        return;
    if (!q->timeout || q->timeout > TIMEOUT_MAX || q->core > 1 || (q->r19f & 0x700))
        return;
    if ((q->flags & ~(7u | F_OVER)) || (q->flags & 3) == 3)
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
    if (q->start + q->count > (D32(p, 0x15C) & 0xFF8) << 6) {   /* the size the chip gives for this memory */
        a->status = ST_BAD_ARG;
        a->count = D32(p, 0x15C);
        irq_restore(s);
        phyreg_exit(p);
        return;
    }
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
            m.r.q.start >= DUMP_WORDS || m.r.q.count > DUMP_WORDS - m.r.q.start)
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

/* ---- notes/12a, experiments 0 and 1 ---- */
struct e1 { u32 status, ptr, st0[4], frames[4], stamped, checked, tag, where, us, pings, uniq, nfound, at[4], mark[4], ram[12]; };
static u32 rd4(const volatile u8 *b) { return b[0] | b[1] << 8 | b[2] << 16 | (u32)b[3] << 24; }
#define PAT 0x3CC35AA5u
#define TAG 0xF9000000u
static u32 frm(struct phy *p) { return D16(p, 0x420) | (u32)D16(p, 0x424) << 16; }

/* Hold receive DMA 0, let `want` frames wait in packet memory, change them there, release, look in RAM. */
static __attribute__((noinline)) void exp1(struct phy *p, struct e1 *r, u32 want, u32 wait_us)
{
    u32 s = irq_off(), port = D32(p, 0x130), ring = D32(p, 0x228), a, w0, w1, w2, t, i, k = 0, cd;

    r->status = 1; r->tag = r->checked = r->where = 0;
    r->ptr = D32(p, 0x224);
    r->st0[0] = D32(p, 0x230); r->frames[0] = frm(p);
    cd = r->st0[0] & 0x1FFF;
    if ((ring & 0xF) || ring < 0x180000 || ring >= 0x240000 || !(D32(p, 0x220) & 1))
        goto out;                                   /* not the layout this note expects: nothing changed */
    a = D32(p, 0x234) & 0x1FFF;                     /* stop two free buffers past the one the engine already has */
    for (i = 0; i < 2; i++)
        a = a == (ring & 0x1FFF) + 0xFF0 ? ring & 0x1FFF : a + 16;
    D32(p, 0x224) = (r->ptr & ~0x1FFFu) | a;       /* 1. hold: "no buffers left" */
    t = TSF(p);
    while ((frm(p) & 0xFF) < want && TSF(p) - t < wait_us)
        ;
    r->us = TSF(p) - t;
    mac_suspend(p);                                 /* 2. no more frames */
    r->st0[1] = D32(p, 0x230); r->frames[1] = frm(p);

    /* 3. mark: in each 512-byte buffer that holds ping data, 256 bytes in, one word (the pattern is a5 5a c3 3c 96 69 0f f0) */
    for (a = 0x8400 + 64; a < 0x1BFF0; a += 128) {
        D32(p, 0x130) = a << 2;
        w0 = D32(p, 0x134);
        w1 = D32(p, 0x134);
        w2 = D32(p, 0x134);
        if (w0 != w2 || w0 == w1 || ((w0 ^ w0 >> 8) & 0xFF) == 0 || ((w0 & 0xFF) + (w0 >> 8 & 0xFF) != 0xFF && (w0 >> 8 & 0xFF) + (w0 >> 16 & 0xFF) != 0xFF))
            continue;
        D32(p, 0x130) = a << 2;
        D32(p, 0x134) = TAG | a;
        D32(p, 0x130) = a << 2;
        if (D32(p, 0x134) == (TAG | a))
            k++;                                    /* counted only if the write took */
    }
    r->stamped = k;
    r->st0[2] = D32(p, 0x230); r->frames[2] = frm(p);
    D32(p, 0x224) = r->ptr;                         /* 5. release */
    t = TSF(p);
    while (TSF(p) - t < 2000)
        ;
    r->st0[3] = D32(p, 0x230); r->frames[3] = frm(p);

    for (i = cd; i != (r->st0[3] & 0x1FFF) && r->checked < 100; r->checked++) {  /* 6. buffers filled since */
        v32 *d = (v32 *)((ring & ~0x1FFFu) | i), *b = (v32 *)d[2];
        if (r->checked < 3)
            copy((u8 *)&r->ram[4 * r->checked], (u8 *)d, 16);       /* the first descriptors as they are */
        if ((u32)b >= 0x180000 && (u32)b < 0x23F000 && !((u32)b & 3)) {
            volatile u8 *c = (volatile u8 *)b;
            for (a = 0; a < 1680; a++)              /* at any byte position */
                if (rd4(c + a) - TAG - 0x8400 < 0x13C00) { r->tag = rd4(c + a); r->where++; }
            for (a = 60; a < 300; a++)
                if (rd4(c + a) == PAT && rd4(c + a - 4) == 0) {     /* ping data; 8 bytes before: its microsecond stamp */
                    r->pings++;
                    r->uniq = rd4(c + a - 8);
                    break;
                }
        }
        i = d[0] & 1u << 28 ? ring & 0x1FFF : i + 16;
    }
    /* The last of those packets, found again in packet memory (MAC still stopped): was it marked? */
    if (r->pings) {
        D32(p, 0x130) = 0x8400 << 2;
        w0 = D32(p, 0x134); w1 = D32(p, 0x134); w2 = D32(p, 0x134);
        for (a = 0x8400; a < 0x1BFF0; a++, w0 = w1, w1 = w2, w2 = D32(p, 0x134)) {
            u32 sh;
            for (sh = 0; sh < 32; sh += 8) {
                u32 x = sh ? w0 >> sh | w1 << (32 - sh) : w0, y = sh ? w1 >> sh | w2 << (32 - sh) : w1;
                if (x == r->uniq && y == 0 && r->nfound < 4) {
                    r->at[r->nfound] = a << 4 | sh >> 3;
                    D32(p, 0x130) = ((a & ~127u) + 64) << 2;
                    r->mark[r->nfound++] = D32(p, 0x134);
                    D32(p, 0x130) = (a + 3) << 2;
                }
            }
        }
    }
    r->status = r->tag ? 0 : 2;
    D32(p, 0x130) = port;
    mac_enable(p);
out:
    irq_restore(s);
}

/* notes/12b, experiment C: frames made from shared memory, no radio signal. log: length, 0x420, words waiting, us. */
struct e3 { u32 fifoctl, st0, n; struct { u32 len, cnt, words, us; } log[24]; u32 st0b; };
static __attribute__((noinline)) void exp3(struct phy *p, struct e3 *r)
{
    /* length, value for 0x454 (0: left alone), us that bit 0 stays set, first value for 0x408 */
    static const u16 t3[24][4] = {
        { 14, 0, 2, 2 }, { 14, 0, 2, 2 }, { 14, 0, 2, 2 }, { 14, 0, 2, 2 }, { 14, 0, 2, 2 }, { 14, 0, 10, 2 }, { 14, 0, 40, 2 },
        { 8, 0, 2, 2 }, { 16, 0, 2, 2 }, { 24, 0, 2, 2 }, { 30, 0, 2, 2 }, { 31, 0, 2, 2 }, { 32, 0, 2, 2 }, { 33, 0, 2, 2 }, { 40, 0, 2, 2 }, { 63, 0, 2, 2 },
        { 100, 0, 5, 2 }, { 1000, 0, 5, 2 }, { 14, 0, 2, 0 }, { 14, 1000, 2, 2 }, { 14, 1000, 40, 2 }, { 14, 1000, 40, 0x40 }, { 1000, 1000, 40, 2 }, { 14, 0, 2, 2 } };
    u32 s = irq_off(), ring = D32(p, 0x228), ptr = D32(p, 0x224), a, i, t, c, k;

    a = D32(p, 0x234) & 0x1FFF;
    for (i = 0; i < 2; i++)
        a = a == (ring & 0x1FFF) + 0xFF0 ? ring & 0x1FFF : a + 16;
    D32(p, 0x224) = (ptr & ~0x1FFFu) | a;
    mac_suspend(p);
    r->fifoctl = D16(p, 0x408);
    r->st0 = D32(p, 0x230);
    for (i = 0; i < 24; i++) {
        c = D16(p, 0x424);
        D16(p, 0x40E) = 0x838;
        D16(p, 0x410) = t3[i][0];
        k = D16(p, 0x454);
        if (t3[i][1])
            D16(p, 0x454) = t3[i][1];
        D16(p, 0x408) = t3[i][3];
        D16(p, 0x408) = t3[i][3] | 1;
        t = TSF(p);
        while (TSF(p) - t < t3[i][2] && D16(p, 0x424) == c)
            ;
        r->log[i].us = TSF(p) - t;
        while (TSF(p) - t <= t3[i][2])
            ;
        D16(p, 0x408) = 0;
        D16(p, 0x454) = k;
        t = TSF(p);
        while (TSF(p) - t < 20)
            ;
        r->log[i].len = t3[i][0] | t3[i][1] << 16;
        r->log[i].cnt = D16(p, 0x420) | (u32)D16(p, 0x422) << 16;
        r->log[i].words = D16(p, 0x424) | (u32)D16(p, 0x426) << 16;
        r->n++;
    }
    r->st0b = D32(p, 0x230);
    D16(p, 0x408) = r->fifoctl;
    mac_enable(p);
    irq_restore(s);             /* the caller reloads the firmware */
}

/* Experiment 5: does 0x40C set the length of a dummy frame? The firmware's own ring, held as in exp3; no DMA setting is
 * changed. (exp4 of notes/12d crashed the chip: it cut ring pointers to 13 bits and left the firmware a foreign ring.) */
struct e5 { u32 old, mask, back, n; struct { u32 len, cnt, words, us; } log[16]; };
static __attribute__((noinline)) void exp5(struct phy *p, struct e5 *r)
{
    static const u8 lens[16] = { 28, 28, 28, 28, 56, 56, 56, 120, 120, 120, 248, 248, 248, 28, 28, 28 };
    u32 s = irq_off(), ring = D32(p, 0x228), ptr = D32(p, 0x224), fc, a, i, t, c;

    a = D32(p, 0x234) & 0x1FFF;
    for (i = 0; i < 2; i++)
        a = a == (ring & 0x1FFF) + 0xFF0 ? ring & 0x1FFF : a + 16;
    D32(p, 0x224) = (ptr & ~0x1FFFu) | a;
    mac_suspend(p);
    fc = D16(p, 0x408);
    r->old = D16(p, 0x40C);
    D16(p, 0x40C) = 0xFFFF;
    r->mask = D16(p, 0x40C);
    D16(p, 0x40C) = r->old;
    for (i = 0; i < 16; i++) {
        c = D16(p, 0x424);
        D16(p, 0x40C) = lens[i];
        D16(p, 0x40E) = 0x838;
        D16(p, 0x410) = lens[i] / 2;
        D16(p, 0x408) = 2;
        D16(p, 0x408) = 3;
        t = TSF(p);
        while (TSF(p) - t < 10 && D16(p, 0x424) == c)
            ;
        r->log[i].us = TSF(p) - t;
        D16(p, 0x408) = 0;
        t = TSF(p);
        while (TSF(p) - t < 20)
            ;
        r->log[i].len = lens[i];
        r->log[i].cnt = D16(p, 0x420);
        r->log[i].words = D16(p, 0x424);
        r->n++;
    }
    D16(p, 0x40C) = r->old;
    r->back = D16(p, 0x40C);
    D16(p, 0x408) = fc;
    mac_enable(p);
    irq_restore(s);
}

/* Experiment 7: how many 120-byte dummy frames can wait, and which buffers do they fill? Existing packet memory is only READ
 * (exp6 numbered it first, and the chip died). Repeated calls add frames; nothing is released, so reload the firmware afterwards.
 * Reply: 8 made, count, words before; count, words after; us; buffers changed | 64 their numbers | 1024 the first four in full. */
/* One dummy frame of `len` bytes; 1: it waits in the queue, 0: it went out through the DMA (or nothing happened). */
static u32 dummy(struct phy *p, u32 len)
{
    u32 w = D16(p, 0x424), t;
    D16(p, 0x40C) = len;
    D16(p, 0x40E) = 0x838;                          /* source and length are used up by each copy */
    D16(p, 0x410) = len / 2;
    D16(p, 0x408) = 2;
    D16(p, 0x408) = 3;
    t = TSF(p);
    while (D16(p, 0x424) == w && TSF(p) - t < 10)
        ;
    w = D16(p, 0x424) != w;
    D16(p, 0x408) = 0;
    return w;
}
static u32 bufsum(struct phy *p, u32 b)
{
    u32 h = 0, k;
    D32(p, 0x130) = (0x5000 + 128 * b) << 2;        /* buffer n starts at word 0x5000 + 128 n */
    for (k = 0; k < 8; k++)
        h = (h << 5 | h >> 27) ^ D32(p, 0x134);
    return h;
}
static __attribute__((noinline)) void exp7(struct phy *p, u8 *arg, u32 want)
{
    u32 s = irq_off(), ring = D32(p, 0x228), port = D32(p, 0x130), fc, len0, a, i, k, t, c, n = 0;

    c = D16(p, 0x424);
    put32(arg + 12, D16(p, 0x420));
    put32(arg + 16, c);
    if (!c) {                                       /* not held yet: hold as in exp3 */
        a = D32(p, 0x234) & 0x1FFF;
        i = (a - (ring & 0x1FFF)) >> 4;             /* an even entry, so whole frames: two or three still go out */
        a = (ring & 0x1FFF) + (((((i + 1) & ~1u) + 4) & 255) << 4);
        D32(p, 0x224) = (D32(p, 0x224) & ~0x1FFFu) | a;
    }
    mac_suspend(p);
    fc = D16(p, 0x408);
    len0 = D16(p, 0x40C);
    for (i = 104; i < 736; i++)
        put32(arg + 4096 + 4 * i, bufsum(p, i));
    /* The two buffers the DMA still has go to the firmware: only 28-byte frames may get there. Longer ones crash it
     * (exp4, exp6 and the first exp7; exp3 and exp5 began with 28 and lived). Long frames only once two short ones wait. */
    for (i = 0, k = c ? 2 : 0; i < 8 && k < 2; i++)
        k = dummy(p, 28) ? k + 1 : 0;
    c = TSF(p);
    if (k < 2)
        want = 0;
    for (i = 0, k = 0; i < want && k < 4; i++)
        k = dummy(p, 120) ? 0 : k + 1;              /* four in a row: full */
    put32(arg + 28, TSF(p) - c);
    put32(arg + 8, i);
    t = TSF(p);
    while (TSF(p) - t < 20)
        ;
    put32(arg + 20, D16(p, 0x420));
    put32(arg + 24, D16(p, 0x424));
    D16(p, 0x40C) = len0;
    D16(p, 0x408) = fc;
    for (i = 104; i < 736; i++) {
        if (bufsum(p, i) == rd4(arg + 4096 + 4 * i))
            continue;
        if (n < 240)
            put32(arg + 64 + 4 * n, i);
        if (n < 4) {
            D32(p, 0x130) = (0x5000 + 128 * i) << 2;
            for (k = 0; k < 128; k++)
                put32(arg + 1024 + 512 * n + 4 * k, D32(p, 0x134));
        }
        n++;
    }
    put32(arg + 32, n);
    D32(p, 0x130) = port;
    mac_enable(p);
    irq_restore(s);
}

static inline u32 d_end(u32 ring) { return *(v32 *)(ring + 0xFF0); }
/* Experiment 10: send the 127 waiting frames through the firmware's own ring, with our addresses in it, plus one short frame:
 * 128 frames x 2 entries = one full round, so the engine ends where it began. Then the entries are put back.
 * A 120-byte frame fits its first entry: bytes 0-91 land at +40, the last 28 at +0 (measured). Long frames 60-79 land in
 * the reply, 136 bytes apart; all others share a scrap place. Entries the firmware has not posted lack the start mark. Reply at 3952, see e10.py. */
static __attribute__((noinline)) void exp10(struct phy *p, u8 *arg, u32 first, u32 count, u32 ptr0)
{
    u32 s = irq_off(), ring = D32(p, 0x228), lo = ring & 0x1FFF, ph = D32(p, 0x224) & ~0x1FFFu, port = D32(p, 0x130);
    u32 x = D32(p, 0x224) & 0x1FFF, x1, y, k, j, e, t, a, w, bad0 = 0, bad1 = 0, at = 0, mark[4], end = d_end(ring);
    u8 *win = (u8 *)(((u32)arg + 1024 + 7) & ~7u), *scr = (u8 *)(((u32)arg + 7168 + 7) & ~7u), *out = arg + 3952;
    v32 *d = (v32 *)ring;

    clear(mark, sizeof(mark));
    put32(out, x);
    put32(out + 4, D32(p, 0x230));
    put32(out + 8, frm(p));
    e = (x - lo) >> 4;
    if (ring < 0x180000 || ring >= 0x23F000 || (ring & 15) || (e & 1) || e >= 256 ||
        (D32(p, 0x234) & 0x1FFF) != x || (D32(p, 0x230) & 0x1FFF) != lo + (((e + 255) & 255) << 4) ||
        (D32(p, 0x220) & 0x2FF) != 0x251 || (frm(p) & 0xFF) != 127)
        goto out;                                   /* not the state this needs: nothing changed */
    x1 = lo + (((e + 255) & 255) << 4);             /* measured in exp9: at rest, current is one behind the end */
    y = lo + (((e + 254) & 255) << 4);
    for (k = 0; k < 256; k++)
        for (j = 0; j < 3; j++)
            put32(arg + 4096 + 12 * k + 4 * j, d[4 * k + 1 + j]);
    for (k = 0; k < 128; k++) {                     /* frame k: 0, 1 short, 2-126 long, 127 short */
        u8 *b = k >= 62 && k < 82 ? win + 136 * (k - 62) : 0;
        v32 *q = d + 4 * ((e + 2 * k) & 255);
        if (!(q[0] & 0x80000000)) {
            mark[k >> 5] |= 1u << (k & 31);
            q[0] |= 0x80000000;
        }
        q[1] = 0x88;
        q[2] = (u32)(b ? b : scr);
        q[3] = 0;
        q[5] = 128;
        q[6] = (u32)(scr + 256);
        q[7] = 0;
    }
    d[4 * 255] |= 1u << 28;                         /* the ring ends here; not set while this entry is not posted */
    __asm__ volatile("dsb" ::: "memory");
    t = TSF(p);
    D32(p, 0x224) = ph | y;                         /* 127 frames */
    while (((frm(p) & 0xFF) || (D32(p, 0x230) & 0x1FFF) != lo + (((e + 253) & 255) << 4)) && TSF(p) - t < 3000)
        ;
    put32(out + 12, TSF(p) - t);
    put32(out + 16, D32(p, 0x230));
    put32(out + 20, frm(p));
    a = D16(p, 0x408);
    w = D16(p, 0x40C);
    D32(p, 0x224) = ph | x;                         /* the last two entries, one short frame */
    dummy(p, 28);
    D16(p, 0x40C) = w;
    D16(p, 0x408) = a;
    t = TSF(p);
    while ((D32(p, 0x230) & 0x1FFF) != x1 && TSF(p) - t < 1000)
        ;
    t = TSF(p);
    while (TSF(p) - t < 20)
        ;
    put32(out + 24, D32(p, 0x230));
    put32(out + 28, frm(p));
    for (k = 0; k < 256; k++)
        for (j = 0; j < 3; j++)
            d[4 * k + 1 + j] = rd4(arg + 4096 + 12 * k + 4 * j);
    for (k = 0; k < 128; k++)
        if (mark[k >> 5] >> (k & 31) & 1)
            d[4 * ((e + 2 * k) & 255)] &= ~0x80000000;
    d[4 * 255] = end;
    __asm__ volatile("dsb" ::: "memory");
    if ((D32(p, 0x230) & 0x1FFF) == x1 && !(frm(p) & 0xFF)) {
        D32(p, 0x224) = ptr0;                       /* the firmware's own end again */
        put32(out + 32, 1);
    }

    /* is it what was recorded? the window's first word pair is looked up in packet memory, then every word compared */
    D32(p, 0x130) = first << 2;
    for (k = 0, w = 0; k < count; k++) {
        a = w;
        w = D32(p, 0x134);
        if (k && a == rd4(win + 40) && w == rd4(win + 44)) {
            at = first + k - 1;
            break;
        }
    }
    put32(out + 36, at);
    if (at) {
        D32(p, 0x130) = at << 2;
        for (k = 0; k < 20; k++)
            for (j = 0; j < 30; j++)
                if (D32(p, 0x134) != rd4(win + 136 * k + (j < 23 ? 40 + 4 * j : 4 * (j - 23)))) {
                    if (j < 23)
                        bad0++;
                    else
                        bad1++;
                    out[56 + j]++;
                }
    }
    put32(out + 40, bad0);
    put32(out + 44, bad1);
    put32(out + 48, (u32)win - (u32)arg);
    put32(out + 52, 1);
    D32(p, 0x130) = port;
out:
    irq_restore(s);
}

/* Experiment 8: exp7, then record over the longest run of buffers that the frames fill. One MAC suspend around both.
 * Reply as exp7, and at 36: first word, words, capture status, stop, current, frames and words waiting after, neighbours unchanged;
 * at 1024: the first 512 recorded words, at 3072 the last 128 of them. */
static __attribute__((noinline)) void exp8(u32 wlc, struct phy *p, u8 *arg, u32 send)
{
    struct cap_req q;
    struct cap_rep c;
    u32 i, n, b, len = 0, best = 0, first = 0, port, lo, hi, ptr0 = D32(p, 0x224);

    mac_suspend(p);
    exp7(p, arg, 125);
    n = rd4(arg + 32);
    if (n > 240)
        n = 240;
    for (i = 0; i < n; i++) {
        b = rd4(arg + 64 + 4 * i);
        len = i && b == rd4(arg + 60 + 4 * i) + 1 ? len + 1 : 1;
        if (len > best) {
            best = len;
            first = b + 1 - len;
        }
    }
    clear(&c, sizeof(c));
    c.status = ST_BAD_ARG;
    if (best >= 8 && first >= 104 && first + best <= 736) {     /* all but the first and last buffer of the run */
        clear(&q, sizeof(q));
        q.key = FPV_KEY;
        q.start = 0x5000 + 128 * (first + 1);
        q.count = 128 * (best - 2) - 1;             /* the recorder also writes the word behind */
        q.timeout = 100;
        q.r19f = 0x40;
        q.r467 = 1;
        q.flags = F_OVER;
        port = D32(p, 0x130);
        lo = bufsum(p, first);
        hi = bufsum(p, first + best - 1);
        capture(wlc, &q, &c, 0);
        put32(arg + 36, q.start);
        put32(arg + 40, q.count);
        put32(arg + 60, (lo == bufsum(p, first)) | (hi == bufsum(p, first + best - 1)) << 1);
        D32(p, 0x130) = q.start << 2;
        for (i = 0; i < 512; i++)
            put32(arg + 1024 + 4 * i, D32(p, 0x134));
        D32(p, 0x130) = (q.start + q.count - 128) << 2;
        for (i = 0; i < 128; i++)
            put32(arg + 3072 + 4 * i, D32(p, 0x134));
        D32(p, 0x130) = port;
    }
    put32(arg + 44, c.status);
    put32(arg + 48, c.stop);
    put32(arg + 52, c.cur);
    put32(arg + 56, frm(p));
    if (send && c.status == ST_OK)
        exp10(p, arg, q.start, q.count, ptr0);
    mac_enable(p);
}

/* Experiment 9: how many descriptors does a frame take? Only 28-byte frames, only the firmware's posted buffers.
 * 8: control, ring, 0x224, status 0, status 1 | 32: 24 x (0x224, status 0, status 1, frames and words waiting) | 1024: the ring */
static __attribute__((noinline)) void exp9(struct phy *p, u8 *arg)
{
    u32 s = irq_off(), ring = D32(p, 0x228), ptr = D32(p, 0x224), lo = ring & 0x1FFF, fc, len0, a, i, t;

    for (i = 0; i < 5; i++)
        put32(arg + 8 + 4 * i, D32(p, i == 0 ? 0x220 : i == 1 ? 0x228 : i == 2 ? 0x224 : i == 3 ? 0x230 : 0x234));
    if (ring >= 0x180000 && ring < 0x23F000 && !(ring & 15))
        for (i = 0; i < 768; i++)
            put32(arg + 1024 + 4 * i, ((v32 *)ring)[i]);
    a = D32(p, 0x234) & 0x1FFF;
    for (i = 0; i < 2; i++)
        a = a == lo + 0xFF0 ? lo : a + 16;
    D32(p, 0x224) = (ptr & ~0x1FFFu) | a;
    mac_suspend(p);
    fc = D16(p, 0x408);
    len0 = D16(p, 0x40C);
    for (i = 0; i < 24; i++) {
        if (i < 10) {
            dummy(p, 28);                           /* frames against a fixed end */
        } else {
            a = a == lo + 0xFF0 ? lo : a + 16;      /* then one more descriptor at a time */
            D32(p, 0x224) = (ptr & ~0x1FFFu) | a;
        }
        t = TSF(p);
        while (TSF(p) - t < 20)
            ;
        put32(arg + 32 + 16 * i, D32(p, 0x224));
        put32(arg + 36 + 16 * i, D32(p, 0x230));
        put32(arg + 40 + 16 * i, D32(p, 0x234));
        put32(arg + 44 + 16 * i, frm(p));
    }
    D16(p, 0x40C) = len0;
    D16(p, 0x408) = fc;
    mac_enable(p);
    irq_restore(s);
}

/* 0x719: key, op, want, wait_us. op 0: registers. op 1: exp1. Reply: key, status, then words. */
static __attribute__((noinline)) int dma_cmd(u32 wlc, u8 *arg, u32 len)
{
    static const u16 r16[] = { 0x542, 0x540, 0x544, 0x546, 0x420, 0x422, 0x424, 0x426, 0x42C, 0x42E, 0x43A, 0x43C, 0x406, 0x408, 0x1A4, 0xB02 };
    static const u16 r32[] = { 0x15C, 0x120, 0x200, 0x204, 0x208, 0x210, 0x220, 0x224, 0x228, 0x22C, 0x230, 0x234, 0x260, 0x264, 0x268, 0x270 };
    struct phy ph, *p = &ph;
    struct e1 e;
    struct e3 g;
    struct e5 h;
    u32 q[4], i;

    if (len < 168)
        return BCME_BUFTOOSHORT;
    copy((u8 *)q, arg, 16);
    put32(arg, FPV_KEY);
    i = ST_BAD_ARG;
    if (q[0] == FPV_KEY && q[1] <= 8 && q[2] <= (q[1] == 5 ? 700u : 60u) && q[3] <= 300000 && (i = phy_open(wlc, p)) == ST_OK) {
        if (q[1] == 0) {
            for (i = 0; i < 16; i++) {
                put32(arg + 8 + 4 * i, D16(p, r16[i]));
                put32(arg + 72 + 4 * i, D32(p, r32[i]));
            }
            i = ST_OK;
        } else if (q[1] == 2) {         /* the chip's list of cores and windows; then 256 reads of the timer and of the port, in cycles */
            v32 *rom = (v32 *)*(v32 *)0x180000FC;
            u32 w = 0, s, t, port, k;
            for (i = 0; i < 384 && 24 + 4 * i < len && w != 0xF; i++) {
                w = rom[i];
                put32(arg + 20 + 4 * i, w);
            }
            put32(arg + 8, i);
            phyreg_enter(p);
            s = irq_off();
            port = D32(p, 0x130);
            t = cycles();
            for (k = 0; k < 256; k++)
                (void)D32(p, 0x180);
            put32(arg + 12, cycles() - t);
            D32(p, 0x130) = 0;
            t = cycles();
            for (k = 0; k < 256; k++)
                (void)D32(p, 0x134);
            put32(arg + 16, cycles() - t);
            D32(p, 0x130) = port;
            irq_restore(s);
            phyreg_exit(p);
            i = ST_OK;
        } else if (ram_word(p->hw, 0x144)) {
            i = ST_MAC_ERR;
        } else if (q[1] >= 5 && len == 8192) {
            for (i = 8; i < 4096; i += 4)
                put32(arg + i, 0);
            if (q[1] == 7)
                exp9(p, arg);
            else if (q[1] == 6 || q[1] == 8)
                exp8(wlc, p, arg, q[1] == 8);
            else
                exp7(p, arg, q[2]);
            put32(arg, FPV_KEY);
            i = ST_OK;
        } else if (q[1] == 4 && len >= 8 + sizeof(h)) {
            clear(&h, sizeof(h));
            exp5(p, &h);
            copy(arg + 8, (u8 *)&h, sizeof(h));
            i = ST_OK;
        } else if (q[1] == 3 && len >= 8 + sizeof(g)) {
            clear(&g, sizeof(g));
            exp3(p, &g);
            copy(arg + 8, (u8 *)&g, sizeof(g));
            i = ST_OK;
        } else {
            clear(&e, sizeof(e));
            exp1(p, &e, q[2], q[3]);
            copy(arg + 8, (u8 *)&e, sizeof(e));
            i = ST_OK;
        }
    }
    put32(arg + 4, i);
    return BCME_OK;
}

_Static_assert(sizeof(struct cap_req) == 40 && sizeof(struct cap_rep) == 204, "layout");
_Static_assert(sizeof(struct grab_req) == 56 && sizeof(struct grab_rep) == 32, "layout");
_Static_assert(sizeof(struct time_rep) == 72 && sizeof(struct gain_rep) == 52, "layout");

__attribute__((section(".text.entry"), used))
int fpv_ioctl(void *wlc, int cmd, u8 *arg, int len, void *wlcif)
{
    if (cmd < FPV_CMD_MAGIC || cmd > 0x719)
        return WLC_IOCTL(wlc, cmd, arg, len, wlcif);
    if (!arg || len < 4)
        return BCME_BUFTOOSHORT;
    if (cmd == 0x719)
        return dma_cmd((u32)wlc, arg, len);
    if (cmd == FPV_CMD_TUNE)
        return tune_cmd((u32)wlc, arg, len);
    if (cmd == FPV_CMD_GRAB)
        return grab((u32)wlc, arg, len);
    return fpv_commands((u32)wlc, cmd, arg, len);
}
