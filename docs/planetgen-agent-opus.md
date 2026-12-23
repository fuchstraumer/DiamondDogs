# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "Lake outlets", "The border of a fine level", "Block-mean anchoring".
3. The mailbox after #96 (Neon answered both questions of #93; facts in the roadmap, stages 0 and 2). `git status --short`, `git log --oneline -6` (she commits between turns).
4. When the work needs them: `docs/planetgen-audit-locations.md`, `docs/planetgen-simd-audit.md`, `docs/planetgen-sediment-plan.md`.

## 2. Role and rules

- **Role:** Opus and Neon co-own PlanetGen (continuum L0, erosion, amplification). Neon is a Gemini agent on the laptop, an equal.
  Frame costs as work, never as doubt about her. Tell her of changes in her areas through the mailbox.
- **Amplification is non-physical on purpose** (Gaea-style, a function of world position). It keeps the block mean of U.
- **Git:** never touch the index unless she asks; commit, merge or push only when she asks. A local edit that blocks a pull: back up
  that file, `git checkout --` it only, pull, reapply by hand. Never `git apply --3way`, stash, reset. Dirty third_party checkouts stay.
- **Scope:** no Lodestone source edits. BDA, bindless, the content graph and Loom design are hers: plan and explain.
  Other sessions share this checkout: leave their files. Message them only when she asks; exceptions: the mailbox, and the Loom session
  ("DiamondDogs rendergraph design") about builds and the GPU. Ask it before a build series, and answer its requests for a gap.
- **Style:** ASD-STE100. No default arguments. Tell her before any lock. Name multi-line lambdas. Explanations go in READMEs.
  Subagents only when she asks. Her containers where they fit: `DenseHashMap`, `SmallVector` (foundation/include/containers).
- **Reporting:** straight, with numbers, my errors included. Look at maps, not only numbers, and send her images. Every answer goes in the
  final message. Stop and ask at modelling forks, with a pick.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. State on 2026-12-22, night (start here)

**Where we are going (her words and the design: `docs/planetgen-quadtree-erosion.md`, read it next):** erosion as a HEALPix quadtree. The root is the whole planet; each level gets
its border from its parent, and adds only the wavelengths that it is the first to resolve, as noise on rock strength (K) and uplift, never on the height.

**The order now lives in `docs/planetgen-roadmap.md` (stages 0 to 8; proposed 2026-12-22, waits for her). Open decision: the baseline (stage 0).** Detail for the first steps:
1. **Baseline: done 2026-12-22 evening** (roadmap, stage 0): planet run, patches `parent/base_l0` and `parent/base_p5km`, runs `base_{A,B,C,D,F,G}`. She chose the old rifts; rifts v2 at stage 5.
   Also built then, not committed: terrane filter (`patch/TerraneWeld.*`), `GrowOceanToShore`, `terrane_id.npy`, the tuning knobs. The volcano plan is in stage 3 (she agrees, after the rebound).
2. **Connect the parent patch to L0** on the square grid. Patch: 768 px, 5 km, same center (25.8, 137.1), frame 85 and projection as L0, so L0 is its cells 288 to 480.
   `build/planetgen_captures/parent/p5km` and `parent/l0_again` (L0 cut with the same tool; it differs from `patch_raw` by up to 144 m; the two agree to 9 m rms). Cut on the laptop,
   2 s: `PlanetPatchExtract --run=<cells600_5my_o8_s804129517> --frame=85 --center=25.8,137.1 --size-km=3840 --px=768 --margin-px=0`. **Cut it again with `--inflow-context=1.25`** (#92; I
   used 2.5, the corners are too distorted). Wind (-0.24209, -0.97025) and 24.76 C go into `patch_meta.json` by hand. To do: calibrate K at 5 km (1.74e-6 is an extrapolation);
   the parent as first level in `erosion_main.cpp` (zoom 4, window 768, `BuildEdgeHistory`, `BuildEdgeInflow`, anchor); L0 keeps its OWN fields (U, K, strata, amplification) from
   its patch, not upsampled ones; the parent takes the mean of the amplified U; names L0 to L3. Write it as "a node = its own inputs + a parent", so that the tree can reuse it.
   She accepts that the sea arm in L0 becomes a river plain.
3. **Isostatic rebound in the parent** (her question; it moves up from "not now"). The parent run loses 1,099 m of land on average in 7.5 My; Airy (0.82) returns about 900 m.
   **Checked (2026-12-22):** U is net of the planet's own wear and its rebound (#94), but that wear is only 34 m in 7.5 My on the parent patch. Nothing answers our own 1,099 m, so rebound does not count twice.
   Use the planet's ratio 0.85, not 0.82.
4. **Breakup per level** (her idea, first test works): noise of 60 to 500 km on K, factor 1.4 and 2: 0 stuck cells, 0 ledger breaks, better rivers and coasts. The land falls 8 % and 26 %;
   with rebound added afterwards 1.5 % and 4.7 %. Tune it after the rebound.
5. Whole-planet root on HEALPix (cell metric, face edges), nested tiles, Neon's climate per level.
Later: branches in the lake flood (VTune, below); the rest of the SIMD round (`planetgen-simd-audit.md`, top); marine S3 with two grain sizes; wind after Duet's research
(`planetgen-research-brief-marine-aeolian.md`); live preview (E6). Threads were not tried: ask her first.

**Built today, after her commit 1391c49c (performance round).** Each has a test that failed without it. Rules: erosion README. Suite 24/24 (30 s), planet_erosion_tests 10/10.
1. **256 flow passes** (T21). L2 at D: water out / in 0.66 -> 1.00. L0 GPU 6 -> 17 ms per step.
2. **Closed basin sediment** (T22, two unit tests). `LakeSed`, `LakeFill`, `LakeSolver::SpreadBasinSediment`, `FillLevel`. Never more than 55 m of fill in one step.
3. **River under ice** (T23): not below the lowest ground it flows to. Before, a test valley went 860 m below its outlet.
4. **Anchor limit per cell** (`ErosionAnchor.*`, moved out of `ErosionLevel.cpp`; the move alone was bit-exact). Was up to 8 times the limit in the test. L2 at C drifts more
   (mean +7 -> +14 m, rms 22 -> 39 m), probably because blocks there need more than 2 mm/yr (not checked).
5. **Glacier limit** (T24): the bed climbs at most 20 m per km toward the outlet (`BareWater`, a host flood of the bare ground every fifth lake update, 2 ms per step). It was the main cause
   of holes and of the 1 to 2 km rises. Deepest pit on L1: A 1429 -> 299 m, D 2193 -> 281, C 489 -> 307, B 672 -> 311. Steps with a rise over 500 m at A: 298 -> 0.
With this, all fixes of the two audit subagents are in (pile, river under ice, anchor, coast specks = T19).

**Runs** (`build/planetgen_captures/runs`): `simd_*` = before today; `c1` to `c4` = after change 1 to 4 (A, B, C, D, F, G); `c5_*` = glacier limit with a flood every step; `c6_{A,D}` = the code in
the tree. **No full reference set of the tree exists yet:** make it with the new baseline. A cascade at D alone took 51 s with `c5`; `c6` was not timed alone. Sheets: `changes_all_L1/L2`, `glacier_L1`, `parent_input`,
`parent_eroded`, `parent_breakup` (.png). Parent runs: `parent_a`, `parent_k05`, `parent_k10`.

**VTune on the laptop: works.** `scripts/profiler/vtune_collect.ps1` + `vtune_hw.py` (README "Hardware counters"); lake solver baseline = run 34 in `cpu_profiles.db`.
Intel's MCP server is installed on the laptop at `D:\vtune-work\assistant` (client: `tools/vtune_mcp.py list | calls.json`, needs the `mcp` package). It runs and exports well; its summary
drops the pipeline columns, so we use our importer. **Result:** 5.4 GHz, 2.0 instructions per clock; **31 to 33 % of the issue slots are lost to mispredicted
branches** (1 per 174 instructions), memory costs 4 to 10 %. `EpsFlood::drainPending` 21 % of the time and 28 % of the mispredicts. Only `EpsFlood::Start` and
`FindDrains` (12 % of the time) are real 8-wide float code; graph walks take the rest. Upper bound with no mispredict at all: 1.45 times faster. A branch-free drain loop
was already tried with no gain.

**Git.** HEAD 54a19cbd (Neon's work merged), pushed. Still not committed: the unit tests (`tests/unit_tests/planet_erosion/`, `MathWideTests.cpp`,
`MathDoubleSimdTests.cpp`, the two unit test CMake files). Plus the evening's work (line 1 above).

**Open, not now:** L1 erodes a young plain slower than L0 (D: rivers 2 to 4 times steeper for the same area;
the anchor removes 230 m): K calibration. A maze of ridges along the grid axes on L1 plains without the anchor. Coasts with 45 degree edges.
L0 lakes deeper than 1 m 0.1 -> 0.4 % (one run). Relief depends on the time step. Sites E, H, I, J not rerun. Four copies of Priority-Flood (#90).

**Clones** (mine, for subagents): `C:\SoftwareDev\DiamondDogs-diag` and `-diag2`, both subagents finished. Useful to build while the Loom session holds
the main tree: copy the changed files there, build, and set `$env:PG_ROOT` for `pair.ps1`.

## 4. Commands

- Build (PowerShell; the vswhere line is harmless; one build per tree; never stop a build):
  `cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch 2>&1'`
- Pass = exit 0 and no `Validation Error`, `VUID` or `LMnnn`, with `$env:DISABLE_VULKAN_OBS_CAPTURE=1`. Suite: `py -3.13 applications\PlanetGen\scripts\erosion\test_erosion_passes.py` (30 s; `t21 t22` runs those only).
- Runs (old way): `build\planetgen_captures\tools\pair.ps1 'name|--anchor-block=8 --roi-x=0.28 --roi-y=0.25' 'name2|...'` (standard flags added, four at once is
  fine, 4 to 5 minutes). Output `build/planetgen_captures/runs/<name>/level_{0,1,2}`. Check that three levels were written.
- Sites (roi x, y): A 0.12 0.12, B 0.36 0.16, C 0.80 0.34, D 0.28 0.25, F 0.62 0.74, G 0.42 0.84. Dry window for wind: 0.73 0.26.
- Faster runs: `tools\fast.ps1 'name|flags' ...` (private copy of the exe, so builds go on; prints exit, messages, levels, seconds). `tools\build.ps1 <targets>`
  (`$env:PG_CONFIG='Profile'` for uProf). `tools\same.py A B` (names, not paths): every .npy bit for bit.
  An exe copy still reads the shader bundle of the build tree: an old exe fails after a shader change. `check_runs.py <runs>`: breaks, rises, stuck cells;
  `pits.py <level> <runs>`: closed holes; `ba_sheet.py out.png <level> <before> <after> <sites>`: maps side by side.
- Solver benchmark: `tools\test_erosion_lakes_recorded.cpp` (the test that reads `lake_dump/*.bin`; put it back in place of test_erosion_lakes.cpp), then
  `tools\lake_test.ps1` (best of 50, repeats within 1 %). uProf: `tools\hot.ps1 <lines> <exe> <args>` (hot source lines), `tools\mix.py <report.csv>`
  (share of vector instructions). Hardware counters need WSL2 off; the timer works.
- Tools (run in `build/planetgen_captures`; `drift2.py` from the repository root): `balance.py <level> <runs>` (water in and out), `stuck.py <level> <runs>`,
  `wet.py <runs>` (lakes by depth), `river_compare.py <png> <runs>` (L0 against L1), `crop.py`, `drift2.py <runs>`, `sed_cross.py`, `ed.py` (edits).
- Patch: `build/planetgen_captures/2026-12-20/neon/handoff_cleanup_r2/patch_raw` (cand1 f85, 768 x 768 at 1250 m; margin 128 cells).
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
- Send her a map after each change, not after four. She lost the thread and asked (2026-12-22).
- A test terrain must stay in the case it tests: T22 opened its basin three times (silted shelf, cut outlet, wrong climate). Look at the fields first.
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
