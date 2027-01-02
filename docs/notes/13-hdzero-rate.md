# 13. HDZero: can the chip deliver enough samples? (2027-01-02)

Live HDZero feed on R1 (5658), 720p60. Installed phase 8 image, not changed. Scripts: `fw-patch/experiments/hdz/` (run from one folder on the Switch; the analysis needs numpy and kepyur next to this repository).
EVM = constellation error of our own small demodulator, lower is better; pure noise reads about -9 dB. **No picture was decoded.**

## Answer
- **40 MS/s: only in bursts.** 20,000 samples in about 500 us, into the chip's own memory. Frames leave at one in 1.16 us (note 11), 25.8 MS/s at most. The PCIe link (2.5 GT/s, one lane) is not what limits it.
- **40 MS/s is not needed.** HDZero fills 23.4 MHz (889 carriers of 26.37 kHz). kepyur samples at 40 because the RTL8812BU has only 80 MHz >> N, and goes to 27 at once.
- The resampler takes any rate between 20 and 40 (`slow` = 4, `limit` = n: 40 x 1.5025 x 32 / n at 5658).

## Rate against quality (short captures, tuned on the carrier, antenna 1, median of 3)
| MS/s | 40.0 | 26.9 | 24.8 | 24.2 | 23.6 | 22.5 |
|---|---|---|---|---|---|---|
| EVM, dB | -21.8 | -21.9 | -21.9 | -21.7 | -21.4 | -14.1 |

- The 20 MHz filter is 13 dB down at the outermost carriers; the noise goes down with it, so it costs 2-4 dB there.
- Tune on the carrier. 3 MHz beside it, as for analog, loses the far edge.
- The true rate at 5658 is 0.052 % above nominal. Without correcting that nothing demodulates.

## Without a break (op 15, 12,288 frames, about 15.6 ms)
- 22.4, 22.7, 23.0, 23.2, 23.6, 23.8 MS/s: no stalls, least lead 2,850-3,030 words at each, so not near the limit yet.
- `long_run()` gives up above about 24 MS/s (its check for the rate not being taken). At 23.8 it did so once.

## The damaged first word of each frame can be restored
- I is intact. Of Q only bits 8-11 are zero; the low 8 bits and bits 12-15 (sign) are right. So Q is exact while it stays within -256..255.
- Same recording: interpolated -12.2 dB, restored -16.4 dB. Afterwards that sample is as good as its neighbours.

## Short captures and streams in turns (feed weaker than above)
| round | 40 MS/s short | 23.6 short | 23.6 stream |
|---|---|---|---|
| 1 | -20.7 | -19.8 | -18.8 |
| 2 | -20.9 | -20.2 | -18.4 |
| 3 | -21.9 | -21.1 | -18.5 |

The stream is 1-2.6 dB worse than a short capture at the same rate. Not explained; 0.7-3.7 % of its samples were beyond +-256, where the restoring has to guess.

## Open
- 24.5-25 MS/s without a break: needs the 24 MS/s check changed.
- A frame is 16.67 ms. One command holds 15.6 ms and a call took 17.3-19.9 ms, so parts of each frame are missing now.
- Jumps in the packet buffers: about 4 places in a stream, some 2 us lost at each restart.
- Processor time of the HDZero decoder on the Switch: not measured.

## Later the same night: one second without a stall, 60 whole pictures
Changed firmware (op 17: one command streams round and round the 4 MB, a thread on the console reads behind it), not merged yet. R1, antenna 1, gains 5,0,3,1,3,0,0.

- With the 24 MS/s check out of the way, 15 ms streams: 24.8 MS/s as steady as 23.6 (least lead 2,840-2,900); 25.1 and 25.4 no stall, lead 2,500 and 2,240; 25.8 stalls.
- Op 17 at 24.8 MS/s for 20, 50, 200, 500 and 1,021 ms: no stalls, least lead 2,730-2,780 at every length, reader never more than 700 of 32,768 frames behind. The command returns about 1 ms after the stream ends. No chip timeout.
- **The 1,021 ms recording, decoded on the PC: 60 pictures, 5,400 of 5,400 rows, none dropped.** EVM -17.6 dB. Looked at: a clear colour picture with wrong blocks all over it and about five short streaks a picture.
- The streaks fit the recorder's restarts: 651 in the second, in close pairs, some 2 us lost at each.
- Decoder on the Switch, made-up signal: all pictures right, but 3.8 of 4 cores and 1.6 s for 1 s of signal (1.43 GHz read right after). The resampler from 24.8 to 27 MS/s alone takes 1.2 cores.
- Idea: sample at 25.3125 MS/s, then a symbol is 990 samples and nothing has to be resampled. Needs a finer rate setting in the firmware.
- Correction to the table above: most of the stream's loss came from restoring the first word wrongly where Q was beyond +-256, the rest from different levels. An interpolating filter that picks among the eight candidates cures most of it.

## Live, and in the app (same night, R1, one room, antenna by itself)
- Decoder made faster for the Switch: resampler with 8 taps and NEON, samples no longer copied four times on their way, three hot loops by hand. CPU for 1 s of signal: 4.5 s at first, 3.0, now 2.8 (five threads, recording of the night, old-new-old-new for the last step).
- Did **not** help: a least-squares resampling filter (0.3 dB worse on the real signal), larger pieces between threads, a ring of 0.5 MB instead of 4 MB.
- Gain: the same feed at a level of 11-25 gave 28 pictures in 9 s, at 85-170 it gave 54-59 a second (EVM -19 to -20 dB). Two different builds, so not a clean comparison.
- What the firmware says its gain is (0x716) is not the same each time: 5,6,2,2,6 and 5,6,5,1,6. Gains sent in full, from a fixed ladder. Level by steps down: 3: 1766, 5: 953, 7: 548, 8: 280, 10: 152, 12: 68, 14: 34, 16: 14.
- In swrx without the page: 54-58 pictures a second, nothing lost. Full screen with the page: 51-54 decoded, all of them drawn, 9 ms from decoded to drawn, 2-3 % of the signal skipped, 1-21 ms of signal waiting.
- analog -> HDZero -> analog -> HDZero on one firmware load: works, about 3 s each way. Analog was only seen to tune and record, there was no analog transmitter.
- Scan over the 12 HDZero channels: 6.6 s, found R1 and nothing else.
- Correction: "drawn" above is what was handed to the window. `dev/rate.py` saw 39.8 changes a second on the screen (once).
- Wrong 8x8 blocks in the 1 s recording (off by more than 24 of 255, moving things included): 8.5 %.
- Not done: camera to screen delay, weak signal, other channels, hours of running.
