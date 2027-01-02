import sys; a=sys.argv[:]; s=open('long2.py').read().split("print('samples'")[0]; exec(s)
T0=1056*23.5748/27; n=int(float(a[4])*T0)+70; R=[]
for i,(w,t) in enumerate(ev):
    e=ev[i+1][0] if i+1<len(ev) else end
    for p in range(w+20,e-20-n,n):
        q=best(x[p:p+n],23.5748e6,0)
        if q and q['pic']>=.8*q['syms']: R.append((q['evm'],q['parts'][0],q['parts'][3],q['parts'][-1],q['coh'],q['pic']))
R=np.array(R); print('%-4s %-6s chunks %2d of %s symbols: EVM median %.1f best %.1f worst %.1f | edges %.1f / %.1f middle %.1f | coh %.4f | symbols %d'%(a[1][-2:],a[3],len(R),a[4],np.median(R[:,0]),R[:,0].min(),R[:,0].max(),np.median(R[:,1]),np.median(R[:,3]),np.median(R[:,2]),np.median(R[:,4]),R[:,5].sum()))
