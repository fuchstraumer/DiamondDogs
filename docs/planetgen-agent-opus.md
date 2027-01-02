# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file (section 3 has the state and the next work), then `docs/planetgen-roadmap.md` (all stages in order) and `docs/planetgen-quadtree-erosion.md` (where we are going). `applications/PlanetGen/erosion/README.md`: "A level is its own inputs plus a parent", "The border of a fine level", "Isostatic rebound", "Lakes S2", "Lake outlets".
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
- **Style:** ASD-STE100 lite (see `.github/copilot-instructions.md` and `CLAUDE.md`). No default arguments. Tell her before any lock. Name multi-line lambdas. Explanations go in READMEs.
  Subagents only when she asks. Her containers where they fit: `DenseHashMap`, `SmallVector` (foundation/include/containers).
- **Reporting:** straight, with numbers, my errors included. Look at maps, not only numbers, and send her images. Every answer goes in the
  final message. Stop and ask at modelling forks, with a pick.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. State (2026-12-30): start here

Older checkpoints are in `docs/planetgen-agent-opus-log.md`, newest first. Search it when you need a decision or a number; do not read all of it.

### START HERE: step B, fast, the side thread is the wall (2027-01-01, 18:14)

- **Steps:** A (stable) is done. B (fast): 22.6 → about 17.5 ms per step at order 8, seed 606. Then the last check, C lock, D tidy, E erosion (`docs/planetgen-finish-line.md`, top).
- **Staged by her:** C-PERF-07 and C-PERF-08. The code in the tree is exactly that: `bin/rap1` and `bin/rap2`, 77 unit, 41/41 physics, same bits. **Not staged:** only notes (card C-PERF-09, the crash trap in C-PERF-08, this block).
- **CPU waits tried and taken out** (C-PERF-09): one wait per solve gives nothing in a normal run.
- **Paused 2027-01-01, evening:** other agents build and run on this machine (bindless for the engine core). Before the first build or GPU run, ask her if the machine is free.
- **Next, she said yes ("full permission to explore that"), for 2027-01-02:** the side thread. It works 71 ms per update, and the main thread waits for it in almost every update. With rivers and waves off the same GPU work takes 15.9 ms per step, not 17.5. Largest parts: `FloodLand` 17.7 ms, `SolveRivers` 13.4, `SolveSeaMud` 9.3, `UpdateVolcanoes` 8.9. Volcanoes and waves do not need the rivers, so they can run beside them. One more thread is allowed for this: hand the work over through an atomic, as `SideThread` does, no locks. Measure waves first (not timed yet). Prove the bits, then `loop606.py` and `nsys_side.py`. After it, B is done: last check (ask first, about 20 minutes of GPU).
- **Her steer:** do not spend effort on faults that only show with dozens of programs at once.
- **Crashes with many programs at once:** a limit of the driver at about 39 programs, not our code and not memory.
- **Not checked:** whole histories, order 9 (memory and time).
- **New tools:** `startup.py`, `mem_peak.py`, `crash_many.py`, `iters.py`, `free_side.py`, `solve_list.py`. Test programs of today to delete after her yes: `bin/par1`, `par2`, `rap2`, `skip1` to `skip3`.

### Before: step B, fast, parallel scopes are in (2027-01-01, 17:29)

- **Steps:** A (stable) is done. B (fast): 22.6 → about 17.8 ms per step at order 8, seed 606. Then the last check, C lock, D tidy, E erosion (`docs/planetgen-finish-line.md`, top).
- **Done, not staged:** card C-PERF-07, `SphereMgSetup.cpp`. `bin/par2` = the tree: same bits, 75 unit, 41/41 physics, validation clean. Set-up 3.39 → 3.24 ms per step.
- **Next, my pick, waits for her word:** A P and R A P (`GalApCS`, `GalRapCS`), 1.9 ms per step. Each output block searches its whole row again. Guess: 0.5 to 1 ms.
- **After that:** waits for the solver's readback, GPU idle 0.3 to 0.5 ms per step in the traces, not proven in a normal run (the batch times of Nsight Systems do not add up). Idea: `RunIf` on the done flag, so that the CPU sends the next groups without waiting. Level 0 sweeps, 2.8 ms (guess: 0.5 ms).
- **New tools:** `setup_sum.py`, `setup_list.py`, `step_list.py`, `gap_sum.py` (all take the json of `tr.sh`). `nsys_idle.py` is not reliable.
- Rules, other tools and test runs to delete: the next section. Add `runs/perf/valid_par2`, `bin/par1` and the traces `tpar1`, `tpar2`, `tfast6` to that list.

### Before: step B, fast, waits for Loom (2027-01-01, 15:40)

- **Steps:** A (stable) is done. B (fast): 22.6 → 17.8 ms per step at order 8, seed 606. Then the last check, C lock, D tidy, E erosion (`docs/planetgen-finish-line.md`, top).
- **Committed by her:** land bits, mapped buffers. **Not staged, mine:** card C-PERF-06 (packed frame weights, `GalBottomCS`, shorter restriction lists) and the naming fix in `scripts/profiler/action_profile.py`. New file `Sphere/Bottom.slang`. `bin/fast6` = the tree.
- **Loom is the next step.** She goes to the Loom agent herself: independent passes of a sequence must be able to overlap (no barrier between them). Our part after it lands: in `BuildMgSetupGroup`, put `GalInvertCS`, `GalSmoothInvCS` and `GalPackHalfCS` of all levels in one parallel scope. Known gain: 0.29 ms per step for the inversion alone. Then look for more with `trace_slices.py` (parked waves = a barrier).
- **Her word on the order:** side thread later, "let's run into the wall that makes us need it to go faster first". It needs 71 ms, and an update comes about every 85.
- **Other targets:** level 0 sweeps and residual, 2.8 ms per step: the matrix columns are a third of what they read, and most could be computed from the cell number (guess: 0.5 ms). Waits for the solver's readback at the end of a solve: gaps of 0.14 to 0.6 ms in the traces, not checked in a normal run.
- **Her rules:** clang-cl only, never MSVC unless she asks. Keep sound changes even when the gain is small, if the physics stays; take out what only adds work. No stopwatches. Rounding may change; prove it.
- **After B:** whole histories with random controls, 12 at order 7 and 2 at order 8, about 20 minutes (ask first).
- **Tools:** `loop606.py <bins>` (ms per step; run it alone), `tr.sh <bin> <label> [42]` (trace, names, V-cycle table), `trace_gaps.py`, `trace_slices.py`, `trace_time.py`, `trace_lone.py` (run these four from the repository), `hot_lines.py <db> <shader>`, `cycles.py`, `nudge.py`, `same2.py`, `phys.sh`, `nsys606.py`, `nsys_update.py`, `nsys_side.py`.
- **Trap, three times in one day:** never `py -` with a heredoc or `/dev/null`: it hangs. Write a file.
- Test runs of today are in `runs/stable`, `runs/perf`, `runs/nsys`, and `bin/v1` to `v3`: delete after her yes.

### Before: step B, fast, second half (2027-01-01, 14:20)

- **Steps:** A (stable) is done and accepted. B (fast) is half done; then the last check, C lock, D tidy, E erosion (`docs/planetgen-finish-line.md`, top).
- **Done in B:** card C-PERF-05. Order 8, seed 606: 22.6 to 18.8 ms per step. `bin/fast4` = the tree: 75 unit, 41/41 physics, no validation messages, 16 random planets at order 7 start without a stop. **Not checked:** whole histories, order 9.
- **Her bar for B:** no intentional change of the model. Rounding may change; prove that it is rounding (`tools/nudge.py`, `same2.py`).
- **Her rule:** sampling and timelines (uProf, Nsight), no stopwatches in the code. The Profile build works again (basis wrote one `basisu.exe` for three configurations).
- **Done after that (15:10), not staged:** readback and upload buffers stay mapped (`MappedBuffer`), stage 1 of the RhiResources follow-up. `bin/fast5` = the tree: same bits, 75 unit, 41/41 physics, validation clean, MSVC checked. Loop time does not move (18.3 both). It needs her staged RhiResources change. Erosion and climate (stages 2 and 3) are not done: erosion is parked, climate is Neon's.
- **Next, my pick, waits for her word:** (1) small levels of the V-cycle, 566 dispatches under 30 us, 4.0 ms per step; (2) the side thread (71 of 88 ms per update, `FloodLand` and `SolveRivers` first), or a faster GPU gains nothing below 15 ms; (3) big sweeps, 7 ms; (4) snapshot and second upload buffers, at most 0.55 ms per step.
- **After B:** whole histories with random controls, 12 at order 7 and 2 at order 8, about 20 minutes (ask first).
- **Tools:** `loop606.py <bins>` (ms per step; first run of a new program is cold), `runs/stable/solo.py`, `trace606.py <bin> <label>` then `scripts.profiler.action_profile`, `trace_step.py`, `trace_bubble.py`, `side_folded.py`, `nsys606.py` (she starts it with `sudo`), `nsys_update.py`, `nsys_side.py` (waits for the side thread).
- Small test runs of today are in `runs/stable`, `runs/perf`, `runs/nsys`: delete after her yes.

### Before: tectonics look is closed, stability next (2027-01-01, 13:25)

- **Step A, stable, done (2027-01-01).** Card C-STAB-01. `bin/stable1` = the tree: 75 unit, 41/41 physics, same bits as `bin/arcs2`, MSVC all pass. Seed 202 solves, 110 random planets solve, `worn_km`, `--dump-groups` and the three MSVC tests are fixed.
- **Accepted by her:** budget rounding and the rest of the list. **Now step B, fast.** After it, as the last check: whole histories with random controls, about 20 minutes (`tools/safe_controls.py`).
- **Captures cleaned on her word: 1.2 TB freed.** Most old runs named in these notes are gone. Left in `build/planetgen_captures`: `chosen`, `keep/7177`, `farewell`, `runs/tiles`, `parent`, `bin`, `tools`, Earth data, climate files, `runs/controls/rim8_pin_{606,7177}` (today's recipe, order 8), `2026-12-24/cells600_5my_o8_s804129517_worn` (the farewell planet). `saved/` has the settings of each run (`commands.txt`, `runs/`), films and a dated picture album for her article: never delete it.
- To remake an old planet: its line in `saved/commands.txt` with the program in `bin/`. Planet files moved to `saved/runs/...`; `runs/controls/files` is still there. Delete finished trial runs at the end of each session, after her yes.

- **Her word:** she likes 7177 with the recipe (v0) more than with drift and soft crust ("one big samey range"). She feels we go in loops and wants to close the design and go on to erosion and amplification. Long GPU runs block her machine ("brutal and wasteful").
- **Next:** steps A to E at the top of `docs/planetgen-finish-line.md`: stable, fast, lock, tidy, erosion. Judge planets by eye first, tables second. Do not offer look changes, and do not strip the trials.
- **Decided:** keep the recipe as it is. No more trials of the look of ranges, rims or insides. New ideas go to the backlog. Plate drift is rejected (C-MANTLE-16).
- **Recipe with uneven arcs is built and tested:** `bin/arcs1`, 75 unit, 39/39 physics, same bits as `bin/pin3 --arc-pauses=1`. `bin/arcs2` = the tree with the neighbor refactor, same bits, 39/39. MSVC builds, 75 unit; three foundation tests fail there (two Lerp, one memory limit); `MathWide.LerpMatchesStd` also fails at HEAD.
- **Neighbor indices:** `math::LoadInterleaved4` for ints (new) in Mud, Waves, SeaMud and CellSplit. A strided gather is slower than scalar on her CPU.
- **Rule for runs from now on:** ask before GPU work over about five minutes, say how long it takes, and run it when she is away.
- Not staged by Opus.

### Before: plate drift with a softer crust (2027-01-01, 10:56)

- **Her word:** uneven arcs are in ("clear improvement, but the prevalence also reads as too high"). `ArcPauses = 1` is written in `WriteEarthlikeRecipe` and `test_controls.cpp`. **Not built and not tested yet:** another agent was changing `MathWide.hpp` names to `Batch.hpp` in the same tree. First ask her if that is done, then `take.ps1`, all tests, and compare the recipe with `bin/pin3 --arc-pauses=1` bit for bit.
- **Her two questions, answered by measuring (order 7, same cells as Earth):**
  - Edges: arc lava makes 13 of the 17 extra points of rims, coast ranges 3. Half the lava helps little.
  - Insides are too calm, she is right: 64 % flat, Earth 47 %. 57 % before this week, mostly from the stiff crust of the middle recipe; quiet coasts and uneven arcs added the rest.
- **Lead:** `--plate-drift=0.8 --argand=0.6 --trait-span=2.5` on the new recipe: rims 28 % (Earth 27), flat inland 57 %, fewer V-cycles (48 against 64). Against it: mean land 1.25 km and 20 % of the land over 2 km, too high. Table in C-MANTLE-16, picture `runs/controls/drift_o7.png`, runs `rim_d_soft_*`, `rim_d_stiff_*`, tools `edge_runs.py`, `inside4.py`, `borders.py`, `rim_age4.py`.
- **Next, on her yes:** find the crust between soft and stiff with drift on (argand 0.35 to 0.5, trait-span 2.5 to 3.5), 4 seeds first, then 8 and order 8. Check: ranges and coasts, one large continent, coast ranges, resume and physics tests with drift on, MSVC. The ends of Relief may need new numbers.
- **Then, her idea:** Volcanoes as the ring of fire slider: at 1 coasts wake easily (quiet coast 0), at 0 they are hard to wake. No new number.
- **Her rule:** SIMD kernels use `math/Batch.hpp` with `k_FloatLanes` / `k_DoubleLanes`, not `MathWide.hpp`. Do not hunt for old uses.

### Before: uneven arcs built overnight (2027-01-01, 01:30)

- **Her wish:** uneven arcs, "a moonshot", "one of my bugbears for ages". Built as `--arc-pauses=F` (0 = today, bit for bit), card C-ARC-08, test C39, `bin/pin3` = the tree, 75 unit, 39/39 physics, no validation messages. MSVC and order 9 not checked. Not in the recipe yet, nothing staged by me.
- **Pick:** 1 in the earthlike recipe (`WriteEarthlikeRecipe`, `test_controls.cpp`). Half the arc lava on top adds little; leave it.
- **Pictures** in `runs/controls/`: `arcs_606_o8.png`, `arcs_7177_o8.png`, `arcs_lava.png`. Runs `rim_pinlong_<8 seeds>` (order 7), `rim8_pin_{606,7177}`, `rim8_none_606`. Tools `borders.py <4|8> <pattern>...` (rims against Earth), `lava_even.py`, `rim_runs.py`, `rim_runs8.py`.
- **After her choice:** step 5 of the finish line, settle the last trial settings.

### Before: quiet coasts taken, rims next (2027-01-01, 00:40)

- **Her word:** v2 (40). In the earthlike recipe with `--trench-scrape=1`, since the pictures she chose had both. `bin/quiet3` = the tree, 73 unit, 38/38 physics (C37 runs with quiet coast 0, it tests the coast range alone).
- **She still sees a border of mountains on every continent.** Measured: she is right, the cause is arc lava (numbers in C-ARC-07). Tools `rim_made.py`, `rim_age.py`, `rim_runs.py`; picture `rims_o7.png`.
- **Pick, waits for her yes:** half the arc lava (`k_ArcRate` middle 0.85 to 0.425, the whole span of Volcanoes moves with it). Rims 44 to 35 % on 4 seeds, arc islands unchanged, land over 2 km 12.7 to 11.2 %. If still too many: uneven arcs along a coast.

### Before: quiet coasts built as a trial (2027-01-01, 00:10)

- **Built:** `--quiet-coast=V` (km/My, 0 = today, bit for bit), card C-ARC-07, test C38, `bin/quiet2` = the tree, 73 unit, 38/38 physics, no validation messages. MSVC and order 9 not checked. Written after her staging of the coast ranges, not staged: seven code files and the docs have a second, unstaged part.
- **Result, 8 seeds, order 7:** active coast 54 / 40 / 30 % at 0 / 24 / 40. Ranges beside trenches stand out more, quiet coasts are flatter, arc islands 9 to 7, land -1.8 points at 40. Order 8, 7177: coast ranges stay.
- **Pick:** 40 in the earthlike recipe, with `--trench-scrape=1`. Her choice is open for both.
- **Not measured:** whether a trench starts again outside a docked plateau (matters for Washington).
- **Pictures** in `runs/controls/`: `quiet_o8.png`, `quiet_where_o8.png` (red = active), `quiet_o7_606.png`, `quiet_o7_5150.png`. Tools: `quiet_runs.py`, `quiet_coasts.py`, `quiet_map.py`, `rims4.py`, `same.py <bin> <bin> <My>` (bit for bit). Runs: `q_quiet2_{24,40}_o7_<8 seeds>`, `q_quiet2_{24,40}_o8_7177`.
- **Trap:** never search all of `runs/` with grep, it is far too large.

### Before: quiet coasts, the question (2026-12-31, 23:40)

- **Her yes, next: make quiet coasts harder to wake up.** She asked why every continent has a rim of mountains.
  - **Measured:** 7177, order 8: a plate sinks under 47 to 63 % of our ocean coasts at any moment; 8 seeds, order 7: 58 to 77 % of the coasts carry over 3 km of arc lava at 445 My. Cause: any coast with over 12 km/My of approach is a trench at once (`k_SubductionMinSpeedKmPerMy` in `OceanStepCS`, `SlabStepCS`, `SeaMudTaken`, forearc loss).
  - **Idea, not tried:** a quiet coast needs a stronger push to start than a trench needs to go on. One number, 0 = today. `Sphere.Slab.w` already remembers the length that sank, is handed on when a margin moves, and dies away. Watch: with no trench at all at the start of a run, something must start the first ones.
  - **Check:** share of coasts where a plate sinks (`tools/rims2.py`, needs checkpoints), lava on coasts (`rims3.py`), then ranges AND coasts by eye, chaos control, that trenches still start, and the coast ranges stay (`two_ridges.py`, `find_washington.py`). Earth's share of quiet coasts is from memory; look it up, compare as a ratio.
  - **Runs to start from:** `runs/controls/sc_scrape5_1_o8_7177` (checkpoints every 50 My), `sc_scrape5_1_o7_<8 seeds>` (every 200), `plat_n10_<seed>` and `sc_scrape1_0_o8_7177` without coast ranges.
- **State:** `bin/scrape5` = the tree. 73 unit, 37/37 physics. MSVC not checked. Plowing plates committed by her (`ed5861d6`). Coast ranges and uneven plateaus staged by her, in review. README, HISTORY (C-ARC-06, C-MARK-03) and this note written after her staging, not staged.
- **Open for her:** `--trench-scrape` is 0 by default and not in the earthlike recipe; my pick is 1 in the recipe (all runs above used 1). Step 4 of the finish line (discs) is done unless she sees one.
- **Backlog for Washington:** plateaus born at sea during the run (today almost none), deeper trough, rock family of accreted rock, sparse island arcs.
- **Words:** sediment at sea, accreted rock on land. Not mud.

### Before: round discs at the start, step 4 (2026-12-31, 20:10)

- **Measured and tried (2026-12-31, night), waits for her choice:** 68 of 80 discs dock by 100 My (median 31), by 445 My none is loose; one still shows (7177, order 8). Without discs only basalt on land changes (7.4 to 6.5 %). **Trial in the tree, not staged:** uneven outlines (`SeedTerranes`, `k_PlateauWarp*`, `TangentAt`), `bin/plat1`, 70 unit, 36 physics tests. 10 of them: no change of the map beyond chance. 24: coast +10 +- 3 %, land over 2 km 13.0 to 10.6 % of land. Count in the recipe still 10.
- **Coast ranges from trench mud, trial (2026-12-31).** `--trench-scrape=F` (0 = today, bit for bit in 37 fields at order 7). `SphereSeaMud.cpp` takes the trench share (0.3) of the wear down the rivers and over the shelf to the sea floor, in a fan of 300 km (a guess). `SeaMudStepCS` carries it with `FloorFlow` (`Sphere.SeaMud`). `OceanStepCS` takes mud x speed at trenches into `ArcOut.w`. `ScrapeGrowthAt` lays it where the plate is 36 km deep; booked as negative subducted crust. Her idea: the mantle decides where the mud goes; the first version gave every trench of a continent the same and made an even rim. `bin/scrape3` = the tree, 72 unit, 37/37 physics (new C37). MSVC not checked.
  - **Measured at F = 1, order 7, 8 seeds, 300 to 445 My:** ground 100 to 250 km from a trench over 0.5 km high 29 to 40 %; land +1.1 +- 0.6 points, crust over 45 km 3.1 to 3.9 %, arc islands unchanged.
  - **Both faults fixed (night to 2027-01-01), her yes; `bin/scrape5` = the tree, 73 unit, 37/37 physics.** Her idea: a closed sea (under 0.5 % of the planet, a guess) gets no ocean sediment, found on the CPU (`FindOceans`). The pile stops at friction / (density x gravity x sine of the dip), 15 MPa (Lamb 2006, abstract only: 7 to 15 MPa holds up at most 2.5 km). `bin/scrape4` had a fade over the whole height and was too weak. Trench coasts over 4.5 km at order 8: 10.2 to 0.1 %. Middle trench coast 1.3 km (0.4 without).
  - **Words (her wish):** sediment on the sea floor, accreted rock on land, not mud. The code still says Mud.
  - **Why all continents have rims (she asked, measured, not fixed):** at any moment a plate sinks under 47 to 63 % of our ocean coasts (7177, order 8, 50 to 445 My), and by 445 My 58 to 77 % of the coasts carry over 3 km of arc lava (8 seeds, order 7). Any coast with more than 12 km/My of approach turns on at once. Proposal: a quiet coast needs a stronger push to start than to go on (one number, 0 = today; `Sphere.Slab` already remembers). Tools `rims.py`, `rims2.py`, `rims3.py`.
  - **Trap:** in `LandFlood` a shelf cell has a receiver, only the sea floor drains to itself. The first version lost half of the mud on shelves.
  - Still to do if she says yes: README, HISTORY card, rock family and terrane of the scraped mud, default. Pictures `our_washingtons.png`, `sea_mud3.png`, `sc3_o8.png`, `cut_mud.png`; tools `scrape_runs.py`, `sc_table.py`, `sc_sheet.py`, `mud_budget.py`, `sea_mud_map.py`, `find_washington.py`.
- **Washington (her wish, "very important to me"):** our mean cut inland from the trench (order 8, 7177) has its volcanoes where the Cascades are (about 350 km in, 1.1 against 1.4 km), but no coast range and no trough. `ForearcSinkCS` only takes crust away. Missing: (1) mud scraped off at the trench and piled on the coast, one number, 0 = today; (2) plateaus born in the sea during the run (today almost none). Trench and arc should jump to the outer side of a docked plateau by themselves (read in `OceanStepCS`, not measured). Pictures `runs/controls/discs.png`, `plat_7177.png`, `washington2.png`; tools `disc_*.py`, `plat_*.py`, `two_ridges.py`, `washington*.py`.
- **Law:** card C-RHEO-06, test C36, `k_StrainBlurKm` 70 (the 200 km blur is gone, 3 % faster steps at order 8). `bin/own2` = the tree, 70 unit tests, 36/36 physics. MSVC not checked. She committed mud and pits herself (`0be3b82b`); this fix waits for her commit.
- **Correction of the first evidence:** `peak_extension` misses slow stretch. Followed back in time, thick crust at the slab's coast carried 0.38, of it 0.11 its own (`tools/plow_own.py`).
- **Next, her word:** step 4, "Those round discs should hopefully be an easy target for us next." Goal: she no longer sees them on 8 seeds.
  - **Known:** not made in the run. `SphereContinents.cpp` starts `--terrane-count` plateaus as near circles. Some of her thin islands (places 1 and 2) are arcs on their rims; the reviewers' dark rings lay round them too. Without discs the thin islands got fewer, not gone.
  - **Read:** C-MARK-02 (terranes and weld), test C11, `tools/take_away.py`, `runs/review/FINDINGS.md`.
  - **Start:** first a picture of the starts and of 445 My on 8 seeds, discs marked, and what they are for. Then one pick, wait for her OK. Look at ranges and coasts, not only at the discs.
- **Backlog after that:** film under 9 km, faint stripes in rift seas at order 9 (place 5).

### Before: trial "own softening only" built, accepted (2026-12-31, night)

- **Change (one line, `SmoothEdotCS` in `Strain.slang`, not staged):** the opening that damages the crust is no longer smoothed. Program `bin/own1`; before it `bin/pit3`. 70 unit, 35/35 physics tests, same V-cycles. Undo: give `lap.x` back.
- **Result:** the plowed slab is gone from the same 300 My state (order 8) and at order 9 (from 350 My; the old run started at 400). The clean rift stays clean and opens wider. Order 7, 8 seeds: sheet of 9 to 20 km crust -22 +- 4 % (0 of 8 up; chaos alone -3 +- 2).
- **Ranges, her eye: broader, piled up more.** Order 7, 8 seeds: width +2 +- 2 %, as chaos alone; crust over 45 km +5 +- 2.5 % (7 of 8 up), chaos +1 +- 2. My guess "more push reaches the belts" is not supported: squeezing falls 4 +- 1 %. She is fine with it; no retuning needed.
- **Left:** crust under 9 km stays as a film, faint parallel stripes in the rift sea at order 9 (place 5).
- **If she says yes, still to do:** a physics test that fails with the blur, README (200 km smoothing, `L_W`), HISTORY card, MSVC.
- Tools `own_*.py`, pictures `own_slab.png`, `own_rift.png`, `own_planet_o8.png`, `own_o9.png`, `own_ranges.png`.

### Before: root of the plowing plates measured, no code, waits for her OK (2026-12-31, evening)

- **Root:** rift damage is smoothed over 200 km (`k_LwKm`, `SmoothEdotCS`, the .x part) before it is stored on the crust. A tear softens the fresh continent ahead of it, walks in, and leaves the crust it has just thinned as a sheet of 9 to 20 km that rides off with the mantle.
- **Evidence, full simulation (order 8, `runs/controls/plow_o8`, 2.5 My frames):** softened crust over 28 km at the slab's coast at 421 My carries damage 0.38, its own stretch on record (`peak_extension`) is 0.06. At 433 My 66 % of the opening is in crust over 9 km; clean rift 13 to 19 % (325 to 388 My).
- **Evidence, 1D copy of the law (`tools/plow_1d.py`, 7 lines, 24 My):** sheet 598 km today, 205 with own damage and no blur; fresh continent used 194 and 3. Other parts taken away: rupture at 18 km 236, no rate softening 327 (but the rift gets worse, 403 against 188).
- **Trails are not wakes:** thickness and speed in the sheet correlate 0.1 (orders 8 and 9). Probably an uneven coast drawn out; not proven.
- **Against the pick:** the rift margins in 1D get wider (188 to 289 km, both sides together). The blur also keeps rifts alike between orders: check orders 6, 7, 8. Film under 9 km stays. All planets change.
- **Trap:** the first 1D count took a sheet far inland for the coast. Count only near the coast, and look at the profile.
- Picture `runs/controls/plow_why.png`; tools `plow_*.py`; dumps `plow_dslab`, `plow_d421`, `plow_d430`, `plow_r302`; order 9 `plow_o9` (5 My frames).

### Before: stretched crust, "the plowing plates" (2026-12-31, 18:00)

- **Next, her yes: fix stretched crust for good.** Her words: "it drives me crazy and is probably my biggest bugbear (it made me haaaate the pixel plates sim and endless attempts to tweak it just drove me off of that whole architecture!)". She calls it *plowing plates*, I called it *smears*: the same thing. So: find the root, no tweaks.
- **What it looks like:** place 4 in `tools/roi_lib.py` ("4 plowed smears", lat -31 to 13, lon 25 to 69) on `e2_o8_hist_7177`, clearest on `e2_o9_from400_7177`: stiff lumps drag straight trails through a film of thin crust (`roi_orders_0.png`).
- **Known, measured:**
  - Film under 9 km has almost no stiffness (`k_RuptureStretchFactor`, C-RHEO-02), stays in the mesh and moves with the mantle. Nothing takes it away: `ForearcSinkCS` only takes crust over 20 km.
  - The slab was 38 % lava, an old collage of hotspot tracks. It was pulled off after 400 My. In its window the crust at 9 to 25 km and at 1 to 9 km grew together: it spread and did not part (`tools/two_rifts.py`).
  - The good rift (place 5) put 80 % of its opening into 4 to 9 % of its crust until 388 My, and is a film of about 5 km too, only smoother. Lava 3 %, stiffer rock (trait/T 0.75 against 0.5 to 0.6).
  - Smears of 3 to 20 km far from continents: 6.0 / 2.0 / 1.2 % of the planet at orders 6 / 7 / 8 (before the mud fix).
- **Guessed, not tested:** the film has to part into new sea floor; the trails are wakes of the stiff lumps. Test both first.
- **Read before any idea:** C-RHEO-01 to 04 (masking thin crust and a sink that deleted it both failed), C-MG-12, C-MG-13. Crust is booked: C1 and the ledger.
- **Must not break:** the clean rift, seams and collisions (places 5 to 8), controls, trenches.
- **Start:** first measure, no code; one picture, one short table, a pick, wait for her OK.
- **State:** `bin/pit3` = the tree: matrix switch (`f5daade1`), mud fix (C-SURF-16), pit fix (C-SURF-17). 70 unit, 35 physics tests. She commits mud and pits herself. MSVC not checked.

### Before: new matrix is the default, smears measured (2026-12-31)

- **The old matrix is out**, no `--sheet` flag any more. `bin/corner5` = the tree, same bits as `corner4 --sheet=corners`. 67 unit tests, 33/33 physics, 3 whole order 8 histories clean. Not committed, not staged. MSVC not checked.
- **Merges done with her yes:** master into `workstream0` (`9dec0159`), pull request 25 into master (`73874ef8`), `workstream1` moved up to master. The laptop needs a pull.
- **Her eight places on `e2_o8_n_d50_7177` (v2, 445 My), investigated 2026-12-31, no code, waits for her pick.** Boxes in `tools/roi_lib.py`. Pictures in `runs/controls/`: `roi_orders_0.png`, `roi_orders_1.png` (order 8 against order 9), `roi_past_faults.png`, `roi_past_good.png` (50 to 445 My), `take_away.png` (order 7, one thing taken away), `roi_made_*.png`. History run with checkpoints: `e2_o8_hist_7177` (same bits); order 9 branches `e2_o9_from400_7177`, `e2_o9_from300_7177`.
  - **3 wormtrack:** hotspot tracks. They start as island chains. Crust over 20 km beside the sea then takes a share of the mud of the whole planet (`DenudeMarginRoom`, `DenudeDepositCS`: one global share), wherever it is: 48 % mud, 43 % lava. Trenches take no such crust, so the tracks fold up. No hotspots: gone. No wear: a thin film.
  - **1, 2 thin islands:** arcs on the rims of drowned blocks, some of them start discs. No arc lava: gone. No discs: fewer, not gone. Their number is as on Earth (long and thin: Earth 17, ours 11 to 19 on 3 seeds, same cells).
  - **4 plowed smears:** a collage of hotspot tracks (38 % lava) pulled off its continent after 400 My. Film under 9 km does not part, stiff lumps drag wakes through it. Order 9 shows the wakes clearer.
  - **Good ones:** 5 opens along the seam where the two continents met (closed 50 to 300 My); 80 % of the opening in 4 to 9 % of the crust until 388 My; 3 % lava. 6 is a coast that folded shut, with an arc in the fold. 7 is a seam of several collisions. 8 has two hotspot tracks over a continent.
  - **New fault, dotted pits** (reviewers' row 9): a trench is added in full to crust of at most 20 km and not at all above (`UnifiedElevationKm`, `trenchKm`), so cells near 20 km flicker. Height only. 1,337 pits at order 8, 3,381 at order 9.
  - **Mud fix built (2026-12-31, her yes: "slightly off roadmap, but it's also still within the scope of this phase"):** `SphereMud.cpp`, card C-SURF-16, test C34, `bin/mud5` = the tree, 70 unit tests, 34 physics tests. Order 8 rerun `e2_o8_mud_7177`, pictures `mud_planets.png`, `roi_mud_0.png`, `roi_mud_1.png`. Not committed. MSVC not checked.
  - **Dotted pits fixed (2026-12-31, her yes):** card C-SURF-17, test C35, `bin/pit3` = the tree, 70 unit tests, 35/35 physics. Runs `e2_o8_pit3_7177`, `e2_o9_pit3from400_7177`, pictures `pits_o9.png`, `pits_left.png`. Not committed. MSVC not checked. Trap: a file copied back keeps its old date, so the cook does not see it; touch it after a planted fault.
  - **Next, her choice:** film under 9 km parts into new sea floor; then the discs.
  - Order 9: 45 My in 9 min, at most 16 V-cycles.
- **Smears measured (answered by the eight places).** Mostly a matter of cell size: 6.0 / 2.0 / 1.2 % of the planet at orders 6 / 7 / 8. About 80 % is stretched continent, the rest mostly lava. Trenches take no crust under 20 km. Picture `runs/controls/smears.png`. Pick: change nothing, judge at order 8, go on with round discs (step 4). Other way: trenches swallow thin crust, one number, 0 = today; its effect is not measured.

### Before: the new matrix (2026-12-31, 15:00)

- **Dryness is built and staged by her** (HISTORY C-MANTLE-17). Sheet `build/planetgen_captures/runs/controls/sheet_dryness.png`.
- **The matrix of the velocity solve made energy** where crust thins below 9 km. Her yes to the fix. Built as `--sheet=corners` (`Corner.slang`), old form `--sheet=sides` still the default; card C-MG-13, diagnosis in `planetgen-solver-diagnosis.md`. `bin/corner4` = the tree. 67 unit tests; 33/33 physics tests with `TECTONICS_SHEET=corners`, 31/33 with the default: C30 and C31 fail on the old form on purpose.
- **Next, on her yes:** make `corners` the default (`SphereOptions.cpp`), then take the old form out (`PtEdgeTractionCS`, `GalAssembleL0CS`, `SheetKind`, the long stencil, `TECTONICS_SHEET`), rename `EdgeTraction`, README, all tests, controls spot check. All planets change; `keep/7177` and `chosen` keep their own programs.
- **Then:** tell her that Dryness 1 is safe at order 7. Next on the roadmap: step 4, round discs at the start (`planetgen-finish-line.md`).
- **She asked about smears of thin crust in the ocean** (the reviewers' first complaint, `runs/review/FINDINGS.md`): the new matrix does not change them (`tools/smears.py`). An open topic for her, not started.
- **Energy tools:** `solver_steps.csv` has five powers per step; `sheet_ends.py`, `collapse.py`, `leak_where.py`, `tiny_numbers.py`, `nan_scan.py`. A 0 / 0 on dry sea floor was found and fixed (C-SURF-15).
- **Not done:** MSVC, a whole order 8 history, resume across the two forms.

### Before: Dryness (2026-12-31)

Wear (step 3) is done: mud settles beside a low sea, also where the shore is thin crust (C-SURF-13), and rain goes with the share of the planet under water (C-SURF-14, strength 1 in the earthlike recipe). `bin/shore1` = the tree; 64 unit tests, 29/29 physics tests. MSVC not checked.

- **Next: the fifth control, Dryness.** Middle 0.5 = earthlike (0.7 oceans). Measure the two ends first (order 6, 3 seeds, pattern `tools/shore_try.py`, table of `dry_fix.py`), then a sheet, then her OK, then code in `SphereControls.cpp` as for the other four.
  - Dry end, known: 0.2 oceans keep 31 % continent above the sea and lose 23 % of the crust (order 7: 25), 0.1 oceans 26 % and 26 %. Under 0.1 not measured with the fixes; 0.05 had a failed solve (step 6b list).
  - Wet end: not measured. Land also sets the water (0.85 / 0.7 / 0.5), so the two controls must share it: settle how they combine first.
  - Dry planets get high mountains (highest 9 km at 0.2 oceans, 10 at 0.1, order 6 and 7) and dry mid-ocean ridges as smooth ovals. The look of bare sea floor belongs to the sea floor pass.
- **Ends measured (2026-12-31, no code), waits for her OK.** `tools/dryness.py`, 45 runs, no failed solve, pictures `runs/controls/sheet_dryness_plan.png`, `dry_ends.png` (2 to 0.05 oceans), `dry_land.png` (with Land 0 and 1).
  - Pick: Dryness 0 / 0.5 / 1 = water times 2 / 1 / 1/7, straight in the logarithm (1.4 / 0.7 / 0.1 oceans). Land keeps its own water, the two multiply.
  - Continent above the sea 12 / 35 / 26 %, planet under water 88 / 65 / 30 %, crust lost -2 / 6 / 26 %, highest 4.6 / 6.1 / 9.8 km. Land 0 with factor 2: 5 % land; Land 1 with 1/7: 54 %, highest 13.1 km.
  - Past the ends: 2 oceans leave 4 % land; 0.05 oceans: mean land 3.4 km, highest 11.2 km.
- **Dryness built (2026-12-31, her yes):** `SphereControls.cpp` (`k_WaterFactorLog2`), descriptor, Verity schema 3 with migration. `bin/dry1` = the tree, 65 unit tests, 29/29, Verity 111, descriptor 20, climate 43, erosion 39; old recipes and the middle keep their bits. Order 7: `tools/dryness_o7.py`, 0 to 0.75 clean, 1 stops on 1 of 3 seeds (3 of 9 with the Land corners). Sheet at order 7 and HISTORY card wait for the solver.
- **Solver root (2026-12-31):** she asked to fix the root and not the symptom. Measured, see `planetgen-solver-diagnosis.md`, top: a symmetric finite element matrix cures every failed solve in the replay. Waits for her yes. All planets change; `keep/7177` keeps its own program.
- **Her wish for later:** after the lock, the first climate work fills `RainField` (`SphereRain.hpp`) at a coarser order. A coarse grid needs smoothing at its cell borders. No time of the GPU climate is on record; measure it.
- **Try limits are loose** (her word): they stop work on what does not respond, not on what does.
- **Git:** she staged the first mud fix; the wider mud and the rain are unstaged. Nothing committed by Opus.

### Before: wear (2026-12-30, 23:00)

Her words: "we'll get right on the wear! Let's save slow solves and further *stability* problems for a final polish pass on our roadmap of steps: those are important to get, but should get backlogged as we find them (but this backlog is still near-term, since stability and performance are non-negotiable for a "1.0" state)."

- **Next: step 3 of `planetgen-finish-line.md`, wear.** Two tries, at most one new number. Goals: old stiff blocks drown less; a dry planet loses less crust, so that the control Dryness becomes possible.
  1. **First measure, no code:** which kind of wear drowns the blocks: slope (`--wear`), rivers (`--river-wear`), valleys (`--river-valleys`), waves (`--wave-wear`), each alone off, round the earthlike recipe (order 6, 3 seeds). Measure crust under the sea, mean crust thickness, thickness of stiff blocks over time. Show her one picture and a short table.
  2. **Then teach the choice and give one pick.** Ideas so far, not tested: hard rock wears slower, as `--wave-rock` does for waves; one number for the whole planet, how much rain there is, from how much of it is sea.
  3. Known: the control Relief is river wear alone (1 / 0.25 / 0.0625), and low Relief drowns 31 % of the crust (middle 17, high 13). Dry end of Dryness (crust 0.36, water 0.45) lost half of the crust with the old recipe.
- **First try built (2026-12-30, 23:35, her yes): mud fix.** Card C-SURF-13, test C28, `bin/foot1` = the tree, 60 unit tests, 28/28. Not committed. Tools `dry_fix.py`, `dry_ends.py`, `dry_rain.py`, picture `runs/controls/mud_v01.png`. Not done: order 7, MSVC.
- **Second and last try built (2026-12-30, 23:45, her yes): rain.** `--rain-from-sea=S`, card C-SURF-14, tests C29 and `test_rain.cpp`, `bin/rain2`, before the wider mud, 64 unit tests, 29/29. Off = same bits. Hook for a climate, her wish: `RainField` in `SphereRain.hpp`, any order (`k_RainOrder`), proof with order 5 under order 6 (`bin/rain_o5`). Her idea: part of the first climate work after the lock is to fill it at a coarser order, as fast as the GPU climate allows. **Strength 1 is in the earthlike recipe (her yes).** Order 7 checked (`runs/controls/rain_o7.png`, `tools/dry_o7.py`): earthlike fine, 0.2 oceans lose 43 % of the crust. **Mud at the real shore built (2026-12-31, her yes: "Mud already responded, blatantly and unabashedly, once"; the try limit is only for things that do not respond):** 0.2 oceans lose 25 % at order 7, was 43; earthlike the same; 29/29. `bin/shore1` = the tree, picture `runs/controls/shore_o7.png`, tool `shore_try.py`. Next: Dryness. Ovals = dry mid-ocean ridges, measured. Picture `runs/controls/rain_v012.png`, tool `rain_try.py`. Rain is not committed; not done: MSVC.
- **Wind:** the simulation has none. Plan for wind is in the roadmap (erosion, after the climate).
- **Step 1 measured (2026-12-30, 23:20).** `tools/wear_kinds.py`, `wear_table.py`, runs `runs/controls/e2_wk_*`, picture `runs/controls/wear_kinds.png` (order 6, 3 seeds, last 3 frames).
  - Stiff crust under the sea: earthlike 17 %, no rivers 11, no valleys 15, no slope 16, no waves 17, no wear 5. Rivers are the largest part; the kinds overlap (slope or valleys alone also reach 9). Land share stays 33 to 36 % in all of them; without rivers high land doubles (11 to 23 % of the land over 2 km).
  - Dry planet (crust 0.36, water 0.45): loses 30 % of its crust, earthlike 8 %; only 1 % drowns. Cause, by reading and measuring: mud settles only on crust thicker than 20 km that lies under the sea. Beside the low sea (-2.7 km) that crust stands above it, so there is almost no room (about 1 against 70 million km3) and the mud leaves the planet's crust.
  - Rain from the share of sea does nothing at this water (see above): the sea covers 66 % of the dry planet and 67 % of the earthlike one.
  - Opus's pick: leave the earthlike wear alone; let mud settle at the foot of the coast wherever the sea stands. No new number.
- **Stability and speed faults:** write them in the list of `planetgen-finish-line.md` (step 6b), do not chase them now.
- **Solver guard built** (`GalSmoothInvCS`, card C-MG-12): 0 of 100 seeds fail. `bin/guard1` = the tree. 60 unit tests, 27/27.
- **Git:** she committed everything: rift trials `73941fe5`, controls `3dc989bc`, solver guard `7ebb960e`. Only the update of this file is not committed.
- **KEEP `build/planetgen_captures/keep/7177`** (Land 1 and Relief 1): she likes something there and comes back to it.

### Before: controls built (2026-12-30, 21:40)

- **Done:** Land, Relief, Patchwork, Volcanoes in the planet file (`Controls`), card C-MANTLE-17, table in the continuum README. 60 unit tests, 27/27 physics tests (run on `bin/honest1`; since then only the Volcanoes ends changed), old recipes the same bits. `bin/controls2` = the tree. Sheets `build/planetgen_captures/runs/controls/sheet_land.png`, `sheet_relief.png`, `sheet_patchwork.png`, `sheet_volcanoes2.png`. Waits for her eye.
- **Verity touched:** the planet descriptor is schema version 2 there (hash and a migration in `VerityAssets.cpp`, a test); 110 Verity tests pass. A climate or erosion program built before this refuses new planets (unknown field `Controls`): build it again.
- **Finish line step 1 done:** honest colours in the program's own sheets (`Visual.slang`), `honest_v01.png`. Waits for her eye.
- **Fixed since (see above): 1 seed in 100 did not solve** (C-MG-12). The cuts between blocks at the start cause it, not v2's stiff crust. The run stops with a message. Opus's pick for the next step: find the piece of the map (seed 4478, order 6, step 1), then one small fix. Then step 3, wear.
- **KEEP `build/planetgen_captures/keep/7177`, never delete or change:** seed 7177 at Land 1 and at Relief 1. Her words: "there's something i like happening on that planet. we'll return to it, some time from now." Runs, program, planet files and all settings as flags are there.
- **Git:** nothing committed or staged by Opus. The index held her rift trials, so her "if there are NO staged changes, stage" did not apply. The unstaged work from before the controls is saved in `build/planetgen_captures/snapshots/` (a patch and the new files).
- **Not done:** MSVC, order 8, resume with drift on. Dryness waits for the wear fix.

### Before: her decisions of 2026-12-30, night

She chose **v2** ("Let's mark down v2, compact and reinit, then build those controls and start knocking roadmap items down"). She had a headache: short messages, one question at a time, Opus carries the small choices.

**The middle recipe (every control at 0.5) = v2.** `rifted_plateau` of `bin/family/planets_next.json`, then:

| Part | Settings |
|---|---|
| Start | `--start-thick-spread-km=2 --water-oceans=0.7` |
| Seams | `--voronoi-cratons=40 --voronoi-belt-km=560 --voronoi-belt-share=0.4 --voronoi-belt-spread=2.5 --voronoi-belt-gaps=0.4 --start-warp-amp=0.6` |
| Mantle | `--drive-speed=1.8 --drive-wave-my=100` (cells 10, not the uneven drive) |
| Crust | `--argand=0.25 --trait-span=4` |
| Volcanoes, waves | `--arc-groups=1 --hotspot-groups=1 --wave-wear=1` |

Runs: `build/planetgen_captures/runs/controls/drive_stiff_<seed>`. Cost: 2.3 times the solver work of before; she was told.

**Plate drift** stays in the tree, off (`--plate-drift=0`); decide at the freeze whether to remove it.

**Mountain noodles, settled:** single ridges are not longer than on Earth; we had too few and too smooth ones. Broken, wandering seams plus the fast mantle and stiff crust: ridges 67 to 96 (Earth 75), high land 10 % (Earth 10). The smooth tube look that is left is work for erosion and amplification. No more tectonics work on it.

**Next, in this order:**
1. **The table again, short.** The numbers in `planetgen-dials.md` were measured round the OLD middle. Land and Patchwork can keep their ends as a start. Relief cannot: its high end (mantle speed 1.1) is now below the middle (1.8; the option ends at 2.0), so it needs new ends, for example more on river wear. Measure the ends round v2 at order 6 (`tools/control_ends.py` as a pattern).
2. **Build Land, Relief, Patchwork, Volcanoes** in the planet file. A direct setting wins; no controls = the same bits.
3. **Dryness later:** its dry end needs the wear fix (finish line, step 3).
4. **One sheet per control:** low, middle, high on 3 seeds.
5. Then the finish line from step 1 (honest colours), step 3 (wear), and so on.

**Open, not now:** too much land in one continent (78 % against 54); faster rifts helped little, cause not known. Not done for the new code: resume with drift on, MSVC, order 8.

### NEXT: build the five controls (her yes, 2026-12-30, evening)

Her words: "build those dials as abstract wrappers over all our sim details. We'll of course leave the sim details as tweakable long term, but hopefully most *people* and even most agents besides yourself will just see the five controls / categories." And: each tweak should do something "correct" to the eye over the span of the controls, or fix a problem that all of them share.

- **Read first:** `docs/planetgen-dials.md` (the proposal and the measurements), `docs/planetgen-finish-line.md` (the plan to the lock), `applications/PlanetGen/descriptor/README.md` (where the controls go: the planet file).
- **The controls:** Land, Dryness, Relief, Patchwork, Volcanoes, each 0 to 1, 0.5 = earthlike, plus seed and age. A table turns them into the settings of today. An option on the command line wins over a control. The simulation does not change; a recipe without controls gives the same bits.
- **0.5 on all of them =** the earthlike recipe: `rifted_plateau` of `bin/family/planets_next.json` with `--start-thick-spread-km=2 --water-oceans=0.7`, rifts A+B (default now), belt share 0.4 (Opus's pick, she likes 0.8 and 0.4 both), and arc groups, hotspot groups, wave wear at 1 (still trials, off by default).
- **Check of each control:** low, middle, high on 3 seeds (`tools/response.py` as a pattern); it moves its own measure and leaves the others within the spread of the seeds. A control that cannot is cut. Not measured yet: a measure for volcanoes (arc rate and hotspots move none of the eight measures), Dryness at a constant land share, two settings at once.
- **Table made and shown (2026-12-30, 17:00), waits for her OK; no code:** end of `docs/planetgen-dials.md`. Three controls work, Volcanoes is weak, the dry end of Dryness needs the wear fix first. Belt gaps are built as a trial (off; card C-MANTLE-14, `bin/gaps1` = the tree, 52 unit tests, 27/27). **She took all three (wandering 0.6, gaps 0.4, uneven widths 2.5) with 40 blocks as the middle of Patchwork.** Her mantle test is done (card C-MANTLE-15): our surface moves at a third of Earth's speed. **Plate drift built as a trial (off; card C-MANTLE-16, `bin/drift1` = the tree, 55 unit tests, 27/27).** It works, but stiffer crust (`--argand=0.25 --trait-span=4`) with the fast mantle (1.8, waves 100 My) does the same without code. She chose fast + stiff as the middle recipe ("START HERE" above). Pictures `runs/controls/drift_v01234.png`, `drift_more_seeds.png`, `break_v0123.png`; tools `drive_runs.py`, `drive_table.py`, `one_continent.py`.
- **First step:** show her the table (control to settings, with numbers) before the code; she designs and likes to.
- **State of the tree:** `bin/rifts1` = the tree. Staged by her: the rift trials (their HISTORY cards still say "Trial, off"). Unstaged, Opus: no trenches on dry land (C-ARC-05, C27), A+B as defaults, docs. 51 unit tests, 27/27 physics tests. Not done: MSVC, order 8, physics tests for the rift dials.
- **Known now:** a change of any setting also deals a new map, so judge whole columns of seeds. Our 8 earthlike seeds match Earth in land, largest piece, number of pieces, narrow land and coast (`runs/review/FINDINGS.md`). What gives us away is texture: sea floor, coasts, ridges; that is work for later passes. Reviewers: `C:\SoftwareDev\relief_maps`, answers in `runs/review/answers`.
- **Honest maps** (colours to 8 km, light from the side): `tools/review_pack.py`; use them for every picture. The program's own sheets are still white above 4.5 km (step 1 of the finish line).

### Before: finish the tectonics core (plan of 2026-12-30, she has not said yes to its steps)

**Newer plan, a draft that waits for her yes: `docs/planetgen-finish-line.md`.** It replaces the six steps below. The weight of the water is in the backlog (her word). Peaks: `runs/seeds/ropes.png`, `tools/ropes.py`.

Her words: "I need an easy win. So, let's plan on polishing things up, cleaning up our few remaining repeatable less-than-pretty shapes, and then just trying to focus on polishing and shoring up the tectonics core so we can wrap it up nicely in verity and cc soonish." She is tired today: small steps, pictures, no new big physics.

**What is wrong with the planets (measured, order 7, `tools/continents.py`, `tools/shields.py`; pictures `runs/lobes/plateau_history.png`, `shields_rp.png`, `shields_lc.png`):**
- Share of the continental crust under the sea at the end: Rifted Plateau 44 %, Long Coasts 41, Volcanic Chains 47, Inland Sea 24. Earth about 30 (from memory).
- Cause 1, the start (Rifted Plateau): `--start-thick-spread-km=9.5` makes some stiff blocks 31 km thick; 46 % of the stiff crust is under the sea at 0 My. Stiff blocks never thicken, their weak rims do: a shallow sea with a ring of land. It looked the same before the ridge work (`s3_`).
- Cause 2, the run (Long Coasts): stiff blocks go from 36 to 32 km in 200 My and drown, 4 to 42 %. With all wear off (slope, rivers, valleys, waves together) 15 %. Swells off 28 %. A stiffer sheet (`--argand=0.2`) 51 % and a calm mantle 50 %: no help. Not known: which of the four kinds of wear does it.
- Large continents: Rifted Plateau with `--start-thick-spread-km=2 --water-oceans=0.7` (runs `sh_evendry_`): 30 % land at 200 and 445 My, pieces 18.5, 5.7, 3.0 % of the planet, 21 % of the crust under the sea. Earth: 29 % land, pieces about 17, 8, 3 (from memory). Settings only, no code.

**Steps, one at a time, each with a picture:**
1. Easy win, no code: about 12 seeds of an earthlike recipe (even blocks, water 0.7) at order 7 on one sheet; she points at the ones she likes.
2. Old blocks that drown: find the kind of wear, then one trial (idea: hard rock wears slower, as `--wave-rock` does for waves).
3. Last repeated shapes: round discs of the start (`--terrane-count`, `SphereContinents.cpp`); round swells (`MantleDriveCS`) only if she still sees them. Not: ridges, arc bending, shelf specks, margin mud.
4. Settle the defaults in one go: arc groups, hotspot groups, wave wear, stiff plates, weak start, crack line. Remove dials that nobody uses.
5. Shore up: physics tests for the rift dials, whole history at order 8, MSVC, time per step, README.
6. Pick the planets from seeds, remake once, freeze, hand over to Verity and `cc`.

**Step 1 done (2026-12-30), no code changed; waits for her picks:** `tools/seeds.py <bin> earth|sweep|high:<crust>:<water>|cuts`, runs and sheets in `runs/seeds/`.
- `earthlike_8_seeds.png` (seeds 1 to 8 = 1948273, 11, 202, 3033, 40404, 55055, 606, 7177): land 26 to 33 %, crust under the sea 13 to 32 %.
- High land, a step to arid planets (her idea): `try_sweep.png` (crust 0.6 to 0.9, water 0.7 and 0.35), `high_land_8_seeds.png` (crust 0.80, water 0.35, same seeds): land 50 to 56 %; the old record was 39.5 % (146 older runs with the most crust or least water). She likes sweep 7 and 8 (crust 0.80 and 0.90, water 0.35).
- **Sweep run 5 (`sweep_0.60_0.35`) is broken; she wants it kept for debugging.** Thin blue cuts in the land: crust under `k_OceanMarginKm` (20 km) becomes ocean crust and drops, also inland. Usually the sea covers ground before it is that thin; here the sea is at -3.42 km and 20 km crust stands at -2.75, so wear cuts through dry land to the switch. Wet share 2 % at 20 to 21 km, 27 % at 19 to 20. No wear: gone. No valleys: fewer, not gone. Picture `run5_cuts.png`. Mean crust thickness fell 21.4 to 9.4 km (earthlike 16.3 to 14.5).
- **Run 5 fixed (her go, 2026-12-30), unstaged:** the cuts were trenches on dry land. Card C-ARC-05, test C27, `bin/trench1` = the tree, runs `runs/seeds/t1_*`, pictures `run5_fixed.png`, `fix_other_planets.png`. 51 unit tests, 27/27 physics tests. Not done: MSVC, order 8. The strong crust loss of run 5 is wear and stays.
- **Her question, open: sea and floor depth from volumes.** Done long ago: sea level from the exact water volume (C-SURF-05). Not done: the weight of the water; the floor depth law has Earth's water in it. Guess with `tools/water_load.py`: floor rises 0.3 to 0.4 km, sea 0.15 to 0.3 km, land falls 3 to 9 points. No new dial needed. She asked if it is worth it. My pick changed: no, not now. The water setting makes up for most of it, and the sea floor hardly shows from orbit. **Her answer: backlog.**
- **Wear beside a low sea (she: "not like what we want"):** mean crust lost over 445 My: earthlike 11 %, high land (0.80, 0.35) 18 %, run 5 56 %. Wear does not know that a dry planet has less rain and weaker rivers. Same subject as step 2 below: do both there, not as a new item.
- Bucket fill on the finished ground (`tools/dry_guess.py`, a guess): crust 0.80 or 0.90 with water 0.25 gives about 70 % dry land and stays above the switch.
- `--wear=0` switches off all wear, rivers included. Water sets only the sea level: it does not change plate strength or speed.

### Before: lobate shapes (her yes, 2026-12-30)

- Her words: "Sure, let's do lobate shapes next [...] Once back, we'll get right to the rest of the lobate shapes." Also: work quickly and efficiently, no distractions, as few new dials as possible.
- **First step:** one picture of the worst round and lobed shapes on the four planets (order 7, runs `runs/slab/s3_<planet>` = today's default pull), so that she can point at what bothers her. Change nothing before that.
- **Where such shapes come from in the code (from reading, not measured):** flood basalts, `BuildLobateLipFootprint` (outline from three sines); rifts, `SphereRifts.cpp` (one width of 260 km, smooth push: seas open as ovals, C-MANTLE-03, README "Heat-driven rifts still open ovals"); swells over plumes and sinking belts, `MantleDriveCS` (round bells of 1,000 and 1,800 km).
- Method and table: `docs/planetgen-roadmap.md`, "Review the features that form during a run". One change at a time.
- **Not committed yet (2026-12-30, 10:08; nothing staged):** (now committed, `bfbf7c8c`) the pull of sinking plates, C25, docs. Check `git log`.

- **Picture done (2026-12-30), no code changed; waits for her choice:** `runs/lobes/spots.png` (`tools/lobe_spots.py`), 8 numbered spots, dashed line = edge of the responsible field.
  - Flat ridge crests (2, 4, 6, 8, and in rift sea 3): `OceanStepCS` (`Ocean.slang`) resets the floor age over the whole 550 km mantle band (0.45 per My), so the crest is flat at about -3 km, 450 to 860 km wide, 10 to 21 % of the sea; Earth's age grid with the same depth law (younger than 4 My): 4 %.
  - Discs (1): not made in the run. `SphereContinents.cpp` starts `--terrane-count` plateaus as near circles.
  - Swell (5): `MantleDriveCS`. Rift seas (3): `SphereRifts.cpp`. Flood lava (7): `BuildLobateLipFootprint`, 0 to 11 % of the land, outline not bad.
- **Ridge crests built (2026-12-30, her yes), not committed:** card C-ARC-04, test C26, `bin/ridge1` = the tree, runs `runs/slab/r1_<planet>`, picture `runs/lobes/ridge_v01.png`, tools `ridge_width.py`, `ridge_fail.py`, `ridge_time.py`. Land +1 to +2.5 points. Next: flood lava on flat land (her words: "an oval thumbprint of basaltic magma"; on uneven land it is good), round discs, swells, rift seas; wait for her choice.
  - My pick was: ridge crests first, no new dial (new floor only on the line where the plates part). Risk: older, deeper floor lowers the sea, so more land.

- **Her view of the ridge work (2026-12-30):** worth it only for the hand-set numbers that went; the sea floor hardly shows from orbit, and it is to be filled by a later pass. Do not spend more on it. Idea for later: planets without oceans, active plates on the whole surface, ridges as a drive.
- **Flood lava built (2026-12-30, "Let's try flood lava next, then rifts"), not committed:** card C-MANTLE-10, `SphereLava.cpp`, `bin/lava2` = the tree, runs `runs/slab/l2_<planet>`, picture `runs/lobes/lava_v01.png`, tools `lava_ours.py`, `lava_real.py`, `lava_try.py`, `lava_sheet.py`. All checks pass; MSVC and order 8 not done.
- **Rifts, looked at, nothing built, waits for her choice:** her words: "too oval", like dough in the windowpane test that "snaps and leaves strings of continents like molten mozzarella cheese". Picture `runs/lobes/rift_look.png` (`tools/rift_look.py`).
  - Long rifts through weak crust (stiffness -0.5 to -0.7) cut the continent in 40 to 60 My; the coasts then bow round the ridge, because the push is radial (guess, not tested).
  - Rifts that start in stiff crust (0.85) are 1,000 km stubs and never open: 8 of the 14 on Inland Sea and Rifted Plateau. They only lift a swell and use up the 55 My wait.
  - Pick: (1) push like two stiff plates, the same opening along the whole line; then (2) weaken the crust along the line, so that it snaps; (3) start rifts in weak crust near the heat.

- **Rift step 1 built as a trial (2026-12-30; she staged ridges and lava, "piece by piece", "we should work carefully"):** `--rift-plates` 0 = old bits, card C-MANTLE-11, `bin/rift1` = the tree, runs `runs/slab/p1_<planet>` (dial 1), pictures `runs/lobes/rift_close_v01.png`, `rift_v01.png`, tools `rift_same.py`, `strings.py`. Open: rounder coast at Rifted Plateau 86 My. Her answer: "I think this is promising"; the rounder coast at 86 My may be no problem; some mountain chains look "more... reasonable? Less likely to read as almost clipping or bunching up into some sort of limiter" (not measured). So do not chase that coast.
- **Rift trials A and B built (2026-12-30), unstaged, wait for her choice:** cards C-MANTLE-12 and 13. `bin/crack2` = the tree. Rift step 1 is committed (`6f3c23d4`). Runs `runs/slab/` a2 (A = `--rift-weak-start=0.25`), a5 (0.5), b9 (B = `--rift-crack=0.9`), c9 (both), all with `--rift-plates=1`; p1 = plates only, l2 = today. Pictures `runs/lobes/ab_close.png`, `ab_inland_sea.png`, `ab_volcanic_chains.png`, `ab_pb.png`. Tools `rifts.py`, `rift_ab.py`, `peaks.py`, `rift_same2.py`, `rift_fail.py`.
  - Result: A opens 18 of 19 rifts (was 12). B changes little and does not remove strings. My pick: make plates 1 and A 0.25 the defaults, take B out again.
  - A lowers the high mountains on three of four planets: watch this, she likes the chains.
  - After her choice: a physics test for what she keeps; MSVC; order 8.
  - **Her answer (2026-12-30): B stays in the code, off by default; she wants to chew on it.** She likes B on Inland Sea: the neck splits in place of stretching and warping. No default changes, A included, without her word. She is tired of planets whose settings were tuned for an older simulation ("exhausting and a bit of a bummer") and wishes for a planet lab on `cc` and Verity: do not open new tectonics work or push for a choice.

### Where we are

- **She chose GMRES first, for reliability** ("I care more about the reliability than an extra 10%, frankly"), and asked for `float2` in place of `float4`. Both are built and tested. Card C-MG-11. Program `bin/slab4` = the tree; `bin/cpu2` = before the pull of sinking plates (GMRES, float2, CPU work); `bin/gmres5` = without the CPU work; `bin/perf5` = before GMRES.
- **Checks on `bin/cpu2`:** 46 unit tests, C1 to C24, 0 of 16 nudges fail, four whole histories at order 7, repeat and resume bit for bit, no validation messages. Not done: MSVC build, a whole history at order 8.
- **Git:** she committed all performance work (`03853ae3`, `77a30779`, `03bfbe4b`). The pull of sinking plates is not committed; check `git log`.
- **Before and after in the atlas view:** `build/planetgen_captures/runs/perf/atlas_planets.png` and `atlas_inland_times.png` (`tools/atlas_ab.py`). She prefers this to numbers when she judges the simulation: send it with every change that moves results.
- **The card is an RTX 5080 now.** Order 8, Inland Sea from 387 My: 97 ms per step before the performance work, 31 now.

### 1. Performance (CPU round done, C-PERF-04)

- **Order 8, Inland Sea: 42 → 31 ms per step.** The side thread takes about 56 ms per update (25 per step) and the GPU about 29 per step, so the two are close to even. A next gain needs both.
- **Left on the CPU (ms per update, before this round):** rivers 19 (receivers were 7 of them), volcanoes 6.2, heat rifts 5.8, waves 5.7. They do not depend on each other, but side by side they need another thread: ask her first.
- **CPU profile:** `tools/nsys_run5.py <label> batch 395` with admin rights (she clicks the prompt), then `tools/nsys_side.py <sqlite> <exe> <llvm-symbolizer>`.
- **Then on the GPU:** assembled level 0 matrix for the outer operator (keep the matrix-free one for the check), `sincos` of `MantleDriveCS`, `GalAssembleL0CS` sums in registers.
- **Measure with:** `tools/loop_time.py` (`PLANET`, `ROUNDS`); with `--surface-delay=0` it shows GPU gains that the CPU limit hides. `tools/gmres_same.py`, `gmres_fail.py`, `whole_runs.py`, `gmres_first.py`.

### 2. Basins behind arcs, then the rest

- **Goal:** Japan. The sea behind our arcs is only 0.3 to 0.4 km deep.
- **Idea, not built:** where old sea floor (over about 55 My) sinks under an arc, the arc is pulled seaward for some My, then stops; the crust behind it thins to deep sea, and the arc bends. One dial, 0 = as today. Risk: it changes the velocity field, so the solver needs the nudge test (`tools/groups_fail.py`).
- **Study (2026-12-29; she said the atlas pictures look fine, so basins are next; nothing is built):**
  - Real, from the sea floor age grid (`tools/backarc_study.py`): Japan Sea 14 My and 240 km wide (its ocean crust only), Kuril 19 and 260, Shikoku 9 and 470, Parece Vela 13 and 760, Mariana 6 and 255, Lau 7 and 340, South Fiji 9 and 610. A modelling paper: most stop after 5 to 15 My. Most open by splitting the volcanic arc, whose crust is weak. The 55 My rule (Sdrolias and Mueller 2006) is second hand only.
  - Ours (`tools/backarc_ours.py 1`): 58 to 79 % of the active arc cells near the deep sea have sea within 500 km behind them, but only 8 to 32 % have water deeper than 1.5 km. The deepest water behind is 0.7 km (median). Picture `runs/perf/backarc_ours.png`: Rifted plateau and Long coasts have the shape already, but straight arcs.
  - **Her go (2026-12-29):** "Let's compact and reinit, and then we'll download that heightmap and other data sources you want to compare against." That covers a cut of ETOPO1 for East Asia (NOAA, a few MB). Name each further source, its size and its use before you download it.
  - **Her rule: relative measures, no fit to Earth.** "how much deeper the basin is relative to local peaks or shores, for example, instead of exactly how deep they are. Because our genotype varies widely in crust composition, gravity, and activity levels there's a rather short limit to how far earth data takes us [...] we cannot be overfitting to Earth."
  - **Measures to compare (mine, ratios only):** depth of the basin / depth of the open ocean next to it; depth of the basin / height of the arc over the sea; width of the basin / distance from arc to trench; width opened / length of plate that sank in the same time; length of the arc / its bend (sagitta over chord); share of the arcs that have a basin; opening time / time that the plate needs to sink through the upper mantle.
  - **Consequence for the design:** no threshold in My or km. The pull comes from the weight of the sinking plate on that planet (age, gravity, crust and mantle density) against the strength of the crust under the arc. Whether, how wide and how long a basin opens must be a result. One dial, 0 = as today, 1 = physical. Test on worlds with other gravity and activity, not only on the four that look like Earth.
  - **My pick so far:** a pull on the arc where heavy sea floor sinks, plus weak crust under the arc, so that it splits there. Not basins that we paint in. Bring her the pick with the pictures before any building.
  - **Second part of the study (2026-12-30; nothing built, waits for her answer):** ETOPO1 cut in `earth_baseline/etopo1_noaa` (3 arcmin, 2.9 MB). `tools/backarc_ratio.py` = same cut on both, real map smoothed to 50 km; `tools/backarc_pair.py` = picture `runs/perf/backarc_pair.png`; `tools/backarc_strip.py` = 1D strip of our crust law with a trial pull.
  - Ratios (median), basin depth / open sea: Kuril 0.60, NE Japan 0.57, Izu-Bonin 0.79, Mariana 0.90, Ryukyu 0.20; ours Inland Sea 0.03, Rifted 0.09, Coasts 0.12, Chains 0.30 (frames from 150 My on). Cuts with more than half: ours 6, 11, 14, 35 % (upper limit, open sea behind a thin arc counts). Bend: real 0.07 to 0.10 but Izu-Bonin 0; ours 0.00 to 0.04. All five real arcs were picked because they have a basin: no control yet (idea: ETOPO1 cut of the Andes coast, ask first).
  - Strip: a pull alone runs away (900 km/My and more). Weight of the plate across its dip minus mantle drag on both faces of the plate (the model's own `k_EffectiveBasalDragPaSPerM`), until the tip lands on the mantle phase change (depth = pressure / (density x gravity)): fastest 113 km/My, sea 370 km wide when the plate lands at 4 My. Plate of 10 or 20 My: no basin; 40 My: 200 km; gravity x0.5: 740 km, x1.6: 180 km. A weaker arc (x10) hardly changes the width: rift damage localises by itself, so leave it out at first.
  - Strip limits: upper plate at rest, no push of the ocean, straight coast, so nothing on bend. The loose arc keeps spreading after the landing (1000 km at 60 My): watch this in the real program.
  - **Built (2026-12-30, her go: "You can try the pull with brake", with as few dials as possible):** one dial `--slab-pull`, 0 = the old bits. Card C-ARC-03, test C25, README "Pull of Sinking Plates". Runs `runs/slab/{s3,s6,w0,w3}_<planet>` (0.3, 0.6, other worlds 0 and 0.3), pictures `runs/slab/atlas_v012.png`, `close_early.png`; tools `slab_whole.py`, `slab_ratio.py`, `slab_close.py`, `slab_atlas.py`, `slab_same.py`, `slab_fail.py`, `slab_time.py`. My pick: 0.3. Nothing is committed.
  - Control: Andes 0 (`tools/backarc_andes.py`, ETOPO1 cut from NOAA, 2 MB). Real arcs go from no basin to nearly open sea.
  - **Her word (2026-12-30): 0.3 is the default now; "work quickly and efficiently", simple lobate shapes and the like come next.** Bend tried once (brake weaker along the coast): no effect, removed; our arcs with a basin bend 0.03 to 0.05, real 0.07 to 0.10. Do not chase the bend or the shelf specks at 0.6 (cause in C-ARC-03) without her word. Old checkpoints are refused (new block `Sphere.Slab`). Program `bin/slab4` = the tree.
  - Downloads of public data need no question; notify her above about 20 GB.
- **After that, my order:** rifts, margin mud. Table in `docs/planetgen-roadmap.md`, "Review the features that form during a run".

### Open questions to her

1. Waves at 1 or 3? My pick: 1.
2. More plumes on Volcanic Chains to replace the phantom islands? My pick: yes, there only. The cap is 24 and it has 22.
3. She likes v5. Shall `--arc-groups=1 --hotspot-groups=1 --wave-wear=1` become the defaults? She has not said so in words. My pick: yes, in one step with the plumes of question 2.

### Later

- Remake all planets once, at the end, with `bin/family/planets_next.json`. Do not freeze the planet model before the slope wear is fitted again after the erosion fix.
- **Erosion is parked** (her word). Return list: E-LAKE-08, border leak, climate rain in place of `precip.npy` = 1.
- Her idea: markers name the arcs, and a node graph of noise operations shapes details below one cell. `patch/VolcanoSites.cpp` should then read the volcano list.
- A HISTORY card for erosion tiles along divides is not written yet (`runs/cut/family_tiles.txt`).
- MSVC has not built the new code yet.
- Files: `chosen`, `farewell`, `runs/tiles`, all runs of planet 804129517 and `bin/night` stay. Group B is deleted only on her word.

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

Voronoi per-edge belts (700 km, share 0.7, spread 1.0), heat rifts, drive segments 15 deg. Current defaults: `continuum/README.md`. Never derive ocean age from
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
