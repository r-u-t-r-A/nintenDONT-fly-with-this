# Laptop-side analysis of the first captures

Tools: `tools/analysis/` (`unpack.py`, `analyse.py`, `synth.py`, `selftest.py`, `stitch_sim.py`).
**Everything here was tested on synthetic signals only.** The synthetic video matches kepyur's own test signal in levels and
timing, but no real capture from any chip was available. All SNR figures are signal / noise power in 18 MHz.

## First capture: what to run

```bash
cd tools/analysis
python3 unpack.py off.raw --inspect                  # bit activity, FFT check, candidate layouts
python3 unpack.py off.raw off.cs16                   # defaults: 12-bit I in bits 11:0, Q in 27:16, Q negated, 40 MS/s, 5785 MHz
python3 unpack.py on.raw  on.cs16
python3 analyse.py on*.cs16 --off off*.cs16          # take several of each, at the same locked gain
```

- Other modes: `unpack.py --fs 80e6 --centre 5795e6` (0xD89F). `analyse.py` works out the shift (-10 MHz here) from the
  centre in the sidecar and `--expect` (default 5785e6); `--shift HZ` overrides it.
- Raw files are plain 32-bit little-endian words, oldest first. If the ring was read from its base, use `--rotate N`.
- `--inspect`: decide the width from the bit table (bits that only copy the sign, or never change), not from the layout ranking.
  In a test a wrong 13+13-bit packing ranked above the right layout. `unpack.py` warns if bits 15:12 or 31:28 hold data.
- Exit code: 0 pass, 1 a phase failed, 2 nothing could be judged.

| Phase | PASS needs |
| --- | --- |
| 5 | Power up by 3 dB or more (and twice the spread of the off captures), middle of the spectrum within 4 MHz of where it should be, steady level (kurtosis: FM is near 1, noise and wifi 2 or more), not a bare carrier, not FFT output. Without an off capture it is not judged |
| 6 | A pulse at one end of the frequency range, 0.35-6 MHz deep, lowest part of the line, in 60% of the lines, repeating within 0.16 us of 64.000 or 63.556 us, and a score z that noise reaches about once in 30,000 to 60,000 captures. The search runs from 60 to 68 us, so the period is measured and not assumed |

Things to know when reading a verdict:

- **Take 10 or more captures.** About 1 in 20 falls in the vertical interval and fails phase 6 at any SNR.
- **A phase 5 PASS is not proof of video.** It means "steady-level wide FM near the right frequency". A sine-modulated FM
  carrier passes it (by design); only phase 6 looks for video.
- A phase 5 failure as "bare carrier" can mean the VTX is on with no camera connected.
- 256 us captures hold 4 lines: the standard (PAL or NTSC) is wrong in up to 10% near the limit, and 3-4% for NTSC even at
  high SNR. Go by the majority of several captures.
- 128 us (160 MS/s) holds 2 lines: phase 6 cannot be judged. Phase 5 can.
- I/Q order and Q's sign cannot be read from the picture: a mirrored spectrum only turns the sync upside down, and either
  decodes. "Tip at the high end" is a hint (polarity is read correctly in 98-99% of passes). At a 10 MHz offset the
  analyser says outright which side the signal is on.
- A wrong sample rate is never passed; a factor of 2 or 4 is named as a hint.

## Test results

`python3 selftest.py cases|false|sens`. Pool of 3; run under a memory limit.

**False positives.** 0 phase 6 passes in 19,250 captures without video (3 capture shapes; 11,000 were noise,
the rest bare carriers (-5 to 40 dB), sine FM at 5-100 kHz and at 15.3-16 kHz, OFDM noise, bursty wifi). 0 phase 5 passes except
sine FM (always passes, see above). 0 captures called FFT. 15,750 of these ran
before the last change, which only affects the choice of polarity; 3,500 after it. The rate of 1 in 30,000-60,000 is extrapolated from a Gumbel fit to
the noise scores, not counted.

**Line sync against SNR**, 100 PAL and 100 NTSC captures per point, share passing with the right standard (PAL / NTSC):

| SNR, dB | 1 ms, 20 MS/s | 512 us, 40 MS/s | 256 us, 80 MS/s, VTX at -10 MHz |
| --- | --- | --- | --- |
| -4 | 15 / 14% | 0 / 1% | 0 / 0% |
| -3 | 46 / 53% | 6 / 4% | 0 / 0% |
| -2 | 93 / 84% | 39 / 26% | 5 / 3% |
| -1 | 95 / 96% | 71 / 65% | 14 / 15% |
| 0 | 98 / 98% | 87 / 81% | 41 / 39% |
| 1 | 98 / 99% | 89 / 85% | 64 / 42% |
| 2 | 98 / 99% | 93 / 91% | 78 / 59% |
| 4 | 98 / 99% | 95 / 95% | 92 / 72% |
| 10 | 98 / 99% | 97 / 93% | 96 / 86% |

Half of the captures are lost at about **-3 dB (1 ms), -1.5 dB (512 us), +0.5 to +1.5 dB (256 us)**. (Measured before the last
change, which only affects the choice of polarity.) This detector averages lines, so it finds sync
below where a picture is watchable. kepyur's own per-line lock is the better measure of picture: see below.

**FFT check.** FFT output in 64, 128 and 256-word blocks, bit-reversed, at 3, 10 and 25 dB: flagged 100% of the time (12 x 40
captures), never passed. It looks for mean power that differs by place in the block. A VTX-off FFT capture with a flat
spectrum would not be flagged, so check the VTX-on one.

**Bugs found on the way, fixed:** pulse centres moved with the picture and in the vertical interval (now the leading edge is
timed); a dark patch between bright ones could outscore the sync; a bright patch could be taken for upside-down sync.

**Memory.** `synth.py` over 5 ms now works in blocks: 200 ms at 40 MS/s peaks at 152 MB and takes 3.6 s. (Before: over 2 GB each.)

## What kp_replay needs

- `.cs16`: interleaved little-endian int16, I first, no header. It divides by 16 (12-bit samples left-justified). Scale does not
  matter much for FM. `.sigmf-data` + `.sigmf-meta` also work.
- Sidecar with the same base name, `.json`: `sample_rate`, and `centre_hz` (used only for labels). Without `centre_hz` it uses
  `channel`; without a sidecar it assumes 40 MS/s (`--fs` sets it).
- Rates of 40 MS/s and above are halved once, so 80 MS/s is decoded at 40.

**Minimum length: a 1 ms file is useless to it.** The decoder fills a 60 ms buffer before it looks for sync at all.
kp_replay exits with code 0 either way, so read the text and not the exit code. Measured at 25 dB:

| Length | Result |
| --- | --- |
| 1, 4, 20, 60 ms | "no video found", 0 acquisitions, even with `--offset` |
| 62-70 ms | Locks, but the scan still says "no video": it wants 200 more lines |
| 73-80 ms | "VIDEO", no picture |
| 100-110 ms | First picture (1-2 frames) |

- 80 MS/s: the automatic scan found no video in either test; with `--offset 0` or `--offset -10e6` it locks and gives a picture.
- Against SNR (110 ms, 40 MS/s, lines locked with `--offset 0`): 10 dB 98%, 6 dB 94%, 4 dB 78%, 2 dB 28%, 0 dB 9%. One capture per point.
  So a usable picture needs about **4-6 dB**, some 6 dB more than `analyse.py` needs to find sync.
- **Do not loop a short capture to reach 60 ms.** Seven lines of video repeated do lock, but seven lines of plain noise repeated
  also "acquire" as PAL.

`mi9-wifi-fpv` does not help here: its receiver feeds the same kepyur front end with a continuous 40 MS/s stream.

## Phase 8: stitching

One PAL frame is 40 ms, NTSC 33.4 ms. Time per capture = capture + 4.1 ms to read 20,480 words at 5M words/s + 0.2 ms assumed.

| Standard, piece | Captures, no overlap | 90% / 99% of a frame, random starts | Time: no overlap / 90% / 99% | Captures until one shows vertical sync, 50% / 95% chance |
| --- | --- | --- | --- | --- |
| PAL 1 ms | 40 | 91 / 174 | 0.21 / 0.48 / 0.92 s | 15 / 64 |
| **PAL 512 us** | **79** | **179 / 345** | **0.38 / 0.86 / 1.66 s** | 32 / 138 |
| PAL 256 us | 157 | 360 / 703 | 0.72 / 1.64 / 3.20 s | 79 / 339 |
| NTSC 1 ms | 34 | 77 / 144 | 0.18 / 0.41 / 0.76 s | 13 / 54 |
| NTSC 512 us | 66 | 149 / 289 | 0.32 / 0.72 / 1.39 s | 28 / 119 |
| NTSC 256 us | 131 | 297 / 602 | 0.60 / 1.35 / 2.74 s | 72 / 310 |

- With 512 us pieces expect about **1 PAL picture a second** with random starts, 2.6 at best with starts steered into the gaps. The
  plan's 6 a second counted only readout at 20 MS/s: at 40 MS/s there are twice the words, and the capture itself takes time.
  Dropping every second word on the chip (after a filter) would nearly double these. One field only (half the lines) also doubles them.
- If the chip reads 13M words/s (the estimate in `4-readout.md`, not measured), a 512 us piece takes 2.3 ms: PAL 0.18 s without overlap,
  0.41 s for 90%, 0.79 s for 99%.
- **The capture cycle must not be a simple fraction of the frame.** At exactly 5.000 ms the captures land on the same 8 places and
  never fill more than 10%; at 4.571 ms, 46%. At 4.600, 4.640 or 5.120 ms, 99% is filled after 109-122 captures, better than random.
  So add a known, varied delay.
- A moving picture will tear: the pieces come from about a second of video.

**Placing a piece without vertical sync in it.** Line sync alone gives only the position within a line (which 64 us), not which
line. A timestamp gives the rest:

1. Stamp each capture's start with a chip timer (stamp the start itself, not the readout).
2. Fit one line period to all the line-sync positions; the camera's clock error comes out of this.
3. Count whole lines between captures: the timestamp only has to be right to well under half a line.
4. The few captures that contain the long vertical pulses say where the frame begins, for all the others.

Simulated (512 us, 40 MS/s, camera clock 37 ppm off, about 5 ms apart, 20 tries each), pieces put on the right line:

| Captures, SNR | 1 us rms stamp error | 5 us | 10 us | 15 us | 25 us |
| --- | --- | --- | --- | --- | --- |
| 60, 10 dB | 0% | 0% | 0% | 0% | 0% |
| 120, 10 dB | 100% | 100% | 99% | 96% | 64% |
| 240, 10 dB | 99.8% | 99.6% | 99% | 95% | 47% |
| 240, 3 dB | 99.6% | 98% | 96% | 92% | 39% |

So stamps good to **10 us rms or better** are needed. The set of 60 captures never found the frame start: too few of its captures held the
vertical pulses. Plan for 120 or more before the first placed picture. A drifting timer was not simulated.

## Plan assumptions that turned out wrong

1. kp_replay cannot decode the first captures: it needs 75 ms for a verdict and 100 ms for a picture. Use `analyse.py` in phase 6.
2. The plan's capture routine delivers FFT bins (`3-capture.md`), and the likely buffer is 512 us and not 1 ms. That is still enough for phase 6.
3. A 100 us capture (phase 5) can show power and spectrum but never line sync.
4. About 6 stitched pictures a second is too high at the plan's 5M words/s: about 1, at most 2.6.
5. "Spectrum peak near 5785 MHz" is a poor test: the peak of an FM video spectrum follows the picture (it was 1.5 MHz off in a clean
   example). The tool uses the middle of the spectrum.
6. The distance table may end too early. With an assumed 7 dB noise figure the floor in 18 MHz is about -94 dBm, so -82 dBm at 256 m is
   still 12 dB of SNR and sync would hold. Be ready to go further, or to use an attenuator or lower VTX power.
