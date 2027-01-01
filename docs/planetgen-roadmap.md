# PlanetGen roadmap (Opus, 2026-12-22, 22:51)

One list of all queued and parked work, in the order that the dependencies ask for. The author agreed to the order on 2026-12-22.
Design of the direction: `planetgen-quadtree-erosion.md`. State and commands: `planetgen-agent-opus.md`. Research notes: `../../docparse-storage/notes/`.

**Order since the evening of 2026-12-24 (hers):** the rest of the constants and stage 3 (Neon's markers: belt age done, basement rock next), stage 4, a first quadtree test. `modules/`, fewer programs and the content compiler wait for Neon: `planetgen-next-plan.md`.

**This file is the one list again (2026-12-25, her question: "didn't we have another working plan we didn't complete too? Why did we split plans").** The split: on the evening of 24 December she put descriptor leftovers, rivers and constants, `modules/` and the content compiler
in front, and I wrote them into a new file, `planetgen-next-plan.md`. The same evening `modules/` and the compiler were put off, so the work came back to stage 3 of this file, but the notes stayed in the other. From now on: open work is listed HERE. The next plan keeps the details, tests and pictures of the days it covers, and gets no work of its own.

## Performance: the slow update (next, 2026-12-28)

Measured in continuum HISTORY C-PERF-01: the GPU is idle for 29 % of an order 8 run while the CPU does the slow update. Plan and traps: `docs/planetgen-agent-opus.md`, section 3.

1. Run the CPU part beside the GPU, and apply its result one update (0.2 My) later. It needs a worker thread: her yes first.
2. Plate bending (`FlexureGroup`): 130 sweeps, 20 ms of GPU time per update.
3. Do not retry: one shared readback for all fields (built, measured, no gain).

## Review the features that form during a run (her words, 2026-12-28)

"you and I went to all of this legwork to seed the initial sim better, and to make that responsive, but anything that happens mid-sim is still... mostly how we first wrote it two weeks ago." The start got provinces, outlines and an editor. The shapes that the run itself makes are mostly the first version: smooth bells, circles, fixed widths, one number for the whole planet.

**How to do one:** look at the real thing first, measure ours the same way, find one rule that fits, one dial (0 = as today), same mass, test that fails without it. Volcanic arcs were the first (HISTORY, C-ARC-01).

| Feature | Where | First version still in it | State |
|---|---|---|---|
| Volcanic arcs | `Ocean.slang`, `SphereVolcanoes.cpp` | even bell, 45 km | built as a trial, `--arc-groups` |
| Hotspot chains | `Mantle.slang`, `SphereVolcanoes.cpp` | one blob of 95 km per 22 to 32 My | built as a trial, `--hotspot-groups` (C-ARC-01, C-ARC-02) |
| Dead volcanoes, narrow land | `WearStepCS` | wear stops 0.2 km above the sea, no waves | built as a trial, `--wave-wear` (C-SURF-12) |
| Trench and forearc | `OceanStepCS`, `ForearcSinkCS` | one speed limit (12 km/My), one width (60 km), crust loss with no change along the coast | to do |
| Basins behind arcs | `SlabStepCS` | none (there were no basins) | built, default `--slab-pull=0.3` (C-ARC-03); arcs still bend too little, parked |
| Shelves and margin mud | `DenudeDepositCS`, `k_ShelfKmPerMy` | one level (0.15 km under the sea) for the planet; mud reaches active coasts too | to do (C-SURF-11) |
| Rifts | `SphereRifts.cpp` | one path, one width (260 km), same swell everywhere; age of the code: 18 Dec | to do |
| Flood basalts | `SphereLava.cpp` | none (cracks, six flows, many sizes) | built, no dial (C-MANTLE-10) |
| Swells over plumes, sinking belts | `MantleDriveCS` | round bells, 1,000 and 1,800 km | to do |
| Basin fill | `DenudeBasinRoom` | half of the depth in 5 My, whatever the rivers bring | to do |
| Sea floor | `OceanStepCS` | ridge crests done (C-ARC-04, no dial); depth from age only; no fracture zones, no old volcanoes that sink with the floor | to do |

## Order of 2026-12-26 (her yes)

0. Neon: seas without a strait are water in the climate (#140), then new climate runs.
1. Reference runs on 4 of the 16 new places, chain of levels, today's program. Look at K, bumps, volcanoes.
2. Rain, snow and evaporation of the climate into the erosion (C1). Rain changes K, so look at K once more here.
3. One region on one clock (step 7): "known first" transport, then faster lakes, then the neighbour table. This is the tile work and the speed work together. Tidy only the files that it touches.
4. Coarse root that counts the sediment per shore cell (stage 5), then the sea floor (stage 4), then sand and mud, waves, wind (stage 7).
5. Amplification as a real pass, beside 3 or after it. A fork for her.
State of sediment: S1 (rivers) and S2 (lakes) done; S3 (sea floor), S4 (where the grains come from) not started; of S5 only the banks and fans.

## Edit a planet by hand, and last steps at order 9 (her ideas, 2026-12-26; plan: `planetgen-clocks-plan.md`, waits for her)

- **Her words:** tectonics does "the heavy lifting", and then "we can go in and say "hey, cut this strait open" or "move this coastline a bit"". First case: the great sea of Inland sea, today only a rule (thin floor = ocean).
- **Her second idea:** a few "finalization" steps over the last 10 to 20 My at order 9 (12.7 km cells), so that patch and amplification have a smaller step to bridge.
- **Opus, proposal:** the two fit together: refine, apply the edits, let sea level, plate bending and wear settle, then hand over. The saved planets stay as they are; the result is a new file.
- **Known:** computed from order 8 (962 s for 445 My): about 17 s per My, so 3 to 6 minutes for 10 to 20 My, and about 8 GB. Not measured. The option accepts order 9. There is no restart from a saved frame, and markers are not in the frames.
- **Gain only where the ground is active:** torn coasts, rifts, volcano edges. Mantle (260 km) and plate bending are already smooth at 25 km. The bumps on torn coasts are no argument for it: they come from the grid, and must go first.

## THE NEXT STEP: the clean break (her decision, 2026-12-25, about 09:15)

Her words: "now more than ever is a time to make our break from the existing model". "Polish the hard edges and distill our code to it's purest essence (also merge the climate model once I commit ...)". "Come off the throttle and do a bit of the art of zen type stuff: clean the code, maintain it, tend to it, make it pretty and maintainable and consistent."
She read the order below and wants to "get right into that with a clean context ready to work and build". The kept planet goes. Byte parity with old runs is NOT a goal any more.

**What we carry (counted in the erosion alone):** 97 flags; 28 tuning knobs, 17 of them with "0 = off" or an old way; anchor, amplification and rain on slopes are off in the program, so 13 or 14 scripts repeat those flags; 247 scripts in `tools/`; the byte proof turns the soil rate and the cliff angles off to match its old baseline, so it could not see the creep bug.

1. **DONE 2026-12-25, 09:49: merge `eb167b99`, not pushed.** Suite 42/42; unit tests all pass except one old Release-only RhiSystem test; erosion proof (short and `-Full`) and patch proof the same; planet proof as before (only the new channel). The old proofs retire now.
   Open from it: the new climate makes our world about 10 C colder (mailbox, to Neon); `third_party/freetype` was never recorded as a submodule (cloned at VER-2-13-3, she adds it).
   The task was: **Merge Neon's climate** (`origin/dev/gpu-solver`, 16 commits, some of EditorUi). She asked for it as soon as she had committed, and she has. Trial merge on 2026-12-25, 09:30: no conflicts. Then build, all unit tests, the climate tests, the suite, and ONE last run of the old proofs. After that they retire. No push without her word.
2. **DONE, she said yes** (`docs/planetgen-switches.md`, her changes at its top). The task was: **One table of all switches and numbers**, for her to read once: each flag of erosion, patch, continuum and climate, with my pick: **model** (becomes the only way, the old path goes), **dial** (she turns it for art, in the descriptor or a config), or **delete**. Beside it each number: its source, "our choice", or "nobody knows why" (as `--fine-diffusivity=0.25` was).
   My picks so far: model = `cracks` 0.5 as a dial, `ice-ground-hollows` 1, `anchor-rock` 1 and `ice-inflow` 1 (both only until the shared history replaces them), creep 0.01, soil rate 1, cliff angles 1, cover `net`, `--gpu-amplify`, `--orographic-strength=1` (until Neon's rain). `ice-max-gain` waits for Neon's snow. **None has her yes yet**, except the cover, soil rate and cliff angles.
3. **DONE for erosion, tectonics and patch (2026-12-25, 12:32); climate waits for Neon.** Erosion (`38a94732`): 14 dials, 10 run settings, 28 numbers for tests, no flag needed; 11 old switches gone with their code. The deletions alone kept every byte of the old proof. Suite 42/42, unit tests 41. Fresh baseline `runs/fresh_*`, `fresh_full_*` (`tools/erosion_proof.ps1`); the old one retired.
   Tests changed: T16 checks the start with a second short run, T29 checks the flow of the ice and not its thickness (fault below), T33 allows 20 % in place of 15 (faster creep on the fine level), T42 without the old rule.
   Tectonics: the program without flags wrote the same bytes as the old one with 17, then exact water came in. Patch: `--cut=patch|parent`, the same 174 files.
   The pseudo-transient solver is deleted too (her word). **Left: climate, after Neon has converted it to BDA.** Old scripts in `tools/` that name dead flags are not repaired (step 6), only `fast.ps1`, `tile_run.py`, `small_chain.py`, `erosion_proof.ps1`.
   The task was: **The defaults are the planet:** a run with no flags gives our best world. The scripts lose their copies of the flags.
4. **DONE 2026-12-25 for all that was measured (`docs/planetgen-tests.md`): suite 44, tectonics 4, unit tests 39 and 25. Four tests are left there.** **Tests check physics, not history:** mass balance, exact solutions, symmetry, limits. A test that turns a process off to look at another one alone is fine; one that keeps an old rule alive goes. Byte proofs stay only for refactors and tuning (Neon needs them), against a fresh baseline made after step 3.
5. **Design of the shared history** (section below), BEFORE the large tidy, so that we do not polish code that it deletes. A design step with her, not a build.
6. **Tidy:** parameters into binding groups (Lodestone, Loom), the BDA shims (both deferred; BDA and Loom design are hers or their agents': ask what is ready), `tools/` down to what we use, the largest files (`ErosionLevel.cpp`, `ErosionCascadeGpu.cpp`), READMEs that tell the present and not the history.
7. **Build the shared history.** Goal beside the seams: time and memory. Today each level plays millions of years again, and the lakes take over half of a step on the CPU.
8. Then the list for the new planet, and her new world. **MOVED FORWARD on 2026-12-25 (her yes): new planets come before steps 6 and 7.** Step 5 is done. Wear of high ground is built (continuum README, "How fast land wears"). Markers and a first scatter are done (2026-12-25). Next: the start of the planets (Neon and the author), then she picks, order 7 and 8.

**How we work from now on:** a new process may start behind a switch. Once she has seen it, it becomes the model, a dial, or it goes, in the same week, and the old path goes with it. No flag that only a script knows.

### Exact water (her question, 2026-12-25; measured on the frames of the kept planet, `tools/sea_volume.py`)

- **`basin` is not needed any more.** It came in when continents thickened without wear and the sea drained. With today's wear the water it uses stays between 0.78 and 0.81 Earth oceans for 600 My. With an exactly constant amount the sea moves by 0.15 km at most, and the land by 1 % of the planet.
- **The amount comes from the wrong place.** It is computed from the start of the run with a flat sea floor of -4 km, and 5 My later the real, deeper floor drops the sea by 0.96 km. `Water` of the descriptor is read by nothing in the tectonics.
- **DONE 2026-12-25 (HER YES).** 0.80000 oceans in every frame of 600 My at order 6. The first drop came from a flat sea floor at the start; it now has the depth of its age. The rule: water = `Water` of the descriptor, constant. `basin`, `volume` and `fixed` go. Our planet then says 0.8 oceans: with 1.0 the sea stands 0.7 to 0.9 km higher and land falls from about 31 to 20 %.
- Changes the next planet only a little (the wear reads the sea level), but not zero.

### Shared history: what we know so far (input for the design; the design with numbers and forks: `planetgen-shared-history.md`)

- **Shape (she agrees "entirely"):** down to about 312 m all levels run on one clock, neighbours swap edges each step, the parent takes the mean of its child. Below that rivers, lakes and ice come from above and stay, and a fine tile shapes only the slopes between them.
- **Evidence:** the anchor made most of the extra lakes (it pushed rock down under silt). Ice handed down over the border fixed the canyon tile (ice 0 -> about half in place, lakes -72 %), and did nothing where ice flows out: only a way back from child to parent helps there. Tiles with two parents never agree (130 to 330 m).
- **Open:** time steps per level, who solves lakes over a set of tiles, the order inside a step, memory for all tiles of a level, where the fixed part starts, what becomes of rebound (it is regional), HEALPix now or later.

## Open threads, all plans together (2026-12-25)

**A. Before the next planet**
| Thread | From | State |
|---|---|---|
| Three defaults: `--cracks` 0.5, `--ice-ground-hollows` 1, `--fine-diffusivity` 0.01 | next plan | wait for her yes. She likes the slow creep and the cracks |
| Merge Neon's climate, then rain, snow and melt into the erosion (C1, C2; units and K are a fork) | roadmap | trial merge clean, all of ours is committed (`d45c84b7`). First step of the clean break |
| **One history for the cascade** (one clock down to about 312 m, fixed rivers, lakes and ice under it) | next plan | she agrees "entirely"; replaces seams, anchor, 4 colour order. Design next |
| Wear of high ground; volcano strength per step (#114); shelf rock at the true wear; a strain marker | next plan | the list for the ONE new planet, with `--arc-v2` and rifts v2 |

**B. Stage 3, not finished**
| Thread | State |
|---|---|
| Real amplification (section "Amplification as a real pass" below) | new, her idea of 2026-12-25 |
| Markers that nothing reads: `peak_extension`, `volc_intensity` (the others are gone since 2026-12-25). New markers: section "Markers that would replace a shortcut" | feed the point above |
| Coast breakup between 25 and 5 km; noise on K and U per level; folds split by level | open since 2026-12-22 |
| Uplift that follows the moving crust | open, Neon |
| Rift volcano dial; rock by warm and cold crust; soil rate by climate and rock; limestone ledges; plants | ideas with her yes or interest, not designed |

**C. Stages 4 to 8** as in the table below. Before the root: lake heights as whole numbers.

**D. Faults and small work**
| Thread | State |
|---|---|
| Canyon that fades from level to level | cause not known; look again after "one history" |
| Half of the extra lakes at `coast` and `base` that stay with `--anchor-rock` | cause not known; may go with "one history" |
| Spikes on the ice; crest ice as thick as trough ice | open |
| **Ice thickness depends on the cell size:** the same flow, but 312 m cells hold about half the ice of 1250 m cells (T29). The old rule, where ice held itself up, had hidden it | found 2026-12-25, open. The flow goes through one cell, not through the width of the valley |
| Swells on plains used seed 41 on every planet | fixed 2026-12-25: seed of the planet |
| `EpsFlood` past its array at -infinity | seen in the code, never in a run |
| Lakes on the CPU: over half of a step at 1280 x 1280 (127 of 240 ms) | with the whole-number heights |
| `FollowFolds4` waits for a new reference set | with the next planet |
| The patch loader still reads the loose files from before `continuum.pcon` (the climate shares it) | step 6 |
| Crust that floats at height 0 is 36 km, open ocean floor -4 km in the shelf measure: numbers of Earth | descriptor leftovers |
| Four copies of Priority-Flood; ridge maze along the grid; relief depends on the time step; peaks too high on the 5 km parent | old, open |
| Rain on slopes, waves and cone shapes still have numbers of Earth; Verse files in the old form; wind and temperature of a patch typed by hand | descriptor leftovers |
| Mantle drive and rifts as their own file (brushes over time) | she likes it, no design |

**E. After that:** PlanetGen into `modules/`, fewer programs between stages, the content compiler, the engine viewer.

## Shapes of the planets, and an editor for the start (her words, 2026-12-25: "they also share many of the same fundamental shapes ... quite rounded ... I really want to wrench around in this stuff, but with immediate feedback")

**With Neon since the evening of 2026-12-25** (mailbox #128: plan, suggested dials, editor). What a test showed (`tools/shapes.py`, `runs/shapes/sheet.png`, one seed, order 6):

- **The start matters.** Other blocks (cratons) with the same seed: only 32 to 62 % of the land lies in the same place after 425 My.
- **The coast of the start has no dial.** All five starts have the same outline: `SeedNoiseContinents` cuts one noise field at the land share. Its scale, warp, detail and coast ramp are constants (`k_Noise*` in `SphereConstants.hpp`), and all continents are equally thick.
- **The run rounds coasts by a quarter** (length over root of the area: 56 at the start, 41 to 42 after 425 My). Stiffer blocks (`--trait-span=4`) keep more (48).
- **Idea, not tested:** blocky coasts on Earth come from breaks along old weak belts with straight steps. Ours break along a mantle flow 260 km wide (`rift-radius-km`).
- **Speed today** (whole program): the start alone 0.7 s, order 5 for 425 My 7.7 s, order 6 21 s.

**Night of 2026-12-25: built by Neon and the author** (#130, #131): the editor `PlanetStartEditor`, all seven dials, more mantle dials, eight presets, six hero planets. Merged into `dev/lodestone` and pushed (`8295548c`, her word).
- **Neon's polar change is right** (`tools/polar_test.py`, eight seeds, order 5, 400 My): land above 55 degrees 13 % before and 28 % after, near the equator 37 % before and 28 % after.
- **Wave overlap, fixed by Opus:** near the end of a run the old mantle wave stayed on under the new one, so the drive was up to twice as strong. Old fault; long fades made it large. Order 6, 445 My: the fix gives 2 to 5 points more land on four heroes (`tools/fade_test.py`). Continuum README, `noise_earth` schedule; `planet_continuum_tests`.
- **Save interval, fixed by Opus** (her question: why not 1 My?): the sea level, basin targets, plate bending and heat rifts were updated only when a frame was saved. Now every 1 My, saved or not (`k_SurfaceUpdateMy`). Test C10: saves every 5 or 25 My give the same bits. A basin fills half of the depth that it has left per 5 My at most.
- **Still depends on the span:** the time step follows the strongest drive of the whole run, so a longer run can have other rounding.
- **Chosen for the erosion (2026-12-26):** Volcanic chains, Rifted plateau, Long coasts, Inland sea, saved in `build/planetgen_captures/chosen`. Thirteen planets at order 8 exist.
- **Terranes** start from the continent blocks since 2026-12-26 (continuum README).
- **Later, her word:** a seed for the mantle alone (same continents, other mantle). Not now. "Maybe might be the one spot adding a temporary flag, honestly."
- **Her idea for the hand-over to the erosion** (#131, point 4): the markers drive an expander that makes active ranges sharper, and old shields and coasts smoother. Belongs to "Amplification as a real pass" below.

## Markers that replace a shortcut (**all four BUILT on 2026-12-25**, her word; `land_my` and `hot_my` have no reader yet)

| Marker | Shortcut today | What we know |
|---|---|---|
| **Uplift of the rock, before wear** (thickening x buoyancy, averaged along the rock) | the patch tool takes the change of the height of a cell (`UpliftMmYr`, `KeepLastingUplift`). That is the rest AFTER the planet's own wear, so a range in balance gets none, and the erosion wears it a second time | order 6 (`tools/idea_uplift.py`): land over 4 km needs 0.015 mm per year to stand against the planet's wear and gets 0.003; 3 to 4 km: 0.012 and 0.004. Half of all land cells get none. Averaged along the rock the rise also predicts the next 10 My a little better (rms error 0.036 against 0.044 km per My, `tools/idea_checks.py`) |
| **Shelf rock in km that was really laid down** (same bits as the two shelf times) | 40 m per My everywhere, at most 3.5 km. The planet lays its worn rock on the margins in another place of the code (`DenudeDepositCS`), and the two do not know each other | not measured |
| **Time above the sea** | the erosion starts all land with the same soil and no old valleys; desert rock comes from the latitude alone | not measured |
| **Time since the crust was last hot** (stretched, or magma came in) | `ElasticThickness` is one number for the planet; an old rift does not sink as it cools | not measured |

No new marker needed: how broken a terrane is comes from stretching or folds (`TerraneStrata.cpp`, `Broken`), and `cold_strain` now holds both and sideways slip too. `volc_intensity` can set the size and the number of the volcanoes.

## Amplification as a real pass (her idea, 2026-12-25: "rebuild amplification as a more "real" pass, using more marker history and refining what we know is missing and needed by our later passes")

**What is missing.** Today's pass (`Amplify.slang`) runs once on the 1.25 km level and changes only the uplift: growing folds and swells on plains. The 5 km parent gets nothing, and the start relief has only waves of 20 km and shorter. So between about 20 and 200 km the ground is as smooth as the planet's cells, water runs straight down to the coast, and many even rivers form side by side. Large basins need old, wide hollows.

**Proposal (Opus, not hers, not decided), all on the coarsest erosion level, all through uplift, rock and start time, never drawn into the height:**
1. **Old structure steers rivers.** Failed rifts and stretched margins (`peak_extension`, read by nothing today) become long troughs with soft fill: on Earth many great rivers follow such troughs. Dead belts (`last_orogeny_my`, `orogeny_count`, `worn_km`) become low, broad highs of hard roots. Thick crust and swells tilt whole regions.
2. **A longer past.** The coarse level starts 50 to 100 My back and runs through the planet's frames, so that rivers are older than the ranges they cut, and basins have time to capture each other. This is the strong one. Hard part: the crust moves under the grid. It needs "one history" and the root first.
3. **Noise only for what is left:** on rock strength and uplift, in the waves that a level is the first to see.

**Test before any build:** point 1 as extra uplift and rock strength on the 5 km parent of `old` and `coast`. Measure: share of the land in the ten largest basins (today 58 and 61 %), spacing of river mouths, and how parallel the valleys are.

## The order in one view

**Order since 2026-12-24: 3, then 5 (the root at about 6 km cells, where the sea only counts the sediment that arrives), then 4 (sea floor), then 6.** Reason: stage 4, "Her idea".

| Stage | What | Who | Needs | Done when | State |
|---|---|---|---|---|---|
| 0 | Baseline: planet run, new patches, reference runs, erosion knobs | author decides, Neon runs, Opus cuts | the author's choice | six sites have a reference set | **done** |
| 1 | Parent level (5 km) drives L0 | Opus | 0 | the L0 border river matches the parent; the sea arm is a river plain | **done 2026-12-22, inherited lakes too (T27, T30)** |
| 2 | Isostatic rebound in the parent | Opus | 1 | rebound returns 85 % of what we erode, in a test and on the map | **done 2026-12-22 (tests T28, T29)** |
| 3 | Breakup and amplification, split by level | Opus, author's eye | 2 | the author likes the map; land mean stays; 0 ledger breaks | terrane filter, moving layers (T31), **one rock stack per terrane (T32)**, **volcanoes by type (T33)** and **growing folds (T34) done**; next: Neon's new markers (needs a new planet run) |
| 4 | Sea floor sediment, one grain size (S3a), **after 5** | Opus | 5 | deltas grow into land; the ledger closes | research ready |
| 5 | Whole planet as the root, on HEALPix, **before 4** | Opus | 1 to 3, rain from C1 | every river ends in a sea or a closed basin | open; its rain (C1) is written |
| 6 | Nested tiles with agreed edges, climate per level | Opus and Neon | 5, C2 | two neighbour tiles agree on their shared edge | open; C2 is written |
| 7 | Two grain sizes, waves, wind | Opus | 6, C2 | sand and mud separate; sand seas form | research ready |
| 8 | On screen: PlanetView tiles, live preview, artist controls | author designs streaming | 6 | she can fly over an eroded planet | open |
| C1, C2 | Climate (Neon's lane, runs beside 0 to 5) | Neon | - | C1: yearly rain in m/yr and temperature on the sphere. C2: monthly, and per tile | **written by Neon, pulled 2026-12-22, not connected; order 7 is enough for now, order 8 does not converge** |

## Stage 0. Baseline (done 2026-12-22)

- **Planet:** `build/planetgen_captures/2026-12-22/cells600_5my_o8_s804129517_base`, frame 85 (425 My), old rifts, connected ocean, metamorphic label. Made on BARKBOX in 664 s. At frame 85 every height is bit for bit the
  height of the old laptop run, so the sites stay valid. Terrane IDs have new numbers. Rifts v2 comes at stage 5; use a rifts v2 patch as a second test area from stage 3 on.
- **Patches:** `parent/base_l0` and `parent/base_p5km` (`tools/cut_base.py <run> 85`). `$env:PG_PATCH` picks the patch for `tools/fast.ps1`.
- **What changed for erosion:** the exposed metamorphic rock covers 26.5 % of the crust (was 5.6 %), so K in the L0 window falls by 16 % on average, in the mountain belts by up to 60 %. The foredeep is a closed basin
  below sea level now, not a sea arm: rivers fill it, and a lake stays in the west.
- **Coast teeth fixed:** the patch took the ocean mask of the planet cell by cell, so the coast had 25 km steps at 45 degrees (`GrowOceanToShore`).
- **Knobs:** ice, frost and anchor constants are options now (erosion README, "Tuning knobs"). With the old shader constants the runs are bit-equal. With uniforms, two cells differ by 1e-6 m after one step (the compiler folds
  constants), and the details drift apart from there.
- **Noise floor, from that pair of runs:** means stay within 2 m, but lake cover at D L2 moved from 12.9 to 19.9 %. One run does not prove a change of that size.
- **Reference runs:** `base_{A,B,C,D,F,G}`: 0 ledger breaks, 0 stuck cells, 0 messages. Sheets `baseline_L0`, `baseline_six`, `baseline_inputs` (.png).
- The runs `base_*` are replaced by `new_*` (stage 1, point 1).

## Stage 1. Parent drives L0

1. **Done 2026-12-22 night: one K for every cell size, and rain that follows the parent** (erosion README, two sections). K 4.5e-6, chosen by the author by eye; look again after the rebound. Runs `new_{A,B,C,D,F,G}` are the
   new reference (`new_L0`, `new_six`, `one_k`, `rim` .png). Suite 26/26. Error of level 1 against level 0: C +102 -> +9 m, A +5, B +2, F +8, G 0, D +3 -> +23 (level 2 there +33).
   - The author asked why K needs a calibration per level. It does not: the factors hid two faults of the river law. The cloud agents' climate note pointed at the rain (C5: right, large mountains counted twice; C6: harmless).
   - The trough's rim (195 m on the planet) was lost in the resampling: `RestoreBasinRims` in the patch tool. The plain in the trough is real now, not luck.
   - Open: D (+23 m). The anchor still compares block means, not rivers. In T22 some sediment leaves a closed basin once its floor has silted up to the rim (6 to 17 %, the old program too). Fine ridge
     texture along the grid on level 0. The headwater law is 24 % too high in steady terrain at large K.
2. **Done 2026-12-22 night: the parent drives L0** (`--parent-dir`, erosion README "A level is its own inputs plus a parent"). A level = its own inputs (folder or upsample) + `ConnectToParent`. Without a parent every file is bit for bit
   the same as before. Test T27, suite 27/27. Map `runs/in_parent.png`, fine levels `runs/par_levels.png`.
   - The trough's river: 0.71 -> 1.97 M km2 (parent 2.06). Rain correlation with the parent 0.52 -> 0.90. Border against the parent: 1,122 -> 341 m rms (5 km blocks; the border cells themselves match). 0 breaks, 0 stuck cells on four levels at A, C, D.
   - **Known limit, closed on the author's word** ("you might be overthinking this"): the 5 km parent wears a high plateau faster than L0, so L0 stands 215 m above it on average. One K is not exact there at any cell size (README).
     The high range in the north of L0 is mostly gone in the connected run, because the border comes down with the parent. Look again after the rebound, which lifts it.
   - Open fork: tie L0's block means to the parent (`--parent-anchor-block=8`)? With it: +7 m, 23 m rms over 40 km. Without: +215 m, 474 m. The parent is the less exact one on high ground, so the pick stays: off.
   - Open: the rock layers of parent and patch have different datums (`strata_model.json` per folder); one shared model takes the gap from 215 to 157 m. Solve it with the terrane layers (stage 3).
   - **Lakes between levels** (the author asked, `runs/lake_levels_ice.png`, tool `tools/lake_levels.py`): the ice was not handed to the next level; fixed, test T29. Ponds on plains do not repeat between
     two runs of one level either (README). For tiles that a viewer zooms into, that is a jump. **Decided by the author: hand the parent's larger lakes down, after the rebound**, as a mask, with a threshold that drops shallow ponds (a 4 m pond is "hardly worth it", many are seasonal). Pick for the threshold: a lake counts when its deepest point is at least 10 m (`tools/pond_cut.py`: D at 312 m goes from 127 to 37 lakes and keeps 99 % of the water; D at 156 m from 136 to 16, 73 %).
     The smaller ones stay in the water routing and get the label "seasonal"; the monthly rain of the climate can decide it later. **Built 2026-12-22 night** (README, "Inherited lakes"): border at the parent's lake level, the rock under the lake follows the parent, 93 % of the lake cells shared. With it: mud levels out under lakes (`--lake-mud`). The sea floor of stage 4 can start from the same routine. C at the 156 m
     level shows one ledger break by rounding in the diffusion (6e-5 of the volume moved).
   - New sites on the new range and a new reference set: `ref_{C,M,P}`, sheet `ref_sheet.png` (stage 2).

## Stage 2. Isostatic rebound

- **Built 2026-12-22** (erosion README, "Isostatic rebound"): `ErosionRebound.*`, stiff plate of 40 km, `--rebound` (0 to 1.1, the author asked for this dial) and `--plate-km`. Suite 29/29, unit tests 15/15. With `--rebound=0` 80 files are bit for bit as before.
  In the parent 0.82 of what we take comes back (the plate loses some at the coast). Airy (each cell alone) runs away: peaks of 34 km.
- **Found: the exported uplift is mostly motion.** U is the height change in a FIXED cell. Where U is over 0.8 mm/yr, the ground went from 0.8 to 6.5 km in the last 5 My and rises 0.5 km in the next 5 My: the range moved there. Our run
  keeps that rate for 7.5 My. Without rebound erosion hid it; with rebound L0 reaches p95 11 km. **Decided by the author: the lasting uplift is the new baseline.** `KeepLastingUplift` in the patch tool takes what the last and the next frame share.
  `parent/base_l0` and `parent/base_p5km` are cut again (only U changed; the old ones: `base_*_moving`). L0 p95 6.2 km, parent 4.6 km. The clean answer is uplift that follows the moving crust, from the planet (Neon, later).
- **K after the rebound: 7e-6 is the default** (the author leans to it by eye; L0 p95 5.1 km). 4.5e-6 gives 6.2 km and stays a choice for planets with low gravity. Sheets `local_k7`, `rebound_dial`, `own_levels` (.png). New sites on the new range (roi x, y): C 0.80 0.34 (north side), M 0.45 0.55 (south side), P 0.62 0.74 (foothills). `tools/local_sheet.py` draws them.

- **Answer to "does the uplift hold it already": no.** The exported U is the height change between two frames, so it is net of the planet's own wear and the rebound of that wear (#94).
  That wear is small: it lowers the parent patch by 34 m on average in 7.5 My. Our erosion lowers it by 1,099 m, and nothing answers that.
- A level rises for its own erosion: its parent's rise, plus the plate's answer to the difference between the two. With the parent's rise alone L0 stood 2,080 m above the parent on high ground.
- Optional, small: add back the planet's own 34 m of wear.

## Stage 3. Breakup and amplification

- **Done 2026-12-22 night: one rock stack per terrane** (patch README, "Rock of a terrane"; T32). The past of each terrane picks its rock and its cover, the layers alone carry the strength, faults come from `peak_damage`, seams are soft and bent.
  L0 high ground 5.6 -> 4.7 km. Left in this stage: fresh against old belts, uplift that follows the crust, noise on K and U, coast breakup, folds split by level.
- **Done 2026-12-22: the layers move with the rock, and the cover has a bottom** (erosion README). 
- **Done 2026-12-22 night: rock bands, faults and cover folds follow the local folds** (patch README, "Fields along the folds"). Found at the coast by her question about the wavy lines (`runs/wavy.png`): one direction per terrane was off by up to 79 degrees.
  Left from that look: andesite counts as deep rock in volcanic terranes, but lava belongs on top (do it with the volcanoes); the parent has a cross-hatch at 45 degrees even with all rock alike; at the coast the planet's own folds meet the shore
  at 38 degrees in the median, so some ridges still end in the sea.
- Neon's new channels are in the program: volcano source, last eruption, crust velocity and divergence, 16-bit terrane IDs. They answer the two "Missing" points below.

- **Terranes first, noise second (Neon's and the author's idea, checked 2026-12-22, `runs/parent_terranes.png`).** A terrane is a piece of crust with one origin. The parent patch has 101 of them on land, the
  L0 window 17. In the mountains they are long strips along the ranges, on the plains blocks of 500 to 1,500 km. So the mask gives variation with a geological reason:
  - Each terrane gets its own rock layers: the rock family picks the kind of stack, a hash of the ID picks thickness, tilt and hardness contrast. Mean K stays 1.
  - The edges are old collision seams: soft rock, so rivers follow them.
  - Noise then has two smaller jobs: bend the edges (they are 25 km stair steps) and vary the rock inside a terrane.
  - `terrane_id.npy` is in the patch now. Missing: erosion knows one layer model per patch (`StrataModelIn[0]`), it needs an array and an index per cell.
  - **Filter: built** (`patch/TerraneWeld.*`, README "Small terranes"; `runs/terrane_weld_fixed.png`). A piece under 10 cells (6,500 km2) joins the neighbour with the longest shared border. Islands stay. Two cells belong to one piece
    also when they touch at a corner or have a gap of one cell. Without that rule a strip one cell wide falls apart (the author saw it). Frame 85: 2,049 pieces -> 661, 0.9 % of the crust changes.
    About half of the small pieces are volcanic rock, against 14 % in the large ones: hot spots and arcs give new crust its own ID. The volcano stays in `volc_km` and `rock_family`; only the ID goes.
    (An earlier note said "not volcanoes". That was wrong: the script had read the rock table in the wrong order.) The filter works on the whole sphere where we READ the planet, before the patch is cut. The
    simulation is not touched: the author wants Neon to work on the climate in peace.
  - **The long strip in the west of the parent** (ID 795): 1,300 km long, all shale, between a granite plain at 1 km and an old metamorphic belt. It is the crushed margin of an old continent. With its own
    layers it should become a long valley with sharp ridges beside it, as at the foot of the Appalachians. A good test place for stage 3.
  - IDs are hashes, so two terranes can share one. The planet has 1,238 IDs at frame 85; the label change leaves 1,023 values. Harmless for rock layers unless the two touch.
- **Done 2026-12-23: folds grow where the crust is squeezed** (`--fold-growth` 0.6, erosion README "Growing folds and plains swells"; T34). `vel_div`, not `edot`, along the folds of the rock layers. It replaced the drawn folds and the rock stripes.
- Noise on K and U per level, only the wavelengths that the level is the first to resolve. Never on the height.
- Split the folds of today's amplification: over 25 km in the parent, the rest one level down.
- **Volcanoes by type (the author's idea; built 2026-12-23, erosion README "Volcanoes", T33).** Left: craters, necks and cinder cones on the finest level, tuyas under ice, new land where lava meets the sea (stage 4), flood basalt that erupts in the run. The plan was:
  | Type | Planet data | Shape | First level that sees it |
  |---|---|---|---|
  | Shield (Hawaii) | hot spot, basalt, thin crust | 50 to 100 km wide, flanks 3 to 10 degrees | parent |
  | Stratovolcano (Rainier) | arc, silica-rich, thick crust | 15 to 30 km wide, steep near the top, 2 to 4 km high | L0 / L1 |
  | Iceland: fissure rows, table mountains | basalt on a rift; the table form where it erupts under ice | rows along the rift, flat tops with steep sides | L1 |
  | Caldera (Yellowstone) | hot spot, silica-rich, thick crust | 20 to 60 km ring with a flat floor, often a lake | L0 |
  | Lava plateau | `lip_km` | flat sheets: strata, not a cone | parent |
  | Cinder cones | rifts, flanks of the types above | 0.5 to 2 km | L2 |
  - A volcano builds height, so it is the one exception to "never on the height". It grows DURING the run: a start time, an end time and a lava rate per site, added as rock in the uplift pass and booked
    in the ledger. Rivers go round it as it grows. Early ones end as worn stumps, late ones stand fresh: hero peaks and old ruins from one rule.
  - Today's F3 picks sites from `volc_growth`, the change of `volc_km` in a FIXED cell. Crust that moves through the cell counts as growth, so sites land where nothing erupts. Use young volcanic ground
    (`resurface_age` and `rock_family`) in its place. In the parent: one field of about 90 cells on the high western range (`runs/volcano_ground.png`), none in the L0 window.
  - Missing: the planet does not say arc or hot spot. The rock family and the crust thickness give a first guess. Ask Neon for a source label after her climate work.
  - The site list (place, type, vent, age, activity) goes to the renderer later: Pretorius et al. 2024, "Volcanic Skies" (brief in docparse-storage), needs a vent place, ash and water content.
  - The terrane filter keeps this information: it changes only the terrane ID, and `--min-terrane-km2=0` gives the raw IDs.
- Coast breakup between 25 km and 6 km: it should also hide the 45 degree coast edges (stair steps of the planet's ocean mask; cause not proven).
- Look at the ridge maze along the grid axes here. Run E, H, I, J again.

### Neon's markers of 2026-12-23 (#107 to #110): where each one goes

They need a new planet run. Without `--arc-v2` the tectonics are the same bit for bit (Neon's check), so one more run of the old planet can give both test places the new fields.

| Field | What we do with it | Stage |
|---|---|---|
| `last_orogeny_my` | **done 2026-12-24** (`--fault-heal-my`). Age of a belt: old faults and seams heal, so their softness fades with age. It replaces my trace back through the frames | 3 |
| `meta_grade` | **done 2026-12-24** (`--basement-grade`, 0.5; needs `worn_km`). The basement rock under the cover: slate, schist, gneiss, granulite, each with its own strength. Erosion decides when it shows. Hornfels rings round plutons and calderas later | 3 |
| `warm_carbonate_my`, `cool_clastic_my` | thickness and kind of the cover per cell, in place of my mean per terrane (`TerranePast`, every second frame). First fix the rounding and the depth limit (below) | 3 |
| `volc_intensity` | how often and how much a volcano erupts, always together with its source and the crust under it | 3 |
| `volc_source` = 3 on land | rift cones: the site planner reads it already, no change | 3 |
| `peak_extension` | failed rifts and stretched margins: tilted blocks and soft, thick fill, so large rivers follow them | 3 (rock), 4 (fill) |
| `volc_source` = 4, still active | flood basalt that erupts during the run | 3, small |
| `--arc-v2` | volcanoes inland; a new planet, so with the planet of stage 5 | 5 |
| storm tracks | with the climate connection | C1 |

**All four points are fixed and merged (#112, commit c177a362).** I repeated the new fixed-point sums over 5,765 steps: exact in the mean, 0.6 My of spread. The planet run is ready: `tools/planet_fields.ps1`, then
`tools/planet_same.py`, then new cuts of the three places. Only on the author's word.

Faults that I found in her code (now history):
- **Half floats lose the shelf time.** One step is 0.104 My at order 8. From 256 My on, half the distance between two half floats is 0.125 My, so the sum stands still. With half of the shelf share it stops at 128, with a quarter
  at 64. Wear of cover at 1 km height never changes a value of 60. Fix: add up every tenth step with ten times the step.
- **The shelf reaches down to -3.5 km.** Half of the flooded crust of our planet lies deeper than 0.6 km, where no carbonate grows. Mine uses -0.6 km.
- An active arc clears the collision count (`Meta` is packed again) but keeps the collision time, so the count stays 0 while both go on, and `last_orogeny_my` says "never". It concerns 2 % of the cells that collide now.
- Slab dip from ocean age is good for variety, but Earth does not show it clearly: several studies find no correlation.

### Straight valleys (done 2026-12-23, afternoon; erosion README "Rivers leave the grid", T35)

- Cause: a new level copied the parent's river path, which has only 8 directions, and the start noise of a patch was too short for a river to follow. The router is fine.
- Fix: `--level-bend` 1 and `--start-relief-m` 20. Share of the river length in ruled pieces, 312 m cells: old 17 -> 6 %, base 10 -> 5 %, coast 6 -> 5 %. At 156 m: 27 -> 10, 12 -> 8, 16 -> 8 %.
- The author wants rivers perhaps even more sinuous. Idea: **meanders and oxbow lakes** (her question). Not in the cell erosion: a channel is narrower than a cell. Follow each large river on flat ground as a line, move the line
  outward in its bends (Howard and Knutson 1984), cut a loop off where the line meets itself, and print channel, old loops and lakes into the finest level. A bend is 10 to 14 channel widths long, so at 156 m cells only rivers wider than
  about 100 m have bends that the grid can show. Needs the sediment plains of stage 4; tiles must agree on the line (stage 6).
- Open: the shore of a large lake follows the parent's cells in steps (base L0, north-east; she is not worried); lakes that a river has filled sit in box-shaped basins; rock layers on a fine level lie 3/8 of a parent cell off the
  ground (`Origin + x dx` against cell centres), harmless so far.

## Stage 4. Sea floor sediment, one grain size (S3a)

**Her idea, 2026-12-24, late: the root (stage 5) before this stage.** "our simplified oceans give us one good thing: they can always be leaves". **Decided, her yes 2026-12-24: 5 (coarse root, the sea only counts), then 4, then 6.** The stages keep their numbers.
- Why: the sea of one patch is too small (`coast` sends up to 5e6 km3, its sea holds 0.83e6). The root has all oceans, so the budget closes without a made-up way out.
- Order inside one window of time: land first (it books the sediment that reaches each shore cell), then the sea. The new shoreline goes back to the land in the next window. No iteration.
- Tiles need no search from sources to sinks: the coarse parent already gives each tile its water and sediment at the border (`edge_inflow_m2`, `edge_sediment_m3yr`), so tiles of one level can run beside each other.
- First version of the root: the sea only counts what arrives, per shore cell. That count is the input of this stage. It also lifts the old objection below ("all sediment of all continents arrives at a coast").
- Closed basins on land are leaves too, until they spill over. The lake solver must own that case.

Research: `2026-12-22-planetgen-marine-sediment.md`. Route the river sediment down the sea floor, fill to a shelf surface that slopes 0.1 m per km, then spread it (diffusion, RKL2 solver).
- **Bug that it needs fixed first:** `OceanBase` only goes down. A delta cell that fills to sea level stays ocean for ever.
- It came before the root in the old order, because in the root all sediment of all continents arrives at a coast. Now the root counts it there first.
- The spread reaches 14 to 46 km. That fits the parent and L0. It is wider than half of an L1 window, so fine levels must get it from their parent.
- Also here: the rock that waves cut goes into the same budget. Today it is deleted.

## Stage 5. The whole planet as root

- **First step (the author agreed, 2026-12-23): lake heights as whole numbers**, 0.01 mm per unit, in the lake solver and the GPU fill together, on the flat patches, before the sphere. No map needs it today; stage 6 does, because two tiles must agree
  exactly on a lake that they share. Design, numbers and what to watch (the border wall is out of range): `planetgen-lake-heights.md`.
- Order 10, 6.4 km cells, 12.6 M cells. About 6 minutes and 2.5 GB are estimates. Measure one pass on one face first.
- Cell metric in every pass that uses a distance; face edges; the 8 corners with 7 neighbours; the lake solver and the flood.
- The FFT rain needs a flat patch, so the root needs C1.
- New baseline here: rifts v2, new sites, new references.

## Stage 6. Nested tiles and climate per level

- Shared edges: 4-color order (pick). Climate contract sent to Neon (#93): the mean of a coarse cell stays, and shared edges agree.
- The climate note found two faults in our rain. The double count (C5) is fixed. The factor per patch (C6) is close to 1 now, but two neighbour tiles can still differ a little at the seam: remove it here.

## Stage 7. Two grain sizes, waves, wind

- S3b: sand and mud, from river to sea. The sand share of each rock also feeds the wind.
- Waves: straighten coasts, shape deltas. No spits or barriers.
- Wind (`2026-12-22-planetgen-wind-aeolian.md`): sand routing, wind over terrain, loess, abrasion in dry basins, a dune map for the renderer. It needs the wind directions of the year (C2) and the
  sand share (S3b), so it cannot come earlier.

## Stage 8. On screen

- `PlanetSurface`: one height function for terrain and ocean (LD9). Erosion tiles in PlanetView (T5). PlanetView must add `dynamic_topo`.
- Live preview (E6), artist controls (`planetgen-art-knobs.md` and the erosion README, "Tuning knobs"), content graph and NoiseGraph as input. The author designs streaming, bindless and the content graph.

## Neon's lane

- Climate: C1 and C2 written on 2026-12-22 (#97): `applications/PlanetGen/climate/`. Next: the author commits it; Opus connects it (base rain, temperature, flood share).
- Beside it: one Priority-Flood in place of four (after stage 1, when mine stops changing); one packed file for a planet run; DEM ladder and process metrics.
- L0 leftovers: thrust direction and stretch direction in the export (they allow one-sided ranges and tilted blocks in stage 3).

## Small work for gaps

**Backlog, warm and cold crust (her yes, 2026-12-24: "exactly the sort of data channel that's been working so well for us"):** slate, gneiss and granulite now start at 10, 20 and 28 km of worn rock everywhere (`k_GradeDepthKm` in `Core.slang`), for crust that warms by 25 to 30 degrees per km.
Let that rate vary by place: depth of a grade = its temperature / rate. For slate (about 300 degrees): 6 to 7 km at 45 degrees per km (arcs, hot spots, stretched crust), 10 km at 30, 15 to 20 km at 15 to 20 (old shields). The numbers are from memory: check them first.
- **Step 1, no new planet:** a rate per cell from channels that we have: `peak_damage` and `peak_extension` (stretching brings heat up), `volc_source` and `last_eruption_my`, age and thickness of the crust. One more field of the patch, sampled smoothly, with a dial (0 = the same rate everywhere).
- **Step 2, a marker:** the rock keeps the greatest heat that it ever had, not the heat of today. That needs a marker of its own ("hottest rate so far"), and `MarkerRecord` has no free bits left after `worn_km`. So first find out with step 1 if one can see it.
- **The planet scales it:** `HeatFlow` is in the descriptor (90 mW/m2 for Earth). A young hot world gets gneiss near the surface, a cold one hardly any.
- The same field could serve hornfels rings round plutons, hot springs, and ores for the renderer.

**Backlog, pack the planet data better (her word, 2026-12-27: "this is getting a little bit absurd"):** the captures filled 1.16 TiB; 316 GiB of raw data went that night (`tools/clean_captures.py`, group A).
Measured on three frames of `runs/frozen/rifted_plateau/o8` (`tools/pack_probe.py`): one order 8 frame is 141 MiB, 36 channels, every one float32, also flags and ids. `rock_family` alone is 30 MiB and packs to 0.6.
- **BUILT 2026-12-28 on her word:** `MappedFile::Create` takes a `StorageIntent`; new archives and checkpoints are compressed by the file system (2.7 times, a run of 22 s took 25 s), `--no-compress-files` turns it off for use at runtime. Old captures: `tools/compress_captures.py`.
- **Step 0, for finished files (measured 2026-12-28):** Windows file compression, `compact /c /exe:XPRESS16K <file>`. Every program reads the file as before, memory maps too. Planet archives 3.2 times smaller (LZX 3.6, but 15 times slower to pack), checkpoints 3.5 (LZX), `.pghp` 3.2, `.npy` 2.4, `.f32` 2.3. A file that a program writes to again loses it. Reads from the file cache are as fast; reads from a cold disk not measured.
- **Step 1, nothing lost:** shuffle the bytes, then zstd per channel and frame: 39 MiB, 3.6 times smaller. A run of 12.7 GB becomes about 3.5 GB.
- **Step 2, chosen precision:** 16 bits per value over the range of the channel: 17 MiB, 8.2 times smaller. The step is range / 65535 (0.3 m for a range of 20 km). Each channel names its own largest error; ids and flags stay exact. The difference from the frame before gives almost nothing more (16.7 MiB).
- **Versions, her idea (2026-12-28), not planned yet:** the content compiler tracks versions, and a step converts data from one version to the next (a recipe that chooses what to change). Then a new marker layout does not make old checkpoints useless.
- **Longer term, her ideas (2026-12-28), for shipped code, as a background task of the content compiler:** (a) key frames plus residuals, each chunk of steps with its own normalized range so that 16 bits are enough; (b) chunks of 64 to 128 steps, delta encoded; (c) once the planets are settled, do not save the whole history, only the window that visuals and design need.
  Notes: with frames 5 My apart the difference from the frame before saves almost nothing (17.2 -> 16.7 MiB), because the crust moves over the cells; differences pay only with close frames, or if they follow the moving crust. A 16-bit integer over the range of a chunk has even steps; `fp16` loses precision at the large end. (c) saves the most: the patch cut already reads one frame.
- **Think first:** the readers map the file and read a channel in place (`ContinuumArchive`, `tools/pcon.py`, inspector, patch cut, climate). Packed frames need an index and a decode step. Bit-for-bit checks need step 1, not step 2.
- **Checkpoints** are large too (433 MB each at order 8); not measured.
- **Fewer files by habit:** keep the last frames and one frame per 25 My of a test run; delete test runs when their numbers and pictures are in HISTORY.

**Backlog, how plates behave on other planets (her word, 2026-12-30):** planets without water but with active plates, episodic lids, runaways, stagnant lids. Today a planet without water has no trenches and no arcs, because a plate sinks only at ground under the sea (HISTORY C-ARC-05). Water also does not change the strength of plates here.

**Backlog, round basins inside old continents (Opus's idea, her yes, 2026-12-28):** the pockmarks of the first sediment fix on Restless (HISTORY C-ROCK-03) were a fault, but she found them interesting. Make a few on purpose: a rare dense intrusion deep under a craton, placed from the seed, so that one or two broad round basins per continent sink slowly and fill.
- Model on Earth: the Michigan Basin; a dense body in the crust is one proposed cause. From memory: check it first.
- What fits already: `Sphere.Mafic` sets the weight of a column, basins fill, the patch cut reads `basin_fill`. Size and depth should follow from the mass of the intrusion and the bending of the plate, not from kilometres.
- Test: the basin stops sinking when its load is balanced. The pockmarks did not.

**Backlog, planet descriptor (her idea, 2026-12-23):** numbers fitted to Earth (distance of an arc from the trench, eruption volumes and spacing, rock strengths) should follow from the kind of planet. Arc distance = plate depth / tan(dip), sent to Neon as #106, behind an option until the
next planet run. That run makes a new planet, so both test places may go. Volcanoes on the shore are not her favourite; the look as a whole is.

**Backlog, seasonal wind and rain (her idea, 2026-12-22):** the erosion rain pass knows one wind. At the coast the wind turns round between January and July. Do the rain pass once per quarter, each with its own wind and its share of the yearly rain, and add the four up.
The climate model writes monthly rain, but winds only for January, July and the year: ask Neon for all months first. It belongs with connecting the climate.

Rest of the SIMD round (`planetgen-simd-audit.md`; each under 1 % of a run). Branches in the lake flood (bound 1.45 times faster). Threads: ask the author first. Relief depends on the time step.

**Backlog, a viewer and editor for planet formation (her idea, 2026-12-25):** "I eventually want us to have a viewer/editor that lets us play with sliders for planet formation, and then we move to the erosion and climate step by "committing" the sim. We also can allow users to edit things widely, but raise warning flags or messages that say "hey, this planet may not be what you intended!""
- What fits already: one planet file for all stages, order 6 as a preview (about 20 s for 425 My), dials that keep their meaning. "Commit" = freeze the run and its planet file, then patches, erosion and climate read it.
- Warn, never refuse: the program can measure land share, mean height, crust lost, land that wore over 40 km deep, solver steps at the limit, and say which dials belong together (wear and Argand).
- Not designed. The engine viewer stays shelved until she opens it.

## Parked on purpose

Glacial cycles. Spits, capes and barriers. Deep-sea aprons (Shobe). A close-up dune simulation (Nilles). Sediment provenance for textures (S4; layout is ready). Glacier rubble into the
sediment flux (S5; today it is not deposited). GPU LOD trees. Several planets.
