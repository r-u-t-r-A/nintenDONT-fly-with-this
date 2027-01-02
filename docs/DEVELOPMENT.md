# Developer guide

This is the document I would have wanted on day one. It explains how the receiver works, how to build and test each part, and which mistakes will crash your console. If you only read one section, read [Rules that keep the console alive](#rules-that-keep-the-console-alive).

- [The idea in five minutes](#the-idea-in-five-minutes)
- [Where things are](#where-things-are)
- [Rules that keep the console alive](#rules-that-keep-the-console-alive)
- [Setting up](#setting-up)
- [The everyday loop](#the-everyday-loop)
- [The firmware patch](#the-firmware-patch)
- [The kernel module](#the-kernel-module)
- [The receiver](#the-receiver)
- [The page](#the-page)
- [Testing and measuring](#testing-and-measuring)
- [When something is wrong](#when-something-is-wrong)
- [What we learnt the hard way](#what-we-learnt-the-hard-way)
- [What is left to do](#what-is-left-to-do)

## The idea in five minutes

An analog video transmitter sends an FM signal some 18 MHz wide. The Switch's wifi chip, a Broadcom BCM4356, has a perfectly good 5 GHz receiver for that. It just insists on looking for wifi in it.

The chip does have a leftover from the factory, though: a "sample collector" that writes raw converter samples into the chip's packet memory. It is meant for short snapshots. We use it to record television.

The trouble is getting the samples out. An NTSC picture needs about 20 million samples a second without gaps, which is 80 MB/s. Reading the packet memory word by word through the CPU gives around 27 MB/s, and only while nothing is being recorded. That got us one or two pictures a second.

The way out is to let the chip think it has received wifi packets:

```
 antenna ──► converter ──► sample collector ──► packet memory (a ring of ~610 buffers)
                                                     │
                      our patch makes 120-byte "received frames"
                      whose contents are the samples in there
                                                     │
                                        the chip's own receive DMA
                                                     ▼
                                    4 MB of Linux memory (kmod/swdma.ko)
                                                     │
                            swrx: unpack ─► FM demodulate ─► line lock ─► colour
                                                     ▼
                              its own window on the screen, over the page
```

Making a frame takes 1.16 µs. It holds 30 samples, which is 1.49 µs of signal. So sending is faster than recording, both run at once, and nothing gets lost. That margin of 25 % is what the whole project stands on.

A recording can't go on forever, so each one covers **the visible part of one TV field**, about 15 ms. The gap between two commands falls into the invisible lines at the top of the picture, where nobody misses anything.

A few numbers worth remembering:

| | |
| --- | --- |
| NTSC line | 63.56 µs, 15,734 a second, 14,385 of them visible |
| NTSC field | 16.68 ms, 59.94 a second |
| Sample rate | 20.0–20.1 MHz on R1 and R3, **20.62 MHz on R7**. It depends on the channel |
| One recording | up to 10,752 frames of 30 samples |
| Tuning range | 5645–5925 MHz |

## Where things are

| Folder | What it is |
| --- | --- |
| `fw-patch/` | Our patch for the wifi firmware, in C, plus the tools that apply and check it |
| `fw/` | Makes the finished images from your copy of the firmware, and loads them |
| `kmod/` | `swdma`, a tiny kernel module: 4 MB of memory the chip may write to |
| `swrx/src/` | The receiver, C++20 |
| `swrx/dsp/` | The colour and picture decoder, taken from fpvDROID |
| `swrx/hdzero/` | HDZero. `hdz/`: the decoder, taken from fpvDROID. `rx/`: from the chip's recordings to what it wants. Also builds `hdzrx`, a program of its own for recordings and tests |
| `swrx/ui/` | The page: menu, channel list, on-screen display. Plain JavaScript, no build step |
| `swrx/mock/` | A stand-in for the receiver, so you can work on the page without a Switch |
| `swrx/tests/`, `dev/` | Test programs, and scripts to build and measure from a PC |
| `tools/` | Talking to the firmware by hand, and analysing recordings |
| `docs/notes/` | The lab notebook, in order, dead ends included. See its [index](notes/README.md) |

The language border is simple: the patch only knows words, frames and microseconds. Everything that knows about television lives in `swrx`.

## Rules that keep the console alive

Each of these cost at least one crash.

1. **After a chip timeout, restart the Switch. Never reload the wifi driver.** You see it as `Timeout on response for query command` in `dmesg`. Reloading `brcmfmac` in that state takes the kernel down with it.
2. **Never write to the internal storage (eMMC), and never change `/lib/firmware`.** Images are loaded through the kernel's firmware search path instead. Whatever you break is gone after a restart.
3. **The tail length (register 0x40C) has to fit into the receive offset.** The DMA puts the last 0x40C bytes of a frame in *front* of it. With 120 and an offset of 120 it works. With 240 the DMA never sends anything and the chip dies.
4. **The last frame of a stream must be a short one (28 bytes).** The body of a long frame only leaves when another frame follows.
5. **Never change frame lengths while the DMA is moving.** Wait until it rests.
6. **Never reset the packet memory** (firmware function 0x1A8DFC), and never record over words 0x5000–0x83FF. The firmware keeps its own things there. Streams use 0x8400–0x1BFFF, the old short captures 0–0x4FFF.
7. **Never leave the MAC suspended between two commands.** The firmware's watchdog restarts the radio after a while, on a frequency that isn't ours. Go quiet with op 13 instead, *after* tuning.
8. **No loops inside the firmware that can run for long.** One of our early ones froze Linux altogether.
9. **Receive only.** Nothing here transmits video. Don't start a wifi scan while the chip is tuned beside the wifi channels, because a scan does transmit. Leave voltages, PLL settings and the one-time memory alone.

If the console stops answering, hold the power button for 12–15 seconds and boot again. That has always been enough so far.

## Setting up

**On the Switch** you need L4T Ubuntu Noble with kernel `4.9.140-l4t`, installed as in the [README](../README.md). The build needs `g++`, `make`, `python3`, the X11 development files (`libx11-dev`, `libxext-dev`) and the kernel headers, which should already be in `/usr/src`. Then `bash setup.sh` builds everything in place. Do that once in `~/switch-analog-fpv` before you use the scripts in `dev/`: they expect the images and the module to be there. `rsync` is needed on both sides.

**On your PC** (Linux) you need:

- `g++` with C++20 for the receiver's bench. It builds on x86 too.
- `arm-none-eabi-gcc`, but only to change the firmware patch.
- Python 3, with `numpy` for the analysis tools.
- `node` if you want to syntax-check the page.

**Connecting the two.** A USB-C cable is enough, no network needed: the Switch shows up as a network card. Install `openssh-server` on it once, then on the PC:

```bash
cp dev/ssh.conf.example dev/ssh.conf      # fill in your user name; git ignores this file
bash dev/usb.sh                           # sets up the PC's end; the Switch is 192.168.55.1
read -rs SWPW; export SWPW                # the Switch's password, for this terminal only
```

An SSH key is nicer than a password, but `sudo` on the Switch will still ask, hence `SWPW`. Don't write it into a file. It will end up in a commit.

## The everyday loop

```bash
bash dev/push.sh && bash dev/push.sh wait     # copy what changed, build on the Switch
ssh -F dev/ssh.conf switch                    # then, over there:
cd switch-analog-fpv
sudo bash dev/run.sh load SWRX_RATE=1         # run this copy instead of the installed one
tail -f /tmp/rx.log
sudo bash dev/run.sh stop                     # stop it, wifi comes back
```

`load` loads the firmware anew and takes about 10 seconds. `keep` skips that, which is fine when only `swrx` changed. When in doubt, use `load`.

`push.sh` stops the receiver before building. That isn't politeness: a build next to a running receiver gets almost no CPU time and seems to hang.

The installed copy in `/opt/swrx` isn't touched by any of this. When you are happy with a version, `sudo bash swrx/install.sh` replaces it.

## The firmware patch

### Building it

There are two ways, and they give the same bytes:

- `bash fw/make-images.sh` puts the ready-compiled patch from `fw-patch/prebuilt/` onto your firmware. This is what `setup.sh` does. It needs only Python.
- `make` in `fw-patch/` compiles the patch from source first. Put a copy of the Switch's `/lib/firmware/brcm/brcmfmac4356A3-pcie.bin` there as `stock.bin`, or pass `STOCK=/path/to/it`.

`patch.py` refuses anything but version 7.35.252.108 with the SHA-256 it knows. The patch calls firmware functions by address, so on any other version it would jump into nowhere. Another version means finding every address again.

The reference images were built with GCC 15.2. Another compiler gives different bytes, which isn't wrong as such, but then it is a new image and deserves a full test.

**Broadcom's firmware is not ours to publish.** That goes for `stock.bin` and for the finished images. `.gitignore` covers `*.bin`; please don't force them in.

### How it gets in

The patch sits right behind the original image, at 0x20E7E0. The start of the firmware's heap moves up to make room, and the pointer to its ioctl handler points to us. Commands we don't know go on to the original. Apart from these two words and the version text no byte of Broadcom's code changes. [Note 5](notes/5-patch.md) lists every one of them.

There are several "phases" because it grew step by step. Phase 8 is the one in use. Phase 7 is the fallback for a Switch without the kernel module: no DMA, a few pictures a second. Phases 2 to 6 are only there for the checks.

### Commands

They go through `brcmfmac`'s vendor command (nl80211), as root. `tools/fpv_ioctl.py` speaks them from Python and `Chip::io` from C++.

| Number | Name | What it does |
| --- | --- | --- |
| 0x710 | MAGIC | Answers `FPV3`. Is the patch alive? |
| 0x711, 0x712 | INFO, REGS | Pointers, channel, radio registers |
| 0x713 | CAPTURE | One short recording |
| 0x714 | READ | Read packet memory. Phase 8 reads all of it, received wifi packets included, so think before sharing a dump |
| 0x715, 0x716 | FILTER, GAIN | The receive filter's registers (phase 7: TIMING, read speed); receive gains in use |
| 0x717 | GRAB | Record at a given time and return packed samples (the old, slow way) |
| 0x718 | TUNE | Any frequency from 5645 to 5925 MHz; 0 goes back to normal |
| 0x719 | streaming | See below |

0x719 has an `op` field:

- **op 13 / op 12**: quiet on and off. Quiet means the chip hears no wifi packets, so nobody but us takes buffers.
- **op 11**: short recordings, up to four a command. Also used to learn the order of the packet buffers.
- **op 15**: one long recording, up to 12,288 frames. This is the one analog video uses. The code is `long_run()` in `phase8.c`.
- **op 17**: the same without an end, for HDZero. It goes round and round the 4 MB buffer while a thread on the console reads behind it. One command may take 1.8 s at most, because the driver gives up after 2 s; the receiver asks for 1 s at a time. A word in the chip's memory ends it early. The firmware refuses what does not fit. `fw-patch/tools/e40.py` is the reference for how to ask and how to read.

### The packet buffers, or why there are "jumps"

The packet memory is handed out in buffers of 128 words. After loading the firmware they come in rising order, except for two places where the order jumps. The sample collector only knows how to write straight ahead. At a jump it has to be stopped and started again at a new address, which costs 2–3 µs.

If that happens in the middle of a line, the line is damaged, and always at the same spacing. It looks like a tear. So the receiver tells the firmware when a line starts and how long it is (`g.when`, `g.rstart`, `run[]`), and the restart is put 0.9 µs into a sync pulse, where there is no picture.

This is also why **NetworkManager must be off the chip before the firmware loads**. A single wifi scan at that moment shuffles the buffers, and you get around 50 jumps instead of 2. The receiver then gives up on long recordings and falls back to short ones. `start.sh` and `dev/run.sh` take care of it.

### Checking it before it runs

```bash
cd fw-patch && make -j4 verify
```

This compares every changed byte, disassembles the patch and runs it in an emulator together with Broadcom's own heap code. All 370 checks have to pass; it takes about 20 seconds. `dev/fw.sh` runs them and uploads the image only if they do.

**What the checks don't cover:** the streaming command 0x719. It lives from the timing of real hardware, which the emulator doesn't have. Changes there have to be tried on the console, in small steps, with your work saved.

## The kernel module

`swdma.c` is some 90 lines. It allocates 4 MB of coherent memory on behalf of the wifi chip and shows it as `/dev/swdma`, for root only. Reading the device gives the bus address, mapping it gives the memory. It never talks to the chip.

Mapped from 4 MB on, the same memory comes once more, read only and cached. Reading it that way is 2.5 times as fast, but shows old data unless the reader first throws away what the cache has of that place (`Dev::refresh` in `hdzero/rx/chip.cpp`). HDZero uses it, checks it at the start and after every piece, and goes back to the slow way if it ever is wrong or the module is an older one. `hdzrx memtest /dev/swdma` measures both.

`bash kmod/build.sh` builds it on the Switch. The script looks longer than you would expect because L4T's header package ships helper programs for x86-64, which a Switch can't run. It makes a copy of the headers and rebuilds those helpers.

The module fits exactly one kernel. **After a kernel update, build it again** and reinstall. If you forget, nothing breaks, but the receiver quietly uses the slow way and shows only a few pictures a second.

## The receiver

One process, `swrx`, running as root. Follow a field through it:

1. **Radio thread** (`main.cpp`, `Chip::long_stream` in `chip.cpp`). Real-time priority 5. Works out when the next field starts, picks a stretch of packet buffers and sends op 15. It mostly sleeps. If it wakes up late, the top rows of a field are gone.
2. **Follower** (`Chip::follow`). Real-time priority 4. Watches the frames arrive in the 4 MB buffer. It finds out by a mark it wrote into every 64th frame beforehand: once the mark is overwritten, the data is there. It cuts the stream into overlapping pieces of 27,500 samples, so decoding starts while the field is still being recorded.
3. **Decoders** (`StreamPool` in `worker.h`). Four threads at nice −10. Each takes a piece, unpacks and demodulates it, finds the line syncs and compares them with the lock.
4. **The lock** (`Stitcher` in `stitch.cpp`). Knows which line of which field is on air at any chip time. After a loss it remembers its place for 10 seconds, because the camera's clock kept running even if we couldn't hear it. A new place only counts once three pieces agree on it.
5. **Drawing** (`Direct` in `direct.cpp`). Turns each line into a picture row, with NTSC colour. `Direct::field` plans the next recording. `Direct::check` now and then reaches over the vertical sync to make sure the picture's height is still right.
6. **The screen** (`view.cpp`). As soon as a field is complete, it goes out through OpenGL ES.

Three more files: `flow.cpp` hides missing rows by following the camera's motion, and is only used on the slow way now that hardly any are missing. `web.cpp` is a small HTTP and WebSocket server. `inherit.h` is a mutex with priority inheritance; use it (`Mutex`) for every lock the radio thread might wait for.

### HDZero

`set system hdzero` switches over, `set system analog` back, without loading firmware again. While HDZero is on, `Hd` (`hd.cpp`) has the chip and everything above rests. The channel goes on; the change takes about 3 seconds, because the chip is powered up anew.

HDZero is digital (OFDM, 23.4 MHz wide), so it has to be recorded without a break: 24.8 MS/s with op 17. Threads, in order: a real-time reader copies the frames into a ring (`rx/chip.cpp`) → unpack → resample to 27 MS/s and close the gaps (`rx/receiver.cpp`) → sync → equalize → two threads for the picture blocks → the same window as analog. Good to know:

- **The flight controller's OSD** comes beside the picture as characters (MSP DisplayPort), on a data link of its own (`hdz/datalink.cpp`). `rx/osd.cpp` draws it into the finished picture with the goggles' font (`ui/osd-font.bmp`) and layout, so it is in the window, the page and clips alike. `set osd 0` or the menu's Picture tab turn it off.
- **It needs most of the processor**, about 3 of 4 cores. Up to the resampler everything is 16-bit whole numbers, which is what made room; `RX_PLAIN` builds the plain version of that code, and both must give the same numbers. When it falls more than 60 ms behind it skips ahead to 10 ms, so the delay stays short. Each skip costs a picture or two.
- **The recorder restarts some 640 times a second** and loses about 2 µs each time. Gaps up to 3.3 ms keep their place in the picture. Where only a part of a symbol is missing, `hdz/holes.cpp` works it out from the rest.
- **Blocks received badly are hidden**: they keep what was there before, for ten rows of blocks at a time (`Hide` in the decoder). `SWRX_RATE` tells how many.
- **Between two recordings 10 ms are missing**, which costs about one picture a second.
- **Gain** (`Hd::Agc`): a ladder of 18 steps, some 55 dB. Too strong: down at once. Too weak: up when it lasts for three readings. The aim is a level of 58–130. **Antenna**: the other one is tried when the signal stays bad for 0.6 s, or good without a picture for 3 s, and never within 1.5 s of a change of gain.
- HDZero sits exactly on its channel. Analog tunes 3 MHz beside it.

NTSC uses the fast way described here. PAL goes through the older path and hasn't been tried with a real PAL camera.

### Settings for testing

Environment variables. Give them to `dev/run.sh` after `load` or `keep`.

| Variable | Effect |
| --- | --- |
| `SWRX_RATE=1` | Every 2 s: lines received, pictures, dropped pieces. `run.sh` always sets it |
| `SWRX_DELAY=1` | Delay inside the receiver, step by step |
| `SWRX_LATE=1` | Each field that started late, and what held it up |
| `SWRX_GAIN=1` | Level and gain; for HDZero each change of gain and antenna |
| `SWRX_HDDUMP=1` | HDZero: when there is a good signal but no picture for 1.5 s, the last second goes to `/dev/shm/hdz-N.ring` and `.txt` (134 MB, at most 3). `hdzrx decode hdz-N.ring` plays it |
| `SWRX_FILTER=off` | HDZero: the receive filter's width, `110` by itself. `off`: as Broadcom has it. `off,110`: each for 10 s in turn ([note 14](notes/14-hdzero-filter.md)) |
| `SWRX_CALLS=1`, `SWRX_FIELDS=1` | Details of the commands and of single recordings |
| `SWRX_LOST=1`, `SWRX_TRACK=1` | Pieces the lock turned down; the lock's work |
| `SWRX_FADE=ms[,1]` | Test: noise instead of signal for that long, every 5 s. `,1` also throws the lock off its place |
| `SWRX_LONG=n` | Frames in a recording, default 10752. 0: short recordings only |
| `SWRX_EARLY=0` | Decode only when a recording is complete |
| `SWRX_VSYNC=1` | Wait for the screen's refresh: no tear line, up to 16 ms more delay |
| `SWRX_VIEW=0` | Let the browser draw the picture |
| `SWRX_MEND=0/1` | Motion repair (`flow.cpp`) off or on |
| `SWRX_NO_DMA=1` | Pretend the kernel module isn't there |
| `SWRX_MORE=n`, `SWRX_NOAIM=1` | Short recordings: how many a command; don't aim at missing rows |
| `SWRX_ROWS=FILE`, `SWRX_DUMP=FILE`, `SWRX_DUMPLOST=FILE` | Save rows, samples or refused pieces for the bench |
| `KEEP_FW=1`, `PAGE_ARGS=...` | For `start.sh`: keep the loaded firmware; more arguments for Chromium |

Files saved this way show whatever your camera saw. Keep them out of the repository.

## The page

`swrx/ui/` is a normal web page in a full-screen Chromium. It gets the status and, if needed, pictures over a WebSocket on port 47800 of the Switch itself, and sends short text commands: `watch 5880`, `stop`, `scan`, `set colour 0`, `set system hdzero`, `view X Y W H`, `quit`.

`view` takes up to eight more rectangles, `view X Y W H  x y w h  x y w h ...`, counted from the picture's corner. They are cut out of our window, so that the page can have something on top of the picture. What shows there is the page itself, without transparency. Try it on a PC with `tests/holes.cpp`.

**Somebody else's page.** `station.sh` starts the receiver without our page, for the [ground station](https://github.com/r-u-t-r-A/ardupilot-web-gcs) page at `http://127.0.0.1:47900`. `swrx --origin` names that one page as allowed; any other site is still turned away.

You don't need a Switch to work on it:

```bash
python3 swrx/mock/mock.py          # then open http://127.0.0.1:8088
```

`http://127.0.0.1:8088/mock?state=nosignal` switches what the mock pretends. Its docstring lists the states.

**Who draws the picture?** Usually `swrx` itself, in a window lying over the page, because the way through the browser added a lot of delay (120 ms from camera to screen in total). The page says where the picture belongs and repeats that at least every 3 seconds. If the page dies, the window goes away by itself. While the menu is open, a picture is held, a clip is being recorded or the colours are adjusted, the page draws.

Two details look odd in `start.sh` and `view.cpp`, and both are needed:

- Chromium runs with `--disable-gpu`. With GPU drawing it swaps whole buffers past our window, and the picture stutters.
- Our window lives in the X composite *overlay* layer. As a normal window, compiz passed on only 29 of our 60 pictures a second.

## Testing and measuring

**On the PC**, without hardware:

```bash
bash swrx/build.sh                                      # does it compile?
bash dev/bench/recover.sh /tmp/recover && /tmp/recover  # recovery after a signal loss, artificial NTSC
(cd fw-patch && make -j4 verify)                        # firmware checks
python3 tools/fpv_ioctl.py selftest
(cd tools/analysis && python3 selftest.py)             # about a minute, ends with "all as expected"
```

The recovery bench should say `not within 4 s: 0 of 6` in every row, with times of up to about 50 ms.

**On the Switch**, with a transmitter on:

| Question | How | Good |
| --- | --- | --- |
| Do all lines arrive? | `SWRX_RATE=1`, look at `lines` in the log | above 14,200 a second |
| Do they reach the *screen*? | `DISPLAY=:0 python3 dev/rate.py` | about 60 changes a second |
| How long inside the receiver? | `SWRX_DELAY=1` | last line to picture about 4 ms |
| Camera to screen? | Film a stopwatch, photograph both | about 20 ms |
| How fast does it recover? | `sudo bash dev/fade.sh 24 100 1000 1000,1` | below 100 ms |
| Spectrum and status as text | `python3 dev/spec.py 5 "watch 5880"` | |
| Firmware stream alone, no receiver | `fw-patch/tools/e32.py`, then `dec32.py` on the PC | all segments on one line grid |

Some habits that saved us from fooling ourselves:

- **Look at the screen as well.** Our counters once said 60 pictures a second while the person in front of it saw a slide show. Both were right: we counted pictures handed over, not pictures shown.
- **Compare old and new in turns** (old, new, old, new). The signal changes by several dB when somebody walks through the room.
- **Don't trust a check that ended early.** For a while our notes said "147 checks passed, 1 known failure" about the firmware. In truth the script had stopped half-way.

## When something is wrong

| What you see | Likely reason |
| --- | --- |
| Black screen, "The firmware did not load" | `dmesg` tells. After a chip timeout: restart the Switch |
| A few pictures a second | The slow way. Is `/dev/swdma` there? Is the module built for `uname -r`? |
| About a third of the lines, many jumps in the log | NetworkManager got to the chip first. Use `run.sh load`, not `keep` |
| Missing lines at constant spacing | Recorder restarts outside the sync pulse. Look at `run[5]`, `g.when` and `g.rstart` |
| Top rows missing in some fields | The radio thread woke up late: `SWRX_LATE=1` |
| Stutter although the log says 60 | Chromium's GPU drawing or the compositor. Check with `dev/rate.py` |
| No picture after the transmitter was off | `SWRX_GAIN=1`. With no signal, the gain must not run down to its end |
| `Exec format error` while building the module | The x86 helpers. Use `kmod/build.sh` instead of plain `make` |
| Bands of wrong colour | Known and unexplained, seen at about 30 dB. Older versions have it too |

## What we learnt the hard way

**The obvious function was the wrong one.** The firmware routine that looks like "capture samples" records the output of the FFT. The raw signal needs another tap ([note 3](notes/3-capture.md)).

**One register held the key, twice.** For hours no long frame would leave the chip, until it turned out that 0x40C is the length of the *tail* that goes in front. Later the same register made it possible to build and send frames at the same time. That step took us from 65 % of the lines to 97 %.

**Missing lines were better cured than hidden.** A lot of work went into motion compensation to paper over the gaps. It looked decent. Then the lines simply arrived, and now it is switched off.

**The last percent was scheduling, not radio.** One field in ten started late because the radio thread waited for a lock whose owner had been pushed off the CPU by the browser. That is textbook priority inversion, and `inherit.h` is the textbook cure.

**The person watching beats the log.** "The missing lines are always the same distance apart" was the hint that led to the packet buffer jumps. No counter had shown it.

The [notes](notes/README.md) have the long version of all of this, with the failed experiments.

## What is left to do

- **Hours of running.** The longest measured run is a little over two minutes. Heat and battery time are unknown.
- **HDZero**: the chip's filter, which weakens the outermost carriers (the wider one works, but only in a test image: [note 14](notes/14-hdzero-filter.md)), the picture lost between recordings, and 5–7 % of the signal skipped because the processor is full. Never tried with a weak signal, or flying.
- **PAL** on the fast path. The line and field timing is written for NTSC all through `direct.cpp`.
- **Weak signal.** Everything was tuned at 25 mW across a room.
- **Both antennas at once.** The chip has two receivers. We pick the better one and throw the other away.
- **Less delay.** Pieces of a field could go to the screen before the field is complete.
- **The colour bands** at about 30 dB. Nobody knows yet.
- **Other models.** So far this has only run on one first-generation Switch.
