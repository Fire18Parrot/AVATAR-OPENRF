#!/usr/bin/env python3
"""Offline test signals for the reply decoder: BPSK bursts with a chosen VTX and goggles ID, written as a capture file. Uses its own encoder, not the decoder's paths.
usage: synth.py OUT.u64 LAYOUT(0 | 1 | 2 = both ports) COPIES(2|1) SNR_dB CFO_kHz('r' = random +-80) SHOTS SEED [OFF_MHz]    prints the IDs of each shot"""
import sys,numpy as np,reply as Q
from scipy.signal import resample
Hm=np.zeros((1152,2304),np.uint8)
for i,r in enumerate(Q.LAYER):
    for c in r: Hm[i*96+np.arange(96),c]=1
def _inv(P):
    k=len(P);M=np.c_[P,np.eye(k,dtype=np.uint8)].astype(np.uint8)
    for c in range(k):
        q=np.flatnonzero(M[c:,c])[0]+c
        if q!=c: M[[c,q]]=M[[q,c]]
        e=np.flatnonzero(M[:,c]);M[e[e!=c]]^=M[c]
    return M[:,k:]
INV=_inv(Hm[:,1152:]).astype(int);T=(np.arange(1152)//96==5).astype(int)
# Fifth row of squares: its checks are turned round [M].
def enc(b): return np.r_[b,INV@((Hm[:,:1152].astype(int)@b+T)%2)%2]
def message(gog,vtx,state,rng):
    p=bytes([1,int(rng.integers(256)),state])+gog+vtx+bytes(rng.integers(0,256,2,np.uint8))+bytes(rng.integers(0,256,16,np.uint8));h=b'\xff\x5a\x0f\x1d\x00';return b'\x25\0\x25\0'+h+bytes([sum(h)&255])+p+(sum(p)&65535).to_bytes(2,'little')
def blockbits(user,seq,copies,rng):              # -> 12x1536 of +-1 (+1 = bit 1)
    n=4 if copies==2 else 8;b=bytearray(144*n)
    # Head as in stream/burst.h; 5a ends it.
    for k in range(0,144*n,288): b[k:k+8]=bytes([seq&255,0,0])+(32*len(user)).to_bytes(4,'big')+b'\x5a'
    b[8:8+len(user)]=user;w=np.unpackbits(np.frombuffer(bytes(b),np.uint8)).astype(int)^Q.WH[(5097+np.arange(1152*n))%32767];X=np.zeros((12,1536))
    c=np.concatenate([enc(w[1152*i:1152*i+1152])[Q.ORDER] for i in range(n)])*2.-1
    if copies==2: X[Q.UROW,Q.UCAR]=c;X[Q.UROW,Q.UCAR+768]=c
    else: X[Q.UROW1,Q.UCAR1]=c
    return X
def burst(blocks,layout,rng):                    # -> (tx antenna, 50, 1728) spectra
    D=np.concatenate(blocks);t=np.zeros((2,50,1728),complex);l=int(layout>0)
    for r in range(50):
        p=r//2;pos,sg,d,sc=Q.POS[l,r],Q.SG[l,r],Q.DAT[l,r],Q.SCR[l,r];k=(r-2)//2;a=1 if k%3==1 else -1
        if not l: t[0,r,pos]=sg;t[0,r,d]=(D[r-2] if r>1 else rng.choice([-1.,1],1536))*sc;continue
        par=int(p%3!=2) if r%2==0 else int(p%3==2)          # carrier parity of antenna 0's pilots; antenna 1 has the other
        for q in range(2 if layout==2 else 1):
            port=par^q;m=(Q.K[pos]&1)==port;t[q,r,pos[m]]=sg[m]
            if r<2: s=rng.choice([-1.,1],1536)
            else: s=D[2*k+(((5>>(k%3))&1)^port)]*(1 if r%2==0 else a*(-1 if port else 1))
            t[q,r,d]=s*sc
    return t
# 32704 of 32768: the last words of a long capture are not valid.
def shot(spec,snr,cfo,off,rng,n=32704):
    """a random stretch of the 7.163 ms frame through a random two-path channel per antenna pair"""
    # 160450 samples = 7.163 ms at 22.4 MS/s.
    x=np.zeros((2,160450+60000),complex)
    for q in range(2):
        for r in range(50): f=np.zeros(2048,complex);f[Q.K%2048]=spec[q,r];s=np.fft.ifft(f)*np.sqrt(2048);x[q,3000+2304*r:5304+2304*r]=np.r_[s[-256:],s]
    x[:,160450:]=x[:,:60000];m=int(n*28/25)//28*28+280;i=int(rng.integers(0,160450));y=np.zeros((2,m),complex);g=lambda:(rng.normal()+1j*rng.normal())/np.sqrt(2)
    for a in range(2):
        # Two paths, the second five samples late and weaker: enough to make the channel uneven [G].
        for q in range(2): y[a]+=(1+.0*1j)*np.exp(2j*np.pi*rng.random())*x[q,i:i+m]*rng.uniform(.6,1)+.3*g()*x[q,i+5:i+5+m][:m]
    y=y*np.exp(2j*np.pi*cfo*np.arange(m)/22.4e6);y=resample(y,m//28*25,axis=1)[:,:n+100][:,:n];y=y*np.exp(2j*np.pi*off*np.arange(y.shape[1])/20e6)
    s=10**(-snr/20)*np.sqrt(1728/2048)/np.sqrt(2);y=y+s*(rng.normal(size=y.shape)+1j*rng.normal(size=y.shape));return y
def pack(y,W=32768):
    # 250: a usual strength of a real capture [G].
    g=250/np.sqrt(np.mean(abs(y)**2));v=np.zeros((2,W),complex);v[:,:y.shape[1]]=y*g;q=lambda z:(np.clip(np.round(z),-2048,2047).astype(np.int64)&4095).astype(np.uint64)
    return q(v[0].real)|q(v[0].imag)<<np.uint64(12)|q(v[1].imag)<<np.uint64(32)|q(v[1].real)<<np.uint64(44)
if __name__=='__main__':
    out,layout,copies,snr,cf,shots,seed=sys.argv[1],int(sys.argv[2]),int(sys.argv[3]),float(sys.argv[4]),sys.argv[5],int(sys.argv[6]),int(sys.argv[7]);off=float(sys.argv[8])*1e6 if len(sys.argv)>8 else 9e6;rng=np.random.default_rng(seed)
    with open(out,'wb') as f:
        for i in range(shots):
            gog,vtx=(bytes(rng.integers(0,256,4,np.uint8)) for _ in range(2));cfo=rng.uniform(-80e3,80e3) if cf=='r' else float(cf)*1e3
            B=[blockbits(message(gog,vtx,2,rng),4*i+g,copies,rng) for g in range(4)];pack(shot(burst(B,layout,rng),snr,cfo,off,rng)).tofile(f);print(i,vtx.hex(),gog.hex(),round(cfo/1e3,1))
