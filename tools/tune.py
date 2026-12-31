#!/usr/bin/env python3
"""sudo python3 tune.py IFACE [CHANSPEC]: keep the core awake (mpc 0, power save off) and park on a channel. Default 0xD09D, 5785 MHz."""
import socket, struct, sys, time
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex(sys.argv[1])
spec = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0xD09D
def io(cmd, d, n): return F.vendor_parse(nl.req(103, F.vendor_body(idx, cmd, d, n)))
def getv(n): return struct.unpack("<I", io(262, n.encode() + b"\0" * 5, 16)[:4])[0]
def setv(n, v):
    d = n.encode() + b"\0" + struct.pack("<I", v)
    io(263, d, len(d))
for what, f in (("up", lambda: io(2, b"\0" * 4, 4)), ("mpc 0", lambda: setv("mpc", 0)),
                ("power save 0", lambda: io(86, b"\0" * 4, 4)), ("chanspec", lambda: setv("chanspec", spec))):
    try: f(); print("ok    ", what)
    except OSError as e: print("FAILED", what, e)
time.sleep(0.3)
print("mpc %d  chanspec 0x%04x" % (getv("mpc"), getv("chanspec") & 0xFFFF))
