#!/usr/bin/env python3
"""The receive filter of phase 8 (docs/notes/14). On the Switch, as root, with the image loaded and the interface up:
  filter.py read                          what it is set to and what the firmware's table has per bandwidth
  filter.py noise OUT [MHZ] [ROUNDS]      records noise at 40 MS/s with every width, for its shape: OUT.iq, OUT.json. Transmitter off
  filter.py show OUT                      (on the PC, needs numpy) the shapes as a table
A width is three numbers 0-7, one per stage: 222 = all at 2. "off" = the filter as the firmware sets it."""
import json, os, struct, sys
sys.path.insert(0, os.environ.get("FPV_TOOLS", os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../tools")))
import fpv_ioctl as F

TAB = [("20 MHz", 0), ("40 MHz", 4), ("80 MHz", 8)]
N = 20000


def code(t): return 0 if t == "off" else 0x200 | int(t[0]) | int(t[1]) << 3 | int(t[2]) << 6


def read(io):
    b = io(0x715, struct.pack("<I", F.KEY), 44); F.fpv_status(b, "filter read"); v = struct.unpack("<II18H", b[:44])[2:]
    for k in (0, 1):
        o, a, c = v[3 * k:3 * k + 3]
        print("antenna %d: 0x723 %04x (ours on: %s)  0x735 %04x  0x738 %04x" % (k, o, "yes" if o & 0x818 else "no", a, c))
    out = {}
    for name, i in TAB:
        for k in (0, 1):
            w = v[6 + i + 2 * k] | v[7 + i + 2 * k] << 16; out[name, k] = "%d%d%d" % (w & 7, w >> 3 & 7, w >> 14 & 7)
            print("%s, antenna %d: %s  (calibration %#04x %#04x)" % (name, k, out[name, k], w >> 6 & 255, w >> 17 & 255))
    return out


def one(io, width, core):
    q = bytearray(F.pack_capture(N, flags=F.F_GAIN_INIT)); struct.pack_into("<H", q, 14, core | code(width) << 4)
    b = io(0x713, bytes(q), F.CAP_REP.size); st = struct.unpack_from("<I", b, 4)[0]
    if st: raise SystemExit("width %s, antenna %d: status %#x%s. Stopped here." % (width, core, st, " (something was NOT put back: load the firmware anew)" if st & 0x100 else ""))
    return F.cmd_read(io, 0, N, True)


def noise(io, out, mhz, rounds):
    if mhz:
        r = io(0x718, struct.pack("<IHH", F.KEY, mhz, 0), 36); print("tuned to %d MHz: status %d" % (mhz, struct.unpack_from("<I", r, 4)[0]))
    t = read(io); todo = ["off"] + sorted({t[n, 0] for n, _ in TAB} | {str(i) * 3 for i in range(8)})
    order = []
    with open(out + ".iq", "wb") as f:
        for r in range(rounds):                 # in turn, so that what changes slowly hits all alike
            for c in (0, 1):
                for x in todo: f.write(one(io, x, c)); order.append([x, c])
            print("round %d of %d" % (r + 1, rounds), flush=True)
    json.dump({"mhz": mhz, "words": N, "order": order, "table": {"%s/%d" % k: v for k, v in t.items()}}, open(out + ".json", "w"))
    print("afterwards:"); read(io)


def show(path):
    import numpy as np
    d = json.load(open(path + ".json")); q = np.fromfile(path + ".iq", "<i2").astype(float).reshape(len(d["order"]), -1, 2); w = np.hanning(1000)[:, None]; P = {}
    for (n, c), y in zip(d["order"], q):
        y = (y[:, 0] + 1j * y[:, 1])[:len(y) // 1000 * 1000].reshape(-1, 1000).T; y = y - y.mean()
        P.setdefault((n, c), []).append((abs(np.fft.fft(y * w, axis=0)) ** 2).mean(1))
    f = np.arange(-500, 500) * .04; at = (1, 3, 5, 7, 9, 10, 11, 11.7, 13, 15, 17, 19)
    print("level in dB: in the middle (0.5-2 MHz) as it is, then against it, mean of both sides\nwidth ant  middle" + "".join("%7.1f" % a for a in at))
    for (n, c), p in P.items():
        p = np.fft.fftshift(np.mean(p, 0)); m = np.median(p[(abs(f) > .5) & (abs(f) < 2)])
        print("%5s  %d  %6.1f  " % (n, c, 10 * np.log10(m)) + "".join("%7.1f" % (10 * np.log10(np.median(p[abs(abs(f) - a) < .4]) / m)) for a in at))


if __name__ == "__main__":
    a = sys.argv[1:]
    if a[:1] == ["show"]: show(a[1]); sys.exit()
    if a[:1] not in (["read"], ["noise"]): sys.exit(__doc__)
    import socket
    nl = F.Nl(); i = socket.if_nametoindex(os.environ.get("IF", "wlp1s0")); io = lambda c, d, n: F.vendor_parse(nl.req(103, F.vendor_body(i, c, d, n)))
    for c, d in ((2, bytes(4)), (263, b"mpc\0" + bytes(4)), (86, bytes(4))): io(c, d, len(d))   # as the app: up, and the clock stays on
    read(io) if a[0] == "read" else noise(io, a[1], int(a[2]) if len(a) > 2 else 0, int(a[3]) if len(a) > 3 else 4)
