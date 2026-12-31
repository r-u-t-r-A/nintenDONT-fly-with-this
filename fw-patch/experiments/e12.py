# exp10 (op 8) again and again; stops at the first run that is not clean
import socket, struct, sys, time, os
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0")
for i in range(int(sys.argv[1])):
    d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<4I", F.KEY, 8, 0, 0), 8192)))
    v=struct.unpack_from("<16I", d); o=struct.unpack_from("<14I", d, 3952)
    print("%2d: st %d rec %#x+%d cap %#x nb %d | ran %d hold %#x eng %#x wait %d | sent %d us left %d | end %#x back %d | at %#x wrong %d+%d"%(i,v[1],v[9],v[10],v[11],v[15],o[13],o[0],o[1],o[2]&0xffff,o[3],o[5]&0xffff,o[6],o[8],o[9],o[10],o[11]),flush=True)
    os.sync()
    if v[1] or not o[13] or not o[8] or o[6]!=o[1]: print("NOT CLEAN, stopping"); sys.exit(3)
    time.sleep(.5)
print("all clean")
