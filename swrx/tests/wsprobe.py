#!/usr/bin/env python3
"""wsprobe.py HOST:PORT SECONDS OUT.ppm [COMMAND...]: a viewer without a page. Sends the commands, acknowledges pictures, prints status."""
import base64, json, os, socket, struct, sys, time
host, secs, out, cmds = sys.argv[1], float(sys.argv[2]), sys.argv[3], sys.argv[4:]
h, p = host.split(":"); s = socket.create_connection((h, int(p)), 5)
s.sendall(f"GET /ws HTTP/1.1\r\nHost: {host}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
f = s.makefile("rb"); assert b"101" in f.readline()
while f.readline() not in (b"\r\n", b""): pass
def send(t):
    d, k = t.encode(), os.urandom(4); s.sendall(bytes([0x81, 0x80 | len(d)]) + k + bytes(c ^ k[i & 3] for i, c in enumerate(d)))
for c in cmds: send(c)
t0, n, last, shown = time.time(), 0, None, 0
while time.time() - t0 < secs:
    a, b = f.read(2); l = b & 127
    if l == 126: l = struct.unpack(">H", f.read(2))[0]
    elif l == 127: l = struct.unpack(">Q", f.read(8))[0]
    d = f.read(l)
    if a & 15 == 2: n += 1; last = d; send("ack"); continue
    e = json.loads(d)
    if e["ev"] != "status": print(e); continue
    if time.time() - shown > 1.9:
        shown = time.time(); print("%5.1f" % (shown - t0), {k: v for k, v in e.items() if k not in ("ev", "channels", "spectrum", "set")}, "spec", bool(e.get("spectrum")))
print("pictures", n)
if last:
    w, hh = struct.unpack("<II", last[:8]); px = last[16:]; rgb = bytearray(w * hh * 3)
    for i in range(3): rgb[i::3] = px[i::4]
    open(out, "wb").write(b"P6\n%d %d\n255\n" % (w, hh) + rgb)
