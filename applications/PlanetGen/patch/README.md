# PlanetGen Patch Extraction (`planet_patch` & `PlanetPatchExtract`)

Pure-CPU C++23 data transforms that replace the Python `e0_patch.py` + `patch_npz_to_dir.py` roundtrip between `PlanetContinuumSphere` (L0) and `PlanetErosionPatch` (L1). Links `foundation`, `planet_geo`, and `content_compiler` with no RHI, Vulkan, or Loom dependency.

## Transform Pipeline

Each step is a stateless function in `PatchTransforms.hpp` and composes into `ExtractPatchPipeline`:

1. **`LoadContinuumFrame`**: Reads `raw_frames.json` and frames `f` and `f - 1` from a continuum capture, computes `ElevationAboveSeaKm`, Eulerian `UpliftMmYr`, and `KMult` (from `rock_family` + `damage`), and loads optional tectonic/lithology layers.
2. **`FloodConnectedOceanSphere`**: Global L0 connected-ocean BFS on nested HEALPix (`geo::HealpixNeighbors8`). Seeds from thin oceanic crust (`T <= 20 km` and `elev < 0`, or the global minimum if none exist) and floods across `elev < 0`. Enclosed below-sea continental rift basins are kept as land / inland basins instead of ocean.
3. **`FloodConnectedOceanPatch`**: 2D border-seeded 4-connected BFS on a gnomonic patch (`start_m <= 0`), converting enclosed below-sea ponds to inland basins.
4. **`SampleGnomonicPatch`**: Tangent-plane gnomonic resampling from nested HEALPix (`geo::Healpix`) using bilinear face interpolation (with seamless inverse-distance 8-neighbor cross-face seam fallback) + separable half-cell Gaussian smoothing, nematic double-angle `(cos 2θ, sin 2θ)` fold strike averaging, and nearest-neighbor `terrane_id`.
5. **`ComputeEdgeInflow`**: Runs Barnes (2014) Priority-Flood + steepest-descent D8 routing + Kahn's topological area accumulation on a wider context grid (`context * full_km` at `0.5 * cell_km`), mapping external land catchments crossing into the patch onto ring-1 `edge_inflow_m2`.
6. **`DerivePatchFieldsAndStrata`**: Derives `band_strength`, `fold_wavelength_km`, and an L0-driven `geo::StrataParams` / `geo::StrataStack` (`strata_model.json`, cover geometric-mean `K = 1.0`, `D = 1.0`).

## ContentCompiler Integration (`PatchKinds.hpp`)

`RegisterPatchKinds(cc::KindRegistry&)` registers content-addressed `cc::Kind` nodes (`planet.ConnectedOceanPatch`, `planet.ExtractContinuumPatch`) whose outputs are standard `cc::field::FieldSamples` (`CpuBytes`) artifacts, ready to compose in `cc::Executor` graphs.

## CLI (`PlanetPatchExtract`)

```powershell
PlanetPatchExtract.exe --run=<continuum_dir> --frame=85 --center=25.8,137.1 --size-km=640 --px=512 --margin=0.25 --inflow-context=2.5 --out=<patch_dir>
```

Writes uncompressed `.npy` files, `patch_meta.json`, and `strata_model.json` directly consumable by `PlanetErosionPatch`.
