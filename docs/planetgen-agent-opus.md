# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "Lake outlets", "The border of a fine level", "Block-mean anchoring".
3. The mailbox after #98 (Neon answered both questions of #93; facts in the roadmap, stages 0 and 2). `git status --short`, `git log --oneline -6` (she commits between turns).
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

## 3. State on 2026-12-22, late night (start here)

**Direction** (her words and the design: `docs/planetgen-quadtree-erosion.md`): erosion as a HEALPix quadtree. The root is the whole planet; each level gets its border from its parent, and adds only
the wavelengths that it is the first to resolve, as noise on rock strength (K) and uplift, never on the height. **All stages, with their state: `docs/planetgen-roadmap.md`. She agreed to the order.**

**Done today:** stage 0 (baseline planet, patches, knobs) and stage 1 point 1 (one K for every cell size, rain that follows the parent, the trough's rim). Rules and reasons: erosion README ("One K for every
cell size", "Rain of a fine level", "Tuning knobs", "Sediment transport S1") and `applications/PlanetGen/patch/README.md` ("Small terranes", "Rims of closed basins").

**NEXT: the parent level drives L0 (she gave the go for after the compaction).** What I read in the code for it:
- `erosion_main.cpp` runs one patch as level 0 and makes each child with `UpsampleCascadeLevel` (a window of the parent, everything upsampled). The new case: a child with its OWN patch folder. Write it as "a node =
  its own inputs + a parent", because the quadtree needs exactly that.
- Parent: `parent/base_p5km` (768 x 768, 5 km). L0: `parent/base_l0` (768 x 768, 1250 m, 960 km). Same center and projection, so L0 is the parent's cells 288 to 480 (zoom 4, window 192 cells). A parent run takes about 16 s.
- L0 keeps its own start height, U, K, strata, ocean, amplification. From the parent it takes `BuildEdgeHistory` (border ground), `BuildEdgeInflow` (water, sediment; replaces the static `edge_inflow_m2`),
  `BuildRainHistory`, and `ParentDxM`. These need only the parent's frames and the two origins, so they should work as they are: check the origins (`origin_x_m` is 0 in both patches today; L0 lies at 1440 km in the parent).
- L0 covers the whole run, so the parent must record its frames from step 0. Today `RecordFromStep` must be at least 1 and also makes `NextStart`, which such a child does not need.
- Level numbers shift: `GlacialFirstLevel`, `levelSpanYr`, `FinePerturbM / lvl`, the folder names. Names L0 (5 km) to L3 (156 m).
- The parent takes the mean of the amplified U. The amplification is a function of the position: check that both patches use the same world position.
- Forks for her: does L0 get the block-mean anchor to the parent? (pick: first run without it and look at the drift.) Is the anchor to compare rivers with rivers? (pick: yes, as its own step.)
- Done when: the river that crosses the L0 border carries the parent's water and sediment, the ledger closes, no stuck cell at the border, and a map shows L0 inside its parent. Test T27 with a small pair of patches.

**After it:** stage 2, rebound in the parent. Facts: the planet's uplift does not hold the rebound of our erosion (#94; the planet's own wear is 34 m in 7.5 My, ours 1,099 m), ratio 0.85, pick = a stiff plate
(elastic thickness 40 km), look at K again afterwards. Then stage 3: terrane layers, volcanoes by type, noise.

**Climate (Neon, #97):** C1 and C2 are written (`applications/PlanetGen/climate/`, library `planet_climate`, CLI `PlanetClimate`), tests 20/20 on her machine, not committed, and I have not looked at it. Outputs per cell: yearly and monthly rain
in m/yr, temperature, flood share, aridity. When it lands: give the erosion her yearly rain as base rain (today: 1.0 everywhere on the first level, then our mountain rain on top). Do not let both rain on the same mountains.

**Reference runs** (`build/planetgen_captures/runs`): `new_{A,B,C,D,F,G}` = the code in the tree. `base_*` = the same planet with the old river law. Level 1 against level 0, mean: A +5, B +2, C +9 (was +102), D +23 (was +3), F +8, G 0 m.
Sheets: `new_L0`, `new_six`, `one_k`, `baseline_inputs`, `terrane_weld_fixed`, `volcano_ground` (.png). Two equal runs differ in detail: lake cover by up to 7 points, means by 2 m.

**Git.** HEAD 54a19cbd, pushed. STAGED by her: the evening's first part (terranes, coast, knobs). UNSTAGED on top, partly in the same nine files: river law, rain, rims, all tests. Never staged so far:
`patch/BasinRim.*`, `tests/unit_tests/planet_patch/test_planet_patch.cpp`, `tests/unit_tests/planet_erosion/`, `MathWideTests.cpp`, `MathDoubleSimdTests.cpp`, two unit test CMake files. She may commit before you are back.

**Open, small:** why D drifts more (+23 m); fine ridges along the grid on level 0; sediment that leaves a closed basin once its floor has silted up to the rim (T22, 6 to 17 %, old and new law); the headwater law is 24 % too high in steady terrain at large K;
sites E, H, I, J not rerun; four copies of Priority-Flood (#90); lake flood branches (31 to 33 % of issue slots lost, bound 1.45 times faster; VTune on the laptop works, `scripts/profiler/README.md`); rest of the SIMD round
(`planetgen-simd-audit.md`); threads (ask her first). `calibrate_coarse.py` has no use any more except as a check.

## 4. Commands

- Build (PowerShell; the vswhere line is harmless; one build per tree; never stop a build):
  `cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch 2>&1'`
- Pass = exit 0 and no `Validation Error`, `VUID` or `LMnnn`, with `$env:DISABLE_VULKAN_OBS_CAPTURE=1`. Suite: `py -3.13 applications\PlanetGen\scripts\erosion\test_erosion_passes.py` (30 s; `t21 t22` runs those only).
- Sites (roi x, y): A 0.12 0.12, B 0.36 0.16, C 0.80 0.34, D 0.28 0.25, F 0.62 0.74, G 0.42 0.84. Dry window for wind: 0.73 0.26.
- Runs: `build\planetgen_captures\tools\fast.ps1 'name|--anchor-block=8 --roi-x=0.28 --roi-y=0.25' ...` (three at once: 80 to 90 s; private copy of the exe AND its shader bundle, so builds go on; prints exit, messages, levels, seconds).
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
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
