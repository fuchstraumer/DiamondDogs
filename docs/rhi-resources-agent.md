# RhiResources agent: handbook

This file brings the RhiResources agent back up to speed after a compaction or a new session. It holds what the code and
git cannot tell you quickly: ownership, invariants, decisions with their reasons, traps, and the next work.

Keep it that way. Do not add a progress log: git has the history, and the module README explains how the code works. When a
fact stops being true, delete it. The long version with every past round and its measurements is in git
(`git show 310806f1:docs/rhi-resources-agent.md`). Older documents that name "section 9", "10" or "11" mean that version.

## 1. Start of a session

1. Run `Get-Date`. Read `CLAUDE.md`, `.github/copilot-instructions.md`, `docs/working-relationship.md`, then this file.
2. Read `modules/RhiResources/README.md`. It is the reference for behaviour, and it is current.
3. Run `git status` and `git log`. The author stages and commits herself, sometimes during a run. Never touch the index.

## 2. Role and rules

- **This agent owns RhiResources in full** (the author, 2026-12-23): the transfer system, streaming, buffer device address and
  bindless too. Fix problems in it without asking first, and report them. Other agents bring requests here. Push back when a
  request does not fit the design.
- RhiSystem has no owner. Fix what you find there, test it, and update its README.
- Write the code yourself. Use no builder subagents unless she asks (2026-12-15).
- Build and test `ninja-clang-cl` only. She builds `ninja-msvc` herself before a milestone.
- Do not test on the AMD GPU (the author, 2026-12-24). It is the integrated GPU of her CPU, with an old 1.3 driver. Decline
  extensions on the RTX 4080 to run the fallback paths.
- Ask before you add a lock. She accepts the blocking push of the MWSR queue, and Treiber stacks.
- She built this module and wants to understand every part of it. Explain from first principles, with the real names and
  values from the code.
- WebGPU: the port agent (see `docs/rhi-agent.md`) wrote the backend. Keep the shared API the same on both backends.

## 3. Current state (2027-01-01)

- Memory priority, device fault reports and the 32-byte coroutine frames are committed.
- Device addresses are committed (841a7487): every storage buffer has one, a multiple of 32, `GpuStage` turns them on, and
  `ResourceContext::DeviceAddressesEnabled` returns the state. `AddressBenchmark` is in the same commit.
- The real fault tests (`*ARealFault*` in `test_device_address.cpp`) are disabled by default. They cost a short lag of the mouse
  pointer. Tell her before you run them: she may have other work on the GPU.
- Callers of `ReferenceResource`: OceanGraph, the content compiler's `GpuBatch`, `ImGuiLoomRenderer`. Loom's `Supply` still
  takes a future. A handle overload was proposed on 2026-11-28, and she has not answered.

## 4. Next work: extensions for streaming, BDA and bindless

| Extension | RTX 4080 | Use |
|---|---|---|
| `VK_EXT_memory_priority`, `VK_EXT_pageable_device_local_memory` | yes | Streaming: the driver pages out the least important memory first |
| `VK_EXT_device_address_binding_report`, `VK_KHR_device_fault`, `VK_EXT_device_fault` | yes | BDA: trace a bad GPU pointer to a resource |
| `VK_EXT_host_image_copy` | yes | Streaming: the CPU writes images with no staging. `identicalMemoryTypeRequirements` is false |
| `VK_EXT_memory_decompression` | yes (GDeflate 1.0) | Streaming, only after cooked content is compressed |
| `VK_EXT_descriptor_heap`, `VK_KHR_shader_untyped_pointers` | yes | Bindless: 32 MiB resource heap, 32-byte image descriptors, 128 KiB sampler heap |
| Descriptor indexing, `VK_EXT_mutable_descriptor_type` | yes | Bindless fallback. Lodestone cooks `spirv-modern-mutable` and `spirv-modern-typed` for it |
| `VK_KHR_device_address_commands` | yes | BDA: commands that take addresses. Later |

**The author's goal (2026-12-24): BDA codebase-wide, as the desktop default, soon.** Today almost everything uses bound resources,
because Loom makes descriptor sets invisible, and their cost does not show in CPU captures (compute work, no dense material
loops). So the reason is not a measured CPU cost. Do not sell the work with one.

Order (each step waits for her go):

1. **Memory priority and fault reporting.** Done 2026-12-24 (section 3). No caller sets a priority yet: render targets and
   simulation state are the candidates for `High`, and streamed tiles for `Low`.
2. **BDA through Loom, then as the desktop default. In progress.** The work is split by owner (the author, 2026-12-24):
   - **This agent:** addresses in RhiResources (done), the benchmark (done), the address alignment (done), a switch for GPU-assisted
     validation (the SDK layer has `gpuav_buffer_address_oob`, and `Instance` sets no gpuav option), and the contract between the parts.
   - **Lodestone agent:** row D4, done 2026-12-24 (`Lodestone/docs/bda-plan.md`, `USAGE.md` 1.7 and 1.8). Aliases `ReadBuffer<T>` and
     `ReadWriteBuffer<T>`, `BindingGroup<T>`, and the use of each pointer per entry point.
   - **Loom agent:** built from `docs/agent-briefs/loom-device-addresses.md` up to its step 4 (its report, 2026-12-24). Not committed at the
     time of writing: the author reviews it. The brief's section 9 has her three decisions.
   - **PlanetGen agents:** no brief is written yet.

   Facts, all proven with cooks:
   - The modern profiles change only shims. A plain `StructuredBuffer` or `Texture2D` stays bound, so pointers do not need step 3.
   - Pointers at module scope with `uniform` land in one uniform block, `globalParams`. On modern profiles a `BindingGroup<T>` is a uniform
     block of its own. The push constants, and so `Params`, do not change. Find a block from the (group, binding) of its pointers, and
     compare its `Members()` with every stored value of the module.
   - The generated `Bindings` list has no pointers when only a modern profile is cooked. With `spirv` in the same cook it has them, and
     also the containers, which have no key in Loom.
   - Fields of a block have dotted names now (`gHash.Source`). Loom's fix is part of the work above.
   - A bare global shim with no `uniform` fails on the modern profile. `QuadtreeBindings.slang` has one.
   - Never write a `ref` accessor in Slang. In Slang 2026.23 (our pinned version), one with `[ForceInline]` lost its write, and
     every check passed. Upstream has fixed that form, but the plain form still gives invalid SPIR-V (shader-slang/slang#9636), and
     upstream means to reject `ref` accessors in user code.
   - Seven PlanetGen passes have more than 16 buffers, so addresses do not fit in 128 bytes of push constants.
   - `robustBufferAccess` is already off for bound buffers, so BDA does not lose it.

   **Alignment (done 2026-12-24).** Slang marked every pointer access with the scalar alignment, so `float4` got 4, and loads from cache were
   up to 3.9 times slower. Lodestone now carries a local, uncommitted patch in its Slang submodule (its README, "Local Slang patches"), and a
   test there fails without it. There is no alignment stage, and no manifest field for the base alignment.
   - With the patch an access has the std430 alignment of its type: `float4` 16, `double4` 32 (I cooked it). So the contract is 32, not 16.
     The 4080 reports 16, so the normal suite proves that our code does the work.
   - After the patch, `VectorPointerCS` costs 1.02 of a bound load at 64 KiB (it was 3.92).

   **Next, in order:**
   1. The switch for GPU-assisted validation: done, with two open items (section 4.1).
   2. Bindless: the next round (the author, 2027-01-01). Section 4.3.
   3. The brief for the PlanetGen agents to move to addresses. Bring it to her first. It waits for the open `LoomComputeTest` item of 4.1.

3. **Bindless,** with step 2 or when a pass needs more than `BindArray`: one slot table, two backends, descriptor indexing first. A slot goes
   back to the free list when its resource retires. `descriptor_heap` comes second, and probably needs a new Lodestone
   profile (a request row, no Lodestone source edits).
4. **Streaming:** a layer above `ResourceContext`, probably driven by PlanetView's terrain tiles. Transfers, retirement and
   budgets are ready. The policy is missing: what to load, what to evict, how much per frame.
5. **Measure `host_image_copy`** against the staging ring before any adoption. Skip decompression and sparse images for now.

WebGPU: the pinned Dawn headers have no bindless feature and no buffer pointers. Use texture arrays and indices into storage
buffers there. `docs/rhi-resources-design.md` (2026-10-20) predates retirement, tickets and Loom: refresh it before you build
steps 2 to 4 from it.

### 4.1 GPU-assisted validation (done 2027-01-01, two open items)

`VK_LAYER_GPUAV_ENABLE=1` turns it on, beside our own layer settings. No API was needed. The RhiSystem README has the use, and
`GpuValidationTest` is the proof: a write past the end of a placed buffer, in an empty heap of our own, so it cannot fault.
- The layer also takes the prefixes `VK_VALIDATION_` and `VK_KHRONOS_VALIDATION_`, and a `vk_layer_settings.txt` through
  `VK_LAYER_SETTINGS_PATH`. Any other layer setting takes the same form. Loom's handbook still says that the variable is ignored: wrong.
- `VK_LAYER_GPUAV_DEBUG_PRINT_INSTRUMENTATION_INFO=1` prints the number of checks per shader.
- **Open: `LoomComputeTest` gets wrong words with it on, on every run,** bound and with addresses. `Total` after frame 0 matches
  hash(hash(x ^ 3) ^ 2), and it must be hash(hash(x ^ 1) ^ 2): `HashA` read what `FirstB` writes, or `FirstA` got the seed of `FirstB`. Only
  `gpuav_shader_instrumentation=0` clears it. The barrier plan looks right when read. `syncval_shader_accesses_heuristic` is clean
  there, and it proves nothing on shader objects. Settle this before PlanetGen depends on the switch.
- **Open: two tests hang with it on** (the RhiSystem README names them). Cause not known.
- The switch changes nothing in `AddressBenchmark`: no layer message, same run time. Not done: the cost on a real workload.

### 4.2 Map batches (done 2027-01-01)

`MapBuffers`, `UnmapBuffers`, `WaitAll`, and coherent memory for every mappable buffer. The author asked for it: agents mapped arrays of
buffers one at a time. The README ("Maps and readbacks") has the rule: persistent maps for buffers that are used again, a batch for the rest.
- **A mapped readback must be cached memory.** `PersistentlyMapped` with `GPUToCPU` asked for write-combined memory until 2027-01-01: a 64 MiB
  read took 260 ms, and 3 ms from cached memory. `ToVmaAllocationFlags` now checks the domain first, with a test.
- **Coherent costs nothing on desktop.** NVIDIA and AMD here expose no host-visible type that is not coherent. Native mobile is not
  a target (the author, 2027-01-01): WebGPU covers it, so do not build a path for cached memory that is not coherent.
- The desktop GPU is an RTX 5080 now (driver 621.47). Results in this file that name a 4080 are older.
The PlanetGen agent converts its own callers (the author has the prompt): tectonics first, then erosion, then climate. Do not edit them here.

### 4.3 Bindless: the design round (next, no code yet)

The author wants a design first, then the code, in one round. She enjoys design: bring forks with a recommendation and the reason.

**Who waits for whom** (checked 2027-01-01):
- Lodestone is ready. `spirv-modern-mutable` (samplers at binding 0, combined at 1, the rest at 2) and `spirv-modern-typed` (one binding for each
  descriptor type) put the heap in set 3, always reserved. A handle is a `uint2` in a uniform block. Read its `USAGE.md` (the profiles)
  and `FORMAT.md` (versions 18 and 19).
- Loom waits for this module. Bind accepts handles as stored values, and Realize refuses them (`PlacementNotBound`, `LoomGraph.hpp`).
  `BindArray` is its bound form of a texture array, with optional uses and a filler.
- WebGPU has no bindless in the pinned Dawn headers. Those shaders stay on texture arrays.

**Questions, with my first leaning:**
1. Slot reuse: free the slot when the resource is freed, which already waits for the GPU (retirement).
2. Who allocates: the worker, when it creates a view or a sampler. The slot comes back with the resource, so no lock.
3. An empty or stale slot: an obvious "missing" texture, and not undefined reads. Does a freed slot get it at once?
4. Barriers: Loom cannot see which textures a shader indexes. A pass must declare the set that it may read, as `BindArray` does.
5. The mechanism: descriptor indexing with update-after-bind first, `VK_EXT_descriptor_heap` later behind the same slot numbers.
6. Also open: mutable or typed profile as the default, the table size, one slot or more for an image that is both sampled and storage, and how a
   view that Loom makes gets its slot.

The first real user is probably terrain tile streaming, so design the slot rules with eviction in mind. GPU-assisted validation checks descriptor
indices too, so the tests can use it as `GpuValidationTest` does.

## 5. Invariants

Break one of these and something fails far from the change.

- **The worker thread alone** touches the EnTT registry and the context's VMA allocator. **The transfer thread alone** touches
  the transfer allocator, the ring, the batches and the transfer queue. Both allocators are externally synchronized.
- **The context is stateless about usage.** The caller states the usage before and after. No usage or layout tracking comes
  back, ever (the author, 2026-11-21): it is against the event design, and tracking code spreads and makes obscure bugs.
- **A ticket is a snapshot of one monotonic counter.** The worker issues it at enqueue, one per transfer. Every check is
  `completed >= ticket`. A failed top ticket must still be signaled (the empty submit), or its waiters hang.
- **A destroy frees nothing** until its last ticket, each registered consumer timeline and its `after` wait have passed.
  Every resolve function refuses a `Retiring` entity.
- **Futures** are move-only slots in the `FutureTable`. The owner and the producer hand off through one atomic word. Every future
  must die before its context. A full table returns a failed future at once.
- **Progress messages between the threads use `try_push`.** The transfer thread must never block on the worker's queue.
- **The wake value of the transfer thread is a store-load handshake,** with a seq_cst fence on each side. A value is signaled
  once, and the thread waits for a taken value to land before it uses a higher one.
- **Views:** a flat, one-level tree (`ViewOf`, `ViewCount`). To destroy an image retires its views. A view that waits on its own
  `after` value holds the image back (`viewsStillWaitOnTimelines`), so `retireReady` repeats until it frees nothing.
- **Heaps:** `PlacementCount` drops when a placed resource is freed, not at its destroy call. A heap goes last.
- **Every resource uses concurrent sharing.** The video encode family joins only for video resources.
- **Callers own two rules that nothing can check:** wait only on a signal that is already submitted (four held batches block
  the transfer thread, and shutdown hangs), and copies inside a frame belong to the render graph.
- **Name a buffer or an image between its create and its memory bind.** Only then can a device fault report name a live resource:
  the validation layer wraps handles, so the driver has to supply the name. The VMA creates use `DONT_BIND` for this.
- **Every VMA allocation states a priority, and Normal is 0.5.** A 0 means "page this out first" for a dedicated allocation or a heap.
- Every message resolves its `GraphicsResource` through a resolve function, which compares the entity version and the
  Vulkan handle.

## 6. Code map

| Path (`modules/RhiResources/`) | Holds |
|---|---|
| `include/ResourceContext.hpp` | The public calls, the create info, counters, budgets |
| `include/ResourceFuture.hpp` | The future types, `ResourceError`, `GpuWait`, `TransferWait` |
| `include/ResourceTypes.hpp`, `RhiResourceFlags.hpp` | Create infos, `GraphicsResource`, descriptions, transfer set types, usage bits. The `rhi_resource_types` target, with no RHI |
| `include/ResourceBarriers.hpp`, `src/ResourceBarriers.cpp` | Usage bits to stages, accesses and layouts. The `rhi_resource_barriers` target, with no RHI |
| `include/ResourcePlacement.hpp`, `ResourceContextVideo.hpp` | Vulkan-only calls: heaps and placed resources, video resources |
| `src/ResourceContext.cpp` | The calling thread's side: allocate a slot, build the message, push it |
| `src/ResourceMessageTypesInternal.hpp` | Every message, and `DebugName` (one 64-byte line) |
| `src/FutureTable.hpp/.cpp` | The slot table, `Wait`, the retirement check request |
| `src/vulkan/ResourceContextImpl.hpp/.cpp` | The worker: `processMessage` per message, create paths (begin, create, finish), `retireReady`, `enqueueTransfer` |
| `src/TransferSystem.hpp/.cpp` | The transfer thread: 4 `TransferBatch`es, `submitBatch`, `pollCompletion`, `waitForBatchOrMessage`, `pushAndWake`, the ring |
| `src/UploadBuffer.*` | The dedicated staging buffer for an upload larger than the ring |
| `src/VulkanConversions.*` | Our create infos to Vulkan and VMA values |
| `src/ImageViewChecks.*` | The view rules that both backends share |
| `src/webgpu/` | The WebGPU backend: one thread, uploads metered per `Tick` |
| `src/ManifestDescriptors.cpp` | Descriptor writes from a cooked manifest. Loom has its own path (section 8) |

Tests: `tests/unit_tests/resource_context`, one file per topic. `test_device_address.cpp` and `test_video_resources.cpp` start their
own device or context. `ComputeManifestTest`, `ContentGpuTest` and the Loom GPU tests are the integration proof.

## 7. Decisions and their reasons

- **The context queue has 64 slots, and a push may block when it is full** (the Ithare design). Counters show it.
- **The 64 MiB staging ring stays, with a dedicated buffer above it.** For a large upload the memcpy costs far more than the
  VMA create. Build no chunking before a profile shows a real problem.
- **The worker does not sleep on the GPU.** Measured on Windows: `vkWaitSemaphores` with any timeout from 50 µs to 1 ms returns
  after 1 to 2 ms. A create and its `Wait` take about 8 µs. So a waiting thread asks for a retirement check instead.
- **Backends:** split only what they cannot share. A call with no meaning on WebGPU is a no-op there. Vulkan-only features go in
  their own header.
- **Validators that run per call compile out of release builds.** Checks of caller input on the worker stay.
- **WebGPU uploads have two limits,** a byte budget and a caller-given time slice, because two independent controls are more
  robust across hardware. Vulkan ignores both.
- **No second transfer queue.** Drivers often multiplex one hardware queue.
- **Exclusive sharing gains nothing on NVIDIA** (measured on 8K targets; its driver ignores the mode). AMD and Intel may gain on
  render targets. Do not build it without such a GPU to measure on.
- **Sync validation of shader accesses stays off in `Instance`:** too finicky, and it does not work with shader objects. Only
  `BarrierGpuTest` turns it on, for its own device.
- **Barrier vocabulary:** the full set, stage first and kind last (`ComputeShaderSRV`). Video has encode usages only.

## 8. Known limits and open items

- Transfer queue fallback: a device with one queue shares it with the application (`todo-ship`,
  `TransferSystem.cpp`).
- Buffer-image copies of a depth-stencil image copy depth only. No stencil path and no plane copy of a multi-planar image exist.
- `minImageTransferGranularity` is not checked. It matters only on a coarse transfer queue.
- After a device loss with a batch in flight, the transfer thread's waits return at once, so its loop can spin until shutdown. Read
  in the code, not tested.
- Images with `MUTABLE_FORMAT` have no `VkImageFormatListCreateInfo`. AMD turns off DCC without one. Small to add.
- `viewsOf` scans every view entity and allocates. Fine for rare destroys.
- `ManifestDescriptors.cpp` ignores the descriptor set, falls back from `Name` to `ScopeName` alone, and handles five binding
  kinds. Current callers cook one set with plain `spirv`. Do not extend it: Loom's binding replaces it.
- `tests/integration_tests/ResourceContextTest` is out of the build and uses an API that no longer exists.
- Deferred until a profile asks for them: create sets, memory tags per owner. Recommended against: sparse residency.

## 9. Tools and traps

- Build: `cmd /c docs\agent-scripts\rhi-build.cmd ninja-clang-cl Debug resource_context_tests`. Run it through PowerShell, one
  build in a tree at a time, and never stop a build.
- Two known failures that are not this module's: `CommandBufferTest.SmallBarrierBatchesAllocateNothing` fails in Release (clang
  removes the probe's `new`), and OceanFftTest is broken (the author will remove it).
- Do not run two `VideoEncodeTest` processes at once: both failed that way, and each passes alone.
- `VK_LAYER_LUNARG_api_dump` (set `VK_INSTANCE_LAYERS`) shows what VMA really passes to the driver.
- `docs/agent-scripts/rhi-run-tests.ps1 -Preset ninja-clang-cl` runs `resource_context_tests` and seven GPU tests, and prints
  the exit code and the validation count. `rhi-run-unit-tests.ps1` runs the other suites.
- **A planted fault can fault the GPU.** A test that dispatches to an address must `ASSERT` that it is not 0. A plant that removed the
  addresses caused a real fault on 2026-12-24.
- **Prove that each new test can fail:** plant the fault, see the failure, restore. Then search for `PLANTED`: it must be 0. She
  once staged a file with a plant in it, so compare the index with the tree (`git status` shows `MM`) and tell her.
- A test that passes alone and fails on a busy machine is probably `ExponentialBackoffSleeper` (it checks sleep times).
- Two contexts on one device submit to one transfer queue from two threads. Destroy the first one before you make the second.
- `Start-Process -PassThru` loses the exit code unless the script reads `$proc.Handle` before the process ends.
- For an access violation with no message, add a temporary `AddVectoredExceptionHandler` that prints
  `std::stacktrace::current()`. No cdb is installed.
- Use the Write tool for a Python script, then run it. Long heredocs with escapes fail here. Keep the line endings of a file
  that you patch.
