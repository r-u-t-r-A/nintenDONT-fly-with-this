import sys,json,os,re; A=sys.argv[:]; sys.argv=['x',A[1]]; src=open('evm2.py').read().split("if __name__")[0]
src=src.replace("    ref=Y[0,J(PIL)].copy()","    global DBG; DBG=(Y.copy(),a,cfo,dd)\n    ref=Y[0,J(PIL)].copy()"); exec(src)
def ppm():
    Y=DBG[0]; P=Y[:,J(PIL)]; d=(P[1:]*np.conj(P[:-1])).sum(0); k=np.arange(24)
    th=np.unwrap(np.angle(d)); s=np.polyfit(PIL,th,1,w=np.sqrt(abs(d)))[0]; return -s*N/(2*np.pi)/T*1e6
def best(x,fs,off):
    q=None; p=0
    for _ in range(4):
        q=run(x,fs,off); e=ppm(); p+=e
        if abs(e)<3: break
        fs*=1+e*1e-6
    if q: q.update(fs=fs,ppm=p)
    return q
if __name__=='__main__':
    res={}
    for r in json.load(open(A[1]+'/log.json')):
        if not re.search(os.getenv('PICK',''),r['name']): continue
        L=r['limit']; fs=40e6 if not L else 40e6*r['ratio']*32/L
        x,_=load(A[1]+'/'+r['name']+'.u32')
        try: q=best(x,fs,r['off']*1e6)
        except Exception as e: print(r['name'],'ERR',repr(e)); continue
        if q: res.setdefault((r['off'],L,r['core']),[]).append(q)
    print('off  L ant  MS/s   ppm  coh  syms | EVM dB all | -444..-420 ..-380 ..-300 | middle | 300.. 380.. 420..444')
    for (o,L,c),v in res.items():
        m=lambda f:np.median([f(q) for q in v],0); p=m(lambda q:np.array(q['parts']))
        print('%3g %3d %d  %6.3f %5.0f %.2f %3d | %6.1f (%s) |'%(o,L,c,m(lambda q:q['fs'])/1e6,m(lambda q:q['ppm']),m(lambda q:q['coh']),m(lambda q:q['pic']),m(lambda q:q['evm']),' '.join('%.1f'%q['evm'] for q in v)),' '.join('%6.1f'%z for z in p))
