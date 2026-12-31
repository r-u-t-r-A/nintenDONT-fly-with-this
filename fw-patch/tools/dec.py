import numpy as np,sys
d=np.frombuffer(open(sys.argv[1],'rb').read(),'<i2').reshape(-1,128)  # 256-byte frames
f=np.concatenate([d[:,20:126],d[:,0:14]],1)  # body 53 words, tail 7
f=f.reshape(-1,60,2).astype(float); f=f[2:-1]  # first two and last are short
f[:,53]=(f[:,52]+f[:,54])/2
x=(f[...,0]+1j*f[...,1]).reshape(-1); lead=int(sys.argv[2]) if len(sys.argv)>2 else 0
x=x[128:128+14300]; fs=float(sys.argv[3]) if len(sys.argv)>3 else 20.25e6
print('level',np.abs(x).std().round(1),np.abs(x).mean().round(1))
y=np.angle(x[1:]*x[:-1].conj())*fs/2/np.pi/1e6
k=np.ones(20)/20; z=np.convolve(y,k,'same'); print('freq MHz: 2%% %.2f median %.2f 98%% %.2f'%tuple(np.percentile(z,[2,50,98])))
lo=np.percentile(z,1); th=lo+.35*(np.median(z)-lo) if np.median(z)>lo else lo
s=z<th; e=np.flatnonzero(np.diff(s.astype(int))==1); w=[(a,np.argmin(s[a+1:a+400])) for a in e]
p=[a for a,l in w if 60<l<130]; print('sync-like pulses',len(p),'spacing us',np.round(np.diff(p)/fs*1e6,2)[:14])
c=np.correlate(z-z.mean(),z-z.mean(),'full')[len(z)-1:]; L=int(fs*55e-6); H=int(fs*72e-6); q=L+np.argmax(c[L:H]); print('line period %.2f us, correlation %.2f'%(q/fs*1e6,c[q]/c[0]))
