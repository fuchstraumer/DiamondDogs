# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
3. `docs/planetgen-roadmap.md` ("Open threads" = the one list of open work), `docs/planetgen-next-plan.md` (details of 24 and 25 December), `applications/PlanetGen/descriptor/README.md`. The mailbox after #123. `git status --short`, `git log --oneline -6` (she commits between turns).
4. When the work needs them: `docs/planetgen-audit-locations.md`, `docs/simd-notes-from-planetgen.md`, `docs/planetgen-sediment-plan.md`.

## 2. Role and rules

- **Role:** Opus and Neon co-own PlanetGen (continuum L0, erosion, amplification). Neon is a Gemini agent on the laptop, an equal.
  Frame costs as work, never as doubt about her. Tell her of changes in her areas through the mailbox.
- **Amplification is non-physical on purpose** (Gaea-style, a function of world position). It keeps the block mean of U.
- **Git:** never touch the index unless she asks; commit, merge or push only when she asks. A local edit that blocks a pull: back up
  that file, `git checkout --` it only, pull, reapply by hand. Never `git apply --3way`, stash, reset. Dirty third_party checkouts stay.
- **Scope:** no Lodestone source edits. BDA, bindless, the content graph and Loom design are hers: plan and explain.
  Other sessions share this checkout: leave their files. Message them only when she asks; the one exception is the mailbox to Neon.
  The Loom and RhiResources agents build in the same tree: check that no other ninja runs before a build.
- **SIMD policy (new, in the style file, "Non-Negotiable"):** new CPU math loops use the wide types of `foundation/include/math`; name the letter of the exception when a loop stays scalar. The large SIMD pass (`docs/simd-audit-2026-12-23.md`) comes later, on her word.
- **Style:** ASD-STE100. No default arguments. Tell her before any lock. Name multi-line lambdas. Explanations go in READMEs.
  Subagents only when she asks. Her containers where they fit: `DenseHashMap`, `SmallVector` (foundation/include/containers).
- **Reporting:** straight, with numbers, my errors included. Look at maps, not only numbers, and send her images. Every answer goes in the
  final message. Stop and ask at modelling forks, with a pick.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. State on 2026-12-25, checkpoint before compaction (start here)

### Newest checkpoint: 2026-12-28, 14:27: order 8 family, rivers 0.25, new balance (read this first)
**14:37: started 14:31, all five groups, log `runs/family/log.txt`.** New tools (in `build/planetgen_captures/tools`): `family_maps.py` (relief and basins), `family_measure.py` (new, old, nudge, seed2), `family_sites.py` (ranges and coasts), `family_chain.py` (climate, cuts, erosion; output `runs/family_erosion`), `cut_tiles.py`, `cut_hold.py`, `cut_pic.py` (prefilter test, first look on `runs/lowbit8` done, repeat on the family).
**START AT ONCE after the reinit (her yes, "run all four", "you can run a wide spread, too"):** in the background,
`py -3.13 C:/Users/fuchs/AppData/Local/Temp/claude/s/348817540584/scratchpad/family/run.py` (backup with the same content: `build/planetgen_captures/bin/family`).
- **Do not build and do not touch the build tree:** other agents work on the engine meanwhile. The package has its own programs (planet, erosion, climate), shader files and worlds. All 24 runs tried at order 4.
- Stages in this order, 24 runs, two at a time, my estimate about 4 hours: `four` (Rifted plateau, Inland sea, Long coasts, Volcanic chains, new balance, a frame every 5 My, checkpoints every 43), `rest` (the other 8 planets), `old` (the four with rivers and the old balance), `nudge` (the four, a hair off, for chance), `seeds` (the four recipes with a new seed). Output `runs/family/<planet>/<new|old|nudge|seed2>`, log `runs/family/log.txt`. It can be started again; it stops under 100 GB free. The GPU is shared: other agents' GPU tests make it slower.
- **New balance:** `--river-wear=0.25 --river-valleys=0.25 --wear=0.25 --argand=0.6`. DEFAULTS ARE NOT CHANGED; they change when she likes the family. Then: remake the planets once, freeze the planet model.
**While it runs (no build needed):**
1. When `four` is done: maps (`tools/roi.py`, `tools/light_nw.py`), old and active high ground, land, basins (`tools/united.py`, `tools/divide.py`), straight valleys (`tools/straight.py`); new against old against nudge. Look at the pictures first. Show her.
2. The erosion on 2 or 3 active ranges and a coast of each planet, with the climate of each planet (`tools/plateau_chain.py` as a pattern; point it at the package's `erosion` and `climate`). Not flat plateau middles: the last cut was dull at 1.25 km. Shortest chain 0.65 My.
3. **Prefilter idea (hers, she agreed):** how many tiles does a large river cross, if tiles are cut along divides instead of squares? Python only, on the order 8 captures. Long runs at high orders must not get longer.
**Still to do in code, after the tree is free:** valleys still turn at right angles and 18 % run straight at order 8 (12 at order 7); dials in the planet file and editor; red beds in dry basins and rain from Neon's climate; the search box of the inspector (offered, no answer yet).
**Git:** she staged the state before the marker bit. Not staged: marker bit (4 shader files, `Checkpoint.cpp`, `SphereRivers.*`, `SphereRunner.cpp`, `SphereConstants.hpp`, `test_rivers.cpp`) and notes. Checks of that state: unit 35, tectonics 20/20, resume bit for bit, rivers off = same bits but `peak_extension`. Not checked: MSVC.
**Drawing trap:** `ba_sheet.shade` wants metres. **Honesty points of the day:** the "fractal noise" was my drawing; the shared readback gave nothing; the marker bit gave a small gain, and her united basins hold in that corner, not planet-wide.

### Before that: 2026-12-28, 12:45: valleys in the planet are built
- **Built on her go, not staged:** `--river-valleys` (HISTORY C-SURF-10, README "Valleys"). Program `bin/valleys`. Tectonics 20/20, planet_continuum_tests 34, rivers off = same bits.
- **14:20: order 8 and the erosion on it are done:** planet valleys become trunk valleys in the erosion (`runs/plateau/sheet_0.png`). **0.25 for both, her word.** The old balance (wear 0.5, Argand 0.45) was set without rivers; at order 6 slope wear 0.25 with Argand 0.6 brings the land back (C-SURF-10, `runs/balance`). Waits for her yes, then order 8, remake the planets once, freeze the planet model. Defaults not changed yet.
- **14:00: low places move with the crust, one marker bit (her idea).** Program `bin/lowbit`, order 7 in `runs/lowbit7`, order 8 coming in `runs/lowbit8` (behind `runs/valleys8c`, low places fixed to the grid). Checkpoints v6. She staged the version before the bit.
- **13:40: rivers wander now** (`SeenSteepness`; she saw straight valleys at order 7). Program `bin/valleys3`, runs `runs/valleys7c`. The order 8 runs in `runs/valleys8` are from BEFORE that change: a preview.
- **Done, order 8, Rifted plateau:** `runs/valleys8/rifted_plateau/{val,off,val_one}`, log `runs/valleys8_log.txt`. Then: `tools/valleys_big.py 8`, `ORDER=8 OUT=runs/valleys8 PLANETS=rifted_plateau`, and the erosion on one range of `off` and `val_one`, short time and today's time.
- **MY ERROR, important:** the pictures "like fractal noise" had shading with the cell size in km. Drawn right (`runs/chain/usual.png`), the erosion makes clean branching valleys and planet valleys stay visible, also at today's speed. So "the erosion wipes them out" was wrong.
- **Shared readback:** built, no gain, taken out (C-SURF-09).

### Before that: 2026-12-28, 11:25: one flood, closed basins, she decides on order 8 (read this first)
**Built, not staged:** steps 1 to 3 of the plan below. HISTORY C-SURF-09 (flood) and C-SURF-08 (closed basins). Off = the same bits (six planets, o6). Tectonics 20/20, planet_continuum_tests 31. No threads added.
- **Speed:** basins + rivers about 100 -> 13 ms per update at order 8, in a bench on real surfaces. Not timed yet in a whole order 8 run.
- **Closed basins keep the altiplano's shape, and do little elsewhere.** After 25 My of wear alone the overflow case is one flat slab; the closed case has two ranges with a floor between. Basin cells never wore, also before (`WearStepCS`): my 0.9 to 1.0 km per My for the altiplano floor was wrong. Altiplano after 25 My of wear alone: 7.32 km open, 7.55 closed. At o6 the effect is inside or near the noise. Small pits do not protect slabs.
- **She likes overflowing basins in concept (after 11:30): water should cut a way out, "broad river valleys heading into massive panoramic ranges", at orders 7 and 8.** Neither rule does that today. A trial outside the program does (HISTORY C-SURF-08, `runs/basins/notch.png`). My pick: build it as a trial, valleys 1 to 3 km, basins overflow. Waits for her yes.
- **Her words, 11:40:** borrow the diagonal neighbours of `geo::ClassifyDrainage` ("let's definitely do that"); stop deferring Neon's climate; careful with scope, and with logic that the erosion already has. No builds until the Loom agent gives the tree back.
- **My proposal, waits for her:** no new field for the depth of the river bed (I take that idea back). Order: shared readback; climate on the new planets, then into dry basins and the rain of the erosion, not into the tectonics loop; diagonal receivers (the flood keeps 4 neighbours, so basins keep their bits); then let the erosion run on the range at 26 N 137 E and see if it cuts the way out itself. Valleys in the planet only if it does not. One flood in PlanetGeo for planet run and PlanetView later.
- **DONE 12:15, on her words "test erosion first":** the erosion cuts the way out of the altiplano in 1 to 2 My (erosion HISTORY E-RANGE-01, picture `runs/wayout/way.png`). I then said that valleys in the planet are not needed; SHE DISAGREED, AND SHE IS RIGHT (12:30): the erosion's texture is dense like noise and does not unite into broad valleys. Test with the full chain: today's erosion wipes out planet valleys, a tenth of its work keeps them, with side valleys (`runs/chain/sweep.png`, E-RANGE-01). **My position now: build slow, coarse valleys in the planet, AND let the erosion do only the last short part of the time.** Waits for her yes. Earlier question: it also takes 2 to 4 km of rock per My there. Her idea: the coarse erosion or the planet could take work from the amplification. Idea to discuss: 5 km erosion of the whole planet, about 50 tiles x 6 s per My (estimate).
- **GPU idle about a third of an order 8 run** in the slow update (HISTORY C-SURF-09). Next: one shared readback.
- **Before the valley idea, also waiting:** order 8 at 0.25, basins closed: Rifted plateau, Inland sea, Long coasts, roots off. Program `bin/basins`.
- Pictures `runs/basins/range.png`, `wall_{1,2,3}.png`; table `runs/basins/table.txt`; tools `basins_measure.py`, `basins_range.py`, `basins_pic.py`, `basins_same.py`, `flood_bench/`.

### Before that: 2026-12-28, 10:58: river wear, closed basins next
**Where we are:** river wear (`--river-wear`, 0 = off, HISTORY C-SURF-08, README "River wear") is built and tested at order 6. It takes old plateaus away; she finds 0.5 and 1 too strong. My pick is 0.25. Off = the same bits as before. Tectonics 20/20, planet_continuum_tests 27. NOT seen at order 8.
**Her words:** "I may dislike the plateaus everywhere, but they are an important part of our geometry." The one to keep: the exported range of the farewell planet (26 N 137 E), two ranges of 8.2 km with a floor at 7.3 km between them, a closed basin (`runs/rivers/range.png`). It looked like one band at order 8 until it was exported.

**THE PLAN, she comes back to it at once after the reinit. Her go for the build is still open: ask, or take it from her restart message.**
1. **One flood for basins and rivers.** `SolveDepressions` (`RaiseWaterLevels`, only rising cells go through the queue) and `SolveRivers` (`RouteToSea`, every cell goes through it) flood the same surface. One flood gives level, receiver and order. Basin results must stay the same bits with rivers off.
2. **Closed basins are their own base level.** Land that drains into a basin without an outlet wears down to the floor of the basin, not to the sea. The outer flanks wear as now. Water does not pass on to the rim.
   - Risk: small pits on a slab protect it too. Check the closed share of the unloved plateaus (Restless 0 to 8 % today, `tools/altiplano.py`) and the old high ground of all six planets.
   - Test: two ranges with a basin between them keep their floor; the same shape with a gap in the rim wears down.
3. **Measure at order 6** (`tools/rivers_o6.py`, `rivers_measure.py`, sheets `rivers_wall4.py`), 0.25 with and without closed basins, each with a nudge for chance. Then **order 8**: Rifted plateau, Inland sea, Long coasts. Sinking roots off.
4. **Then:** the lost land (17 to 24 % -> 13 to 23 % at 0.25 on the drier planets; a little less water is the simplest answer).

**FORKS, with my pick:**
- Which basins stay closed: all of them now (pick), a least depth, or only dry ones when Neon's climate gives aridity.
- Strength: 0.25 (pick). 0.15 per My per km is from memory (Ahnert 1970), so the number is not proof.
- Speed of the slow update: (a) shared flood now (pick); (b) worker thread while the GPU solves, results one update late, needs her OK for threads; (c) GPU, no readbacks for it, a project of its own.

**COST, measured at order 8 (uProf, Profile build, CPU per update of 0.2 My):** rivers 64 ms, basins 33, sea level 11, copies of readbacks 8, connected ocean 6, rifts 4, height 2. A run of 15 My: 27.7 s without rivers, 34.0 with. The profile does not show how long the CPU waits for the GPU at the readbacks: measure that first.
**HER IDEA: make the instructions per core better, perhaps with our SIMD batch types (`foundation/include/math`).** To look into, nothing measured yet:
- A priority queue takes one cell at a time, so SIMD does not help the flood itself. `std::priority_queue` of `pair<double, uint32_t>` is 16 bytes per entry; 5.8 of 16.4 s on the main thread were `_Pop_heap_hole_by_index`. Try: height as an integer and the cell in ONE 64-bit key, a 4-ary heap, or buckets of height (radix heap), so that most pushes and pops do not sort. Changing ties can change receivers: prove the levels are the same.
- SIMD fits the loops round it: seeds, depth and target per cell, area and wear rates, the height field (`ComputeElevationField`, a scalar loop today), the mean of the dynamic topography, the largest speed. `SolveSeaLevelForWaterVolume` is SIMD already.
- Memory: cells are in nested HEALPix order, so neighbours are mostly near. Levels as float instead of double halve the traffic.
- A web search for faster priority floods is allowed (Barnes 2014 and later parallel versions); no paper downloads without her word.

**Also done today (details in the entries below and in HISTORY):** sediment fault fixed (C-ROCK-03), sinking roots do not narrow belts (C-ROCK-02), long order 9 gives no finer detail; Restless is a stress test only; captures compressed in place (`tools/compress_captures.py`, 674 GiB freed, `chosen` checked by SHA-256); new archives and checkpoints compressed through `MappedFile::Create(..., StorageIntent)`, `--no-compress-files` turns it off.
**Git:** the sediment fix and the storage work are committed (`41ecd2d8` and before). She has staged river wear with its tests and new files. Not staged at 10:58: the cost line in HISTORY and this checkpoint. She commits. Not checked by me: MSVC. `ClimateArchive.cpp` (Neon's) got one argument.
**Programs:** `bin/rivers` = the tree of 10:30 (its shader file was added only at 10:59; the runs before that read the same one from the build tree). Runs: `runs/rivers` (order 6), `runs/night_fix` (order 8 with and without roots), `runs/night_fix2` (final sediment fix).

### Before that: 2026-12-28, 07:40: the night
**Fault found and fixed, unstaged:** sediment took the rock under it, so basins on basalt grew into plugs of 146 to 2,319 km (HISTORY C-ROCK-03, test C20, tectonics 20/20 with the first fix). All 14 runs in `runs/night` have this fault (under 0.02 % of the crust). Their raw data is deleted on her word (2026-12-28); pictures, settings and logs stay.
- First fix (average rock, `bin/night_fix`, `runs/night_fix`: four planets x roots on and off x nudge, and `o9_15`): no plugs, but round dents of 0.8 km on the granite highlands of Restless. Second fix (rock under it, at most the mean, `bin/night_fix2`, `runs/night_fix2`): DONE 08:11, no plugs, dents gone (`tools/dents.py`), tectonics 20/20. The source tree has it. Belts on and off were compared with the first fix only.
**Answers:** (1) sinking roots do NOT make belts narrower (`tools/night_belts.py`, `night_belts2.py`): they remove tall lava mountains and make high ground gentler. My hint from order 6 was wrong. (2) Long order 9: no finer detail than the last 15 My (`tools/night_detail.py`), but another history; 230 My shares 64 to 79 % of the land. (3) Volcanoes: lower and gentler with roots.
**Her decision (2026-12-28):** Restless is only a stress test now, not a planet to carry forward: too much plateau (granite, low sea, fast mantle).
**River wear, built 2026-12-28 on her yes (trial, `--river-wear`, 0 = off, HISTORY C-SURF-08):** old plateaus go away at order 6, land and peaks shrink too. Picture `runs/rivers/wall.png`, table `runs/rivers/table.txt`. She finds 1 and 0.5 too strong and wants some plateaus kept. The plateau she wants to keep is the exported range at 26 N 137 E of the farewell planet: a closed basin between two ranges (`runs/rivers/range.png`). My pick now 0.25 plus closed basins as their own base level, not built, waits for her; then order 8. Sheets `runs/rivers/strength_{1,2}.png`. Sinking roots stay off.
**Pictures:** `runs/night_fix/{world_o9,roots_world,volcanoes,restless_dents}.png`, `runs/night/world_long.png`.

### Before that: 2026-12-27, 23:46: rock provinces, two trials, night runs
**Her orders for the night (2026-12-27, 23:44):** run Broken Shield, Restless, Volcanic chains and Rifted plateau at order 8 with both trials on; save checkpoints; then an order 9 series, also from earlier than 430 My, "to see if running O9 long eventually gives us any extra benefits". She stages today's work herself and reviews tomorrow. "You can make some more tweaks overnight if needed and I'll be able to review them independently": keep tweaks small, unstaged, each with a HISTORY card and an undo step.
**Start:** in `build/planetgen_captures`, in the background: `py -3.13 tools/night_runs.py o8 o9_15 o9_100 o9_230`. Tried at order 5 and 6, all 14 runs good. It writes `runs/night/<planet>/{o8,o9_15,o9_100,o9_230}`, skips finished runs, and stops under 60 GB free (297 GB free at 23:44; the set needs about 210 GB).
- o8: from 0, checkpoints every 43 My. o9_15 / o9_100 / o9_230: from 430 / 344 / 215 My; the long one only for Rifted plateau and Broken Shield. Estimate 3 to 4 hours. One order 9 at a time (8 GB).
- Program `bin/night` (a copy of the tree of 23:40, equal to `bin/prov3`). Do not rebuild it: a changed shader or start refuses the checkpoints. New tweaks go to another folder.
- Flags on all: provinces 1, density 1, flow 3, heat 1, deep basalt 1; Volcanic chains at 1.0 oceans.
**Then measure:** (1) does a long order 9 give more than a short one: compare o9_15, o9_100, o9_230 of the SAME planet and the o8 end (widths of ranges, relief in fixed distances of 25, 50, 100 km, area over 2 and 3 km). Coasts may differ by noise alone: a nudge of 2e-6 moves land by up to 5 points at o6. (2) Do volcanoes still look good at o8 with sinking roots. (3) Her idea: heavy deep basalt "tucks" mountain belts in, the counterweight to wide domes that she asked for on 2026-12-17 (Gaea "bias", board entry "Anti-plateau bias"). At o6 with sinking roots, granitic high ground is narrower on 6 of 7 planets (Broken Shield 1,127 -> 754 km, the others by 1 to 8 %) and its relief to the next cell higher on 4 of 7 (Rifted plateau 0.69 -> 0.99 km). One run each, so a hint and not proof. Test it with `--deep-basalt-contrast=0` at order 8.
**Not staged or committed by me.** Pictures for the morning: before / after maps, close views at o9, tall, large text.
**Disk, 23:57:** on her word group A of `tools/clean_captures.py` is deleted (316 GiB of raw fields and checkpoints: copies of the chosen four, `moved/*/{old,new8,new9}`, `blocks_o6`, `blocks_o8`, `shotgun`, `dome_o6`, `ridge`, `o9`). Pictures, settings and programs stay, so a run can be made again. Group B (147 GiB, cannot be made again) waits for her. Night runs started 23:57, log `runs/night_log.txt`; controls: `tools/night_controls.py`.

### Before that: 2026-12-27, evening: all committed, new branch names, volcanic blocks next
**Branches:** `workstream0` = this desktop, `workstream1` = the laptop (Neon). They replace `dev/lodestone` and `dev/gpu-solver`; older notes keep the old names. `origin/master` has all PlanetGen work so far (PR 21). The LOCAL `master` can be old: look at `origin/master`.
**Committed, nothing of ours is open:** red beds in whole dry basins, the river law (steepness power 2, K 4e-6), the lower crust that freezes (checkpoints v4), the merge of gpu-solver (`4851dcb3`), and the comment pointers (`95f9a5ad`).
**Checks after the merge (clang-cl, Release):** erosion 47/47, tectonics 16/16, patch 29, continuum 23, planet_erosion_tests 39, climate 43, editor_ui 25, foundation 401, all exit 0. Not checked by me: MSVC, WebGPU, and the second merge of 17:44 as a whole.
- `rhi_system_tests` fails in RELEASE only, `SmallBarrierBatchesAllocateNothing`: its own probe (`new`, then `delete`) counts 0. Debug passes. Not from the merge; not fixed.
**The READMEs changed shape:** README = the present state, short. `HISTORY.md` beside it = sweeps, dead ends and bugs, one entry with an ID plus one row in its Quick Index (C-, E-, P-). New work goes in both. Prose in ASD-STE100 lite (CLAUDE.md). The lower crust is in the continuum README, "Thin-Viscous-Sheet Rheology and Basal Drag", and in HISTORY C-RHEO-05.

**The new planets:** `runs/frozen/<planet>/o8` (from 0) and `o9` (from 430 My). She loves them ("fantastic work", one family with 804129517, but no siblings). She has not yet said that they replace the old four.
**DO NEXT, her order (2026-12-27, 19:55: go straight into it after the compaction):** the steep table-like blocks of Volcanic chains (old volcanic piles, 5 km high, flat, 17 % of the ground over 3 km falls over 3 km in 55 km; `tools/rims.py`). My guess, not tested: the hot lower crust spreads the pile flat, then freezes with a steep front; its flow stops at a hard edge (`ChannelRecvLoKm`, cube of the hot layer). She likes that the islands exist at all: do not lose them.
- Measured so far: crust 60 to 61 km thick and even, about 30 km of it volcanic, cold now (H about 0.09), worn only 0.1 to 0.8 km; blocks about 250 km wide, walls of 4 km within 60 km. Before the freezing crust the steep share was 5 %. The run has `--hotspot-scale=3.2`, 22 hotspots, 28 terranes.
- Start: the age and H of the piles over time (o8 has checkpoints every 43 My), then order 6 tests of one cause at a time (receiver edge, flow off, deposit shape, hotspot scale), against `runs/dome_o6/volcanic_chains_freezing`. Even thickness may also come from the taper of the deposit (`Mantle.slang`, arcs stop at 78 km), so do not test only my guess.
- Picture and proposal to her BEFORE a change of the planet model.
**MEASURED 2026-12-27, 20:10: the blocks are NOT old and the freezing crust is not the root.** (corrects the two points above; picture `runs/blocks_o6/blocks.png`)
- Cause: `MantleDepositCS` gives far more lava than fits. At `--hotspot-scale=3.2` one hotspot would stack about 400 km of lava (`tools/pile_model.py`); the height limit (4 to 6 km) cuts it to one level over the whole footprint, and the footprint ends within 50 km. Flat top = the limit, wall = the footprint edge.
- Order 8: 97 to 100 % of the ground over 3 km is volcanic crust, from 40 My on. Falls over 3 km in 55 km: 31 % while erupting, 3 % after 20 to 40 My (`tools/block_walls.py`, `wall_edge.py`).
- Order 6, steep high ground in M km2 (`tools/blocks_o6.py`, `blocks_o6b.py`, `blocks_measure.py`): today 2.1, flow never cools 1.1, no flow 2.2, softer receiver edge 1.7, no bending 1.6, hotspots 1.0 0.6, cone rule 0.8, cone and hotspots 1.8 0.5. Small land masses 48 -> 51 to 55.
- Proposal, waits for her: cone rule, the limit falls with the footprint (`freeboard*g + 5*(1 - footprint)` in the smoothstep). Test shader only in `runs/blocks_o6_src/cone`, program `bin/blocks_cone`; the source is unchanged. Not seen at order 8.
**Cone rule at order 8 (her yes, 20:16), 387 My to 445, `runs/blocks_o8/cone`, picture `cone.png`, tools `cone_o8.py`, `cone_sheet.py`:** steep high ground 0.93 -> 0.26 M km2, over 3 km 5.3 -> 2.0, level 40 -> 27 %, islands 90 -> 96. HALF a cure: smaller blocks, and the two at sea still have flat tops. Guess, not tested: all new lava counts as hot, so the crust flow levels the pile.
- Her wishes: height limit from gravity, no kilometres; split the hotspot dial into magnitude and frequency. Today `--hotspot-scale` is volume only; the pulse period is fixed (22 to 32 My, on for 42 %). Proposed: limit = strength / (density x g), 110 to 165 MPa for today's 4 to 6 km, times the footprint; volume per pulse and pulses per time as two dials, today = 3.2 and 1. Waits for her yes.
**BUILT on her yes (2026-12-27 evening, not committed):** lava limit from rock strength (110 MPa) and gravity, times the footprint; `--hotspot-frequency` beside `--hotspot-scale` (descriptor, start editor). HISTORY C-MANTLE-08. Tectonics 17/17 (C17 new), continuum 24, descriptor 19, patch 29, erosion 39, climate 43.
- Whole order 8 runs: `runs/blocks_o8/whole_new`, `whole_rare` (frequency 0.5), and `whole_cold_lava*` (limit case, not physical). Picture `whole.png`.
- Flat tops at sea = the lower-crust flow treats basalt like continental crust. Private test shaders `runs/blocks_o6_src/basalt30`, `basalt1000`: level 26 -> 9 and 7 %. NOT built. A real version needs a field for basaltic crust (arcs and hotspots share `Volc`; `Lip` is rebuilt from the markers).
- Her idea, open: rock provinces from the seed that the PHYSICS reads (as in the pixel plate days). Today the solver reads thickness, trait (stiffness), damage and heat; one density, one flow viscosity; rock families are a record only.
**ROCK PROVINCES, built 2026-12-27 night on her words "nothing is fixed, throw stuff at the wall" (not committed):** `Sphere.Mafic`, three dials, C18, checkpoints v5 (OLD CHECKPOINTS DO NOT LOAD). README "Rock Provinces", HISTORY C-MANTLE-09. Tectonics 18/18 in two parts.
- Shotgun `runs/shotgun/<planet>/<setting>`; tools `shotgun.py`, `shotgun_measure.py`, `shotgun_wall.py`; picture `wall_a.png`. Best show pieces: Broken Shield 2601, Restless 2601, Old Quiet 2602. Program `bin/prov`.
- She likes basalt 1000 times stiffer than today's crust; that is `--rock-flow-contrast=4.5`. The default 3 is the whole span of the lab laws (basalt 100 times stiffer than average crust).
- Not done: dials in the planet file and the start editor; order 8; erosion does not read `mafic` yet. Ideas next: radioactive heat per province, eclogite (deep basalt gets heavy and sinks), wear by rock kind, metamorphic grade as strength.
**TWO TRIALS on her words "try a few more ideas first, log these in HISTORY so we can undo them" (2026-12-27 night, not committed, both 0 = off by default):** `--rock-heat-contrast` (C-ROCK-01) and `--deep-basalt-contrast` (C-ROCK-02). Tectonics 19/19 (C19 new). Pictures `runs/shotgun/wall_heat_roots.png`; tools `shotgun.py` (SET=2, BIN=prov3), `shotgun2_measure.py`, `shotgun_wall2.py`, `vc_land.py`.
- She finds Volcanic chains with provinces a bit sparse, but likes the variety. Less water (1.0 oceans) is my pick; her planet settings are unchanged.
- Order 6 only. Waits for her: which of the two stay on.
**Then:** her yes for the four, new places for the erosion on them (the 16 old places are at old coordinates), Neon's climate on them, erosion runs.
**Later:** radioactive heat as a dial of the descriptor (her idea); belts close slowly (3 to 5 mm/yr); ice wears over 1 km per My; the lake in the south-west of the shore runs; refit of the planet's wear factor.
**Diagonal steps (her question).** Yes, they follow the HEALPix cells, whose axes stand at 40 and 140 degrees near the equator (`tools/diag_mask.py`, `stairs.py`, pictures `runs/frozen/diag_RP.png`, `diag_LC.png`).
- Most of it was MY DRAWING: straight lines between cell centres. Pattern in the drawing 1.2 to 1.3 m (median), in the ground that erosion gets 0.04 to 0.11 m, because the patch cut smooths by half a cell. For drawings use the patch cut, or smooth by half a cell.
- Steps of order 8 are gone 5 My after the split (stair share 0.00).
- LEFT, real: a slope that falls within one cell (3 to 5 % of the slopes over 300 m in 4 cells), above all the edges of filled basins. There the cut still shows a weak staircase of 20 to 30 km. The mask looks for the pattern of the lattice and hardly sees this one.
- After 1 and 3 My of erosion no sutures: the pattern is as strong as in the control turned by 22.5 degrees (median 80 against 84 m, 106 against 101). These two runs had the default climate (15 C), and the 99th percentile on Long coasts is higher than its control (306 against 223, 335 against 287 m); not explained.
- Possible cure if it ever shows: a softer edge for basin fill in the planet (share of a cell under the spill level, clocks plan).

### Before that: 2026-12-26, 23:50: red beds in dry basins built, first erosion runs proposed
**Built, not staged:** basin fill in the desert belt takes the layers of its terrane's red bed stack (`DesertBelt`, `FillStackId`, `fill_stack_id.npy`; erosion `FillIndex`, `SurfaceModel`, rock layers 33 and up; patch and erosion READMEs).
- (a) DECIDED: the fill has its own rock, the layers under it keep theirs. Renaming the cell was wrong: 0.7 to 3.5 km of shelf rock lies under dry fill in the median. (b) needs no rule now: lava under the fill stays lava. (c) today's belt is right for 80 to 92 % of the top 100 m (`tools/dry_fill.py`).
- Checks: erosion suite 46/46 (T47 new, fails with the old program), patch 28, continuum 23, planet_erosion_tests 39, foundation exit 0. An old cut (R1 parent, 100 steps) keeps its bits, 21 files.
- 16 places, parents, share of land: red beds 0.1 -> 4.1 %, plain fill 9.2 -> 5.2 (`tools/red_kinds.py`, picture `runs/moved/red_beds.png`). All 32 cuts in `runs/moved/cuts` are new.
**DONE, her yes: whole basins** (`DryBasins`): dry when most of the fill lies in the belt. 0 of 68 large basins are cut now (7 before); red beds 2.7 % of the land of the 16 parents. Patch tests 29.
**WHY S4 WORE SO FAST (1,731 m in 1 My):** two causes.
1. MY ERROR, fixed: `kinds_compare.py` cut without Neon's climate, so 15 C at the sea and ice on 74 % of the land at 34 N. It now writes wind and temperature as `place_cuts.py` did (climate_2026_12_26/chosen). S4 with 23.6 C: 812 m. All 32 cuts are new.
2. ANSWERED 2026-12-27, see "River law" below: the planet and the erosion disagree. Rivers with K 1.4e-5 take 119 to 699 m per My off ice-free land at all 16 places (`tools/fast_16.py`), the planet itself 3 to 40. The planet's wear law sees only height steps between 25 km cells, so a smooth high plateau hardly wears (S4: step 35 m, law 30 m per My at --wear=1, 15 at 0.5). Rivers cut valleys into it that the planet cannot see
   (`tools/law_check.py`: on the ground that the erosion made, the law gives 89 to 217, and the erosion wears 7.9 times faster in the first My, 2.3 times after 4 My). A tenth of K gives 103 m per My at S4. The river law has slope power 1; a power above 1 or a threshold would spare flat plateaus and still cut steep ranges. The river law is closed unless she opens it.
**RIVER LAW, built 2026-12-27 on her words "tweak K and the steepness power as you need to":** steepness power `--stream-n` 2 with K 4e-6 (erosion README, "The steepness power"). Suite 47/47 (T48 new), planet_erosion_tests 39, n = 1 keeps its bits. Maps `runs/redbeds/law_maps.png`, `shore_law.png`; tools `steep_sweep.py`, `steep_range.py`, `law_factor.py`, `wall_n.py`.
Still open: (a) the planets keep high, smooth plateaus whose steep edges wear 200 to 300 m per My in the erosion; that is the planet's side (denudation, uplift; she says uplift is not right yet). (b) Under ice the land loses over 1 km per My (S1: 3.9 km in 3 My, 98 % ice, land at 4.7 km); the ice waits for the climate. (c) refit the planet's wear factor with 1.25 km cells.
**WHY RANGES ARE DOMES, measured 2026-12-27** (`tools/range_shape.py`, `dome_history.py`, `dome_o6.py`; picture `runs/dome_o6/dome.png`). Order 9: squeezed zones are narrow (90 to 180 km), but ground over 3 km is 600 to 1,900 km wide, with 0.2 to 0.5 km of relief within 100 km, and 0 to 17 % of it is squeezed now.
1. **Flow of the lower crust** (`ChannelFluxCS`) is the main cause: 3,650 km2 per My wherever the crust is over 50 km, hot or cold, new or old. In 100 My that spreads crust over about 1,200 km. Order 6 runs without it: high ground 1,864 -> 888 km (Long coasts) and 1,563 -> 565 km (Rifted plateau) wide, relief within 200 km 0.74 -> 1.48 and 0.56 -> 1.51 km.
2. **Old thick crust stays high.** It has been over 45 km thick for 105 to 170 My (Volcanic chains 35), and lost only 1 to 4.4 km of rock. A smooth top hardly wears.
3. **CORRECTED 2026-12-27: squeezing is 2 to 4 times slow at most, not 10 to 100.** `rock_uplift` is only the lift of the surface by thicker crust (15 % of the thickening). Field rates of 1 to 10 mm per year are rock uplift or exhumation, which in balance is the whole thickening. Like for like (`tools/rates_like.py`, order 9; Volcanic chains is far slower than the other three):
   | | Our three livelier planets | Earth |
   |---|---|---|
   | Thickening = rock uplift in balance, 99 / 99.9 / 99.99 % of the crust | 0.5 to 0.7 / 1.4 to 1.9 / 2.2 to 3.2 mm/yr | Himalaya 4 to 5, Taiwan 3 to 6, Southern Alps 6 to 10, SE Tibet 0.25 to 1.9 |
   | Squeeze rate, 99.9 / 99.99 % | 29 to 51 / 59 to 114 e-9 per yr | Himalaya 90 to 120, peak 170 (GPS, holds elastic strain); inside Tibet 10 to 18 |
   | Closing speed of a belt, median / 90th / highest | 4 to 5 / 7 to 10 / 17 to 29 mm/yr | Andes under 15 (geology), Himalaya 15 to 20, Tien Shan 13 to 20 |
   | Surface uplift, 99 / 99.9 % | 0.07 to 0.10 / 0.21 to 0.28 mm/yr | Altiplano 0.25 to 0.3 (disputed) |
   Wear: river basins 54 (median) and 218 (mean) m per My, bare outcrops 5.4 (Portenga and Bierman 2011); West African shield 2 to 20. Venus: 1e-18 to 1e-17 per s = 0.03 to 0.3 e-9 per yr (Grimm 1994). Highest mountain goes as 1 / g (Weisskopf type limit). Plate speed against planet mass: the papers disagree. Numbers from search summaries, papers not read.
**HER IDEA for later (2026-12-27): radioactive heat as a dial of the planet descriptor.** It keeps thick crust warm for longer, so plateaus live longer. It belongs beside `Body.HeatFlow` and `Body.Age` (a young planet has more of it); settle first how it relates to `HeatFlow`, so that two dials do not say the same thing. Not built.
**BUILT on her yes, 2026-12-27: the lower crust freezes as it cools** (continuum README, "The lower crust flows while it is hot"). Tectonics 16/16, continuum 23. The four planets are remade from 0 into `runs/frozen/<planet>/o8` and `o9` (`tools/frozen_planets.py`, program `bin/heat`, checkpoints v4).
**DONE 01:38, all eight runs clean.** Order 9, before (`moved/again9`) -> now; pictures `runs/frozen/sheet_1.png`, `sheet_2.png`, `inland_zoom.png` (`tools/frozen_sheet.py`):
| | Width over 2 km | Relief within 100 km of ground over 2 km | Mean land | Land |
|---|---|---|---|---|
| Rifted plateau | 1,919 -> 408 km | 0.22 -> 0.78 km | 1.17 -> 0.98 km | 30 -> 30 % |
| Long coasts | 1,530 -> 748 | 0.33 -> 1.42 | 1.45 -> 1.21 | 28 -> 26 % |
| Inland sea | 2,276 -> 765 | 0.21 -> 0.70 | 1.67 -> 1.29 | 39 -> 35 % |
| Volcanic chains | 792 -> 252 | 0.52 -> 2.91 | 1.13 -> 1.02 | 19 -> 14 % |
Plateaus still exist (Inland sea). Ridges are not made by the grid: spacing of the relief 356 to 460 km at order 6, 292 to 342 at order 8, 223 to 302 at order 9 (`tools/ridge_scale.py`; order 9 started from order 8). Squeezing did not get faster: thickening 99.9 % 0.2 to 1.6 mm/yr.
**She asked: concave ranges, noise? (2026-12-27)** Tools `light_nw.py`, `profiles.py`, `rims.py`; pictures `runs/frozen/light_nw.png`, `profiles_a.png`, `profiles_b.png`.
- THE LIGHT WAS WRONG: all planet sheets (also `hero_sheet.py`, from the start) were lit from the south-east, the erosion maps from the north-west. Light from below turns ridges into valleys for the eye. `hero_sheet.py` is fixed. `frozen_sheet.py` and `dome_sheet.py` also drew slopes too strong: use `light_nw.py`.
- REAL: some tops sag by 0.2 to 0.5 km with a rim. The crust under them is even; the rim and the moat outside are the bending of the plate (`flexure_offset`, `--flexure-gain` 1.25 makes it a quarter stronger than the physics).
- Flat floors in the high ground are filled basins. The dotted steps on their edges: see "Diagonal steps" below (NOT cells of order 8, as I first said).
- Noise at order 8, over 2 km, knobs per M km2: 804129517 3.1; now 0.6 to 1.4, Volcanic chains 4.2.
- WATCH: Volcanic chains has old volcanic piles (79 % of the crust under its ground over 3 km) that stand as tables. 17 % of that ground falls over 3 km within 55 km (804129517: 8 %, the other three 1 to 2 %).
**NEXT, she decides:** are these the new four? Then new places for the erosion (the 16 old ones are at old coordinates), and the climate from Neon on the new planets.
**RIPPLED SHORE, done** (`runs/fresh/shore8`, `shore9`, cuts `cut8`, `cut9` at 1 S 160.5 E, `tools/shore_cut.py`, picture `runs/fresh/shore_sheet.png`; patch alone, no parent; climate borrowed from R1). Ripples of 20 to 120 km: 131 m rms at order 8, 162 at order 9, alike 0.94. They steer the rivers: order 9 gets two or three rivers where order 8 gets one. After 2 My with K 1.4e-5 (wear 605 and 726 m) little of the start is left (0.06 and 0.26), with a tenth of K 0.86 and 0.87.
Not checked: the large lake in the south-west corner of all four 2 My runs; perhaps the border of a patch without its parent.

### Before that: 2026-12-26, 19:40: rock layers at each place, one frame is enough, red beds next
**She commits this round herself** (after d7f194be). Check `git log` and `git status` first. Two rounds are in the tree: the split to order 9 and the 0.2 My rule (staged 17:31), and the rock layers (not staged by me).
**Built 18:45 to 19:30, on her words "no reason not to do it now":**
- The patch cut reads ONE frame, no longer every second frame back to 0. The kind of shelf rock (limestone, shale, red beds) comes from the markers `warm_carbonate_km` and `cool_clastic_km` at each place (`CoverKinds`, `WithKind`, `StackId` = 8 x terrane + kind, `stack_id.npy`, key `stacks` in `strata_model.json`). The erosion reads `stack_id.npy`, so OLD CUTS (`runs/places/cuts`) no longer load in the erosion.
- The run counts desert time per terrane (`planet::patch::DesertClock`, channel `desert_my`, state `Host.DesertMy` and `Host.DesertUntil`, checkpoint version 3). A planet without `desert_my` is refused by the cut (the four in `chosen` too: use the moved ones).
- Checks: tectonics 14/14 (C14 new), patch 26, erosion T31 T32 T33 T36 T37 T39 T40, quick check. At 19:40 also continuum 23, editor 25, climate 43. NOT run since: the full erosion suite, foundation.
**The four moved planets, for erosion:** `runs/moved/<planet>/again8` (from 387 My) and `again9` (order 9 from 430 My): the crust of new8 and new9, plus `desert_my`. DONE for all four at 19:41, all fields the same bit for bit as new8 and new9, so new8 and new9 can go. `start_0387my.ckpt` = the v3 checkpoint to start from; v2 checkpoints (`old`, `runs/o9`, `runs/fresh`) need `tools/ckpt_v3.py` first.
**DO NEXT 1, her yes (19:36): red beds in dry basins.** With the kind at each place, red beds fell from 8 to 0 % of the layered land (four parents of Rifted plateau): the desert laid down 63 m (median) and 1.9 km wore off since. Limestone 66 -> 59, shale 21 -> 36, volcanic 5.
   Real red beds form in sinking basins in dry climates. The erosion has ONE plain rock for all basin fill (`FillRockProps`, K 1.2; erosion README, "The cover knows its rock").
   My plan, not built: where a cell lies in the desert belt (15 to 35 degrees, as `DesertClock`) and has fill, its fill becomes red beds. Smallest way: the cut gives such a cell the kind RedBeds and hands its fill over as layers, not as `cover_fill_m`. No change in the erosion. Think first: (a) what lies under the fill (shelf rock) would be called red beds too, (b) lava country keeps its own kind today, (c) the latitude is that of today, not of the time when the fill was laid down; an honest test is how far basins drift in 100 My. Little land has it: 0 to 5 % of these four regions has over 100 m of fill. If (a) matters, the erosion needs a second fill rock. When Neon's climate is ready, its aridity replaces the belt.
   Tests first: a dry and a wet basin side by side, sums of the cover the same. Then `tools/kinds_compare.py` for all 16 places (it cuts from `again9` into `runs/moved/cuts`; only R1 to R4 were cut so far), picture `runs/moved/kinds.png`, tall.
**DO NEXT 2:** the erosion reference runs. She still chooses among the 16 places (my pick V1, R2, L3, S1), and the rippled shore at 0 N 161 E of `runs/fresh/whole8` is a good first test of order 8 against order 9 (that planet has no `desert_my` yet).
**Her thoughts of the evening:** the ripples on torn shores are "a major victory": detail that amplification had to add before. No planet stays on old physics. The content compiler (`cc`) should not shape this code yet.
**Later, noted:** cost of the 0.2 My update on the CPU (62 -> 91 s for 58 My at order 8); solver memory at order 9; copies of markers in `TileSortP2G.slang` keep a wrong axis where the frame jumps; she may want `runs/moved/*/old`, `new8`, `new9` (102 GB) tidied when the again-runs are accepted.

### Before that: 2026-12-26, 17:00: order 8 checks done, ridges answered, order 9 works
**Staged on her word; she commits.** New: `sphere/CellSplit.*`, `sphere/MarkerSplit.*`, `sphere/SphereRefine.*`, `test_cell_split.cpp`, `test_marker_split.cpp`, test C13. Changed: `Checkpoint.*` (version 2: `TerraneSeed` and `Host.StartVolume` are state), `SphereCheckpoint.*`, `SphereRunner.cpp`, `SphereScene.*` (`BuildSceneOfRun`), `sphere_main.cpp`, both CMake files, continuum README ("A new order during a run").
**1. Order 8 checks: both pass.** Race: with the fix, both slot orders give the same 3060 field-frames; against the chosen file only single cells of marker averages differ, last digit. Checkpoint: stop at 252 My and go on = the whole run, 34 fields x 90 frames.
**2. Ridges on the torn coast: the basin FILL makes them** (`tools/ridge_runs.py`, `ridge_knobs.py`, `ridge_three.py`, picture `runs/ridge/ridges.png`). Rifted plateau from 390 My: with fill 30 lone knobs and pits at 445 My on that coast, without 7. Third run: no fill, but basin cells still protected from wear: 5. So the missing wear in basins is NOT the cause, the deposit is.
   Slip: the old measure (cell minus a quadratic surface) also counts the shoulder of the coast, a real shape 1 to 2 cells wide. It said that the tear makes the bumps. The picture showed the opposite. Count knobs, and look at the picture before you say it.
   **Cause, tested:** the basin map is up to 1 My old, and the crust moves under it. A new map every 3 / 1 / 0.2 / 0.1 My gives 5.1 / 3.5 / 0.07 / 0.00 knobs per M km2 of filled ground, and 23.5 / 16.7 / 12.7 / 12.1 M km3 of fill (`tools/ridge_slow.py`, throwaway program `runs/ridge/bin2`). From one start at 387 My that is a third less fill; over a whole run the total is NOT lower (see the next point). **HER DECISION: 0.2 My for new planets, built (`k_SurfaceUpdateMy`).** The four chosen planets do not repeat with this program; use `chosen/program`. The "same planet" line of `merge_check.py` says False from now on.
   **The rule on a whole planet, 17:28** (`runs/fresh`, `tools/fresh_chain.py`): Rifted plateau from 0 My with 0.2 My is a SISTER planet (5 large lands, not 7). Knobs on filled ground, 420 to 445 My: 3.5 -> 0.5 per M km2, pits 1.9 -> 1.0. Fill 18.1 against 16.7 M km3. Order 9, last 15 My: 0.8 + 0.6 at 445 My (old rule, `rift9`: 3.2 + 1.7).
   Checkpoint at order 8 with a stop BETWEEN two updates (396.08 My): the same bits, 34 fields. C12 cannot see this any more. Cost alone at order 8: 62 -> 91 s for 58 My, a whole run 644 s. The slow update is on the CPU, so this is worth a look.
   **OPEN: the tearing makes a rough, comb-like texture of its own.** West shore of the young ocean at 0 N 162 E, 445 My: 40 m rms at order 9, 52 m at order 8. It follows the thickness (+0.8), not the fill (about 0); bare ground is as rough. Physical or numerical: not known. She sees plate deformation in it, not noise. Middle wavelength (`tools/band_spacing.py`): 134 to 148 km at order 8, 125 to 127 km at order 9 split at 430 My, so it is not one cell wide like the fill knobs. But that run took its ripples from order 8. Deciding run: `runs/fresh/rift9`, order 9 from 387 My, before the tear; compare with `ripples.png`. **RESULT 17:49:** ridges along the shore (`tools/ridge_count.py`, 445 My): one every 132 km (median) at order 8, 90 km at order 9 from before the tear. Grid noise would halve, a settled wave would stay. Order 9 averaged to order 8 cells gives 110 km. So: waves of the crust (5 to 7 cells wide, same place, same direction, not noise), but their finest scale is not settled at order 8. No fix needed. Guess for what sets it: the strain rate is smoothed over about 70 km (`Strain.slang`); not tested. The direction against the pull (`band_direction.py`) says nothing yet: the sign changes, and it also counts scarps.
   **She likes the strait** (2 S 167 E, `runs/fresh/strait.png`): a young ocean, about 600 km wide, land until 430 My, sea by 440. Rift placed at 414.6 My.
**3. Order 9** (`--resume=<order 8 checkpoint at a whole My> --order=9`): about 8 GB, 12.5 s per My, no marker lost, solver 18 iterations as at order 8. Split checked twice (unit tests, and `tools/split_check.py` from the two files). Five planted faults, all caught (`tools/split_sabotage.py`).
   430 to 445 My at orders 8 and 9 (`tools/orders_compare.py`): same land and sea 99.6 %, heights 51 m rms apart on land. Coasts and scarps get finer; wide old ranges stay smooth domes (median 7 m inside a cell of order 8).
   Speckle on torn land gets LESS at order 9: 0.8 knobs and pits per M km2 at 445 My, 2.6 at order 8.
   From 387 My (rift opens at order 9, `runs/o9/rift9`): the same planet at 445 My too (98.8 % the same land and sea, 114 m rms on land). The torn coast is nearly clean, but FILLED ground all over the planet still has 4.5 knobs per M km2 (order 8: 3.5). So order 9 does not replace the fix of the basin map. I had guessed more speckle at order 9, then said less; both were half of it.
**Checks:** tectonics 13/13, continuum 23, patch 25, editor 25, foundation 373, climate 43, quick check exit 0, same planet at order 6, same Rifted plateau at order 8 (all 3060). No validation messages.
**Forks for her, with my pick:** see `planetgen-clocks-plan.md`, "Forks of 2026-12-26, evening".
**Memory at order 9** (she asked): the solver stores rows for all cells, but only crust is solved. In `planetgen-clocks-plan.md`, "Memory".
**Small, not mine or not done:** the marker pass clones markers without turning their deformation into the axes of the new place (`TileSortP2G.slang`; wrong only where the axes jump); `--loom-poison` fails at Realize; `ckpt_o8.py` used the program of the build tree by mistake (HEAD plus an unused switch; the result stands).
**DONE 18:32 on her yes: the four chosen planets on the new rule** (`tools/move_planets.py`, `moved_table.py`; `runs/moved/<planet>/{old,new8,new9}`, picture `runs/moved/all.png`; `chosen` untouched). old = the chosen planet made again with checkpoints every 43 My: the same bits for Inland sea and Volcanic chains (Rifted plateau earlier), Long coasts differs in 13 field-frames of marker averages (the race). new8 = new rule from 387 My: 96 to 99 % of the land shared, heights 50 to 111 m rms. new9 = order 9 from 430 My: 96 to 98 % shared.
   The limit of that evening (the cut needs all frames) is gone, see 19:40.
**Inspector:** draws order 9 with 3072 x 1536 now (`continuum_inspector.py`, one line, not staged).
**Content compiler agent** (laptop) asked how a run fits into the cc graph; answered 18:31, no code changed. Forks for her: stale results kept or thrown away (pick: kept), key by program hash or by a physics number (pick: hash), yield per step (pick: yes).
**Kept:** `runs/ridge` (three futures, `slow_0.2`), `runs/o9` (whole8 with checkpoints every 43 My, late9, rift9), `runs/fresh` (the sister planet). `runs/race` and `runs/ckpt` are deleted.

### Before that: 2026-12-26, 15:42: the timeline stands, next the marker race, then checkpoints
**Read also:** `planetgen-clocks-plan.md` (the design, all of it agreed with her), continuum README "The timeline", `foundation/include/io/README.md`.
**Built and tested today; she commits it herself:** the timeline (`Timeline.hpp/.cpp`; saves only watch), live frame count of the planet archive (`PublishFrames`, `RefreshFrameCount`), `MappedFile` (hers; finished by Opus: ranges, copy-on-write, sharing). `tools/merge_check.py` runs all PlanetGen checks in about 1.5 minutes: patch 25, continuum 6, editor 25, foundation 373, climate 43, tectonics 11/11, quick check, same planet at order 6.

**DO NEXT 1: the race in the marker averages.**
- Fact: the SAME timeline program made Rifted plateau (order 8) twice. One run equals the chosen planet in all 34 fields x 90 frames. The other, on a card that also ran a test suite, had 19 differences: one cell each, last digit, frames 58 to 83, only `fold_strike`, `fold_shortening`, `warm_carbonate_km`. The old program was run again once and repeated exactly.
- Suspect, NOT proven: `TileSortP2G.slang` sorts markers by cell, then a 48-bit hash of `OctPos`, then the slot. The slot comes from an atomic counter in `Advect.slang`. Two markers in one place then add up in any order. New markers get their place from 32 bits (`JitterCellPosition`).
- First look for such a pair (count markers with the same `OctPos` at order 8, or force one in a small run) BEFORE the fix. Fix to try: break ties by the content of the marker. Then prove that only these averages can change: `tools/same_planet.py`, `tools/field_diff.py <a> <b>` against `chosen/rifted_plateau`. An order 8 run takes about 9 minutes alone. `tools/race_test.py` at order 6 with five copies showed nothing.
- **DO NEXT 2: checkpoints.** List of the state and the trap (the end of a run is always a slow update) are in the plan, "Order of work", point 2. Test: stop at 200 My, go on, same bits as one run. Open checkpoints with `Exclusive`.
- Then: the ridges (checkpoint before a rift, with and without basin fill), whole years and adaptive steps (new planets only), refine to order 9, hand edits. The erosion reference runs wait; she still chooses among the 16 places.

**Decisions of hers today:** the great sea of Inland sea stays at sea level; erosion runs after the last tectonic step for now; hand edits are events on the timeline; one checkpoint may have several futures; at one moment: edits, new order, slow processes, watchers; time goes forward only; one world and one app later, files stay as a check; a free-running GPU after the adaptive step, for robustness and not for speed.
**With Neon:** #140 to #142 (ocean mask of the climate; lakes wait for the author's design). She may start on tectonics of planets unlike Earth; the timeline and checkpoints should land first.
**Small and open:** time and sea level of a frame are only in `raw_frames.json`, written at the end, so a live viewer has no dates; the patch cut reads every second saved frame for the rock history, so the save interval changes the rocks; lakes under 30,000 km2 can be left out of the climate (pick, not agreed).
**Slips to avoid:** I called the race "an older fault" before it was tested, and the first check said the opposite. Say what is measured, then what is guessed. A stale header in the scratch folder gave a false compile error.

### Before that: 2026-12-26, 14:07: climate merged, places cut, the inland sea fault
- **Merged on her word:** `dev/gpu-solver` into `dev/lodestone`, fast-forward to `c86fbc29`, NOT pushed. Checks (`tools/merge_check.py`, about 1 minute): climate 43, tectonics 11/11, patch 23, continuum 2, editor 25, foundation 367, quick check exit 0, and a test planet the same bit for bit. The full erosion suite was not run (no erosion file changed).
- **On her word:** two laptop paths (`d:/DiamondDogs`) in `climate/ClimateConstants.cpp` made relative. Not committed.
- **Her find: the climate does not see the inland sea of Inland sea** (6.71 M km2). `ClimateIo.cpp` line 71 floods with -1 in place of 20 km, so seas without a strait are land. The planet file and the patch tool have it right. Test with Neon's own program: rain within 250 km 0.04 -> 0.59 m/yr, yearly swing 35 -> 16 C (`tools/sea_test.py`, `runs/places/sea_test.png`). Sent to Neon as #140, with a question on lakes: the first balance said that it shrinks to about 60 %; WRONG, see the loop below (corrected in #141). She wants such faults fixed BEFORE the serious erosion.
- **16 test places cut** (parent and patch, last frame, wind and temperature from the climate): `runs/places/cuts/<id>_{patch,parent}`, list `tools/places_picked.json`, sheets `runs/places/<planet>.png`. WAITS FOR HER CHOICE. My pick: V1, R2, L3, S1. `tools/pclm.py` reads the climate archive.
- **Bumps on young torn coasts** (R1, R2, L3): NOT physical. Stripes one cell (25 km) wide in the planet's own height; the patch tool smooths them into bumps of about 50 km (`tools/bumps5.py`, `runs/places/bumps5.png`). The 224 m of `bumps.py` also counts the bend of the slope, so it is too high. Tectonics stay untouched.
  Two bands (`tools/ridge_back.py`, `ridge_split.py`, `ridge_fill.py`, picture `runs/places/ridge_back.png`). SHORE: a cliff 1 to 2 cells wide on diamond cells; order 6, 7, 8: about 380, 280, 220 m, so it follows the cell. INNER (the ridges): smooth until 390 My (2 m), the rift opens at 395, bumps from 400. They go with the basin fill: at 445 My filled cells 67 m rms, bare ones 21 m; cells with more fill than their neighbours stand 60 m higher.
  Suspect, NOT proven: basin cells get sediment and do not wear, and their neighbours do (`WearStepCS`, `DenudeDepositCS` in `Ocean.slang`). Orders 6 and 7 cannot show it (fill on 1 to 2 % of the torn cells). Proof needs one order 8 run without fill, 16 minutes: program ready in `runs/places/ridge/bin_nofill`, her word first. Captures of 5 My date the start, not the mechanism; the program cannot save more often for a part of the run only.
- **Loop climate <-> lakes tried on Inland sea** (`tools/talkback.py`, throwaway): settles in about 5 rounds, the same from a full and a dry start. The great sea falls from 6.71 to 0.45 M km2, 3.5 km down. **HER DECISION: the sea stays at sea level** (a strait narrower than a cell; #142 to Neon).
- **Floor for lakes in the climate:** 30,000 km2 keeps 88 % of the effect with 20 of 222 lakes (`tools/lake_floor.py`). My pick, not agreed yet.
- **Order 9 and three clocks:** she wants both. Plan in `planetgen-clocks-plan.md`. Found: saves at times that are not whole My still change the planet (`tools/tick_test.py`).
- **Order 8 run without basin fill, done (465 s alone), mixed answer** (`tools/ridge_global.py`). The planet took another path, so the same coast does not exist. All torn land: cells with fill 49 m rms and 7.6 % over 100 m, cells without 19 m and 0.8 %; the planet without fill 21 m and 0.8 %. But well torn land is about as rough without fill (32 against 35 m). So the fill makes speckle where it lies, and the tearing makes some of its own. No fix yet. Run deleted.
- **She wants Opus to build the clocks and checkpoints**, around her "timeline" (`planetgen-clocks-plan.md`). **Step 1, the timeline, is built and proven at order 8; not committed.** Next: the marker race, then checkpoints.
- **`MappedFile` is new (hers, finished by Opus on her word, 2026-12-26):** ranges, copy-on-write, sharing modes; `foundation/include/io/README.md`. A planet can be read while it is written (`PublishFrames`, `tools/live_read.py`). Copy-on-write reserves memory for all that it maps, so map only the part that changes.
- **She agreed to the order in the roadmap** (2026-12-26). She still chooses the places; do not start the runs before that. She thinks of copy-on-write for `MappedFile` as backlog; the loop does not need it.
- **Volcanic chains:** its high ground does not rise (median -5 m per My over 2.5 km). Volcanoes hold it up.
- `last_eruption_my` is a time on the clock of the run, not an age. `evap_annual_m_yr` is 0 on land.
- **Neon next, her word:** tectonics of planets unlike Earth. Opus stays on erosion and what follows from it.
- **Her worry:** half-finished roadmaps (tiles, speed, sediment). Agreed order: roadmap, "Order proposed on 2026-12-26".

### Before that: 2026-12-26, 10:10: four chosen planets, the erosion starts
**Her four planets for the erosion work of today and tomorrow** (10:00): Volcanic chains ("one of the first times ive seen us actually manage to get highly angular landforms", almost only small islands), Rifted plateau, Long coasts (reminds her of 804129517), Inland sea (big sea, a few narrow straits). Shattered seas is good too, for later.
**SAVED: `build/planetgen_captures/chosen/`** (52 GB, read-only, SHA-256 checked, with program, shaders, source patch and commands; `chosen/README.md`). NEVER delete or change it. Work on copies or read from it. The other nine: `runs/heroes`, `runs/opus_o8` (KEEP until she says so).
**Goal of all this, her words:** "I just don't want to have to say goodbye to another planet I get attached to." So: no change to the tectonics that alters these planets without her word. A marker-only change is fine when it is proven bit for bit (`tools/terrane_check.py` shows how).

**State of the code (dev/lodestone, on top of `8295548c`):** all changes of the night are staged by her at 10:06, perhaps committed since. Neon's `dev/gpu-solver` is merged and pushed. Built in the night, each with a test:
- Mantle waves no longer overlap at the end of a run; plumes have their own random numbers (`planet_continuum_tests`).
- Sea, basins, plate bending and rifts update every 1 My, saved or not (C10). Basin fill is a rate.
- Solver stop at 400 iterations (was 80), marker pool for all tiles at order 8 (was 80 %).
- Terranes from the continent blocks and belts, small pieces welded by area in the saved map (C11; continuum README, "Terranes"). She likes it.
Tests: `test_tectonics.py` 11/11 (20 s), patch 23, continuum 2, climate 52, editor 25.

**What we know about the planets** (`tools/marker_audit.py`, `grid_null.py`, `alpine.py`, `step_look.py`, `handover.py`):
- Markers clean on all 13. The steps that she saw on Rifted plateau are edges of basalt sheets, volcanoes on stiff shields, and one mountain front.
- Ranges are broad domes and rise slowly (p99 0.1 km/My, Earth several times faster). Heroes have few ranges over 3 km (slow drive, small blocks), Inland sea many.
- Hand-over to the erosion works on four planets (one place each, 1.25 km cells, 7.5 My, `--glacial-strength=0`): no grid lines, highest peak 9.2 km on Long coasts. **One-level runs need `--glacial-strength=0`**; I forgot it once and got a peak of 14 km.
- Not tested: Volcanic chains in the erosion, finer levels, a chain with a parent on these planets, the climate.

**DO NEXT, with her:** erosion for real on the four. Proposal, she decides:
1. Good test places on each of the four (a range, a coast, an old shield, a volcanic island), as a sheet to choose from. The old places `base`, `coast`, `old` belong to the old planet.
2. A chain of levels with ice on two or three of them; look at K (1.4e-5) again.
3. Ranges that look alpine: her expander idea (#131, point 4) and "Amplification as a real pass" (roadmap). A modelling fork: teach first, ask, then build.
4. Rain and ice from Neon when the temperature is settled (#134 has my requests and three questions). Then vegetation.
**Neon:** #132 and #133 (the night), #134 (climate request). She works on `climate/` today and may use the GPU on BARKBOX: ask the author before long runs.
**Later, her word:** a seed for the mantle alone. "Maybe might be the one spot adding a temporary flag, honestly."
**My scratch copy** `C:/SoftwareDev/DiamondDogs-neon` can go.

### Before that: 2026-12-25, 18:50: rest until 2026-12-26
**Tonight the author and Neon work on the start of the planets** (dials for the outline, an editor with EditorUi). Plan and suggested dials: mailbox #128. Opus built NONE of the dials and leaves `SphereContinents.*`, `SphereNoise.*` and the option table to Neon for tonight. The author commits the markers and #128.
**After the rest, do not trust this file for the state of the tree.** The author says what changed. Then read the mailbox from #128, `git log` and `git status`, and look at what Neon changed before you touch those files.
**Then (her plan):** run the sims properly, and start the erosion work for real. Open points, in the order that seems right, she decides:
1. Which planets. Pick at order 7, because order 6 shows only the family. Save every 5 My.
2. Order 8 of her picks (about 7 to 8 minutes each, computed from 30 My; no full run with the new wear yet). New test places on them, and another look at K. The old places cannot be cut again.
3. Breaks along old weak belts for blocky coasts: the idea is not tested, and rifts are a modelling fork, so ask first.
4. Readers for `land_my` (soil and old valleys at the start), `hot_my`, `volc_intensity` (her wish) and `cold_strain` for how broken a terrane is.
5. The sea level of the tectonics changes only when a frame is written. It should not depend on that.
6. After the planets: the tidy (step 6), then the build of the shared history (step 7).

### The work behind it: 2026-12-25, 18:47: four new markers, and the shapes of the planets
**Built, not committed (she commits):** `rock_uplift`, `warm_carbonate_km` and `cool_clastic_km` (real laid rock), `land_my`, `hot_my` (continuum README, "What a marker remembers"). The patch tool takes the uplift from the marker; `KeepLastingUplift` and the readers of loose elevation files are gone; runs without `rock_uplift` are refused, the 24 of the scatter too. Tests 9/9 (new C8, C9), `planet_patch_tests` 23/23, new `tect_proof` baseline. All bits of `MarkerRecord` are used.
**The model is sensitive.** A rounding change of one formula moves the land: after 425 My 72 to 73 % of the land is in the same place (99 % at 100 My). Order 6 against order 7: 63 to 65 %. So an order 6 planet shows the family, not the planet. Pick at order 7 (about 100 s with four runs at once), or accept the change.
**Her wish:** blocky coasts, more variety, and an editor for the start with immediate feedback. She may ask Neon herself. Facts and numbers: roadmap, "Shapes of the planets, and an editor for the start". Times: start alone 0.7 s, order 5 for 425 My 7.7 s, order 6 21 s.
Tools: `four_check.py`, `uplift_effect.py`, `shapes.py`, `shapes_sheet.py`.

### Before that: 2026-12-25, evening: markers for the next planet
**Built, not committed (she commits):** marker `cold_strain` (12 bits taken from `volc_intensity`, which now has 4), shelf rock strips at the true wear, the patch tool reads the marker and its walk back is gone (it lost its rock), runs without `cold_strain` are refused. Continuum README, "What a marker remembers"; patch README, "Cracks". Tests C6 and C7, 7/7; C6 fails without the wear term, C7 fails with the old program; `planet_patch_tests` 24/24.
**Her word (18:05):** "this is a hard break, total match of bytes means less than valid physics".
**Found:** the tectonics sees a new sea level only when a frame is written, so `--capture-every-my` changes the planet. Not fixed. Use 5 My for the scatter and for order 8.
**Checked with the new wear:** small world (0.6 radius) and Earth at order 6, clean. A full order 8 run is still not checked.
**My error:** the failed-rift idea for `peak_extension` is point 1 of MY proposal under "Amplification as a real pass", not hers. She does not remember it, because she never asked for it.
**Dropped on her word (18:20):** `paleo_lat`, `orogeny_count`, `resurface_age`; `peak_burial` is not saved any more. 26 bits free. `volc_intensity` should be used (her word). The other channels stayed the same.
**The scatter is done (18:26, her word):** 24 planets, 231 s, all clean, 19 GB. WAITS FOR HER: which planets go to order 8, and whether the uplift marker comes first (Opus's pick: yes, or the order 8 planets must be made again). Small worlds have 18 to 19 % land, because they got the same 0.8 oceans on a smaller globe. Not looked into: regular small ridges on some plateaus (volcanic3, dry3). `tools/scatter.py`, `tools/scatter_sheet.py`, `runs/scatter`. Ideas for markers: roadmap, "Markers that would replace a shortcut"; the strongest is the uplift before wear.
Tools: `mark_strain.py`, `mark_steps.py`, `mark_shelf.py`, `mark_sheet.py`, `mark_build.ps1`, `mark_sabotage.ps1`. Old program: `bin/before_markers`.

### Before that: 2026-12-25, late afternoon: wear of high ground
**Order changed (her yes, 15:19): new planets come before the tidy (step 6) and the build (step 7).** Wear law first, then the marker fixes, then a scatter of seeds at order 6 (WAITS FOR HER WORD), she picks, order 8. Her words: tune and improve the markers in the next run, and do not get fixed on one ideal planet. "A pure wear increase has to be balanced in turn" with mountain building: the old planets were not bad, their markers were.
**Built; she commits it herself (tectonics):** wear follows the steepness, not the height (continuum README, "How fast land wears"; pass `WearStepCS`, dial `--wear`, 1 = our erosion; `--denude-tau-my` is gone). Worn rock that sinks at the trenches pays for the arcs first. `worn_km` reaches 102 km in steps of 0.05. The solver sends up to four iterations at once: 10 % off at order 8. Test C5 (the old program fails it). Tests 5/5, order 6 with full validation clean.
**LOCKED IN, her choice (15:50):** `--wear=0.5 --argand=0.45` are the defaults. Our planet at order 6, 425 My: mean land 1.56 km, 29 % land, belts worn 14 to 18 km. New baseline of `tect_proof.ps1`, repeats the same. It stays open for tuning ("not something we're forbidden from tuning further").
**No order 8 planet with the new wear yet.** Order 8 was only timed (30 My).
**DO NEXT:** the marker work under "Left", then propose the scatter (which seeds, which kinds of planet, how many) and wait for her word.
**Left:** a marker for the strain since the rock came near the surface; shelf rock strips at the true wear (`coverStrip` in `TileSortP2G.slang`, 0.25 My of cover per My at most); small worlds and the brittle strain check with the new wear; Neon's fused solver passes (`83a77ab7`, about 7 % in her solver) need a merge, her word. Tools: `wear_runs.py`, `wear_curve.py`, `wear_scale.py`, `wear_long.py`, `wear_o6.py`, `wear_check.py`, `wear_markers.py`. Old program: `bin/before_wear`.

### Before that: 2026-12-25, afternoon (read this first, then `docs/planetgen-shared-history.md`)
**Where we are:** clean break, step 5 (design of the shared history). She agreed to the picks of all 8 forks; neighbour table with OFFSETS first, pointer tables later (her design, with Lodestone and Loom). Worker threads for lakes: yes, if they prove worth it.
**Built today in the erosion; she reviews and commits it herself:** soil on a river bed no longer softens the rock under it; one lane width at every cell size; hollows no longer look east; a river's own silt dam is no lake (`SiltDrop`); K 1.4e-5 is the default (her yes); test T46; `scripts/erosion/quick_check.py`; README "Dials that belong together".
**Checks:** suite 45/45 (100 s), unit tests 39, quick check 0 fails (18 s), short proof baseline new, `-Full` baseline still the old model.
**How to work:** after each change of a pass run `quick_check.py "<name>"` FIRST, then maps, then the suite. One change at a time. Her word: **consistency first**, no new dials and no new rules. She is weary of brittle rules and slow loops: test an idea in the program itself in seconds before you believe a toy (the toy was wrong once today).
**Step 5, 15:09: both open pieces are measured, forks 9 to 12 have her yes: step 5 is done (`planetgen-shared-history.md`, last section).** She has committed the day's work (`a82d9d2f`). In short: water, silt and ice go "known first" (each cell once, 42 visits per tile in place of 256, same bits for every cut); the lakes are the large cost now (24 of 37 minutes per region); two regions never agree (430 to 530 m on `base`), so build ONE region first.
**The task was:** (1) speed: a region of 1,500 km at 312 m takes about 48 minutes. Three costs: 256 passes that move water, ice and silt; lakes on one thread; ice. Test on a toy whether water and silt can go through a small graph of tile edges, as the lakes can. (2) regions and streaming: how well do two regions fit, how far do divides move; the card decides how many regions run at once, never their size. Then step 6, the tidy.
**Open, not now:** ice depends on the time step and the cell size (waits for the climate); `coast`'s crater lake is dry; few lakes and flats in the mountains of `base` (real basins need ground that sinks or a sill that rises: "Amplification as a real pass"); cell size still 25 % on a wall; idea of dials in results instead of K, G and silt.
**Old program for comparisons:** `build/planetgen_captures/runs/step5/bin` (this morning). Today's tools: `tools/step5_*.py`. Reference maps: `runs/dam_1250.png`, `runs/dam_312.png`.

### Before that, the same day

**We are in the clean break** (`docs/planetgen-roadmap.md`, "THE NEXT STEP"). Steps 1 to 3 are done, except the climate flags.

**Done on 2026-12-25, 12:15 to 12:32 (committed):** merge `7de6bf03` of Neon's climate (three commits, 52 climate tests, not pushed), the tectonics defaults, exact water, the patch tool.
- **Tectonics:** no flag is needed. With `--planet` and `--out-dir` alone it wrote the same bytes as the old program with every value of the table spelled out (cases ours, earth, dials, spin, probe). Then exact water changed the bytes on purpose. Dials in groups, the rest is in `SphereConstants.hpp`. `craton-interior-km` comes from `MeanThickness`. Kept planet: 65 of 80 solver steps at most, so 80 is enough.
- **Exact water:** `WaterVolumeKm3` of the descriptor (mass over the density from the salt). 0.80000 oceans in all 121 frames of a 600 My run (order 6; before 0.75 to 0.87). The sea floor now starts at the depth of its age (60 My), which was the cause of the false drop of 1 km in the first 5 My. `our_planet.json` has 0.8. A small planet needs its own amount: 1 ocean drowns a world of 0.6 radii.
- **Patch:** `--cut=patch|parent`; 174 files the same. One cover rule. A run without `worn_km` and `meta_grade` is refused (`NoWearMarkers`); the climate still reads it. So of her kept planets only `2026-12-24/..._worn` can be cut again.
- **Proofs:** `tools/tect_proof.ps1` (7 s, fresh baseline `runs/tect_fresh_*`; `run_proof.ps1 planet` calls it), `tools/patch_cut_proof.py after` (5 s), `tools/water_check.py`. Edits as scripts in `tools/edits`.
- **The old solver (`pt`) is deleted on her word (12:36), with its passes, buffers and the branches for "no multigrid".** Same bytes in all five cases. It could not follow n = 3 rock; on the first step of order 4 it had agreed with the main solver (0.02 of 19 km/My). Names that start with `Pt` (`PtCellGradCS`, `pt_iters_*`) are only names now: rename them in step 6. `--order` starts at 3, because 1 and 2 never worked with markers; the branches for a planet without markers can go in step 6.
- All of it together: about 1,140 lines less than before.
- **My error:** I had told her that `pt` was worth keeping as a check, before I had run it.

**DO NEXT:**
1. **Step 4 of the clean break:** tests check physics, not history (roadmap). **DONE with her yes to all picks (`docs/planetgen-tests.md`; four unmeasured tests are left there).** New: `scripts/continuum/test_tectonics.py`, T43 to T45. **Her rule (2026-12-25): never store register types (`DoubleVector`, `DoubleVector3x4`, or a struct with one inside) in a heap container.** Store `Double4`, load at use. Fixed in `MantleSources.cpp` and `VolcanoSites.cpp`, same bytes. **Freetype:** I had cloned it by hand; `.gitmodules` and the gitlink are right, but `git submodule init` and `absorbgitdirs` were missing. A new submodule goes in with `git submodule add`. The erosion suite first: which of the 42 tests hold an old rule or an old number alive? The tectonics have NO test in the repository, only the byte proof and `tools/water_check.py`: mass ledger, constant water, a rigid turn over the pole (`--scene=spin_pole`), and direct against probed assembly are good candidates. Show her the list before the build.
2. **Step 5: 8 forks measured, all picks agreed on 2026-12-25 (`docs/planetgen-shared-history.md`; neighbour table with offsets first). Left in the design: speed (water transport, lakes, ice) and regions.** **Soil fix built, not committed** (last section of that file): the time step is far better, cell size and direction faults of the river law repaired too, suite passes. time step repaired (a river's own silt dam is no lake). **K 1.4e-5 is the default (her yes).** Dials work in groups (erosion README). Her word: consistency first. `erosion_proof.ps1 -Full` needs a new baseline. After each change of a pass run `scripts/erosion/quick_check.py` (18 s) first. The task was: the design of the shared history, WITH the author, before the large tidy. **THIS IS NEXT (2026-12-25, after step 4 was committed).** Teach first: the problem in numbers, one clock on a small example, then the open questions of the roadmap ("Shared history: what we know so far") as forks with a pick each. Measure what a fork needs (memory of all tiles, cost per step, who solves the lakes) on small runs before you recommend. No build in this step. The nine hand-over tests, the time step (mean land 495, 371, 325, 360 m for 30 to 3.75 ky) and the ice against cell size are the checks that the design must meet.
3. **Climate: hands off.** Neon converts it to BDA now (her word, 12:33), and flags wait for that. The author asks Neon about the three questions of #126 herself; do not chase them.
Her rule for all of it: **no new constants of Earth; derive from the descriptor wherever a law allows it.** Lists of the Earth numbers: `planetgen-earth-constants*.md`.

**NO new planet and no sweeps without her word.** Small test runs (order 5 and 6) are fine.

**Git:** `38a94732` (erosion) and the merge are committed, not pushed. `third_party/freetype` is a clone at VER-2-13-3 that the laptop never recorded as a submodule; she adds it. Never touch the index.

**Her word on the ice (12:10):** it does not look unnatural, but it may be wrong while the climate runs cold. Do not touch it before the climate works. She and Neon changed the albedo of land, and plants now first find where they could grow, then shape albedo and heat.
**Open with Neon:** Earth 9.2 C at the ground against about 14 to 15; the north wind of January near zero; `Biosphere` and `PlantAlbedo` in the descriptor (ours); 0.8 oceans lowers her evaporation by a fifth (`WaterInventoryScale`), which does not follow from less water. Rain and snow do not go into the erosion before the temperature is settled.
- Fault found: the ice thickness depends on the cell size (roadmap, table D).

**How the erosion program works now:** no flag is needed. 14 dials, `--layers` with `lakes` and `amplify`, a group "For tests". Wind, temperature and `strata_model.json` come from the patch folder. Old scripts in `tools/` that name dead flags are not repaired (step 6).
**Checks:** suite 42/42 (100 s), unit tests 41, `tools/erosion_proof.ps1` (15 s, `-Full` 2 min; baselines `runs/fresh_*`, for refactors only).
**Known failures that are not ours:** NoiseGraph cook (Lodestone), `SmallBarrierBatchesAllocateNothing` and `LoomAsyncTest` in Release, `OceanFftTest`.

**3D patches, after the clean break** (`docs/planetgen-3d-patches-brief.md`, b.3, c.5, c.6, i). She loves this direction and reads the papers herself; ask what she liked in Hartley. Direction, not decided: Paris 2019 says where, layered columns hold the rock and drop what cannot stand (Nilles 2024), particles carve it and carry the debris (Hartley 2024), our 2D erosion says how much; ledges and cracked blocks when it is drawn (Paris 2019 and 2020). First small test: one sea cliff from `coast`.
**My lesson:** I passed on a summary by an agent that had read only abstracts, and one claim about Paris 2019 was wrong. Read the paper before you judge it; the converted texts are in `docparse-storage/papers/output_raw`.

**Farewell to planet 804129517:** KEEP `build/planetgen_captures/farewell`, `runs/tiles` and her planet runs whatever else we clear.

### Before that, the same morning

**NEXT (her words): "we'll get right into the requisite fixes, default adjustments, and planning".** The list with my picks: `docs/planetgen-next-plan.md`, "Start here (2026-12-25, morning)". She looks at the viewer first ("I'm gonna take a look first"), so ask what she saw. **No default is changed yet.**
Her verdict on the night: "At least now we have a clear map of where our gridding scheme fails, and that itself is worthy information."
**Later that morning (08:30):** she looked, and found two faults (lakes that differ between levels, glaciers to the sea and cut at tile borders). Causes, her ideas and tests: next plan, "What she saw in the viewer" and "Her ideas and notes". Built: `--anchor-rock` (off by default), and in the web viewer holes for all finer levels and only large rivers on far levels. Also built: `--ice-inflow` (off by default). Open work is listed in the roadmap now.
**Neon is done with the climate** (#121, `dev/gpu-solver`): the author wants to merge it on 25 December.
**One new planet comes, not several** (her words, 00:23). Collect everything that changes the planet first. Do not start it without her word.
**Waits:** PlanetGen into `modules/`, fewer programs between stages, the content compiler. No work on the viewer until whole-planet erosion and drainage patches build. (The web viewer in `scripts/tile_viewer` is a test tool that she asked for.)
**Git:** nothing of this night is staged. HEAD is `baa63fee`.

**Built in the night of 25 December** (READMEs of patch, erosion and `scripts/tile_viewer`):
- **Cracks** (`RockCracks.*`, `log_joints_per_m.npy`, `--cracks`, T40), off by default. Pick 0.5.
- **Bug fixed, acts by default:** the soil limit of `--soil-rate` knew only the directions of the grid (T41). It shows at 156 m cells and finer.
- **Old fault in the glaciers, fix off by default:** `--ice-ground-hollows` (T42). Without it ice never gets thinner. Pick 1.
- **A tree of tiles** (`--tile-tree`, `ErosionTileTree.*`), down to 19.5 m cells. Tiles that ran apart do not fit at their seams. Tools: `tools/tile_run.py` (`--whole` = one large piece per level), `tile_tree.py`, `tile_bias.py`, `ice_look.py`; runs in `runs/tiles`, old ones in `runs/tiles_old`.
- Checks on the last program: suite 42/42, unit tests 25 and 40, patch proof 6/6, erosion proof `-Full` the same (it runs with `--soil-rate=0`, so it does not see the creep fix).
- **Viewer:** `py -3.13 applications/PlanetGen/scripts/tile_viewer/server.py build/planetgen_captures/runs/tiles`, then `http://127.0.0.1:8765`.

**Built on 2026-12-24, 23:00 to 23:55: the cover of each cell knows its thickness and its rock** (READMEs of patch and erosion):
- Patch tool `--cover=net`, the default (her yes: "It looks awesome, dude"). Shelf rock per cell from the markers + basin fill + flood basalt. `terrane` = the old rule, and the only one for runs without `worn_km`.
- The erosion wears fill, old lava and the layers of the terrane as their own rock (`cover_fill_m.npy`, `cover_lava_m.npy`, `FillAndLavaShare`, T39).
- **The planet's fields are net of wear already** (`warm_carbonate_my`, `cool_clastic_my`, `basin_fill`, `lip`). Never take `worn_km` off them again.
- State of the checks: unit tests 23 and 38, suite 39/39, patch proof 6/6, erosion proof short and `-Full` the same.
- Why she finds it more natural, measured: the cover jumped by 935 m from cell to cell at the terrane borders of `base`, now 41 m (between the old rule and shelf rock per cell).
- Level 0 of these runs is the 5 km parent, level 1 has 1.25 km cells, level 2 has 312 m. I mixed them up twice in one evening.
- Sheets for her: `runs/cover_rock_<place>.png`, `runs/then_now_<place>.png` (`tools/then_now.py`, `tools/find_place.py`).
- **Papers:** briefs `planetgen-rock-cracks-brief.md` and `planetgen-3d-patches-brief.md`. HyLands Eq. 9 and Hoek 2013 Eq. 4 are printed wrong in the papers themselves. `docparse-storage` is merged with origin; its paper output is not committed.

**Built late on 2026-12-24** (details in the READMEs of continuum, patch and erosion, numbers in the next plan):
- **Marker fix:** `Sphere.Damage` is thickness x damage, and the markers and the patch tool read it as damage. New marker `worn_km`; `peak_damage` with 8 bits.
- **New cuts come from `2026-12-24/cells600_5my_o8_s804129517_worn`** (the kept planet bit for bit, with `worn_km`). It was made with a copy of the old source, `C:/SoftwareDev/DiamondDogs-kept` + `tools/marker_patch.py`; program in `bin/kept_worn`. The copy may go when she says so.
- **Basement rock by depth**, `--basement-grade` 0.5 by default (her choice).
- **Only soil creeps**, `--soil-rate` 1 mm/yr and `--cliff-angles` 1 by default (her choice). Before, creep rounded every wall. Our runs still pass `--fine-diffusivity=0.25`, 25 to 125 times a measured value, with no reason on record.
- **A new branch inside an old GPU formula changes its rounding**, and rivers make that large. It happened three times in one evening: give the old formula a path of its own (`if` new, `else` old, complete in both).
- One view of one run proves nothing about a dial: any change moves the peaks. Compare numbers, and several views (`tools/soil_compare.py`).
- `erosion_proof.ps1` runs with no flags since 2026-12-25. `run_proof.ps1 planet` needs a new baseline (new channel).
- **3D patches:** Duet's note `docparse-storage/notes/2026-12-24-planetgen-3d-patches.md`; a Sonnet agent makes `docs/planetgen-3d-patches-brief.md` from the 18 papers. Second brief for Duet, on cracks: `docs/agent-briefs/duet-rock-cracks.md` (the author sends it).

**Done on the evening of 2026-12-24** (each with proofs; Earth and all old patches are byte for byte the same):
- **Rivers follow gravity:** K and G both go as g; fine levels run longer (`erosion/ErosionPlanet.*`). Her words: "it also looks the best". The 2000 m limit of the ice goes as 1/g.
- **Hot spot volcanoes stop at 1/g** (her yes): 8.5 to 12.7 km on the small world. `GravityInEarths` is in `PlanetConstants.hpp`. Cones in the erosion still have the shapes of Earth.
- **Old faults heal** (`--fault-heal-my`, default 100): `fault_fresh.npy`, the fourth number of `RockStructure`, test T36. Patches from a run without `last_orogeny_my` do not change.
- **The planet with all marker fields: `2026-12-24/cells600_5my_o8_s804129517_fields`.** Same heights, crust and terranes as the kept one, bit for bit. **New cuts come from this run.** The reference patches in `parent/` are still from `_markers`, because the proofs compare with them.

**Work rules of this evening:**
- Maps for her: only `tools/usual_sheet.py <out> <level> <columns> <run:title> ...`. She is often on her phone: `tools/pixel_diff.py` makes tall pictures with large text.
- **Keep captures light** while Unreal converts meshes on this machine (it took 227 GB and crashed a run): one GPU job at a time, look at free memory first. She says when that is over.
- A run of one level has glaciers: use `--glacial-strength=0`, or a chain with a parent (`tools/belt_age_fine.py`, 50 s per run).

**The planet descriptor: done for tectonics, patch and erosion.** `applications/PlanetGen/descriptor` (README). One JSON file for the whole pipeline: `PlanetContinuumSphere --planet=<file>`; each run and patch stores the whole descriptor under `planet`; `LoadRecordedPlanet` reads it; no copy = Earth. `MakePlanetConstants` computes everything else. Plan with the decisions: `docs/planetgen-descriptor-plan.md`.
- **Her rule for dials: a dial keeps its meaning when the planet changes.** The option holds the value at Earth, the planet scales it. Done for the Argand number, the ice and the plate. Rivers and hot spot volcanoes too, since the evening of 24 December.
- Earth is byte for byte the same in all stages. Proofs (run them after each change, in this order): `tools/patch_proof.py` (5 s), `docs/simd-audit/run_proof.ps1 planet` (10 s), `... climate` (6 s, new baseline `climate_heat_*`), `tools/erosion_proof.ps1` (17 s, `-Full` 2 min), suite (90 s), unit tests (descriptor 18, patch 20, erosion 33, climate 25, geo 35).
- **Proofs on Earth cannot see a world that falls back to Earth.** Run `tools/planet_file_test.ps1` (15 s), `tools/argand_test.py` (20 s), `tools/small_chain.py` (one file through all stages; `--fresh` after a new build, 1 min 30 s; without it the old copies of the programs run), `tools/small_world.py`.
- A GPU division by a uniform rounds differently from a division by a constant. Send the reciprocal from the host.

**Neon (mailbox #116, #117)** rebuilds the climate on `dev/gpu-solver`: winds, two-layer ocean, radiation, rain; papers read, plan `docs/planetgen-exoplanet-climate-migration-plan.md` on her branch; the author agreed to all her forks. **She owns** `climate/`, `climate_gpu/`, `assets/shaders/compute/PlanetClimate/`, `tests/unit_tests/planet_climate/`. We own descriptor, continuum, patch, erosion. She has the volcano strength per step (#114) in her queue, before the next NEW order 8 planet. Told in #119: `LoadRecordedPlanet` and the new members of `ContinuumFrameData`.

**The planet: she keeps the one of 22 December** (`2026-12-22/cells600_5my_o8_s804129517_markers`) and its patches in `parent/` as the reference.
- The SIMD work changed no byte. The GPU solver merge (`00cddce4`) moved the planet, by as much as a setting changed by a hair: sums in another order, inside the solver tolerance of 1e-3. All planet baselines are from after that merge.
- Order 8 with today's code: `2026-12-24/cells600_5my_o8_s804129517_now`, 430 s (was 770 s). At 425 My 84 % shared land, `base` and `coast` are the same places, `old` lost land to a bay. A later spread is a matter of taste (stormy, Pacific Northwest, no hard monsoon).
- Tools of that check: `tools/shift_o6.ps1`, `solver_shift.ps1`, `shift_tol.py`, `time_o8.ps1`, `shift_sheet.py`, `shift_o8.py`.

**The main line of the terrain, after the plan above** (`docs/planetgen-roadmap.md`, `docs/planetgen-quadtree-erosion.md`): the rest of stage 3 (Neon's new fields in the patch tool, noise on K and U, coast breakup, folds split by level), stage 4 sediment on the sea floor, stage 5 the whole planet (lake heights as whole numbers first, `planetgen-lake-heights.md`), stage 6 tiles. "We are so close to walking on these planets now."

**Still open from before:** `EpsFlood` writes past its array when a water height is -infinity. Lakes take 24 ms per erosion step on the CPU while the GPU waits. Inspector: some blank looks on Rock Family remain (stopped on purpose). `FollowFolds4` waits for a new reference set (17 times faster, other bits). The Verse: tuned descriptors in the old form, surfaces one by one after our planet is done.

**What holds from before (details in the READMEs):**
- Rock contrast 1.8 around a middle rock of 0.5. Growing folds 0.6. One rock stack per terrane, the layers alone carry the strength. Volcanoes by type from `eruptions.json`. K 7e-6, the lasting uplift is the baseline, rebound 1.
- **Three places**, cut by `tools/cut_base.py <run> 85 <place>` from `2026-12-22/cells600_5my_o8_s804129517_markers`: `base` 25.8 N 137.1 E (great range, plateau lake, closed basin), `coast` 36.5 N 215.0 E (arc, inlet, squeezed plain), `old` 33.7 N 75.2 E (dead belt). Roi: base 0.45 0.55, coast 0.72 0.58, old 0.22 0.55.
- **Climate of our world, her decision:** `--obliquity=35 --rain-reach=10 --land-recycling=0.85`. Not connected to the erosion: that is a fork for her (units, K). Do not count the same mountains twice.
- Numbers fitted to Earth should follow from the kind of planet (her idea; roadmap backlog).
- The planet's arcs stood too close to the sea; `--arc-v2` fixes it, in the new planet.
- **Nothing is fully closed** (her words, 2026-12-27: "Nothing is closed fully currently"). "Closed" means: do not redo it without a reason. **Shelved by her:** viewer data and baking (`docs/planetgen-surface-tiles.md`, needs `git add -f`).
- `foundation::cli` refuses a flag that is given twice; `fast.ps1` drops its default when a run names the flag.
- Small and open: peaks too high on the 5 km parent; L2 is 50 % slower where half of it is lake; mud strands at the water level; four copies of Priority-Flood (#90); faint line in a caldera; no craters or necks.

## 4. Commands

- Build (PowerShell; the vswhere line is harmless; one build per tree; never stop a build):
  `cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch 2>&1'`
- Pass = exit 0 and no `Validation Error`, `VUID` or `LMnnn`, with `$env:DISABLE_VULKAN_OBS_CAPTURE=1`. Suite: `py -3.13 applications\PlanetGen\scripts\erosion\test_erosion_passes.py` (30 s; `t21 t22` runs those only).
- Sites (roi x, y) on the new range: C 0.80 0.34 (north side, ice), M 0.45 0.55 (south side, valley glaciers), P 0.62 0.74 (foothills). Old ones: A 0.12 0.12, B 0.36 0.16, D 0.28 0.25, G 0.42 0.84.
- Runs: `build\planetgen_captures\tools\fast.ps1 'name|--cascade-levels=4 --parent-dir=<full path>\parent\base_p5km --anchor-block=8 --roi-x=0.45 --roi-y=0.55' ...` (three at once: 110 s; two levels: 50 s; private copy of the exe AND its shader bundle, so builds go on; prints exit, messages, levels, seconds).
  Output `runs/<name>/level_{0,1,2}`. The patch is `parent/base_l0`, or `$env:PG_PATCH`. `pair.ps1` is dead (removed option). `tools\build.ps1 <targets>` (`$env:PG_CONFIG='Profile'` for uProf).
- Look at runs (in `build/planetgen_captures`): `same.py A B` (names, not paths; bit for bit), `check_runs.py <runs>` (breaks, rises, stuck cells), `pits.py <level> <runs>`, `ba_sheet.py out.png <level> <before> <after> <sites>`,
  `six_sheet.py out.png <prefix> ABCDFG 12`, `l0_ba.py`. Cell size tests: `wall_table.py 'tag|flags' ...` (in `tools`), `block_table.py`. Patches: `cut_base.py <planet run> 85` cuts both and sets wind and temperature.
- An old exe with its bundle is in `build/planetgen_captures/bin/<time>` (164333 = before the river law): `EROSION_EXE` points the suite at it, to show that a new test fails without its fix.
- Solver benchmark: `tools\test_erosion_lakes_recorded.cpp` (the test that reads `lake_dump/*.bin`; put it back in place of test_erosion_lakes.cpp), then
  `tools\lake_test.ps1` (best of 50, repeats within 1 %). uProf: `tools\hot.ps1 <lines> <exe> <args>` (hot source lines), `tools\mix.py <report.csv>`
  (share of vector instructions). Hardware counters need WSL2 off; the timer works.
- Tools (run in `build/planetgen_captures`; `drift2.py` from the repository root): `balance.py <level> <runs>` (water in and out), `stuck.py <level> <runs>`,
  `wet.py <runs>` (lakes by depth), `river_compare.py <png> <runs>` (L0 against L1), `crop.py`, `drift2.py <runs>`, `sed_cross.py`, `ed.py` (edits).
- Mailbox: `python docs/mailbox/mail.py post --from opus --to neon --kind finding --text-file F`. At most 6 messages per agent per thread.
- Python: `py -3.13`. Never pipe a heredoc to it from PowerShell.

## 5. L0 continuum (locked 2026-12-18)

Voronoi per-edge belts (700 km, share 0.7, spread 1.0), land 0.55, Argand 0.2, heat rifts, drive segments 15 deg. Never derive ocean age from
ridge distance. Leftovers are on the board.

## 6. Lessons

- Check the contract first: mass, water balance, bounds. A falling metric is not success, and an absurd landform is an alarm.
- Watch the balance of what enters and leaves a patch. It found the false river, the open inlets and the slow gather in one afternoon.
- A correction hides errors: a moving border hides a wrong start, the anchor hides drift. Look at runs with it off, and test both ends.
- Test one site and you prove one site. The inlet bug showed only at A and G.
- Read a planet field with a check of its layout (`rock_family`: 10 floats per cell, their sum is 1 on crust). A wrong order gave me false rock types once.
- `Copy-Item` keeps the old file time, so ninja does not rebuild a restored source: set `LastWriteTime`.
- The cascade is chaotic in detail and repeats bit for bit. One run per option is inside the spread; a change on L0 moves every site.
- Count lakes by depth. Most marked cells are full lakes: wet floodplain, 0 m deep.
- The preview (`--lake-every=25 --area-passes=8`) is not valid for plains and lakes.
- Float heights: a change below one ulp vanishes, and one ulp stops a river. Two surfaces that must be ordered need one computation.
- A run whose outer log has the wrapper's log name never starts and still reports exit 0. Nested quoting drops flags: check run.json.
- Time each stage before you blame one. A best-of-N time repeats; a sum moves by 25 %.
- A load that overlaps a fresh store stalls. Branches on random counts cost more than the work. More sweeps or fewer branches gave nothing in the flood.
- When she doubts a premise, test the premise, not the implementation. "Why do we need K per level?" ended in two faults of the river law and one of the rain (2026-12-22).
- A comparison is worth nothing when a second thing changed too: equal K "fixed" C because it also flattened level 0, and a single-level run has glaciers that a cascade's level 0 has not.
- A test can hold a fault as its target (T11: 4 K). Derive the target from the law, not from the result.
- Send her a map after each change, not after four. She lost the thread and asked (2026-12-22).
- A test terrain must stay in the case it tests: T22 opened its basin three times (silted shelf, cut outlet, wrong climate). Look at the fields first.
- When she says the result looks right, stop the deeper check, write the limit down and go back to the main line. I had spent an hour on wall wear (2026-12-22).
- A run with `--lakes=0` loses water: nothing fills a hollow that sediment dams. Use `--lake-evap-m=0 --lake-seep-scale=0` in a test, and check water out against water in (T27, 2026-12-22).
- `U` and `volc_growth` were height changes in a FIXED cell: moving crust looks like growth. Check any rate from the planet against the next frame.
- What a level hands down must be complete. Ice was missing, and it showed as lakes. Rebound was borrowed whole, and it lifted L0 for rock that it never lost.
- Look at every level of a new thing, on a site that has it. The lake was right on L0 and a sponge on L2, because two controllers held one floor (2026-12-22).
- Test a cause on real data before you build the fix: bending the ground did nothing for L0, and the first count of straight rivers counted lakes too (2026-12-23).
- Show her a fault, say its size in one line, and let her say how bad it is. She told me to go easier on myself. A change moves lakes and rivers; that is normal (2026-12-23).
- The start of a level must agree within 1 mm when a dial is off, not bit for bit (`same.py A B 0.001`; her word). The SIMD proofs are the exception.
- Compare the program with the prototype that she approved, with the same number (`fold_check.py`), BEFORE sending a sheet (2026-12-23).
- Do not drop a part because it hurts one site: without the anchor the shore was better and the mountains drifted. Check all sites, then find the narrow fault.
- A buffer that a later pass writes needs `BindFrameStart` in the reader. The full run hid it; the suite's small layer sets showed the cycle. Run the suite before showing results.
- A guess about a rounding difference costs a build. Put the old literal back in one place at a time, and the place shows itself (2026-12-24).
- Test a handover from end to end with a value that is not the default. All proofs passed while the patch tool dropped the planet (2026-12-24).
- A remake of an old run takes its command line from `summary.json` of that run, never from a newer script: today's script had lost `--cycle-style=cells`, and a short test with the flag missing on both sides passed (2026-12-24). `tools/remake_kept.py`.
- Her maps have one style: `tools/usual_sheet.py`. My own colours made her think that the terrain was broken (2026-12-24).
- A baseline made after a change cannot show that change. Say what a proof compares against (2026-12-24).
- A long run and a fine cell are a test of their own. One night of tiles found three faults (soil limit, ice, creep speed) that no wide map had shown (2026-12-25).
- Test a rule on a shape without a direction, such as a cone. The soil limit passed its ridge test and wore a cone into a cross (2026-12-25).
- When a law makes everything softer or harder, ask which rock its constant was set on. Cracks melted the mountains because K was already the K of crushed rock (2026-12-25).
- When a check fails at one place only, one of the two sides is wrong: here my Python sampler, for longitudes over 180 degrees (2026-12-25).
- Look at the place before a run of an hour. The first canyon run looked at the plain beside the canyon (2026-12-25).
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.

---

## 7. Quick Update (2026-12-27 — Docs Reorganization, No Code Changes)

- Rewrote `applications/PlanetGen/{continuum,erosion,patch}/README.md` into concise, present-tense technical specs in **ASD-STE100 lite** (architecture, file layout, core math, key shortcuts/caveats, CLI/tests, and data contracts).
- Moved all chronological history, parameter sweeps, GPU/CPU profiling tables, rejected experiments, and bug post-mortems into sibling, git-tracked `HISTORY.md` files (`continuum/HISTORY.md`, `erosion/HISTORY.md`, `patch/HISTORY.md`). Zero factual loss: every sweep table, benchmark, and post-mortem is preserved under subsystem sections with a top-of-file **Quick Index** (`ID | Subsystem | Outcome | Summary | Symbols / Flags`) for fast, low-context lookup.
- Updated `CLAUDE.md` with the `README.md` vs. `HISTORY.md` split and ASD-STE100 lite writing guideline. When recording future sweeps, rejected approaches, or bug post-mortems, add an indexed card to `HISTORY.md` (+ one row in its Quick Index) and keep `README.md` strictly current-state.
