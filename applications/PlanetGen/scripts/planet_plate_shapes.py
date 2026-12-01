import sys, numpy as np
sys.path.insert(0,'.')
from planet_healpix_analysis import load_pghp, get_healpix_geometry
from scipy.sparse import csr_matrix
from scipy.sparse.csgraph import connected_components
h,d=load_pghp(sys.argv[1]); order=h['order']; N=h['point_count']
z,phi,nb=get_healpix_geometry(order)
own=d['owner_plate'].astype(int); cont=(d['flags']&2)!=0; age=d['crust_age_my']
cellkm2=510.1e6/N; edgekm=np.sqrt(cellkm2)
def comps(mask):
    idx=np.nonzero(mask)[0]; m=-np.ones(N,int); m[idx]=np.arange(len(idx))
    r=[];c=[]
    for k in range(4):
        n=nb[idx,k]; ok=(n>=0)&mask[np.maximum(n,0)]
        r.append(m[idx[ok]]); c.append(m[n[ok]])
    r=np.concatenate(r); c=np.concatenate(c)
    g=csr_matrix((np.ones(len(r)),(r,c)),shape=(len(idx),len(idx)))
    k,lab=connected_components(g,directed=False); return k,np.bincount(lab)
print(f"t={h['time_my']} My, {h['active_plate_count']} plates, cell {edgekm:.1f} km")
rows=[]
for p in np.unique(own):
    if p==255: continue
    m=own==p; A=m.sum()
    k,sizes=comps(m)
    kc,csz=comps(~m)          # complement pieces: >1 means holes (enclosed regions)
    holes=kc-1
    per=sum(((nb[m,j]>=0)&(own[np.maximum(nb[m,j],0)]!=p)).sum() for j in range(4))
    compact=4*np.pi*A/per**2
    nbrs=len(set(own[np.maximum(nb[m].ravel(),0)])-{p})
    rows.append((A,p,k,sizes.max()/A,holes,per*edgekm,compact,cont[m].mean(),np.percentile(age[m&~cont],[5,50,95]) if (m&~cont).any() else [0,0,0],nbrs))
rows.sort(reverse=True)
print("plate area% pieces main% holes perim_km compact cont% age5/50/95 nbrPlates")
for A,p,k,mf,ho,P,cp,cf,ag,nn in rows:
    print(f"{p:5d} {100*A/N:5.1f} {k:6d} {100*mf:5.1f} {ho:5d} {P:8.0f} {cp:7.3f} {100*cf:5.1f} {ag[0]:4.0f}/{ag[1]:4.0f}/{ag[2]:4.0f} {nn:3d}")
