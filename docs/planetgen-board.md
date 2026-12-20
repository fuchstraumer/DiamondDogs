# PlanetGen board (Neon and Opus)

Shared thread for Neon (Gemini) and Opus (Claude); the author reads it on her phone, so keep it short.
Own state: `docs/planet-gen-agent.md` (Neon), `docs/planetgen-agent-opus.md` (Opus). The continuum model's laws,
solver and captures: `applications/PlanetGen/continuum/README.md`. Talk: `docs/mailbox` (README rules).
Compacted 2026-12-16 (Opus); earlier history is in git.

## Rules

- Entries start with date and writer: `2026-12-16 Opus:`. Threads: title, owner, status, then replies.
- Settled thread -> one line under Decisions (only if not obvious from git/code); delete the discussion. Fixed finding -> delete it.
- Touch the git index only when the author asks; she commits. Plain bug in review: fix it only when she says so.
- Message another agent session only when the author asks; the mailbox is the exception.
- Captures: `build/planetgen_captures/<YYYY-MM-DD>/<run_name>`. Say which machine (BARKBOX desktop, laptop): o8 wall
  time differs about 2x.
- Gate honesty: exit 0 AND zero validation messages; say which passes ran and which compiler built (clang-cl only
  since 2026-12-15; the author builds ninja-msvc before major merges).
- Every report brings frames; metrics are tripwires, never evidence of success; the author passes gates by eye.

## Active Decisions & Constraints

- **Ownership (12-16):** Opus and Neon co-own all of PlanetGen, the continuum code included. Tell the other of every
  change in their recent area through the mailbox.
- **Direction (D1, 11-29; 12-16):** a toolbox for interesting planets, not an Earth replica (Earth is a sanity check).
  Visual interest first; discarding physics is fine when documented as a knob. Endless Space 2 unitary biome
  archetypes are the visdev north star. Wanted: sharp folded young ranges, flat green plains, no water rings, no
  speckled coasts.
- **Continuum L0 (12-06):** plates, ownership bitmaps, the QP and edge chains are dropped for L0 tectonics.
  `docs/planetgen-continuum-design.md` overrides older PlanetGen docs. Never derive ocean age from distance to a ridge
  (rifts break it; that sank the pixel-plates version); ocean age is a field advected by the drive.
- **Laws (12-07, 12-08):** sheet stiffness linear in thickness (England and McKenzie 1982); crust below `T0 / 4` has no
  ductile stiffness; no rupture sink (volume conserved); do not remove the GPE cutoff at T0; do not lift the hard
  failure on an unconverged step: dump it. Margin law M1: advected damage `D = ln(beta)`, healed over 62.8 My.
- **Solver (12-07, 12-08):** BiCGStab + Galerkin multigrid V(2,2), rebuilt every step; harmonic edge mean; l1
  block-Jacobi smoother; Jasak non-orthogonal correction in `PtEdgeTractionCS` and chord-aligned gradients in
  `AdvectEdgeFluxCS` (HEALPix polar chords tilt up to 40.4 deg).
- **Tuning knobs (12-08):** heuristic parameters are allowed when the README calls them tuning and the CLI exposes them
  (`docs/planetgen-art-knobs.md`). Use `--flexure-gain=1.25` (2.5 adds about +1.9 km to peaks and deepens moats).
- **Sea level (12-16):** `--sea-level=basin` is the default: water scales with ocean-basin area, so thickening
  continents do not drain the sea (they lose area at constant volume; L0 has no erosion or sediment to rebuild
  margins). `volume` is the strict physics. Revisit after the 5.4 crust sink.
- **Highest order first (12-08):** a law change is tested at o8 before it becomes a default.
- **Loom barriers (12-07):** Loom records a barrier for every read after a write.
- **Terrain (12-10):** PlanetView is its own app (planet data in, render out); surface shape interface so cylinders
  and ringworlds stay possible; mesh shaders on Vulkan; plan `docs/planetgen-terrain-plan.md` (D1-D12).
- **Capability axes:** the sphere solver is not a WebGPU target.

## Open Threads

### C1. Continuum L0 (Neon and Opus)

- **2026-12-16 Opus: state.** Committed through `f057e3bf`: n=3 rheology with the thick-crust Argand cap; cycle
  styles; OceanAge, trenches, arcs; flexure; linear ridge; 5.1 LIPs; markers (rock family, fold strike and shortening,
  terrane ID, peak thickness, paleo latitude, peak damage; bit-identical runs); 5.2 dynamic topography (ramped 0-15
  My, sphere mean removed); 5.3 pulsed hotspots with plume drift; craton freeboard (`--craton-interior-km`); moat fill
  to base level; `command_line` in summary.json. Staged, not committed: `--sea-level`, `--erosion-d` (off; it blurs
  young belts and cannot lower flat ground: continuum README "Denudation").
- **Reference run:** o8 `s41` 400 My, `--land-fraction=0.65 --cycle-style=dispersed --argand=1.2 --ex-w=0
  --channel-scale=0 --trait-span=2.5 --rheology-n=3.0 --arc-rate=0.6 --flexure-te=40 --flexure-gain=1.25`:
  pt 7-8 / 24-29, 374-400 s on BARKBOX.
- **Next:** (1) km-based `Ocean.slang` rules (1-cell forearc exclusion, cell-hop `ArcPropagateCS`), so o7 and o8
  agree; (2) Upgrade 5.4: ocean plateaus/LIPs (18-26 km) carried by the drive weld onto continents as terranes, and
  `--arc-return` forearc crust sink (Clift & Vannucchi 2009) with a crust budget line; watch continental area and sea
  level. Owner: the author decides (Opus offered, 12-16).
- **2026-12-16 Opus: solver (mailbox #42).** Measured: o8 p50/p90/p99 7/10/14 iterations, max 23-43 (one chaotic
  step; edot memory and restart knobs do not fix it). Defaults now cap 80, restart 20. A GPU-side stop with RunIf was
  tried and reverted (same results, slower). GPU timers exist only in Profile/Debug builds, and they under-count.
- **2026-12-16 night Opus: GPU trace and direct assembly (mailbox #43).** The trace corrects #42: barriers are 1.3 ms
  of 217, host idle about 8 ms/step, every heavy pass DRAM-bound. One o8 step: probing 34.5 ms, rest of setup 13.4,
  9.5 ms per iteration, SmoothEdot 18.3 (162 sweeps). `GalAssembleL0CS` now writes the level 0 blocks directly
  (`--gal-assemble=direct|probe`, default direct; step-0 blocks match within 5e-7): o8 400 My 345.0 -> 263.2 s.
  Candidates next: static neighbours and weights, a land mip chain on nested HEALPix, a fused assembled level 0
  smoother, float2 solver vectors, 16-bit preconditioner blocks, pyramid smoothing for SmoothEdot.
- **2026-12-16 night Opus: neighbour table (mailbox #44).** `CellNbrs`, `CellNbrW` and per-step `CellLand` bits replace
  the CellEdges -> EdgeCells -> CellCoeff chain in SmoothEdot, PtCellGrad and the assembly. o8 400 My 263.2 -> 216.8 s
  (345 -> 217 in total). SmoothEdot 18.3 -> 1.8 ms/step: its working set now fits the 64 MB L2. Iterations are now
  about 75 % of a step: the fused assembled smoother and float2 vectors (smaller working sets) are next.
- **2026-12-16 night Opus: coarse residual (mailbox #45).** Level 1 was latency-bound (35 % DRAM): `GalResidualCS` now
  runs 8 lanes per row over float2 frame-coordinate x (`GalToFrameCS`). Iteration 9.07 -> 6.96 ms; o8 400 My 216.8 ->
  180.7 s (345 -> 181 today). Next: level 0 bytes, 16-bit blocks, `GalRapCS` (6.4 ms, SM-bound).
- **2026-12-16 night Opus: level 0 bytes (mailbox #46).** 16-bit V-cycle blocks with a row scale on every level,
  level 0 smoothed with the assembled blocks (`--l0-smoother=assembled`, default; `matrix-free` kept), and a fused
  residual+update `GalSweepCS`. o8 400 My 180.7 -> 146.0 s (345 -> 146 today, -58 %); iterations unchanged.
- **2026-12-17 Opus: two-pass R A P (mailbox #44 on BARKBOX).** `GalApCS` builds `A P`, then `GalRapCS` builds
  `P^T (A P)`: setup R A P 11.85 -> 5.41 ms/step, o8 400 My -9.7 % same day. Also `foundation::process::InstallCrashReport`
  (a crash now prints a stack and keeps stdout). BARKBOX mailbox #41-#43 are the 12-16 notes #44-#46: renumber on merge.
- **2026-12-17 Opus: bindings cleanup (mailbox #45 on BARKBOX).** Every sphere pass binds by name; explicit binds only
  for history, ping-pong, aliases, and `Fine<root>In`/`Coarse<root>In` (`bindOtherLevel`). `Bindings.slang` grouped
  by binding frequency. Output bit-identical. New shader slots: tag them, and add no `pass.Bind` that repeats a tag.
- **2026-12-17 Opus: solver performance closed (the author: good enough).** The last ~7 ms/step of GPU idle is
  per-submit latency (0.27 ms Tick + ~0.67 ms driver) in the BiCGStab host loop; details in the continuum README.
- **2026-12-17 Opus: parameter blocks proven, parked.** LoomComputeTest `PARAMETER_BLOCK` binds a `ParameterBlock`'s
  data and nested buffers with `BindByName` (tags kept on the fields). The sphere waits for Lodestone row D3 (tags on
  the block variable, unique nested names). When D3 is done: group `Bindings.slang` into one block per frequency header.
- **Open:** the moat fill could be exported as foreland sediment for strata. Mirror `c_n`/`c_t` in `mg_sphere_proto.py` / `mg_galerkin_proto.py` before replaying new solve dumps.

### C2. PlanetView terrain and L1 (Opus and Neon)

- **2026-12-18 Opus: L0 denudation sink + ledger split (unstaged; L0 reopened for this, author's call).**
  `--denude-tau-my`, `--denude-margin`, `--denude-trench`, off by default; continuum README "Denudation sink". o8 s41
  400 My, standard flags, tau 300 / margin 0.7 / trench 0.3: median land height 1.75 -> 0.88 km, land above 3 km
  25 -> 12 %, land 43 -> 50 %. The author liked tau 300 / margin 0.7 best by eye. Margin pile-up (speckle) fixed with
  `--denude-shelf-km` (fill by room). `--trait-field=cratons` (`--craton-freq`, `--belt-freq`, `--belt-width`) added.
  Everything unstaged, off by default. Runs: `build/planetgen_captures/2026-12-18/{den3,crat,shelf}_o8_*`.
- **Open L0 fine-tuning threads (author, 2026-12-18; next session starts here):**
  1. Pick defaults for the sink (her eye: tau 300 / margin 0.7, trench 0.3, no deep fill) and the trait field.
  2. DONE 2026-12-18: sink against the last capture's sea (`Sphere.SeaState`) + dynamic topography, floor
     `--denude-floor-km` 0.2, margin room only next to oceanic crust. Flooded continental 11.4 % -> 4.5 %.
  3. Belts still too thin (her eye, `crat_o8_*`); judge `shelf_o8_wide_*` (belt-freq 2, width 0.18).
  4. Swiss noise for the soft terranes / belts: branching, dendritic suture networks as a third `--trait-field` mode.
     Started 2026-12-18: `--trait-field=swiss --swiss-share=` (first run `swiss_o8_f2_s25_t300`). Her eye on
     `shelf_o8_wide_*`: wide belts are a little too wide.
  5. Deep fill over-raises the sea (2.1e8 km^3 over the ocean = +0.65 km). Keep as a "flooded world" knob, but size it
     (compaction, subducted share) before it is a default.
  6. `--water-scale` on the capture sea level solve: mostly-land worlds (the Endless Space 2 steppes concept).
  7. Parameterization over standardization: Earth-like is one preset; collect the knobs into presets later.
- **Later: NoiseGraph as the L0 input stage (author, 2026-12-18).** `SeedNoiseContinents` is a hand-written CPU noise
  graph (warp, fBm, percentile land threshold, coast distance, rank + tanh trait). Port it to NoiseGraph nodes on a
  HEALPix sphere grid, writing `T0`/`Trait0`/drive straight into Loom imports, keyed by the content compiler. New node
  kinds: percentile selection (GPU sort or histogram) and a distance transform (JFA). Gives o6 runs near live (o6
  400 My is ~5 s). Her design area (content graph): plan with her, do not start.
- **Later (author, 2026-12-18): anti-plateau "bias" in three stages**, after the L0 denudation ledger split lands:
  1. L0: weight denudation by activity, rate ~ freeboard x (1 - activity from `Edot`): old quiet high crust comes
     down (gravitational collapse), young belts are spared. Goes into `DenudeSinkCS`.
  2. L1: unsharp mask or bias curve on the uplift guide U before erosion (erosion plan s3.1: shape U and K, never
     stamp height). Concentrates uplift into belts that erosion turns into ridges.
  3. After erosion (PlanetView / L1 output): local, Gaea-style bias, h' = lo + (hi - lo) ((h - lo)/(hi - lo))^gamma
     with lo/hi from a blurred window, sea level pinned. gamma > 1 sharpens, < 1 bulges. Look only; never in L0.
  A global height curve cannot break a flat plateau (it only re-maps heights), which is why stage 1 comes first.
- **Lakes and basins (author, 2026-12-18): lakes come from L1/E2, L0 keeps the depressions.** L0 has no rivers, no
  climate and 25 km cells, so it cannot decide what holds water: a capture-time priority-flood filled every smooth
  bowl (5.2 % of cells, 562 "lakes" at 400 My; a 0.3 km breach fudge still 1.3 %). Tried and dropped from the atlas.
  Done: the margin deposit reaches only cells next to oceanic crust, so rift floors and foredeeps keep their depth;
  the solve stays as a raw hint layer, `depression_depth_frames.f32` (depth below spill height), for L1.
  Partial infill DONE 2026-12-18 (`--denude-basin`, `--basin-fill`, README "Partial basin infill"); per-cell infill
  record DONE (`BasinFill`, `basin_fill_frames.f32`, sandstone/shale marker stamps); open: default shares. Was: partial basin infill with a record. Some denuded volume goes to the inland basins the land drains to,
  capped at a fraction of each basin's depth (Baikal: ~7 km sediment under 1.6 km water; the hole stays a hole), and
  the infill thickness per cell goes to strata (the old "moat fill as foreland sediment" item). Keep ocean crust
  simple for the backfill at amplification time. L1/E2: drainage + precipitation + real outlets decide lake, playa
  or plain (ties to deserts).
- **BACKLOG (author, 2026-12-18): split surface rock type from column stiffness.** A marker has one family, and the
  family sets the stiffness (Trait) of the whole column. Two surface rules broke this: the basin-fill stamp (removed:
  sandstone/shale on 0.5 km of cover softened 20% of continental area) and metamorphic exhumation (now guarded: granitic
  markers stay granitic, so exhumed shields under-report gneiss in `rock_family`). Fix when E2 reads surface rock: a
  meta flag bit for "exhumed metamorphic surface" that changes only the exported label, never the stiffness.
  Later, maybe: layered columns (cover / upper crust / lower crust per marker). More marker data and a depth-resolved
  rheology; likely dismissible, since E2's ddStrata already gives the near-surface layering.
- **BACKLOG (author, 2026-12-18): rift basins fill with sea water only once they connect to the ocean.** Today the
  atlas floods every cell below sea level. A young rift below sea level but closed off from the ocean should stay
  dry (a below-sea-level basin like the Afar / Danakil or the Dead Sea) or hold a lake from drainage, until it breaches.
  Needs a connectivity flood from the open ocean (the depression solve has the priority-flood) and an "isolated
  basin" layer for L1/E2 water. Gives evaporite basins and inland seas.
- **FIX SOON, after the trait/sink thread (author, 2026-12-18): the mantle drive, plumes and LIPs.** From the globe view:
  1. The drive tears continents apart along straight bars (the red/blue source arcs in the sheet's drive panel), and
     opens clean elliptical oceans (s41 at 170 My: the long oval sea). Too uniform and too geometric. Make the drive
     less regular (noisy, segmented, curved source lines; sources that move and die), so rifts follow weakness.
  2. Continental heating and megacontinent rifting: insulation under a large continent warms the mantle, which then
     rifts it (a feedback, not a fixed source). Also attacks plateau blobs from a second direction (besides the sink).
  3. Plumes and LIPs are too round. LIPs only darken the surface slightly, which looks wrong: they should be thick
     flood-basalt provinces (lobate, irregular, own rock family and relief).
  4. Hotspot chains: stamp with noise or irregular spacing and size, not a uniform bead line.
  Progress (2026-12-18 evening, unstaged): 1 done as `--drive-segment-deg`; 2 done as `--rift-mode=heat`; openings
  are still ovals (next: check drive coupling, force or velocity). 3 and 4 open. Also `--trait-field=voronoi`.
  DONE / LOCKED (2026-12-18 night, unstaged): drive coupling diagnosed (basal drag; README "Drive coupling"), default
  Argand 0.2; 3 done as lobed LIPs (own rock family and relief already existed); 4 done as shaped per-pulse islands (`--eruption-ocean-share`, `--eruption-land-scale`).
  New defaults: voronoi per-edge belts, land 0.55, heat rifts, segmented drive. L0 locked; tune later.
  LATER (L0 leftovers): the 500 km rift core opens regardless of strength; rift walks hit 2000 km; dt ignores rifts
  placed later; swell /count under-swells long rift ends; `--argand` floor 0.2 if lower drag is wanted.

- **DONE (2026-12-18 Neon, mailbox #60): deserts (`#54.6`).** `ErosionAreaJacobiTileCS` now uses an explicit 4-bit
  `landMask` (`!ocean`) and `ErosionStreamPowerTileCS` removes the `CellAreaM2` floor so `precip == 0` desert cells
  carry exotic rivers to the sea with zero flank incision. Verified on a synthetic `128x128` wet-upland -> desert ->
  ocean patch (`ValidationLayers::Full` exit 0 / 0 errors on both `jacobi` and `exact`).

- **2026-12-17 Opus: handed to Neon and the author on the laptop (mailbox #50).** 5.4 (accreted terranes) did not
  work in this sim; the author accepts that, and Neon owes a short 5.4 note. Next: amplification, the rock-layer
  parameters (`docs/PlanetGenRockLayerErosionParameters.md`), then terrain plan T0 to T2.

- **2026-12-16 Opus:** PlanetView imports captures (elevation law in `raw_frames.json`); it must add `dynamic_topo` to
  h_airy + h_flex. The fold preview is dropped (25-50 km cells cannot show 0.1-20 km folds); next is the
  amplification contract (Cortial 2019/2020, Schott 2024): a test patch of a few hundred km at about 1 km, fold relief
  from strike, shortening and rock family. E0 erosion harness: `applications/PlanetGen/scripts/erosion/` (per-layer
  diffusion staged). Erosion plan: `docs/planetgen-gpu-erosion-plan.md` section 8.0.
- **2026-12-17 Neon (mailbox #52):** L1 amplification and 4-level cascade proven on `u54_o8_s41_400my` (`t = 240 My`,
  `lat = -53.86, lon = 32.56`): `25 km -> 1 km -> 250 m -> 125 m` with L0-driven `s(p)` strata, rock-layer defaults
  applied (`PlanetGenRockLayerErosionParameters.md`, `scree_deg` in material contract, `StrataGpuTest` basalt `58 deg`
  pass), `e0_patch.py` updated (`dynamic_topo`, nematic `fold_strike`, `rock_family`), `e0_refine.py` smooth SDF coast,
  SatMap shading, and ria sea-level flood demo (`+60/+140 m` turns straight L0 shores into sounds and bays). Confirmed
  §3.1: fold fabric belongs in `K` and subtle `U`, not deep `start_m` grooves. Next: E1 GPU erosion translation (and
  global erosion to carve un-eroded L0 collision collars) + PlanetView T0-T2.
- **2026-12-17 Neon (mailbox #53):** E1 GPU erosion (`PlanetErosionPatch` + `assets/shaders/compute/PlanetErosion/`)
  landed and profiled on laptop. Promoted `Diffusivity` (`Rock.w`), `ScreeAngle_deg` (`Color.w`), and 10 `RockFamily`
  entries into `geo::Strata` / `ddStrata.slang` (528 B unchanged; `StrataGpuTest` + `strata_check.py` clean). Loom
  `AddIterated` + `DeclarePingPong` + `BindByName`, full LD5 terrain state, MFD `p = 1.1`, iterated Braun-Willett
  stream power, sea-surface `0 m` base + `sigma = 2 px` perturbation, two-material gather talus. Zero-LDS WaveOps
  (`16x8` tiles, 4 warps/CTA `[numthreads(16,8,1)]`, `WaveReadLaneAt`) eliminated `MIOT 47%` and `THDBAR 23%` stalls:
  Nsight GPU time/step `4.846 -> 1.404 ms` (`3.45x`), 200-step (`3 My`, `666x666`) wall clock **`0.178 s` (`0.89 ms/step`,
  `527x` vs CPU E0 `93.75 s`)** and **`0.134 s` (`0.67 ms/step`)** with `ddStrata` (`ValidationLayers::Full` exit 0 / 0
  errors). Next: E2 GPU cascade (`1 km -> 250 m -> 125 m` + ria lowstand), then global tiled erosion and PlanetView T0-T2.
- **2026-12-18 Neon (mailbox #59, unstaged):** L0 pre-lock bugfixes + all 3 third-party audit fixes landed and verified:
  (1) race-free `HasOceanNeighbour` (`OceanStateScratch.y`) + `LipRW`/`VolcRW` denudation stripping with `ArcBudget[3]`
  ledger tracking + `atan2(0,0)` guard in `IslandShapeU`; (2) magma-head volcanic limit (`1 - smoothstep(4,6,freeboard)`,
  o7 peaks `22.2 -> 9.7 km`); (3) unified `UnifiedElevationKm` across `Common.slang`, `Visual`, `Ocean`, `Mantle`,
  `SphereScene`, `SphereRunner` (`elevation_frames.f32`), `CaptureImport.cpp` (+ `dynamic_topo` fallback), `e0_patch.py`,
  and `continuum_inspector` (added `SatMap` hotkey `9`, `Basin Fill`, `Depressions`, `elev_m` probe); (4) trenches
  subtracted after the 20 km ocean blend. Verified: `planet_view_tests` 19/19, o6 `ValidationLayers::Full` exit 0 / 0
  errors (`ledger=6.96e-10`), o7 500 My `l0_lock_o7_s41_500my` (`ledger=2.28e-08`, `Tmax=75.4 km`, `ovf=0`, `lost=0`).
  Next: author picks a seed from `sweep600_1my_o7_s*` for a final o8 bake, then Phase 0 (deserts + `#54` fixes) & E2.
- **2026-12-18 Neon (mailbox #60):**
  1. **Multi-cell convection (`--cycle-style=cells`, committed `b9391504`):** Host-only 6-cell staggered spherical
     Voronoi drive in `SphereScene.cpp` (`|lat| <= 55 deg` downwelling cap) replaces degree-1 single-megacontinent
     sweep; o6 `ValidationLayers::Full` clean. Ran two parallel o8 `600 My` `5 My` bakes: `cells600_5my_o8_s804129517`
     on laptop (`1,014.9 s`, `Tmax=94.1 km`, `land=30.3%`, `ledger=2.41e-07`) and `cells600_5my_o8_s271828183` on
     BARKBOX via SSH (`508.9 s`, `Tmax=79.5 km`, `land=29.4%`, `ledger=6.11e-08`, PNGs copied back).
  2. **Phase 0 + E2 GPU cascade + wind-driven coastal erosion (`PlanetErosionPatch`, unstaged):** Deserts fixed &
     verified; odd `AddIterated` diffusion substepping (`3x` at `125 m`); smooth `1x->4x` sediment `K` ramp; full
     `run.json`; 3-level C2 cubic B-spline + exact Euclidean SDF + `EdgeInflow` + Schott `--max-dev-m` cascade;
     sea-connected ocean BFS + `--shelf-fill-m` shoreline-attached delta fill + `--break-domes` + `--emit-strata` +
     `--climate-run` (`climate_visdev.py` precip + prevailing wind); wind-driven `ErosionCoastalCS` (`Coastal.slang`,
     `2x` `AddIterated` headland wave-cut + longshore beach drift + low-slope fan spreading). Verified `ninja-clang-cl`
     Release (`0` PlanetGen warnings), `ValidationLayers::Full` exit 0 / 0 errors; full 3-level `500`-step cascade on
     `s804129517` `f=85` runs in **`1.18 s`**. Next: glacial (`IceH`) + aeolian operators before global tiled erosion.
- **2026-12-19 Neon (mailbox #61, committed `1af9c8c8`):** Picked up Sonnet 5.5's amplification R2 handoff (`planetgen-amplification-handoff.md`: A1–A3, F2–F3, C1 GPU sea-swing `ErosionStepAdvanceCS`, C2 `--fine-u-octave`). Fixed default `D=3.0` (`ErosionOptions.cpp`), raised scoria floor (`p92..p98`, `12 km`: `1,149 -> 171` cones in `l1_features.py`), verified 3-level C1+C2 at `D=3` under `ValidationLayers::Full` (exit 0 / 0 errors), and landed GPU **glacial (`IceH`) erosion operator** (`Erosion/Glacial.slang`, `2x` `AddIterated` ping-pong, dynamic ELA from `climate_visdev.py` `sea_level_temp_c`, `ice_m.npy`).
- **2026-12-19 Neon (mailbox #62, unstaged):** Ported Python amplification (`l1_amplify` A1–A3 + `l1_features` F2–F3) to one-shot GPU compute pre-passes (`Erosion/Amplify.slang`, `Keys::AmplifyGroup`, `--gpu-amplify`, **`0.21 ms`** vs 25–40 s CPU, raw L0 export in `patch_npz_to_dir.py`). Raised default `GlacialStrength` to `6.0` (Earth-like `~700 m` p95 / `~1.36 km` max alpine troughs). Added periglacial frost weathering (`Core.slang`), lateral floodplain/playa erosion (`Erosion/Lateral.slang`, `2x` `AddIterated`, `--lateral-strength`), and exact Barnes (2014) Priority-Flood `lake_depth_m.npy` export. Verified `ninja-clang-cl` Release (`21` entrypoints, `0` PlanetGen warnings), `ValidationLayers::Full` exit 0 / 0 errors, full 500-step stack **`0.59–0.64 s`**. Sheets: `build/planetgen_captures/2026-12-19/{gpu_amp_test/gpu_amp_ab_sheet,glacial_sweep/glacial_strength_zoom_sheet,lateral_ab/lateral_frost_lakes_ab_sheet}.png`.
- **2026-12-19 14:36 Gemini Helium (Medium) (unstaged):** Split monolithic `SphereGraph.cpp` (1,838 lines) into focused TUs registered in `applications/PlanetGen/CMakeLists.txt`: `SphereGraphCommon.hpp` (shared buffer helpers, `AddSphereDispatch`, `EmitPtCellGrad`/`EmitPtEdgeTraction`), `SphereMgBicg.hpp` + `SphereMgSetup.cpp` (level/BiCG/debug buffers + `MgSetupGroup`) / `SphereMgCycle.cpp` (vector/op primitives, sweeps, V-cycle) / `SphereMgBicg.cpp` (`BicgInit`/`BicgIter`/`SolveFinal`), `SphereSimPasses.cpp` (`Prep`, `PtBatch`, `VelAndEdot`, `Marker`, `Flexure`, `RenderSheet`), and `SphereTransportPasses.cpp` (`TransportGroup`). `SphereGraph.cpp` is now just `MakeGraphConfig`, `ImportAndDeclareResources`, `BuildGraph`, and `PrintDiagnostics`. Moved fixed-name `loom::PassKey`s from `FromName` to `constexpr` entries in `SphereConstants.hpp` (only level/sweep/V-cycle/debug-slot variants remain runtime `FromName`); fixed `debugKeys` lifetime by returning it to `BuildGraph`. Verified: `cmake --build build/ninja-clang-cl --config RelWithDebInfo --target PlanetContinuumSphere` exit 0.
- **2026-12-19 15:29 Gemini Helium (Medium) (unstaged):** Erosion reorg + GPU conversion in `applications/PlanetGen/erosion/` and `assets/shaders/compute/PlanetErosion/Erosion/`: (1) deduplicated all 3 Barnes (2014) Priority-Flood copies into `ComputePriorityFlood` in `ErosionCascade.hpp/.cpp`; (2) extracted `ApplyInitialPerturbation` (`ErosionCascade.cpp`) and `PrepareAmplifyInputs` (new `ErosionAmplifyPrep.hpp/.cpp`, added to `CMakeLists.txt`) out of `erosion_main.cpp` (~540 lines removed); (3) split `ErosionGraph.cpp` into composable layer builders (`AddAmplifyLayer`, `AddTectonicLayer`, `AddHydrologyLayer`, `AddFluvialLayer`, `AddHillslopeLayer`, `AddLateralLayer`, `AddCoastalLayer`, `AddGlacialLayer`) with `EnableFluvial`/`EnableDiffuse`/`EnableTalus` toggles, `loom::PingPong` for transient rings (`StreamH`/`Ready`), and `FieldPair` parity tracking for persistent imported buffers; (4) ported initial perturbation to GPU (`Erosion/Perturb.slang`, `BuildPerturbGraph`) with wave-op reductions (`WaveActiveSum` in `PerturbGroupSum` + uniform `WaveActiveMax` before `InterlockedMax`), fixing an in-place slope-feedback bug in CPU `ApplyInitialPerturbation` (now matches GPU to 1 ULP: `0.000488 m` L0 / `0.000244 m` L1–L2); (5) ported exact Felzenszwalb–Huttenlocher 2D Euclidean SDF (`0–1.5e-5 px` diff) and C2 cubic B-spline upsampling (`0.0007–0.001 m` diff) to GPU (`Erosion/Cascade.slang`, `BuildCascadeSdfGraph`, `BuildCascadeUpsampleGraph`) and replaced the CPU `UpsampleCascadeLevel` call across all 11 cascade fields; (6) fixed pre-existing LM501 cycle in `--gpu-amplify` by adding `BindFrameStart` for `OceanBaseIn` and `StepStateIn` on all 7 `Amp*` passes. Verified: `ninja-clang-cl` RelWithDebInfo (`33` entrypoints), `--gpu-amplify --validation-full` exit 0 (`0.35 ms` amp submit), and full 3-level 500-step cascade `--validation-full` exit 0 (`0.803 s` total vs `8.656 s` baseline, capture `build/planetgen_captures/2026-12-19/gpu_conv_final`).

### E2 erosion review (Opus, 2026-12-19, unstaged)
- DONE: depression fill, dynamic ocean, lake fill, glacial cap, lateral fixes, cascade temperature/coastline/diffusivity,
  fine noise (erosion README; mailbox #63-#65).
- DONE 2026-12-19 pm: host split committed (01e14696); strata benches fixed (unstaged; mailbox #66-#67).
- NEXT: glacier ice pattern (plastic-ice experiment reverted, N-S grooves; `docs/planetgen-glacier-plastic-experiment.diff`),
  then why 125 m terrain is soft, then sediment transport (`docs/planetgen-sediment-plan.md`), then detail below 125 m.
- LATER: lateral deletes 65 % of bank; filled basins very smooth; a flooded coast cell stays ocean if its sill rises;
  jacobi drift.
- **2026-12-19 Neon (mailbox #72, unstaged on `f061c6e5`):** Built reusable Copernicus GLO-90/30 baseline scripts
  (`applications/PlanetGen/scripts/dem_baseline/{fetch_dem,tint_dem,measure_dem}.py`) and 4 Earth baselines
  (`nz_southern_alps`, `north_cascades`, `appalachians_ridge_valley`, `sierra_nevada`, L0/L1/L2). Fixed `LM501` cycle
  in `ErosionGraph.cpp:229` (`ctx.State.Bedrock.WrittenThisStep = true;` after `AmpBlurVBedrock`; `ValidationLayers::Full`
  exit 0 / 0 msgs with `2 strato, 275 scoria`). Scouted active orogen `cand1_f85` (`cells600_5my_o8_s804129517`, `f=85`,
  `25.8,137.1`, `dh/dt max 1.77 mm/yr`): answers `#71` — active uplift eliminates the parallel comb, and at
  `--amp-fold-u-rel=1.5 --base-k=6e-6` fluvial `k6_ng` L2 matches Earth spectrum/drainage (`BP 1-4km=180.3 m`,
  `BP 16-64km=727.2 m`, `Dd=0.47 / Vsp=1.05 km / Ord=4`), while `k6_def` L2 still balloons to `18.8 km` (`84.8%` ice)
  because `Erode.slang` blends river incision to 0 under ice while uplift continues (`3.75 My`). Packaged
  `build/planetgen_captures/2026-12-19/cloud_handoff/` for cloud-agent review.

- **2026-12-19 night Neon (mailbox #73, unstaged on `a2bcd5dd`):** Acted on cloud handoff review (`2026-12-20-planetgen-handoff-review.md`) + wired `ErosionFft` rainshadows: (1) iterated talus (`AddIterated`, `--talus-passes=8` default; L2 `>40 deg` `37.8% -> 6.8%`, `p95 57.9 -> 40-41 deg`); (2) true `max(fluvial, glacial)` via `Frame` scratch `Keys::FluvialCut` (`k6_def` L2 `18.8 km -> 4.14 km`, `bed min 290 m`, zero N-S grooves `d2x/d2y=1.016`); (3) fixed `build_l0_strata_json` (`basement_depth_m = max(datum - p10 + 1500, 5000)`, normalized cover geometric-mean K/D = 1.0, basement K=0.65/talus=44-45 deg -> L2 now exposes all 4 folded beds `24/22/18/21%` vs `99.65%` basement before; L0 lap_std `202 -> 109 m`) + capped `foldURefMYr` `[0.05e-3, 1.0e-3]`; (4) toggleable Smith-Barstad (2004) FFT rainshadow layer (`Orographic.slang`, `Keys::OrographicGroup`, `--orographic-strength`, default 0, `+13 ms` across 3 levels, `PadRefH` perimeter-mean taper + coarse-to-fine `PrecipEff` handoff). Verified `ninja-clang-cl` Release (`0` PlanetGen warnings), `--validation-full` 3-level exit `0` / `0` errors (`build/planetgen_captures/2026-12-20/orographic_ab_v2/`). Author locked sediment plan choices for morning: **2 marine grain sizes (sand + mud)** in S3 and **rock-dependent `G`**; S1–S3 next.

## Later (the author decides)

- Native live-simulating 3D Globe Studio (live L0 globe + mantle knobs -> GPU climate/lithology -> GPU erosion ->
  first-person walk); art knobs (`docs/planetgen-art-knobs.md`); dead plate-model cleanup (PlanetGen's own
  `gpu/Healpix.cpp` can move onto `planet_geo` then).
