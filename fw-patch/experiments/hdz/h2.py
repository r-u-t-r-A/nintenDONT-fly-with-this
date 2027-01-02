# h2.py OUTDIR MHZ: one channel, several receive gains, 40 MS/s and about 27 and 25
import sys; exec(open('./h1.py').read().split('log=[]')[0])
f=int(sys.argv[2]); log=[]
g=io(0x716,struct.pack('<I',F.KEY),F.GAIN_REP.size); init=list(F.GAIN_REP.unpack(g[:F.GAIN_REP.size])[2]); print('init gains',init)
print('tune',tune(f),'quiet',quiet(1)[1])
try:
    for c in (0,1):
        for down in range(0,10):
            G=init[:]
            for _ in range(down):                       # LNA2 first, then mixer, then LNA1
                for k in (1,2,0):
                    if G[7*c+k]>0: G[7*c+k]-=1; break
            r=cap('g%d-c%d'%(down,c),core=c,gains=bytes(G))
            if r: r['gains']=G; log.append(r)
finally: quiet(0); json.dump(log,open(out+'/log.json','w'))
