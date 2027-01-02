# Credits

This repository is licensed under the GNU General Public License, version 2 only ([LICENSE](LICENSE)). That follows from the code it builds on.

**Code in this repository that comes from others**

- [fpvDROID](https://github.com/Auburn/fpvDROID) (GPL-2.0-only): everything in `swrx/dsp/`, unchanged, taken from the [apoorv1in fork](https://github.com/apoorv1in/fpvDROID) at commit 71b44f8. The page in `swrx/ui/` is fpvDROID's Android menu rebuilt for a browser. fpvDROID is itself a fork of [kepyur](https://github.com/gilankpam/kepyur) (GPL-2.0).
- [fpvDROID](https://github.com/Auburn/fpvDROID) (GPL-2.0-only), once more: the HDZero decoder in `swrx/hdzero/hdz/` and its helpers `half.h`, `lanes.h`, `pixels.h` and `vec.h` one folder up. Its commit 05a1d1d, by way of [m21](https://github.com/bananafan2015/m21). It grew out of [kepyur](https://github.com/gilankpam/kepyur)'s (GPL-2.0), which we had before. Changed: namespace `hkp` instead of `kp`; `frontend`, `pilots`, `skip_count` and `frames.cpp` (smaller buffer, looser limit for bad symbols, holes in the signal, pictures from the first one on), marked `swrx:`. `holes.h` and `holes.cpp` are ours.

- The font of HDZero's on-screen display, `swrx/ui/osd-font.bmp`, unchanged: Betaflight's as the HDZero goggles have it, by way of fpvDROID (MIT, [notice](swrx/ui/osd-font.LICENSE.txt)). `swrx/hdzero/rx/osd.cpp` follows fpvDROID's `osd_draw.cpp` in where the characters go.

**Projects we learnt from, without copying their code**

- [Nexmon](https://github.com/seemoo-lab/nexmon) showed how to patch Broadcom's wifi firmware at all, and its collected firmware versions helped to find the way around in this one.
- [pi5-wifi-sdr](https://github.com/TheOddSock/pi5-wifi-sdr) captures raw samples on the Raspberry Pi's related chip, which proved that the sample collector can be used.
- [wifi-sdr](https://github.com/snokvist/wifi-sdr) does the same trick with Realtek USB adapters and started the whole idea.
- The [Switchroot](https://wiki.switchroot.org/) project and theofficialgman, for Linux on the Switch.

**Not included**

- Broadcom's firmware for the BCM4356. `fw/make-images.sh` uses the copy on your own Switch. `fw-patch/prebuilt/` contains only our own code, compiled from `fw-patch/src/`.
