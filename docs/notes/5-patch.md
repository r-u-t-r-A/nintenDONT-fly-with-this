# Firmware patches for phases 2 to 5 (BCM4356 A3, 7.35.252.108)

Nothing here has run on a Switch. Everything comes from static analysis and emulation of the
image with SHA-256 `32a16e7b4391ccd2…`. Items marked (unverified) are inferred.

## Images

Sources, `Makefile` and tools are in `fw-patch/`. The images are in
`fw-patch/build/`; they contain vendor code, so keep them local (`.gitignore` covers them).

| Image | Size | SHA-256 |
| --- | --- | --- |
| `brcmfmac4356A3-pcie.phase2.bin` | 583641 (same as stock) | `cbe00d4a876c90802da6024ba00e610ed300ce2224eb0970340986cfadc7d911` |
| `brcmfmac4356A3-pcie.phase3.bin` | 583936 | `e7dbfd967a3da892fa58735ba34fa60490f65aa1f957d85217f1271bc36320af` |
| `brcmfmac4356A3-pcie.phase4.bin` (separate, for later) | 584704 | `77611c1fe7d95a406053c747804e84a590016c30dd9564896b94b64e7b2ffb6d` |
| `brcmfmac4356A3-pcie.phase5.bin` (capture, see the last section) | 586752 | `715afed4abba3308b8fb4ef4d422b8674630156e2e87fd1506bc6ebf085b64fb` |

Rebuild with `make` (add `phase4` or `phase5` for those). `make verify` runs all checks in under a minute.
`tools/patch.py` refuses any input with another hash or unexpected old bytes.

## Every changed byte

| Address | Stock | Patched | Images |
| --- | --- | --- | --- |
| `0x1D6E16` | `c216b7c` | `fpv-ph2`, `fpv-ph3` or `fpv-ph4` | 2, 3, 4 |
| `0x1E89D8` | `0x14009` | `0x20E7E1` (handler, Thumb) | 3, 4 |
| `0x1E0110` | `0x20E670` | `0x20E900` (phase 3), `0x20EC00` (phase 4) | 3, 4 |
| after `0x20E7D9` | end of file | zero padding and the handler at `0x20E7E0` | 3, 4 |

`0x183298` is deliberately **not** changed.

Expected `dmesg` line: `Firmware version = wl0: Aug 29 2021 19:23:35 version 7.35.252.108 (fpv-ph2) FWID 01-65333037`.
The driver only prints this string and takes the text after the last space for ethtool.

## CRC

- The image ends with a trailer at `0x20E670`. Its first word, `0xE4196DD8`, is the zlib
  CRC-32 of file bytes 0 to `0x8E66F`. The text `CRC: 1be69227` in the trailer is its complement.
- brcmfmac does not check it: `pcie.c` copies the file and starts the chip.
- The firmware RAM code does not check it. Only two literals hold `0x20E670` besides the reclaim end:
  the heap start (`0x1E0110`) and a function at `0x1E1918` that reads only bytes
  `+0x1B..+0x1E`, the FWID. Stock firmware overwrites the CRC word itself when it creates the heap.
- The patched images keep the old CRC, so it no longer matches. A different driver that checks
  it would reject them; the one in `refs/switch-kernel` does not.

## Memory: where the patch lives and why it is safe

Stock layout, from the boot code:

| Range | Use |
| --- | --- |
| `0x1DF9AC`–`0x200248` | Init code and data. Zeroed and given to the heap by the first reclaim |
| `0x200248`–`0x20E670` | Microcode and other upload data. Zeroed and given to the heap by the second reclaim |
| `0x20E670`–`0x20E7D9` | Trailer, read once for the FWID. **The heap starts here, on top of it** |
| up to stack pointer − `0x1FFC` | Heap |
| above that, to `0x240000` | Stack, then NVRAM. The last word becomes the shared struct pointer |

So `0x183298` is not a free area's end that can simply be lowered. The memory below it holds
upload data the firmware still needs, which is why Nexmon also compresses and moves the microcode.
And a patch appended to the stock file without another change would be destroyed by the heap.

The patch goes right after the trailer and the heap start moves up past it. The reasons this holds:

1. `0x1E0110` is the only heap start. `0x1E006C` passes it to `0x1DFB9C`, which writes the
   first block header there and nothing below. Its stack fill starts at the heap end.
2. Both reclaims (`0x1832AC`) use the table built at `0x18321C`; the last range ends at `0x20E670`.
3. `0x20E670` appears nowhere else as a literal, and no `movt` builds a `0x20xxxx` address.
4. The free routine (`0x1831AC`) merges blocks only if they touch. The gap keeps the reclaimed
   block and the main heap apart, so no block can span the patch.
5. The FWID read at `0x188B08` runs first, and the trailer is kept byte for byte.
6. Memory protection: the firmware makes only ROM and `0x182A08`–`0x1DE3CC` read-only. The rest
   uses a background region that is writable and executable; the vendor's own init code at
   `0x1E0000` runs under it.
7. The driver writes NVRAM and the shared pointer at the top of RAM, far above `0x20EC00`.

Cost: 656 bytes of heap in phase 3, 1424 in phase 4. For a bigger patch raise `END3`/`END4` in the Makefile.

The phase 3 file length is a multiple of 8 on purpose: this driver's copy routine picks its word
size from the length, and with the odd stock length it silently drops the last byte.

## Handler

`int handler(wlc, cmd, arg, len, wlcif)`: four registers plus one stack argument.

- `0x1E8964` calls ROM `0x275F0(pub, wlc, fn, 0, NULL)` to register the ioctl function. A2 has
  the same code at `0x1FA970`, and Nexmon hooks the same literal with this signature.
- The RAM ioctl function at `0x1A1B78`, registered the same way, also reads its fifth argument from the stack.
- A2 and A3 register the same ROM ioctl functions and tables, so the ROMs are probably identical (unverified).
- The original is reached by a tail jump with registers, stack and return address untouched.

| Command | Image | Returns |
| --- | --- | --- |
| `0x710` | 3, 4 | 4 bytes `46 50 56 33` ("FPV3"); −14 if the buffer is under 4 bytes |
| `0x711` | 4 | 24 bytes: magic, wlc, band, phy, phy`+0xE4` (u32 each), chanspec (u16), 0 |
| `0x712` | 4 | 12 bytes: phy registers `0x492 0x538 0x552 0x554 0x556` (u16 each), 0 |

Broadcom's numbers end near 319 in the header Nexmon ships and Nexmon uses 400–512 and `0x700`–`0x702`. That the
A3 ROM has no use for `0x710` is (unverified), since there is no ROM dump.
That header also lists a stock command 307, `WLC_PHY_SAMPLE_COLLECT`; whether A3 implements it is unknown.

## Corrections to the plan's address map

- Register lock and unlock are at **`0x1C8842`** and **`0x1C885C`**, not `0x1C88BC`/`0x1C88D6`. Those are
  in the middle of another function; calling them would crash. The new addresses match A2's
  code instruction for instruction apart from branch targets.
- Phy handle offsets hold on A3: `0x1A6434` loads `[[wlc+0x20]+0x10]` and then passes the same
  `wlc` to ROM `0x2C000`. Chanspec is the u16 at phy `+0xFA` (`0x1C9044`), register read is `0x1C7BB6(phy, reg)`.

## What was checked

For phases 2 to 4 (phase 5 is covered in its own section). `make verify` passes:

- Byte diff shows only the edits above.
- Handler in an emulator: magic value, short and null buffers, and 2,306 other command numbers
  passed on with all arguments, SP, LR and r4–r11 intact.
- The firmware's own registration code runs and registers the new handler.
- The firmware's own heap setup, both reclaims, and its allocate and free routines run until memory is full,
  several times. Nothing is written to or allocated from the patch area. The same test with
  the heap start left at stock does detect an overwrite.

ROM functions were modelled, including `0x80C8`, which hands reclaimed memory to the heap (unverified model).

## Loading (unverified, needs the Switch)

1. Check that the installed `brcmfmac4356A3-pcie.bin` has the stock hash and back it up. If it differs, stop.
2. Copy the phase 2 image over it under the same name, reload the driver, read `dmesg`.
3. Repeat with phase 3, confirm wifi still connects, then send the test command:

```
sudo iw dev wlan0 vendor recv 0x001018 0x1 0x10 0x07 0 0 4 0 0 0 0x14 0 0 0 0 0 0 0 0 0 0 0
```

The reply should contain `46 50 56 33`. The bytes are the driver's header: command, length 4, offset 20, set 0, magic 0.

For phase 4, try `0x711` first. Use `0x712` only with the interface up and power save off:
reading a phy register without a clock may crash the firmware until the driver is reloaded.

## What could still break

- The installed firmware may be another build.
- The installed driver may differ from `refs/switch-kernel`.
- An unseen ROM routine could treat `0x710` or the reclaimed block differently than modelled.
- A reload may not work without a reboot (phase 1 tests this).

## Phase 5: capture, readout, timing, gain

Source `fw-patch/src/phase5.c`, image in the table above. Never run on a Switch. It has the same three patches as
phase 3; the code is 2,684 bytes and the heap starts at `0x20F400` (3,472 bytes of heap lost).
Phase 2 to 4 images are byte-identical to before, and `make verify` now checks that.

**It uses the time-domain tap, not `0x1C27FC`**, which records FFT bins (see `3-capture.md`).

### Commands

Every request starts with the key `0x35565046`. Every reply is key, status, then data. The ioctl itself returns 0 even
on failure, because the driver drops reply data otherwise. Only a too-short buffer returns -14.

| Command | Request | Reply |
| --- | --- | --- |
| `0x710`-`0x712` | as before, no key | as before; `0x712` now refuses to run without a core clock |
| `0x713` capture | start, count (u32); timeout in 10 us steps, core, 0x19F, 0x467, 0x474, 0x178, flags (u16); 14 gain bytes | 204 bytes: start/stop/current pointers, cycles, d11 microsecond timer before and after, hash, gains, and 24 registers and counters before, armed and after |
| `0x714` read | start, count (up to 1024), burst 0/1 (u32) | 16-byte header, then the words |
| `0x715` timing (phase 8 since 2027-01-02: the receive filter, [note 14](14-hdzero-filter.md)) | start (u32) | cycles and microseconds for 4,096 words read four ways, mismatches, changes between neighbours |
| `0x716` gain read | key only | initial gains, totals, override registers |

- Limits: start + count up to 20,480 words, timeout 1 to 10,000 (100 ms), core 0 or 1. Core bits are added to 0x19F by the firmware.
- Flags: 1 = hold the initial gains, 2 = hold the given gains, 4 = hash the samples before wifi resumes.
- Status: 0 ok, 1 timeout, 2 bad argument, 3 no phy, 4 core not up or clocked, 5 earlier MAC failure pending,
  6 MAC did not suspend, 7 register bases differ. `0x100` is added if a register the capture changed did not read back as before.

### Choices

- **Undo.** The order is MAC suspend, phy lock, packet detection off, gain, tap registers; every path undoes it in reverse.
  Start/stop pointers, `0x492`, `0x130` and the firmware's own three capture variables are restored too.
- **One exception.** If the MAC never suspends, the firmware sets `[hw+0x144]`. Its own "enable" call then does nothing, and
  its watchdog (`0x199EB2`) reinitialises the chip. The patch calls "enable" as the vendor code does and leaves the flag alone,
  so the suspend is not undone until that reinit. No phy register has been touched at that point.
- **Packet detection.** Undone by the firmware's own function, which writes its normal receive values (0x140, 0x339, 0x6D4, 0x8D4,
  and also 0x2ED, 0x2F1, 0x2F5), not saved ones. The first four are in the before/after table and the client prints any difference.
- **Gain lock is included, but only inside a capture.** The evidence is strong: the vendor routine at `0x1CB536`-`0x1CB602` runs
  detection off, read gains, apply with save, restore, detection on, using the same calls. A lock that outlives the command would leave wifi with
  fixed gain, so there is none. Out-of-range gain values are rejected because they would spill into other fields.
- **Clocks.** The cycle counter is enabled at boot and nothing else writes it. The d11 timer at `0x180`, read by the firmware
  in many places, gives microseconds independent of the CPU clock.
- **Timeout quirk.** `0x1C2768` reports a timeout if it finishes on its last poll; the patch compares the pointers itself.
- Interrupts are masked during each read pass, for up to about 1 ms (estimate), because other code can move `0x130`.

### Client

`tools/fpv_ioctl.py`, standard library only, needs root on the Switch:

```
sudo python3 fpv_ioctl.py magic
sudo python3 fpv_ioctl.py info
sudo python3 fpv_ioctl.py gain
sudo python3 fpv_ioctl.py capture off.u32            # VTX off
sudo python3 fpv_ioctl.py timing                     # needs captured data to mean anything
sudo python3 fpv_ioctl.py capture on.u32 --lock-gain # VTX on
```

It saves raw little-endian words plus a `.json` with the register tables, and checks the hash after readout. Use `--burst` only
after `timing` shows 0 mismatches and many changes. The printed rate is a lower bound: polls are 10 us apart, so use long captures.
Depths in the table are read after our own suspend and lock, so 1, 0, 1 is normal; anything else on the next capture means
something was not released.

### Verified offline

- `make verify`: 94 checks pass, including the heap test repeated for the larger patch.
- The vendor's own suspend, lock, detection, reset CCA, gain and collector code ran in the emulator against modelled registers.
  After normal captures, a timeout, nested use and bad pointers, all registers and structures matched the start state.
- 14 kinds of bad capture request are rejected without one register access.
- The client's packing, multi-message replies and file output were tested, also through the emulated firmware.
- Eleven deliberate faults (a missing restore, unlock, resume or bounds check) were each caught by `make verify`.

### Only hardware can show

- Whether tap 0x40 gives IQ on this chip, at what rate, and in which bit layout.
- Whether the collector stops at the stop position, and whether burst reads auto-increment. The model assumes the first.
- Whether `0x130` reads back its address, so that restoring it works.
- Whether the up and clock flags, taken from code patterns, mean what they seem to.
- ROM behaviour, table reads and register side effects: all modelled.
- Whether samples survive between capture and readout (the hash tells), and whether wifi recovers afterwards.
