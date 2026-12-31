# 12a. Receive DMA, the ARM side (BCM4356 A3, 7.35.252.108)

Static analysis plus emulation, 2026-12-30. Nothing here ran on the Switch.
**Proven** = read from the A3 code or shown by running that code in an emulator (addresses given). **Measured** = earlier, on the Switch.
**Header** = register or bit name from Broadcom headers for this d11 family (`d11.h` in nexmon and asuswrt-merlin, brcmsmac `dma.c`). **Inferred** = my conclusion. **Unknown** = only hardware can tell.

## Answer

- The receive DMA cannot be given a BM address. It takes "the next waiting frame", and has only a RAM address as a parameter. So "copy BM words X to Y" does not exist as a command.
- It may still be usable indirectly: **let frames wait in BM, record samples over them, then let the DMA take them.** All the parts exist. Whether the DMA reads the data late enough is unknown.
- Frames can wait because the DMA stops when it has no free RAM buffers, and the ARM controls that with one register (d11 0x224).
- For video we also need a supply of waiting frames without radio traffic. The buffer manager has a loopback bit (send queue to receive queue) for that. It is untested here.
- My odds: first experiment succeeds 60 %; loopback works 35 %; the whole route becomes useful for video 25-30 %.

## 1. How a frame gets from BM to RAM

| Item | Finding | Status |
| --- | --- | --- |
| Channels | 6, spaced 0x40. Send = d11 0x200 + 0x40 n. Receive exists for n = 0 (0x220) and n = 1 (0x260) only | Proven: attach 0x1EB8C0 calls `dma_attach` 0x1E5AE8 six times; arguments logged in emulation |
| Registers of receive channel 0 | 0x220 control, 0x224 last free descriptor, 0x228/0x22C ring address, 0x230 status 0 (state in bits 31:28, current descriptor in 12:0), 0x234 status 1 | Layout: header. Partly proven: 0x1A8006-0x1A8022 reads send status at +0x10 and compares the state with 0x20000000 (idle) |
| Control bits | 0 enable, 7:1 receive offset, 10 continue on overflow, 11 no parity | Header |
| Descriptor | 16 bytes: flags (bit 28 = end of ring), length, address low, address high | Header |
| Ring and buffers | 256 descriptors, 100 posted, 1,920 bytes each | Proven as defaults, 0x1EA076 (+0xB4, +0xC, +0x8 of the table). A later override is possible; the experiment reads the real ring |
| Receive offset | 40 bytes in front of the frame, set at 0x1EBF7A just before attach and passed to it for both receive channels | Proven |
| Init and fill | ROM, through the table at 0x7FCB8: +0x58 rxinit, +0x5C rxreset, +0x70 take next frame, +0x74 fill | Calls proven (0x1A912C-0x1A913E, 0x1A7C34, 0x1A7CA4). Names inferred from Broadcom's table order, which fits every use I found |
| Interrupt | 0x10000 (receive) is written to the masks 0x24 and 0x2C, at 0x1A905C-0x1A9062 | Proven |
| Pick-up | 0x1A7BDC takes up to a set number of frames, then calls fill. No caller in RAM, so it is called from ROM | Proven / inferred |

Receive channel 1 is fully set up, but I do not know whether any frames use it.

## 2. The packet memory (BM) and rcv_bm_sp / ep

Emulated `0x1A8DFC` with register 0x15C = 0xB0018705. It makes 480 writes. In order:

| Register | Value | Meaning |
| --- | --- | --- |
| 0x42C / 0x42E | 0 / 0x3FFF | `rcv_bm_sp/ep` queue 0 |
| 0x43A / 0x43C | 0x4000 / 0x7FFF | the same, queue 1 |
| 0x406 | 0x101, then 1 | receive fifo control (reset or select; inferred) |
| 0x542 | 736 | number of buffers = (448 KB - 80 KB) / 512 |
| 0x540 | 5 | bit 0 = start init, bits 4:2 = 1 = 512-byte buffers. **Bit 5 = loopback, 0 here** (names: header) |
| 0x54A, 0x54C, 0x548 | per queue | max, min, then "enable queue" |
| 0x530-0x536 | 104 times | packet entries for queue 7, written by hand |

| Queue | Use | Buffers min / max |
| --- | --- | --- |
| 7 | templates | 104 / 104 |
| 0-4 | send | 16 / 632 |
| 5 | send | 2 / 632 |
| 6 | **receive queue 0** | 121 / 121, map size 118 (0xB00) |
| 8 | **receive queue 1** | 13 / 13, map size 10 |

- Queues 6 and 8 as receive queues: inferred. They are the only ones that also write `RXMapFifoSize` (0xB00).
- **Buffer n is at byte 0x14000 + 512 n.** Inferred, but three things agree: templates are written at 0x14000 (0x1A7AD6); the 104 template buffers end at word 0x8400, exactly where the
  first packets were measured; 736 buffers end at word 0x1BFFF, exactly the last word measured.
- So the samples (words 0-0x4FFF) lie **below buffer 0**. No buffer number reaches them.
- Who allocates: the hardware. The ARM only sets the limits, and writes entries by hand for the templates (start, end and count of buffers; 0x1A8F48-0x1A8F62).
- **`rcv_bm_sp/ep` are not physical addresses.** As byte or word addresses, their ranges would cover the samples or templates, and words 0-0x7FFF did not change while wifi was busy (measured).
  Best reading (inferred): positions in a virtual receive fifo in 4-byte words, 64 KB a queue. The hardware maps them to buffers. The 118 buffers of queue 0 are 59 KB, so they fit.
- Therefore **moving `rcv_bm_sp/ep` will not point the DMA at the samples.** Drop the idea from notes 4 and 9.
- Neighbours: 0x420 / 0x422 = frames waiting, 0x424 / 0x426 = words waiting, queues 0 / 1 (header). The ARM reads 0x422 and 0x426 at 0x1A7B3A-0x1A7B44. At 0x1A92CE-0x1A92FE it calls a routine
  (0x1A7DCA, the counterpart of 0x1A7B94, so MAC suspend; inferred) and then waits up to 10 ms for 0x420 to become 0. That confirms 0x420 as "frames still to be copied", and shows that **the DMA goes on copying while the MAC is suspended** (inferred from this code).
  0xB02 = map status. The fifo test port 0x380 has selectors for the receive fifo's data (0xC0000) and pointers (0xD0000); whether these pointers can be written is unknown.
- `BMCStartAddr` (0x544) is not written by this routine. It might move buffer 0 down to the samples, but its unit is unknown and templates would move too.

**Different reading in note 12b:** queue bounds in 8-byte units, with receive queues of 128 KB each at words 0xC000-0x1BFFF. My objection: this firmware also gives the receive queues 121 and 13 buffers from the
common pool, which would be pointless with a separate area. Not settled. Experiment 1 works either way, because it searches everything from word 0x8400 up, and its mark gives the true address.

**Open contradiction:** 0x15C read 0xB0018305 in earlier captures. With that value the same routine sets 224 buffers, but templates and receive queues alone need 238. So boot most likely saw
0xB0018705. Reading 0x542 settles it: 736 or 224.

## 3. What starts the copy

- A frame in the receive queue, plus a free descriptor. The ARM has no "go" register for a chosen frame (none in the code or headers).
- The microcode puts a 28-byte header in front of each frame: at 0x107F-0x1081 it writes 0x838 to 0x40E, 14 to 0x410, and sets bit 0 of 0x408. Bits of 0x408 also seem to keep or drop a frame.
  Details belong to the microcode note.
- Whether the DMA starts at the end of a frame, or earlier once enough has arrived: unknown.
- **What the ARM can do: hold and release.** The engine stops when its current descriptor equals 0x224 (header, and how fill works). Lowering 0x224 to the current descriptor should hold it;
  writing the old value back should release it. Inferred: the firmware never lowers it. The engine may already have fetched a few descriptors, so a few more frames may slip through.

## 4. Proposal

### What can be aimed where we want: the recording

The sample collector can write into buffers. Its start, stop and current pointers have 20 bits (0x552 / 0x554 / 0x556 plus 0x538 / 0x53A; proven at 0x1C26B6-0x1C2766), and the
firmware has its own large mode that starts at word 0x8000 (0x1B2906). Our `BUF_WORDS` check is what stops it now.

### Sequence for video, with loopback (only after experiments 1 and 2)

Setup, wifi not joined:

1. Suspend the MAC and keep it suspended, so nothing can be sent. Save and clear the masks 0x24 and 0x2C.
2. Write 0 to 0x200, 0x220, 0x260. Wait until the state bits in 0x210, 0x230, 0x270 are 0.
3. Call `0x1A8DFC(hw, 1, 1, 0, 1)`. In emulation it writes 0x540 = 0x25 (loopback on); the rest is as at boot.
4. Receive ring: our own, in RAM, 8 KB aligned. 0x228 = ring, 0x22C = 0, 0x220 = 0x801, 0x224 = ring (nothing free, so it holds).
5. Send ring: descriptors that all point at one dummy block of 2 KB. 0x208 = ring, 0x20C = 0, 0x200 = 0x805 (enable, loopback, no parity).

For each recording:

6. 0x204 = end of the send ring. Wait for state idle in 0x210. The dummy frames now wait in BM.
7. Set start and stop to the words of those buffers, record as now.
8. 0x224 = end of the receive ring. Wait until the current descriptor in 0x230 gets there. The samples are in RAM.

Restore: interface down and up. The firmware's start routine (0x1A8FAC) runs the BM setup with loopback 0 and restarts both receive channels (proven: 0x1A900C, 0x1A912C-0x1A913E). If that fails, reload the firmware.

Unknown, any one of which can end the route:

- Whether loopback also needs microcode help or another register (the headers name a "receive loopback" control, spr2A2, on a later core).
- Which receive queue gets the frames, and whether step 5's loopback bit is needed as well as the one in 0x540.
- Whether waiting frames sit in neighbouring buffers. If not, a recording cannot cover them in one run. A numbered pattern in the dummy data, read back through 0x134, shows the exact order.
- Whether the first bytes of a buffer hold internal data (0x550 = 0x740C gives header lengths 12 and 116).
- Speed. Each recording costs two DMA copies, dummy in and samples out. I found no figure for this engine.
- RAM: 20,000 samples need 80 KB. Smaller pieces work too.

**Other source of waiting frames:** note 12b proposes dummy frames made from SHM by writing 0x40E, 0x410 and 0x408. That needs no new BM setup and no send DMA, so try it before loopback. Steps 7 and 8 stay the same.

### What can go wrong

- Recording over a buffer that belongs to someone else: wifi traffic is damaged. Words 0x5000-0x83FF are the templates and must never be touched.
- The receive queue stays stuck after a hold. Interface down/up or a firmware reload clears it.
- Wrong descriptor address: the DMA writes over firmware RAM and the chip crashes; reload. Experiment 1 avoids this by using only the firmware's own descriptors.
- No step touches PLL, voltage, OTP or flash.

## 5. First experiments

**0. Read only.** With wifi up, read 0x542, 0x540, 0x544, 0x546, 0x420-0x43C, 0xB02, 0x220-0x234, 0x260-0x274. Expect 0x542 = 736 and 0x540 = 4 or 5 without bit 5. Compare 0x15C at the same moment.

**1. Hold, mark, release.** Can data still be changed while a frame waits? No recording, no loopback, no new descriptors. It only listens to beacons.
Run it while the firmware receives beacons, for example during a passive scan. An ordinary scan or a joined network also sends normal wifi frames.

1. Interrupts off. 0x224 = current descriptor from 0x230 (hold).
2. Wait until 0x420 shows 3 waiting frames, 100 ms at most. Suspend the MAC.
3. Search words 0x8400-0x1BFEF for beacons through the port. Overwrite one word inside each beacon's timestamp with 0xF9000000 + its word number.
4. 0x224 = old value (release). Wait 2 ms.
5. Look for the mark in the RAM buffers filled since step 1. Restore 0x130, enable the MAC, interrupts on.

| Result | Meaning |
| --- | --- |
| Mark found in RAM | **The DMA reads BM only at release, from cells we can change.** The mark also gives the frame's BM address. Go on |
| Frames arrived after release, no mark | Data was fetched earlier, or the copies we marked were old ones. Repeat with 10 waiting frames; still none = route closed |
| Current descriptor moves during the hold | The hold does not work this way. Use up all posted buffers instead |
| 0x420 stays 0 | No beacons, or 0x420 is not what the header says. Look at the current descriptor instead |
| Current descriptor does not move after release | Engine stuck: interface down/up. Route doubtful |

The code below compiles (524 bytes). In an emulator with a **simple model of the DMA** it finds the mark if the model reads late, reports failure if the model reads early, and restores 0x224, 0x130 and the MAC
in both cases. That tests the code's logic, not the chip. Before use, add phase 7's checks (`phy_open`, `enter`: is the MAC up, did it really stop).

**2.** The same, but instead of marking, record 128 words over one waiting frame. Samples in RAM = the principle is complete.
**3.** One dummy frame (note 12b, experiment C). If the engine refuses it, loopback with one numbered 2 KB frame. Only step 3 decides whether the route helps video.

```c
struct e1 { u32 status, ptr, st0[4], frames[4], stamped, checked, tag, where, us; };
#define TAG 0xF9000000u
static u32 frm(struct phy *p) { return D16(p, 0x420) | (u32)D16(p, 0x424) << 16; }

/* Hold receive DMA 0, let `want` frames wait in packet memory, change them there, release, look in RAM. */
void exp1(struct phy *p, struct e1 *r, u32 want, u32 wait_us)
{
    u32 s = irq_off(), port = D32(p, 0x130), ring = D32(p, 0x228), a, w0, w1, w2, t, i, k = 0, cd;

    r->status = 1; r->tag = r->checked = r->where = 0;
    r->ptr = D32(p, 0x224);
    r->st0[0] = D32(p, 0x230); r->frames[0] = frm(p);
    cd = r->st0[0] & 0x1FFF;
    if ((ring & 0xF) || ring < 0x180000 || ring >= 0x240000 || !(D32(p, 0x220) & 1))
        goto out;                                   /* not the layout this note expects: nothing changed */
    D32(p, 0x224) = (r->ptr & ~0x1FFFu) | cd;       /* 1. hold: "no buffers left" */
    t = TSF(p);
    while ((frm(p) & 0xFF) < want && TSF(p) - t < wait_us)
        ;
    r->us = TSF(p) - t;
    mac_suspend(p);                                 /* 2. no more frames */
    r->st0[1] = D32(p, 0x230); r->frames[1] = frm(p);

    D32(p, 0x130) = 0x21000;                        /* 3. find beacons, words 0x8400-0x1BFFF */
    w0 = D32(p, 0x134); w1 = D32(p, 0x134);
    for (a = 0x8400; a < 0x1BFF0; a++, w0 = w1, w1 = w2) {
        w2 = D32(p, 0x134);
        if (!((w0 >> 16 == 0x80 && w1 == 0xFFFF0000u && w2 == ~0u) || (w0 == 0x80 && w1 == ~0u && (w2 & 0xFFFF) == 0xFFFF)))
            continue;
        D32(p, 0x130) = (a + 7) << 2;               /* 4. mark: a word inside the beacon's timestamp */
        D32(p, 0x134) = TAG | a;
        D32(p, 0x130) = (a + 3) << 2;
        k++;
    }
    r->stamped = k;
    r->st0[2] = D32(p, 0x230); r->frames[2] = frm(p);
    D32(p, 0x224) = r->ptr;                         /* 5. release */
    t = TSF(p);
    while (TSF(p) - t < 2000)
        ;
    r->st0[3] = D32(p, 0x230); r->frames[3] = frm(p);

    for (i = cd; i != (r->st0[3] & 0x1FFF) && r->checked < 100; r->checked++) {  /* 6. buffers filled since */
        v32 *d = (v32 *)((ring & ~0x1FFFu) | i), *b = (v32 *)d[2];
        if ((u32)b >= 0x180000 && (u32)b < 0x23F000 && !((u32)b & 3))
            for (a = 0; a < 32; a++)
                if ((b[a] & 0xFF000000u) == TAG) { r->tag = b[a]; r->where = (u32)&b[a]; }
        i = d[0] & 1u << 28 ? ring & 0x1FFF : i + 16;
    }
    r->status = r->tag ? 0 : 2;
    D32(p, 0x130) = port;
    mac_enable(p);
out:
    irq_restore(s);
}
```

## Reproduce

`dma-arm/` (scratch file, not kept) (lost after a reboot): `bmc_emu.py` (BM setup and DMA attach; stops with an error after the six attach calls, which are all it is needed for), `exp1.c`, `exp1_emu.py`.
