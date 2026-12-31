# 4. Readout: getting IQ out of the BCM4356 A3

Static analysis only; nothing here has run on a Switch. A3 = `refs/fw/switch-a3-7.35.252.108.bin`, base 0x180000.
"High / medium / low" is confidence. **Inference** marks conclusions not read directly from code or data.
Scripts: `tools/re-readout/` (`thumbdis.py`, `xref.py`, `imm.py`, `words.py`, `pi_budget.py`), run with `refs/venv/bin/python -I -W ignore`.

## Recommendation

1. **Build first: burst CPU copy + PCIe DMA.** Write 0x130 once, then read 0x134 repeatedly into TCM, then let the existing
   PCIe d2h0 DMA carry the blocks to Linux. Expect about 9-20M samples/s, central guess 12-14M (inference from Pi timings).
2. **Capture as two alternating halves,** not as an assumed hardware ring. The A3 code looks one-shot.
3. **Research route: D11 RX DMA** straight from buffer memory. It is the only candidate for a full 20M samples/s without the CPU.
   No proof yet that RX DMA can reach the sample memory.
4. Fallback: stitched captures, about 5-10 PAL pictures' worth of samples per second.

## 1. What pi5-wifi-sdr does

- The D11 collector writes a cyclic 16,384-word region (words 0x8000-0xBFFF). The CPU polls the write pointer, reads selected words
  through 0x130/0x134, writes 4 KB blocks into a RAM ring, and Linux polls that RAM over SDIO. No sample-memory DMA.
  (`paper/report.md:36-46`, `paper/implementation-appendix.md:16,:56`, `src/device/native/source/core/sampler.inc`.) High.
- Rates: 1.25M outputs/s x 1 read, or 833,333 outputs/s x 6 reads (`paper/report.md:55-58`).
- The ring runs continuously under a trigger mode. The consumer stays 64 words behind the pointer and aborts at 16,320 words of lag.
  One-hour run: `evidence/longrun-findings.json`. Stopped captures are only used for a 128-word tail comparison.
- Published bottleneck: "embedded sample-port and complete-loop service cost" (`paper/report.md:64`), not SDIO.

**The plan's "5M sample reads/s" is demand, not capacity.** 833,333 x 6 = 5.0M/s is what that configuration needed.

| Quantity | Value | Source |
|---|---|---|
| 4 reads per output, worst batch | 17,508 / 128 = 136.8 ticks (mean 136.76) | `paper/report.md:123` |
| 6 reads per output, worst batch | 20,338 / 128 = 158.9 ticks | `paper/report.md:64` |
| Each extra auto-increment read | (158.9 - 136.8) / 2 = **about 11 ticks** | derived; the two filters differ slightly |
| Fixed overhead per output (2 address writes, hash, loop) | about 93 ticks | derived |

The tick rate is not published. 160.5 MHz is my inference:
- the guards 32,768 ticks and 4,096 words meet at exactly 160 MHz for 20M words/s;
- the A3's watchdog interval formula (`ticks/clock - 2`, 0x1e08b0-0x1e08bc) is only non-zero for the Pi's 481.5M-tick setting below about 160.5 MHz;
- the 6-read batch would take 127 us, longer than the 102 us of input it consumes at 20M/s, which explains slowing production to 13.33M/s.

| If the tick is | That whole loop | Bare burst reads | Read + store |
|---|---|---|---|
| 120.4 MHz | 4.5M/s | 10.9M/s | 9-10M/s |
| **160.5 MHz** | **6.1M/s** | **14.5M/s** | **12-13M/s** |
| 240.75 MHz | 9.1M/s | 21.8M/s | 18-20M/s |

**Carries over:** port registers, pointer registers, auto-increment, lag accounting, commit protocol.
**Does not carry over:** SDIO transport, addresses, the 0xB2E trigger control, and the ring proof (section 4).

## 2. The A3 readout port

- 0x1CC11A: `ldr r0,[r0]; b 0x1A7AC6`, which does `[[r0+0x88]+0x130] = r1`. High.
- 0x1CC120: `ldr r0,[r0]; b ROM 0x45D6C`. ROM is unavailable; a read of 0x134 is inferred. High.
- Only user: 0x1B6ACC. It shifts the sample index left by 2, sets the address, reads one word and returns an amplitude estimate.
- 0x130/0x134 are `tplatewrptr`/`tplatewrdata` (`brcmsmac/d11.h:131-132`), so **sample memory is D11 template RAM space**. High.
- 0x1A7AD0 writes templates through the same port at byte offset **0x14000**. The sample buffer is bytes 0-0x13FFF (20,480 words, 0x1B2906),
  so it sits directly below the templates in the same memory. High.
- BMC init at 0x1A8DFC gives the packet-buffer controller `total - 0x14000` bytes in 512-byte buffers (0x1A8E32-0x1A8E38). The normal sample
  buffer is therefore outside packet buffers. The large setting (0x50000 bytes from word 0x8000, i.e. byte 0x20000) overlaps
  packet buffers. High for the arithmetic, medium for the layout.

**Auto-increment on reads: yes.** Broadcom's own open driver writes the pointer once and reads the data register in a loop
(`brcmsmac/phy/phy_lcn.c`, `wlc_lcnphy_samp_cap`), and the Pi assembly does three reads per address (`average.S`). The A3's
template writer relies on it for writes. High; the A3 read case itself is untested. The A3 firmware never uses it for reads.

**Wider reads:** no evidence. 0x138 is padding, so LDM/LDRD would hit other registers. Low chance.

**Other windows:**

| Window | Reach | Use |
|---|---|---|
| `XmtTemplatePtr` / `XmtTemplateDataLo/Hi`, 0x564 / 0x560 / 0x562 | same space, 16-bit halves | slower |
| `BMCReadReq/Offset/Length`, 0x526-0x52A | buffer memory, on behalf of the microcode | destination appears internal; not a host path |
| D11 FIFO diagnostic port, 0x380-0x38C | DMA FIFOs, 64-bit data | reach to sample memory unknown |
| BAR0 from Linux | the same 0x130/0x134 port | one PCIe round trip per word, roughly 1M/s; testing only |
| Direct backplane mapping of buffer memory | unknown | check the chip's EROM for extra D11 address ranges |

Register names come from `nexmon/firmwares/bcm4339/structs.common.h` (d11acregs) and match how the A3 uses them.

## 3. DMA candidates

| Engine | Can its source be sample memory? | Functions on A3 | Cheap test |
|---|---|---|---|
| **PCIe d2h0** (core +0x240/+0x260) | Not shown. Source is a backplane address; sample memory has no known one. **Works from TCM**, so it serves the CPU route. | attach 0x1E11CC via `dma_attach` 0x1E5AE8; handle at pciedev+0x1154; add host destination 0x189758(di, lo, hi, len); queue frame 0x1873F0; ops table ROM 0x7FCB8, submit at +0x28 | Send a known 4 KB TCM block to Linux and time it |
| **PCIe channels 1-3** (+0x280 onward) | Same limit | No attach found; only channel 0 is set up | Read the registers to see if they exist |
| **D11 RX DMA** (FIFO0 +0x220, FIFO1 +0x260) | **Possibly.** It drains RX buffer memory bounded by `rcv_bm_sp/ep_q0/q1` (0x42C/0x42E/0x43A/0x43C), set in 0x1A8DFC to 0-0x3FFF and 0x4000-0x7FFF | attach 0x1EB9xx; refill 0x1A7BDC | Section 6, experiment 3 |
| **D11 TX DMA** | No, wrong direction. BMCCTL bit 5 is a TX-to-RX loopback; 0x1A8DFC takes it as argument 1, and boot passes 0 (0x1A900C) | 0x1A8DFC | Later: overlay the large sample region on loopback buffers |
| **DMA from the port address** (4-byte descriptors on D11+0x134) | Maybe; longer bursts would walk into other registers | 0x1E5AE8 family | One descriptor; low expectation |
| **Separate memory-copy (M2M) core** | None found in this image | - | List cores from EROM |

- RX and template memory being separate is an inference: RX queue 1 (words 0x4000-0x7FFF) would otherwise overwrite the templates at byte 0x14000.
  If they are separate, the simple RX DMA overlay fails and only the loopback idea remains.
- `pcie_bus_tput` is in the iovar table (0x1D9B80), but its handler 0x1A82A4 has no case for it and returns "unsupported" (0x1A85E8).
  It cannot be used to benchmark DMA. High.

## 4. Continuous ring?

**Not established on A3; the code points to one-shot.**
- 0x1C2768 sets `0x492 |= 0x30`, then polls every 10 us for `current == stop` (0x1C26FE). At 20M/s the pointer moves 200 words per poll, so a
  free-running pointer would almost always be missed. The test only makes sense if it stops there. Medium-high (inference).
- `phy_lcn.c` uses the same bits and the same test.
- Mode 13 skips the test and just waits 1 s (0x1C27AA). Compatible with either behaviour.
- The Pi's proven ring uses 0xB2E. I found no D11 access to 0xB2E in the A3 or A2 images, and it is unknown whether the A3 has it.

**Alternating halves** avoid the question: capture into half A, re-point start/stop (setters 0x1C271C, 0x1C2742) to half B, re-arm, and read A meanwhile.
At 20M/s each half lasts 0.51 ms. The gap per swap should be a few register writes, probably 1-5 us (guess), or 20-100 samples.
It needs concurrent port reads while collecting, which the Pi demonstrates on its chip. The loss could be placed in horizontal blanking.

## 5. Arithmetic

Assumptions: 4 bytes/sample, PAL picture 40 ms, 20,480-word buffer, about 200 MB/s usable PCIe (the plan's figure; check `lspci -vv`).

| Route | Sustained samples/s | PCIe load | Result |
|---|---|---|---|
| Direct Linux reads | about 1M | n/a | Testing only |
| Stitched, read after capture, 5-6M/s | 4-4.6M average | 16-19 MB/s | about 5-6 pictures/s equivalent |
| Stitched, 13M/s burst reads | 7.9M average | 31 MB/s | about 10 pictures/s equivalent |
| Alternating halves, 10M/s | 10M | 40 MB/s, 20% | Full frame rate, soft, probably no colour; wide FM signals clip |
| Alternating halves, 13.3M/s | 13.3M | 53 MB/s, 27% | Full rate, better luma; at the edge of the CPU estimate |
| RX DMA, 20M/s | 20M | 80 MB/s, 40% | Full rate with colour, if reachable |

- "Equivalent" counts samples only. Useful pictures also need captures to land across the whole frame.
- PCIe is not the limit. 20M/s needs one sample per 50 ns; the Pi's 11 ticks are 69 ns at 160.5 MHz.
- Running below 20M/s needs a slower collector: re-addressing to skip samples costs more than reading them. The Pi got 13.33M/s from PHY
  0x1A6/0x1A7. On A3, 0x474 bits 3-4 are set per bandwidth (0x1C2860-0x1C2890) and are worth testing. Neither is verified here.
- If the port latency is set by the bus and not the CPU clock, a faster A3 CPU will not help much.

## 6. Experiments, cheapest first

All need the ioctl hook. Run from inside the firmware with the D11 core awake.

Bracket each sequence with the PHY register lock 0x1C8842 / unlock 0x1C885C. The plan's 0x1C88BC / 0x1C88D6 are mid-function with no callers.
- They nest a counter at phy+0x3E2 and act only on the first lock and last unlock, so every exit path must unlock. 18 and 15 direct callers. High.
- They tail-call 0x1CC10A / 0x1CC112 (ROM 0x467AC / 0x46790, argument 2). This looks like a "keep the microcode awake" request, not mutual
  exclusion (inference). It may help keep the core awake during long reads, but does not stop other code from moving 0x130.
- Neither the capture routine 0x1C27FC nor its wrapper 0x1C29D6 takes it, so the caller must. High.
- So: do not yield during a burst, and save and restore 0x130 as the Pi code does.

1. **Port speed and auto-increment.** After one stopped capture, read 4,096 words two ways: address per word, and one address then a burst.
   Compare contents and time both with the cycle counter (`mrc p15,0,r,c9,c13,0`, already enabled at 0x182B6C). Also return the word at
   0x180FF0, which boot sets to a clock in MHz (0x1E0744-0x1E075A).
   - Identical data proves auto-increment. Under 50 ns per word allows 20M/s; under 75 ns allows 13.3M/s; over 100 ns leaves stitched only.
2. **Ring or one-shot, and reads while collecting.** Arm the collector, log 0x556/0x53A every 20 us for 5 ms, then repeat with burst reads
   of the finished half running.
   - Pointer parks at stop: use alternating halves and measure the re-arm gap. Pointer wraps: use a true ring.
   - Samples change or the pointer stalls during reads: concurrent readout is out.
3. **Can RX DMA reach it?** With wifi receiving a repeated known payload, dump the whole 0x130 address space and search for the payload.
   - Found: RX buffers share the space, so try pointing `rcv_bm_sp/ep` at the sample region. Not found: drop the simple overlay.
   - Expect wifi to need a reload afterwards.

A free Linux-side addition: print the EROM core list, to look for a memory-copy core or an extra D11 memory range.

## Open

- A3 CPU and backplane clocks; the meaning of 0x180FF0 as CPU clock is inferred.
- ROM 0x45D6C and the DMA ops at 0x7FCB8 are not readable here; a ROM dump would settle both.
- Whether the build's "splitrx" tag means RX DMA can write straight to Switch RAM. Plausible, not traced.
- External headers used for names: bcmdhd `pcie_core.h` (android.googlesource.com, amlogic dhd-driver) and asuswrt-merlin `d11.h`.

## Correction after the capture analysis (2026-12-30)

`3-capture.md` expects the usable time-domain tap to run at **40 MS/s on a 20 MHz channel** (medium confidence), not 20 MS/s.
The rate estimates above assumed 20 MS/s input. At 40 MS/s:

- Continuous transfer of every sample is 160 MB/s, close to the ~200 MB/s PCIe estimate, and 2-4x the estimated 9-20M samples/s burst read.
- Reading 12-14M samples/s keeps about 30-35% of the signal, so roughly 7-9 PAL pictures/s of stitched data, before overheads (estimate).
- Full-rate video needs a way to lower the collector rate, or DMA from sample memory. Neither is proven.
- **Superseded estimate:** 7-9 pictures/s assumes no overlap between pieces. `6-analysis.md` finds ~79 pieces of 512 us per PAL picture without overlap, ~345 for 99% cover with random starts. At 12-14M words/s that is about 7-9 pictures/s at best and about 2/s with random starts, readout time only.
