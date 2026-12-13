# Ocean agent: handbook

Written 2026-10-27 by Opus at the end of the session that took over the ocean work. The author named this agent the
owner of ocean work (simulation, rendering, profiling of both). Other agents own infrastructure. An ancillary ocean
agent (Gemini 4 Neon) also works here; its log entries are marked. Keep this file current: add a fact when you learn
it, delete a fact when it stops being true. Compacted 2026-12-10 19:30: closed items and long handoff notes were
removed. `docs/` is untracked, so no history keeps them.

## 1. Read at the start of every session (and after a compaction)

1. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
2. This file: sections 3 and 7, and the latest entries of section 8.
3. `docs/ocean-fidelity-survey.md` when the work touches fidelity, tiling, gusts, breaking or temporal LOD.
4. `git status` and `git log -8`. The author commits and stages herself, often between sessions. Never touch the index.

## 2. How to work with the author on oceans

- She is an expert graphics engineer (343i FX, Xbox 360 ISA-level optimization). Talk at that level: counters, ISA
  behaviour, bandwidth arithmetic. She enjoys the reasoning; show it with numbers.
- She judges results by eye and A/Bs by pausing the sim. Give her UI toggles for experiments, not only CLI flags.
- **The shading is hers.** Ask before you change how it looks. Bug fixes that preserve the look are fine.
- She likes "free performance" and wants it taken even when small. Report the real number anyway.
- She is usage-limited and does not want ghosts chased. Delegate building blocks (section 6), keep Opus for design,
  review and talking with her.
- Ask before launching the exe or profiling: she games on the same GPU.
- Bring forks as one question with a recommendation, then do exactly what she picks.
- Results are reported straight. When a fix is less than expected, say so and give the likely cause.

## 3. State of the ocean (2026-12-10)

### OceanFftLoom (`applications/OceanFft/loom/`): the app
- Renders the whole ocean on Loom: simulation, foam, CDLOD quadtree, mesh-shader surface (vertex fallback),
  deferred lighting, Hillaire 2020 atmosphere, TAA, two-stage auto exposure, ColorPipe composite. The old app
  (`ocean-pre-loom` tag, `OceanFft` target) is reference only, crashes at startup, and is to be pruned.
- Settings and frame data: `ocean_loom_frame` (`OceanSettings.hpp` + `.reflect.hpp`, `OceanFrameData`,
  `OceanClock`, `FoamStepper`). Use the cook's generated host structs (`OceanFft.host.inl`), never hand mirrors.
- Panel: `OceanLoomUi.{hpp,cpp}` (`OceanPanel`) on `OceanSettings`, through the old `OceanUi.cpp` widgets. Not in
  the panel (fixed at graph build): wireframe, tonemapper, bloom, sky presets/HDRI, async compute, CDLOD on/off.
  Snapshot control is dead. The engine editor UI replaces this panel later.
- Flags: `--tonemapper=agx|punchy|neutral` (default Punchy; plain AgX measured worse), `--pacing=uncapped|vrr|
  cadence:<hz>`, `--latency=k`, `--tool-port`, `--window=WxH`, `--borderless`, `--validation=off`, `--capture`, `--dt`.
- Frame pacing: `FramePacer` in `RunFrames`. Default VRR ceiling (refresh - 2 %) on an adaptive-sync display, else
  FIFO; latency limit 1 through the present wait.
- fps dip (parked): she sees ~200 fps. CPU 0.23 ms/frame (uProf), GPU ~0.9 ms; the rest is present waiting.
  `nvwgf2umx.dll`/`dxgi.dll` in the CPU profile suggest the driver layers Vulkan present on DXGI. Next tests:
  `--borderless` focused; NVIDIA "Vulkan/OpenGL present method". Agent-window fps numbers are unreliable (unfocused).

### Simulation (`assets/shaders/compute/Ocean/`, `applications/OceanFft/simulation/`)
- 5 cascades at N = 512 from the generated log-band table (`OceanFftCascades.hpp`, `ocean_fft_support.py`,
  `OceanFftConfig.yaml`: wavelength 0.1-600 m). Tiles 900, 675, 175, 28.5, 4.68 m; bands 600-105, 105-18.5,
  18.5-3.2, 3.2-0.57, 0.57-0.10 m. Each tile is at most 0.75 x the one before. Ripples under 10 cm are roughness
  only: `FrameConstants.UnresolvedSlopeVariance` (SeaState.cpp, Bringer slope variance above the finest cutoff).
  `OCEAN_CASCADE_COUNT` must equal `IFFT_NUM_WAVE_CASCADES`. Foam weights were tuned for the old bands.
- Fused path default (`OceanTickRowsCS`, `OceanColumnsResolveCS`); OceanFftTest requires fused and unfused to be
  bit-identical. Entry points stay intact, shared code in `OceanFftStages.slang`.
- Spectrum Bringer (settled). Spreading: she uses Ewans; the panel offers Elfouhaily, Hybrid, Ewans.
- `Displacement` xyz + w = det of the horizontal Jacobian. `Whitecaps` = (k_i^2, dDx/dz, (dh/dx)^2, (dh/dz)^2)
  (LEAN moments in zw). One distance fade (`lodScale`) per cascade; do not add more fades (the 11-25 "jello" lesson).
- `IfftRadix4.slang` comments are for her understanding: keep them.

### Surface (`OceanSurface.slang`) and quadtree (`assets/shaders/compute/Quadtree/QuadtreeNew.slang`)
- Mesh path: the amplification shader tests 64 tiles per patch and sends an active cascade mask. A tile is coarse
  (4x4 quads) only where the CDLOD morph is complete over it. Mesh vs vertex cost the same (fragment-bound).
- Vertex crest modulation: the two finest cascades' displacement x sqrt(clamp(1 + M (1 - J_coarse), 0.15, 3.5)),
  J_coarse from Displacement.w of cascades 0-2. On by default, M = 2.2. The vertex J does not include the UV warp
  (no tensor in its fetch); the G-buffer's does.
- The cascade fade is by 3D distance in the vertex, mesh and G-buffer stages (planet renderer, zoom to space).
- Quadtree: three dispatches, two barriers; TopLevels + Subtrees about 0.025 ms on the 5080.

### Tiling breakup (all zero extra fetches unless noted)
- **UV warps** (`OceanRenderCommon.slang`, `CascadeUv`): cascades 0-1 `MacroPropagationWarp` (shift along the
  travel direction as a function of the cross coordinate; det 1; peak shear ~0.17). Cascade 0's direction is the
  energy-weighted wind/swell axis (`ComputeCascade0WarpAngle`, `View.FoamTextureParameters.z`), taken on the side
  nearest the wind; cascade 1 uses the wind (`.w`). Cascades 2-4 `WindSeaLfoWarp` (two sine shears per cascade,
  divergence-free, det 1 +/- 0.022, peak shear ~0.31). The G-buffer carries J_p into slopes (J_p^T), stretch and
  Jacobian tensors (`WarpTensor`) and LEAN variance (`WarpVarianceDiagonal`).
- **Sea-state mask** ("wind patches", `SeaStateMask.slang`, `SeaStateMaskLoom.{hpp,cpp}`, settings `Sea.Mask`,
  panel "WIND PATCHES"): r16f 256^2 over `WorldSize` 8192 m, full mip chain (`GpuPyramidLoom`, reruns with the
  mask), `WhenInputsChange`. Noise: wind-aligned (anisotropy 4.5), domain-warped fBm plus a 2.2x slick layer (0.30),
  blended with Swiss (0.35) when `UseBillow`. Tileable by the four-copy blend with a contrast correction. Energy
  0.40-1.45, features 1200 m, drift 3 m/s along the wind (offset is a function of sim time alone). It is also the
  hook for her later climate/weather sim.
  - Readers: `FrameConstants.SeaStateMaskInvSize` (0 = off) and `SeaStateMaskOffset`. Vertex `SampleLevel 0`,
    G-buffer `SampleGrad`.
  - `CascadeSeaStateEnergy`: gusts (m > 1) scale cascades 2-4; calm (m < 1) collapses by frequency, floors 0.60,
    0.22, 0.04 for cascades 2, 3, 4; capillary roughness floor 0.015. Cascades 0-1 pick up the mask only at range
    (cascade 1: 0.45 over 1.2-4.5 km; cascade 0: 0.25 over 2.5-8 km). Amplitude and J take sqrt(energy), variances
    take energy.
  - With anisotropy 4.5 a feature is ~5.4 km along the wind: ~1.5 per tile, so the mask may repeat downwind from
    altitude.
- Next if repetition still shows: offset-only hex on the two finest cascades, measured.

### Shading (`OceanShading.slang` G-buffer, `deferred/OceanLighting.slang`)
- G-buffer cascade loop: a cascade past its distance fade skips its fetches and foam; its LEAN roughness comes from
  the top mip of Whitecaps. Crest modulation in the G-buffer uses the full 2x2 coarse Jacobian.
- The specular frame is world x made orthogonal to N (LEADR sigma is along world x/z).
- Sky reflection: roughness biases the Hillaire sky-view lookup toward the zenith and blends toward the downwelling
  irradiance / pi, so slicks read as bright horizon-reflecting ribbons.
- SSS: two-tone (crest lips `WaterScatterColorAp1`, lower flank a deeper blue), normal-distorted forward scatter,
  gated by grazing thickness and sun azimuth. Defaults `BodyReflectanceScale` 4, `SssStrength` 0.15.
- Her look target: deep sapphire water, pink-orange facets, soft cream glow (old app, Bruneton sky, ~11/25); GTA6
  for the specular lobe's softness.
- Parked (her call): the sunset sky goes white. The average-log meter lands +1.6 to +1.85 EV because the water is
  dark, and the sky clips; -1.5 EV fixes the sky but is not the answer. Slope variance is near Cox-Munk (0.041 vs
  0.051), so the glint is not a roughness bug; its cream shoulder needs a specular rolloff, not a smaller gain.

## 4. Measurements and what they mean

- **Frame, RTX 5080, GPU Trace frame 600 (12-10):** ~0.95 ms total. G-buffer 0.394 ms (0.251 before the mask and
  warps; not A/B'd), FoamStep 0.144 ms although foam is off, deferred lighting ~0.09, ColumnsResolve ~0.05, TickRows
  ~0.05 (THDBAR 98 %: its barrier wall), AutoExposure 0.019 (two-stage), quadtree ~0.025, everything else < 0.025.
- The G-buffer is texture-bound in the fragment stage (L1TEX 93-96 %): geometry changes (mesh vs vertex, coarse
  tiles) do not show. Every fetch costs; fragment ALU is nearly free. The distance-fade fetch gate took it 0.333 ->
  0.251 ms.
- Simulation passes are DRAM-bound at 1024; at 512 the data is L2-resident. Fusion gained 7 % at 512.
- Twiddle LUT: not worth it (XU 6.7 %, float twiddles are accurate enough, a LUT competes with LDS).
- Per-cascade update rate (her deferred idea): with 1 % lerp error cascades 0-2 need ~5, 12, 28 Hz, the finest every
  frame; ~3x gain bounded by the finest cascade. Foam must keep updating every frame.
- Old-app numbers (RTX 4080, 4 x 1024): simulation 0.915 ms, IFFT 0.301, surface 1.25 ms. MSAA and aniso dominate
  the surface; dense rings cause overshading.

## 5. Commands and tools

### Build and run
- From a shell that ran `vcvars64.bat` (VS 18 Community): `cmake --build build/ninja-msvc --config RelWithDebInfo
  --target OceanFftLoom ocean_loom_tests` and the same for `build/ninja-clang-cl`. Both must pass after C++, header
  or shader changes (the cook runs in the build).
- Run through PowerShell, from each exe's own folder. `ocean_loom_tests` is 21 tests.
- OBS hook layer: `VK_LOADER_LAYERS_DISABLE=VK_LAYER_OBS_HOOK` (or `DISABLE_VULKAN_OBS_CAPTURE=1`) for windowed runs.
- A pass is exit 0 and no "Validation Error" or "VUID" text. An abort with 0xC0000409 prints nothing; the Windows
  Application log has the module.
- A cook once failed with "worker cannot load module 'NoiseHash'" and passed unchanged on retry (likely a Lodestone
  worker race; not filed).

### OceanFftLoom through the agent tools (diamond-dogs MCP)
- `engine_launch` with `build/ninja-msvc/applications/OceanFft/RelWithDebInfo/OceanFftLoom.exe --validation=off`.
  Presets are not a command: set the `ocean.sea.*` fields (values in `SeaState.cpp`).
- Arrays take brackets: `ocean.settings.Sea.CascadeEnabled[1]`. `hold_time` puts it in repeatable mode (no TAA).
- `capture.target` names: scene, hdr_lighting, normal_sigma, normal_sigma_filtered, foam_sss, motion_foam,
  seabed_color, ocean_depth, seabed_depth, hiz, exposure_state, exposure_ev, transmittance, multi_scatter, sky_view.
  Raw `.bin` files (float16 or float32); read them with numpy.
- Bisect a look bug: crop with `capture.region`, toggle one term (SsrIntensity, SkyIntensityScale, SunSpecular,
  cascades), and read the G-buffer targets to split surface from lighting.
- `scripts/agent_sidecar/mcp_client.py` drives the same tools from Python (Neon uses it).

### Images
- `C:\Python313\python.exe` has Pillow and numpy. `C:\Python315` (the default `python`) has numpy, no Pillow.

### Profiler (`scripts/profiler`, README there)
- GPU Trace: `--mode gputrace --exe <OceanFftLoom.exe> "--trace-args=..." --capture-dir <dir> --db <db>` (use the
  `--trace-args=` form). Blackwell: `--architecture` plus metric set 1. `dispatch_profile.py` labels can be off by
  one: use `query_metrics --scopes` for names.
- GPU Trace facts: the windowed app must present. Profile with validation off. Clocks lock to base. Counter access
  needs `RmProfilingAdminOnly` = 0 (toggling it resets the driver).
- CPU: `cpu_runner.py` (AMD uProf), Profile configuration.

### Research library
- `../DocParse`: PDF to ASD-STE100 Markdown. Ocean references in `results/ocean/` with an INDEX; Hillaire 2020 in
  `results/`. Closed-access, worth getting through her: Lutz 2024 (aperiodic ocean tiling), Horvath 2015.

## 6. Delegation that worked

- Haiku: narrow, checkable changes with an exact spec. Give it a precise file list and a pass/fail check.
- Sonnet: multi-file work with judgment.
- One building agent at a time. Read-only or Python-only agents can run in parallel with it.
- Every brief: files it may edit; no commit, no index change; no Lodestone edits; no locks, no default arguments; both
  presets; the pass rule; the OBS variable; a fixed short report format.
- Read every diff before you call it done. Agents mis-state small facts.

## 7. Open items, in rough order

1. Look at the 12-10 warp fixes in the app (she is checking herself).
2. Performance from the 12-10 trace: A/B the G-buffer cost of the mask and warps (0.251 -> 0.394 ms); skip
   `OceanFoamStepCS` when `Foam.Enabled == 0` (0.144 ms; she deferred it once).
3. Tiling, if repetition still shows: offset-only hex on the two finest cascades, shading first, measured.
4. Planet renderer (her note): scale the mask by 3D distance and altitude (partly done: cascades 0-1 ramp at range);
   replace the tangent-plane curvature drop.
5. AMD RDNA 2 (Neon audit, 12-10): `VK_EXT_shader_object` is Required and AMD Windows lacks it on RDNA 2 (needs a
   PSO fallback in RhiSystem/Loom; she says it can no longer be deferred). Loom does not set `RequiredSubgroupSize` /
   `RequireFullSubgroups`, but the IFFT indexes lanes by `IFFT_WAVE_SIZE` (64 on RDNA 2): a Wave32 compile would
   corrupt stage 1.
6. Parked look items (her call): sunset exposure/sky; specular shoulder rolloff.
7. Parked: the fps dip (section 3).
8. Prune the old app (`OceanFft` target, `OceanScene`, Bruneton CPU code); she wants it soon. Debug modes as enums
   with descriptors.
9. Small Loom-app debts: ImGui draws straight onto the screen (route it through ColorComposite's `UiTarget` for HDR);
   display encoding is chosen once at startup; `BuildFrameConstants` treats CDLOD quad size 0 as "derive" (a hidden
   default); quadtree counter reset may need `AllMemoryBarrierWithGroupSync` (check).
10. Motion vectors are camera-only. Wave motion later via dD/dt if the near field smears.
11. Vertex fetch cost: uniform cascade count per meshlet, `log2` folded into the UBO.
12. Foam: accumulation (`OceanFoamSim.slang` unfinished); foam weights retune for the new bands; per-cascade update
    rate with interpolation (section 4).
13. Atmosphere: LUT half-texel misalignment; SSR hit colour gets aerial perspective twice; no SSR reprojection
    (check which still apply to the Loom deferred pass).
14. Her spectrum ideas (`docs/ocean-spectrum-plan.md`): gusts, more displacement for breakers (calm patches done).

## 8. Log (newest first; condensed)

- **12-11 16:21 (Gemini 4 Neon):** Exposed `Frequency` (synced 1:1 with `FeatureSize`), `OctaveCount`, `Lacunarity`,
  `Gain`, and `Anisotropy` for `SeaStateMask` in `OceanLoomUi.cpp` / `OceanSettings.*` / `SeaStateMaskLoom.cpp`.
  Built `SeaStateMaskDump` (`applications/OceanFft/tools/SeaStateMaskDump.cpp`), a headless Loom compute tool that
  dumps `SeaStateMaskCS` as raw `R16F` for offline NumPy/PNG parameter sweeps. Tuned two-layer `SeaStateMask.slang`
  (damped along-wind warp `0.30x`, wind-stretched `sqrt(invAniso)` cluster mask, `Swiss4` ridge slicks + cat's-paws
  exclusion); fixed `OceanSurface.slang` per-cascade vertex amplitude scaling (`k_VertMaskWeights`, currently `1.0f`
  for A/B). Implemented energy-conserving stochastic sun-path glints (`EvaluateOceanSunGlintModulator` in
  `OceanLighting.slang`) with `LightingSettings::SunGlintStrength` (default `0.35f`, UI slider under `Sun specular`).
  Both `ninja-msvc` and `ninja-clang-cl` (`RelWithDebInfo`) clean; visual testing of glints left to her.
- **12-10 22:31 (Neon):** Extracted all core subsystems into engine modules: `modules/Atmosphere/` (`atmosphere_loom`,
  `HillaireAtmosphere`), `modules/SceneDeferred/` (`scene_deferred_loom` with `DeferredLoom` + `TemporalLoom`,
  `OceanDeferred`), `modules/Ocean/` (`ocean_simulation`, `ocean_foam`, `ocean_loom_frame`, `ocean_loom`,
  `ocean_shaders`), and `modules/Camera/` (`ocean_camera`). Slimmed `applications/OceanFft/` to a thin demo shell
  (`main.cpp`, `OceanGraph`, `OceanLoomUi` + `OceanUi`, `OceanLoomTools`, `benchmark/`). Both compilers clean;
  `ocean_loom_tests` 21/21, `sea_state_tests` 6/6, `ocean_camera_tests` 26/26, `OceanFftTest` builds; validation
  smoke test exit 0 with zero messages; MCP capture verified.
- **12-10 22:02 (Neon):** Pruned 18 dead pre-Loom files from `applications/OceanFft/` and removed `DrawSkyPresetSelector`
  from `OceanUi.*`. Promoted `applications/OceanFft/loom/` to top-level `applications/OceanFft/` and renamed the target
  to `OceanFft` (packages via `OceanFft_package`). Kept `SceneCommands.*`, `mesh/OceanCdlod.*`, `environment/ExrLoader.*`,
  and `environment/OceanAtmosphere.*` for `sea_state_tests` and `OceanFftTest`. Wrote core-module extraction notes in
  `docs/ocean-module-extraction.md`. Both compilers clean; `ocean_loom_tests` 21/21, `sea_state_tests` 17/17,
  `ocean_camera_tests` 26/26.
- **12-10 19:00 (Opus):** Reviewed her commits 131d1fd8..3602867c; no blocking bug. Fixed on her go-ahead: cascade
  0's warp angle popped on wind/swell edits (wrapped vs unwrapped angle); warp comments understated the shear; the
  warp Jacobian now reaches the stretch, Jacobian and LEAN terms. Both compilers, 21/21. Not checked in the app.
- **12-10 18:35 (Neon):** AMD RDNA 2 audit (item 5). Mesh shaders, depth clip control, 256-byte push constants and the
  wave-op shaders check out.
- **12-10 18:14 (Neon):** Two-tone SSS with grazing/azimuth falloff; mask mip chain + `SampleGrad`; J^T normal
  correction for the warps; full 2x2 coarse Jacobian; calm-patch frequency collapse; roughness-aware sky reflection;
  mask anisotropy 4.5 + slick layer. Both compilers, 21/21, validation clean.
- **12-10 16:13 (Neon):** 3D-distance cascade/foam/lighting fades; wind-aligned warped mask; mask ramps into
  cascades 0-1 at range; crest gain clamp [0.15, 3.5], M = 2.2; the zero-fetch UV warps; SSS pass (she approved).
- **12-10 (Opus):** Look pass (tonemapper, meter, albedo ruled out; body x4, SSS 0.15; `--tonemapper`). Built the
  sea-state mask. fps dip traced to present waiting and parked. Glint patch artifact: the specular frame was
  cross(up, N); now world x orthogonalized. Cascade rebalance to 0.1-600 m, ripple roughness from the spectrum,
  crest modulation on and in the vertex stage. Coarse-tile morph-end rule; distance-fade fetch gate (G-buffer
  0.333 -> 0.251 ms). Panel port, frame pacing.
- **12-09 (Opus + Neon):** Loom port complete: simulation + foam + mips, CDLOD, surface (mesh + vertex), deferred,
  temporal, composite, agent tools and FrameCapture, Hillaire 2020, Y-up NDC (Loom's negative-height viewport),
  quadtree branch fixes. Opus reviewed her surface WIP and Neon's port; the mesh-path bugs were fixed.
- **Earlier:** 11-25 "jello" came from extra fine-cascade fades (lesson: check `git log -S` before calling an old fade
  a regression; capture A/B with auto exposure off). 11-04 log-band cascade generator and spectra. 11-03 LEAN in
  `Whitecaps.zw`; `[ForceInline]` only for functions with texture or sampler parameters. 11-02 Bruneton LUT
  cancellation fix; SH coefficients are radiance.
