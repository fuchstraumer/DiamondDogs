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

## 3. Current State (2026-12-22, `dev/lodestone` @ `9a8185fb`, Order-8 Climate + MappedFile/.pcon + Widened Markers)

### L0 Continuum Sphere (`PlanetContinuumSphere` — Locked Baseline + Connected Ocean + Rifts v2 + Label-Only Metamorphic)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points) + `applications/PlanetGen/continuum/` (split into focused TUs: `SphereGraph`, `SphereMg{Setup,Cycle,Bicg}`, `SphereSimPasses`, `SphereTransportPasses`); links `planet_geo` and `planet_patch`.
- **Solver:** BiCGStab + Galerkin multigrid V(2,2), direct L0 assembly, static `CellNbrs`/`CellNbrW`, 8-lane wave-shuffled `GalResidualCS`, 16-bit V-cycle blocks, fused `GalSweepCS`, two-pass `GalApCS` + `GalRapCS`, `BindByName` (`Sphere.` prefix). Solver performance is closed (`~137 s` BARKBOX / `~263 s` laptop for o8 400 My; `834 s` laptop for o8 600 My).
- **Connected Ocean, Rifts v2, CLI, & Label-Only Metamorphic (merged in `9a8185fb`):** Connected ocean (`FloodConnectedOceanSphere`), `rifts_v2` (`--legacy-rifts` fallback), `foundation::cli::CommandLine`, and label-only exhumed metamorphic stamping (`k_MetaExhumedBit`) are all merged.
- **Widened 48-Byte `MarkerRecord`, Volcanic Intensity, & 4 Lagrangian Histories (2026-12-22 to 2026-12-23):**
  - Widened `MarkerRecord` (`Bindings.slang`, `Sphere/Markers/{Common,Allocator,TileSortP2G}.slang`, `SphereConstants.hpp` `k_MarkerRecordBytes = 48`): keeps 6-bit `paleoSinLat`, widens `terraneId` to 16 bits (`0..65535`), adds 3-bit `volcSource` (`0=none, 1=arc, 2=hotspot, 3=rift, 4=LIP`), 3-bit `metaGrade` (`0=none, 1=greenschist, 2=amphibolite, 3=granulite, 4=hornfels`), 4-bit `orogenyCount` + 1-bit `inOrogeny` hysteresis (`Meta[5..9]`), `VolcHalfs` (`lo f16 = lastEruptionTimeMy`, `hi f16 = volcIntensity`), `CoverHalfs` (`lo f16 = warmCarbonateMy`, `hi f16 = coolClasticMy`), and `TectHalfs` (`lo f16 = lastOrogenyTimeMy`, `hi f16 = peakExtension` $\ln\beta$).
  - Active continental rift volcanism (label-only in `TileSortP2G.slang` when `6 < T < 42 km`, `div(v) > 0.025 / My`, `damage > 0.15`) stamps `k_VolcSourceRift` (`3`); arcs gate on `capFactor > 0.01`. All 4 new histories are label-only (`Trait` bit-identical).
  - Streams 33 channels into `continuum.pcon` (added `vel_east`, `vel_north`, `vel_div`, `volc_source`, `last_eruption_my`, `volc_intensity`, `meta_grade`, `orogeny_count`, `last_orogeny_my`, `warm_carbonate_my`, `cool_clastic_my`, `peak_extension`). Verified o6 `--arc-v2 --validation=full` exit `0` / `0` messages (`ledger = 6.90e-09`), o7 `425 My` bit-exact tectonics (`Tmax = 82.87`, `land = 30.5%`, `ledger = 2.66e-08`, `marker_hist4_o7_4panel.png`), and Nsight GPU Trace (`o7`, `28.5 ms` step: MG solver ~`85%`, `MarkerStepGroup` ~`4.4%` / `1.25 ms`, `--arc-v2` `< 0.1%`).
- **Slab-Geometry Volcanic Arc Band (`--arc-v2`, Opus `#106`, 2026-12-23, unstaged on `bfe5055f`):**
  - Added opt-in `--arc-v2` (default `false` for bit-exact legacy parity), `--slab-depth-km` (default `105.0`), `--slab-dip-deg` (default `35.0`), and `--arc-band-width-km` (default `45.0`) in `SphereOptions.cpp`, `SphereTypes.hpp`, `SphereGraph.cpp`, `SphereScene.cpp`, `SphereRunner.cpp`, `Bindings.slang`, `Common.slang`, `Ocean.slang`, and `TileSortP2G.slang`.
  - Widened `ArcA`/`ArcB` to `float2` (`seedStrength`, `marginDistKm`), propagates an exact geodesic min-distance wavefront in `ArcPropagateCS` with upwind strength blending (`ArcPropPasses` scaled to `ceil(1.42 * (peak + 2.5 * width) / dx)`), and shapes both `ArcDepositCS` and `MarkerTileSortAndP2GCS` via `EvaluateArcStrength` (`0.5 * seed * exp(-0.5 * ((d - depth/tan(dip)) / width)^2)`).
  - Verified `ninja-clang-cl` Release `0` warnings, o6 `--validation=full` exit `0` / `0` messages (`ledger=2.39e-09`), o6 `600 My` bit-exact legacy parity (`Tmax=80.6174`, `land=0.2730`, `ledger=6.014558e-08`), and o7 `425 My` 4-way sweep (`arc_v2_o7_4panel.png`): `T < 20 km` `p10/p50/p90` moves from `51/102/155 km` (`47%` land, shore `p50=53 km`) in legacy to `51/110/204 km` (`dip=45°`), `52/147/233 km` (`dip=35°`, `70%` land, shore `p50=102 km`), and `134/209/304 km` (`dip=25°`, `89%` land, shore `p50=132 km`).
- **`foundation::io::MappedFile` & Packed `continuum.pcon` Archive (2026-12-22, unstaged on `9a8185fb`):**
  - Added Win32 memory-mapped file `foundation::io::MappedFile` (`foundation/include/io/MappedFile.hpp`, `foundation/src/io/MappedFileWin32.cpp`; `foundation_tests` 4/4 pass).
  - Added single-file `DDPCON01` archive (`applications/PlanetGen/patch/ContinuumArchive.{hpp,cpp}`, 64-byte header + 64-byte channel entries, contiguous per channel, zero-allocation `noexcept` lookup, zero-copy `ReadFloatFrameView`).
  - `SphereRunner.cpp` streams frames directly into `continuum.pcon` (removes `~7.6 GB` `Captured*` RAM buffers); `PatchTransforms.cpp` and `continuum_inspector.py` (`numpy.memmap`) support `.pcon` with full legacy `.f32` fallback (`planet_patch_tests` 12/12 pass).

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
  - **Order-8 & `--obliquity=0` Solver Fixes (2026-12-22, merged in `852456d2`):** Fixed Stommel `10^15` Dirichlet-vs-ocean row scaling (`CellAreaM2 / frictionR`), switched Stommel `beta * dpsi/dx` to upwind M-matrix, added `CoarseOffScale = 0.5f` for 2nd-order EBM + W-cycle (`UseWCycle = true`, `CoarsestOrder = 1`) for Stommel, and fixed `--obliquity=0` (`Insolation.cpp` exact zero `S1/S2`, `SolveHarmonicPair` `<= 1e-6f` fast path, `SolveBlock2` `k_Tiny * rhsNorm^2`).
  - **Phase 1 Performance + Lock-Free Threading Pass (2026-12-22):** Dropped dead `Off01`/`Off10`, added `SharedOffDiagonal` for EBM harmonics, split read-only `ScalarMgHierarchy`/`Block2MgHierarchy` from per-thread workspaces, fused `DampedJacobi` (dropped `Tmp*`) + `Residual` + BiCGStab vector sweeps, cached `StommelOceanCache` across A3/A9, switched `TileDownscale` `LfpmNative` to 8-wide `float`, and added zero-mutex `ParallelFor` (`std::jthread` + `std::atomic<int32_t>`). Results: `earth_o6` `4.58 -> 1.03 s` (`4.4x`), `f85_o6` `lfpm` tile `1.65 -> 0.48 s` (`3.4x`), `geods` tile `0.67 -> 0.18 s` (`3.7x`), `f85_o7` `81.0 -> 6.97 s` (`11.6x`), `two_island o8` `155.6 -> 44.8 s` (`3.5x`, `corr = 1.00000000` parity).
  - **Phase 2 Interior Rainfall Calibration & High-Obliquity Wind Fixes (2026-12-22):** Calibrated `ContinentalityLengthKm = 800.0` and `RecycleScaleHeightKm = 4.5` (`Earth o6` land mean `0.451 -> 0.655 m/yr`, `s804129517 f=85` o6 `0.475 -> 0.694 m/yr`, o8 `0.464 -> 0.667 m/yr` at `1.0x`, `0.720 m/yr` at `2.0x`). Exposed `--rain-reach` (`0.05..20.0`), `--land-recycling` (`0.0..0.95`), and `--recycle-elev-km` (`0.25..50.0`) on `PlanetClimate` and `GenotypeParams`. Fixed high-obliquity (`30°–90°`) banding and polar seams in `AtmosphereWinds.cpp` (polar `|sin(lat)|` `0.80..0.98` taper on `itczDeg(lon)`, softmax MSE latitude + algebraic `x/(1+(x/L)^4)^(1/4)` saturation, and smooth `T_eq - T_pole` regime blend to global thermal monsoon; verified on `obliq_sweep_r2_o6_10panel_v2.png`).
  - **Phase 3 VTune-Driven `SphereSolver` Memory-Layout, `CpuTopology` P-Core Pinning, & Zero-Init Sweep Fast Path (2026-12-23, unstaged on `4dba1a27`):** Analyzed author's `r021ue` (uarch, o8) and `r020tr` (threading, o7) captures (`85.3%` E-core scheduling at `1.74 GHz`, `SQ Full 75.8%`, `DRAM BW 85.1%`, `IPC = 0.13`, `1–2` thread EBM). Landed:
    - `foundation::threading::CpuTopology` (`PhysicalCoresOnly::{Invalid,True,False}`, span accessors, `PinCurrentThread`, `ScopedThreadPin`) with Win32 (`GetSystemCpuSetInformation` / `SetThreadSelectedCpuSets`) and Unix/Linux (`sysfs` + `pthread_setaffinity_np`) backends (`foundation_tests` `CpuTopologyTest` 3/3 pass), wired into `ClimateMath::ParallelFor`, `SphereSolver::SolverTeam`, `SeasonalEbm`, and `MoistureLfpm`.
    - `SphereSolver.{hpp,cpp}`, `ClimateTypes.hpp`, `SeasonalEbm.cpp`: AoSoA-8 `PackedScalarLevel`/`PackedBlock2Level` (36 streams -> 7), interleaved `(x0, x1)` `X01`/`Scratch01` (2x fewer neighbor cache-line fills), fused `ResidualAndRestrictScalar`/`ResidualAndRestrictBlock2`, zero-mutex `SolverTeam` (`std::jthread` + `std::atomic<int32_t>::wait`/`notify_all`) lifting EBM `T0` (`8` threads) and `T1/T2` (`2x4 = 8` threads), and zero-initial-guess Sweep 1 fast path (`x == 0` -> `omega * InvD * rhs`, skips `Nbr`/`Off`/`Gather` and redundant `X` `memset`; `todo-ship` logged for row-scaled `fp16` F16C `Off`).
    - Follow-up VTune (`r024ue` vs `r021ue`): `325.5 -> 61.8 s` (`5.27x`), E-core clockticks `85.3% -> 0.0%`, total clocks `1,679.5 -> 605.9 B` (`2.77x`), CPI `3.931 -> 1.441`, P-core L3 Bound `30.1% -> 14.4%`, `DampedJacobiBlock2` IPC `0.13 -> 0.50` (`3.85x`). Direct Release runs (`s804129517 f=85`, bit-identical parity `corr = 1.0000000000`, `max_diff = 0.000e+00`): o7 `5.80 s` (`m2 3.20 s`, `m3 2.15 s`), o8 `m2 18.52 s` (`-27.7%` vs `25.61 s` baseline), `planet_climate_tests` **22/22 pass** (`1.23 s`), `0` warnings in Release & Profile.
  - **Phase 4 Eady Baroclinic Storm Tracks (`#105`, 2026-12-23, unstaged on `1cecf40b`):** Added monthly Eady baroclinic storm-track mixing & land frontal/orographic condensation (`--storm-track`, default `1.0 = physical`, `0.0 = exact legacy off`) in `MoistureLfpm.cpp`, `ClimateTypes.hpp`, `ClimateIo.cpp`, and `climate_main.cpp`, vectorized with 8-wide `FloatVector8`/`IntVector8` (`BuildStormGeometry`, `ComputeMonthlyBaroclinicIndex`, `AssembleDiffusionStencil`). Verified `planet_climate_tests` **23/23 pass** (`5.16 s`), Earth o6 land mean `0.662 -> 0.796 m/yr` (Seattle `0.68 -> 0.88 m/yr`, 4-mo share `64.7% -> 48.4%`; Mumbai stays `80.9%` monsoon), and `s804129517 f=85` o6 (`--obliquity=35 --rain-reach=10 --land-recycling=0.85`): PNW-like land (`>=0.6 m/yr`, `<55%` 4-mo) `6.2% -> 14.3%` at `1.0`, `wb_err = 0.0123%` (`storm_track_f85_o6_8panel.png`). Also confirmed `#105.4` seasonal lag is `m=0` Dec 21 solstice convention + `18%` maritime land fraction at `45–60° N` on `f85` (not a land heat-capacity bug).
  - **Verification:** `ninja-clang-cl` Release `0` warnings, `planet_climate_tests` **23/23 pass** (`5.16 s`), `planet_patch_tests` **12/12 pass**, `foundation_tests --gtest_filter=*MappedFile*` **4/4 pass**, `foundation_tests --gtest_filter=*CpuTopology*` **3/3 pass**. Visualization scripts in `applications/PlanetGen/scripts/climate/`.

### L1/E2 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
- **Status (`54a19cbd`, Opus `#96`, Stages 0–4):** Opus built Stage 0 baseline `cells600_5my_o8_s804129517_base` on BARKBOX (`664 s`, `--legacy-rifts`, metamorphic surface `5.6% -> 26.5%`), added `terrane_id.npy` + `TerraneWeld.cpp` + `GrowOceanToShore` in `planet_patch` (`10/10` tests), and works downstream on Stages 1–4.

### Next Steps (Independent of Opus's Downstream Erosion)
1. **Planetary Genotype / World Meta-Descriptor (Author Design Direction, 2026-12-22):**
   - Replace Earth-hardcoded defaults across L0/Climate/Erosion with one high-level **Planetary Genotype Primitive** (low-dimensional physical descriptor + Endless Space 2 archetype presets):
     - **Body & Lithosphere:** `RadiusKm`, `GravityMS2`, `LithosphereTeKm` (crustal thermal state / stiffness), `LowerCrustWater` (dry blocky ranges vs ductile plateaus).
     - **Hydrosphere & Atmosphere:** `OceanFraction` (freeboard / sea level), `SurfacePressurePa`, `MeanMolarMassKgMol`, `GreenhouseA`, `WaterInventoryScale`.
     - **Orbit & Spin:** `S0`, `ObliquityDeg`, `Eccentricity`, `RotationRateRadS`, `TidalLock`.
     - **Biosphere:** `LandRecyclingMax` (barren regolith `~0.15` vs forest `~0.65` vs hyper-transpiring jungle `~0.85`).
   - Pure `ContentCompiler` transforms derive consistent physical `1.0` baselines for every downstream stage:
     - **L0 Continuum:** `--argand` ($\propto 1/g$), `Te`, `--channel-scale`, sea-level freeboard.
     - **L1 Climate:** $L_L$ (`ContinentalityLengthKm`) and $H_{\text{rec}}$ (`RecycleScaleHeightKm`) scaled from atmospheric scale height $H_a = R T / (\mu g)$ and pressure, plus Vladilo $D_{\text{eff}}$ and Hadley width.
     - **L1 Erosion:** Airy rebound ratio, base $K$, snowline / ELA.
   - Linear artist dials (`--rain-reach`, `--biome-gamma`, etc., `1.0 = physical`, unclamped wide range) multiply on top so artists can push any world toward ES2 single-biome or hybrid archetypes without breaking physical consistency.
2. **Future / Backlog:**
   - Analyze author's VTune capture of `PlanetClimate --order=8` (check L3/DRAM saturation vs thermal throttle across worker thread counts).
   - Long-term CPU vs GPU split: keep global climate (`M1–M3`) on CPU; port `TileDownscale` (`GeoDsHighPass` / Red-Black `LfpmNative`) and live ES2 biome shading to Loom Slang compute in Stage 6/8.
   - Dynamic Weather Director climatology deck (`precip_monthly`, `flood_rain_share`, `SST_m`, `u_m`, `F_c`, `ColdCoastFlag`, `PlayaFlag`) with scripted override modifiers.
   - Unify the 4 Priority-Flood copies (`PatchTransforms.cpp`, `SphereScene.cpp`, `PlanetGeo/Drainage.cpp`, `ErosionFlood.hpp`) after Opus Stage 1.
   - Optional `foundation/include/math/` additions (`DoubleVector`/`FloatVector8::HorizontalSum()`, `DoubleVector::Gather`, unary `FloatVector8::operator-()`).
   - VTune `--config Profile` CPU pass on `PlanetPatchExtract` and `PlanetContinuumSphere`.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding. `StrataGpuModel` `Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity)` (`Rock[1]` is `K`, `Rock[0]` is thickness!).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; any pre-pass or `OrographicGroup` shader that reads `OceanBaseIn`, `StepStateIn` (including indirectly via `IsOceanCell()` -> `CurrentSeaLevelM()`), or `UpliftRateIn` before `StepGroup` writes them must use `BindFrameStart`; odd ping-pong parity is settled back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
