import numpy as np,sys,glob,re
def load(p):
    w=np.fromfile(p,'<u4'); i=(w&0xfff).astype(int); q=(w>>16&0xfff).astype(int)
    i-=(i>2047)*4096; q-=(q>2047)*4096
    return i+1j*q,w
def psd(x,n=256):
    k=len(x)//n*2-1; win=np.hanning(n); P=np.zeros(n)
    for j in range(k): P+=abs(np.fft.fft(x[j*n//2:j*n//2+n]*win))**2
    return np.fft.fftshift(P)/k/(win**2).sum()
for p in sorted(glob.glob(sys.argv[1]+'/scan-*.u32')):
    x,w=load(p); P=10*np.log10(psd(x,40)+1e-9)
    print(p.split('/')[-1][5:-4],'rms %.0f'%np.sqrt((abs(x)**2).mean()),'clip %.2f%%'%(100*np.mean((abs(x.real)>2000)|(abs(x.imag)>2000))),' '.join('%2.0f'%v for v in P))
print('MHz per bin 1, centre bin 20')
for p in sorted(glob.glob(sys.argv[1]+'/rate-*.u32'),key=lambda s:int(re.search('L(\d+)',s)[1])):
    L=int(re.search('L(\d+)',p)[1]); fs=40 if L==0 else 40*1.50256*32/L if L/32>1.50256 else 40
    x,w=load(p); P=10*np.log10(psd(x,512)+1e-9); f=(np.arange(512)-256)*fs/512
    m=np.median(P[(abs(f)>2)&(abs(f)<7)]); g=lambda a:np.median(P[abs(abs(f)-a)<.25])-m if a<fs/2-.2 else float('nan')
    print('L%d fs %.2f rms %.0f'%(L,fs,np.sqrt((abs(x)**2).mean())),' '.join('%g:%.1f'%(a,g(a)) for a in (8,9,10,11,11.5,11.75,12,12.5,13,14,15,16,18,19)), 'hibits ok',bool(np.all(((w>>12&0xf)==((w>>11&1)*15))|((w>>12&0xf)==0))))
