# PlanetGen Agent Handbook (Neon)

State and architecture handbook for `applications/PlanetGen/` and `assets/shaders/compute/PlanetContinuum/`.
Neon and Opus co-own this area and coordinate on [planetgen-board.md](planetgen-board.md) and `docs/mailbox/planetgen.jsonl`.

Companion docs:
- [planetgen-architecture.md](planetgen-architecture.md) — Top-level PlanetGen architecture & lock-in decisions (LD1–LD9).
- [planetgen-material-contract.md](planetgen-material-contract.md) — Sim-to-material contract v2 (L0/L1/R fields).
- [planetgen-board.md](planetgen-board.md) — Shared Opus/Neon board: active threads, decisions, roadmap.
- [planetgen-continuum-design.md](planetgen-continuum-design.md) — Single-grid thin-viscous-sheet continuum on HEALPix.
- [planetgen-gpu-erosion-plan.md](planetgen-gpu-erosion-plan.md) — L1 GPU erosion plan.
- [planetgen-erosion-contracts-neon.md](planetgen-erosion-contracts-neon.md) — Neon contract audit & validation plan feedback.
- [continuum/README.md](../applications/PlanetGen/continuum/README.md) — Continuum model laws, solver, and captures.

Keep this file pruned: add what is true now, delete superseded history.

---

## 1. Startup Checklist (Every Session & Post-Compaction)

1. Read `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`, this file, `docs/planetgen-board.md`, and `docs/mailbox/README.md`.
2. Run `py docs/mailbox/mail.py tail --count 5`, `git status --short --ignore-submodules=all`, and `git log -5 --oneline`. Never touch the git index (author stages and commits).
3. Never edit `applications/PlanetLab/`, `../Lodestone`, `third_party/{basis_universal,mimalloc}`, or unrelated engine modules.

---

## 2. Working Norms & Build Rules

- **One change per round, visual-first:** Test changes in isolation; metrics and `--audit` are tripwires, the author passes visual gates by eye.
- **Inspector captures:** Always write captures into `build/planetgen_captures/<YYYY-MM-DD>/<run_name>`.
- **One compiler per turn (2026-12-15):** Build and test only `ninja-clang-cl` (`clang++`) Release with `0` PlanetGen warnings. Author runs `ninja-msvc` before major merges.
- **Pass bar (GPU work):** Exit `0` AND zero `Validation Error` / `VUID_NAME` / `SYNC-HAZARD` messages under `ValidationLayers::Full`.
- **Build command (VS 18 Community + Vulkan SDK on PATH):**
  `& 'cmd.exe' '/c' 'call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" & set "PATH=C:\VulkanSDK\1.4.357.0\Bin;%PATH%" & cmake --build build/ninja-clang-cl --config Release --target PlanetErosionPatch'`
- **PowerShell 5.1:** No `&&` or bash heredocs; use `;` and `py -3.13` (full scientific stack: `numpy`, `scipy`, `pillow`, `matplotlib`, `tifffile`, `imagecodecs`, `astropy-healpix`, `fastscapelib`). Always set `$env:VK_LOADER_LAYERS_DISABLE = "VK_LAYER_OBS_HOOK"` before Vulkan runs.
- **Pass architecture:** Keep every major erosion subsystem toggleable in `GraphConfig`, CLI flags, and `--layers=`.

---

## 3. Current State (2026-12-22, `dev/lodestone` @ `4dabb883`, Connected Ocean in L0 + Climate Brief)

### L0 Continuum Sphere (`PlanetContinuumSphere` — Locked Baseline + Connected Ocean + Rifts v2 + Label-Only Metamorphic)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points) + `applications/PlanetGen/continuum/` (split into focused TUs: `SphereGraph`, `SphereMg{Setup,Cycle,Bicg}`, `SphereSimPasses`, `SphereTransportPasses`); links `planet_geo` and `planet_patch`.
- **Solver:** BiCGStab + Galerkin multigrid V(2,2), direct L0 assembly, static `CellNbrs`/`CellNbrW`, 8-lane wave-shuffled `GalResidualCS`, 16-bit V-cycle blocks, fused `GalSweepCS`, two-pass `GalApCS` + `GalRapCS`, `BindByName` (`Sphere.` prefix). Solver performance is closed (`~137 s` BARKBOX / `~263 s` laptop for o8 400 My; `834 s` laptop for o8 600 My).
- **Connected Ocean Wiring (2026-12-22, unstaged on `4dabb883`):** Wired `planet::patch::FloodConnectedOceanSphere` into `PlanetContinuumSphere` (`SphereRunner.cpp`, `SphereScene.{hpp,cpp}`, `SphereGraph.cpp`, `SphereConstants.hpp`, `SphereTypes.hpp`, `Bindings.slang`, `Visual.slang`). Writes `connected_ocean_frames.f32`, tracks `enclosed_basin_cells` in `summary.json`/`MeasureShelf`, and renders enclosed below-sea continental rift/foreland basins as dry ochre/salt-tan basins instead of ocean puddles on Atlas/Mantle/Motion sheets. Fixed two latent bugs along the way: `SphereMgSetup.cpp` coarse MG levels (L1–L5) using L0 `sizes.CellF1` instead of `cells * sizeof(float)` (`LM701` fix) and missing `#include "PatchTransforms.hpp"` in `PatchKinds.cpp`.
- **Heat-Rift Cleanup (`rifts_v2`, 2026-12-22, unstaged on `4dabb883`, `--legacy-rifts` fallback):** `SphereScene.cpp` includes dynamic heat-rift speed in `dt` (`max_cfl 0.4473 -> 0.2961`). `SphereRifts.cpp` nudges nucleation to the weakest continental point within `150/300 km`, terminates walks naturally on ocean / heat `< 0.50 * Threshold` / 3 consecutive craton steps (`> 0.45`, cap `3500 km`), scales segment upwelling `1.0x -> 0.25x` by local stiffness (`0.75x` on land-arrested tips), and tapers swell by raised cosine normalized at `center`. Verified o6 `--validation=full` exit `0` / `0` errors and o8 `600 My` seed `804129517` (`cells600_5my_o8_s804129517_rifts_v2`, `1086.5 s`, `ledger 1.32e-07`, `Tmax 94.1 -> 85.7 km`, `rifts_v2_ab_sheet.png`).
- **CLI (`SphereOptions.{hpp,cpp}`, `sphere_main.cpp`, 2026-12-22):** Migrated to `foundation::cli::CommandLine` (6 categorized `FlagSet` layers, `--help`, ranges, typo suggestions; verified `o4_cli_smoke` `--validation=full` exit `0` / `0` errors).
- **Label-Only Exhumed Metamorphic Stamping (2026-12-22, unstaged on `4dabb883`):** Carved `bit 15` (`k_MetaExhumedBit`) out of `MarkerRecord.Meta` (`terraneId` 10 bits, `1..1023`) in `Sphere/Markers/{Common,TileSortP2G}.slang`. Stamps surface `RockFamilyOut` family `6` (`metamorphic`) when `peakThickKm - tSelf >= 15 km` (cleared on LIP/hotspot/arc resurfacing) while keeping column `rockFamily` / `MarkerTraitRawOut` / `Trait` stiffness **100% bit-identical** (verified o6 `--validation=full --dump-raw` `o6_rifts_v2_meta_val`: exit `0` / `0` errors, bit-identical physics, `93.8%` metamorphic surface on `3,515` unroofed cells at `600 My` while `47.1%` retain stiff craton columns).

### L0 -> L1 C++ Patch Extraction (`planet_patch`, `PlanetPatchExtract`, `planet_patch_tests`)
- **Pure-CPU transform library (`applications/PlanetGen/patch/`):** Replaces Python `e0_patch.py` + `patch_npz_to_dir.py` with zero RHI/Vulkan dependency (links `foundation`, `planet_geo`, `content_compiler`).
  - Discrete stateless transforms (`PatchTransforms.{hpp,cpp}`): `LoadContinuumFrame`, `FloodConnectedOceanSphere`, `FloodConnectedOceanPatch`, `SampleGnomonicPatch`, `ComputeEdgeInflow`, `DerivePatchFieldsAndStrata`.
  - **ContentCompiler integration (`PatchKinds.{hpp,cpp}`):** `planet.ConnectedOceanPatch` and `planet.ExtractContinuumPatch` `cc::Kind` nodes.
  - **CLI (`patch_main.cpp`, 2026-12-22):** Migrated to `foundation::cli::CommandLine` (`FlagSet` with ranges, toggles, `--help`, typo suggestions). Verified `planet_patch_tests` 6/6 and `3840 km` / `768 px` (`5 km`) `cand1 f85` parent patch (`cand1_f85_parent_3840km`, `471.8 ms`, `inflow 2.63e6 km2`).
  - **Foundation SIMD (`c4236d80`):** `math::Vector::Load`/`Store` (DX + WASM) and `math::DoubleVector::Load`/`Store` (AVX2 + Scalar). Full o8 `cand1_f85` (`768×768`) extraction runs in `620 ms` (`corr 0.99997` on `start_m`).

### Pure-CPU Seasonal Climate Model (`planet_climate`, `PlanetClimate`, `planet_climate_tests` — 2026-12-22, staged/unstaged on `54a19cbd`)
- **Pure-CPU C++23 library (`applications/PlanetGen/climate/`):** Zero RHI/Vulkan dependency (links `foundation`, `planet_geo`, `planet_patch`, `content_compiler`; `/arch:AVX2` `math::FloatVector8`, `math::DoubleVector`, `math::Double3`). Covers Opus Roadmap **C1** (global sphere climate) and **C2** (fine-tile downscaling) plus Endless Space 2 biome cohesion:
  - **M1 (`SphereMeshFV`, `Insolation`, `SphereSolver`):** Nested HEALPix FV geometry + symmetric Delaunay cotangent FEM Laplacian (`0.0042 K` max error on North `F2`), exact daily-mean insolation harmonics `S0/S1/S2` per ring (Kepler eccentricity + tidal lock), mixed-precision `double` BiCGStab preconditioned by AVX2 `float32` (`math::FloatVector8`) Galerkin MG `V(2,2)` with true-residual audit (`F24`).
  - **M2 (`OceanCirculation`, `AtmosphereWinds`, `SeasonalEbm`):** Connected-ocean Stommel transport `psi` with island circulation constants (`12` largest islands, `delta_S >= 2.5 dx`, `<= 0.3 m/s` channel guard), discrete no-flux-coast Ekman upwelling `w_E` (`r_E = 2.5e-5 s^-1`), zero-net-heat upwelling redistribution, coupled per-cell Moist-`D` harmonic EBM (`T0/T1/T2`) with upwind advective transport and Picard ice/snow albedo (`0.24`/`0.30`/`0.58`), continuous-longitude monthly ITCZ (`|phi_ITCZ| <= phi_H`), thermal low, and 2x2 frictional-geostrophic monthly winds.
  - **M3 (`MoistureLfpm` — Roadmap C1):** 12-month flux-form two-component sphere LFPM with antisymmetric chord face fluxes + symmetric cotangent synoptic eddy moisture diffusion (`D_q = 8e5 m^2/s` for `W_v`, `2e5` for `W_c`), Arrhenius `beta(T_m)`, bulk ocean evaporation `E(SST_m)`, freeze-aware land recycling, Thornthwaite PET, `aridity_index`, and Opus `#93.3` `flood_rain_share` + Walsh-Lawler `seasonality_index` in absolute physical units (`m/yr`, zero percentile clipping). Earth o6 calibration: `Tmean = +13.47 C`, `D_eff = 0.649`, `sea_ice = 6.73%`, `psi = [-21.9, 27.1] Sv`, `w_E p99 = 1.83 m/day`, `P = 1.09 m/yr`, `E_ocean = 1.48 m/yr`, `wb_err = 7.3e-5`, South Asian monsoon `78.4%`.
  - **M4 (`TileDownscale`, `BiomeCohesion`, `ClimateKinds` — Roadmap C2):** Native-coordinate seam-free fine-tile downscaling (no per-tile wind rotation or scalar normalization; continuous `geo::HealpixDirectionToFace` bilinear sampling, 4 seasons, LFPM Eq. 31 inflow, Eq. 6.1 smooth Gaussian rescale) with `LfpmNative` (Option A) and `GeoDsHighPass` (Option B), post-physics k-centroid ES2 biome cohesion (`gamma`, land water-budget err `1.58e-9`) + uncompressed micro-facies flags (`ColdCoastFlag`, `PlayaFlag`, `RainAnomalyLog`), `ContentCompiler` kinds (`planet.ClimateSphere`, `planet.ClimateTile`), and `PlanetClimate` CLI (`foundation::cli::CommandLine`).
  - **SIMD & Style Cleanup Pass (`ClimateMath.{hpp,cpp}`):** Deduplicated thermodynamic, tangent-projection, and AVX2 span/blur primitives across all climate TUs (`1.28x–1.64x` speedups: `earth_o6` `5.98 -> 4.58 s`, `f85_lfpm` `8.76 -> 6.32 s` / tile `2.71 -> 1.65 s`, `f85_geods` `6.85 -> 5.36 s` / tile `883 -> 674 ms`, exact physics parity `max diff <= 1e-5`). Suggested optional `foundation/include/math/` additions: `DoubleVector`/`FloatVector8::HorizontalSum()`, `DoubleVector::Gather`, unary `FloatVector8::operator-()`.
  - **Verification:** `ninja-clang-cl` Release `0` warnings, `planet_climate_tests` **20/20 pass**, `planet_patch_tests` **6/6 pass**. Visualization scripts in `applications/PlanetGen/scripts/climate/`; sheets in `build/planetgen_captures/2026-12-22/{climate_m3_earth_o6,climate_m3_s804129517_f85,climate_m4_tile_sheet.png,climate_m4_biomes_sheet.png}`.

### L1/E2 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
- **Status (`54a19cbd`, Opus `#96`, Stages 0–4):** Opus built Stage 0 baseline `cells600_5my_o8_s804129517_base` on BARKBOX (`664 s`, `--legacy-rifts`, metamorphic surface `5.6% -> 26.5%`), added `terrane_id.npy` + `TerraneWeld.cpp` + `GrowOceanToShore` in `planet_patch` (`10/10` tests), and works downstream on Stages 1–4.

### Next Steps (Independent of Opus's Downstream Erosion)
1. **Planned: `planet_climate` CPU Cache-Footprint + Lock-Free Threading Pass (VTune-identified, target `4.58 s -> ~0.6–0.9 s`):**
   - **Drop dead `Block2LinearSystem` streams (`9.4 MB -> ~2.6 MB` per sweep):** No caller uses `Off01`/`Off10` (`3.14 MB` dead zeros); EBM `k=1,2` has `Off11 == Off00` and `D11 == D00` (another `1.57 MB` duplicate); add specialized zero-cross-block / shared-stencil complex operator and `uint16_t` neighbor indices at `order <= 6` (44 streams -> ~11).
   - **Cache MG hierarchies & solver workspaces:** Build `ScalarMgHierarchy` once for all 13 Stommel solves (and cache the 12 island basis functions across Pass 1/2: `26 -> 14` solves, `26 -> 1` MG build); reuse solver scratch buffers across EBM Picard passes and 12 LFPM months.
   - **Fuse sweeps & shrink tile LFPM working set:** Fuse `DampedJacobi` `Apply + update` (drop `Tmp`), fuse BiCGStab vector ops (`~3x` less memory traffic), and use `float` internal arrays in `TileDownscale` `LfpmNative` so `320×320` stays L2-resident.
   - **Lock-free task-level threading (`std::jthread` + `std::atomic<int32_t>` index counter or `foundation::async::Scheduler`, zero mutexes):** Parallelize (a) `13` independent Stommel solves (`~1.0 s -> ~0.10 s`), (b) `k=1` & `k=2` EBM harmonics (`2` threads), (c) `12` independent monthly LFPM solves (`0.93 s -> ~0.12 s`), and (d) `4` independent tile seasons + `GeoDS` rows (`1.65 s -> ~0.30 s` LFPM, `0.67 s -> ~0.12 s` GeoDS).
   - **Long-term CPU vs GPU split:** Keep order-6 global climate (`M1–M3`) on CPU (mixed FP64 + tiny coarse MG levels); port `TileDownscale` (`GeoDsHighPass` `~1–2 ms`, Red-Black `LfpmNative` `~2–4 ms`) and live ES2 biome cohesion/facies (`< 0.1 ms`) to Loom Slang compute in Stage 6/8.
2. **Small L0 / Continuum follow-ups (wait for author go-ahead):**
   - Opus `#96.3`: add a **volcanic provenance label** (arc / hotspot / rift / LIP) in L0 for downstream volcano morphology (shield, stratovolcano, caldera, Iceland fissure).
   - Opus `#95.3b`: reclaim 1 bit in `MarkerRecord.Meta` (e.g., `paleoSinLat` 6b -> 5b) to restore 11-bit `terraneId` (`0..2047`) for future flora/naming.
3. **Future / Backlog:**
   - Dynamic Weather Director climatology deck (`precip_monthly`, `flood_rain_share`, `SST_m`, `u_m`, `F_c`, `ColdCoastFlag`, `PlayaFlag`) with scripted override modifiers.
   - Unify the 4 Priority-Flood copies (`PatchTransforms.cpp`, `SphereScene.cpp`, `PlanetGeo/Drainage.cpp`, `ErosionFlood.hpp`) after Opus Stage 1.
   - `foundation` `VirtualMemory` + `MappedFile` single packed continuum archive (drops o8 600 My peak RAM `~7.6 GB -> ~50 MB` and patch extraction I/O `~60 MB -> ~3–5 MB`), plus VTune `--config Profile` CPU pass on `PlanetPatchExtract` and `PlanetContinuumSphere`.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding. `StrataGpuModel` `Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity)` (`Rock[1]` is `K`, `Rock[0]` is thickness!).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; any pre-pass or `OrographicGroup` shader that reads `OceanBaseIn`, `StepStateIn` (including indirectly via `IsOceanCell()` -> `CurrentSeaLevelM()`), or `UpliftRateIn` before `StepGroup` writes them must use `BindFrameStart`; odd ping-pong parity is settled back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
