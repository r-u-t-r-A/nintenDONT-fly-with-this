# e32.py TOTAL N [BURST]: long streams (op 15). Learns the order of the packet buffers, then N streams of TOTAL frames of 120 bytes each.
import socket, struct, sys, os, mmap, time
sys.path.insert(0, __import__('os').path.expanduser('~'+__import__('os').getenv('SUDO_USER','')+'/switch-analog-fpv/tools')); import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20); FL=0x5000+128*104; R=0; TW=48|15<<8|15<<16
LIM=int(os.getenv('LIM','95')); W=lambda b:0x5000+128*b
def cmd(op,total,hint,more=0,runs=(),rnd=0,cfg=None,host=None):
    global R; R=R+1&255
    q=struct.pack("<8I",F.KEY,op,total,bus if host is None else host,hint,R|rnd|(0 if cfg is None else 1<<24|cfg<<16),0,FL)
    q+=struct.pack("<3I7H14sI",F.KEY,0,0,400,1,0x40,1,0,0,2,bytes([5,0,3,1,int(os.getenv("G4")),0,0]*2),TW)+struct.pack("<HBBI4B",0,3,4,0,1,0,4,LIM)+struct.pack("<I",more)+b"".join(struct.pack("<2I",*r) for r in runs)
    r=io(0x719,q.ljust(140,b"\0"),256); return struct.unpack_from("<27I",r),r[108:]
io(2,b'\0'*4,4); io(263,b'mpc\0'+b'\0'*4,8); io(86,b'\0'*4,4); time.sleep(2.2)
print('quiet',struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,13).ljust(140,b"\0"),256))[1],'tune',struct.unpack_from('<I',io(0x718,struct.pack('<IHH',F.KEY,5658,0),36),4)[0])
# the order of the buffers, as Chip::map_buffers
o=[]; at=-1; lap=0
for i in range(60):
    x,t=cmd(11,128,1,rnd=0x200); b=struct.unpack_from("<64H",t); word=x[7]
    if x[1] or (x[2]>=2 and not x[3]): sys.exit('map BAD %s'%(x,))
    if x[2]<2 or not word: o=[]; at=-1; continue
    at=word%128 if at<0 else at+60*125+42
    if at%128!=word%128: o=[]; at=word%128
    for k in range(60):
        p=at//128+k; o+=[0]*(p+1-len(o))
        if b[k]:
            if o[p] and o[p]!=b[k]: o=[]; at=-1; break
            o[p]=b[k]
    if at<0: continue
    lap=next((p for p in range(300,len(o)-48) if all(not o[4+k] or not o[p+4+k] or o[4+k]==o[p+4+k] for k in range(40))),0)
    if lap and len(o)>=2*lap-60: break
buf=[0]*lap
for i,q in enumerate(o):
    if q: buf[i%lap]=q
for i in range(lap):
    if not buf[i]: buf[i]=buf[i-1]+1
print('round',lap,'jumps',[(buf[i-1],buf[i]) for i in range(lap) if buf[i]!=buf[i-1]+1])
v=(at+60*125+7+35)%(lap*128)
runs=[]; s=next(i for i in range(lap) if buf[i]!=buf[i-1]+1); 
for i in range(lap):
    q=buf[(s+i)%lap]
    if runs and runs[-1][1]+1==q: runs[-1][1]=q
    else: runs.append([q,q])
total,N=int(sys.argv[1]),int(sys.argv[2]); cfg=2|1<<3
print('runs',runs)
for tw in (sys.argv[3:] or ['48,15,15']):
    a=[int(q) for q in tw.split(',')]; TW=a[0]|a[1]<<8|a[2]<<16; cfg=a[3] if len(a)>3 and a[3] else 2|1<<3; TW|=(a[4] if len(a)>4 else 0)<<24
    n=0; tb=time.time(); rec=0; last=None
    while n<N:
        w=W(buf[v//128])+v%128; k=next(i for i,q in enumerate(runs) if W(q[0])<=w<W(q[1]+1)); left=W(runs[k][1]+1)-w
        if left<2100:
            x,_=cmd(11,128,1); v=(v+60*125+7+35)%(lap*128)
            if x[1] or not x[3]: sys.exit('pass BAD %s'%(x,))
            continue
        rr=[(W(a),(b-a+1)*128) for a,b in runs[k:]+runs[:k]][:6]
        t0=time.time(); x,t=cmd(15,total,w,len(rr),rr,cfg=cfg); dt=time.time()-t0; n+=1; ev=struct.unpack_from("<32I",t)
        if x[1] or x[2]<4 or not x[3] or x[7]!=w: print('BAD',x,[(e>>15<<2,e&0x7fff) for e in ev[:min(x[21],28)]]); sys.exit(3)
        e=[(a>>15<<2,a&0x7fff) for a in ev[:min(x[21],28)]]; end=30*(total-3)-8; rec+=end/20.25; last=(e,end)
        if os.getenv('V'): print('stream: recorder %d-%d us, sent all %d, end %d | words %d in %.0f us at 20.25 | stalls %d least lead %d | restarts %s | call %.1f ms'%(x[15],x[16],x[16],x[19],end,end/20.25,x[10],struct.unpack('<i',struct.pack('<I',x[11]))[0],e,dt*1e3),flush=True)
        v=(v+30*(total-3)+7+35)%(lap*128)
    T=time.time()-tb; print('%-12s %d streams, recorded %.1f %% of the time; last: %.1f %% within, stalls %d; least lead %d, restarts %d, call %.2f ms'%(tw,N,rec/T/1e4,100*end/20.25/(x[16]-x[15]),x[10],struct.unpack('<i',struct.pack('<I',x[11]))[0],x[21],dt*1e3),flush=True)
open('/dev/shm/hdz-'+os.getenv('LIM')+'-g'+os.getenv('G4')+'-g'+os.getenv('G4')+'.bin','wb').write(m[:128*total]); open('/dev/shm/hdz-'+os.getenv('LIM')+'-g'+os.getenv('G4')+'-g'+os.getenv('G4')+'.txt','w').write(repr(last))
print('release',struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,12).ljust(140,b"\0"),256))[1])
