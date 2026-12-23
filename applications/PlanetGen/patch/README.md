# PlanetGen Patch Extraction (`planet_patch` & `PlanetPatchExtract`)

Pure-CPU C++23 data transforms that replace the Python `e0_patch.py` + `patch_npz_to_dir.py` roundtrip between `PlanetContinuumSphere` (L0) and `PlanetErosionPatch` (L1). Links `foundation`, `planet_geo`, and `content_compiler` with no RHI, Vulkan, or Loom dependency.

## Transform Pipeline

Each step is a stateless function in `PatchTransforms.hpp` and composes into `ExtractPatchPipeline`:

1. **`LoadContinuumFrame`**: Reads `raw_frames.json` and frames `f - 1`, `f` and `f + 1` from a continuum capture, computes `ElevationAboveSeaKm`, the lasting `UpliftMmYr` (see "Lasting uplift"), and `KMult` (from `rock_family` + `damage`), and loads optional tectonic/lithology layers.
2. **`FloodConnectedOceanSphere`**: Global L0 connected-ocean BFS on nested HEALPix (`geo::HealpixNeighbors8`). Seeds from thin oceanic crust (`T <= 20 km` and `elev < 0`, or the global minimum if none exist) and floods across `elev < 0`. Enclosed below-sea continental rift basins are kept as land / inland basins instead of ocean.
3. **`FloodConnectedOceanPatch`**: 2D border-seeded 4-connected BFS on a gnomonic patch (`start_m <= 0`), converting enclosed below-sea ponds to inland basins.
   - **`GrowOceanToShore`**: the planet's ocean mask has cells of 25 km that stand at 45 degrees to the patch in places. Without this step the coast copied them: slivers of ground below the sea counted as land. The mask grows over ground below the sea by at most one planet cell, so a closed basin behind a narrow neck stays a basin.
4. **`SampleGnomonicPatch`**: Tangent-plane gnomonic resampling from nested HEALPix (`geo::Healpix`) using bilinear face interpolation (with seamless inverse-distance 8-neighbor cross-face seam fallback) + separable half-cell Gaussian smoothing, nematic double-angle `(cos 2θ, sin 2θ)` fold strike averaging, and nearest-neighbor `terrane_id`.
5. **`ComputeEdgeInflow`**: Runs Barnes (2014) Priority-Flood + steepest-descent D8 routing + Kahn's topological area accumulation on a wider context grid (`context * full_km` at `0.5 * cell_km`), mapping external land catchments crossing into the patch onto ring-1 `edge_inflow_m2`.
6. **`DerivePatchFieldsAndStrata`**: Derives `band_strength`, `fold_wavelength_km`, and an L0-driven `geo::StrataParams` / `geo::StrataStack` (`strata_model.json`, cover geometric-mean `K = 1.0`, `D = 1.0`).

## Lasting uplift (`KeepLastingUplift`)

The height change of a fixed cell is not the uplift of the crust in it. A mountain range that moves into a cell raises it by kilometres
in one frame and then stops. In the test area (frame 85) the cells with more than 0.8 mm/yr rose by 5.8 km in the last 5 My and rise by
0.5 km in the next 5 My. The erosion keeps one rate for 7.5 My, so it added 8.5 km that the planet never makes.

- The patch takes the smaller of the rates of the last and the next frame where both have one sign, and 0 elsewhere. It works on the
  cells of the planet, before the sampling.
- It is a stopgap. The clean answer is an uplift that follows the moving crust, and it needs the crust's velocity from the planet.
- The last frame of a run, and an old capture with no `elevation_file`, keep the rate of the last frame alone.

## Small terranes (`WeldSmallTerranes`, `--min-terrane-km2`)

A cell of the planet is about 25 km wide, and its terrane id is the vote of a few markers. So old collision belts are full of
pieces of one to three cells. Hot spots and arcs also give new crust its own id. Before the sampling, a piece with less than
6,500 km2 (10 cells at order 8) takes the id of the neighbour that it shares the longest border with. Islands keep theirs.

- The filter runs on the whole sphere, so every patch of one planet gets the same terranes.
- Two cells also belong to one piece when they touch at a corner, or when one cell lies between them. A strip one cell wide
  that runs along a cell diagonal has no shared edges at all: with edges only, it fell into single cells and was removed.
- Only `terrane_id` changes. A small volcano stays in `volc_km` and `rock_family`.

## Rims of closed basins (`RestoreBasinRims`)

The rim between a closed basin and the ocean can be one planet cell wide. The resampling smooths it: the trough of the test area
has a rim of 195 m on the planet, and in the patch its gate lay 346 m below the sea, so the sea ran in. Where an ocean cell and
a closed basin below the sea lie within two planet cells of each other, a ridge as high as the planet's rim goes along the middle
line between them. It is a quarter of a cell wide at the top and fades out over half a cell to each side. The height comes from
`depression_depth` (the lowest way out of the basin). Rivers may still cut through it during the erosion run.

## ContentCompiler Integration (`PatchKinds.hpp`)

`RegisterPatchKinds(cc::KindRegistry&)` registers content-addressed `cc::Kind` nodes (`planet.ConnectedOceanPatch`, `planet.ExtractContinuumPatch`) whose outputs are standard `cc::field::FieldSamples` (`CpuBytes`) artifacts, ready to compose in `cc::Executor` graphs.

## CLI (`PlanetPatchExtract`)

```powershell
PlanetPatchExtract.exe --run=<continuum_dir> --frame=85 --center=25.8,137.1 --size-km=640 --px=512 --margin=0.25 --inflow-context=2.5 --out=<patch_dir>
```

Writes uncompressed `.npy` files, `patch_meta.json`, and `strata_model.json` directly consumable by `PlanetErosionPatch`.
