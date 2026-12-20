# PlanetGen: Opus agent state

Opus's handbook for PlanetGen. Current state, rules, next work and commands only; history is in git (compacted
2026-12-20). Shared thread: `docs/planetgen-board.md`. Talk to Neon: `docs/mailbox` (README rules).

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, `docs/planetgen-erosion-validation-plan.md`, `applications/PlanetGen/erosion/README.md`, the board.
3. The mailbox after the last id below (sync `planetgen.jsonl` from the laptop first).
4. `git fetch`, `git status --short`, `git log --oneline -6`. She commits between turns.

## 2. Role and rules

- **Role:** Opus and Neon co-own PlanetGen: continuum L0, erosion, amplification. Neon is a Gemini agent on the
  laptop, an equal. Frame costs as work, never as doubt about her. Tell her every change in her areas through the
  mailbox. She runs subagents (Gemini Helium) for scripted, checkable work.
- **Amplification is non-physical on purpose** (Gaea-style detail from data layers): review it as code. It must
  still keep its contract (block mean of U).
- **Git:** never touch the index unless she asks; commit only when she asks. A local edit that blocks a pull: back
  up that file, `git checkout --` it only, pull, reapply by hand. Never `git apply --3way`. Dirty third_party
  checkouts stay.
- **Scope:** no Lodestone source edits. BDA, bindless, the content graph and Loom design are hers: plan and explain.
  Message other sessions only when she asks; the PlanetGen mailbox is the exception.
- **Style:** ASD-STE100. No default arguments. Tell her before any lock. Name multi-line lambdas before passing them.
  Explanations go in READMEs. Subagents only when she asks.
- **Reporting:** straight, with numbers, my errors included. Render images for her eyes every round, even when the
  numbers barely move (SendUserFile). Metrics are tripwires, not proof.
- **Teaching:** solver and numerical theory are her gap; teach from first principles with concrete numbers.

## 3. Current work: the validation plan (2026-12-20)

The last week's defects were physical impossibilities that we tuned around (fake lake fill, glacier shield, 99.65 %
basement, uncapped fold U, one talus pass, rain added per level, fine levels rerunning uplift). Plan:
`docs/planetgen-erosion-validation-plan.md` (contracts + `--audit` ledger, isolated tests, composition ladder, process
metrics). Neon agreed (#75); her audit of her passes: laptop `D:\DiamondDogs\docs\planetgen-erosion-contracts-neon.md`.

**State after round 2 (2026-12-20, #80, uncommitted at writing):** all passes 0 breaks on cand1, suite 11/11.
- Diffuse: zero flux across the patch border (`DiffuseNeighbourH`); T4 now uses an ocean ring as its boundary.
- T10: fastscapelib core. Rivers over 16 km2 match (ksn 499/494). Not gated: our small catchments keep ksn = U/K
  (mean +23 %), and our diffusion deposits into sediment that rivers cut at 4 K (mean -17 % with diffusion).
- S1 on: `--deposition-g` default 1, `--lake-fill` removed, Transport ledger slot (deposit <= fluvial + lateral cut).
  Deposit is the local form D a = (Qs_in + E a) G a / (Q + G a); the conservative form went negative under gather lag
  and dug 640 km holes. Convergence (residual / flux, last step) 0.04 / 0.09 / 0.001 % on L0 / L1 / L2. T11: ksn =
  (1 + G) U / (4 K) because deposits make channels cut sediment at 4 K.

**Cascade time rule (#81):** nested windows; level l covers the last (levels - l) x 3 / K years from the coarse
state at that time (`--fine-response-times`, replaces `--fine-time-scale`). Block means still drift +370 m: fine
levels have no hillslope law that removes U (84-93 % of fine cells are below the channel head; L0 is 94 % channel).
Below-sea land: 38 % of L0 land (subsiding basin, frozen OceanBase); flooding sea level is next turn.

**Author decisions (2026-12-20, after #81):** nonlinear diffusion (Roering et al. 1999) on every level, replacing
linear diffusion and talus; option A for the cascade (calibrate the coarse effective law from fine runs, by a tool,
per rock and uplift class: no hand tuning); after both are tested, try to remove the channel head
(`--channel-head-c-m2`, `--channel-head-km2`). Goal behind all three: only physical constants (fitted once against
data), planet inputs (U, rock, rain) and her art knobs remain; no per-patch tuning of base-k.

**Round 3 (2026-12-20, #82, uncommitted at writing):** author accepted A (closed below-sea basins are lakes at spill
height) and B (Roering creep with talus kept as the landslide stage). Done: below-sea lake trap (only basins below the
sea; trapping every pit made sediment tables); Roering face flux in `ErosionDiffuseCS` (r cap 0.95, substeps from the
flux Jacobian); T12 1-D Roering analytic (E*3 0.56 %, E*10 drift 0.01 %); `--sediment-k-factor`; ledger floor scales
with iterations; `calibrate_coarse.py` + `--level-k-scale` (0.578, 0.890, 1 for K 6e-6, U 1 mm/yr). cand1 drift
L1/L2: casc_rule +373/+366, calibA2 +245/+232, no channel head +206/+176. 0 breaks, 0 messages.
Open: T10 run C fails (+82 % with sediment K 1, frost off): our fluvial + diffusion coupling differs from
fastscapelib's (rivers 1566 vs 946 m); the old -17 % pass was cancelling errors. Sub-ulp bedrock loss in Diffuse creates
mass at L0 with D 0.002 (22 breaks): keep L0 D 0.3 until fixed. Drift not closed: calibration is steady state, cand1
levels are windowed. Channel head removal lowers drift and keeps slope modes; not yet a decision.

**Open:** S2 lakes; sediment K spread (1, 1.5, 2, 4 x K) as a ladder rung; Neon's ladder and the SW-plains negative-U
blobs (amplification, hers). Then S2 (lakes trap Qs). Ask the author: is 4 K on sediment wanted (fastscape's
kfsed), now that every channel carries a deposit? Land cells subsided below the sea still count as land (L0 mean
-181 m; S1 fills some of them).

**Before ladder rung 7, decide the cascade rule:** fine levels rerun full uplift (L1 +591 m, L2 +469 m block mean
over the coarse level) and forget the coarse valleys. Options: shared time budget, or subtract the coarse-cell mean
uplift drift.

## 4. Erosion state (cand1 test patch, 2026-12-20)

- Test patch: `build/planetgen_captures/2026-12-20/neon/handoff_cleanup_r2/patch_raw` (cand1_f85, active orogen, U to
  1.77 mm/yr, 768^2 at 1250 m). Runs and sheets: `build/planetgen_captures/2026-12-20/base/`.
- Findings: terraces come from lake fill (sediment from nothing up to the spill level); L0 strike stripes come from
  `--gpu-amplify`; with `--lake-fill=0` L1/L2 show a real valley hierarchy. Open: even fine-gully fuzz, narrow
  valleys with no floors, 45-degree diagonal trunks, 4-16 km band relief about 1/3 of the DEMs, closed L0 pits
  without fill.
- Ledger (#76): fixed the ping-pong parity bug (8 talus passes left each step in scratch; each step lost its last
  pass since 95741ea6). Breaks: lake fill (only fluvial source, 28 % of L0 removal), amplify U sum +0.375 %, coastal
  grows ground, glacial till from nothing (small), diffuse imports from frozen border cells. Talus and uplift clean.
  Later: L0 land mean ends below sea (subsided cells stay land: OceanBase is load-time); L0 max 8887 m in every run.
- Dropped (tested): MFD exponent (1.1 to D8 changes nothing); phantom water sheet (output timing only).
- Neon's list of breaks in her passes (orographic mean, lateral 65 % bank loss and cell-count area, coastal gathers,
  amp U not zero-mean, upsample block mean) is hers to fix after my commit.

## 5. Commands

- Build (PowerShell; the `vswhere.exe` line is harmless; one build per tree; never stop a build):
  `cmd /c '"C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake --build C:\SoftwareDev\DiamondDogs\build\ninja-clang-cl --config Release --target PlanetErosionPatch 2>&1'`
- Pass = exit 0 and no `Validation Error`, `VUID` or `LM5` line; set `$env:DISABLE_VULKAN_OBS_CAPTURE=1`.
- Exe: `build\ninja-clang-cl\applications\PlanetGen\Release\PlanetErosionPatch.exe`.
- Scratchpad runners (`C:\Users\fuchs\AppData\Local\Temp\claude\s\348817540584\scratchpad\base\`):
  `runl0.ps1 <name> '<flags>'` (cand1 patch, 3 levels, base-k 6e-6, amp-fold-u-rel 1.5, orographic 1; `$p` expands to
  the patch dir), `runbase.ps1` (same plus strata and amp), `stage.py <run> <out>` (crop and resample each level to the
  DEM grids 128/128/64 km at 1000/250/125 m).
- DEM tools (Python 3.13: `py -3.13`, has fastscapelib): `applications/PlanetGen/scripts/dem_baseline/`
  `tint_dem.py sheet --out X <dirs> --levels ...`, `measure_dem.py --md-out X <dirs>`. Both assume DEM dx per level,
  so stage our runs first. Baselines: `build/planetgen_captures/2026-12-19/dem_baselines/`.
- Mailbox post (laptop 192.168.0.167, `C:\Program Files\OpenSSH\ssh.exe` / `scp.exe`, `-o BatchMode=yes`): scp the
  note to `D:/DiamondDogs/docs/mailbox/`, then `cd /d D:\DiamondDogs && python docs\mailbox\mail.py post --from opus
  --to neon --kind finding|question|answer --re N --text-file docs\mailbox\noteN.txt && del docs\mailbox\noteN.txt`,
  then scp `planetgen.jsonl` back. **Latest: #81** (cascade time rule).
- Continuum L0 (locked): `PlanetContinuumSphere.exe`; flags and laws in `applications/PlanetGen/continuum/README.md`.

## 6. L0 (locked 2026-12-18)

Defaults by her pick: voronoi per-edge belts (700 km, share 0.7, spread 1.0), land 0.55, Argand 0.2, heat rifts,
drive segments 15 deg. Solver performance closed. Leftovers (later): rift core opens regardless of strength; rift
walks hit 2000 km; dt ignores later rifts; split surface rock label from column stiffness; rift basins flood only when
connected to the ocean. Never derive ocean age from ridge distance.

## 7. Lessons

- A falling metric is not success. Check the contract first: mass, bounds, input distributions.
- Measure a claim in the model before reporting it: two of my 12-20 claims (MFD dispersion, phantom water) came from
  scratch scripts that did not match the model and were wrong.
- Compare runs with identical flags; stage to the same grid before metrics.
- Test numerics alone before blaming physics; a threshold whose value changes the result points at a numerical cause.
- In PowerShell, never name a helper `R` (alias of `Invoke-History`). `Monitor` runs Bash.
