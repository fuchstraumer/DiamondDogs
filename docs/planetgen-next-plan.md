# PlanetGen: next plan (2026-12-24, 18:30)

The author set the order. Steps marked **pick** are my proposals, she has not answered them. Nothing here is built.

**Her words (2026-12-24):**
- On constants: "turn to rivers, and any other physics-based pass that has any potentially baked-in constants".
- On `modules`: "putting this system into `modules` as part of the core engine, since it's definitely reached that level of complexity (but also stability and investment, imo)".
- On the pipeline: "pipelining this more directly with fewer intermediary applications in the way, then getting it on to the content compiler as a fork-join pass (as appropriate for each stage). *that* is what we really need to make the viewer worth it - then one can generate, erode, and simulate planets in full in the viewer."
- On the viewer: no work on it until whole-planet erosion and drainage patches build.
- On dials: a dial must keep its meaning when the planet changes ("otherwise we just kinda have a nightmarish editing experience").
- On rifts and the mantle drive: "best described with more abstract descriptor formats, things like images or curve functions".

**Changed by her on 2026-12-24, after 18:30:** no move into `modules/` and no content compiler until Neon is done. In its place: finish the rivers and constants, then the roadmap (the new markers, stage 4 sediment), then perhaps a first test of the erosion quadtree.

**Order decided 2026-12-24, late (her yes): the coarse whole-planet root comes before the sediment on the sea floor.** Roadmap, "The order in one view" and stage 4. Still before both: cover from the shelf times, the rift dial, the other constants.

## Start here (2026-12-24, 22:50)

0. **Built 2026-12-24, 23:20 (not committed): cover per cell**, patch tool `--cover=terrane|net`, default `net` (her yes, 23:50: "It looks awesome") (patch README, "The cover of each cell"). Unit tests 23/23, patch proof 6/6 the same.
   - Runs `runs/cover/`, sheets `runs/cover_<place>.png` (`tools/cover_runs.py`), replay `tools/cover_replay.py`. The markers are net of wear already; the old rule took the wear off twice.
   - **Built 2026-12-24, 23:45: the cover knows its rock** (`cover_fill_m.npy`, `cover_lava_m.npy`, `FillAndLavaShare`, T39). Proofs: patch 6/6, erosion short and -Full the same. `tools/cover_check.py`: 100 % of the cells show the part that their wear has reached.
     Sheets `runs/cover_rock_<place>.png`. **Open:** at `coast` the land shrinks from 53 to 43 % of the window. The lost ground stood about 100 m over the sea (median) and now lies on 3 km of soft cover, so it wears to sea level. Likely cause, no test run yet. At `base` the smooth plain at the foot of the range is a belt of 2.8 km of soft shelf rock that rivers cut low, not a filled trough; the filled basin is behind the range, in the north.
   - In these runs level 0 is the 5 km parent, level 1 the 1.25 km patch, level 2 has 312 m cells.
   - Small: the marker strips shelf rock at 10 m per My at most; the true wear is faster. A fix in `TileSortP2G.slang` acts only with a new planet run.
   - **Cracks:** brief `docs/planetgen-rock-cracks-brief.md` (12 papers + Goehring, Slim, St Clair, Molnar). Carry `Jv`. Hoek-Brown cannot set our cliff angles. Only bedding, lava columns and depth have usable numbers. Ostermeijer 2020 and Huber 1987 are missing. **Molnar 2007 (her find): rock is massive where it missed brittle strain.** That gives the granite case a mechanism (brief, part k).
   - `docparse-storage` was merged with origin (cracks note). Its paper output is not committed: `papers/index.yaml` and 30 folders.
1. **Cracks, tonight.** See "Overnight: cracks" below. After it: the rift dial ("Her idea for a dial").
2. Then the coarse root of the whole planet, then the sea floor.
3. **Small:** a spot with limestone for the ledges of the Rockies (the window of `base` has none); the soil rate from climate and rock (her idea); the plain at `coast` with `--basement-grade=1`; a new baseline for `run_proof.ps1 planet`; `coast` and `old` at `--soil-rate=1` were not run; "warm and cold crust" in the roadmap.
4. **`docs/planetgen-3d-patches-brief.md` is done** (14 of 18 papers). Checked by Opus against the converted text: AMReX has no refluxing equation, 4.74 l_p is the wavelength in one fracture, HyLands uses Hs/Hc as a landslide probability. The other numbers are not checked. The marker files flatten equations: use the PDF.
   - Missing: Debreu 2012 and Seroussi 2012 (dead links). They wait until the 3D patches.
   - The brief corrects Duet's note in seven places (its part g). `docparse-storage` has uncommitted output: `papers/index.yaml` and 14 folders in `papers/output_raw/`.

## Overnight: cracks (her go, 2026-12-25, 00:00: "You can dig into the cracks overnight")

She sleeps. Work alone, take the pick at each fork, write the fork down, and keep every new thing **off by default** until she sees it. Not without her word: a new planet, a sweep, viewer work, the git index, messages to other sessions.

**Idea (Molnar 2007; brief `planetgen-rock-cracks-brief.md`, part k):** rock is cracked where it was strained while it was cold and brittle, in the top 10 to 20 km. It is massive where it missed that: granite that came late, or rock that was deep and soft at the time and rose in quiet times.

1. **Measure first, no code in the tools.** Extend `tools/cover_replay.py` (it carries each land cell back through all frames in under a minute; control 0.96 and 0.97). Per cell, for the rock that is at the surface today: its depth over time (`worn` now minus `worn` then), and the strain (squeeze and stretch,
   `vel_div`, `fold_shortening`, `damage`) summed only while the depth was under about 15 km. Compare with total strain. Draw world and the three places. **Stop here if the map only repeats `damage` or `fold_shortening`:** then it is not worth a channel.
2. **The number to carry:** log10 of `Jv` (joints per metre, summed; densities add). No paper gives a law from strain to `Jv`: this step is ours, say so. Bounds from data: massive granite about 0.1 per metre and less, blocky 1 to 3, crushed rock 25 and more. Bedding gives cover rock its own `Jv` (spacing about 1 to 2 bed thicknesses).
3. **What it feeds, in this order:** K (a share, as `FaultFactor` does), then the steepest angle. Hoek-Brown cannot set the angle. Neely 2019: 5 times the density, 2 to 5 times the wear, slopes of 49 against 57 degrees; one pair of sites, so a bound and not a fit.
4. **Do not count twice:** `K_mult` (damage), old faults and seams (`FaultFactor`), and `--basement-grade` (deep rock is harder) already say parts of this. Write down which of them the new field replaces.
5. **Method as always:** a dial that is 0 = off and keeps every byte, the old formula in its own path, a unit test, a pass test (T40), the proofs, then `base`, `coast`, `old` before and after in the usual style, at 2 or 3 values. One GPU job at a time.
6. In the morning she gets: what the map shows, the pictures, the forks with my pick, my own errors. If it does not work, say so.

If time is left: test the cause at `coast` (one run with the cover thickness of `net` and the strength of the basement).

## Cliffs, tested 2026-12-24, late (her photos: Yosemite, Canadian Rockies). Nothing built, waits for her

`base` at 156 m cells, bed slope of the granite (`tools/cliff_runs.py`, `cliff_view.py`; `runs/cliff_view_0.png`, `cliff_view_1.png`, `cliff_map.png`):

| Run | Median | 99 % under | Over 45 degrees |
|---|---|---|---|
| today | 18 | 45 | 1 % |
| granite and limestone may stand at 70 (`talus_deg` in `strata_model.json`) | 15 | 52 | 2.5 % |
| the same, `--fine-diffusivity=0.0125` in place of 0.25 | 27 | 67 | 19 % |

- **Soil creep flattens the walls, not the limit of the rock.** `ErosionDiffuseCS` moves bare rock as if it were soil, with 0.65 to 1.7 of the full rate.
- Pick: creep only where there is soil (loose sediment, or gentle ground that can make soil), and steeper limits from our own research note (granite 50, limestone 55 or more). Fork for her: where soil starts and stops.
- Not tested: today's limits with little creep. `old` did not change with steep limits (its ground is too gentle); little creep was not run there. The close-up window has no limestone, so the ledges of the Rockies are not tested at all.
- Brief for Duet on 3D patches: `docs/agent-briefs/duet-3d-patches.md`, not sent.

**Built after that: only soil creeps** (`--soil-rate` mm/yr, `--cliff-angles`; both 0 = off; erosion README, T38). **Defaults 1 mm/yr and 1, her choice (22:44).**
- Runs `runs/cliff/<place>_now` and `_soil03` (`tools/soil_runs.py`), pictures `runs/soil_view_0.png`, `soil_l3.png`, `soil_l1.png`. At 156 m `base` has 9 % of its ground over 45 degrees (0.1 % today), the steepest tenth of `old` goes from 10 to 18 degrees. The wide view hardly changes. 0.1 and 0.3 mm/yr give almost the same.
- `coast` shows 28 ledger breaks in creep: rounding. The new rule gains half as much rock as today's, but moves far less soil, and the limit is a share of what moved. The tolerance is not changed.
- To watch: many small, evenly spaced gullies in `base`, one or two cells wide.

- **Soil rate, 0.1 to 3 mm/yr at `base`** (`tools/soil_compare.py`, `runs/soil_high_map.png`, `soil_high_0.png`). She finds 0.3 close to fractal terrain. 0.1, 0.2 and 0.3 are alike (relief at 0.4 km 23 to 25 m, today 10), and the peaks move from run to run. 1: 21 m, with the wide relief of today. 3: 13 m, steepest tenth 28 degrees as today. One run each.
- **Her idea:** the marker layers should vary this from place to place. Candidates: rain and warmth, rock kind, damage and folds (how cracked). Not designed.
- **Duet's first answer on 3D patches (2026-12-24), as she passed it on:** 2D keeps the volume, the patch is held to the volume of each coarse column; two ways only where 3D changes the rate. Names: refluxing and average-down (AMReX, Zhang 2021; GeoClaw, Berger 2011), two-way nesting (Debreu 2012), HyLands (Campforts 2020), stress law for arches (Bruthans 2014). The border goes on plain 2D ground, never across a cliff.
  Store a solid fraction in fixed point, distance field only to draw. Caves need a void term and a way out for dissolved rock in the ledger. The author looks for more papers.

## Next task: basement rock from the metamorphic grade

- **Now** (`patch/TerraneStrata.cpp`): the basement of a terrane has two rocks from the planet's rock families, in bands along the folds. One strength for "metamorphic" (0.55), so slate and gneiss wear alike. One choice for the whole terrane.
- **New:** `meta_grade` per planet cell: 0 none, 1 greenschist (slate, schist), 2 amphibolite (gneiss), 3 granulite. At 425 My 81 % of the land has a grade. `base`: 89 %, median 2, `coast`: 86 %, median 2, `old`: 97 %, all 1. World map: `runs/markers_world.png`.
- **Idea, not decided:** a factor on the strength of the bare basement per cell, as `fault_fresh` does it (one more field of the patch, sampled smoothly from the sphere). Weak at grade 1, strong at 2 and 3. It must act on the basement only, not on the cover, so it cannot go into `K_mult`. `RockStructure` has no free number left.
- **Forks for her:** (1) strength per grade (first guess, to check against the rock table: slate 1.0, gneiss 0.55, granulite 0.35; granite is 0.25); (2) keep the mean strength of a belt as it is, so that heights stay, or let the new rocks move it; (3) names and colours of the rocks for the renderer, now or later.
- Method as before: a dial that is off at 0 and keeps every byte, a unit test, a pass test, the proofs, then `base` before and after in the usual style.

**BUILT 2026-12-24, 21:00 to 21:32. Default of `--basement-grade` 0.5, her choice. Open: the high plain at `coast` with the dial at 1.**
- **Bug found:** `Sphere.Damage` is thickness x damage; the markers and last night's `FaultFreshness` read it as damage (about 35 times too much). Both fixed. New marker `worn_km` (11 bits of `TerraneVolc`), `peak_damage` with 8 bits. Continuum README "What a marker remembers"; patch README has the table of all channels.
- **The planet `2026-12-24/cells600_5my_o8_s804129517_worn`** = the kept one bit for bit (24 of 33 channels; the other 9 are labels from the damage) + `worn_km`. **New cuts come from it.** Made with `C:/SoftwareDev/DiamondDogs-kept` (source a4ec0355 + `tools/marker_patch.py`, outside git; program in `bin/kept_worn`). `run_proof.ps1 planet` now shows `continuum.pcon` and `raw_frames.json` as different, because of the new channel: use `tools/planet_same.py`, or make a new baseline.
- **Terranes break by folds or stretching** (`TerraneFacts::Broken`), only for runs with `worn_km`.
- **Basement rock by depth** (`ErosionRocks.*`, `GradedRockProps` in `Core.slang`, buffer `RockDepth`, T37). In the shader the old formula has its own branch: one shared formula changed the rounding and all old patches.
- Runs: `tools/grade_runs.py`, `runs/grade/`, sheets `runs/grade_base_l1.png`, `runs/grade_coast_l1.png`.
- **Fault:** with the dial at 1, `coast` gets a silted high plain in the north-east corner (median 2577 m, 243 m of silt; 1611 m and 1 m without). Not there at 0.5. Cause not known; the basin leans on the border of the patch, and the parent there is 1188 m.
- Wrong on the way: the wear rebuilt at fixed cells gave `old` 1.8 km; the marker gives 11.8, because the crust moved.

**Not staged since `00c62a72`** (plus tonight: `Markers/Common.slang`, `Markers/TileSortP2G.slang`, `SphereRunner.cpp`, `ErosionGraph.cpp`, `ErosionVolcanoes.*`, new `ErosionRocks.*` and `test_erosion_rocks.cpp`)**:** `applications/PlanetGen` (CMakeLists, continuum README and `SphereScene.cpp`, `descriptor/PlanetConstants.*`, erosion: `ErosionPlanet.*` new, CascadeGpu, Io, Level, Options, Types, README, `erosion_main.cpp`; patch: `PatchIo`, `PatchTransforms`, `PatchTypes`, `TerraneStrata.*`, `patch_main`, README; `scripts/erosion/test_erosion_passes.py`), `assets/shaders/compute` (PlanetContinuum `Bindings`, `Mantle`; PlanetErosion `Bindings`, `Core`, `Glacial`), `tests/unit_tests` (planet_erosion CMakeLists and `test_erosion_planet.cpp` new, `test_planet_patch.cpp`), docs (handbook, roadmap, this file, mailbox).

## Found on 2026-12-24, evening

- **River law, tested with options only** (`tools/river_gravity.py`, `river_gravity_sheet.py`, `runs/river_gravity.png`; the range `base` at 0.47 g). **DONE 2026-12-24, 18:56: she chose K and G both** ("in my view to my human eyes: it also looks the best"). `erosion/ErosionPlanet.*`, README "Rivers and gravity". Proof -Full 324/324, suite 35/35, unit 35/35; the new program equals the old one with the scaled options, 76/76 files. Small world: `runs/small_rivers.png`. Derivation: stress = rho (f/8)^(1/3) (g q S)^(2/3), cut goes as stress^(3/2), width goes as sqrt(Q), so K goes as g^1. Other assumptions give 0.7 (Irwin 2004, second hand) to 1.2 (channel width g^-0.23, Parker 2007). Threshold of motion is not in our law.
  - Pick: K and G both go as g. Coarse bedload capacity (Meyer-Peter and Mueller, far above the threshold) does not depend on g, and our capacity goes as K / G. Pick for time: `LevelSpanYr` uses the scaled K; then streams of L2 against L1 are 1.34 times steeper (Earth 1.36), with the years kept 1.59.
  - Leave the channel head: grains give C as g^1, plant roots and clay give g^-2.
- **The kept planet (`..._markers`) does NOT have the seven new marker fields** (`last_orogeny_my`, `orogeny_count`, `meta_grade`, `warm_carbonate_my`, `cool_clastic_my`, `peak_extension`, `volc_intensity`), and the patch tool reads none of them. `bin/before_gpu_solver/sphere` has them and gives the same planet: order 6, 150 My, 22 of 26 shared channels bit for bit, elevation and terranes included; only rock_family, resurface_age, volc_source and last_eruption_my differ (Neon's better labels). **DONE 2026-12-24, 19:14: `2026-12-24/cells600_5my_o8_s804129517_fields`** (`tools/remake_kept.py`; the old program needs `--cycle-style=cells`). Heights, crust, terranes and velocities equal the kept planet bit for bit in all 121 frames. New cuts must come from this run.
  - Maps: `runs/markers_world.png` (`tools/marker_look.py`). At 425 My 20 % of the land has a mountain building age, 81 % a metamorphic grade, 13 / 24 % warm / cool shelf time.
  - **The place `old` has NO mountain building in the record** (0 % of its cells): its belt is from the start of the run. So belt age cannot soften its faults; an absent age must count as "older than the record".
  - `volc_source` now says "rift" (3) in 97,000 cells that said none, arc, hot spot or LIP. New cuts can get other volcanoes.
  - **Counted (`tools/rift_count.py`):** arcs and hot spots keep the same sites everywhere. The three L0 windows have no new site at all. The 5 km parents get rift sites: `coast` 9 on land and 343 under water (1 km deep), `old` 12 and 73, `base` 2 under water. Whole planet: 529 active rift cells on land, 5,154 under water (before 0 and 183).
  - **Her idea for a dial (2026-12-24), "eventual":** "have rift volcanos select more aggressively based on weights, which could both be input scalars and filters based on local lithology data". Shape (pick): each active rift cell gets a weight = `--rift-volcano-share` x stretch (`peak_extension`) x thin crust x weak rock (`rock_family`, `meta_grade`); a site is kept where a fixed random number of its cell is under the weight. Under water a share of its own, near 0, until the sea floor of stage 4 needs them. It belongs in `PickSites` (`VolcanoSites.cpp`), so no new planet run.
- **Stage 4, size of the problem** (`tools/stage34_size.py`, rough: a river can count in more than one shore cell): `coast` L0 sends up to 5e6 km3 of sediment to the sea in 7.5 My. The whole sea of the patch holds 0.83e6 km3, the shelf to -200 m 1,830 km3. So S3a needs a way out to the deep sea from the start, or the sea turns into land. Fork for her.

- **The stepped lake in the north-east of `base` (she asked, 2026-12-24):** the lake was there before and after `--level-bend` (9.1 and 10.3 % of the corner). `lake_kind` is 2 for ALL cells of a lake whose deepest point passes 10 m; this one is at the limit, and 2/3 of its cells hold under 1 m of water (silted floor). `bend_sheet.py` paints `lake_kind`, so the whole flat floor turned blue. Draw lakes by `lake_depth_m > 1` and the sea by `ocean` (`river_gravity_sheet2.py`). OPEN for her: `lake_kind` could get a value for silted floor, and the next level could get only the wet part.
- `river_gravity.png` had its own colour scale, so its mountains looked low. `river_gravity_2.png` replaces it.

- **Belt age, done 2026-12-24, on by default at 100 My (her yes)** (`--fault-heal-my` of the patch tool; patch README "Old faults heal"; T36, unit test). `fault_fresh.npy` -> the fourth number of `RockStructure`. Earth and all patches the same with it off.
  Sheet `runs/belt_age.png` (`tools/belt_age.py`, `belt_age_sheet.py`; one level, no parent, `--glacial-strength=0`, because a run of one level has glaciers and hides everything). Fault lines against the ground beside them: oldest ground at the coast -91 -> -12 m, fresh ground -269 -> -263 m. The eye sees little.
  Next: basement rock from `meta_grade`, then the cover from the shelf times.

## Step 1. Loose ends of the descriptor, with the rivers and the other baked-in constants

**Method for each constant** (it worked for the Argand number, the ice and the rebound):
1. Find what the number holds: gravity, air, water, temperature, or only a fit to Earth.
2. The option keeps the value at Earth. The planet scales it by a ratio to Earth that is exactly 1 for Earth.
3. Proof: all bytes of Earth stay. Then `small_world.py` and `small_chain.py`, with a picture for her.
4. A choice of law is a fork: show her options side by side first.
5. On the GPU, do not divide by a uniform where a constant was. Send the reciprocal from the host, rounded once.

**Rivers, first. DONE, see above.** She lifted the "do not go back into the river law" rule for this question only.
- `--base-k` (7e-6, m 0.5, n 1) holds gravity. Bed stress is `rho g h S`. With the usual friction law it goes as `g^(2/3) (q S)^(2/3)`, and `n = 1` means erosion goes as stress to the power 3/2, so K goes as g to the power 1. Unit stream power `rho g Q S / W` gives the same. **pick:** K = `--base-k` x (g / g Earth). Check the derivation before the build.
- `LevelSpanYr` takes the length of a run from `BaseK`. Decide if it uses the scaled K (**pick:** yes, so that a level still reaches the same share of its balance, and the time in years changes).
- Channel head (`ChannelHeadCM2`), `--headwater-m`, the deposition number G, bank rules in `Lateral.slang:29-71` (width 0.004 x sqrt(area)): each one needs the same question.

**The other passes, from the audit** (`docs/planetgen-earth-constants*.md`, rows checked only in part):

| Where | Number | Holds | First idea |
|---|---|---|---|
| `Glacial.slang:9` | ice limit 2000 m | gravity | **done 2026-12-24** (`IceMaxM`, 1/g). Proof 324/324, suite 35/35. The small world hardly notices: its thickest ice is 1.9 km |
| `Glacial.slang:10` | abrasion 5e-5 | fit | leave, say so |
| `Orographic.slang:7,9`, options `Hw` 2500 m, `Nm` 0.005 | rain on slopes | air temperature, lapse rate, gravity, year | from the descriptor and the climate |
| `Coastal.slang` | wave band, beach slopes | gravity, wind | fork: waves need the wind of the climate |
| `ErosionVolcanoes.cpp:415` | cone slopes and reach | gravity, lava | height about 1/g: fork |
| `VolcanoSites.cpp:47-84` | spacing, life, volume | fit to Earth | art, already has dials |
| `Mantle.slang:258-300` | hot spot volcanoes stop at 4 to 6 km | gravity | **done 2026-12-24, 1/g ("I like this idea")**. Planet, climate, patch and erosion proofs the same. Small world: highest hot spot 9.5 -> 12.7 km (`tools/magma_test.py`, `runs/magma_heads.png`). The erosion has its own cone shapes (`ErosionVolcanoes.cpp:415`): still Earth |
| `Ocean.slang:329` | sea floor depth by age | mantle heat, g, water | later, with heat flow |
| `Ocean.slang:15,43-84,451` | subduction speeds, slab dip, trench 3.8 km | plate and mantle | later |
| Talus angles | rock | not gravity (to first order) | leave |
| `TileSortP2G.slang`, 36 and 42 km | crust thickness | `MeanThickness` | not connected, on purpose |

**Loose ends, small:**
- **Done, #119:** tell Neon that each run and patch stores the whole planet under `planet`, that `LoadRecordedPlanet` reads it, and that `LoadContinuumFrame` (which her climate uses) now fills `Planet` and `PlanetRadiusKm`.
- Volcano strength per step (#114): Neon has it in her queue, before the next NEW order 8 planet.
- The Verse files in the new form: `tools/verse_descriptors.py` still writes the old one.
- `patch_meta.json` gets wind and temperature from `cut_base.py`, by hand. They must come from the climate (after Neon's overhaul).
- Not started, on purpose: viewer radius (6360 km), a rule for `Regime`, one drawer for `planet.Quantity` in `EditorUi`.
- **Mantle drive and rifts as their own file** (she likes the direction, no design yet): a list of brushes (place, width, strength, curve over time) that the planet file points to. The seed writes the first version. Rifts keep their own timing, and one can be pinned. Missing in the code: a source that moves or changes shape between two keys. `docs/simd-agent.md` section 0 has her older words on brushes and keyframes.

## Step 2. Move PlanetGen into `modules/`

**Facts (2026-12-24):** lines of C++: erosion 15,300, climate 12,100, continuum 10,400, climate_gpu 6,600, patch 6,600, descriptor 1,800, solver 1,200. Climate, patch, descriptor and solver are libraries. The tectonics are only an executable. The erosion is a library for its host math only.

**What stands in the way:**
- `HeadlessBoot` (a test fixture) is inside the erosion, the climate and the tectonics. A module must take the device, the `ResourceContext` and the shader library of the engine.
- Errors go to `std::cerr`. A module returns them.
- Stages talk through files (`.pcon`, `.npy`, JSON), not through memory.
- The namespaces differ: `continuum::sphere`, `planet::erosion`, `planet::patch`, `planet::climate`.
- **Neon works in `climate/`, `climate_gpu/`, `PlanetClimate/` on her branch.** A move under her feet makes a bad merge.

**pick, to talk through with her first:** move in slices, each one with the byte proofs: descriptor and solver, then patch, then erosion, then tectonics; the climate last, after Neon's branch is merged. One module or several is her call (**pick:** one folder `modules/PlanetGen` with one library per stage, as `Ocean` does; check `Ocean` first). The programs stay in `applications/PlanetGen` as thin command lines, because all proofs use them.

## Step 3. Fewer programs in between

Each stage becomes a function: inputs in memory, outputs in memory or in GPU buffers. Files become an option for debug and capture. Order: patch -> erosion first (both run on patches, and the `.npy` round trip is the simplest to remove), then tectonics -> patch, then the climate.

## Step 4. The content compiler, as fork and join

- Two sets of kinds exist: `PatchKinds` and `ClimateKinds`. The descriptor is the recipe input, and the key must come from the converted constants, so that 6371 km and 6371000 m are one planet.
- Natural forks: patches and tiles beside each other, months of the climate, seeds of a sweep. Natural joins: tectonics (one planet), shared edges of tiles, the climate of the whole planet.
- Read first: `docs/content-compiler-agent.md`, `docs/content-compiler-plan.md`, `modules/ContentCompiler/README.md`, `cc::GpuBatch`. The content graph is her design: plan and explain, do not take it over.
- Goal: generate, erode and simulate a whole planet from inside the viewer. The whole-planet erosion (roadmap stages 5 and 6) is part of that.
