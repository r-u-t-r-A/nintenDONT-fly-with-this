#!/usr/bin/env python3
"""pageshot.py PORT OUT.png [JS]: runs JS in the page, then what Chromium is drawing (needs PAGE_ARGS=--remote-debugging-port=PORT)."""
import base64, json, os, socket, struct, sys, time, urllib.request
port, out, js = int(sys.argv[1]), sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else "1"
t = [x for x in json.load(urllib.request.urlopen(f"http://127.0.0.1:{port}/json")) if x["type"] == "page"][0]
s = socket.create_connection(("127.0.0.1", port), 10); path = t["webSocketDebuggerUrl"].split(str(port), 1)[1]
s.sendall(f"GET {path} HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: {base64.b64encode(os.urandom(16)).decode()}\r\nSec-WebSocket-Version: 13\r\n\r\n".encode())
f = s.makefile("rb")
while f.readline() not in (b"\r\n", b""): pass
def call(i, m, **p):
    d, k = json.dumps({"id": i, "method": m, "params": p}).encode(), os.urandom(4)
    s.sendall(bytes([0x81, 0xFE]) + struct.pack(">H", len(d)) + k + bytes(c ^ k[j & 3] for j, c in enumerate(d)))
    while True:
        a, b = f.read(2); l = b & 127
        if l == 126: l = struct.unpack(">H", f.read(2))[0]
        elif l == 127: l = struct.unpack(">Q", f.read(8))[0]
        r = json.loads(f.read(l))
        if r.get("id") == i: return r
print(call(1, "Runtime.evaluate", expression=js, returnByValue=True)["result"].get("result")); time.sleep(1.2)
open(out, "wb").write(base64.b64decode(call(2, "Page.captureScreenshot", format="png")["result"]["data"]))
