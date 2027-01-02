# Analog FPV on a Nintendo Switch

Watch an analog 5.8 GHz FPV camera on a Nintendo Switch, with **no receiver module and no USB dongle**. The console's own wifi chip picks up the video.

![The receiver page with a simulated picture: full screen on the left, the channel menu on the right](docs/img/page.png)

*The real page with a simulated picture.*

It does this by patching the wifi chip's firmware in memory, so that it hands over the raw radio signal instead of looking for wifi in it. A program on the Switch then does what an analog receiver does: FM demodulation, sync, colour.

## How well does it work?

Measured on one first-generation Switch, with a 25 mW NTSC transmitter in the same room:

| | |
| --- | --- |
| Picture | NTSC, colour, 60 fields a second |
| Lines received | above 99 % of the visible ones (99.7 % on R7) |
| Delay, camera to screen | about 20 ms, by filming a stopwatch |
| Picture back after a signal loss | usually within 0.1 s |
| Channels | 5645–5925 MHz: all of Raceband, F, A and B, and most of E |

And what you should know before you get excited:

- **HDZero** (720p60) works too, as an experiment: switch **Video system** in the menu. In one room 59 to 60 of 60 pictures a second are decoded, on four Raceband channels so far, with some speckles left. The flight controller's OSD (Betaflight, MSP) is shown in the picture. Its delay from camera to screen has not been measured.
- Analog is **NTSC only** for now. PAL cameras fall back to an old, slow path that has never been tested with a real one.
- It has run for minutes at a time, not for hours. Range has only been tried casually.
- It has only ever run on one console. Other models probably have the same chip family, but nobody has checked.
- **Don't fly with this as your only view.** It is an experiment that runs on a games console.

## What you need

- A Switch that can start Linux, that is, an unpatched or modded one.
- [L4T Ubuntu Noble](https://wiki.switchroot.org/wiki/linux/l4t-ubuntu-noble-installation-guide) on an SD card. A separate, fast (U3) card is a good idea: your normal system and the internal storage stay as they are.
- An analog video transmitter, NTSC.

## Installing

On the Switch, in Linux, with internet for the first two steps:

```bash
sudo apt install git g++ make python3 libx11-dev libxext-dev
git clone https://github.com/r-u-t-r-A/nintenDONT-fly-with-this.git switch-analog-fpv
cd switch-analog-fpv
bash setup.sh                   # checks the console and builds everything inside this folder
sudo bash swrx/install.sh       # installs to /opt/swrx and puts an icon on the desktop
```

`setup.sh` takes the wifi firmware that is already on your Switch and makes patched copies of it. It refuses to go on if yours isn't exactly the version it knows (7.35.252.108).

The installer also adds one `sudo` rule, so that the icon works without a password. It allows starting this one program and nothing else.

To remove everything: `sudo bash swrx/install.sh remove`.

## Using it

1. Tap **FPV receiver** on the desktop. Loading the firmware takes about 10 seconds.
2. Open **Menu** and pick your channel, or press **Scan**.
3. Tap the small picture to go back to full screen. **Hold** freezes the picture.
4. **Quit** ends it and gives you your wifi back.

Wifi doesn't work while the receiver runs, because the chip is busy. It is back after you quit.

After a **kernel update** run `bash setup.sh` and the installer again. Otherwise you will only get a few pictures a second.

## Can this break my Switch?

Nothing is written to the internal storage, and the original firmware file stays untouched. The patch lives in the chip's memory and is gone after a restart. During development the console froze or crashed several times. Holding the power button for 12–15 seconds and booting again was always enough.

That said, you are running patched radio firmware on a modded console. It's your risk.

The receiver only listens, but **your video transmitter does transmit**. Check which 5.8 GHz channels and what power are allowed where you live.

## For developers

- [docs/DEVELOPMENT.md](docs/DEVELOPMENT.md): how it works, how to build and test it, and how not to crash it. Start here.
- [AGENTS.md](AGENTS.md): the short version for coding agents.
- [docs/notes/](docs/notes/README.md): the lab notebook.

## Thanks and licence

GPL-2.0-only, see [LICENSE](LICENSE). The picture decoder comes from [fpvDROID](https://github.com/Auburn/fpvDROID), and much of the groundwork from other people's projects. The list is in [CREDITS.md](CREDITS.md).

Broadcom's firmware is not part of this repository. Not affiliated with Nintendo or Broadcom.
