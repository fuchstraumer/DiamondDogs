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
breaks, 0 msgs, drift L1 0 / L2 +2 m, lakes L1 5.2 % / L2 3.9 % (inside the spread). Forks decided: CFL stays 0.20;
height datum and origin fix DEFERRED to planet scale. Why: a datum gains only x1-2 here (heights are from sea level,
relief ~ magnitude); origins <= 440 km give a 3 cm ulp; a wrapped patch-local origin needs a periodic noise hash
(the lattice hash is not periodic, so a wrap breaks level-to-level and seam continuity).

**Anchoring note (her request):** regional climate models fix the same fine-in-coarse drift with spectral nudging
(von Storch et al. 2000, Mon. Wea. Rev.; from memory, not checked): nudge only long wavelengths, leave short ones
free. By that logic the in-block correction should be smooth (uniform/bilinear), not ridge-weighted. Multigrid FAS
corrections are smooth too. Decide with seed ensembles: one run per option is inside the realisation spread.

**Thin L0 channel lakes (2026-12-20, open):** real and caused by the lake coupling: 117-142 thin depressions per L0
realisation with lakes on, 29 with --lakes=0 (scripts/erosion/thin_lakes.py: PD fill, length >= 8 cells, cells < 2.5 x
length). Median depth 7 m, trunk rivers (A p50 371 km2), deep valleys (wear 5.6 km), ~160 m sediment, bedrock sill
62 m in 73/105. Ruled out: ice, uplift at the sill, rock layer, river flow depth (18/105). Added (unstaged) a
no-incision-under-lake gate in Erode.slang (physically right): run gateL0 thin 109, depression cells 47k -> 23k, so
not the main cause. Next: a debug switch that labels lakes but lets sediment pass (no trapping), compare thin counts.

**No-trap ensemble (2026-12-20).** `--lake-trap=0` (debug: open and closed lakes pass sediment on; sinks keep all; lake
gate on). L0 only, 3 realisations each (sea offset 0 / 1 / 2 mm), thin lakes (count, cells): lakes on 109-182
(2340-4296); no-trap 62-76 (1447-1906); lakes off 29-39 (685-783). All exit 0, 0 messages, 0 breaks. ens_on_r0 equals
gateL0 bit for bit, so the switch is neutral at 1. Trapping explains about half of the excess; the rest is another
part of the lake coupling. Runs: `build/planetgen_captures/runs/ens_{on,off,notrap}_r{0,1,2}`.

**Next turn:** her choice on the no-trap result, then her anchoring decision, then lookdev knobs (strata contrast, 5-20 km K variation, fine orographic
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

**In progress (2026-12-20, she said go; usage 99 %):** test the spill route for the remaining half of the thin L0 lakes.
Plan: on ens_on_r* vs ens_notrap_r*, compare the sill (outlet) cells of thin lakes: wear and area there against the
lake floor. If the sill gets little incision while the lake area is large, the flat water surface spreads the MFD flow
and starves the sill. If interrupted: rerun this check from the runs folder; no code change is pending.
Result (scratchpad sill.py, 6 runs): at the sill (ring cell nearest the fill level) drainage area is only 2-3 % of the
lake's largest area, in both lakes-on and no-trap; wear at the sill equals the lake floor (ratio 0.97-1.04). So the
river does not pass through the sill: the sill is starved and not cut. Caveat: the sill pick takes one ring cell, and
ties are possible; check the routed outlet before a fix. Fix is a modelling fork for her.
Outlet check (scratchpad out.py, outlet = ring cell with the largest drainage area): the earlier sill pick was the wrong
cell in 76-89 % of lakes, so the "2-3 % area at the sill" result is withdrawn. The real outlet carries a median 0.49-0.60
of the lake's largest area; only 24-34 % of lakes send >= 90 % through one cell. Outlet wear = lake floor x1.05-1.15.
Reading: the outflow splits over several rim cells (likely MFD on the flat water surface), so no single outlet gets the
full river and cuts down. Same with no-trap. A fix (e.g. single outlet / D8 off lake surfaces) is her fork.

**In progress (2026-12-21): single lake outlet.** She chose one outlet cell, spec in
`C:\SoftwareDev\docparse-storage\notes\2026-12-21-planetgen-lake-outlets.md` (section 4 rules, section 5 tests T-a,
T-b). Steps: (1) host seeds distance 0 at CellHere only; (2) tie-break: saddle tolerance, steepest exit, cell hash,
hysteresis; (3) host writes a per-cell lake receiver (D8 dir, lakes + a short spillway past CellThere), GPU
ComputeReceivers uses it; (4) T-a two-sill test; (5) T-b ensemble + out.py + thin_lakes.py. Check the code for which
steps are done.
Status 2026-12-21: steps 1-4 done (ErosionLakes SaddleBetter + one seed + LakeOutputs.Receiver + spillway 8 cells;
LakeRecv buffer; Drainage.slang ComputeReceivers forces D8 where LakeRecvIn >= 0; T14 two-sill test PASS 100 %).
Step 5 running: runs out1_{on,notrap}_r{0,1,2}; then scratchpad out.py and thin_lakes.py on them.
Result 2026-12-21 (out1 runs, single outlet): outlet carries the full lake area (p50 0.92-1.01; >= 90 % through one
cell in 75-82 % of lakes on, 52-64 % no-trap; target 95 %). Thin lakes on 67-120 (was 109-182), no-trap 45-47 (was
62-76), off 29-39. Outlet wear still = lake floor (0.96-1.03): no cut yet. FAILURE: Transport ledger break 1 in
out1_on_r0 (step 328) and out1_on_r1: deposited 2.8e13 vs removed 1.1e13 m3. Suspect a routing cycle: forced receivers
(the outlet steps up by eps, and the WaterH the GPU refills drifts for 25 steps) plus MFD back into the chain. Not
fixed. Next: find the cycle cell at step 328, then guard (e.g. drop a forced edge when its target is not lower on the
current WaterH, except the outlet step).
Spillway fix 2026-12-21 (out2 runs): the spillway no longer steps back into its own pool or chain; a spillway that
cannot leave the rim undoes the outlet edges. The over-deposit fell from x2.5 to x1.002-1.06, but the breaks rose:
6 / 9 / 1 on out2_on_r0..2 (first at steps 235 / 208 / 256), 0 on no-trap. Cause still unknown: a cycle at a chain end,
or the WaterH that drifts for 25 steps, are suspects. Not fixed. Thin lakes: on 91-98, no-trap 47-61; outlet single in
74-85 % (on). Dam classes (scratchpad dam.py; sediment dam = rock above the lake floor < half the dam height;
confluence = a cell past the outlet with >= 2x the lake area): on 5-10 confluence, 13-18 sediment, 68-74 rock;
no-trap 3-9 / 7-15 / 32-43; off 0 / 1-8 / 27-31.
Guard 2026-12-21 (out3): GPU uses a forced receiver only when strictly lower on WaterH -> 0 breaks in all 6 (cycles
confirmed as the cause), but single outlets fell back to 23-31 % (the outlet step is uphill by the fill eps). Next try
(out4, running): open lakes stand k_SpillwayCells+3 ulp over the spill; outlet and spillway are stepped down one ulp
per cell and seeded into the routing fill (spillway now walks the ground, before the flood). T13, T14 pass.
out4 result: 0 breaks, but single outlet only 20-25 % (on). Root cause found: the lake surface goes stale. A step is
15 kyr, so uplift is ~15 m per step; FillStartWater added it per cell to LakeWater even on the update step, and lakes
update every 25 steps. W spread inside one lake at the end of a run: median 12-47 m, p90 ~300 m. The T14 bowl hides it.
out5 (running): UpdateLakes solves on the predicted next ground (uplift read back, + AnchorU, + SedSupply, same float
formula as ErosionUpliftCS), the GPU adds no lift on the update step, anchor runs before lakes, new --lake-every=N
(default 25). Runs out5_e{25,5,1}_r{0,1,2}; evaluate with thin_lakes.py, scratchpad out.py and w.py. Suite 14/14.
out5 result: --lake-every=1 gives 92-95 % single outlets (w.py, model lakes) and lakes flat to 0.3 mm; 5 gives 63-71 %,
25 gives 53-60 %. Staleness confirmed. BUT every=1 has 8/3/8 ledger breaks and sediment towers to 12-20 km, with the
downhill guard on (no cycle possible), so "cycles were the cause" is WITHDRAWN as the full story. Thin lakes do not
fall (42-138 at every=1, 74-164 at 25): split outflow is not what keeps them. Cost 235 ms/step vs 12.
out6 (running): every=1 with --area-passes=64. Suspect: the warm-started SedFlux/area Jacobi (64 cells reach per step)
counts sediment on the old and the new path when a forced river switches. 0 breaks there would support it.
out6 result: breaks 1/0/1 (were 8/3/8), 3-5 % over, no towers (max 8887 m), single outlet 99-100 %, passes cost almost
nothing. Supports the unconverged warm-started sediment gather as the cause; the last 2 breaks are not proven to be it.
Thin lakes 106/130/215: NOT reduced. README "Lake outlets" written. Defaults unchanged (--lake-every=25, 8 passes).
Next (her call): start the sediment gather from zero each step (on an acyclic graph it rises from below, so it cannot
over-deposit; what does not arrive in time counts as export), then the cost of the host lake solve.

**Time-step test (2026-12-21, running).** Thin-lake depth p50 (16-18 m at --lake-every=1) is about one step of uplift
(15 m), so many may be one-step ponds. Runs ts_{30,7p5}_r{0,1,2}, ts_3p75_r0 (same 7.5 My; 15 kyr = out6_e1), and
ts_15_r0_s{499,495,475}, ts_7p5_r0_s999 (stopped early = earlier snapshots). Evaluate: scratchpad ts.py. Her idea if it
holds: treat the water and valley collection inside a step properly (sub-step routing), not only smaller steps.
Time-step result: NOT step artifacts. Depth p50 9-16 m (30 kyr), 16-18 (15), 13-22 (7.5), 15 (3.75): no trend. 92 / 87 %
of thin lakes were already ponded 5 / 25 steps before. Land mean falls with the step (712 / 672 / 603 / 579 m): the
result is not dt-converged. 0 breaks at 30, 7.5 and 3.75 kyr.
Where they are (scratchpad why.py, why2.py): 69-89 % of thin-lake cells have U < 0, against 28-32 % of open river cells.
They sink ~1.5 m a step and gain about that in sediment, but do not fill: 88-98 % of river pond cells get > 1000 m of
supply a step and stay ~4 m below the water (why3.py). Suspect: LateralErode still cuts under lakes (the under-lake
gate is only in stream power), and SedOutflowM3Yr fills only to water minus this step's cuts. Test: nolat_r{0,1,2}
(--lateral-strength=0). If W-h goes to ~0, gate lateral erosion under lakes too.
nolat result: ponds still ~4-7 m short; lateral erosion REFUTED. Traced cell by cell (200-step debug runs, debug code
removed): SedDeposit fills the ponds (gap 0.02 m), then the COASTAL pass digs them out by ~4 m each step. Cause: its
alluvial fan term, dSedFan ~ (sed_nbr - sed), diffuses sediment THICKNESS on any land under 0.14 slope, at any height:
a thick valley fill moves uphill onto thin banks, so ponds deepen and sills rise. Test running: nocoast_r{0,1,2}
(--coastal-strength=0). Proper fix (her fork): drive the fan by surface height, limited by the donor's sediment.
SECOND BUG, not fixed: SedDeposit raises single cells by absurd heights in one step (audit max_raise_m, Transport):
lakes off 1.4 km, ens_on 27 km, out4 266 km, out5_e1 10 456 km, out6 2 708 km. The river cut of the next step removes
it, so the ledger passes. Suspect: the closed-basin sink (state 3) keeps a whole river in one cell. Single receivers
made it much worse. Deposit and river cut are ~2-3x uplift every step.
nocoast result: CONFIRMED. Thin lakes 25/27/21 (were 106/130/215; lakes off 29-39). River ponds fill (63/99/100 %).
0 breaks, suite 14/14. --coastal-strength=0 also turns off waves and beaches, so it is a test, not the fix.
Towers still there: Transport max raise 1096-2536 km; nocoast_r0 ENDS with a 348 km sediment cell and passes the ledger.
Not tested: the fan fix with the old routing (--lake-every=25, 8 passes); the single outlet may not be needed for this.
Next (her call): fan by surface height; then trace the tower cell (state 3 sink suspected); add a ledger check on
max_raise_m. Do not commit the single-outlet work before the towers are fixed.

**Fans and piles (2026-12-21).** She chose surface height for the fans: done in Coastal.slang. Thin L0 lakes 106-215 ->
7-15 with that alone, 6/11/10 with the lake fixes (runs same_r{0,1,2}, --lake-every=1 --area-passes=64; 0 breaks, suite
15/15, single outlet 97-99 %, 127 ms a step). One default run (same25_r0): 26 thin, single outlet 54 %, 7.8 ms.
Piles (Transport max raise): 2 708 km before; now 15/22/17 km, 47 km in the default run. Found and fixed: the 256-round
merge limit (old code, silent), lake routes stopped at bridge cells, touching lakes at one level lost their outflow.
LEFT, her fork: the closed-sink rule. Cause seen in pile_b1: the GPU splits a big river (MFD) into a one-cell pit that
the host (D8) calls dry, and state 3 keeps everything. Options: cap the sink at its spill level and pass the rest on;
or route big rivers one way on the GPU too. My pick: the cap.
New: audit.json per_step_max_raise_m. Not done: L1/L2, the default interval, the median 550-700 m rise per step.

**Closed basins fill to the rim (2026-12-21, her choice).** Routed like open lakes; LakeLoss takes the water off at the
outlet. State 3 = dry basin floor. Runs rim_r{0,1,2}: max one-step rise 1.4-1.6 km (was up to 2 708), thin lakes
12/9/8, 0 breaks, suite 15/15, 126 ms a step. rim25_r0 (defaults, one run): 6.1 km worst, 34 thin, single outlet 59 %.
Open: the median step still raises some cell 430-710 m (not looked into); the default interval (25) keeps stale lakes;
L1/L2 and the anchor not run with any of this; the land mean depends on the step size. For Neon: state code 3 changed.
Cascade rim_cascade: exit 0, 0 messages, 0 breaks, worst rise 621 / 319 / 84 m on L0 / L1 / L2.
NEW ARTIFACT (seen on lake_map, not in any number): straight sediment causeways across big lakes (rim_r0 NE lake). The
lake receivers are a breadth-first D8 tree, so rivers cross a lake on straight lines and fill each cell on the line to the
surface. See runs/causeways.png. Fix idea: spread the lake's sediment by depth instead of along the water route.

**Deltas (2026-12-21, her choice).** Inside a lake the flow is MFD toward the outlet (LakeRecv -2), with near-round
distances (2 / 3 ulp steps). Causeways gone on the maps. Runs round_r{0,1,2}: thin lakes 9/13/6, single outlet 99-100 %,
worst rise 0.9/1.8/1.5 km, 0 breaks, 125 ms a step. round_cascade: clean, worst rise 669/355/116 m on L0/L1/L2. Suite
15/15. Open: the default interval (25, 8 passes) not rerun with deltas; sharp drop at the delta front under water.
Lake interval with deltas (3 runs each): every 25 steps, 8 passes (defaults, 7.7 ms): thin 37/20/37, single outlet
56-60 %, worst rise 3.0/2.7/4.9 km. Every 5, 64 passes (30.6 ms): 24/24/27, 56-62 %, 2.2/1.5/1.8 km. Every step (125 ms):
9/13/6, 99-100 %, 0.9/1.8/1.5 km. 0 breaks in all, no causeways in any. The default is her call.

**Default is now every step (2026-12-21, her choice): `--lake-every=1 --area-passes=64`.** Bit-equal to round_r0. Then a
visual audit of ten new places: `docs/planetgen-audit-locations.md` has the list and the order. Main find: the border cells
never move, so each patch gets an edge wall that dams it (L0 too). **Next turn:** the edge wall, with her.
The Loom header change (Graph::Write) and a RhiResources change (PersistentlyMapped needs host-coherent memory) landed on
2026-12-21, unstaged. PlanetErosionPatch is not built with them yet: after the next build, run the suite and compare one
L0 run with round_r0 (bit-equal expected) before any erosion change.

**Edge wall and bedrock clamp fixed (2026-12-22).** New Loom code: suite 15/15, L0 bit-equal to round_r0. Her commit cb212137 holds
the lake work of 2026-12-21. Then two fixes, staged for her: (1) `UpsampleCascadeLevel` floored the bedrock at 0.5 m, not the ground (2.4 km too high under
deep fills); (2) the fine border follows the coarse run (`--edge-follow`, `BuildEdgeHistory`, `SetEdgeUplift`; the rate goes
through `AnchorU`). Suite 16/16 with T16, L0 still bit-equal. Lesson: a moving border hides a wrong start, as the anchor did;
T16 checks the start and the end separately. Numbers: audit-locations item 1.
**Her question: is this the right path?** She fears that we drift from art direction and fast iteration. Facts for it: L0
preview (`--lake-every=25 --area-passes=8`) 4.3 s for 500 steps, 1.4 s for 100; whole 3-level cascade 11 s against 2.7 min
with the defaults. Knob sheet `runs/knobs.png`. The lone ridge at G (she loves it) is mostly the procedural plains swell
(`--amp-plains-u-rel`): rise 687 m with it, 140 m without. The plateau in the NE is the planet's filled basin that rivers
have not reached (U about 0, worn 0 to 250 m); the lowland in front was 7 to 8 km high at the start and lost 6 to 8 km.
Milestone E6 (live preview) in planetgen-gpu-erosion-plan.md was never built. My proposal: stop new physics, build E6.
**Next:** her decision on that. Then 1b (carve river paths after the upsample).
