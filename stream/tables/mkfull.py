"""Full bursts incl. start signal -> ONE VHT80 frame each, MCS from env (2, 3 or 4). mkpkt.py IN.cf32 OUT.npz FIRST COUNT OFFSET_MHZ LEVEL"""
import numpy as np,sys,os
from vht import *; from vhtpil import pilots; from towords import resample
# Symbols and bytes that fill 4.0 to 5.3 ms. 65000 is near the most the format allows; 65440 made the sender hang [M]. -5: the packet begins 5 us before
# the burst, for its first symbol, which cannot be shaped.
MCS=int(os.environ.get('MCS','2')); NS,NB={2:(1482,65000),3:(1111,64980),4:(741,65000)}[MCS]; T1=-5.0; DT=0.   # burst = 0 is the start signal's start
PRE=4096; BL=115200+PRE; PAD=12   # samples at 22.4 MS/s; PAD makes the length a multiple of 28
# Head of a data frame to everybody (ff...). The two addresses are the example address of devourer's programs.
HD=bytes([0x40,0,0,0]+[255]*6+[0x57,0x42,0x75,5,0xd6,0]*2+[0x80,0]); N,G,Y=256,32,288; NBP,ND={2:(2,351),3:(4,468),4:(4,702)}[MCS]; NC=234*NBP; H=NBP//2; SC={2:2,4:10}[NBP]**.5; LEV[1]=np.array([-1,1]); RATE[2]=(2,351); LV=LEV[H]; PU=PUN[{2:(3,4),3:(1,2),4:(3,4)}[MCS]]
# VHT80 turns three quarters of the band by 180 degrees [802.11ac].
START=(T1,); GAM=lambda c:np.where(np.asarray(c)<-64,1.,-1.); GC=GAM(CAR); GP=GAM(PIL); FR=perm(NBP); PUNC=np.flatnonzero(np.resize(np.array(PU,bool),2*ND)); assert len(PUNC)==NC
def enc(x): c=conv(x); return points(c[np.resize(np.array(PU,bool),len(c))],NBP)/SC
def frame(x):   # x: NS*702 scrambled bits -> frame bytes
    u=x^scr(71,len(x)); b=np.packbits(u[48:48+8*NB],bitorder='little').tobytes(); return HD+b[24:]
def onair(fr): u=np.concatenate([np.zeros(48,np.uint8),bits(fr),np.zeros(NS*ND,np.uint8)])[:NS*ND]; return enc(u^scr(71,NS*ND))
def wave(pts,first=0):
    F=np.zeros((len(pts),N),complex); F[:,CAR%N]=pts*GC; F[:,np.array(PIL)%N]=pilots(range(first,first+len(pts)))*GP; s=np.fft.ifft(F,axis=1)*N**.5; return np.concatenate([s[:,-G:],s],1).reshape(-1)
class Solver:
    def __init__(s,O):
        M=np.zeros((NC,ND+6),np.uint8)              # coded place j of a symbol = M * (6 bits before, 702 bits)
        for d in range(ND+6): e=np.zeros(ND+6,np.uint8); e[d]=1; c=conv(e)[12:]; M[:,d]=c[PUNC][FR]
        s.M=M; dist=abs(CAR*.3125-O); o=[]
        # 10.2 and 11.5 MHz [G]: first the bits of the carriers under the video, then those just beside it.
        for lim in (10.2,11.5):
            c=[k for k in np.argsort(dist,kind='stable') if dist[k]<lim]; o+=([4*k+b for b in(0,2) for k in c]+[4*k+b for b in(1,3) for k in c] if NBP==4 else [2*k+b for b in(0,1) for k in c])
        o+=[NBP*k+b for k in np.argsort(dist,kind='stable') for b in range(NBP)]; seen=set(); o=[x for x in o if not(x in seen or seen.add(x))]
        rows=[int(''.join(map(str,M[j,6:])),2) for j in o]; piv={}; sel=[]
        for j,v in zip(o,rows):
            c=1<<len(sel)
            while v:
                h=v.bit_length()
                if h in piv: v^=piv[h][0]; c^=piv[h][1]
                else: piv[h]=(v,c); sel.append(j); break
        x={}
        for h in sorted(piv):
            v,c=piv[h]; v^=1<<(h-1)
            while v: l=v.bit_length(); v^=1<<(l-1); c^=x.get(l,0)
            x[h]=c
        s.sel=np.array(sel); s.S=np.zeros((ND,len(sel)),np.float32)
        for h,c in x.items(): s.S[ND-h]=[(c>>k)&1 for k in range(len(sel))]
        s.near=np.flatnonzero(dist<10.2); nw=set(sel); s.miss=sum(NBP*k+b not in nw for k in s.near for b in range(NBP))
    def __call__(s,want,past,rng):   # want (c,936) bits, past (c,6)
        r=rng.integers(0,2,(len(want),ND),dtype=np.uint8); z=np.concatenate([past,r],1); have=(z.astype(np.float32)@s.M.T.astype(np.float32)).astype(int)&1
        e=((have^want)&1)[:,s.sel]; return r^((e.astype(np.float32)@s.S.T).astype(int)&1).astype(np.uint8)
GRAY={-3:(0,0),-1:(0,1),3:(1,0),1:(1,1)}; IDX=np.array([GRAY[v] for v in(-3,-1,1,3)],np.uint8)
def make(x224,O,g,rng,log=None):
    from numpy.fft import fft,ifft,fftfreq
    Lb,La=5,9; Wn=(Lb+La)*Y; f=fftfreq(Wn,1/80); band=abs(f-O)<9.7; cnt=len(x224); K=NS-1; tot=(Lb+NS+La)*Y
    T=[]
    for v in x224:
        t=resample(np.r_[v.astype(complex),np.zeros(PAD)],400,112); t*=g*np.sqrt(60/N)/np.std(t)
        for st in START:
            i0=int(round(st*80))-Lb*Y; n=np.arange(i0,i0+tot); ok=(n>=0)&(n<len(t)); z=np.zeros(tot,complex); z[ok]=t[n[ok]]; T.append(z*np.exp(2j*np.pi*O*n/80))
    T=np.array(T); c=len(T); sv=Solver(O)
    def A(X): F=np.zeros(X.shape[:2]+(N,),complex); F[:,:,CAR%N]=X*GC; s=ifft(F,axis=2)*N**.5; return np.concatenate([s[:,:,-G:],s],2).reshape(X.shape[0],-1)
    def AH(y): y=y.reshape(y.shape[0],-1,Y); s=y[:,:,G:].copy(); s[:,:,-G:]+=y[:,:,:G]; return (fft(s,axis=2)/N**.5)[:,:,CAR%N]*GC
    Mb=lambda v:ifft(fft(v,axis=1)*band,axis=1); dot=lambda a,b:np.sum((a.conj()*b).real,axis=(1,2),keepdims=True)
    y=np.zeros_like(T); F=np.zeros((NS,N),complex); F[:,np.array(PIL)%N]=pilots(range(NS))*GP; s=ifft(F,axis=1)*N**.5; y[:,Lb*Y:(Lb+NS)*Y]=np.concatenate([s[:,-G:],s],1).reshape(-1)
    xb=np.zeros((c,NS*ND),np.uint8); base=np.concatenate([np.zeros(48,np.uint8),bits(HD),rng.integers(0,2,ND,dtype=np.uint8)])[:ND]^scr(71,ND); xb[:,:ND]=base
    p0=enc(base)[0]; y[:,Lb*Y:(Lb+1)*Y]+=A(np.tile(p0,(1,1,1)).astype(complex)); X=np.zeros((c,NS+La+1,len(CAR)),complex); lam=1e-3
    for k in range(1,NS):
        a=k*Y; w=slice(a,a+Wn); r=T[:,w]-y[:,w]; free=np.zeros((1,Lb+La,1)); free[:,Lb:Lb+min(La-1,NS-k)]=1; d=np.zeros((c,Lb+La,len(CAR)),complex); cur=np.zeros_like(d); cur[:,Lb:]=X[:,k:k+La]
        s=(AH(Mb(r))-lam*cur)*free; p=s.copy(); e=dot(s,s)
        # 12 and 6 rounds [G]: the error no longer falls after that.
        for _ in range(12 if k==1 else 6):
            q=(AH(Mb(A(p)))+lam*p)*free; al=e/np.maximum(dot(p,q),1e-30); d+=al*p; s-=al*q; e2=dot(s,s); p=s+e2/np.maximum(e,1e-30)*p; e=e2
        new=cur+d; v=new[:,Lb]*SC; LM=len(LV)-1; qi=np.clip(np.round((v.real+LM)/2),0,LM).astype(int); qq=np.clip(np.round((v.imag+LM)/2),0,LM).astype(int)
        far=np.ones(len(CAR),bool); far[sv.near]=False; edge=abs(CAR*.3125-O)<11.5
        if NBP==4: qi[:,far&~edge]=1+(qi[:,far&~edge]>1); qq[:,far&~edge]=1+(qq[:,far&~edge]>1)
        want=(np.concatenate([IDX[qi],IDX[qq]],2) if NBP==4 else np.stack([qi,qq],2).astype(np.uint8)).reshape(c,NC); z=sv(want,xb[:,k*ND-6:k*ND],rng); xb[:,k*ND:(k+1)*ND]=z
        co=((np.concatenate([xb[:,k*ND-6:k*ND],z],1).astype(np.float32)@sv.M.T.astype(np.float32)).astype(int)&1).reshape(c,234,NBP); act=((LV[co[:,:,0]+2*co[:,:,1]]+1j*LV[co[:,:,2]+2*co[:,:,3]]) if NBP==4 else (LV[co[:,:,0]]+1j*LV[co[:,:,1]]))/SC
        new[:,Lb]=act; y[:,w]+=A(new-cur); X[:,k:k+La]=new[:,Lb:]
    return [frame(b) for b in xb],sv
def full(x):   # start signal (1024-point symbol, 4 times, same level) in front of each burst
    z=np.load(os.path.dirname(os.path.abspath(__file__))+'/presign.npz'); f=np.zeros(1024,complex); f[z['k']%1024]=z['b']*np.where(z['k']>0,-1,1);   # upper half flipped, header 2 of its tones (21.875 kHz) lower: both measured on the real VTX (hdrph.py)
    p=np.tile(np.fft.ifft(f),4); p=p/np.std(p)
    sh=np.exp(-2j*np.pi*21875/22.4e6*np.arange(x.shape[1])); return np.array([np.r_[p*np.std(b),b*sh] for b in x])
def received(fr,O,flip,ph=28.):   # two frames -> 20 MS/s around the video, burst at 200 us
    n0=200; W=int(5580*80); z=np.zeros(W,complex)
    for q,f in enumerate(fr): s=wave(onair(f)); a=int(round((START[q]+n0)*80)); z[a:a+len(s)]+=s*(np.exp(1j*np.radians(ph+180*flip)) if q else 1)
    # packet start of the second frame (40 us) as noise of the same power
    # 40 us: length of the head of a VHT packet, which nobody can shape.
    rng=np.random.default_rng(1); a=int(round((START[-1]+n0-40)*80)); z[a:a+3200]=np.std(s)*(rng.normal(size=(3200,2))@[1,1j])/2**.5
    fq=np.fft.fftfreq(W,1/80); Z=np.fft.fft(z*np.exp(-2j*np.pi*O*np.arange(W)/80)); Z[abs(fq)>=10]=0; h=np.fft.ifft(Z)[::4]; return h,10*np.log10(np.mean(abs(h)**2)/np.mean(abs(z)**2))
if __name__=='__main__':
    src,out,first,cnt,O,g=sys.argv[1],sys.argv[2],int(sys.argv[3]),int(sys.argv[4]),float(sys.argv[5]),float(sys.argv[6]); import time; t0=time.time()
    x=full(np.fromfile(src,dtype=np.complex64,count=cnt*115200,offset=first*115200*8).reshape(cnt,-1)); fr,sv=make(x,O,g,np.random.default_rng(first)); np.savez(out,fr=np.array([np.frombuffer(f,np.uint8) for f in fr]).reshape(cnt,len(START),-1),O=O)
    print('%d bursts in %.0f s, equations %d, wanted video bits that cannot be met %d of %d'%(cnt,time.time()-t0,len(sv.sel),sv.miss,NBP*len(sv.near)))
