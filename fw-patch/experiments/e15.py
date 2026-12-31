import socket, struct, sys
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0")
d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<4I", F.KEY, 10, int(sys.argv[1]), 0), 8192))); open("/tmp/e15.bin","wb").write(d)
v=struct.unpack_from("<16I", d); o=struct.unpack_from("<17i", d, 7808)
print("st %d capture status %#x, from %#x, %d words | stage %d closed %d caught up %d"%(v[1],v[11],v[9],v[10],o[0],o[1],o[2]))
print("made %d released %d of %d | recorder at %#x of %#x after %d us, all sent after %d us | smallest lead %d words, most waiting %d, loops %d, turns %d"%(o[3],o[4],o[5],o[6],o[7],o[8],o[9],o[10],o[11],o[12],o[16]))
print("prepared: engine %#x end %#x waiting %d, then %d frames %d words"%(v[3],v[4]>>16,v[4]&0xffff,v[5]&0xffff,v[6]))
if o[0]!=3: sys.exit(3)
bm=struct.unpack_from("<600I", d, 4160); w=o[13]
for k in range(4):
    f=struct.unpack_from("<72I", d, w+288*k); x=f[10:63]+f[0:7]
    best=max(range(540), key=lambda a: sum(bm[a+i]==x[i] for i in range(60)))
    print("slot %d: at word %#x of packet memory, %d of 60 equal, different at %s"%(40+k, o[14]+best, sum(bm[best+i]==x[i] for i in range(60)), [i for i in range(60) if bm[best+i]!=x[i]][:8]))
sys.exit(0 if o[1] and not o[2] else 3)
