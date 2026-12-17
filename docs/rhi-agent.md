# RhiSystem agent: handbook

Written 2026-11-11 by Opus, the RhiSystem agent. This agent owns RhiSystem and the engine boot. This file holds the
state, the author's decisions, the open questions and the log for that work. `docs/audit.md` keeps only a pointer
here. Keep this file current: add a fact when you learn it, delete a fact when it stops being true.

## 0. Current state (2026-11-27): read this first

The boot work is finished: steps 1 to 5 of `docs/bootstrap-api-draft.md`, plus Loom's four asks (2026-11-27). The
author committed through step 5; the Loom asks are not committed yet (she commits herself). Sections 4a to 4f are
history; the module READMEs are the reference.

- **Where the design is explained:** `modules/Bootstrap/README.md` (stages, the spine, DeviceRequirements and the
  wanted-only overload, neutral capabilities, DeviceFilter, the Vulkan device stages, the WebGPU device stage),
  `modules/RhiSystem/README.md` (the start path and the planner).
- **Every caller is on the stages.** The old `RhiSystem`/`Device` constructors and the "enable every feature" path
  are gone. Tests below bootstrap use `tests/unit_tests/fixtures/StartTestRhi`; integration tests use
  `tests/integration_tests/fixtures/HeadlessBoot` and `WindowedBoot`.
- **Rule since step 5:** a device enables only what a need names. A system names its feature needs beside its code
  (`rhi::k_ShaderObjectFeature`, `rhi::k_QueryPoolFeature`, `k_SamplerAnisotropyFeature`,
  `color::k_ColorPipeFeatures`, `k_ImGuiModuleFeatures`, `pyramid::k_FastPipelineFeatures`,
  `ocean::k_WaveOpFeatures`), and code that picks a path asks `Device::IsFeatureEnabled`, never the physical device.
  A validation error at shader or pipeline creation after a change usually means a need is missing.
- **Loom's asks (2026-11-27):** `DeviceCapability.hpp` (API-free), `NeedKind::NeutralCapability`, `DeviceFilter`
  in bootstrap with `Capabilities`/`HasCapability`, `GatherDeviceRequirements(content, extra_needs, wanted_only)`,
  `WebGpuDeviceStage` with requirements, features, the adapter's own limits and `BootResult`. Mapping tables:
  `BootstrapVulkan/src/VulkanCapabilities`, `BootstrapWebGpu/src/WebGpuCapabilities`. To add a neutral capability:
  the enum value, `ToString`/`DeviceCapabilityFromName`, `k_LastDeviceCapability`, and one entry in each table.
- **Tests that prove it:** `bootstrap_tests` (59), `bootstrap_vulkan_tests` (14), `rhi_system_tests` (50 on
  2026-11-27), and the web test `WebGpuBootTest` (7 cases). Web tests: `cmake --preset emscripten`, build Debug,
  serve `build/emscripten/tests/integration_tests` with `python -m http.server` on 127.0.0.1, open the .html in the
  browser pane, read `window.__ddTestPassed`.
- **Video encode queue (2026-11-27, for the video encode agent):** `Device` creates the HEVC encode queue only when
  the three video extensions are enabled; `QueueFamilyIndices::VideoEncode`, `GetVideoEncodeQueueCount()`,
  `GetVideoEncodeQueue()`. The RhiSystem README, "The video encode queue", explains it. The codec capability query is
  the video module's (pushed back: it needs the module's profile chain).
- **Peers:** the Rendergraph agent (session "DiamondDogs rendergraph design") consumes these shapes and owns the
  WebGPU Loom backend. Before editing shared files, tell it which files; it does the same.

Open items, none started:

- Hidden singletons left: `Device.cpp` (the device-fault handler: `k_LossHandlerDevice`,
  `pfn_vkGetDeviceFaultReportsKHR`, `g_DeviceLossHandler`) and `ShaderProgram.cpp` (static shader-object pfns).
- `GenerateExtensionAndFeatureHeaders.py` still emits the per-extension feature structs that nothing reads since
  `GetExtensionFeatures` was deleted.
- `Device::IsFeatureEnabled` matches the need's own name: an alias struct and its core struct are two names.
- `ShaderLibrary::CreateProgram` has a default argument (`options = {}`); `ShaderLibrary::Open` reopens a bundle that
  `ContentStage` already read.
- Draft 8c rule 1 (alternatives as need groups) is not built; Loom's path lists may make it unnecessary.
- Lodestone requests C20 (implied capabilities) and C21 (features with no capability): check whether Lodestone did
  them (its `VulkanCapabilityTable.hpp` now has `k_CapabilityImplications`), then remove the OceanFft
  `StorageBuffer16BitAccess` stubs.
- WebGpuTriangleTest fails at HEAD ("CreateBuffer failed": web uploads are deferred); not this role's code.
- Chrome on Windows ignores `powerPreference` (crbug.com/369219127).
- `Declined` and capabilities: `TryEnable` (a capability's extension enable) does not check `Declined`, so a capability
  can still enable a declined extension. Decline the capability's own name to turn it off.

## 1. Read at the start of every session (and after a compaction)

1. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
2. This file.
3. `docs/engine-boot-brief.md`: the first plan for boot (device requirements from content), by the Loom agent.
4. `modules/RhiSystem/README.md`.
5. `git status`. The author stages and commits herself. Never touch the index.

## 2. Scope

- RhiSystem: instance, device, extensions and features (`ExtensionPack`, `ExtensionWrangler`), queues, sync objects,
  `ShaderLibrary` and `ShaderBundle`.
- Engine boot: the order in which an executable builds its systems, and which systems it builds. The author widened
  this on 2026-11-11 (section 4).

## 3. Facts checked in the code (2026-11-11)

- `RhiSystem(const RhiSystemCreateInfo&)` is the only constructor (the JSON one was deleted in step 1).
- The constructor throws `std::runtime_error` on failure. No `Result` type.
- `RhiSystem.cpp` has two file-static globals: `k_SetObjectNameFn` and `k_DebugLogicalDeviceHandle`. The comment
  says "we assume we'll only have one context". This is a hidden singleton: a second device in one process names its
  objects on the first device.
- `platform_system` links `rhi_system` PUBLIC. Only `PlatformSystem.cpp` and `SwapchainImpl.cpp` include RhiSystem
  headers (`Instance.hpp`, `Device.hpp`). The public PlatformSystem headers do not.
- `content_compiler` depends on `foundation` only. A cooker executable can link without the RHI today.
- `color_pipe`, `frame_capture`, `gpu_pyramid`, `imgui_module`, `loom`, `rhi_resources` link `rhi_system`.
- OceanFft `main.cpp` order: `RhiSystem` (hard-coded extension lists), then the GLFW window, then the swapchain, then
  `OceanScene` (which opens the two shader bundles).
- The singleton style that the author wants to avoid is in `modules/VtfModule` (`RenderingContext::Get()`,
  `ResourceContext::Get()`). That module is out of the build.

## 4. Decisions (the author, 2026-11-11)

1. Both build-time composition (which modules link into an executable) and run-time composition (which linked
   modules start). Build-time first: a cooker executable never links the RHI.
2. An explicit descriptor list per executable. No self-registration through static constructors.
3. The stage type is the phase. A module's factory takes the stage context that it needs.
4. `DeviceRequirements` lives in a small backend-neutral target. The boot core and RhiSystem both depend on it.
5. The module and namespace are `bootstrap`. She rejected `Keel`: a clever name hides where a module sits in the
   stack. Prefer plain names for infrastructure modules.

The API draft is `docs/bootstrap-api-draft.md`. She accepted every recommendation in its section 13 on 2026-11-11,
and asked for boot timings (draft section 12a): per stage and per module, compiled out of Release.

## 4a. Step 1 state (2026-11-11)

Done, not committed:

- `RhiSystem(const char*)` deleted, with its JSON helpers, `detail::SplitVersionString`, and the tests that used them
  (`TestJsonConfig.cpp`, 9 tests, its three JSON fixtures, and the `SplitVersionString` test). `rhi_system_tests` went
  from 48 to 38 tests. Lost coverage that bootstrap must take over: the HDR-metadata auto-request when
  `PlatformSystemConfig.EnableHdr` is set, and version-string parsing ("1.2" once parsed as 1.0.0; the old test cases
  are in git history, `tests/unit_tests/rhi_system/TestRhiSystem.cpp`).
- `ShaderBundle` moved to `modules/ShaderBundle` (target `shader_bundle`, namespace still `rhi`). `rhi_system` links
  it PUBLIC, so no consumer changed its includes.
- `ShaderLibrary::Open` has no default argument. `rhi::k_SpirvProfileName` (`ShaderBundle.hpp`) is passed by all ten
  callers.

Item 6, the debug naming globals, is deferred (the author, 2026-11-11): do it once, with `DeviceStage`, when every
system gets its device from the stage. It is larger than the draft said: `RhiSystem::SetObjectName` is static and
has about 60 live call sites in 14 files (ColorPipe, RhiResources, OceanFft, TriangleTest, the VulkanScene fixture).

## 4b. Step 2 state (2026-11-11)

Done, not committed. `modules/Bootstrap/README.md` explains the design; this section lists only what differs from the
draft and what is left.

- Target `bootstrap`: `BootResult`, `ModuleDescriptor` (with `ModuleKey`, `ModuleInstance`), `LaunchStage`,
  `CoreStage` with `CoreStartContext`, `BootTimings`. Internal: `src/ModuleSelection`. It links `shader_bundle` now,
  for ContentStage in step 3.
- `bootstrap_tests` (35 tests in Debug, 32 in Release where the timings compile out). `ContentCooker` stub in
  `applications/ContentCooker`.
- `bootstrap_assert_no_rhi(target)` (defined in `modules/Bootstrap/CMakeLists.txt`) walks the link graph at configure
  time. A planted `color_pipe` link failed the configure.
- `foundation/utility/NearestNames` now holds `EditDistance` and `NearestNames` (moved out of AgentTools'
  `ToolRegistry.cpp`, which calls it now; `max_count` is explicit).

Differences from the draft:

- New codes: `MalformedArgument` (empty or repeated flag), `ProfileWithoutConfig`, `InvalidDescriptor` (no name, or
  neither or both start functions), `ModuleInstanceInvalid` (a start function that owns nothing, or owns with another
  key).
- `CoreStartContext` and `GpuStartContext` are classes, not structs (the forward declarations must match).
- `ConfigDocument` is the path and the raw text. Each stage parses its own section (6a). LaunchStage checks only that
  the file is a JSON object, and reads `Profiles`. nlohmann stays private.
- `CoreStage` holds the Scheduler in a `std::unique_ptr`, so that `CoreStage.hpp` forward-declares it. One allocation
  per boot.
- The timings recorder lives in `LaunchStage` as a `mutable` member, because later stages take the launch stage as
  `const`. Spans: one per stage `Start` and one per module start so far.
- A profile is a set: selected modules start in the order of the linked list. A dependency must be earlier in that
  list and must not start in a later stage.

## 4c. Step 3 state (2026-11-11)

Done, not committed. The README sections "ContentStage" and "DeviceRequirements" explain the design.

- `ContentStage` (`ContentStage.hpp`, `LoadedBundle.hpp`), `GatherDeviceRequirements` (`DeviceRequirements.hpp`).
- `bootstrap_tests`: 54 tests in Debug, 50 in Release. Test bundle `bootstrap_test_shaders` (`BootNeedsWave.slang`
  with a capability axis, `BootNeedsPlain.slang`), plus the HashFill bundle that ComputeManifestTest cooks.
- Plant: Required computed from the union of the masks, and the name-conflict check removed. Two tests failed, as
  they should. Restored.

Differences from the draft:

- `Need` has a `NeedKind` (InstanceExtension, DeviceExtension, Capability), because `spine_needs` is one span.
- Two limit sets, `RequiredLimits` and `WantedLimits`, not one `Limits`. The draft's single maximum over every
  instance would make a Vulkan device filter reject a device that runs the fallback variants.
- New code `BundleNameConflict`. Every Lodestone cook writes `ShaderLibrary.ldmanifest`, so the request's `FileName`
  is the app's name for the copy, and two requests with one name and two paths are a mistake. My first test derived
  the name from the path and hit exactly this.
- `ContentStage::Bundles()` returns `LoadedBundle` records (request fields, the module that asked, the path,
  the bundle), not bare `ShaderBundle`s, because `NeedSource` needs the file name and the module.
- A bundle module without code facts fails `ContentStage` with `BundleInvalid`, so `GatherDeviceRequirements` stays
  infallible.
- Facts learned: Lodestone does not list base capabilities (`Shader`). HashFill lists none.

Open: `rhi_system_tests` crashed with an access violation (0xC0000005) inside instance creation, in
`RhiSystemTest.ValidationLayers` or `OptionalInstanceExtensions`. Two runs of two on clang-cl, and one of three on
msvc. The GPU was running Transport Fever 3, and the loader logged the implicit layers `VK_LAYER_OBS_HOOK` and the
Epic overlay. RhiSystem had no change since its commit, and the suite does not link `bootstrap`. First suspects: those
layers. Rerun on an idle machine before step 4; step 4 rewrites instance creation anyway.

The crash did not repeat with the game closed: 6 of 6 runs passed (3 msvc, 3 clang-cl), zero validation messages.
Cause not proven; the implicit layers that load with a game are the suspects.

## 4d. Step 4 decisions (the author, 2026-11-11)

1. API features (not shader capabilities) that spine code needs are named `Struct.member`, exact, for example
   `VkPhysicalDeviceVulkan13Features.synchronization2`. New `NeedKind::DeviceFeature`.
2. The two-phase RhiSystem start (no throw, minimal enables) sits beside the old constructor. Old callers keep
   "enable every supported feature" until step 5 moves them and deletes the constructor in one change.
3. Draft 9b: I make the PlatformSystem changes (`RequiredInstanceExtensions()`, surface creation split from
   `CreateDefaultSwapchain`).

Order: generator table (feature and property members), RhiSystem two-phase start with the enabled set and limits,
PlatformSystem changes, then `bootstrap_vulkan` with item 6.

## 4e. Step 4 state (2026-11-11): the RhiSystem half is done

Done, not committed. `modules/RhiSystem/README.md`, section "The start path", explains the design.

- Draft items 1, 3, 4, 5: `RhiSystem()` with `StartInstance` and `StartDevice` (`RhiSystemStart.hpp`), `PlanDevice`
  (`src/core/DevicePlanner`), `FeatureChain`, the generated `GeneratedFeatureTable.hpp` (387 structs, 884 members, 89
  aliases, 114 flag bits on SDK 1.4.357), `SupportsCapability` from the enabled set, and `Limits()`.
- `Device` has a second constructor for the start path. Both paths share `createLogicalDevice`, which returns the
  `VkResult`; the old path still asserts on it.
- `rhi_system_tests`: 49 (11 new in `TestRhiSystemStart.cpp`; the planner tests include `src/core`).
- Plants: folding disabled (2 tests failed), `SupportsCapability` always true (1 failed). Restored.
- Generator bug fixed: an alias wrote its target's index under the alias's type. So `VK_EXT_debug_utils` (the target
  of the device extension `VK_EXT_debug_marker`) was in the device table, and `IsExtensionSupported` asked the
  physical device for it. The table diff is that one entry. On the old path an optional `VK_EXT_debug_utils` was
  dropped before, and now it is enabled. Every GPU test and OceanFft passed after the change.
- Not done: `Instance` still asserts on a failed `vkCreateInstance`. `StartInstance` checks the Required extensions
  first, which covers the failure that a caller can cause.
- The start path does not add `VK_EXT_memory_budget` or the maintenance extensions, as the old path does. The spine
  must ask for them in step 5 (`ResourceContext` asks `HasExtension("VK_EXT_memory_budget")`).

Next: the PlatformSystem changes (9b), then `bootstrap_vulkan` (`WindowStage`, `DeviceStage`, `GpuStage`) with item 6.
Done 2026-11-12, except item 6 (section 4f).

Lesson: restore a plant with something that updates the file time. PowerShell `Copy-Item` keeps the backup's old
time, so ninja did not recompile the restored file, and the next run still had the plant.

Tools: `docs/agent-scripts/rhi-run-unit-tests.ps1 -Preset <preset>` runs the twelve unit suites that
`rhi-run-tests.ps1` does not.

## 4f. Step 4 state (2026-11-12): bootstrap_vulkan is done

Done, not committed. `modules/Bootstrap/README.md` ("The spine", "The device stages") explains the design.

- PlatformSystem (9b): `RequiredInstanceExtensions()`, `CreateSurface(rhi_instance)`, `DestroySurface()`,
  `GetSurfaceHandle()`. `PlatformSurface` takes the instance and the window only, and reports failure with
  `IsValid()` instead of throwing in a `noexcept` constructor. Its old present check is gone: it tried queue families
  0 to 2, not the family that `Device` uses. The planner checks present now. The old path (`EnsureSurface`) still
  throws on a failed surface.
- RhiSystem: `DeviceStartInfo` gained `PresentSurface` and `RequiredLimits`. `Declined` now covers Wanted extensions
  and features as well as capabilities (draft 8c rule 2). `StartInstance` takes no declined list, so `DeviceStage`
  drops declined Wanted instance extensions itself.
- bootstrap: `NeedKind::DeviceFeature` and `DeviceRequirements::DeviceFeatures`; `BootResultCode::WindowCreateFailed`;
  `BootResult::Detail` (FormatFailure prints it). One one-line `default:` case in `ToString(NeedKind)` fixed.
- New target `bootstrap_vulkan` (`modules/BootstrapVulkan`): `WindowStage`, `DeviceStage`, `GpuStage` with
  `GpuStartContext`, `DeviceConfig` and `ReadDeviceConfig`, `SpineNeeds`. Headless variants as separate names (9a).
- `bootstrap_vulkan_tests` (10), `rhi_system_tests` 52 (3 new), `bootstrap_tests` 55 (1 new).
- Plants: spine without `timelineSemaphore` (headless test failed, `VUID-VkSemaphoreTypeCreateInfo-timelineSemaphore-03252`),
  planner ignoring `Declined` (2 tests failed), surface left alive at `DeviceStage::Stop` (windowed test failed,
  `VUID-vkDestroyInstance-instance-00629`). Restored by writing the files, so ninja recompiled them.
- Found by the first run: the swapchain calls `vkGetPhysicalDeviceSurfaceCapabilities2KHR`, so
  `VK_KHR_get_surface_capabilities2` is a Required window need. OceanFft lists it by hand today.

Not done, on purpose:

- **Item 6 (the naming globals).** The condition was "when every system gets its device from the stage". No system
  does yet: OceanFft and the tests still use the old constructor, and `SetObjectName` is static with about 60 callers.
  Moving the globals into `Device` now means passing a device to every caller while two start paths exist. It fits
  step 5, when the callers move to the stages anyway.
- **Alternatives as groups (draft 8c rule 1).** No need has alternatives yet, and no consumer asks for one. Nothing in
  the new types closes it off: a need is still one name, and a group is an addition to `Need` and to the planner.
- The app needs (dynamic rendering, shader objects) stay with each app until step 5. `GpuSpineNeeds` lists only what
  the stages' own systems use.

Open point: `VK_EXT_swapchain_colorspace` is Wanted, but the swapchain asks for an HDR color space whenever the system
reports HDR on. On a device without the extension and with HDR on, swapchain creation would be a validation error.
None of the author's devices lack it. Fix in step 5, when the window config moves to the stage: ask for HDR only when
the extension is enabled.

## 5. Log

- 2026-11-11: read the boot brief and the RhiSystem core. Wrote this file. Proposed a dedicated boot module.
- 2026-11-11: the author approved the five points and chose the name `bootstrap`. Wrote
  `docs/bootstrap-api-draft.md`, with ten open questions (its section 13). Changed one approved point there:
  `DeviceRequirements` goes in `bootstrap`, not in a separate target, because `rhi_system` does not need the type.
- 2026-11-11: step 1, items 2 and 7 (section 4a). Both presets build Debug; every unit suite, every GPU integration
  test and OceanFft `--frames=240`: exit 0, zero validation messages, msvc and clang-cl. Item 6 held for the author.
  My first reply said no live code called the JSON constructor; `TestJsonConfig.cpp` did. The search pattern missed
  `make_unique<rhi::RhiSystem>(path.c_str())`.
- 2026-11-11: step 2 (section 4b). Both presets build every CLAUDE.md target with no new warning. foundation 245,
  agent_tools 68, bootstrap 35: exit 0, zero validation messages, msvc and clang-cl; Release bootstrap 32. The author
  deferred item 6 to `DeviceStage`.
- 2026-11-12: step 4, `bootstrap_vulkan` and the PlatformSystem changes (section 4f). Both presets build every
  CLAUDE.md target with no new warning. Every unit suite (bootstrap_vulkan 10, rhi_system 52, bootstrap 55), every GPU
  test and OceanFft `--frames=240`: exit 0, zero validation messages, msvc and clang-cl. Item 6 moves to step 5.
  The Bootstrap README now defines the spine (the author asked, 2026-11-12). New runner:
  `docs/agent-scripts/rhi-run-boot-tests.ps1 -Preset <p> -Config <c>`. clang-cl warns about `utility/Delegate.hpp`
  (git tracks `delegate.hpp`, the disk has `Delegate.hpp`); not from this change.
- 2026-11-12: `foundation/timing/` (the author asked for it). `MonotonicNanoseconds` and `Stopwatch` (header-only)
  replace the two copies of `NowNanoseconds` in bootstrap and PlatformSystem. `PrecisionTimer` became
  `HighResolutionWait`; it and `FrameLimiter` moved out of `threading/`. `FrameLimiter` has no default argument
  (VulkanScene names `k_FramerateBeforeSwapchain`). The dead `NO_MINMAX` lines are gone (CMake defines `NOMINMAX`).
  Both presets: every suite, GPU test and OceanFft pass with zero validation messages, except 3 `BootTimings` tests.
  They fail because of a `Spans()` edit made in the working tree during the run: `subspan(spanCount)` returns the
  tail (64 - count spans). Fixed with `first(spanCount)` at the author's go-ahead; `bootstrap_tests` 54 pass on both
  presets.
- The switch rule changed (2026-11-12): no case on one line, not even a return.
- 2026-11-12: step 5 code done, docs NOT yet updated (usage limit). Every caller is on the stages or StartTestRhi
  (tests/unit_tests/fixtures); fixtures HeadlessBoot and WindowedBoot (tests/integration_tests/fixtures). Old
  RhiSystem/Device constructors, RhiSystemCreateInfo, ExtensionWrangler::GetExtensionFeatures and the maintenance
  auto-enable deleted. Item 6 done: Device::SetObjectName, no naming globals. Device::IsFeatureEnabled; features named
  beside their code (rhi::k_ShaderObjectFeature, rhi::k_QueryPoolFeature, k_SamplerAnisotropyFeature,
  color::k_ColorPipeFeatures, k_ImGuiModuleFeatures, pyramid::k_FastPipelineFeatures, ocean::k_WaveOpFeatures);
  bootstrap::FeatureNeeds, ShaderObjectNeeds, QueryPoolNeeds. DeviceStage always wants VK_EXT_debug_utils. HDR guard
  in CreateDefaultSwapchain. OceanScene uses the GPU stage's ResourceContext. Lodestone requests C20 (implied
  capabilities) and C21 (features with no capability) added, stubbed in OceanFft. Both presets: every suite, GPU test
  and OceanFft --frames=240 pass, zero validation. bootstrap_vulkan 11, rhi_system 45. Four plants caught.
  Left: README/CLAUDE.md/draft updates, generator still emits unused feature structs, Device.cpp fault-handler
  globals and ShaderProgram.cpp static pfns (more hidden singletons), check_engine.py not run.
- 2026-11-11: step 4, RhiSystem half (section 4e). Both presets: every unit suite, every GPU test and OceanFft
  `--frames=240` exit 0 with zero validation messages. The author chose `Struct.member` feature names, the start
  path beside the old constructor, and that I make the PlatformSystem changes (section 4d).
- 2026-11-11: step 3 (section 4c). Both presets build every CLAUDE.md target with no new warning. Every unit suite
  passes on both presets with zero validation messages (bootstrap 54, Release 50), except the `rhi_system_tests`
  crash in section 4c, which happened with a game on the GPU and does not involve this step's code.
- 2026-11-27: Loom's four asks (the author approved the shapes on 2026-11-26: the adapter's own limits from the
  high-performance adapter, and BootResult for the web stage). The Bootstrap README ("Neutral capabilities",
  "DeviceFilter", "The WebGPU device stage", and the fallback-path paragraph) explains them. New: `DeviceCapability.hpp`
  (API-free, Loom's core includes it), `NeedKind::NeutralCapability` and `NeutralNeed`, neutral lists in `ModuleNeeds`,
  `DeviceFilter.hpp` moved into bootstrap with `Capabilities` and `HasCapability`, `FormatNeedSource`,
  `BootResultCode::AdapterRequestFailed`, the overload `GatherDeviceRequirements(content, extra_needs, wanted_only)`
  with `EntryPointRef` (wanted-only entry points add no Required need and no Required limit). Vulkan: table in
  `BootstrapVulkan/src/VulkanCapabilities`. WebGPU: `WebGpuDeviceStage` takes requirements, requests features and the
  adapter's limits, reports `BootResult`, has `Filter()`; tables in `BootstrapWebGpu/src/WebGpuCapabilities`; the
  device-lost callback stays quiet for a destroyed device. New web test `WebGpuBootTest` (7 cases).
  Results: bootstrap 59 and bootstrap_vulkan 14 on both presets; every current suite and GPU test passes with zero
  validation messages, both presets. Web: WebGpuBootTest 7/7, WebGpuResourceContextTest 10/10. Plants caught: Vulkan
  mapping dropped, wanted-only list ignored, web requiredLimits dropped (device 16384/256 vs adapter 32768/1024), web
  Declined ignored, web unknown Required need allowed. Not mine and left alone: Loom's uncommitted `PathListBuilder`
  does not compile (private constructors), so full builds and every Loom target fail; `SpectrumParameters` gained
  `Pad0` in the working tree and fails its 76-byte static assertion (OceanFft, OceanFftTest, sea_state_tests do not
  build); the NoiseGraph cook fails after the Lodestone change; WebGpuTriangleTest fails at HEAD too ("CreateBuffer
  failed": web uploads are now deferred). Chrome on Windows ignores powerPreference (crbug.com/369219127).
  Later the same day the Rendergraph agent fixed `PathListBuilder` (a missing friend declaration) and ran
  WebGpuLoomComputeTest and WebGpuLoomImageTest with this web stage: both pass, no uncaptured error. The `Pad0` lines
  are the author's work in progress.
- 2026-11-27 (evening): the PlanetGen agent asked, for the video encode plan (`docs/video-encode-plan.md` section 4),
  for an HEVC encode queue as a Wanted need. Built: `QueueFamilyIndices::VideoEncode`, `Device::GetVideoEncodeQueue`
  and `GetVideoEncodeQueueCount`, the family chosen through `VkQueueFamilyVideoPropertiesKHR`, only when the three
  extensions are enabled. Two new `bootstrap_vulkan_tests` cases (16 in total): no video needs gives no queue; Wanted
  needs give the RTX 4080's encode family (2 queues), and declining `VK_KHR_video_encode_h265` gives none. A plant (the
  extension gate removed) failed both cases. clang-cl: bootstrap_vulkan 16/16 and rhi_system 50/50, zero validation
  messages. ninja-msvc could not link anything (mimalloc LNK2005, section 0). Pushed back on the codec capability
  query (the video module owns it). Found the Declined dependency gap (section 0).
- 2026-11-27 (evening, later): the author staged the video encode queue work and approved the Declined fix. Fixed:
  `PlanDevice` widens `Declined` with `WithDeclinedDependents` (every supported extension whose dependency chain
  reaches a declined extension, through `ExtensionWrangler`; declined core-in-version extensions are skipped), and
  `PlanFeatures` skips a Wanted member whose struct's extension is declined. The video test now declines
  `VK_KHR_video_encode_queue` and checks that h265 goes with it and video_queue stays. clang-cl: bootstrap_vulkan
  16/16, rhi_system 50/50, bootstrap 59/59, zero validation messages. Plant (the widening skipped) caught. Left
  unstaged for its own commit.
- 2026-11-27 (evening): the author fixed the ninja-msvc mimalloc link in CMake. ninja-msvc: bootstrap_vulkan 16/16,
  rhi_system 50/50, bootstrap 59/59, foundation 290/290, zero validation messages.
