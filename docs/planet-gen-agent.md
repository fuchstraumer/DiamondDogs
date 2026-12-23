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

### Climate Research Brief (2026-12-22, Dispatched to Cloud Agents)
- Wrote `docs/2026-12-22-climate-research-brief.md` covering Q1–Q4: seasonal 2D EBM + monsoons, 2D Stommel–Munk ocean gyres + coastal upwelling, Hadley/ITCZ subsidence + curved-wind LFPM moisture recycling, and hybrid coarse-LFPM (order 6) -> fine-GeoDS (distributed tile-by-tile) + sharp Endless Space 2 biome cohesion ($\gamma$) biasing.

### L1/E2 GPU Erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
- **Status (`a0d48256`, Opus Rounds 2–6):** Opus is working downstream on BARKBOX (S1–S2 lakes, Roering creep, coarse-guided borders). Keep Neon work on independent L0/upstream/pipeline items to avoid merge conflicts.

### Next Steps (Independent of Opus's Downstream Erosion)
1. **Flag for Opus (reminder to tell author):** Share `terrane_id` downstream hooks for erosion/amplification: (a) suture-zone `K` boost along `terrane_id` jumps so rivers carve along real tectonic sutures, (b) per-terrane strata thickness/dip/albedo variation so accreted arcs contrast with cratons, plus later (c) endemic flora/biogeography sub-palettes and (d) geologic province / resource / POI naming.
2. **Immediate independent L0/upstream items:**
   - **Adopt `foundation::cli::CommandLine`** in `PlanetContinuumSphere` (`SphereOptions.cpp`) if desired.
   - **Unified Priority-Flood:** unify the 4 Priority-Flood copies (`PatchTransforms.cpp`, `SphereScene.cpp`, `PlanetGeo/Drainage.cpp`, and `ErosionFlood.hpp`) into `foundation`/`PlanetGeo` after Opus's SIMD round.
   - **Climate pipeline (when cloud brief returns):** implement `planet.ProjectClimate` (`cc::Kind` + C++23 SIMD) + GeoDS fine-tile precipitation downscaling.
2. **CPU / Virtual-Memory Optimization Backlog (VTune `--config Profile` + `foundation`):**
   - **`foundation` `VirtualMemory` + `MappedFile` toolbox & single packed continuum archive:** Pack the ~20 `.f32` files (`~7.6 GB` at o8 600 My) into one binary archive with an upfront header + page-aligned TOC. On the reader side (`PlanetPatchExtract`), zero-copy `MappedFile` + nested HEALPix Morton locality drops I/O from `~60 MB` to `~3–5 MB` and enables lazy ROI-only `KMult` evaluation. On the writer side (`PlanetContinuumSphere`), streaming/mapped writes drop peak host RAM from `~7.6 GB -> ~50 MB` and persist frames incrementally.
   - **`PlanetPatchExtract` (`620 ms -> ~150–250 ms` target):** Precompute one `(pix[4], w[4])` HEALPix gather table per pixel in `SampleGnomonicPatch` and reuse across all ~10 fields; optimize `ComputeEdgeInflow` Priority-Flood heap; optimize `FloodConnectedOceanSphere` BFS.
   - **`PlanetContinuumSphere` per-capture CPU (`~20–30 s` over 121 captures):** Optimize `SolveDepressions` Priority-Flood (`~10–18 s`), vectorize/histogram `SolveSeaLevelForWaterVolume` (`~4–7 s`, 40 full scans/capture), and pass `mesh.CellNbrs` into `FloodConnectedOceanSphere` (`~2.5–5 s`).
3. **Later:** Part 3 composition ladder, S3 marine grain sizes + rock-dependent `G`, global tiled GPU erosion, `PlanetView` T0–T2.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` cells; o6 = `49k`, o7 = `196k`, o8 = `786k`). Exactly 24 seven-neighbor corners return `-1` for one diagonal neighbor at every `order >= 1`.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Put `float4` before `float2`/`uint` to avoid silent 8-byte padding. `StrataGpuModel` `Rock = (Thickness_m, Erodibility, TalusAngle_deg, Diffusivity)` (`Rock[1]` is `K`, `Rock[0]` is thickness!).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** First writer of a `Frame` buffer binds `AccessModifier::WriteOnly`; any pre-pass or `OrographicGroup` shader that reads `OceanBaseIn`, `StepStateIn` (including indirectly via `IsOceanCell()` -> `CurrentSeaLevelM()`), or `UpliftRateIn` before `StepGroup` writes them must use `BindFrameStart`; odd ping-pong parity is settled back to `Home` via `SettleHome()`.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
