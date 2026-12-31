import socket, struct, sys, os, mmap, time
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20); m[:]=b"\x5a"*(4<<20)
off=1<<20; n=int(sys.argv[1])*128
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0")
d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<4I", F.KEY, 10, int(sys.argv[1]), bus+off), 8192)))
v=struct.unpack_from("<16I", d); o=struct.unpack_from("<17i", d, 7808)
print("st %d capture status %#x | closed %d caught up %d | sent %d of %d | recorded %d in %d us, all sent %d us | lead %d"%(v[1],v[11],o[1],o[2],o[4],o[5],v[10],o[8],o[9],o[10]))
time.sleep(.01); h=m[off:off+256*n]; out=[i for i in range(0,4<<20,4096) if not off<=i<off+256*n and m[i:i+4096]!=b"\x5a"*4096]
got=[k for k in range(n) if h[256*k:256*k+24]!=b"\x5a"*24]
print("frames in Linux memory: %d of %d | pages touched outside: %d"%(len(got),n,len(out)))
bm=struct.unpack_from("<600I", d, 4160)
for s in (40,43):
    k=n-128+s; w=struct.unpack_from("<64I", h, 256*k); x=w[10:63]+w[0:7]; b=max(range(540), key=lambda a: sum(bm[a+i]==x[i] for i in range(60)))
    print("frame %d: %d of 60 words equal to packet memory at %#x"%(k, sum(bm[b+i]==x[i] for i in range(60)), o[14]+b))
open("/tmp/e16.bin","wb").write(h)
