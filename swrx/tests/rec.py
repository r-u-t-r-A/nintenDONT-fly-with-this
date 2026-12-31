"""rec.py SECONDS OUT: every picture the receiver sends, at half size, with its time"""
import base64, os, socket, struct, sys, time
s=socket.create_connection(("127.0.0.1",47800),5)
s.sendall(("GET /ws HTTP/1.1\r\nHost: 127.0.0.1:47800\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n"%base64.b64encode(os.urandom(16)).decode()).encode())
f=s.makefile("rb",1<<20)
while f.readline() not in (b"\r\n",b""): pass
def ack():
    k=os.urandom(4); s.sendall(bytes([0x81,0x83])+k+bytes(c^k[i&3] for i,c in enumerate(b"ack")))
o=open(sys.argv[2],"wb"); t0=time.time(); n=0
while time.time()-t0<float(sys.argv[1]):
    a,b=f.read(2); l=b&127
    if l==126: l=struct.unpack(">H",f.read(2))[0]
    elif l==127: l=struct.unpack(">Q",f.read(8))[0]
    d=f.read(l)
    if a&15!=2: continue
    ack(); n+=1; w,h=struct.unpack_from("<II",d); g=d[16+1::4]     # green
    o.write(d[8:16]+b"".join(g[y*w:(y+1)*w:2] for y in range(0,h,2)))
print(n,"pictures")
