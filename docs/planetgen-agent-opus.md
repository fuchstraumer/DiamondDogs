# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
3. The mailbox after #112 (Neon fixed all points of #111). `git status --short`, `git log --oneline -6` (she commits between turns).
4. When the work needs them: `docs/planetgen-audit-locations.md`, `docs/planetgen-simd-audit.md`, `docs/planetgen-sediment-plan.md`.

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

## 3. State on 2026-12-23, 15:00 (start here)

**Afternoon: straight valleys fixed, and a pause to think, on her word.** Merged tree c177a362 (Neon's #112). My work is unstaged on top.
- Cause, fix, numbers and open points: roadmap, stage 3 "Straight valleys"; erosion README "Rivers leave the grid". Dials `--level-bend` 1, `--start-relief-m` 20 (she saw the sheet `runs/bend_dials.png` and finds the two left columns alarming).
- Also fixed: the anchor lifted cells beside a left-out lake block without a limit (square ring of hills in the sea at `coast`), and one lake cell took a whole block out (`ErosionAnchor.cpp`, `LeaveOutLakeBlocks`).
- Final runs `gd2_{old,base,coast}`, before `gf_*`, sheets `runs/final_l{1,2,3}.png`. The run with the ring is kept, she likes it: `gc_coast`, `runs/square_faults.png`.
- Tools: `grid_dir.py <runs>` (ruled share), `grid_inherit.py`, `grid_plane.py`, `bend_sheet.py`, `bend_dials.py`, `same.py A B 0.001` (she relaxed the check: the start of a level within 1 mm).
- **Her words: go easier on myself.** A change moves lakes and rivers around; that is normal. Show her a fault first, she says how bad it is.
- **Next, her choice:** the planet run with Neon's new fields (`tools/planet_fields.ps1`, 13 minutes, ready, waits for her word), more sinuous rivers and meanders, or stage 4.

### Earlier the same day (13:00)


**Direction** (her words and the design: `docs/planetgen-quadtree-erosion.md`): erosion as a HEALPix quadtree. **All stages with state and numbers: `docs/planetgen-roadmap.md`. She agreed to the order.** Stages 0 to 2 are done, we are in stage 3.

**2026-12-23, midday. Rock contrast default is 1.8 (her choice).** New reference set `rf_{C,M,P,arc,inlet}`, 4 levels, sheet `runs/rf_sheet.png` (tool `ref_set.py`). 0 breaks, except 146 on C at 156 m: rounding in the diffusion, 8.7 mm of ground in the whole run. Suite 33/33.
**Growing folds are in the program** (`--fold-growth` 0.6, her choice; erosion README "Growing folds and plains swells", patch README "Growing folds"). Suite 34/34 (T34), unit tests erosion 31, patch 19. Runs `gf_{base,coast,old}`, 4 levels, 0 breaks, sheet
`runs/gf_levels.png`. Unstaged, on top of her commit 8ce3d6a0. The drawn folds, the rock stripes and five `--amp-*` options are gone; patches need a new cut (`fold_growth_m_per_yr.npy`; all three places have it). Before, "activity" came from percentiles of the
patch and from `edot`, which does not mean squeezing.
**My mistake, fixed the same hour:** I kept the old rule "basin fill buries folds". It switched the folds off at the coast (2 to 4 km of fill), and I had already sent a sheet. Tool `fold_check.py` found it; T34 has a filled basin now. Always compare the program with the approved prototype.
The program's ridges at 0.6 are 146 m, the prototype's were 197 m (no fault steps, smoother squeeze). She knows. At the coast 20 % of the land goes under the sea in 7.5 My, 22 % without folds: troughs cannot fill up again (stage 4).
- A belt that is squeezed slowly is not dead: the strip in the west of `base` (terrane 795) still gets 0.4 % per My and stands at 5.5 km. Dead belts (150 My) have worn down on the planet from 3.4 to 1.8 km.
- **Third place `old`** (33.7 N 75.2 E, `cut_base.py ... old`): dead belt, 12 km worn off. It shows the grid fault best: straight valleys at 45 degrees.
**SIMD** (`docs/simd-audit-2026-12-23.md`, new policy on origin in the style file): she will apply it at a good stopping point. `VolcanoSites.cpp` in SIMD (not mine) plans the same eruptions (places within 2 nm). My advice to her: the bit-equal rows any time; the rows that change bits together with the new planet, so there is one new reference set, not two.
**I read her code and sent #111** (half floats lose shelf time, shelf down to -3.5 km, arcs clear the collision count); the table of fields and stages is in the roadmap, stage 3.
**Neon #107 to #110 are merged** (she pulled and pushed at 12:55): `--arc-v2`, storm tracks, `volc_intensity`, rift volcanoes, shelf history, `meta_grade`, `orogeny_count`, `last_orogeny_my`, `peak_extension`. The author asks Neon to fix the points of #111. All these fields need a new planet run; do not start one without her word. Then the patch tool must read them.

**Done tonight: one rock stack per terrane** (patch README "Rock of a terrane", erosion README "Rock layers move with the rock"). Suite 32/32, unit tests: geo 29, patch 15, erosion 22, `StrataGpuTest` passes.
- `patch/TerraneStrata.*`: facts of each terrane over the whole sphere, its past (time under a warm or cold shallow sea, time as desert, every second frame back to 0; the ids stay the same through a run, Neon's #104), hash of its id for the rest.
- **The layers alone carry the strength** (her decision). `K_mult` = damage x seams. Old patches (`base_*_premarkers`) hold the rock in `K_mult`: do not run them with the new program.
- Cover from the past, not 3 km everywhere: bare shields and thick platforms. Basement in two rocks, bands along the folds. Fault lines from `peak_damage`. Soft, bent seams.
- Patches cut from the `_markers` planet (same fields bit for bit; new rock, ids and frame). The patch tool writes `origin_x_m` from the centre itself, no more by hand.
- Dials: `--rock-contrast`, `--fault-softness` (erosion), `--seam-softness` (patch).
- **Faults found:** the patch wrote `carbonate`, the erosion knew `limestone`, so limestone was always sandstone and lakes never seeped into it. The octave wave on the host had the strike mirrored (only used with `--fine-u-octave`).
- **Runs:** `ts_C`, `ts_M` (3 levels, 0 breaks; L0 p95 4.7 km, was 5.6; peak 8.2, was 11.4), `rc_0`, `rc_2` (rock contrast 0 and 1.6). Sheets `ts_l0`, `ts_p`, `ts_l2`, `rock_contrast` (.png). Tools `geo_map.py`, `geo_start.ps1` (cut + one step + map, 30 s), `lake_share.py`.
- **Open:** L0 stands 330 m above the parent in the mean (110 m before): the known limit, larger because the gneiss core is softer (parent wears 22.5 km there, L0 15.5). The parent's lake in the L0 window silts up now, so L0 shares only 4 % of it at the end; T30 (a lasting lake) passes.

**Then: fields along the folds** (`patch/FoldFields.*`; suite 32/32, unit tests geo 28, patch 17, erosion 22). Runs `fb_coast`, `fb_base` (to L0), `fb_arc`, `fb_C` (3 levels), 0 breaks. L0 shares 93 % of the parent's lake again (4 % before). Sheets `fb.png`, `fb_l2.png`.
`tools/two_places.ps1 <prefix>` cuts and runs both places (75 s). She had staged the round before (one stack per terrane); this round is on top, unstaged.

**Done 2026-12-23 morning: volcanoes by type** (erosion README "Volcanoes", patch README "Volcanoes"). Suite 33/33 (T33), unit tests erosion 30, patch 18, `StrataGpuTest` passes, 0 breaks at both places.
- `patch/VolcanoSites.*` plans single eruptions on the sphere from `volc_source` and `last_eruption_my` -> `eruptions.json`, the same for every level. `erosion/ErosionVolcanoes.*` (host) puts the exact volume of each 25-step window on
  the ground, low ground first, under a surface shape. The GPU keeps lava as its own rock (`Lava`, `LavaFlux`). The old F3 cones are gone. Lava is out of the deep rocks. Without `eruptions.json` a run is bit for bit as before (three levels).
- Dial `--volcano-strength` (sheet `runs/volcano_dial.png`: 0, 0.5, 1, 2). `--rock-contrast` is 1.6 now, her choice for now.
- **Runs:** `vs_{0,05,1,2}` (cones, roi 0.35 0.71), `vo_cal2` (calderas, roi 0.76 0.455), `vb_base`. Old patches without eruptions: `parent/*_prevolc`.
- **Faults of mine, fixed:** cones at K 0.8 were gone after 1.5 My (now 0.4, the table's andesite); the start report indexed layers with lava (crash); the lake bed controller took a caldera's fall for a trend (straight steps).
- **Limits:** no new land where lava meets the sea (needs stage 4); a faint straight line in the left caldera of `vo_cal2`; no craters, no hard necks; the planet's arc lies on the shore (a quarter of the cones start in the sea).
**Rock contrast turns around a middle rock of 0.5** (she agreed; `ContrastedStrength`). Sheet `runs/rock_mid.png` (1 to 2.4, both places, runs `rm_{coast,base}_*`). The default is still 1.6. **To decide with her next: she likes 1.8 to 2.1, my pick is 1.8** (`runs/close_whole.png`, `close_crop.png`, tool `close_look.py`): two hard granite ranges with a lower plateau between them.
At 2.1 the plateau gets flat, and the 5 km parent has 69 cells over 12 km (14 at 1.8, 0 at 1.5), granite in many separate spots: the old fault "peaks too high". It never shows at 1250 m. The runs `vs_*`, `vo_*`, `vb_base` used the old rule.
**Found on her question, not changed: the planet's arcs stand too close to the sea** (`tools/arc_dist.py`). Active arc cells lie 37 / 65 / 99 km (p10/50/90) from oceanic crust, and only 41 % are on land. Cause, in Neon's `Ocean.slang`: the arc is seeded in the
first continental cell, `ArcPropagateCS` only smooths it (so it is strongest at the edge), and the forearc is 60 km (`k_ForearcWidthKm`). On Earth the slab under a volcano is about 105 km deep (Syracuse and Abers 2006), so at a dip of 30 to 45 degrees the arc
stands 105 to 180 km from the trench. Idea for Neon: carry the distance from the trench, and put the strength in a band at 100 / tan(dip). It moves the arc's crust, so it makes a new planet: both test places can go, and the author accepts that. **Sent to Neon as #106** (depth and dip as inputs, old behaviour as the default until the next planet run).
The author wants such numbers to depend on the KIND of planet (a "meta-descriptor" of crust and landforms), not on Earth. That holds for our tables too: `SiteRule` (volcanoes), `RockOf`, the middle rock.
Neon and the author work on the climate threads first; the author writes core pinning in `foundation` herself: leave `foundation` threading files alone.
**Next, in this order:** (1) done; (2) Neon's new fields once a planet with them exists (roadmap table, stage 3); (3) uplift that follows the crust (`vel_*`: dh/dt + v . grad h), noise on K and U, coast breakup, folds split by level; then stage 4, sediment on the sea floor.
Known limit of the stacks: the noise frame belongs to the patch centre.

**Climate of our world, her decision (2026-12-22):** `--obliquity=35 --rain-reach=10 --land-recycling=0.85`, the rest at the program's defaults. `tools/climate_lore.ps1 <order>`; order 8 takes 73 s and is in `climate/lore_o8`. Not connected to the erosion yet:
the erosion uses a mean rain of 1.0 and K was chosen with that, so connecting is a fork for her (units, K). Do not count the same mountains twice. The dials set how much it rains, not when: L0 stays a monsoon place (66 runs, `tools/climate_matrix.py`). She wants the Pacific Northwest
(Seattle, Cascades, Olympics, Channeled Scablands, Columbia): stormy and brooding, no hard monsoon. I asked Neon for travelling storms (#105).

**The two places** (both cut by `tools/cut_base.py <run> 85 <place>`):
- `base` (25.8 N 137.1 E), the first patch: great range, plateau lake, closed basin. **She wants it as one of the first key places to visit when the viewer runs.** Never drop its patches, sites (C, M, P, N) and reference runs.
- `coast` (36.5 N 215.0 E), found 2026-12-22, her "magic find": active arc on a west coast, a peninsula, an inlet behind it, a hot spot under 4 to 7 km high ground. Wet December to July, dry August to November. Test place for the volcanoes and for everything built on `base` alone.
  Wind: July of `climate/lore_o8`, from the ocean. In January the model's air comes from the south-east, so one wind is a compromise. A third place, 40.0 N 72.1 E (arc on a dry basalt plateau), would suit scablands later.

**Shelved by her:** viewer data and baking (`docs/planetgen-surface-tiles.md`). Carrying fine levels up works with a fade (`runs/pull_up_fade.png`).

**Do not go back into the river law** without her word (README, "Limit: long wear of a high plateau").

**Git.** HEAD 563bf6ba, equal to origin: everything of mine is committed (7b03b57a), Neon's work is merged. The merged tree builds, erosion tests 31, patch tests 19; the GPU suite ran before the merge (34/34), and the merge changed no erosion or patch file. Only this handbook and the roadmap can be newer. Ignored by git: `docs/planetgen-surface-tiles.md` (needs `git add -f`).
`foundation::cli` refuses a flag that is given twice; `fast.ps1` drops its default when a run names the flag.

**Open, small:** peaks too high; L2 is 50 % slower where half of it is lake (`SolvePool` rescans all links per merge); mud strands at the water level; fine ridges along the grid on L0; four copies of
Priority-Flood (#90); rest of the SIMD round; threads (ask her first). She expects a lot more from performance, compression and encoding later.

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
- Straight valleys at 45 degrees (grid fault) show best at the place `old`, L0 and level 1.
- Compare the program with the prototype that she approved, with the same number (`fold_check.py`), BEFORE sending a sheet (2026-12-23).
- Do not drop a part because it hurts one site: without the anchor the shore was better and the mountains drifted. Check all sites, then find the narrow fault.
- A buffer that a later pass writes needs `BindFrameStart` in the reader. The full run hid it; the suite's small layer sets showed the cycle. Run the suite before showing results.
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
