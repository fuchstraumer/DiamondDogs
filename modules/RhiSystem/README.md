# RhiSystem

RhiSystem is the Vulkan layer of DiamondDogs. It owns the instance, the device, the extension tables, command pools, fences, semaphores, shader objects, and `ShaderLibrary`.

## The start path: a device from its needs

`RhiSystem` starts in two steps, and enables only what it is asked for. The boot stages call these steps. The old
constructor, which enabled every feature that the device supported, was deleted when every executable moved to the
stages.

```cpp
rhi::RhiSystem system;
const rhi::RhiSystemResult instance = system.StartInstance(instanceInfo);
const rhi::RhiSystemResult device = system.StartDevice(deviceInfo);
```

Nothing throws. `RhiSystemResult` has a code, the need that failed, and the reason with the device name.

### The needs

`DeviceStartInfo` (`RhiSystemStart.hpp`) has four lists, the required limits and the present surface. Each need is
`Required` or `Wanted`.

| List | Names | Example |
|---|---|---|
| `Extensions` | device extension names | `VK_KHR_swapchain` |
| `Features` | API features, as `Struct.member` | `VkPhysicalDeviceVulkan13Features.synchronization2` |
| `Capabilities` | SPIR-V capability and extension names, Lodestone's vocabulary | `GroupNonUniformArithmetic` |
| `Declined` | Wanted needs of any kind to leave off, to test the fallback paths | `Int64`, `VK_EXT_memory_budget` |

`RequiredLimits` is the smallest compute and push constant limit set that every entry point can run at (bootstrap's
`DeviceRequirements::RequiredLimits`). `PresentSurface` is the window's `VkSurfaceKHR` as an integer, or 0 for a
headless device.

Features are the needs of spine code (sync2, timeline semaphores, dynamic rendering, shader objects). Capabilities
come from the shader bundles, through bootstrap's `GatherDeviceRequirements`.

### How StartDevice chooses

`PlanDevice` (`src/core/DevicePlanner`) runs once per physical device. It reads the device and creates nothing:

1. The device's API version must be at least the instance's.
2. With a `PresentSurface`, the first queue family with graphics (the family that `Device` uses) must present to it.
   Each limit must be at least `RequiredLimits`. A failure names the limit by its Vulkan name, or `present`.
3. A Wanted need in `Declined` is skipped. A Required need ignores `Declined`. A declined extension also declines
   every extension that depends on it, directly or through another extension, and every feature member of their
   structs. `StartDevice` resolves dependencies of the planned extensions through `ExtensionWrangler::ResolveDeviceExtensions`
   after the plan, so without this rule a wanted dependent would bring the declined extension back. A declined extension
   that is core in the active version declines nothing, because it is never enabled by name.
4. Each extension must be supported, or the device fails a Required need.
5. Each feature: the struct must be available (a version the device has, or a supported extension), and the member
   must be supported. A member of an extension struct also enables its extension.
6. Each capability: Lodestone's `VulkanCapabilityTable.hpp` lists its enables, and any one is enough. The planner
   tries them in this order: a Vulkan version, a feature of a core struct, a feature of an extension struct, an
   extension, a property. A property (a subgroup operation bit, for example) enables nothing; it only tests.
7. `storage-image-format:<name>` is a capability too. Lodestone records it for a storage image format that Vulkan does not
   guarantee (`storage-image-format:rg8unorm`). The planner reads the format properties of the device, and adds every
   supported format to the enabled set, asked for or not. The feature `shaderStorageImageExtendedFormats` only
   guarantees support, and enabling it changes nothing.

`StartDevice` takes the best-scored plan (discrete first, then device-local memory) that meets every Required need.
When none does, it names the first unmet need of the best-scored device.

**Promoted structs fold into the core struct.** `VkPhysicalDeviceTimelineSemaphoreFeatures.timelineSemaphore` is set
in `VkPhysicalDeviceVulkan12Features`, because device creation must not chain a promoted struct beside the
`VkPhysicalDeviceVulkanNNFeatures` that absorbed it. Callers can name either struct.

**The enabled chain starts zeroed.** `FeatureChain` (`src/core/FeatureChain`) holds one heap block per struct, so a
move keeps the pNext pointers valid. It sets and reads one member by its row in the generated table.

**Every supported feature of an enabled extension is on**, after the needs (`EnableSupportedFeatures`), except the
members that `IsExcludedFeature` lists: the robustness and protected-memory members (they cost performance),
`...CaptureReplay`, `deviceFaultDeviceLostOnMasked` (it turns a fault that the driver recovers from into a device loss), and members that need a feature of another struct that this pass does not turn on.
`primitiveFragmentShadingRateMeshShader` is one: it is valid only with `primitiveFragmentShadingRate`
(`VK_KHR_fragment_shading_rate`), so `VK_EXT_mesh_shader` alone made device creation fail validation (07033). A need
that names an excluded member still enables it. Add a member to the list when an extension's "all supported" set
breaks such a rule.

### Shader objects and unused stages

`ShaderProgram` binds null to the stages that a program does not use, because shader objects need every stage of the
device bound before a draw. A mesh program binds null to the vertex pipeline stages. A classic graphics program binds
null to the unused classic stages, and to the task and mesh stages when the device enabled `VK_EXT_mesh_shader`
(`MeshStagesEnabled`: the device returns `vkCmdDrawMeshTasksEXT` only then). Without the extension, those stage bits
must not appear in the bind. Before this, a classic draw on a device with mesh shaders failed validation (08689,
08690); LoomMeshTest's mixed scenario covers it.

A mesh program with no task stage creates its mesh shader with `VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT`. The task
stage is then bound to null, and a draw with a null task stage is valid only when the mesh shader has that flag
(08694). LoomMeshTest always has a task stage, so PlanetView's T0 terrain draw (mesh stage only) found this.

`ShaderProgram::CreateFromBinary` returns the error of a shader that the driver refuses, in Debug too. It does not assert,
because Loom calls it on its compile thread and reports the error as LM705 (`ContentGpuTest`, scenario 13).

### Shader binary cache

`ShaderBinaryCache` (`shaders/ShaderBinaryCache.hpp`) keeps shader object binaries (`vkGetShaderBinaryDataEXT`) on
disk. `ShaderProgram::CreateFromBinary` takes it as an explicit argument; `nullptr` means no cache.

- **Key:** one entry per program, because linked stages are made together. XXH3-128 of each stage's create info: the
  SPIR-V, the entry point, the stage, `nextStage`, the flags, the push constant ranges, the specialization info, the
  required subgroup size, and `ShaderBinaryOptions::LayoutBindings`. A layout handle cannot give back its bindings, so
  a caller with a cache must fill `LayoutBindings`.
- **File:** `<folder>/<key hex>`. A header (magic, format version, `shaderBinaryUUID`, `shaderBinaryVersion`, the
  driver version, vendor and device IDs, the key, the size, an XXH3-128 checksum), then each stage's blob. A store
  writes a temporary file and renames it over the entry.
- **Miss rule:** a missing file, any header mismatch, a wrong size, a bad checksum, or any result but `VK_SUCCESS`
  from the binary create (`VK_INCOMPATIBLE_SHADER_BINARY_EXT` included) is a miss. A miss makes the program from SPIR-V
  and writes a new entry. `Counts()` gives hits, misses, rejected entries and writes.
- **Threads:** one thread at a time uses a cache object. It has no lock. Two objects may share a folder.
- No eviction and no size cap.
- **Worth:** on the RTX 4080 the NVIDIA driver's own disk cache already makes a warm create fast, so the cache helps
  only when the driver cache is cold. A driver update changes `shaderBinaryUUID`, and then both caches miss.

### The supports function

`SupportsCapability` and `SupportsCapabilityFn` (the shape of `lodestone::manifest::CapabilitySupportFn`) answer from
the **enabled** set, never from the physical device (storage image formats are in the set when the device supports them). A variant filter that asked the physical device could choose a
variant that needs a capability the device was created without. On the RTX 4080, `Float64` is supported, and it
answers false unless a need asked for it. `Limits()` gives the compute and push constant limits for the same filter.

### The video encode queue

`Device` creates a video encode queue only when the device enables `VK_KHR_video_queue`, `VK_KHR_video_encode_queue`
and `VK_KHR_video_encode_h265`. A device creates no queue that no need asked for. The family is the first one with
`VK_QUEUE_VIDEO_ENCODE_BIT_KHR` whose `VkQueueFamilyVideoPropertiesKHR` reports
`VK_VIDEO_CODEC_OPERATION_ENCODE_H265_BIT_KHR`. `GetQueueFamilyIndices().VideoEncode`, `GetVideoEncodeQueueCount()`
and `GetVideoEncodeQueue(index)` expose it. On the RTX 4080 the family has 2 queues.

- **The needs:** the video module names the three extensions as `Wanted` device extensions, in its own
  `ModuleNeeds`. A device without them still boots.
- **"Not available":** `GetVideoEncodeQueueCount()` returns 0, and the family index is `k_QueueFamilyIgnored`. The
  consumer then takes its CPU path.
- **To test the fallback:** decline `VK_KHR_video_encode_queue` or `VK_KHR_video_encode_h265`. Declining the queue
  extension also leaves off the codec extension, which depends on it.
- **Codec capabilities** (`vkGetPhysicalDeviceVideoCapabilitiesKHR` with `VkVideoEncodeCapabilitiesKHR` and
  `VkVideoEncodeH265CapabilitiesKHR`) are the video module's query. They need the module's own profile chain, and they
  are properties of the physical device (`GetPhysicalDevice()`), not features that the device enables, so the "ask the
  enabled set" rule does not apply. Load the function with `vkGetInstanceProcAddr`.
- `ResourceContext` does not put this family in its concurrent sharing list. That is RhiResources' part.

### The generated feature table

`GenerateExtensionAndFeatureHeaders.py` also writes `GeneratedFeatureTable.hpp`: every `VkBool32` member of every
feature struct, and every `VkBool32` or flags member of every property struct, with the sType, the struct size and the
member offset (`offsetof`). It also writes the struct aliases (the `...KHR` names) and the flag bits of the flags
members. Only the structs that `vulkan_core.h` defines go in, without the `VK_ENABLE_BETA_EXTENSIONS` blocks, so the
table always compiles against the SDK headers. Lodestone's capability table can be newer than our headers; a name it
uses that our headers lack counts as unsupported.

## The debug callback

`DebugUtilsMessengerCallback` (`src/core/RhiSystem.cpp`) prints every message from the debug messenger. Errors and
warnings go to stderr, info to stdout. A validation message has a `VUID:<number>:VUID_NAME:<name>` line, the message,
any queue and command buffer labels, and the objects involved.

Loader messages are different. The Vulkan loader sends them as GENERAL messages named "Loader Message": for example
"Failed to open JSON file ... EOSOverlayVkLayer" (a stale Epic overlay layer) and "Layer VK_LAYER_OBS_HOOK forced
disabled ..." (the `VK_LOADER_LAYERS_DISABLE` filter at work). They are not validation. The callback prints each as
one line, `[vulkan loader] <message>`, on stdout, with no VUID line and no object block. Before 2026-12-14 they had
the full validation layout, and agents took them for validation errors.

A check for validation messages searches for `Validation Error` and `VUID_NAME`; `[vulkan loader]` lines never match.

## GPU-assisted validation

Set `VK_LAYER_GPUAV_ENABLE=1` in the environment before a program starts. The validation layer then adds checks to every shader, and
reports an access through a device address that is outside every buffer: the address range, the nearest buffer, the invocation and
the SPIR-V instruction. It is off by default, because it is slow. It needs no code, and it works for pipelines and for shader objects. Our
own layer setting (`validate_sync`) stays on. `GpuValidationTest` in `resource_context_tests` proves each of these.

- The layer prints two notices at each start, `VALIDATION-SETTINGS` and `WARNING-Setting-Limit-Adjusted`. They are not errors.
- **It does not check a shader that comes from a `ShaderBinaryCache`**, and says so in a `WARNING-GPU-Assisted-Validation`. Run without a
  cache.
- Two tests that hold the transfer queue hang with it on: `ResourceContextTest.EarlierTransfersAreNotHeldByAWaitingOne` and
  `StagingRingTest.ARangeIsNotReusedBeforeItsTransferFinishes`. The cause is not known.

## Device fault reports

After a device loss, `ReportDeviceLoss(result, where)` (`RhiAssert.hpp`) prints what the driver knows: the kind of fault, the GPU
address, and the resources at that address.

```text
[device fault] Device lost: vkWaitForFences in Fence::Wait
  Fault (group 0): MemoryAddress | InstructionAddress
  Instruction address: 0x20000b970 to 0x20000b97f (instruction pointer at the fault)
  Instruction address: 0x20000b970 to 0x20000b970 (instruction pointer at the fault)
  Fault (group 0): DeviceLost | MemoryAddress
  Fault address: 0xc200000 to 0xc200fff (invalid write)
    VK_OBJECT_TYPE_BUFFER 'FreedOnPurpose_ThreadID:19460' (handle 0x2423b9700d0), 0xc200000 to 0x101fffff, 67108864 bytes, FREED
    VK_OBJECT_TYPE_DEVICE_MEMORY 'unnamed' (handle 0x2423b980250), 0xc200000 to 0x101fffff, 67108864 bytes, FREED
```

This is a real fault on the RTX 4080: a compute shader wrote through the address of a freed buffer. To make one again, run
`resource_context_tests` with `--gtest_also_run_disabled_tests --gtest_filter=*ARealFault*`. It can disturb other programs on the GPU.

- **Call it on the result of each submit and wait.** It does nothing for any other result, and it works in every configuration.
  `QueueSubmit`, `QueueWaitIdle`, `Fence::Wait`, `TimelineSemaphore::GetValue`, RhiResources and Loom's timeline wait call it.
  `RhiAssert` calls it too, in debug builds.
- **It prints once per device.** The transfer thread is often the first to see the loss. A second thread waits until the text is
  out, so that it does not end the process halfway through. With two live devices, only the newer one reports.
- **The extensions are Wanted needs:** `VK_KHR_device_fault`, or `VK_EXT_device_fault` when a driver has only the older one. A device
  with neither prints nothing.
- **The resource lines need a validation run.** `DeviceStage` asks for `VK_EXT_device_address_binding_report` only with validation,
  because the driver then calls back for each bind. `DeviceAddressLog` keeps the last 32768 events (about 3.5 MB) with no lock.
  It says so when it dropped older ones.
- **Name an object before its memory bind.** The validation layer wraps handles, so the driver's handle is not the one that our
  code has, and only the driver can give the name. It attaches the name that the object has at the bind, and again at the
  unbind. `ResourceContext` names buffers and images in time. A live memory heap shows as `unnamed`.
- `Device::DescribeDeviceAddress(address)` answers the same question with no fault, for a debugger or a tool.

## Shader executable statistics

`rhi::CaptureComputeStatistics` asks the driver for compile statistics of a compute shader. The declaration is in `shaders/ExecutableStatistics.hpp`.

### What the function does

1. It takes the same `ShaderBinaryOptions` that the shader object path uses.
2. It compiles them again as a temporary compute pipeline, with `VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR`.
3. It queries `VK_KHR_pipeline_executable_properties` for each executable of the pipeline.
4. It destroys the pipeline, the pipeline layout, and the shader module.

The result is a vector of `ShaderExecutable`. Each one has a name, the stages, the subgroup size, and a list of `ExecutableStatistic`. The variant index of a statistic value is the format that the driver reported.

### Why a second compile

The extension queries a `VkPipeline` only. Our shaders are shader objects (`VkShaderEXT`), and a shader object has no statistics query. So the function compiles a pipeline from the same inputs, and reads the statistics from that.

### Caveat

The numbers describe the pipeline compile. They do not describe the shader object that we bind. The inputs are the same, so for compute the numbers should be close. Nobody has proven that they are identical. A driver can compile a shader object with a different path.

### Compute only

Graphics is not supported. A graphics pipeline needs vertex input, rasterization, blend, and render target formats. The shader object path sets these as dynamic state at draw time, so the probe would have to guess them. Linked pipeline stages also compile differently from separate shader objects.

### What the RTX 4080 reports

The driver returns one executable per compute pipeline, named `CS`, with subgroup size 32. It reports five statistics, all in `UINT64` format:

- `Register Count`
- `Binary Size`
- `Stack Size`
- `Local Memory Size`
- `Shared Memory Size`

`Local Memory Size` has bit 36 set in every value. The low 32 bits are the byte count. The function reports the raw value. A consumer that masks the value must say so.

The statistic names are specific to each vendor. Do not match names on other vendors without a check.

### Requirement

The device must enable `VK_KHR_pipeline_executable_properties`. If it does not, the function returns `ExtensionNotEnabled`.

## GPU timers

`GpuTimers` (`profiling/GpuTimers.hpp`) records GPU timestamp scopes in Debug and RelWithDebInfo
(`RHI_GPU_TIMERS_ENABLED=1`). In Release and MinSizeRel, the same classes compile to empty inline no-ops so call sites
need no `#if` guards.

- **Queues and blocks:** create one `GpuTimers` per submitting queue (graphics, async compute, transfer). Timestamps
  are comparable only within one queue. A `GpuTimerBlock` covers one command buffer and takes a submission value that
  rises in submission order (a frame number or timeline semaphore value). A `ScopedGpuTimer` records one nested
  begin/end pair inside it.
- **Collection:** call `Collect(completed_before)` once every submission below `completed_before` has passed its fence
  or timeline value. `Collect` reads with `VK_QUERY_RESULT_WITH_AVAILABILITY_BIT` and never waits. Query pools reset on
  the host so transfer queues can use them too.
- **Threading (lock-free):**
  - Any number of threads can record concurrently, each with its own `GpuTimerBlock`. Blocks are claimed with an atomic
    compare-exchange and released with a release store.
  - `Collect`, `Latest`, `TakeCompleted`, `Find`, and `Name` run on one thread at a time (coalesce step), and may run
    while other threads record.
  - `TakeBusyNanoseconds`, `DroppedBlocks`, `LostBlocks`, `Active`, and `InactiveReason` are safe from any thread.
- **Results:** `GpuTiming` and `GpuTimingBlock` are in `profiling/GpuTiming.hpp` with no Vulkan type, because Loom's
  WebGPU backend returns them too.

Two calls avoid allocations in steady frame loops:

- `ScopedGpuTimer(block, hash, name)`: `hash` must equal `HashGpuTimerName(name)`. Hash each name once, not each frame.
  Loom hashes its pass names at Realize.
- `TakeCompleted(out)`: fills a vector that the caller keeps. It swaps storage with `out`'s blocks, so their `Timings`
  vectors keep their capacity. `TakeCompleted()` by value allocates each call.

`Latest()` returns a copy, so it allocates. `Find` does not.
