# Live view on the Switch (2026-12-30)

`swrx/`: `src/` receiver (C++), `ui/` page in fpvDROID's Android menu style, `start.sh` launcher, `tests/`, `mock/` page test server.
On the Switch: `~/switch-analog-fpv/swrx`. Build: `./build.sh` (about 1 min there; needs `dsp/`, a copy of fpvDROID `native/dsp`).
Start: `sudo bash ~/switch-analog-fpv/swrx/start.sh`. It loads the phase 5 firmware if needed, blocks sleep and opens the page full screen.

Path: 500 us captures -> `stitch.cpp` places them by line sync and chip clock in one full video frame of IQ -> fpvDROID decoder -> page.

Measured, VTX A5 25 mW, a few metres: 57-66 pieces/s, whole picture renewed every 1.4-1.9 s, coverage 1.0, SNR 32-36 dB,
scan of 10 centres about 1-2 s. Repainting 10/s is not the refresh rate.

- The chip high-passes its samples near the channel centre (one pole, about 0.5 MHz). This caused the dark specks. `restore_centre()` undoes it.
- 20 MHz centres accepted: 5640 5660 5680 5700 5720 5745 5765 5785 5805 5825. swrx offers channels within 4.5 MHz of one. Off-centre reception is untested.
- No colour: the decoder does not lock to the burst in the stitched signal. Cause not examined.
- Readout: 20,000 words take 10.5 ms. Each 1,024-word request takes 0.51 ms, of which the chip's copy is 0.15 ms. CPU governor and idle states make no difference.
  Next: larger replies (up to 8 KB) and packed samples (8+8 bits, every second sample: the filter is 18 MHz wide). Estimate: about 5 ms a piece.
- Screenshots of the Switch desktop do not show Chromium (its picture bypasses X11). Use `tests/pageshot.py` with `PAGE_ARGS=--remote-debugging-port=9333`.
- Sleep reloads the firmware and drops the network. For this session sleep/suspend targets are masked with `--runtime` (gone after a reboot).
