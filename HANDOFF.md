# Handoff: HDZero on the Switch (2027-01-02, afternoon; branch `feature/zerohd`)

**The user wants things done, not long reports.**

Read `AGENTS.md` first (its rules keep the console alive), then `docs/notes/14-hdzero-filter.md` and "HDZero" in `docs/DEVELOPMENT.md`.

## State right now
- **Committed and pushed** on `feature/zerohd`, at the user's word. No pull request yet.
- **`/opt/swrx` is this version**, with its firmware and kernel module. The morning's is in `/opt/swrx-before-osd-20270102`. Started once from there: 58 pictures a second, nothing skipped, OSD switch, analog and back, no chip timeout.
- The Switch's battery drains while the app runs, even plugged in (98 to 79 % in 45 minutes of testing).

## The afternoon: filter, OSD, processor
- **Filter `110` is in the normal phase 8** (the image is the former `phase8f`, byte for byte) and on by itself.
- **The OSD is drawn into the picture** (`swrx/hdzero/rx/osd.cpp`), switch in the menu's Picture tab. The user has seen it live and says it is right, blinking included.
- **Processor.** Live on R7, full screen, installed version against new, in turn:

| | Installed | New |
|---|---|---|
| Transmitter cool, without the 16-bit samples yet | 52.1, 52.6 pictures/s, 84, 89 ms/s skipped | 57.9 pictures/s, 21 ms/s skipped |
| Later, without the 16-bit samples yet | 46.6, 47.2 pictures/s, 155, 213 ms/s | 52.6-53.7 pictures/s, 74-79 ms/s |
| **As it is now** | 46.7, 47.7 pictures/s, 152, 139 ms/s | **58.8, 60.3 pictures/s, 10, 0 ms/s** |

  Why everything got slower in between is not known. Not the clock (1785 MHz) nor heat (48 degrees), nor the transmitter (restarted, signal as before: -20 dB); large memory pages helped a little at most (66 against 79 ms/s).
- What helped: the reader looks 1000 and not 4000 times a second and reads through the cache (`kmod/swdma.c`); pilots fetched once per symbol; 16-bit samples up to the resampler. CPU for 1 s of signal: 3.22 -> 2.70 s. No use: thread priorities.
- **With the menu open** the preview goes through the browser, which takes 30 % of a core more.

## What changed in the morning
| | Before | Now |
|---|---|---|
| Wrong 8x8 blocks in the old 1 s recording, nothing hidden | 8.5 % | 1.03 % |
| Pictures on R3 (and other channels than R1) | none | 54 of 60 a second |
| Signal bars and percentage | jumped, then stuck on "not a number" | averaged, and one bad symbol cannot break them |

- Decoder: fpvDROID's newer one, by way of m21. Ours on top: holes at restarts worked out (`hdz/holes.cpp`), bad blocks hidden.
- No picture on R3: gap lengths were worked out with a sample rate that only fits R1 (`Gap::at_rate` in `rx/stream.cpp`).
- Signal value: bounded per symbol (`bounded` in `hdz/frontend.cpp`). It also drives the antenna choice, which changed every few seconds because of it.

## Next, in the order I would take it
1. Watch an analog transmitter with this version: it has only been started without one.
2. If more room is needed: `hd-equalize` is the tightest thread, 88 % of a core live.
3. **Gain changes often when people move about** (level 20 to 250 within seconds). Each change costs a picture or two. `Hd::Agc` in `swrx/src/hd.cpp`.
4. The percentage starts low after tuning (53 %) and takes some 6 s to climb: the first second counted is not a whole one.
5. About one picture a second is lost in the 10 ms between two 1 s recordings.
6. Changes that really reach the screen: 39.8 a second, measured once with the old version (`dev/rate.py`), and perhaps too low for a still scene.

Known limit: a 1080p30 transmitter would be shown as 4:3.

## Tried, no use
- A least-squares resampling filter: 0.3 dB worse on the real signal.
- Larger pieces between threads, and a sync buffer of 0.5 MB instead of 4 MB: no faster. Both were kept, as they do no harm.
- 25.8 MS/s: the DMA stalls. 24.8 is steady.

- Retuning to 40 MHz for the wider filter: that tap gives 80 MS/s, far too much.

## Where things are
- `swrx/src/hd.cpp`: HDZero inside the app. `main.cpp`: who has the chip (`open_hd`, `open_chip`), setting `system`.
- `swrx/hdzero/rx/`: op 17 recordings (`chip.cpp`), gaps and threads (`receiver.cpp`), resampler (`rate.cpp`). `swrx/hdzero/hdz/`: the decoder.
- `fw-patch/src/phase8.c`: op 17; `fw-patch/tools/filter.py` measures the filter.
- On the user's PC, not in git: `switch-shenanigans/hdzero-20270102/`. `s1.*`: the old 1 s recording. `filter/`: R1, filter off and `110`, two each. `r3/`: the same on R3. `work2/`: scoring (`score.py`), random damage (`fuzz.py`), today's live log, and the scripts for recording and installing. **The pictures in them show the user's home: don't share them.**
- On the Switch: `~/hdz-test/polish` (the newest), `rep.sh MHZ TAG=DIR ...` (starts copies in turn, full screen, and measures), `~/hdz-test/app` (test copy, same as installed), `~/hdz-test/fw8f` (test image; `load.sh` loads it, `rec2.sh MHZ FILTER` records with both filters and starts the app again), `~/hdz-test/new` (`hdzrx`).

## Working on it
```bash
bash swrx/hdzero/build.sh && bash swrx/hdzero/test.sh
swrx/hdzero/hdzrx decode r3/w1101.ring --no-hide          # add --raw | python3 -I score.py for wrong blocks
bash swrx/build.sh && bash dev/bench/hdzero.sh /tmp/hdt && /tmp/hdt    # the first one is needed: the test links its objects
```
- **Limit the memory of decoder tests** on the PC (`systemd-run --user --scope -p MemoryMax=1500M -p MemorySwapMax=0 ...`). One without a limit brought the PC down.
- Test copy on the Switch: `sudo bash dev/run.sh load SWRX_GAIN=1 SWRX_HDDUMP=1` (log: `/tmp/rx.log`), or `keep` for the firmware that is loaded. Stop: `sudo bash dev/run.sh stop`; only that gives wifi back, Quit in the menu does not.
- Building the app on the Switch takes 2.5 minutes, longer with the app running. Don't measure meanwhile.
- `dev/push.sh` does not copy firmware images: in a fresh folder run `bash fw/make-images.sh` on the Switch.

## State of the checks
- Passed in the afternoon: firmware `make verify` (all parts), stream model, `same.sh` 30 of 30, fuzzing 600, `mutants.sh` 15 of 15, `e40_test.py` 26 of 26 (run it alone: it is a real-time test), `dev/bench/hdzero`, `recover` (analog). No chip timeout live.
- `swrx/hdzero/test.sh`: three rows fail, at 23.6 and 25.5 MS/s, which the app does not use. All others pass.
- 90 recordings with random damage: 1270 pictures, 1273 with the morning's version; a few more or less each time. No signal value that is not a number.
- Not done: weak signal, flying, hours of running, PAL, an analog picture with the new version and kernel module (the chip delivers samples there, nobody was sending).
