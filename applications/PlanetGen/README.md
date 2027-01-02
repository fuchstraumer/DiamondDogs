# PlanetGen

GPU plate-tectonics port of PlanetLab (`applications/PlanetLab`, git-ignored Python prototype) using Slang/Lodestone and Loom, plus the reference check harness and micro-benchmark. See [`HISTORY.md`](HISTORY.md) for all benchmark baselines, shader optimization sweeps, hypsometry/volume calibration tables, and rejected experiments. For the newer sub-pipelines, see [`continuum/README.md`](continuum/README.md), [`erosion/README.md`](erosion/README.md), and [`patch/README.md`](patch/README.md).

## Layout & Credits

| Path | Contents |
|---|---|
| `assets/shaders/compute/Planet/` | Slang module `PlanetLab` cooked via target `planet_gen_shaders` (`ShaderLibrary.ldmanifest`). |
| `gpu/` | `planet_gpu` static library: `PlanetSession` (headless Vulkan boot), `PlanetShaders` (variant selection, manifest descriptor/UBO binding), `GpuBuffers`, `PlanetStep` (passes 1–6), `Healpix.hpp/.cpp` (native Nested HEALPix). |
| `check/` | `planet_reference` static library (`ReferenceSet`, `PlanetMath`, `AddStepBuffers`) and `PlanetGenCheck` headless verifier. |
| `bench/` | `PlanetGenBench` headless GPU-timer benchmark (console table + JSON Lines). |
| `continuum/`, `erosion/`, `patch/`, `climate/`, `descriptor/` | Continuum sphere solver, local erosion, patch extraction, climate, and planet descriptors (each with its own `README.md` / `HISTORY.md`). |

**Algorithm credits:**
- **Spherical Fibonacci inverse map (`Fibonacci.slang`):** Keinert, Innmann, Saenger & Stamminger (SIGGRAPH Asia 2015), extended with 64-bit integer azimuth, closed-form grid basis, and integer candidate index (required for float32 stability past 100k points).
- **Plate model:** Cortial, Peytavie, Galin & Guérin, *Procedural Tectonic Planets* (2019).
- **Nested HEALPix (`HEALPix.slang`, `Healpix.cpp`):** Gorski et al. (2005) + Calabretta (2007) face-UV + pole-stable $1 - |z| = (x^2 + y^2) / (1 + |z|)$ + Karlbauer (2024) 24-corner bridge.
- **Ocean depth (earth preset):** GDH1 thermal subsidence model (Stein & Stein 1992) + exponential sediment cover.

## Reference Verification (`PlanetGenCheck`)

Generate reference fixtures from `applications/PlanetLab`:
```bat
set PYTHONPATH=.
python python\write_gpu_reference.py 10000 40
python python\write_gpu_reference.py 100000 40
```

Run from the build output folder (exits 0 only when all selected checks pass with Full validation and zero `Validation Error` / `VUID` hits; fails if `--reference` is missing):
```bat
PlanetGenCheck --reference=<path>\reference_100000
```

- `--checks=map,owners,front,crust,live,distance,uplift,torque,chain` selects checks (default: all); `--checks=healpix` checks Nested HEALPix host + GPU (`HealpixProbeCS`) bit-for-bit.
- Each check runs for both `CRUST_FLAG_BYTES` storages (`true` bytes, `false` 32-bit words). Decline 8-bit storage via `--config=<json>` (`{"Device":{"Declined":["StorageBuffer8BitAccess"]}}`) to test word fallback (`SKIP` on byte runs).

| Check | Pass | Tolerance |
|---|---|---|
| `map` | 0 (inverse map) | Exact or near tie (5% spacing), < 10 ties |
| `owners` | 1 (plate owners) | < 1 in 10,000 differs |
| `front` | 2 (top plate votes) | Exact |
| `crust` | 3 (new crust & removal) | Exact flags; relative `1e-4` front values |
| `live` | 3b (live cell list) | Exact counts, offsets, indirect counts, and per-plate live sets |
| `distance` | 4 (front distance) | Exact front sets; live-cell front exact or < 10 near ties (1% spacing); distance within `max(1% spacing, 1e-4 * d)` |
| `uplift` | 5 (uplift/erosion/accretion) | Live cells: relief & orogeny time within `1e-4` (rel `1e-5`); orogeny & continental flags **exact** (`PG-VERIFY-01`) |
| `torque` | 6 (torque sums) | Exact cell counts; position sums & pulls within rel `1e-4` of largest component |
| `chain` | 1–6 (`PlanetStep`, run twice with `RecordReset`) | End-of-step tolerances above; proves reset clears all outputs/counters |

## Step Pipeline & Buffer Layout

### `PlanetStep` Order (`1 -> 2 -> 3 -> 3b -> 4 -> 6 -> 5`)

Torque balance (pass 6) runs before uplift/accretion (pass 5) so `MovePlates` reads pre-accretion continental flags:

- **Pass 3b (`LiveCells.slang`):** Compacts the ~5% live `[plate][cell]` cells into per-plate ranges (`CountLiveCellsCS` also computes pass-6 position sums and plate caps; `OffsetLiveCellsCS` uses 1-wave `WavePrefixSum` to write `PlateLiveOffset` and indirect dispatch args `LiveDispatch`; `ScatterLiveCellsCS` scatters via group/wave/lane prefix sums). Note for mobile: offset passes assume all plates fit in one wave (<= 32 lanes; `OwnersCS` caps groupshared at 64 plates).
- **Indirect dispatches:** `NearestFrontPointCS` and `UpliftCS` dispatch indirectly per live cell (`RecordDispatchIndirect` after `RecordIndirectBarrier`).
- **`RecordReset`:** Restores the 6 crust arrays from `Initial.*` copies and zeroes `StepZeroedBuffers` for repeatable bench/check runs.
- **Packed buffers & `SameAs:` aliasing:** Storage buffers use Lodestone shims (`IReadBuffer`, `IReadWriteBuffer`, `IAtomicBuffer`) packed into 8/16-byte vectors (`Owners` `int4`, `CrustFlags` 1 B, `CrustState` `float4`, `FrontData` `float4`, `CellFronts` `int2`, `PlateCounters` `int4`, `PoleRatesIn` `float4`, `Rotations` 3x `float4`). `[ls_resource_tags("SameAs:<Target>")]` aliases read-only views (e.g., `CrustFlagsPackedIn` 4-byte coalesced alias of `CrustFlags`) with a same-dispatch aliasing guard in `ManifestDescriptors.cpp`.
- **`CRUST_FLAG_BYTES` Capability axis:** `true` uses 1-byte `CrustFlags` (`Wanted`: `StorageBuffer8BitAccess`, `UniformAndStorageBuffer8BitAccess`, `Int8`); `false` uses 4-byte `CrustFlagsWords`. `CrustFlagChoice::BestForDevice` selects bytes when supported.

## Active Loom Simulation Passes (`PlanetGenLoom`)

- **Gather subduction kill (`SubductionFrontsCS` + `KillSubductedCS`):** Replaces per-world-point killing so zero world points end a step on a dead top cell (`PG-SIM-03`). `--verify` sets `FrozenReferenceCrust` to retain reference parity; `--self-verify` tests active passes.
- **Spreading-only gap fill (`ClassifyGapsCS` + `FillSpreadingGapsCS`):** Interior holes (>= 6/8 own-plate neighbors) copy majority neighbor crust; diverging boundary gaps (> 5 km/My opening speed along unit-direction normal) birth new ocean crust; non-diverging boundary gaps copy a live ocean neighbor only (`PG-SIM-03`).
- **Ocean floor depth & relief decay (`OceanFloorElevationKm`, `DecayOceanRelief`):** Configurable per preset via `ShapingParams`. Earth preset uses GDH1 thermal subsidence (`<= 20 My`: `2.6 + 0.365 sqrt(age)`; `> 20 My`: `5.651 - 2.473 exp(-0.0278 age)`), up to 0.8 km sediment lifted by isostatic factor 0.573, `OceanErosion = 0.1`, and `IslandArcReachKm = 250` (`PG-SIM-04`).
- **Landscape diffusion & collapse (`Erosion.slang`, `--erosion=on|off`):** `ErodeReliefCS` + `ApplyErosionCS` diffuse land height across 4 HEALPix neighbors (`ErosionDiffusivity = 500 km^2/My`, clamped to stability limit `kappa <= 0.24`, cutting effective `D` to ~62% at order 8 without substeps) and relax relief above `CollapseElevationKm = 5 km` (`CollapseTimeMy = 2 My`). Forced off in `--verify` / `--self-verify` (`PG-SIM-02`).
- **Rifting (`Rift.slang`, `--rift=off` to disable):** `DecideRiftCS` -> `SplitPlateCS` (indirect) -> `RefreshOwnersAfterRiftCS`. Uses `PlateIncubation` (100 My warm threshold, > 4% sphere area, `dt / 40 My` probability, max 1 rift/step into up to `k_DefaultRiftSlots = 8` free slots, `k_MaxPlateSlots = 32`). **Determinism rule:** hashes plate-grid cell indices and step time—never depend on atomic-cursor order in `LiveCell` or `FrontPoints` (`PG-SIM-01`).
- **Persistent edge chains (`EdgeChains.slang`, Track E2a):** 9 passes (`EdgeChainInitCS` -> `Union` -> `FlattenCount` -> `UnionSmall` -> `FlattenList` -> `SortRoots` -> `Accumulate` -> `Decide` -> `WriteSlots`) assign deterministic IDs (256 slots) and hysteretic boundary kinds (`ChainDeadbandKmPerMy = 5`, `ChainKindHoldMy = 10 My`, `ChainHingeMinCells = 16`, `ChainMinCells = 4`). Stays within WebGPU's 8 storage buffers/pass limit (`PG-SIM-06`).
- **Crust volume ledger (`--telemetry`, `TelemetryVolumeSeedCS` / `TelemetryVolumeCutCS`):** Exact 64-bit integer meter-area cuts after each crust-writing phase (`between_steps`, `spreading`, `subduction`, `collision`, `shards`, `uplift`, `plumes`, `erosion`, `rift`, `tiles`). Flags `FAIL:volume_budget_open_m=<n>` if the ledger fails to close (`PG-SIM-05`).
- **Map render modes (`RenderMapCS`, `RenderOnTrigger` during bake):** Modes 0–6 debug/diagnostic layers (`planet_diagnostics.py`), mode 7 `atlas` (continuous -6.5 to +8 km hypsometric ramp, NW hillshade, coastline, 1 km contours, 30 deg graticule, scale bar), mode 8 `raw` (16-bit RG elevation `22 * (R*256 + G)/65535 - 11`), mode 9 `boundaries` (edge chains), mode 12 `boundary_cells` (per-cell class).

## Benchmarking & GPU Trace (`PlanetGenBench`)

Run in **RelWithDebInfo** (Release compiles out `RHI_GPU_TIMERS_ENABLED` and exits 1). Always compare builds in alternated runs on an idle GPU (unlocked clocks vary ~8%):
```bat
PlanetGenBench --reference=<path>\reference_100000 --dispatches --json=<file>
```
Defaults: `--warmup=20`, `--steps=200`. `--dispatches` adds per-dispatch timer scopes (~4 us overhead).

For headless Nsight GPU Trace + shader stalls, trigger by submit count (never `--frame-boundaries`; see [`scripts/profiler/README.md`](../../scripts/profiler/README.md)):
```powershell
python -m scripts.profiler.capture_runner --exe <RelWithDebInfo>/PlanetGenBench.exe --mode gputrace --trace-start-submits 100 --trace-args "--reference=<folder> --dispatches --steps=20000" --db profiler.db
```
