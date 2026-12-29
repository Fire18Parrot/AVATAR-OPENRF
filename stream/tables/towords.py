import numpy as np,sys
# 200: strength of a real capture. .4: rounding noise of the converter [G]. 3 and the other seeds: fixed, so that each run gives the same.
def words(x20,level=200,noise=0,rng=np.random.default_rng(3),W=114688,lead=3000):
    x=np.zeros(W,complex); x[lead:lead+len(x20)]=x20*level/np.std(x20)
    r=[]; com=(rng.normal(size=(W,2))@[1,1j])
    for a in range(2):
        z=x+com*max(level*10**(-noise/20)/2**.5,.4) if noise else x+(rng.normal(size=(W,2))@[1,1j])*.4
        r.append([np.clip(np.round(v),-2048,2047).astype(np.int64)&0xfff for v in(z.real,z.imag)])
    return (r[0][0]|r[0][1]<<12|r[1][1]<<32|r[1][0]<<44).astype(np.uint64)
def resample(x,num,den):
    n=len(x); m=n*num//den; X=np.fft.fft(x); Y=np.zeros(m,complex); h=min(n,m)//2; Y[:h]=X[:h]; Y[-h:]=X[-h:]; return np.fft.ifft(Y)*m/n
if __name__=='__main__':
    x=np.fromfile(sys.argv[1],dtype=np.complex64)[:115200]; y=resample(x.astype(complex),25,28); np.concatenate([words(y,noise=float(s)) for s in sys.argv[3].split(',')]).tofile(sys.argv[2])
