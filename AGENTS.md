# AGENTS.md

Instructions for coding agents. People should start with [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md); agents should read it too before touching `fw-patch/`, `swrx/src/chip.cpp` or `swrx/start.sh`.

## What this is

An analog and HDZero 5.8 GHz FPV receiver running on a Nintendo Switch under L4T Ubuntu. It uses the console's own BCM4356 wifi chip. A firmware patch records raw IQ and sends it by DMA into Linux memory; `swrx` (C++20) decodes NTSC and draws it.

You are probably on a PC and **not** on the Switch. Nothing below `/dev/swdma` can be tested without the console.

## Never

- Never commit Broadcom's firmware or images made from it (`*.bin`, `*.hcd`), nor recordings or screenshots of camera pictures.
- Never write passwords, private addresses, network names or MAC addresses into files. The Switch's password comes from `$SWPW`, the host from `dev/ssh.conf` (ignored by git).
- Never write to the Switch's internal storage (eMMC) or to `/lib/firmware`.
- Never reload `brcmfmac` after `Timeout on response` in `dmesg`. The kernel panics. Ask for a restart of the Switch.
- Never add code that transmits, and never touch PLL, voltage or one-time memory settings. Don't scan for wifi while the chip is tuned off-channel.
- Never weaken a check in `fw-patch/tools/` to make it pass. Find out whether the test or the firmware is wrong.

## Ask first

- Before loading a changed firmware image on a console. It can freeze it, and somebody then has to hold the power button.
- Before replacing the installed version in `/opt/swrx`. Somebody may be flying with it. Test with `dev/run.sh`, which leaves it alone.
- Before `sudo` on the user's PC.

## Build and check

Run what fits your change. All of this works on a PC.

| Changed | Run |
| --- | --- |
| `swrx/src`, `swrx/dsp` | `bash swrx/build.sh`, then `bash dev/bench/recover.sh /tmp/recover && /tmp/recover` (every row: `not within 4 s: 0 of 6`) |
| `swrx/hdzero`, `swrx/src/hd.*` | `bash swrx/build.sh`, then `bash dev/bench/hdzero.sh /tmp/hdt && /tmp/hdt` (`all as expected`; needs 1 GB). For the decoder also `bash swrx/hdzero/build.sh && bash swrx/hdzero/test.sh`, 15 s on a PC: three rows at 23.6 and 25.5 MS/s are known to fail, every row at 24.8 must pass |
| `swrx/ui` | `node --check swrx/ui/app.js`, then look at it with `python3 swrx/mock/mock.py` |
| `fw-patch` | `cd fw-patch && make -j4 verify STOCK=/path/to/stock.bin` (all parts must pass) |
| `*.sh` | `bash -n FILE` |
| `tools/fpv_ioctl.py` | `python3 tools/fpv_ioctl.py selftest` |
| `tools/analysis` | `python3 selftest.py` in that folder, about a minute (`all as expected`) |

`src/view.cpp` is mostly compiled out on x86. Changes there only get a real compile on the Switch (`dev/push.sh`, then `dev/push.sh wait`).

`make model STOCK=...` in `fw-patch` runs op 15 and 17 against a model of the chip. The emulator of `verify` does not cover command 0x719 (streaming). "verify passed" says nothing about changes to `long_run()` or `stream()`; say so in your report.

If `fw-patch/src/phase7.c`, `phase8.c`, `tune_draft.c`, `fpv_ioctl.h` or `patch.ld` changed on purpose: `make prebuilt`, and put the new hashes into `fw/SHA256SUMS`. Otherwise `fw/make-images.sh` fails or ships the old patch.

## Firmware invariants

- Register 0x40C (tail length) must not exceed the receive offset in 0x220. In use: 120 and 120.
- The last frame of every stream is 28 bytes long. Frame lengths change only while the DMA rests.
- Frame counts are multiples of 128. At most 12,288 a command in the firmware; the receiver uses up to 10,752, because three of those plus 64 KB fill the 4 MB buffer exactly.
- Streams record only in packet memory words 0x8400–0x1BFFF, short captures in 0–0x4FFF. 0x5000–0x83FF belongs to the firmware. Never call the reset at 0x1A8DFC.
- Every path out of a command gives the receive ring back, restores the registers and enables the MAC.
- Addresses are valid for firmware 7.35.252.108 only. Keep the hash check in `patch.py`.
- Patch code has no writable data; `patch.ld` enforces it.

## Receiver invariants

- The radio thread never does file I/O, never allocates large blocks and never waits for a decoder.
- Any lock the radio thread can touch is a `Mutex` from `inherit.h`, not a `std::mutex`.
- NetworkManager is off the chip *before* the firmware loads.
- Don't assume 20.0 MS/s. The rate depends on the channel (R7: 20.62 MHz) and is learnt from the TV lines (`Chip::learn`).
- The page must send `view` at least every 3 s, or the picture window goes away.
- Chromium keeps `--disable-gpu`, and our window stays in the composite overlay layer. Without either the picture stutters although every counter looks fine.

## Style

- C++20, no dependencies beyond X11 at link time; EGL and GLES are loaded at run time. The page is plain JavaScript with no build step or packages.
- Lines are long and dense in `swrx/src`. Match the file you are in and don't reformat code you aren't changing.
- Comments say why, in plain words, with numbers where there are any.
- `swrx/dsp` comes from fpvDROID, `swrx/hdzero/hdz` from fpvDROID by way of m21 (`hdz/holes.*` is ours). Keep changes there small and mark them.
- Docs: short sentences, plain words. Update `docs/DEVELOPMENT.md` when you change an interface, a setting or a limit. `docs/notes/` is a dated lab notebook: add to it, don't rewrite it.

## Reporting

- Keep measured, estimated and untested apart. Say which channel and signal strength a number belongs to.
- Pictures handed over are not pictures shown. For claims about smoothness use `dev/rate.py` on the console and ask the person watching.
- Compare versions in turns, old-new-old-new. A few dB of difference means nothing.
- If a check stopped early or was skipped, say that first.
