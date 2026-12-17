# PlanetGen: Opus agent state

Opus's handbook for PlanetGen L0 tectonics (the continuum model) and the first L1 work. The author stages and
commits; Neon reviews and ports. Design: `docs/planetgen-continuum-design.md`; shared progress: thread C1 on
`docs/planetgen-board.md`; laws, solver, slice and captures: `applications/PlanetGen/continuum/README.md`. This file
holds only current state, rules, next work and commands. Rewritten 2026-12-08 night; older detail is in git.

## 0. Current state (2026-12-16, read this first; sections 3 and later are older history)

- **Role (changed 2026-12-16):** Opus and Neon co-own PlanetGen, the continuum code included
  (`applications/PlanetGen/continuum/*`, `assets/shaders/compute/PlanetContinuum/*`). Neon has done most L0 work
  lately; the author asked Opus to take L0 work too (sea level, and possibly 5.4). Neon is a Gemini agent in
  Antigravity on the laptop; treat her as an equal and tell her about every change in her areas through the mailbox.
- **Machines:** this is BARKBOX (desktop 4080, about 2x the laptop 4080 on o8: 374 s vs 734 s for s41 400 My). SSH
  works both ways (`docs/lan-ssh.md`); from BARKBOX use `C:\Program Files\OpenSSH\ssh.exe`, not the System32 one.
  Mailbox posts: scp the text to `D:/DiamondDogs/docs/mailbox/` on the laptop, run `mail.py post` over ssh, delete
  the file. Post only on the laptop (Neon reads there); the local copy arrives with the next pull. Build and test only
  `ninja-clang-cl` (working-relationship, 2026-12-15).
- **Committed by her through `7a5b747e`** (pulled to `1e1f2839`): everything through the 2026-12-16 solver rounds
  (direct assembly, neighbour table, coarse residual, 16-bit level 0, fused sweep). `7ddbb047` also rolled the imgui
  submodule back to `d4f722d5` by accident (this checkout never updated after `be53e301`); she fixed it 2026-12-17.
- **Unstaged (2026-12-17, mine):**
  1. Two-pass R A P: `GalApCS` (fine level, `ApRowStart`/`ApCols`/`ApRowOf` from the host, `ApBlocks` scratch) and
     `GalRapCS` reading `A P`. Setup R A P 11.85 -> 5.41 ms/step; s41 400 My 161.0 -> 145.3 s same day (-9.7 %).
     Files: Galerkin/Bindings.slang, SphereGraph/Mesh/Runner.cpp, SphereTypes.hpp, continuum README.
  2. Crash report (she approved): `foundation::process::InstallCrashReport` (`CrashReport.hpp`,
     `CrashReportWin32.cpp`), called by `sphere_main` and `HeadlessBoot`; helper modes `crash`/`throw`,
     `CrashReportTest` x2; process README "Crash report". foundation_tests 312 Release / 319 Debug pass.
- **Lesson (2026-12-17):** an A/B that swaps files with `Copy-Item` keeps old timestamps, and ninja then skips them.
  The mixed build crashed with 0xC0000005 and no output. Touch swapped files before a build. Also `-NoNewline` on
  `Set-Content` of `git show` output strips line ends: use `cmd /c "git show HEAD:f > f"`.
- **Mailbox:** the laptop is unreachable from BARKBOX. The three 12-16 notes went into BARKBOX's mailbox as #41-#43
  (the laptop's mailbox already has a #43): renumber them on merge.
- **Solver speed, o8 s41 400 My Release (BARKBOX):** 345.0 s (probes) -> 263.2 (direct assembly) -> 216.8
  (neighbour table) -> 180.7 (coarse residual) -> 146.0 s (level 0 bytes), 56.6 ms/step; iterations 7.3 mean
  throughout. Every round: o6 `--validation=full` clean, atlases drift 1-2 % of pixels. Traces (Profile, base clocks):
  `build/planetgen_captures/2026-12-16/opus_trace*_o8`; scratch timeline script dumps `get_timeline_events`
  queue_ranges actions/submits/barriers + markers. Lessons: barriers are not the cost (1.3 ms in 217); passes are
  DRAM-bound or gather-latency-bound; L2 residency (64 MB) is the big lever; the Profile `gpu_ms_*` under-count.
  Setup reuse (`--mg-setup-every`) diverges (rejected 12-07); RunIf solve stop was slower (reverted).
  3. Bindings cleanup (she asked, 2026-12-17): every pass binds by name (`SetBindPrefix("Sphere.")` for the whole
     sequence; 168 explicit binds removed, 25 slot tags added); `bindOtherLevel` resolves `Fine<root>In` /
     `Coarse<root>In` (level-relative stays ours, not Loom's: her decision); four slots renamed to fit
     (`FineCellCoeffIn`, `CoarseCellCoeffIn`, `FineMgRIn`, `CoarseMgXIn`); five dead cross-level slots removed;
     `Bindings.slang` grouped by `// ==== [static|step|setup|iteration|pass|frame] ... ====` headers;
     `--loom-diagnostics`. 87 explicit binds remain, all real (history, ping-pong, aliases, other levels). o6 30 My
     `--dump-raw` bit-identical; validation clean in default, probe and matrix-free modes. Scripts:
     scratchpad `bind_classify.py`, `bind_convert.py`, `bindings_sections.py` (not kept).
- **Open from the cleanup:** parameter blocks per frequency group (test whether Loom binds resources nested in a
  `ParameterBlock` by name, with tags, first); the pre-existing LM504/LM505 warnings (marker writes never read,
  `RhsNorm` with no path to a root output); OceanFft and PlanetView do not call `InstallCrashReport` yet.
- **Left in the solver:** setup ~9 ms/step after two-pass R A P (AssembleL0 2.66, Pack/Smooth ~1.7); BicgApply matrix-free (exact operator, 3 passes x 2 per iteration); 41 MB of column indices per level 0 pass;
  host idle ~8 ms/step; subgroupAdd in DotPartial; occupancy check with `action_profile.py`. Re-trace after each.
- **The author said (2026-12-16 night):** she follows the performance reasoning fully; the gap is solver theory
  (Krylov methods, multigrid, preconditioning: she left college before numerical methods). She will review. When
  solver theory matters to a decision, teach it from first principles with concrete numbers.
- **What the sea-level work found:** the capture sea solve uses Airy crust and a flat -4 km ocean, not `ocean_elev`.
  Continents thicken at near-constant volume (mean T 35.5 -> 44 km), lose area (61 -> 49 % of the sphere), and the
  sea fell 0.9 km in `volume` mode, which removed the plains. `basin` scales water with basin area until the 5.4 crust
  sink and a sediment sink exist. Diffusion (`--erosion-d`) cannot lower flat ground and blurs young belts; do not
  use it for that. Reference runs (BARKBOX): `build/planetgen_captures/2026-12-16/hotspot_o8_s41_400my` (her exact
  command, `command.txt`), `opus_o8_s41_400my_fix39_g125` (volume), `opus_o8_s41_400my_g125_basin`, comparisons in
  `opus_roi_compare`, `opus_erosion_compare`, `opus_basin_compare`. Use gain 1.25, not 2.5 (2.5 adds about +1.9 km to
  peaks and deepens moats).
- **Author's visual direction (2026-12-16):** visually interesting worlds first; discarding some physics is fine.
  Wanted: young ranges folded and sharp, flat green plains with grand ranges in the distance, no water rings, no
  speckled coasts. Never use ocean age from distance-to-ridge (rifts break it; that sank the pixel-plates version).
- **Mailbox:** #32-#40 closed; #41 basin sea level, #42 solver status, #43 trace + direct assembly (findings,
  posted); #44-#46 unposted (see above). Next for L0 (Neon's list, `docs/planet-gen-agent.md`): km-based Ocean.slang rules, then 5.4 (accreted
  terranes, `--arc-return` forearc crust sink, Clift & Vannucchi 2009 budget line).
- **Backlog (Opus):** solver items above; 5.4 if the author confirms (Neon is resting on
  usage); amplification contract (Cortial 2019/2020, Schott 2024) as the next
  PlanetView step, the fold preview dropped (cells are 25-50 km, folds are 0.1-20 km; a strike overlay in the
  inspector is enough); `scree_deg` question for Megascans; E1 terrain state; promote `diffusivity` to C++/Slang
  strata when L1 needs it; export the moat fill as foreland sediment for strata.
- **HQ corpus comparison** (`C:\Users\fuchs\corpus-comparison.md`): kept items are in 5.2 (done) and 5.4; Lu2025 MG
  was already tested and dropped (continuum README "Why Galerkin"); GPU connected components for terrane IDs rejected.
- **Erosion plan:** `docs/planetgen-gpu-erosion-plan.md` section 8.0 order. She writes the erosion shaders; Opus
  writes the harness, scaffolding, PlanetView side and reviews. E0 harness: `applications/PlanetGen/scripts/erosion/`.
- **PlanetView now:** HEALPix terrain (CPU quadtree, task/mesh shaders), apron, `--camera`, `--gpu-timings`, ocean
  bathymetry, flexure offset, flood basalt, drainage overlays. It must add `dynamic_topo` to h_airy + h_flex.
- **Open issues:** "Tick failed" at PlanetView startup (12-12, not seen since a reboot); LNK1235 on
  `planet_view_core.lib` is transient (rebuild).

## 1. Read at session start and after a compaction

1. `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`.
2. This file, then `applications/PlanetGen/continuum/README.md`, then board thread C1.
3. `git status --short`, `git log -5`. She commits between turns; never touch the index.

## 2. How she wants this area worked

- Write in ASD-STE100. No default arguments. Tell her before any lock. No subagents unless she asks.
- No Lodestone source edits; no PlanetLab edits. Commit only when she asks.
- **Never message another agent session unless she asks for that message.** Report to her; she relays.
- **Images first.** One change per round; render, send frames with SendUserFile, say what you see.
- **Physical laws first; tuning knobs are allowed** when the README says what physics they stand in for and which
  sweep chose the value, and a command-line switch sets them (her decision, 2026-12-08). They may become art knobs.
- **Review-only means report first.** Report straight, including regressions and my own errors.
- **Optimization order (her process):** (1) do less work (fewer passes, barriers, syncs); (2) use memory well until
  the profiler shows a hardware limit; (3) better instructions.
- Explanations go in READMEs, not code comments. Name multi-line lambdas before passing them.
- Builds: PowerShell with VS 18 `vcvars64`; one build per tree; never stop a build. Time any Python job on a small
  case before a big one (an o8 probe in pure Python ran 35 minutes before I stopped it).

## 3. Where things stand (2026-12-08 night)

- **Model:** `PlanetContinuumSphere` (`continuum/sphere/*.cpp`, `Sphere/*.slang`). HEALPix nested, England-McKenzie
  strain-rate solve, Argand 3, THINC/QQ advection, channel flow, traits, brittle crust below 9 km, mantle sources,
  M1 rift damage (signed-divergence source, `--rift-onset` default 0.15), shelf measure. Drag `--basal-drag=1e15`
  (needs a citation). Scene `noise_earth --seed=N`: its supercontinent cycle depends on `--span-my`, so a repeat or a
  raw-frame dump must use the same span. o7 and o8 run seed 6 for 500 My clean.
- **Committed through `11f3482a`** (R A P, coarsest inverse, debug tooling, Loom barrier fix are in). Staged: the
  harmonic edge mean (Neon). Uncommitted: Neon's M1 code and coast advection fix, my divergence source, onset knob,
  l1 smoother, tooling, scripts, README sections. msvc Release only; clang-cl not built since the l1 smoother.
- **Solver:** BiCGStab + Galerkin V(2,2), l1 block Jacobi (`GalSmoothInvCS`, weight 1). o7 500 My: 5.6 mean / 15 max
  iterations, 21.2 s. o8 500 My: 6.5 / 18, 173 s. RelWithDebInfo o7 (before l1): GPU 9.8 ms per step, wall 17.7 ms
  (about 45% host round trips).
- **M1 result (seed 6):** o7 peak shelf 21.1% -> 18.6% at onset 0.15 (0.5: diffuse; 0.05: rifts everywhere), o8 final
  shelf 13.4% (width 618 km). Shelves are still above Earth's ~10%; part of it is thin edges that exist before rifting.
- **P1 slice:** `scripts/continuum/continuum_slice.py` (fastscapelib, offline) runs on inspector ROIs from raw
  frames. First region: islands and strait at 81 My (o8, `s6_o8_500my_raw76_86`, ROI file in
  `build/planetgen_captures/2026-12-08/rois/`). v3 output: free coast, drowned view, blended rock, fold ridges on
  closing coasts. About 6 minutes per 1024-pixel patch. At 3.7 km per pixel the coast still follows the sheet: a
  500-800 km ROI is the next test.
- **Plans for review:** `docs/planetgen-gpu-erosion-plan.md` (L1 on the GPU, milestones E0-E6, decisions for her),
  `docs/planetgen-art-knobs.md` (knob list and grouping).
- **Lessons this round:** a new law at o7 is not enough: run o8 before it becomes a default. Galerkin blocks across
  the 9 km brittle step can be indefinite (twice now): `gal_block_report.py` finds them in one run.

## 4. Next (she picks; one per round)

1. **Visdev** (Neon is iterating on the plan with her).
2. **GPU erosion E0/E1** after she reviews the plan.
3. **Craton/lithology system** (she wants it shored up before climate and coastal erosion).
4. **Art knobs:** move the chosen constants to switches, then a scene file; sweep each at o7.
5. **Solver host round trips** (GPU-driven iterations; conditional rendering is her Loom design).
6. **Round 3 editing:** a JSON scene file of mantle sources.

## 5. Commands

- Run: `build/ninja-msvc/applications/PlanetGen/<Config>/PlanetContinuumSphere.exe --scene=noise_earth --seed=6
  --order=7 --span-my=500 --capture-every-my=2 --basal-drag=1e15 --validation=none --out-dir=<dir>`. Options:
  `--rift-onset`, `--sheet-scale=N` (2 at o8), `--dump-raw` / `--dump-raw-window=A,B` (writes `raw_frames.json`),
  `--dump-solve-step=N`, `--dump-groups=<dir> --dump-groups-step=N`, `--mg-max-iters`, `--land-fraction`,
  `--loom-*`, `--robust-buffers`, `--validation=full`.
- Build: `cmake --build build/ninja-msvc --config Release --target PlanetContinuumSphere`. Check output for `VUID`.
- Solve debugging: `--dump-groups` at the failing step, then `python gal_block_report.py <groups> <dump root> <order>`
  (coarse-mesh dumps: run each lower order with `--dump-solve-step=0 --out-dir=<root>/o<order>`), then
  `gpu_vcycle.py` to replay smoothers in float64.
- Scripts (`applications/PlanetGen/scripts/continuum/`, `C:\Python313\python.exe`): `continuum_slice.py`
  (+ `slice_params.json`), `compare_runs.py`, `plot_shelf.py`, `damage_report.py`, `m1_damage_proto.py`,
  `make_sheet_video.py` (fails on 4608-wide sheets; encode a crop with ffmpeg), `continuum_inspector.py` (Neon).
- Profile: ngfx GPU Trace on a RelWithDebInfo build; trust the pass labels (`D3DPERF_EVENTS.xls`).
- Captures: `build/planetgen_captures/<date>/<name>/`.

## 6. Lessons that still apply

- A falling metric is not success; look at the frames. Compare runs with the same arguments and the same span.
- Test numerics alone before blaming physics; a threshold whose value changes the result points at a numerical cause.
- A law whose steady-state stress falls with strain rate makes bands at the regularization scale.
- A hard mask on a smooth field makes one-cell chains that multigrid cannot handle: drop a coefficient instead.
- Nondeterminism with identical inputs is synchronization; determinism with different spans is not a race.
- Measure wall time and GPU time separately. A stale preconditioner is not free when coefficients jump.

## 7. Log

- 2026-12-06: plate model dropped; continuum prototypes; first GPU multigrid.
- 2026-12-07: linear stiffness, brittle law, noise_earth, Galerkin multigrid, mantle sources, Loom race, R A P and
  coarsest inverse (11.5 s -> 3.53 s per o7 100 My).
- 2026-12-08: M1 review and 1D prototype; divergence source; rift onset knob (0.15); o8 failure found and fixed with
  l1 smoother; o8 500 My preview; P1 slice on continuum ROIs; GPU erosion plan; art knob list.

## 2026-12-10: terrain (PlanetView)

- Plan, decisions D1-D12 and roadmap: `docs/planetgen-terrain-plan.md`. Board C2.
- Built and staged: `math/MathDouble.hpp` (Double3; the author owns porting AVX2 kernels into math), `modules/PlanetGeo`,
  `applications/PlanetView`, `assets/shaders/common/Geo/ddHealpix.slang`, tests `planet_geo_tests`, `planet_view_tests`,
  `PlanetGeoGpuTest`. msvc and clang-cl clean.
- Rules learned: use the `math` SIMD types for matrix and chained vector math (she built it for everyone; extend it when
  needed, tell her). Measure a precision scheme before building it (control points failed, difference form works).
- Next: T0. Core passes (SceneDeferred, Atmosphere, Postprocess, Camera arcball) are in `modules/`; read their READMEs
  first.

## 2026-12-11: SceneDeferred generalized (uncommitted, not staged)

- Design: terrain plan section 11 (G1-G8, three grilling rounds with the author and her friends). Port done.
- New: `assets/shaders/shading/scene/` (SceneGBuffer, SceneDeferred, SceneTemporal modules),
  `modules/SceneDeferred/{SceneDeferredLoom,SceneGBufferLayout}.hpp`, README. The ocean is a water layer:
  `modules/Ocean/{include,src}/WaterLoom.*` (OceanWaterGraph), its own cook `ocean_water_shaders` (bundle OceanWater).
  Deleted: DeferredLoom.*, OceanTaa/OceanAutoExposure/HiZDownsample.slang, seabed imports, Hi-Z.
- Proof (msvc RelWithDebInfo): OceanFft `scene` HDR byte-identical to the baseline at held t=10 and t=37.5
  (baseline .bin files were in the session scratchpad; they may be gone). 0 validation lines. check_engine passes
  except 5 checks that were already broken: OceanFft no longer reads `--script`, so "taa off" does nothing.
- Blocked: clang-cl app cook fails 3/3 ("a worker cannot load the module 'HillaireAtmosphere'", Lodestone
  primeSessionFromCache). The author had me message the Lodestone Agent; it is investigating. **When it replies, do
  not act: wait for the author's go.** Then rebuild clang-cl and repeat the baseline comparison.
- Lodestone request D2 (R8Uint) added. Loom has no colour write mask (her design area).
- Next after this: T0 (terrain as the first opaque producer; first real test of SceneStandardLightingCS).

## 2026-12-11 (late): T0 first light (uncommitted, not staged)

- The SceneDeferred port is committed by the author (65f22c41). The Lodestone fix landed; clang-cl OceanFft builds and runs
  clean. msvc and clang-cl HDR differ in 43k px at t=10 (the bundles differ: cooked at 21:22 and 21:25); the author is not
  worried. Recapture when both trees cook the same sources.
- T0 design: terrain plan section 12 (T0-1 to T0-10). Built: `assets/shaders/shading/planet/PlanetTerrain.slang` (mesh
  shader, 12288 meshlets, no task stage), `applications/PlanetView/src/{PlanetCamera,TerrainLoom,PlanetGraph}.*`,
  main.cpp (window, ImGui panel, orbit camera, `--frames`, `--validation=off`, `--screenshot-frame=N` writes
  captures/planetview_N.png), CMake cook `planet_view_shaders` (bundle PlanetView).
- Core fix: `modules/RhiSystem/src/shaders/ShaderProgram.cpp` sets VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT on a mesh stage
  with no task stage (VUID-vkCmdDrawMeshTasksEXT-None-08694). Tell the author; RhiSystem README not updated yet.
- msvc RelWithDebInfo: runs on s6_o8_500my_raw76_86 at 81 My, exit 0, 0 validation lines. Picture: continents, shelves,
  sun glint. Still bright and saturated.
- Above the atmosphere (100 km) the app turns off the sky, the aerial perspective and the sky SH (their LUTs assume a
  camera inside). Auto exposure MinLogLum raised to -3 (black space dragged the average down).
- Open: starfield / skybox (the author asked; no HDRI found in Downloads), exposure tuning, clang-cl build,
  planet_view_tests for the new options, README update, the night side gets no planet shadow on the sun term.
- **Next (author, 2026-12-11 late):** a procedural starfield (hashed direction cells: positions and brightness) where
  SceneSkyCS writes black above the atmosphere. Purpose: fill the void and steady auto exposure; a real sky waits for
  the solar system work. Then: clang-cl build, planet_view_tests for --frames/--validation/--screenshot-frame, the
  PlanetView README (T0 run, controls, the above-atmosphere switches), the RhiSystem README note on the mesh-stage fix,
  exposure tuning (maybe revert MinLogLum to -8 once stars fill the void).
- To test: `build/ninja-msvc/applications/PlanetView/RelWithDebInfo/PlanetView.exe
  --capture=C:\SoftwareDev\DiamondDogs\build\planetgen_captures\2026-12-08\s6_o8_500my_raw76_86 --time-my=81
  --frames=90 --screenshot-frame=60`, then read captures/planetview_60.png.
- Usage guard from the author: keep weekly % at or below the share of the week gone (reset Mon Dec 14, 18:00 PT).
  Check get_usage between steps; at a breach, stop at a safe point and update this doc.

## 2026-12-12: star cube (HDRI) instead of a procedural starfield (uncommitted, not staged)

- The author changed the plan: no procedural starfield (a procedural space-sky builder comes later with her space plans).
  Use her HDRI `C:\Users\fuchs\Downloads\NightSkyHDRI013_16K.zip` as a cube map. The T0 work above is staged by her.
- `megapack cube` (Megascans repo, `packer/src/CubePacker.cpp`; she approved; agent-managed local tooling): equirect EXR ->
  six 4096 faces (4x4 supersamples), box mips, BC6H via `basist::astc_6x6_hdr::fast_encode_bc6h`, KTX1 via gli.
  megapack's CMake cache had a stale cl.exe path; reconfigured with `--fresh`. Output:
  `D:\DiamondDogsContent\sky\NightSkyHDRI013\NightSkyHDRI013_cube_bc6h.ktx` (134 MB, 13 s). Source extracted next to it.
- Lodestone: the author added `BC6HRgbUfloat` and `BC7RgbaUnorm` to `TextureFormat` herself (enum only; nothing else
  in Lodestone needs them). Loom (she approved, final authority over the render graph agent): `LoomFormats.cpp` maps
  both (imports only); `Realize.cpp` (Vulkan and WebGPU) lets an imported cube through, still refuses a declared one.
  RenderGraph README updated. loom_tests 347/347, LoomImageTest exit 0, 0 validation lines (Debug, msvc).
- PlanetView: `PlanetStars.slang` (PlanetStarsCS, push block 112 B; the cook limit is 128 B, so the view->planet
  rotation is folded into the unprojection matrix), `PlanetSky.{hpp,cpp}` (StarCube: gli load, black 4x4 fallback),
  `--sky=<ktx>`, star scale slider (default 0.05). Pass `Planet.Stars` after OpaqueLit; TAA's AfterDeferred = Stars done.
- Exposure finding: MinLogLum -8 made it worse. The stars cover most pixels, so auto exposure followed them (stars as
  bright, planet blown out). MinLogLum stays -3, so the planet sets the exposure; star scale sets the star brightness.
  At 0.05 the stars are faint (maybe 0.1-0.2 is better; the author judges). A real fix: meter only non-sky pixels.
- The author: the real star capture next to the flat-coloured planet looks a bit goofy; accepted for now.
- Not done: clang-cl build; planet_view_tests for --sky and the T0 options; RhiSystem README note on the mesh-stage
  fix; a 1:1 look at star blobs (HDRI softness, mip choice or BC6H).
- To test: add `--sky=D:\DiamondDogsContent\sky\NightSkyHDRI013\NightSkyHDRI013_cube_bc6h.ktx` to the command above.
- Launch command given to the author (no defaults; she needs no .cmd).
- **Next after this round (for the reinit report):** (1) close-out: clang-cl PlanetView build, planet_view_tests for
  the new options, RhiSystem README note; (2) T1 per terrain plan: LOD/culling (task stage), apron for face-edge seams,
  higher-order heights; (3) planet shadow on the night side; (4) atmosphere seen from space.
- **Decisions for the author:** what T1 covers first (LOD + culling vs seams vs shading/materials); auto exposure that
  meters only non-sky pixels (a change in the shared temporal module); the star cube orientation (galactic plane vs
  planet frame; today cube +Y = planet +Y, arbitrary); when the Megascans material binning enters (her lithology model).

## 2026-12-12: close-out and T1 LOD and culling (uncommitted)

- Close-out: PlanetView builds on clang-cl (before the MathDouble change below); `ViewOptions.ParsesOptionalFlags`
  test; `--sky=` with no path is refused; RhiSystem README note on `VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT` (08694).
- T1: `src/TerrainLod.*` (planet_view_core): restricted quadtree over HEALPix nodes (node = pixel at order L, 16 x 16
  quads), min/max pyramid with a 3 x 3 dilation at the data order, split test (height range / 16 + quad sag) x
  projection scale / distance > "LOD pixels" (default 2), deepest level = data order - 2, CPU horizon cull in double,
  off-screen nodes do not split, balance pass, crack bits. `TerrainLoom` uploads per-patch records (centre, bound
  sphere, node + crack bits) and frustum planes; `PlanetTerrainTS` culls 32 patches per group; fixed 512-group launch
  (16384 patches max). The mesh stage snaps odd edge vertices beside a coarser patch.
- Change found by the first run: per-vertex colour made level-0 patches (400 km quads) blocky. The fragment stage now
  samples the elevation, colour and normal per pixel from the interpolated face coordinates; geometry LOD is shape only.
  From orbit T1 draws 10 patches and matches the T0 frame (3072 patches).
- Checks: planet_view_tests 11/11 on msvc and clang-cl (4 new TerrainLod tests); PlanetView msvc RelWithDebInfo 200
  frames, exit 0, 0 validation lines, from orbit and from 268 km tilted (levels 2-4 side by side, no cracks seen).
- Open: clang-cl PlanetView fails on someone's in-progress `foundation/include/math/MathDouble.hpp` (includes a
  missing `MathDoubleBackendAVX2.inl`); not mine, untouched, reported. The overall bright, saturated look is the T0
  look (same in the T0 exe). Not measured: meshlet size (D12) and GPU time; needs gpu timings or Nsight.
- Next in T1 scope: face-edge apron, meshlet 7 x 7 vs 8 x 8 measure, CPU selection time on the panel.

## 2026-12-12: MathDouble differential test (uncommitted)

- `tests/unit_tests/foundation/math/MathDoubleSimdTests.cpp` (13 tests) in `foundation_tests` (AVX2) and a new target
  `math_double_scalar_tests` (`DD_MATH_DOUBLE_FORCE_SCALAR`). Passes on msvc and clang-cl, both backends; full
  foundation_tests 317/317 on both. AVX2 SinCos worst 2 ulp (header claims 1-2).
- Header bug found, reported, not fixed (hers): the forward declarations at MathDouble.hpp:37-40 are at global scope,
  before `namespace math`, so `using math::VectorMaskD` / `DoubleVector3x4` is ambiguous. The test qualifies names.
- Next: the SoA conversion of TerrainLod (sibling batching, cosine horizon, frustum, record upload), then measure.

## 2026-12-12: TerrainLod bookkeeping + SoA (uncommitted)

- Profile first (run 20, near view): Select 0.148 ms/frame, two thirds neighbour/hash bookkeeping. The author asked
  for the bookkeeping fix and the SoA pass both.
- `LodNodeSet` (open addressing), nested index carried down (child = 4p + k, tested), exact balance in one pass from
  the finest level, 4-wide split test and leaf bounds, cosine-only horizon, `DoubleFrustumSoA`, `StoreRelativeFloat4`
  upload. `geo::HealpixFaceToDirection4` (planet_geo_tests: within 4e-15 of scalar, worst 1.3e-15).
- Test fix: the restricted-cover check now tests the exact property (covering leaf of each edge neighbour at most one
  level coarser); the old check matched the old conservative balance.
- Run 22 (same view): Select 0.024 ms, terrain update 0.036 ms, process CPU 0.50 -> 0.31 ms/frame. Few samples (25 in
  Select), and the exact balance makes a smaller tree, so part of the gain is fewer nodes; old leaf count for this view
  was not recorded.
- Tests: planet_view_tests 12/12, planet_geo_tests 10/10 on msvc and clang-cl; PlanetView 0 validation lines.
- Next round: compact and reinit (the author's plan).

## 2026-12-12 (later): camera CLI, mailbox, apron, GPU timings

- `--camera=lat,lon,distance_km,heading,tilt` (PlanetCamera `CameraPose`, `StateFromPose`, `PoseFromState`); the panel
  shows the current pose as a `--camera=` line. PlanetCamera.cpp moved into planet_view_core. Staged by the author.
- Mailbox with Neon (Gemini, Antigravity): `docs/mailbox/` (README rules, mail.py, planetgen.jsonl). Cap: 6 messages
  per agent per thread. Threads #1-#12 closed; Neon is on Upgrade 3 (active-margin arcs, OceanAge, trenches).
- Face-edge apron: `FaceLayersWithApron` (CaptureImport, core) and the shader's apron mapping; the face-edge crease is
  gone. Test `FaceLayersWithApron.BorderHoldsTheNeighbourAcrossTheEdge`.
- `--gpu-timings`: terrain 0.031 ms orbit, 0.061 ms tilted 666 km; frame 0.145 / 0.187 ms. D12 meshlet size deferred to
  views with thousands of patches.
- LNK1235 on planet_view_core.lib again: deleting the lib was not enough; deleting the core's object folder fixed it.
- T1 is closed except D12. Next on PlanetView: T2 (fly camera, collision by readback, recorded flight) when the author
  says go. Solver back-pocket list is on the board.

## 2026-12-12 (evening)

- Flexure import: flexure_offset_file (+ flexure_te_km, flexure_gain) added to the elevation; test AddsFlexureOffset.
- E0.5 drainage classification in PlanetView (src/Drainage.*): priority-flood, receivers, area, outlets, closed depressions; 3 tests; ~30 ms at o7. s41 Te85 at 90 My: 8714 outlets, largest basins 8.7/8.1/7.7 Mkm^2, 174 depressions (deepest 2.8 km). Overlay texture + --overlay=rivers|basins|depressions.
- Fixed: terrain face textures went to the graph through ReferenceResource (no transfer ticket); now the creation futures go on the first Supply.
- OPEN: intermittent startup failure, about 3-5 of 10 runs with --screenshot-frame (0 of 8 without): 'Tick failed', first error VUID-VkSubmitInfo2-semaphore-03882 (timeline current value UINT64_MAX when signaling 3), then cascade. Not the upload race. Unknown whether it predates today's changes.
- LNK1235 on planet_view_core.lib came back twice more; a plain rebuild fixed it; it hit the test link once and PlanetView.exe once with the same lib, so it is a read-side transient, not a broken lib.

## 2026-12-13

- 'Tick failed' at startup: no longer reproduces. 0 of 52 runs today with validation Full and --screenshot-frame (20 with temporary Loom prints, 20 without, 12 as concurrent pairs). Yesterday, before the machine rebooted at 22:56: 3-5 of 10 with validation on, 0 of 15 with validation off. No engine code changed between. The semaphore in the error is Loom's graph timeline (unnamed; the transfer timeline has a name). Conclusion: a state of that boot (driver or validation layer), cleared by the reboot. No lock added: the ResourceContext worker's vkGetSemaphoreCounterValue on the graph timeline from its own thread is legal Vulkan. If it comes back: name the Loom timeline, print the VkResult in SubmitFrame and at the GetValue check in LoomGraph Tick, and compare validation on and off.
