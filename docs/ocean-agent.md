# Ocean agent: handbook

The author named this agent (Opus) the owner of ocean work: simulation, rendering, and profiling of both. An
ancillary agent (Gemini 4 Neon) also works here; its log entries are marked. Keep this file current: add a fact when
you learn it, and delete a fact when it stops being true. `docs/` is tracked in git since 2026-12-12, so old versions
of this file are in the history. Last compacted 2026-12-14.

## 1. Read at the start of every session (and after a compaction)

1. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author, the tone).
2. This file: sections 3 and 7, and the newest entries of section 8.
3. `docs/ocean-fidelity-survey.md` when the work touches fidelity, tiling, gusts, breaking or temporal LOD.
   `docs/ocean-shoreline-bathymetry-plan.md` for coasts (a future plan, no code yet).
4. `git status` and `git log -8`. She commits and stages herself, often between sessions. Never touch the index.

## 2. How to work with the author on oceans

- She is an expert graphics engineer (343i FX, Xbox 360 ISA-level optimization). Talk at that level: counters, ISA
  behaviour, bandwidth arithmetic, with numbers.
- She judges by eye and A/Bs by pausing the sim. Give her UI toggles for experiments, not only CLI flags.
- **The shading is hers.** Ask before you change how it looks. Bug fixes that keep the look are fine.
- She likes "free performance", even when small. Report the real number anyway.
- She is usage-limited: do not chase ghosts. Delegate building blocks (section 6).
- Ask before you launch the exe or profile: she games on the same GPU (unless she asked for it).
- Bring forks as one question with a recommendation, then do exactly what she picks. Report results straight.

## 3. State of the ocean (2026-12-14)

### Layout
- `applications/OceanFft/`: the demo shell, target `OceanFft` (`main.cpp`, `OceanGraph`, `OceanLoomUi` + `OceanUi`,
  `OceanLoomTools`, `tools/SeaStateMaskDump`). Package: `OceanFft_package`.
- Engine modules (Neon extracted them 12-10; notes in `docs/ocean-module-extraction.md`):
  - `modules/Ocean/`: `ocean_simulation` (`simulation/`: `OceanSimulation`, `SeaState`), `ocean_foam`,
    `ocean_loom_frame` (`OceanSettings.hpp` + `.reflect.hpp`, `OceanFrameData`, `OceanClock`, `FoamStepper`),
    `ocean_loom` (`OceanSimulationLoom`, `CdlodLoom`, `SurfaceLoom`, `WaterLoom`, `SeaStateMaskLoom`), `ocean_shaders`.
  - `modules/Atmosphere/` (Hillaire 2020), `modules/SceneDeferred/` (`DeferredLoom`, `TemporalLoom`),
    `modules/Camera/` (`ocean_camera`).
- Shaders: `assets/shaders/compute/Ocean/` (simulation), `assets/shaders/shading/ocean/` (surface, G-buffer, mask,
  `deferred/` lighting). Use the cook's generated host structs (`OceanFft.host.inl`), never hand mirrors.
- The pre-Loom app is gone (tag `ocean-pre-loom`). `OceanFftTest`, `OceanFftBenchmark` and the `OceanSimulation`
  class were deleted on 2026-12-28 (her call): `OceanSimulation.hpp` keeps the parameter types only. Time with Nsight.
- Panel: `OceanPanel` on `OceanSettings`. Fixed at graph build, not in the panel: wireframe, tonemapper, bloom, sky
  presets/HDRI, async compute, CDLOD on/off. The engine editor UI replaces this panel later.
- Flags: `--tonemapper=agx|punchy|neutral` (default Punchy), `--pacing=uncapped|vrr|cadence:<hz>`, `--latency=k`,
  `--tool-port`, `--window=WxH`, `--borderless`, `--validation=off`, `--capture`, `--dt`, camera pos/view.
- Frame pacing: `FramePacer`. Default VRR ceiling (refresh - 2 %) on adaptive sync, else FIFO; latency 1.

### Simulation
- 5 cascades at N = 512, log-band table (`OceanFftCascades.hpp`, `ocean_fft_support.py`, `OceanFftConfig.yaml`).
  Bands 600-105, 105-18.5, 18.5-3.2, 3.2-0.57, 0.57-0.10 m; tiles 900, 675, 175, 28.5, 4.68 m. Ripples under 10 cm
  are roughness only (`FrameConstants.UnresolvedSlopeVariance`). `OCEAN_CASCADE_COUNT` = `IFFT_NUM_WAVE_CASCADES`.
- Fused path default (`OceanTickRowsCS`, `OceanColumnsResolveCS`); fused = unfused bit for bit when
  `OceanFftTest` last checked it (deleted 2026-12-28; no test checks it now).
- Spectrum Bringer. Spreading: she uses Ewans.
- `Displacement` xyz + w = det of the horizontal Jacobian. `Whitecaps` = (k_i^2, dDx/dz, (dh/dx)^2, (dh/dz)^2), LEAN
  in zw. One distance fade per cascade; do not add more (the 11-25 "jello" lesson).
- `IfftRadix4.slang` comments are for her understanding: keep them.

### Surface and quadtree
- Mesh path: the amplification shader tests 64 tiles per patch; coarse 4x4 tiles only where the CDLOD morph is
  complete. Mesh and vertex cost the same (fragment-bound). Quadtree ~0.025 ms.
- Vertex crest modulation: the two finest cascades x sqrt(clamp(1 + M (1 - J_coarse), 0.15, 3.5)), M = 2.2, J from
  cascades 0-2. The vertex J has no UV-warp correction (no tensor in its fetch); the G-buffer's has.
- Cascade fades use 3D distance everywhere (planet renderer, zoom to space).

### Tiling breakup
- **UV warps** (`CascadeUv`): cascades 0-1 `MacroPropagationWarp` (det 1, peak shear ~0.17); cascade 0 on the
  energy-weighted wind/swell axis taken on the wind's side (`ComputeCascade0WarpAngle`), cascade 1 on the wind.
  Cascades 2-4 `WindSeaLfoWarp` (det 1 +/- 0.022, peak shear ~0.31). The G-buffer carries J_p into slopes (J_p^T),
  stretch and Jacobian tensors (`WarpTensor`) and LEAN variance (`WarpVarianceDiagonal`).
- **Sea-state mask** (`SeaStateMask.slang`, `SeaStateMaskLoom`, `Sea.Mask`, panel "WIND PATCHES"): r16f 256^2 over
  8192 m, full mip chain, `WhenInputsChange`. **It stores coverage, not energy** (a2dfd9ba): the shader converts
  through `SeaStateEnergyFromRG` with `Frame.SeaStateMaskMinEnergy`/`MaxEnergy` (defaults 0.05 at a slick core, 1.45
  at a cat's-paw core). Features 1200 m, 3 octaves, billow (Swiss) on, drift 3 m/s. `WindSteadiness` (0.5) picks the
  along-wind stretch between 1.5 and `Anisotropy` (8): gusty = short meandering windrows, steady = long straight ones.
  - Readers: vertex `SampleLevel 0`, G-buffer `SampleGrad`. `CascadeSeaStateEnergy`: gusts scale cascades 2-4; calm
    collapses by frequency with floors per cascade; cascades 0-1 take the mask only at range. Amplitude and J take
    sqrt(energy), variances take energy.
  - The hook for her later weather sim, and for the coastal clipmap (shoreline plan).
- Next if repetition still shows: offset-only hex on the two finest cascades, measured.

### Shading (`OceanShading.slang` G-buffer, `deferred/OceanLighting.slang`)
- A cascade past its fade skips its fetches; its roughness comes from the top mip of Whitecaps.
- Specular frame: world x made orthogonal to N. Sky reflection biases toward the zenith with roughness.
- SSS two-tone, gated by grazing thickness and sun azimuth (`BodyReflectanceScale` 4, `SssStrength` 0.15).
- Stochastic sun-path glints (`EvaluateOceanSunGlintModulator`, `SunGlintStrength` 0.35; Neon 12-11).
- Her look target: deep sapphire, pink-orange facets, soft cream glow; GTA6 for the specular lobe's softness.
- Parked (her call): the sunset sky goes white (meter +1.6 to +1.85 EV on dark water); the glint needs a specular
  rolloff shoulder, not a smaller gain (slope variance is near Cox-Munk).

## 4. Measurements

- **RTX 5080 (desktop), GPU Trace frame 600, 12-10:** ~0.95 ms. G-buffer 0.394 ms (0.251 before the mask and warps;
  not A/B'd), FoamStep 0.144 ms with foam off, deferred lighting ~0.09, ColumnsResolve ~0.05, TickRows ~0.05,
  AutoExposure 0.019, quadtree ~0.025.
- **RTX 4080 (host BARKBOX: X670 AORUS desktop, Ryzen 7 7800X3D; not her i9 laptop; driver 621.47, clocks locked to base), GPU Trace frame 600, 12-14,
  default window:** scopes sum to ~1.19 ms; the trace frame is 4.09 ms (244 fps), so the same present gap as the
  desktop. G-buffer 0.433, FoamStep 0.218 (SM 82 %, ALU-bound: FMA 57, XU 63), water lighting
  0.135, TickRows 0.058, ColumnsResolve 0.049, TAA 0.042, aerial perspective 0.021 (DRAM 92 %), everything else
  < 0.02. Trace and `laptop.db` (misnamed: BARKBOX data) in `build/profiler_captures/`.
  - `action_profile` rerun, 12-14 09:49, HEAD b7087bd1, GPC 2205 MHz: 30 actions, 1.205 ms. G-buffer mesh draw
    0.449 (PS 88 % of samples; SM 68 %, FMA 50, XU 45; L1 hit 95 %, L2 hit 98 %, VRAM 11 %; warps 44 %, launch
    register-limited 78 %; LGSB 37 %): occupancy is capped by PS registers, so fetch latency is not hidden. FoamStep
    0.218 (warps 95 %, XU 63, MIOT 24 %). TickRows 0.058-0.093 between runs: noise at this scale, not worth a
    chase. `barkbox.db`, `barkbox_actions.json`.
  - G-buffer work, 12-14 afternoon (repeat traces, `barkbox-<tag>.db`). The flame graph (ngfx-mcp
    `function_scope_tree`) had `SeaStateEnergy` at 23.8 % of the draw, value noise 17 %. Results: moving the debug
    struct did nothing (443); `[loop]` cascades were worse (483, reverted); compiling out the foam block did not
    change occupancy (434); **exact noise skips: 409-410 (kept)**; all coarse noise per vertex as a float3 varying:
    427-430 (occupancy fell to 42.5 %); the outline warp alone per vertex: 408.5 (less ALU, same time, reverted).
    After the skips the draw waits on textures (LGSB 44 %, TEXTHR 20 %): only fewer fetches help now. ngfx-mcp in
    Nsight 2026.4 gives no register count or SASS text for these shaders.
- **RTX 4080 Laptop (host COYOTELEGION: her i9 laptop; driver 621.47, clocks "Locked to Base"), GPU Trace frame 600,
  12-14, default window, HEAD 3b8f2277 + uncommitted CMake:** scopes sum to 2.54 ms; trace frame 4.98 ms (200 fps).
  G-buffer 0.985 (SM 69 %, PS warp launch stalled on register allocation 82 %), FoamStep 0.485 (ALU: FMA 57, XU 64),
  water lighting 0.298, ColumnsResolve 0.110, TickRows 0.108, TAA 0.078, Cdlod.Subtrees 0.074 + TopLevels 0.048
  (SM < 1 %, THDBAR stalls), aerial perspective 0.031. About 2.1-2.3x BARKBOX per pass. The base-clock lock holds
  the laptop GPC at ~1287 MHz (`action_profile` MHz column); 58 vs 76 SMs at that clock explains ~2.2x, so this is
  not a like-for-like speed comparison. Trace and `coyotelegion.db` in
  `build/profiler_captures/` on the laptop.
- The G-buffer is texture-bound (L1TEX 93-96 %): every fetch costs, fragment ALU is nearly free, geometry changes do
  not show.
- Simulation at 512 is L2-resident; fusion gained 7 %. Twiddle LUT not worth it.
- Per-cascade update rate (her idea): cascades 0-2 need ~5, 12, 28 Hz at 1 % error; ~3x bounded by the finest.
- fps dip on the desktop (parked): ~200 fps with CPU 0.23 ms and GPU ~0.9 ms; the rest is present waiting
  (driver layers Vulkan present on DXGI?). Agent-window fps is unreliable (unfocused).

## 5. Commands and tools

- Build, from a shell that ran VS 18 `vcvars64.bat`: `cmake --build build/ninja-msvc --config RelWithDebInfo
  --target OceanFft ocean_loom_tests`, and the same on `build/ninja-clang-cl`. Shaders cook in the build.
- Run from each exe's folder. Pass = exit 0 and no "Validation Error"/"VUID". OBS layer off:
  `DISABLE_VULKAN_OBS_CAPTURE=1`. An abort 0xC0000409 prints nothing; check the Windows Application log.
- Agent tools: `engine_launch` with `build/ninja-msvc/applications/OceanFft/RelWithDebInfo/OceanFft.exe
  --validation=off`. Set `ocean.sea.*` fields (presets are not a command). Arrays take brackets. `hold_time` for
  repeatable captures. Targets: scene, hdr_lighting, normal_sigma(_filtered), foam_sss, motion_foam, seabed_color,
  ocean_depth, seabed_depth, hiz, exposure_state, exposure_ev, transmittance, multi_scatter, sky_view.
- Python paths differ by machine (CLAUDE.md). BARKBOX: `C:\Python313` has Pillow + numpy; `C:\Python315` has
  numpy, lark, yaml, mcp. COYOTELEGION: Python 3.14 in `%LOCALAPPDATA%\Python` has all of them.
- Profiler (`scripts/profiler`, README): `action_profile.py` (draws and dispatches; was `dispatch_profile.py`) / GPU Trace with `--architecture` + metric set 1 on
  Blackwell; the app must present; validation off; counters need `RmProfilingAdminOnly` = 0. Use
  `query_metrics --scopes` for names (labels can be off by one). CPU: `cpu_runner.py` (uProf), Profile config.
- Research: `../DocParse/results/ocean/` (INDEX). Worth getting through her: Lutz 2024, Horvath 2015.

## 6. Delegation

- Haiku: narrow, checkable changes with an exact spec and a pass/fail check. Sonnet: multi-file work with judgment.
- One building agent at a time. Every brief: files it may edit; no commit, no index change, no Lodestone edits, no
  locks, no default arguments; both presets; the pass rule; a short fixed report. Read every diff yourself.

## 7. Open items, in rough order

1. Look at the 12-10 warp fixes in the app (committed; she checks).
2. G-buffer: it is fetch-bound. Next is the surface-conditions clipmap (`docs/ocean-surface-conditions-plan.md`,
   12-14, waiting on her answers), plus the `Displacement.w` foam fetch (her call). Also skip `OceanFoamStepCS` when
   foam is off.
3. Tiling, if repetition still shows: offset-only hex on the two finest cascades.
4. Planet renderer: scale the mask by 3D distance and altitude; replace the tangent-plane curvature drop;
   `PlanetRadius` from the body (shoreline plan phase 0).
5. AMD RDNA 2: `VK_EXT_shader_object` is Required and AMD Windows lacks it (needs a PSO fallback; she says it can no
   longer be deferred). Loom sets no `RequiredSubgroupSize`, but the IFFT assumes `IFFT_WAVE_SIZE` lanes (64 on
   RDNA 2): a Wave32 compile corrupts stage 1.
6. Parked look items (her call): sunset exposure/sky; specular shoulder.
7. Parked: the desktop fps dip.
8. Debug modes as enums with descriptors.
9. Loom-app debts: ImGui straight to the screen (route through `UiTarget`); display encoding chosen once at startup;
   CDLOD quad size 0 means "derive" (hidden default); quadtree counter reset barrier (check).
10. Motion vectors are camera-only; wave motion via dD/dt if the near field smears.
11. Vertex fetch cost: uniform cascade count per meshlet, `log2` in the UBO.
12. Foam: accumulation (`OceanFoamSim.slang` unfinished); retune foam weights for the new bands.
13. Atmosphere: LUT half-texel; SSR double aerial perspective; no SSR reprojection (check which still apply).
14. Her spectrum ideas (`docs/ocean-spectrum-plan.md`): gusts, more displacement for breakers.
15. Future, no code: surface conditions, coasts and bathymetry in one plan (`docs/ocean-surface-conditions-plan.md`:
    near, regional and global tiers from orbit to the deck; Duet's shoreline plan in section 6; the PlanetGen
    refinement contract in section 7). She is pushing PlanetGen's amplification and erosion to meet section 7.

## 8. Log (newest first)

- **12-14 (Opus, BARKBOX):** This session runs on BARKBOX (the 7800X3D desktop), not her laptop; she reached it
  through Remote Control. A laptop session (COYOTELEGION) exists; SSH works laptop -> BARKBOX (recipe in
  `docs/lan-ssh.md` on the laptop). Compacted this file. G-buffer work (section 4): the flame graph showed the
  sea-state noise; **uncommitted in the tree:** exact noise skips in `SeaStateEvaluate` (`OceanRenderCommon.slang`) and
  the debug colour moved before the foam block (`OceanShading.slang`); 449 -> 409 us, msvc build and
  `ocean_loom_tests` 21/21; not built on clang-cl, not looked at in the app. Vertex-stage noise was tried and
  reverted (patch at the session scratchpad, D.patch; gone after a reboot). Wrote the merged plan
  `docs/ocean-surface-conditions-plan.md` (sea-state clipmap tiers from orbit to the deck, Duet's coasts, the
  PlanetGen contract). She now pushes PlanetGen amplification/erosion and Megascans shore assets; the ocean waits
  for her answers to section 9 of that plan.
- **12-12 (her):** Mask stores coverage; Min/Max energy in the frame UBO; R channel flip fixed; `WindSteadiness`.
- **12-11 (Neon):** Mask controls exposed; `SeaStateMaskDump` (headless r16f dump for sweeps); slick/cat's-paw mask
  layers; sun-path glints.
- **12-10 (Neon):** Old app pruned; target renamed `OceanFft`; subsystems moved to engine modules. RDNA 2 audit.
  Two-tone SSS, mask mips, warp J^T normals, calm-patch collapse, 3D-distance fades.
- **12-10 (Opus):** Review fixes: cascade-0 warp angle pop, warp shear comments, warp Jacobian into stretch, Jacobian
  and LEAN terms. Earlier: look pass, sea-state mask, cascade rebalance, crest modulation, fetch gate.
- **Lessons:** 11-25 "jello" came from extra fine-cascade fades (check `git log -S` before calling an old fade a
  regression; A/B with auto exposure off). `[ForceInline]` only for functions with texture or sampler parameters.
  SH coefficients are radiance.

## 9. To check (left by other agents)

- **2026-12-27 10:46, from the Loom (render graph) agent, Opus:** she sees ocean tiles that do not render at the edge of the
  view during fast camera movement in OceanFft, and that come back later. I read the code only. Nothing is tested or changed.
  - **Not the cause:** the history ring bug that Loom fixed in `e1303286`. Every quadtree buffer has `HistoryDepth = 0`. The
    cull and the draw also use the camera of the same frame.
  - **Suspect 1, the patch cull ignores horizontal displacement.** `IsNodeCulled` (`QuadtreeCommon.slang`) pads the box by
    `MaxWaveHeight` in Y only. `IsTileVisible` (`OceanSurface.slang`) also pads X and Z, by `CdLodMaxHorizDisplacement` (20 m
    by default). The smallest patch is 64 m wide, so a patch outside the view can go although its waves reach into it.
    Test: pad X and Z in `IsNodeCulled` by the same value, and compare captures at one camera and one time, in a rough and
    choppy sea, with the camera still and then in motion.
  - **This does not explain all of it:** not the fast movement, and not the late return. If tiles stay away for many frames
    with a still camera, look for another cause.
  - **Suspect 2, the counter reset.** `QuadtreeTopLevelCS` clears `NodeCounts[0]`, then calls
    `GroupMemoryBarrierWithGroupSync`, which does not cover a storage buffer. A late clear can lose patches. It needs
    `AllMemoryBarrierWithGroupSync`. Random loss is more likely from this than loss at the edge, but fix it anyway.
