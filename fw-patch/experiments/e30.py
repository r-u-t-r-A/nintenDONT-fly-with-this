# e30.py: DMA burst length and look-ahead against speed. Radio quiet, R3. One capture of 256 or 512 frames a command.
import socket, struct, sys, os, mmap, time
sys.path.insert(0, sys.path[0]+'/../../tools'); import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20); ZONE=0x5000+128*104; R=0; v=None
def one(tot,cfg,hint):
    global R; R=R+1&255
    g=struct.pack("<3I7H14sI",F.KEY,0,0,400,0,0x40,1,0,0,1,b"",0)+struct.pack("<HBBI4B",0,3,4,0,1,0,4,95)
    q=struct.pack("<8I",F.KEY,11,tot,bus,hint,R|(0 if cfg is None else 1<<24|cfg<<16),0,ZONE)+g
    return struct.unpack_from("<27I",io(0x719,q.ljust(140,b"\0"),256))
def op(o): return struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,o).ljust(140,b"\0"),256))
C={'128+pc4':3|1<<3,'256+pc4':4|1<<3,'512+pc4':5|1<<3,'64+pc4t2':2|1<<3|1<<6,'256+pc4t2':4|1<<3|1<<6,'64+pc4t4':2|1<<3|2<<6,'as is':None,'64':2,'128':3,'256':4,'512':5,'64+pc4':2|1<<3,'64+pc8':2|2<<3,'128+pc4':3|1<<3,'128+pc8':3|2<<3,'128+pc16':3|3<<3,'256+pc8':4|2<<3}
io(2,b'\0'*4,4); io(263,b'mpc\0'+b'\0'*4,8); io(86,b'\0'*4,4); time.sleep(2.2)
print('quiet',op(13)[1],'tune',struct.unpack_from('<I',io(0x718,struct.pack('<IHH',F.KEY,5729,0),36),4)[0])
names=sys.argv[2:] or ['as is']; tots=[int(t) for t in sys.argv[1].split(',')]
def passing(cfg):      # 128 frames that only pass through: making 125, sending all
    a=[]
    for i in range(12):
        x=one(128,cfg,1)
        if x[1] or not x[3]: print('pass BAD',x); sys.exit(3)
        a.append((x[13]-x[12],x[17]-x[15],x[23]))
    a.sort(); return a[6]
for n in names: b=passing(C[n]); print('%-9s make 125: %d us, send 128: %d us, clock state %08x, arm %s'%(n,b[0],b[1],b[2],''))
for tot in tots:
    for name in names:
        r=[]; word=None
        for i in range(24):
            x=one(tot,C[name],0)
            if os.getenv('V'): print(tot,i,'stage',x[2],'clean',x[3],'start %x cur %x'%(x[4],x[6]),'made',x[8],'sent',x[9],'late',x[10],'t',x[12:20],'eng %x left %x'%(x[22],x[23]),flush=True)
            if x[1] or (x[2]>=2 and not x[3]): print(name,'BAD',x); sys.exit(3)
            if x[2]<3 or not x[4] or x[4]>0x1BFF0-60*tot: continue
            r.append((x[6]-x[4],x[10],struct.unpack('<i',struct.pack('<I',x[11]))[0],x[16]-x[15],x[17]-x[15],x[21]))
            if x[6]-x[4]>12000: open('/dev/shm/e30-%s-%d.bin'%(name.replace(' ',''),tot),'wb').write(m[:256*tot])
        if not r: print(name,tot,'nothing recorded'); continue
        md=lambda k: sorted(a[k] for a in r)[len(r)//2]
        print('%-9s %d frames: ctl %08x | words %5d late %2d of %2d least lead %5d | recorder %4d us, all sent %4d us'%(name,tot,r[0][5],md(0),sum(a[1]!=0 for a in r),len(r),md(2),md(3),md(4)),flush=True)
print('release',op(12)[1])
