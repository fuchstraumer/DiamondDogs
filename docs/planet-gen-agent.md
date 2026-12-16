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

## 3. Current State (2026-12-15, HEAD `33cf16c6` + unstaged `#32/#34` Marker Fixes, 4 `Meta` History Channels & Web Inspector Layers)

### L0 Continuum Sphere (`PlanetContinuumSphere`)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (60 entry points, ~1.47 s cook) `__include`s 12 fragments under `Sphere/` (`Bindings`, `Common`, `Prep`, `Operator`, `Strain`, `Advect`, `Surface`, `Visual`, `Multigrid`, `Galerkin`, `Mantle`, `Ocean`, `Flexure`) plus 4 marker fragments under `Sphere/Markers/` (`Common`, `Allocator`, `Advect`, `TileSortP2G`). Host code in `applications/PlanetGen/continuum/sphere_main.cpp` + 8 modules under `continuum/sphere/`; links `planet_geo` (`gpu/Healpix` retired in `0428b7ca`).
- **Physics & Solver (committed through `0428b7ca`):**
  - England & McKenzie (1982) thin viscous sheet, brittle-crust rupture floor `< T0/4 = 9 km`, harmonic edge mean, Clark & Royden (2000) lower-crustal channel flow, advected stiffness trait, mantle sources (`noise_earth` supercontinent cycle), M1 rift damage (`D = ln beta`, 62.8 My healing, 30x weakening, `--rift-onset`), Jasak (1996) polar-seam non-orthogonal FVM correction, `--palette=earth|steppes`, `--argand`, `--ex-w`, `--collision-stall-km`.
  - **Upgrade 1:** Argand-capped power-law rheology (`--rheology-n=3.0`, `70 km` `edot` blur, `RheologyThickFloor = clamp(Ar / 3.0, 0.20, 1.0)`).
  - **Upgrade 2:** `--cycle-style=legacy|dispersed|ribbon` (bimodal cratons, `34 km` initial crust, `110/160 My` cycle, tighter arcs, `100 deg` linear spreading ridge).
  - **Upgrade 3:** `Sphere/Ocean.slang` (`OceanAge`, ridges, trenches, inland volcanic arcs `--arc-rate` with `v_sub > 12 km/My`, 1-cell forearc exclusion, `0.35 km/My * dt` cap, `ocean_elev_frames.f32`).
  - **Upgrade 4:** `Sphere/Flexure.slang` capture-frame-only coupled 2×2 block-Jacobi biharmonic solver (`--flexure-te`, `--flexure-gain`, `flexure_offset_frames.f32`).
  - **Upgrade 5.1:** Flood basalts / LIPs (`k_MantleSourceStride = 6`, `--lip-scale`, `2.0 My` pulse, lobate downhill ponding via `geo::ClassifyDrainage` into `LipDepositIn`, compressive Superbee limiter on Eulerian `Lip` fallback, `lip_frames.f32`).
- **Committed (`33cf16c6`) + Unstaged 2026-12-15 — LD1 / LD2 / LD3 / LD6 Foundation + `#32/#34` Fixes + 4 `Meta` History Channels (built clean on `ninja-clang-cl` Release, 0 warnings in PlanetGen, `1.56 s` cook; `ValidationLayers::Full` o6 exit 0 / 0 messages, `ovf=0`, `lost=0`):**
  - **32-byte `std430` `MarkerRecord` (`Bindings.slang`):** `float4 F` (2×2 deformation gradient in 6-face cube tangent frame, exact 2×2 SVD clamp `[0.02, 50.0]`), `float2 OctPos` (fp32 octahedral unit-sphere position), `uint PackedHalfs` (`fp16` write-once `resurface_time_my` + `lipKm`), `uint Meta` (`4b rockFamily` + `1b alive` + `11b terraneId` [2047 IDs] + `7b peakThickKm` [0..127 km] + `6b paleoSinLat` [-1..1] + `3b peakDamage` [0..1.5]).
  - **Sparse `8×8` tile pool (`Sphere/Markers/Allocator.slang`):** `TileCellShift = 6` (`64` cells/tile, `512` max markers/tile, `16 KiB`/tile). Lock-free CAS pop (`TryAllocPoolTile`, prevents negative `freeTop`), full pool (`100%`) for `order <= 7` (`48 MB` at o7), `4/5` sparse cap at `order >= 8`. Tracks `marker_overflow` and `marker_lost` (`k_AllocSlotLostCount`).
  - **Deterministic 2-wave bitonic sort & P2G (`Sphere/Markers/TileSortP2G.slang`):** 64-thread × 8 keys/thread 32-bit key-pair (`gs_MarkerKeyHi/Lo`) carrying 48-bit `OctPos` hash before 9-bit `slot` -> **byte-for-byte identical** across runs (all 15 `.f32` files verified on o7 `s41` 240 My `marker_meta4_o7_a` vs `_b`). Sub-cell velocity (`EvalInterpolatedVel`) + 5-cell IDW `grad v` (`EvalInterpolatedGradAlong`). Basement `q_k` vs `lipKm` cover split (LIPs replace basement only when `newLip >= 0.5 * T`; arcs replace at `arcVal > 0.20` using `HashOctPos` bit 0; neighborless reseed defaults to `mafic_volcanic`).
  - **LD3 single source of truth:** `TraitRW` derives from `q_k` (`k_FamilyStiffness[7]`) with 1-ring land smoothing (`MarkerSmoothTraitCS`). `--no-markers` / `--markers` CLI toggle.
  - **Raw exports (`raw_frames.json`):** `rock_family_frames.f32`, `resurface_age_frames.f32`, `fold_strike_frames.f32`, `fold_shortening_frames.f32`, `terrane_id_frames.f32` (dominant mode), `peak_burial_frames.f32` (peak crustal thickness km; exhumation = `max(peak_burial - T, 0)`), `paleo_lat_frames.f32`, `peak_damage_frames.f32`.
  - **Web inspector (`applications/PlanetGen/scripts/continuum/continuum_inspector.{py,html}`):** Serves all 10 marker/raw layers (`rock_family`, `terrane_id`, `fold_shortening`, `fold_strike`, `resurface_age`, `peak_burial`, `exhumation`, `paleo_lat`, `peak_damage`, `lip`) via `/api/layer` in 2D, Wipe Compare, 3D Globe, and `/api/probe`, with wrapping topbar pills.
  - **Verified o7 A/B (`marker_fix34_ab_on` vs `_off`, 673 steps):** `37.19 s` vs `36.25 s` (`+0.94 s` / `+1.40 ms/step` / `+2.6%`), `ovf=0`, `lost=0`.
  - **Verified o8 `s41` `400 My` (`build/planetgen_captures/2026-12-15/marker_o8_s41_400my`):** `786,432` cells, `dt = 0.178 My`, `2,244` steps, `101` frames, `Tmax = 65.13 km`, `ledger = 1.16e-07`, `pt_mean = 7.2 / pt_max = 27`, `tiles = 8,229 / 9,830`, `ovf = 0`, `lost = 0`, `wall = 616.8 s`.
  - **Mailbox (`docs/mailbox/planetgen.jsonl`):** Messages `#1–#35` synced to both COYOTELEGION and BARKBOX (`C:\SoftwareDev\DiamondDogs` via `docs/lan-ssh.md`). Thread `#29–#35` closed.

### Next Steps — Final L0 Model Passes (All Writing Marker Provenance & Clock)
1. **Upgrade 5.2 — Dynamic topography:** Broad mantle plume swells (`0.3–1.5 km` over `1000+ km`, African superswell / Yellowstone swell) using `record[5].y` (`SwellKm`), exported as `dynamic_topo_frames.f32` for erosion uplift $U$.
2. **Upgrade 5.3 — Pulsed/LFO hotspot tracks & gentler mantle transitions:** Ocean shield chains (Hawaii) + continental caldera tracks (Yellowstone / Snake River Plain) using `record[5].zw` for pulsed/LFO emission, stamping `mafic_volcanic` (ocean) / `felsic_volcanic` (continent) + `resurface_time_my` into markers, plus gentler mantle force transitions over longer ramps.
3. **Upgrade 5.4 — Accreted terranes (Siletzia) & active-arc basalt:** Ocean plateaus/LIPs thick enough (`18–26 km`) to drift on `DriveIn` and weld onto continents, writing `mafic_volcanic` + `terraneId` into markers; optionally stagger initial `resurface_time_my` (ancient cratons vs younger mobile belts) and stamp metamorphic exhumation in high-strain orogens.
4. **Optional `#26` item 5 — Toggleable capture-cadence drainage sediment sink:** CLI toggle using `geo::ClassifyDrainage` to move crust from high/steep/large-area cells to basin outlets or closed depressions.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` equal-area cells, 2D Morton per face; o6 = `49k`, o7 = `196k`, o8 = `786k`).
- **24 seven-neighbor corners:** Exactly 24 pixels at every `order >= 1` return `-1` for one diagonal neighbor.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Always put `float4` before `float2`/`uint` to avoid silent 8-byte interior + trailing padding (`MarkerRecord` is `float4 F; float2 OctPos; uint PackedHalfs; uint Meta;` = exact 32 B).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** `Frame`-lifetime buffers' first writer binds `AccessModifier::WriteOnly`; only use `BindFrameStart` when reading a persistent buffer *before* its writers (never inside a separate init group that runs after a writer in sequence order); Loom records barriers on every read-after-write.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
