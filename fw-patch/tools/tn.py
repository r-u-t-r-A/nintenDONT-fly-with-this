import socket, struct, sys
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0")
r=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x718, struct.pack("<IHH", F.KEY, int(sys.argv[1]), 0), 36))); print("tune status", struct.unpack_from("<2I",r)[1], "MHz", struct.unpack_from("<H",r,14)[0])
