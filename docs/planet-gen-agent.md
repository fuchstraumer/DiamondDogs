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

## 3. Current State (2026-12-12, HEAD `c092375b` + unstaged Upgrade 4 & Linear Ridge)

### L0 Continuum Sphere (`PlanetContinuumSphere`)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (51 entry points, ~1.7 s cook) `__include`s 12 fragments under `Sphere/` (`Bindings`, `Common`, `Prep`, `Operator`, `Strain`, `Advect`, `Surface`, `Visual`, `Multigrid`, `Galerkin`, `Mantle`, `Ocean`, `Flexure`). Host code in `applications/PlanetGen/continuum/sphere_main.cpp` + 8 modules under `continuum/sphere/`.
- **Physics & Solver (committed through `c092375b`):**
  - England & McKenzie (1982) thin viscous sheet (linear stiffness `C = Lc^2 * th`), brittle-crust rupture floor `< T0/4 = 9 km` (Perez-Gussinye & Reston 2001), harmonic edge coefficient mean, Clark & Royden (2000) lower-crustal channel flow (`--channel-scale`), advected stiffness trait (`--trait-span`), mantle sources (`noise_earth` supercontinent cycle), M1 rift damage (`D = ln beta`, 62.8 My McKenzie healing, 30x weakening, `--rift-onset` default `0.15`), Jasak (1996) polar-seam non-orthogonal FVM correction, `--palette=earth|steppes`, `--argand`, `--ex-w`, `--collision-stall-km` (default `0`, off).
  - **Upgrade 1:** Argand-capped power-law rheology (`--rheology-n=3.0`, `70 km` `edot` blur, `edotRef = 0.003 /My`, `RheologyThickFloor = clamp(Ar / 3.0, 0.20, 1.0)`).
  - **Upgrade 2:** `--cycle-style=legacy|dispersed|ribbon` (bimodal cratons, `34 km` initial crust, `110/160 My` cycle, tighter `450/420/450 km` arcs, 2 short opposing subduction arcs in `dispersed`, winding-snake preset in `ribbon`).
  - **Upgrade 3:** `Sphere/Ocean.slang` (`OceanAge` upwind advection, mid-ocean ridges, subduction trenches, volcanic arcs `--arc-rate`), strictly outside BiCGStab/MG (`ocean_blend_km = 20.0`, `ocean_elev_frames.f32`).
- **Unstaged 2026-12-12 (built clean on both `ninja-msvc` and `ninja-clang-cl` Release, 0 warnings; `ValidationLayers::Full` o6 clean):**
  - **Time-series hypsometry check (`hypsometry_timeseries_o7`, mailbox `#17`):** Confirmed Opus's phase hypothesis across `s6`, `s40`, `s41`: active assembly (`75–90 My`) hits Earth's `p99 - p90` (`2.73–3.21 km`) while `p90` sits at `1.47–1.86 km`. Snapshot time picks the tectonic epoch (`75–100 My` = active Himalayan orogeny, `160–220 My` = young rifted Atlantic, `240–270 My` = mature circum-Pacific).
  - **Upgrade 4 — Elastic Lithospheric Flexural Isostasy (`Sphere/Flexure.slang`, `SphereGraph.cpp`, `SphereRunner.cpp`, `Visual.slang`, mailbox `#18–#21`):**
    - Coupled 2×2 block-Jacobi biharmonic solver `(1 + ell^4 nabla^4) w = h_load`, run on capture frames only (`FlexureGroup`, zero BiCGStab/MG coupling, `< 0.1s` overhead). Verified `< 0.7%` L2 error + exact grid forebulge location (`Te = 35/65/85 km`, `E = 70 GPa`, `nu = 0.25`, `rho_m = 3300`, `sweeps = even ceil(12 * c2d)`).
    - CLI: `--flexure-te=<km>` (default `0.0` = off, range `0..120`; `65–85 km` gives cratonic `200–300 km` foreland basins) and `--flexure-gain=<F>` (default `1.0`, empirical/viscoelastic gain knob over subaerial load `hLoad = max(hBase + 0.5, 0)` — zero and continuous across coastlines so no coastal rims).
    - Raw export: `flexure_offset_frames.f32` + `"flexure_offset_file"`, `"flexure_te_km"`, `"flexure_gain"` in `raw_frames.json`.
  - **Upgrade 3 arc refinement (`Sphere/Ocean.slang`, mailbox `#19`, `#23`):** Raised subduction threshold `4 -> 12 km/My`, tagged 1-cell shoreline as forearc (`OceanStateOut.y = 1`) so volcanic arcs erupt `100–200 km` inland (eliminating coastal beach-dikes), smoothed `ArcPropagateCS` (`0.65 -> 0.85`), and added hard per-cell per-step cap `0.35 km/My * dt`.
  - **Linear mid-ocean spreading ridge (`SphereScene.cpp`, mailbox `#23`):** Replaced the `3000 km` circular antipodal upwelling dome in `BuildSupercontinentCycle` (`tectonicV2`) with a `100 deg` linear spreading ridge arc (`650 km` half-width).
  - **Full o8 stress test & animation (`2026-12-12/s41_o8_300my_anim`):** `786k` cells, `dx = 25.5 km`, `1,683` steps, `151` frames (`2 My` interval), `Tmax = 70.13 km`, `pt = 7.6/24`, `ledger = 1.17e-7`, `wall = 170s`; stitched `s41_o8_300my_atlas.mp4` and `s41_o8_300my_sheet.mp4`.
  - **Mailbox (`docs/mailbox/planetgen.jsonl`):** Messages `#1–#23`. Opus approved Upgrade 4 (`#20`) and queued widened Upgrade 5 (`#22`, `docs/planetgen-gpu-erosion-plan.md` §8.1 Group 1) in parallel with his E0–E2 GPU erosion.

### Visdev & Tooling (`applications/PlanetGen/scripts/continuum/`)
- **`seed_sweep.py`**, **`climate_visdev.py`**, **`continuum_inspector.{py,html}`** (WebGL 3D Globe mode + visdev layers).

### Next Steps — Widened Upgrade 5 (Opus `#22`, parallel with E0–E2 erosion)
Each new field exports its own `*_frames.f32` + `raw_frames.json` key so `PlanetView` and GPU erosion read them cleanly:
1. **5.1 Flood basalts / LIPs (DONE 2026-12-13, unstaged):** Widened mantle source stride `5 -> 6` float4s (`extra.x = LipFactor`, `.yzw` reserved for 5.2/5.3), flat-top super-Gaussian `exp(-u^2)` traps (`DepositTrait = +0.85`), conservatively advected `LipRW` buffer (km of layered flood-basalt cover), `--lip-scale` (default `1.0`), exported as `lip_frames.f32` + `"lip_file"`/`"lip_scale"` in `raw_frames.json`. Both `ninja-msvc` and `ninja-clang-cl` Release clean (0 warnings), `ValidationLayers::Full` o6 clean, o7 A/B verified in `2026-12-13/upgrade5_1_lip_o7/upgrade5_1_lip_compare.png` (zero solver penalty).
2. **5.2 Dynamic topography:** Plume swells (`0.3–1.5 km` over `1000+ km`, African superswell / Yellowstone swell) exported as `dynamic_topo_frames.f32` for erosion uplift $U$.
3. **5.3 Hotspot tracks (author notes, 2026-12-12):** Ocean shield chains (Hawaii) + continental caldera tracks (Yellowstone / Snake River Plain). Incorporate author's two requests: (a) **pulsed / LFO-style emission pace** so ocean hotspot tracks form distinct island/seamount chains instead of continuous noodles, and (b) **gentler mantle force transitions** over a longer period so plate direction bends curve more organically (like the Hawaiian–Emperor bend).
4. **5.4 Accreted terranes (Siletzia):** Ocean plateaus/LIPs thick enough to cross `EpsKm` that drift on `DriveIn` and weld onto continents, plus stamping stiff volcanic rock on active subduction arcs.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` equal-area cells, 2D Morton per face; o6 = `49k`, o7 = `196k`, o8 = `786k`).
- **24 seven-neighbor corners:** Exactly 24 pixels at every `order >= 1` return `-1` for one diagonal neighbor.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** `Frame`-lifetime buffers' first writer binds `loom::AccessModifier::WriteOnly`; use `BindFrameStart` when a pass reads a persistent buffer before a single-writer pass writes it later; Loom records barriers on every read-after-write.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps (`RecordTrackedCopy` deadlocks on frame 65 if `TakeResults()` is not drained).
- **Profiling:** RTX 5080, `scripts/profiler/capture_runner.py` (`--mode gputrace --trace-architecture "Blackwell GB20x" --trace-metric-set 0`).
