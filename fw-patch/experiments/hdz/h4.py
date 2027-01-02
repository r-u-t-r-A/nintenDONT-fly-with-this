# h4.py OUTDIR TAG GAIN4: three short captures at the stream's rate and three at 40 MS/s, same gain, antenna 1
import sys; exec(open('./h1.py').read().split('log=[]')[0])
log=[]; tag=sys.argv[2]; G=bytes([5,0,3,1,int(sys.argv[3]),0,0]*2); tune(5658); quiet(1)
try:
    for k in range(3):
        for L in (80,0):
            r=cap('%s-L%d-%d'%(tag,L,k),4 if L else 0,L,core=1,gains=G)
            if r: r['off']=0; log.append(r)
finally: quiet(0); json.dump(log,open(out+'/log.json','w'))
