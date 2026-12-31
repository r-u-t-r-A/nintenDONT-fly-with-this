# 12b. Can the microcode move samples out of packet memory? (BCM4356 A3, 7.35.252.108)

Static analysis, 2026-12-30. Nothing here ran on the Switch. Numbers like `0D83` are microcode instruction numbers (hex); `0x1A8E3C` style numbers are ARM addresses.
**Proven** = read from the code. **Inferred** = my conclusion. **Unknown** = only hardware can tell.
Microcode register `sprNNN` is ARM register d11 + 0x400 + 2 x NNN (checked against 0x492, 0x552, 0x556). `[0xNNN]` is a shared memory (SHM) word; its byte address is double.

## Conclusion

- **No direct way found.** No microcode register seen takes a packet memory (BM) address as the source of a received frame. The one copy engine that reads BM writes to SHM or to the transmitter, not to the receive queue.
- **One indirect way is open:** let frames wait in the receive queue, record samples over their contents, then let the normal receive DMA carry them away. The microcode side needs only a way to make dummy frames without a radio signal. The registers suggest one; it is untested.
- My estimate that the whole chain works: about 25 %. The first test below is cheap and needs no microcode change.

## 1. The receive path

| Step | Instructions | What is written |
| --- | --- | --- |
| Frame start | 0AA9-0AAA | spr02a (0x454) = 6; FIFOCTL1 spr004 (0x408) = 0x40 |
| Copy of the first bytes to SHM | 0AB4, 0AD8 | spr002 (0x404) = byte count. The microcode reads them from SHM word 0x7DD on |
| Length known | 0AE7-0AEA | spr02a = length from spr02b (0x456, 14 bits, bit 15 = not ready); spr004 = (r22 or 0x20C) << 4 |
| **Accept** | **0BFB** | **spr004 = r22 << 4, plus bit 1** ("start copy") |
| Wait for the end | 0C1E-0C23, 0C63-0C68 | condition 0x06 (receive complete); 0x0D = queue full, goes to the error path |
| Length for the host | 0D79-0D80 | `[0x838]` = spr00c (0x418, bytes received), + 2 if padded. Above `[0x10]` it is dropped |
| **Append header, hand over** | **0D81, then 107F-108B** | **spr007 (0x40E) = 0x838, spr008 (0x410) = 14 words of 16 bits, spr004 bit 0 = 1.** Then wait for condition 0x0B (queue busy) to rise and fall |
| Done | 0D87, 0D8F | spr004 bits 1:0 cleared |
| More of an A-MPDU follows | 0D83 | spr004 low bits = 0x22, back to the wait loop |
| Drop | 0F1F-0F22, 1957-195D | spr004 = 0x14, then 0x110 |

- Proven: the writes and their order. The names come from the b43 headers.
- Inferred: **setting spr004 bit 0 is the "frame complete, send to host" step.** On the good path nothing else is written to the receive engine after it. The hardware then raises the waiting-frame count and the DMA takes over.
- Proven: the microcode never writes a BM address, a write pointer or a DMA register for reception. It does not touch 0x42C, 0x42E, 0x43A or 0x43C (the queue bounds). The ARM sets those at 0x1A8E3C-0x1A8E54.
- Inferred: r22 bit 10 (0BF8), which becomes spr004 bit 14, selects receive queue 1.
- Proven: the ARM reads 0x420 and waits for it to reach 0 (0x1A92D6-0x1A92FE), and reads 0x422 and 0x426 (0x1A7B3A-0x1A7B44). Open headers name them frames waiting (queues 0, 1) and, for 0x424 and 0x426, words waiting.

### Where the receive queues probably are

- Templates take 0x68 buffers of 512 bytes from word 0x5000, so they end at word 0x8400 (0x1A8EFC, 0x1A7AD6). That is exactly where packets were first seen.
- 0x15C was read as 192 KB on some occasions and 448 KB on another. The difference is 256 KB. The queue bounds run from 0 to 0x7FFF; in units of 8 bytes that is also 256 KB.
- Inferred, medium confidence: **receive queue 0 = words 0xC000-0x13FFF, queue 1 = words 0x14000-0x1BFFF, 128 KB each.** Transmit buffers would then be words 0x8400-0xBFFF. Why 0x15C changes is unknown.
- Easy check with the existing dump: received packets should appear only from word 0xC000, sent ones mostly below.

## 2. Presenting a BM range as a received frame

- **Choosing the range: no.** No register for it was found (proven for the microcode, inferred for the hardware). A frame lies where the queue's own write pointer stands.
- **Filling a range that already belongs to a frame: possible in principle.** The queue holds real frames until the DMA has descriptors. The ARM can write any BM word through 0x130/0x134, and the capture can too (section 4).
- **A dummy frame without a radio signal: unknown, worth a test.** Bit 0 makes the engine copy spr008 words from SHM into the queue. The ARM can reach 0x408, 0x40E and 0x410 itself, just as it writes 0x406 and 0x492. Whether the engine accepts a header without a preceding frame is unknown.

Length limits:

| Limit | Value | Status |
| --- | --- | --- |
| Length from the radio header | 14 bits; the microcode drops more than 0x3FF0 = 16,368 bytes (0AE0-0AE1) | proven |
| Largest frame for the host | SHM byte 0x20 (0D80); value set by the ARM | proven; value not read |
| Header copy (dummy frame) | width of 0x410 and size of SHM; firmware uses only 28 bytes | unknown |
| All waiting frames | one queue, 128 KB | inferred |

A capture of 20,000 samples is 80 KB, so it needs several frames: 5 of 16 KB, or about 40 of 2 KB.

## 3. The copy engine at 0x526-0x52E

| Register | Meaning | Evidence |
| --- | --- | --- |
| 0x548 bits 3:0 | which transmit queue; 7 = templates | 0A04, 198A |
| 0x526 | bit 15 start; bit 10 = to the transmitter instead of SHM; bits 6:0 frame or buffer index; bits 8:7 a mode; bit 9 set after use | 0287, 02B1, 0626, 0A07, 1995, 19BF |
| 0x528 | byte offset, below 512 | 198C, 0A06 |
| 0x52A | length in bytes | 1994; 199A divides it by 4 to count 32-bit entries |
| 0x52E | destination, **SHM byte address** | 1990 writes 0xFB8, and 199B reads the result at word 0x7DC |
| condition 0x2F | rises, then falls when done | 1996-1997 |

- Proven: sources are named by queue and index, not by BM address. Index 0 of queue 7 is the first template (the ARM's offset 0 = BM byte 0x14000), so **the sample area below it cannot be named** as things are set up. The ARM fills the index table through 0x530-0x536 (0x1A8F48-0x1A8F62).
- Proven: only two destinations are ever used, SHM and transmitter. Inferred: there is no third.
- The code clips a piece to `[0xA]` bytes (1991-1993). Speed is unknown; the microcode just waits.
- The other engine, SHM DMA at 0x860-0x866, is used only between SHM and the transmit side (02A3-02DA, 04FF-0508, 06A6-06A9).
- BM to SHM to receive queue (this engine plus the header copy) is a complete hardware path on paper. It has more unknowns than section 6 and would need samples in template buffers.
- BMCCTL (0x540) bit 5 is a transmit-to-receive loopback. Boot leaves it off (0x1A900C). It moves transmit frames, so samples would have to belong to one. Not a first step.

## 4. Capture into the receive area

- Proven: the pointers are 20 bits (0x552/0x554 plus 0x538), in 32-bit words. The ARM code has a second setting, start 0x8000 and 0x14000 words (0x1B2906-0x1B2920), which ends at word 0x1BFFF, the last word of the memory.
- Inferred, about 85 %: **a capture can be aimed at words above 0x8000.** Setting the pointers is enough; no microcode is involved.
- The microcode only starts and stops captures (194, 1962) and compares the current pointer with start plus an offset in one test routine (1A7E-1A81). It never sets start or stop.
- Proven: the microcode's triggered capture runs while the MAC receives. SHM byte 0x794 starts it from the main loop (0196-0197); bits of SHM byte 0x792 choose the receive event that ends it (0A21, 0A34, 0A5D, 0CB7, 0CD1, 0F13).
- Inferred: capture and reception, and so the receive DMA, can run together. Whether samples get lost then is unknown.
- **Risk:** this overwrites packets. Wrong bounds could hit transmit buffers or templates. Keep the MAC suspended, stay at or above 0xC000 once that is confirmed, and reload the firmware afterwards.

## 5. A microcode change, if one is needed

- Proven: the image is 0xD4D0 bytes at 0x200404, that is 6,809 instructions of 8 bytes plus one of zeros. The size is stored at 0x20D8D4. 0x1EB3B8 loads it once, through ROM 0x43E44, and marks that at +0x76.
- 0x15C bits 15:13 = 4, which open headers list as 8,192 instructions. Inferred: about 1,380 are free, from 0x1A9A on.
- In the ARM image other data follows the microcode directly, so do not make the array longer. Write the extra instructions after loading, through 0x160/0x164 (the brcmsmac method), while the microcode is stopped.
- **None is needed for the tests below:** the ARM can write the same registers. It only helps if the ARM turns out too slow or cannot see "busy" (condition 0x0B has no known ARM register).

Smallest change: replace the call at 0EE3 (made in the suspended loop when `[0x3D0]` is not 0) by a call to this. It assembles to 13 instructions with b43-asm; jump targets must be placed for address 0x1A9A.
That call site is the firmware's own table loader, so a real patch needs a mailbox word of its own.

```
	or	[0x3D1], 0x0, spr008		; length in 16-bit words
	orx	7, 8, 0x8, 0x38, spr007		; from SHM word 0x838
	orx	7, 8, 0x0, 0x2, spr004		; accept
	or	spr004, 0x0, 0x0
	orx	0, 0, 0x1, spr004, spr004	; append header = hand over
	add	spr119, 0x64, r33		; give up after 100 us
w1:	je	spr119, r33, out
	jnext	0x0B, w1
w2:	je	spr119, r33, out
	jext	0x0B, w2
	orx	1, 0, 0x0, spr004, spr004
out:	orx	7, 8, 0x0, 0x0, [0x3D0]
	rets
```

## 6. Proposal

For each picture piece, MAC suspended and packet detection off:

1. Hold the receive DMA (ARM side: no descriptors, or suspended).
2. Put enough dummy frames into queue 0 to cover the samples: for each, 0x40E = 0x838, 0x410 = length, 0x408 = 2, 0x408 = 3, wait until 0x420 rises, 0x408 = 0.
3. Save the few words between frames through 0x130/0x134 (length and header, if they lie in BM).
4. Capture with start and stop inside queue 0. If the queue wraps there, use two captures.
5. Write the saved words back. This costs a few samples per frame.
6. Release the DMA. The ARM's receive code must recognise these frames and not treat them as wifi.

It fails if any of these is false: dummy frames are accepted; their length can reach at least about 1 KB; the DMA reads frame contents late, not when the frame arrives.

## 7. First experiment

**A. Read only.** While wifi receives, read 0x406, 0x420-0x426, 0x42C, 0x42E, 0x43A, 0x43C, 0x540-0x546, 0x15C and 0x1A4, and sort the packets in a dump by direction.
Success: received packets only at 0xC000 and above. Otherwise the layout above is wrong; stop and correct it first.

**B. Overwrite one waiting frame.** No microcode, no capture.

1. Hold the receive DMA, let a few pings with a known pattern arrive, suspend the MAC. 0x420 must be above 0.
2. Find the pattern in BM through 0x130/0x134. Overwrite 16 words in the middle of one payload with a marker.
3. Release the DMA and look at that frame in ARM RAM.

| Sign | Meaning |
| --- | --- |
| Marker arrives | Contents are read late. The idea lives; go on to C |
| Old pattern arrives | The DMA had already fetched the data, or reads another copy. Drop the idea |
| 0x420 stays 0 | The DMA was not held |

**C. One dummy frame.** MAC suspended, DMA held, a pattern in SHM from word 0x838 (save and restore it), length 14 first, then step 2 of section 6 once.

- Success: 0x420 goes up by one, 0x424 goes up, and the pattern is in BM. Then try longer lengths.
- Failure: 0x420 does not move within 100 us. Undo with 0x408 = 0x14, then 0x110. The microcode does the same when the MAC is enabled again (0EF7).

Risk: B and C can upset wifi until the firmware is reloaded. Neither touches PLL, voltage, OTP or flash, and neither sends anything by itself.
Normal wifi before the suspend still transmits, for example acknowledgements.

## Reproduce

Listing: `readout-re/a3.asm` (scratch file, not kept); MFG43455 (`mfg.asm`) and `4358.asm` there have the same hand-over routine (102D-102F and 1031-1033).
Test assembly: `dma-ucode/inj.asm` (scratch file, not kept). Neither survives a reboot; note 9 says how to rebuild the listing.
Names: nexmon `bcm4339/structs.common.h`, b43 `spr.inc` and `cond.inc`, and `d11.h` from the public asuswrt-merlin source.
