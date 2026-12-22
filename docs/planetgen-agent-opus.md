# PlanetGen: Opus agent state

Opus's handbook for PlanetGen: rules, current state, next work, commands. History is in git (last long version: commit a0d48256; the
one of 2026-12-22 noon: `build/planetgen_captures/premerge_backup/`). Shared thread: `docs/planetgen-board.md`. Neon: `docs/mailbox`.

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file. `applications/PlanetGen/erosion/README.md`: "Lake outlets", "The border of a fine level", "Block-mean anchoring".
3. The mailbox after the last id in section 3. `git status --short`, `git log --oneline -6` (she commits between turns).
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

## 3. State at the compaction of 2026-12-22, afternoon (start here)

**Git.** Merged origin/dev/lodestone (Neon's a889cf6c) into dev/lodestone: merge commit 8dc71f19, not pushed. All erosion work of today is
UNSTAGED in the main tree, for her to review and commit: `applications/PlanetGen/erosion/*`, `scripts/erosion/test_erosion_passes.py`,
`assets/shaders/compute/PlanetErosion/Erosion/{Audit,Bindings,Drainage,Erode}.slang`, `foundation/include/math/MathDouble*` and its test,
one include in `patch/PatchKinds.cpp` (Neon forgot it; her commit did not compile), docs. Not mine and unstaged: `SphereMgSetup.cpp` (Loom session's fix, for her), OceanFft, PlanetView, scalability docs. Backup of the diff
before the merge: `build/planetgen_captures/premerge_backup/all_unstaged.patch`. Mailbox: read up to #90; mine since: #91.

**What today's work does** (details in the erosion README):
- Creep: the rounding hash includes the substep (`Erode.slang`). Diffuse ledger breaks are gone.
- Anchor: follows the coarse path in time (`AnchorFrameH`), not the coarse end.
- Border water: `BuildEdgeInflow`. L1 gets the exact water and sediment that L0 routes across the border, through time. The old rule counted
  a river once per border cell (71,500 km2 in at D, about 20,000 real).
- Border walls: a border cell drains only where the coarse level sends more out than comes in within 4 coarse cells.
- Lakes, lowest first: one eps flood from the sea and the border; a lake fills when the flood reaches the cell it spills into. No stuck
  rivers by construction. Winding routes through lakes (`LakeRouteCost`, her yes); the delta spokes are gone.
- Coast specks (subagent): a pit whose rim is below the sea belongs to the sea. F: 75 specks on L1 -> 0.
- `MathDouble`: `LoadFloat`, `StoreFloat`, `StoreInt32` (Load and Store are Neon's). `CarveStartPits` removed (her call).

**Results.** Suite 20/20. Six sites (A, B, C, D, F, G; runs `low_*` in the clone -diag2): 0 ledger breaks, 0 stuck cells, 0 holes to the sea,
worst one-step rise 2.3 km (A L1; was 13.7 km at B), L1 water balance within 2 %. L1's big rivers follow L0's. Main tree equals the clone
bit for bit (`main_D`). Sheet: `runs/low_sheet.png`.

**Questions for her (remind her):**
1. **Flow passes.** 64 passes do not settle when rivers shift on a plain: L2 at D sends out 25 % more water than enters. With 256 it is 1.00
   on L1 and L2. Cost about 0 to 35 % per step (noisy timing). My pick: 256 now; pointer jumping later in the performance round.
2. **Sediment of a closed basin** (subagent, traced). A closed lake loses its water at one cell, area 0, and the whole river's sediment drops
   there (13.7 km in one step at B). Not seen in today's six sites, but the cause is still in the code. Options: the host fills the lake floor,
   lowest cells first (pick); an even layer; a delta that grows. Patch: `premerge_backup/pile_and_hole.patch` (old base: bring over by hand).
3. **River cut under ice** (subagent, traced). The ice refills each cut, so the river cuts to the sea. Pick: under ice, a river cannot cut below
   the lowest bed it flows to. Glaciers can still overdeepen. Same patch.
4. **Anchor limit per cell.** The limit of 2 mm/yr holds per block; a weight gave single cells -10.5. Pick: clamp each cell. Same patch.

**Next, in order:** (1) her answers, with tests; check drift after 4. (2) SIMD and less work: `planetgen-simd-audit.md`; timers first, then
`SaddleBetter` (not transitive: compare 1 mm height bins, then kept, drop, tie), then a new L0 reference, then the bit-exact items. (3) Parent
level for L0 (her choice): 5 km cells; new names L0 to L3 (5 km, 1250, 312.5, 156 m); L0's border follows it with `BuildEdgeHistory` and
`BuildEdgeInflow`. The wider cut: Neon's `PlanetPatchExtract` (`applications/PlanetGen/patch/README.md`); the capture cells600_5my_o8_s804129517
f85 is on the laptop. Amplification once at 1250 m detail; the parent takes its mean. (4) Marine S3, two grain sizes. (5) Wind: sand at our scale
plus procedural dunes, after Duet's research (brief: `planetgen-research-brief-marine-aeolian.md`). (6) Live preview with six knobs (E6).

**Open, not now:** isostatic rebound (no level has it; Airy returns about 82 % of the removed rock; regional, so it belongs on the parent or L0;
#89 says it matters for the 7 to 8 km plateau). L1 erodes a young plain slower than L0 (D: rivers 2 to 4 times steeper for the same area;
the anchor removes 230 m): K calibration. A maze of ridges along the grid axes on L1 plains without the anchor. Coasts with 45 degree edges.
L0 lakes deeper than 1 m 0.1 -> 0.4 % (one run). Relief depends on the time step. Sites E, H, I, J not rerun. Four copies of Priority-Flood (#90).

**Clones** (mine, for subagents): `C:\SoftwareDev\DiamondDogs-diag` and `-diag2`, both subagents finished. Useful to build while the Loom session holds
the main tree: copy the changed files there, build, and set `$env:PG_ROOT` for `pair.ps1`.

## 4. Commands

- Build (PowerShell; the vswhere line is harmless; one build per tree; never stop a build):
  `cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch 2>&1'`
- Pass = exit 0 and no `Validation Error`, `VUID` or `LMnnn`, with `$env:DISABLE_VULKAN_OBS_CAPTURE=1`. Suite: `py -3.13 applications\PlanetGen\scripts\erosion\test_erosion_passes.py` (1 min).
- Runs: `build\planetgen_captures\tools\pair.ps1 'name|--anchor-block=8 --roi-x=0.28 --roi-y=0.25' 'name2|...'` (standard flags added, four at once is
  fine, 4 to 5 minutes). Output `build/planetgen_captures/runs/<name>/level_{0,1,2}`. Check that three levels were written.
- Sites (roi x, y): A 0.12 0.12, B 0.36 0.16, C 0.80 0.34, D 0.28 0.25, F 0.62 0.74, G 0.42 0.84. Dry window for wind: 0.73 0.26.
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
- The cascade is chaotic in detail and repeats bit for bit. One run per option is inside the spread; a change on L0 moves every site.
- Count lakes by depth. Most marked cells are full lakes: wet floodplain, 0 m deep.
- The preview (`--lake-every=25 --area-passes=8`) is not valid for plains and lakes.
- Float heights: a change below one ulp vanishes, and one ulp stops a river. Two surfaces that must be ordered need one computation.
- A run whose outer log has the wrapper's log name never starts and still reports exit 0. Nested quoting drops flags: check run.json.
- Wrong turns, do not retry: MFD exponent; block size or in-block weight for the lakes; ice as the cause of T16's plateau.
