# 10. Tuning to Raceband

Static analysis plus emulation of `switch-a3-7.35.252.108.bin`, 2026-12-30.
**Nothing in this note has been run on the Switch.** ROM code was not available.

## Short answer

- No country code or Linux setting reaches above 5825 MHz. The limit is a channel list in the
  firmware, not the country.
- The tuner is not limited to that list. The divider values follow a simple formula, so a row for any
  frequency can be computed. The computed rows equal the vendor's own rows from 5650 to 5825 MHz.
- A new command, TUNE (0x718), can do it at run time without patching vendor code. Draft:
  `fw-patch/src/tune_draft.c`. It passes emulation.

| Channel | MHz | Best from Linux today | With TUNE | Risk |
|---|---|---|---|---|
| R1 | 5658 | 132 = 5660, off by 2: usable | exact | low |
| R3 | 5732 | none (nearest 12-13 away) | exact, or the vendor's own 5730 row | low |
| R6 | 5843 | none | exact | medium: above the vendor's table |
| R7 | 5880 | none | exact | medium |
| R2 | 5695 | 140 = 5700, off by 5: poor | exact | low, see "Spurs" |
| R4 | 5769 | 153 = 5765, off by 4: borderline | exact | low |
| R5 | 5806 | 161 = 5805, off by 1: good | not needed | - |
| R8 | 5917 | none | exact | medium, see "Spurs" |

## What to try, in order

1. Today, no new firmware: R1 on channel 132 and R5 on channel 161.
2. TUNE to **5785**. It is a normal vendor frequency (channel 157), so picture and noise must match channel 157.
   This tests the command itself, not the formula.
3. TUNE to **5730** (R3 is 2 MHz away). This row is the vendor's own, unused by Linux.
4. TUNE to **5732**, then **5658**. First computed rows, inside the vendor's range.
5. TUNE to **5843**, then **5880**, then 5917. Check `status` 0 and compare noise level with 5825.
6. TUNE with 0, then a normal capture on the old channel, to prove the way back.

## 1. Where channels are refused

Proven from code (and the country data by running the firmware's own reader in an emulator):

- The "chanspec" setter is at 0x1985E2. It calls the ROM check 0x5034C and returns -20
  (bad channel) at 0x198E5C. `wlc_set_chanspec` (0x193774) checks again at 0x193790.
- The country data holds 24 rule sets. US/0 and #a/0 allow 36-64, 100-144 and **149-177**. No set allows
  more than 177, and none allows channels that are not normal Wi-Fi channels.
- The phy has its own list at 0x1DC894: 67 pairs of channel and MHz, read by 0x1C9134. After 165
  it jumps to 184 (the 4.9 GHz group). **169, 173 and 177 are missing.**

Inferred, high confidence: a channel must be in both lists. Channels 128 and 144 work on the Switch, and only
US/0 or #a/0 has both, so the country already allows 169-177. The phy list is what refuses them.

Open point: the measured error was E2BIG (7). This code returns 20 for a bad channel, and 7 means "not a station"
in Broadcom's list. The error number may be changed on the way through the driver; the accepted and
refused channels do agree with the lists.

The phy list is in memory that the firmware write-protects, so it can only be changed in the image file.

## 2. How the tuner works

Path (proven): 0x1A8BD8 -> **0x1CAD58** phy set-chanspec -> [pi+0x44] = **0x1C72FC** -> row lookup 0x1B2120
-> radio registers 0x1B64DC -> VCO calibration 0x1B60C0 -> phy registers 0x1C62E0 -> wait for VCO 0x1B611C.

The table has 77 rows of 96 bytes. At boot, 0x1EE860 copies it from 0x1FE508 to the heap (0x1FB6DC is the version for a
40 MHz crystal; the Switch has 37.4 MHz). Pointer: [pi_ac+0xC4C], count: [pi_ac+0xC50]. **The copy is
writable.** If a channel has no row, tuning is skipped silently.

Centre frequencies in the table:

| Range | MHz |
|---|---|
| 4.9 GHz | 4920 4925 4935 4940 4945 4960 4980 5035 5040 5045 5050 5060 5080 |
| 5.2 GHz | 5170, 5180, 5190 ... 5240, 5260 ... 5320 (step 10) |
| 5.5 GHz | 5500 ... 5720 (step 10) |
| 5.8 GHz | 5725 5730 5735 5740 5745 5755 5765 5775 5785 5795 5805 5825 |
| 2.4 GHz | 2412 ... 2472 (step 5), 2484 |

5730 and 5735 are there (channels 146 and 147). 5695, 5732, 5840, 5845, 5880, 5885, 5915 and 5920 are not.
The other local firmware images also stop at 5825.

Fields that depend on frequency (f in MHz; offsets in bytes):

| Offset | Meaning | Formula | Check |
|---|---|---|---|
| +10, +12 | divider, 16 fraction bits | floor(f x 16/3 / 37.4 x 65536) | all 5 GHz rows, both crystals |
| +0C, +0E | the same / 4 | floor | same |
| +54..+5E | bandwidth terms | round(0.4 g), round(2621440 / g), g = f+10, f, f-10 | same |
| +0A | VCO calibration count | straight line | all 63 rows |
| +30 low | loop setting | straight line | all 63 rows |
| +32, +34 | loop filter | 4 straight lines | 5700 and up; below that, copied from the nearest row |
| +2A, +46..+52 | amplifier tuning | steps, no formula | copied from the nearest row |

(5180 and 5290 use a factor of 6 instead of 16/3.) One divider step is 107 Hz.

Will the synthesizer reach 5917? Likely. The vendor's 5290 row runs the VCO as fast as 5951 MHz would, so
all synthesizer values for R6-R8 lie **between** vendor values, not beyond them.
Unknown: how much gain the input amplifier loses above 5825, where its setting stays at the 5825 value, and how
the Switch's external radio parts behave there.

## 3. The TUNE command

Request: key u32, MHz u16 (5645-5925, or 0 = back), flags u16 (1 = also mute the transmitter).
Reply, 36 bytes: status, chanspec before/after/official, MHz, lock, synthesizer registers, bandwidth registers, calibration mode.
New statuses: 8 = associated, 9 = VCO calibration did not finish, 10 = table not as expected.

What it does:

1. Refuses if associated, if the crystal is not 37.4 MHz, or if the table does not look right.
2. Stops the MAC and takes the phy lock, using phase 5's `enter()`.
3. Turns periodic calibration off (byte pi+0x2A9), because calibration can play test tones into the transmit path.
4. Overwrites the first table row (channel 184, 4920 MHz, in no country here) with the new row.
5. Calls the vendor's 0x1CAD58, reads back the registers, and starts the MAC again.

The row gets a channel number that no country allows. So the firmware never mistakes it for a normal channel, and
a later normal "chanspec" always retunes.

**Going back:** TUNE with 0. A normal "chanspec" also retunes, but leaves periodic calibration off and does not undo the
mute. TUNE 0 sets calibration mode to 2, the value the firmware sets at boot. A firmware reload resets everything.

Other effects of 0x1CAD58, the same as for a normal channel change: it may allocate one 0x56C-byte calibration
record, and it calls the vendor's own power-management helper (ROM 0xDD3C). TUNE adds no voltage, regulator, OTP or
flash access.

**Not transmitting.** After TUNE the MAC runs again on the new frequency, and the official channel is still the
old one. So keep the interface unassociated, with NetworkManager off it and **no scans**: a scan retunes and
may send probes. The mute flag calls ROM 0x45108(hw, on, 0). That is how the vendor calls it at 0x1A8C80, but
the ROM body is unseen, so its effect is inferred.

To add it: include the file after `enter`/`leave`, route 0x718, and raise the patch end. It adds about 1 KB:
too much for phase 6 (0x20F800). `phase7.c` already includes it.

### Emulation results

The draft was compiled with phase 5 and run against the firmware's own tuning code:

- 20 vendor frequencies from 5650 to 5825: the row and every radio and phy write match the vendor's, in the same order.
- R1-R8, 5645 and 5925: divider within 0.2 kHz, locks released, MAC running again.
- Back to the official channel, mute flag, 10 refused cases, MAC that does not stop, VCO that does not finish: as intended.

The emulator does not model the radio. It stubs ROM and always reports "VCO finished" unless told otherwise, so it cannot prove
lock, gain or silence.

### Rejected: patching the lists in the image

Adding 169/173/177 to both tables would make normal "chanspec" work. But then ordinary Wi-Fi code could scan
and transmit at 5845-5885 MHz.

## 4. Alternatives

| Idea | Verdict |
|---|---|
| R3 on a 40 MHz channel | No. 5732 is 22-23 MHz from the nearest centres (5710, 5755), outside +-20 |
| R3 on an 80 MHz channel | No. 42-43 MHz from 5690 and 5775, outside +-40 |
| R2 on 80 MHz channel 138 (5690) | Possible, 5 MHz off, but the buffer holds only 128 us at the expected 160 MS/s (not measured) |
| Nudge the divider registers only | Possible in 107 Hz steps. Unknown whether it works without a new VCO calibration; TUNE is safer |

### Spurs (inferred from arithmetic, not measured)

Fractional synthesizers can be noisier near whole divider values, here every 28.05 MHz.

| Channel | Nearest whole value | Distance |
|---|---|---|
| R1, R3, R6, R7 | 5666.1, 5722.2, 5834.4, 5890.5 | 8-10 MHz: fine |
| R2, R5, R8 | 5694.15, 5806.35, 5918.55 | 0.3-1.6 MHz: if noisy, tune 2-3 MHz to the side |

## Unknown until measured

- VCO lock, gain and noise above 5825 MHz.
- Whether the ROM mute works as its call suggests.
- Whether the firmware retunes by itself while idle. Read chanspec "before" on the next TUNE to see.
- Why the driver reported error 7 instead of 20.
