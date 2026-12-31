# Linux driver side (BCM4356 A3, L4T Ubuntu Noble)

Checked 2026-12-30. Paths: `BSP` = `refs/switch-bsp-noble/x`, `FMAC` = `refs/switch-kernel/drivers/net/wireless/broadcom/brcm80211/brcmfmac`, `KFORK` = `https://github.com/theofficialgman/switch-l4t-kernel-4.9` branch `linux-dev-r36`. Nothing here has run on a Switch.

## Corrections to the plan

1. **`iw` is not in the image.** Neither Noble package list has it ([kubuntu][pk], [unity][pu]). `sudo apt install iw`.
2. **Do not overwrite `/lib/firmware`.** Use the kernel's firmware search path (section 2). Every `switch-bsp` update re-extracts the original over it.
3. **An ioctl's input is limited to 1518 bytes**; output can be 8192. The plan's 4 KB reads fit, but arrive as two netlink messages, which nexutil reassembles wrongly.
4. **nexutil hangs when the firmware returns an error** (section 3). Use our own client.
5. **Patched image length must be a multiple of 8**, or the driver can drop up to 3 trailing bytes (section 4).
6. The kernel source is a newer fork than `refs/switch-kernel`, but the brcmfmac files I compared are identical.

## 1. What Noble ships

- Kernel `4.9.140-l4t`, gcc 7.5, built 2026-12-29 (string in `BSP/kimg/Image`, unpacked from uImage).
- Package `switch-bsp` 5.1.2-36+24.04, from <https://theofficialgman.github.io/l4t-debs> (suite `l4t`, component `noble`). The .deb SHA-256 matches the repo index. `repo.switchroot.org` calls itself old.
- Source: `KFORK`, set as `NX_VER="linux-dev-r36"` in the [build script][bs]. Config `tegra_linux_defconfig`; the final config is `BSP/data/usr/src/linux-headers-4.9.140-l4t/.config`, byte-identical to the one embedded in the kernel.
- `vendor.c msgbuf.c pcie.c fwil.c common.c firmware.c chip.c core.h` in KFORK are identical to `refs/switch-kernel` (`cmp`). Last brcmfmac commit there: 2023-06-03.
- Firmware `lib/firmware/brcm/brcmfmac4356A3-pcie.bin`: SHA-256 `32a16e7b4391ccd2...`, **the plan's image**, 583641 bytes, 7.35.252.108.
- The image dates from 2026-05-13, so its `switch-bsp` is older. `firmware/brcm` was last changed in KFORK on 2024-09-26 (build rules; the .bin was already there), so the same firmware is expected (unverified). The script checks.

| Config | Value | .config line |
| --- | --- | --- |
| BRCMFMAC, PCIE | m, y | 1891, 1895 |
| BRCMDBG, BRCM_TRACING | off | 1896-1897 |
| BCMDHD | off | 1933 |
| CFG80211 | y (built in) | 1240 |
| EXTRA_FIRMWARE | "" | 1297 |
| FW_LOADER_USER_HELPER_FALLBACK | y | 1299 |
| MODULE_SIG | off | 298 |
| MODULE_UNLOAD, MODVERSIONS | y, y | 294, 296 |
| DEVMEM / STRICT_DEVMEM | y / off | 2179, 5604 |

Debug is compiled out: the `debug=` parameter does nothing and there is no brcmfmac debugfs (`FMAC/debug.h:92-145`). Errors and the firmware version line are still printed, but rate-limited.

## 2. Loading and replacing the firmware

- Name: `brcm/brcmfmac4356A3-pcie.bin` plus `.txt`, chosen for chip revision bit 0x8 (`FMAC/pcie.c:54,71`).
- Loaded from the filesystem. Not in the kernel (searched the unpacked Image), not in EXTRA_FIRMWARE.
- Search order ([firmware_class.c][fc] 292-300): `firmware_class.path`, `/vendor/firmware`, `/system/etc/firmware`, `/lib/firmware/updates/4.9.140-l4t`, `/lib/firmware/updates`, `/lib/firmware/4.9.140-l4t`, `/lib/firmware`. The first is writable at run time (line 307, mode 0644).
- At boot the initramfs writes the console's MAC into `/lib/firmware/brcm/brcmfmac4356A3-pcie.txt` (`BSP/initramfs/f/init:545-556`). So that file's hash differs from the package, and a copy should be taken after boot.

**Reversible swap** (run on the console, with wired network or keyboard):

```
sudo mkdir -p /opt/fpvfw/brcm
sudo cp patched.bin /opt/fpvfw/brcm/brcmfmac4356A3-pcie.bin
printf %s /opt/fpvfw | sudo tee /sys/module/firmware_class/parameters/path
sudo modprobe -r brcmfmac && sleep 2 && sudo modprobe brcmfmac
sleep 5; sudo dmesg | grep brcmfmac | tail
```

Undo without a reboot: `printf %s /lib/firmware | sudo tee /sys/module/firmware_class/parameters/path`, then reload. Use `printf`, not `echo`: the kernel keeps a trailing newline as part of the path (`kernel/params.c:545-556`) and then silently falls back to the original firmware. A reboot also undoes it, since the parameter is not saved. The `.txt` need not be copied, because the search falls through per file.

`alternative_fw_path` also works but is worse: read-only after load (mode 0400, `FMAC/common.c:64-67`), so it must be a modprobe option; `brcm/` is still appended (`FMAC/firmware.h:26,46-49`, `firmware.c:585-602`), and the `.txt` must be there too. A missing file waits up to 60 s for the user helper.

**Reload.**
- Each probe resets the chip with a watchdog write and downloads again (`FMAC/pcie.c:562-565, 1534-1536, 1703-1709`). Remove resets it too (`:1952`).
- `modprobe` returns before the download: registration is a work item (`core.c:1193-1199`) and firmware loading is asynchronous. Wait for the interface before unloading again.
- If loading fails the driver unbinds itself (`pcie.c:1820-1821`). Messages: `FW failed to initialize`, `Invalid shared RAM address`, `dongle is not responding`.
- I found no report of Switch-specific reload failures, and no proof that it works. The driver does the same reset and re-download at every suspend/resume (`brcm,reset_on_wake` in the device tree; `pcie.c:1983-1995, 2030-2034`), so three reloads are likely to pass (unverified). That quirk exists because the firmware crashes in D3 ([commit][d3]).
- A firmware HALT mailbox message makes the driver print the firmware console to dmesg, reset, and re-download by itself (`pcie.c:703-709, 1375-1401`). A hang without HALT only gives 2 s timeouts.
- Turn off suspend during tests: it reloads the firmware and loses patch state.

**Bluetooth.** Separate path: UART, `serial@70006300/bluetooth`, own shutdown GPIO and own firmware `BCM4356A3.hcd` (`BSP/dt/0.dtb`). brcmfmac touches neither. Whether the wifi watchdog reset disturbs the Bluetooth core is (unverified), so keep Joy-Cons on the rails for the first reload.

**Updates.** `switch-bsp` postinst deletes `/lib/modules/*` and extracts modules and firmware into `/lib` (`BSP/control/postinst`); `.reinit` does the same from the initramfs. `/opt/fpvfw` is untouched.

## 3. Custom ioctl from userspace

Generic netlink, family `nl80211`, command `NL80211_CMD_VENDOR` (103):

| Attribute | Id | Value |
| --- | --- | --- |
| NL80211_ATTR_IFINDEX | 3 | u32 |
| NL80211_ATTR_VENDOR_ID | 195 | u32 `0x001018` |
| NL80211_ATTR_VENDOR_SUBCMD | 196 | u32 `1` (BRCMF_VNDR_CMDS_DCMD) |
| NL80211_ATTR_VENDOR_DATA | 197 | header below, then input bytes |

Header, 20 bytes, little endian (`FMAC/vendor.h:54-60`): `u32 cmd; i32 len; u32 offset (=20); u32 set; u32 magic`. `magic` is never checked.

Reply: one or more messages, each with VENDOR_DATA (197) containing nested attributes DATA (2) and LEN (1, u16). Each carries at most 3840 bytes (`vendor.c:40, 86-109`): append them in order. Then the ACK.

- **`len` sets the ioctl length in both directions.** The input is copied, but only `len` bytes are sent to the chip (`vendor.c:77-82`). Use `len >= input size`.
- **get and set are the same on PCIe.** `set_dcmd` calls `query_dcmd` and the flag is never sent (`msgbuf.c:518-522`). Both return data. The handler must tell them apart by command number.
- **Limits:** input 1518 bytes (`core.h:42`, `msgbuf.c:451, 1465`); output 8192 (`core.h:37`; posted reply buffers are 8192, `msgbuf.c:67, 1020`). Larger requests are cut with a dmesg line. What this firmware itself allows is (unverified); the script tests 4096 and 8192.
- **Timeout 2 s** (`msgbuf.c:38`), giving `-EIO`. The call holds the driver's command mutex and RTNL, so other wifi and network configuration waits. Do long captures as start, then poll.
- **Privilege:** CAP_NET_ADMIN (`GENL_UNS_ADMIN_PERM`, [nl80211.c][nl] 12649-12655). The interface need not be up (no NEED_RUNNING flag, `vendor.c:123-124`), but the bus must be.
- **Errors:** a negative firmware status -N arrives as errno N with no data (`vendor.c:83-84`, `msgbuf.c:514, 845`). BCME_UNSUPPORTED (-23) reads as "Too many open files in system". A positive status counts as success. A capture's own -29 or -1 is better returned inside the data with status 0.

**nexutil** supports this only when built with `make USE_VENDOR_CMD=1` in both `utilities/libnexio` and `utilities/nexutil` (needs `libnl-3-dev`, `libnl-genl-3-dev`). Default on arm64 is NETLINK_USER (31), which needs nexmon's patched driver. Usage: `nexutil -I wlan0 -g <cmd> -l <len> [-v <value> -i|-b] [-r]`; `-s` for set. Problems, from the source:
- It loops until an ACK and ignores receive errors (`libnexio.c:347-349`), and libnl returns errors without that callback (`libnl/lib/nl.c:620-650`): **a firmware error blocks it forever**.
- Every message is copied to the start of the buffer (`libnexio.c:271-273`): **wrong data above 3840 bytes**.
- `nl_cb_put` runs on every call (`:352`), so options making two calls (`-V`) may crash (unverified).

A working replacement, about 60 lines of Python, is embedded in `tools/first-session.sh` (`Nl`, `get`). Its framing and multi-message parsing were tested on the laptop; the vendor command itself was not.

`iw dev wlan0 vendor recv 0x001018 0x1 <file>` should also work, with 2048 bytes of input at most (unverified for Noble's iw).

## 4. Chip RAM from Linux

- BAR0 = registers (32 KB mapped), BAR2 = chip RAM (driver calls it BAR1/TCM; `FMAC/pcie.c:1608-1621`). **BAR2 offset = chip address**: the driver reads chip addresses straight from it (`:384-389, 1475`), so RAM starts at offset `0x180000`.
- **Reading while the driver runs is possible.** `/sys/bus/pci/devices/<wifi>/resource2` supports mmap: `HAVE_PCI_MMAP` is set (`BSP/data/usr/src/.../arch/arm64/include/asm/pci.h:40`), and brcmfmac does not claim the region exclusively. `/dev/mem` works too.
- **Mapping is always uncached**, even `_wc` ([bios32.c][b32] 31-48 ignores write_combine). Use aligned 4-byte loads, not `memcpy`. Each load is a PCIe round trip, about 1 us, so roughly 4 MB/s (unverified). Good for the console, structures and small buffers; not for video.
- Caveats: only TCM is mapped, not D11/sample memory, unless the collector buffer is in TCM. Reads while the chip is reset, asleep or in D3 may return `0xffffffff` or raise a bus error that panics the kernel (unverified). `mpc=1` is set at start (`common.c:177`); keep the interface up. Close the mapping before unloading the module. The first-session script does not touch chip memory.
- A faster exit that needs no kernel change is ioctl replies: the chip writes them to host RAM by DMA.

**Base, size, shared struct.** Base is a constant 0x180000 for 4356 (`chip.c:670-687`). Size is summed from the CR4 bank registers (`:645-668`). A `SMAR` marker at image offset 0x6c could override it (`pcie.c:1443-1461`), but this image has none there. Nexmon gives 0xC0000 for A2, so the end is 0x240000 (unverified for A3).

Download order (`pcie.c:1529-1587`): firmware to 0x180000; zero the last word; NVRAM ending exactly at the end of RAM; release the ARM. The last word then holds the NVRAM length token until the firmware replaces it with the shared struct address. The driver polls 2 s for that change and checks the address is in RAM and the protocol version is 5. The console is at shared+20: buffer address +8, size +12, write index +16 (`:152-189, 714-728`).

**CRC and size: the driver checks neither.** No signature, checksum or bounds check. The `CRC: 1be69227` text is just part of the version string for Linux; whether the firmware checks itself is (unverified).
- The image ends at 0x20E7D9. A longer file loads, but must stay clear of NVRAM (about 2.5 KB at the top) and of memory the firmware uses.
- **Length trap** (`pcie.c:430-458`): when bit 2 of the length is clear, whole words are copied and the remainder is dropped. The stock file already loses its last byte. Pad to a multiple of 8.
- The first word of the image is written to address 0 as the reset vector (`:1538, 1725`). Keep it.

## 5. PCIe link

- Wifi is on `pcie@1003000/pci@2,0`, the only port with a `brcmf` child: **x1** (`nvidia,num-lanes = 1`), all ASPM states disabled (`nvidia,disable-aspm-states = 0xf`) in the shipped device tree (`BSP/dt/0.dtb`).
- Tegra X1 can do Gen2 and the driver asks for 5 GT/s ([pci-tegra.c][pt] 2730-2789), but Broadcom describes the BCM4356 interface as "running at Gen1 speeds" (search excerpt of the datasheet; I did not open the PDF). **Expect Gen1 x1**: 250 MB/s raw, about 200 MB/s after packet overhead, enough for 80 MB/s by DMA. The plan's figure holds. The script records `LnkSta`.
- Do not browse `/sys/kernel/debug/pcie`: reading `secondary_bus_reset` or `apply_*` performs the action.

## First-session script

`sudo bash first-session.sh` writes one tarball to the home directory. Queries sent to the firmware are GETs only; `--no-probe` skips them. MACs, SSIDs and serials are masked. Syntax-checked and dry-run on the laptop without root; not run on a Switch.

[pk]: https://raw.githubusercontent.com/theofficialgman/l4t-image-buildscripts/master/files/samplefs/nvubuntu-noble-kubuntu-desktop-aarch64-packages
[pu]: https://raw.githubusercontent.com/theofficialgman/l4t-image-buildscripts/master/files/samplefs/nvubuntu-noble-ubuntu-unity-desktop-aarch64-packages
[bs]: https://github.com/theofficialgman/l4t-kernel-build-scripts/blob/master/l4t-linux-build.sh
[fc]: https://github.com/theofficialgman/switch-l4t-kernel-4.9/blob/linux-dev-r36/drivers/base/firmware_class.c#L292
[nl]: https://github.com/theofficialgman/switch-l4t-kernel-4.9/blob/linux-dev-r36/net/wireless/nl80211.c#L12649
[b32]: https://github.com/theofficialgman/switch-l4t-kernel-4.9/blob/linux-dev-r36/arch/arm64/kernel/bios32.c#L31
[pt]: https://github.com/theofficialgman/switch-l4t-kernel-4.9/blob/linux-dev-r36/drivers/pci/host/pci-tegra.c#L2730
[d3]: https://github.com/theofficialgman/switch-l4t-kernel-4.9/commit/7b4ed074acd6cc6678d2c1b3dd78738309d392f8
