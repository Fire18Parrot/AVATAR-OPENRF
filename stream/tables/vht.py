import numpy as np
# Numbers from the standard, IEEE 802.11ac: carriers, pilots, puncturing patterns, scrambler x^7 + x^4 + 1, code 133/171, interleaver with 26 columns.
# VHT80, 1 stream, short guard, BCC. Bits -> points of each symbol on the 234 data carriers.
PIL=[-103,-75,-39,-11,11,39,75,103]; CAR=np.array([c for c in range(-122,123) if abs(c)>1 and c not in PIL])
RATE={4:(4,702),3:(4,468),7:(6,1170),6:(6,1053),5:(6,936)}; PUN={(3,4):[1,1,1,0,0,1],(1,2):[1,1],(5,6):[1,1,1,0,0,1,1,0,0,1],(2,3):[1,1,1,0]}
def scr(seed,n):
    s=seed; o=np.zeros(127,np.uint8)
    for t in range(127): b=(s>>6^s>>3)&1; o[t]=b; s=(s<<1|b)&127
    return np.resize(o,n)
def conv(x):
    p=np.concatenate([np.zeros(6,np.uint8),x]); d=lambda k:p[6-k:len(p)-k]
    return np.stack([d(0)^d(2)^d(3)^d(5)^d(6),d(0)^d(1)^d(2)^d(3)^d(6)],1).reshape(-1)   # 133,171
def perm(nb):
    N=234*nb; col=26; row=9*nb; s=max(1,nb//2); k=np.arange(N); i=row*(k%col)+k//col; j=s*(i//s)+(i+N-col*i//N)%s; fr=np.zeros(N,int); fr[j]=k; return fr
LEV={2:np.array([-3,3,-1,1]),3:np.array([-7,7,-1,1,-5,5,-3,3])}   # index = b0 + 2 b1 (+4 b2)
def points(coded,nb):
    h=nb//2; b=coded.reshape(-1,234*nb)[:,perm(nb)].reshape(-1,234,nb); w=1<<np.arange(h)
    return LEV[h][(b[:,:,:h]*w).sum(2)]+1j*LEV[h][(b[:,:,h:]*w).sum(2)]
def bits(by): return np.unpackbits(np.frombuffer(bytes(by),np.uint8),bitorder='little')
def encode(x,mcs):
    nb,nd=RATE[mcs]; r={4:(3,4),3:(1,2),7:(5,6),6:(3,4),5:(2,3)}[mcs]; c=conv(x); m=np.resize(np.array(PUN[r],bool),len(c)); return points(c[m],nb)
