import socket, struct, sys, os
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0"); allb=[]
for r in range(int(sys.argv[1])):
    d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<4I", F.KEY, 10, 2|(r+1&255)<<8, 0), 8192)))
    v=struct.unpack_from("<16I", d); o=struct.unpack_from("<17i", d, 7808); T=struct.unpack_from("<%dI"%min(v[8],240), d, 2200); R=[]
    Q=sorted((60*(x>>10&127)-(x>>20), x&1023) for x in T); allb.append(Q)
    for pos,b in Q:
        if R and b==R[-1][1]+1: R[-1][1]=b
        else: R.append([b,b])
    st=set((b1[0]-a1[0]) for a1,b1 in zip(Q,Q[1:]))
    print("%2d: cap %x closed %d sent %d/%d rec %d | in order:"%(r,v[11],o[1],o[4],o[5],v[10])," ".join("%d-%d"%tuple(x) for x in R),"| steps",sorted(st),flush=True)
    if not o[1]: sys.exit(3)
