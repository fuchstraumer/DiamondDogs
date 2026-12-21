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

**Rounds 2-3 (#80-#82, committed eb20fc63):** S1 sediment, ledger, zero-flux diffusion border, cascade time rule,
below-sea lake trap, Roering creep (T12), `--sediment-k-factor`, `calibrate_coarse.py` + `--level-k-scale`.

**Round 4 (2026-12-20, #83, uncommitted; test file and `band_check.py` staged):**
- Cloud brief (docparse-storage `plans/2026-12-20-planetgen-t10-d8-and-l0-amp-tests.md`). T10 now gates on D8 with a
  zero-flux-border reference: run C +2.7 %. 80 % of the old gap was the MFD law (fastscapelib (A w)^m, ours A^m w,
  goSPL form, kept by the author), the rest fastscapelib's fixed border. Suite 12/12.
- Amplification (`Amplify.slang`, `ErosionGraph.cpp`): segmented folds (smoothstep mask gates fold U, U contrast and K
  contrast), folds buried by basin fill, plains swells rises only and added after the 25 km zero-mean high-pass.
  Waves cut to a -5 m wave base (`Coastal.slang`). The old-belt K boost was not the cause.
- Diffuse rounding bias (`AddUnbiased` in `Erode.slang`): sub-ulp losses from tall bedrock vanished while gains landed
  in thin sediment; stochastic rounding, hash mixes step and delta. 0 breaks at D 0.002/0.25/1. Proven with a
  float32 numpy copy of the pass.
- Basin fill supply (`PatchData::SedSupply`, Uplift pass, ledger field `SupplyExpected`): sediment max(-U,0) x
  smoothstep(basin_fill_km) per year. cand1 NE "channel" was a dry hole (-7 km) from planet basement subsidence without
  the planet's 5-8 km fill; now a flat basin plain at about 2 km. #83 asks Neon to fix the inspector atlas, which drew
  that basin as ocean and misled the author.
- Fine D 0.25 + 12 fine response times + D 0.25 truth fit (`--level-k-scale=0.473,0.673,1`; 0.563 at 625 m) is the
  best L1/L2 look so far. Fine D raises drift (diffusion moves mass, removes none). Run `fill_cal25_frt12`: drift
  L1 +343 m, L2 +304 m, 0 breaks. Images: `build/planetgen_captures/2026-12-20/lookdev_fill/` (L0/L1/L2 native, planet
  crop of frame 85 with boxes).
- Author decisions: stop chasing physics for drift; anchor block means; then lookdev (art knobs on a verified core).
  She finds L0 nearly done; L1/L2 still too uniformly dense, L2 plateau stepping; wants wide sediment-floored valleys
  (glacial troughs and aggradation are missing processes: S2 and glaciers).

**Round 5 (2026-12-20): block-mean anchoring done, uncommitted.** `--anchor-block=8` (erosion README section). With the
`fill_cal25_frt12` flags: drift L1 -3 / L2 +1 m (was +343 / +304), per-cell rms 208 / 86 m, 0 breaks, suite 12/12, 0
validation messages. Cost: the L1 west sediment plain (mostly drift) is gone. Run `base/anchor8`, sheet
`base/anchor8_sheet.png`, images `lookdev_anchor/`. Mailbox latest #84. Block 16 (`base/anchor16`): drift -3 / 0 m,
rms 273 / 119 m, 0 breaks; smoother, but still no wide plain, and slopes and curvature drop further from the DEMs.

**Round 5b: S2 lakes done, uncommitted** (README "Lakes S2"; ErosionLakes.cpp, fill-spill-merge in double; her review
found the faults of the first version). Anchoring now height-weighted (continuous between blocks); no lakes on ice.
`base/lakes8d`: 0 breaks, drift -3 / +3 m, suite 13/13 (T13 exact). Lakes on 4.3 / 4.6 % of L1/L2 land, one deeper
than 100 m per level. L0 has thin lakes along river channels (small area): check for in-channel deposition steps.
Maps: `lookdev_lakes2/` (`scripts/erosion/lake_map.py`). Mailbox latest #86.

**Open decision (hers):** anchoring weight. Uniform (lakes8b: L2 slope p50 17.0 deg, a few dammed valley lakes) vs
ridge-weighted (lakes8d, current code: clean lakes, L2 slope p50 12.3 deg against DEM 16.8-24). Neither is clearly right.
Run and render commands: `scripts/erosion/README.md`, "Running and looking at runs" (`run_cand1.ps1`, `drift_check.py`,
`lake_map.py`).

**Batch A (host precision, 2026-12-20):** her list plus a second opinion, checked. Done: one float/double
Priority-Flood template with the GPU's diagonal eps (the CPU start fill used a flat eps: a diagonal could start under
the GPU fill); lake routing flood in float, seeds >= float ground (was a round-to-nearest bug of mine); SDF in double,
infinity handled, half-cell offset, shelf 0 guard; ledger floor by ulp and pass counts; FillEpsM warning (fires: 1e-3
is 1-2 ulp at 4-9 km). Run batchA: 13/13, 0 breaks, 0 msgs, drift L1 -8 / L2 0 m; the L1 terrain and its lakes
changed a lot (open cells 10.4k -> 18.5k) from small changes. A/B (runs/abSdf, abEps, headRerun, batchA2): runs are
bit-exact repeatable, HEAD reproduces lakes8d exactly, and EACH single change alone moves L0 by 145-170 m RMS and
L1/L2 by 190-310 m. No one change is at fault: the cascade is chaotic in detail. Lake share spread over the 4
realisations: L1 4.3-7.6 %, L2 3.3-8.4 %; slope p50 (np.gradient) L1 8.3-10.1, L2 9.9-11.1 deg. Single-run
comparisons (the anchoring decision included) are inside this spread: judge with ensembles. Batch B done (shaders: one sea
level in StepState[1], one ocean rule, GPU EDT, frost uniforms, Amplify shift, orographic per-axis dx): 13/13, 0
breaks, 0 msgs, drift L1 0 / L2 +2 m, lakes L1 5.2 % / L2 3.9 % (inside the spread). Open forks for her: height
datum, origin method (hi/lo or patch-local), CFL 0.20/0.25.

**Next turn:** her anchoring decision, L0 channel lakes, then lookdev knobs (strata contrast, 5-20 km K variation, fine orographic
rain). Dry world and wind (aeolian) erosion: her idea, later.

**Open:** bars and islets (S3 marine); sediment K spread rung; Neon's ladder; DEM tools assume 3 levels.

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
  then scp `planetgen.jsonl` back. **Latest: #83** (round 4, inspector request).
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
- A landform that is physically absurd (dry land 7 km below sea) is an alarm, not a look problem: trace it to the input
  at once. It sat in every sheet for days.
- A reference test that fails may compare two definitions; make both sides identical (D8, same border) before blaming
  the solver.
- Float32 heights: a change below one ulp vanishes. With many substeps that is a bias, not noise; check with a float32
  CPU copy of the pass.
