# Noise shaders agent: handbook

The role: port the author's CUDA_Noise shaders to a Slang field library, cooked by Lodestone, ready for the content
compiler (`cc`) to run as noise kinds. Read this file, `CLAUDE.md`, `.github/copilot-instructions.md` and
`docs/working-relationship.md` at the start of a session. Run `Get-Date` first.

Sources of the plan: `C:\SoftwareDev\CUDA_Noise\noise-audit-and-slang-plan.md` (the audit, 2026-10-19, decisions D1 to
D4, answers Q5 to Q9) and `C:\SoftwareDev\CUDA_Noise\planet-generation-notes.md`. The code explanation is in
`assets/shaders/compute/Noise/README.md`; the spike notes are in `assets/shaders/compute/Noise/spikes/README.md`.

The compaction and re-init prompts are in `docs/noise-shaders-handoff-prompts.md`.

## Why the plan has this shape (the Phase 0 summary)

- **Goal:** a node graph that generates planets, through the ladder: scalars, latitude climate, crust (Voronoi plates,
  the first real GPU consumer), water against hypsometry, 2D climate with orography, clade dispersal, erosion.
- **Pull, not push.** A field is evaluated at a position the caller chooses. A value edge (add, curve) fuses freely. A
  domain edge (warp, turbulence) moves the position of its source, which only a pull signature can express.
- **Fusion criterion:** fuse what can be evaluated at any position; materialize only what is non-local (erosion, blur,
  normalization, plate steps). Halide is the reference, not a render graph.
- **Mode A** (editor): one kernel for each node type, every input materialized. Bounded, cooked ahead of time, and every
  node gets a preview. **Mode B** (cook): the scheduler fuses a graph into one type expression. A and B must agree within
  the gather error, which is a free test.
- **Dynamic dispatch is out:** a nested graph through an interface is recursive, and SPIR-V and WGSL forbid recursion
  (confirmed, spike S2).

What changed since the audit:

- D4 (a new repository) is superseded: DiamondDogs hosts the noise graph.
- D1 (`fieldhost`) is replaced by DiamondDogs: `cc` is the executor, with RhiResources and Loom on the GPU side.
- Lodestone moved on: include dirs and cross-module imports (C8, C13), push constants (C1), binding arrays (C12), storage
  format axes (C11), the device filter (C5), the modern bindless profiles (C4). Slang is still `v2026.19-87`.

## State (2026-11-08)

- Library: `assets/shaders/compute/Noise/`: hash, lattice, field interfaces, `Perlin3`, `Simplex3` (r^2 = 0.5), `Value3`,
  `Fractal<B, R>`, rules `Fbm`, `Billow`, `RidgedMulti`, `Swiss` (both warp modes), `Jordan`, value nodes, `Warp`,
  `Affine`, `VecFromFields`, `PlaneGrid`.
- Kernels: `NoiseKernels` (`NoiseBasisCS`, `NoiseFractalCS`; axes `BASIS` x `RULE`, 15 variants) and `NoiseSampleGraph`
  (`NoiseSampleGraphCS`, one fused graph using everything). 16 variants, 31 entry points.
- Cook: target `noise_shaders` in `modules/NoiseGraph/CMakeLists.txt` (SPIR-V). Exports `NOISE_SHADER_DIR` and
  `NOISE_SHADER_MODULES`. Not in `ALL`, like every cook target: build it by name. WGSL: `assets/scripts/cook_noise_wgsl.ps1`
  with Lodestone's own cooker (Tint).
- Passing on 2026-11-08: `noise_shaders` Debug on `ninja-msvc` and `ninja-clang-cl` (exit 0, no warnings from the cook), and
  the WGSL script (exit 0, 16 variants).
- `NoiseHeightmaps` (`modules/NoiseGraph/NoiseHeightmaps/main.cpp`): headless app, the first dispatch of the library.
  Renders FBM, RidgedMulti, Swiss (both modes) and Jordan to height and shaded-relief PNGs, and checks autodiff against
  central differences (medians 0.04% to 0.13%). Builds on both presets with zero warnings; runs with zero validation
  messages; both presets give the same numbers. Not a test target yet (no pass/fail threshold).
- Not done: the NumPy reference checks; M3 and later (Cellular3, SphereWarp, Turbulence, Displace, grids, rasterizer,
  `Sampled` leaves).

**Changed by the content compiler agent, 2026-12-28, on the author's word.** Lodestone now refuses a parameter struct with two layouts in one module, so the cook of `NoiseKernels` failed. `NoiseFractalCS` is in one module for each rule
(`NoiseFractal<Rule>Kernels`), with `BASIS` as the only axis, and `NoiseWarpStudy` is a library module. New: `NoiseSourceNodes` and `NoiseValueNodes` (the editor nodes), `modules/NoiseGraph/README.md`, and `NoiseKindsTest`.

## Spike results

| Spike | Result |
|---|---|
| S1 autodiff, default `evalGrad` | Passes. Default interface bodies work (`override` required). `fwd_diff(field.eval)` on a generic crashes Slang; use a free `[Differentiable]` function with `no_diff F field`. `[NoDiffThis]` on every `eval`. |
| S2 recursion through dynamic dispatch | Fails, as planned: E41003 (nested interface value) and E55201 (recursion). Mode A stands. |
| S3 generic `export struct` | Slang links it on both targets. Lodestone cannot take it as an axis value (C16 = L19) and drops a tagged generic with no error (C15). |
| S4 nested generic `ParameterBlock` reflection | Passes: dotted paths per variant, the rule's own members included. Resource report fault filed (C17). |
| S5 runtime count under `[MaxIters(16)]` | Passes on both targets. The SPIR-V loop control stays `None`; Slang uses the bound for autodiff. |

## Decisions

- **One shared `OctaveState`** for all rules, not an `associatedtype State` per rule (simpler to read and to differentiate).
- **Rules own the warp** as a sample-space offset (`state.sampleOffset`). Swiss writes `warp * dsum * nextFrequency`
  (original) or `offset * lacunarity + warp * dsum` (compounding); Jordan writes `dsum_warp`.
- **Every rule normalizes in `finish`** to about [-1, 1]; the loop uses the raw sum. A deviation from de Carpentier's raw
  output scale, stated in the README. Waiting for the author's view.
- **Octave rotation on by default** (golden angle about (0.36, 0.48, 0.8)); `rotateOctaves = 0` turns it off.
- **Simplex skew with an integer split**, so `LatticePoint` works for simplex too (the README shows the algebra).
- **Rule parameters are rule members**, so each `RULE` variant reflects only what it uses. Bases have no members.
- **Bases' scale constants measured** by `assets/scripts/measure_noise_ranges.py` (a NumPy mirror of the shader math).
- **WGSL is checked outside the build**, because DiamondDogs builds Lodestone without Tint. Waiting for the author's view.

## Traps

- `no_diff` decorates a call only. Use `detach(x)` for a value.
- Slang's `smoothstep` has no derivative; use `DifferentiableSmoothStep`.
- A loop in a differentiable function needs `[MaxIters(n)]`, and the count must never pass n.
- A `bool` cannot sit in a WGSL uniform buffer; flags are `int`.
- The DiamondDogs cooker has no Tint: a `--target=wgsl` cook there fails with `TargetValidatorUnavailable`.
- `slangc a.slang b.slang` is one translation unit (E30200 on an `extern`/`export` pair). Link a precompiled module with `-r`.
- The resource report says "size: shader" for `gFractalNode`, which changes with `RULE` (C17). Trust the manifest.
- **An unrotated octave on z = 0 samples a lattice plane.** Perlin's edge gradients `(±1, 0, ±1)` have no y component
  there, so n is exactly 0 along some whole cell edges, and ridged rules draw straight seams. Fixed by rotating octave 0
  too. A bare basis on z = 0, or `rotateOctaves = 0`, still shows it.
- The parameter block and the output of a kernel sit in different descriptor sets (`PlacementValue().Word0`). Bind each set
  at its own index; `ManifestProgram::SetLayouts()` is indexed by set number.
- `stb_image_write.h` line 776 (the HDR writer) calls `sprintf` whatever `STBI_MSC_SECURE_CRT` says. Silence C4996
  around the include.

## Log

- 2026-11-08 (session 1, started by another session): spikes S1 to S5 with notes; Lodestone request rows C15, C16, C17;
  M1 and M2 shaders, plus the value nodes, `Warp` and `Affine`; cook target `noise_shaders`; WGSL script; range
  measurement script; README with credits; this handbook. Both presets cook cleanly. No commit, index untouched.
- 2026-11-08 (same session, cont.): `NoiseHeightmaps` app and the first renders, sent to the author. The first Swiss render
  showed lattice seams; cause found (octave 0 on a lattice plane), fixed by rotating octave 0. Autodiff matches central
  differences. Open: Jordan's loose normalization; short straight creases in RidgedMulti on Simplex3, not traced.
- 2026-11-09: at 16384², one float4 output buffer is 2^32 bytes, one byte more than `maxStorageBufferRange` (2^32 - 1
  on the 4080), so validation asked for `shader64BitIndexing`. That needs the device feature (the local `vk.xml` does not
  have `VK_EXT_shader_64bit_indexing` yet) and `VK_SHADER_CREATE_64_BIT_INDEXING_BIT_EXT` on each shader, which
  `ShaderLibrary::CreateProgram` cannot pass today. Not done. Instead `NoiseHeightmaps` now renders in row bands
  (`k_BandRows` = 2048, 512 MiB each), with one output and one readback buffer for all bands, and `size_t` indexing on
  the CPU. The author's later plan for bands: an async compute queue of band jobs, collation on a CPU thread, band size
  from device limits and measured time. Result: 16384² for all five samples in RelWithDebInfo, `/arch:AVX2` on the
  target, exit 0, zero validation messages, 303 s in all (not profiled; stb's PNG deflate is the likely bulk). Shaded
  PNGs are 200 to 254 MB each. Gradient medians unchanged (0.04% to 0.14%). Builds on both presets.
- 2026-11-09 (cont.): the author found a fan-like "singularity" in `swiss_perlin_shaded.png` near pixel (6300, 8000).
  New `--region <x> <y> <size>` mode renders a window of Swiss at full-render spacing over warp {0, 0.075, 0.15} x
  octaves {4, 8, 12}. Results: the streaks (stretched detail running downslope) need the warp and grow with it; at warp 0
  they are gone. The crisp-edged lobes are there at warp 0 and 4 octaves, so they come from kinks in the low octaves
  (`1 - |n|` creases and the `saturate(sum)` amplitude clamp), not from the warp. Not yet proven: whether the warp folds
  (Jacobian determinant <= 0) or only stretches. Next check: output the determinant per octave through autodiff.
- 2026-11-09 (cont.): `Fractal::runOctaves(p, stopOctave)` split out of `eval` (eval = finish(runOctaves(p,
  octaveCount))). New study module `NoiseWarpStudy.slang` (`WarpJacobianCS`, cooked in `noise_shaders`, not in the
  exported module list) writes, per texel, the worst singular value and 2D determinant of each octave's sample
  Jacobian divided by f_k, through `fwd_diff`. Warp 0 gives exactly 1 (sanity). Window at (6300, 8000), warp 0.15:
  8 octaves, no fold, smallest singular 0.10, anisotropy p99 5.4 (strong stretch, the author's feature); 12 octaves,
  0.005% folded, smallest singular 0.0035, det down to -0.35. So the stretch grows with octaves, as the a_i f_i ~ 1
  argument predicts, and folds start past 8. The singular-value map also jumps across low-octave creases, likely
  because the amplitude (through `saturate(sum)` and `1 - |n|`) has a kink there.
- 2026-11-09 (cont.): Swiss gained `warpFalloff` and `smoothClamp` (int flags, off by default; README has the math
  and the table). `--region` now sweeps original / falloff / smooth clamp / both at 8 and 12 octaves. Falloff removes
  the fold and the streaks: smallest singular value 0.31 at any octave count (octave 1's own warp, the same as the
  original at 4 octaves). Smooth clamp alone changes little (0.12 vs 0.10). Both presets build; zero validation
  messages. The author noticed the stretch map looks like talus piles, misplaced on steep slopes.
- 2026-11-09 (cont.): `--detail` renders Swiss (both fixes on) and Jordan at 12 octaves (`k_DetailOctaves`), 16384²,
  into `build/noise16k/fixed`: exit 0, 203 s, zero validation messages. The gradient check reads 18% to 32% median
  there. That is the check, not autodiff: `k_CheckSpacing` gives the finest octave about 39 elements at 8 octaves,
  and only about 2.4 at 12, so central differences fail. Open: scale the check spacing with the octave count. Jordan has
  its own warp (`dsum_warp`) with no falloff; not yet measured with `NoiseWarpStudy`.
- 2026-11-09 (cont.): `--mars` renders Jordan at 12 octaves with a Mars palette (`Palette::Mars` in `TerrainColor`),
  written as `jordan_perlin_mars_*` beside the others. A/B crops of the same Swiss pixels (original 8 oct vs fixed 12
  oct) and a boxed overview of the Jordan center patch are in `build/noise16k` for the author's bsky post.
- 2026-11-09 (cont.): `--region` now also studies Jordan (as published). Windows (8192, 8192) and (6300, 8000):
  Jordan folds 0.34% to 0.36% of texels at 8 octaves and 0.72% to 0.73% at 12, more than Swiss original (0.005%), but
  the smallest singular value does not change from 8 to 12 octaves (0.0023, 0.0017), and the folds are small islands at
  the scale of single fine octaves, with no large coherent stretch. They do not show in the shaded render. Two likely
  reasons: Jordan's offset is not multiplied by f_k, so octave i's term enters octave k's Jacobian as f_i / f_k and
  decays; and the damping uses the same n * gradient as the warp, so the amplitude is low where the warp is strong.
  The second reason is a hypothesis, not measured. Swiss with both fixes: smallest singular 0.69 at the center window.
- 2026-11-09 (cont.): scablands discussed and parked as a target landform for the full ladder (needs strata from the
  crust stage, flood scour and transport fields; the cliff-and-apron profile is a future local node).
- 2026-11-09 (cont.): `Cellular3` (`NoiseCellular.slang`): Worley cellular noise with frequency, jitter, density
  (1 to 4 sites per cell), five metrics (Euclidean, squared, Manhattan, Chebyshev, Minkowski) and six outputs (F1, F2,
  F2 - F1, mean, product, cell value). `evalGrad` searches once and differentiates only the distances. Kernel module
  `NoiseCellularKernels.slang` (`NoiseCellularCS`, no axes) is in `NOISE_SHADER_MODULES`; `NoiseSampleGraph` uses
  `Cellular3`. NoiseHeightmaps `--cellular` renders six samples at 2048 into `build/noise_cellular`: exit 0, zero
  validation messages, gradient median 0.02% for every distance output. `RenderArea` now takes the parameter block and
  field member names from `KernelName`. Open: verify the 3x3x3 search against 5x5x5 (Minkowski 0.5 shows a few short
  breaks); a kernel output for cell ids; the WGSL cook of the new module.
- 2026-11-12: PlanetLab started at `applications/PlanetLab` (ignored by git): a Python prototype of the planet ladder
  from `CUDA_Noise/planet-generation-notes.md`. Only `README.md` and `notes/literature.md` exist; no code yet. The
  notes record what the DocParse paper digests change: the crust step should output uplift and erosion should make
  the height (Cordonnier 2016, Cortial 2019, Tzathas 2024); plates go on Fibonacci points; the insolation formula in
  the DocParse reference is wrong by a factor of 2 (5/16, not 5/8); two digest files carry the wrong author name.
- 2026-11-12 (cont.): PlanetLab steps 1 and 2 run (`run_step1.py`, `run_step2.py`, images in `cooks/`). Results and
  known gaps are in the PlanetLab README. Earth: 287 K and ocean cover 0.72 in step 1; step 2 is about 3 C warm and
  has no ice cap at Earth's flux. Next: crust (one pass, Fibonacci points), then erosion directly after it.
- 2026-11-12 (cont.): PlanetLab step 3 (one-pass crust after Cortial 2019) runs: bimodal hypsometry, belts at closing
  boundaries. Defects are in the PlanetLab README (shallow ocean, continents that ignore plates, ocean age rays).
  The author's target is the feel of the 20 Endless Space 2 rocky types; physics is the tool. She also notes the
  Nsight profiler scripts for later GPU work, and wants a citation search (forward and backward) on our papers.
- 2026-11-13: PlanetLab crust reworked: large and small plates (Mallard and Coltice 2016), continents that ride on
  plates, ocean age per plate, depth by age (Parsons and Sclater 1977), and a natural-color view
  (`cooks/step3_planet.png`). Another agent (Argon) added a citation search to `notes/literature.md` and 32 digests
  to DocParse; read each digest when its step needs it. Next: erosion on the Fibonacci points (Salles 2019,
  Cordonnier 2019, Yuan 2019).
- 2026-11-13 (cont.): PlanetLab time-stepped plates (`planetlab/tectonics.py`, `run_step3b.py`): a backward lookup
  on fixed Fibonacci points, subduction and collision uplift after Cortial 2019, sutures. 160 My in 174 s. Defects
  are in the PlanetLab README (continental crust shrinks 0.38 to 0.28; no rifting or slab pull). Discussed with the
  author: artist parameters, and a regime interface so that a stagnant lid planet gets hotspots, impacts and flood
  events in place of plates. Not built.
- 2026-11-13 (cont.): PlanetLab plates gained merging at sutures, arc accretion and rifting. Runs now go to
  `applications/PlanetLab/runs/NNN_label` with images, log and a source copy (`planetlab/runs.py`); the README has a
  run table. Run 002: continental crust 0.343 at 160 My (run 001: 0.284), 4 rifts, 9 sutures.
- 2026-11-13 (cont.): PlanetLab crust loss found and fixed. Cause: the step-to-step nearest-point copy is
  many-to-one and drops points (rigid control: -0.0105 in 40 steps). Fix: each plate keeps its crust in its own
  frame (`ref_` arrays) with a rotation to the world; control now -0.0001. Run 003: continental 0.368 at 160 My, all
  remaining loss is in collisions. Search topics for the other agent are at the end of `notes/literature.md`.
- 2026-11-13 (cont.): read Cortial 2019 sections 4.1 to 4.4 from the PDF text. No rift rate value in the paper;
  collisions there move a terrane to the other plate and remove no crust. `applications/PlanetLab/handoff.md` holds
  the lab state, the rules and the next three tasks (terrane transfer, slab pull, rift rate after Argon). Read it
  first when the work is PlanetLab.
- 2026-11-13 (cont.): the three plate tasks are done (runs 004 to 008). Terrane transfer replaced the plate merge:
  collision loss 0, continental crust 0.380 to 0.381 at 160 My. Slab pull with a drag term and keel drag gives
  plate speeds of 25 to 72 km/My. The rift rule now comes from mantle warming under large continents (Phillips and
  Coltice 2010). Open: median ocean age 32 My (too young), wide orogeny labels. `handoff.md` has the next candidates.
- 2026-11-13 (cont.): PlanetLab plate speed is now a torque balance (slab pull by trench length and slab age, a rift
  push that lasts, keel drag), with planet values `MANTLE_VIGOR`, `MANTLE_DEPTH_RATIO`, `KEEL_DRAG`. Run 011
  (600 My): continents assemble and disperse, crust 0.380, ocean age 62 My at 160 My. The lattice lookup is the
  inverse Fibonacci map of Keinert 2015 (0 errors in 7.7 million lookups; 2.5 times faster than the k-d tree). Cost
  table: the owner pass is 80 % of a step. The author plans to port the passes to Slang herself.
- 2026-11-13 (cont.): the grainy sea floor was the front rule: the plate on top changed from point to point between
  two ocean plates. `OnePlateOnTop` gives each pair one plate on top. Trench length fell to Earth's range, and
  `SLAB_PULL_SPEED` went to 0.010 (run 013). Next: pass specs for the author's GPU port.
- 2026-11-13 (cont.): wrote `applications/PlanetLab/gpu_port/README.md`, the pass specs for the author's GPU port,
  with reference files for the inverse map, the owner pass and the front pass (`write_gpu_reference.py`). Finding:
  the inverse Fibonacci map of the paper fails in float32 from 100 000 points (12 % wrong). Fix in
  `fibonacci.Nearest32`: a uint64 product for the azimuth and a closed form for the grid basis; then good to 4 million.
- 2026-11-14: reference files for GPU passes 3 to 6 (new crust and removal, front values, distance to fronts in
  exact and jump-flooding form, uplift with erosion and accretion, torque balance sums and the CPU result), at
  10 000 and 100 000 points. The script checks itself against `tectonics.Step`: crust arrays equal, rates within
  6e-8 rad/My. The world (jump flooding) form of pass 4 changes pass 5 relief by over 1 m at 1129 of 100 048 cells.
- 2026-11-15: GPU port step 1 in `applications/PlanetGen` (tracked): the Slang of passes 0 to 3 is in
  `assets/shaders/compute/Planet` and Lodestone cooks it (`planet_gen_shaders`). `planet_gpu` binds by reflected
  names (`WriteManifestDescriptors`). `PlanetGenCheck` (headless, Full validation) replaces the slangpy harness.
  All four checks pass at 10 000 and 100 000 points with no validation message (100 000: 8 near ties in the map,
  1 owner point at a cell border, both inside the tolerance).
- 2026-11-16: deleted the old Slang copies in `PlanetLab/gpu_port/` and the slangpy harness (with its `.venv`), at
  the request of the author. `gpu_port/` now holds only the spec `README.md` and the two reference folders.
- 2026-11-16: PlanetGen step 3. The Planet Slang uses Lodestone shims for every storage buffer, and one set of crust
  arrays for passes 1 to 3. The Capability axis `CRUST_FLAG_BYTES` stores the flags as bytes (8-bit storage, Wanted)
  or words. `PlanetShaders` selects the variant with `ForDevice` and `PreferCapable`. The pass 2 votes use
  `IAtomicBuffer<uint>.Add`: wave aggregation would save 18 of 808 atomics at 100 000 points. `PlanetGenCheck` runs
  every check in both storages: all pass on MSVC and clang-cl at 10 000 and 100 000 points, results as in step 1, no
  validation message. With `StorageBuffer8BitAccess` declined (`--config`), the device prefers words and skips bytes.
- 2026-11-16: pass 4 is brute force on each plate, exact form (the author chose it; jump flooding needs world points
  and about 10 rounds of 9 inverse-map lookups). Spec in `gpu_port/README.md`: count, prefix sum, scatter, search;
  the smaller world index wins a tie, so the atomic scatter order does not change the planet. A float32 numpy model
  takes the same seed as `p4_cell_seed` at every live cell (worst distance error 53 m). Seeds are sparse (1.2 per
  wave that has one), so wave operations help only the prefix sum. `PlanetGenCheck --checks=seeds` is ready and was
  tested with a throwaway kernel in the scratchpad (pass, and a planted defect fails). Found: the scripts moved to
  `PlanetLab/python/` and need `PYTHONPATH=.` to import `planetlab`.
- 2026-11-17: renamed "seed" to "front point" in pass 4, at the author's request (the word read as a random seed).
  Entry points `CountFrontPointsCS`, `OffsetFrontPointsCS`, `ScatterFrontPointsCS`, `NearestFrontPointCS`; buffers
  `PlateFrontPoint{Count,Cursor,Offset}`, `FrontPoint`, `FrontPointPosition`, `CellFrontPoint`; reference files
  `p4_cell_front_point`, `p4_world_front_point` (renamed in place in both reference folders); the check is
  `--checks=distance`; her file is `Planet/FrontPoints.slang`. The random seed (`SEED`, "seed 11") keeps its name.
  `write_gpu_reference.py` now fails at `fibonacci.Nearest32` (her Python restructure), so the folders were not
  written again. Default checks pass (MSVC, exit 0, no validation message); both compilers build.
- 2026-11-17: the author wrote pass 4 (`FrontPoints.slang`); it passes at both sizes. `distance` is now a default
  check, and its entry points are in the probe list. Pass 5 contract added (`UpliftCS`, `Pass5Constants.Time`, reads
  `CellDistance`), and `--checks=uplift` written (opt-in). A throwaway kernel in the scratchpad passed at both sizes
  in both storages (relief within 4.8e-7 km); with no accretion it failed (3 cells at 100 000 points), so the flags
  are exact, not "a few cells". She types the pass from walkthrough blocks (migraine day). CLAUDE.md now names the
  OBS layer (`VK_LAYER_OBS_HOOK`) as the one known validation false positive, with the switch to turn it off.
- 2026-11-17: the author wrote pass 5 (`Uplift.slang`) and renamed its constant buffer to `UpliftConstants` (her new
  naming scheme: by what the pass does, not its number; she may backport it). `uplift` is a default check now. All six
  checks pass on clang-cl and MSVC at 100 000 points, both storages, exit 0, no validation message; relief within
  4.8e-7 km. The handoff lists the subduction profile (slab dip) as a shaping control for later.
- 2026-11-17: pass 6 contract and `--checks=torque` (opt-in). `SumPlatesCS` gives each plate a row of whole
  workgroups so a subgroup is one plate (`WaveActiveCountBits`, `WaveActiveSum`, one atomic per wave);
  `SumPullCS` adds one atomic per front point. Float sums are fixed point in `IAtomicBuffer<int>` (positions 2^14,
  pull 2^12), so they do not depend on atomic order or subgroup size. Scratch kernel: passes at both sizes in both
  storages; the pull error at 100 000 points is 7.9e-5 of the 1e-4 tolerance, set by the position scale (2^11 gave
  1.2e-3; a finer pull scale changed nothing). 2^14 is safe up to 131 072 points. A planted defect (no square root
  on the slab age) fails 9 plates.
- 2026-11-17: the author wrote pass 6 (`TorqueSums.slang`); it passes. `torque` is a default check now, and
  `SumPlatesCS`, `SumPullCS` are in the probe list, so passes 0 to 6 are all on the GPU. Next, her plan: the
  Lodestone agent adds 64-bit atomics (native `shaderBufferInt64Atomics` on Vulkan; on WebGPU a split add of two
  32-bit atomics, the low add returns the old value and its carry goes to the high add). A Python test of that split
  add (8000 trials, random orders, signed values) matched the true sum mod 2^64 every time. With it the position scale
  can go to 2^23 (float32 LatticePoint gains nothing above that); a 128-lane `WaveActiveSum` then still fits int32,
  so only the atomic is 64-bit. That removes the 131 072-point limit and should shrink the 7.9e-5 pull error (not
  measured). After that: image output (an equirectangular PNG of the crust through FrameCapture).
- 2026-11-18: the step runner and the bench. `PlanetStep` (`gpu/`) records passes 1 to 6 in the order of
  `tectonics.Step` (1, 2, 3, 4, 6, 5: the torque sums read the continental flags before accretion), and `RecordReset`
  restores the start state (crust arrays from `Initial.` copies, outputs zeroed). `planet_reference` holds
  `ReferenceSet` and `AddStepBuffers`. New check `chain` (a default): the whole step, twice in one submit; it passes
  at both sizes, both storages, both compilers, Full validation; the only difference is one `p3_cell` at 100 000
  points (the owners border point). A planted missing reset (`PlateCellCount`) failed all 20 plates. `PlanetGenBench`
  (RelWithDebInfo, no validation, `--dispatches`, `--json`): baseline at 100 000 points about 310 to 340 µs a step
  (clocks not locked, about 8 % run to run); 10 000 points about 61 µs. Results are in `docs/planetgen-bench.jsonl`.
  Hot spots: `NearestFrontPointCS` 113 µs, `SumPlatesCS` 119 µs. Scratch builds: a cheap stand-in for `LatticePoint`
  changed nothing; removing the three position atomics gave 68.6 µs (about 16 µs for each per-wave atomic, probably
  contention on five addresses per plate). Her commits since last night: `LatticePoints.slang` (a buffer of
  precomputed points, not included in the module yet), the tuning axis `PlanetGenCellCount` (8 variants now;
  `PlanetShaders::Create` does not select it, so it gets whichever value the query gives), and a 32-bit `UMul32` in
  place of the 64-bit product. The RelWithDebInfo PCH of `planet_gpu` on clang-cl was stale (built by another MSVC
  toolset, 36260 against 36257); I deleted it and it rebuilt.
- 2026-11-18: the live cell list (pass 3b), grouped by plate, ready for the author to type. Contract in
  `gpu_port/README.md` ("Pass 3b"). `CountLiveCellsCS` (256 threads x 4 cells, one plate per group; it also makes the
  pass 6 sums, so `SumPlatesCS` is gone), `OffsetLiveCellsCS` (offsets and `LiveDispatch`), `ScatterLiveCellsCS`
  (group atomic, groupshared wave atomic, `WavePrefixSum`). `NearestFrontPointCS` and `UpliftCS` dispatch indirectly
  on the list. Host: `rhi::CommandBuffer::DispatchIndirect` (new, in RhiSystem), storage buffers get `IndirectCompute`,
  `GpuBuffers::Handle`, `PlanetShaders::RecordDispatchIndirect` and `RecordIndirectBarrier`, `PlanetStep` order 1, 2,
  3, 3b, 4, 6, 5. Checks: new `live`; `distance`, `uplift` and `chain` compare live cells only (the host builds the
  list from `p3_ref_alive` for single-pass checks); `torque` runs `CountLiveCellsCS` + `SumPullCS`. A throwaway
  implementation (scratchpad `livetest`) passed all 18 checks at both sizes, both storages, both compilers, Full
  validation; two planted defects failed `live` and `chain`. Bench on it: step 148 us at 100 000 points (from 310 to
  336), 66 us at 10 000 (from 61: three more dispatches at about 4 to 5 us each). Until her Slang lands, the repo's
  PlanetGenCheck and PlanetGenBench fail to create their programs (no `CountLiveCellsCS`). All RelWithDebInfo PCHs
  in the clang-cl tree were stale (other MSVC toolset); I deleted the 20 files and they rebuilt.
- 2026-11-18: the author typed pass 3b; all 18 checks pass (her first try had `step * laneInGroup.x` for
  `step * LiveGroupSize` and `>` for `>=`). Nsight: GPU Trace through `ngfx.exe --start-after-submits 100
  --limit-to-submits 1 --auto-export` works on the headless bench; "connection error" after a capture is Nsight ending
  the process. Per-shader data needs the Real-Time Shader Profiler (it was off). Bench `--frame-boundaries` added
  (VK_EXT_frame_boundary, Wanted needs, `vkQueueSubmit2` in the bench); the driver does not offer the extension, so it
  is not needed for Nsight. Throughput: OwnersCS compute bound (SM 67 %), NearestFrontPointCS loop latency (SM 52 %,
  occupancy 38 %), UpliftCS memory bound, small passes dispatch overhead. README has the command.
  Next, as the author ordered: shader profiler capture, then the small items (lattice points on the CPU and drop the
  PlanetGenCellCount axis, rotations in a uniform float3x4, front points as float4, groupshared tiles in the search),
  then the cone culling in OwnersCS, then image output. Nothing committed.
- 2026-11-18 (after compaction): the author packed the front points into one float4 buffer, `FrontPoints` (xyz position, w the point index as bits), in place of `FrontPoint` + `FrontPointPosition`; `StepState` and `PlanetStep` zero it (25 buffers). She reports 15 to 20 % faster in `NearestFrontPointCS` (not measured by me yet). Next is still the shader profiler capture.
- 2026-11-18: shader profiler working. `--real-time-shader-profiler` needs `--architecture Ada --metric-set-id 1`; the default Ada set keeps it off. The auto-export has no shader data; `ngfx-mcp.exe --profile native` reads it (scratchpad client `ngfx_mcp.py`). Stalls at 100 000 points: OwnersCS (22.7 % of samples) LGSB 37, not-selected 21, wait 12, selected 12, math throttle 11; hot lines Owners.slang:57 (first use of LoadAlive, 89 % LGSB) and :63 (LoadContinental), then FibonacciNearest (atan2, log, pow). NearestFrontPointCS (12.0 %) wait 32, LGSB 29; hot line FrontPoints.slang:110 (first use of the FrontPoints load, 91 % LGSB), then the compare chain at 114/117 (wait). UpliftCS LGSB on the CellFrontPoint load. scripts/profiler reads only the text export, so it has no shader data.
- 2026-11-18: `scripts/profiler` now stores the shader profile (schema 5): new `ngfx_mcp.py` (stdio client of Nsight's ngfx-mcp), tables `shader_lines` and `shader_stalls`, views `v_shader_stalls` and `v_line_stalls`, `query_metrics --stalls`, `--hotspots`, `--compare-shaders`. GPU Trace mode: `--trace-start-submits` for headless apps, `--trace-metric-set` (default 1), the newest Nsight install; the old command passed the profiler flag without a metric set, so its traces had the profiler off; `--multi-pass-metrics` is now opt-in. README: quick-start loop and a stall reason guide. Tests: 50 pass (18 new, fixture from a real trace); two planted defects failed 4 tests. End to end on PlanetGenBench: two traces agree within about 1 point per shader. CLAUDE.md has a row for the folder. Nothing committed.
- 2026-11-18: cone culling estimate for OwnersCS (scratchpad `cone_cull.py`, reference_100000, a cap per plate around its live cells plus 2 cells of margin): 2.87 of 20 plates per point; per wave of 32 consecutive lattice indices 8.25 of 20 (consecutive indices spread in longitude); per wave in a coarse spatial order 3.15. Plate caps 2 to 75 degrees; one plate has no cells. NearestFrontPointCS: about 3100 warps of 64-thread groups, under one full wave of the 76 SMs, so its 38 % occupancy is the dispatch size, not registers; unrolling (ILP) is the lever.
- 2026-11-18: NearestFrontPointCS search experiments (scratch overlays in `unrolltest`, all 18 checks pass, a planted merge defect failed distance and chain). Medians at 100 000 points, alternated runs: current 25.6 us; 4 accumulators with 4 loads 24.6 to 25.6 (within one timer step; WAIT 33 to 12 %, LGSB 29 to 41 %); 8 loads 23.6; groupshared tile of 64 front points plus 4 accumulators 18.4 (step 137 to 130). Loop length 147 on average, 277 on plate 19. The check's single-pass distance test still used FrontPoint and FrontPointPosition after the float4 commit; I fixed check/main.cpp (FrontPoints, index from w). The author's working tree drops the index tie-break; the walkthrough restores it in Nearer.
- 2026-11-18: the author typed the tiled search (her names: SharedFrontPoints, SearchBlockSize, Nearest). All 18 checks pass on clang-cl and msvc, Full validation. Bench: NearestFrontPointCS 18.4 us (from 25.6), step 127.1 us at 100 000 and 60.7 at 10 000 (pass scopes; both in planetgen-bench.jsonl). Notes for her: the inner `const float bestDistance = ... sqrt(bestDistance)` shadows the outer name and works in Slang (checks pass), but is fragile; `firstLiveCell` and `lastLiveCell` hold plate indices. Next: cone culling in OwnersCS. Nothing committed.
- 2026-11-18: cone culling, host side done (untested with shaders, at the author's request to save usage): `PlateCapCentre` (float4 a plate: unit centre in the plate frame, w 0 none / 1 valid / 2 empty) and `PlateCapSpread` (1 - cos radius as float bits, atomic max) carry from pass 3b of one step to OwnersCS of the next; `StepCarriedBuffers` and RecordReset restore them from `Initial.` copies; `ComputePlateCaps` (StepState) makes the start caps from ref_alive; the owners check gets them; the live check checks that every live cell lies inside its plate's cap. Both compilers build. Her commit ae012a7f stores `best.Distance` (squared chord) in CellDistance in place of `bestDistance` (km): distance and chain fail until she fixes it. Slang walkthrough given (Buffers, LiveCells Offset and Scatter, Owners). Nothing committed.
- 2026-11-18: goal stated by the author: a web demo of the plate generator that runs on mobile phones, where people scrub or simulate plates. Speed of the GPU step matters for that (WebGPU, weak GPUs). She is off her usage budget for a few days; the next session starts with her typed cone culling Slang and the CellDistance one-word fix.
- 2026-11-19: reviewed the author's work since the pause. Commits: b18cab2c (my host side of the caps, her cone culling Slang), a88a8278 and 931ff8d3 (PlanetSession, PlanetMath, check split into CheckHarness/PassChecks/SurfaceChecks/StepChecks, rotations as float3x4 in a `Rotations` float4 buffer), 08983531 and bdfeaa33 (offset passes as one wave of 32 with WavePrefixSum). Working tree: OwnersCS keeps world-frame caps and rotations in groupshared memory and culls before FibonacciNearest; read-only aliases (`[ls_resource_tags("Aliased:X")]`, e.g. `PlateCellCountIn`) with a new path in RhiResources `ManifestDescriptors.cpp`; the bench split into `BenchReport`; the CellDistance fix. All 18 checks pass on clang-cl and msvc at both sizes, exit 0, no validation message; live reports plate caps 0 wrong (largest spread 0.73 at 100 000, 0.85 at 10 000). Bench, alternated against yesterday's tile build (scratchpad `unrolltest/bin-tile`): step 129.9 to 112.5 us at 100 000 (`--dispatches`), 60.2 to 54.3 at 10 000; OwnersCS 44.1 to 27.8 and 13.6 to 11.2; offsets 10.2 to 6.2; Scatter 7.7 to 9.3 (spread); Nearest unchanged at 18.4. Pass scopes only: 108.1 us at 100 000, 54.4 at 10 000 (both in planetgen-bench.jsonl). Trap: the first runs gave 125 to 131 us with about +1 us in every dispatch, and the same exe gave 112.5 later; the float mode is not the cause (Lodestone's working tree now applies `--fp-mode`, default fast; earlier cooks got Slang's default mode, and fast and default bench the same). Profile (run 4 in scratchpad prof.db): OwnersCS LGSB 46 % on LoadAlive/LoadContinental first use; Nearest issue bound on the merge; CountLiveCellsCS LGSB 49 % (four serial load-branch steps per thread). Review notes: the wave-op offsets need all plates in one wave (subgroup 16 or more than 32 plates breaks them); OwnersCS groupshared arrays hold 64 plates; `InsideCap` in Owners.slang is unused now. Nothing committed.

### 2026-11-19: point orders for the OwnersCS cull

`applications/PlanetLab/python/compare_point_orders.py` counts plates tested per 32-point wave (8 large, 10 small,
seed 11, caps plus the 2-cell margin). At 100 000 points, steps 0 / 20 / 60: spiral 7.00 / 7.96 / 9.05, 3D Morton
2.55 / 2.85 / 3.95, cube plus Morton 2.54 / 2.83 / 3.94, HEALPix nested 2.55 / 2.82 / 3.93. At 10 000: spiral
7.30 / 8.26 / 8.90, HEALPix 3.19 / 3.55 / 4.00, the others within 2 %. The three spatial orders tie. HEALPix chosen for
reuse (climate and other spherical maps), not for speed.

### 2026-11-19: HEALPix order measured, not adopted

Host side written: `gpu/Healpix.hpp/.cpp` (ang2pix_nest), `HealpixPointOrder` and `AddOwnersOrderBuffer` in
`check/StepState.cpp`, called in `AddStepBuffers` and the owners check; CMake lists the files. The Slang (`OwnersOrder`
read in OwnersCS) is only in the scratch overlay. All checks pass at both sizes. Bench median OwnersCS: 28.8 -> 30.8 µs
at 100 000 (slower), 12.2 -> 10.3 µs at 10 000. `owners_gather_sectors.py`: sectors per wave flat at ~80, because the
gathers lose their spiral coalescing (10 -> 28 sectors per tested plate). The README has the explanation. The fix is a
lattice numbered in HEALPix order, which is her design call.
