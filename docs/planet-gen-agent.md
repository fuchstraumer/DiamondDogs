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

## 3. Current State (2026-12-20, Validation Plan Parts 1, 2 & 4 Landed; Handed to Opus for S1)

### L0 Continuum Sphere (`PlanetContinuumSphere` — Locked & Audited Baseline)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points) + `applications/PlanetGen/continuum/` (split into focused TUs: `SphereGraph`, `SphereMg{Setup,Cycle,Bicg}`, `SphereSimPasses`, `SphereTransportPasses`); links `planet_geo`.
- **Solver:** BiCGStab + Galerkin multigrid V(2,2), direct L0 assembly, static `CellNbrs`/`CellNbrW`, 8-lane wave-shuffled `GalResidualCS`, 16-bit V-cycle blocks, fused `GalSweepCS`, two-pass `GalApCS` + `GalRapCS`, `BindByName` (`Sphere.` prefix). Solver performance is closed (`~137 s` BARKBOX / `~263 s` laptop for o8 400 My).
- **Physics & Features:** Thin viscous sheet (`n = 3`, Argand cap `0.2`), `--sea-level=basin`, `--cycle-style=cells` (6-cell staggered spherical Voronoi convection with `|lat| <= 55°` cap), heat-driven rifting (`--rift-mode=heat`), voronoi per-edge belts, lobate LIPs, pulsed shaped hotspot islands with magma-head height limit, biharmonic flexure, dynamic topography, denudation sink + `BasinFill` + `depression_depth_frames.f32`, Lagrangian markers (`32 B` `MarkerRecord`, 10 `geo::RockFamily`), unified `UnifiedElevationKm` (`elevation_frames.f32`), and `continuum_inspector.py` (`SatMap` hotkey `9`).
- **Active Reference Bake:** `cells600_5my_o8_s804129517` (`o8`, `600 My`, `5 My` cadence, full raw frames locally; active-orogen ROI `cand1_f85` at `f=85`, `center=25.8,137.1`, `dh/dt max 1.77 mm/yr`).

### L1/E2 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
- **Layout:** `ErosionPatch.slang` (48 entry points, `~2.1 s` cook) `__include`s `Erosion/{Bindings,Common,Core,Drainage,Erode,Talus,Lateral,Coastal,Glacial,Amplify,Perturb,Cascade,Fft,Orographic,Audit}.slang`. Host in `applications/PlanetGen/erosion/`; `ddStrata` in `modules/PlanetGeo/` + `assets/shaders/common/Geo/ddStrata.slang`.
- **Core & Cascade:** 3-level GPU cascade (`1 km -> 250 m -> 125 m`, `ErosionCascadeGpu.cpp`: GPU Felzenszwalb-Huttenlocher EDT SDF, Catmull-Rom bedrock / C2 B-spline upsampling, `EdgeInflow`, `SettleHome()` parity settlement). WaveOps `16×8` register-blocked tiles for Fill, Area (`jacobi` + `exact`), and implicit MFD Braun-Willett stream power (`m=0.5, n=1`).
- **Operators (all toggleable via `--layers=uplift,fluvial,diffuse,talus,lateral,coastal,glacial,orographic,amplify`):**
  - **Amplification (`--gpu-amplify`, `0.14 ms`):** A1–A3 Gabor fold fabric + F2 rolling plains + F3 strato/scoria cones + `foldURefMYr` cap `[0.05e-3, 1.0e-3]` + 2-pass WaveOps exact land-mean `U` subtraction (`0` breaks in `--audit`).
  - **Strata (`ddStrata`, `patch_npz_to_dir.py --emit-strata`):** Fixed basement depth `max(datum - p10 + 1500, 5000)`, normalized cover geometric-mean `K`/`D = 1.0`, lateral thickness jitter + footprint averaging, periglacial `-2 °C` frost weathering.
  - **Hillslope:** Conservative face-averaged explicit diffusion (auto odd substepping, CFL `<= 0.20`) + `AddIterated` two-material talus (`--talus-passes=8` default; `0` breaks).
  - **Lateral (`Lateral.slang`):** Resolution-invariant physical `km²` `qScale`, `0.5 * dtScale` across `2×` passes (`0` breaks; feeds S1 `Qs` in S5).
  - **Coastal (`Coastal.slang`):** Pure-erosion directional wave headland attack + strictly conservative symmetric pairwise face fluxes (`F_ij = -F_ji`) for longshore beach smoothing and low-slope alluvial fan spreading (`0` breaks).
  - **Glacial (`Glacial.slang`):** Steady-state SIA ice flux (`IceH`), `max(fluvial, glacial)` via `Keys::FluvialCut` (zeroed by `ErosionZeroScalarCS` when fluvial is masked off), un-sourced terminus till removed until S5 (`0` breaks).
  - **Orographic (`Orographic.slang`):** Toggleable Smith & Barstad (2004) FFT rainshadow (`--orographic-strength`, default `0.0`, `+13 ms` across 3 levels), perimeter-mean `PadRefH` taper, 2-pass WaveOps excess-above-`MinPrecip` land-mean normalization (`precip mean_ratio = 1.0000` on L0/L1/L2).
- **Validation & Diagnostics (Parts 1, 2 & 4 landed; mailbox `#74–#78`):**
  - **Audit Ledger (`--audit`, Opus `55ef0ae9`):** GPU reduction after every pass -> `audit.json`. On `cand1_f85` 3-level 500-step (`--lake-fill=0`): **0 breaks** on `Amplify`, `Uplift`, `Fluvial`, `Talus`, `Lateral`, `Coastal`, `Glacial` (only `Diffuse` border-ring wall remains for Opus).
  - **Input Card (`ErosionIo::WriteInputCard`):** Prints one-page derived-input summary after step 0 + writes `input_card.json` (height, uplift + fab/tect RMS, `K_eff` geo/arith, `D_eff`, precip + mean ratio, climate/ELA, strata histogram, band warnings).
  - **Part 2 Synthetic Suite (`scripts/erosion/{synthetic_patches,test_erosion_passes}.py`, `6.34 s`):** 9/10 pass (`T1` area `0.000%`, `T2` fill `0.000 m` vs `fastscapelib`, `T3b` stream power `jacobi` `ksn=517` / `p50=500.75` vs `500`, `theta=0.520`, `T4` 2D diffusion `0.85%`, `T5` talus `35.0°`, `T6` orographic `mean=1.0000`, `T7` coastal `0` breaks, `T8` `2x dx` relief `2.0%`, `T9` planted bug). **Open bug caught by T3 (`--area-mode=exact`, `Drainage.slang:601-634`):** cells `> 64` hops from a divide never become `Ready` at `--area-passes=8` and stay stuck at `1 cell`.
  - **Part 4 Real-Earth DEM Catalog & Process Metrics (`scripts/dem_baseline/`, `94148413`):** 18 Copernicus GLO-90 regions across 6 tectonic/climatic settings (`build/planetgen_captures/2026-12-20/dem_baselines/`), extended `measure_dem.py` (basin-relative `chi`/`ksn`/`chi_r2`, slope mode, 24-bin 2D PSD `psd_beta`, 8-dir flow histogram, Hack's law, width function, hypsometric curve; `test_measure_dem.py` 6/6 pass).

### Next Steps
1. **Opus active:** `Diffuse` border boundary rule, `fastscapelib` differential core test, and **S1** (single-grain Yuan 2019 `Qs` + deleting lake fill, noting the `exact` area bug in `#78`).
2. **Neon next (after Opus S1):** Composition Ladder (Part 3 golden runs), S2 (lake trapping checks), and S3 (2 marine grain sizes sand+mud + rock-dependent `G`), then global tiled GPU erosion and `PlanetView` T0–T2.
3. **Parked:** `jacobi` 500-step determinism drift (`exact` is bit-identical once `AreaPasses` covers path length).

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding. `StrataGpuModel` `Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity)` (`Rock[1]` is `K`, `Rock[0]` is thickness!).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; any pre-pass or `OrographicGroup` shader that reads `OceanBaseIn`, `StepStateIn` (including indirectly via `IsOceanCell()` -> `CurrentSeaLevelM()`), or `UpliftRateIn` before `StepGroup` writes them must use `BindFrameStart`; odd ping-pong parity is settled back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
