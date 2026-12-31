# lost.py FILE: what the pieces looked like that the line lock turned down (FILE from SWRX_DUMPLOST=FILE)
import sys, numpy as np
b=open(sys.argv[1],'rb').read(); o=0; P=63.5556
while o+48<=len(b):
    t,T0,p,fs,n,at=np.frombuffer(b,'<f8',6,o); n=int(n); x=np.frombuffer(b,'<c8',n,o+48); o+=48+8*n
    y=np.angle(x[1:]*x[:-1].conj())*fs/2/np.pi; z=np.convolve(y,np.ones(24)/24,'same'); lo,md,hi=np.percentile(z,[2,50,98]); s=z<lo+.4*(md-lo); e=np.flatnonzero(np.diff(s.astype(int))==1)
    g=np.array([a for a in e if 80<np.argmin(s[a+1:a+500])<115]); u=(g/fs+t-T0+p/2)%p-p/2 if len(g) else np.array([])
    print('t %.0f slot %d n %5d  size %4.0f  freq %.2f %.2f %.2f  syncs %2d of %4.1f  against the lock: %s'%(t,at//1327104,n,abs(x).mean(),lo,md,hi,len(g),n/fs/P,np.round(u[:6],1)))
