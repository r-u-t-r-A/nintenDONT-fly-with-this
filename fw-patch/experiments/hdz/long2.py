import sys,ast; LF=sys.argv[1]; F0=float(sys.argv[2]); MODE=sys.argv[3]; sys.argv=['x','q1']; exec(open('evm3.py').read().split("if __name__=='__main__'")[0])
ev,end=ast.literal_eval(open(LF+'.txt').read()); f=np.fromfile(LF+'.bin','<i2').reshape(-1,64)[2:,:60].reshape(-1,30,2).astype(float)
z=f[...,0]+1j*f[...,1]; mid=np.zeros(len(z),complex); mid[1:]=(z[:-1,-1]+z[1:,1])/2
mode=MODE
if mode=='interp': z[:,0]=mid
else:
    q=f[:,0,1].astype(int)&0xffff; neg=(q>>12)==15; lo=q&0xff; c=np.stack([np.where(neg,-2048+256*k+lo,256*k+lo) for k in range(8)],1)
    if mode=='exact': Q=np.where(neg,lo-256,lo)
    else: Q=np.take_along_axis(c,abs(c-mid.imag[:,None]).argmin(1)[:,None],1)[:,0]
    z[:,0]=f[:,0,0]+1j*Q
    ot=f[:,1:,1]; print('mode',mode,'| other samples with |Q|>=256: %.2f %%'%(100*np.mean((ot<-256)|(ot>255))))

x=z.reshape(-1)[:end]
print('samples',len(x),'rms %.0f'%x.std(),'peak %.0f'%abs(x).max()); tot=0; bad=0
for i,(w,t) in enumerate(ev):
    e=ev[i+1][0] if i+1<len(ev) else end; n=e-w
    if n<5000: print('seg %2d at %6d us: %5d samples, too short to use'%(i,t,n)); continue
    q=best(x[w+20:e-20],F0,0); tot+=q['pic']
    print('seg %2d at %6d us: %6d samples  %.4f MS/s coh %.3f  symbols %3d of %3d with picture  EVM %.1f dB  edges %.1f / %.1f'%(i,t,n,q['fs']/1e6,q['coh'],q['pic'],q['syms'],q['evm'],q['parts'][0],q['parts'][-1]))
print('picture symbols demodulated',tot)
