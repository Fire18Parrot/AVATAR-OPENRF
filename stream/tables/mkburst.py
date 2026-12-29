"""mkburst.py HEADERS.npz ANSWER_HEADERS.npz PARAMETER_SETS.hevc OUT.tab : tables for burst.h (Avatar burst, robust mode)"""
import sys,os,re,types,numpy as np
hf,ha,real,out=map(os.path.abspath,sys.argv[1:5])
# scipy is only needed by parts of synth.py that are not used here.
for n in ('scipy','scipy.signal'): sys.modules.setdefault(n,types.ModuleType(n))
sys.modules['scipy.signal'].resample=None; sys.modules['scipy.signal'].resample_poly=None
d=os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0,d); os.chdir(d); sys.argv=['x']; import synth as Y, reply as Q
L=((Y.INV@Y.Hm[:,:1152].astype(int))%2).astype(np.uint8); p0=((Y.INV@Y.T)%2).astype(np.uint8)
rng=np.random.default_rng(1)
# The fast matrix is checked against the encoder it is made from, before anything is written.
for _ in range(20): b=rng.integers(0,2,1152); assert (Y.enc(b)[1152:]==((L.astype(int)@b+p0)%2)).all()
B=np.load(hf)['B'].astype(np.uint8); assert B.shape[1]==768
# 4000 bytes: the parameter sets stand at the beginning of the recording.
dr=open(real,'rb').read()[:4000]; p=[m.start() for m in re.finditer(b'\0\0\1',dr)]; R={}
for i,x in enumerate(p[:-1]): n=dr[x+3:p[i+1]].rstrip(b'\0'); R.setdefault((n[0]>>1)&63,n)
i32=lambda a:np.ascontiguousarray(a).astype(np.int32).tobytes(); f32=lambda a:np.ascontiguousarray(a).astype(np.float32).tobytes()
with open(out,'wb') as o:
    # 5097: start of the scrambler, as in native/avatar/decoder.h [M].
    o.write(i32([len(B)])); o.write(L.tobytes()); o.write(p0.tobytes()); o.write(i32(Q.ORDER)); o.write(Q.WH[(5097+np.arange(4608))%32767].astype(np.uint8).tobytes())
    o.write(i32(Q.UROW)); o.write(i32(Q.UCAR)); o.write(i32(Q.K[Q.POS[0]]%2048)); o.write(f32(Q.SG[0])); o.write(i32(Q.K[Q.DAT[0]]%2048)); o.write(f32(Q.SCR[0])); o.write(B.tobytes())
    for t in (32,33,34): o.write(i32([len(R[t])])); o.write(R[t])
    A=np.load(ha)['B'].astype(np.uint8); o.write(i32([len(A)])); o.write(A.tobytes())
    k=Q.K[Q.POS[1]]; o.write(i32(k%2048)); o.write(f32(Q.SG[1])); o.write(i32(Q.K[Q.DAT[1]]%2048)); o.write(f32(Q.SCR[1]))   # two-antenna layout
print(len(B),'headers, parameter sets',[len(R[t]) for t in (32,33,34)],os.path.getsize(out),'bytes')
