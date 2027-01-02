# h3.py OUTDIR MHZ: HDZero at a gain that does not clip; rates from 40 down to 22.9 MS/s, both antennas, three captures each; also tuned 1.5 and 3 MHz beside
import sys; exec(open('./h1.py').read().split('log=[]')[0])
f0=int(sys.argv[2]); log=[]; G=bytes([5,0,4,1,6,0,0,5,0,3,1,6,0,0])
try:
    for off in (0,-3):
        print('tune',f0+off,tune(f0+off),'quiet',quiet(1)[1])
        for L in (0,60,68,70,72,74,76,78,80,84):
            for c in (0,1):
                for k in range(3):
                    r=cap('o%d-L%d-c%d-%d'%(off,L,c,k),4 if L else 0,L,core=c,gains=G)
                    if r: r['off']=off; log.append(r)
        quiet(0)
finally: json.dump(log,open(out+'/log.json','w'))
