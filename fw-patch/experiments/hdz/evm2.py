import numpy as np,json,sys,re
sys.argv0=sys.argv; d=sys.argv[1]
exec(open('an.py').read().split('def psd')[0])
t=open('../../../../kepyur/native/dsp/hdz/tables.cpp').read()
def arr(name):
    m=re.search(r'\b'+name+r'\b[^=;]*=\s*\{(.*?)\};',t,re.S); return np.array([int(v) for v in re.findall(r'-?\d+',m[1])])
PIL,SG=arr('PILOTS'),arr('PILOT_SIGNS'); DC=arr('DATA_CELL').reshape(4,1024)
N,T=1024,1056; SP=27e6/N; COMB=np.arange(-444,445,8); J=lambda k:k+513
def resample(x,fs,f0):
    n=np.arange(len(x)); x=x*np.exp(-2j*np.pi*f0/fs*n); M=32; L=int((len(x)-2*M)*27e6/fs); p=M+np.arange(L)*fs/27e6
    i=np.floor(p).astype(int); fr=p-i; k=np.arange(-M+1,M+1); fc=min(1.0,27.2e6/fs); u=k[None]-fr[:,None]
    h=fc*np.sinc(fc*u)*np.kaiser(2*M+1,7)[0:1]*0+fc*np.sinc(fc*u)*np.i0(7*np.sqrt(np.clip(1-(u/M)**2,0,1)))/np.i0(7)
    return (x[i[:,None]+k[None]]*h).sum(1)
REFINE=0
def run(x,fs,off):
    x=x-x.mean()
    y=resample(x,fs,-off)          # signal expected at -off from tuned centre
    c=y[N:]*np.conj(y[:-N]); S=(len(c)-T)//T
    cs=np.array([sum(c[a+s*T:a+s*T+32].sum() for s in range(S)) for a in range(T)]); a=int(abs(cs).argmax()); cfo=np.angle(cs[a])/(2*np.pi)*SP
    y=y*np.exp(-2j*np.pi*cfo/27e6*np.arange(len(y)))
    S=(len(y)-a)//T; Y=np.array([np.fft.fftshift(np.fft.fft(y[a+s*T+24:a+s*T+24+N])) for s in range(S)])*np.exp(2j*np.pi*(np.arange(N)-512)*8/N)
    best=(0,0)
    for dd in range(-60,61):
        q=(Y[1:,J(PIL)+dd]*np.conj(Y[:-1,J(PIL)+dd])); v=abs(q.sum(1)).sum()/abs(q).sum()*np.median(abs(q)); best=max(best,(v,dd))
    dd=best[1]
    for _ in range(3):
        q=(Y[1:,J(PIL)+dd]*np.conj(Y[:-1,J(PIL)+dd])).sum(); st=np.angle(q*np.exp(-2j*np.pi*(dd+1)*T/N))/(2*np.pi)*27e6/T
        y=y*np.exp(-2j*np.pi*st/27e6*np.arange(len(y))); cfo+=st
        Y=np.array([np.fft.fftshift(np.fft.fft(y[a+s*T+24:a+s*T+24+N])) for s in range(S)])*np.exp(2j*np.pi*(np.arange(N)-512)*8/N)
    coh=abs((Y[1:,J(PIL)+dd]*np.conj(Y[:-1,J(PIL)+dd])).sum())/abs(Y[1:,J(PIL)+dd]*np.conj(Y[:-1,J(PIL)+dd])).sum()
    Y=np.roll(Y,-dd,1)
    ref=Y[0,J(PIL)].copy()
    for s in range(S):             # common phase and slope from the continual pilots
        for _ in range(2):
            z=Y[s,J(PIL)]*np.conj(ref); ph=np.angle(z.sum()); e=np.angle(z*np.exp(-1j*ph)); w=abs(z); A=np.stack([np.ones(24),PIL],1)
            co=np.linalg.lstsq(A*w[:,None],e*w,rcond=None)[0]; Y[s]*=np.exp(-1j*(ph+co[0]+co[1]*(np.arange(N)-513)))
        ref+=Y[s,J(PIL)]
    pw=np.array([[np.median(abs(Y[s,J(COMB[b::4])])**2) for b in range(4)] for s in range(S)])
    sc=[sum(pw[s,(s*g+r)%4] for s in range(S)) for g in (1,3) for r in range(4)]; m=int(np.argmax(sc)); g,r=(1,3)[m//4],m%4
    h2=np.zeros(112,complex); n2=np.zeros(112)
    for s in range(S):
        b=(s*g+r)%4; h2[b::4]+=Y[s,J(COMB[b::4])]**2; n2[b::4]+=1
    h=np.sqrt(h2/np.maximum(n2,1))
    for i in range(1,112):
        if (h[i]*np.conj(h[i-1])).real<0: h[i]=-h[i]
    K=np.arange(-444,445); H=np.interp(K,COMB,abs(h))*np.exp(1j*np.interp(K,COMB,np.unwrap(np.angle(h)))); E=Y[:,J(K)]/H
    ph=[(s*g+r)%4 for s in range(S)]; ok=DC[:,J(K)]; allc=ok.all(0)&(abs(K)>20)
    E=E[:,:]; out={}; lo,hi=K<0,K>0
    Z=E[:,allc]; KK=K[allc]; Z=Z/np.sqrt((abs(Z)**2).mean())
    # residual per-carrier gain, decision directed
    f=lambda v:np.sign(v)*np.where(abs(v)>.67*1.0,.894*1.0607,.447*1.0607)
    good=[]
    for s in range(S):
        inner=np.mean((abs(Z[s].real)<.67)&(abs(Z[s].imag)<.67)); good.append(inner>.1)
    good=np.array(good); Z=Z[good]; 
    if not len(Z): return None
    for lv in [None]:
        sl=lambda v,a:np.sign(v)*np.where(abs(v)>1.5*a,2*a,a)
        a=.4472
        bestm=None
        for sc_ in np.arange(.8,1.25,.01):
            er=abs(Z*sc_-sl((Z*sc_).real,a)-1j*sl((Z*sc_).imag,a))**2
            if bestm is None or er.mean()<bestm[0]: bestm=(er.mean(),er)
        er=bestm[1]
    per=er.mean(0); edges=[(-445,-420),(-420,-380),(-380,-300),(-300,300),(300,380),(380,420),(420,445)]
    return dict(coh=coh,sc=np.round(np.array(sc)/max(sc),2).tolist(),syms=S,pic=int(good.sum()),shift=dd,cfo=cfo,evm=10*np.log10(er.mean()),parts=[10*np.log10(per[(KK>=l)&(KK<u)].mean()) for l,u in edges],H=[20*np.log10(abs(H[(K>=l)&(K<u)]).mean()/abs(H[(abs(K)<300)]).mean()) for l,u in edges])
if __name__=='__main__':
    import os; pick=os.getenv('PICK','')
    print('EVM dB: all | carriers -444..-420 ..-380 ..-300 | middle | 300.. 380.. 420..444 | channel level at the same places')
    for r in json.load(open(d+'/log.json')):
        if not re.search(pick,r['name']): continue
        L=r['limit']; R=(1.50256 if 'ratio' not in r or not r['ratio'] else r['ratio'])
        R0=1.5025; fs=40e6 if L==0 else 40e6*(r['ratio'])*32/L
        x,_=load(d+'/'+r['name']+'.u32')
        try: q=run(x,fs,r['off']*1e6)
        except Exception as e: print(r['name'],'ERR',e); continue
        if q: print('coh %.2f'%q['coh'],q['sc'],'%-16s %.2f MS/s n%d/%d sh%d cfo%6.0f  EVM %5.1f |'%(r['name'],fs/1e6,q['pic'],q['syms'],q['shift'],q['cfo'],q['evm']),' '.join('%5.1f'%v for v in q['parts']),'|',' '.join('%5.1f'%v for v in q['H']))
        else: print(r['name'],'no picture symbols')
