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
- [planetgen-gpu-solver-plan.md](planetgen-gpu-solver-plan.md) — Unified GPU solver (`planet_gpu_solver`) & climate GPU port (`planet_climate_gpu`) plan (`dev/gpu-solver`).
- [planetgen-exoplanet-climate-migration-plan.md](planetgen-exoplanet-climate-migration-plan.md) — Exoplanet climate overhaul file-by-file diff & 8-phase roadmap (`Phase 0 -> Phase 7`, grounded in 27 briefed papers in `D:\docparse-storage\notes\2026-12-24-planetgen-exoplanet-climate-synthesis.md`).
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

## 3. Current State (2026-12-23, `dev/gpu-solver` branched from `dev/lodestone` after `#111`/`#112` commit)

### L0 Continuum Sphere (`PlanetContinuumSphere`)
- **Layout & Solver:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points) + `applications/PlanetGen/continuum/sphere/` (focused TUs: `SphereGraph`, `SphereMg{Setup,Cycle,Bicg}`, `SphereSimPasses`, `SphereTransportPasses`); links `planet_geo` and `planet_patch`. BiCGStab + Galerkin MG V(2,2), direct L0 assembly, 16-bit V-cycle blocks, fused `GalSweepCS`, `BindByName` (`Sphere.` prefix). Solver perf is closed (`~137 s` BARKBOX / `~263 s` laptop for o8 400 My; `834 s` laptop for o8 600 My). Connected ocean (`FloodConnectedOceanSphere`), `rifts_v2` (`--legacy-rifts` fallback), `foundation::cli::CommandLine`, and label-only exhumed metamorphic stamping (`k_MetaExhumedBit`) are all merged.
- **48-Byte `MarkerRecord`, Volcanic Intensity, & 4 Lagrangian Histories:**
  - `MarkerRecord` (`Bindings.slang`, `Sphere/Markers/{Common,Allocator,TileSortP2G}.slang`, `k_MarkerRecordBytes = 48`): 6-bit `paleoSinLat`, 16-bit `terraneId` (`0..65535`), 3-bit `volcSource` (`0=none, 1=arc, 2=hotspot, 3=rift, 4=LIP`), 2-bit regional `metaGrade` (`0=none, 1=greenschist, 2=amphibolite, 3=granulite`; no coarse hornfels overwrite), 4-bit `orogenyCount` + 1-bit `inOrogeny` hysteresis (`25 My` cooldown, `Meta[5..9]`, preserved across magmatic basement replacement), `VolcHalfs` (`lastEruptionTimeMy`, `volcIntensity`), `CoverHalfs` (exact dyadic `1/64 My` `uint16` + deterministic stochastic rounding for `warmCarbonateMy` and `coolClasticMy` on shallow `-0.6..0 km` shelves), and `TectHalfs` (`lastOrogenyTimeMy` `f16`, `peakExtension` `1/8192` `uint16` + stochastic rounding, damped on basin inversion).
  - Active continental rift volcanism (`6 < T < 42 km`, `div(v) > 0.025/My`, `damage > 0.15`) stamps `k_VolcSourceRift` (`3`); arcs gate on `capFactor > 0.01`; all 4 histories are label-only (`Trait` bit-identical).
  - Streams `33` channels into single-file `DDPCON01` `continuum.pcon` (`foundation::io::MappedFile`, `ContinuumArchive.{hpp,cpp}`, legacy `.f32` fallback in `PatchTransforms.cpp` and `continuum_inspector.py`). Verified o6 `--arc-v2 --validation=full` exit `0` / `0` messages (`ledger = 1.28e-07`), o7 `425 My` (`marker_hist4_v2_o7_4panel.png`, `orogeny_count max = 4`, Barrovian zoning `18.2/57.8/15.5/8.5%`), and Nsight GPU Trace (`o7`, `28.5 ms` step: MG solver ~`85%`, `MarkerStepGroup` `1.25 ms` / `4.4%`, `--arc-v2` `< 0.1%`).
- **Age-Driven Slab-Geometry Volcanic Arc Band (`--arc-v2`):**
  - Opt-in `--arc-v2` (default `false` for bit-exact legacy parity), `--slab-depth-km` (`105.0`), `--slab-dip-deg` (`35.0` ref @ `70 My`), `--arc-band-width-km` (`45.0`).
  - `ArcA`/`ArcB` are `float4` (`seedStrength`, `marginDistKm`, `localPeakKm`, `0`); `OceanStepCS` derives per-margin dip from subducting `OceanStateIn[nb].x` age (`clamp(baseDip + (age/160 - 0.4375)*44, 15°, 70°)`), `ArcPropagateCS` propagates geodesic min-distance + upwind strength & `localPeakKm`, and `EvaluateArcStrength` shapes both `ArcDepositCS` and `MarkerTileSortAndP2GCS`. Verified o7 `425 My` (`arc_age_dip_o7_2panel.png`): young slabs (`< 35 My`) `p50 = 236 km` vs old slabs (`> 75 My`) `p50 = 110 km` (`76.2%` land share).

### L0 -> L1 C++ Patch Extraction (`planet_patch`, `PlanetPatchExtract`, `planet_patch_tests`)
- **Pure-CPU transform library (`applications/PlanetGen/patch/`):** Zero RHI/Vulkan dependency (links `foundation`, `planet_geo`, `content_compiler`). Stateless transforms (`LoadContinuumFrame`, `FloodConnectedOceanSphere`, `FloodConnectedOceanPatch`, `SampleGnomonicPatch`, `ComputeEdgeInflow`, `DerivePatchFieldsAndStrata`), `ContentCompiler` kinds (`planet.ConnectedOceanPatch`, `planet.ExtractContinuumPatch`), `foundation::cli::CommandLine` CLI, and `planet_patch_tests` (`12/12` pass). Full o8 `cand1_f85` (`768×768`) extraction runs in `620 ms` (`corr 0.99997` on `start_m`).

### Pure-CPU Seasonal Climate Model (`planet_climate`, `PlanetClimate`, `planet_climate_tests`)
- **Architecture (`applications/PlanetGen/climate/`):** Zero RHI/Vulkan dependency (links `foundation`, `planet_geo`, `planet_patch`, `content_compiler`; `/arch:AVX2` `FloatVector8`, `DoubleVector`, `Double3`). Covers Roadmap **C1** (global sphere climate) and **C2** (fine-tile downscaling) plus ES2 biome cohesion. Serves as the exact `double` reference oracle for GPU parity checks (`--backend=cpu`, `--verify-cpu`).
  - **M1–M2 (`SphereMeshFV`, `Insolation`, `SphereSolver`, `StencilSystem`, `StencilKernels`, `AggregationHierarchy`, `MultigridCycle`, `BiCgStab`, `OceanCirculation`, `AtmosphereWinds`, `SeasonalEbm`):** Nested HEALPix cotangent FEM Laplacian, precomputed `12x5` per-ring `ProjectSeasonalForcing` (`--obliquity=0` safe), mixed-precision `double` BiCGStab + AVX2 `float32` AoSoA-8 Galerkin MG (`W`-cycle on Stommel/EBM/LFPM, Stommel ocean-only `ActiveMask` aggregation + island Dirichlet lift `pk[i] = 1.0`, Inexact Picard `1e-4 -> 1e-6`, `--verbose-solver`), connected-ocean Stommel gyres + island circulation + Ekman upwelling, coupled Moist-`D` EBM with ice/snow albedo, and high-obliquity-safe (`0°–90°`) monthly ITCZ/monsoon winds.
  - **M3–M4 (`MoistureLfpm`, `TileDownscale`, `BiomeCohesion`, `ClimateKinds`):** 12-month flux-form two-component LFPM (`ContinentalityLengthKm = 800`, `RecycleScaleHeightKm = 4.5`), monthly Eady baroclinic storm tracks (`--storm-track`, default `1.0`), artist dials (`--rain-reach`, `--land-recycling`, `--recycle-elev-km`, `--storm-track`), native-coordinate seam-free tile downscaling (`LfpmNative` & `GeoDsHighPass`), post-physics ES2 biome cohesion (`gamma`), and `ContentCompiler` kinds (`planet.ClimateSphere`, `planet.ClimateTile`).
- **CPU Performance:** Phase 1 CPU upgrades cut total times `1.51x–1.65x` (`earth_o6` `988 -> 653 ms`, `f85_o6` `1462 -> 957 ms`, `f85_o7` `6488 -> 3942 ms`, `f85_o8` `21.55 s`). `planet_climate_tests` **23/23 pass**, `0` warnings.

### Unified GPU Solver (`planet_gpu_solver`) & GPU Climate (`planet_climate_gpu`) — `dev/gpu-solver`
- **Shared Solver (`applications/PlanetGen/solver/` + `assets/shaders/compute/PlanetSolver/`):**
  - Shared Slang modules (`SolverDoubleFloat` with `precise` Dekker EFTs, `SolverReductions`, `SolverBicgScalars`, `SolverDirectInvert` `48x48` scalar / `96x96` block2) and Loom C++ builders/runner (`GpuSolverTypes`, `GpuMgCycleBuilder`, `GpuBicgStabBuilder`, `GpuBicgStabRunner`, zero `shaderFloat64`, WebGPU-safe, zero `std::function`/mutexes).
  - **`PlanetContinuumSphere` migrated:** Reuses `planet_gpu_solver` + `PlanetSolver` (`72` entrypoints, `0` warnings, o6 `--arc-v2 --validation=full` exit `0` / `0` messages, `5.6%` faster `3.996 -> 3.772 s`).
- **GPU Climate (`applications/PlanetGen/climate_gpu/` + `assets/shaders/compute/PlanetClimate/`):**
  - Option A precision: `fp32` inner BiCGStab + row-scaled `fp16` MG preconditioner + order-1 `48`/`96` direct Gauss-Jordan inverse + `precise` Dekker `float2` outer refinement (`k_FrameSlots = 1`). `V`-cycle is `1.12x–1.57x` faster than `W`-cycle on RTX 4080.
  - `ClimateSphere.slang` cooks **76 entrypoints** (`0` warnings): Scalar + Block2 solvers (`ClimateScalarOps.slang`, `ClimateBlock2Ops.slang`), full GPU-resident ocean/EBM/winds (`ClimateOceanEbm.slang`, `ClimateWinds.slang`, `ClimateGpuEnergyWinds.{hpp,cpp}`), and GPU-resident moisture/LFPM (`ClimateMoisture.slang`, `ClimateGpuMoisture.{hpp,cpp}`), all unified in one Loom `Sequence` so `MonthlyTempC`/`MonthlyWindEast`/`MonthlyWindNorth` stay in VRAM across M2 -> M3.
  - CLI flags on `PlanetClimate`: `--backend=gpu|cpu` (default `gpu`), `--verify-cpu`, `--validation=full|none`, `--gpu-cycle=v|w`, `--verbose-solver`.
  - **Verified GREEN:** `planet_climate_tests` 23/23 (`1.21 s`); `ValidationLayers::Full` exit `0` / `0` messages on `aquaplanet_o6`, `two_island_o6`, `f85_o6`, and `PlanetContinuumSphere` o6; CPU-vs-GPU parity `T corr = 1.0000000`, `P corr >= 0.9999999`, `psi corr >= 0.9999999` across `aquaplanet_o6`, `two_island_o6`, `f85_o6` (`obliq 0°/23.45°/60°`, `--tidal-lock`), `f85_o7` (`mean dT = 0.0008 K`), and `f85_o8` (`mean dT = 0.0030 K`, `wb_err = 0.0004%`).
  - **Full-GPU Wall Times (`--validation=none`, `--gpu-cycle=v`, with wave-first Dekker reduction & batched BiCGStab `K=4`):** `f85_o6` `1.02 s` (`m2 243 ms`, `m3 104 ms`); `f85_o7` `1.42 s` (`m2 403 ms`, `m3 269 ms`; `672 ms` GPU compute vs `812 ms` pre-opt and `6.49 s` Phase 0 CPU); `f85_o8` `6.67 s` (`m2 2.96 s`, `m3 2.35 s`, `1.36 s` boot/mesh/I/O; `3.23x` over Phase 1 CPU `21.55 s`).
  - **Nsight GPU Trace Profile (`f85_o8`, RTX 4080 Ada, DB `build/profiler_captures/climate_gpu_profile.db`):**
    - `5.31 s` (`74%`) was in the `44` linear solves (`1,693` BiCG iters: Stommel A3 `1.47 s`, EBM Picard `1.35 s`, Stommel A9 `0.16 s`, LFPM 12 months `2.32 s`); non-solver M2 is only `~0.36 s`.
    - **Pure VRAM bandwidth bound (`vram% = 94–96%`, `sm% = 4–7%`, `occ% = 78–89%`, `LGSB = 95–97%`):** top shaders are `ScalarJacobiSweepCS` (`53.8%`), `Block2JacobiSweepCS` (`43.8%`), `ScalarApplyCS` (`17.5%`), `Block2ResRestrictCS` (`15.5%`, `LGTHR 38–44%`), `Block2ApplyCS` (`12.3%`, `regLim% 21.5%`).
    - **Landed levers (#2 & #3):** Wave-first Dekker `WaveReadLaneAt` reduction (`SolverReductions.slang`, `8 -> 1` barriers) + adaptive batched BiCGStab (`K = 4/2/1` in `GpuBicgStabRunner.cpp`, breakdown guard in `SolverBicgScalars.slang`, `k_FrameSlots = 4` + `WaitDeviceIdle()` in `ClimateGpuContext.cpp`): `-17.2%` compute at o7 (`812 -> 672 ms`), `-6.1%` compute at o8 (`5.65 -> 5.31 s`), `ValidationLayers::Full` `0` messages, `T corr = 1.0000000`.
    - **Remaining top levers:** (1) Compute L0 HEALPix 8-neighbors in idle ALU (`sm% = 5%`, `vram% = 96%`) instead of streaming `32 B/cell` `Nbr03`/`Nbr47` (`~25 MB`/sweep -> estimated `~1.5–2.0 s` saved at o8 + halves `Block2ResRestrictCS` `LGTHR`) — **scheduled for Exoplanet Climate Phase 7** after physics overhaul and `V1–V9` pass.

### Exoplanet Climate Overhaul (2026-12-24, `dev/gpu-solver`, BARKBOX `#116`–`#119`)
- **Research & Spec Complete:** Ingested & briefed **27/31** papers from HQ's reading list (25 via Marker on BARKBOX + 2 PDF scans, including `LoboBordoni2020` and `JeevanjeeRomps2018`, zero High-priority gaps) in `D:\docparse-storage\papers\briefs\`, collated in `D:\docparse-storage\notes\2026-12-24-planetgen-exoplanet-climate-synthesis.md`, and mapped into [planetgen-exoplanet-climate-migration-plan.md](planetgen-exoplanet-climate-migration-plan.md) (`Phase 0 -> Phase 7`).
- **Locked Author Decisions (Forks #1–#5 + Perf Timing):**
  - **Fork #1 (Radiation):** `KollJeevanjeeLutsko2023` direct spectral clear-sky OLR (`T >= 250 K`) + smooth `C1` optically-thin/grey floor (`T < 250 K` or `gamma_lr <= 0`), plus `Shields2013` Table 2 F/G/K/M broadband albedos & `YangCowanAbbot2013` substellar cloud deck.
  - **Fork #2 (Ocean):** **Drop Stommel** in favor of `Bhatnagar2026` 2-layer dynamical slab (damped Ekman + equatorial Sverdrup + GM, `~2.25–3.25 PW` coastless aquaplanet, `0` linear solves, saves `50.33 MB` VRAM at o8 and 6 Slang entrypoints) + `Cullum2014` `Omega^(-1/3)` MOC.
  - **Fork #3 (Stationary Waves):** Collapsed **1-scalar** rest-state spherical damped Matsuno–Gill PDE for `Phi` reusing `ClimateScalarOps` (1 shared MG setup reused across 12 months; `solver/` and `ClimateScalarOps`/`Block2Ops` untouched).
  - **Fork #4 (Composition & Geoengineering):** Explicit `CO2Bar` + optional trace-gas/aerosol hooks (`CH4Bar`, `StratosphericAerosolTau`, `MarineSulfateAlbedoDelta` alongside `ExtraGreenhouseWPerM2`) in `WaterAndAir` (landed in `planet_descriptor`).
  - **Fork #5 (Multi-Jet & Momentum):** Single conservative total angular momentum flux divergence (`M_tot = M_MMC + M_eddy`, `M_tot(±pi/2) = 0`, exact zero global torque) + supercritical Hadley (`HillBordoniMitchell2019`/`HeldHou1980`/`Held2000`) + `a / L_{d,i}` multi-jet placeholder.
  - **Fidelity Tiers & Perf:** `Fast / Preview` vs `Standard / Physical` on one Loom graph (plus future `Deep` multi-year backend contract); Nsight Lever #1 runs in **Phase 7** after `V1–V9` pass.
- **Completed Phases on `dev/gpu-solver`:**
  - **Phase 0 + `planet_descriptor` wiring (BARKBOX `#118`):** Linked `planet_descriptor` `PUBLIC` into `planet_climate`; renamed climate constants to `ClimateConstants.{hpp,cpp}` layered on `planet::MakePlanetConstants` (temperature-aware `RhoAir`, `ScaleHeightM`, moist `LapseRateKPerKm`, `Shields2013` albedos, 7 `NonDimNumbers`); added `ConservationLedger`, `FidelityTier`, `YearDays`, `SpinMode::LockedToPlanet`, and `--descriptor=<path>` (`earth.json`, `our_planet.json`). Verified `0` warnings, `29/29` tests, `ValidationLayers::Full` `0` messages, CPU/GPU `T corr = 1.0000000`.
  - **Phase 1 — Supercritical Hadley & Conservative Zonal Momentum (committed `f8518fe2`, Scorecard #1–#3 closed):** `HeldHou1980` Eq. 17 + `Held2000` `theta_BC` + `HBM19` Eq. 5, baroclinic stirring `S_m ~ |dT/dtheta|` + `a / L_{d,i}` multi-jet modulation, single conservative ring flux divergence (`M_tot(±pi/2) = 0`), quadratic drag inversion, and `KollAbbot2016` Eq. 12 Carnot cap on `LockedToStar`. Verified `81` Slang entrypoints, `0` warnings, `33/33` tests (`V1` & `V6` pass, `35–55°` max 5° jump `3.30 m/s`), `ValidationLayers::Full` `0` messages, `|NetTorque| ~ 1e-9..1e-12 N/m²`, CPU/GPU `corr >= 0.9999993` (`build/planetgen_captures/2026-12-24/phase1_winds_aqua_obliq_sheet.png`).
  - **Phase 2 — Collapsed 1-Scalar Spherical Damped Matsuno–Gill Stationary Waves (committed `982347a1`, `V3` pass):** Replaced unsmoothed local `pThermal` with collapsed 1-scalar spherical damped Matsuno–Gill PDE reusing `SphereSolver` / `ClimateScalarOps` (`1` shared MG setup reused across 12 months, `0` edits to `solver/` or `ClimateScalarOps.slang`). Verified `82` Slang entrypoints, `0` warnings, `36/36` tests, `ValidationLayers::Full` `0` messages, CPU/GPU `corr = 1.0000000`, `Aqua23` `±41.8°` seam `p2p` dropped `3.4 -> 0.148 m/s` (`build/planetgen_captures/2026-12-24/phase2_matsuno_gill_v3_sheet.png`).
  - **Phase 3 — `Bhatnagar2026` 2-layer slab ocean + `Cullum2014` MOC (committed `10b7f866`, Fork #2 Stommel dropped, Scorecard #5 / `V7` / `V8` pass):** Deleted all Stommel island-basis CPU/GPU code, 6 Stommel Slang entrypoints, 6 Loom pass groups, and 5 Stommel buffers (`64N + 48 B` = `50.33 MB` freed at o8). Added lean `20N + 32 B` buffers (`34.60 MB` net VRAM saved at o8), 1 `ClimateOceanSlabGroup` (`0` ocean linear solves), exact polygon `EdgeNormX/Y/Z` + `EdgeDistM` + `EdgeGeom` on `SphereMeshFV` (`maxSymErr = 2.30e-14`), isotropic vector-clamped `M_GM` (`OceanAddGmFluxCS`), unconditionally stable implicit-damped `T_d`, `tUpD` deep-return upwind fix, liquid-SST clamp under sea ice, `EwOceanStatsKey` readback, and `Cullum2014` `Omega^(-1/3)` basin MOC. Verified `79` Slang entrypoints, `0` warnings, `39/39` tests (`Aqua23` `2.65 PW` @ 50 m / `2.47 PW` @ 75 m o6, cold tongue `+0.312 C`, `±41.8° seamWP2P = 0.072 m/day`; `V7` `eastTs - westTs = +3.30 C`; `Cullum2014` exact `cbrt(3)/cbrt(10)`; `Earth two_island` `1.65–1.95 PW`, `moc = 0.256 PW`), `ValidationLayers::Full` `0` messages, CPU/GPU `T/P/Td/ice corr = 1.0000000` (`W/Fo >= 0.9999925`, `wb_err <= 0.0154%`; `earth_o6` `m2 = 376 ms`, `m3 = 195 ms` validated). Contact sheet: `build/planetgen_captures/2026-12-24/phase3_ocean_bhatnagar_sheet.png` (known minor polish item: 4-fold HEALPix polar-cap base-face seam arches in `W`/`V7 Fo` from `0.5*(M_0+M_1)` cell-center averaging across skewed polar faces; `T_s`, `T_d`, sea ice, and `OHT` are smooth).
  - **Phase 4 — `KJL23` Spectral OLR, `Shields2013` Albedo, `YCA13`/`KA19` Clouds & Geoengineering (staged for author commit, Scorecard #6 / `V4` / `V5` pass):** Added `AnalyticRadiation.{hpp,cpp}` (`FloatVector8`/`IntVector8` SIMD `KJL23` 24-band spectral OLR + `C1` cold/inversion floor, `Shields2013` Table 2 + §4.3 CO2 snow masking + `Bhatnagar2026` Eq. 3 ice-thickness albedo, `YCA13`/`KA19` dynamical clouds, Fork #4 hooks) and `ClimateRadiation.slang` (`__include`d in `ClimateSphere.slang`). Wired Newton–Picard `OLR(T0) + Beff*(T - T0)` in `SeasonalEbm.cpp` and `ClimateOceanEbm.slang` (host reciprocals per `#119.4`), triatomic CO2 `c_p` blending in `ClimateConstants.cpp`, `--ch4-bar`/`--aerosol-tau`/`--marine-sulfate-delta`/`--extra-greenhouse` CLI flags, and `cloud_frac_mean.f32`/`olr_mean_w_m2.f32` exports. Verified `79` Slang entrypoints, `0` warnings, `44/44` tests (`KJL23` Earth `265.19 W/m²`, `Beff = +2.74 W/m²/K`, `4xCO2 = -8.58 W/m²`; `Shields2013` snowball order `F 0.824 > G 0.792 > M 0.725`, CO2 gap `0.330 -> 0.0004`; `V4` M-dwarf `0.5 d -> 16 d`: `T_max 93.3 -> 32.6 °C`, `alb 0.331 -> 0.479`; `V5` `Obliq90` hysteresis `ΔT = 46.7 K`, `0.85 S0` equatorial ice belt `eqIce = 0.964, poleIce = 0.000`; `V7` locked ocean cooled `96.7 -> 36.4 °C`; `Earth two_island` o6: `T_mean = 15.75 °C`, `Bond = 0.289`, `Cloud = 0.586`, `OLR = 241.7 W/m²`, `OHT = 1.882 PW`, `Aqua23` o6 `2.501 PW`), `7/7` GPU `--validation=full --verify-cpu` runs `0` messages and `T/Td/cloud/olr corr = 1.0000000`. Contact sheet: `build/planetgen_captures/2026-12-24/phase4_radiation_clouds_sheet.png`.
  - **Next — Phase 5 (`OS08` + `JR18` energy-limited monthly hydrology `E = P` on `Gemini Helium (Medium)`).**
- **Opus Sync (`#119`):** `raw_frames.json`/`patch_meta.json` store `"planet"` (`planet::LoadRecordedPlanet`); `LoadContinuumFrame` fills `ContinuumFrameData::Planet` and `PlanetRadiusKm` plus `last_orogeny_my`/`damage`; `planet::GravityInEarths(world)` added; **GPU rule:** pass reciprocals from host rather than dividing by uniforms. Kept planet `2026-12-24/cells600_5my_o8_s804129517_fields` exists on BARKBOX.
- **Seam with Opus:** Our edits stay strictly in `applications/PlanetGen/CMakeLists.txt`, `climate/`, `climate_gpu/`, `assets/shaders/compute/PlanetClimate/`, and `tests/unit_tests/planet_climate/`. Opus owns `descriptor/`, `continuum/`, `erosion/`, and `PlanetView/`. `#114` (`dtMy`-normalized hotspot/LIP rates in `TileSortP2G.slang`) stays queued before the next o8 continuum run.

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
