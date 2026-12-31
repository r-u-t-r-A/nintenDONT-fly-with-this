"""synthetic: real row times and heights, a real picture moved by a known camera path, noise, fixed writing. And rec.bin turned to rows."""
import numpy as np, sys
S=sys.argv[1]; W=720; dt=np.dtype([('t','<f8'),('y','<i4'),('p','u1',(W,3))]); r=np.fromfile(S+'/rows.bin',dt); r=r[np.argsort(r['t'],kind='stable')]
img=np.zeros((480,W,3),np.float32)
for y in range(480):
    k=np.flatnonzero(r['y']==y)[:9]; img[y]=np.median(r['p'][k],0) if len(k) else img[y-1]
np.save(S+'/base.npy',img); big=np.pad(img,((240,240),(360,360),(0,0)),mode='symmetric').astype(np.float32)
rng=np.random.default_rng(1); m=r[:36000].copy(); t=(m['t']-m['t'][0])*1e-6
osd=np.zeros((480,W),bool); 
for (y0,x0) in ((60,40),(400,40),(400,300),(420,600),(230,340)): osd[y0:y0+24,x0:x0+8]=1; osd[y0:y0+24,x0+24:x0+32]=1; osd[y0:y0+4,x0:x0+32]=1
for i in range(len(m)):
    s=t[i]; y=int(m['y'][i]); amp=min(1,s/1.0)
    dx=amp*(140*np.sin(2*np.pi*.6*s)+40*np.sin(2*np.pi*1.7*s+1)+3*np.sin(2*np.pi*9*s)); dy=amp*(60*np.sin(2*np.pi*.5*s+2)+16*np.sin(2*np.pi*1.9*s)); ro=amp*.10*np.sin(2*np.pi*.8*s)
    x=np.arange(W)-360.; yy=(y-240.)
    u=360+360+x+ro*yy*1.5-dx; v=240+240+yy-ro*x/1.5-dy
    u=np.clip(u,0,big.shape[1]-2); v=np.clip(v,0,big.shape[0]-2); a=u.astype(int); b=v.astype(int); fu=(u-a)[:,None]; fv=(v-b)[:,None]
    q=(big[b,a]*(1-fu)+big[b,a+1]*fu)*(1-fv)+(big[b+1,a]*(1-fu)+big[b+1,a+1]*fu)*fv+rng.normal(0,4,(W,1))
    q[osd[y]]=235; m['p'][i]=np.clip(q,0,255)
m.tofile(S+'/syn.bin')
b=np.fromfile(S+'/rec.bin.gz',np.uint8); R=8+360*240; n=len(b)//R; v=b[:n*R].reshape(n,R)[:,8:].reshape(n,240,360); o=[]
for k in range(1,n):
    ch=np.flatnonzero((v[k]!=v[k-1]).any(1)); e=np.zeros(len(ch),dt); e['t']=k*16683.+ch*63.556; e['y']=2*ch; e['p']=np.repeat(v[k][ch],2,1)[:,:,None]; o.append(e)
np.concatenate(o).tofile(S+'/mov.bin')
