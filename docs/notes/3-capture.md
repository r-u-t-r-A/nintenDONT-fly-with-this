# Capture side of BCM4356 A3 firmware 7.35.252.108: static analysis

Nothing here has run on a Switch. "Code" = read directly from instructions. "Inference" = my reading of it.
Tools: `tools/re-capture/` (`fwdis.py` disassembler/xref, `scan_images.py`, `phyptr.py`, `regscan.py`, `phytab.py`, `chantab.py`).

Reference images used for comparison (already on disk):

- **MFG43455**: `refs/nexmon/firmwares/bcm43455/7_120_7_1_sta_C0/bcmdhd_mfg.bin`, base 0x198000. Has the full, string-labelled `wlc_phy_sample_collect_acphy` at 0x1CF1C4.
- **FW4358**: `refs/nexmon/firmwares/bcm4358/7_112_300_14_sta/fw_bcmdhd.bin`, base 0x180000. BCM4358 is a close 2x2 relative of the 4356.

## 0. The main result: 0x1C27FC records FFT bins, not IQ over time

Called as the plan describes, `0x1C27FC` fills the buffer with the PHY's **spectrum-analyser (FFT) output**. FM demodulation of that buffer cannot work.

Evidence:

1. The only consumer, 0x1C29D6, steps through the buffer in blocks of N words, with N = 64 for 20 MHz and 128 for 40 MHz (0x1B2A80, 0x1B2A84, stored at 0x1B2A8A). (Code)
2. It turns a spur frequency into a bin number (0x1B2A8C-0x1B2A96: kHz x 0x346E >> 22, i.e. 312.5 kHz per bin, centred on N/2). (Code)
3. 0x1B29A6-0x1B29C0 swaps the two halves (FFT shift), then 0x1B2986 **bit-reverses** the index over log2(N) bits. That is FFT output order. (Code)
4. The caller passes mode 14 (0x1C29FA, 0x1C2A14). In MFG43455 the mode switch at 0x1CF2E0 sends mode 14 to 0x1CF870, which prints "FFT is not supported on phy rev 0, 2, 4, and 5". (Code)
5. The A3 routine never switches on the mode. It always programs the same FFT path (registers 0x474, 0x178, 0x690, 0x890). Changing the mode field therefore cannot select time-domain samples. (Code)

Confidence: **high**.

### Time-domain tap to use instead

| Source | What it does |
| --- | --- |
| FW4358 0x1CE142 | phyreg 0x19F = (core<<8) or 0x40 (0x1CE16E-0x1CE178), 0x467 = 0 (0x1CE17E), start/stop pointers, d11 0x492 or= 0x30 (0x1CE1A0), then 0x467 = enable value (0x1CE1AE). Used by its time-of-flight code (call at 0x1D0F54) |
| MFG43455 mode 4, 0x1CF440 | 0x19F bits 10:8 = core, bits 6:4 = 4; then 0x467 bit 0 = 1 (0x1CF88E). Also sets 0x474 bit 5, which FW4358 does not |
| Switch A3 | Uses the same registers: 0x467 bit 0 as enable (0x1C28F2), and saves/restores exactly mask 0x70 of 0x19F (0x1C29A2). Init value of 0x19F is 0x60 (0x1C385E), identical to FW4358 (0x1CF010) |

So on A3: `0x474 = 0; 0x178 = 0; 0x19F = (core<<8)|0x40; 0x467 = 1`. By recollection, not from a string in these images, this tap is Broadcom's "rx_farrow, one core".
Confidence that it works on 4356 A3: **medium-high**. Same registers, fields and sibling chip, but no 4356 image was found that uses this tap.

FW4358's one direct call passes enable value 0; what arms it afterwards was not traced. The value 1 comes from A3 and MFG43455.

Second candidate, **low** confidence: Pi mode 17 (MFG43455 0x1CF682): 0x467 = 0x1C | 0x2000 | (core<<14) | 1 with 0x19F = 0, at 20/40/80 MS/s. No evidence that the one-core bits exist on 4356.

Fallback with the unmodified routine, **low** confidence: if the FFT blocks are contiguous and unwindowed, undoing the bit reversal and taking an inverse FFT per 64-word block gives time samples back. The word count per microsecond equals the sample rate, which fits contiguous blocks, but windowing and scaling are unknown.

## 1. Walk-through of 0x1C27FC(pi, args)

`pi_ac = [pi+0xE4]`, d11 registers = `[pi+0xEC]`. Helpers: read phyreg 0x1C7BB6 `(pi, reg)`, write 0x1C7BCC `(pi, reg, val)`, modify 0x1C8AC4 `(pi, reg, mask, val)`. All use d11 0x3FC/0x3FE.

| Address | Action |
| --- | --- |
| 1C2808 | pi_ac NULL: return -1 |
| 1C280E-1C2834 | Save phyregs 0x690, 0x890, 0x19F |
| 1C2836-1C285C | Write 0 to 0x467, 0x19F, 0x178, 0x474 |
| 1C2860-1C2890 | From `[pi+0xFE]` (bandwidth): words/us = 20, 40 or 80; 0x474 bits 4:3 = 1, 0 or 3 |
| 1C2894-1C28B2 | core = args+4, values above 2 become 0; reset CCA (0x1BAF40); 0x474 bits 2:1 = core |
| 1C28B6-1C28FC | Set 0x178 bit 0, 0x474 bit 0, 0x690 bit 10, 0x890 bit 10, 0x467 bit 0 |
| 1C2900-1C291A | n = (args+0x14 + args+0x18) x words/us; get buffer (0x1B2906); n > size: return -29 |
| 1C291C-1C2928 | Start pointer = buffer start; `[pi_ac+0x204]` = start + n |
| 1C292C-1C293C | If args+0x1E: suspend MAC (0x1CC0D2), packet detect off (0x1BD108, 1) |
| 1C2946 | Run the capture: 0x1C2768 |
| 1C294A-1C295C | If args+0x1E: packet detect on, resume MAC (0x1CC0DE) |
| 1C2960-1C2986 | Clear bit 0 of 0x467, 0x178, 0x474 |
| 1C298A-1C29AE | Restore 0x690 and 0x890 fully, 0x19F only in bits 6:4 |
| 1C29B2-1C29C2 | d11 0x492 = 2; return 0 on success, -1 on timeout |

**Inner routine 0x1C2768(pi, args)**: stop pointer = `[pi_ac+0x204]`; save d11 0x492; shared memory 0x792 = 0; 0x492 |= 0x30 (start); every 10 us compare current with stop pointer (0x1C26FE), up to args+0xE times; restore 0x492; store start at `[pi_ac+0x208]` and current at `[pi_ac+0x20C]`. Returns 1 if done, 0 on timeout. It touches no phyregs, so it is reusable for the time-domain tap.

**Pointers**: start = d11 0x552 plus 0x538 bits 3:0; stop = 0x554 plus 0x538 bits 7:4; current = 0x556 plus 0x53A bits 3:0. Unit is one 32-bit word.

### Args

| Offset | Size | Read at | Meaning |
| --- | --- | --- | --- |
| 0x04 | 4 | 1C2894 | Core: 0 or 1 on this 2x2 chip; above 2 becomes 0 |
| 0x0E | 2 | 1C276C | Timeout in 10 us polls. **Never 0**: the counter wraps |
| 0x10 | 2 | 1C2796 | **Capture mode, not trigger.** Only 13 is tested: it waits a fixed 1 s (0x1C27AA) |
| 0x14 | 4 | 1C2900 | Duration part 1, us |
| 0x18 | 4 | 1C2902 | Duration part 2, us. Only the sum matters |
| 0x1E | 1 | 1C292C, 1C294A | Suspend MAC and stop packet detection during capture |

All other bytes are ignored here. In MFG43455, +0x0C is the trigger (0 = now, 0x1CF92E), +0x1C GPIO select, +0x1F AGC flag, +0x20 filter flag.

**Trigger**: there is none. Capture always starts immediately (0x1C27A4). Confidence high.

**Error-path bug**: the -29 return (0x1C29CE) skips all cleanup, leaving the collector and FFT path enabled. Check the size before calling.

**Not restored on success**: old contents of 0x467, 0x178, 0x474, 0x19F outside bits 6:4, the d11 pointers, and 0x492 (forced to 2).

## 2. Callers and the phy pointer

- 0x1C27FC has one direct caller, 0x1C2A18, inside 0x1C29D6. That is called from 0x1C2AF2 and 0x1C4C1E. The parent 0x1C4B88 is called at 0x1C4C98 and 0x1C4CBE. No literal pointers to 0x1C27FC were found.
- The chain searches for the lowest spur by trying values in **radio** register 0x8F1 (0x1B54EC, 0x1C2B04). It is not a user-facing capture feature.
- 0x1C4B88 also sets bits 6 and 10 and clears bit 7 of phyreg 0x73E + 0x200 x core (0x1C4BE0-0x1C4C04). Inference: this moves the antenna switch away from receive. **Do not copy that part.**
- **`pi = [[wlc+0x20]+0x10]` is confirmed on A3**: a scan (`phyptr.py`) found 69 sites that load exactly this and then call into the phy code, e.g. 0x18BCEE-0x18BCF4. High.
- **Chanspec at `pi+0xFA` is confirmed**: getter 0x1C9044 is just `ldrh r0,[r0,#0xFA]`, called with that pointer at 0x19165C-0x191660; setter 0x1C9016 stores there at 0x1C903E. High.
- Second route: `pi = [[wlc_hw+0x94]+0x24]` (18 sites, e.g. 0x1A8D08-0x1A8D0E). High.
- `[pi+0xFE]` bandwidth (high); `[[pi+0x38]+0x1D]` clock on and `[[pi+0x38]+0x1C]` up, names inferred from setters 0x1C8BC6/0x1C8BD0 and the test at 0x1C4166 (medium).

## 3. Sample format, rate and buffer

**Word layout**

- A3 reads each word as two signed 16-bit halves (0x1B6AE2-0x1B6AF4), for the FFT data. High.
- For the time-domain tap, FW4358 0x1BD172-0x1BD1BA takes bits 11:0 and bits 27:16 and sign-extends each from **12 bits**. High for 4358, medium for 4356. Save raw words and check bits 15:12 and 31:28: if they are not plain sign extension, the format differs.
- I in the low half, Q in the high half: from pi5-wifi-sdr. Medium. The Pi's spectrum is inverted, so be ready to conjugate; for FM this only flips the sign.
- FW4358 fetches IQ-imbalance values from phyregs 0x6A0/0x6A1 and uses them on these samples in software (0x1D0B7E-0x1D0C1E), so the tap is probably before that correction. Optional for a first picture.

**Rate**

| Bandwidth | FFT path (0x1C27FC) | Time-domain tap 0x40 | 20,480 words last |
| --- | --- | --- | --- |
| 20 MHz | 20 words/us | **40 MS/s** | 512 us |
| 40 MHz | 40 words/us | **80 MS/s** | 256 us |
| 80 MHz | 80 words/us | **160 MS/s** | 128 us |

The doubled rate comes from the MFG43455 table (mode 4, 0x1BFB2C) and matches FW4358, which stores 160 for 80 MHz (0x1BF41A). 80 MHz: medium-high. 20 and 40 MHz: medium. Check with the known 64 us line period.

**Buffer** (0x1B2906): n up to 0x14000 gives start 0, size 0x5000 words. Above that gives start 0x8000, size 0x14000 words, which the caller always rejects. The threshold is a byte count compared against a word count, so the plan is right that the larger setting is unreachable.

**The default buffer looks like reserved memory.** The packet-buffer setup subtracts 0x14000 bytes from the total before creating the pool (0x1A8E22-0x1A8E36), and template writes are shifted up by 0x14000 (0x1A7AD6). Inference (medium-high): words 0 to 0x4FFF do not overlap packets or templates, so a normal capture should not corrupt wifi. Going beyond that would overwrite them and need a wifi reload. Total size in bytes = (`[d11+0x15C]` & 0xFF8) << 8; read it on the console.

## 4. Preconditions

| Need | How | Evidence |
| --- | --- | --- |
| Core on | Return an error if clock or up flag is 0; bring the interface up first | 0x1C4166, 0x1C4A10 |
| MAC suspended | 0x1CC0D2 / 0x1CC0DE with `[[pi+0x38]+0x10]`; nested by counter hw+0xF0 | 0x1A7DCA, 0x1A7B94 |
| Phyreg lock | **0x1C8842 / 0x1C885C**; nested by counter pi+0x3E2 | Same instructions as Nexmon A2 0x1D9D96 / 0x1D9DB0, apart from branch targets |
| Packet detect off | 0x1BD108(pi, 1), then (pi, 0); nested by counter pi_ac+0xC | Changes the classifier (0x140), sets 0x6D4/0x8D4 bit 14, zeroes 0x339, resets CCA |
| Clock forcing | Done inside reset CCA | 0x1BAF4A, 0x1BAF8A |

The plan's lock addresses 0x1C88BC and 0x1C88D6 are in the middle of function 0x1C8874 and have no BL callers. **Calling them would crash or corrupt state.** The coordinator found the same correction separately.

0x1C27FC does not take the phyreg lock itself; its parent does (0x1C4BDC).

### Locking gain

- With packet detection off, gain should stay at its initial value (inference, medium). To fix it explicitly use the firmware's own override.
- `0x1C1AF0(pi, gains[14], int16 total[2], 1)` fills in the initial gains for both cores. Mode 1 uses values cached from phyregs 0x6DC/0x6DD (0x1C1C28, 0x1BF7AE). Avoid modes 3 and 4: they can also change 0x73E.
- `0x1C1454(pi, 0, gains, save[16 bytes])` applies them; `0x1C1454(pi, 1, 0, save)` restores.
- 7 bytes per core: +0 LNA1 (3 bits), +1 LNA2 (3), +2 mixer (4), +3 and +4 low-pass gains (3 each), +5 digital gain (4), +6 a flag that is not written. Packed into 0x730 and 0x734; override bits 1, 2, 3 of 0x722; core 1 at +0x200 (0x1C1574-0x1C15EC). Bit positions high, stage names medium.
- To reduce gain, lower LNA2 first, then mixer (suggestion). Steps in dB are not known.

## 5. Tuning for 5785 MHz

Bandwidth and band bits confirmed in A3 (0x193834-0x193862, 0x19842A-0x19843A); sideband values from the kernel's `brcmu_d11.h`. Channels 151, 155, 157 and 159 are all in the firmware's channel tables (e.g. 0x1F8700-0x1F8760).

| Chanspec | Channel | Centre | 5785 sits at |
| --- | --- | --- | --- |
| **0xD09D** | 157, 20 MHz | 5785 | 0 |
| 0xD89F | 159, 40 MHz, control 157 | 5795 | -10 MHz |
| 0xE29B | 155, 80 MHz, control 157 | 5775 | +10 MHz |

Start with **0xD09D**: the time-domain tap should give 40 MS/s even there and probably sits before the digital channel filter (inference), so mainly the analog filter would clip the edges. If the picture is soft, use 0xD89F. In 80 MHz the buffer holds only two video lines.

For wide modes, a VTX channel nearer the centre is better: 5800 (F4) or 5790 (B4) for channel 159; 5771 (B3) or 5780 (F3) for channel 155.

Set the channel through the normal driver path, not by writing pi+0xFA. Regulatory settings may still refuse it.

## 6. Minimal capture sequence

Addresses are for this build; add 1 (Thumb bit) when calling. Buffers must be word-aligned. Pointer arithmetic below is in bytes.

```c
int capture_iq(void *wlc, int core, uint32 n, int lock_gain)
{
    pi    = *(void **)(*(char **)(wlc + 0x20) + 0x10);
    pi_ac = *(void **)(pi + 0xE4);
    d11   = *(void **)(pi + 0xEC);
    sh    = *(void **)(pi + 0x38);
    shim  = *(void **)(sh + 0x10);
    if (!pi_ac || !*(uint8 *)(sh + 0x1C) || !*(uint8 *)(sh + 0x1D)) return -1;
    if (core > 1 || n == 0 || n > 20000) return -29;       /* 20000 = 500 us at 40 MS/s */

    uint8  args[48] = {0};
    *(uint16 *)(args + 0x0E) = 200;                        /* 2 ms timeout */
    *(uint16 *)(args + 0x10) = 4;                          /* anything except 13 */

    mac_suspend(shim);                                     /* 0x1CC0D2 */
    phyreg_enter(pi);                                      /* 0x1C8842 */
    deaf(pi, 1);                                           /* 0x1BD108, includes reset CCA */

    if (lock_gain) {
        get_gains(pi, gains, total, 1);                    /* 0x1C1AF0 */
        /* optionally lower gains[7*core + 1], then gains[7*core + 2] */
        rxgain_override(pi, 0, gains, gsave);              /* 0x1C1454 */
    }

    s19f = rd(pi, 0x19F); s467 = rd(pi, 0x467);            /* 0x1C7BB6 */
    s474 = rd(pi, 0x474); s178 = rd(pi, 0x178);
    wr(pi, 0x467, 0);  wr(pi, 0x474, 0);  wr(pi, 0x178, 0); /* 0x1C7BCC */
    wr(pi, 0x19F, (core << 8) | 0x40);                     /* time-domain tap */

    set_start(pi, 0);                                      /* 0x1C271C */
    *(uint32 *)(pi_ac + 0x204) = n;                        /* stop = start + n */
    wr(pi, 0x467, 1);                                      /* enable */
    ok = collect_now(pi, args);                            /* 0x1C2768: 1 done, 0 timeout */

    wr(pi, 0x467, s467); wr(pi, 0x19F, s19f);
    wr(pi, 0x474, s474); wr(pi, 0x178, s178);
    *(volatile uint16 *)(d11 + 0x492) = 2;                 /* as 0x1C29C2 does */

    if (lock_gain) rxgain_override(pi, 1, 0, gsave);
    deaf(pi, 0);
    reset_cca(pi);                                         /* 0x1BAF40 */

    /* read words [pi_ac+0x208] .. [pi_ac+0x20C]-1 here, MAC still suspended:
       0x1CC11A(shim, word << 2), then 0x1CC120(shim) */

    phyreg_exit(pi);                                       /* 0x1C885C */
    mac_enable(shim);                                      /* 0x1CC0DE */
    return ok ? 0 : -1;
}
```

Order of the enable write: FW4358 sets d11 0x492 first and 0x467 last; A3 and MFG43455 set 0x467 first. The sequence follows A3.

### First checks on the console

1. Read-only: chanspec at pi+0xFA should be 0xD09D; phyreg 0x19F is expected to read 0x60; read `[d11+0x15C]`.
2. Capture with VTX off. The current pointer must reach n. Timing it against n gives the true rate.
3. VTX on. Time-domain FM has near-constant amplitude, sqrt(I^2+Q^2). If amplitude instead repeats strongly every 64 words, the FFT path is still selected.
4. If the tap gives constants or zeros, try core 1, then the mode 17 setting in section 0.

## Open questions

- Whether tap 0x40 works on 4356 A3, and its rate in each bandwidth: only hardware can tell.
- Gain step sizes, analog filter width per bandwidth, spectrum orientation.
- Whether a stall of a few milliseconds in the handler upsets the PCIe host or a watchdog.
