import socket, struct, sys, os, mmap, time, math
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20)
ZONE=0x5000+128*128; SCR=384; LAP=0x1C000-ZONE+SCR; v=None; R=0
def level(tag):
    o=[]
    for core in (0,1):
        F.cmd_capture(io,count=4000,core=core,flags=F.F_HASH|F.F_GAIN_INIT); w=F.cmd_read(io,0,4000,True)
        x=struct.unpack('<%dh'%(len(w)//2),w); o.append(math.sqrt(sum(a*a for a in x)/len(x)*2))
    print('   LEVEL %-28s core0 %.0f core1 %.0f'%(tag,*o),flush=True)
SEQ=[]
def run(sec,hold,cut=0,maxn=1<<30,fl=1):
    global v,R
    t0=time.time(); n=rec=miss=late=0; offs={}; lv=[]; foreign=0
    while time.time()-t0<sec and n<maxn:
        R=R+1&255; tot=256; hint=0
        if v is not None:
            if v>=0: hint=ZONE+v
            else: hint=1; tot=128
        g=struct.pack("<3I7H14sI",F.KEY,0,0,400,0,0x40,1,0,0,fl,b"",0)+struct.pack("<HBBI4B",0,3,4,0,1,0,4,95)
        x=struct.unpack_from("<27I",io(0x719,struct.pack("<8I",F.KEY,11,tot,bus,hint,R|hold<<8,0,ZONE)+g,128))
        if x[1] or (x[2]>=2 and not x[3]): print("BAD",x); sys.exit(3)
        if x[2]<2: v=None; continue
        n+=1; word=x[7]; SEQ.append((v,word-ZONE if word else None,x[8],x[10],x[25],x[6]-x[4] if x[4] else 0)); adv=60*(x[8]-3)+42; got=x[6]-x[4] if x[4] else 0; rec+=got; late+=x[10]
        if v is not None and v>=0:
            if not word: miss+=1
            elif word-ZONE!=v: offs[word-ZONE-v]=offs.get(word-ZONE-v,0)+1
        if word>=ZONE: v=word-ZONE+adv
        elif v is not None and v<0: v+=adv
        else: v=None
        if v is not None and v>=LAP-SCR: v-=LAP
        if got>10000 and n%50==1:
            a=struct.unpack('<212h',b''.join(m[(2+k)*256+40:(2+k)*256+252] for k in (40,120))); lv.append(round(math.sqrt(sum(q*q for q in a)/106)))
    t=time.time()-t0; print("hold %d: %d calls %.0f/s, recorded %.1f %%, late %d missed %d offsets %s levels %s"%(hold,n,n/t,rec/20.6e6/t*100,late,miss,offs,lv),flush=True)
def release(): io(0x719,struct.pack("<22I",F.KEY,12,*[0]*20),128)

def tune():
    io(0x718,struct.pack('<IHH',F.KEY,5877,0),36)
def t(tag,*a,**k):
    global v
    release(); v=None; tune(); run(*a,**k); level(tag); release(); level(tag+' +release')
tune(); level('start'); level('start again')
t('1 call, no hold',1,0,maxn=1); t('10 calls, no hold',1,0,maxn=10); t('200 calls, no hold',1,0,maxn=200)
t('1 call, hold',1,1,maxn=1); t('2 calls, hold',1,1,maxn=2); t('10 calls, hold',1,1,maxn=10); t('10 calls, hold, gains free',1,1,maxn=10,fl=0); t('10 calls, no hold, gains free',1,0,maxn=10,fl=0)
release(); v=None; tune(); SEQ.clear(); run(1,1,maxn=40)
for q in SEQ[1:]: print('v %s found %s off %s made %d late %d prep %d rec %d'%(q[0],q[1],q[1]-q[0] if q[1] is not None and q[0] is not None else '-',q[2],q[3],q[4],q[5]))
release(); io(0x718,struct.pack('<IHH',F.KEY,0,0),36)
