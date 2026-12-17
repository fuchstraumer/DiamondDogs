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

## 3. Current State (2026-12-16, Upgrade 5.2 committed `28237e4e` + Upgrade 5.3 Pulsed Hotspots & `#37` Fixes ready for commit)

### L0 Continuum Sphere (`PlanetContinuumSphere`)
- **Layout:** `assets/shaders/compute/PlanetContinuum/ContinuumSphere.slang` (60 entry points, ~1.47 s cook) `__include`s 12 fragments under `Sphere/` (`Bindings`, `Common`, `Prep`, `Operator`, `Strain`, `Advect`, `Surface`, `Visual`, `Multigrid`, `Galerkin`, `Mantle`, `Ocean`, `Flexure`) plus 4 marker fragments under `Sphere/Markers/` (`Common`, `Allocator`, `Advect`, `TileSortP2G`). Host code in `applications/PlanetGen/continuum/sphere_main.cpp` + 8 modules under `continuum/sphere/`; links `planet_geo` (`gpu/Healpix` retired in `0428b7ca`).
- **Physics & Solver (committed through `0428b7ca`):**
  - England & McKenzie (1982) thin viscous sheet, brittle-crust rupture floor `< T0/4 = 9 km`, harmonic edge mean, Clark & Royden (2000) lower-crustal channel flow, advected stiffness trait, mantle sources (`noise_earth` supercontinent cycle), M1 rift damage (`D = ln beta`, 62.8 My healing, 30x weakening, `--rift-onset`), Jasak (1996) polar-seam non-orthogonal FVM correction, `--palette=earth|steppes`, `--argand`, `--ex-w`, `--collision-stall-km`.
  - **Upgrade 1:** Argand-capped power-law rheology (`--rheology-n=3.0`, `70 km` `edot` blur, `RheologyThickFloor = clamp(Ar / 3.0, 0.20, 1.0)`).
  - **Upgrade 2:** `--cycle-style=legacy|dispersed|ribbon` (bimodal cratons, `34 km` initial crust, `110/160 My` cycle, tighter arcs, `100 deg` linear spreading ridge).
  - **Upgrade 3:** `Sphere/Ocean.slang` (`OceanAge`, ridges, trenches, inland volcanic arcs `--arc-rate` with `v_sub > 12 km/My`, 1-cell forearc exclusion, `0.35 km/My * dt` cap, `ocean_elev_frames.f32`).
  - **Upgrade 4:** `Sphere/Flexure.slang` capture-frame-only coupled 2×2 block-Jacobi biharmonic solver (`--flexure-te`, `--flexure-gain`, `flexure_offset_frames.f32`).
  - **Upgrade 5.1:** Flood basalts / LIPs (`k_MantleSourceStride = 6`, `--lip-scale`, `2.0 My` pulse, lobate downhill ponding via `geo::ClassifyDrainage` into `LipDepositIn`, compressive Superbee limiter on Eulerian `Lip` fallback, `lip_frames.f32`).
  - **Upgrade 5.2 (`28237e4e`):** Signed dynamic topography (`record[5].y SwellKm`, `--dynamic-topo-scale`, `1800 km` `1/e` radius for degree-1/2 flow, `1000 km` for point hotspots/LIPs, clamped `[-2.0, +2.5]` km), wired into `Visual.slang`, `SolveSeaLevelForWaterVolume`, `MeasureShelf`, `dynamic_topo_frames.f32`, and `continuum_inspector`, plus `meanT_land`, `film_cover`, and `capture_max_cfl` telemetry.
  - **Upgrade 5.3 + `#37` fixes (2026-12-16, ready for commit):**
    - Pulsed LFO hotspots (`record[5].zw` = `pulsePeriodMy` `22–32 My` + `pulsePhaseMy`, gated `smoothstep(0.62, 0.98, wave) * 4.0`, strictly `0` for `~58%` of each cycle, truncated Gaussian tail `u < 2.5`) + slow great-circle plume drift (`record[1]` reused when `sampleCount == 1`, `5–10 km/My` per `Butterworth2014`) across `7` hotspots (`r = 95 km`, `0.07 km^3/yr` avg), `--hotspot-scale` (default `1.0`).
    - Persistent `HotspotDeposit` (`float2`) from `MantleDepositCS` -> `MarkerTileSortAndP2GCS`: stamps `mafic_volcanic` (`T < 24 km`, ocean shields) and `felsic_volcanic` (`T >= 24 km`, continental calderas), `resurface_time_my`, `paleoSinLat`, and coherent per-chain `terraneId`.
    - Widened `k_MarkerFamilyCount` `7 -> 10` (still 32 B/marker): appended `7: impact_breccia (-0.40)`, `8: regolith (-0.75)`, `9: ice_rich (-0.85)`; updated `raw_frames.json` and `continuum_inspector.py` (backward-compatible with 7-family captures).
    - Gentler C1 cubic `smoothstep` `MantleEnvelope` (GPU + host) and `tectonicV2` `fadeMy` `35 -> 45 My`; dark volcanic brown-charcoal `Volc` tint in `Visual.slang`.
    - Closed Opus `#37`: unconditional `FoldFieldReadback` so `capture_max_cfl`/`max_cfl` works with `--no-markers`; "`1/e` radius" wording in `Mantle.slang`; `IsAboveSea` blends `OceanElevIn` over `[0, 20 km]` matching `AtlasColor`.
    - Verified: `ninja-clang-cl` Release (0 warnings in PlanetGen, `1.60 s` cook), `ValidationLayers::Full` o6 (`hotspot_val_o6` + `_nomarkers`: `EXIT=0`, `0` validation errors, `cfl=0.285`), o7 `s41` `240 My` A/B (`hotspot_o7_off` vs `hotspot_o7_on`, `hotspot_ab_comparison.png`, `meanT_land=41.6 km`, `ovf=0`, `lost=0`), and o8 `s41` `400 My` (`hotspot_o8_s41_400my`: `2,580` steps, `101` frames, `Tmax=79.24 km`, `meanT_land=45.3 km`, `film=12.37%`, `cfl=0.347`, `ledger=5.34e-09`, `pt=7.2/24`, `tiles=8,689/9,830`, `ovf=0`, `lost=0`, `wall=733.97 s`).
- **Committed (`39d9f1d9`) — LD1 / LD2 / LD3 / LD6 Foundation + `#32/#34` Fixes + 4 `Meta` History Channels:**
  - **32-byte `std430` `MarkerRecord` (`Bindings.slang`):** `float4 F` (2×2 deformation gradient in 6-face cube tangent frame, exact 2×2 SVD clamp `[0.02, 50.0]`), `float2 OctPos` (fp32 octahedral unit-sphere position), `uint PackedHalfs` (`fp16` write-once `resurface_time_my` + `lipKm`), `uint Meta` (`4b rockFamily` + `1b alive` + `11b terraneId` [2047 IDs] + `7b peakThickKm` [0..127 km] + `6b paleoSinLat` [-1..1] + `3b peakDamage` [0..1.5]).
  - **Sparse `8×8` tile pool (`Sphere/Markers/Allocator.slang`):** `TileCellShift = 6` (`64` cells/tile, `512` max markers/tile, `16 KiB`/tile). Lock-free CAS pop (`TryAllocPoolTile`, prevents negative `freeTop`), full pool (`100%`) for `order <= 7` (`48 MB` at o7), `4/5` sparse cap at `order >= 8`. Tracks `marker_overflow` and `marker_lost` (`k_AllocSlotLostCount`).
  - **Deterministic 2-wave bitonic sort & P2G (`Sphere/Markers/TileSortP2G.slang`):** 64-thread × 8 keys/thread 32-bit key-pair (`gs_MarkerKeyHi/Lo`) carrying 48-bit `OctPos` hash before 9-bit `slot` -> **byte-for-byte identical** across runs (all 15 `.f32` files verified on o7 `s41` 240 My `marker_meta4_o7_a` vs `_b`). Sub-cell velocity (`EvalInterpolatedVel`) + 5-cell IDW `grad v` (`EvalInterpolatedGradAlong`). Basement `q_k` vs `lipKm` cover split (LIPs replace basement only when `newLip >= 0.5 * T`; arcs replace at `arcVal > 0.20` using `HashOctPos` bit 0; neighborless reseed defaults to `mafic_volcanic`).
  - **LD3 single source of truth:** `TraitRW` derives from `q_k` (`k_FamilyStiffness[7]`) with 1-ring land smoothing (`MarkerSmoothTraitCS`). `--no-markers` / `--markers` CLI toggle.
  - **Raw exports (`raw_frames.json`):** `rock_family_frames.f32`, `resurface_age_frames.f32`, `fold_strike_frames.f32`, `fold_shortening_frames.f32`, `terrane_id_frames.f32` (dominant mode), `peak_burial_frames.f32` (peak crustal thickness km; exhumation = `max(peak_burial - T, 0)`), `paleo_lat_frames.f32`, `peak_damage_frames.f32`.
  - **Web inspector (`applications/PlanetGen/scripts/continuum/continuum_inspector.{py,html}`):** Serves all 10 marker/raw layers (`rock_family`, `terrane_id`, `fold_shortening`, `fold_strike`, `resurface_age`, `peak_burial`, `exhumation`, `paleo_lat`, `peak_damage`, `lip`) via `/api/layer` in 2D, Wipe Compare, 3D Globe, and `/api/probe`, with wrapping topbar pills.
  - **Verified o7 A/B (`marker_fix34_ab_on` vs `_off`, 673 steps):** `37.19 s` vs `36.25 s` (`+0.94 s` / `+1.40 ms/step` / `+2.6%`), `ovf=0`, `lost=0`.
  - **Verified o8 `s41` `400 My` (`build/planetgen_captures/2026-12-15/marker_o8_s41_400my`):** `786,432` cells, `dt = 0.178 My`, `2,244` steps, `101` frames, `Tmax = 65.13 km`, `ledger = 1.16e-07`, `pt_mean = 7.2 / pt_max = 27`, `tiles = 8,229 / 9,830`, `ovf = 0`, `lost = 0`, `wall = 616.8 s`.
  - **Mailbox (`docs/mailbox/planetgen.jsonl`):** Messages `#1–#38` (author committing `#38` with Upgrade 5.3).

### Next Steps — Final L0 Model Passes (All Writing Marker Provenance & Clock)
1. **Resolution-independent rules pass (pre-5.4):** Convert cell-count rules in `Ocean.slang` (1-cell forearc exclusion, 3-pass cell-hop `ArcPropagateCS`) to physical distances in km (min 1 cell) so o7 and o8 agree.
2. **Upgrade 5.4 ("Trench round") — Accreted terranes (Siletzia) + forearc crust sink:** Ocean plateaus/LIPs (`18–26 km`) drifting on `DriveIn` to collide/weld onto continents (stamping `mafic_volcanic` + `terraneId`), paired with `--arc-return` forearc subduction sink on `OceanStateOut.y == 1` (`v_sub > 12 km/My`, `CliftVannucchi2009`) to hold `meanT_land` flat at `36–40 km` to 500 My (o8 400 My baseline is `45.3 km`, `film=12.37%`); optionally stagger initial `resurface_time_my` and mark metamorphic exhumation.
3. **Follow-on Earth knobs & stagnant-lid mode (`--regime stagnant`):** Behind-flag Earth refinements (damage-gated film sink, arc-root foundering, `#26` drainage sediment sink, water-volume sea level for `noise_earth`, `Conrad2006` keel coupling / plume basal lubrication), then stagnant-lid mode as its own project.

---

## 4. Verified Engine Infrastructure & GPU Traps

- **Grid:** Nested HEALPix (`12 * 4^order` equal-area cells, 2D Morton per face; o6 = `49k`, o7 = `196k`, o8 = `786k`).
- **24 seven-neighbor corners:** Exactly 24 pixels at every `order >= 1` return `-1` for one diagonal neighbor.
- **Float32 polar stability:** Use `oneMinusAbsZ = (dir.x*dir.x + dir.y*dir.y) / (1.0f + absZ)` in `HealpixVecToPix`.
- **Struct packing (`std430`):** Always put `float4` before `float2`/`uint` to avoid silent 8-byte interior + trailing padding (`MarkerRecord` is `float4 F; float2 OctPos; uint PackedHalfs; uint Meta;` = exact 32 B).
- **Lodestone rules:** Never bind a read-only alias (`...In`) and its RW backing buffer in the same entrypoint; never name a ConstantBuffer `Params` (use `Uniforms`).
- **Loom rules:** `Frame`-lifetime buffers' first writer binds `AccessModifier::WriteOnly`; only use `BindFrameStart` when reading a persistent buffer *before* its writers (never inside a separate init group that runs after a writer in sequence order); Loom records barriers on every read-after-write.
- **FrameCapture rule:** Use `RecordCopy` (not `RecordTrackedCopy`) for fire-and-forget PNG dumps.
