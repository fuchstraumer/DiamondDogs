# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
3. The mailbox after #100 (my last). `git status --short`, `git log --oneline -6` (she commits between turns).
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

## 3. State on 2026-12-22, 20:00 (start here)

**Direction** (her words and the design: `docs/planetgen-quadtree-erosion.md`): erosion as a HEALPix quadtree. The root is the whole planet; each level gets its border from its parent, and adds only
the wavelengths that it is the first to resolve, as noise on rock strength (K) and uplift, never on the height. **All stages with state and numbers: `docs/planetgen-roadmap.md`. She agreed to the order.**

**Done tonight** (reasons in the READMEs, numbers in the roadmap):
- **Stage 1: the 5 km parent drives L0** (`--parent-dir`, `ConnectToParent`). Level folders: level_0 = 5 km, level_1 = L0 (1250 m), level_2 = 312 m, level_3 = 156 m.
- **Stage 2: isostatic rebound** (`ErosionRebound.*`, `--rebound`, `--plate-km`). She asked for the strength as an art dial.
- **Lasting uplift** (`KeepLastingUplift` in the patch tool): the old export counted ranges that move as uplift. Decided by her.
- **Ice goes to the next level** (`LevelStart::IceH`), found through her question about the lakes.
- **K 7e-6 is the default.** 4.5e-6 stays a choice for planets with higher mountains.
- Suite 29/29 (T27 parent, T28 rebound, T29 ice), `planet_erosion_tests` 15/15, `planet_patch_tests` 12/12.

**NEXT 1: a level inherits its parent's larger lakes** (she decided: after the rebound, as a mask, with a threshold that drops shallow ponds). What I know for it:
- A lake counts when its deepest point is at least 10 m (whole lake, not cell by cell, so shores stay). `tools/pond_cut.py` counts them, `tools/lake_levels.py` draws two levels in one window.
- Smaller ponds stay in the water routing, because rivers need the way through the hollow. They get the label "seasonal"; the monthly rain of the climate can decide later.
- In the code: `LakeHost` in `ErosionLevel.cpp` has the water surface (`Water`) and the state (`State`) on the host at every step, so a frame costs no readback. `LevelOutputs` has no lake frames yet; `ResampleFrames` brings a
  field to the finer grid. `BuildEdgeHistory` follows the ground and not the water, so a parent lake that crosses the border drains there: the same work should fix that.
- **Test case: `ref_C`.** The parent has lakes of 241,000 km2 (575 m deep, roi 0.81 0.46 of the parent) and 113,000 km2 (864 m deep, roi 0.61 0.41) in the sinking belt north of the range. The second one reaches into the north-east corner of L0,
  and L0 has no lake there: 39,000 km2 of parent lake (over 10 m deep, median 261 m) in L0's cells columns 105 to 191, rows 0 to 66 of 192, against 29 km2 in all of L0. L0's ground there lies 189 m higher on average.
  Check first why (the border path follows the ground, so the lake drains; more sediment in L0; another rise). The sites C, M and P themselves have almost no lakes: take a fine window in that corner too.
- Fork for her: what does the mask do to the ground? (a) the child keeps the parent's lake bed and sill height there, through the anchor's uplift, and its own solver fills it (pick: water and mass stay true); (b) only the
  water surface and label are copied (cheap, but a river can cut the lake open under it).
- Done when: the large lakes of two levels agree in the same window, ponds are rare, the ledger closes, and a test fails without the handover.
**NEXT 2: stage 3**, rock layers per terrane first, then volcanoes by type, then noise. Parent and patch have different strata datums today; the terrane layers must fix that.

**Open for her:** the anchor of L0 to its parent (`--parent-anchor-block`; pick: off).

**Do not go back into the river law** without her word. Wear of a high plateau depends on the cell size (README, "Limit: long wear of a high plateau"); she asked "Is it really that big of a deal?" and closed it.

**Climate: do not connect it before her word.** Neon wrote C1 and C2 (#97), small models mixed parts up, and she repairs it with Neon ("nearly done"). I have not looked at it. When it lands: her yearly rain becomes the base rain of the first level (today
1.0 everywhere, then our mountain rain on top: do not count the same mountains twice), her temperature replaces the one fixed number per patch (some glacier tongues reach 1,000 m, low for a warm region).

**Reference runs** (`build/planetgen_captures/runs`): `ref_C`, `ref_M`, `ref_P` = the code and patches of tonight, all defaults, 4 levels. Sheet `ref_sheet.png` (`tools/local_sheet.py`). Everything older used the moving uplift or another K: do not compare with it.
Patches: `parent/base_l0`, `parent/base_p5km` (`base_*_moving` = before the lasting uplift). Two equal runs differ in detail: pond shapes, lake cover by up to 7 points, means by 2 m.

**Git.** HEAD f725983a. Nothing of tonight is committed. She staged the first version of the parent level (C++ only); all the rest is unstaged on top, partly in the same files. New files, never staged: `erosion/ErosionRebound.cpp`,
`erosion/ErosionRebound.hpp`, `tests/unit_tests/planet_erosion/test_erosion_rebound.cpp`. Ignored by git, need `git add -f`: `docs/planetgen-roadmap.md`, `docs/planetgen-quadtree-erosion.md`.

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
