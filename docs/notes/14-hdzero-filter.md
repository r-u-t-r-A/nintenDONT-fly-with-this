# 14. HDZero: newer decoder, repaired holes, the receive filter, and no picture on R3

2027-01-02. All measured unless it says otherwise; sections 3 to 5 on the chip, in one room with the transmitter.

## 1. The decoder (measured on the 1 s recording of the night, R1, EVM -17.6 dB)

Wrong 8x8 blocks are those off by more than 24 of 255 against the middle of all pictures, things that moved included.

| Decoder | Wrong blocks | Off by more than 60 | Pictures |
|---|---|---|---|
| kepyur's, as it was | 8.5 % | 4.8 % | 60 |
| fpvDROID's newer one (05a1d1d, by way of m21), our changes, nothing hidden | 1.73 % | 0.92 % | 61 |
| + holes worked out (section 2), nothing hidden | 1.03 % | 0.50 % | 61 |
| + bad blocks hidden, as the app has it | 0.04 % | 0.004 % | 61 |

- **The last row flatters.** A hidden block keeps what was there before, and the scene stood still. 0.9 % of the blocks were hidden.
- The largest part came from one thing: our old decoder misread one of eight block codes, 2.4 % of the blocks of a real transmitter.
- Constellation error by carrier, from the lowest to the highest: -14 dB at the lower edge, -22 in the middle, **-9 at the upper edge**. Symbols without a hole -18.1 dB on the whole, with one -13.7 (after the repair).
- CPU on the Switch for 1 s of signal: 2.92 s (old 2.81), two runs each. The busiest thread takes 0.79 of a core (old 0.78).
- Made-up signals at 24.8 MS/s: as good as the old decoder without holes. Two holes per restart at 20 dB: 5.9e-3 of the cells wrong instead of 1.5e-2.

## 2. Holes (`swrx/hdzero/hdz/holes.cpp`)

How long the recorder was really away, measured by the pilots' slope over each restart of that recording (325 restarts, most of them double):
a double restart 78-106 samples, 92 on average; a single one 31-42. Any fraction occurs. What we expect beforehand is off by about 2 samples.
So filling the hole alone hardly helped (1.74 -> 1.67 %): the samples *after* it were in the wrong place. Each piece of the symbol now gets its own place first, by the pilots.

## 3. The receive filter

The 20 MHz filter falls by 13 dB at the outermost carriers. Tuning to 40 MHz is no way out: that tap gives 80 MS/s, far over the DMA's 25.4.

- `0x1BBF78` is the firmware's "set the receive low-pass filter": for 20, 40 and 80 MHz and each antenna one entry in the radio's sequence table (7), at 0x140/0x360, 0x141/0x361, 0x441/0x440 (antenna 1: 0x150/0x370, 0x151/0x371, 0x443/0x442). Bits 2:0, 5:3 and 16:14 are the widths of three stages, 13:6 and 24:17 calibration values.
- `0x1B3ECE`, part of a calibration, overrides the same widths by hand: **0x735 bits 10:8 and 13:11, 0x738 bits 2:0; 0x723 bits 3, 4 and 11 make them count.** Antenna 1: +0x200. It sets 5,5 (6,6 at 80 MHz) for the last two.
- Not the filter, though they look like it: 0x739, 0x73A and 0x725 (the converter's mode), 0x732 and 0x733 (transmit gain).
- Read on the chip: tuned to 20 MHz it has widths `000`, to 40 MHz `110`, to 80 MHz `220`.

**Test image `phase8f`** (`make phase8f`): phase 8, plus a width in the request's antenna field, `antenna | (0x200 | width) << 4`. It is set after the gain and put back with it, on every path, and checked. 0x715 reads the filter instead of TIMING. Nothing that transmits, no PLL, no voltage.
Checked: `make verify` (128 checks for this image), the stream model (53), the same register accesses as phase 8 when no width is asked for (30 cases), fuzzing (600).

### On the chip

Shape of the noise without a transmitter, against the middle of `000`:

| Width | At 11.7 MHz | Middle |
|---|---|---|
| `000` (as it is) | -14 dB | 0 dB |
| **`110`** | 0 dB, -5 dB at 15 MHz | -0.9 dB |
| `220` | 0 dB | -1.4 to -1.8 dB |
| a 3 or more | unusable: everything drops by 25 dB | |

R1, antenna 1, the same lower gain for all, one second each in turn (`hdzrx live --save`), wrong blocks as in section 1:

| Width | EVM | Wrong blocks, nothing hidden | Hidden, as the app has it |
|---|---|---|---|
| `000` | -15.3, -16.2 dB | 6.1, 1.9 % | 2.7, 0.07 % |
| `110` | -19.8, -19.8 dB | 0.38, 0.35 % | 0.02, 0.02 % |

- In the app, with its own gain, changing every 10 s: about -19.5 dB against -21.5. The user saw fewer speckles in every other 10 s, and 88 against 95 % of the pictures.
- No stall, no chip timeout, and the registers were as before afterwards.
- So `110` is worth keeping. **Since the same day it is in the normal phase 8**, which is byte for byte the test image: 0x715 is FILTER there, TIMING is gone, 62 bytes are free. The app asks for `110` by itself and leaves it alone with an older image. `make phase8f` no longer exists.
- A wider filter also lets in noise from beyond +-12.4 MHz, which folds back at 24.8 MS/s (up to 3 dB on the outer carriers, calculated). It costs less than it brings.

`filter.py read`, `filter.py noise OUT 5658` without a transmitter and `filter.py show OUT` on the PC repeat the first table; `SWRX_FILTER=off,110` the comparison in the app.

## 4. No picture on R3: the gaps were worked out with the wrong rate

On R3 there was a good signal (up to -18 dB) and never a picture. Four recordings of a second: 0 pictures each.

- How many samples a restart lost is the chip's time between two starts less the samples in between, so it needs the sample rate. We took the rate the chip tells, +520 ppm. **That correction was measured on R1 and is another one on every channel: -520 ppm on R3.**
- 0.1 % of the 77,696 samples between two restarts is 80 samples. The gaps after a long run came out as 118 samples; with the rate the signal itself has they are 37, as on R1 (36). The alignment by the cyclic prefix looks no further than 50.
- The receiver measured the right rate all along, and used it for everything but this. Now a `Gap` keeps the chip's raw numbers and is worked out again with the measured rate (`Gap::at_rate`).
- The same four recordings: 55 pictures each, -16.4 to -20.9 dB. Live: R1, R3, R6 and R7 give pictures.
- `hdzrx fake --off -530` has the fault without a chip (0 of 90 pictures before, 82 now) and is in `test.sh`. The stand-in had the same +520 as the real chip on R1, so it never showed.

## 5. The signal value and the percentage jumped

- One symbol in a dropout can have an error of thousands, or none that is a number. It went into the running mean as it was: +3 and +10 dB in the log, then `nan` for good. The antenna rule goes by this value, so it changed antennas every few seconds and each time lost pictures. Now one symbol counts 0.5 at most.
- 90 recordings with random damage: 49 ended above -3 dB before, none now. `nan` itself was only seen on the Switch, never made on the PC.
- What the page shows is a mean over a second (signal) and two (pictures), and a moment without lock no longer empties its bars.
