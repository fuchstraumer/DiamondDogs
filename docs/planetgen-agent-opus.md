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

**My part, in order (one C++/Slang editor at a time; Neon waits for my commit):**

1. **`--audit` ledger: built 2026-12-20, uncommitted** (README "Audit ledger"; results in mail #76). Design: after each erosion pass, a reduction pass sums per-cell
   deltas of bedrock, sediment and ice over land, export at ocean and border cells, uplift added, and counts of
   bound breaks. GPU second stage reduces to one value per (step, pass) into a small buffer; the host reads it once
   per level, sums in double, checks each pass against its contract, prints the first break (pass, step, count,
   worst value), writes `audit.json` beside `run.json`. In-place passes get their input copied first.
2. **Contracts and constant audit** for uplift, fluvial, diffusion, talus, glacial (table in the erosion README).
3. **fastscapelib differential test** of the core (uplift + fluvial + diffusion) against
   `scripts/erosion/e0_reference.py`: per-pixel and slope-area tolerances (#53 was informal only).
4. **S1** (Yuan et al. 2019 xi-q, single grain, `docs/planetgen-sediment-plan.md`): Qs flux, deposition G Qs / Q,
   ledger closes to export; delete the lake fill pass.

Then Neon: input card, `--layers=` mask, fixes in her passes, synthetic generator, isolated tests, ladder. Her
subagents: 18-region DEM set (committed 94148413) and process metrics in `scripts/dem_baseline/`.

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
  then scp `planetgen.jsonl` back. **Latest: #76** (my ledger results).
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
