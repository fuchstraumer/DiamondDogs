# Counts thin depressions (Priority-Flood depth > 0.5 m, length >= 8 cells, cells < 2.5 x length) in level folders.
#   py -3.13 thin_lakes.py <level_dir> [...]
import numpy as np, heapq, sys
from scipy import ndimage as nd
def fill(h,seed):
    H,W=h.shape; f=h.copy(); done=seed.copy(); pq=[(f[y,x],y,x) for y,x in zip(*np.where(seed))]; heapq.heapify(pq)
    while pq:
        v,y,x=heapq.heappop(pq)
        for dy in(-1,0,1):
            for dx in(-1,0,1):
                ny,nx=y+dy,x+dx
                if 0<=ny<H and 0<=nx<W and not done[ny,nx]:
                    done[ny,nx]=True; f[ny,nx]=max(h[ny,nx],v); heapq.heappush(pq,(f[ny,nx],ny,nx))
    return f
for d in sys.argv[1:]:
    h=np.load(d+'/height_m.npy').astype(float); o=np.load(d+'/ocean.npy')>0.5
    seed=o.copy(); seed[0,:]=seed[-1,:]=seed[:,0]=seed[:,-1]=True
    dep=fill(h,seed)-h; L=(dep>0.5)&~o
    lab,n=nd.label(L,np.ones((3,3))); sl=nd.find_objects(lab); cnt=nd.sum(L,lab,np.arange(1,n+1)); dm=nd.maximum(dep,lab,np.arange(1,n+1))
    ext=np.array([max(x.stop-x.start,y.stop-y.start) for y,x in sl]); th=(ext>=8)&(cnt<2.5*ext)
    print(d,'depressions',n,'cells',int(cnt.sum()),'| thin',int(th.sum()),'cells',int(cnt[th].sum()),'depth p50 %.1f'%np.median(dm[th]) if th.any() else '')
