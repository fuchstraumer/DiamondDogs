# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
3. The mailbox after #103 (my last). `git status --short`, `git log --oneline -6` (she commits between turns).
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
- **Style:** ASD-STE100. No default arguments. Tell her before any lock. Name multi-line lambdas. Explanations go in READMEs.
  Subagents only when she asks. Her containers where they fit: `DenseHashMap`, `SmallVector` (foundation/include/containers).
- **Reporting:** straight, with numbers, my errors included. Look at maps, not only numbers, and send her images. Every answer goes in the
  final message. Stop and ask at modelling forks, with a pick.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. State on 2026-12-22, 22:30 (start here)

**Direction** (her words and the design: `docs/planetgen-quadtree-erosion.md`): erosion as a HEALPix quadtree. The root is the whole planet; each level gets its border from its parent, and adds only
the wavelengths that it is the first to resolve, as noise on rock strength (K) and uplift, never on the height. **All stages with state and numbers: `docs/planetgen-roadmap.md`. She agreed to the order.**

**Done tonight** (reasons in the READMEs, numbers in the roadmap):
- **Stage 1: the 5 km parent drives L0** (`--parent-dir`, `ConnectToParent`). Level folders: level_0 = 5 km, level_1 = L0 (1250 m), level_2 = 312 m, level_3 = 156 m.
- **Stage 2: isostatic rebound** (`ErosionRebound.*`, `--rebound`, `--plate-km`). She asked for the strength as an art dial.
- **Lasting uplift** (`KeepLastingUplift` in the patch tool): the old export counted ranges that move as uplift. Decided by her.
- **Ice goes to the next level** (`LevelStart::IceH`), found through her question about the lakes.
- **K 7e-6 is the default.** 4.5e-6 stays a choice for planets with higher mountains.
- Suite 29/29 (T27 parent, T28 rebound, T29 ice), `planet_erosion_tests` 15/15, `planet_patch_tests` 12/12.

**Inherited lakes: done** (erosion README, "Inherited lakes"; T30, unit tests 20/20, suite 30/30). Her choice: bed and sill, not only the water.
- Three parts: the border stands at the parent's lake level (`EdgeInflow.y` on border cells), the ROCK under the lake and its rim follows the parent (`LakeBedController`), `--lake-min-depth` (10 m) splits lakes from seasonal ponds (`lake_kind.npy`).
- My first version held the ground (top of the mud). It pushed the floor down under each new delta: twice the sediment, holes of 1,200 m. Hold the rock.
- L0 had 12 km2 of the parent's lake, now 93 % of its cells, the same level; sediment 658 against 664 m. The next levels share 81 and 86 %. Sheet `runs/ref3_lakes.png` (`tools/lake_pair.py`: two levels in one window, `lake_kind`).
- **Mud under lakes: done** (her idea: push it flat; README, "Mud under lakes"). `SpreadLakeMud`, dial `--lake-mud` (0 off, 1 default). I made it a rate, so deltas still grow. It fixed pits of 960 m between flat causeways.
- **The block anchor had two faults**, found on the new site N: it fought the lake controller (now it leaves out blocks with a held lake), and on plains it put the whole correction on bumps of a few metres (`AnchorWeight`, even under 300 m of relief).
  I first wanted to drop the anchor: wrong, without it C drifts by -176 m and gets 7 ledger breaks. Keep `--anchor-block=8`.
- Known, not fixed: L2 is 50 % slower where half of it is lake (`SolvePool` rescans all links per merge of a rounding pit); thin mud strands at the water level mark old river paths across a lake.
- Sediment counts 2200 kg/m3 in the rebound now, rock 2800 (she asked for it). The parent's lake got 114 m shallower.
**Surface tiles** (her question: carry fine levels up for the orbit view, and package a planet for the viewer): proposal in `docs/planetgen-surface-tiles.md`, **shelved by her**: first the work that gets us to that detail. `runs/pull_up_fade.png` shows the carry-up with a fade.
Neon's five hooks for rock layers are in #102, my order of use in the reply (#103).

**NEXT: connect the climate or stage 3, her choice. Stage 3**, rock layers per terrane first, then volcanoes by type, then noise. Parent and patch have different strata datums today; the terrane layers must fix that.

**Open for her:** the anchor of L0 to its parent (`--parent-anchor-block`; pick: off).

**Do not go back into the river law** without her word. Wear of a high plateau depends on the cell size (README, "Limit: long wear of a high plateau"); she asked "Is it really that big of a deal?" and closed it.

**Climate is ready (her word) and pulled, not connected yet.** Cached: `build/planetgen_captures/climate/f85_o7` (order 7, 51 km cells, enough for now: order 6 and 7 agree, correlation 0.98 to 0.99). `tools/climate_orders.py` reads it on our windows.
- **Order 8 does not converge**: the cap of 120 solver iterations is hard-coded in `climate_main.cpp`. The time grows 8 times for 4 times the cells, so the iterations double per order: the multigrid preconditioner loses its strength. That is the performance problem to look at first (`SphereSolver.cpp`). Neon's code: she decides who does it.
- **The L0 window is a desert there: 0.06 m of rain a year (parent window 0.24, all land 0.48).** The erosion runs with a mean rain of 1.0 today, and K was chosen by eye with that. Connecting changes the wear by about sqrt(rain): bring it to her as a fork (units and K) before connecting.
- **Tilt sweep** (order 6, `climate/tilt`, sheet `climate/tilt_sheet.png`, `tools/tilt.py`): L0 rain 0.03 / 0.07 / 0.15 / 0.10 / 0.22 / 0.24 m/yr at 10 / 23.45 / 30 / 50 / 75 / 90 degrees, one summer monsoon. The coast south-west of L0 gets 1 to 2 m at today's tilt. Tilt 0 does not converge.
- **Neon works on it now** (the author, 22:00): solver errors, light performance, then the markers I asked for (volcanic information, crust velocity and divergence per frame). My numbers went to her as #101. Do not touch the climate code meanwhile.
- Older note:  She says it needs to get much faster. First timing, frame 85: order 6 10 s, order 7 81 s, so 8 times the time for 4 times the cells; ocean, wind and temperature (m2) take 82 %, rain (m3) 18 %. At that rate order 10 takes about 11 hours. Not profiled. `planet_climate_tests` 20/20. Older note: Neon wrote C1 and C2 (#97), small models mixed parts up, and she repairs it with Neon ("nearly done"). I have not looked at it. When it lands: her yearly rain becomes the base rain of the first level (today
1.0 everywhere, then our mountain rain on top: do not count the same mountains twice), her temperature replaces the one fixed number per patch (some glacier tongues reach 1,000 m, low for a warm region).

**Reference runs** (`build/planetgen_captures/runs`): `ref3_C`, `ref3_M`, `ref3_P`, `ref3_N` (new site, lake shore, roi 0.80 0.17), 4 levels, all defaults, 0 breaks. Sheets `ref3_sheet.png`, `ref3_lakes.png`. `ref_*` and `ref2_*` are older states of the code: do not compare with them. `tools/drift3.py <runs>`: each level against the one above.
Patches: `parent/base_l0`, `parent/base_p5km` (`base_*_moving` = before the lasting uplift). Two equal runs differ in detail: pond shapes, lake cover by up to 7 points, means by 2 m.

**Git.** HEAD 9a8185fb (pulled 2026-12-22 night on her word: climate is in the tree). The whole round of parent level, rebound and lasting uplift is STAGED, on her request, not committed. New work goes on top, unstaged.

**Open, small:** single peaks too high (9 km in L0 at K 7e-6); L0 stands 250 to 390 m above its parent; rounding in the creep at 156 m on very high ground (1 to 24 ledger breaks, 1 to 3 cm per run); fine ridges along the grid on L0; the
headwater law is 24 % too high in steady terrain at large K; `origin_x_m` is written by hand (`cut_base.py`); four copies of Priority-Flood (#90); lake flood branches (bound 1.45 times faster); rest of the SIMD round (`planetgen-simd-audit.md`); threads (ask her first).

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
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
