# dec32.py FILE.bin FILE.txt: is every segment of an op 15 stream intact, and does its restart time fit the TV line grid?
import numpy as np,sys,ast
ev,end=ast.literal_eval(open(sys.argv[2]).read()); f=np.fromfile(sys.argv[1],'<i2').reshape(-1,64)[2:,:60].reshape(-1,30,2).astype(float)
x=(f[...,0]+1j*f[...,1]).reshape(-1)[:end]; x=x-x.mean(); fs=20.25
print('words',len(x),'level median %.0f'%np.median(abs(x)),'frames nearly empty',int((abs(x[:end//30*30].reshape(-1,30)).mean(1)<5).sum()))
y=np.angle(x[1:]*x[:-1].conj())*fs/2/np.pi; z=np.convolve(y,np.ones(24)/24,'same'); lo,md=np.percentile(z,[2,50]); th=lo+.4*(md-lo); P=63.5556
print('freq 2%% %.2f median %.2f 98%% %.2f'%(lo,md,np.percentile(z,98)))
G=[]
for i,(w,t) in enumerate(ev):
    e=ev[i+1][0] if i+1<len(ev) else end; s=z[w:e]<th; q=np.diff(s.astype(int)); G.append((i,w,e-w,t,np.array([a for a in np.flatnonzero(q==1) if 80<(np.argmin(s[a+1:a+500]) if a+500<len(s) else 0)<115])))
def score(fs):
    t=np.concatenate([g/fs+u for _,_,_,u,g in G]); c=np.exp(2j*np.pi*t/P); return abs(c.mean()),np.angle(c.mean())*P/2/np.pi
R=np.arange(19.9,20.45,.002); fs=R[np.argmax([score(r)[0] for r in R])]; m,o=score(fs); print('sample rate %.3f, coherence %.4f'%(fs,m))
for i,w,n,t,g in G:
    q=(g/fs+t-o+P/2)%P-P/2; k=q[abs(q)<4]; print('seg %2d len %5d at %5d us  syncs %2d of %4.1f, within 4 us of the grid %2d  offset %s'%(i,n,t,len(g),n/fs/P,len(k),'%+.2f us spread %.2f'%(np.median(k),k.std()) if len(k) else '-'))
