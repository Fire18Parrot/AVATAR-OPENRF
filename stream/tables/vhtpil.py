import numpy as np
from vht import PIL,scr
PSI=np.array([1,1,1,-1,-1,1,1,1]); POL=1-2.*scr(127,127)
def pilots(n): return np.array([[PSI[(k+i)%8] for i in range(8)] for k in n])*POL[(np.asarray(n)+4)%127][:,None]
