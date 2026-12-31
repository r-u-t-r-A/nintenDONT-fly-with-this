# 1. Install check: L4T Ubuntu Noble on a Picofly Switch

Checked 2026-12-30 by web/source reading only; nothing was tested on a console.
"(unverified)" = not confirmed by a source.

## 1. Corrections to the plan

**Update 2026-12-30:** the user installs to a separate U3 card, so fixes 1 and 4 (emuMMC backup and restore) do not apply. The plan now includes the relevant fixes.

The overall order (hekate, partition, extract 7z, Flash Linux, Joy-Con dump, boot) matches the [Noble guide][noble]. Fixes:

1. **emuMMC backup is in an impossible place.** Plan step 1 backs up a raw emuMMC inside hekate, but hekate is only installed in steps 3-5, after the card was formatted in step 2. Correct order:
   1. Copy all FAT32 files to the PC. This also covers a file-based emuMMC.
   2. If there is a raw emuMMC: do NOT format. Put hekate on the existing card, boot it, then **Tools > Backup eMMC > SD emuMMC RAW Partition** (BOOT0/1 and Raw GPP). [noble]
   3. **Copy that backup from the SD to the PC** (hekate UMS). The backup is written to the same card that gets wiped (destination inferred, unverified).
   4. Only then format/partition. If hekate already boots, the separate FAT32 format is not needed; the Partition Manager does it.
   - A blank or separate card avoids all of this.
2. **What the partitioner keeps.** hekate copies the FAT32 files to RAM and restores them if they total under about 1264 MiB; above that it keeps only `bootloader/` and `payload.bin`. Every other partition (raw emuMMC, Android, Linux) is wiped in both cases. Read the dialog before confirming. [pm.c][pm], [memory_map.h][mm]
   - So extract the 2+ GB Ubuntu 7z AFTER partitioning, as the plan says.
3. **Missing: verify the download** with `sha1sum` before extracting (section 2).
4. **Missing: restore step.** After Ubuntu boots, copy the old files back to FAT32, and use **Tools > Restore eMMC** for the emuMMC. A raw emuMMC partition must be recreated during partitioning. [noble]
5. **`.reinit` path:** for Noble it is `switchroot/ubuntu-noble/.reinit`. The Bionic page's `switchroot/ubuntu/` is wrong here. Folder: [L4T-noble.ini][ini]; `.reinit` behaviour: [changelog][cl]. Noble support for it is (unverified).
6. **Joy-Con dump:** both Joy-Cons on the rails, already paired in the Switch OS. Run it even on a Switch Lite (factory calibration). It reads pairing data; order relative to Flash Linux is as in the guide. [noble]
7. Always eject UMS safely, or the install files get corrupted. [noble]
8. Update from a stable connection, then reboot; the BSP package replaces kernel, modules and wifi firmware. [postinst]

Picofly + `payload.bin` in the root is confirmed: [NH guide][nh], [Hacks Guide][hg].

## 2. Files

hekate **v6.5.6**, 2026-12-13 ([release][hek]; SHA-256 from the GitHub API):

| File | Bytes | SHA-256 |
| --- | --- | --- |
| `hekate_ctcaer_6.5.6_Nyx_1.9.5.zip` (use this) | 896231 | `879d539350d830c6afb4d8f6baf5a7c604dc63c162899074e38441a663a47cf7` |
| `hekate_ctcaer_6.5.6.bin` | 110268 | `5d45240b30c4f47863225c09cd1ff234e28f5276ba6e9ce32d60ffd7b10bf0a5` |

Do not use `hekate_ctcaer_6.5.6__ram8GB.bin` on a normal 4 GB console.

Images ([index][dl], [hashes.txt][hash], SHA-1):

| File | Size | SHA-1 |
| --- | --- | --- |
| `theofficialgman-kubuntu-noble-5.1.2-2026-05-13.7z` | 2374622 KB | `66e6d4990df4d671e64615b7ec6276299fdebc21` |
| `theofficialgman-ubuntu-unity-noble-5.1.2-2026-05-13.7z` | 2160267 KB | `740b46dde3bff7afa0988e169e757e4891955fd1` |

`.torrent` files exist for both. No GNOME image.

## 3. Access without wifi

**USB-C to the laptop: gadget is enabled in the packages, SSH server is not.**

- `nv-l4t-usb-device-mode.service` is enabled in the L4T init package, and Noble's `switch-bsp` ships its own start script for it. [init][init], [bsp][bsp]
- It exposes RNDIS + ACM serial + NCM Ethernet + a small read-only disk, USB ID `0955:7020`. Switch IP **192.168.55.1**, meant to give the laptop 192.168.55.100. [config][cfg]
- The script needs `dhcpd`. The image scripts install `bridge-utils` and `net-tools`, and I found no DHCP server in the Noble package lists, so expect NO automatic address. Set a static one on the laptop. [build script][bld]
- Only `openssh-client` is in the package lists; `openssh-server` must be installed. [packages][pkg]
- That it works on a running Noble Switch is (unverified). L4T Fedora had bugs in this same area, fixed in its 6.0.0. [cl]

On the Switch, once, with any internet (wifi is fine at this stage):

```
sudo apt install openssh-server
sudo systemctl enable --now ssh
systemctl status nv-l4t-usb-device-mode; ip a show l4tbr0
sudo systemctl enable --now serial-getty@ttyGS0   # optional USB serial login (unverified)
```

On the laptop: use a data-capable C-to-A or C-to-C cable, then find the new interface with `ip link`:

```
sudo ip addr add 192.168.55.100/24 dev <iface>    # NetworkManager may drop it; a manual profile is more stable
ssh <user>@192.168.55.1
```

Serial: `/dev/ttyACM0` on the laptop, if the getty is running (unverified).

**USB Ethernet (best fallback, leaves nothing to configure):** the Noble kernel config has RTL8150/8152 (which covers RTL8153), AX8817x, AX88179, SMSC95xx, CDC Ethernet and CDC NCM built in. [kernel config][kc] USB-C OTG works, up to 1.3 A unpowered. Powered OTG adapters are not supported; use a hub or dock for USB plus charging. The official dock needs the official PSU or 15 V 2.6 A. [features][feat]
The single USB-C port is either host (dock/Ethernet) or gadget (laptop), not both at once.

**Offline SSH install:** the two routes above need apt once. Do it before patching wifi firmware.

## 4. ini options

File: `bootloader/ini/L4T-noble.ini` on FAT32. Shipped content: `l4t=1`, `boot_prefixes=/switchroot/ubuntu-noble/`, `id=SWR-NOB`, `r2p_action=self`, icon and logo. [ini] No blank lines between keys; comment with `;`, never `#`. [boot config][bc]

| Key | Default | Use here |
| --- | --- | --- |
| `wifi_disable_vht80` | 0 | 1 turns off 80/160 MHz on 5 GHz; for firmware hangs/panics. Leave 0 at first |
| `usb3_enable` | 0 | Keep 0; USB3 hurts 2.4 GHz wifi and Bluetooth |
| `uart_port` | 0 | 4 = kernel log over USB; 1 = internal pads; 2/3 = right/left Joy-Con rail |
| `earlycon` | 0 | 1 = early boot log if UART is on |
| `fbconsole` | 9 | 0 = kernel log on the built-in screen; 1 = on HDMI |
| `rootfs_fw` | `/lib/firmware/` | Firmware search directory; could point to a patched copy (unverified) |
| `bootargs_extra` | empty | Extra kernel arguments |

- `uart_port=4` is logging, not a login, and may conflict with the USB network gadget (unverified). Leave it off unless boot fails. Known broken in older L4T Fedora; Noble state (unverified).
- A failed initramfs tries to write `l4t_initramfs_kmesg.log` to the SD. [cl]
- No ini key selects a different wifi driver.

## 5. Wifi and model

- **Firmware match, good news:** `switch-bsp` 5.1.2-36+24.04 contains `brcm/brcmfmac4356A3-pcie.bin`, version 7.35.252.108 (c216b7c), SHA-256 `32a16e7b4391ccd248d3677c17cde940f398aaaaa6163571fcbff2bbee026ade`. That is **byte-identical to the project's `refs/fw/switch-a3-7.35.252.108.bin`**. NVRAM `.txt` and `BCM4356A3.hcd` (Bluetooth) are alongside. The 2026-05-13 image may carry an earlier BSP build; still run the hash check. [bsp]
- Driver is `brcmfmac` as a module, PCIe only (`CONFIG_BRCMFMAC=m`, `BCMDHD` not set), kernel 4.9.140-l4t. [kc]
- **Known issues:** KDE fails on WPA2/WPA3 mixed networks because the chip has no WPA3: `nmcli dev wifi connect <name>` or set WPA/WPA2 Personal. [noble] If 5 GHz will not connect, try 2.4 GHz or channel 40 and below. [common issues][ci] Channels 14 and 144 are off. [feat] apt overwriting the wifi firmware was fixed in 3.4.2. [ci]
- **Different chips:** the changelog mentions "unfused BRCM4354" posing as BCM4356 "on some old Switch units". [cl] Such a unit is still an old V1; whether the address map holds there is (unverified). Check `lspci -nn` and `dmesg | grep brcmfmac`.
- **V2/Lite/OLED:** the BSP has one wifi firmware (4356A3) for all models, and Erista and Mariko are both supported. [bsp], [feat] A repair-forum post reports new CYW4356 chips working in a V2 and an OLED. [gbatemp] So the same chip family is likely, but no official source states it (unverified).

**Which model** (code on the back label; serial in System Settings; [switchbrew][sb]):

| Model code | Console | Serial starts |
| --- | --- | --- |
| HAC-001 | V1, Erista (patched or unpatched) | XA |
| HAC-001(-01) | V2, Mariko | XK |
| HDH-001 | Lite, Mariko | XJ |
| HEG-001 | OLED, Mariko | XT |

Patched vs unpatched V1 does not matter with Picofly and does not change the install. In Linux, `cat /proc/device-tree/compatible` should show tegra210 vs tegra210b01 (unverified).

[noble]: https://wiki.switchroot.org/wiki/linux/l4t-ubuntu-noble-installation-guide
[bc]: https://wiki.switchroot.org/wiki/linux/linux-boot-configuration
[feat]: https://wiki.switchroot.org/wiki/linux/linux-features
[cl]: https://wiki.switchroot.org/wiki/linux/linux-changelog
[ci]: https://wiki.switchroot.org/wiki/common-issues
[dl]: https://download.switchroot.org/ubuntu-noble/
[hash]: https://download.switchroot.org/ubuntu-noble/hashes.txt
[hek]: https://github.com/CTCaer/hekate/releases/tag/v6.5.6
[pm]: https://github.com/CTCaer/hekate/blob/master/nyx/nyx_gui/frontend/gui_tools_partition_manager.c
[mm]: https://github.com/CTCaer/hekate/blob/master/bdk/memory_map.h
[nh]: https://switch.hacks.guide/user_guide/modchip/preparing_hekate
[hg]: https://wiki.hacks.guide/wiki/Switch:Hekate
[bsp]: https://github.com/theofficialgman/l4t-debs-source/tree/master/deb_package_sources/noble/switch-bsp
[postinst]: https://github.com/theofficialgman/l4t-debs-source/blob/master/deb_package_sources/noble/switch-bsp/DEBIAN/postinst
[ini]: https://github.com/theofficialgman/l4t-debs-source/blob/master/deb_package_sources/noble/switch-bsp/opt/switchroot/L4T-noble.ini
[kc]: https://github.com/theofficialgman/l4t-debs-source/blob/master/deb_package_sources/noble/switch-bsp/usr/src/linux-headers-4.9.140-l4t/.config
[init]: https://github.com/theofficialgman/l4t-debs-source/tree/master/deb_package_sources/main/nvidia-l4t-init-32-7
[cfg]: https://github.com/theofficialgman/l4t-debs-source/blob/master/deb_package_sources/main/nvidia-l4t-init-32-7/opt/nvidia/l4t-usb-device-mode/nv-l4t-usb-device-mode-config.sh
[bld]: https://github.com/theofficialgman/l4t-image-buildscripts/blob/master/scripts/nv-apply-debs.sh
[pkg]: https://github.com/theofficialgman/l4t-image-buildscripts/tree/master/files/samplefs
[gbatemp]: https://gbatemp.net/threads/debugging-faulty-bcm4356-orange-screen-boot-loop.559685/
[sb]: https://switchbrew.org/wiki/Product_Information
