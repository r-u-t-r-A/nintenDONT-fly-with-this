import numpy as np, gzip, sys
from PIL import Image
b=np.frombuffer(open(sys.argv[1],"rb").read(),np.uint8); R=8+360*240; n=len(b)//R; b=b[:n*R].reshape(n,R); t=b[:,:8].copy().view('<f8').ravel(); v=b[:,8:].reshape(n,240,360).astype(np.int16)
d=np.abs(np.diff(v,axis=0)).mean(2)>0        # row changed at all = new video
ages=[]
for y in range(240):
    k=np.flatnonzero(d[:,y]); ages+=list(np.diff(t[1:][k]))
a=np.array(ages); print('%d pictures, %.1f/s; time between renewals of a row, ms: mean %.0f p50 %.0f p90 %.0f p99 %.0f max %.0f; new rows per picture %.0f %%'%(n,(n-1)/(t[-1]-t[0])*1e3,a.mean(),*np.percentile(a,[50,90,99]),a.max(),d.mean()*100))
m=np.abs(v[6:]-v[:-6]).mean((1,2)); k=int(m.argmax())+3; print('most motion at',k,m.max())
Image.fromarray(np.vstack([np.hstack([v[min(n-1,k+i+3*j)] for i in range(3)]) for j in range(2)]).astype(np.uint8)).save(sys.argv[2])
Image.fromarray((d[60:180].T*255).astype(np.uint8)).resize((960,480),0).save(sys.argv[3])
