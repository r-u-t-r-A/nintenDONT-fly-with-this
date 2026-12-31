#!/usr/bin/env python3
"""Talk to the FPV firmware patches (phase 3-5 images) through brcmfmac. Standard library only.

  sudo python3 fpv_ioctl.py magic                 any patched image: is the hook alive?
  sudo python3 fpv_ioctl.py info | regs           phase 4 and 5: pointers and channel | phy registers
  sudo python3 fpv_ioctl.py gain                  phase 5: receive gains now in use
  sudo python3 fpv_ioctl.py timing                phase 5: speed of sample reads, do bursts work?
  sudo python3 fpv_ioctl.py capture OUT.u32       phase 5: capture, read back, save OUT.u32 + OUT.json
  python3 fpv_ioctl.py selftest                   offline test of the message formats

OUT.u32 holds raw little-endian 32-bit words for tools/analysis/unpack.py.
Before using anything but magic and info: interface up, power save off, channel set.
"""
import argparse, json, os, socket, struct, sys, time

KEY = 0x35565046                    # "FPV5"
MAGIC = b"FPV3"
CMD = dict(magic=0x710, info=0x711, regs=0x712, capture=0x713, read=0x714, timing=0x715, gain=0x716)
BUF_WORDS = 20480
STATUS = {0: "ok", 1: "timeout: the collector never reached the stop position",
          2: "bad argument", 3: "no phy found (pointer chain differs)",
          4: "802.11 core not up or not clocked: bring the interface up, turn power save off",
          5: "an earlier MAC suspend failure is still pending in the firmware",
          6: "the MAC did not suspend; the firmware's watchdog should reinitialise the chip",
          7: "two register base addresses differ (pointer chain differs)"}
PHY_REGS = (0x19F, 0x467, 0x474, 0x178, 0x722, 0x730, 0x731, 0x734, 0x922, 0x930, 0x931, 0x934,
            0x19E, 0x140, 0x339, 0x6D4, 0x8D4)
SNAP_NAMES = ["phy %03X" % r for r in PHY_REGS] + ["d11 492", "d11 538", "d11 552", "d11 554",
              "MAC suspend depth", "detect-off depth", "phy lock depth"]
GAIN_REGS = (0x722, 0x730, 0x731, 0x734, 0x922, 0x930, 0x931, 0x934, 0x6DC, 0x6DD)
F_GAIN_INIT, F_GAIN_GIVEN, F_HASH = 1, 2, 4

CAP_REQ = struct.Struct("<3I7H14s")
CAP_REP = struct.Struct("<11I14sH72H")
READ_REQ = struct.Struct("<4I")
READ_REP = struct.Struct("<4I")
TIME_REQ = struct.Struct("<2I")
TIME_REP = struct.Struct("<18I")
GAIN_REP = struct.Struct("<2I14s2h10H2HH")


# ---- netlink, from tools/first-session.sh ----------------------------------
def attr(t, d):
    return struct.pack("<HH", 4 + len(d), t) + d + b"\0" * (-len(d) % 4)


def attrs(b):
    o = 0
    while o + 4 <= len(b):
        l, t = struct.unpack_from("<HH", b, o)
        if l < 4:
            break
        yield t & 0x3FFF, b[o + 4:o + l]
        o += (l + 3) & ~3


class Nl:
    def __init__(self):
        self.s = socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 16)
        self.s.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 18)
        self.s.bind((0, 0))
        self.s.settimeout(6)
        self.seq = int(time.time()) & 0xFFFFFF
        self.fam = 16
        r = self.req(3, attr(2, b"nl80211\0"), ver=1)           # CTRL_CMD_GETFAMILY
        self.fam = next(struct.unpack("<H", v)[0] for m in r for t, v in attrs(m) if t == 1)

    def req(self, cmd, body, ver=0):
        self.seq += 1
        p = struct.pack("<BBH", cmd, ver, 0) + body
        self.s.send(struct.pack("<IHHII", 16 + len(p), self.fam, 5, self.seq, 0) + p)
        out = []
        while True:
            done, err = scan(self.s.recv(1 << 17), self.seq, out)
            if err:
                raise OSError(err, "driver or firmware error %d (firmware status -N shows as N)" % err)
            if done:
                return out


def scan(b, seq, out):
    """Sort one received block into out. Returns (acknowledged, errno)."""
    o = 0
    while o + 16 <= len(b):
        l, t, _, q, _ = struct.unpack_from("<IHHII", b, o)
        if l < 16:
            break
        m = b[o + 16:o + l]
        o += (l + 3) & ~3
        if q != seq:
            continue
        if t == 2:
            return True, -struct.unpack_from("<i", m)[0]
        out.append(m[4:])
    return False, 0


def vendor_body(ifindex, cmd, data, n):
    hdr = struct.pack("<IiIII", cmd, max(n, len(data)), 20, 0, 0x14E46C77)
    return (attr(3, struct.pack("<I", ifindex)) + attr(195, struct.pack("<I", 0x001018))
            + attr(196, struct.pack("<I", 1)) + attr(197, hdr + data))


def vendor_parse(msgs):
    data = b""
    for m in msgs:                                              # at most 3840 bytes per message
        for t, v in attrs(m):
            if t == 197:
                d = dict(attrs(v))
                data += d[2][:struct.unpack("<H", d[1])[0]]
    return data


# ---- commands. "io(cmd, data, n)" sends one ioctl and returns the reply -----
class FpvError(Exception):
    pass


def fpv_status(rep, what, allow=()):
    if len(rep) < 8 or struct.unpack_from("<I", rep)[0] != KEY:
        raise FpvError("%s: no phase 5 reply (wrong image loaded?): %s" % (what, rep[:16].hex()))
    st = struct.unpack_from("<I", rep, 4)[0]
    if (st & 0xFF) and (st & 0xFF) not in allow:
        raise FpvError("%s: %s" % (what, STATUS.get(st & 0xFF, "status %d" % st)))
    return st


def pack_capture(count, start=0, core=0, timeout=200, r19f=0x40, r467=1, r474=0, r178=0, flags=F_HASH, gains=None):
    g = bytes(gains or b"")
    if g:
        if len(g) != 14:
            raise ValueError("14 gain values are needed, 7 per core")
        flags = flags & ~F_GAIN_INIT | F_GAIN_GIVEN
    return CAP_REQ.pack(KEY, start, count, timeout, core, r19f, r467, r474, r178, flags, g)


def parse_capture(b):
    v = CAP_REP.unpack(b[:CAP_REP.size])
    r = dict(zip("key status start stop cur ticks tsf0 tsf1 boot_mhz bmsize hash".split(), v[:11]))
    r.update(gains=list(v[11]), done=v[12], before=v[13:37], armed=v[37:61], after=v[61:85])
    r["us"] = (r["tsf1"] - r["tsf0"]) & 0xFFFFFFFF
    r["changed"] = [n for n, a, c in zip(SNAP_NAMES, r["before"], r["after"]) if a != c]
    return r


def cmd_capture(io, **kw):
    b = io(CMD["capture"], pack_capture(**kw), CAP_REP.size)
    fpv_status(b, "capture", allow=(1,))
    return parse_capture(b)


def cmd_read(io, start, count, burst=False, chunk=1020):
    out = b""
    while count:
        n = min(chunk, count)
        b = io(CMD["read"], READ_REQ.pack(KEY, start, n, int(burst)), READ_REP.size + 4 * n)
        fpv_status(b, "read")
        got = READ_REP.unpack_from(b)
        if got[2:] != (start, n) or len(b) != READ_REP.size + 4 * n:
            raise FpvError("read: asked for %d words at %d, got %s and %d bytes" % (n, start, got[2:], len(b)))
        out += b[READ_REP.size:]
        start, count = start + n, count - n
    return out


def word_hash(raw):
    h = 0
    for (w,) in struct.iter_unpack("<I", raw):
        h = ((h << 5 | h >> 27) & 0xFFFFFFFF) ^ w
    return h


def cmd_timing(io, start=0):
    b = io(CMD["timing"], TIME_REQ.pack(KEY, start), TIME_REP.size)
    fpv_status(b, "timing")
    v = TIME_REP.unpack(b[:TIME_REP.size])
    return dict(words=v[2], boot_mhz=v[3], ticks=v[4:8], us=v[8:12], mismatches=v[12], first_mismatch=v[13],
                changes=v[14], cycle_now=v[15], pmcr=v[16], tsf_now=v[17])


def cmd_gain(io):
    b = io(CMD["gain"], struct.pack("<I", KEY), GAIN_REP.size)
    fpv_status(b, "gain")
    v = GAIN_REP.unpack(b[:GAIN_REP.size])
    return dict(gains=list(v[2]), total=v[3:5], regs=dict(zip(GAIN_REGS, v[5:15])), cached=v[15:17])


def capture_file(io, path, burst=False, chunk=1020, **kw):
    r = cmd_capture(io, **kw)
    if r["changed"]:
        print("WARNING: different after the capture:", ", ".join(r["changed"]))
    if r["before"][21:] != (1, 0, 1):       # read just after our own suspend and lock
        print("NOTE: suspend, detect-off and lock depths were %s, expected (1, 0, 1): something else held them, "
              "or an earlier command did not release them" % (r["before"][21:],))
    if not r["done"]:
        raise FpvError("capture: %s (start %d, stop %d, stopped at %d)" % (STATUS[1], r["start"], r["stop"], r["cur"]))
    raw = cmd_read(io, r["start"], r["stop"] - r["start"], burst, chunk)
    r["hash_ok"] = word_hash(raw) == r["hash"] if kw.get("flags", F_HASH) & F_HASH else None
    if r["hash_ok"] is False:
        print("WARNING: the samples changed or were misread between capture and readout")
    with open(path, "wb") as f:
        f.write(raw)
    r["words"] = len(raw) // 4
    r["rate_msps_at_least"] = round(r["words"] / r["us"], 2) if r["us"] else None
    r["snapshot"] = {n: [r["before"][i], r["armed"][i], r["after"][i]] for i, n in enumerate(SNAP_NAMES)}
    meta = {k: v for k, v in r.items() if k not in ("before", "armed", "after", "key")}
    meta["request"] = {k: list(v) if isinstance(v, (bytes, bytearray)) else v for k, v in kw.items()}
    meta["burst"] = burst
    with open(os.path.splitext(path)[0] + ".json", "w") as f:
        json.dump(meta, f, indent=1)
    return r


# ---- offline test -----------------------------------------------------------
def selftest():
    data = bytes(range(256)) * 20
    body = vendor_body(7, 0x714, b"abcde", 4096)
    a = dict(attrs(body))
    assert a[3] == struct.pack("<I", 7) and a[195] == struct.pack("<I", 0x1018) and a[196] == struct.pack("<I", 1)
    assert a[197] == struct.pack("<IiIII", 0x714, 4096, 20, 0, 0x14E46C77) + b"abcde"
    assert len(body) % 4 == 0
    # A long reply: the driver splits it at 3840 bytes, then the kernel acknowledges.
    def msg(t, p, seq=9):
        m = struct.pack("<IHHII", 16 + len(p), t, 0, seq, 0) + p
        return m + b"\0" * (-len(m) % 4)
    def part(d):
        return msg(28, b"\x67\0\0\0" + attr(197, attr(2, d) + attr(1, struct.pack("<H", len(d)))))
    out = []
    assert scan(msg(28, b"junk", 8) + part(data[:3840]), 9, out) == (False, 0)
    assert scan(part(data[3840:5001]) + msg(2, struct.pack("<i", 0)), 9, out) == (True, 0)
    assert vendor_parse(out) == data[:5001]
    assert scan(msg(2, struct.pack("<i", -23)), 9, []) == (True, 23)
    # Structures, checked against offsets in fw-patch/src/phase5.c
    assert (CAP_REQ.size, CAP_REP.size, TIME_REP.size, GAIN_REP.size) == (40, 204, 72, 52)
    q = pack_capture(20000, start=16, core=1, timeout=300, gains=range(14))
    assert struct.unpack_from("<III", q) == (KEY, 16, 20000) and struct.unpack_from("<HH", q, 12) == (300, 1)
    assert struct.unpack_from("<HHHHH", q, 16) == (0x40, 1, 0, 0, F_GAIN_GIVEN | F_HASH) and q[26:40] == bytes(range(14))
    # A pretend chip
    mem = [(i * 2654435761) & 0xFFFFFFFF for i in range(BUF_WORDS)]
    def chip(cmd, d, n):
        assert len(d) <= 1518 and n <= 8192
        if cmd == CMD["capture"]:
            _, s, c = struct.unpack_from("<III", d)
            raw = struct.pack("<%dI" % c, *mem[s:s + c])
            return CAP_REP.pack(KEY, 0, s, s + c, s + c, 1, 0xFFFFFF00, 0x100, 120, 0, word_hash(raw), bytes(14), 1, *(list(range(21)) + [1, 0, 1]) * 3)
        _, s, c, _ = READ_REQ.unpack(d)
        return READ_REP.pack(KEY, 0, s, c) + struct.pack("<%dI" % c, *mem[s:s + c])
    import tempfile
    with tempfile.TemporaryDirectory() as t:
        p = os.path.join(t, "x.u32")
        r = capture_file(chip, p, count=5000, start=100)
        assert r["hash_ok"] and r["us"] == 512 and not r["changed"]
        assert open(p, "rb").read() == struct.pack("<5000I", *mem[100:5100])
        assert json.load(open(os.path.join(t, "x.json")))["words"] == 5000
    for bad in (b"", b"FPV3", struct.pack("<II", KEY, 4) + bytes(200)):
        try:
            fpv_status(bad, "x")
        except FpvError:
            continue
        raise AssertionError("bad reply accepted")
    print("selftest ok")


def num(s):
    return int(s, 0)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument("-I", "--interface", default="wlan0")
    s = a.add_subparsers(dest="op", required=True)
    for n in ("magic", "info", "regs", "gain", "selftest"):
        s.add_parser(n)
    p = s.add_parser("timing")
    p.add_argument("--start", type=num, default=0)
    p = s.add_parser("capture")
    p.add_argument("out")
    p.add_argument("-n", "--count", type=num, default=20000, help="32-bit words, up to 20480 - start")
    p.add_argument("--start", type=num, default=0)
    p.add_argument("--core", type=num, default=0, help="receive chain, 0 or 1")
    p.add_argument("--timeout", type=num, default=200, help="in 10 us steps, 1 to 10000")
    p.add_argument("--r19f", type=num, default=0x40, help="tap select, without the core bits")
    p.add_argument("--r467", type=num, default=1)
    p.add_argument("--r474", type=num, default=0)
    p.add_argument("--r178", type=num, default=0)
    p.add_argument("--lock-gain", action="store_true", help="hold the firmware's initial gains during the capture")
    p.add_argument("--gains", help="hold these 14 comma-separated gain values instead (7 per core)")
    p.add_argument("--burst", action="store_true", help="faster readout; only after timing shows 0 mismatches")
    p.add_argument("--chunk", type=num, default=1020, help="words per read, up to 1024")
    o = a.parse_args()
    if o.op == "selftest":
        return selftest()

    nl, idx = Nl(), socket.if_nametoindex(o.interface)
    def io(cmd, data, n):
        return vendor_parse(nl.req(103, vendor_body(idx, cmd, data, n)))

    if o.op == "magic":
        r = io(CMD["magic"], b"", 4)
        print("%r: %s" % (r, "patched firmware is running" if r == MAGIC else "unexpected"))
        return r != MAGIC
    if o.op == "info":
        v = struct.unpack("<4s4I2H", io(CMD["info"], b"", 24))
        print("wlc 0x%x  band 0x%x  phy 0x%x  phy_ac 0x%x  chanspec 0x%04x (channel byte %d)" % (*v[1:6], v[5] & 255))
    elif o.op == "regs":
        v = struct.unpack("<6H", io(CMD["regs"], b"", 12))
        print("  ".join("%03x=%04x" % x for x in zip((0x492, 0x538, 0x552, 0x554, 0x556), v)))
    elif o.op == "gain":
        r = cmd_gain(io)
        print("core 0:", r["gains"][:7], "total", r["total"][0])
        print("core 1:", r["gains"][7:], "total", r["total"][1])
        print("  ".join("%03x=%04x" % x for x in r["regs"].items()), " cached %04x %04x" % r["cached"])
    elif o.op == "timing":
        r = cmd_timing(io, o.start)
        for n, t, us in zip(("firmware's own reads", "address + read", "burst", "burst + store"), r["ticks"], r["us"]):
            print("%-21s %8d cycles %6d us  %6.1f ns/word%s" % (n, t, us, us * 1e3 / r["words"], "  %.1f cycles/us" % (t / us) if us else ""))
        print("burst data differs in %d of %d words%s; %d changes between neighbours%s" % (
            r["mismatches"], r["words"], " (first at %d)" % r["first_mismatch"] if r["mismatches"] else "", r["changes"],
            "" if r["changes"] > r["words"] // 4 else " - too constant to prove anything, capture first"))
    else:
        g = [num(x) for x in o.gains.split(",")] if o.gains else None
        r = capture_file(io, o.out, o.burst, o.chunk, count=o.count, start=o.start, core=o.core, timeout=o.timeout, r19f=o.r19f,
                         r467=o.r467, r474=o.r474, r178=o.r178, gains=g, flags=F_HASH | (F_GAIN_INIT if o.lock_gain else 0))
        print("%s: %d words in %d us (at least %s M/s, 10 us steps), hash %s" % (o.out, r["words"], r["us"], r["rate_msps_at_least"], "ok" if r["hash_ok"] else "BAD"))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (FpvError, OSError, ValueError) as e:
        sys.exit("error: %s" % e)
