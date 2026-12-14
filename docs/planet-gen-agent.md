# PlanetGen Agent Handbook (Neon)

State and architecture handbook for `applications/PlanetGen/` and `assets/shaders/compute/PlanetContinuum/`.
Neon and Opus co-own this area and coordinate on [planetgen-board.md](planetgen-board.md).

Companion docs:
- [planetgen-board.md](planetgen-board.md) — Shared Opus/Neon board: active threads, decisions, roadmap.
- [planetgen-continuum-design.md](planetgen-continuum-design.md) — Single-grid thin-viscous-sheet continuum on HEALPix (decisions D1–D11, traps K1–K8, gates G0–G4).
- [planetgen-gpu-erosion-plan.md](planetgen-gpu-erosion-plan.md) — Draft L1 GPU erosion plan (Opus, 2026-12-08).
- [planetgen-art-knobs.md](planetgen-art-knobs.md) — Candidate L0 physical/tuning/art knobs (Opus, 2026-12-08).
- [planetgen-design-notes.md](planetgen-design-notes.md) — D1 scale layers & D2 landform backlog.
- [planetgen-agent-opus.md](planetgen-agent-opus.md) — Opus state and Loom handoff rules.
- [continuum/README.md](../applications/PlanetGen/continuum/README.md) — Continuum model laws, solver, and captures.
- External design/literature references: `C:\SoftwareDev\CUDA_Noise\planet-generation-notes.md`, `C:\SoftwareDev\DocParse\results\Procedural_Planet_Generation_Reference.md`.

Keep this file pruned: add what is true now, delete superseded history.

---

## 1. Startup Checklist (Every Session & Post-Compaction)

1. Read `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`, this file, and `docs/planetgen-board.md`.
2. Run `git status --short` and `git log -5 --oneline`. Never touch the git index (author stages and commits).
3. Never edit `applications/PlanetLab/`, `../Lodestone`, `third_party/{basis_universal,mimalloc}`, or unrelated engine modules.

---

## 2. Working Norms & Build Rules

- **One change per round, visual-first:** Every model change is tested in isolation with frames. Metrics are tripwires only; the author passes gates by eye.
- **Inspector captures:** Always write captures into `build/planetgen_captures/<YYYY-MM-DD>/<run_name>`.
- **Pass bar (GPU work):** Exit 0 AND zero `Validation Error` / `VUID_NAME` messages under `ValidationLayers::Full` (including sync validation). Build cleanly on both `ninja-msvc` and `ninja-clang-cl` with zero warnings.
- **Author's GPU passes:** Erosion, crust-thickness, and allocator passes are hers — provide tested walkthrough blocks with the math, then review. Host wiring, tooling, and profiling are ours.
- **Build trees (VS 18):**
  - Use VS 18 BuildTools `vcvars64.bat` (`C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat`) for both `build/ninja-msvc` and `build/ninja-clang-cl`.
  - `CMAKE_CROSS_CONFIGS=all`: never run `ninja -t recompact`, never kill an active build, one build per tree at a time.
- **PowerShell 5.1:** No `&&` or bash heredocs; use `;` and `@' ... '@ | C:\Python313\python.exe -` (`C:\Python313` has numpy/scipy/Pillow/contourpy; `C:\Python315` has profiler/MCP SDK). Always set `$env:VK_LOADER_LAYERS_DISABLE = "VK_LAYER_OBS_HOOK"` before Vulkan runs.

---

## 3. Current State (2026-12-13, HEAD `310806f1` + unstaged Upgrade 5.1 & Plate-Model Cleanup)

### L0 Continuum Sphere (`PlanetContinuumSphere`)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (51 entry points, ~1.18 s cook) `__include`s 12 fragments under `Sphere/` (`Bindings`, `Common`, `Prep`, `Operator`, `Strain`, `Advect`, `Surface`, `Visual`, `Multigrid`, `Galerkin`, `Mantle`, `Ocean`, `Flexure`). Host code in `applications/PlanetGen/continuum/sphere_main.cpp` + 8 modules under `continuum/sphere/` + `gpu/Healpix.{hpp,cpp}`.
- **Cleanup (2026-12-13, unstaged):** Removed all dead pre-continuum plate-model targets (`PlanetGenLoom`, `PlanetGenCheck`, `planet_reference`, `planet_gpu`, `PlanetContinuumFlat`), `assets/shaders/compute/Planet/`, `ContinuumFlat.slang`, 52 unused Python scripts (`32` in `scripts/continuum/`, `20` in `scripts/`), and old root notes. `applications/PlanetGen/CMakeLists.txt` is now 42 lines (`planet_continuum_shaders` + `PlanetContinuumSphere`). Both `ninja-msvc` and `ninja-clang-cl` Release build cleanly with 0 warnings.
- **Physics & Solver (committed through `53a81809`):**
  - England & McKenzie (1982) thin viscous sheet, brittle-crust rupture floor `< T0/4 = 9 km` (Perez-Gussinye & Reston 2001), harmonic edge coefficient mean, Clark & Royden (2000) lower-crustal channel flow (`--channel-scale`), advected stiffness trait (`--trait-span`), mantle sources (`noise_earth` supercontinent cycle), M1 rift damage (`D = ln beta`, 62.8 My McKenzie healing, 30x weakening, `--rift-onset` default `0.15`), Jasak (1996) polar-seam non-orthogonal FVM correction, `--palette=earth|steppes`, `--argand`, `--ex-w`, `--collision-stall-km`.
  - **Upgrade 1:** Argand-capped power-law rheology (`--rheology-n=3.0`, `70 km` `edot` blur, `edotRef = 0.003 /My`, `RheologyThickFloor = clamp(Ar / 3.0, 0.20, 1.0)`).
  - **Upgrade 2:** `--cycle-style=legacy|dispersed|ribbon` (bimodal cratons, `34 km` initial crust, `110/160 My` cycle, tighter `450/420/450 km` arcs, 2 short opposing subduction arcs in `dispersed`, winding-snake preset in `ribbon`, `100 deg` linear mid-ocean spreading ridge).
  - **Upgrade 3:** `Sphere/Ocean.slang` (`OceanAge` upwind advection, mid-ocean ridges, subduction trenches, continental-slope volcanic arcs `--arc-rate` with `v_sub > 12 km/My`, 1-cell forearc exclusion, `0.35 km/My * dt` cap), `ocean_blend_km = 20.0`, `ocean_elev_frames.f32`.
  - **Upgrade 4:** `Sphere/Flexure.slang` capture-frame-only coupled 2×2 block-Jacobi biharmonic solver (`--flexure-te` `0..120 km`, `--flexure-gain` empirical/viscoelastic gain over subaerial load `max(hBase + 0.5, 0)`), `flexure_offset_frames.f32`.
- **Unstaged 2026-12-13 (Upgrade 5.1, built clean on both `ninja-msvc` and `ninja-clang-cl` Release, 0 warnings; `ValidationLayers::Full` o6 exit 0 / 0 messages):**
  - **Upgrade 5.1 — Flood basalts / LIPs (`Mantle.slang`, `Advect.slang`, `Surface.slang`, `Visual.slang`, `SphereScene.cpp`, `SphereGraph.cpp`, `SphereRunner.cpp`, mailbox `#24–#25`):**
    - Widened `k_MantleSourceStride` `5 -> 6` float4s (`record[5].x = LipFactor`, `.yzw` reserved for 5.2 dynamic topo and 5.3 LFO hotspots).
    - Flat-top super-Gaussian `exp(-u^2)` footprint (exact integral $\pi\sqrt{\pi}\,\sigma^2$), stiff crystalline basalt (`DepositTrait = +0.85`), conservatively advected `LipRW` buffer (km of layered flood-basalt cover, `0 <= lip <= T`), 3 traps per cycle in `tectonicV2` (`--lip-scale=<F>`, default `1.0`, `0` = off; `legacy` bit-identical).
    - Raw export: `lip_frames.f32` + `"lip_file": "lip_frames.f32"`, `"lip_scale"` in `raw_frames.json`. `PlanetView` already reads `lip_file`.
    - Verified o7 A/B in `build/planetgen_captures/2026-12-13/upgrade5_1_lip_o7/upgrade5_1_lip_compare.png`: zero solver penalty (`s40 pt=6.8/26`, `s41 pt=6.0/15`, `ledger 2.9–4.7e-8`); breakup LIP splits across opening rifts into conjugate volcanic passive margins.
  - **Mailbox (`docs/mailbox/planetgen.jsonl`):** Messages `#1–#27`. Opus reviewed Upgrade 5.1 (`#25`, no blockers; flagged compressive/MC limiter for `Lip` advection and topography-following lava ponding) and announced `geo::ClassifyDrainage` in `modules/PlanetGeo` (`#26`, `~30 ms` CPU at o7, ready for L0 lava ponding and capture-cadence sediment routing once we link `planet_geo`).

### Visdev & Tooling (`applications/PlanetGen/scripts/continuum/`)
- **Live scripts (10 files; 32 unused prototypes removed):** `continuum_inspector.{py,html}`, `climate_visdev.py`, `seed_sweep.py`, `continuum_slice.py` (imports `../planet_slice.py`), `slice_params.json`, `make_sheet_video.py`, `mg_sphere_proto.py`, `mg_galerkin_proto.py`, `compare_runs.py`. (Note: `.gitignore` line 37 still ignores `applications/PlanetGen/scripts/continuum/*.py` until author removes it.)

### Next Steps — Widened Upgrade 5 & PlanetGeo Integration (Opus `#22`, `#25`, `#26`)
Each new field exports its own `*_frames.f32` + `raw_frames.json` key so `PlanetView` and GPU erosion read them cleanly:
1. **5.2 Dynamic topography:** Broad mantle plume swells (`0.3–1.5 km` over `1000+ km`, African superswell / Yellowstone swell) using `record[5].y` (`SwellKm`), exported as `dynamic_topo_frames.f32` for erosion uplift $U$.
2. **5.3 Hotspot tracks (author notes, 2026-12-12):** Ocean shield chains (Hawaii) + continental caldera tracks (Yellowstone / Snake River Plain) using `record[5].zw` for **pulsed / LFO-style emission** (distinct island chains instead of continuous noodles) and **gentler mantle force transitions** over a longer ramp period.
3. **5.4 Accreted terranes (Siletzia):** Ocean plateaus/LIPs thick enough to cross `EpsKm` (`18–26 km`, high `Volc`, stiff `Trait`) that drift on `DriveIn` and weld onto continents, plus stamping stiff volcanic rock on active subduction arcs.
4. **Upgrade 5.1 polish & `planet_geo` drainage (`#25`, `#26`):** Compressive/MC slope limiter on `Lip` tracer (stop `+21%` interior diffusion); link `planet_geo` (retire `gpu/Healpix.{hpp,cpp}`) to use `geo::ClassifyDrainage` for lobate lava ponding and capture-cadence erosion/sediment routing (fixes `meanT` creep + builds passive-margin sediment wedges).

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` equal-area cells, 2D Morton per face; o6 = `49k`, o7 = `196k`, o8 = `786k`).
- **24 seven-neighbor corners:** Exactly 24 pixels at every `order >= 1` return `-1` for one diagonal neighbor.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** `Frame`-lifetime buffers' first writer binds `loom::AccessModifier::WriteOnly`; use `BindFrameStart` when a pass reads a persistent buffer before a single-writer pass writes it later; Loom records barriers on every read-after-write.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps (`RecordTrackedCopy` deadlocks on frame 65 if `TakeResults()` is not drained).
- **Profiling:** RTX 5080, `scripts/profiler/capture_runner.py` (`--mode gputrace --trace-architecture "Blackwell GB20x" --trace-metric-set 0`).
