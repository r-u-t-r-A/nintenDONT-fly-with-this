import socket, struct, sys
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0")
d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<4I", F.KEY, 8, 0, 0), 8192))); open("/tmp/e10.bin","wb").write(d)
v=struct.unpack_from("<16I", d); print("st %d | recorded %#x + %d, status %#x, neighbours unchanged (want 3) %d"%(v[1],v[9],v[10],v[11],v[15]))
o=struct.unpack_from("<14I", d, 3952); print("ran %d | hold at %#x, engine %#x, waiting %d frames %d words"%(o[13],o[0],o[1],o[2]&0xffff,o[2]>>16))
print("sent in %d us: engine %#x, %d frames %d words left"%(o[3],o[4],o[5]&0xffff,o[5]>>16)); print("full round: engine %#x (want the same as before sending), %d frames left, given back to the firmware: %d"%(o[6],o[7]&0xffff,o[8]))
print("found in packet memory at %#x | wrong words: %d of 460 (bodies), %d of 140 (tails)"%(o[9],o[10],o[11]))
w=o[12]; print("  sent:", struct.unpack_from("<16h", d, w) if o[12] else "-")
print("  wrong per word position:", *d[4008:4038])
