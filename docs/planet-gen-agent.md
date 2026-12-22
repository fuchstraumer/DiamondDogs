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

## 3. Current State (2026-12-22, Pulled Opus Round 6 `a0d48256`, Landed `planet_patch` C++ Transforms + SIMD)

### L0 Continuum Sphere (`PlanetContinuumSphere` — Locked & Audited Baseline)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (72 entry points) + `applications/PlanetGen/continuum/` (split into focused TUs: `SphereGraph`, `SphereMg{Setup,Cycle,Bicg}`, `SphereSimPasses`, `SphereTransportPasses`); links `planet_geo`.
- **Solver:** BiCGStab + Galerkin multigrid V(2,2), direct L0 assembly, static `CellNbrs`/`CellNbrW`, 8-lane wave-shuffled `GalResidualCS`, 16-bit V-cycle blocks, fused `GalSweepCS`, two-pass `GalApCS` + `GalRapCS`, `BindByName` (`Sphere.` prefix). Solver performance is closed (`~137 s` BARKBOX / `~263 s` laptop for o8 400 My).
- **Physics & Features:** Thin viscous sheet (`n = 3`, Argand cap `0.2`), `--sea-level=basin`, `--cycle-style=cells` (6-cell staggered spherical Voronoi convection with `|lat| <= 55°` cap), heat-driven rifting (`--rift-mode=heat`), voronoi per-edge belts, lobate LIPs, pulsed shaped hotspot islands with magma-head height limit, biharmonic flexure, dynamic topography, denudation sink + `BasinFill` + `depression_depth_frames.f32`, Lagrangian markers (`32 B` `MarkerRecord`, 10 `geo::RockFamily`), unified `UnifiedElevationKm` (`elevation_frames.f32`), and `continuum_inspector.py` (`SatMap` hotkey `9`; `dynamic_topo` coastline fixed to `_compute_elevation_m >= 0.0`).
- **Active Reference Bake:** `cells600_5my_o8_s804129517` (`o8`, `600 My`, `5 My` cadence, full raw frames locally; active-orogen ROI `cand1_f85` at `f=85`, `center=25.8,137.1`, `dh/dt max 1.77 mm/yr`).

### L0 -> L1 C++ Patch Extraction (`planet_patch`, `PlanetPatchExtract`, `planet_patch_tests` — Unstaged on `a0d48256`)
- **Pure-CPU transform library (`applications/PlanetGen/patch/`):** Replaces Python `e0_patch.py` + `patch_npz_to_dir.py` with zero RHI/Vulkan dependency (links `foundation`, `planet_geo`, `content_compiler`).
  - Discrete stateless transforms (`PatchTransforms.{hpp,cpp}`): `LoadContinuumFrame`, `FloodConnectedOceanSphere` (global L0 8-connected HEALPix BFS separating true ocean from below-sea enclosed continental rift/foreland basins), `FloodConnectedOceanPatch` (2D border-seeded BFS), `SampleGnomonicPatch` (`geo::Healpix` bilinear + 8-neighbor seam fallback + separable Gaussian blur + nematic fold strike), `ComputeEdgeInflow` (Barnes 2014 Priority-Flood + D8 + Kahn's topological area), `DerivePatchFieldsAndStrata` (`ddStrata` JSON normalized to cover geometric-mean `K = 1.0`, `D = 1.0`).
  - **ContentCompiler integration (`PatchKinds.{hpp,cpp}`):** Registers `planet.ConnectedOceanPatch` and `planet.ExtractContinuumPatch` as `cc::Kind` nodes emitting `cc::field::FieldSamples` (`CpuBytes`) artifacts for `cc::Executor`.
  - **Foundation SIMD additions (`foundation/include/math/`):** Added unaligned `math::Vector::Load`/`Store` (DX + WASM) and `math::DoubleVector::Load`/`Store` (AVX2 + Scalar).
  - **SIMD & perf (`PatchTransforms.cpp`):** `math::DoubleVector3x4` gnomonic rays, `math::Vector` 4-wide `GaussianBlur2D` (sequential `d`-outer/`x`-inner vertical pass) + array passes, `foundation::SmallVector` (`kernel` inline 128). Full o8 `cand1_f85` (`768×768`) extraction dropped `2,051 ms -> 620 ms` (`3.31×`, `corr 0.99997` on `start_m`, `0.99989` on `U`, `0.99998` on `basin_fill`, `489` L0 enclosed below-sea basin cells detected).
  - **Verification:** `ninja-clang-cl` Release `0` warnings; `planet_patch_tests` `6/6` pass (`2 ms`); `math_double_scalar_tests` `13/13` pass (`8 ms`); `PlanetErosionPatch` smoke run on C++-extracted `cpp_patch_cand1_f85` under `--validation-full` exited `0` with `0` errors.

### L1/E2 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
- **Status (`a0d48256`, Opus Rounds 2–6):** Opus landed S1 single-grain Yuan 2019 `Qs` (`--deposition-g=1`, `--lake-fill` removed), Roering nonlinear creep + stochastic rounding (`AddUnbiased`), coarse-level `K` calibration (`--level-k-scale`), basin-fill external sediment supply (`SedSupply`), high-ground-weighted block-mean anchoring (`--anchor-block=8`), S2 fill-spill-merge lakes (`ErosionLakes.{hpp,cpp}`, single outlet + MFD deltas, `lake_state.npy` where code `3` = dry closed-basin floor, default `--lake-every=1 --area-passes=64`), `Coastal.slang` surface-height alluvial fans, and coarse-guided fine borders (`--edge-follow=1`, suite **16/16**, `0` validation messages).
- **Mailbox:** `#89` answered `#83` and `#88` (`atlas` NE basin check, `7–8.3 km` start height decomposition, `U < 0` Eulerian decomposition); `#90` reports `planet_patch` + `foundation/include/math` `Load`/`Store`.

### Next Steps (Independent of Opus's Downstream Erosion)
1. **L0 / Upstream backlog (author's pick):**
   - Port order-6 `climate_visdev` pass into a C++ `planet.ProjectClimate` transform (and `cc::Kind`) so `precip.npy`, `wind_x`, `wind_y`, and `sea_level_temp_c` come straight out of `PlanetPatchExtract`.
   - Wire `FloodConnectedOceanSphere` into `PlanetContinuumSphere` (`SphereScene.cpp` / `Visual.slang`) so L0 atlases and raw captures separate inland seas/evaporite basins from ocean at capture time.
   - L0 heat-rift cleanup (`SphereRifts.cpp`: include dynamic rifts in `dt`, natural rift walk termination, strength-aware core, rift-end swell) and/or label-only exhumed metamorphic surface stamping.
   - Extract shared Priority-Flood template into `foundation` / `PlanetGeo` (once Opus finishes editing `ErosionFlood.hpp`).
2. **Later:** Part 3 composition ladder, S3 marine grain sizes (sand + mud) + rock-dependent `G`, global tiled GPU erosion, `PlanetView` T0–T2.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding. `StrataGpuModel` `Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity)` (`Rock[1]` is `K`, `Rock[0]` is thickness!).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; any pre-pass or `OrographicGroup` shader that reads `OceanBaseIn`, `StepStateIn` (including indirectly via `IsOceanCell()` -> `CurrentSeaLevelM()`), or `UpliftRateIn` before `StepGroup` writes them must use `BindFrameStart`; odd ping-pong parity is settled back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
