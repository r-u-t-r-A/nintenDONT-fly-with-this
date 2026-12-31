# e31.py L COPY HOW: do several copies add up to one frame of L bytes? Leaves the chip holding them: load the firmware afterwards.
import socket, struct, sys, time
sys.path.insert(0, sys.path[0]+'/../../tools'); import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
io(2,b'\0'*4,4); io(263,b'mpc\0'+b'\0'*4,8); io(86,b'\0'*4,4); time.sleep(2.2)
io(0x719,struct.pack("<2I",F.KEY,13).ljust(140,b"\0"),256)
L,c,h=[int(x) for x in sys.argv[1:4]]
r=io(0x719,struct.pack("<8I",F.KEY,14,L,0,c,h,0,0).ljust(140,b"\0"),256); x=struct.unpack_from("<27I",r); o=struct.unpack_from("<64H",r,108)
if h&8: print('L',L,'copy',c,'how',h,'stage',x[2],': 119 copies in %d cycles = %.0f each (%.2f us at 241 MHz), %d polls; %d frames, %d words'%(o[2],o[2]/119,o[2]/119/241,o[3],o[0]&255,o[1])); sys.exit()
print('L',L,'copy',c,'how',h,'status',x[1],'stage',x[2],'| frames:words(,left,ctl) after each copy:',' '.join('%d:%d%s'%(o[4*i]&255,o[4*i+1],'' if not o[4*i+2] else ',%d'%o[4*i+2]) for i in range(16)),'ctl',hex(o[7]))
