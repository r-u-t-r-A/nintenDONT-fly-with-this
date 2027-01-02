# Handoff: HDZero on the Switch (2027-01-02, branch `feature/zerohd`)

**The user is not happy with the result.** They did not say which part. Ask in one short question, or start with the picture itself (1 and 2 below). They want things done, not long reports.

Read `AGENTS.md` first (its rules keep the console alive), then "HDZero" in `docs/DEVELOPMENT.md` and `docs/notes/13-hdzero-rate.md`.

## What was asked for
1. Receive HDZero (720p60, about 24 MHz wide, test feed on R1 = 5658) with the Switch's own wifi chip.
2. One app for analog and HDZero.
3. Some kind of automatic gain.

All three exist and run live. The quality is the problem.

## Where it stands

| | Measured |
|---|---|
| Pictures decoded and handed to the window, full screen with the page | 51-54 a second of 60 |
| **Changes that really reach the screen** (`dev/rate.py`) | **39.8 a second**, measured once. The same tool read 59.2 later in analog mode |
| **Wrong 8x8 blocks** (off by more than 24 of 255) in the 1 s recording, EVM -17.5 dB | **8.5 %**; off by more than 60: 4.8 %. Includes anything that moved in the scene |
| Signal skipped because the processor is full | 2-3 % in the test; more when other things run |
| Processor | about 3.3 of 4 cores, at 2.09 GHz |
| Camera to screen | never measured |

Earlier statements of "51-54 pictures on the screen" were the handed-over count and too good.

## Problems, in the order I would take them
1. **Wrong blocks and streaks.** HDZero has no error correction here, so every wrong carrier is visible.
   - The recorder restarts some 640 times a second (jumps in the packet buffers) and loses about 2 us each time: about five streaks a picture. Avoiding the jumps would remove them: see "packet buffers" in `docs/DEVELOPMENT.md`.
   - The chip's 20 MHz filter is 13 dB down at the outermost carriers, which costs 2-4 dB there. Nobody has looked for a wider filter setting.
   - EVM live is -17.5 to -20 dB. Short captures of the same feed reached -22.
   - kepyur's decoder can combine two antennas (`ants_ == 2` in `hdz/frontend.cpp`). We feed it one. Whether the chip can record both at once at this rate is unknown.
2. **Pictures lost on the way to the screen.** 51-54 handed over, about 40 seen. Repeat `dev/rate.py` several times with HDZero full screen first; its own reading costs CPU too. Then look at `view.cpp`.
3. **Real use looks worse than my test.** While the user tried both systems on several channels, 59 of some 330 log lines (2 s each) had no pictures. Some of that is the transmitter being off or on another channel. But for 17 of them (24.839 MS/s, so not R1) the EVM was often -18 to -20 dB, which means a signal was there, with **0 pictures**. Possible reasons, none checked: tuned a few MHz beside the transmitter, where the decoder locks but finds no frames; or antenna changes every 0.6 s that never let it settle. Start by logging the channel (`SWRX_RATE` line in `main.cpp` does not print it).
4. **Processor time.** The `hd-sync` thread is the limit (about 84 % of a core and waiting for one 11 % of the time). For 1 s of signal in ms: unpack 290, resample 590, sync 790, equalize 560, blocks 590.
5. **Gain and antenna (`Hd::Agc`, `Hd::tick` in `swrx/src/hd.cpp`).** The gain settles in the simulation and live. It was never compared on against off. The note's "28 pictures at a low level, 54-59 at a good one" also compares two builds, so it does not prove what the gain is worth. The antenna choice has hardly been tested.
6. **About one picture a second is lost** in the 10 ms between two 1 s recordings (the driver gives up on a command after 2 s).
7. Switching takes about 3 s, because the chip is powered up anew.

A known other way, outside this repository: an RTL8812BU adapter on USB 3 gives 40 MS/s without gaps, and kepyur decodes HDZero from it.

## Tried, no use
- A least-squares resampling filter: 0.3 dB worse on the real signal.
- Larger pieces between threads, and a sync buffer of 0.5 MB instead of 4 MB: no faster. Both were kept, as they do no harm.
- 25.8 MS/s: the DMA stalls. 24.8 is steady.

## Where things are
- `swrx/src/hd.cpp`: HDZero inside the app. `main.cpp`: who has the chip (`open_hd`, `open_chip`), setting `system`.
- `swrx/hdzero/rx/`: op 17 recordings (`chip.cpp`), gaps and threads (`receiver.cpp`), resampler (`rate.cpp`). `swrx/hdzero/hdz/`: kepyur's decoder.
- `fw-patch/src/phase8.c`: op 17. `fw-patch/tools/e40.py` is the reference for using it. Only 38 bytes of patch space are left.
- On the user's PC, beside this repository and not in git: `switch-shenanigans/hdzero-20270102/`. `s1.frames`/`s1.json` is the 1 s recording, `work/blocks.py` counts wrong blocks, `live-use-20270102.log` is the log of the user's own session. Pictures in there show the user's home: don't share them.

## Working on it
```bash
bash swrx/hdzero/build.sh
swrx/hdzero/hdzrx decode s1.json --ppm /tmp/x/a     # pictures; then: python3 blocks.py /tmp/x/a  (numpy)
swrx/hdzero/hdzrx bench s1.json                     # CPU for each stage
bash swrx/build.sh && bash dev/bench/hdzero.sh /tmp/hdt && /tmp/hdt
```
- **Limit the memory of decoder tests** on the PC (`systemd-run --user --scope -p MemoryMax=1500M -p MemorySwapMax=0 ...`). One without a limit brought the PC down. Pictures are 2 MB each: delete them.
- On the Switch the test copy is `~/hdz-test/app`. Start: `sudo bash dev/run.sh load SWRX_GAIN=1` (log: `/tmp/rx.log`). Stop: `sudo bash dev/run.sh stop`; only that gives wifi back, Quit in the menu does not.
- HDZero needs the new firmware image. `dev/push.sh` does not copy images or `fw/SHA256SUMS`: in a fresh folder run `bash fw/make-images.sh` on the Switch, with this branch's `SHA256SUMS`.
- Don't measure while a build runs on the Switch.
- The desktop icon still starts the old version in `/opt/swrx`. Ask before replacing it.

## State of the checks
- Passed: firmware `verify` and `make model`, the analog bench (`recover`), `dev/bench/hdzero`, the race checker on the Switch (decoder on the recording), no chip timeout all night.
- `swrx/hdzero/test.sh`: five rows fail, at 23.6 and 25.5 MS/s, which the app does not use. Every row at 24.8 passes. Two of the five failed before my speed changes, three came with the shorter resampling filter.
- Not done: HDZero video confirmed on a channel other than R1, weak signal, hours of running. The user has tried analog in this version; I have no measurement of it.
