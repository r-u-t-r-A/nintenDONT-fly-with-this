# e33.py L TOTAL [NUMBERED]: op 16: frames of L bytes, made while others are sent. No recorder. Stops at the first run that is not clean.
import socket, struct, sys, os, mmap, time
sys.path.insert(0, sys.path[0]+'/../../tools'); import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20)
io(2,b'\0'*4,4); io(263,b'mpc\0'+b'\0'*4,8); io(86,b'\0'*4,4); time.sleep(2.2)
print('quiet',struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,13).ljust(140,b"\0"),256))[1])
L,total=int(sys.argv[1]),int(sys.argv[2]); num=0x200 if len(sys.argv)>3 else 0
for i in range(3):
    m[:256*total]=b'\xEE'*(256*total)
    q=struct.pack("<8I",F.KEY,16,total,bus,1,(i+1)|num|1<<24|10<<16,0,0)
    q+=struct.pack("<3I7H14sI",F.KEY,0,0,400,0,0x40,1,0,0,1,b"",0)+struct.pack("<HBBI4B",0,3,4,0,1,0,4,95)+struct.pack("<I",L)
    r=io(0x719,q.ljust(140,b"\0"),256); x=struct.unpack_from("<27I",r); o=struct.unpack_from("<32I",r,108)
    print('L %d total %d: status %d stage %d clean %d | short out %d us, long out %d us, end %d us | step %d made %d sent %d waiting %x dma %x ctl %x'%(L,total,x[1],x[2],x[3],o[0],o[4],o[10],o[5],o[6],o[7],o[8],o[9],o[11]))
    d=m[:256*total]; got=[n for n in range(total) if d[256*n:256*n+28]!=b'\xEE'*28]; print('  frames written %d; frame 2: %s | %s'%(len(got),d[512:512+16].hex(' ',4),d[512+L-8:512+L+8].hex(' ',4)))
    if num and L==120: bad=[n for n in range(133,total-1) if struct.unpack_from('<H',d,256*n)[0]!=(0xA500|(n&255))]; print('  numbers wrong: %d of %d'%(len(bad),total-134),bad[:6],[hex(struct.unpack_from('<H',d,256*n)[0]) for n in bad[:4]])
    if x[1] or not x[3]: print('NOT CLEAN'); sys.exit(3)
print('release',struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,12).ljust(140,b"\0"),256))[1])
