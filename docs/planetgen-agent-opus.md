# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
3. `docs/planetgen-descriptor-plan.md` (the current work). The mailbox after #115 (my notes on volcano strength and on the climate fix). `git status --short`, `git log --oneline -6` (she commits between turns).
4. When the work needs them: `docs/planetgen-audit-locations.md`, `docs/simd-notes-from-planetgen.md`, `docs/planetgen-sediment-plan.md`.

## 2. Role and rules

- **Role:** Opus and Neon co-own PlanetGen (continuum L0, erosion, amplification). Neon is a Gemini agent on the laptop, an equal.
  Frame costs as work, never as doubt about her. Tell her of changes in her areas through the mailbox.
- **Amplification is non-physical on purpose** (Gaea-style, a function of world position). It keeps the block mean of U.
- **Git:** never touch the index unless she asks; commit, merge or push only when she asks. A local edit that blocks a pull: back up
  that file, `git checkout --` it only, pull, reapply by hand. Never `git apply --3way`, stash, reset. Dirty third_party checkouts stay.
- **Scope:** no Lodestone source edits. BDA, bindless, the content graph and Loom design are hers: plan and explain.
  Other sessions share this checkout: leave their files. Message them only when she asks; the one exception is the mailbox to Neon.
  The Loom session is idle since 2026-12-22 (her words): do not message it before a build or a GPU run any more.
- **SIMD policy (new, in the style file, "Non-Negotiable"):** new CPU math loops use the wide types of `foundation/include/math`; name the letter of the exception when a loop stays scalar. The large SIMD pass (`docs/simd-audit-2026-12-23.md`) comes later, on her word.
- **Style:** ASD-STE100. No default arguments. Tell her before any lock. Name multi-line lambdas. Explanations go in READMEs.
  Subagents only when she asks. Her containers where they fit: `DenseHashMap`, `SmallVector` (foundation/include/containers).
- **Reporting:** straight, with numbers, my errors included. Look at maps, not only numbers, and send her images. Every answer goes in the
  final message. Stop and ask at modelling forks, with a pick.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. State on 2026-12-24, 08:30 (start here)

**NOW: the planet descriptor.** Plan with all decisions: `docs/planetgen-descriptor-plan.md`. Nothing of the plan is built. Start with its step 0 (baselines and the open SIMD check), then step 1. She wants to stay on this and not wander into papers.
**Waiting:** Duet (cloud) makes a reading list for a general climate model (brief: `docs/agent-briefs/duet-exoplanet-climate.md`). Do NOT send Haiku to download papers until she says so. After the descriptor: papers, then a Python prototype of the new winds and the two-layer ocean.
**Mine and not committed:** `applications/PlanetGen/climate/*`, `climate_gpu/ClimateGpuEnergyWinds.*`, `ClimateOceanEbm.slang`, `tests/unit_tests/planet_climate`, `scripts/continuum/continuum_inspector.*`, `applications/PlanetGen/descriptor/` (new), `docs/mailbox/planetgen.jsonl`, this file. New and ignored by git (`git add -f`): `docs/planetgen-{descriptor-plan,climate-scorecard,earth-constants,earth-constants-cpp,earth-constants-slang}.md`, the brief.
Not mine: `CLAUDE.md`, RhiResources, `FrameHeap`, their tests, `docs/rhi-resources-agent.md`, `docs/working-relationship.md`.

**Step 1 of the descriptor plan, 2026-12-24 evening: built, waits for her review.** Library `planet_descriptor` (`applications/PlanetGen/descriptor`, README there), 17 tests in `planet_descriptor_tests`. No program uses it. She keeps the 22 December planet.
- Neon owns `climate/`, `climate_gpu/`, `PlanetClimate/` and `planet_climate` tests during her overhaul (#116), so step 2 of the plan is hers. We own descriptor, continuum, erosion, PlanetView. Her four fields (CO2, CH4, stratospheric haze, sulfate clouds) are in. When the shape is agreed: tell her through the mailbox; she has a temporary `PlanetConstants` adapter to replace.
- Open for her: elastic thickness is 40 km in the descriptor, 0 (off) by default in the tectonics.

**Step 0 of the descriptor plan, 2026-12-24 evening (current code, HEAD `83af8c3e`): done.** Neon has the climate papers and the new climate plan (her branch, laptop).
- SIMD result checked: patch (6 patches), planet (5 runs, order 5 and 6) and erosion (`-Full`, 3 places, 324 files) are the same bytes as `simd_base_*`. Unit tests 25, 32, 19, 35; suite 35/35. T12 was broken by the SIMD commit (patches need 10 x 10 cells): it is 10 rows wide now, same numbers in the old program.
- New climate baseline after the heat fix: `bin/heat_base_climate`, `runs/climate_heat_*`; `run_proof.ps1 climate` uses it. It repeats.
- **The planet moved with the GPU solver merge (`00cddce4`), not with SIMD.** All planet baselines were made AFTER that merge, so no proof could show it. Order 6: 80 % shared land at 425 My, 77 % at 600. The same program with land share 0.4501 or Argand 0.3201: 86 % at 425, 75 and 83 % at 600. The same 7 rifts at the same times.
  Cause: sums in another order, inside the solver tolerance. Tolerance 1e-3 against 1e-5 in ONE program moves the planet as much as old against new (92 % at 300 My both); old and new at 1e-5: 96 %. Not slower: order 8, 5 My, 5.2 s against 5.8 s.
  Tools: `shift_o6.ps1`, `solver_shift.ps1`, `shift_tol.py`, `time_o8.ps1`, `shift_sheet.py` (`runs/solver_shift_o6.png`).
- **Order 8 with today's code (her yes, no volcano fix):** `2026-12-24/cells600_5my_o8_s804129517_now`, 430 s (was 770 s), exit 0. Shared land 84 % at 425 My, 60 % at 600: after 425 My two rifts (445 and 505 My) swap places. `tools/shift_o8.py`, `runs/shift_o8_{places,world}.png`.
  At 425 My `base` and `coast` are the same places (correlation 0.94, 0.84). `old` is not: a bay takes 38 % of the patch (was 12 %). The old capture and its patches stay the reference and still work bit for bit.

(The long version with all numbers of the last two days: `build/planetgen_captures/premerge_backup/planetgen-agent-opus_2026-12-23_1535.md`.)

**Direction** (her words and the design: `docs/planetgen-quadtree-erosion.md`): erosion as a HEALPix quadtree. **All stages with state and numbers: `docs/planetgen-roadmap.md`. She agreed to the order.** Stages 0 to 2 are done, we are in stage 3.
"We are so close to walking on these planets now." Another agent will add audio; the planet can tell it what is where.

**Marker layers in `continuum_inspector`: done 2026-12-23, 20:36, not committed, she has the pictures.** Files: `applications/PlanetGen/scripts/continuum/continuum_inspector.{py,html}` (older copy: `premerge_backup/`).
- Layers come from one table, `LAYER_FIELDS` (layer -> raw fields), for `continuum.pcon` and for old `.f32` files. New: Volcanoes, Volc Strength, Meta Grade, Collisions, Collision Age, Shelf Cover, Stretching. She has seen all of them.
- About 100 old captures have raw data for only some of their sheets, and the page showed the wrong time there. Now matched by time (`raw` of each frame), with a message where there is none.
- The server refused connections when the page loaded ahead (queue of 5, now 128); the page retries a picture 3 times. Order 8 layers are drawn at 1536 pixels, twice as sharp and slower (SatMap 0.3 s per picture).
- **Done 2026-12-23, 23:50, not committed:** Volc Strength is merged into Volcanoes (brightness = strength; captures without it keep brightness = age; `tools/volcano_layer_check.py`, picture `runs/volcanoes_merged.png`).
  Flicker: `isFrameLoaded` took a picture whose header had arrived as loaded, now it must be complete. Blank looks on Rock Family 46 of 977 -> 16 of 877 (one run each, three browsers). Not zero, rest unknown. That was the one try: stop there.
- **Planet descriptor, first draft 2026-12-24, 00:15 (the plan above replaces it):** `applications/PlanetGen/descriptor/` (header and README with the table of what each program reads; not in CMake, not committed). It merges three designs:
  `CUDA_Noise/planet-generation-notes.md` sections 3 and 4, the docparse reference section 7, Neon's handbook "Next Steps" 1. Duet's system: `docparse-storage/notes/2026-12-24-dense-multistar-system/layout.json` (30 worlds, 26 solid).
  `tools/verse_descriptors.py` writes the 26 files (`descriptor_draft/worlds`), `tools/verse_climate.py` runs 8 climates on `sw_new` (7 s, `runs/verse_climate.png`). Temperatures, days, tilts, water and continents in them are my placeholders.
  Found: moons are locked to their planet, not to the star (no `--tidal-lock`); the other suns give 0.04 % of Earth's sunlight at most; Neon's "Argand ~ 1/g" is the wrong way round (tell her when the shape is agreed).
- **Climate heat leak, fixed 2026-12-24 (she said "you can fix the climate model issues"), not committed.** Files: `climate/{AtmosphereWinds,SeasonalEbm,ClimateTypes,ClimateKinds,climate_main}`, `climate_gpu/ClimateGpuEnergyWinds`, `ClimateOceanEbm.slang`, `test_planet_climate.cpp`. README "Heat transport must not add or remove heat".
  Imbalance at a spin of 1, 0.3, 0.087, 0.02: now 0.7 W/m2 or less. Sea albedo 0.24 -> 0.257 (Earth 14.1 C). New options `--land-albedo`, `--star-temp`; `--greenhouse-a` from 40, `--rot-mult` from 0.002. GPU = CPU. The climate byte proof (`run_proof.ps1 climate`) differs on purpose: it needs a new baseline. Our planet at order 6: 14.3 -> 15.7 C, land rain 1.17 -> 1.34 m/yr.
  Old program: `bin/before_heat_fix`. Tools: `climate_cases.py` (before and after), `climate_check.sh`.
- **The Verse, tuned:** star B K0V, its arctic moon at 3.6 Mkm, D's Saturn and Trojans at 4.4 AU (stable in the full 6 million step run of Duet's integrator), giant tilt 18, greenhouse per world (`tools/verse_tune.py` -> `descriptor_draft/tuned.json`). 14 worlds hold (`runs/verse_thawed.png`); B-arctic (0.14 of Earth's light) stays frozen. Duet's files are untouched. Her words: a made system, so "suspiciously good" worlds are right.
  Surfaces are built one by one, AFTER our planet is done (her word). The amount of water is not connected, so the arid worlds are too wet.
- **She keeps the warmer, wetter climate (15.7 C).** Her question on 2026-12-24: is the model built around Earth? Yes for the winds and the rain: `docs/planetgen-climate-scorecard.md`. The wind belts flip between tilts of 35 and 40 (Earth map); our planet at 35 is at the start of it, with steady yearly rain. Repair proposed (winds from the heat transport), waits for her word.
- **Earth constants:** lists by two Sonnet agents, merged view in `docs/planetgen-earth-constants.md`. Nothing changed in the code yet.
- **Agreed direction for the climate (she agrees with the wind rebuild, 2026-12-24):** bedrock = mass, energy, angular momentum, entropy. Winds from heating (Matsuno-Gill type) plus a storm term that moves momentum; ocean of two layers (Codron 2012) for worlds without coasts, gyres stay. A Python prototype first. Test against Ferreira et al. 2014 (tilts 23.5, 54, 90). Reading list first: Duet gathers papers and an outline (`docs/agent-briefs/duet-exoplanet-climate.md`), then a Sonnet or Haiku agent downloads and runs marker here (`fetch_and_convert.py`; 9 climate papers from last time are still in its queue), then we read them.
- **Open thread:**
  1. Strength of hot spots and flood basalts is km per STEP, so it should be about 4 times weaker at order 8, and weak hot spots would not be marked. From reading the shaders, not tested. In the mailbox for Neon (last message from opus). It should go in before the next order 8 planet: if she wants that planet before Neon is back, ask her whether I make the change.
- Tools: `tools/inspector_play_test.py` (Edge, pixels, 70 s), `inspector_same_pixels.py`, `inspector_layers_check.py`, `inspector_blank_count.py`, `history_layers_sheet.py`. The stripes near the poles on flat maps are the projection, not the planet (`polar_seam.py`).
- The bundle for her friend is done: `build/planetgen_captures/share/planet_timelapse.{zip,mp4}`. `share_bundle.py` patches the OLD page: its `ed(...)` calls no longer fit the new one.

**The SIMD agent is done** (her word). `erosion` and `patch` are free again. Its guide for me: `docs/planetgen-after-simd.md`. The check of its result is step 0 of the descriptor plan.

**From the SIMD agent (`docs/simd-agent.md` section 0; read it again, it moves):** `patch`, `erosion`, `continuum` are committed and proved (`f7fd5b71`), a cleanup of the sphere scene is staged, more is open.
- **`--cycle-style` and `--tectonic-v2` are deleted.** Already out of `tools/planet_fields.ps1`; keep it out of the sweep flags.
- `EpsFlood` writes past its array when a water height is -infinity (old code of mine): `erosion` is free now, so this can be fixed.
- An erosion step (46 ms) waits 17 ms for the GPU, then solves lakes for 24 ms on the CPU, in turns. She wants to look at that later.
- Lake heights as whole numbers: agreed, first step of stage 5 (roadmap, `docs/planetgen-lake-heights.md` with my answer at the end).

**The main line, after the descriptor, in this order:**
1. **Check its result:** `tools/patch_proof.py` (6 s), `tools/erosion_proof.ps1` (14 s, `-Full` 2 min) for the rows that keep the bits. For the rest: mass and energy (the table in the notes), the suite, unit tests, maps of the three places against `simd_base_*`.
2. **Choose a new planet with her.** Sweep seeds and settings at order 6 with rifts v2 and `--arc-v2`, few captured frames (26 picture sheets take 20 of 53 s), a climate map for each (about 1 s on the GPU). Order 6 shows the character of a planet and not its places:
   the same seed shares 60 % of its land with order 8 at 425 My. Take the best few to order 8. She wants stormy and brooding, Pacific Northwest, no hard monsoon. Do not protect the old seed. `base` was meant as an early place in the viewer; the files stay.
3. **New places and one new reference set.** Then the patch tool reads Neon's new fields (roadmap, table in stage 3).
4. The rest of stage 3 (uplift that follows the crust, noise on K and U, coast breakup, folds split by level), then stage 4, sediment on the sea floor.

**Merged and pushed:** `00cddce4`, Neon's GPU solver and GPU climate. Suite 35/35, unit tests climate 23, erosion 32, patch 19, geo 28. Climate at order 8 with our settings: 5 s, was 43 s; the same bytes twice; equal to the new CPU version.
The planet of a seed changed in its details (77 % of the land shared at order 6 after 600 My), the ledger is better (2.2e-8). Programs from before: `bin/before_gpu_solver`. She dislikes that the branch added 13,200 lines net. Findings for Neon, after her break:
`ClimateGpuScalarOps.cpp` and `ClimateGpuBlock2Ops.cpp` are 92 % the same (430 lines), each climate process exists twice (CPU reference), the continuum did not shrink by sharing the solver.

**Straight valleys fixed today** (`a4ec0355`; erosion README "Rivers leave the grid", roadmap stage 3, T35). `--level-bend` 1, `--start-relief-m` 20. Before `gf_*`, after `gd2_*` = `simd_base_*`; sheets `runs/final_l{1,2,3}.png`, dials `runs/bend_dials.png`.
- She sees more uniform lines than my filter (8 cells). With 5 cells or more: old 30 -> 19 % at 312 m, 47 -> 31 % at 156 m; more bend does not help those. They form inside the level. She may want rivers more sinuous; meanders and oxbow lakes are planned (roadmap).
- Also fixed: a square ring of hills at the coast (anchor weight without a limit; one lake cell took a whole block out). She likes the ring: run `gc_coast`.
- Open: stair-step shore of a large lake (`base` L0, north-east; she is not worried), box-shaped basins of filled lakes, rock layers 3/8 of a parent cell off the ground on a fine level.

**What holds from before (details in the READMEs):**
- Rock contrast 1.8 around a middle rock of 0.5. Growing folds 0.6. One rock stack per terrane, the layers alone carry the strength. Volcanoes by type from `eruptions.json`. K 7e-6, the lasting uplift is the baseline, rebound 1.
- **Three places**, cut by `tools/cut_base.py <run> 85 <place>` from `2026-12-22/cells600_5my_o8_s804129517_markers`: `base` 25.8 N 137.1 E (great range, plateau lake, closed basin), `coast` 36.5 N 215.0 E (arc, inlet, squeezed plain), `old` 33.7 N 75.2 E (dead belt). Roi: base 0.45 0.55, coast 0.72 0.58, old 0.22 0.55.
- **Climate of our world, her decision:** `--obliquity=35 --rain-reach=10 --land-recycling=0.85`. Not connected to the erosion: that is a fork for her (units, K). Do not count the same mountains twice.
- Numbers fitted to Earth should follow from the kind of planet (her idea; roadmap backlog).
- The planet's arcs stood too close to the sea; `--arc-v2` fixes it, in the new planet.
- **Do not go back into the river law** without her word. **Shelved by her:** viewer data and baking (`docs/planetgen-surface-tiles.md`, needs `git add -f`).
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
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
