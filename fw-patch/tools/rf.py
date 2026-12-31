import socket,struct,sys,time,math
sys.path.insert(0, sys.path[0]+'/../../tools')
import fpv_ioctl as F
nl,idx=F.Nl(),socket.if_nametoindex('wlp1s0')
def io(c,d,n): return F.vendor_parse(nl.req(103,F.vendor_body(idx,c,d,n)))
for f in (5877,5800,5660,5877):
    r=io(0x718,struct.pack('<IHH',F.KEY,f,0),36); st=struct.unpack_from('<I',r,4)[0]; o=[]
    for core in (0,1):
        F.cmd_capture(io,count=4000,core=core,flags=F.F_HASH|F.F_GAIN_INIT); w=F.cmd_read(io,0,4000,True)
        v=struct.unpack('<%dh'%(len(w)//2),w); o.append(math.sqrt(sum(x*x for x in v)/len(v)*2))
    print('%d MHz tune status %d rms core0 %.0f core1 %.0f'%(f,st,*o),flush=True)
io(0x718,struct.pack('<IHH',F.KEY,0,0),36)
