# Erosion E0: the reference harness

Milestone E0 of `docs/planetgen-gpu-erosion-plan.md`. Offline Python scripts (Opus). The GPU erosion (the
author's kernels) will read the same patch files and write the same result layout, so its results can be compared
with this reference.

| Script | Job |
|---|---|
| `e0_patch.py` | Cuts one gnomonic patch from a `PlanetContinuumSphere --dump-raw` capture into an `.npz` file: start elevation, uplift rate, erodibility multiplier, ocean mask, edge inflow (`--inflow-context`). `--list-uplift N` prints the land cells with the most uplift, to find a patch. |
| `e0_reference.py` | Runs fastscapelib on a patch: stream power (`m = 0.5`, `n = 1`, multiple flow directions with exponent 1.1) plus hillslope diffusion, with the patch's U and K, the ocean held as base level. Writes `height_m.npy`, `area_m2.npy`, `run.json` and PNG views. |
| `e0_refine.py` | The cascade step: takes a window of an eroded coarse result, upsamples it (cubic B-spline) with the coarse ocean mask, and writes a finer patch file for `e0_reference.py`, with the coarse inflow into the window and the strata frame (`u_origin_m`, `uplifted_m`). |
| `strata.py` | The stratigraphy function s(p) in numpy (the copy of `geo::EvaluateStrata`; PlanetGeo README, "Stratigraphy"). Reads a model JSON (`models/`). |
| `strata_check.py` | Checks `strata.py` against the C++ copy on the samples that `StrataGpuTest --dump=<folder>` writes. |
| `e0_sweep.py` | One command: `e0_reference.py` for every K x strata model (parallel processes), then `e0_metrics.py`, then `sheet.png` (each run's eroded and geology views, labelled). |
| `e0_metrics.py` | Compares result folders by statistics: hypsometry, slope against area (concavity theta), the exceedance distribution of drainage area, drainage density. Prints one line per result and writes one plot. |

Needs Python 3.13 (`C:\Python313`) with numpy, scipy, Pillow, matplotlib, astropy-healpix and fastscapelib.
fastscapelib is GPL-3.0: offline study only, never shipped.

## Example (2026-12-14)

```powershell
C:\Python313\python.exe e0_patch.py --run build/planetgen_captures/2026-12-13/opus_lip_series/s41 --t-my 90 --list-uplift 12
C:\Python313\python.exe e0_patch.py --run build/planetgen_captures/2026-12-13/opus_lip_series/s41 --t-my 90 --center 37.5,95.6 --size-km 600 --px 512 --margin 0.15 --inflow-context 4 --out build/planetgen_captures/2026-12-14/e0/orogen_s41_90my.npz
C:\Python313\python.exe e0_reference.py --patch build/planetgen_captures/2026-12-14/e0/orogen_s41_90my.npz --my 3 --dt-yr 10000 --k 4e-6 --kd 1.5 --seed 7 --strata none --out build/planetgen_captures/2026-12-14/e0/ref_orogen
C:\Python313\python.exe e0_metrics.py --channel-km2 20 --out build/planetgen_captures/2026-12-14/e0/metrics.png build/planetgen_captures/2026-12-14/e0/ref_orogen
```

`e0_reference.py --strata` takes `none` (K from the patch's `k_mult`) or a model JSON. With a model, K is `k` times
the erodibility of the layer at the surface, every step; the layers ride up with the uplift (s(p) at the height
minus the uplift so far). It also writes `layer.npy` and `2_geology.png` (the surface layer's colour over the
hillshade). `models/trap_basalt.json` is a flood-basalt stack: hard flows with soft interbeds.

```powershell
C:\Python313\python.exe e0_patch.py --run build/planetgen_captures/2026-12-14/opus_o8_s41 --t-my 120 --center 56.1,71.1 --size-km 160 --px 512 --margin 0.15 --inflow-context 4 --out build/planetgen_captures/2026-12-14/e0/trap120_inflow.npz
C:\Python313\python.exe e0_reference.py --patch build/planetgen_captures/2026-12-14/e0/trap120_inflow.npz --my 3 --dt-yr 10000 --k 4e-6 --kd 1.0 --seed 7 --strata applications/PlanetGen/scripts/erosion/models/trap_basalt.json --out build/planetgen_captures/2026-12-14/e0/trap120_strata
C:\Python313\python.exe e0_sweep.py --patch build/planetgen_captures/2026-12-14/e0/trap120_inflow.npz --my 3 --dt-yr 10000 --kd 1.0 --seed 7 --k 2e-6,4e-6 --strata none,applications/PlanetGen/scripts/erosion/models/trap_basalt.json --channel-km2 2 --jobs 4 --out build/planetgen_captures/2026-12-14/e0/sweep_trap120
```

**Talus** (`--talus-passes N`, 0 = off): after stream power and diffusion, each step relaxes slopes steeper than
the rock stands: the upper cell's layer gives the stable angle (`talus_deg`; 35 degrees with `--strata none`), and
1/8 of the excess moves to each such neighbour per pass, mass conserved, fixed edges untouched. Found on the fine
trap coast (78 m, 1 My, 2026-12-14): at `--kd 1` no slope passes 27 degrees, so talus does nothing; diffusion over
1 My smooths about sqrt(kd t) = 1 km. At `--kd 0.05` walls reach 74 degrees without talus and stop near 55 to 60
with it, and benches that follow the hard flows appear on the plateau. Interbeds 10 to 15 m thick are under a cell
on those walls, so they do not fall back to their own 27 degrees: that needs cells near the bed thickness, or L2.

**Per-layer diffusion**: with `--strata`, the diffusion each step is `--kd` times the `diffusivity` of the exposed
layer (bare hard rock makes little soil and creeps slowly; clay-rich beds creep fast). Fine trap coast, `--kd 0.5`
(flows 0.05, bole 1.0, granite 0.25), 8 talus passes, 1 My (2026-12-15, `kd_layer_compare.png`): bole p99 slope
29 degrees (55 with uniform kd 0.05), flows p99 51, bole exposure 4 % to 13 %. The bole widens into ledges between
the flow cliffs: the stair steps of a trap landscape. The C++ and Slang strata copies do not carry `diffusivity` yet.

## Running and looking at runs (2026-12-20)

All commands run in PowerShell from `applications\PlanetGen\scripts\erosion`. `$R` is the run folder.

Build (one build per tree; never stop one):

```powershell
cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch'
```

Run cand1 through the cascade (about 3 minutes). The defaults of the program are the model; the second argument adds
flags:

```powershell
.\run_cand1.ps1 mytry '--audit'
```

The dials are in [`erosion/README.md`](../../erosion/README.md#active-dials-earth-reference-values). `--lake-evap-m=F` is for tests: 0 = every hollow full, 3 and more = a dry
world. The log
`<name>.log` has the ledger table (`--audit`; every row must end in `breaks 0`), and the `lakes (last update)` and
`anchor` lines per level.

Check it:

```powershell
$R = "..\..\..\..\build\planetgen_captures\runs\mytry"
py -3.13 drift_check.py $R
py -3.13 test_erosion_passes.py
```

**After every change of a pass, first run `quick_check.py "<name of the change>"` (18 s).** It prints what must not matter: the time step, the cell size, the direction of the land
and thin soil, beside the values of the last run. Then the maps, then the suite (100 s).

What `test_erosion_passes.py` may contain: mass balance, exact solutions, symmetry and limits. A test may turn a process off to see another
one alone. It may not keep an old rule or old bytes alive, and a new test must fail when its process is off. T43 runs the program with its
defaults, T44 checks that no direction is special. Names select tests: `test_erosion_passes.py t7 t43`. The tests of the tectonics are in
`../continuum/test_tectonics.py`.

DEM comparison sheet and metrics (levels go last; the tools assume 3 levels):

```powershell
$B = "..\..\..\..\build\planetgen_captures\2026-12-19\dem_baselines"
py -3.13 ..\dem_baseline\tint_dem.py sheet --out "$R\sheet.png" --tile-size 384 "$B\nz_southern_alps" "$B\sierra_nevada" $R --levels 0 1 2
py -3.13 ..\dem_baseline\measure_dem.py "$B\nz_southern_alps" "$B\sierra_nevada" $R --md-out "$R\metrics.md" --levels 1 2
```

Native tint images (one per level; dx 1250, 312.5, 156.25 m):

```powershell
py -3.13 ..\dem_baseline\tint_dem.py tile --input "$R\level_1\height_m.npy" --dx 312.5 --size 512 --out "$R\L1.png"
```

Lake maps (topographic, lakes by depth; `--scale 2` doubles the size):

```powershell
py -3.13 lake_map.py "$R\level_0" --out "$R\L0_lakes.png" --contour-m 200
py -3.13 lake_map.py "$R\level_1" --out "$R\L1_lakes.png" --contour-m 100
py -3.13 lake_map.py "$R\level_2" --out "$R\L2_lakes.png" --contour-m 50
```

## Known limits

- **Margin:** `--margin` cuts the patch larger and crops the results, so the fixed patch edges (and the rim they
  leave) fall outside the kept area. Use 0.15.
- **Base level is the sea surface.** The erosion sees the seafloor scaled by `SEA_SLOPE_SCALE` (within metres of
  0 m), and land stays at or above `LAND_FLOOR_M`. Before 2026-12-14 the erosion saw the real seafloor, and 17% of
  the land of one patch fell below sea level (to -378 m). A flat sea (exactly 0 m) gives NaN weights in the
  multiple-flow router; the small slope prevents it. The sea also falls 1 mm per pixel of distance from land
  (`SEA_DISTANCE_SLOPE_M`): a refined patch has ocean pixels at or above 0 m near the coast (cubic upsample), and the
  scale alone made them an exactly flat sea (NaN in the first fine trap run, 2026-12-14).
- **Edge inflow** (2026-12-14): `e0_patch.py --inflow-context F` routes a grid F times wider than the patch, at half an L0
  cell, with fastscapelib (single flow, sinks resolved). Each context cell outside the patch that drains into it gives
  its area to the patch pixel at its receiver; `e0_reference.py` adds it to the accumulated area
  (`source = 1 + inflow / dx^2`). The context sees L0 elevation only, so a river is placed to about one context cell
  (it lands inside the margin). `e0_refine.py` takes the inflow of a window from the coarse result (D8 on the
  coarse height). Not yet a `geo::ClassifyDrainage` export: the two route differently at flats.
- **Resample:** bilinear on the HEALPix cells plus a Gaussian of half a cell, a stand-in for the plan's C1 filter.
- **Rock:** without `--strata`, `k_mult` comes from rift damage (weaker) and flood basalt (harder) only. With
  `--strata`, the model is a design file: the L0 fold fields and `rock_family` (architecture LD1, LD3) do not
  feed it yet. A layer thinner than about a cell (here 300 m wide at the surface) shows only as K noise.
- **Ocean:** this fastscapelib build has no per-node status setter, so the ocean is held by `K = 0` and a reset to
  its near-sea-level height after each step.
