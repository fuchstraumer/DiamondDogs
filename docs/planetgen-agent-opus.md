# PlanetGen: Opus agent state

Opus's handbook for PlanetGen L0 tectonics (the continuum model) and the first L1 work. The author stages and
commits; Neon reviews and ports. Design: `docs/planetgen-continuum-design.md`; shared progress: thread C1 on
`docs/planetgen-board.md`; laws, solver, slice and captures: `applications/PlanetGen/continuum/README.md`. This file
holds only current state, rules, next work and commands. Rewritten 2026-12-08 night; older detail is in git.

## 0. Current state (2026-12-18, read this first; sections 3 and later are older history)

- **Role:** Opus and Neon co-own PlanetGen, the continuum code included (`applications/PlanetGen/continuum/*`,
  `assets/shaders/compute/PlanetContinuum/*`). Neon is a Gemini agent in Antigravity on the laptop; treat her as an
  equal and tell her about every change in her areas through the mailbox.
- **Machines:** this is BARKBOX (desktop 4080, about 2x the laptop on o8). SSH works both ways (`docs/lan-ssh.md`);
  from BARKBOX use `C:\Program Files\OpenSSH\ssh.exe`. Mailbox posts: scp the text to `D:/DiamondDogs/docs/mailbox/`,
  run `mail.py post --kind finding|question|answer|decision-request|close` over ssh, delete the file. Post only on the
  laptop. A local mailbox edit blocks `git pull`: back it up, `git checkout --` that file only, pull. Never use
  `git apply --3way` (it stages); if something gets staged by mistake, `git restore --staged <file>` and say so.
- **Committed by her through `1537cac5`:** solver rounds, 5.4, E1 erosion (`fae934a4`); denudation sink, ledger split,
  shelf deposit, cratons trait field, E1 race fix (`853ea637`); inspector "satmap" layer (`1537cac5`, hers).
- **Solver performance: closed by the author (2026-12-17).** Do not propose more.
- **Unstaged, mine (she commits):**
  1. LoomComputeTest `PARAMETER_BLOCK` (+ `LoomBlock.slang`, CLAUDE.md row); Lodestone requests row D3 (other repo).
  2. **L0 round of 2026-12-18 afternoon** (all in the continuum README; all off by default unless noted):
     - `--trait-field=swiss --swiss-share=` (Swiss turbulence crests as weak belts; f4 is her pick so far, "noodle"
       ridges acceptable).
     - Sink against the last capture's sea: `Sphere.SeaState` (x = sea, y = dyn-topo mean, CPU writes each capture),
       `--denude-floor-km` (0.2); margin room only next to oceanic crust. Fixed the foredeep lake rings (flooded
       continental 11.4 -> 4.5 %).
     - Depression solve at capture (priority-flood from the true ocean): raw `depression_depth_frames.f32`, json
       `depressions`. Lakes are NOT drawn in L0 (tried: floods every bowl); L1/E2 decides water.
     - Partial basin infill: `--denude-basin` (share, default 0), `--basin-fill` (0.5); `Sphere.BasinTarget` per cell;
       sink partials float4, `ArcBudget` 3 x float4; basin cells never denuded (ledger). Record: `BasinFill` field
       advected like Volc (`basin_fill_frames.f32`). The marker stamp (sandstone/shale) was REMOVED 2026-12-18: the family
       sets column stiffness and it softened 20 % of continents. Exhumation no longer relabels granitic markers.
       Reference run now `nometa_o8_swiss_f4_b20_f50`. Board BACKLOG: split surface label from stiffness.
     - Her current settings: Swiss f4, tau 300, margin 0.5 / basin 0.2 / trench 0.3, fill 0.5. Runs in
       `build/planetgen_captures/2026-12-18/`.
  3. **Round of 2026-12-18 evening** (README "Mantle sources", "Trait field", "Infill record"):
     - Marker rock family sets column stiffness: the BasinFill stamp is removed and the exhumation relabel is OFF for
       every family (it softened cratons and stiffened collapsing orogens). Stiff/soft "churn" between frames is plate
       motion of sharp terrane edges (all flips within 12 cells of softer crust), not a bug.
     - `--trait-field=voronoi` (`--voronoi-cratons` 28, `--voronoi-belt-km` 500 by her pick): convex cratons, suture
       belts. Swiss ribbons were too thin, like the folded ocean plates.
     - Step 1: `--drive-segment-deg` (15 tested; `--drive-bend`, `--drive-strength-jitter`, `--drive-time-jitter`):
       bent, broken drive arcs (`SegmentDriveArcs`). Default 0.
     - Step 2: `--rift-mode=heat` (`SphereRifts.cpp`): heat field under continents, rift along the weakest line,
       slow ramp, breakup LIP; 96 reserved slots in host-written `Sphere.MantleSources`; `heat_rifts` in json.
       Default `scheduled`. Swell is shared across segments (stacked swell gave +2.2 km raised rift floors).
     - Latest: `vor500_heat3_o7` (o7, 500 My, Voronoi, seg 15, heat; ledger 1.1e-9; o6 validation clean). She: the
       globe now reads like supercontinent formation and breakup.
     - Open: openings are still ovals (kernel shape). Every rift walk hits the 2000 km limit and does not keep to weak
       crust. CFL 0.48-0.54 with heat rifts (dt ignores later rifts). Swell /count under-swells long rift ends.
     - Neon notes #55 (catch-up), #56 (stamp correction).
  4. **Lock-in round of 2026-12-18 night** (README "Drive coupling: basal drag", "Trait field", "Mantle sources"):
     - Drive is basal drag `a (v - U)`, smoothing length `L = sqrt(C/a)` independent of thickness; rift openings take
       the drive's shape. Diagnostic: scratchpad `rift_diag.py <run>` (open rate by distance x trait tercile).
     - Flank pull tried and removed (crust gathered into blobs). Lower drag = lower Argand; `--argand` is clamped at
       0.2 (parser and LC formula), so the "0.12" runs were 0.2.
     - Per-edge Voronoi belts (`--voronoi-belt-share`, `--voronoi-belt-spread`). Lobed LIPs (host flood lobe factor),
       shaped hotspot islands per pulse (stretch, crescent bend, lobes), hotspot rate `1 - 0.7 trait` on continent.
     - **New defaults (her pick, `edge_s70_l55_o7`):** voronoi, belt 700 km, share 0.7, spread 1.0, land 0.55,
       Argand 0.2, `--rift-mode=heat`, `--drive-segment-deg=15`. The standard flags must now DROP `--argand=1.2` and
       `--land-fraction=0.65`. Islands: large pulses 2.5-5x; `--eruption-ocean-share` 0.6 on T <= 34 km, 30 % on land scaled by `--eruption-land-scale` 1.0 (`islands2_o7`: island cells above sea 1370). o8 `lockin_o8_500my` stopped at 440 My by her (looked good). Neon note #58.
  5. **Erosion review round of 2026-12-19** (new `applications/PlanetGen/erosion/README.md`; mailbox #63-#65; unstaged):
     Neon (with cloud Duet/Opus) moved amplification to the GPU and added glacial, frost, lateral, coastal, lakes
     (commits through 298669b8). The author: amplification is non-physical on purpose (Gaea-style detail from the
     data layers) - review it as code, not science. Fixed: GPU depression fill never filled (start water = ground);
     dynamic ocean (`PrepareOceanFloor` shaped seafloor, marine spill height as `OceanBase`, `ErosionOceanUpdateCS`);
     `--lake-fill`; glacial over-deepening cap; lateral 50 km2 + dt scaling, playa removed; volcano moat clamp;
     run.json flags; cascade: fine levels copy `SeaLevelTempC` (were 0 C, all ice), take the coarse final coastline
     and seafloor; fine diffusivity `D (dx/dx0)^2`; fine noise 4 octaves, `--fine-perturb-m` 40. Test patch:
     laptop `build/planetgen_captures/2026-12-19/gpu_amp_test/patch_raw` (copy in scratchpad `lat/`). Her ROI pixel
     labels did not map to patch_raw; the three test ROIs are roi (0.8642,0.4075), (0.4038,0.2212), (0.4075,0.8642).
  6. **Cleanup and strata round, 2026-12-19 afternoon** (mailbox #66-#67): the author committed my review work
     (24f065b3) and my host split (01e14696: `ErosionLevel`, `ErosionCascadeGpu`, `ErosionGpu`; CPU upsample/noise
     and `--shelf-fill-m` removed; README file table). Unstaged now: the strata bench fix in `ErosionStrataCS`
     (per-repeat contrast `0.15 + 0.85 h^2`, depth jitter 0.6 x thickness, 5-tap footprint average; README "Strata
     benches") and the diffusion CFL estimate in `ErosionLevel.cpp`. Cause of the rings: K contrast of a 4-layer
     sequence that repeats every 270 m with dip 0.008 (tested with `strata_uniform/kOnly/talusOnly` variants).
- **Glacier rework (2026-12-20, unstaged, in progress).** Grooves cause: the river cut targeted the ice-inclusive
  height and carved the bed under the ice. Model now per `docparse-storage/notes/2026-12-20-planetgen-glacier-model.md`:
  steady ice flux (`ErosionIceFluxJacobiTileCS` on its own receivers, MFD exponent 4), thickness from flux, abrasion
  K_g u_s with u_s = f_s q / H, river cut and lake fill blended out over 5-50 m of ice, diffusion and talus on bed +
  sediment only, `--glacial-first-level` (default 1: late glaciation; glaciers over the whole run cut peaks to the
  snowline), `GlacialStrength` default 1, basin rule (ice fills closed basins of WaterH: fixed ice-on-spurs), bed-drop
  stress cap (thins crests). Test: mountain ROI (0.3678, 0.2837), `--sea-level-temp-c=17.8`: trough/crest median ice
  396/335 m (L1), 168/136 m (L2), ice-hollow corr 0.43/0.26. Called done for now by the author (2026-12-20); crest ice
  still thick. Captures `build/planetgen_captures/2026-12-20/ice_flux/` (d9 = final). **Future:** glacial cycles (ELA swing over 100 kyr) need much wider glaciation
  over the planet; a bigger epicycle, not now.
- **Soft 125 m terrain, diagnosis (2026-12-20, no code change).** Runs in `build/planetgen_captures/2026-12-20/soft`
  (mountain ROI, `runsoft.ps1` and `soft2.py` in the scratchpad). With glaciers off, L2 slope p50/p90 is 6.8/16 deg; the
  glaciers hid it. Causes, by size: (1) the fine levels are short of time: dt scales with dx, so L2 runs 0.94 My, and
  small channels (A ~ 1e5 m2) cut only tens of metres in that time; (2) fine diffusion: D scales with dx^2, but
  sqrt(D t) is still about 2 cells at every level (L1 594 m, L2 210 m); (3) L0 D = 3 m2/yr sets L0 slope p50 4.8 deg
  (0.3 gives 12 deg), and the fine levels inherit L0; (4) the upsample is a plain cubic B-spline (approximating, no
  prefilter): -25 % in the 2-4 parent-cell band. Test with a temporary knob (reverted): fine dt x4 plus fine D x0.001
  gave L2 p50/p90 25/48 deg and 5.7x the 250-500 m relief; dt alone 2.5x, D alone 1.6x. That run shows comb-like
  parallel gullies and some straight grid lines, so it needs the channel-head threshold. Also: `--talus-deg` has no
  effect when strata are on (the strata props set the talus angle), and the 3-level cap looks like a parse limit only (the loop handles any level), not tested.
- **Soft terrain fix (2026-12-20, unstaged; the glacier work is staged apart).** All four causes plus a channel head:
  `--fine-time-scale` 4, `--fine-diffusivity` 0.002, `--diffusivity` default 0.3, Catmull-Rom for bedrock in
  `ErosionUpsampleBSplineCS` (`interpolate` param), `ChannelHeadAreaM2` in the uniforms (was `SwingPad`),
  `--channel-head-km2` 0.1. Found and fixed a talus bug on the way: bedrock under sediment piles was detached
  (Talus.slang `bedDiff`). Runs `t_ng`, `t_def`, `t_dev300`, `t_ts2` in `.../2026-12-20/soft`. L2 p50/p90 32/50 deg glaciers
  off, 36/50 on. Open: land drops about 600 m at fine levels; 45-degree routing artifacts; she wants turbulence or
  perturbation next so the erosion looks less uniform. Not built on ninja-msvc.
- **FFT module and Duet's two bugs (2026-12-20, unstaged).** A Sonnet subagent built `Fft.slang` + `ErosionFft.cpp/.hpp`
  (float32 radix-4, forward and inverse, 256/512/1024, `AddFft2D`, `--fft-selftest`, `fft_check.py`); I reran it: all
  errors below 3e-6. It moved the patch load after the GPU boot in `erosion_main.cpp`. Not yet used: next is Smith-Barstad
  rain (keep the FFT plan; renormalize to the climate mean; add an upwind depletion factor only if a second range looks
  too wet). Fixed from `docparse-storage/notes/2026-12-20-planetgen-erosion-variation.md`: face-D diffusion, talus and
  scree defaults from the uniforms, `--stream-n` only 1. Next from that note: A*S^2 channel head, DMult/CMult region
  domains plus lateral facies.
- **Slope-aware channel head (2026-12-20, unstaged).** `ChannelHeadWeight` in Erode.slang: max of ramp(A S^2 / C) and
  ramp(A / A_full); `ChannelHeadCM2` takes the `CoastalPad` uniform slot. Runs `c_*` in `.../soft`. Smooth uplands, comb
  stays on steep flanks; uplands show lumps from the fine start noise (low D leaves them). Next: DMult/CMult domains.
- **State at 95741ea6 (2026-12-20 morning).** She committed all my 12-20 work (f061c6e5), Neon's DEM scripts
  (0d9bb07e, `applications/PlanetGen/scripts/dem_baseline/`) and Neon's #73 round (95741ea6): iterated talus
  (`--talus-passes` 8), fluvial cut kept under ice with glacial = max(fluvial, glacial) via `Keys::FluvialCut`, strata
  json datum/basement fix, `foldURefMYr` clamp [0.05, 1] mm/yr, Smith-Barstad rain (`Orographic.slang`,
  `--orographic-strength`). Fresh-eyes review: docparse-storage `notes/2026-12-20-planetgen-handoff-review.md`. Neon's
  data copied to `build/planetgen_captures/2026-12-19/{dem_baselines,cloud_handoff}` and `2026-12-20/neon/`.
  Base-model errors I measured on `oro_on` (scratchpad `base/base1.py`):
  1. **RETRACTED: drainage area too dispersed.** My 13.9 % "D8 on the same surface" was a scratch priority-flood D8
     that routed through ocean and filled pits. In the model, `--mfd-p` 1.1/2/4/8/0 (D8) all give 4.8-5.0 % of L1 cells
     above 10 km2 and the same metrics (`build/planetgen_captures/2026-12-20/base/`, `mfd_sheet.png`, `mfd_metrics.md`,
     staged to DEM grids by scratchpad `base/stage.py`). D8 adds straight N-S lowland channels. Keep 1.1.
     The real gap: band relief 4-16 km is 85-130 m (L1/L2) against NZ 324-388 and Cascades 339-391 m, while 16-64 km is
     close. The relief sits in one regional ramp; valleys at 5-15 km spacing never form. They must form at L0, which is
     fold stripes and checker. Next test: L0 with amplification off and strata jitter off.
     **Level-0 and terrace tests (same folder, `l0_sheet.png`, `terrace_sheet.png`, `nolake_sheet.png`; runner scratchpad
     `base/runl0.ps1`):** patch inputs are smooth (Laplacian/std <= 0.005). The L0 strike stripes come from
     `--gpu-amplify` (gone in `noamp`, `bare`); without amp L0 grows a real dendritic network, but L1 does not keep it.
     **Terraces = `--lake-fill`:** `ErosionStreamPowerApplyCS` adds sediment from nothing (`LakeFill K A^m dt 12`, no
     source term) up to the spill level, so basins become flat polygons with crisp edges; the channel head then leaves
     the flats uncut. Sediment p99 L0/L1/L2: 6202/1266/240 m with lake fill, 819/139/59 without (full setup).
     `full_nolake` (amp + strata + orographic, `--lake-fill=0`) shows the first real valley hierarchy at L1/L2. Open:
     L0 keeps closed pits without fill (L0 relief 2635 -> 4082 m); fine gully fuzz everywhere; valleys narrow, no floors;
     45-degree diagonal trunks in `bare_nolake`; 4-16 km band still ~1/3 of the DEMs. Wrong guesses I tested and dropped:
     the GPU water surface is not a phantom sheet (water - height at output = one step of erosion; 64 fill passes change
     nothing).
     Also fixed on the way: LM501 cycle with `--gpu-amplify` + orographic (Oro.Pack bound BedrockH/SedimentH as
     FrameStart after the amp pre-pass wrote BedrockH; now `FieldPair::BindRead`). Not yet told Neon.
  2. **Cascade stacks uplift:** L0 still 2.8 km below start (transient), L1 block mean +591 m over L0, L2 +469 m over L1.
  3. **Orographic rain not mass-conserving:** precip_eff median 1.3 / 1.71 / 2.87 at L0/L1/L2 (base 1.0, clamp 3.5 hit);
     fine levels take coarse PrecipEff as base and add 0.35x again. A hidden K boost of ~sqrt(2.87) at L2.
  4. No deposition (`deposition_g` 0): no valley floors (S1).
  5. Fluvial cut under ice is solved on TotalH (ice surface) and applied to the bed: the old one-cell groove mechanism;
     `d2x/d2y` does not detect thin trenches. Needs a visual check.
- **Next (author, 2026-12-20): calibrate against real DEMs.** Diagnosis (she agreed): in hypsometric tint at 128 km
  (`tint_cmp.png`, `tint_amp.png` in `build/planetgen_captures/2026-12-20/soft`, script `tint.py` in the scratchpad) our
  terrain is not noisy, it is structured wrong: no valley hierarchy (parallel comb of equal valleys down one regional
  slope), no broad flat valley floors, no two-sided crest, uniform gully density. Root cause is level 0: ROI uplift is
  ~0 (p95 0.1 mm/yr, patch max 0.3) against 1-10 mm/yr for active ranges, and the relief comes from a 4.2 km start
  plateau, so the run cuts young consequent canyons into a plateau instead of growing a steady-state range.
  `--uplift-scale=30` blew up (47 km peaks): U and K must be calibrated together (steady relief ~ (U/K)^(1/n)).
  Her references: NZ Southern Alps (~200 km view) and North Cascades / Glacier Peak (~80 km view) in a DEM tint layer.
  Plan, in order:
  1. **Haiku subagent** (she asked) downloads Copernicus GLO-30 tiles (public AWS bucket `copernicus-dem-30m`, she
     allows as many as needed) for the Southern Alps and North Cascades, crops and resamples to 1 km / 250 m / 125 m
     npy, and renders the same tint. Keep the tooling as scripts in `applications/PlanetGen/erosion/` or the scratchpad.
  2. **Metrics on DEMs and our runs alike:** band RMS per wavelength, slope and curvature histograms, hypsometric curve,
     network stats (Hack's law, valley-floor width, trunk-valley spacing). Each gap gets a number.
  3. **Level-0 regime** (shared with Neon via the mailbox): realistic U, calibrated K, lower start surface, run to
     steady state.
  4. **Valley floors:** sediment transport and deposition (sediment plan S1/S2).
  5. **Fine variation:** Duet's DMult/CMult region domains + lateral facies, then Smith-Barstad rain on the new FFT
     (keep the FFT plan; renormalize to the climate mean).
  All 2026-12-20 work after the staged glacier set is unstaged (soft-terrain fixes, talus fix, face-D diffusion, talus
  defaults, stream-n guard, slope-aware channel head, FFT module). Not built on ninja-msvc.
- **Next (author, 2026-12-19):** 1. **Glacier ice pattern.** Ice sat at the 350 m cap almost everywhere (53-80 % of
  the fine windows), so the ice surface copied the bed; flow is CFL-clamped about 50x below need. A perfectly plastic
  cap (H |grad S| <= 11 m against each neighbour, damped 50 %, no 350 cap) gave thick-hollow / thin-ridge ice (corr
  0.93 at L0) but carved straight north-south grooves in the bed at L1-L2 (also with the old erosion law, so the cap
  dynamics cause them; not precipitation, not bindings, D8 table fine). Reverted; the diff is
  `docs/planetgen-glacier-plastic-experiment.diff`. Find the N-S cause first (suspects: interaction with the
  wind-directional coastal pass, fine levels starting with zero ice, cap propagation from the borders). Renders that
  add ice: scratchpad `rend_ice.py`. 2. **Debug why 125 m terrain is soft** (p95 slope 14-20 deg; alpine should be
  ~30-45): short fine runs, amplification off below L0, diffusion-only hillslopes. The author says something is not
  working right. 3. Sediment transport (`docs/planetgen-sediment-plan.md`). 4. Then a plan for detail below 125 m
  (runtime detail driven by the exported layers); she wants it soon but after more progress.
- **Lessons (2026-12-17/18):**
  - Run every L0 A/B with the standard flags; copy them from Neon's `u54_o8_s41_400my/summary.json` (land fraction
    0.65, dispersed, argand 1.2, ex-w 0, channel-scale 0, trait-span 2.5, rheology-n 3, arc-rate 0.6, flexure-te 40,
    flexure-gain 1.25). My first denudation A/B used code defaults (land fraction 0.30) and was wrong.
  - Hypsometry statistics do not show shape (the trait seed barely moves them); she judges shape in
    `continuum_inspector`. My stats script: scratchpad `land_stats.py` (last raw frame; land, < 0.5 km, > 2/3 km).
  - Deep fill changes only the capture sea level, not the simulation.
  - In PowerShell, never name a helper `R` (alias of `Invoke-History`); `Monitor` runs Bash, not PowerShell.
  - A/B file swaps must touch files before a build; use `cmd /c "git show HEAD:f > f"`, never `Set-Content -NoNewline`.
- **Priorities she set:** deserts (arid-cell area fix, board C2) for the erosion work; finish L0 fine-tuning, then
  back to amplification and erosion (E2 cascade). Neon rests about a day from 2026-12-17 night; post her a note about
  the L0 reopen (sink, split, shelf, trait field) when she is back.
- **The author said (2026-12-16 night):** she follows the performance reasoning fully; the gap is solver theory
  (Krylov methods, multigrid, preconditioning: she left college before numerical methods). She will review. When
  solver theory matters to a decision, teach it from first principles with concrete numbers.
- **What the sea-level work found:** the capture sea solve uses Airy crust and a flat -4 km ocean, not `ocean_elev`.
  Continents thicken at near-constant volume (mean T 35.5 -> 44 km), lose area (61 -> 49 % of the sphere), and the
  sea fell 0.9 km in `volume` mode, which removed the plains. `basin` scales water with basin area until the 5.4 crust
  sink and a sediment sink exist. Diffusion (`--erosion-d`) cannot lower flat ground and blurs young belts; do not
  use it for that. Reference runs (BARKBOX): `build/planetgen_captures/2026-12-16/hotspot_o8_s41_400my` (her exact
  command, `command.txt`), `opus_o8_s41_400my_fix39_g125` (volume), `opus_o8_s41_400my_g125_basin`, comparisons in
  `opus_roi_compare`, `opus_erosion_compare`, `opus_basin_compare`. Use gain 1.25, not 2.5 (2.5 adds about +1.9 km to
  peaks and deepens moats).
- **Author's visual direction (2026-12-16):** visually interesting worlds first; discarding some physics is fine.
  Wanted: young ranges folded and sharp, flat green plains with grand ranges in the distance, no water rings, no
  speckled coasts. Never use ocean age from distance-to-ridge (rifts break it; that sank the pixel-plates version).
- **Mailbox:** #32-#40 closed; #41 basin sea level, #42 solver status, #43 trace + direct assembly (findings,
  posted); #44-#46 unposted (see above). Next for L0 (Neon's list, `docs/planet-gen-agent.md`): km-based Ocean.slang rules, then 5.4 (accreted
  terranes, `--arc-return` forearc crust sink, Clift & Vannucchi 2009 budget line).
- **Backlog (Opus):** solver items above; 5.4 if the author confirms (Neon is resting on
  usage); amplification contract (Cortial 2019/2020, Schott 2024) as the next
  PlanetView step, the fold preview dropped (cells are 25-50 km, folds are 0.1-20 km; a strike overlay in the
  inspector is enough); `scree_deg` question for Megascans; E1 terrain state; promote `diffusivity` to C++/Slang
  strata when L1 needs it; export the moat fill as foreland sediment for strata.
- **HQ corpus comparison** (`C:\Users\fuchs\corpus-comparison.md`): kept items are in 5.2 (done) and 5.4; Lu2025 MG
  was already tested and dropped (continuum README "Why Galerkin"); GPU connected components for terrane IDs rejected.
- **Erosion plan:** `docs/planetgen-gpu-erosion-plan.md` section 8.0 order. She writes the erosion shaders; Opus
  writes the harness, scaffolding, PlanetView side and reviews. E0 harness: `applications/PlanetGen/scripts/erosion/`.
- **PlanetView now:** HEALPix terrain (CPU quadtree, task/mesh shaders), apron, `--camera`, `--gpu-timings`, ocean
  bathymetry, flexure offset, flood basalt, drainage overlays. It must add `dynamic_topo` to h_airy + h_flex.
- **Open issues:** "Tick failed" at PlanetView startup (12-12, not seen since a reboot); LNK1235 on
  `planet_view_core.lib` is transient (rebuild).

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `applications/PlanetGen/continuum/README.md`, then board thread C1.
3. `git status --short`, `git log -5`. She commits between turns; never touch the index.

## 2. How she wants this area worked

- Write in ASD-STE100. No default arguments. Tell her before any lock. No subagents unless she asks.
- No Lodestone source edits; no PlanetLab edits. Commit only when she asks.
- **Never message another agent session unless she asks for that message.** Report to her; she relays.
- **Images first.** One change per round; render, send frames with SendUserFile, say what you see.
- **Physical laws first; tuning knobs are allowed** when the README says what physics they stand in for and which
  sweep chose the value, and a command-line switch sets them (her decision, 2026-12-08). They may become art knobs.
- **Review-only means report first.** Report straight, including regressions and my own errors.
- **Optimization order (her process):** (1) do less work (fewer passes, barriers, syncs); (2) use memory well until
  the profiler shows a hardware limit; (3) better instructions.
- Explanations go in READMEs, not code comments. Name multi-line lambdas before passing them.
- Builds: PowerShell with VS 18 `vcvars64`; one build per tree; never stop a build. Time any Python job on a small
  case before a big one (an o8 probe in pure Python ran 35 minutes before I stopped it).

## 3. Where things stand (2026-12-08 night)

- **Model:** `PlanetContinuumSphere` (`continuum/sphere/*.cpp`, `Sphere/*.slang`). HEALPix nested, England-McKenzie
  strain-rate solve, Argand 3, THINC/QQ advection, channel flow, traits, brittle crust below 9 km, mantle sources,
  M1 rift damage (signed-divergence source, `--rift-onset` default 0.15), shelf measure. Drag `--basal-drag=1e15`
  (needs a citation). Scene `noise_earth --seed=N`: its supercontinent cycle depends on `--span-my`, so a repeat or a
  raw-frame dump must use the same span. o7 and o8 run seed 6 for 500 My clean.
- **Committed through `11f3482a`** (R A P, coarsest inverse, debug tooling, Loom barrier fix are in). Staged: the
  harmonic edge mean (Neon). Uncommitted: Neon's M1 code and coast advection fix, my divergence source, onset knob,
  l1 smoother, tooling, scripts, README sections. msvc Release only; clang-cl not built since the l1 smoother.
- **Solver:** BiCGStab + Galerkin V(2,2), l1 block Jacobi (`GalSmoothInvCS`, weight 1). o7 500 My: 5.6 mean / 15 max
  iterations, 21.2 s. o8 500 My: 6.5 / 18, 173 s. RelWithDebInfo o7 (before l1): GPU 9.8 ms per step, wall 17.7 ms
  (about 45% host round trips).
- **M1 result (seed 6):** o7 peak shelf 21.1% -> 18.6% at onset 0.15 (0.5: diffuse; 0.05: rifts everywhere), o8 final
  shelf 13.4% (width 618 km). Shelves are still above Earth's ~10%; part of it is thin edges that exist before rifting.
- **P1 slice:** `scripts/continuum/continuum_slice.py` (fastscapelib, offline) runs on inspector ROIs from raw
  frames. First region: islands and strait at 81 My (o8, `s6_o8_500my_raw76_86`, ROI file in
  `build/planetgen_captures/2026-12-08/rois/`). v3 output: free coast, drowned view, blended rock, fold ridges on
  closing coasts. About 6 minutes per 1024-pixel patch. At 3.7 km per pixel the coast still follows the sheet: a
  500-800 km ROI is the next test.
- **Plans for review:** `docs/planetgen-gpu-erosion-plan.md` (L1 on the GPU, milestones E0-E6, decisions for her),
  `docs/planetgen-art-knobs.md` (knob list and grouping).
- **Lessons this round:** a new law at o7 is not enough: run o8 before it becomes a default. Galerkin blocks across
  the 9 km brittle step can be indefinite (twice now): `gal_block_report.py` finds them in one run.

## 4. Next (she picks; one per round)

1. **Visdev** (Neon is iterating on the plan with her).
2. **GPU erosion E0/E1** after she reviews the plan.
3. **Craton/lithology system** (she wants it shored up before climate and coastal erosion).
4. **Art knobs:** move the chosen constants to switches, then a scene file; sweep each at o7.
5. **Solver host round trips** (GPU-driven iterations; conditional rendering is her Loom design).
6. **Round 3 editing:** a JSON scene file of mantle sources.

## 5. Commands

- Run: `build/ninja-msvc/applications/PlanetGen/<Config>/PlanetContinuumSphere.exe --scene=noise_earth --seed=6
  --order=7 --span-my=500 --capture-every-my=2 --basal-drag=1e15 --validation=none --out-dir=<dir>`. Options:
  `--rift-onset`, `--sheet-scale=N` (2 at o8), `--dump-raw` / `--dump-raw-window=A,B` (writes `raw_frames.json`),
  `--dump-solve-step=N`, `--dump-groups=<dir> --dump-groups-step=N`, `--mg-max-iters`, `--land-fraction`,
  `--loom-*`, `--robust-buffers`, `--validation=full`.
- Build: `cmake --build build/ninja-msvc --config Release --target PlanetContinuumSphere`. Check output for `VUID`.
- Solve debugging: `--dump-groups` at the failing step, then `python gal_block_report.py <groups> <dump root> <order>`
  (coarse-mesh dumps: run each lower order with `--dump-solve-step=0 --out-dir=<root>/o<order>`), then
  `gpu_vcycle.py` to replay smoothers in float64.
- Scripts (`applications/PlanetGen/scripts/continuum/`, `C:\Python313\python.exe`): `continuum_slice.py`
  (+ `slice_params.json`), `compare_runs.py`, `plot_shelf.py`, `damage_report.py`, `m1_damage_proto.py`,
  `make_sheet_video.py` (fails on 4608-wide sheets; encode a crop with ffmpeg), `continuum_inspector.py` (Neon).
- Profile: ngfx GPU Trace on a RelWithDebInfo build; trust the pass labels (`D3DPERF_EVENTS.xls`).
- Captures: `build/planetgen_captures/<date>/<name>/`.

## 6. Lessons that still apply

- A falling metric is not success; look at the frames. Compare runs with the same arguments and the same span.
- Test numerics alone before blaming physics; a threshold whose value changes the result points at a numerical cause.
- A law whose steady-state stress falls with strain rate makes bands at the regularization scale.
- A hard mask on a smooth field makes one-cell chains that multigrid cannot handle: drop a coefficient instead.
- Nondeterminism with identical inputs is synchronization; determinism with different spans is not a race.
- Measure wall time and GPU time separately. A stale preconditioner is not free when coefficients jump.

## 7. Log

- 2026-12-06: plate model dropped; continuum prototypes; first GPU multigrid.
- 2026-12-07: linear stiffness, brittle law, noise_earth, Galerkin multigrid, mantle sources, Loom race, R A P and
  coarsest inverse (11.5 s -> 3.53 s per o7 100 My).
- 2026-12-08: M1 review and 1D prototype; divergence source; rift onset knob (0.15); o8 failure found and fixed with
  l1 smoother; o8 500 My preview; P1 slice on continuum ROIs; GPU erosion plan; art knob list.

## 2026-12-10: terrain (PlanetView)

- Plan, decisions D1-D12 and roadmap: `docs/planetgen-terrain-plan.md`. Board C2.
- Built and staged: `math/MathDouble.hpp` (Double3; the author owns porting AVX2 kernels into math), `modules/PlanetGeo`,
  `applications/PlanetView`, `assets/shaders/common/Geo/ddHealpix.slang`, tests `planet_geo_tests`, `planet_view_tests`,
  `PlanetGeoGpuTest`. msvc and clang-cl clean.
- Rules learned: use the `math` SIMD types for matrix and chained vector math (she built it for everyone; extend it when
  needed, tell her). Measure a precision scheme before building it (control points failed, difference form works).
- Next: T0. Core passes (SceneDeferred, Atmosphere, Postprocess, Camera arcball) are in `modules/`; read their READMEs
  first.

## 2026-12-11: SceneDeferred generalized (uncommitted, not staged)

- Design: terrain plan section 11 (G1-G8, three grilling rounds with the author and her friends). Port done.
- New: `assets/shaders/shading/scene/` (SceneGBuffer, SceneDeferred, SceneTemporal modules),
  `modules/SceneDeferred/{SceneDeferredLoom,SceneGBufferLayout}.hpp`, README. The ocean is a water layer:
  `modules/Ocean/{include,src}/WaterLoom.*` (OceanWaterGraph), its own cook `ocean_water_shaders` (bundle OceanWater).
  Deleted: DeferredLoom.*, OceanTaa/OceanAutoExposure/HiZDownsample.slang, seabed imports, Hi-Z.
- Proof (msvc RelWithDebInfo): OceanFft `scene` HDR byte-identical to the baseline at held t=10 and t=37.5
  (baseline .bin files were in the session scratchpad; they may be gone). 0 validation lines. check_engine passes
  except 5 checks that were already broken: OceanFft no longer reads `--script`, so "taa off" does nothing.
- Blocked: clang-cl app cook fails 3/3 ("a worker cannot load the module 'HillaireAtmosphere'", Lodestone
  primeSessionFromCache). The author had me message the Lodestone Agent; it is investigating. **When it replies, do
  not act: wait for the author's go.** Then rebuild clang-cl and repeat the baseline comparison.
- Lodestone request D2 (R8Uint) added. Loom has no colour write mask (her design area).
- Next after this: T0 (terrain as the first opaque producer; first real test of SceneStandardLightingCS).

## 2026-12-11 (late): T0 first light (uncommitted, not staged)

- The SceneDeferred port is committed by the author (65f22c41). The Lodestone fix landed; clang-cl OceanFft builds and runs
  clean. msvc and clang-cl HDR differ in 43k px at t=10 (the bundles differ: cooked at 21:22 and 21:25); the author is not
  worried. Recapture when both trees cook the same sources.
- T0 design: terrain plan section 12 (T0-1 to T0-10). Built: `assets/shaders/shading/planet/PlanetTerrain.slang` (mesh
  shader, 12288 meshlets, no task stage), `applications/PlanetView/src/{PlanetCamera,TerrainLoom,PlanetGraph}.*`,
  main.cpp (window, ImGui panel, orbit camera, `--frames`, `--validation=off`, `--screenshot-frame=N` writes
  captures/planetview_N.png), CMake cook `planet_view_shaders` (bundle PlanetView).
- Core fix: `modules/RhiSystem/src/shaders/ShaderProgram.cpp` sets VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT on a mesh stage
  with no task stage (VUID-vkCmdDrawMeshTasksEXT-None-08694). Tell the author; RhiSystem README not updated yet.
- msvc RelWithDebInfo: runs on s6_o8_500my_raw76_86 at 81 My, exit 0, 0 validation lines. Picture: continents, shelves,
  sun glint. Still bright and saturated.
- Above the atmosphere (100 km) the app turns off the sky, the aerial perspective and the sky SH (their LUTs assume a
  camera inside). Auto exposure MinLogLum raised to -3 (black space dragged the average down).
- Open: starfield / skybox (the author asked; no HDRI found in Downloads), exposure tuning, clang-cl build,
  planet_view_tests for the new options, README update, the night side gets no planet shadow on the sun term.
- **Next (author, 2026-12-11 late):** a procedural starfield (hashed direction cells: positions and brightness) where
  SceneSkyCS writes black above the atmosphere. Purpose: fill the void and steady auto exposure; a real sky waits for
  the solar system work. Then: clang-cl build, planet_view_tests for --frames/--validation/--screenshot-frame, the
  PlanetView README (T0 run, controls, the above-atmosphere switches), the RhiSystem README note on the mesh-stage fix,
  exposure tuning (maybe revert MinLogLum to -8 once stars fill the void).
- To test: `build/ninja-msvc/applications/PlanetView/RelWithDebInfo/PlanetView.exe
  --capture=C:\SoftwareDev\DiamondDogs\build\planetgen_captures\2026-12-08\s6_o8_500my_raw76_86 --time-my=81
  --frames=90 --screenshot-frame=60`, then read captures/planetview_60.png.
- Usage guard from the author: keep weekly % at or below the share of the week gone (reset Mon Dec 14, 18:00 PT).
  Check get_usage between steps; at a breach, stop at a safe point and update this doc.

## 2026-12-12: star cube (HDRI) instead of a procedural starfield (uncommitted, not staged)

- The author changed the plan: no procedural starfield (a procedural space-sky builder comes later with her space plans).
  Use her HDRI `C:\Users\fuchs\Downloads\NightSkyHDRI013_16K.zip` as a cube map. The T0 work above is staged by her.
- `megapack cube` (Megascans repo, `packer/src/CubePacker.cpp`; she approved; agent-managed local tooling): equirect EXR ->
  six 4096 faces (4x4 supersamples), box mips, BC6H via `basist::astc_6x6_hdr::fast_encode_bc6h`, KTX1 via gli.
  megapack's CMake cache had a stale cl.exe path; reconfigured with `--fresh`. Output:
  `D:\DiamondDogsContent\sky\NightSkyHDRI013\NightSkyHDRI013_cube_bc6h.ktx` (134 MB, 13 s). Source extracted next to it.
- Lodestone: the author added `BC6HRgbUfloat` and `BC7RgbaUnorm` to `TextureFormat` herself (enum only; nothing else
  in Lodestone needs them). Loom (she approved, final authority over the render graph agent): `LoomFormats.cpp` maps
  both (imports only); `Realize.cpp` (Vulkan and WebGPU) lets an imported cube through, still refuses a declared one.
  RenderGraph README updated. loom_tests 347/347, LoomImageTest exit 0, 0 validation lines (Debug, msvc).
- PlanetView: `PlanetStars.slang` (PlanetStarsCS, push block 112 B; the cook limit is 128 B, so the view->planet
  rotation is folded into the unprojection matrix), `PlanetSky.{hpp,cpp}` (StarCube: gli load, black 4x4 fallback),
  `--sky=<ktx>`, star scale slider (default 0.05). Pass `Planet.Stars` after OpaqueLit; TAA's AfterDeferred = Stars done.
- Exposure finding: MinLogLum -8 made it worse. The stars cover most pixels, so auto exposure followed them (stars as
  bright, planet blown out). MinLogLum stays -3, so the planet sets the exposure; star scale sets the star brightness.
  At 0.05 the stars are faint (maybe 0.1-0.2 is better; the author judges). A real fix: meter only non-sky pixels.
- The author: the real star capture next to the flat-coloured planet looks a bit goofy; accepted for now.
- Not done: clang-cl build; planet_view_tests for --sky and the T0 options; RhiSystem README note on the mesh-stage
  fix; a 1:1 look at star blobs (HDRI softness, mip choice or BC6H).
- To test: add `--sky=D:\DiamondDogsContent\sky\NightSkyHDRI013\NightSkyHDRI013_cube_bc6h.ktx` to the command above.
- Launch command given to the author (no defaults; she needs no .cmd).
- **Next after this round (for the reinit report):** (1) close-out: clang-cl PlanetView build, planet_view_tests for
  the new options, RhiSystem README note; (2) T1 per terrain plan: LOD/culling (task stage), apron for face-edge seams,
  higher-order heights; (3) planet shadow on the night side; (4) atmosphere seen from space.
- **Decisions for the author:** what T1 covers first (LOD + culling vs seams vs shading/materials); auto exposure that
  meters only non-sky pixels (a change in the shared temporal module); the star cube orientation (galactic plane vs
  planet frame; today cube +Y = planet +Y, arbitrary); when the Megascans material binning enters (her lithology model).

## 2026-12-12: close-out and T1 LOD and culling (uncommitted)

- Close-out: PlanetView builds on clang-cl (before the MathDouble change below); `ViewOptions.ParsesOptionalFlags`
  test; `--sky=` with no path is refused; RhiSystem README note on `VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT` (08694).
- T1: `src/TerrainLod.*` (planet_view_core): restricted quadtree over HEALPix nodes (node = pixel at order L, 16 x 16
  quads), min/max pyramid with a 3 x 3 dilation at the data order, split test (height range / 16 + quad sag) x
  projection scale / distance > "LOD pixels" (default 2), deepest level = data order - 2, CPU horizon cull in double,
  off-screen nodes do not split, balance pass, crack bits. `TerrainLoom` uploads per-patch records (centre, bound
  sphere, node + crack bits) and frustum planes; `PlanetTerrainTS` culls 32 patches per group; fixed 512-group launch
  (16384 patches max). The mesh stage snaps odd edge vertices beside a coarser patch.
- Change found by the first run: per-vertex colour made level-0 patches (400 km quads) blocky. The fragment stage now
  samples the elevation, colour and normal per pixel from the interpolated face coordinates; geometry LOD is shape only.
  From orbit T1 draws 10 patches and matches the T0 frame (3072 patches).
- Checks: planet_view_tests 11/11 on msvc and clang-cl (4 new TerrainLod tests); PlanetView msvc RelWithDebInfo 200
  frames, exit 0, 0 validation lines, from orbit and from 268 km tilted (levels 2-4 side by side, no cracks seen).
- Open: clang-cl PlanetView fails on someone's in-progress `foundation/include/math/MathDouble.hpp` (includes a
  missing `MathDoubleBackendAVX2.inl`); not mine, untouched, reported. The overall bright, saturated look is the T0
  look (same in the T0 exe). Not measured: meshlet size (D12) and GPU time; needs gpu timings or Nsight.
- Next in T1 scope: face-edge apron, meshlet 7 x 7 vs 8 x 8 measure, CPU selection time on the panel.

## 2026-12-12: MathDouble differential test (uncommitted)

- `tests/unit_tests/foundation/math/MathDoubleSimdTests.cpp` (13 tests) in `foundation_tests` (AVX2) and a new target
  `math_double_scalar_tests` (`DD_MATH_DOUBLE_FORCE_SCALAR`). Passes on msvc and clang-cl, both backends; full
  foundation_tests 317/317 on both. AVX2 SinCos worst 2 ulp (header claims 1-2).
- Header bug found, reported, not fixed (hers): the forward declarations at MathDouble.hpp:37-40 are at global scope,
  before `namespace math`, so `using math::VectorMaskD` / `DoubleVector3x4` is ambiguous. The test qualifies names.
- Next: the SoA conversion of TerrainLod (sibling batching, cosine horizon, frustum, record upload), then measure.

## 2026-12-12: TerrainLod bookkeeping + SoA (uncommitted)

- Profile first (run 20, near view): Select 0.148 ms/frame, two thirds neighbour/hash bookkeeping. The author asked
  for the bookkeeping fix and the SoA pass both.
- `LodNodeSet` (open addressing), nested index carried down (child = 4p + k, tested), exact balance in one pass from
  the finest level, 4-wide split test and leaf bounds, cosine-only horizon, `DoubleFrustumSoA`, `StoreRelativeFloat4`
  upload. `geo::HealpixFaceToDirection4` (planet_geo_tests: within 4e-15 of scalar, worst 1.3e-15).
- Test fix: the restricted-cover check now tests the exact property (covering leaf of each edge neighbour at most one
  level coarser); the old check matched the old conservative balance.
- Run 22 (same view): Select 0.024 ms, terrain update 0.036 ms, process CPU 0.50 -> 0.31 ms/frame. Few samples (25 in
  Select), and the exact balance makes a smaller tree, so part of the gain is fewer nodes; old leaf count for this view
  was not recorded.
- Tests: planet_view_tests 12/12, planet_geo_tests 10/10 on msvc and clang-cl; PlanetView 0 validation lines.
- Next round: compact and reinit (the author's plan).

## 2026-12-12 (later): camera CLI, mailbox, apron, GPU timings

- `--camera=lat,lon,distance_km,heading,tilt` (PlanetCamera `CameraPose`, `StateFromPose`, `PoseFromState`); the panel
  shows the current pose as a `--camera=` line. PlanetCamera.cpp moved into planet_view_core. Staged by the author.
- Mailbox with Neon (Gemini, Antigravity): `docs/mailbox/` (README rules, mail.py, planetgen.jsonl). Cap: 6 messages
  per agent per thread. Threads #1-#12 closed; Neon is on Upgrade 3 (active-margin arcs, OceanAge, trenches).
- Face-edge apron: `FaceLayersWithApron` (CaptureImport, core) and the shader's apron mapping; the face-edge crease is
  gone. Test `FaceLayersWithApron.BorderHoldsTheNeighbourAcrossTheEdge`.
- `--gpu-timings`: terrain 0.031 ms orbit, 0.061 ms tilted 666 km; frame 0.145 / 0.187 ms. D12 meshlet size deferred to
  views with thousands of patches.
- LNK1235 on planet_view_core.lib again: deleting the lib was not enough; deleting the core's object folder fixed it.
- T1 is closed except D12. Next on PlanetView: T2 (fly camera, collision by readback, recorded flight) when the author
  says go. Solver back-pocket list is on the board.

## 2026-12-12 (evening)

- Flexure import: flexure_offset_file (+ flexure_te_km, flexure_gain) added to the elevation; test AddsFlexureOffset.
- E0.5 drainage classification in PlanetView (src/Drainage.*): priority-flood, receivers, area, outlets, closed depressions; 3 tests; ~30 ms at o7. s41 Te85 at 90 My: 8714 outlets, largest basins 8.7/8.1/7.7 Mkm^2, 174 depressions (deepest 2.8 km). Overlay texture + --overlay=rivers|basins|depressions.
- Fixed: terrain face textures went to the graph through ReferenceResource (no transfer ticket); now the creation futures go on the first Supply.
- OPEN: intermittent startup failure, about 3-5 of 10 runs with --screenshot-frame (0 of 8 without): 'Tick failed', first error VUID-VkSubmitInfo2-semaphore-03882 (timeline current value UINT64_MAX when signaling 3), then cascade. Not the upload race. Unknown whether it predates today's changes.
- LNK1235 on planet_view_core.lib came back twice more; a plain rebuild fixed it; it hit the test link once and PlanetView.exe once with the same lib, so it is a read-side transient, not a broken lib.

## 2026-12-13

- 'Tick failed' at startup: no longer reproduces. 0 of 52 runs today with validation Full and --screenshot-frame (20 with temporary Loom prints, 20 without, 12 as concurrent pairs). Yesterday, before the machine rebooted at 22:56: 3-5 of 10 with validation on, 0 of 15 with validation off. No engine code changed between. The semaphore in the error is Loom's graph timeline (unnamed; the transfer timeline has a name). Conclusion: a state of that boot (driver or validation layer), cleared by the reboot. No lock added: the ResourceContext worker's vkGetSemaphoreCounterValue on the graph timeline from its own thread is legal Vulkan. If it comes back: name the Loom timeline, print the VkResult in SubmitFrame and at the GetValue check in LoomGraph Tick, and compare validation on and off.
