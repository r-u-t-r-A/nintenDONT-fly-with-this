# 7. Hardware results (2026-12-30, Switch V1, BCM4356 A3, stock hash 32a16e7b)

Measured on the console. These replace the predictions in notes 3 to 6 where they differ.

| Item | Result |
| --- | --- |
| Phases 1-3 | Pass: stock reload x3, version text, command 0x710 = FPV3; wifi scans normally after each |
| Phase 4 pointers | Phy pointer and chanspec read correctly (0xD09D after tuning) |
| Time-domain tap (0x19F = 0x40) | **Works.** Raw IQ, no FFT pattern |
| Sample rate | 40 MS/s on a 20 MHz channel (20,000 words in 511 us; confirmed by line length) |
| Word format | I = low half, Q = high half, sign-extended. **Do not negate Q**: unpack.py's default does, which puts sync at the high end. Use `--no-conj` |
| Noise, gain held | rms 34 counts; channel about 18 MHz wide |
| VTX A5, 25 mW, a few metres | SNR 31 dB (antenna 0), 29 dB (antenna 1), no clipping |
| Line sync (phase 6) | 22 of 24 captures; NTSC |
| Readout | single 312 ns/word, burst 150 ns/word (**6.7 M words/s**), burst data identical; CPU 241 MHz |
| PCIe link | 2.5 GT/s x1 |
| Phase 8, offline | 400 captures in 17.5 s -> complete 525-line picture (`first-picture-20261230.png`) |

- Stitching: the d11 microsecond timer and the camera share a line grid with 0.30 us rms error over 17.5 s (camera -46.8 ppm relative to the chip).
- Readout is slower than the 12-14 M/s estimated. At 150 ns/word one 20,000-word piece takes 3.0 ms plus 0.5 ms to capture: at most ~285 pieces/s.
  An NTSC frame is ~67 pieces without overlap, so about 4 pictures/s at the very best with planned timing, about 1/s with random timing.
- Remaining defects: dark specks at sharp bright edges (cause not investigated; the 18 MHz channel is a suspect), no colour.

Procedure: `fwload.sh phase5`, `nmcli device set wlp1s0 managed no`, link up, `tune.py wlp1s0`, wait until `info` shows 0xd09d, `grab.py wlp1s0 cap/pic 400`, then on the laptop `tools/analysis/stitch.py captures/pic`.
