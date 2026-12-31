# 12d. Dummy receive frames with a body (BCM4356 A3, 7.35.252.108)

Static analysis plus emulation, 2026-12-30. Nothing here ran on the Switch.
**Proven** = read from the A3 image or microcode (address given). **Measured** = earlier, on the Switch (note 11, `phase8`). **Header** = name from an openly published header.
**Inferred** = my conclusion. **Unknown** = only hardware can tell.

> **Warning, added after the first run: do not use `exp4` or `loop1` as written.** `exp4` crashed the chip and froze the Switch (forced reboot). Likely causes, not proven: (1) ring pointers are cut to 13 bits, but the chip's own
> values have at least 14 (0x224 = 0x2E80 with the ring at 0x202060), so the engine never meets its stop point; (2) interrupts came back on while the channel still pointed at a foreign ring, which the firmware then read as its own.
> The toy model shares both assumptions. The next test (`exp5` in `phase8.c`) changes only 0x40C and keeps the firmware's ring.

## Answer

- **The 28 bytes come from d11 register 0x40C.** The firmware's start table writes 0x1C to it. A published register list calls it `RCV_STATUS_LEN`.
- Try `0x40C = 248` and `0x410 = 124`, one copy per frame. **248 bytes is the most that one copy can bring** (0x410 has 7 bits).
- **1-2 KB frames are probably not needed.** Earlier measurements indicate that waiting frames lie packed one behind the other. With our own descriptor ring, short frames can land one behind the other in RAM too, without gaps.
- The width of 0x40C is unknown. The first experiment reads it back.
- My odds: 0x40C is the cause 85 %; it accepts 248 65 % (at least 120: 75 %); the whole route becomes useful for video 45 %.
- Loopback (task 3) is only the reserve plan, 25 %. Note 12a had an error there: see section 3.

## 1. What sets the 28 bytes

| Fact | Status |
| --- | --- |
| Start table 0x1D7B5C holds `0x406=1, 0x406=0, 0x40C=0x1C, 0x406=0x101, 0x406=0x100, 0x40C=0x1C, 0x406=0` (0x1D7E84-0x1D7EB4) | Proven |
| The interface start routine 0x1A8FAC applies this table (0x1A9002-0x1A9004), so interface down/up writes 28 again | Proven |
| 0x40C is spr006, `RCV_STATUS_LEN` (`ihr.inc` for d11 rev 54); `SPR_RXE_Status_len` in nexmon's b43-v2 `spr.inc` | Header; rev 54 is a neighbour of our rev 48 |
| No other write of 28, 14 or 7 to a receive register in the two start tables. The microcode never touches 0x40C; it writes 14 (16-bit words) only to 0x410 (1080) | Proven |
| Unit of 0x40C is bytes: 28 = 14 x 2 = the header the microcode appends | Inferred, strong |
| 0x406 bit 0 = reset, bit 8 = which queue is meant; 0x40C exists once per queue. With 0x406 bit 8 = 0 (as it stands after start) 0x40C means queue 0 | Inferred from the order of the writes |
| Highest value of 0x40C | **Unknown.** Nothing in code or headers shows it |

The others that were suspected:

| Register | Verdict |
| --- | --- |
| 0x410 | Length of one copy, 16-bit words. **7 bits:** 1,000 gave 52 words of 32 bits, and 1,000 mod 128 = 104 = 52 x 2 (measured, my reading). Use at most 124 |
| 0x550 = 0x740C | Send side: 12 and 116 are the short and long send header (20 and 124 bytes in `d11.h`) less 8. Not this |
| 0x546, 0x1A4, 0xB00 | Pool size, not set by this code, and number of buffers for the receive map (118 / 10). Not this |
| 0x404 | Start value 0xB4; how many bytes of a radio frame are copied to shared memory. Not this |

**Do several copies add up to one longer frame?** Probably not when 0x408 goes to 0 in between. The counts of experiment `exp3` (length 8: no frame, 16: one, 100: six) fit "8 bytes a step, 4 steps a frame, each copy starts afresh"
(25 steps / 4 = 6). Counting 4-byte words, or carrying left-overs over, would give seven for length 100. So make the copy exactly as long as the frame, and a multiple of 8 bytes.
If the copy is shorter than 0x40C, no frame appears; if it is longer, the rest may stay in the queue as a left-over.

### Why 248 bytes are enough

- **Waiting frames are packed, not one per buffer.** The same field of four ping frames (`exp1`) lay at words 0x18DC3, 0x18B69, 0x18218 and 0x186AD, which is word 67, 105, 24 and 45 of a 512-byte buffer.
  If every frame began a new buffer, these would be equal. (Measured; the conclusion is inferred, since these pings have equal headers.)
- One frame needs one descriptor. A ring holds up to 512 (13-bit pointer, 16 bytes each; header). 80 KB = 323 frames of 248 bytes.
- If descriptor k points at `base + 248 k`, the samples come out in one piece.
- Creating the frames costs about 1 us each (about 1 us for a short one measured), whatever the frame length. So 80 KB costs about 0.3 ms.
- Not known: how many frames may wait. About 50 were seen. There may be a separate list of frame lengths (the test port has a "receive frame status" area, 0xE0000). Experiment part B measures it.

## 2. Other ways to put a body into queue 0

| Way | Finding |
| --- | --- |
| Other bits of 0x408 | Header names: bit 0 start copy, bit 2 suspend, bit 5 frame has padding. The microcode's 0x14 and 0x110 drop a frame (1958-195A). Nothing means "take a body from memory" |
| 0x454 / 0x456 / 0x418 | Expected length, fill level of the radio-side fifo, bytes received. They only describe data from the radio. 0x454 made no difference (measured). No route |
| Radio-side loopback | Needs the send engine to run. Ruled out |
| Test port 0x380 | Selectors for receive fifo data / pointers and frame status data / pointers exist (header). Whether they can be written, and what they mean with this memory layout: unknown. Blind writes there are a poor first test |
| 0xB00, 0xB02 | Size and status of the map from the queue to buffers. No way to name a buffer found |
| BMC copy engine 0x526-0x52E | Goes to shared memory or the transmitter only (note 12b) |

Found on the way: `BMCStartAddr` 0x544 = 0x140 in the start table (0x1D7B84), and buffer 0 is at byte 0x14000. So its unit is 256 bytes (inferred, closes a question of note 12a). It could move the pool down over the samples, but is not needed.

## 3. BMC loopback

**Correction to note 12a, step 5:** bit 2 of the send control (0x805) is the DMA engine's *own* loopback, named "loopback enable" in the DMA headers. It most likely bypasses the packet memory. It must stay 0; use the firmware's value 0x140901.

- `0x1A8DFC(hw,1,1,0,1)` sets up the packet memory again and writes 0x25 to 0x540: loopback on (proven in emulation; bit name: header).
- Code: `loop1` below. One 2 KB frame with numbered words, on send channel 0, with rings for both receive queues.
- Which receive queue gets the frame, whether the 124-byte send header is removed, and whether the hardware moves the frame without the microcode: **unknown**. Broadcom lists a separate register for this on a later core
  (`RCVLB_DAGG_CTL`, 0x944), which suggests loopback needs more than the one bit.

**Can anything go on air?**

- Suspending the MAC alone is **not** a full guarantee. I followed every jump from the microcode's suspended loop (0EDC). With "MAC enabled" (condition 0x24) false and no flush request (0x2E), it reaches 345 instructions, none of which
  writes 0x500 / 0x502 (send control) or the receive engine (proven, `cfg.py`). But a flush request leads through 0EE0 -> 0F44 -> 0144 back into the main loop, which can send. Loopback with a full send queue is close to that path.
- So `loop1` stops the microcode: 0x120 bit 1 (`MCTL_PSM_RUN`) = 0, then 0x500 = 0, and it checks both. All writes that start a transmission found so far are made by the microcode. With it stopped, none can happen. That the hardware never sends on its own is inferred.
- **The microcode must not run again before a firmware reload**, because a frame could still be in a send queue. Never write 0x566 (suspend/flush) in these tests.
- For the dummy frames of section 1, a suspended MAC is enough, since no send queue is filled. That holds if wifi is not joined and the send queues are empty.

Undo: `loop1` stops all three DMA channels, runs the packet memory setup without loopback, leaves the microcode stopped. Then reload the firmware.

## 4. First experiment (`exp4`)

Test image, wifi not joined, reload afterwards. Call `exp4(p, &r, arg, 248)` with the 8 KB ioctl buffer; copy `r` into `arg` afterwards. Writes in order:

| Step | Writes |
| --- | --- |
| 1 | Interrupts off, suspend MAC. 0x40C = 0xFFFF, read back (= which bits exist), 0x40C = 28 |
| 2 | 0x220 = 0; wait until 0x230 bits 31:28 = 0 |
| 3 | 0x220 = 0x80801, 0x228 = own ring, 0x22C = 0, 0x224 = ring & 0x1FFF: nothing free, so frames wait |
| 4 | 0x40C = 248, 0x40E = 0x838, 0x410 = 124 |
| 5 | Per frame: 0x408 = 2, 0x408 = 3, wait until 0x420 rises, 0x408 = 0 |
| 6 | Write 0xF9000000 + number into the first word of each buffer 104-735, through 0x130 / 0x134. Templates are not touched |
| 7 | 0x224 = (ring + 16 n) & 0x1FFF: release |
| 8 | Look for the numbers in RAM. Then the same with 200 frames that all land in one place: how many may wait, and how fast they leave |

| Sign | Meaning |
| --- | --- |
| `mask` has the bits of 248, `cnt` = 16, numbers in RAM every 512 bytes | **Works.** The numbers also give the buffers and their order |
| `mask` = 0x7F, 0x3F or 0x1F | Narrow register. The code goes on with 120, 56 or 24 bytes. 120 is still useful |
| `mask` = 28 or 0 | Not writable or not readable now. Look at `cnt` before giving up |
| `cnt` larger than `took` | 0x40C did not take effect, frames are still 28 bytes |
| `took` = 0 | The engine wants more data than the copy brings (unit not bytes?), or needs a reset after the change. Try 0x406 = 1, then 0 |
| Numbers not every 512 bytes | Frames are not packed. Then samples get lost between frames |
| `took2` below 200 | Limit of waiting frames |
| `ticks2` | Time for `took2` x 248 bytes, in CPU cycles (about 240 a us, from the timer read time in note 11) |

Undo, in the code: 0x220 = 0 and wait (the buffer goes back to the firmware, so no DMA may be left), 0x40C = 28, 0x408 = 0x14, 0x110, old value, 0x130 old value. The MAC stays suspended and receive DMA 0 stays off,
because the firmware's own ring position is lost. **Reload the firmware.** If status bit 0x100 is set, reload at once.

Tested: both functions compile (1.6 KB together) and run in an emulator with a **toy model** of queue, map and DMA, for several register widths, a limit of 64 waiting frames and three buffer positions. No DMA left the buffer, no template was hit,
and the undo values were right. That tests the code's logic, not the chip.

**Next, if it works:** run it twice without a reload to see whether the same buffers come back; then record 512 words over frames; then the full cycle.

## 5. The video cycle

Setup once, wifi not joined: MAC suspended, receive DMA stopped, own ring, 0x40C = 248. Per piece:

1. **Fill:** 240 frames (59,520 bytes). Queue 0 has a map of 118 buffers = 60,416 bytes = 15,104 samples (proven number, inferred meaning).
2. **Where they are:** buffer b = words 0x5000 + 128 b, up to 0x5000 + 128 b + 127. The recording must cover one physical run. Order inside the run does not matter, since the numbering run tells which buffer comes out where.
   If the buffers do not form one run, or change from piece to piece, run the packet memory setup `0x1A8DFC(hw,0,1,0,1)` before each fill (480 writes, estimate 0.05-0.1 ms). That should give the same order each time (inferred).
3. **Record:** start and stop = first and last word of the run, as 20-bit values (0x552, 0x554, high bits in 0x538; the firmware's setters do this, note 12a). `BUF_WORDS` must allow this range, and only this range: never below 0x8400.
   With the queue idle, a foreign buffer inside the run is free or belongs to an empty send queue, so overwriting it does no harm (inferred).
4. **Release:** 0x224 = end of ring.
5. **Joints:** no gap if frames are packed and descriptors follow at 248 bytes. The queue's write position moves on from piece to piece, so the first sample need not be at a buffer start. The numbering shows it, or reset the queue with 0x406 = 1.

More than 15,104 samples a piece: raise the map size in the firmware's table (halfword at 0x1DA6CC, now 118) to 157 or more and move the queue bounds (0x42E = 0x4FFF, 0x43A = 0x5000) before the reset with 0x406. Spare buffers exist. Untested; do it last.

**To Linux:**

- **First: ARM RAM and the existing reply.** Point the descriptors at the reply buffer and release about 4 KB at a time, pack it to 8+8 bits, release the next. No extra RAM is needed. Still 5 replies for 20,000 samples.
- **Later: straight to host memory.** Descriptor address high word = 0x80000000, low word = bus address, as the firmware does for received data. Stock brcmfmac gives a program no such address. It needs a small kernel module that allocates a DMA buffer
  for the card, maps it into swrx and hands the address to the ioctl. A wrong address here writes into other host memory (unless the IOMMU stops it), so only after the RAM version works.

### Time for 20,000 samples (80 KB raw). Estimates unless marked

| Part | Today (measured) | DMA to RAM | DMA to host |
| --- | --- | --- | --- |
| Create 323 frames | - | 0.3 ms | 0.3 ms |
| Record at 20 MS/s | 1.0 | 1.0 | 1.0 |
| Move | about 4 (with packing) | 0.3-0.8 | 0.3-0.8 |
| Pack | - | 0.4 | - |
| Replies | 1.4 | 1.4 | 0.3 |
| swrx between requests | 0.5 | 0.5 | 0.1 |
| **Sum** | **about 7 ms (8 measured as a whole)** | **about 4-4.5 ms** | **about 2-2.5 ms** |

- The DMA speed is assumed to be 100-250 MB/s. Only "26 KB in under 2 ms" was measured. `ticks2` will settle it.
- With the default queue size this is two recordings, which adds about 0.3 ms.
- Waiting for the right picture line (about 2 ms live) comes on top in all three columns.

## Code

Uses the helpers of `phase8.c` (`D16`, `D32`, `TSF`, `cycles`, `irq_off`, `irq_restore`, `mac_suspend`). `phy_open` and the checks of `enter` must come first.

```c
#define DSB() __asm__ volatile("dsb" : : : "memory")
#define EOT (1u << 28)

/* Stop receive channel ch (0x220 or 0x260). 0 = stopped. */
static u32 rx_stop(struct phy *p, u32 ch)
{
    u32 t = TSF(p);
    D32(p, ch) = 0;
    while (D32(p, ch + 0x10) >> 28)
        if (TSF(p) - t > 1000)
            return 1;
    return 0;
}

/* Our own ring on a stopped channel. No descriptor is free yet, so frames wait. */
static void rx_ring(struct phy *p, u32 ch, u32 *ring)
{
    D32(p, ch) = 0x80801;                       /* as the firmware, but no 40-byte offset (bits 7:1), no split (bit 9) */
    D32(p, ch + 8) = (u32)ring;
    D32(p, ch + 0xC) = 0;
    D32(p, ch + 4) = (u32)ring & 0x1FFF;
}

/* n dummy frames of len bytes: a multiple of 8, at most 248. Returns how many the queue took. */
static u32 fill(struct phy *p, u32 n, u32 len)
{
    u32 i, t, c;
    D16(p, 0x40C) = len;                        /* RCV_STATUS_LEN, bytes; normally 28 */
    D16(p, 0x40E) = 0x838;                      /* source in shared memory: any, it is only read */
    D16(p, 0x410) = len / 2;                    /* 7 bits, 16-bit words */
    for (i = 0; i < n; i++) {
        c = D16(p, 0x420);
        D16(p, 0x408) = 2;
        D16(p, 0x408) = 3;
        t = TSF(p);
        while (D16(p, 0x420) == c)
            if (TSF(p) - t > 20)
                goto out;
        D16(p, 0x408) = 0;
    }
out:
    D16(p, 0x408) = 0;
    return i;
}

struct e4 { u32 status, old, mask, took, cnt, words, st, ticks, page[8], at[8], took2, cnt2, words2, st2, ticks2; };

/* buf: the 8 KB ioctl buffer. MAC stays suspended and the receive DMA off: the caller reloads the firmware. */
__attribute__((noinline)) void exp4(struct phy *p, struct e4 *r, u8 *buf, u32 len)
{
    u32 s = irq_off(), port = D32(p, 0x130), fc = D16(p, 0x408), i, k, t, *ring, *data, end;

    mac_suspend(p);
    r->status = 1;
    r->old = D16(p, 0x40C);                     /* expect 28 */
    D16(p, 0x40C) = 0xFFFF;
    r->mask = D16(p, 0x40C);                    /* which bits exist */
    D16(p, 0x40C) = r->old;
    if ((r->mask & len) != len)
        len = r->mask & 0xF8;                   /* narrower than hoped: the longest frame that fits */
    if (len < 16 || (D16(p, 0x420) | D16(p, 0x424)) || rx_stop(p, 0x220))
        goto out;                               /* 0x424 may hold a left-over; then run again after a reload */

    ring = (u32 *)(((u32)buf + 15) & ~15u);     /* at most 201 descriptors, 3.2 KB, not across an 8 KB line */
    if (((u32)ring & 0x1FFF) > 0x2000 - 201 * 16)
        ring = (u32 *)(((u32)ring + 0x1FFF) & ~0x1FFFu);
    data = ring + 17 * 4;                       /* at worst 3,216 + 272 + 3,968 bytes from buf: fits */
    for (i = 0; i < 16 * 248 / 4; i++)
        data[i] = 0;

    /* A. 16 frames into 16 consecutive places in RAM */
    for (i = 0; i < 17; i++) {
        ring[4 * i] = i == 16 ? EOT : 0;
        ring[4 * i + 1] = len;
        ring[4 * i + 2] = (u32)data + i * len;
        ring[4 * i + 3] = 0;
    }
    ring[4 * 16 + 2] = (u32)data;
    DSB();
    rx_ring(p, 0x220, ring);
    r->took = fill(p, 16, len);
    r->cnt = D16(p, 0x420);
    r->words = D16(p, 0x424);
    for (i = 104; i < 736; i++) {               /* number every buffer behind the templates, first word */
        D32(p, 0x130) = (0x5000 + 128 * i) << 2;
        D32(p, 0x134) = 0xF9000000u | i;
    }
    end = ((u32)ring + 16 * r->took) & 0x1FFF;
    t = cycles();
    D32(p, 0x224) = end;                        /* release */
    for (i = 0; i < 4000 && (D32(p, 0x230) & 0x1FFF) != end; i++)
        ;
    r->ticks = cycles() - t;
    r->st = D32(p, 0x230);
    for (i = k = 0; i < 16 * len / 4 && k < 8; i++)
        if (data[i] >> 24 == 0xF9) {
            r->page[k] = data[i] & 0xFFFFFF;
            r->at[k++] = 4 * i;                 /* expect every 512 bytes: contiguous frames, pages in this order */
        }

    /* B. how many frames may wait, and how fast they leave: 200 descriptors that share one place */
    if (rx_stop(p, 0x220))
        goto out;
    data = ring + 201 * 4;
    for (i = 0; i < 201; i++) {
        ring[4 * i] = i == 200 ? EOT : 0;
        ring[4 * i + 1] = len;
        ring[4 * i + 2] = (u32)data;
        ring[4 * i + 3] = 0;
    }
    DSB();
    rx_ring(p, 0x220, ring);
    r->took2 = fill(p, 200, len);
    r->cnt2 = D16(p, 0x420);
    r->words2 = D16(p, 0x424);
    end = ((u32)ring + 16 * r->took2) & 0x1FFF;
    t = cycles();
    D32(p, 0x224) = end;
    for (i = 0; i < 20000 && (D32(p, 0x230) & 0x1FFF) != end; i++)
        ;
    r->ticks2 = cycles() - t;
    r->st2 = D32(p, 0x230);
    r->status = k ? 0 : 2;
out:
    if (rx_stop(p, 0x220))                      /* must be off before buf is given back */
        r->status |= 0x100;
    D16(p, 0x40C) = r->old;
    D16(p, 0x408) = 0x14;                       /* drop what is left, as the microcode does (1958-195B) */
    D16(p, 0x408) = 0x110;
    D16(p, 0x408) = fc;
    D32(p, 0x130) = port;
    irq_restore(s);
}

struct lb { u32 status, ctl, tx0, tx1, cnt[2], words[2], rx[2], bmc, found[2], first[2]; };

/* One numbered 2 KB frame, send queue 0 to a receive queue. Afterwards the firmware MUST be reloaded. */
__attribute__((noinline)) void loop1(struct phy *p, struct lb *r, u8 *buf)
{
    u32 s = irq_off(), i, q, t, *tr, *rr[2], *f, *d;
    int (*bmc)(u32, u32, u32, u32, u32) = (void *)FN(0x1A8DFC);

    mac_suspend(p);
    D32(p, 0x120) &= ~2u;                       /* MCTL_PSM_RUN off: nobody is left who could start a transmission */
    D16(p, 0x500) = 0;
    r->ctl = D32(p, 0x120);
    r->status = 1;
    if ((r->ctl & 3) || (D16(p, 0x500) & 1))
        goto out;
    D32(p, 0x200) |= 2;                         /* suspend, then stop the send DMA */
    t = TSF(p);
    while (D32(p, 0x210) >> 28 == 1 && TSF(p) - t < 1000)
        ;
    D32(p, 0x200) = 0;
    t = TSF(p);
    while (D32(p, 0x210) >> 28 && TSF(p) - t < 1000)
        ;
    if (D32(p, 0x210) >> 28 || rx_stop(p, 0x220) || rx_stop(p, 0x260))
        goto out;
    r->bmc = bmc(p->hw, 1, 1, 0, 1);            /* packet memory set up again, 0x540 bit 5 = 1 */

    tr = (u32 *)(((u32)buf + 127) & ~127u);     /* three rings of two, together 96 bytes */
    rr[0] = tr + 8;
    rr[1] = tr + 16;
    f = tr + 32;                                /* 2,048 bytes out */
    for (i = 0; i < 512; i++)
        f[i] = 0xF9000000u | i;
    for (i = 0; i < 31; i++)
        f[i] = 0;                               /* send header, long form, 124 bytes, no flags */
    f[2] = (2048 - 124) << 16;                  /* FrameLen, bytes 10-11 */
    d = f + 512;                                /* two receive places of 2,048 bytes */
    for (i = 0; i < 1024; i++)
        d[i] = 0;
    tr[0] = 3u << 30; tr[1] = 2048; tr[2] = (u32)f; tr[3] = 0;      /* start and end of frame */
    tr[4] = EOT; tr[5] = 0; tr[6] = (u32)f; tr[7] = 0;
    for (q = 0; q < 2; q++) {
        u32 *g = rr[q];
        g[0] = 0; g[1] = 2048; g[2] = (u32)(d + 512 * q); g[3] = 0;
        g[4] = EOT; g[5] = 2048; g[6] = g[2]; g[7] = 0;
        DSB();
        rx_ring(p, 0x220 + 0x40 * q, g);
    }
    D32(p, 0x208) = (u32)tr;
    D32(p, 0x20C) = 0;
    D32(p, 0x200) = 0x140901;                   /* the firmware's own value; bit 2 (loopback inside the DMA) must stay 0 */
    D32(p, 0x204) = ((u32)tr + 16) & 0x1FFF;
    t = TSF(p);
    while (TSF(p) - t < 200)
        ;
    r->tx0 = D32(p, 0x210); r->tx1 = D32(p, 0x214);
    for (q = 0; q < 2; q++) {
        r->cnt[q] = D16(p, 0x420 + 2 * q);
        r->words[q] = D16(p, 0x424 + 2 * q);
        D32(p, 0x224 + 0x40 * q) = ((u32)rr[q] + 16) & 0x1FFF;
    }
    t = TSF(p);
    while (TSF(p) - t < 200)
        ;
    r->status = 2;
    for (q = 0; q < 2; q++) {
        r->rx[q] = D32(p, 0x230 + 0x40 * q);
        for (i = 0; i < 512; i++)
            if (d[512 * q + i] >> 24 == 0xF9 && !r->found[q]++) {
                r->first[q] = i << 16 | (d[512 * q + i] & 0xFFFF);
                r->status = 0;
            }
    }
out:
    D32(p, 0x204) = D32(p, 0x210) & 0x1FFF;     /* undo: all DMA off, loopback off, queues empty; the microcode stays stopped */
    D32(p, 0x200) = 0;
    if (rx_stop(p, 0x220) | rx_stop(p, 0x260))
        r->status |= 0x100;
    bmc(p->hw, 0, 1, 0, 1);
    irq_restore(s);
}
```

## Reproduce

`dma-body/` (scratch file, not kept) (lost after a reboot): `ini.py` (start tables), `cfg.py` (what the suspended microcode can reach), `exp4.c`, `emu4.py`.
Headers: `ihr.inc` for d11 rev 54 from an openly published d11 debugger (see note 12c), nexmon `b43-v2/debug/include/spr.inc`, asuswrt-merlin `d11.h` and `sbhnddma.h`.
