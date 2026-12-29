"""mktab.py OUT.tab OFFSET_MHZ : fixed matrices for fastpkt. One symbol's carriers x0 = P*T(window at 20 MS/s) - G*(carriers of the 5 symbols before)"""
import os; os.environ['MCS']='3'
import numpy as np,sys; HERE=os.path.dirname(os.path.abspath(__file__))+'/'
sys.argv=[sys.argv[0]]+sys.argv[1:]; import mkfull as K
from vht import *; from vhtpil import pilots
# 5 symbols before and 9 after: their edges reach into this one through the narrow filter. .03 [M]: less makes the matrix so large that errors build up.
O=float(sys.argv[2]); Lb,La,lam=5,9,float(os.environ.get('LAM','0.03')); N,G,Y=256,32,288; Wn=(Lb+La)*Y; C=len(CAR); sv=K.Solver(O)
rows=np.array(sorted({j//4 for j in sv.sel})); print('equations',len(sv.sel),'carriers used',len(rows),'near',len(sv.near))
# 9.7 MHz: the video is 9.45 wide to each side; the rest is margin.
f=np.fft.fftfreq(Wn,1/80); band=abs(f-O)<9.7; n=np.arange(-G,N)
E=np.exp(2j*np.pi*np.outer(n,CAR)/N)/N**.5*K.GC            # one symbol: 288 x 234
def col(j): a=np.zeros((Wn,C),complex); a[j*Y:(j+1)*Y]=E; return a
MA=np.concatenate([np.fft.fft(col(j),axis=0)[band] for j in range(Lb+La)],1)/Wn**.5   # in-band spectrum of every unknown
F=MA[:,Lb*C:]; H=F.conj().T@F+lam*np.eye(La*C); R=np.linalg.solve(H,F.conj().T)[:C]    # x0 from the in-band spectrum
Gm=(R@MA[:,:Lb*C])[rows]; k=np.flatnonzero(band); t20=np.arange(0,Wn,4); P=(R[rows]@np.exp(-2j*np.pi*np.outer(k,t20)/Wn))/Wn**.5*4
NS=K.NS; Fp=np.zeros((NS,N),complex); Fp[:,np.array(PIL)%N]=pilots(range(NS))*K.GP; s=np.fft.ifft(Fp,axis=1)*N**.5; y=np.zeros((Lb+NS+La)*Y,complex); y[Lb*Y:(Lb+NS)*Y]=np.concatenate([s[:,-G:],s],1).reshape(-1)
# 9.9: just inside what 20 MS/s can show.
q=np.fft.fft(y); q[abs(np.fft.fftfreq(len(y),1/80)-O)>=9.9]=0; pil=np.fft.ifft(q)[::4]
# Upper half turned round [M]: the signs in presign.npz are wrong there.
z=np.load(HERE+'presign.npz'); f_=np.zeros(1024,complex); f_[z['k']%1024]=z['b']*np.where(z['k']>0,-1,1); pre=np.tile(np.fft.ifft(f_),4); pre/=np.std(pre)
c=lambda a:np.ascontiguousarray(a).astype(np.complex64)
with open(sys.argv[1],'wb') as o:
    np.array([NS,K.NB,len(rows),len(sv.sel),Lb,La,sv.S.shape[0],len(pil)],np.int32).tofile(o); np.array([O],np.float64).tofile(o); rows.astype(np.int32).tofile(o); sv.sel.astype(np.int32).tofile(o)
    c(P).tofile(o); c(Gm).tofile(o); c(pil).tofile(o); sv.M.astype(np.uint8).tofile(o); sv.S.astype(np.uint8).tofile(o); c(pre).tofile(o)
    # 71: where the adapter's scrambler starts [M].
    np.frombuffer(K.HD,np.uint8).tofile(o); scr(71,NS*K.ND).tofile(o)
e=lambda a:(abs(a)**2).sum(); print('P energy by symbol of the window',[round(e(P[:,72*j:72*j+72])/e(P),4) for j in range(14)]); print('G energy by symbol back',[round(e(Gm[:,234*j:234*j+234])/e(Gm),5) for j in range(5)])
