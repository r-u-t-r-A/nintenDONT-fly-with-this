/* Phase 8, the image the receiver uses. Grown out of phases 5 to 7, whose commands it still has; new here: 0x719, streaming by DMA. */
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
#define F_SEND 0x200u                   /* send the waiting frames while recording; the reply's address is in gains */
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
#define shm_wr(p, a, v)     ((void (*)(u32, u32, u32))FN(0x1CC0BA))((p)->shim, a, v)
#define set_stop(p, w)      ((void (*)(u32, u32))FN(0x1C2742))((p)->pi, w)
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

static u32 stream(struct phy *p, struct cap_req *q);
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
    if ((q->flags & ~(7u | F_OVER | F_SEND)) || (q->flags & 3) == 3)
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
    if (q->flags & F_SEND) {            /* started here instead of by the firmware, so the ARM is free meanwhile */
        i = stream(p, q);
    } else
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
#define PAT 0x3CC35AA5u
#define TAG 0xF9000000u
static u32 frm(struct phy *p) { return D16(p, 0x420) | (u32)D16(p, 0x424) << 16; }

static __attribute__((noinline)) void begin(struct phy *p, u32 half)        /* start making a frame of 2 * half bytes */
{
    D16(p, 0x40E) = 0x838;                          /* source and length are used up by each copy */
    D16(p, 0x410) = half;
    D16(p, 0x408) = 2;
    D16(p, 0x408) = 3;
}
static __attribute__((noinline)) void copied(struct phy *p)     /* wait until it is made */
{
    u32 k;
    for (k = 0; k < 60 && D16(p, 0x410); k++)
        ;
}
static __attribute__((noinline)) void make(struct phy *p, u32 half)
{
    begin(p, half);
    copied(p);
    D16(p, 0x408) = 0;
}

/* One dummy frame of `len` bytes; 1: it waits in the queue, 0: it went out through the DMA (or nothing happened). */
static u32 dummy(struct phy *p, u32 len)
{
    u32 w = D16(p, 0x424), t;
    D16(p, 0x40C) = len;
    begin(p, len / 2);
    t = TSF(p);
    while (D16(p, 0x424) == w && TSF(p) - t < 10)
        ;
    w = D16(p, 0x424) != w;
    D16(p, 0x408) = 0;
    return w;
}
/*
 * Streaming (op 11): record, make and send at the same time; notes/11. One command is one piece:
 * hold the firmware's receive ring, make 2 short frames and 125 of 240 bytes, check in packet memory where they lie, borrow the ring,
 * record over them while more are made ahead and those behind go to Linux memory, end with a short frame, give the ring back.
 * Rules learnt the hard way: 0x40C is 28 whenever the DMA moves; the last frame is short; two entries a frame, 128 frames a round;
 * only 28-byte frames may reach the firmware; the ring is borrowed with interrupts off.
 */
/* when: the timer at which the recorder starts, 0 at once. more: pieces that follow in the same command, 256 frames each, all 240 bytes but
 * the last; start: the word where frame 0 will lie; count 0: 128 frames that only pass through. */
struct sreq { u32 key, op, total, host, hint, round, when, floor; struct grab_req g; u32 more; union { struct { u32 start, count, when, host; } m[3]; struct { u32 start, count; } run[6]; }; };
struct srep {
    u32 key, status, stage, clean;      /* stage: how far it came; clean: ring given back, nothing left behind */
    u32 start, stop, cur, word;         /* recorded words; word: where frame 2 (the first long one) starts */
    u32 made, sent, late, lead;         /* late: the recorder caught up; turns: the DMA's control word */
    u32 t[8];                           /* us from the start: held, made, ring borrowed, recorder on, off, all sent, given back, end */
    u32 mhz, turns, engine, left, capst, prep;
    u32 tsf;                            /* the timer when t[] is 0 */
    union {
    struct { u32 on, cur, late, ok; } m[3];     /* the pieces that followed; on: like t[] */
    u32 ev[32];                         /* op 15: where and when the recorder (re)started: 4 words from frame 2 on << 15 | us */
    u16 order[64];                      /* round bit 9: the packet buffers of this piece in the order they are filled; the first holds frame 2 */
    };
};
/* Work area behind the code; the patch must end before it (checked by the linker script's length). */
struct work { u32 lo[256], scr[112], mark[4]; struct sreq q; struct srep a; u32 ptr0, t0, held;
    v32 now, gone, halt; };     /* op 15 and 17, while they run: samples recorded, frames in the host's memory; the host may write halt: end early */
/* The last 16 starts of the recorder, 3 words each: first new sample, sample where it had stopped before, timer. In the middle of scr, which
 * the DMA does not reach in op 15 and 17 (entries of 128 bytes at words 0 and 80). a.turns counts them and is written last. */
#define START(w, n) ((v32 *)(w)->scr + 32 + 3 * ((n) & 15))
/* Op 13: hear no packets until op 12, so that no other frame takes a buffer and the places are certain (right after loading they are
 * handed out in rising order, for good). The firmware counts its "deaf" calls, so captures nest in it. Not by a suspended MAC: the
 * firmware's watchdog then starts the radio again, off our frequency. RAM survives a reload of the driver, hence the count. */
#define HELD 0x48454C44
#define deaf_count(p) (*(v16 *)(*(v32 *)((p)->pi + 228) + 12))
#define is_held(p, w) ((w)->held == HELD && deaf_count(p))
#define WORK ((struct work *)0x2110A0)
_Static_assert(0x2110A0 + sizeof(struct work) <= 0x211800, "work area");
/* The host reads these through PCI BAR 2 (swrx: the reply; tools/e40.py: all). */
_Static_assert(__builtin_offsetof(struct work, a) == 1628 && __builtin_offsetof(struct work, now) == 1876 && __builtin_offsetof(struct work, scr) == 1024, "addresses the host knows");
#define LAP(n) lap(p, n)
static __attribute__((noinline)) void lap(struct phy *p, u32 n) { WORK->a.t[n] = TSF(p) - WORK->t0; }

/*
 * Op 17: op 15 without an end in sight, for signals without pauses (HDZero). Frame n goes to host + 128 * (n mod 32768), round and round in 4 MB,
 * and the host reads behind it. total: up to 1 << 22 frames. In the request: g.n: after so many ms it ends by itself (1-1800; the driver gives up
 * at 2 s, and mapping and putting back take their time too), g.step: more words a us than this after 40 us means the rate was not taken, g.shift:
 * frames made in one go * 2, + 1: the last of them is still being made while the recorder is looked after, g.q.timeout (320-500): this many words
 * before the end of a run it is waited for; the recorder is stopped when it comes within 8 * (that - 225) words of the frames being made, so that
 * waiting, starting anew and waiting again at the end of a short run cannot let it overtake them (300 was not enough). The runs must lie in 0x8400-0x1BFFF. At most 5 (op 15 too): run[5] is the line timing.
 * Ended early (halt, time, rate): ev[31] = frames after all, ev[30] = 1 halt, 2 time, 0 rate; cur: samples recorded. ev[0-27] are too narrow for
 * op 17 (places wrap at 524,288, times at 32,768 us): use START. A stop noted after a stall can be 3 too high, even past the next start.
 * Nothing recorded (turns 0): capst says why capture() refused; 128 frames were passed through. Not so if the frames lay elsewhere (word, not hint).
 *
 * Op 15: a long stream (notes/11). total frames of 120 bytes, the last one short; the ring is borrowed and rests, 127 frames wait.
 * 0x40C is the frame's length while it is made, and how much of its end the DMA puts in front, into the receive offset (0x220 bits 1-7, 40
 * as the firmware has it). With frames that fit there both can stay as they are, so frames are made while others are sent: 1.16 us each,
 * 1.49 us of signal. run[more]: the pieces of packet memory the frames go round in, the first holds frame 2. Copies are started by their
 * length alone. At the end of a run the recorder starts anew in the next; if it catches up with the frames it waits for LEAD words.
 */
#define LONG 120
#define LW (LONG / 4)
#define LEAD 3000
#define BUF_FRAMES 32768u
struct rec { u32 on, stall, done, seg, vb, pb, ps, v, vend, stop; };
/* run[5]: line timing, if its count is not 0. start: a moment (timer, us) where a line may be cut, count: 1/1024 us of it << 17 | the line's
 * length in 1/1024 us; g.when: 1/1024 us a word << 16; g.rstart: words a us * 1024. */
/* The recorder writes one word behind its stop, which may belong to somebody else, and the last 16 words of the memory are not used. */
#define RUN_END(r) ((r)->ps - ((r)->ps >= 0x1BFF0 ? 16 : 1))
static __attribute__((noinline)) void rec_start(struct phy *p, struct work *w, struct rec *r, u16 h)
{
    u32 stop = RUN_END(r), end = r->vb + stop - r->pb, k, P = w->q.run[5].count & 0x1FFFF;
    v32 *n;
    if (end > r->vend)
        stop -= end - r->vend;
    else if (P) {                                   /* stop where no picture is lost: the last such place in this run */
        k = ((TSF(p) + 1 - w->q.run[5].start) << 10) - (w->q.run[5].count >> 17) + (u32)((unsigned long long)(stop - r->pb) * w->q.g.when >> 16);
        k = (k % P) * w->q.g.rstart >> 20;
        if (stop - r->pb > k + 1500)
            stop -= k;
    }
    r->stop = stop;
    set_start(p, r->pb);
    set_stop(p, stop);
    D16(p, 0x492) = h | 0x30;
    k = 0;
    if (w->a.turns < 14 || w->q.g.n)                /* op 15 never asked for more */
        k = TSF(p);
    n = START(w, w->a.turns);
    n[0] = r->vb;
    n[2] = k;
    if (w->a.turns < 14)
        w->a.ev[w->a.turns] = r->vb >> 2 << 15 | ((k - w->t0) & 0x7FFF);
    __asm__ volatile("dsb" ::: "memory");
    w->a.turns++;
    for (k = 0; k < 40 && get_cur(p) - r->pb > 1000; k++)       /* until it shows the new place */
        ;
    r->on = 1;
    r->stall = 0;
}
/* Where the recorder is, as a place in the stream. Read in two halves, which do not fit together when it just passes 0x10000: read again. */
static __attribute__((noinline)) u32 place(struct phy *p, struct rec *r)
{
    u32 v, k;
    for (k = 0; k < 4; k++) {
        v = r->vb + get_cur(p) - r->pb;
        if (v - r->v < 3000)
            break;
    }
    return v;
}
/* The recorder stopped: where, for the host. */
static void ended(struct work *w, struct rec *r)
{
    START(w, w->a.turns)[1] = w->now = r->v;
    if (w->a.turns - 1 < 14)
        w->a.ev[13 + w->a.turns] = r->v;
}
static __attribute__((noinline)) void care(struct phy *p, struct work *w, struct rec *r, u32 made, u16 h)
{
    int lead;
    if (r->done)
        return;
    if (r->on) {
        r->v = place(p, r);
        for (lead = 0; lead < 40 && r->v < r->vend && r->vb + r->stop - r->pb - r->v - 1 < w->q.g.q.timeout; lead++)
            r->v = place(p, r);                     /* the stop is near: wait for it, every us counts then */
    }
    lead = LW * ((int)made - 2) - (int)r->v;
    if (r->on && made < w->q.total - 1 && lead < (int)w->a.lead)
        w->a.lead = lead;
    if (r->v >= r->vend) {
        D16(p, 0x492) = h;
        r->done = 1;
        r->on = 0;
    } else if (r->v >= r->vb + (r->on ? r->stop : RUN_END(r) - 100) - r->pb) {     /* the end of this run, or too little left of it */
        D16(p, 0x492) = h;
        if (r->on)
            ended(w, r);
        r->vb += r->ps - r->pb;
        for (;;) {
            r->seg = r->seg + 1 < w->q.more ? r->seg + 1 : 0;
            r->pb = w->q.run[r->seg].start;
            r->ps = r->pb + w->q.run[r->seg].count;
            if (!w->q.run[5].count || w->q.run[r->seg].count >= 1500 || w->q.more < 2)
                break;
            r->vb += r->ps - r->pb;                 /* too short to be worth another break */
        }
        r->on = 0;
        if (r->vb >= r->vend)                       /* nothing left to record: v stays where it stopped, the next start would lie behind its stop */
            r->done = 1;
        else {
            r->v = r->vb;
            if (!r->stall)
                rec_start(p, w, r, h);
        }
    } else if (r->on && lead < 8 * (w->q.g.q.timeout - 225) && made < w->q.total - 1) {
        D16(p, 0x492) = h;
        r->v = (place(p, r) + 3) & ~3u;
        ended(w, r);
        r->pb += r->v - r->vb;
        r->vb = r->v;
        r->on = 0;
        r->stall = 1;
        w->a.late++;
    } else if (r->stall && (lead > LEAD || made == w->q.total - 1))
        rec_start(p, w, r, h);
}
#define REST(n) (lo + (((e + 2 * (n) + 255) & 255) << 4))
/* The short frames at both ends: with the firmware's own offset, the DMA at rest before and after. */
static __attribute__((noinline)) int shorts(struct phy *p, u32 e, u32 lo, u32 ph, u32 rel, u32 n)
{
    v32 *d = (v32 *)D32(p, 0x228);
    u32 k, t = TSF(p);
    for (k = 0; k < n; k++) {
        v32 *f = d + 4 * ((e + 2 * (rel + k)) & 255);
        f[2] = WORK->q.host + 128 * ((rel + k) % BUF_FRAMES);
        f[3] = 0x80000000;
    }
    __asm__ volatile("dsb" ::: "memory");
    k = (frm(p) & 0xFF) - n;
    D32(p, 0x224) = ph | (lo + (((e + 2 * (rel + n)) & 255) << 4));
    while ((frm(p) & 0xFF) != k || (D32(p, 0x230) & 0x1FFF) != REST(rel + n))
        if (TSF(p) - t > 200)
            return 0;
    return 1;
}
static __attribute__((noinline)) u32 long_run(struct phy *p, u32 e, u32 lo, u32 ph, u16 h)
{
    struct work *w = WORK;
    struct rec r;
    v32 *d = (v32 *)D32(p, 0x228);
    u32 made = 127, rel = 2, gone = 2, total = w->q.total, last = total - 1, n, k, t, c, tries = 0, ctl = D32(p, 0x220);
    u32 now, full, end = w->q.g.n * 1000u, over = w->q.g.shift & 1;

    clear(&r, sizeof(r));
    r.vend = LW * (total - 3) - 8;
    r.pb = w->a.word;
    r.ps = w->q.run[0].start + w->q.run[0].count;
    if (!shorts(p, e, lo, ph, 0, 2))
        return 0;
    D32(p, 0x220) = (ctl & ~0xFEu) | LONG << 1;
    D16(p, 0x40C) = LONG;
    D16(p, 0x40E) = 0x838;
    t = TSF(p);
    if (w->q.when - t <= WAIT_MAX)
        while ((int)(w->q.when - TSF(p)) > 0)
            ;
    t = TSF(p);
    rec_start(p, w, &r, h);
    c = TSF(p);
    while ((now = TSF(p) - t) < (end ? end + 5000 : 24000)) {
        care(p, w, &r, made, h);
        if (!r.stall)                               /* while it rests v may already be the next start: not recorded yet */
            w->now = r.v;
        k = w->halt ? 1 : now > end - 1 ? 2 : 0;    /* op 15: end is 0, never */
        /* In some 1 % of the recordings the chip does not take the sample rate, and setting it again does not help: seen after 40 us,
         * given up at once. The host asks anew. */
        if (!tries && r.on && TSF(p) - c >= 40) {
            tries = 1;
            if (r.v - r.vb > w->q.g.step * (TSF(p) - c))
                k = 4;
        }
        if (k && !r.done) {
            D16(p, 0x492) = h;
            r.on = 0;
            r.done = 1;
            total = w->q.total = (made + 128) & ~127u;
            last = total - 1;
            w->a.ev[30] = k & 3;
            w->a.ev[31] = total;
        }
        for (n = w->q.g.shift >> 1; n && made < last && made - gone < 126; n--, made++) {
            if (over)
                copied(p);
            D16(p, 0x410) = LONG / 2;
            if (made == 127) {
                D16(p, 0x408) = 2;
                D16(p, 0x408) = 3;
            }
            if (!over)
                copied(p);
        }
        full = made - (over && D16(p, 0x410));      /* one may be half made. It can be counted below already: then gone is one too low, which is safe */
        w->gone = gone = full - (frm(p) & 0xFF);
        for (k = rel; rel < full && rel < gone + 120 && (r.done || LW * (rel - 1) + 16 <= r.v); rel++) {
            v32 *f = d + 4 * ((e + 2 * rel) & 255);
            f[2] = w->q.host + 128 * (rel % BUF_FRAMES);
            f[3] = 0x80000000;
        }
        if (k != rel) {
            __asm__ volatile("dsb" ::: "memory");
            D32(p, 0x224) = ph | (lo + (((e + 2 * rel) & 255) << 4));
        }
        if (r.done && gone == last && (D32(p, 0x230) & 0x1FFF) == REST(last)) {
            D16(p, 0x408) = 0;
            D16(p, 0x40C) = 28;
            D32(p, 0x220) = ctl;
            make(p, 14);
            made++;
            rel += shorts(p, e, lo, ph, last, 1);
            break;
        }
    }
    D16(p, 0x492) = h;
    D32(p, 0x220) = ctl;
    w->a.made = made;
    w->a.cur = w->now;
    return rel;
}

static u32 stream(struct phy *p, struct cap_req *cq)
{
    struct work *w = WORK;
    struct srep *a = &w->a;
    u32 s = irq_off(), ring = D32(p, 0x228), lo = ring & 0x1FFF, ph = D32(p, 0x224) & ~0x1FFFu, x = D32(p, 0x224) & 0x1FFF;
    u32 e = (x - lo) >> 4, x1 = lo + (((e + 255) & 255) << 4), k, j, t, n, cur = 0, made = 127, rel = 0, total = w->q.total, end;
    u32 done = !cq || w->q.hint == 1, sending = 0, batch = 0, ctl = D32(p, 0x220), host = w->q.host, m = 0, when = w->q.when, late = 0, spin = 0, stop = cq ? cq->start + cq->count : 0, ok = 0;
    int base = (int)a->word - 120, lead;            /* frame k (from 0) ends at base + 60 (k + 1) */
    u16 h = D16(p, 0x492) & ~0x30, fc = D16(p, 0x408);
    v32 *d = (v32 *)ring;

    if (ring < 0x180000 || ring >= 0x23F000 || (ring & 15) || (e & 1) || e >= 256 || (D32(p, 0x234) & 0x1FFF) != x ||
        (D32(p, 0x230) & 0x1FFF) != x1 || (ctl & 0x2FF) != 0x251 || (frm(p) & 0xFF) != 127)
        goto out;
    a->stage = 3;
    if (cq) {
        D16(p, 0x492) = h;
        set_stop(p, stop);
        if (get_stop(p) != stop || get_start(p) != cq->start)
            goto out;
    }
    end = d[4 * 255];
    clear(w->mark, sizeof(w->mark));
    for (k = 0; k < 256; k++) {
        v32 *f = d + 4 * k;
        w->lo[k] = f[2];
        if (!(k & 1) && !(f[0] & 0x80000000)) {
            w->mark[k >> 6] |= 1u << (k >> 1 & 31);
            f[0] |= 0x80000000;
        }
        f[1] = (k & 1) || w->q.op == 15 ? 128 : 256;
        f[2] = (u32)(k & 1 ? w->scr + 80 : w->scr);
        f[3] = 0;
    }
    d[4 * 255] |= 1u << 28;
    /* round bits 16-23, if bit 24 is set: the DMA's burst length (3 bits), entries to fetch ahead (3) and from when (2). It rests now. */
    if (w->q.round & 1u << 24)
        D32(p, 0x220) = (ctl & ~0x03FC0000u) | (w->q.round & 0xFF0000) << 2;
    LAP(2);
    a->stage = 4;
    if (cq && w->q.op == 15 && !done) {
        LAP(3);
        a->turns = 0;
        rel = long_run(p, e, lo, ph, h);
        total = w->q.total;                         /* fewer if it gave up */
        LAP(4);
        goto over;
    }

#define END(k)  (base + 60 * (int)((k) + 1))
next:
    D16(p, 0x40C) = 240;
    if (!done && when - TSF(p) <= WAIT_MAX)
        while ((int)(when - TSF(p)) > 0)
            ;
    t = TSF(p);
    if (m)
        a->m[m - 1].on = t - w->t0;
    else
        LAP(3);
    if (!done)
        D16(p, 0x492) = h | 0x30;                   /* the recorder runs */
    while (TSF(p) - t < 6000) {
        n = frm(p) & 0xFF;
        k = !sending && made < total && n < 127 && batch < 48;
        if (k) {                                    /* the copy runs while the recorder is looked after */
            if (made + 1 == total)
                D16(p, 0x40C) = 28;
            begin(p, made + 1 == total ? 14 : 120);
        }
        if (!done && !(k ? batch & 15 : sending && (++spin & 7))) {    /* asking takes long */
            cur = get_cur(p);
            lead = END(made - 1) - (int)cur;
            if (made < total && lead < (int)a->lead)
                a->lead = lead;
            k |= (TSF(p) - t > 1500) << 1;          /* it does not run at all: never wait for it */
            if (cur >= stop || (made < total && lead < 200) || k > 1) {
                late = cur < stop;
                k &= 1;
                D16(p, 0x492) = h;                  /* finished, or it caught up with the frames */
                cur = get_cur(p);
                done = 1;
                if (m) {
                    a->m[m - 1].cur = cur;
                    a->m[m - 1].late = late;
                } else {
                    a->cur = cur;
                    a->late = late;
                    LAP(4);
                }
                if (late)
                    total = made + k < total ? (made + k + 128) & ~127u : total;    /* always one more frame: the last is short */
            }
        }
        if (k) {
            copied(p);
            D16(p, 0x408) = 0;
            made++;
            batch++;
        } else if (!sending) {
            j = rel;                                /* what the recorder has passed may go */
            while (rel < made && rel - j < 100 && (done || END(rel) + 16 <= (int)cur)) {
                if (host) {
                    v32 *f = d + 4 * ((e + 2 * rel) & 255);
                    f[2] = host + 256 * rel;
                    f[3] = 0x80000000;
                }
                rel++;
            }
            if (rel != j) {
                __asm__ volatile("dsb" ::: "memory");
                D16(p, 0x40C) = 28;
                D32(p, 0x224) = ph | (lo + (((e + 2 * rel) & 255) << 4));
                sending = 1;
            }
        } else if (n == made - rel && (D32(p, 0x230) & 0x1FFF) == REST(rel)) {
            sending = batch = 0;                    /* all of it is out, the DMA rests */
            if (done && rel == total)
                break;
            D16(p, 0x40C) = 240;
        }
    }
    D16(p, 0x492) = h;
    if (!m)
        a->made = made;
    /* Everything is out and the DMA rests where it began: the next piece can follow at once. */
    if (!sending && rel == total && !frm(p) && !late && m < w->q.more && m < 3) {
        cur = w->q.m[m].start;
        done = !w->q.m[m].count;
        stop = cur + w->q.m[m].count;
        when = w->q.m[m].when;
        host = w->q.m[m].host;
        total = done ? 128 : 256;
        base = (int)cur;
        rel = 0;
        D16(p, 0x40C) = 240;
        shm_wr(p, 0x1070, 0xA5C0 | m);
        shm_wr(p, 0x1072, 0x5A00 | (w->q.round & 0xFF));
        for (made = 0; made < 127; made++) {
            make(p, 120);
            if (!made)
                shm_wr(p, 0x1070, 0);
        }
        if (!done) {
            k = D32(p, 0x130);
            D32(p, 0x130) = cur << 2;
            j = D32(p, 0x134);
            D32(p, 0x130) = k;
            if (cur >= w->q.floor && stop > cur && stop <= 0x1BFF0 && j == (0x5A00A5C0u | m | (w->q.round & 0xFF) << 16)) {
                set_start(p, cur);
                set_stop(p, stop);
                a->m[m].ok = get_stop(p) == stop && get_start(p) == cur;
            }
            done = !a->m[m].ok;                     /* not where it should be: only pass through */
        }
        m++;
        goto next;
    }
over:
    D16(p, 0x40C) = 28;
    D16(p, 0x408) = fc;
    if (w->q.round & 1u << 24)
        D32(p, 0x220) = ctl;
    LAP(5);
    for (k = 0; k < 256; k++) {                     /* as the firmware fills them: checked in exp9 */
        v32 *f = d + 4 * k;
        f[2] = w->lo[k];
        f[1] = !w->lo[k] ? 0 : k & 1 ? 0x778 : 0x88;
        f[3] = w->lo[k] && (k & 1) ? 0x80000000 : 0;
        if (!(k & 1) && w->mark[k >> 6] >> (k >> 1 & 31) & 1)
            f[0] &= ~0x80000000;
    }
    d[4 * 255] = end;
    __asm__ volatile("dsb" ::: "memory");
    a->sent = rel;
    a->engine = D32(p, 0x230);
    a->left = frm(p);
    if ((a->engine & 0x1FFF) == x1 && !a->left && a->engine >> 28 == 2 && rel == total) {
        D32(p, 0x224) = w->ptr0;
        a->clean = 1;
        a->left = D32(p, 0x1E0);                    /* the core's clock state */
        ok = !late;
    }
    LAP(6);
out:
    irq_restore(s);
    return ok;
}

static __attribute__((noinline)) void piece(u32 wlc, struct phy *p)
{
    struct work *w = WORK;
    struct srep *a = &w->a;
    struct cap_rep c;
    struct cap_req *q = &w->q.g.q;
    u32 s, ring = D32(p, 0x228), lo = ring & 0x1FFF, x, i, k, v, b, port, fc;

    a->tsf = w->t0 = TSF(p);
    mac_suspend(p);
    s = irq_off();
    a->lead = 1 << 20;
    w->ptr0 = D32(p, 0x224);
    fc = D16(p, 0x408);
    if (frm(p) || D32(p, 0x230) >> 28 != 2)         /* something under way: not now */
        goto out;
    a->stage = 1;
    x = ((D32(p, 0x234) & 0x1FFF) - lo) >> 4;
    x = lo + (((((x + 1) & ~1u) + 4) & 255) << 4);
    D32(p, 0x224) = (w->ptr0 & ~0x1FFFu) | x;       /* hold on an even entry: two or three short frames still go out */
    for (i = 0, k = 0; i < 8 && k < 2; i++)
        k = dummy(p, 28) ? k + 1 : 0;
    a->prep = i | (u32)deaf_count(p) << 16;
    D16(p, 0x40C) = 28;
    v = TSF(p);
    while (TSF(p) - v < 5)
        ;
    i = x == lo ? lo + 0xFF0 : x - 16;
    if (k < 2 || (frm(p) & 0xFF) != 2 || (D32(p, 0x234) & 0x1FFF) != x || (D32(p, 0x230) & 0x1FFF) != i || D32(p, 0x230) >> 28 != 2)
        goto out;
    a->stage = 2;
    LAP(0);
    x = w->q.op == 15 ? LONG : 240;
    D16(p, 0x40C) = x;                              /* the DMA surely rests */
    for (i = 0; i < 125; i++) {
        if (i < 6 || w->q.round & 0x200) {          /* the first few are numbered; all, to map the buffers */
            shm_wr(p, 0x1070, 0xA500 | i);
            shm_wr(p, 0x1072, 0x5A00 | (w->q.round & 0xFF));
        } else if (i == 6)                          /* no number: these words are recorded over */
            shm_wr(p, 0x1070, 0);
        make(p, x / 2);
    }
    D16(p, 0x40C) = 28;
    D16(p, 0x408) = fc;
    port = D32(p, 0x130);
    /* hint: the word where frame 2 should start. It can only be off by whole buffers: nearest first. 1: do not look. */
    for (b = 0; w->q.hint >= w->q.floor && b < 1000 && !a->word; b++) {
        i = b & 1 ? w->q.hint + 64 * (b + 1) : w->q.hint - 64 * b;
        if (i < w->q.floor || i >= 0x1C000)
            continue;
        D32(p, 0x130) = i << 2;
        v = D32(p, 0x134);
        if (v == (0x5A00A500u | (w->q.round & 0xFF) << 16))
            a->word = i;
    }
    for (b = w->q.hint ? 736 : 104; b < 736 && !a->word; b++) {     /* no idea: everywhere, some ms */
        D32(p, 0x130) = (0x5000 + 128 * b) << 2;
        for (i = 0; i < 128; i++) {
            v = D32(p, 0x134);
            if (v >> 16 == (0x5A00u | (w->q.round & 0xFF)) && (v & 0xFFF8) == 0xA500) {
                a->word = 0x5000 + 128 * b + i - 60 * (v & 7);
                break;
            }
        }
    }
    for (b = 104; w->q.round & 0x200 && b < 736; b++) {
        D32(p, 0x130) = (0x5000 + 128 * b) << 2;
        for (i = 0; i < 128; i++) {
            v = D32(p, 0x134);
            if (v >> 16 == (0x5A00u | (w->q.round & 0xFF)) && (v & 0xFF80) == 0xA500) {
                a->order[((v & 127) * 60 - i + 127) >> 7 & 63] = b;
                if (!(v & 127))
                    a->word = 0x5000 + 128 * b + i;
                break;
            }
        }
    }
    D32(p, 0x130) = port;
    LAP(1);
    irq_restore(s);
    clear(&c, sizeof(c));
    q->start = a->word;
    v = a->word + 60 * (w->q.total - 3) - 8;        /* the last frame is short; one word is written behind the end */
    if (w->q.op == 15)                              /* the first run, and only where it was expected; else not recorded at all */
        v = a->word == w->q.hint ? w->q.run[0].start + w->q.run[0].count : 0;
    if (v > 0x1BFF0)
        v = 0x1BFF0;
    q->count = v - q->start;
    q->flags = (q->flags & 3) | F_OVER | F_SEND;
    /* Below `floor` the buffers are not in order and some belong to the firmware: never record there. */
    x = w->q.op == 11 && w->q.hint == 1 && w->q.more;                /* only pass through, but pieces follow: they need the tap set up */
    if (x) {
        q->start = w->q.floor;
        q->count = 100;
    }
    if (w->q.floor >= 0x8400 && (x || (a->word >= w->q.floor && v > a->word + 2000))) {
        if (!x) {
            a->start = q->start;
            a->stop = v;
        }
        capture(wlc, q, &c, &w->q.g);
        a->capst = c.status;
        a->mhz = c.mhz;
    }
    if (a->stage == 2) {                            /* not recorded (not there, or capture() refused): the frames must leave all the same */
        if (w->q.op == 15) {                        /* 128 of them; for all it asked for there is no time, and the ring would be lost */
            w->q.op = 11;
            w->q.total = 128;
            w->q.more = 0;
        }
        stream(p, 0);
    }
    LAP(7);
    mac_enable(p);
    return;
out:
    D16(p, 0x40C) = 28;
    D16(p, 0x408) = fc;
    if (a->stage == 1)
        D32(p, 0x224) = w->ptr0;                    /* only short frames: the firmware may have them */
    irq_restore(s);
    mac_enable(p);
}

/* 0x719: key, op, want, wait_us. op 0: registers. op 1: exp1. Reply: key, status, then words. */
static __attribute__((noinline)) int dma_cmd(u32 wlc, u8 *arg, u32 len)
{
    struct phy ph;
    struct work *w = WORK;
    u32 i, k;

    if (len < sizeof(struct srep) || len < sizeof(struct sreq))
        return BCME_BUFTOOSHORT;
    copy((u8 *)&w->q, arg, sizeof(w->q));
    clear(&w->a, sizeof(w->a));
    w->now = w->gone = w->halt = 0;
    w->a.key = FPV_KEY;
    w->a.status = ST_BAD_ARG;
    i = 12288;
    if (w->q.op == 17 && w->q.g.n - 1u < 1800 && w->q.g.shift - 2u < 62 && w->q.g.q.timeout - 320u <= 180) {
        w->q.op = 15;
        i = 1 << 22;
        for (k = 0; k < 5 && k < w->q.more; k++)    /* the recorder writes wherever it is told */
            if (w->q.run[k].start - 0x8400 > 0x13C00 || w->q.run[k].count > 0x1C000 - w->q.run[k].start)
                i = 0;
    } else {                                        /* what op 15 always did */
        w->q.g.n = 0;
        w->q.g.step = 24;
        w->q.g.shift = 8 << 1;
        w->q.g.q.timeout = 250;                     /* and 200 words */
    }
    if (w->q.key == FPV_KEY && (w->q.op == 11 ? w->q.total <= 512 : w->q.op == 15 && w->q.total <= i && w->q.more - 1 < 5) && w->q.total >= 128 && !(w->q.total & 127) && !(w->q.host & 0xFFF) &&
        (w->a.status = phy_open(wlc, &ph)) == ST_OK) {
        if (ram_word(ph.hw, 0x144))
            w->a.status = ST_MAC_ERR;
        else
            piece(wlc, &ph);
    }
    if (w->q.key == FPV_KEY && (w->q.op == 12 || w->q.op == 13) && (w->a.status = phy_open(wlc, &ph)) == ST_OK) {
        i = w->q.op == 13;
        if (i != is_held(&ph, w) && (w->a.status = enter(&ph)) == ST_OK) {
            deaf(&ph, i);
            w->held = i ? HELD : 0;
            leave(&ph);
        }
        w->a.clean = deaf_count(&ph);
    }
    copy(arg, (u8 *)&w->a, sizeof(w->a));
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
