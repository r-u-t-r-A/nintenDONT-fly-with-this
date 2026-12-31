# spec.py SECONDS [COMMAND...]: status and spectrum of the running receiver, one line every half second
import sys,json,socket,base64,os,struct,time
s=socket.create_connection(("127.0.0.1",47800),5); s.sendall(b"GET /ws HTTP/1.1\r\nHost: 127.0.0.1:47800\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: "+base64.b64encode(os.urandom(16))+b"\r\nSec-WebSocket-Version: 13\r\n\r\n"); f=s.makefile("rb")
while f.readline() not in (b"\r\n",b""): pass
def send(t): d,k=t.encode(),os.urandom(4); s.sendall(bytes([0x81,0x80|len(d)])+k+bytes(c^k[i&3] for i,c in enumerate(d)))
for c in sys.argv[2:]: send(c)
t=time.time()
while time.time()-t<float(sys.argv[1]):
    a,b=f.read(2); l=b&127
    if l==126: l=struct.unpack(">H",f.read(2))[0]
    elif l==127: l=struct.unpack(">Q",f.read(8))[0]
    d=f.read(l)
    if a&15==2: send("ack"); continue
    e=json.loads(d)
    if e.get("ev")!="status": print(e); continue
    q=(e.get("spectrum") or {}).get("db") or []; n=len(q)//16
    print("%4.1f %s %s ant %s cut %s snr %s lock %s |"%(time.time()-t,e["mode"],e["watch_mhz"],e["antenna"],e["gain_cut"],e["snr_db"],e["lock"])," ".join("%.0f"%(sum(q[i*n:(i+1)*n])/n) for i in range(16)) if n else "", [ (x["name"],x["snr"]) for x in e["found"]] if e["found"] else "")
