# Erosion E0: the reference harness

Milestone E0 of `docs/planetgen-gpu-erosion-plan.md`. Four offline Python scripts (Opus). The GPU erosion (the
author's kernels) will read the same patch files and write the same result layout, so its results can be compared
with this reference.

| Script | Job |
|---|---|
| `e0_patch.py` | Cuts one gnomonic patch from a `PlanetContinuumSphere --dump-raw` capture into an `.npz` file: start elevation, uplift rate, erodibility multiplier, ocean mask. `--list-uplift N` prints the land cells with the most uplift, to find a patch. |
| `e0_reference.py` | Runs fastscapelib on a patch: stream power (`m = 0.5`, `n = 1`, multiple flow directions with exponent 1.1) plus hillslope diffusion, with the patch's U and K, the ocean held as base level. Writes `height_m.npy`, `area_m2.npy`, `run.json` and PNG views. |
| `e0_refine.py` | The cascade step: takes a window of an eroded coarse result, upsamples it (cubic B-spline) with the coarse ocean mask, and writes a finer patch file for `e0_reference.py`. |
| `e0_metrics.py` | Compares result folders by statistics: hypsometry, slope against area (concavity theta), the exceedance distribution of drainage area, drainage density. Prints one line per result and writes one plot. |

Needs Python 3.13 (`C:\Python313`) with numpy, scipy, Pillow, matplotlib, astropy-healpix and fastscapelib.
fastscapelib is GPL-3.0: offline study only, never shipped.

## Example (2026-12-14)

```powershell
C:\Python313\python.exe e0_patch.py --run build/planetgen_captures/2026-12-13/opus_lip_series/s41 --t-my 90 --list-uplift 12
C:\Python313\python.exe e0_patch.py --run build/planetgen_captures/2026-12-13/opus_lip_series/s41 --t-my 90 --center 37.5,95.6 --size-km 600 --px 512 --margin 0.15 --out build/planetgen_captures/2026-12-14/e0/orogen_s41_90my.npz
C:\Python313\python.exe e0_reference.py --patch build/planetgen_captures/2026-12-14/e0/orogen_s41_90my.npz --my 3 --dt-yr 10000 --k 4e-6 --kd 1.5 --seed 7 --out build/planetgen_captures/2026-12-14/e0/ref_orogen
C:\Python313\python.exe e0_metrics.py --channel-km2 20 --out build/planetgen_captures/2026-12-14/e0/metrics.png build/planetgen_captures/2026-12-14/e0/ref_orogen
```

## Known limits

- **Margin:** `--margin` cuts the patch larger and crops the results, so the fixed patch edges (and the rim they
  leave) fall outside the kept area. Use 0.15.
- **Base level is the sea surface.** The erosion sees the seafloor scaled by `SEA_SLOPE_SCALE` (within metres of
  0 m), and land stays at or above `LAND_FLOOR_M`. Before 2026-12-14 the erosion saw the real seafloor, and 17% of
  the land of one patch fell below sea level (to -378 m). A flat sea (exactly 0 m) gives NaN weights in the
  multiple-flow router; the small slope prevents it.
- **No edge inflow yet.** Rivers that enter from outside the patch are missing. E0.5 (`geo::ClassifyDrainage`) has the area per L0 cell; a source term at the edge cells is the
  next step (erosion plan, section 5, item 4).
- **Resample:** bilinear on the HEALPix cells plus a Gaussian of half a cell, a stand-in for the plan's C1 filter.
- **Rock:** `k_mult` comes from rift damage (weaker) and flood basalt (harder) only. The material contract's
  `rock_family` and the stratigraphy function replace it (`docs/planetgen-architecture.md`, LD3 and LD4).
- **Ocean:** this fastscapelib build has no per-node status setter, so the ocean is held by `K = 0` and a reset to
  its near-sea-level height after each step.
