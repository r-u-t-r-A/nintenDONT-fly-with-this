# 9. Faster readout: what the firmware shows (BCM4356 A3, 7.35.252.108)

Static analysis, 2026-12-30. Nothing in this note has run on the Switch. The code fragments compile (cortex-r4, `-Wall -Wextra -Werror`) but were not run or emulated.
**Proven** = read directly from code, or measured earlier. **Inferred** = my conclusion. **Unknown** = only hardware can tell.
"MFG43455" is the Pi-family test firmware in `refs/nexmon`; it has the full, labelled capture routine.

## Summary

| # | Idea | Gain on port reads | Confidence | Needs |
| --- | --- | --- | --- | --- |
| A | Slow the receive resampler: phy 0x199/0x19A/0x19B | 1.5x or 2x fewer words | **about 75%** | small patch |
| B | Other tap or decimation bits in phy 0x467 | 2x, perhaps 4x | about 50% | **nothing: the phase 5 image and tool can do it now** |
| C | Record one half while reading the other | 1.33x at 20 MS/s, 1.67x at 10 MS/s | about 75% | small patch |
| D | Endless ring: d11 0x492 bit 4 without bit 5 | same as C | about 80% that it wraps | small patch |
| E | Faster reads through the port | probably none | 10% | small patch, to learn why |
| F | DMA out of sample memory | large if it exists | below 10% | a read-only memory dump first |

Do B first because it costs minutes, then A. A and B can add up. C comes after either works.

Ceilings from port time alone (150 ns/word, NTSC frame 33.4 ms, perfect timing, no request overhead):

| Capture rate | Record, then read | With C |
| --- | --- | --- |
| 40 MS/s (now) | 4.3 pictures/s | 5 |
| 26.7 MS/s | 6 | 7.5 |
| 20 MS/s | 7.5 | 10 |
| 10 MS/s (soft picture, expect clicks) | 12 | 20 |

Phase 6 with `step = 2` still spends 150 ns on each skipped word. With A or B use `step = 1`: that is where the time is saved.

## 1. Fewer words

### A. The receive resampler ("farrow")

Proven:

- `0x1B7344(pi, chanspec)` computes a ratio from the channel and writes it: 0x19A = low 16 bits of the fraction, 0x19B = high 8 bits,
  0x19C = 0xF00 or 0x10E0, 0x199 = whole part in bits 8:7 plus fixed low bits (0x1B7516-0x1B753A). Its only caller, 0x1B77C4, belongs to channel setup.
- I ran this routine in an emulator with modelled ROM maths. The ratio equals (converter clock / 160 MHz):

| Centre | 0x199 | 0x19B | 0x19A | Ratio | Converter clock |
| --- | --- | --- | --- | --- | --- |
| 5745 | 0x87 | 0x54 | 0x71C7 | 1.3299 | 212.8 MHz |
| 5785 | 0x87 | 0x81 | 0xAAAB | 1.5065 | 241.0 MHz |
| 5825 | 0x87 | 0x84 | 0x5555 | 1.5169 | 242.7 MHz |

- MFG43455 has the same formula at 0x1C44DC-0x1C45A0 and writes phy 0x1A6/0x1A7. Those are the registers pi5-wifi-sdr changes to slow its capture.
  Its normal value 0x1CE38E3 is 1.80556, exactly what the formula gives for 5200 MHz. Its slow value 0x2B55554 is 1.5 times that and gave
  13.33 instead of 20 MS/s. **So the "0x1A6/0x1A7" of the Pi are 0x199-0x19B on the A3.** The A3 code never touches 0x1A6/0x1A7: do not write those.

Inferred: a ratio 1.5x or 2x larger gives 26.7 or 20 MS/s at our working tap 0x40. It must stay below 4. Twice the value fits on all our channels (3.03 at 5825).
No clock changes; this is a digital interpolation step. The Pi proved only 1.5x, so try that first.

Unknown: whether the filters after the resampler narrow in proportion. In our own captures the noise falls slowly from about +-9.5 MHz (looks analog) and
steeply near +-18 MHz (looks digital). At 2x that second edge would move to about +-9 MHz: acceptable, and it would suppress aliases.

```c
/* ---- A: receive resampler ratio, 2.24 fixed point ---- */
static u32 ratio_get(struct phy *p)
{
    return (phy_rd(p, 0x199) >> 7 & 3) << 24 | (phy_rd(p, 0x19B) & 0xFF) << 16 | phy_rd(p, 0x19A);
}
static void ratio_set(struct phy *p, u32 r)     /* same order as 0x1B7516-0x1B753A */
{
    phy_wr(p, 0x19A, r & 0xFFFF);
    phy_wr(p, 0x19B, r >> 16 & 0xFF);
    phy_wr(p, 0x199, (phy_rd(p, 0x199) & ~0x180u) | (r >> 24 & 3) << 7);
}
u32 slower(struct phy *p, u32 half_steps, u32 *old)     /* 2 = as now, 3 = 1.5x, 4 = 2x slower */
{
    u32 r = *old = ratio_get(p), n = (r >> 1) * half_steps;
    if (half_steps < 2 || half_steps > 4 || r < 0x1000000 || n >= 0x4000000)
        return ST_BAD_ARG;                      /* would not fit in 2.24 bits */
    ratio_set(p, n);
    return ratio_get(p) == n ? ST_OK : ST_NOT_RESTORED;
}

```

Use in `capture()`: call `slower()` after `deaf(p, 1)` and the gain code, before the tap registers. On undo call `ratio_set(p, old)` before `deaf(p, 0)`
and `reset_cca(p)`. Undo also when `slower()` returns `ST_NOT_RESTORED`. Add 0x199, 0x19A and 0x19B to the before/after table.

| | |
| --- | --- |
| Expected | 20,000 words take 500 us (as now), 750 us (`half_steps` 3), 1000 us (4). Set the timeout to 400 or more |
| Success | That time by the d11 timer, a line period of 1271 samples at 20 MS/s (NTSC), and no change in signal quality |
| No change in time | Repeat the firmware's last step after the write: read phy 0x601, write the value to 0x1601 (0x1B77D8-0x1B77EC), then `reset_cca(p)` |
| Risk | Low. Wifi cannot receive while the ratio is wrong. Changing channel rewrites it; reloading the firmware also does |

### B. Phy 0x467: source, one-antenna and decimation bits

Proven for MFG43455 (0x1CF1C4 onward, rate table 0x1BFAE0). Names in brackets are from memory, not from the image:

| Bits of 0x467 | Meaning there |
| --- | --- |
| 0 | enable |
| 6:2 | source: 0 = the tap chosen by 0x19F; 5 = (after IQ correction); 6 = (after DC filter); 7 = (after receive filter) |
| 9 | halve the rate; set for 80 MHz channels only. The rate table halves with it (inferred meaning) |
| 13, 15:14 | store one antenna only, and which |

With source 5, 6 or 7 and bit 13, that chip stores 20 words/us on a 20 MHz channel, half of our tap. This is the path the Pi project uses.

Unknown: whether the 4356 has these bits. Its own code uses only bit 0 (0x1C28F2). The register addresses 0x467, 0x474 and 0x19F are shared,
but the phy revisions differ (17 on a 4356 A2, 20 on the 43455).

Run now, no new firmware (core 0; for core 1 add `--core 1` and 0x4000 to every value with 0x2000 set):

```
sudo python3 fpv_ioctl.py -I wlp1s0 capture t.u32 --lock-gain --burst --timeout 400 --r19f 0x40 --r467 0x201
```

| Order | --r19f | --r467 | Hoped for |
| --- | --- | --- | --- |
| 1 | 0x40 | 0x0201 | our tap at half rate: 20 MS/s |
| 2 | 0 | 0x201D | after the receive filter, one antenna: 20 MS/s |
| 3 | 0 | 0x2015 | after IQ correction: 20 MS/s. May also lack the notch at the channel centre, if that notch is digital |
| 4 | 0 | 0x2019 | after the DC filter: 20 MS/s |
| 5 | 0 | 0x221D | number 2 at half rate: 10 MS/s |
| 6 | 0 | 0x001D | only if 2 fails, to see what the source alone gives: several words per sample are likely |

- Read `us` and `snapshot` in the .json. 20,000 words should take about 1000 us (2000 us for number 5) instead of 511.
- `snapshot["phy 467"][1]` is the value read back. Bits that read back as 0 probably do not exist.
- Judge the data too: constant amplitude with the VTX on, about 18 MHz of noise with it off. A slower clock with repeated samples is a failure.
- Halving by bit 9 may simply drop samples. Noise from 10-12 MHz then folds onto the band edge, 9-13 dB down in our captures.
- Risk: low. A setting that produces nothing ends as a timeout and is undone.

### No evidence for

- A packed format (two samples per word). None of the 18 modes in MFG43455 is described that way, and 0x178 and 0x474 only control the FFT path on the A3
  (bit 0 enable, 0x474 bits 2:1 antenna, 4:3 bandwidth). MFG43455 also sets 0x474 bit 5 with our tap; purpose unknown.
- Bits 6:4 of 0x19F at 0, 0x10, 0x20 and 0x30 select sources that run from the converter clock in MFG43455, so expect more words, not fewer.

## 2. Reading the port faster

| Idea | Finding | Verdict |
| --- | --- | --- |
| Memory type | **Proven:** the boot code sets two regions (0x182D70, table at 0x182DC0): everything = shareable device, first 256 MB = normal. So d11 is device memory, already better than strongly ordered. Normal memory would allow speculative reads, and each one would advance the port | Do not change |
| LDM / 64-bit reads | Only 0x134 returns data; 0x138 and 0x13C are unused in every header here. A wider read hits other registers | No gain |
| 0x380-0x38C | Needs an address write per 64 bits. A write plus a read costs 312 ns, so two words would cost the same as now | No gain even if it works |
| 0x560/0x562 (template data, 16-bit) | Half a word per access | Slower |
| CPU clock | 241 MHz measured. RAM code reads PLL settings (0x1898EA) but has no routine that raises the CPU or bus clock | Nothing to use |

**Not recommended:** changing the chip's PLL settings (`pll%d` entries exist among the firmware's strings). It would go beyond the values this firmware uses.

150 ns is 36 CPU cycles. A write costs about the same as a read, so I infer the bus crossing dominates, not the memory. This test checks that and whether
the d11 core lacks its fast clock. Bit 1 of 0x1E0 requests the already configured fast clock; the RAM code sets it on the PCIe core (0x1862FC), and on d11 only 0x300 (0x1A863E).

```c
/* ---- D: where do the 150 ns go? ---- */
struct lat { u32 clk, ticks[8]; };
void latency(struct phy *p, struct lat *a)
{
    v32 *src[4] = { &D32(p, 0x134), &D32(p, 0x180), &D32(p, 0x120), (v32 *)0x18000000 };
    u32 k, i, s, t, port, clk;

    phyreg_enter(p);
    s = irq_off();
    port = D32(p, 0x130);
    a->clk = clk = D32(p, 0x1E0);
    for (k = 0; k < 8; k++) {
        v32 *r = src[k & 3];
        if (k == 4)
            D32(p, 0x1E0) = clk | 2;            /* ask for the fast clock, as 0x1862FC does for PCIe */
        D32(p, 0x130) = 0;
        (void)D32(p, 0x130);
        t = cycles();
        for (i = 0; i < 32; i++) {
            (void)*r; (void)*r; (void)*r; (void)*r; (void)*r; (void)*r; (void)*r; (void)*r;
        }
        a->ticks[k] = cycles() - t;
    }
    D32(p, 0x1E0) = clk;
    D32(p, 0x130) = port;
    irq_restore(s);
    phyreg_exit(p);
}
```

- Expected: about 9,200 ticks per 256 reads in every row, with no change in rows 4-7. Then the port cannot be improved, and only sections 1 and 4 help.
- If the timer (0x180) is much faster than 0x134, the memory is the slow part. If rows 4-7 are faster, hold that bit during readout.
- Risk: low. The old value is written back.

## 3. DMA

Nothing found that can take sample memory out today.

| Engine | Finding |
| --- | --- |
| d11 receive DMA | `rcv_bm_sp/ep` are set to 0-0x3FFF and 0x4000-0x7FFF (0x1A8E3C-0x1A8E54). With 4-byte units, queue 1 would cover the templates at byte 0x14000 and destroy them. So it is a separate memory, or the units are smaller. **Unknown which** |
| Loopback (0x540 bit 5) | An argument of 0x1A8DFC; the only caller passes 0 (0x1A900C). It would loop transmit frames, not sample memory. The sample area is deliberately kept out of the packet pool (0x1A8E32). Both would have to be re-initialised, with real frames placed there |
| Microcode copy (0x526-0x52E) | **Proven in the A3 microcode** (for example at instruction 0x198B): copies packet buffers into d11 shared memory. The CPU would still read that through a port |
| PCIe DMA with 0x134 as source | Needs one descriptor per 4 bytes on the channel that carries all driver traffic. Poor odds, high risk |

Smallest safe experiment, read-only: allow `read_samples()` to go past word 20,480, up to `((D32(p, 0x15C) & 0xFF8) << 8) / 4`.
With wifi connected and receiving a known repeated payload (a long ping pattern), dump everything and search for it.

- Found: receive buffers share this memory and their units can be worked out. Only then is moving `rcv_bm_sp/ep` worth discussing.
- Not found after several tries: drop the receive DMA idea.
- Risk: low; reading moves only the port address, which is restored. Moving `rcv_bm_sp/ep` is not a safe first step: received data could overwrite templates and packets.

## 4. Overlapping capture and readout

### The ring exists

Proven, from the d11 microcode inside each firmware (6,809 instructions at 0x200404 in the A3 image):

| | A3 | MFG43455 |
| --- | --- | --- |
| One-shot, by the ARM | 0x492 bits 4 and 5 set (0x1C279A) | 0xB2E bits 0 and 2 set (0x1CF0DE) |
| Triggered capture, by the microcode | bit 4 set, **bit 5 cleared** (instruction 0x1962) | bit 0 set, bit 2 cleared (0x18D7-0x18D8) |
| Trigger seen | both cleared (0x194) | both cleared (0x114) |

The two microcode routines match step by step. In triggered mode MFG43455 handles wrap-around from the end to the start (0x1CFA6C-0x1CFA7E), and the Pi records for an hour that way.

Inferred: bit 4 = run, bit 5 = stop at the end pointer. Bit 4 alone gives an endless ring. This corrects note 4, which found no counterpart of 0xB2E.

```c
#define set_stop(p, w)  ((void (*)(u32, u32))FN(0x1C2742))((p)->pi, w)
#define shm_wr(p, a, v) ((void (*)(u32, u32, u32))FN(0x1CC0BA))((p)->shim, a, v)

/* ---- B: ring ---- */
#define RING_LAST 0x07FFu
u32 ring_test(struct phy *p, u16 *log, u32 nlog)
{
    u16 h = D16(p, 0x492) & ~0x30;
    u32 i, t, cur, st = ST_OK;

    set_start(p, 0);
    set_stop(p, RING_LAST);
    shm_wr(p, 0x792, 0);                        /* no microcode trigger */
    D16(p, 0x492) = h | 0x10;                   /* run, without "stop at the end" (0x20) */
    for (i = 0; i < nlog; i++) {
        t = TSF(p);
        while (TSF(p) == t)
            if ((cur = get_cur(p)) > RING_LAST + 1) {   /* did not wrap: stop before word 0x5000 */
                D16(p, 0x492) = h;
                st = ST_TIMEOUT;
                goto out;
            }
        log[i] = get_cur(p);
    }
out:
    D16(p, 0x492) = h;
    return st;
}

```

Run it in place of `collect_now()`, with the tap already set, then use the normal undo path. 200 log entries are enough.

- Success: `log` climbs by about 40 per entry and jumps from about 0x7FF back to 0 every 51 us.
- Parks at 0x7FF or 0x800: bit 5 does not matter and only C is left.
- Danger: if it neither wraps nor stops, it runs towards the templates at word 0x5000. At 40 words/us that takes about 460 us; the check stops it within a few us. Keep the small ring for the first run.

### Halves, without the ring

```c
#define HALF 0x2800u
/* Record HALF words at start. With hash: also burst-read 1,024 words of the other half meanwhile. */
u32 record_half(struct phy *p, u32 start, u32 *hash)
{
    u16 h = D16(p, 0x492) & ~0x30;
    u32 t, i, x = 0;

    D16(p, 0x492) = h;
    set_start(p, start);
    set_stop(p, start + HALF);
    if (hash)
        D32(p, 0x130) = (start ? 0 : HALF) << 2;
    t = TSF(p);
    D16(p, 0x492) = h | 0x30;
    if (hash) {
        for (i = 0; i < 1024; i++)              /* 154 us, the recording takes 256 us */
            x = (x << 5 | x >> 27) ^ D32(p, 0x134);
        *hash = x;
    }
    while (get_cur(p) != start + HALF && TSF(p) - t < 3000)
        ;
    t = TSF(p) - t;
    D16(p, 0x492) = h;
    return t;                                   /* us; 3000 = it never finished */
}

```

Test order, with interrupts off and the tap set:

1. `record_half(p, 0, 0)`.
2. Take the hash of words 0-1023 in a burst, using the same formula.
3. `record_half(p, HALF, &h)`.
4. Take the hash of words 0-1023 again.

- Success: all three hashes agree, and both recordings take 256 us (at 40 MS/s).
- Hash differs: reads are disturbed while recording. Longer time: reads steal write slots and samples may be lost. Also look for jumps in the recorded VTX signal.
- Whether both can use the memory at once is **unknown** on this chip; the Pi's chip can.
- The gap between halves should be a few us of register writes (inferred). Line sync and the d11 timer already handle gaps.
- While this runs the MAC stays suspended, so wifi is off. Keep each run to a few ms at first, below the driver's 2 s limit.

A ring gives no more speed than halves. Its use is reading any recent stretch without restarting.

## Reproduce

Tools: `tools/re-capture/fwdis.py`; microcode with nexmon's `b43-v3` disassembler (`-a 15 -f raw-le32`).
Scripts and listings, not kept after a reboot: `readout-re/` (scratch file, not kept) (`emu.py` resampler values, `uc.py` microcode extraction, `exp.c` all fragments, `spec.py` noise shape).
