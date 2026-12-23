"""Block-mean drift of each fine level against the level above it: the mean, rms and p05/p95 of (fine block mean -
coarse cell) over land. Usage: py -3.13 drift_check.py <run dir with level_0, level_1, ...>"""
import sys, json, numpy as np
run=sys.argv[1]
import os
levels=sorted(int(d.split('_')[1]) for d in os.listdir(run) if d.startswith('level_'))
pairs=[]
for L in levels[1:]:
    jc0=json.load(open(f'{run}/level_{L-1}/run.json')); jf0=json.load(open(f'{run}/level_{L}/run.json'))
    pairs.append((L,int(round(jc0['dx_m']/jf0['dx_m']))))
for L,zoom in pairs:
    c=f'{run}/level_{L-1}/'; f=f'{run}/level_{L}/'
    hc=np.load(c+'height_m.npy').astype(float); hf=np.load(f+'height_m.npy').astype(float)
    oc=np.load(f+'ocean.npy')>0.5
    jc=json.load(open(c+'run.json')); jf=json.load(open(f+'run.json'))
    dxc=hc.shape[0]; dxcm=None
    # coarse dx from fine dx * zoom
    dxf=float(jf.get('dx_m', 0)) or None
    ox=(jf['origin_x_m']-jc['origin_x_m']); oy=(jf['origin_y_m']-jc['origin_y_m'])
    n=hf.shape[0]//zoom
    bm=hf[:n*zoom,:n*zoom].reshape(n,zoom,n,zoom).mean(axis=(1,3))
    lm=(~oc)[:n*zoom,:n*zoom].reshape(n,zoom,n,zoom).all(axis=(1,3))
    best=None
    for dxc_m in [jc.get('dx_m')]:
        x0=int(round(ox/dxc_m)); y0=int(round(oy/dxc_m))
        for name,cw in [('rows=y',hc[y0:y0+n,x0:x0+n]),('rows=-y',hc[::-1][y0:y0+n,x0:x0+n][::-1] if False else hc[hc.shape[0]-y0-n:hc.shape[0]-y0,x0:x0+n])]:
            if cw.shape!=bm.shape: continue
            r=np.corrcoef(cw[lm],bm[lm])[0,1]
            if best is None or r>best[0]: best=(r,name,cw)
    r,name,cw=best; d=bm[lm]-cw[lm]
    print(f'L{L} vs L{L-1} ({name}, r={r:.3f}): block-mean drift mean {d.mean():+.0f} m, rms {np.sqrt((d**2).mean()):.0f} m, p05/p95 {np.percentile(d,5):+.0f}/{np.percentile(d,95):+.0f} m, coarse mean {cw[lm].mean():.0f} m')
