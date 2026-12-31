#!/usr/bin/env python3
"""sudo python3 grab.py IFACE OUT [PIECES] [CORE]: many short captures in one process.
OUT.u32: the pieces one after another. OUT.npt: per piece two little-endian u32, chip microseconds before and after the capture."""
import random, socket, struct, sys, time
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex(sys.argv[1])
def io(cmd, d, n): return F.vendor_parse(nl.req(103, F.vendor_body(idx, cmd, d, n)))
out, n, core = sys.argv[2], int(sys.argv[3]) if len(sys.argv) > 3 else 400, int(sys.argv[4]) if len(sys.argv) > 4 else 0
W, t0, bad = 20000, time.time(), 0
with open(out + ".u32", "wb") as f, open(out + ".npt", "wb") as g:
    for i in range(n):
        r = F.cmd_capture(io, count=W, core=core, flags=F.F_HASH | F.F_GAIN_INIT)
        w = F.cmd_read(io, 0, W, True)
        if len(w) != 4 * W or F.word_hash(w) != r["hash"]:
            bad += 1
            continue
        f.write(w); g.write(struct.pack("<2I", r["tsf0"], r["tsf1"]))
        time.sleep(random.random() * 0.012)
print("%d pieces, %d bad, %.1f s" % (n - bad, bad, time.time() - t0))
