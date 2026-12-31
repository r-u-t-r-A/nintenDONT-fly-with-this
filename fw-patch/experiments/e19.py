import socket, struct, sys, os, mmap, time
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
total=int(sys.argv[1])*128; N=int(sys.argv[2]); ctl=int(sys.argv[3],0) if len(sys.argv)>3 else 0; show=int(sys.argv[4]) if len(sys.argv)>4 else 4
ZONE=0x5000+128*264; END=0x1C000; SCR=136*128; LAP=END-ZONE+SCR
f=os.open("/dev/swdma",os.O_RDWR); bus=int(os.read(f,48).split()[0],16); m=mmap.mmap(f,4<<20)
nl, idx = F.Nl(), socket.if_nametoindex("wlp1s0"); T=time.time(); rec=0; bad=0; v=None; miss=0; late=0; sums=[0]*4; np=0; scans=0
for r in range(N):
    slot=(r%16)*(256<<10)
    # v: words from the start of the ordered zone (negative: in the scrambled part)
    if v is None: hint,n=0,256; scans+=1
    elif v<0: hint=735; n=128*max(1,min(4,1+(-v-7542)//7680+1)) if v<-7542 else 128   # nothing to find there
    else:
        hint=264+v//128; n=total
    g=struct.pack("<3I7H14sI",F.KEY,0,0,400,0,0x40,1,0,0,0,b"",0)+struct.pack("<HBBI4B",0,3,4,0,1,0,4,95)
    t=time.time(); d=F.vendor_parse(nl.req(103, F.vendor_body(idx, 0x719, struct.pack("<8I", F.KEY, 11, n, bus+slot, hint, r+1&255, ctl, ZONE)+g, 128))); t=time.time()-t
    x=struct.unpack_from("<26I", d); st,stage,clean,start,stop,cur,word,made,sent,lt,lead=x[1:12]; L=x[12:20]; mhz,turns,eng,left,cap,prep=x[20:26]
    got=max(0,cur-start) if start else 0; rec+=got; late+=lt
    if v is not None and v>=0 and not word: miss+=1; print('  miss: call %d v %d hint %d stage %d late %d made %d'%(r,v,hint,stage,lt,made))
    if v is None and r: print('  search found: call %d word-ZONE %d'%(r,word-ZONE if word else -1))
    if v is not None and word and word-ZONE!=v: print('  off by %d at call %d v %d'%(word-ZONE-v,r,v))
    if got and n==total: np+=1; sums[0]+=L[4]-L[3]; sums[1]+=L[5]-L[4]; sums[2]+=t*1e6; sums[3]+=lead
    if r<show or not clean or st: print("%3d: st %d stage %d clean %d | v %s hint %d word %#x rec %d late %d lead %d | made %d | t %s | cap %#x turns %d prep %d | call %.2f ms"%(r,st,stage,clean,v,hint,word,got,lt,lead if lead<1<<20 else -1,made,list(L),cap,turns,prep,t*1e3),flush=True)
    if st or not clean: print("engine %#x left %#x"%(eng,left)); bad=1; break
    adv=60*(made-3)+42                  # next first long frame, with 5 short ones in between
    if word>=ZONE: v=word-ZONE+adv
    elif v is not None and v<0: v+=adv
    else: v=None
    if v is not None and v>=LAP-SCR: v-=LAP
T=time.time()-T; k=max(np,1)
print("ctl %#x: %d calls in %.3f s, recorded %.1f %% of the time | per full piece: rec %d us, then drain %d, call %d us, least lead %d | late %d missed %d searches %d"%(ctl,r+1,T,rec/20.6e6/T*100,sums[0]/k,sums[1]/k,sums[2]/k,sums[3]/k,late,miss,scans)); sys.exit(3*bad)
