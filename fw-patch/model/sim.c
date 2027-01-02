/* sim.c: the real patched image (ARM code, unicorn) running commands 0x719 op 15 / 17 against a model of the chip's recorder, frame maker,
 * receive DMA and packet memory, with a host that reads behind the writer. Every recorded word carries the recorder's own sample clock,
 * so the host can tell for each sample whether it is the right one.
 * usage: sim IMAGE [key=value ...]; see `par` below. Exit 0: as expected. All times in the model are assumptions except where noted. */
#include <unicorn/unicorn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int64_t s64;
#define WLC 0x218000
#define BAND 0x219000
#define PI_ 0x212000
#define AC 0x213000
#define SH 0x215000
#define SHIM 0x216000
#define HW 0x217000
#define ARG 0x220001
#define D11 0x18001000
#define RING 0x232000
#define BUS 0xFF400000u
#define WORK 0x2110A0
#define REPLY (WORK + 1628)
#define LIVE (WORK + 1876)
#define STARTS (WORK + 1024 + 128)
#define KEY 0x35565046u
#define NB 32768
#define GARBAGE 0xDEADBEEFu
static struct { char *k; double v; } par[] = {
    {"op", 17}, {"total", 12288}, {"fs", 24.8}, {"limit_ms", 1000}, {"thr", 30}, {"batch", 8}, {"over", 1}, {"win", 400},
    {"make", 1.05}, {"send", 1.10},     /* us for 120 bytes; measured on the chip: 1.16 for both together, overlapped */
    {"rd", 50}, {"wr", 25}, {"blk", 4},       /* ns an access to the d11 core and a basic block of code take: chosen so that op 15 behaves as measured: least lead about 3000, gives up now and then at 23.8 MS/s */
    {"lat", .5},                        /* us from the recorder's bit to its first word */
    {"order", 0}, {"tsf", 1000000}, {"badrate", 0}, {"halt_at", 0}, {"slow_at", 0}, {"slow_for", 0}, {"slow_send", 3},
    {"late_at", 0}, {"late_for", 0}, {"host_us", 1000}, {"when", 0}, {"line", 0}, {"dead", 0}, {"host_off", 0}, {"more", -1}, {"expect", 0}, {"norec", 0}, {"map", 0}, {"dead_at", 0}, {"v0", 1000}, {"nr", 0}, {"gain", 0}, {"timeout", 0}, {"pass", 0}, {"miss", 0}, {"clean", 1}, {"stalls", -1}, {"why", -1}, {"lost", 0}, {"status", 0},
};
static double P(const char *k) { for (unsigned i = 0; i < sizeof par / sizeof *par; i++) if (!strcmp(par[i].k, k)) return par[i].v; abort(); }
static uc_engine *uc; static u64 T;             /* ns */
static u8 reg[0x1000]; static u16 phy[0x1000]; static u32 shm[0x10000]; static u32 pm[0x20000]; static u32 *host; static u8 *ram;
static u64 mmio, mhash = 14695981039346656037ull; static int faults;
#define R16(o) (*(u16 *)(reg + (o)))
#define R32(o) (*(u32 *)(reg + (o)))
#define RAM32(a) (*(u32 *)(ram + (a) - 0x180000))
static void fault(const char *s, double a, double b) { if (faults++ < 12) printf("MODEL FAULT at %.1f us: %s (%g, %g)\n", T / 1e3, s, a, b); }

/* ---- packet memory: buffers of 128 words in a fixed round ---- */
static int buf[1024], lap, runs[16][2], nruns;
static void order(int kind) {
    static const int o0[][2] = {{140, 735}, {104, 106}, {112, 117}, {0, 0}};       /* jumps, one run of 384 words */
    static const int o1[][2] = {{104, 707}, {0, 0}};                              /* one run, only the wrap */
    static const int o2[][2] = {{300, 735}, {104, 180}, {184, 186}, {190, 290}, {0, 0}};
    const int (*o)[2] = kind == 1 ? o1 : kind == 2 ? o2 : o0;
    for (nruns = lap = 0; o[nruns][0]; nruns++) { runs[nruns][0] = o[nruns][0]; runs[nruns][1] = o[nruns][1]; for (int b = o[nruns][0]; b <= o[nruns][1]; b++) buf[lap++] = b; }
}
static u32 where(u64 v) { v %= (u64)lap * 128; return 0x5000 + 128 * buf[v / 128] + v % 128; }

/* ---- the engines ---- */
struct fr { u64 v; int words; } q[256]; static u32 qh, qt;       /* frames made and waiting */
static u64 vmade; static int copying, clen; static u64 cstart, cend;
static int dwords; static u64 dend; static u32 dr; static struct fr df; static u64 busy_since;
static int ron; static u64 rt0, rn; static u32 rp, rstop; static double fs; static u64 rtick0;
static u64 sent, sentlong, lastwords; static u32 maxq, borrowed;
static double make_us, send_us; static int copies;
static u32 widx(void) { return ((R32(0x224) & 0x1FFF) - (RING & 0x1FFF)) >> 4 & 255; }
static void rec_to(u64 t) {
    if (!ron || t < rt0) return;
    u64 n = (u64)((t - rt0) * fs / 1e3);
    for (; rn < n && ron == 1; rn++) {
        u32 a = rp + rn;
        if (a < 0x8400 || a > 0x1BFFF) { fault("recorder outside the packet buffers", a, rn); ron = 2; break; }
        pm[a] = (u32)(rtick0 + rn);
        if (a == rstop) { rn++; ron = 2; }      /* one word is written behind the stop */
    }
}
static void dma_try(u64 t) {
    if (dwords || qh == qt || dr == widx() || P("dead") || (P("dead_at") && T / 1e3 > P("dead_at"))) return;
    df = q[qh++ & 255]; dwords = df.words; dend = t + (u64)(1e3 * send_us * (T / 1e3 > P("slow_at") && T / 1e3 < P("slow_at") + P("slow_for") ? P("slow_send") : 1) * (df.words == 30 ? 1 : df.words == 60 ? 1.95 : .3));
    if (P("op") != 11 && !P("pass") && R16(0x40C) != df.words * 4) fault("0x40C is not the length of the frame being sent", R16(0x40C), df.words);
    if (R16(0x40C) > (R32(0x220) >> 1 & 127)) fault("tail does not fit into the receive offset: the DMA hangs", R16(0x40C), R32(0x220) >> 1 & 127);
}
static void run(u64 t) {                        /* everything up to t, in order */
    for (;;) {
        u64 e = t; int w = 0;
        if (copying && cend <= e) e = cend, w = 1;
        if (dwords && dend <= e) e = dend, w = 2;
        rec_to(e);
        if (w == 1) {
            copying = 0; R16(0x410) = 0; struct fr f = {vmade, clen / 2}; vmade += f.words; copies++;
            for (int i = 0; i < f.words; i++) pm[where(f.v + i)] = i ? GARBAGE : (shm[0x1070] & 0xFFFF) | shm[0x1072] << 16;
            q[qt++ & 255] = f; if (qt - qh > maxq) maxq = qt - qh; if (qt - qh > 127) fault("more than 127 frames waiting", qt - qh, 0);
            dma_try(e);
        } else if (w == 2) {
            u32 *d = &RAM32(RING) + 4 * dr, a = d[2];
            if (d[3] == 0x80000000u && a - BUS < (4u << 20)) {
                if (d[1] != (P("op") == 11 || P("pass") ? 256 : 128) || (a & 127)) fault("odd host entry", d[1], a);
                for (int i = 0; i < df.words; i++) host[(a - BUS) / 4 + i] = pm[where(df.v + i)];
                sent++; sentlong += df.words == 30; lastwords = df.words;
            } else if (borrowed) fault("a frame went to a wrong address", a, d[3]);
            else if (df.words != 7) fault("a long frame went to the firmware", df.words, 0);
            dr = (dr + 2) & 255; dwords = 0; dma_try(e);
        } else break;
    }
}
static u32 cur(void) { if (!ron || T < rt0) return R16(0x556) | (R16(0x53A) & 15) << 16; u32 c = rp + rn; return c > rstop ? rstop : c; }

static void host_step(void);
static u64 next_host = ~0ull;
static void tick(int ns) { T += ns; run(T); if (T >= next_host) host_step(); }
static u64 rd(uc_engine *u, u64 o, unsigned n, void *x) {
    tick(P("rd")); mmio++; u64 v;
    u32 waiting = qt - qh, words = 0;
    switch (o) {
    case 0x180: R32(0x180) = (u32)((u64)P("tsf") + T / 1000); break;
    case 0x3FE: R16(0x3FE) = phy[R16(0x3FC) & 0xFFF]; break;
    case 0x134: R32(0x134) = pm[R32(0x130) >> 2 & 0x1FFFF]; R32(0x130) += 4; break;
    case 0x410: if (copying) { int l = (int)((cend - T) * clen / (cend - cstart)); R16(0x410) = l < 1 ? 1 : l; } break;
    case 0x420: R16(0x420) = waiting; break;
    case 0x424: for (u32 i = qh; i != qt; i++) words += q[i & 255].words; R16(0x424) = words; break;
    case 0x230: R32(0x230) = (dwords ? 1u : 2u) << 28 | ((RING & 0x1FFF) + ((dr + 255 & 255) << 4)); break;
    case 0x234: R32(0x234) = (RING & 0x1FFF) + (dr << 4); break;
    case 0x556: R16(0x556) = cur(); break;
    case 0x53A: R16(0x53A) = (R16(0x53A) & ~15) | cur() >> 16; break;
    }
    v = n == 4 ? R32(o) : n == 2 ? R16(o) : reg[o];
    mhash = (mhash ^ (o << 32 | v)) * 1099511628211ull;
    return v;
}
static void maybe_copy(void) {
    if (copying || (R16(0x408) & 3) != 3 || !R16(0x410)) return;
    copying = 1; clen = R16(0x410); cstart = T; cend = T + (u64)(1e3 * make_us * (clen >= 60 ? 1 : .3));
    if (R16(0x40C) != clen * 2) fault("0x40C is not the length of the frame being made", R16(0x40C), clen * 2);
}
static void wr(uc_engine *u, u64 o, unsigned n, u64 v, void *x) {
    tick(P("wr")); mmio++; mhash = (mhash ^ (1ull << 63 | o << 32 | (u32)v)) * 1099511628211ull;
    int moving = dwords || copying || (qh != qt && dr != widx());
    if (o == 0x3FC && n == 4) { phy[v & 0xFFF] = v >> 16; R32(o) = v; return; }
    if (o == 0x3FE) { phy[R16(0x3FC) & 0xFFF] = v; return; }
    if (o == 0x410 && copying) fault("a copy was started while one runs", v, 0);
    if (o == 0x40C && v != R16(o) && moving) fault("0x40C changed while the DMA moves", v, qt - qh);
    if (o == 0x220 && (u32)v != R32(o) && moving) fault("0x220 changed while the DMA moves", v, qt - qh);
    if (o == 0x408 && !(v & 1) && copying) fault("the copy was switched off half way", v, 0);
    u32 was = R16(0x492);
    if (n == 4) R32(o) = v; else if (n == 2) R16(o) = v; else reg[o] = v;
    if (o == 0x410 || o == 0x408) maybe_copy();
    if (o == 0x224) dma_try(T);
    if (o == 0x492 && ((was ^ v) & 0x30)) {
        if ((v & 0x30) == 0x30 && !P("norec")) { ron = 1; rn = 0; rp = R16(0x552) | (R16(0x538) & 15) << 16; rstop = R16(0x554) | (R16(0x538) >> 4 & 15) << 16; rt0 = T + (u64)(1e3 * P("lat"));
            rtick0 = (u64)(rt0 * fs / 1e3); if (rstop <= rp) fault("the recorder's stop is not behind its start", rp, rstop); }
        else if ((v & 0x30) == 0x30) { R16(0x556) = R16(0x552); R16(0x53A) = (R16(0x53A) & ~15) | (R16(0x538) & 15); }      /* norec: it shows its start and stays there */
        else { u32 c = cur(); ron = 0; R16(0x556) = c; R16(0x53A) = (R16(0x53A) & ~15) | c >> 16; }
    }
}
static u32 rg(int i) { u32 v; uc_reg_read(uc, UC_ARM_REG_R0 + i, &v); return v; }
static void rom(uc_engine *u, u64 a, u32 n, void *x) {
    u32 z = 0; if (a >= 0x100000) return;
    switch (a) {
    case 0x2F64: z = rg(0); memset(ram + z - 0x180000, rg(1), rg(2)); break;
    case 0x8710: tick(1000 * rg(0)); break;
    case 0x45014: { u32 m = rg(1), v = rg(2); R32(0x120) = (R32(0x120) & ~m) | (v & m); if (m & 1) R32(0x128) = !(v & 1); break; }
    case 0x467AC: case 0x46790: case 0x45200: break;
    case 0x4641C: shm[rg(1) & 0xFFFF] = rg(2); break;
    case 0x45D6C: z = pm[R32(0x130) >> 2 & 0x1FFFF]; R32(0x130) += 4; break;
    default: printf("unmodelled ROM call %#x\n", (u32)a); exit(9);
    }
    uc_reg_write(u, UC_ARM_REG_R0, &z);
}
static void blk(uc_engine *u, u64 a, u32 n, void *x) { T += (u64)P("blk"); }

/* ---- the host: as tools/e40.py reads ---- */
static struct { u32 first, stop, tsf; } st[1 << 20]; static u32 nst, hlast; static u64 hpos, lostf, good, badw, hmaxback; static int hon, missed; static u32 tail[2];
static struct { u64 f; u32 w[2]; } bad1; static u64 checked_to; static u32 prevtick; static int haveprev; static u32 seg; static u64 breaks;
static void take_starts(void) {
    u32 n = RAM32(REPLY + 4 * 21);
    if (n - nst > 16) { missed += n - nst - 16; for (; nst < n - 16; nst++) st[nst].first = ~0u; }
    for (; nst < n; nst++) { u32 *e = &RAM32(STARTS) + 3 * (nst & 15); st[nst].first = e[0]; st[nst].stop = e[1]; st[nst].tsf = e[2]; 
        if (nst && st[nst - 1].first != ~0u && (e[1] <= st[nst - 1].first || e[1] > e[0] + (RAM32(REPLY + 40) ? 3 : 0) || (int)(e[0] - e[1]) > (P("line") ? 4500 : RAM32(REPLY + 40) ? 120 : 17))) fault("a start's note makes no sense: stopped at, goes on at", e[1], e[0]); }      /* the last 16 words of the packet memory are never used */
}
/* Sample by sample: is it the next one of the recorder's clock, and may there be a break here? */
static void check(u64 f, const u32 *w, u32 valid) {
    for (int i = 0; i < 30; i++) {
        u64 s = 30 * (f - 2) + i; if (s >= valid) return;
        while (seg + 1 < nst && s >= st[seg + 1].first) {
            seg++; haveprev = 0; breaks++;
            double t = (u32)(st[seg].tsf - (u32)(u64)P("tsf")), x = w[i] / fs;      /* only 32 bits of the tick are there */
            double d = fmod(x - t, 4294967296.0 / fs); if (fabs(d) > 2.5 && fabs(fabs(d) - 4294967296.0 / fs) > 2.5) { if (badw++ < 5) printf("  start %u at sample %llu: tick says %.1f us, timer %.1f\n", seg, (unsigned long long)s, x, t); }
        }
        if (seg + 1 < nst && s + 3 >= st[seg + 1].stop) { haveprev = 0; continue; }       /* between a stop and the next start; after a stall the stop is rounded up to 4 */
        if (haveprev && w[i] != prevtick + 1) { if (badw++ < 5) printf("  sample %llu (frame %llu): tick %x after %x, segment %u %u-%u\n", (unsigned long long)s, (unsigned long long)f, w[i], prevtick, seg, st[seg].first, seg + 1 < nst ? st[seg + 1].stop : 0); } else good++;
        prevtick = w[i]; haveprev = 1;
    }
}
static u32 Hoff; static u64 hold_till;
static void host_step(void) {
    next_host = T + (u64)(1e3 * P("host_us"));
    if (!hon || RAM32(REPLY + 8) != 4 || !RAM32(REPLY + 4 * 26)) return;
    double us = T / 1e3; if (P("halt_at") && us > P("halt_at")) RAM32(LIVE + 8) = 1;
    if (P("late_at") && us > P("late_at") && us < P("late_at") + P("late_for")) return;
    take_starts(); u32 now = RAM32(LIVE), gone = RAM32(LIVE + 4);
    if (gone < 2) return;
    u64 to = gone - 1 > hpos ? gone - 1 : hpos;
    if (gone - hpos > hmaxback) hmaxback = gone - hpos;
    if (gone - hpos > NB - 256) { u64 n = gone - NB / 2; lostf += n - hpos; hpos = n; haveprev = 0; while (seg + 1 < nst && 30 * (hpos - 2) >= st[seg + 1].first) seg++; }
    for (; hpos < to; hpos++) { if (hpos < 2) continue; check(hpos, host + Hoff + 32 * (hpos % NB), now > 3 ? now - 3 : 0); }
}
static void w32(u32 a, u32 v) { RAM32(a) = v; }
static int call(u32 fn, u32 a, u32 b, u32 c, u32 d) {
    u32 sp = 0x23E000, lr = 0x300001, r[4] = {a, b, c, d}; for (int i = 0; i < 4; i++) uc_reg_write(uc, UC_ARM_REG_R0 + i, &r[i]);
    uc_reg_write(uc, UC_ARM_REG_SP, &sp); uc_reg_write(uc, UC_ARM_REG_LR, &lr); w32(sp, 0x5555);
    uc_err e = uc_emu_start(uc, fn | 1, 0x300000, 0, 0); u32 pc; uc_reg_read(uc, UC_ARM_REG_PC, &pc);
    if (e || pc != 0x300000) { printf("emulator: %s at %#x\n", uc_strerror(e), pc); exit(9); }
    return rg(0);
}
int main(int ac, char **av) {
    for (int i = 2; i < ac; i++) { char *e = strchr(av[i], '='); unsigned k; if (!e) return 9; *e = 0; for (k = 0; k < sizeof par / sizeof *par; k++) if (!strcmp(par[k].k, av[i])) { par[k].v = atof(e + 1); break; } if (k == sizeof par / sizeof *par) { printf("no parameter %s\n", av[i]); return 9; } }
    fs = P("badrate") ? 40 : P("fs"); make_us = P("make"); send_us = P("send"); order(P("order"));
    uc_open(UC_ARCH_ARM, UC_MODE_THUMB, &uc); uc_ctl_set_cpu_model(uc, UC_CPU_ARM_CORTEX_R5);
    ram = aligned_alloc(4096, 0xC1000); memset(ram, 0, 0xC1000); uc_mem_map_ptr(uc, 0x180000, 0xC0000, UC_PROT_ALL, ram); uc_mem_map(uc, 0x300000, 0x1000, UC_PROT_ALL);
    u8 *ro = aligned_alloc(4096, 0x100000); for (int i = 0; i < 0x80000; i++) ((u16 *)ro)[i] = 0x4770; uc_mem_map_ptr(uc, 0, 0x100000, UC_PROT_ALL, ro);
    uc_mmio_map(uc, D11, 0x1000, rd, 0, wr, 0); host = malloc(4 << 20); for (int i = 0; i < 1 << 20; i++) host[i] = 0xEEEEEEEE;
    FILE *f = fopen(av[1], "rb"); size_t nimg = fread(ram, 1, 0xC0000, f); fclose(f);
    for (u32 o = 0x8E7E0; o + 4 < nimg; o += 2) { u16 *h = (u16 *)(ram + o); if (h[0] == 0xEE19 && (h[1] & 0xFFF) == 0xF1D) { h[1] = (h[1] >> 12) << 8; h[0] = 0xF240; } }     /* the cycle counter reads 0 */
    *(u32 *)(ram + 0x1C8DEE - 0x180000) = 0x47702000;
    uc_hook h1, h2; uc_hook_add(uc, &h1, UC_HOOK_CODE, rom, 0, 0, 0xFFFFF); if (P("blk")) uc_hook_add(uc, &h2, UC_HOOK_BLOCK, blk, 0, 0x180000, 0x240000);
    static const u32 w[][2] = {{WLC + 0x20, BAND}, {BAND + 0x10, PI_}, {PI_ + 0xE4, AC}, {PI_ + 0xEC, D11}, {PI_ + 0x38, SH}, {SH + 0x10, SHIM}, {SH + 0x1C, 0x101}, {SHIM, HW}, {HW + 0x88, D11}, {HW, WLC},
        {PI_ + 0xF8, 0xD09D0000}, {PI_ + 0xFC, 0x10000000}, {AC + 0x204, 0x111}, {AC + 0x208, 0x222}, {AC + 0x20C, 0x333}, {AC + 0xBE4, 0x77}, {AC + 0xC80, 0x016A0000}, {AC + 0xC84, 0x554}};
    /* The image's own heap start lies at 0x211800: these made-up structures are in the heap, the work area below it is free. */
    for (unsigned i = 0; i < sizeof w / sizeof *w; i++) w32(w[i][0], w[i][1]);
    for (int i = 0; i < 0x1000; i++) phy[i] = i * 0x9E37 ^ 0x55AA;
    phy[0x19F] = 0x60; phy[0x467] = 0x2000; phy[0x474] = 0x18; phy[0x178] = 0x80; phy[0x140] = 0xDF6; phy[0x339] = 0x77; phy[0x6D4] = 0x123; phy[0x8D4] = 0x456; phy[0x19E] = 4; phy[0x6DC] = 0x16A; phy[0x6DD] = 0x554;
    phy[0x199] = 0x87; phy[0x19B] = 0x81; phy[0x19A] = 0xAAAB;
    R32(0x130) = 0x14040; R32(0x120) = 0x04020401; R32(0x15C) = 0xB0018705; R16(0x492) = 2; R16(0x538) = 0x21; R16(0x552) = 0x1234; R16(0x554) = 0x2345;
    R32(0x220) = 0x00040A51 & ~0x800; R32(0x228) = RING; dr = 38; R32(0x224) = 0xABC000 | (RING & 0x1FFF) | 30 << 4; R16(0x40C) = 0x14; R16(0x408) = 0; R32(0x1E0) = 0x30000;
    if ((R32(0x220) & 0x2FF) != 0x251) return 9;
    for (int k = 0; k < 256; k++) { u32 *d = &RAM32(RING) + 4 * k; int posted = ((k - 38) & 255) < ((30 - 38) & 255); u32 a = posted ? 0x225000 + 64 * k : 0; d[0] = k == 255 ? 1u << 28 : 0; d[1] = !a ? 0 : k & 1 ? 0x778 : 0x88; d[2] = a; d[3] = a && (k & 1) ? 0x80000000 : 0; }
    u32 cpsr = 0x1F; uc_reg_write(uc, UC_ARM_REG_CPSR, &cpsr);
    call(0x1BD108, PI_, 1, 0, 0); call(0x1BD108, PI_, 0, 0, 0); call(0x1BAF40, PI_, 0, 0, 0); call(0x1BD108, PI_, 1, 0, 0);        /* quiet, as op 13 leaves it */
    u32 *ring0 = malloc(4096); memcpy(ring0, &RAM32(RING), 4096); u16 phy0[0x1000]; memcpy(phy0, phy, sizeof phy); u8 reg0[0x1000]; memcpy(reg0, reg, sizeof reg); u8 *structs = malloc(0x8000); memcpy(structs, ram + PI_ - 0x180000, 0x8000);

    /* the request, as e32.py / e40.py build it */
    vmade = P("v0"); u32 w0 = where(vmade + 35 + 7 + 7); int k = 0; for (int i = 0; i < nruns; i++) if (w0 >= 0x5000u + 128 * runs[i][0] && w0 < 0x5000u + 128 * (runs[i][1] + 1)) k = i;
    /* 2 frames go out, 2 are held: frames 0 and 1; frame 2 is the first long one */
    vmade = P("v0") + 7; w0 = where(vmade + 7 * 4);
    struct { u32 a[8]; u32 k2, start, count; u16 timeout, core, r19f, r467, r474, r178, flags; u8 gains[14]; u32 rstart; u16 n; u8 step, shift; u32 when; u8 cap, at, slow, limit; u32 more, run[12]; } __attribute__((packed)) rq;
    memset(&rq, 0, sizeof rq); int op = P("op"); u32 total = P("total"); Hoff = 0;
    rq.a[0] = rq.k2 = KEY; rq.a[1] = op; rq.a[2] = total; rq.a[3] = BUS + (u32)P("host_off"); rq.a[4] = w0 + (u32)P("miss"); rq.a[5] = 77 | 1 << 24 | 10 << 16; rq.a[7] = 0x8400;
    if (P("when")) rq.a[6] = (u32)(u64)(P("tsf") + P("when"));
    rq.timeout = 400; rq.r19f = 0x40; rq.r467 = 1; rq.flags = 1; rq.step = 3; rq.shift = 4; rq.cap = 1; rq.slow = 4; rq.limit = 78; rq.more = P("more") >= 0 ? P("more") : nruns; rq.rstart = 48 | 15 << 8 | 15 << 16;
    for (int i = 0; i < nruns; i++) { rq.run[2 * i] = 0x5000 + 128 * runs[(k + i) % nruns][0]; rq.run[2 * i + 1] = 128 * (runs[(k + i) % nruns][1] - runs[(k + i) % nruns][0] + 1); }
    if (P("line")) { rq.run[10] = (u32)(u64)P("tsf") + 17; rq.run[11] = 512u << 17 | (u32)lround(63.5556 * 1024); rq.when = 1024 / fs * 65536; rq.rstart = fs * 1024; }
    if (op == 11) {                             /* pieces that follow, as Chip::stream asks for them */
        memset(rq.run, 0, 48); rq.a[5] = 77 | (P("map") ? 0x200 : 0); if (P("map")) rq.a[4] = 1; rq.more = P("more") > 0 ? P("more") : 0; u64 v = vmade + 28 + 60 * (total - 3) + 7;
        for (u32 i = 0; i < rq.more; i++) { rq.run[4 * i] = where(v); rq.run[4 * i + 1] = 9000; rq.run[4 * i + 3] = BUS + (i + 1) * (128 << 10); v += 60 * 253 + 7 + 60 * 2; }
    }
    if (P("nr") == 1) { for (int i = 0; i < nruns; i++) if (rq.run[2 * i] + rq.run[2 * i + 1] == 0x1C000) rq.run[2 * i + 1] += 128; }      /* an unseen buffer after the last, filled in as 736 */
    if (P("nr") == 2) rq.run[2 * nruns - 2] = 0x8380;       /* below the packet buffers */
    if (P("gain")) { rq.flags = 2; rq.gains[3] = P("gain"); }
    if (op == 17) { rq.n = P("limit_ms"); rq.step = P("thr"); rq.shift = (u8)((int)P("batch") << 1 | (int)P("over")); rq.timeout = P("win"); }
    if (P("timeout")) rq.timeout = P("timeout") < 0 ? 0 : P("timeout");
    memcpy(ram + ARG - 0x180000, &rq, 140); memset(ram + ARG - 0x180000 + 140, 0x5C, 116);
    hon = op == 17; Hoff = (u32)P("host_off") / 4; hpos = 2; next_host = T + 1000000; RAM32(LIVE + 8) = 1;       /* an old stop flag must not matter */
    u64 t0 = T, m0 = mmio; borrowed = 0; mhash = 1469598103934665603ull;
    /* the ring counts as borrowed once its first entry has changed */
    extern void borrow_hook(uc_engine *, uc_mem_type, u64, int, s64, void *); uc_hook h3; uc_hook_add(uc, &h3, UC_HOOK_MEM_WRITE, borrow_hook, 0, RING + 8, RING + 11);
    int ret = call(0x20E7E0, WLC, 0x719, ARG, 256); tick(3000);
    u32 *a = (u32 *)(ram + REPLY - 0x180000), v[59]; memcpy(v, a, sizeof v); u32 *ev = v + 27;
    for (int i = 0; i < 59; i++) { u32 x; memcpy(&x, ram + ARG - 0x180000 + 4 * i, 4); if (x != v[i]) fault("reply differs from the work area", i, x); }
    u32 frames = ev[31] ? ev[31] : total, rec = v[6]; int bad = 0;
    printf("ret %d status %u stage %u clean %u | made %u sent %u of %u, recorded %u, stalls %u, least lead %d, starts %u, gave up %u why %u capst %x | model: to host %llu, most waiting %u, %.1f ms, %.2f M accesses\n",
           ret, v[1], v[2], v[3], v[8], v[9], frames, rec, v[10], (int)v[11], v[21], ev[31], ev[30], v[24], (unsigned long long)sent, maxq, (T - t0) / 1e6, (mmio - m0) / 1e6);
    if (P("pass") && (v[21] || rec || v[8] != 128)) printf("something was recorded\n"), bad = 1;
    if (op == 17 && v[2] == 4 && !P("pass")) {                                  /* the rest, now that it is over */
        int late = T / 1e3 < P("late_at") + P("late_for"); if (late) par[0].v = par[0].v; take_starts();
        u32 end = frames - 1; if (end - hpos > NB - 256) { lostf += end - NB + 1 - hpos; hpos = end - NB + 1; haveprev = 0; while (seg + 1 < nst && 30 * (hpos - 2) >= st[seg + 1].first) seg++; }
        if (v[3]) for (; hpos < end; hpos++) check(hpos, host + Hoff + 32 * (hpos % NB), ev[31] ? (rec > 3 ? rec - 3 : 0) : rec);      /* stopped in a stall: rounded up */
        printf("host: %llu samples right, %llu wrong, %llu breaks, %llu frames lost (late), furthest behind %llu, starts missed %d; %.4f of the time recorded\n", (unsigned long long)good, (unsigned long long)badw, (unsigned long long)breaks, (unsigned long long)lostf, (unsigned long long)hmaxback, missed, (double)rec / fs * 1e3 / (T - t0));
        bad |= badw != 0 || (good < 1000 && total > 200 && P("why") < 0);
        if (RAM32(LIVE) != rec && !ev[31]) fault("live word is not the end", RAM32(LIVE), rec);
    }
    /* op 15 keeps everything in place: one pass over the memory */
    if (op == 15 && v[2] == 4 && v[3] && rec <= 30 * total) { u32 n = v[21] < 14 ? v[21] : 14; u64 ok = 0, wrong = 0; for (u32 i = 0; i < n; i++) { u32 b = ev[i] >> 15 << 2, e = i + 1 < n ? ev[14 + i] : v[21] > 14 ? ev[14 + i] : rec; for (u32 s = b + 1; s + 3 < e; s++) { u32 x = host[32 * (2 + s / 30) + s % 30], y = host[32 * (2 + (s - 1) / 30) + (s - 1) % 30]; if (x == y + 1) ok++; else wrong++; } } printf("host: %llu right %llu wrong\n", (unsigned long long)ok, (unsigned long long)wrong); bad |= wrong != 0; }
    if (v[2] >= 3 && v[3]) { if (sent != (P("pass") ? 128 : frames)) fault("not every frame came", sent, frames); if (lastwords != 7) fault("the last frame was not short", lastwords, 0); }
    /* everything as before? */
    if (v[2] >= 2 && memcmp(ring0, &RAM32(RING), 4096)) { int i; for (i = 0; i < 1024 && ring0[i] == (&RAM32(RING))[i]; i++) ; fault("the ring was not given back as it was", i, (&RAM32(RING))[i]); }
    if (qh != qt || dwords || copying) fault("frames left behind", qt - qh, 0);
    for (int i = 0; i < 0x1000; i++) if (phy[i] != phy0[i]) fault("phy register changed", i, phy[i]);
    static const int keep[] = {0x220, 0x224, 0x228, 0x408, 0x492, 0x538, 0x552, 0x554, 0x120, 0x130}; for (int i = 0; i < 10; i++) if (R16(keep[i]) != *(u16 *)(reg0 + keep[i]) || (keep[i] < 0x400 && R32(keep[i]) != *(u32 *)(reg0 + keep[i]))) fault("d11 register changed", keep[i], R32(keep[i] & ~3));
    if (memcmp(structs, ram + PI_ - 0x180000, 0x134) || memcmp(structs + 0x138, ram + PI_ - 0x180000 + 0x138, 0x8000 - 0x138)) fault("firmware structures changed", 0, 0);
    uc_reg_read(uc, UC_ARM_REG_CPSR, &cpsr); if (cpsr & 0xC0) fault("interrupts left off", cpsr, 0); if (ron) fault("the recorder still runs", ron, 0);
    u64 hh = 14695981039346656037ull; for (int i = 0; i < 1 << 20; i++) hh = (hh ^ host[i]) * 1099511628211ull; u64 rh = 14695981039346656037ull; for (int i = 0; i < 256; i++) rh = (rh ^ ram[ARG - 0x180000 + i]) * 1099511628211ull;
    printf("hash: accesses %016llx reply %016llx host memory %016llx\n", (unsigned long long)mhash, (unsigned long long)rh, (unsigned long long)hh);
    /* what the caller says must come out */
    if (v[1] != P("status") || (v[1] == 0 && v[3] != P("clean"))) printf("status or clean not as expected\n"), bad = 1;
    if (P("stalls") == 0 && v[10]) printf("stalls\n"), bad = 1;
    if (P("stalls") > 0 && v[10] < P("stalls")) printf("too few stalls\n"), bad = 1;
    if (P("why") >= 0 && (!ev[31] || ev[30] != P("why"))) printf("not given up for that reason\n"), bad = 1;
    if (P("why") < 0 && ev[31]) printf("given up\n"), bad = 1;
    if (!P("lost") != !lostf) printf("lost frames not as expected\n"), bad = 1;
    if (!P("clean") && ron == 0 && faults) printf("(faults expected here: the DMA is dead)\n"), faults = 0;
    printf("%s, %d model faults\n", bad || faults ? "BAD" : "ok", faults);
    return (bad || faults) != (int)P("expect");
}
void borrow_hook(uc_engine *u, uc_mem_type t, u64 a, int n, s64 v, void *x) { if (v >= WORK && v < 0x211800) borrowed = 1; else borrowed = 0; }
