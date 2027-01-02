#!/usr/bin/env python3
"""Check the built images: byte diff, disassembly, and emulation of the handler and of
the firmware's own heap and reclaim code. ROM functions are modelled (no ROM dump).
verify.py STOCK PREFIX [base|6|7|8]: one part, or without it base, 6 and 7. The parts do not depend on each other.
In part 8, phase 8 takes the place of phase 7, whose commands it still has but for 0x715: that reads the receive filter there, TIMING before,
and has its own tests (t_filter)."""
import os, random, struct, sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB
from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ, UcError
from unicorn.arm_const import *

RAM, TRAILER, BASE = 0x180000, 0x20E670, 0x20E7E0
STOCK = open(sys.argv[1], "rb").read()
IMG = {p: open("%s.phase%d.bin" % (sys.argv[2], p), "rb").read() for p in (2, 3, 4, 5, 6, 7)}
END = {3: 0x20E900, 4: 0x20EC00, 5: 0x20F400, 6: 0x20F800, 7: 0x210000}
PART = sys.argv[3] if len(sys.argv) > 3 else ""
LAST = 0x719                             # first command number after phase 7's own
if PART == "8":
    print("=== phase 8 in the place of phase 7: where it says 7 below, read 8")
    IMG[7] = open(sys.argv[2] + ".phase8.bin", "rb").read(); END[7] = 0x211800; LAST = 0x71A
FILT = PART == "8"       # 0x715 and the wider filter
NEED715 = 44 if FILT else 72
CUR = 5     # image the phase 5 tests run on
R = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3]
STOP = 0x300000
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB)
fails = 0


def check(name, ok, note=""):
    global fails
    fails += not ok
    print("%s  %s%s" % ("PASS" if ok else "FAIL", name, "  " + note if note else ""))


def diff(a, b):
    n = min(len(a), len(b)); runs = []; i = 0
    while i < n:
        if a[i] != b[i]:
            j = i
            while j < n and a[j] != b[j]: j += 1
            runs.append((RAM + i, a[i:j], b[i:j])); i = j
        i += 1
    return runs


class Emu:
    def __init__(self, img):
        self.u = u = Uc(UC_ARCH_ARM, UC_MODE_THUMB)
        u.ctl_set_cpu_model(UC_CPU_ARM_CORTEX_R5)
        u.mem_map(0, 0x100000); u.mem_map(RAM, 0xC0000); u.mem_map(STOP, 0x1000)
        u.mem_write(RAM, img)
        self.stubs, self.log = {}, []
        u.hook_add(UC_HOOK_CODE, self._code)
        # ROM models: memset, printf, "add block to heap", list lock helper
        self.stubs[0x2F64] = self._memset
        self.stubs[0x2FB0] = lambda e: 0
        self.stubs[0x7F3C] = lambda e: 0
        self.stubs[0x80C8] = self._arena_add

    def r(self, i): return self.u.reg_read(R[i])
    def rd(self, a): return struct.unpack("<I", self.u.mem_read(a, 4))[0]

    def _memset(self, e):
        if self.r(2): self.u.mem_write(self.r(0), bytes([self.r(1) & 255]) * self.r(2))
        self.log.append(("memset", self.r(0), self.r(2)))
        return self.r(0)

    def _arena_add(self, e):
        # Assumed: write a {size, next} header, then free it with the firmware's own free.
        p, n = self.r(0), self.r(1)
        self.log.append(("arena_add", p, n))
        self.u.mem_write(p, struct.pack("<II", n - 8, 0))
        for a, d in ((0x18104C, n - 8), (0x181074, 8)):   # keep the used counters balanced
            self.u.mem_write(a, struct.pack("<I", (self.rd(a) + d) & 0xFFFFFFFF))
        self.u.reg_write(R[0], p + 8)
        self.u.reg_write(UC_ARM_REG_PC, 0x1831AC | 1)
        return None

    def _code(self, u, addr, size, _):
        f = self.stubs.get(addr)
        if f:
            v = f(self)
            if v is not None:
                u.reg_write(R[0], v & 0xFFFFFFFF)
                u.reg_write(UC_ARM_REG_PC, u.reg_read(UC_ARM_REG_LR))
        elif addr < 0x100000:
            raise RuntimeError("unmodelled ROM call %#x" % addr)

    def call(self, fn, *a, sp=0x23E000, stack=()):
        for i, v in enumerate(a): self.u.reg_write(R[i], v & 0xFFFFFFFF)
        for i, v in enumerate(stack): self.u.mem_write(sp + 4 * i, struct.pack("<I", v))
        self.u.reg_write(UC_ARM_REG_SP, sp); self.u.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.u.emu_start(fn | 1, STOP, count=20_000_000)
        assert self.u.reg_read(UC_ARM_REG_PC) == STOP, "did not return"
        return self.r(0)


def t_diff():
    for p in (2, 3, 4, 5, 6, 7):
        print("--- phase %d byte diff (stock image part)" % p)
        for a, o, n in diff(STOCK, IMG[p]): print("  %#x: %s -> %s" % (a, o.hex(), n.hex()))
    allowed = {2: [(0x1D6E16, 0x1D6E1D)]}
    allowed[3] = allowed[4] = allowed[5] = allowed[6] = allowed[7] = allowed[2] + [(0x1E89D8, 0x1E89DC), (0x1E0110, 0x1E0114)]
    for p in (2, 3, 4, 5, 6, 7):
        ok = all(any(lo <= a and a + len(o) <= hi for lo, hi in allowed[p]) for a, o, n in diff(STOCK, IMG[p]))
        check("phase %d changes only the intended bytes" % p, ok)
    import hashlib
    pinned = {2: "cbe00d4a876c9080", 3: "e7dbfd967a3da892", 4: "77611c1fe7d95a40", 5: "715afed4abba3308", 6: "b07da1da2557e64f"}
    check("phase 2-6 images are the ones already published", all(hashlib.sha256(IMG[p]).hexdigest()[:16] == h for p, h in pinned.items()))
    check("phase 5 image ends at the new heap start", RAM + len(IMG[5]) == END[5] and len(IMG[5]) % 8 == 0)
    check("phase 6 image ends at the new heap start", RAM + len(IMG[6]) == END[6] and len(IMG[6]) % 8 == 0)
    check("phase 7 image ends at the new heap start", RAM + len(IMG[7]) == END[7] and len(IMG[7]) % 8 == 0)
    check("phase 2 keeps the length", len(IMG[2]) == len(STOCK))
    check("phase 3 image ends at the new heap start", RAM + len(IMG[3]) == END[3] and len(IMG[3]) % 8 == 0)
    check("trailer bytes unchanged", IMG[3][TRAILER - RAM:len(STOCK)] == STOCK[TRAILER - RAM:])
    pad = IMG[3][len(STOCK):BASE - RAM] + IMG[3][BASE - RAM + 0x38:]
    check("appended area is zero outside the 56-byte handler", not any(pad))


def t_dis():
    print("--- phase 3 handler")
    for i in md.disasm(IMG[3][BASE - RAM:BASE - RAM + 0x34], BASE):
        print("  %x: %-8s %s %s" % (i.address, i.bytes.hex(), i.mnemonic, i.op_str))


def handler_tests(p):
    e = Emu(IMG[p]); seen = []
    def wlc_ioctl(e):
        sp = e.u.reg_read(UC_ARM_REG_SP)
        seen.append([e.r(i) for i in range(4)] + [e.rd(sp), sp, e.u.reg_read(UC_ARM_REG_LR)])
        return 0x1234
    e.stubs[0x14008] = wlc_ioctl
    buf = 0x230001                                   # deliberately unaligned
    e.u.mem_write(buf - 1, b"\xAA" * 16)
    saved = [UC_ARM_REG_R4 + i for i in range(8)]
    for i, x in enumerate(saved): e.u.reg_write(x, 0x1000 + i)
    ret = e.call(BASE, 0x220000, 0x710, buf, 4, stack=(0x5555,))
    check("phase %d: 0x710 returns FPV3 and writes only 4 bytes" % p,
          ret == 0 and bytes(e.u.mem_read(buf - 1, 16)) == b"\xAAFPV3" + b"\xAA" * 11 and not seen)
    r1 = e.call(BASE, 0x220000, 0x710, buf, 3, stack=(0x5555,)); r2 = e.call(BASE, 0x220000, 0x710, 0, 4, stack=(0x5555,))
    check("phase %d: short or missing buffer gives -14" % p, r1 == r2 == 0xFFFFFFF2 and not seen)
    ok = True
    cmds = list(range(0, 0x710)) + list(range({3: 0x711, 4: 0x713, 5: 0x717, 6: 0x718, 7: LAST}[p], 0x900)) + [0x7FFFFFFF, 0x80000000, 0xFFFFFFFF]
    for c in cmds:
        seen.clear()
        ret = e.call(BASE, 0x220000, c, buf, 77, stack=(0x5555,))
        ok &= ret == 0x1234 and seen == [[0x220000, c, buf, 77, 0x5555, 0x23E000, STOP | 1]]
    check("phase %d: %d other commands reach 0x14008 with all 5 arguments, SP and LR intact" % (p, len(cmds)), ok)
    check("phase %d: r4-r11 preserved" % p, [e.u.reg_read(x) for x in saved] == [0x1000 + i for i in range(8)])


def t_register():
    for name, img, want in (("stock", STOCK, 0x14009), ("phase 3", IMG[3], BASE | 1), ("phase 5", IMG[5], BASE | 1), ("phase 6", IMG[6], BASE | 1), ("phase 7", IMG[7], BASE | 1)):
        e = Emu(img); got = []
        e.stubs[0x275F0] = lambda e: (got.append((e.r(1), e.r(2), e.r(3), e.rd(e.u.reg_read(UC_ARM_REG_SP)))), 0)[1]
        e.stubs[0x1EE424] = lambda e: 0
        ret = e.call(0x1E8964, 0x220000)
        check("%s: the firmware's own init registers %#x for wlc" % (name, want),
              ret == 0 and got == [(0x220000, want, 0, 0)])


def heap_run(img, start):
    """Real init (0x1E003C up to the heap setup), then allocate, reclaim and free at random."""
    e = Emu(img); e.stubs[0x1E0940] = lambda e: 0
    e.call(0x1E1918)
    fwid = e.rd(0x1DF27C)
    hits = []
    def onw(u, t, a, s, v, _): hits.append((a, u.reg_read(UC_ARM_REG_PC)))
    e.u.hook_add(UC_HOOK_MEM_WRITE, onw, begin=TRAILER, end=start - 1)
    args = []
    e.stubs[0x1DFB9C] = lambda e: (args.append((e.r(0), e.r(1))), None)[1]
    e.u.reg_write(UC_ARM_REG_SP, 0x23E000)
    e.u.emu_start(0x1E003C | 1, 0x1E0070, count=1_000_000)
    lo, hi = args[0]
    rnd, live = random.Random(1), []
    e.u.mem_write(0x1DF284, b"\0"); e.u.mem_write(0x1DF228, b"\0")
    blocks = []
    def fill():
        n = 0
        while True:
            sz = rnd.choice((4, 20, 100, 800, 4000)); al = rnd.choice((0, 0, 2, 4, 6))
            p = e.call(0x183098, sz, al)
            if not p: return n
            e.u.mem_write(p, b"\xA5" * sz)
            blocks.append((p, sz)); live.append(p); n += 1
    n = [fill()]
    for _ in range(2):                       # both reclaim steps
        e.call(0x1832AC); n.append(fill())
    for _ in range(3):                       # churn
        rnd.shuffle(live)
        for p in live[:len(live) // 2 + 1]: assert e.call(0x1831AC, p) == 0
        del live[:len(live) // 2 + 1]
        n.append(fill())
    memsets = [x for x in e.log if x[0] == "memset" and x[1] < start and x[1] + x[2] > TRAILER]
    over = [b for b in blocks if b[0] - 8 < start and b[0] + b[1] > TRAILER]
    same = bytes(e.u.mem_read(BASE, start - BASE)) == img[BASE - RAM:start - RAM] if len(img) > BASE - RAM else None
    adds = [x[1:] for x in e.log if x[0] == "arena_add"]
    return fwid, lo, hi, hits, over, memsets, same, adds, n, blocks


def t_heap():
    for p in (3, 4, 5):
        fwid, lo, hi, hits, over, ms, same, adds, n, blocks = heap_run(IMG[p], END[p])
        print("--- phase %d heap: %#x-%#x, reclaimed %s, allocations per round %s" %
              (p, lo, hi, [(hex(a), hex(l)) for a, l in adds], n))
        check("phase %d: heap starts at %#x" % (p, END[p]), lo == END[p])
        check("phase %d: reclaim gives back exactly the stock ranges" % p,
              adds == [(0x1DF9AC, 0x200248 - 0x1DF9AC), (0x200248, TRAILER - 0x200248)])
        check("phase %d: nothing writes to or allocates %#x-%#x" % (p, TRAILER, END[p]),
              not hits and not over and not ms and same)
        check("phase %d: FWID still read from the trailer" % p, fwid == 0x65333037)
        check("phase %d: heap below and above the patch is in use" % p,
              any(b[0] < TRAILER for b in blocks) and any(b[0] >= END[p] for b in blocks))
    # Control: with the heap pointer left alone the same test must detect the overwrite.
    bad = bytearray(IMG[3]); bad[0x1E0110 - RAM:0x1E0114 - RAM] = struct.pack("<I", TRAILER)
    r = heap_run(bytes(bad), END[3])
    check("control: without the heap change the patch IS overwritten", bool(r[4]) and not r[6])


def t_phase4():
    e = Emu(IMG[4]); wlc, band, pi, x, sh, regs = 0x220000, 0x221000, 0x222000, 0x223000, 0x224000, 0x225000
    for a, v in ((wlc + 0x20, band), (band + 0x10, pi), (pi + 0xE4, x), (pi + 0xEC, regs), (pi + 0x38, sh), (pi + 0xF8, 0xE0950000)):
        e.u.mem_write(a, struct.pack("<I", v))
    locks = []
    e.stubs[0x1CC10A] = lambda e: (locks.append(1), 0)[1]
    e.stubs[0x1CC112] = lambda e: (locks.append(-1), 0)[1]
    def onw(u, t, a, s, v, _):
        if a == regs + 0x3FC: u.mem_write(regs + 0x3FE, struct.pack("<H", v ^ 0xFFFF))
    e.u.hook_add(UC_HOOK_MEM_WRITE, onw, begin=regs, end=regs + 0x3FF)
    ret = e.call(BASE, wlc, 0x711, 0x230000, 24)
    check("phase 4: 0x711 layout", ret == 0 and bytes(e.u.mem_read(0x230000, 24)) ==
          struct.pack("<5IHH", 0x33565046, wlc, band, pi, x, 0xE095, 0))
    ret = e.call(BASE, wlc, 0x712, 0x230000, 12)
    check("phase 4: 0x712 reads 5 registers with lock and unlock", ret == 0 and locks == [1, -1] and
          bytes(e.u.mem_read(0x230000, 12)) == struct.pack("<6H", *[r ^ 0xFFFF for r in (0x492, 0x538, 0x552, 0x554, 0x556)], 0))
    e.u.mem_write(band + 0x10, b"\0\0\0\0")
    check("phase 4: a null phy pointer gives an error", e.call(BASE, wlc, 0x712, 0x230000, 12) == 0xFFFFFFFF)


# ---------------------------------------------------------------- phase 5
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools"))
sys.dont_write_bytecode = True
import fpv_ioctl as cl

WLC, BAND, PI, AC, SH, SHIM, HW, ARG = 0x218000, 0x219000, 0x212000, 0x213000, 0x215000, 0x216000, 0x217000, 0x220001
D11 = 0x18001000


class Chip(Emu):
    """A model of the phy registers, sample memory, collector and MAC control. Everything in RAM
    (locks, packet detection, reset CCA, gain code, collector) is the vendor's own code."""

    def __init__(self, img=None, autoinc=True):
        super().__init__(img or IMG[CUR])
        u = self.u
        u.mem_map(D11, 0x1000)
        rnd = random.Random(2)
        self.mem = [rnd.getrandbits(32) for _ in range(0x6000)]
        self.phy = {r: (r * 0x9E37 ^ 0x55AA) & 0xFFFF for r in range(0x1000)}
        self.phy.update({0x19F: 0x60, 0x467: 0x2000, 0x474: 0x18, 0x178: 0x80, 0x140: 0x0DF6, 0x339: 0x77,
                         0x6D4: 0x0123, 0x8D4: 0x0456, 0x19E: 0x0004, 0x6DC: 0x16A, 0x6DD: 0x554})
        self.autoinc, self.rate, self.stuck, self.hang = autoinc, 40, False, False
        self.awake, self.fgc, self.us, self.pmc, self.calls, self.accesses = 0, 0, 1000, 0, [], 0
        self.port_reads, self.armed_with = 0, None
        for a, v in ((WLC + 0x20, BAND), (BAND + 0x10, PI), (PI + 0xE4, AC), (PI + 0xEC, D11), (PI + 0x38, SH),
                     (SH + 0x10, SHIM), (SH + 0x1C, 0x0101), (SHIM, HW), (HW + 0x88, D11), (HW, WLC),
                     (PI + 0xF8, 0xD09D0000), (PI + 0xFC, 0x10000000), (AC + 0x204, 0x111), (AC + 0x208, 0x222),
                     (AC + 0x20C, 0x333), (AC + 0xBE4, 0x77), (AC + 0xC80, 0x016A0000), (AC + 0xC84, 0x554)):
            u.mem_write(a, struct.pack("<I", v))
        for a, v in ((0x130, 0x14040), (0x120, 0x04020401), (0x15C, 0xB0018705 if PART == "8" else 0x123)):
            u.mem_write(D11 + a, struct.pack("<I", v))
        for a, v in ((0x492, 2), (0x538, 0x0021), (0x552, 0x1234), (0x554, 0x2345), (0x53A, 0)):
            u.mem_write(D11 + a, struct.pack("<H", v))
        self.s = self.stubs
        self.s[0x8710] = self._delay
        self.s[0x45014] = self._mctrl
        self.s[0x467AC] = self._awake(1)
        self.s[0x46790] = self._awake(0)
        self.s[0x45200] = self._fgc
        self.s[0x4641C] = lambda e: 0                        # shared memory write
        self.s[0x45D6C] = self._port_read
        self.s[0x1C8DEE] = self._table                       # phy table access
        self.s[0x18D026] = lambda e: self.calls.append("down") or 0
        u.reg_write(UC_ARM_REG_CPSR, 0x1F)                   # system mode, interrupts on
        u.hook_add(UC_HOOK_CODE, self._cycle)
        u.hook_add(UC_HOOK_MEM_READ, self._rd, begin=D11, end=D11 + 0xFFF)
        u.hook_add(UC_HOOK_MEM_WRITE, self._wr, begin=D11, end=D11 + 0xFFF)
        # Normal receive state: what the firmware itself leaves after hold-off and reset CCA.
        self.call(0x1BD108, PI, 1); self.call(0x1BD108, PI, 0); self.call(0x1BAF40, PI)
        self.accesses = self.port_reads = self.pmc = 0; self.us = 1000; self.calls = []

    def d16(self, o): return struct.unpack("<H", self.u.mem_read(D11 + o, 2))[0]
    def d32(self, o): return self.rd(D11 + o)
    def w32(self, o, v): self.u.mem_write(D11 + o, struct.pack("<I", v))
    def w16(self, o, v): self.u.mem_write(D11 + o, struct.pack("<H", v))

    def _cycle(self, u, addr, size, _):
        self.pmc += 1
        if bytes(u.mem_read(addr, 4))[:2] == b"\x19\xee":   # mrc p15,0,rX,c9,...: cycle counter
            w = struct.unpack("<H", u.mem_read(addr + 2, 2))[0]
            u.reg_write([UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
                         UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
                         UC_ARM_REG_R12][w >> 12], self.pmc if w & 15 == 13 else 0x41)
            u.reg_write(UC_ARM_REG_PC, (addr + 4) | 1)

    def _table(self, e):
        self.calls.append("table"); return 0

    def _delay(self, e):
        n = self.r(0); self.us += n
        self.irq_in_delay = bool(self.u.reg_read(UC_ARM_REG_CPSR) & 0x80)
        if self.d16(0x492) & 0x30 == 0x30 and self.phy[0x467] & 1 and not self.hang:
            stop = self.d16(0x554) | (self.d16(0x538) >> 4 & 15) << 16
            if self.armed_with is None:
                self.armed_with = {r: self.phy[r] for r in (0x19F, 0x467, 0x474, 0x178, 0x722, 0x730, 0x734, 0x922, 0x930, 0x934)}
                self.armed_state = (self.rd(HW + 0xF0), self.rd(AC + 0xC) & 0xFFFF, self.u.mem_read(PI + 0x3E2, 1)[0], self.phy[0x6D4] >> 14 & 1)
                self.cur = self.d16(0x552)
            self.cur = min(stop, self.cur + n * self.rate)
            self.w16(0x556, self.cur & 0xFFFF); self.w16(0x53A, self.cur >> 16)
        return 0

    def _mctrl(self, e):
        m, v = self.r(1), self.r(2)
        self.w32(0x120, self.d32(0x120) & ~m & 0xFFFFFFFF | v & m)
        if m & 1: self.w32(0x128, 1 if not v & 1 and not self.stuck else 0)
        return 0

    def _awake(self, on):
        def f(e):
            self.awake = self.awake | self.r(1) if on else self.awake & ~self.r(1)
            return 0
        return f

    def _fgc(self, e): self.fgc = self.r(1); return 0

    def _port_read(self, e):
        a = self.d32(0x130); v = self.mem[a >> 2]
        if self.autoinc: self.w32(0x130, a + 4)
        self.port_reads += 1; return v

    def _rd(self, u, t, a, size, v, _):
        o = a - D11; self.accesses += 1
        if o == 0x3FE: self.w16(0x3FE, self.phy.get(self.d16(0x3FC), 0))
        elif o == 0x180: self.w32(0x180, self.us & 0xFFFFFFFF)
        elif o == 0x134:
            p = self.d32(0x130); self.w32(0x134, self.mem[p >> 2])
            if self.autoinc: self.w32(0x130, p + 4)
            self.port_reads += 1

    def _wr(self, u, t, a, size, v, _):
        o = a - D11; self.accesses += 1; v &= (1 << 8 * size) - 1
        if o == 0x3FC and size == 4: self.phy[v & 0xFFFF] = v >> 16
        elif o == 0x3FE: self.phy[self.d16(0x3FC)] = v

    def state(self):
        """All registers and structures, except known scratch: the phy address port, the TSF and
        data port mirrors, the current pointer, and the write counter at pi+0x134."""
        d = bytearray(self.u.mem_read(D11, 0x1000))
        for a, n in ((0x3FC, 4), (0x180, 4), (0x134, 4), (0x556, 2), (0x53A, 2), (0x128, 4)): d[a:a + n] = bytes(n)
        p = bytearray(self.u.mem_read(WLC, 0x2000) + self.u.mem_read(PI, 0x6000)); p[0x2134:0x2136] = b"\0\0"
        return dict(self.phy), bytes(d), bytes(p), self.awake, self.fgc

    def io(self, cmd, data, n):
        n = max(n, len(data))
        self.u.mem_write(ARG - 1, b"\xEE" + data + bytes(n - len(data)) + b"\xEE")
        cpsr = self.u.reg_read(UC_ARM_REG_CPSR) & 0xDF    # mode and interrupt masks, not the Thumb bit
        saved = [UC_ARM_REG_R4 + i for i in range(8)]
        for i, x in enumerate(saved): self.u.reg_write(x, 0x2000 + i)
        self.ret = self.call(BASE, WLC, cmd, ARG, n, stack=(0x5555,))
        self.clean = (self.u.reg_read(UC_ARM_REG_CPSR) & 0xDF) == cpsr and self.u.reg_read(UC_ARM_REG_SP) == 0x23E000 \
            and [self.u.reg_read(x) for x in saved] == [0x2000 + i for i in range(8)] \
            and self.u.mem_read(ARG - 1, 1) == b"\xEE" and self.u.mem_read(ARG + n, 1) == b"\xEE"
        return bytes(self.u.mem_read(ARG, n))


def same(a, b):
    names = ("phy", "d11", "structs", "awake", "fgc")
    out = []
    for n, x, y in zip(names, a, b):
        if x != y:
            out.append(n + ":" + (",".join("%x" % r for r in x if x[r] != y[r]) if n == "phy" else
                                  ",".join("%x" % i for i in range(len(x)) if x[i] != y[i])[:80] if n in ("d11", "structs") else "%s->%s" % (x, y)))
    return " ".join(out)


def t_capture():
    print("--- phase 5 capture")
    ref = None
    for name, kw, gain in (("plain", {}, None), ("core 1, offset", dict(core=1, start=480, count=20000), None),
                           ("whole buffer", dict(count=20480), None), ("one word", dict(count=1), None),
                           ("initial gains held", dict(flags=cl.F_HASH | 1), "init"),
                           ("given gains held", dict(gains=[1, 2, 3, 4, 5, 6, 0, 7, 6, 15, 2, 1, 9, 1]), "given")):
        kw = dict(dict(count=20000), **kw)
        c = Chip(); s0 = c.state()
        r = cl.cmd_capture(c.io, **kw)
        why = same(s0, c.state())
        n, st = kw["count"], kw.get("start", 0)
        raw = struct.pack("<%dI" % n, *c.mem[st:st + n])
        a = c.armed_with
        ok = r["done"] and r["status"] == 0 and (r["start"], r["stop"], r["cur"]) == (st, st + n, st + n) \
            and r["hash"] == cl.word_hash(raw) and not r["changed"] and r["before"][21:] == (1, 0, 1) and r["us"] == max(1, -(-n // 400)) * 10 and c.ret == 0
        check("capture, %s: result right" % name, ok, "" if ok else str(r))
        check("capture, %s: all registers, locks and structures restored" % name, not why and c.clean, why)
        check("capture, %s: tap set, MAC stopped, detection off, lock held while collecting" % name,
              (a[0x19F], a[0x467], a[0x474], a[0x178]) == (0x40 | kw.get("core", 0) << 8, 1, 0, 0) and c.armed_state == (1, 1, 1, 1)
              and not c.irq_in_delay)
        b = r["before"]
        if gain is None:
            check("capture, %s: gain registers untouched" % name, r["armed"][4:12] == b[4:12] and "table" not in c.calls)
        else:
            g = r["gains"]; f = lambda x: (x[2] << 6 | x[5] << 10 | x[0] | x[1] << 3, x[3] | x[4] << 3)
            check("capture, %s: override registers hold those gains" % name,
                  (a[0x730], a[0x734], a[0x930], a[0x934]) == f(g[:7]) + f(g[7:]) and a[0x722] & 14 == 14 and a[0x922] & 14 == 14
                  and (gain == "init" and g[:3] == [5, 6, 2] or g == kw.get("gains")))

    print("--- phase 5 error paths")
    req = cl.pack_capture(20000)
    def poke(off, fmt, v): b = bytearray(req); struct.pack_into(fmt, b, off, v); return bytes(b)
    bad = {"no key": poke(0, "<I", 0), "zero count": poke(8, "<I", 0), "count over the buffer": poke(8, "<I", 20481),
           "start plus count over the buffer": poke(4, "<I", 481), "start at the end": poke(4, "<I", 20480),
           "count wraps around": poke(8, "<I", 0xFFFFFFFF), "start wraps around": poke(4, "<I", 0xFFFFFFF0),
           "zero timeout": poke(12, "<H", 0), "timeout over 100 ms": poke(12, "<H", 10001), "core 2": poke(14, "<H", 2),
           "core bits in the tap value": poke(16, "<H", 0x140), "unknown flag": poke(24, "<H", 8), "both gain flags": poke(24, "<H", 3),
           "gain out of range": cl.pack_capture(20000, gains=[8] + [0] * 13)}
    c = Chip(); s0 = c.state()
    for name, q in bad.items():
        b = c.io(0x713, q, 204)
        ok = c.ret == 0 and struct.unpack_from("<II", b) == (cl.KEY, 2)
        if not ok: check("capture rejects: " + name, False, b[:8].hex())
    check("%d bad capture requests rejected without one register access" % len(bad), c.accesses == 0 and s0 == c.state())

    def broken(name, want, setup, allow_state=False):
        c = Chip(); setup(c); s0 = c.state(); res = []
        for cmd, q, n in ((0x713, req, 204), (0x716, struct.pack("<I", cl.KEY), 52), (0x714, cl.READ_REQ.pack(cl.KEY, 0, 4, 0), 32),
                          (0x715, cl.TIME_REQ.pack(cl.KEY, 0), NEED715)):
            if cmd in (0x714, 0x715)[:1 if FILT else 2] and want in (5, 6): continue
            st = struct.unpack_from("<I", c.io(cmd, q, n), 4)[0]; res.append((st, c.clean, c.ret))
        why = same(s0, c.state())
        check("%s: status %d, nothing changed" % (name, want), all(r == (want, True, 0) for r in res) and not why, str(res) + why if why or not all(r[0] == want for r in res) else "")
    W = lambda a, v: lambda c: c.u.mem_write(a, struct.pack("<I", v))
    broken("no band pointer", 3, W(WLC + 0x20, 0)); broken("wild phy pointer", 3, W(BAND + 0x10, 0x12345678))
    broken("no phy_ac", 3, W(PI + 0xE4, 0)); broken("no hw", 3, W(SHIM, 0)); broken("clock off", 4, W(SH + 0x1C, 0x0001))
    broken("interface down", 4, W(SH + 0x1C, 0x0100)); broken("core reads all ones", 4, W(D11 + 0x120, 0xFFFFFFFF))
    broken("register bases differ", 7, W(HW + 0x88, D11 + 0x800)); broken("older MAC failure pending", 5, W(HW + 0x144, 5))

    c = Chip(); c.hang = True; s0 = c.state(); r = cl.cmd_capture(c.io, count=20000, timeout=30)
    why = same(s0, c.state())
    check("timeout: reported, everything restored, no hash", r["status"] == 1 and not r["done"] and not why and c.clean and r["us"] == 300 and r["hash"] == 0, why)
    c = Chip(); s0 = c.state(); r = cl.cmd_capture(c.io, count=4000, timeout=10)
    check("finishing on the very last poll counts as done", r["done"] and r["status"] == 0 and s0 == c.state())
    c = Chip(); c.hang = True; c.u.mem_write(HW + 0xF0, struct.pack("<I", 1)); c.u.mem_write(AC + 0xC, b"\1\0"); c.u.mem_write(PI + 0x3E2, b"\1")
    s0 = c.state(); r = cl.cmd_capture(c.io, count=20000, flags=1)
    check("nested inside another suspend, hold-off and lock: depths restored", not same(s0, c.state()) and r["before"][21:] == (2, 1, 2), same(s0, c.state()) + str(r["before"][21:]) + str(r["changed"]))

    c = Chip(); c.stuck = True; s0 = c.state(); b = c.io(0x713, req, 204); s1 = c.state()
    check("MAC does not suspend: status 6, no phy register touched, no lock left",
          struct.unpack_from("<I", b, 4)[0] == 6 and s0[0] == s1[0] and c.u.mem_read(PI + 0x3E2, 1) == b"\0" and c.rd(AC + 0xC) == 0)
    check("  the firmware's failure flag is left for its own watchdog", c.rd(HW + 0x144) == 5 and c.rd(HW + 0xF0) == 1)

    c = Chip(); s0 = c.state(); res = []
    for cmd, need in ((0x713, 204), (0x714, 16), (0x715, NEED715), (0x716, 52), (0x711, 24), (0x712, 12), (0x710, 4)):
        for n in {0, 3, need - 1}:
            c.io(cmd, b"", n); res.append(c.ret == 0xFFFFFFF2 and c.clean)
    c.io(0x714, cl.READ_REQ.pack(cl.KEY, 0, 1024, 0), 16 + 4095); res.append(c.ret == 0xFFFFFFF2)
    check("short reply buffers give -14 and touch nothing", all(res) and s0 == c.state() and not c.accesses)


def t_read():
    print("--- phase 5 readout, timing, gain")
    for burst in (0, 1):
        c = Chip(); s0 = c.state(); ok = True
        for st, n in ((0, 1), (0, 1024), (19456, 1024), (20479, 1), (777, 333)):
            ok &= cl.cmd_read(c.io, st, n, burst, 1024) == struct.pack("<%dI" % n, *c.mem[st:st + n]) and c.clean
        ok &= cl.cmd_read(c.io, 0, 20480, burst) == struct.pack("<20480I", *c.mem[:20480])
        check("read, %s: right words, 0x130 and everything else restored" % ("burst" if burst else "single"), ok and not same(s0, c.state()), same(s0, c.state()))
    end = 0x20000 if PART == "8" else 20480      # phase 8 reads all of the packet memory; how much there is says register 0x15C
    c = Chip(); s0 = c.state(); ok = True
    for q in ((0, 0, 4, 0), (cl.KEY, 0, 0, 0), (cl.KEY, 0, 1025, 0), (cl.KEY, end, 1, 0), (cl.KEY, end - 1, 2, 0), (cl.KEY, 0xFFFFFFFF, 2, 0), (cl.KEY, 0, 4, 2)):
        ok &= struct.unpack_from("<I", c.io(0x714, struct.pack("<4I", *q), 8192), 4)[0] == 2
    ok &= struct.unpack_from("<I", c.io(0x715, cl.TIME_REQ.pack(0 if FILT else cl.KEY, 16385), 72), 4)[0] == 2
    ok &= struct.unpack_from("<I", c.io(0x716, b"\0\0\0\0", 52), 4)[0] == 2
    check("bad read, timing and gain requests rejected without a register access", ok and not c.accesses)

    if not FILT: t_timing()

    c = Chip(); s0 = c.state(); r = cl.cmd_gain(c.io)
    check("gain read: values from the cached registers, state restored", r["gains"][:3] == [5, 6, 2] and r["gains"][3:6] == [5, 5, 0]
          and r["cached"] == (0x16A, 0x554) and r["regs"][0x6DC] == 0x16A and c.clean and not same(s0, c.state()), same(s0, c.state()))
    c = Chip(); s0 = c.state(); b4 = c.io(0x712, b"", 12)
    check("0x712 still works", struct.unpack("<6H", b4) == tuple(c.phy[x] for x in (0x492, 0x538, 0x552, 0x554, 0x556)) + (0,) and not same(s0, c.state()))
    c.io(0x711, b"", 24); check("0x711 still works", struct.unpack_from("<4s4IH", bytes(c.u.mem_read(ARG, 24)))[1:] == (WLC, BAND, PI, AC, 0xD09D))


def t_timing():
    c = Chip(); s0 = c.state(); r = cl.cmd_timing(c.io, 100)
    check("timing: burst matches, state restored", r["mismatches"] == 0 and r["changes"] == 4095 and c.clean and not same(s0, c.state())
          and c.port_reads == 6 * 4096, "instructions per word %s" % [round(t / 4096, 1) for t in r["ticks"]])
    c = Chip(autoinc=False); s0 = c.state(); r = cl.cmd_timing(c.io)
    check("timing: a chip without auto-increment is detected", r["mismatches"] > 4000 and r["first_mismatch"] == 1 and not same(s0, c.state()))
    c = Chip(); c.mem = [7] * 0x6000
    check("timing: constant data shows as 0 changes", cl.cmd_timing(c.io)["changes"] == 0)


def t_filter():
    print("--- the wider filter")
    REGS = (0x723, 0x735, 0x738, 0x923, 0x935, 0x938); TAB = (0x140, 0x360, 0x150, 0x370, 0x141, 0x361, 0x151, 0x371, 0x441, 0x440, 0x443, 0x442)
    def go(f, core=0, hang=False, grab=False, gain=0, c=None):
        c = c or Chip(); c.hang = hang; s0 = c.state(); seen = []; w = []; d0 = c.s[0x8710]
        def d(e):
            if c.phy[0x467] & 1 and not seen: seen.append(tuple(c.phy[r] for r in REGS))
            return d0(e)
        c.s[0x8710] = d; wr = c._wr
        q = bytearray(cl.pack_capture(2000, flags=gain, timeout=30)); struct.pack_into("<H", q, 14, core | f << 4)
        if grab: b = c.io(0x717, bytes(q) + struct.pack("<IHBBIBBH", 0, 100, 2, 3, 0, 1, 0, 0), 232)
        else: b = c.io(0x713, bytes(q), 204)
        return struct.unpack_from("<I", b, 4)[0], seen[0] if seen else None, same(s0, c.state()), c, s0
    for core in (0, 1):
        for f in (0x200, 0x3FF, 0x200 | 2 | 3 << 3 | 5 << 6):
            for kw in ({}, dict(grab=True), dict(gain=1), dict(hang=True)):
                st, seen, why, c, s0 = go(f, core, **kw); o = [s0[0][r] for r in REGS]; w = []
                for k in (0, 3): w += [o[k] | 0x818, o[k + 1] & ~0x3F00 | (f & 7) << 8 | (f >> 3 & 7) << 11, o[k + 2] & ~7 | f >> 6 & 7]
                check("filter %03x, antenna %d %s: set while recording, both antennas, all else in place, put back" % (f, core, kw),
                      st == (1 if kw.get("hang") else 0) and seen == tuple(w) and not why and c.clean and (kw.get("hang") or c.armed_with[0x19F] == 0x40 | core << 8), why + str(seen))
    st, seen, why, c, s0 = go(0); check("no filter asked for: registers untouched", st == 0 and seen == tuple(s0[0][r] for r in REGS) and not why)
    ok = True
    for f in (1, 0x1FF, 0x400, 0x600, 0xFFF):
        st, seen, why, c, s0 = go(f); ok &= st == 2 and seen is None and not why and not c.accesses
    check("filter: 5 bad values rejected without a register access", ok)
    for reg in REGS:      # a register that does not take its old value back is reported
        c = Chip(); w0 = c._wr; n = [0]
        def bad(u, t, a, size, v, _, reg=reg, c=c, n=n):
            if a - D11 == 0x3FC and size == 4 and v & 0xFFFF == reg or a - D11 == 0x3FE and c.d16(0x3FC) == reg:
                n[0] += 1
                if n[0] == 2: c.phy[reg] ^= 0x8000
        c.u.hook_add(UC_HOOK_MEM_WRITE, bad, begin=D11, end=D11 + 0xFFF)
        st, seen, why, c, s0 = go(0x3FF, c=c); check("filter: %03x not put back is reported" % reg, st == 0x100 and n[0] == 2, "%#x %d" % (st, n[0]))
    c = Chip(); got = []
    def table(e):                 # the firmware's own table read, 0x1B92D8, asks for this
        c.calls.append("table"); return 0
    def rd(e):
        sp = e.u.reg_read(UC_ARM_REG_SP); got.append((e.r(1), e.r(2), e.r(3), e.rd(sp), c.rd(HW + 0xF0), c.u.mem_read(PI + 0x3E2, 1)[0])); e.u.mem_write(e.rd(sp + 4), struct.pack("<H", 0x1000 + e.r(3))); return 0
    c.s[0x1B92D8] = rd; s0 = c.state(); b = c.io(0x715, struct.pack("<I", cl.KEY), 44); why = same(s0, c.state())
    check("filter read: registers and table, one 16-bit word each, MAC stopped, lock held, nothing changed", struct.unpack("<II18H", b) == (cl.KEY, 0) + tuple(s0[0][r] for r in REGS) + tuple(0x1000 + t for t in TAB)
          and got == [(7, 1, t, 16, 1, 1) for t in TAB] and not why and c.clean and c.ret == 0, why)
    c = Chip(); s0 = c.state(); c.io(0x715, struct.pack("<I", cl.KEY), 44); why = same(s0, c.state())
    check("filter read: the same through the firmware's own table read", c.calls.count("table") == 12 and not why and c.clean, why)


def t_grab():
    print("--- phase 6 grab")
    def req(n, rstart=0, step=2, shift=3, when=0, do_cap=0, at=0, key=cl.KEY, **kw):
        return bytes(struct.pack("<I", key) + cl.pack_capture(kw.pop("count", 20400), **kw)[4:]) + struct.pack("<IHBBIBBH", rstart, n, step, shift, when, do_cap, at, 0)
    def want(c, st, n, step, sh):
        f = lambda v: max(-128, min(127, (v - 65536 if v & 0x8000 else v) >> sh)) & 255
        return b"".join(bytes((f(c.mem[st + i * step] & 0xFFFF), f(c.mem[st + i * step] >> 16))) for i in range(n))
    H = struct.Struct("<8I")
    for st, n, step, sh in ((0, 4080, 2, 3), (8160, 3400, 2, 4), (13600, 3440, 2, 0), (20479, 1, 1, 8), (5, 300, 1, 2), (3, 129, 2, 3), (0, 128, 2, 3)):
        c = Chip(); s0 = c.state(); b = c.io(0x717, req(n, st, step, sh), 32 + 2 * n); h = H.unpack_from(b)
        why = same(s0, c.state())
        check("grab read %d from %d step %d shift %d" % (n, st, step, sh), h[:2] == (cl.KEY, 0) and h[4:6] == (st, n) and b[32:32 + 2 * n] == want(c, st, n, step, sh) and c.clean and not why and c.ret == 0, why)
    if CUR == 7:
      global ARG
      for ARG in (0x220000, 0x220001):
        for st, n in ((0, 4080), (16320, 4080), (5, 2), (3, 130), (7, 256)):
            c = Chip(); s0 = c.state()
            for i, v in enumerate((0x7FFF8000, 0x80007FFF, 0x07FFF800, 0x0800F7FF, 0x000FFFF0, 0xFFFF0000)): c.mem[st + i] = v       # limits and signs
            s0 = c.state(); b = c.io(0x717, req(n, st, 3, 4), 32 + 2 * n); h = H.unpack_from(b); w = want(c, st, n, 1, 4); why = same(s0, c.state())
            w = b"".join(bytes((w[i], w[i + 2], w[i + 1], w[i + 3])) for i in range(0, 2 * n, 4))
            check("grab pairs %d from %d equal the plain packing, buffer at %x" % (n, st, ARG), h[:2] == (cl.KEY, 0) and h[5] == n and b[32:32 + 2 * n] == w and c.clean and not why and c.ret == 0, why)
        c = Chip(); s0 = c.state()
        check("grab pairs: odd count, other shift, past the end refused", all(struct.unpack_from("<I", c.io(0x717, q, 8192), 4)[0] == 2 for q in (req(3, step=3, shift=4), req(4, step=3, shift=3), req(4, rstart=20478, step=3, shift=4))) and s0 == c.state())
    for name, when, at, t0 in (("no start time", 0, 0, None), ("start time 300 us ahead", 1300, 1, 1300), ("start time already past", 900, 1, None),
                               ("start time too far ahead is ignored", 9000, 1, None), ("timer wraps", 0x20, 1, 0x20)):
        for fl in (1, 0):
            c = Chip(); s0 = c.state()
            if name == "timer wraps": c.us = 0xFFFFFFF0; s0 = c.state()
            u0 = c.us; b = c.io(0x717, req(3400, when=when, do_cap=1, at=at, flags=fl), 32 + 6800); h = H.unpack_from(b); why = same(s0, c.state())
            ok = h[1] == 0 and h[5] == 3400 and b[32:6832] == want(c, 0, 3400, 2, 3) and c.clean and not why and c.armed_state == (1, 1, 1, 1)
            ok &= h[2] == t0 if t0 is not None else ((h[2] - u0) & 0xFFFFFFFF) < 20
            check("grab capture, %s, gain flag %d" % (name, fl), ok, why or ("" if ok else str(h)))
    c = Chip(); c._rd0 = c._rd
    c.s[0x8710] = lambda e, d=c._delay: 0 if e.r(0) == 1 else d(e)          # the timer stands still
    s0 = c.state(); b = c.io(0x717, req(10, when=1500, do_cap=1, at=1), 52)
    check("grab: a timer that stands still does not hang it", H.unpack_from(b)[1] == 0 and not same(s0, c.state()))
    c = Chip(); c.hang = True; s0 = c.state(); b = c.io(0x717, req(100, do_cap=1, timeout=30), 232); why = same(s0, c.state())
    check("grab: a capture timeout is reported and gives no samples", H.unpack_from(b)[1] == 1 and H.unpack_from(b)[5] == 0 and not why and c.clean, why)
    c = Chip(); s0 = c.state(); ok = True
    for q in (req(1, key=0), req(4081), req(0), req(1, step=0), req(1, step=3), req(1, shift=9), req(1, rstart=20480), req(2, rstart=20479, step=1),
              req(4080, rstart=12322), req(1, rstart=0xFFFFFFFF), req(1, do_cap=2), req(1, at=2), req(1, do_cap=1, count=20481)):
        ok &= struct.unpack_from("<I", c.io(0x717, q, 8192), 4)[0] == 2 and c.clean
    check("grab: 13 bad requests rejected without a register access", ok and not c.accesses and s0 == c.state())
    res = [c.io(0x717, req(100)[:n] if n < 56 else req(100), n) and c.ret for n in (4, 31, 231)]
    check("grab: short reply buffers give -14", res == [0xFFFFFFF2] * 3 and not c.accesses, str(res))
    c = Chip(); c.u.mem_write(SH + 0x1C, struct.pack("<I", 1)); s0 = c.state()
    check("grab: clock off is refused", all(struct.unpack_from("<I", c.io(0x717, req(10, do_cap=k), 64), 4)[0] == 4 for k in (0, 1)) and not same(s0, c.state()))


def t_slow():
    print("--- phase 7 slower sampling")
    real = {0x199: 0x87, 0x19B: 0x81, 0x19A: 0xAAAB}
    def go(slow, regs, **kw):
        c = Chip(); c.phy.update(regs); s0 = c.state(); seen = {}
        d0 = c.s[0x8710]
        def d(e):
            if c.phy[0x467] & 1: seen.update({r: c.phy[r] for r in real})
            return d0(e)
        c.s[0x8710] = d
        b = c.io(0x717, bytes(struct.pack("<I", cl.KEY) + cl.pack_capture(20000, flags=1)[4:]) + struct.pack("<IHBBIBBBB", 0, 500, 1, 3, 0, 1, 0, slow, kw.get("limit", 0)), 1032)
        ratio = (seen.get(0x199, 0) >> 7 & 3) << 24 | (seen.get(0x19B, 0) & 255) << 16 | seen.get(0x19A, 0)
        return struct.unpack_from("<8I", b), ratio, seen, same(s0, c.state()), c.clean
    r0 = 0x181AAAB
    for slow, want in ((0, r0), (2, r0), (3, (r0 >> 1) * 3), (4, (r0 >> 1) * 4)):
        h, ratio, seen, why, clean = go(slow, real)
        check("ratio %d halves: set while collecting, other bits kept, restored" % slow, h[1] == 0 and h[5] == 500 and ratio == want and seen[0x199] & ~0x180 == 0x07 and not why and clean, why + " %#x" % ratio)
    h, ratio, seen, why, clean = go(4, {0x199: 0x187, 0x19B: 0x10, 0x19A: 0})
    check("a ratio that would not fit is refused and nothing stays changed", h[1] == 2 and h[5] == 0 and not why and clean, why + str(h))
    for lim, want in ((95, 95 << 19), (127, r0 // 2 * 4), (40, None)):
        h, ratio, seen, why, clean = go(4, real, limit=lim)
        check("ratio limit %d/32" % lim, (h[1] == 0 and ratio == want and h[7] >> 16 == r0 >> 10 if want else h[1] == 2) and not why and clean, why + " %#x %s" % (ratio, h))
    h, ratio, seen, why, clean = go(5, real); check("ratio 5 is refused", h[1] == 2 and not seen and not why)


def t_client():
    import tempfile, json
    c = Chip(); s0 = c.state()
    with tempfile.TemporaryDirectory() as t:
        r = cl.capture_file(c.io, t + "/a.u32", count=20000)
        check("client: capture to file through the emulated firmware", open(t + "/a.u32", "rb").read() == struct.pack("<20000I", *c.mem[:20000])
              and r["hash_ok"] and json.load(open(t + "/a.json"))["rate_msps_at_least"] == 40.0 and not same(s0, c.state()))


if PART in ("", "base"):
    t_diff(); t_dis()
    for p in (3, 4, 5, 6, 7): handler_tests(p)
    t_register(); t_heap(); t_phase4(); t_capture(); t_read(); t_client()
if PART in ("", "6"):
    CUR = 6; print("=== the same tests on phase 6"); t_capture(); t_read(); t_client(); t_grab()
if PART == "8": handler_tests(7)
if PART in ("", "7", "8"):
    CUR = 7; print("=== the same tests on phase " + (PART or "7")); t_capture(); t_read(); t_client(); t_grab(); t_slow()
    if FILT: t_filter()
print("FAILED: %d" % fails if fails else "all checks passed")
sys.exit(bool(fails))
