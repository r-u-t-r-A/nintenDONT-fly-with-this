# 12c. Bulk readout: prior art, DMA engines, memory windows, host streaming (BCM4356 A3, 7.35.252.108)

Web sources and static analysis, 2026-12-30. Nothing here ran on the Switch.
**Proven** = source or address given. **Inferred** = my conclusion. **Unknown** = only hardware can tell. "BM" = the d11 packet memory that holds the samples.

## Answer

- **No project or Broadcom code I found moves BM out in bulk by DMA to order.** All of them, including Broadcom's own crash-dump tool, read 0x134 one word at a time.
- **The chip lists no memory-to-memory core.** Its PCIe, USB and SDIO cores have DMA channels, but each needs a normal bus address as source, and BM has no known one.
- **One quick check remains: the chip's own core table (EROM).** Linux prints only the first address range of each core. A second range for the d11 core would be a direct window. I give it about 5-10 %.
- No faster read register is known for this d11 revision (48, proven).
- Independent of all that, about 1.4 ms of the 8 ms per piece is request overhead and can be hidden or removed.
- The receive-DMA trick in notes 12a and 12b (let frames wait, record over them) is still the only DMA route with a real chance.

## 1. How others read samples or BM

| Project | How data leaves the d11 core | Source |
| --- | --- | --- |
| pi5-wifi-sdr (43455) | CPU writes 0x130, reads 0x134. No DMA from sample memory | local `refs/pi5-wifi-sdr/paper/implementation-appendix.md:56` |
| Nexmon SDR (4339, 43455) | Transmit only. Its test command 777 dumps template memory with `tplatewrptr` once, then `tplatewrdata` in a loop | [ioctl.c][sdr] lines 239-270 |
| Nexmon CSI (4339, 43455, 4358, 4366) | Not BM: the microcode puts CSI in receive-frame headers, so the normal receive DMA carries it. The ARM then builds a UDP packet | [csi_extractor.c][csi] |
| Nexmon d11 debugger | same 0x130/0x134 loop, labelled "bulk read template ram/buffer memory" | [ioctl_8xx.c][dbg] lines 259-262 |
| Broadcom bcmdhd, "SSSR" crash dump of d11 memory | the host writes the address register once, then reads the data register per 4 bytes, with a 1 us delay each | [dhd_pcie.c][sssr], `dhdpcie_get_sssr_fifo_dump`, line 12572 |

The core of the Broadcom dump (proven):

```c
/* Set the base address offset to 0 */
dhd_sbreg_op(dhd, addr_reg, &val, FALSE);
/* Read 4 bytes at once and loop for fifo_size / 4 */
for (i = 0; i < fifo_size / 4; i++) {
    serialized_backplane_access(dhd->bus, data_reg, sizeof(uint), &val, TRUE);
```

- The registers are called `xmtaddress` and `xmtdata` there. That they are 0x130/0x134 is inferred from the name and use; the firmware supplies the addresses.
- Inferred: that driver supports chips much newer than ours. If BM had a plain window, this tool would be the natural user. It does use a direct address for another memory (`..._dig_dump`). This is evidence against a window, not proof.
- The CSI trick (data rides in a received frame) is the same principle as 12a/12b. It needs the microcode to copy the data, so it does not scale to samples.
- I found nothing public on 4375 or 4389 sample streaming, and no "sample collect with DMA" code. Not finding it is not proof.

## 2. DMA engines and address windows

### Core table

Proven, from a Linux log of a BCM4356 rev 2 on the kernel mailing list ([thread][list]; our A3 is assumed to have the same cores):

| Core | Rev | Base | What (Broadcom `hndsoc.h`) | DMA |
| --- | --- | --- | --- | --- |
| 0x800 | 47 | 0x18000000 | ChipCommon | no |
| 0x812 | **48** | 0x18001000 | d11 | 6 send, 2 receive channels (12a) |
| 0x83E | 6 | 0x18002000 | ARM CR4 | no |
| 0x83C | 11 | 0x18003000 | PCIe | yes |
| 0x81A | 22 | 0x18004000 | USB 2 device | yes (header: `sbhnddma.h` has USB settings) |
| 0x829 | 21 | 0x18005000 | SDIO device | yes (same) |
| 0x83D | 2 | 0x18006000 | USB 3 device | probably |
| 0x135, 0x240 | 0 | none | APB bridge; unnamed | no |

- **0x844, the memory-to-memory core, is absent.** Its name is `M2MDMA_CORE_ID` in the same header; it appears in later chips.
- The words "mem2mem DMA" in bcmdhd mean the PCIe core's channel between chip RAM and the host.

### Could an existing engine read BM?

| Engine | Finding | Chance |
| --- | --- | --- |
| PCIe d2h channel 0 (0x18003240 send side, 0x18003260 receive side) | Proven: the only pair the A3 attaches, with h2d at 0x200/0x220 (0x1E11F2, 0x1E12A8). Source is a bus address | works only with a window |
| PCIe channels 1-3 (0x280-0x3FC) | In newer headers. No attach in the A3 code. Whether rev 11 has them is unknown | same limit |
| USB and SDIO engines | The send control has a loopback bit (`D64_XC_LE`, bit 2) that could turn a pair into a copy engine. Source is still a bus address. These cores may be off in PCIe mode | same limit, more risk |
| **Any of these with register 0x134 as source** | see below | about 5 % to be useful |

**0x134 as DMA source.** Two forms:

1. One 8-byte descriptor per word, starting at 0x18001130, so the bus reads 0x130 and then 0x134. It needs a 16-byte descriptor for each sample.
2. A "fixed burst": newer Broadcom headers define descriptor bit `D64_CTRL1_FIXEDBURST` (bit 16), [sbhnddma.h][fixed] line 452. By its name, the engine would read one address again and again. **Our generation's header leaves bit 16 unnamed**
   (bcmdhd has only `NOTPCIE`, bit 18). The only code I found that mentions it has it commented out ([hwa_mac.c][hwa]).

Even if it works, every word still crosses the same d11 register interface. Inferred: that crossing is most of the 150 ns, so DMA would free the ARM but probably not be several times faster.
It could only win if the interface accepts overlapping reads (`D64_XC_MR`, bits 6-8, allows several outstanding reads). It would also share the channel with all driver traffic. **Not recommended before the EROM check.**

### Is BM mapped as plain memory?

- Unknown for this chip. The Linux driver keeps one register base and one wrapper per core and skips every range that is not 4 KB (`brcmfmac/chip.c`, `brcmf_chip_dmp_get_regaddr`). So the log above could not show a BM window even if there is one.
- Broadcom's scan code expects such ranges: `coresba2` (second range, port 0) and `csp2ba` (first range, port 1), [aiutils.c][ai] lines 350-385. Nothing there ties one to d11.
- Against it: on an older chip, BCM4331, the full table shows d11 (rev 29) with one port and one range, 0x18001000-0x18001FFF ([FreeBSD wiki][bsd]). The A3 image has no constant for a d11 window. The dump tool above does not use one.
- For it: nothing direct.

**Read-only experiment (minutes, small patch).** The firmware and Linux both read this table at every start, so reading it is safe.

```c
v32 *e = (v32 *)*(v32 *)0x180000FC;     /* table address, from ChipCommon */
for (i = 0; i < 1000; i++)              /* stop after the end mark */
    if ((out[i] = e[i]) == 0xF) break;
```

Decode on the laptop. The bits come from `aidmp.h`:

- Low 4 bits 1 (mask 0xF): core entry. The core number is in bits 19:8 of the first word.
- (word & 7) == 5: address range; if bit 3 is set, an extra word with the upper address follows. Base = bits 31:12, port = bits 11:8, type = bits 7:6 (0 = slave), size = bits 5:4 (0 = 4 KB, 1 = 8 KB, 2 = 16 KB, 3 = the next word gives it).
- Look at core 0x812 for anything besides 0x18001000 and 0x18101000. 448 KB would need a 512 KB range.
- If one exists: read one word of it and compare it with the same word through 0x134, with the d11 core up. Only read ranges the table lists. Any other address may crash the firmware (a reload fixes that).
- If none exists: drop windows and all ordinary DMA engines for good.

## 3. Faster ARM reads

Proven: d11 is revision 48. The headers for its family ([d11.h][d11], nexmon `bcm4356/structs.common.h:1230`; they mention revisions 40 and 42 onward, not 48 by name) list:

| Register | Meaning | Use for us |
| --- | --- | --- |
| 0x130 / 0x134 | template pointer / data | what we use |
| 0x138-0x13C | padding | none |
| 0x160 / 0x164 | object address / data, with auto-increment bit 0x02000000 for reads | reaches microcode, shared memory, registers and address tables. No selector for BM is listed |
| 0x380-0x38C | DMA fifo diagnosis | already ruled out in note 9 |
| 0x526-0x52C | buffer read for the microcode | already ruled out in note 9 |

- No 64-bit or block port for template memory appears in the headers I opened, nor in a code search for one.
- Inferred: note 9's `latency()` test is still worth one run. If the timer at 0x180 is as slow as 0x134, the bus crossing is the limit and no other d11 register will help.

## 4. Getting data to the host

### How it works now

- Ioctl replies, events and received packets all use the **same** step: `0x1873F0` queues one d2h DMA from chip RAM to a host buffer (proven; called at 0x1856B2 for events, 0x1879D0 for packets and 0x187D1C).
  A completion message follows. So the DMA is not the slow part; the round trip is.
- The bus send routine 0x187F14 -> 0x187E38 looks at the first byte of the buffer: 0x43 = received data, 0x0E = event, 0x83 = a third kind, which it copies first (proven).
- The link is 2.5 GT/s x1, about 200 MB/s in practice. 40 KB per piece takes about 0.2 ms.

### What stock brcmfmac accepts

| Path | Size per message | Buffers posted | Reaches a program? |
| --- | --- | --- | --- |
| Ioctl reply | 8,192 | 8, but one request at a time | yes, 0.28 ms each |
| Event | 8,192 | 8 | **Poor.** Dropped unless the event number has a handler in the driver (`fweh.c`, `brcmf_fweh_process_event`), and then the handler gets it, not a program |
| **Received packet** | 2,048 buffer, less headers | up to 255 by default (`max_rxbufpost`; the firmware may give another number) | **yes**, through a normal packet socket |

(Proven in `refs/switch-kernel/.../brcmfmac/msgbuf.c:66-70, 1020`, `pcie.c:185, 1493` and `core.c:284`.)

### Three ways to save time

| | Idea | Gain | Confidence |
| --- | --- | --- | --- |
| A | **Read ahead.** After it answers one GRAB, the firmware fills the next 8 KB in a second buffer (from a timer), so the next request finds it ready | hides most of 1.4 ms, plus swrx's 0.5 ms | 70 % |
| B | **Send samples as received packets.** One request starts a piece; about 22 packets of 1,900 bytes come back without requests | removes about 4 of 5 requests: 1.1 ms | 60 % |
| C | **Read chip RAM from Linux** by mapping `resource2` (note 2 says this works while the driver runs). The firmware fills a buffer and sets a counter; swrx copies it | no requests at all, but PCIe reads by the CPU are slow | 30 % that it beats A |

B has the best precedent. Nexmon sends its own packets to the host this way on the **BCM4356** (firmware 7.35.101.5) and its sibling 4358, with the stock-style PCIe path ([monitormode.c][mon] line 126):

```c
wl->dev->chained->funcs->xmit(wl->dev, wl->dev->chained, p_new);
```

- Give the packets a private Ethernet type and our own address, so Linux drops them after our socket has read them.
- Unknown: where `wl->dev` sits in the A3 (nexmon's offsets are for the A2), how many packet buffers are free at once, and whether the packets flow while our ioctl still holds the CPU. Probably not: the queue runs after we return. So send in several short steps.
- 0x187F14 is **not** the function to call: it expects the bus header to be in place already.

None of these gives "several times". With recording at 1.0 ms and reading at 3-4 ms, a piece cannot go below 4-5 ms, against about 8 ms today.

**Read-only experiments**

- A: none needed; the times are known. Build it.
- B: first return `wl->dev`, `dev->chained`, `funcs` and the `xmit` pointer through an ioctl, and check the device names ("wl", "pciemsgbuf"). Then send **one** packet and look for it with `tcpdump -e`.
- C: map `resource2` read-only, copy 40 KB of firmware code from offset 0x180000, time it and compare it with the image. Keep the interface up, so that the chip is awake.

## Order

1. EROM dump. Cheap, and it settles all of section 2.
2. The waiting-frame test of 12a/12b, the only plausible large gain.
3. Read ahead (A), then packets (B). A sure but small gain, about 1.3x.
4. 0x134 as DMA source, only if 1 and 2 fail and the port limit is worth a risky test.

## Limits of this search

- One GitHub repository claims to hold Broadcom's internal BCM43602 firmware source. I did not open it. Router and phone releases gave the headers used here.
- The mailing-list log is from another BCM4356 board. ROM code is not available to me.
- Downloads: `dma-prior/` (scratch file, not kept) (lost at reboot). Nothing from it was run.

[sdr]: https://github.com/seemoo-lab/mobisys2018_nexmon_software_defined_radio/blob/master/src/ioctl.c
[csi]: https://github.com/seemoo-lab/nexmon_csi/blob/master/src/csi_extractor.c
[dbg]: https://github.com/seemoo-lab/wintech23_nexmon_d11debug/blob/main/src/ioctl_8xx.c
[sssr]: https://github.com/ExtremeXT/android_kernel_samsung_exynos9820/blob/HEAD/drivers/net/wireless/broadcom/bcmdhd_101_16/dhd_pcie.c
[list]: https://lore.kernel.org/all/5A33ADAA.9060008@broadcom.com/T/
[fixed]: https://github.com/Asuswrt-Merlin/asuswrt-merlin.ng/blob/master/release/src-rt-5.04behnd.4916/bcmdrivers/broadcom/net/wl/impl103/main/src/include/sbhnddma.h
[hwa]: https://github.com/blackfuel/asuswrt-rt-ax88u/blob/master/release/src-rt-5.02axhnd/bcmdrivers/broadcom/net/wl/impl51/main/src/shared/hwa_mac.c
[ai]: https://github.com/Asuswrt-Merlin/asuswrt-merlin.ng/blob/master/release/src-rt-5.04axhnd.675x/bcmdrivers/broadcom/net/wl/impl87/main/src/shared/aiutils.c
[bsd]: https://wiki.freebsd.org/dev/bhnd%284%29/bcma
[d11]: https://github.com/denizsokmen/dsl-ac68u/blob/master/release/src-rt-5.02hnd/bcmdrivers/broadcom/net/wl/impl51/main/src/include/d11.h
[mon]: https://github.com/seemoo-lab/nexmon/blob/master/patches/bcm4356/7_35_101_5_sta/nexmon/src/monitormode.c
