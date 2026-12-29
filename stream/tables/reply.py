#!/usr/bin/env python3
# Labels: [M] measured, [G] a guess (explained in docs/RESEARCH.md of AVATAR-SBC-VRX).
"""Reads the VTX's first (BPSK) answer: goggles ID and VTX ID. Offline. Nothing about any ID is built in.
usage: reply.py [-m VIDEO_OFFSET_MHZ] [-n words_per_shot] [-c cut_words] [-1] [-j procs] capture.u64 ...     (-1: first antenna only; -c: use only the first N words of a shot)
decode(x, off): x = (antennas, samples) at 20 MS/s, off = video centre minus tuning in Hz -> list of dict(vtx, goggles, quality, ...)
The C++ twin is native/avatar/reply.h; both follow the same steps."""
import os,sys,numpy as np
N,CP,L,NC,FS,G=2048,256,2304,1728,22.4e6,16
# 8 carriers either way [G]: more than the usual two.
MAXSHIFT=8                                    # whole carriers searched: +-8 = +-87.5 kHz, plus +-5.5 kHz from the prefix
K=np.r_[-864:0,1:865]
def _lfsr(seed,lags,n):
    a=list(map(int,seed))
    while len(a)<n: a.append(sum(a[-j] for j in lags)%2)
    return np.array(a,np.uint8)
# Three scramblers. Taps and starts were found from recordings of a VTX [M], none is in a document.
P=_lfsr('01011011110',(2,3,10,11),2047);A=_lfsr('11101101110',(9,11),2047);WH=_lfsr('1'*15,(14,15),32767)
# Rate-1/2 code of WiMAX (IEEE 802.16e), squares of 96.
BASE=np.array([[int(v) for v in r.split()] for r in """-1 94 73 -1 -1 -1 -1 -1 55 83 -1 -1 7 0 -1 -1 -1 -1 -1 -1 -1 -1 -1 -1
-1 27 -1 -1 -1 22 79 9 -1 -1 -1 12 -1 0 0 -1 -1 -1 -1 -1 -1 -1 -1 -1
-1 -1 -1 24 22 81 -1 33 -1 -1 -1 0 -1 -1 0 0 -1 -1 -1 -1 -1 -1 -1 -1
61 -1 47 -1 -1 -1 -1 -1 65 25 -1 -1 -1 -1 -1 0 0 -1 -1 -1 -1 -1 -1 -1
-1 -1 39 -1 -1 -1 84 -1 -1 41 72 -1 -1 -1 -1 -1 0 0 -1 -1 -1 -1 -1 -1
-1 -1 -1 -1 46 40 -1 82 -1 -1 -1 79 0 -1 -1 -1 -1 0 0 -1 -1 -1 -1 -1
-1 -1 95 53 -1 -1 -1 -1 -1 14 18 -1 -1 -1 -1 -1 -1 -1 0 0 -1 -1 -1 -1
-1 11 73 -1 -1 -1 2 -1 -1 47 -1 -1 -1 -1 -1 -1 -1 -1 -1 0 0 -1 -1 -1
12 -1 -1 -1 83 24 -1 43 -1 -1 -1 51 -1 -1 -1 -1 -1 -1 -1 -1 0 0 -1 -1
-1 -1 -1 -1 -1 94 -1 59 -1 -1 70 72 -1 -1 -1 -1 -1 -1 -1 -1 -1 0 0 -1
-1 -1 7 65 -1 -1 -1 -1 39 49 -1 -1 -1 -1 -1 -1 -1 -1 -1 -1 -1 -1 0 0
43 -1 -1 -1 -1 66 -1 41 -1 -1 -1 26 7 -1 -1 -1 -1 -1 -1 -1 -1 -1 -1 0""".split('\n')])
z=np.arange(96)
LAYER=[[(j*96+(z+BASE[i,j])%96) for j in range(24) if BASE[i,j]>=0] for i in range(12)]          # per block row: columns of its 96 checks
# The fifth row of squares has its checks turned round [M].
TARGET=[int(i==5) for i in range(12)]
# Order of the bits inside a word, found from recordings of 64QAM [M]; the BPSK blocks use the same.
ORDER=np.load(os.path.dirname(os.path.abspath(__file__))+'/order.npy').astype(int);ORDER=np.r_[ORDER,ORDER+768,ORDER+1536]
# 2593 and 5185 [M]: found by looking which rule leaves no open checks.
U=2593*np.arange(9216)%9216;UROW,UCAR=U//768,767-U%768                                              # coded bit u -> row of the block, carrier (first copy; second copy 768 higher)
U1=5185*np.arange(18432)%18432;UROW1,UCAR1=U1//1536,1535-U1%1536                                     # the same without repetition (8 words a block; seen after the changeover beacons)
def coded(X,copies,u):                           # X: 12x1536 soft values of a block
    return X[UROW[u],UCAR[u]]+X[UROW[u],UCAR[u]+768] if copies==2 else X[UROW1[u],UCAR1[u]]
# .15 [G]: two copies of a bit agree far more often than that.
def copies_of(X): a,b=X[:,:768],X[:,768:];return 2 if (a*b).sum()>.15*abs(a*b).sum() else 1
# pilots: layout 0 = one antenna (own comb per symbol), layout 1 = two antenna ports (rows in pairs)
POS=np.zeros((2,50,192),int);SG=np.zeros((2,50,192));DAT=np.zeros((2,50,1536),int);SCR=np.zeros((2,50,1536))
for l in (0,1):
    # All pilot numbers: see native/avatar/decoder.h.
    for r in range(50):
        p=r//2;c=(8+3*p if l else 8+6*r)%9
        ph=(1903+(1364*(p-1)+3*1364)//3-1364-(p%3==1) if l and r&1 else 1903+682*r//3)+(231 if r>=32 else 0)
        m=K%9==c;POS[l,r]=np.flatnonzero(m);SG[l,r]=2.*P[(ph+np.arange(192))%2047]-1;DAT[l,r]=np.flatnonzero(~m);SCR[l,r]=1-2.*A[(1758+r%32-K[~m])%2047]
# 28/25 resampler
# 96 taps, Kaiser window with 6 [G].
TAPS=96;_x=np.arange(TAPS)-(TAPS//2-1)-np.arange(28)[:,None]/28.;_w=_x/(TAPS/2.);H28=np.sinc(_x)*np.where(abs(_w)<1,np.i0(6*np.sqrt(np.clip(1-_w**2,0,None)))/np.i0(6.),0);H28/=H28.sum(1,keepdims=True)
def resample(x):
    n=len(x)//25*25;m=n//25*28;pad=np.r_[np.zeros(TAPS//2-1),x[:n],np.zeros(TAPS)];num=np.arange(m)*25;i=num//28;W=np.lib.stride_tricks.sliding_window_view(pad,TAPS);o=np.empty(m,complex)
    for p in range(28):
        s=np.flatnonzero(num%28==p);o[s]=W[i[s]]@H28[p]
    return o
# 7 pilots, second order [G].
def smooth7(v):                               # local quadratic fit over 7 pilots, one-sided at the ends
    n=len(v);o=np.empty(n,complex)
    o[3:n-3]=np.convolve(v,np.array([-2,3,6,7,6,3,-2])/21.,'valid')
    for i in (0,1,2,n-3,n-2,n-1):
        lo=0 if i<3 else n-7;q=np.arange(7)-(i-lo);o[i]=np.linalg.pinv(np.vander(q,3).astype(float))[2]@v[lo:lo+7]
    return o
def channel(z,l,r,comb):                      # comb: slice into the 192 pilots -> channel on all carriers, noise power
    p=POS[l,r][comb];v=z[p]*SG[l,r][comb];f=smooth7(v);kp=K[p];return np.interp(K,kp,f.real)+1j*np.interp(K,kp,f.imag),float(np.mean(abs(v-f)**2))*7/4+1e-9
def sync(x):
    """x (antennas, n) at 22.4 MS/s -> spectra Y (symbol, antenna, 2048), symbol numbers, fractional offset, prefix score"""
    m=x.shape[1];slots=(m-N-CP+1)//L*L
    if slots<3*L: return None
    c=(x[:,:m-N]*x[:,N:].conj()).sum(0);e=(abs(x[:,:m-N])**2+abs(x[:,N:])**2).sum(0)/2
    run=lambda v:(lambda s:(s[CP:]-s[:-CP])[:slots].reshape(-1,L).sum(0))(np.r_[0,np.cumsum(v)]);c,e=run(c),run(e);s=abs(c)/np.maximum(e,1e-30);t0=int(s.argmax())
    # .2 [G]: noise alone stays below.
    if s[t0]<.2: return None
    cfo=-np.angle(c[t0])*FS/(2*np.pi*N);x=x*np.exp(-2j*np.pi*cfo*np.arange(m)/FS);Y=[];sym=[];f=np.arange(N)
    for j in range(-1,m//L+1):
        a=t0+j*L;st=max(min(a+CP-G,m-N),0)
        if st<a+G or st+N>a+L: continue
        Y.append(np.fft.fft(x[:,st:st+N])*np.exp(-2j*np.pi*f*(st-a-CP)/N));sym.append(j)
    return (np.array(Y),np.array(sym)-sym[0],cfo,float(s[t0])) if len(Y)>=5 else None
def hypotheses(Y,sym):
    """(score, in-band power, layout, carrier shift, row of the first symbol), best first"""
    H=[]
    for b in range(-MAXSHIFT,MAXSHIFT+1):
        # 40 carriers at each edge.
        Z=Y[:,:,(K+b)%N];pw=float((abs(Z[:,:,:40])**2).sum()+(abs(Z[:,:,-40:])**2).sum())           # band edges: tells +-3 carriers from another row number
        for l in (0,1):
            M=np.empty((len(Y),50))
            for r in range(50):
                v=Z[:,:,POS[l,r]]*SG[l,r];M[:,r]=abs((v[:,:,2:]*v[:,:,:-2].conj()).sum(2)).sum(1)/np.maximum((abs(v)**2).sum((1,2)),1e-30)
            for r0 in range(-int(sym[-1])+4,46):
                rr=r0+sym;ok=(rr>=0)&(rr<50)
                # .15 a symbol: what a wrong row gives.
                if ok.sum()>=5: H.append((float((M[np.flatnonzero(ok),rr[ok]]-.15).sum()),pw,l,b,r0))
    top=max(h[0] for h in H)
    # The best dozen are tried: a wrong one is only found out by the error correction.
    return sorted((h for h in H if h[0]>max(.8*top,1.)),key=lambda h:-h[0]*h[1])[:12]
def symbols(Y,sym,l,b,r0):
    """-> {row of the burst: (order row 0..47, 1536 soft values)}; positive = +1. Handles one stream (layout 0; layout 1 with one silent port) and two streams."""
    rows={r0+int(j):y[:,(K+b)%N].copy() for y,j in zip(Y,sym) if 2<=r0+j<50};R={};two=0
    for r,zz in rows.items():
        p=POS[l,r];o0=int(K[p[0]]&1)            # parity of the first pilot's carrier; combs alternate, but the count skips carrier 0: use the parity itself
        comb=[np.flatnonzero((K[p]&1)==q) for q in (0,1)]
        for z in zz:                             # timing slope
            v=z[p]*SG[l,r];num=sum((v[c][1:]*v[c][:-1].conj()).sum() for c in comb);z*=np.exp(-1j*np.angle(num)/18*K)
        pw=[float(sum(np.median(abs(z[p[c]])**2) for z in zz)) for c in comb];R[r]=(zz,comb,pw)
        if l and min(pw)*4>max(pw): two+=1
    out={};two=two*2>len(rows)
    if not l or not two:
        for r,(zz,comb,pw) in R.items():
            port=int(pw[1]>pw[0]);c=comb[port] if l else np.arange(192);d=DAT[l,r];num=den=0
            for z in zz: h,nv=channel(z,l,r,c);num=num+(h.conj()*z)[d].real*0+(h.conj()*z)[d]/nv;den=den+abs(h[d])**2/nv
            s=num.real*SCR[l,r];k=(r-2)//2;o=r-2
            if l:
                if r&1: s=s*((1 if k%3==1 else -1)*(-1 if port else 1))
                o=2*k+(((5>>(k%3))&1)^port)
            out[o]=(s,abs((num**2/den).sum())/(abs(num)**2/den).sum())
    else:
        for r in R:
            if r&1 or r+1 not in R: continue
            k=(r-2)//2;a=1 if k%3==1 else -1;d=DAT[l,r];g00=g11=0;g01=0;y0=y1=0
            for q in range(len(R[r][0])):
                u=R[r][0][q];v=R[r+1][0][q];h=[channel(u,l,r,R[r][1][i]) for i in (0,1)];g=[channel(v,l,r+1,R[r+1][1][i]) for i in (0,1)]
                nu=(h[0][1]+h[1][1])/2;nv=(g[0][1]+g[1][1])/2;m=[(h[0][0][d],g[0][0].conj()[d]*a),(h[1][0][d],-g[1][0].conj()[d]*a)];uu=u[d]*SCR[l,r];vv=v[d].conj()*SCR[l,r+1]
                g00=g00+abs(m[0][0])**2/nu+abs(m[0][1])**2/nv;g11=g11+abs(m[1][0])**2/nu+abs(m[1][1])**2/nv;g01=g01+m[0][0].conj()*m[1][0]/nu+m[0][1].conj()*m[1][1]/nv
                y0=y0+m[0][0].conj()*uu/nu+m[0][1].conj()*vv/nv;y1=y1+m[1][0].conj()*uu/nu+m[1][1].conj()*vv/nv
            s0=y0-g01/g11*y1;s1=y1-g01.conj()/g00*y0                                               # LLR-weighted, other stream removed
            for port,s in ((0,s0),(1,s1)): out[2*k+(((5>>(k%3))&1)^port)]=(s.real,abs((s**2).sum())/(abs(s)**2).sum())
    return out,two
def ldpc(lam,iters=40):                         # layered min-sum; lam > 0: bit 0 -> (bits, solved)
    t=lam.astype(float).copy();msg=[np.zeros((len(r),96)) for r in LAYER]
    for it in range(iters+1):
        h=t<0
        if not any((np.bitwise_xor.reduce([h[c] for c in r])^bool(g)).any() for r,g in zip(LAYER,TARGET)): return h.astype(np.uint8),it
        if it==iters: return h.astype(np.uint8),-1
        for i,r in enumerate(LAYER):
            q=np.array([t[c] for c in r])-msg[i];a=abs(q);s=np.where(q<0,-1.,1.);S=s.prod(0)*(-1 if TARGET[i] else 1);j=a.argmin(0);m1=a[j,z];a2=a.copy();a2[j,z]=np.inf;m2=a2.min(0)
            v=.8*S*s*np.where(np.arange(len(r))[:,None]==j,m2,m1);msg[i]=v
            for c,w in zip(r,q+v): t[c]=w
def words(X,copies,w,prior=False):
    """word w of a block -> 144 bytes or None"""
    u=slice(w*2304,w*2304+2304);lam=np.zeros(2304);lam[ORDER]=-coded(X,copies,u);mean=np.mean(abs(lam[lam!=0]));lam=np.clip(lam*(4/mean),-12,12)
    wh=WH[(5097+1152*w+np.arange(1152))%32767]
    if prior: lam[480:1152]+=np.where(wh[480:1152],-6.,6.)                                          # guess: nothing but zeros after byte 60. A wrong guess cannot pass parity and both sums
    c,it=ldpc(lam)
    return (np.packbits(c[:1152]^wh).tobytes(),c) if it>=0 else (None,None)
def messages(y):                                 # FF 5A 0F len16 sum8 payload sum16
    i=0
    while i+8<=len(y):
        if y[i:i+3]==b'\xff\x5a\x0f' and sum(y[i:i+5])&255==y[i+5]:
            n=y[i+3]|y[i+4]<<8;e=i+6+n
            if e+2<=len(y) and sum(y[i+6:e])&65535==(y[e]|y[e+1]<<8): yield y[i+6:e];i=e+2;continue
        i+=1
def block(X,g):
    copies=copies_of(X)
    for prior in (False,True):
        y,c=words(X,copies,0,prior)
        if y: break
    if not y or y[7]!=0x5a: return None
    user=int.from_bytes(y[3:7],'big')//32;r=dict(block=g,copies=copies,seq=y[0],prior=prior,user=user,vtx=None);body=y[8:8+user]
    if 8+user>144:
        y1,_=words(X,copies,1)
        if y1: body=(y+y1)[8:min(8+user,288)]
    s=(1-2.*c)[ORDER];obs=-coded(X,copies,slice(0,2304));k=obs!=0;r['agree']=float(np.mean((obs[k]>0)==(s[k]>0)))
    for p in messages(body):
        if len(p)==29 and p[0]==1: r.update(state=p[2],goggles=p[3:7].hex(),vtx=p[7:11].hex(),quality=r['agree'],raw=p.hex())
    return r
def decode(x,off,need=6,info=None):
    """All blocks read from one capture. Those with 'vtx' set carried the ID message."""
    x=np.atleast_2d(x);x=x-x.mean(1,keepdims=True);n=x.shape[1];t=np.exp(-2j*np.pi*((off/20e6*np.arange(n))%1));x=np.array([resample(v*t) for v in x]);x/=np.sqrt(np.maximum((abs(x)**2).mean(1,keepdims=True),1e-12))
    s=sync(x);info={} if info is None else info;info.update(sync=s is not None)
    if s is None: return []
    Y,sym,cfo,cp=s;info.update(cp=cp,hyp=0)
    for sc,pw,l,b,r0 in hypotheses(Y,sym):
        o,two=symbols(Y,sym,l,b,r0);info['hyp']+=1
        if not o: continue
        bp=float(np.median([v[1] for v in o.values()]));info.setdefault('bpsk',bp);info['bpsk']=max(bp,info['bpsk'])
        if bp<.25: continue
        res=[]
        for g in range(4):
            X=np.zeros((12,1536));c=0
            for k in range(12):
                if 12*g+k in o: X[k]=o[12*g+k][0];c+=1
            if c>=need:
                r=block(X,g)
                if r: r.update(layout=l,two=bool(two),rows=c,cfo=cfo+b*FS/N,r0=r0,hyp=info['hyp']);res.append(r)
        if res: return res
    return []
def load(f,words_=None):
    from pathlib import Path
    W=words_ or (32768 if Path(f).name.startswith('full_') else 16384);w=np.fromfile(f,'<u8');w=w[:len(w)//W*W].reshape(-1,W)[:,:W-64]
    g=lambda l:((((w>>np.uint64(l))&np.uint64(4095)).astype(np.int32)^2048)-2048).astype(np.float32);return np.stack([g(0)+1j*g(12),g(44)+1j*g(32)],1)
def _one(a):
    f,i,x,off=a;q={};return f,i,decode(x,off,info=q),q
if __name__=='__main__':
    import getopt;from collections import Counter;from concurrent.futures import ProcessPoolExecutor
    o,fs=getopt.getopt(sys.argv[1:],'m:n:c:1j:');o=dict(o);off=float(o.get('-m',9))*1e6
    with ProcessPoolExecutor(int(o.get('-j',4))) as ex:
        for f in fs:
            d=load(f,int(o['-n']) if '-n' in o else None);d=d[:,:,:int(o['-c'])] if '-c' in o else d;d=d[:,:1] if '-1' in o else d;C=Counter();bl=Counter();ids=Counter();tag=os.path.basename(f)
            for f_,i,R,q in ex.map(_one,((tag,i,d[i],off) for i in range(len(d)))):
                C['sync']+=q['sync'];C['bpsk']+=q.get('bpsk',0)>.5;C['read']+=bool(R);C['id']+=any(r['vtx'] for r in R)
                for r in R:
                    if r['vtx']: ids[r['goggles'],r['vtx'],r['state']]+=1;print(f"{tag} {i} vtx {r['vtx']} goggles {r['goggles']} quality {r['quality']:.3f} state {r['state']} block {r['block']} rows {r['rows']} prior {int(r['prior'])} layout {r['layout']} copies {r['copies']} cfo {r['cfo']/1e3:.1f}",flush=True)
            print('#',tag,'shots',len(d),dict(C),dict(ids),flush=True)
