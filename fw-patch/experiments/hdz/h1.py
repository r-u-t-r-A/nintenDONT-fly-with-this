# h1.py OUTDIR: receive only. Raceband scan at 40 MS/s, then rate sweep of the resampler, with the phase 8 image as installed.
import sys,os,socket,struct,time,json
sys.path.insert(0,__import__('os').path.expanduser('~'+__import__('os').getenv('SUDO_USER','')+'/switch-analog-fpv/tools')); import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
def quiet(on): return struct.unpack_from("<4I",io(0x719,struct.pack("<2I",F.KEY,13 if on else 12).ljust(140,b"\0"),256))
def tune(f): return struct.unpack_from('<I',io(0x718,struct.pack('<IHH',F.KEY,f,0),36),4)[0]
def cap(name,slow=0,limit=0,core=0,n=20000,flags=1,gains=b''):
    if gains: flags=2
    q=F.CAP_REQ.pack(F.KEY,0,n,400,core,0x40,1,0,0,flags,gains)+struct.pack('<IHBBIBBBB',0,0,1,0,0,1,0,slow,limit)
    v=struct.unpack_from('<8I',io(0x717,q,32)); us=(v[3]-v[2])&0xffffffff
    if v[1]: print(name,'status',v[1],'us',us); return None
    raw=F.cmd_read(io,0,n,True); open(out+'/'+name+'.u32','wb').write(raw)
    r=dict(name=name,slow=slow,limit=limit,core=core,us=us,msps=n/us,ratio=(v[7]>>16)/16384); print(json.dumps(r),flush=True); return r
io(2,b'\0'*4,4); io(263,b'mpc\0'+b'\0'*4,8); io(86,b'\0'*4,4); time.sleep(2.2)
log=[]
try:
    for f in (5658,5695,5732,5769,5806,5843,5880,5917):
        t=tune(f); q=quiet(1)[1]
        if t or q: print(f,'tune',t,'quiet',q)
        for c in (0,1): log.append(cap('scan-%d-c%d'%(f,c),core=c))
        quiet(0)
    f=5769; tune(f); quiet(1)
    for L in (0,56,60,64,68,70,72,74,76,78,80,84,88,92,95): log.append(cap('rate-%d-L%d'%(f,L),4 if L else 0,L))
    quiet(0)
finally: json.dump(log,open(out+'/log.json','w'))
