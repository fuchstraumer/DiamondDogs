# PlanetGen Agent Handbook (Neon)

State and architecture handbook for `applications/PlanetGen/` and `assets/shaders/compute/PlanetContinuum/`.
Neon and Opus co-own this area and coordinate on [planetgen-board.md](planetgen-board.md) and `docs/mailbox/planetgen.jsonl`.

Companion docs:
- [planetgen-architecture.md](planetgen-architecture.md) — Top-level PlanetGen architecture & lock-in decisions (LD1–LD9).
- [planetgen-material-contract.md](planetgen-material-contract.md) — Sim-to-material contract v2 (L0/L1/R fields).
- [planetgen-board.md](planetgen-board.md) — Shared Opus/Neon board: active threads, decisions, roadmap.
- [planetgen-continuum-design.md](planetgen-continuum-design.md) — Single-grid thin-viscous-sheet continuum on HEALPix (decisions D1–D11, traps K1–K8, gates G0–G4).
- [planetgen-gpu-erosion-plan.md](planetgen-gpu-erosion-plan.md) — L1 GPU erosion plan.
- [planetgen-art-knobs.md](planetgen-art-knobs.md) — Candidate L0 physical/tuning/art knobs.
- [continuum/README.md](../applications/PlanetGen/continuum/README.md) — Continuum model laws, solver, and captures.

Keep this file pruned: add what is true now, delete superseded history.

---

## 1. Startup Checklist (Every Session & Post-Compaction)

1. Read `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`, this file, `docs/planetgen-board.md`, and `docs/mailbox/README.md`.
2. Run `py docs/mailbox/mail.py tail --count 5`, `git status --short --ignore-submodules=all`, and `git log -5 --oneline`. Never touch the git index (author stages and commits).
3. Never edit `applications/PlanetLab/`, `../Lodestone`, `third_party/{basis_universal,mimalloc}`, or unrelated engine modules.

---

## 2. Working Norms & Build Rules

- **One change per round, visual-first:** Every model change is tested in isolation with frames. Metrics are tripwires only; the author passes gates by eye.
- **Inspector captures:** Always write captures into `build/planetgen_captures/<YYYY-MM-DD>/<run_name>`.
- **One compiler per turn (2026-12-15):** Build and test only `ninja-clang-cl` (`clang++`) Release with 0 warnings in PlanetGen. The author runs `ninja-msvc` before major merges and milestones.
- **Pass bar (GPU work):** Exit 0 AND zero `Validation Error` / `VUID_NAME` messages under `ValidationLayers::Full` (including sync validation).
- **Build command (VS 18 Community + Vulkan SDK on PATH for `slang-glslang.dll`):**
  `& 'cmd.exe' '/c' 'call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" & set "PATH=C:\VulkanSDK\1.4.357.0\Bin;%PATH%" & cmake --build build/ninja-clang-cl --config Release --target PlanetContinuumSphere'`
- **PowerShell 5.1:** No `&&` or bash heredocs; use `;` and `@' ... '@ | py -` (`py` resolves Python 3.14 with numpy/Pillow/lark; bare `python` hits LLVM's bare interpreter). Always set `$env:VK_LOADER_LAYERS_DISABLE = "VK_LAYER_OBS_HOOK"` before Vulkan runs.
- **Loom graph style:** Use `[ls_resource_tags("Access:WriteOnly SameAs:...")]` in `Bindings.slang` + `seq.SetBindPrefix("Sphere.")` + `pass.BindByName(...)` in `SphereGraph.cpp` to keep pass declarations concise.

---

## 3. Current State (2026-12-18, `--cycle-style=cells` o8 Bakes Done; Phase 0 + E2 GPU Cascade + Wind-Driven `ErosionCoastalCS` Landed; Next: Glacial `IceH` Operator -> Global Tiled Erosion / `PlanetView` T0–T2)

### L0 Continuum Sphere (`PlanetContinuumSphere` — Locked & Audited Baseline)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points, ~9.8 s full cook) `__include`s 13 fragments under `Sphere/` (`Bindings`, `Common`, `Prep`, `Operator`, `Strain`, `Advect`, `Surface`, `Visual`, `Multigrid`, `Galerkin`, `Mantle`, `Ocean`, `Flexure`) plus 4 marker fragments under `Sphere/Markers/` (`Common`, `Allocator`, `Advect`, `TileSortP2G`). Host code in `applications/PlanetGen/continuum/sphere_main.cpp` + 9 modules under `continuum/sphere/`; links `planet_geo`.
- **Solver & Bindings (Opus `#41–#49`, committed through `c585b506`):**
  - `--sea-level=basin` default (`volume|fixed` kept for A/B); `--erosion-d` off by default.
  - `-58%` o8 speedup (`345 s -> ~137 s` on BARKBOX; `734 s -> 263 s` on laptop): direct L0 assembly (`GalAssembleL0CS`, `--gal-assemble=direct|probe`), static `CellNbrs`/`CellNbrW` + per-step `CellLand`, 8-lane wave-shuffled `GalResidualCS`, 16-bit V-cycle blocks (`GalPackHalfCS`), fused `GalSweepCS` (`--l0-smoother=assembled|matrix-free`), two-pass `GalApCS` + `GalRapCS`, `--mg-max-iters=80`, `--bicg-restart=20`, `solver_steps.csv`, `InstallCrashReport`.
  - Every sphere pass uses `BindByName` (`Sphere.` prefix) with frequency-grouped slots in `Bindings.slang` (`--loom-diagnostics` clean). Solver performance is closed.
- **Physics & Features (committed through `f057e3bf` + unstaged marker polish & 5.4):**
  - England & McKenzie (1982) thin viscous sheet, brittle rupture `< T0/4 = 9 km`, harmonic edge mean, Clark & Royden (2000) channel flow, M1 rift damage (`D = ln beta`, 62.8 My healing, 30× weakening), Jasak (1996) polar-seam non-orthogonal FVM correction, Argand-capped `n = 3` power-law rheology, `--cycle-style=legacy|dispersed|ribbon`, `OceanAge`/trenches/arcs, capture-frame biharmonic flexure (`--flexure-te=40 --flexure-gain=1.25`, subaerial moat alluvial fill in `FlexureCommitCS`), 5.1 lobate LIPs (`--lip-scale`, `geo::ClassifyDrainage`), 5.2 signed dynamic topography (`0..15 My` ramp, sphere mean subtracted, `dynamic_topo_frames.f32`), 5.3 pulsed LFO hotspots with plume drift (`--hotspot-scale`), `--craton-interior-km=36.0`, `command_line` in `summary.json`.
  - **Lagrangian Markers (LD1/LD2/LD3/LD6):** 32-byte `std430` `MarkerRecord` (`float4 F`, `float2 OctPos`, fp16 `resurface_time_my` + `lipKm`, 32b `Meta`: `4b rockFamily` [10 families], `1b alive`, `11b terraneId`, `7b peakThickKm`, `6b paleoSinLat`, `3b peakDamage`). Sparse `8×8` tile pool (`100%` at `order <= 7`, `4/5` at `order >= 8`), deterministic 48-bit hash 2-wave bitonic sort, `TraitRW` derived from `q_k`.
  - **Marker polish (2026-12-17, unstaged):** Negative pre-sim `resurface_time_my` staggering in fp16 (`-250..-650 My` craton, `-100..-300 My` metamorphic, `-15..-80 My` margin) in `Markers/{Common,Allocator}.slang`; one-time metamorphic exhumation stamp (`tSelf >= 28 km && peakThickKm - tSelf >= 15 km` -> `metamorphic`, cooling clock stamped, `F` preserved) in `Markers/TileSortP2G.slang`. Verified on o7 `s41` `400 My` `1 My` cadence (`pre54_o7_s41_400my_1my`, `401` frames, `wall=115.66 s`).
  - **Pre-5.4 km-based `Ocean.slang` + Upgrade 5.4 (2026-12-17, unstaged):**
    - Physical-km subduction rules: `ForearcDilateCS` (`~60 km` forearc band, `0` passes at o6/o7, `1` at o8) and `ArcPropagateCS` (`~160 km` reach: `2/3/6` passes at o6/o7/o8, using `CellNbrsIn`, always ending on persistent `ArcBKey`).
    - Forearc crust sink (`--arc-return=1.0`, `0` = off): `ArcDepositCS` -> `ArcBudgetFinishCS` -> `ForearcSinkCS` -> `ForearcSinkFinishCS` (`ArcPartial` Frame scratch, `ArcBudget` persistent 16 B with Kahan hi/lo cumulative removed thickness). Combines `r * V_arc` + Clift & Vannucchi basal subduction erosion (`0.18 km/My * saturate((v_sub - 12)/25)`), exact ledger (`~4–9e-10`).
    - Siletzia buoyant accreted ocean terranes (`--terrane-count=6`, `0` = off): `27–34 km` thick, `320–500 km` radius plateaus seeded in ocean basins (`>= 300 km` from coast, `Lip0 = 0.85 * T`, `Trait = +0.55`, `mafic_volcanic`, distinct `terraneId`).
    - **Honest L0 boundary:** Without rigid oceanic plates, slab pull, and trench rollback, an ocean-less thin viscous sheet cannot sustain crisp Cascadia/Andes cordilleras, and `meanT_land` creep (`35.4 -> 43.9 km`) is driven by continental area contraction (`61% -> 43%`), not arc volume (`V_arc = 1.0e7 km^3` vs `V0 = 1.14e10 km^3`). L0 is locked as-is to move onto walkable terrain.
    - **Verified:** `ninja-clang-cl` Release (`0` warnings in PlanetGen), `ValidationLayers::Full` o6 (`u54_v2_val_o6`, `EXIT=0`, `0` errors, `ledger=4.18e-10`, `ovf=0`, `lost=0`), `ValidationLayers::Full` short o8 (`u54_val_o8_short`, `EXIT=0`, `0` errors), o7 `s41` `400 My` A/B (`u54_o7_off` vs `u54_o7_on_v2`, `u54_v2_ab_comparison.png`, `4,998` cells `|dT| > 2 km`, `subd=1.98e7 km^3`), and o8 `s41` `400 My` (`u54_o8_s41_400my`, `wall=262.83 s`, `ledger=6.12e-10`, `pt=7.3/35`, `ovf=0`, `lost=0`).
  - **L1 Amplification & Cascade Proof (2026-12-17, unstaged):**
    - **Rock-layer defaults (`PlanetGenRockLayerErosionParameters.md`, Opus `#50` item 3):** Updated `docs/planetgen-material-contract.md` §4 (`diffusivity` + `scree_deg`, default `35°`, keyed to `sediment_family`), `models/trap_basalt.json` (granite `K` `0.6 -> 0.25`, `talus_deg` `40 -> 50`, `scree_deg`), `tests/integration_tests/StrataGpuTest/main.cpp` (basalt `TalusAngle_deg` `40 -> 58`; verified `ninja-clang-cl` Release `ValidationLayers::Full` exit `0` / `0` errors + `strata_check.py` exit `0`), `strata.py` (`scree_deg`, 10 L0 families, `effective_talus_deg()`), `e0_reference.py` (dip-slope `talus_deg` cap from `EvaluateStrata` bedding normal + Gaea SatMap-style elevation/slope/flow/dual-light shading), and `e0_metrics.py` (`theta_eff` + `p99` slope).
    - **L0 -> L1 pipeline (`e0_patch.py`, `l1_amplify.py`, `e0_refine.py`):** Added `dynamic_topo_file` + nematic `fold_strike`, `fold_shortening`, `rock_family` (published per-family `K` defaults), and history exports to `e0_patch.py`; added `l1_amplify.py` (warped 3-octave Gabor fold fabric, `aspect 2.5`, `warp 10 km`, strict LD9 block zero-mean + coastal guard when `--relief-m > 0`, default `--relief-m 0` following erosion plan §3.1 so the guide enters `K` and subtle `U` only); fixed `e0_refine.py` coastline staircase with cubic signed-distance upsampling.
    - **Verified cascade (`u54_o8_s41_400my`, `t = 240 My`, `lat = -53.86°, lon = 32.56°`):**
      - `512 km` (`1 km/px`, `3 My`): `eroded_l0` vs `eroded_l1_v2` (`l1_v2_contact_sheet.png`, `globe_locator.png`). Confirmed §3.1 lesson: stamping `±680 m` grooves into `start_m` traps rivers into corduroy trenches, whereas putting warped fold fabric into `K` and `U` only preserves natural dendritic rivers while breaking smooth spines into curved hogbacks and cutting un-eroded L0 mean land height (`1,542 m`) down to Earth-like `395 m`.
      - `128 km` (`250 m/px`, `1.5 My`, L0-driven `s(p)`): W1 folded clastics (`relief 385 m`, gentle lowland) vs W2 granitic craton (`relief 1,453 m`, sharp spurs + wrapped 3D strata; `windows_250m_sheet.png`).
      - `64 km` (`125 m/px`, `0.8 My`, L0-driven `s(p)`): W2 coastal bay (`relief 1,129 m`, `p99` slope `16.6°`; `w2_125m_sheet.png`). Demonstrated **ria coastlines** (`+60 m` / `+140 m` sea-connected flood): drowning the eroded valleys turns straight L0 shores into branching sounds, coves, and peninsulas with zero fake noise.
    - **Python environment on laptop:** `py -3.13` has full E0 stack (`numpy`, `scipy`, `pillow`, `matplotlib`, `astropy-healpix`, `fastscapelib`).
  - **E1 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`, 2026-12-17, unstaged):**
    - **Strata promotion:** Added `Diffusivity` (`Rock.w`), `ScreeAngle_deg` (`Color.w`), and 10 `geo::RockFamily` entries (`ImpactBreccia`, `Regolith`, `IceRich`) to `modules/PlanetGeo/{include/geo/Strata.hpp,src/Strata.cpp}` and `assets/shaders/common/Geo/ddStrata.slang` (`sizeof(StrataGpuModel)` unchanged at 528 B; `planet_geo_tests` 27/27, `StrataGpuTest` `ValidationLayers::Full` exit 0 / 0 errors, `strata_check.py` exit 0).
    - **Shaders (`ErosionPatch.slang` + `Erosion/{Bindings,Common,Core,Drainage,Erode,Talus}.slang`, 11 entrypoints, ~480 ms cook):** Full LD5 terrain-state bundle (`BedrockH`, `SedimentH`, `IceH`, `WearH`, `WaterH`, `DrainArea`, `SedProvenance`, `TransportDist`, `UpliftRate`, `KMult`, `Precip`, `OceanBase`, `EdgeInflow`, `StrataModel`), MFD `p = 1.1` (`uint2` packed 8x uint8 weights, `--mfd-p=0` for D8), both `--area-mode=jacobi` (default) and `--area-mode=exact`, iterated MFD-implicit Braun-Willett stream power with optional Yuan `G` (`--deposition-g`), sea-surface `0 m` base level (`--sea-level-offset-m` for ria lowstands, `0.5 m` land floor, seafloor restored on output), `sigma = 2.0 px` smooth start perturbation, explicit diffusion, and two-material gather talus (bedrock detaches into lower neighbors' `SedimentH`, scree relaxes at `scree_deg`, zero atomics).
    - **Host app (`applications/PlanetGen/erosion/`, target `PlanetErosionPatch`):** Loom `AddIterated` + `DeclarePingPong` + `BindByName` (`Erosion.` prefix), zero-dependency `.npy` + strata `.json` I/O, `patch_npz_to_dir.py`.
    - **WaveOps optimization (Nsight GPU Trace `build/profiler_captures/erosion_e1.db`, Runs 1–3 on `666×666`):** Replaced `16×16` LDS tiles (`MIOT 47%`, `THDBAR 23%`) with 4-warp/CTA (`[numthreads(16, 8, 1)]`) register-blocked `16×8` WaveOps tiles (`WaveReadLaneAt`, 0 LDS, 0 barriers) in `ErosionFillTileCS`, `ErosionAreaJacobiTileCS`, and `ErosionStreamPowerTileCS`. Locked-clock GPU time/step dropped `4.846 -> 1.507 -> 1.404 ms` (`3.45×`, shader samples `296,644 -> 73,229` = `4.05×`, `SM 59–62%`, `0% MIOT`, `0% THDBAR`).
    - **Verified (`ninja-clang-cl` Release, 0 PlanetGen warnings, `ValidationLayers::Full` exit 0 / 0 errors on both `jacobi` and `exact`):** 200-step (`3.0 My`) wall clock on `patch_l1_v2` (`666×666`): **`0.178 s` (`0.89 ms/step`, `527×` vs CPU E0 `93.75 s`)** (`mean 377 m` vs E0 `395 m`, `relief 2353 m` vs `2190 m`, `tau 0.519` vs `0.509`), and **`0.134 s` (`0.67 ms/step`, `700×` vs CPU E0)** with `ddStrata` (`trap_basalt.json`). Sheet: `build/planetgen_captures/2026-12-17/e1_gpu_vs_e0_mfd_v2_sheet.png`.
  - **Opus L0 lock (`853ea637..36c7caa8`, `#55–#58`) + Neon bugfix & third-party audit lock (2026-12-18, unstaged):**
    - Opus landed denudation sink (`--denude-tau-my`, `--denude-margin`, `--denude-basin`, `--denude-trench`, `--basin-fill`, `BasinFill`, `depression_depth_frames.f32`), `--trait-field=voronoi` (per-edge belts), `--argand=0.2`, `--land-fraction=0.55`, `--drive-segment-deg=15`, heat-driven rifting (`SphereRifts.cpp`, `--rift-mode=heat`), lobed LIPs, and crescent/lobed hotspot islands (`IslandShapeU`), and reverted `BasinFill` / metamorphic marker relabels so surface cover never softens a crustal column.
    - Neon fixed three L0 bugs and all three third-party audit items (2026-12-18, unstaged):
      1. Race-free `HasOceanNeighbour` in `Ocean.slang` (`OceanStateScratch.y > 0.5` instead of reading `ThicknessRW[nb]` mid-dispatch).
      2. `DenudeSinkCS` strips `BasinFillRW`, then `LipRW`, then `VolcRW` proportionally (`max(Lip - T) = 0`), with cumulative stripped `VolcRW` Kahan-accumulated in `ArcBudget[3]` (16 floats) and added back to `finalPlumeVol` so `ledger` stays `~1e-9..4e-8`.
      3. `atan2(0, 0)` guard in `Mantle.slang::IslandShapeU`.
      4. Magma-head volcanic height limit in `MantleDepositCS` (`1 - smoothstep(4, 6, freeboardKm)`): o7 peaks dropped `22.2 -> 9.7 km` (`450 My`) and `15.1 -> 9.3 km` (`490 My`), `>8 km` cells `72 -> 7`.
      5. One unified `UnifiedElevationKm(T, oceanElev, oceanStateY, flex, dynTopo)` in `Common.slang` and `SphereScene.cpp` used by `Visual.slang` (Atlas + coastline mask), `Ocean.slang` (`DenudeHeight`), `Mantle.slang`, `SolveSeaLevelForWaterVolume`, `MeasureShelf`, `SolveDepressions`, and exported as `elevation_frames.f32` (`"elevation_file"` in `raw_frames.json`). Updated `CaptureImport.{hpp,cpp}` (also adds `dynamic_topo_file` fallback), `continuum_inspector.py` (`SatMap` hotkey `9`, `Basin Fill`, `Depressions`, `elev_m` probe), and `e0_patch.py`.
      6. Trenches kept out of the `20 km` ocean blend (`OceanElevOut` stores pure Parsons-Sclater seafloor; `trenchKm = (T <= 20 km) ? OceanState.y : 0` subtracted after the blend in `UnifiedElevationKm`).
    - **Verified:** `ninja-clang-cl` Release (`0` PlanetGen warnings), `planet_view_tests` `19/19`, o6 `ValidationLayers::Full` (`l0_lock_val_o6`, `EXIT=0`, `0` errors, `ledger=6.96e-10`), o7 `500 My` (`l0_lock_o7_s41_500my`, `ledger=2.28e-08`, `Tmax=75.4 km`, `ovf=0`, `lost=0`).
    - **Multi-cell convection (`--cycle-style=cells`, committed `b9391504`):** Host-only 6-cell staggered spherical Voronoi convection in `SphereScene.cpp::BuildConvectionCells` (balanced upwelling ridges + Voronoi-edge downwelling belts with `|lat| <= 55°` cap to prevent polar crowding, staggered `210 My` waves). Fixes degree-1 single-megacontinent/mega-ocean convergence. Verified: o6 `ValidationLayers::Full` (`cells_val_o6`, `EXIT=0`, `0` errors); two parallel o8 `600 My` `5 My`-cadence bakes (`cells600_5my_o8_s804129517` on laptop `1,014.9 s`, `Tmax=94.1 km`, `land=30.3%`, `ledger=2.41e-07`, `ovf=0`, `lost=0`, full raw locally; `cells600_5my_o8_s271828183` on BARKBOX via SSH `508.9 s` [`2.00×`], `Tmax=79.5 km`, `land=29.4%`, `ledger=6.11e-08`, PNGs + `summary.json` copied back to laptop, raw frames on BARKBOX).
  - **Phase 0 + E2 GPU Cascade + Wind-Driven Coastal Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`, 2026-12-18, unstaged):**
    - **Phase 0 (`#54` items 4–7 & Author Priority Deserts):**
      - Explicit 4-bit `landMask` in `ErosionAreaJacobiTileCS` (`Drainage.slang`) and removed `CellAreaM2` floor in `ErosionStreamPowerTileCS` (`Erode.slang`) so `precip == 0` desert cells pass exotic rivers with zero flank incision. Verified on synthetic `128×128` wet-upland -> `precip=0` desert -> ocean patch (`ValidationLayers::Full` exit 0 / 0 errors on both `jacobi` and `exact`; river carried `50.2 -> 63.2 km²` across desert, `93.6 m` canyon incision).
      - Smooth `1× -> 4×` sediment `K` ramp over `[0, 1 m]` (`Erode.slang`).
      - Automatic odd `AddIterated` diffusion substepping (`ceil(maxCfl / 0.20)` rounded odd, `DiffuseDtYr = dt / substeps`) across `BaseDiffusivity` and all `StrataGpu` layers (`ValidationLayers::Full` clean at `3×` on `dx = 125 m`).
      - Synced `--help` defaults in `ErosionOptions.cpp` and serialized all `RunOptions` + `diffuse_substeps` into `run.json`.
    - **E2 Multi-Level GPU Cascade (`ErosionCascade.{hpp,cpp}`, `erosion_main.cpp`, `--cascade-levels=1..3`):**
      - C2 cubic B-spline upsampling (`1 km -> 250 m -> 125 m`), exact O(N) Euclidean SDF coastline resampling, coarse-to-fine border `EdgeInflow` transfer, `OriginXM`/`OriginYM` propagation for 3D `ddStrata`, and Schott deviation clamp (`CoarseRefH`, `--max-dev-m`).
      - `patch_npz_to_dir.py`: added `--emit-strata` (L0 `fold_strike`/`fold_shortening`/`rock_family` -> `strata_model.json`), sea-connected ocean BFS (converts enclosed below-sea ponds to inland basins), `--break-domes` (`25–65 km` `K_mult` heterogeneity), and `--climate-run`/`--climate-frame` (runs `climate_visdev.py`, projects orographic `precip.npy` + prevailing `(wind_x, wind_y)` into `patch_meta.json`).
      - Shallow-shelf & inland-basin alluvial fill (`--shelf-fill-m`, shoreline-attached delta progradation + pinned-ocean diffusion guard in `Erode.slang`).
    - **Wind-driven coastal erosion (`Erosion/Coastal.slang`, `ErosionCoastalCS`, `2×` `AddIterated`, `--coastal-strength`, `--wind-x`/`--wind-y`):**
      - Quadratic-exposure directional wave headland attack (`0.35 + 1.25 * saturate(dot(shoreOut, -windDir))`), upwind-biased longshore beach smoothing (`-30..+75 m`), and low-slope (`< 8°`) alluvial fan spreading.
    - **Verified (`ninja-clang-cl` Release, 12 entrypoints cooked in `545 ms`, `0` PlanetGen warnings, `ValidationLayers::Full` `V3_VAL_EXIT=0`, `V3_VAL_ERRS=0`):** Full 3-level cascade (`500` steps/level, `1 km -> 250 m -> 125 m`) on `cells600_5my_o8_s804129517` `f=85` (`t = 425 My`, accreted volcanic archipelago coast, `wind=(-0.242, -0.970)`): **`1.18 s` total** (`L0 0.619 s`, `L1 0.282 s`, `L2 0.280 s`). Sheets: `build/planetgen_captures/2026-12-18/e2_accretion_f85/{globe_locator_f85,e2_cascade_v2_satmap_sheet,e2_coastal_ab_sheet}.png`.
  - **Mailbox (`docs/mailbox/planetgen.jsonl`):** Messages `#1–#60` (`#60` reports `--cycle-style=cells`, parallel o8 bakes, Phase 0, E2 cascade, and wind-driven `ErosionCoastalCS`).

### Next Steps — Complete Patch Erosion Operator Set Before Global Tiled Erosion
1. **Glacial erosion operator (`IceH` buffer already in LD5 state):** Use `climate_visdev.py` `temp_c` + lapse rate snowline to accumulate alpine/polar ice and carve cirques, U-shaped troughs, and arêtes above snowline (`--glacial-strength`).
2. **Optional aeolian / pediment operator:** Soften arid `precip == 0` lowlands/pediments (verify on a rain-shadow desert patch).
3. **After full patch operator set is verified:** Global tiled GPU erosion across the sphere + `PlanetView` T0–T2.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` equal-area cells, 2D Morton per face; o6 = `49k`, o7 = `196k`, o8 = `786k`).
- **24 seven-neighbor corners:** Exactly 24 pixels at every `order >= 1` return `-1` for one diagonal neighbor.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Always put `float4` before `float2`/`uint` to avoid silent 8-byte interior + trailing padding (`MarkerRecord` is `float4 F; float2 OctPos; uint PackedHalfs; uint Meta;` = exact 32 B).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** `Frame`-lifetime buffers' first writer binds `AccessModifier::WriteOnly`; only use `BindFrameStart` when reading a persistent buffer *before* its writers (never inside a separate init group that runs after a writer in sequence order); Loom records barriers on every read-after-write.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
