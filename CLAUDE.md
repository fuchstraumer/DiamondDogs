# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

The style rules live in `.github/copilot-instructions.md`. Read that file first, and obey it. This file adds code
context only. It does not repeat the style rules.

Write prose in **ASD-STE100 lite**: keep short active-voice sentences, concrete verbs, one topic per paragraph, and tables/lists over dense walls of text, but use standard domain terminology directly (*exhumation*, *sediment*, *interpolates*, *bit-exact*, *deterministic*). Avoid forced circumlocutions or pseudo-archaic phrasing that hurts readability.

## What this repository is now

DiamondDogs is a Vulkan engine that the author uses for research. Its current job is to host the noise graph and
planet generator (the plan is in `C:\SoftwareDev\CUDA_Noise\noise-audit-and-slang-plan.md`). The live modules are
`foundation`, `ShaderBundle`, `Bootstrap`, `BootstrapVulkan`, `RhiSystem`, `PlatformSystem`, `RhiResources`, `RenderGraph` (Loom), `FrameCapture`, `GpuPyramid`,
`ColorPipe`, `PlanetGeo`, `NoiseGraph`, `ImGuiModule`, `InputSystem`, `ContentCompiler`, `AgentTools`, `VideoEncode` and `Audio`. `TerrainModule`,
`VtfModule` and `modules/old` are out of the build; `docs/audit.md` section 6 says which to keep. OceanFft
(`applications/OceanFft`) is the main application, and the test bed for the agent tools.

**Lodestone is the only shader path.** Lodestone (`../Lodestone`, a sibling checkout, not a submodule) cooks Slang to
SPIR-V as a build step, and `rhi::ShaderLibrary` reads the cooked bundle at runtime. There is no runtime Slang
compiler and no Slang in this repository. When DiamondDogs needs something from Lodestone, stub it here, keep the
build green, and add a row to `Lodestone/docs/diamonddogs-requests.md`.

## Build and test

Ninja Multi-Config, with two presets: `ninja-msvc` (cl.exe, in `build/ninja-msvc`) and `ninja-clang-cl` (LLVM's
clang-cl, in `build/ninja-clang-cl`). Configure and build from a shell that has run `vcvars64.bat` from Visual
Studio 18, as Lodestone's `scripts\build.bat` does. A configure from another environment writes a cache that names
another toolset. Both compilers must build and pass: check both after a change to CMake or to a header.

```bat
cmake --preset ninja-msvc
```

```bat
cmake --build build/ninja-msvc --config Debug --target foundation_tests rhi_system_tests platform_system_tests resource_context_tests loom_tests color_pipe_tests frame_capture_tests input_system_tests ocean_camera_tests sea_state_tests editor_ui_tests imgui_module_tests content_compiler_tests graph_document_tests noise_lab_tests agent_tools_tests audio_tests bootstrap_tests bootstrap_vulkan_tests ContentCooker TriangleTest ComputeManifestTest ContentGpuTest NoiseKindsTest ImGuiTest OceanFft loom_tests LoomComputeTest LoomImageTest LoomDrawTest LoomTriangleTest LoomViewTest LoomMeshTest LoomAsyncTest LoomThreadsTest LoomHandleTest video_encode_tests VideoEncodeTest
```

The configurations are Debug, Release, RelWithDebInfo and Profile. Profile is Release code with a PDB and no `/JMC`,
for sampling profilers (`scripts/profiler` README, "CPU profiles").

For a build that runs on another machine, build `OceanFft_package` in Release on `ninja-msvc`. It writes
`package/OceanFft-Release` with every DLL the exe needs, the VC++ runtime DLLs included (app-local deployment). There
is no static-runtime preset: the author removed it on 2026-11-02, because she ships the bundled-DLL package.

CMake sets `MSVC` for clang-cl too, so `if(MSVC)` means "cl-style flags", not "cl.exe". clang-cl has no `/MP` (and
gtest builds with `-WX`, so the warning fails the build) and no SVML library (`_XM_SVML_INTRINSICS_` breaks
DirectXMath). Guard those with `DIAMOND_DOGS_COMPILER_IS_CL`, which the root `CMakeLists.txt` sets.

Requirements:

- Lodestone at `../Lodestone` with its submodules. `-DDIAMOND_DOGS_LODESTONE_DIR=<path>` overrides it.
- Python install paths differ on each machine. Find the interpreter in the build tree's `CMakeCache.txt`
  (`_Python3_EXECUTABLE`, `OCEAN_FFT_TEXTURE_PYTHON`), and do not assume a fixed folder. Agents may install a missing
  package with `python -m pip install --user <package>`, into the interpreter that needs it.
- The Python that CMake finds needs `lark` (the extension header generator), and numpy and pyyaml (OceanFft's
  `assets/scripts/ocean_fft_support.py` build step). Configure fails without them.
- A Python with Pillow and numpy packs the OceanFft foam textures. Set it with
  `-DOCEAN_FFT_TEXTURE_PYTHON=<path>/python.exe`. It can be the same Python. Configure fails without it.
- CMake 4.x. `third_party/gli` asks for CMake 3.1, so the root file sets `CMAKE_POLICY_VERSION_MINIMUM` around it.
- For the agent sidecar and `check_engine.py`: a Python with the MCP SDK (`"mcp>=2,<3"`), numpy and Pillow.
  `scripts/agent_sidecar/README.md` has the setup.

**Two third-party checkouts are dirty on purpose.** `git status` shows them as modified. Do not revert, stash or
"fix" them:

- `third_party/mimalloc`: `CMakeLists.txt` uses `CMAKE_CURRENT_SOURCE_DIR` in its git-describe block (2026-11-28).
  Upstream uses `CMAKE_SOURCE_DIR`, which made our `.git/index` a configure dependency: every `git add` re-ran CMake,
  and every commit relinked every executable. Keep the patch when you update mimalloc.
- `third_party/basis_universal`: changes from the Megascans work, outside this build tree. They stay until the
  content compiler uses basis.

**Builds share one `.ninja_deps` per tree.** The presets set `CMAKE_CROSS_CONFIGS=all`, so each
`build-<Config>.ninja` knows every configuration. Without it, ninja's log compaction under one configuration dropped
the header dependencies of the others, and the next build of those rebuilt everything. Do not run
`ninja -t recompact`. Never stop a build in progress: a build that a tool timeout kills cuts the log, and ninja then
rebuilds what it lost. Run long builds in the background, or with a timeout of 10 minutes. Run only one build in a
tree at a time.

For agents on Windows: run builds and tests through PowerShell. The Bash tool runs in a sandbox, and its writes
outside the repositories are not real.

### What counts as a pass

**A test passes only when it exits 0 and prints no validation message.** Search stdout and stderr for
`Validation Error` and `VUID_NAME`. RhiSystem's debug callback prints each message and does not fail the run, so
exit code 0 alone proved nothing in the first audit (a filter hid every `vkCreate*` error).

**One known false positive: OBS.** OBS Studio installs an implicit Vulkan layer, `VK_LAYER_OBS_HOOK`
(`C:\ProgramData\obs-studio-hook\obs-vulkan64.json`, `graphics-hook64.dll`). The loader puts it into every Vulkan
process, and its calls can make the validation layer print messages that our code did not cause. The author has
confirmed these and ignores them. Do not ignore any other message. If you are not sure that a message comes from
OBS, run the test again with the layer off (`set DISABLE_VULKAN_OBS_CAPTURE=1`, or `$env:DISABLE_VULKAN_OBS_CAPTURE=1`
in PowerShell). A message that remains is ours. Lines that start with `[vulkan loader]` are
loader messages, not validation messages (RhiSystem README, "The debug callback"). Two are normal on this machine:
"Failed to open JSON file ... EOSOverlayVkLayer" (an Epic overlay layer that is registered but no longer installed)
and "Layer VK_LAYER_OBS_HOOK forced disabled" (the OBS filter at work).

Synchronization validation is on for `ValidationLayers::WithSynchronization` and above, and every test uses `Full`.
`Instance` sets the validation layer's `validate_sync` setting through `VK_EXT_layer_settings`, so no environment
variable is needed. This is proven: a planted present hazard in ImGuiTest reported `SYNC-HAZARD-PRESENT-AFTER-WRITE`
with the variable unset.

Run each test from its own output folder. The windowed tests (TriangleTest, ImGuiTest) take `--frames=N` and exit
after N frames, so that an unattended run ends. With `--resize` they also resize their window three times, and exit
1 unless the swapchain was recreated once per resize and matches the framebuffer. Use at least 120 frames.

A Debug `assert` in a test opens a dialog and blocks. An unattended run then looks like a hang until its timeout.
VMA asserts this way when a mapped allocation is destroyed.

| Target | Proves |
|---|---|
| `foundation_tests` | Containers (the MWSR queue, including IDs that cross 2^31, 2^32 and 2^62; the SPSC ring with two threads), math, threading primitives, timing (the monotonic clock, `HighResolutionWait`, `FrameLimiter`, `FramePacer` on a fake clock), `WorkerThreads` (blocking work for coroutines), delegates, and `ChildProcess` (pipes, the stdin and stderr deadlock case, argument quoting, `Terminate`, the job that kills a grandchild when its parent dies) against `child_process_helper`. |
| `math_double_scalar_tests` | The `MathDouble` SIMD types (`foundation_tests` suite `MathDoubleSimd`, AVX2 backend) built again with `DD_MATH_DOUBLE_FORCE_SCALAR`: both backends against one plain-double reference on random inputs (lanes, masks, `SinCos` within 2 ulp, the SoA points, the frustum, matrices, the planet helpers). |
| `rhi_system_tests` | Instance and device creation per API version, extension resolution, shader objects. |
| `platform_system_tests` | Displays, windows, swapchain creation, JSON configuration, the EDID refresh range and adaptive-sync signs (against the author's LG EDID, before and after VRR was turned on). |
| `resource_context_tests` | `ResourceContext` on a real device: every create path, uploads read back word for word, fills, copies, maps, samplers, the descriptor table (bindless), four threads at once, and shutdown with queued work. |
| `loom_tests` | Loom with no GPU: the builder, the diagnostic catalog, the sinks (counts, text and JSON Lines output), the JSON writer, Freeze, Resolve, Bind, Size (buffers and images), Order and explain, Layout (group counts, attachments, feedback loops, device limits), against test shaders cooked with a generated host header. |
| `content_compiler_tests` | The content compiler with no GPU: kinds, the kind registry, the parameter box, the recipe table, ingestion, and outside programs (`tool_helper` with a DLL of its own: crash, hang, memory limit, missing DLL, broken kinds). |
| `graph_document_tests` | GraphDocument with no GPU: wire checks, undo steps, the part of a graph that can run, and random edits during runs against a new session and a direct computation. |
| `noise_lab_tests` | NoiseLab's edits with no window: a drag as one undo step, a node on a loose wire, new points of a list, and the panel. |
| `input_system_tests` | InputSystem with no window: the control space, frame assembly and the record-and-replay log. |
| `imgui_module_tests` | The UI tick policy with no window: input and forced ticks at once, 60 Hz while animating, 4 Hz idle. |
| `ocean_camera_tests` | The OceanFft camera and its controller: the view basis, picking, pan and smoothed zoom. |
| `sea_state_tests` | The sea state descriptor and the sea command that reads it. OceanFft's Sea State editor pieces that need no window (`SeaStateEditor.cpp`): the Wave order and Swell length remaps, the decorator, and the apply step that raises `PanelChanges::SeaState`. |
| `editor_ui_tests` | EditorUi with a headless ImGui context: layout solvers, the theme tokens and roles, `ui::Frame`, data colors, the output log and command history, the label column, edit proposals, and the Inspector (drawers, decorator paths, groups, folds, remap rows, skipped fields). |
| `bootstrap_tests` | The boot stages with no GPU: arguments, the config file, profiles, module selection and its refusals, module start and stop order, `Require`, the content stage against cooked test bundles, the device requirements (Required and Wanted capabilities, limits), and the boot timings. Its CMake file checks that it links no RHI. |
| `bootstrap_vulkan_tests` | The window, device and GPU stages on a real device: headless and windowed boot, the spine needs at work (a device-local upload), `Declined`, a limit and a module need that no device meets, a GPU module that requires a core module, stop and start again, and `ReadDeviceConfig`. One test opens a small window. |
| `agent_tools_tests` | AgentTools with no GPU: the registry, its schemas and text form, and the transport (`ToolServer`, `ToolRpc`) over real loopback sockets. |
| `audio_tests` | Audio with no device: miniaudio alone (a sine), sample-exact loops at three block sizes, one-shots, fades, voice reuse, the master gain, a full pool and a full command ring, no allocation while rendering, a 96 kHz file to 48 kHz, bad files, restart, and 20,000 voices while a second thread renders. One disabled test opens the real output, silently (module README). |
| `frame_capture_tests` | FrameCapture's conversions with no GPU (the decode of every captured format and encoding, the sRGB encode, the downsample), against the double reference in `color_math`. Also `CaptureSchedule`. |
| `LoomComputeTest` | Loom on a real device: two compute levels through Compile, Realize and Tick, both `HASH_TWICE` variants against the CPU, LM701 on a short import, and two scratch buffers that share one heap (aliasing on and off) against the CPU. A `ParameterBlock` pass bound with `BindByName` (the block's data and its nested buffers, with their tags). |
| `LoomImageTest` | Loom step 6 on a real device: a storage image then sampled, an imported image with a sampler that sizes a dispatch, history rings (a buffer and an image, `OnNoHistory::Clear`), `WhenInputsChange` and `OnTrigger`, against the CPU. It cannot prove image layouts on NVIDIA (the Loom README says why). |
| `LoomViewTest` | Loom's graph-declared image views on a real device, headless: two plane views of an imported NV12 image, written with `DispatchThreadsOver` each view and read back through a sampling pass, every byte against the CPU. |
| `LoomMeshTest` | Loom's mesh draws on a real device, headless: a task stage that culls one of two triangles and a mesh stage that makes them, with `DrawMeshTasks`, `DrawMeshTasksIndirectCount`, and a classic draw before the mesh draw (RhiSystem's null bind of the task and mesh stages), every pixel against the CPU. Needs `MeshShader` and `DrawIndirectCount`. |
| `LoomAsyncTest` | Loom's async compute on a real device, headless: Fill (compute) -> Again (graphics) -> AgainAsync (compute), a new seed each frame, every word of the three buffers against the CPU. Runs with a compute queue for eight frames and for one frame, and with no queue (the fallback). Then two graphs that share a buffer across two compute queues, with supplier waits that the test holds back. Sync validation does not see cross-queue hazards, so the data check is the proof: a planted missing wait on either lane fails it. |
| `LoomThreadsTest` | Two Loom graphs on two threads, headless, with one device, bundle and `ResourceContext`: 24 rounds of Compile, Realize and destroy at the same time, each graph's words against the CPU. LM709 for the graph past `k_MaxConsumerTimelines`. `RealizeInputs::SoleQueue`: a graph on a compute queue finishes while a submit blocks the general queue, two graphs Tick at the same time (400 frames each), and the refusals. It cannot prove that no data race exists. `LoomComputeTest` and `LoomImageTest` also run with `--sole-queue`. |
| `LoomHandleTest` | Loom's textures and samplers through descriptor handles on a real device, headless: one graph on `spirv` and on `spirv-modern-mutable` (an import replaced while frames run, a history ring, a resize), then tiles whose handles the shader reads from a buffer, evicted and loaded while frames run, every texel against the CPU. It cannot prove image layouts. |
| `LoomDrawTest` | Loom step 7 on a real device, headless: a compute cull, a `DrawIndirectCount` depth prepass, a two-target GBuffer and a light pass into an `OffscreenFrameTarget`, every pixel against the CPU; then the Clear fallback with the light pass disabled. |
| `LoomTriangleTest` | The same graph into `SwapchainFrameTarget`. Takes `--frames=N` and `--resize` like TriangleTest; with `--resize`, one recreation per resize, and the settled extents must equal the framebuffer. `--minimize` (no submit while minimized, frames resume), `--no-maintenance1` (the core presentation fallback), `--present-modes` (in-place mode switches), `--no-scaling`, `--deferred-memory` (crashes the NVIDIA driver; see the PlatformSystem README), `--present-wait` (every frame waits for the one before it to reach the display), `--present-wait-v1` and `--no-present-wait` (the fallbacks, with the features declined), `--no-fifo-latest-ready`. The loop runs through `FramePacer`: `--pacing=uncapped|vrr|cadence:<hz>` and `--latency=k`, with frame-gap statistics; a VRR run fails if two frames start closer than the ceiling. Also proves `Swapchain`'s acquire, present and release. |
| `video_encode_tests` | VideoEncode with no GPU: the config checks against the encode capabilities, the level, CTB and transform choices, the coded extent and its conformance window, the VPS, SPS, PPS and VUI, the GOP plan, and the Annex-B file sink. |
| `VideoEncodeTest` | GPU video encode end to end, headless: a Loom graph writes a synthetic RGB sequence and converts it to NV12 (`video_encode_loom`), `video::Encoder` encodes HEVC on the encode queue, ffmpeg muxes (`-c copy`, or `FfmpegMuxSink` while encoding) and decodes it, ffprobe checks the size, frame count and colour tags, and every decoded plane must reach 40 dB PSNR against `color_math`. Scenarios intra-1080p, stacked-4096 (three regions), stacked-4096-two-queues (two encoders, one per encode queue, from one graph) and ip-1080p; `--scenario=<name>`, `--keep-files`, `--no-encode` (the needs declined: Create must fail with NoEncodeQueue), and `--quality-level=N`, `--qp=N`, `--queue=N` for sweeps (`--queue` puts every stream on one queue). `vbr-1080p` runs only when named, and fails today (module README). Needs ffmpeg and ffprobe on PATH. |
| `ContentGpuTest` | The content compiler's GPU field kinds on a real device, headless: a chain of three nodes through the executor and `cc::GpuBatch` (one Loom graph per graph shape), every sample against the CPU field kinds. An edit, an undo, two edits in one frame, a structure change, a cached image supplied to its row again, images freed with no transient budget, an image freed while a blocked GPU still has to read it, two equal nodes, a recipe that two programs share, an image that the context refuses, a shader that the driver refuses, a long scrub that leaves nothing behind, memory that a run holds until the GPU has finished, programs of closed graph shapes that go, and random edits of a graph document. |
| `NoiseKindsTest` | Every noise node (`modules/NoiseGraph`) through `cc` on a real device, headless: each texel against a reference in double that shares no code with the shaders, and the texts of refused parameters. `--gallery=<folder>` writes images. |
| `ComputeManifestTest` | The cook-to-dispatch path. Lodestone cooks `HashFill.slang`, `rhi::ShaderLibrary` selects each variant, `ResourceContext` creates every buffer, and every output word matches the CPU. |
| `GpuPyramidTest` | `pyramid::MipGenerator` fills every level of rgba32f and rgba16f 2D arrays, on the fast and the general pipeline, for power-of-two, odd and non-square sizes. Each level matches the CPU reduction of the level above it: min and max bit for bit, averages within float rounding. Two Loom cases run the same chain as one Record pass (`pyramid::AddMipChain`) between a copy-in and a copy-out pass. |
| `TriangleTest` | A windowed frame loop with shader objects and dynamic rendering. With `--resize`, swapchain recreation and depth images rebuilt at the new size. |
| `ImGuiTest` | `ImGuiModule` draws the demo window, with `--backend=official|loom`. With `--resize`, swapchain recreation. With `--stress` (Loom), texture destroy and buffer-set growth. |
| `planet_geo_tests` | PlanetGeo with no GPU: HEALPix (the continuous face map and its inverse, nested indices, neighbours) against astropy-healpix reference samples at orders 0 to 10, millimetre accuracy near the poles at Earth radius, and `SphereShape` (locate, altitude, up, patches as nested pixels). `HealpixFaceToDirection4` against the scalar map. |
| `planet_view_tests` | PlanetView with no GPU: options, frame pick, and the capture import (the elevation law and its fallback) against a small fake capture. |
| `StrataGpuTest` | ddStrata (`assets/shaders/common/Geo`, the stratigraphy function) on the GPU, headless: four models x 8192 points against `geo::EvaluateStrata` in double: the datum, the layer, the noise and the bedding normal. `--dump=<folder>` writes the samples for `strata_check.py` (the numpy copy). |
| `color_pipe_tests` | The double-precision color reference (gamuts, adaptation, transfer functions, Kelvin), `ChooseSurface` and `ResolveDisplayTarget` on the author's real display pairs, and the CPU model of the composite. |
| `ColorMathTest` | Every `ddColor` Slang function against the double reference, on the GPU. |
| `PlanetGeoGpuTest` | ddHealpix (`assets/shaders/common/Geo`) on the GPU, headless: the float patch offsets at quadtree levels 0 to 22, polar corner patches included, within 1e-6 of the patch width of planet_geo's double map, and the absolute directions. |
| `ColorPipeTest` | The HDR composite, headless: each tonemapper x encoding against the CPU model of the whole composite, within about one code value. |
| `DisplayProbe` | Not a test: prints the display's Vulkan surface pairs, DXGI and DisplayConfig data, read-only. `--platform` adds PlatformSystem's view. |
| `check_engine.py <OceanFft.exe> checks` | Not a CMake target (`scripts/agent_sidecar`). OceanFft through the MCP sidecar: captures, repeatable time, raw targets, auto exposure and GPU timings, against numpy. Run it with the Python that has the MCP SDK. |

## Where the code lives

| Path | Holds |
|---|---|
| `foundation/` | Containers, math, threading, delegates, image formats. No graphics API. `timing/`: `MonotonicNanoseconds` and `Stopwatch` read the time (header-only, so `bootstrap` uses them without linking `foundation`); `HighResolutionWait` and `FrameLimiter` sleep; `FramePacer` decides when a frame starts (PlatformSystem README). |
| `modules/ShaderBundle/` | `rhi::ShaderBundle`: reads a cooked Lodestone bundle with no device, so code that runs before the device exists can open bundles without the RHI. `rhi_system` links it. |
| `modules/Bootstrap/` | `bootstrap`: the boot stages that need no RHI (`LaunchStage`, `CoreStage`), module descriptors and profiles, `BootResult`, and the boot timings. `README.md` explains it. `bootstrap_assert_no_rhi` fails the configure when a target reaches `rhi_system`. |
| `modules/BootstrapVulkan/` | `bootstrap_vulkan`: the Vulkan boot stages (`WindowStage`, `DeviceStage`, `GpuStage`), `DeviceConfig`, and the spine needs. `modules/Bootstrap/README.md` explains it. |
| `modules/RhiSystem/` | Instance, device, extensions, command pools, fences, semaphores, shader objects, and `ShaderLibrary` (the Lodestone client). `GenerateExtensionAndFeatureHeaders.py` writes the extension tables from `vk.xml`. |
| `modules/PlatformSystem/` | GLFW windows, displays, the swapchain. `Swapchain` owns presentation: acquire, present, release, every semaphore and the present fences. `README.md` explains the reuse rules. |
| `modules/RhiResources/` | `ResourceContext`: buffers, images, samplers, uploads, through messages to a worker thread and a transfer thread. Also `WriteManifestDescriptors`, which writes a descriptor set from the names, bindings and array counts that the cook reflected. |
| `modules/GpuPyramid/` | `pyramid::MipGenerator`: fills mip chains with compute shaders. The shaders, `assets/shaders/compute/Pyramid`, are a Slang transcription of NVIDIA's nvpro_pyramid (Apache 2.0, attribution in each file). A consumer cooks `GPU_PYRAMID_SHADER_MODULE` into its own bundle. |
| `modules/ColorPipe/` | The HDR color pipe. `color_math` is the double-precision CPU reference. `color_pipe` is the runtime: the scene and UI targets, and the composite (exposure, tonemapper, display primaries, encode). `README.md` explains it. |
| `modules/PlanetGeo/` | `planet_geo` (namespace `geo`): HEALPix in the nested scheme and the surface shape interface, in double (`math/MathDouble.hpp`). `README.md` explains the conventions. |
| `modules/ImGuiModule/` | Dear ImGui on `imgui_impl_glfw` and `imgui_impl_vulkan`. |
| `modules/RenderGraph/` | Loom, the render graph (namespace `loom`): the builders, the diagnostics, and the Compile stages (Freeze, Resolve, Bind, Size, Order). `README.md` maps the pipeline. The author designs it. |
| `modules/FrameCapture/` | Copies images and buffers out to PNG and raw files, for screenshots and the agent tools. `src/CaptureConversion` holds the CPU conversions. |
| `modules/NoiseGraph/` | The cook of the noise field library, and `noise_kinds` (namespace `noise`): its nodes as `cc` kinds. The Slang is in `assets/shaders/compute/Noise`, and its README credits the sources. |
| `modules/InputSystem/` | Platform-free input: the control space, frame assembly, record and replay, and the GLFW source. |
| `modules/Audio/` | Sound output on miniaudio (namespace `audio`): a pool of 64 voices that the frame thread drives through a lock-free ring (`SpscRing`). `README.md` has the thread rules and the list of locks inside miniaudio. |
| `modules/VideoEncode/` | GPU video encode (namespace `video`): `video_encode` (the HEVC encoder on the Vulkan video encode queue, the sinks) and `video_encode_loom` (the RGB to NV12 conversion as Loom passes). The shader is `assets/shaders/compute/VideoEncode/Nv12Conversion.slang`. `README.md` explains it. |
| `modules/ContentCompiler/` | The content compiler (namespace `cc`): kinds, recipes and ingestion. It depends on `foundation` only. |
| `modules/GraphDocument/` | The graph that an editor edits (namespace `graphdoc`), and its one-way handover to `cc`: edits, undo, the complete part, one root per node. No UI. `README.md` has the boundary between the two domains. |
| `modules/AgentTools/` | The tool surface for agents (namespace `agent`): the registry and the JSON-RPC transport, `ToolServer`. |
| `foundation/include/net/` | TCP sockets and `SocketWaker`, over `std::byte` spans. Only `src/net/SocketWin32.cpp` touches Winsock. |
| `foundation/include/process/` | `ChildProcess`: starts a program with an argument list (no shell), pipes stdin, captures stdout and stderr on reader threads, in a kill-on-close job. Only `src/process/ChildProcessWin32.cpp` touches Win32. Its README has the rules. |
| `foundation/include/system/` | `MemoryInfo.hpp`: the RAM and the commit limit of the machine, and the memory of this process. One source file per platform. |
| `applications/NoiseLab/` | The noise graph editor on `GraphDocument`, `cc` and EditorUi's `NodeCanvas`. `README.md` has its parts and options. |
| `applications/ContentCooker/` | The offline cooker console. A stub today: it boots the launch and core stages, and its CMake file proves that it links no RHI. `--boot-timings` prints the table. |
| `applications/OceanFft/` | The ocean demo. `--tool-port=N` starts the tool server on 127.0.0.1 (`0` prints the port that the system chose). `--paper-white=<nits>` sets the display paper white; captures encode nits/80, so judge UI colors on a capture at 80. `OceanSceneTools.cpp` holds the scene's tools. `OceanShell` is the docked editor shell. |
| `scripts/agent_sidecar/` | The MCP sidecar between an agent and the tool server, its tests, and `check_engine.py`. The README lists the tools. |
| `scripts/profiler/` | GPU profiling into SQLite: benchmark times, Nsight GPU Trace scopes and counters, and the shader profiler (stall reasons per shader and per source line, through Nsight's `ngfx-mcp`). Use it to find a shader's bottleneck; the README has the loop and a stall reason guide. Also CPU profiling (`cpu_runner.py`, AMD uProf timer sampling): startup milestones, steady-state CPU per step, and watch groups, into `cpu_profiles.db`. |
| `cmake/ConfigureLodestone.cmake` | Adds Lodestone, and works around its embedding issues (each one is listed in the Lodestone requests file). |
| `tests/unit_tests/`, `tests/integration_tests/` | Google Test suites, and executables with their own `main`. |
| `docs/audit.md` | The running notes: state, fixes, open findings, decisions, next steps, log. |

## RhiResources in one paragraph

Any thread calls `ResourceContext`, which turns the call into a message, pushes it on an MWSR queue, and returns a
future (a slot in the context's lock-free `FutureTable`; `ResourceContext::Wait` blocks on it). The worker thread owns
the EnTT registry and a VMA allocator, creates the objects, and writes host-visible data directly. Device-local data
goes to the transfer system, which owns its own thread, allocator, staging buffers, and command pools, and submits to
the transfer queue. Each transfer gets a ticket on the transfer timeline. `future.Completion()` returns the timeline
and the ticket, and a consumer on another queue must wait on them in its own submit: `ComputeManifestTest` shows the
pattern. Destroy every future before its context. Every resource uses concurrent sharing across the queue families, so no
ownership transfer exists. The author likes this design. Keep it.

## Working with this author

The author is a woman. Use she and her.

Read `docs/working-relationship.md` at the start of every session, and again after a compaction. It explains who she
is, how she works, the tone of this partnership, and how the planner works with subagents. Keep it current: when you
learn something new about how to work with her, add it there.

New since the ninth session (2026-10-22):

- **Explanations go in module READMEs, not in code comments.** Code keeps only short "why" lines. Agents and humans
  both read the README.
- **She stages work herself**, sometimes during an agent's run, to watch the diffs and split the commits. Never touch
  the git index. Tell her if it differs from what you expect.
- **Teach before you delegate** where she says a topic is new to her. Use first principles and concrete numbers.

Blunt and specific beats reassuring. If a plan is wrong, say which part and why. Check a claim rather than hedge it.

She reserves some design work that she enjoys: ask before you take over a design. Since 2026-12-23 the RhiResources agent
owns that module in full: the transfer system, streaming, buffer device address, and bindless. Other agents bring
requests for these to it. Conversion and port work is fine to do.

Commit only when she asks.

What eight sessions of working with her showed (2026-10-21):

- **Report results straight.** When a change measures slower, say so with the numbers, then find out why. She
  wants the real outcome, not a positive spin. The nvpro_pyramid port first measured slower than the code it
  replaced. The cause was found and fixed, and the docs record both.
- **Design forks:** bring her a question with a recommendation and the reason, and she answers fast. When she says
  "go ahead exactly as you planned, no notes", do that, and do not grow the scope.
- **Approvals are as wide as their words.** "Feel free to edit the file over in Lodestone" meant the requests doc,
  not Lodestone's source. Read approvals narrowly. Stub on the DiamondDogs side, and add a request row (see "What this repository is now").
- **Locks:** she has been hurt by mutexes ("ask me how I know ._."). Tell her before you add any lock, and offer an
  atomic, an ownership handoff or a single-threaded coalesce step first.
- **Credit:** credit other people's work fully. Ported code keeps its license and copyright, says plainly that the
  algorithm is not ours, and lists what we changed ("building on the greats who came before us").
- **Tone:** candid, warm and a little dry. She jokes and apologizes for interruptions (gaming on the GPU, usage
  limits). Answer in kind briefly, then get back to the work. No flattery, no padding.
- **The chat UI can hide text.** In the desktop app's next-step box, a recap and question can be all she sees. Put
  every answer, finding and decision in the message text itself. Never write "below" about content that is only in
  the box.

### Code style

The code spacing rules, default arguments and every other style rule are in `.github/copilot-instructions.md`.

## Documents

`docs/` is not tracked. Code comments must not point into it; state the fact in the comment instead.

### Module `README.md` vs. `HISTORY.md`

Keep module documentation split by purpose so neither humans nor agents burn context scanning lab-diary bloat:

- **`README.md` (current-state spec only):** Architecture, technical file/pass layout, core math and physics, key shortcuts or broken assumptions, CLI/tests, and cross-stage data contracts. Write in present tense. Never append dated change logs, dead flags, parameter sweeps, benchmark run IDs, or "Before this change..." narratives to `README.md`.
- **`HISTORY.md` (topic-indexed trap, sweep, and decision log):** Preserve rejected designs, calibration sweeps, GPU/CPU profiling numbers, and bug post-mortems in a sibling `HISTORY.md` grouped by subsystem, with a compact **Quick Index** table at the top (`ID | Subsystem | Outcome | Summary | Symbols / Flags`).
- **Agent lookup workflow:** Before modifying a subsystem, read its `README.md` for current behavior, then read only the **Quick Index** at the top of `HISTORY.md` (or grep a symbol/flag) and pull specific `[ID]` cards as needed. When adding a new experiment, sweep, or subtle bug post-mortem, append a compact card under the matching subsystem in `HISTORY.md` and add one row to its Quick Index.
