# Faster readout and Raceband: measured on the Switch (2026-12-30, evening)

Image: phase 7 (`fw-patch/src/phase7.c`, sha256 efae97ea...). Replaces the speed figures in note 8. VTX R1, 25 mW, same room.

| Step | Whole picture renewed every |
| --- | --- |
| phase 5, untimed pieces | 1.4-1.9 s |
| phase 6: 8+8 bit samples, 8 KB replies, start at a given us, stitching in its own thread | 0.5-0.6 s |
| phase 7: receive resampler at half rate (20 MS/s), 16 lines a piece | 0.3-0.4 s |

- Phase 6 packed samples equal the plain readout (0 of 4080 differ). Starts are within about 1 us of the time asked for.
- Resampler (note 9, idea A) works: 20,400 samples take 1,020 us, clean video. True rate is about 0.05 % off; the stitcher measures it.
- Phy 0x467 bits (idea B) give no 20 MS/s setting. Bit 9 halves only modes that run at 80 MS/s.
- Gain: the firmware's initial gain clips at a few metres. swrx now lowers it (`gain_cut`, about 3 dB a step). This removed most smearing.
- TUNE (note 10): the synthesizer reports lock at 5655-5880 MHz, 1 ms a retune. Video confirmed on R1, R3, R6, R7 and R8.
- swrx tunes 3 MHz below the channel, so that the chip's notch at its centre misses the picture. Offsets of 3-4 MHz either way look clean; 0 gives streaks.
- Chromium's VP8 recorder crashes on the Switch; H.264 worked in a separate test. The page now uses H.264 (not yet tried there).
- **Colour works** (live, R1). Cause of black and white: the NTSC colour carrier's phase differs from piece to piece. `Stitcher::chroma()` measures
  the burst in each piece (steady to 0.999 within a piece) and turns the colour part of the FM phase to one common carrier. The frame is kept twice,
  because the carrier moves half a cycle a frame. NTSC only; PAL colour would need four copies.
- Stitching with colour takes about 6 ms a piece on the Switch, just under the 7.6 ms capture cycle. Faster capture will need this split over two cores.
- **Resampler limit: the ratio must stay under 3.0** (measured at 5766-5914 MHz: 95/32 works, 96/32 times out). Twice the normal ratio passes that from
  about 5745-5766 MHz up, which was the "capture failed, status 1" on R6/R7. The firmware now caps it at 95/32 (GRAB's last byte) and reports the normal ratio; the chip then
  samples up to about 4 % faster and `Chip::capture` interpolates to 20 MS/s. Pieces hold 15 lines there instead of 16.
- **Tint:** the sample rate follows the tuned frequency, off by up to about 0.1 %. Uncorrected, 0.07 % turns the hue 45 degrees by the end of a line (pink on R3). `place()` now
  moves the angle along the line. An offset of +3 MHz still looks slightly yellow; -3, the default, looks right.
- **Level dips (R7, `tests/levels.cpp`, fixed gain, 20 s):** smooth dips of 50-250 ms, up to 15 dB on antenna 0 and 9 dB on antenna 1. So they are not made by the gain control; they look
  like fading, not yet proven. The antennas often dip together (correlation 0.57), so switching gains little: below -6 dB 1.7 % of the time instead of 2.4 %. Auto now checks the other antenna every 6th piece.
- After swrx quits, NetworkManager scans for some seconds; captures fail during that time.
- Open: page settings (antenna, comb, ...) reset when the receiver restarts.

## Where the time of a piece goes (`tests/cost.cpp`, R7, about 8 ms by itself, about 10 ms live)

| Part | Time |
| --- | --- |
| Recording | 1.0 ms |
| Reading and packing 20,000 samples | about 4 ms (200 ns a sample; the port alone was measured at 150) |
| Message overhead, 5 requests | about 1.4 ms (0.28 ms each) |
| swrx between requests | about 0.5 ms |
| Live only: waiting for the right line, other work | about 2 ms |

- GRAB `step` 3 sends samples in pairs with one store: 4,080 samples take 1.10 ms instead of 1.19-1.27.
- Full CPU clock (start.sh sets it and puts it back) saves about 0.1 ms on a small request, but live pieces/s did not change measurably.
- **Recording while reading saves at most the 1.0 ms**, so it alone does not give 10 pictures/s. That earlier estimate was wrong. The port's 150 ns a sample alone limits a full frame
  to about 100 ms, so 10 pictures/s is the ceiling of this method, with zero overhead.

Next, by expected gain: less waiting live (about 2 ms), recording while reading (1 ms), one field instead of two (half the lines), then the read-only DMA test (note 9, section 3).

## Read-only DMA test (2026-12-30): positive

Test image `phase8` (phase 7 with READ up to the end of the memory; not for normal use). The Switch was joined to a wifi network for about a minute, with patterned pings, and the memory was
dumped 12 times (`READ`, 1,024 words a request). No capture ran.

- Register 0x15C said 0xB0018705 = 114,688 words (448 KB). The earlier captures had 0xB0018305 (49,152 words by the same formula), so the formula or the register's meaning is **not certain**; but all 114,688 words
  could be read, and packets were found up to the last block.
- **Received and sent packets lie in this same memory**, readable in plain, from about word 0x8400 to 0x1BFFF. Beacons (network name), both MAC addresses, IP headers of both directions and the ping pattern were all found.
- Words 0-0x7FFF (which include the sample area, 0-0x4FFF) did not change at all while wifi was busy.
- So the engine that moves received packets to the host's side reads from the memory that captures write to. This answers the "unknown which" in note 9, section 3.
- **Not shown:** that this engine can be pointed at samples. Open: units of `rcv_bm_sp/ep`, how a buffer gets its place, what starts a receive DMA, and whether a capture may be aimed at words above 0x8000.

## Hold, change, release (2026-12-30): the DMA route works in principle

Test image `phase8`, command 0x719 (`fw-patch/src/phase8.c`), wifi joined for a minute, patterned pings from the laptop at 3 ms.

- **Hold works:** d11 0x224 = two descriptors past the active one (0x234). Setting it to the current descriptor (note 12a) does not stop the engine. 0x420 then counts waiting frames (up to 20 tried), 0x424 waiting words.
- **Release works:** old value back to 0x224; 20 frames (26 KB) were gone 2 ms later. The true speed was not measured.
- **Data changed while waiting arrives changed.** Marker words written through 0x130/0x134 came out in Linux: 118 markers in 51 of 1,735 pings, at the right offsets (every 512 bytes).
- **Split receive:** a frame uses two descriptors. The first 0x88 bytes go to ARM RAM; the rest (up to 0x778 bytes) goes to an address with high word 0x80000000, which is host memory over PCIe. So this DMA delivers straight to Linux.
- A frame lies in 512-byte buffers whose numbers often follow each other, but not always.
- No memory window onto the packet memory in the chip's core list (EROM). A timer read costs 33 cycles, the sample port 36: the bus crossing is the limit, so faster ARM reads are not possible.
- Still open: making frames wait without radio traffic, recording over them, and getting the result to swrx.

## Dummy frames (2026-12-30): accepted, but only 28 bytes each

Command 0x719 op 3, wifi not joined, MAC suspended, receive DMA held (note 12b, experiment C).

- Writing 0x40E = 0x838, 0x410 = length, 0x408 = 2 then 3, then 0 puts data from shared memory into receive queue 0 within about 1 us. No radio signal is needed. The start value of 0x408 (0, 2 or 0x40) and 0x454 make no difference.
- 0x410 counts 16-bit words and is honoured up to about 104 (1,000 gives 52 words of 32 bits).
- **A frame ends after every 7 words of 32 bits, 28 bytes, however the data is cut up**: length 8 adds no frame, 16 adds one, 100 adds six. 28 bytes is the size of the header the microcode appends to each frame.
  So this path counts everything as header. Frames with a body need another source, or another header size.
- The first two frames did not show: the DMA still had two or three free descriptors.
- After the release the firmware took about 50 such frames without harm.
- swrx: about 2 % of captures ignore the slower sample rate and end 22 or 475 us early. They made displaced bands. `Piece::bad` drops them.
- swrx `fast` setting (on by default): each line also fills its neighbour in the other field. New picture about every 0.23 s instead of 0.38 (R7).

## Longer dummy frames (2026-12-30, evening): 0x40C sets the length

- First try (`exp4`, own DMA ring) crashed the chip: no reply to the command, then Linux froze about when the script reloaded the driver (kern.log ends there). Forced reboot. Rule since then: **after a chip timeout, do not reload the driver; reboot.**
- Second try (`exp5`: firmware's own ring, held; only 0x40C and 0x410 changed) ran cleanly and the chip kept answering.
- 0x40C was 28, has 8 writable bits, and went back to 28.
- **Lengths 56 and 120 bytes: exactly one frame per copy, with exactly the right number of words, in under 1 us.**
- Length 248: 50-51 words arrive instead of 62, and the frame count is off. So one copy brings about 200 bytes at most. The later 28-byte copies added words but no frame: a left-over upsets the count.
  Use 120 until a longer length is shown to be clean.
- At 120 bytes, 20,000 samples (80 KB) need 667 frames. Not known yet: how many frames may wait, whether they lie one behind the other, DMA speed, and recording over them.

## Packet count test (`exp6`): crashed the chip, then Linux (2026-12-30, 21:37)

Times are from kern.log and the saved panic log.

- 21:37:03 test image loaded; the first `exp6` run follows. It made one counted packet (30 words at 0x8D00).
- 21:37:13 the chip no longer answers. **The script still printed "chip still answers"**: it took the exit code of `tail`, not of `tune.py`. The missing `mpc/chanspec` line was overlooked.
- 21:38:03 the corrected `exp6` is started; its first step unloads the driver from the dead chip. SErrors and CPU stalls in `brcmf_pcie_remove`, then a kernel panic (soft lockup).
- So **the corrected `exp6` never ran**, and 700 packets were not the cause. exp4's freeze was probably the same: chip dead, then driver reload.
- Suspected, not proven: `exp6` numbers all packet memory from word 0x8400 up, including buffers the firmware is using. `exp3` and `exp5` made packets without that and the chip lived. **Do not run `exp6` with the memory fill.**
- `fwload.sh` now refuses to unload the driver if the chip timed out since its last start. Not installed on the Switch yet.

## Why the chip died: long dummy frames reached the firmware (likely, 2026-12-30, 21:47)

- `exp7` (memory only read, not numbered) also killed the chip, so the numbering in `exp6` was not the cause.
- With receive held, two buffers stay with the DMA, so the first two frames still go to the firmware. In `exp3` and `exp5` those were 28 bytes: chip lived. In `exp4`, `exp6` and `exp7` they were 120 or 248 bytes: chip died, every time.
- Rule: **send 28-byte frames until two of them wait, only then make longer ones, and never release long ones to the firmware.**

## 120-byte frames: packed without gaps, 127 may wait (2026-12-30, 21:50, `exp7`)

- 16 frames of 120 bytes after two waiting ones of 28: 494 words waiting (expected 494), 19 us. Read back: **one frame starts right behind the other, also across the edge of a 512-byte buffer.** No header or gap in between.
- 700 asked for in one command: **127 wait (3764 words = 2 x 7 + 125 x 30), then no more are accepted.** 193 us in all. The chip still answered afterwards, and a reload worked.
- Buffers used: 122-124, then 128-154 in rising order. 125-127 were skipped, so the order has jumps.
- Adding frames in a second command killed the chip (cause unknown). Do everything within one command.
- Consequence: one round carries 3764 samples of 32 bits at 120 bytes. About 200 bytes per frame would give about 6300; 248 did not work, the sizes between are not tested. A piece of 20,000 samples needs several rounds.

## Recording over waiting frames works (2026-12-30, 21:57, `exp8`)

- In one command, one MAC suspend around everything: 2 + 125 dummy frames, then a capture over the longest run of their buffers (words 0xD180-0xDDFF, 3200 samples). Capture status 0, stop = current = 0xDE00.
- Afterwards still 127 frames and 3764 words waiting. The 640 words read back are signal (sd 21-25), none equals the old frame content. The chip answered afterwards.
- The first 8 words of the buffer behind the run changed. Likely the collector also writes the stop word itself (start + count). **Keep one spare word behind each recording.**
- The buffers are not the same each time (122.. before, now from 258 up), so the run must be looked up every time.
- Still open: sending those frames out by DMA without handing them to the firmware.

## A frame takes two descriptors, always (2026-12-30, 22:03, `exp9`)

- Receive control 0x80A51: on, 40 bytes offset, split. Ring at 0x202060, 256 entries, 200 posted. Even entries: 0x88 bytes in ARM RAM. Odd entries: 0x778 bytes in host memory (high word 0x80000000).
- 28-byte frames too use both entries. The frame counts as gone once its first part is out; it then waits for its second entry. So the hold must end on an even entry.
- 120-byte frames do not fit the first part (40 + 120 > 136), so 24 bytes go to the host. `exp4` assumed one entry a frame.
- 128 frames are one full round of the ring: afterwards the engine is back at the same entry and the firmware's own counters still fit.

## DMA works: record, send, hand back (2026-12-30, 22:1x, `exp10`, tools/e10.py)

One command: hold, 2 short + 125 long dummy frames, record 3199 samples over their buffers, borrow the firmware's ring, send, one short frame more, put the ring back.

- **127 frames, 15 KB, sent into ARM RAM in 158 us** (about 95 MB/s). The same words through the port take about 565 us (150 ns each).
- After 128 frames the engine is at the same entry as before (0xB0), no frame is left, the firmware got its ring back and the chip answered afterwards. One clean run so far; not yet repeated in a loop.
- Compared with packet memory, 20 frames, 600 words: 588 equal. The 12 others are all the same word of the frame, the first of the tail (+0).
  It looks as if the hardware clears bits 8-11 of its Q half (0xF0F0 for 0xFFF0), which shows only for negative values. For |Q| < 256 the sign gives them back; otherwise interpolate. To be confirmed.
- Layout of a 120-byte frame in its first entry: bytes 0-91 at +40, the last 28 bytes at +0. The second entry is not used.
- Borrowed entries need: start mark (bit 31) on every even one, end mark (bit 28) on entry 255. Unposted entries have neither; the engine then stops (state 3).
- Time for a round of about 3700 samples, estimated: 150 make + 190 record + 160 send = 0.5 ms. Not yet measured as a cycle, and without the way to Linux.
- Next: (1) repeat it many times in one command, (2) send straight to host memory, (3) swrx.

## DMA repeated: 20 of 20 clean; the loop inside the firmware froze Linux (2026-12-30, 22:03-22:15)

- `exp11` (cycles in one command, ring borrowed before the recording, interrupts off throughout): Linux hard lockup in the first cycle, 22:03:29. Cause not proven.
  Suspect: the firmware ran in between and refilled the borrowed ring, so the DMA wrote to a wrong host address. **Do not run `exp11`. Record first, borrow the ring only for the sending.**
- `exp10` as 20 separate commands (tools/e12.py): every run sent all 127 frames in 157-158 us, ended at its starting entry, gave the ring back; the chip answered afterwards.
- The buffers move on by 3792 words (0xED0) a run, so their place can be predicted. In runs 0-15 (first 16) the bodies were right everywhere (0 wrong words).
- From the 17th run on the packet memory had wrapped round and the free buffers were no longer in one piece (runs of 13-22 buffers). Three of those four comparisons show about 480 wrong words, one found no match.
  Probably the compared window crosses a jump, so the comparison is wrong, not the data. **Not shown yet.** Possible cure: set the packet memory up again (0x1A8DFC).
- The first word of the tail differs in 14-20 of 20 frames, positive values too. So the sign trick is not enough; replace that sample (1 in 30) by interpolation, or find what is written there.

## All frame lengths up to 248 bytes work (2026-12-30, `exp13`, op 9)

- The copy (0x408) must stay on until all words have arrived. `dummy()` switched it off at the first one; `dummy_all()` waits. Then 120, 128, ... 248 bytes all arrive whole (4 of 4 each).
- Time to make one, in CPU cycles: 342 up to 152 bytes, 419 from 176 to 240, about 500 at 248. At about 287 cycles/us (from 125 frames in 149 us) 240 bytes take about 1.5 us.
- 4852 words sent in 193 us: 25 words/us. The whole round closed cleanly again. The data comparison does not apply here: the window assumes 120-byte frames.
- Per 240-byte frame (60 samples, 3.0 us of signal at 20 MS/s): make 1.5 us, send 2.4 us. So a continuous stream is possible on paper **if recording, making and sending overlap**. Not tested.

## Recording and sending overlap without slowing each other (2026-12-30, `exp14`, op 10, two runs)

- Recorder started by us (0x492 |= 0x30), 127 frames sent meanwhile: **recorder 39.6-40.3 samples/us in every phase, before, during and after; sending 159 us as when alone.** Whether samples were lost or damaged was not checked.
- **Mistake:** the stop pointer is set inside the firmware's `collect_now()` (0x1C2768), which was bypassed. The recorder ran to word 0xAFFF instead of 0x4FF0, over the templates (0x5000-0x83FF) and packet buffers, in both runs.
  The chip still answered; the firmware was reloaded right after. The test image was deleted from the Switch.
  The source now sets the stop pointer and reads it back before starting. That fix has not been run on the chip.
- Borrowing the ring takes about 80 us and giving it back about 100 us. Too slow for each round: a continuous stream has to keep it borrowed.

## 0x40C explains the crashes; first continuous stream (2026-12-30, evening, op 10, tools/e15.py)

- **0x40C has two jobs:** frame length while a frame is made, and length of the tail that is put in front while it is sent. While the DMA moves it must be 28.
  With 240 no frame left the chip and it died. That also fits exp4, exp6 and the first exp7 (long length set while frames were going out). It replaces the earlier explanation "long frames reach the firmware".
- 0x410 counts down to 0 when a copy is complete; 240 bytes take about 1 us. With an entry length of 288, a 240-byte frame lands in one piece: 212 bytes at +40, the last 28 at +0.
- **Turns** (make up to 48 frames at 0x40C = 240, send at 28) while the recorder runs: 256 frames, **14,588 samples recorded without a break in 720 us (20.3 MS/s)**, all sent after 783 us.
  4 frames checked: 59 of 60 words equal, each frame exactly 60 words behind the last; only word 53 (first of the tail) differs.
- With 512 frames the recorder caught up after 877 us (17,800 samples): making and sending in turns is slower than recording at 20 MS/s. The code closed the ring cleanly and the chip lived.
- A second stream command after a clean one killed the chip. Cause unknown; now checked that the DMA rests before the long length is set.

## Continuous stream, repeatable: 5 of 5 (2026-12-30, late evening, op 10)

- Cause of the crash at the second stream: **the body of a long frame only leaves when another frame follows.** After the last 240-byte frame 53 words stayed behind and the DMA stood in state 1 (busy). Cure: the last frame of a stream is a 28-byte one.
- Five streams with separate commands: 14,588 to 14,972 samples each without a break, 720-740 us, all sent about 60 us later, 4 frames compared in each, only word 53 ever differs.
- The sixth refused to start: packet memory had wrapped round and no run of 50 buffers was free in one piece. It needs either a reset of the packet memory (0x1A8DFC, not tried) or streams that can jump.
- Rate: recording 20.3 MS/s, but the lead falls from about 7,300 to 2,930 words in 740 us, so making and sending manage roughly 14 MS/s, about 70 % of real time (estimate).
- Not done: data to Linux (all of it still ends in ARM RAM and most is thrown away), swrx.

## Straight into Linux memory, with real video (2026-12-30, 22:50, op 10 with a bus address, kmod/swdma.c, tools/e16.py)

- `kmod/swdma.ko`: 4 MB coherent buffer on the BCM4356's PCI device, bus 0xFF400000, shown as /dev/swdma (root). Built on the Switch; its header package has x86 helpers, so a copy in ~/switch-analog-fpv/kmod/hdr has fixdep, modpost and genksyms rebuilt. Loaded by hand only.
- Entries: length 256, address = bus address, high word 0x80000000. Frame n lies at buffer + 256 n: last 28 bytes at +0, first 212 at +40.
- Three streams: 256 of 256 frames in Linux memory each time, no page outside touched, no kernel message. Checked frames equal packet memory except word 53.
- On R7 (tuned 5877): FM-demodulated, **10 sync-like pulses in a row, 64.64-64.74 us apart at an assumed 20.25 MS/s, so even within 0.1 us: no gap.** The true rate is a little higher (NTSC is 63.56 us).
- To Linux is slower than to ARM RAM: all sent after 870-880 us instead of 785-795. On R7, where the chip samples faster, the recorder caught up near the end of 256 frames.
- Next: a lean firmware command without the packet memory scans, wrap-round of packet memory, faster sending, then swrx.


## Live in the receiver at 60 pictures a second (2026-12-30, 23:30, firmware phase 8, swrx, tools/e27-e29.py)

| R7, 25 mW | before (phase 7) | now |
|---|---|---|
| signal recorded | about 10 % | about 30-38 % |
| pieces a second | 95 | 450-496 |
| pictures painted by the Switch's own page | 4-5 /s | **54-60 /s** |
| each picture row renewed (mean) | 4 /s (estimate) | about 18 /s |
| 95 % of the rows newer than | 0.2-0.4 s | 0.16-0.19 s |

**60 a second is how often the screen is updated. Only about a third of each field's lines is new each time**; the rest is the last known.
- One command is one piece (op 11 in phase8.c): 256 frames, about 15,170 samples (0.74 ms) in 1.5 ms. More rounds do not help: the recorder catches up (29 of 60 late with 384 frames).
- **Where the packets lie:** buffers are handed out in the order they were freed, a fixed round of about 604-608. Received wifi packets disturb it. swrx learns the order at each tuning from numbered frames (op 11, round bit 9, 24-28 pieces) and records only where it rises.
- **Setting the packet memory up again (0x1A8DFC) does not restore the order; it scrambles it.** Loading the firmware does.
- **Quiet:** op 13 / 12 add / take one of the firmware's counted "deaf" calls (0x1BD108), so no packets are received. TUNE resets that count: quiet comes after it.
- **Do not keep the MAC suspended between commands.** The radio then fell back to its own channel within a second (level 46 instead of 2600), probably the firmware's watchdog. Tuning again cures it.
- The firmware's power-up takes until its next once-a-second round; swrx waits 2.2 s before tuning.
- `src/direct.cpp`: each line is demodulated once and drawn at once (NTSC only; PAL uses the old way, untested on the new path). It finds the vertical sync itself. About 1.3-1.8 of 4 cores with the page painting.
- If the chip's receive engine sticks, swrx stops asking and says to restart the Switch. Not seen since the count above works.
- Not tested: other channels with a transmitter on them, PAL, weak signals, moving pictures judged by eye, hours of running.

## Tearing in motion (2026-12-30, late night)

The user saw heavy tearing. A 5 s recording of the feed (`swrx/tests/rec.py`, `recan.py`) confirmed it: stripes of very different age.

| R7 | before | now |
|---|---|---|
| pieces a second | 403-496 | 560-580 |
| new rows in each picture | 23 % | 35 % |
| time between two renewals of a row: mean / 99 % / longest | 71 / 317 / 550 ms | 47 / 134-150 / 200-330 ms |

- **Up to 4 recordings in one command** (op 11, field `more`): the ring is borrowed once, the next frames are made as soon as the last left. About 340 us between two recordings instead of about 760. Following recordings stop at 14,600 samples, else the recorder catches up.
- Asking the recorder where it is takes long: every 16th frame is enough. Asking more often made it catch up.
- **Aimed starts:** `Direct::plan` picks each start so that the recording covers the rows that have waited longest.
- **Motion compensation** (`src/flow.cpp`): each new stripe is compared with the older rows around it, one camera motion (shift plus change across the picture) is fitted to the last tenth of a second, old rows are drawn where they belong by now. On-screen text is recognised and stays in place. 8-9 ms a picture on the Switch; no added delay by design.
- Error of the shown rows against the rows received next (bench: `tests/flowbench.cpp`, `mkrows.py`), pictures with motion: made-up camera motion with the real receive pattern 17.7 -> 9.9; the real recording with the camera moved 17.0 -> 14.2 (its row times are only known to a picture).
- **Restart needs fresh firmware.** Without a reload the buffer order was so mixed up that only 150 pieces/s came. start.sh now reloads each time (about 10 s). Eight channel hops in one run cost nothing (573-581 pieces/s).
- Limits: things that move on their own (people, other quads) are moved with the camera's motion until renewed; very fast starts still show stripes for a moment; what enters at the edge is old until received.
- **Not tested: strong camera motion live with the new version** (the camera lay almost still), PAL, hours of running, R1/R3/R6 with a transmitter on them.

## Less tearing, less CPU (2026-12-31, 00:35)

Measured on 12 s of received rows with the user moving the camera (`captures/switch-rows-motion-20261231.bin`): older rows against new ones at the same moment and place.

| | rows left where they were | camera motion only | + local motion, bad rows dropped, older copies |
|---|---|---|---|
| mean difference (about 4.7 with a still camera) | 29.4 | about 16 | **13.9** |

- `flow.cpp`: motion of parts of the picture on top of the camera's (near objects), rows of pure noise and damaged black rows dropped, one older copy of each row kept to fill gaps, remaining gaps blended, dark picture edges not moved along, on-screen text learned while the picture is still.
- CPU: before, up to 350 pieces in 2 s were dropped while the camera moved. Now 10 in 12 s: `restore_centre` in eight lanes (same result), 1.785 GHz while receiving. 23 % of the CPU free, 55 C after about 30 s.
- Live, camera moved hard: 628-643 pieces/s, 60 pictures/s, no radio errors. Stripes remain where the picture moves 30-50 px a field.
- A transmitter losing power for seconds: the receiver locked again by itself.

## 2026-12-31, morning: less tearing, worked out on the laptop only (NOT yet run on the Switch)
Scored with `dev/flowscore.cpp` on recorded rows. Seam = extra step in the picture where stripes meet (mean / worst tenth of the pictures), lower is better. Next rows = shown picture against the rows received next. Truth = error against a made-up camera motion whose right picture is known (slow / mid / fast).

| | seam, camera moved by hand | next rows | truth | seam, still camera | laptop time a picture |
|---|---|---|---|---|---|
| no motion compensation | 2.12 / 3.56 | 29.8 | 10.95 / 16.07 / 23.47 | 0.23 (0.31 with noisy rows dropped) | |
| demo version (on the Switch) | 0.86 / 1.75 | 18.96 | 4.23 / 5.08 / 7.87 | 0.34 | 1.29 ms |
| new version (`swrx/src`) | **0.51 / 0.66** | **16.92** | 4.17 / 4.82 / 7.15 | 0.32 | 1.57 ms |

What changed in `flow.cpp`:
- Both directions of the speed are solved together, each comparison weighted by the brightness steps in it: a slanting edge only holds one direction. This gave the most, with fading.
- New stripes are also compared with the older copy of the rows (at most 4 stripes, 20 wide searches a picture).
- The ends of a stripe fade into the stripe beneath over 6 rows.
- Gaps come from the last picture, moved on, but only where that fits the rows above and below; else blended without the row's noise.
- Rows of noise are recognised against what is usual, so a weak signal is still shown.
- On-screen text is learned more strictly and taken out of rows before they are moved.
- Local motion was dropped: no gain any more.
- Camera at rest: the comparisons' own error (2-5 px) moved a still picture about; now such small motion counts as none, fading in between 4 and 8 px over 8 steps. Still picture against the next rows: 5.34 before, 5.02 after (never moved: 5.07).
- Camera at rest: each row is averaged with the copy before it of the same field parity, where the two agree. Flicker between pictures (sd, median pixel) 3.59 -> 2.77, next rows 4.75. Costs 0.35 ms on the laptop, only while still.

Tried and not kept: gaps always filled from the last picture (seam 1.08), picture edges mirrored (seam slightly worse), a correction per stripe (no gain).

Left: very fast shaking is blurred and smeared, on-screen text that blinks or changes is drawn in parts, a slightly flat strip at the left and right edge.

Not known: the time on the Switch. From the laptop's ratio about 8 ms a picture (demo 6.6 ms); an estimate, to be measured first.

PlayRX, fpvDROID, kepyur and mi9-wifi-fpv were looked through for reusable parts (skimmed, headers mostly): nothing taken for this. They get every line, so none of them deals with missing stripes. Worth trying later: PlayRX's newer copy of the decoder (`third_party/fpvdroid/native/dsp`: `colour_cells`, `frame_comb`, `noise_filter`) for noise and colour.

## 2026-12-31, afternoon, on the Switch, VTX on R3 (5732), 25 mW
User's direction: **stop repairing pictures with missing lines, receive all the lines.**

- New `flow.cpp` runs live: 60 pictures/s, 7-9 ms a picture, SNR 34 dB, colour right on R3 in the picture fetched. User: tearing "a little better than after last session". Recording `captures/switch-rows-r3-20261231.bin`: seam while the camera moved (first 6 s) 0.83 demo, 0.60 new; afterwards equal (people moving, a sharp desk edge).
- Time on recordings on the Switch: moving 5.4 ms demo, 6.7 ms new; still 6.2 and 5.5 ms.
- **The luck of the buffer order was NetworkManager.** It took the chip over for about 4 s after each firmware load. Kept off by a file in /run/NetworkManager/conf.d from before the load (`swrx/start.sh`; removed on quit):

| R3 | loads | jumps in the round | pieces/s |
|---|---|---|---|
| before | 6 | 34, 40, 53, 56, 56, 80 | 658, 640, 568, 581, 570, 570 |
| with the file | 5 | 2, 2, 2, 2, 1 | 623, 626, 620, 637, 622 |

  Rows renewed every 39-40 ms on average (46 before, in the runs at 570 pieces/s), slowest 1 % 84 ms (134).
- **Lines: about 6,050 a second of 15,734, so 38 %.** Recorded about 46 % of the time (620 x 0.73 ms); the rest of the difference is lines cut at the ends of recordings.
- Budget for all lines, per frame of 60 samples = 3.0 us of signal: make 1-1.5 us + send 2.4 us, one after the other. That is why the recorder catches up after 0.73 ms, and about 340 us are then lost before the next recording.
- Ideas, not tried: (1) more than 4 recordings a command (saves about 0.4 ms of 4.3); (2) shorten the 340 us; (3) do not send frames that hold only blanking (line blanking 17 %, field blanking 8 % of the signal), so that one recording can go on; (4) make and send at the same time (0x40C is in the way).


## 2026-12-31, evening: one long recording (firmware op 15), 38 % -> 65 % of the lines
Live on R3, 25 mW, the new version from `~/switch-analog-fpv`:

| | before | now |
|---|---|---|
| signal recorded | about 46 % of the time | 80 % |
| lines drawn a second (of 15,734; 14,400 of them are visible) | about 6,050 | 10,280 mean over 52 s, least 7,670 in a 2 s interval |
| rows renewed every | 39-40 ms, slowest 1 % 84 ms | 23 ms, slowest 1 % 66 ms, longest 167 ms |
| pictures | 60/s | 59-60/s |

No chip timeouts. In the 52 s 508 pieces were dropped (1.3 %, console too busy) and 999 were off the line grid (2.6 %, not looked into).

What made it possible:
- **DMA prefetch of 4** (0x220 bits 21-23 = 1): a frame is sent in 2.13 us, 2.27 before. Burst length and threshold make no difference. Prefetch 8 jams the DMA (firmware reload cures it).
- **Making a frame by its length register alone**: the copy switch 0x408 stays on, only 0x410 is written: 1.16 us, 1.45 before. 248-byte frames cost the same and hold 62 samples (not used yet: would give about 3 % more). 480-byte frames do not work.
- Together 3.3 us a frame, 2.96-2.98 needed. So the recorder still catches up, but the stream now goes on: it rests until 6000 words are ready again (about 0.3 ms) and continues, for up to 5120 frames (15 ms of signal in 18.2 ms; call 19.1 ms).
- `long_run()` in `phase8.c`; `Chip::long_stream()` in `chip.cpp`. Up to 6 runs of packet buffers; with a more broken order it falls back to op 11. Frame counts must be multiples of 128.
- Checked with `tools/e32.py` (stream) and `tools/dec32.py` (integrity): over 17 segments all line syncs lie on one grid, spread 0.03-0.07 us. The chip samples at 20.10 MHz there, not 20.25.
- Tried: batch size 32-100 and how often the recorder is looked after: 78.2-79.1 %, hardly matters.
- Motion repair is off with long recordings (`SWRX_MEND=1` brings it back): it took 11 ms a picture and the console dropped pieces. 4 decoder threads instead of 3.
- Delay: a recording is read only when it is complete, so signal is up to 19 ms old before decoding (4 ms before). `SWRX_LONG=2560` halves that for 73 % recorded, 9,500 lines/s. `SWRX_LONG=0` is the old way. The delay to the screen was not measured.

What is still missing (35 %), estimated: pauses of the recorder about 16 % of the time, between commands about 6 %, the rest lines cut at pauses, field blanking (8 % of lines, never drawn), pieces dropped or off the grid.
Next: 248-byte frames; decode while the recording still runs (less delay); join the lines cut off at buffer jumps; why pieces go off the grid.

## 2026-12-31, night: made and sent at the same time, 97 % of the visible lines
R3, 25 mW, 60 s after a fresh start: **13,938 different lines/s on average, least 13,702 in 2 s, of 14,385 visible ones** (240 a field; the older counts included some lines twice). 60 pictures/s, nothing dropped, no pauses, no chip timeouts. Longer runs: see the end of this section.

**The key (0x40C again).** The DMA puts the last 0x40C bytes of a frame in front, into the receive offset (0x220 bits 1-7; 40 as the firmware has it). 28 fits there, 240 never could: that is why nothing was sent with 0x40C = 240.
With **frames of 120 bytes and an offset of 120, 0x40C can stay 120 for making and sending**, so both overlap: 1024 frames in 1190 us, 1.16 us each, against 1.49 us of signal (25.8 against 20.1 MS/s).
- Frames of 30 samples, 128 bytes apart in Linux memory, all in one piece; the first word of each is damaged and interpolated. Host entries of 128 bytes. The two short frames at the start and the one at the end go the old way.
- 500 streams of 15 ms: no pause, least lead 3,524 of 3,750 words. Order of the packet buffers: two short breaks (20 us) every 3.9 ms where it jumps; they cost 1-2 lines each and are most of the 3 % that is missing.

**Receiver**
- One recording = the visible part of one field (`Direct::field`); the break between two commands lies in the invisible lines.
- Pieces of 26,000 samples overlap by a line. Threads no longer wait for their turn. Demodulator and centre correction are one loop (1.10 -> 0.55 ms a piece on the Switch, same picture).
- The radio thread has real-time priority 5.

**Faults found on the way**
- The recorder's place is read in two halves, wrong when it just passes 0x10000: read again if it jumps.
- The chip's stated sample rate is 0.07 % off (20.087, really 20.102 MHz): learnt from the TV lines (`Chip::learn`).
- Short and long recordings give their start about 3 us apart: the line lock moves over (`Clock::wide`).
- About 1 % of the recordings run at the full rate (known quirk). Setting the rate again within the recording does not help. Now seen after 40 us, given up, asked again: costs about 1 ms instead of a field. The first version of this stopped the receiver ("receive engine is stuck") because the frame count was compared with the old one.
- A growing guess of the start delay cut off the bottom of the picture. The delay is always 314 us.

**Longest run so far:** 130 s: 13,941 lines/s on average, least 13,702 in any 2 s, 68 too-fast recordings all recovered, no chip timeouts. Not run for hours yet.

## 2026-12-31, 18:05: the breaks go into the sync pulse, 99 % of the visible lines
R7 (5880), 25 mW, 30 s: **14,262 different lines/s on average, least 14,066, of 14,385**; from about the 60th picture row down 99-100 % of the rows in every field, the top rows 88-98 %. User: "its smooooth now".
- The user saw missing lines at always the same spacing: the places where the packet buffers' order jumps (every 61 lines). The recorder's restart takes 2-3 us; a line has some 6 us between the end of its picture and the next colour burst.
- So the host tells the firmware when a line's sync begins and how long a line is (`run[5]`, `g.when`, `g.rstart`), and the recorder stops at the last such place before the jump, 0.9 us into the sync. The few words left, and runs under 1500 words, are skipped. The first line of a piece may now lack its sync (`Direct::draw`, j = -1).
- R7 samples at 20.62 MHz: a field needs 10,624 frames there.
- Test scripts must keep NetworkManager off the chip before the firmware loads (`dev/run.sh` does now): without that 47 jumps, and the receiver fell back to the old short recordings (5,500 lines/s).
- The user tuned R7, R6, R3 and R1 with the version before this one without trouble. This one was measured on R7 only.
- Open: top rows (some starts are late), the installed start.sh sets the NetworkManager file itself.

## 2026-12-31, 18:16: top and bottom rows, 99.7 % of the visible lines
R7, 25 mW, signal 36 dB, 20 s: **14,347 different lines/s on average, least 14,245, of 14,385**. Installed.
- **One field in ten started 0.1-5 ms late, and the host was the reason, not the chip.** After a command the radio thread waited for locks whose holders (decoder threads) had been pushed off the processor, by the browser among others. Cure: locks with priority inheritance (`src/inherit.h`), decoder threads at nice -10. 145 late fields in 24 s -> 19, most of those caused by the test's own 2-second log (`waits()` sorts for 1.7 ms; not in normal use).
- A recording that would leave the next one less than 2,100 words before the jump is made 128 frames longer (`bad()`). At R7's rate that needs 10,752 frames: 3 of those + 64 KB fill the 4 MB exactly. With the old limit it was made shorter instead and the bottom rows suffered.
- `SWRX_LATE=1` lists every late field and where the time went.
- **Bands of wrong, too strong colours** seen at 28-34 dB (signal had been 49 dB before the VTX was off). Not new: versions before and after this change alternated (`dev/ab.sh`, `dev/abcmp.py`, 14 pictures each, 32-42 dB): rows with wrong colour 1.4 and 2.4 % before, 1.3 and 1.1 % after. Cause not found; reflections or interference are a guess.
- **All four Raceband channels work**, the user's readings: R1 47-48 dB, R3 46, R6 43, R7 45-46. They move even when somebody walks through the room, so differences of a few dB between channels mean nothing.
- Page: "Whole picture every" is gone, the dB beside the picture became four steps with a word (median of 10 s); new: "Lines received" (`lines_pct` in the status, over 2 s). Exact dB: Signal tab only. R1: 98.9 %.

## 2026-12-31, evening: delay
Camera to screen by a photo of a stopwatch (the user, installed version with the browser drawing): **about 120 ms**.
- **`src/view.cpp`: the receiver draws the picture itself**, in a window inside the page's window, over its canvas (EGL/GLES loaded at run time, no headers needed; touches go through). The page (`?own`) says where, at least every 3 s; it draws itself while the menu is open, a picture is held, a clip is recorded or the colours are adjusted. It then still gets 2 pictures/s for Hold.
- A picture is shown when a field is complete (`Direct::wait_field`), no longer by a 60 Hz timer.
- Measured in the program (`SWRX_DELAY=1`): last line on the air -> picture 10-11 ms (most 15-19); picture -> screen 16.4 ms waiting for the refresh, **4 ms without (`SWRX_VSYNC=0`; a tear line is possible)**. The way through the browser was never measured, only estimated at 40-60 ms.
- Not installed yet. Next: decode while the field is being recorded.
- **"Picture -> screen 4 ms" above was wrong: handed over, not visible.** The user saw a low frame rate. (1) Chromium with GPU drawing swaps whole buffers past our window: only its own 2 pictures/s showed. Cure: `--disable-gpu` (page 10 % CPU with the menu closed, some 70 % with it open). (2) compiz then passed on only 29 pictures/s (`dev/rate.py` counts changes on the X screen); `_NET_WM_BYPASS_COMPOSITOR` = 1 changed nothing. (3) Built, NOT tested (blackout): our window in the composite overlay layer, above compiz.
- Always check with `dev/rate.py` (wanted: ~60 a second) and with the eye.
- **The overlay layer works**: 59-60 pictures/s on the X screen (was 29), user: "its smooth now". Browser and compiz together under 5 % CPU. No waiting for the refresh by default (`SWRX_VSYNC=1` turns it on).
- **Decoding while recording** (`Chip::follow`, `cut_up`; off: `SWRX_EARLY=0`). A mark in every 64th frame of the host memory tells what has arrived; where the recorder restarted is read from the firmware's reply in the chip's RAM (PCI BAR 2, read only, every 250 us). Pieces of 27,500 samples, three to a round of the packet buffers.
  Last line on the air -> picture: **10.3 -> 3.7 ms** on average (single fields up to 20-30). Lines 14,333/s, least 14,094, 75 s on R1. Picture -> handed over 4.5 ms. Real delay camera to screen: to be measured by photo.
- Ideas for more: show the field in slices while it arrives (up to 15 ms less at the top, but visible steps in fast movement); find out why the hand-over takes 4.5 ms.
- **User's measurement after that: about 20 ms camera to screen** (stopwatch; its own steps are some 16 ms).

## 2026-12-31, 19:20: coming back after a loss (installed)
User: "receiver struggles with recovering video after a loss". Artificial NTSC through the real lock and drawing (`dev/bench/recover.cpp`, `recover.sh`), 24 losses each at 40 and 12 dB; times until the picture stands right:
| loss | before | now |
|---|---|---|
| 0.1 s, camera kept running | 145-278 ms, 2 of 12 not within 4 s | 2 ms |
| 1 s, camera kept running | 351-475 ms | 9-12 ms |
| camera restarted (any place in the line and frame) | 362-570 ms, 2 of 24 not within 4 s | 28-30 ms, worst 48 |
- **Gain**: with no signal, short bursts at the converter's limit (0.6 % of samples, rms 57) turned the gain down to its end, 9 steps: deaf when the VTX came back. Seen live. Now only if the level is high too (rms > 800). Not covered by the artificial test.
- Lock: kept for 10 s instead of 0.3 s; searched over the whole line after 12 misses; a new place counts when three pieces agree.
- **Height**: recordings of the visible lines only never see the vertical sync; a wrong height could stay. After each loss, and every 10 s, recordings reach over it until it was seen twice (`Direct::check`).
- Page: "lock" goes and comes at once, not every 0.5 s.
- Live test: `dev/fade.sh 24 100 1000 1000,1` (as root on the Switch; puts noise in place of the signal, `SWRX_FADE`), `SWRX_GAIN=1` logs level and gain.
- **Live, R1, real signal replaced by noise** (`dev/fade.sh`): 0.1 s: 13-59 ms (9 of 10; one not back in 4.7 s while the user was switching the VTX, not seen again in 14 more); 1 s: 11-51 ms; 0.1 s with the lock moved to a random place: 30-89 ms; 1 s with that: 28-82 ms. User, VTX off and on: "image recovers very fast".
