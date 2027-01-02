# Loom

Loom is the render graph for DiamondDogs (namespace `loom`, core target `loom`). Modules declare resources and passes through a builder, `Compile()` turns those declarations into a validated, ordered graph without touching a GPU, and a backend (`loom_vulkan` or `loom_webgpu`) realizes and runs it.

This README is a map of the codebase.

## Keys

Everything in a graph is identified by a typed key (`include/LoomKeys.hpp`): `ResourceKey<Buffer | Image | Sampler>`, `PassKey`, `SequenceKey`, `AnchorKey`, `FrameTargetKey`, `PathListKey`, `PathKey`, and `ParamsKey<T>`.

- Keys use the `Module.Name` format and are identified by hash; the string is kept for diagnostics.
- Literal keys are `consteval`, so malformed names fail to compile.
- Runtime keys (for data-driven graphs) are created with `FromName(graph, name)`. A name that is not `Module.Name` fails Freeze with LM125, which names the key. The graph stores each runtime string once in a stable `KeyNames` deque (`src/Records.hpp`) shared across the builder, `CompiledGraph`, and `Graph`.
- A declared buffer or image that no pass uses and that has no `CpuAccess` gets no object: Realize skips it
  (`CompiledData::UnusedRows`), because an object with no usage is invalid on Vulkan and WebGPU. So a graph may declare
  a resource that only some configurations use.

## Compile Pipeline

```
 GraphBuilder ──Record()──▶ GraphRecord
                               │
                         ┌─────▼─────┐
                         │  Freeze   │  names -> indices, basic validation (no shaders)
                         └─────┬─────┘
                          FrozenGraph
                               │        ◀── rhi::ShaderBundle, device capabilities & limits
                         ┌─────▼─────┐
                         │  Resolve  │  select one shader variant & entry points per pass
                         └─────┬─────┘
                          ResolvedGraph
                               │
                         ┌─────▼─────┐
                         │   Bind    │  map Bind("name", key) to shader slots & accesses
                         └─────┬─────┘
                          BoundGraph ──Accesses──┐
                         ┌─────▼─────┐           │
                         │   Size    │           │  buffer sizes, image extents/formats/usage
                         └─────┬─────┘           │
                          SizedGraph             │
                         ┌─────▼─────┐           │
                         │   Order   │◀──────────┘  edges, Kahn levels, hazards, dead writes
                         └─────┬─────┘
                          OrderedGraph
                               │
                         ┌─────▼─────┐  ◀── LayoutLimits (device limits)
                         │  Layout   │  workgroup counts, attachments, feedback, pipelines
                         └─────┬─────┘
                          LaidOutGraph
                               │
                         CompiledGraph  Compile() chains all six stages; owns all data
═══════════════════════════════╪══════════ loom (no RHI) above, backend below ═══════════
                         ┌─────▼─────┐  ◀── ResourceContext, rhi::Device, frame slot count
                         │  Realize  │  create resources, layouts, shader objects, sets
                         └─────┬─────┘
                             Graph
                         ┌─────▼─────┐  ◀── Set<T>, Supply, Enable, Trigger
                         │   Tick    │  poll -> DecideRuns -> PlanBarriers -> record -> submit
                         └───────────┘
```

Each stage is a free function taking the previous stage's output and a `DiagnosticSink`. Stages report all errors they find rather than stopping at the first, and return empty on error. `Compile()` (`include/Compile.hpp`, `src/compile/`) runs all six stages in order (preceded by `ChoosePaths` if path lists are present) and stops after the first failing stage.

**File layout:** Each `.cpp` has a matching `.hpp` beside it. Stage output structs live in their own headers (`SizedGraph.hpp` vs `Size.hpp`). `*Context.hpp` files hold internal stage state.

| Stage | Entry point | What it does | Code |
|---|---|---|---|
| Freeze | `Freeze(record, sink)` | Resolves keys to table indices, checks duplicate/missing declarations, ranges, and shader-free bind rules (`BindPrevious` requires history). | `src/freeze/` |
| Resolve | `Resolve(frozen, inputs, sink)` | Opens shader modules from the device-free `rhi::ShaderBundle`, merges pass/graph pins, filters by enabled device capabilities/limits, and picks one variant per pass. | `src/resolve/` |
| Bind | `Bind(frozen, resolved, sink)` | Merges stage layouts, maps `Bind` calls to descriptor/handle/pointer slots, validates access narrowing and `Params` size, and auto-binds `g_LoomFrame`. | `src/bind/` |
| Size | `Size(frozen, bound, sink)` | Computes buffer byte sizes, image extents/layers/dimensions, validates formats, and unions GPU usage flags. | `src/size/` |
| Order | `Order(frozen, accesses, sink)` | Builds ordering edges (anchors, sequences, single-writer data flow, `FrameStart`), sorts into Kahn levels, and checks cycles, hazards, reads-before-write, and dead writes. | `src/order/` |
| Layout | `Layout(frozen, resolved, bound, sized, limits, sink)` | Computes dispatch group counts, validates fragment outputs, vertex inputs, feedback loops, and device limits, and deduplicates `PipelineDescription`s. | `src/layout/` |

A few non-obvious compile rules:

- **Pin modes (Resolve):** Pass pins are `Required` (can enable gated axes). Graph pins and defaults are `WhenActive` (only apply when the axis is active).
- **Built-in frame constants (Bind):** A shader importing `LoomFrame` (`shaders/LoomFrame.slang`) declares a `g_LoomFrame` uniform block that Loom binds automatically (`include/LoomFrame.hpp`), leaving the pass's `Params` free for caller data.
- **Level-major execution (Order):** Passes are grouped by Kahn level (longest dependency path) and ordered by declaration order within a level. Passes in the same level have no hazards between them, so barriers are only needed at level boundaries.
- **Three read modes (Order):**
  - `Bind`: reads this frame's write (adds a data-flow edge from writer to reader).
  - `BindPrevious`: reads last frame's copy from a history ring (no edge, separate memory).
  - `BindFrameStart`: reads the resource's contents at the start of the frame before any writer runs (adds an edge from reader to writers; useful for in-place updates).
- **Vertex pulling (Layout):** Loom does not have a vertex input layout API; draws pull vertices from buffers using `SV_VertexID`.
- **Diagnostics:** Error codes live in `include/LoomError.hpp` (hundreds digit = stage) with catalog text in `LoomError.cpp`. Sinks: `CollectingSink`, `TextSink`, `JsonSink`. Keep the `ShaderBundle` alive while a sink still holds compile diagnostics, as binding names are views into it.
- **Inspection:** `ExplainOrder(compiled)` and `ExplainOrderJson(compiled, style)` dump the pass order, edge reasons, and bind sources.

## Path Lists

Path lists (`graph.AddPaths(...)`) let a graph provide ordered fallback implementations for different device tiers (e.g., `DrawIndirectCount` vs `DrawIndirect`, or mesh shaders vs vertex shaders).

- The list declares the keys it `Produces(...)`. Every path must write those keys and may not write external keys outside that list. All paths must expose the same anchors.
- `ChoosePaths` (`src/compile/ChoosePaths.cpp`) runs first in `Compile()`: it honors `CompileInputs::ForcedPaths`, otherwise picks the first path whose required device capabilities and shader variants (tested via a trial Freeze + Resolve) are supported. Unchosen paths allocate nothing.
- `GatherDeviceNeeds(builder, bundle_file)` (`include/GraphDeviceNeeds.hpp`) collects `Required` (fallback + non-list passes) and `Wanted` (higher paths) capabilities for device creation.
- `CompiledGraph::ChosenPath(list)`, `IsChosen(list, path)`, and `ExplainPaths(compiled)` report what was selected and why.

## Compile Output

`CompiledGraph` (`include/CompiledGraph.hpp`) is opaque to callers. Backends read `CompiledData` (`src/compile/CompiledData.hpp`), which owns all of its data so the `ShaderBundle` can be closed after `Compile()`.

Key tables in `CompiledData`:
- `Pipelines`: copied shader bytecode, entry points, workgroup sizes, push constant ranges, and layout references.
- **Rows**: declared/imported resources followed by imported frame targets (`RowCount()`).
- `Uses`: per-pass merged resource uses (`SyncScope`, image layout, `Initializes`, `Previous`, `FrameStart`). Conflicting layouts for the same image within a level promote to `General`.
- `Attachments`: color/depth attachment specs for Draw passes and Record passes that use targets.
- **History copies**: a row with `HistoryDepth` $D$ has $D + 1$ copies; `CopyOf()` maps `(row, frame, previous)` to a copy index.
- `AliasCandidates`: frame-lifetime resources eligible for memory aliasing and their `[first_level, last_level]` spans.

## Core Runtime (Device-Free)

The core runtime (`src/runtime/`, `include/FramePlan.hpp`) decides what runs and where barriers go without linking any RHI (`bootstrap_assert_no_rhi` enforces this). Backends feed it per-row `ResourceState` (readiness + epoch) and per-pipeline readiness, and read back a pre-allocated `FramePlan`.

- **`DecideRuns`**: walks passes in run order and skips passes that are disabled, filtered by run policy (`EveryFrame`, `Once`, `WhenInputsChange`, `OnTrigger`), waiting on pending/failed pipelines or resources, missing history (`OnNoHistory::Skip` vs `Clear`), or downstream of a skipped initializing writer. Also sets each frame target's `TargetAction` (`Render`, `Clear`, or `Skip`/`KeepLast`). `ExplainLastTick()` prints the decisions.
- **`PlanBarriers`**: tracks per-copy `ResourceSync` state across frames (last write scope, visible read scopes, reads since write, image layout, has-contents) using `rhi::PipelineStage` and `rhi::Access` from `rhi_types`. Emits one `BarrierBatch` per level boundary, plus optional clear and frame-end batches.
- **`TargetExtents`** (`include/TargetExtents.hpp`): tracks three extents per frame target — **Target** (swapchain/canvas size), **Allocation** (size of `OfTarget` images, updated only after the resize settles so dragging doesn't thrash allocations), and **Render** (`min(target * renderScale, allocation)` for dynamic resolution scaling via `SetRenderScale`).
- **`ParamsStore`**: stores per-pass push-constant/uniform parameter bytes set via `Graph::Set<T>(key, value)`. Compares bytes to avoid spuriously triggering `WhenInputsChange` passes.

## Vulkan Backend (`loom_vulkan`)

Public API: `vulkan/include/LoomGraph.hpp` (`Graph`, `RealizeInputs`, `ShaderLimitsOf`, `LayoutLimitsOf`).

### Realize
`Graph::Realize(compiled, inputs)` validates backend support, creates graph-declared buffers/images/samplers via `ResourceContext` (keeping futures so declared and imported resources share one readiness path), builds descriptor/pipeline layouts, allocates descriptor sets per `(frame_slot, ring_phase)`, registers a consumer timeline semaphore, and spawns a background `std::jthread` to compile shader objects (`rhi::ShaderProgram`, no `VkPipeline`).

`Realize` never blocks. Call `Graph::Ready()` to poll until all resources and pipelines are ready. The `Graph` destructor blocks until the last submit and any pending presents finish.

**Supply a pending future. Do not wait for it first.** Move the creation future into `Graph::Supply`: the graph skips the passes that read the import until the object exists, and its submit waits for the upload on the GPU. A failed creation is LM702. The app still owns the object, and the future that names it is now in the graph. Before the graph goes, read the handles back with `BufferOf` and `ImageOf`; after it goes, destroy them. A row that does not exist yet gives a null handle, and `ResourceContext` frees that object at its shutdown.

**Data that the CPU writes: `Graph::Write`.** Declare the buffer with `CpuAccess::Upload`, then call `graph.Write(key, bytes)` when the data changes. Do not use a ring of imports with `SetBufferData`, `Wait` and `Supply`: it blocks the CPU, makes Tick write descriptors again, and cannot work on WebGPU.
- `Write` replaces the first `bytes.size()` bytes and keeps the rest (0 before any write). It copies the bytes and never blocks. The same bytes again are no change, so `WhenInputsChange` readers do not run.
- The buffer keeps its last contents. Its readers skip until the first `Write`, so `Ready()` stays false until then. A write with no bytes counts.
- Vulkan makes one mapped buffer per frame slot, and Tick copies in what the slot has not seen. WebGPU has one buffer and uses `Queue::WriteBuffer`. `HostRows` (`include/HostRows.hpp`) holds the contents.
- Passes only read it (LM508), and it has no history (LM126). A wrong key or too many bytes is LM708, once per key.
- For large data that the GPU reads many times and the CPU writes rarely, supply a device-local import instead.

### Tick
`Graph::Tick` never blocks; early exits return `NoFrameSlot`, `NothingToRun`, `Failed`, or `TargetNotReady`. On a normal frame, `Graph::Tick` (`LoomGraph.cpp`) runs these steps. Each step names its file in `vulkan/src`:
1. Check frame slot availability against the timeline semaphore.
2. `tick/Targets`: retire old objects and update `TargetExtents`; if a resize settled, create new `OfTarget` images in the background and swap them in atomically once ready.
3. `tick/Polling`: poll resource futures and pipeline compile states.
4. Core: run `DecideRuns` and check `ParamsStore`.
5. `tick/Targets`: acquire `Render`/`Clear` frame targets via `FrameTarget::TryAcquire`.
6. Core: run `PlanBarriers`. `tick/Uploads`: copy the pending host-written rows into this frame slot's buffers, and update descriptor sets and device addresses only for rows whose epoch changed.
7. `record/Passes` and `record/Barriers`: record `g_LoomFrame`, clears, level barriers + passes (compute dispatches, dynamic-rendering draws with Y-up negative viewport, or Record callbacks), and frame-end barriers.
8. `tick/Submit`: submit (waiting on upload timelines and acquire semaphores; signaling the graph timeline and render-done semaphores). `tick/Targets`: present the targets. Then commit the run state.

Each source file has a header of the same name. `record/RecordContext.cpp` is the exception: its header is public (`vulkan/include`).

### Frame Targets & Loop
`include/FrameTarget.hpp` abstracts presentation (`OffscreenFrameTarget` for headless/tests; `SwapchainFrameTarget` in `loom_vulkan_platform` wrapping PlatformSystem's `Swapchain` with optional `VK_EXT_swapchain_maintenance1` present fences).

Because `Tick` never blocks, pacing and waiting live in the app loop:
`FramePacer::WaitForFrameStart` -> `PlatformWindowSystem::Update` -> `ResourceContext::Tick` -> `Graph::Tick`.

### Threads
One thread at a time uses a graph: `Ready`, `Tick`, `Set`, `Supply`, `LastSubmit` and the destructor. A graph can move to another thread between calls. To give a submit to another thread, read `LastSubmit()` on the graph's thread, and pass the value through an atomic.

Two graphs can Compile, Realize, Tick and be destroyed on two threads at the same time, with one `rhi::Device`, one `ShaderBundle` and one `ResourceContext`. Rules:
- **Queues.** Only one thread at a time submits to a queue. A graph submits to the device's general queue, also with `AsyncComputeQueue`, and the swapchain presents on it. To Tick two graphs at the same time, give one of them a `SoleQueue`.
- **`RealizeInputs::SoleQueue`** runs the whole graph on one compute queue, whatever affinity its passes have, and nothing reaches the general queue: LoomFrame, clears and timestamps included. Realize refuses a Draw pass, a render target, a vertex or index use, or a frame target (LM710, `SoleQueueGraphicsWork`). It refuses the general queue, and an `AsyncComputeQueue` beside it (`SoleQueueUnusable`). It never falls back. A device with no compute queue has no `SoleQueue`: the app then ticks both graphs on one thread.
- **The upload queue.** `ResourceContext` submits on its own thread to a transfer queue. On a device with none, it uses the second graphics queue: do not give that queue to a graph. With one graphics queue only, it uses the general queue.
- **One each.** Give each graph its own `DiagnosticSink`, `ShaderBinaryCache`, and `AsyncComputeQueue` or `SoleQueue`.
- **No idle wait.** `vkDeviceWaitIdle` needs every queue of the device to be quiet. Loom calls it in two cases: a swapchain recreate without `VK_EXT_swapchain_maintenance1`, and a teardown whose presents do not finish. Do not call it while another graph submits.
- **A graph that pauses.** A plain `DestroyResource` waits for the last value that `ResourceContext::Tick` got for each registered timeline. A graph that reports `PendingValue()` and then does not submit holds back every later destroy. If a graph can pause, report `LastSubmit().Value` after each submit instead.
- **Four timelines.** A `ResourceContext` registers `k_MaxConsumerTimelines` (4) at most. A graph past that limit works, and reports LM709 once. A plain `DestroyResource` does not wait for it, so use `DestroyResource(resource, graph.LastSubmit())`.

### Sharing a resource between graphs
Import the resource in both graphs, and give each `Supply` the other graph's `LastSubmit()`. The reader then waits for the write, and the writer waits for the read before it overwrites. A queue of another family can signal the timeline: `ResourceContext` shares its objects between the graphics, compute and transfer families, so there is no ownership transfer.
- Keep the wait when the CPU already saw the value. It costs almost nothing, and it makes the other queue's writes visible.
- Loom waits once per queue, in the first submit there that uses the object. The later submits on that queue are behind it. The supplier's semaphore can go once those first submits finished.
- A wait on a value that the GPU has not reached holds the whole queue, not only the reader. To draw with the old contents until the new ones are done, call `Supply` only after the CPU sees the value.

**Pass timestamps widen every barrier.** With `PassTimestamps::On` (not in Release), each barrier batch also has a full memory barrier over all commands. It works around an NVIDIA fault (seen on an RTX 5080, driver 621.47): the end timestamp of a pass can stop a narrow barrier right after it from holding back the next dispatch, and the results are wrong. So a timed graph runs slower than an untimed one: in a solver with about 700 barriers per step, widening every barrier this way cost 1.0 to 1.3 ms of 18 ms. Passes of one level still overlap.

*Note on Vulkan sync validation:* The validation layer currently checks image layouts and draw attachments, but does not validate descriptor accesses inside shader-object compute dispatches. Barrier correctness for compute is covered by unit tests in `loom_tests`.

## WebGPU Backend (`loom_webgpu`)

Public API: `webgpu/include/LoomGraph.hpp`. Built only in the Emscripten preset (`emdawnwebgpu_cpp`). Reuses `CompiledData` and `FramePlan` without barrier planning (Dawn tracks hazards).

- Runs Dispatch, Draw and Record passes. Not yet: mesh draws, and push constants.
- **`DrawIndirectCount`** needs Chrome's experimental `chromium-experimental-multi-draw-indirect` feature, so give the pass a fallback in a path list. Ask the device stage for `DeviceCapability::DrawIndirectCount` as Wanted: `ChoosePaths` then takes the count path where the device has it. Without the capability, Realize refuses the pass (`DrawIndirectCountUnavailable`).
- Pipelines compile asynchronously. A render pipeline bakes the draw state and the target formats, so Realize makes one for each pipeline description that Layout made (`src/RenderPipelines`), and `FrameTarget::Format()` must not change. The baked pipelines are private to the backend.
- **Frame targets** (`webgpu/include`): `CanvasFrameTarget` over the surface of `WebGpuDeviceStage`, and `OffscreenFrameTarget`. Give the canvas a CSS size: its extent is that size times `devicePixelRatio`.
- **Record passes** (`webgpu/include/RecordContext.hpp`): the names of loom_vulkan's class, with a WebGPU encoder in place of `CommandBuffer()`. A pass that declares targets gets `RenderPass()`: Loom begins it, sets the viewport and scissor, and ends it. Any other pass gets `CommandEncoder()`, and ends each pass that it begins there. The other one of the two is null, because WebGPU locks the encoder while a pass is open. A `Write` target clears to 0. A canvas can be a copy source (a capture), not a copy destination.
- **One size per pass:** WebGPU wants the same size for every attachment of a pass. Realize refuses a pass that mixes sizes, and a frame target beside an `OfTarget` image unless `TargetSettleSeconds` is 0 (`AttachmentSizesDiffer`). It also refuses an `AnyExtent` import beside any other attachment, because the size is not known until `Supply`.
- No equal in WebGPU: `PolygonMode::Line`, `CullMode::FrontAndBack`, an indexed triangle strip (`RasterStateUnavailable`).
- Bind group layouts use the un-narrowed shader-reflected access (`SlotReflectedAccess`) to match WGSL declarations.
- `RunIf` and `BufferUse::Predicate` are refused at Realize (`ConditionalRenderingUnavailable`): WebGPU has no conditional rendering.
- **Frame slots:** `RealizeInputs::FrameSlots` is the most frames that the GPU can have at once. Past it, `Tick` does nothing and returns `NoFrameSlot`: return to the browser and call `Tick` again in the next animation frame, because the slot comes back in a browser callback. The time of a refused `Tick` goes to the next one that finds a slot, so `LoomFrame.DeltaTime` is the time since the last such `Tick`.
- **Pass times** (`src/PassTimers`): `PassTimestamps::On` fills `LatestTimings()`, as on Vulkan. Ask the device stage for the feature `timestamp-query` as Wanted; without it, `On` is `Off`.
  - WebGPU times whole encoders, so each dispatch then has a compute pass of its own, and a Record pass with no target gets an empty compute pass on each side. With `Off`, nothing changes.
  - The times are those of the latest frame that came back, some Ticks later. When four frames are on their way, the next one has none. A set holds 4,096 timestamps: passes past it count in `DroppedScopes`.
  - Chrome rounds each timestamp to 65.536 us, except with its WebGPU developer flags. A pass under about 0.1 ms reads as 0 or one step.
  - Two passes with no hazard between them can run at once, and the later one then reads short (also on Vulkan). The sum is still right.
  - **PowerVR (Pixel 10): one time for the whole frame.** That GPU writes the timestamps of a pass after the work that is queued behind it. So `On` puts an empty compute pass at each end of the frame there: `Timings` is empty, `TopLevelNanoseconds` is the frame, and dispatches share their compute passes. The first frames after an idle GPU can read up to twice too long.
- Dispatches that follow each other share one compute pass, and each draw, and each Record pass with targets, has its own render pass. `LoomFrame` and each pass's params are 256-byte-aligned slices of one uniform buffer, and `Tick` sends the range that changed in one write.

## Key Features

- **`BindByName` & shader tags:** `pass.BindByName(names)` binds each name to `<sequence_prefix><name>` (explicit `Bind` overrides it). Shaders can annotate bindings with `[ls_resource_tags("SameAs:<root> Access:ReadOnly|WriteOnly")]`. A tag with no `:` is a label for other tools, and Loom skips it.
- **Binding names:** a binding has the name that the generated host header gives it. A field of a `ParameterBlock` or a `BindingGroup` is `block.field`, so its `BindByName` key is `<sequence_prefix>block.field`, and a `SameAs` tag states a field root the same way.
- **Device addresses (Vulkan, profile `spirv-modern-mutable`):** a buffer that the shader declares as a `ReadBuffer<T>` or a `ReadWriteBuffer<T>` (Lodestone `USAGE.md`, 1.7 and 1.8) is a device address in a uniform block. The graph code does not change: bind each buffer by its name, and Loom writes the addresses.
  - Bind finds the blocks (`src/bind/AddressBlocks.cpp`): a uniform buffer whose members are all stored values. Its slot is `BuiltInBinding::AddressBlock`. Each address is a slot of its own with a row, so its edges and barriers are those of a bound buffer. `loom_tests` suite `Addresses` compiles one graph on both profiles and compares every edge, use, barrier and queue segment.
  - `loom_vulkan` has one mapped buffer per graph (`vulkan/src/AddressBlocks.cpp`). An address changes only when its row changes epoch, as a descriptor does.
  - Passes share a slice of that buffer when no field needs two addresses (`src/runtime/AddressSlices.cpp`). A field that a pass does not read can have the address of another pass, or 0. An import or a host-written row has its own slice in each frame slot, so the CPU never replaces an address that the GPU can still read.
  - Cost: each dispatch waits for its first addresses, 0.1 to 0.6 us on an RTX 4080. Large dispatches do not notice. A solver with 287,000 small dispatches took 5 % longer than with bound buffers, and 2 to 3 % longer with shared slices.
  - Refused: plain data in a block with addresses (LM313), a buffer as an entry point parameter (LM314), a `Bind` of the block itself (LM315), and a `ResourceContext` without device addresses (`DeviceAddressesUnavailable`). An import with no address (no storage usage) is LM701, and its passes never run.
  - `BindByName` with a generated `Bindings` list needs a cook with both `spirv` and `spirv-modern-mutable`: a cook of the address profile alone does not list the buffers. Loom skips the names of blocks.
- **Descriptor handles (Vulkan, profile `spirv-modern-mutable`):** a texture or a sampler that the shader declares through a shim (`ITexture2DRef`, `ISamplerRef`; Lodestone `USAGE.md`) is a handle: 8 bytes in a uniform block that name a place in `ResourceContext`'s descriptor table (RhiResources README, "The descriptor table"). The graph code does not change: `Bind` it by its name, and Loom writes the handle. A plain `Texture2D` stays a bound descriptor.
  - A handle is a stored value, as an address is. One block can have both, and the rules of address blocks apply (slices, LM313, LM314, LM315). The edges, uses and barriers are those of a bound texture: `loom_tests` suite `Handles` compares both profiles.
  - Two handles of one image can differ (sampled, storage, and one for each view), so they never share a place in a slice. An image that follows a frame target has a slice in each frame slot, as an import does.
  - The table states one layout for each descriptor: `ReadOnly` for a sampled image, `General` for a storage image. So every sampled read and every read-only depth use in Loom is `ReadOnly`, which is also where an upload leaves its image. LM605 refuses a use that needs another layout (a sampled and a storage read of one image in one level), and a format with depth and stencil.
  - `src/compile/Pipelines.cpp` looks for the table's set in the SPIR-V, because a shader that finds its handles in a buffer has no binding that says so. Only such a pipeline gets the table in its layout (`PipelineRuntime::TableSet`), and the recorder binds it when the pipeline changes. These pipelines do not use the shader binary cache.
  - Realize refuses a context with no table (`DescriptorTableUnavailable`, and LM711 for each pass). An import with no place in the table (no sampled or storage usage) is LM701.
- **Handles that the shader finds in a buffer:** Loom cannot see which textures those are. For each one that a pass of the graph writes, the reader says `pass.ReadsByHandle(images)`.
  - Each image is a sampled read: its writers run first, with a barrier. It is optional, as a `BindArray` element is, so a missing image does not stop the pass. Get the handle with `ResourceContext::SampledHandle(graph.ImageOf(key))`, and store another one while `ImageOf` is null.
  - A history ring and an `OfTarget` image are LM128. Tick can give them another object after the app stored the handle.
  - A texture that no pass writes (a streamed tile) needs no declaration. Before you store its handle, call `graph.WaitForUpload(future.Completion())`. True: the GPU has finished the upload, and the next submit on each queue waits for it, which makes the contents visible and holds nothing. False: nothing waits, so keep the old handle and ask again in a later frame.
  - To evict a texture, replace its handle, call `Tick`, then call `DestroyResource(old, graph.LastSubmit())`.
  - Write `nonuniform(handle)` in the shader for a handle that differs between invocations.
- **Triggers, pass groups, iterated passes, rings, static params:** (See `tests/integration_tests/LoomIterateTest` for a worked example.)
  - `Graph::Trigger(key)` fires `OnTrigger` passes by `PassKey`, `SequenceKey`, `PassGroupKey`, or iterated family key.
  - A trigger waits until its pass runs. It also waits behind a `Failed` row, and fires when that row is supplied again. `Graph::CancelTrigger(key)` withdraws it, and returns true when a pass was still triggered. Cancel before you supply the row again. The cancelled pass then skips by run policy, so its readers run on the old contents: cancel the triggered readers too if they must not. `Enable(pass, false)` is not a cancel: it keeps the trigger and stops the readers.
  - `sequence.OpenGroup(key)` / `PauseGroups()` group passes for triggering or predication.
  - `sequence.OpenParallel()` returns a scope whose passes are independent, so the GPU can run them at the same time. They share one level and one barrier batch: all of them run after the pass before the scope and before the pass after it. Groups, triggers, bind prefixes and `AddIterated` work inside it (the passes of a family are then independent too).
    - Loom checks the claim. Two passes of a scope that share a resource which either one writes are LM502, also when a single writer would give a data edge elsewhere. An anchor exposed between two of them is LM127.
    - Put the longest pass first: the GPU starts dispatches in declaration order.
    - The scope ends when its longest pass ends. A long pass cannot run beside a chain of several levels.
  - `sequence.AddIterated(key, count, ...)` expands a fixed-count sequence of dispatches (`<key>.0` .. `<key>.N-1`).
  - `graph.DeclarePingPong(decl)` / `DeclareRing(decl, n)` create multi-buffered resources with `Initial()`, `Read(it)`, `Write(it)`, and `Last()` helpers.
  - `pass.StaticParams(value)` bakes constant per-pass parameters without needing a `ParamsKey` or `Graph::Set`.
- **Views vs. Same-As vs. Aliases:**
  - **View** (`ImageViewDeclaration::OfPlane`): a graph-declared key over a plane of a multi-planar image (currently NV12 imports on Vulkan). Resolves to the parent row for readiness, ordering, and barriers.
  - **Same-As binding** (`SameAs:<root>`): one resource bound under multiple shader names/types simultaneously.
  - **Alias**: multiple non-overlapping `Frame`-lifetime resources sharing heap memory.
- **Memory aliasing (Vulkan):** `alias/Lifetimes.cpp` and `alias/Packing.cpp` pack `Frame`-lifetime resources whose `[first_level, last_level]` spans don't overlap into shared memory heaps (`rhi::placement`), with takeover barriers in `PlanBarriers`. Controlled via `RealizeInputs::Aliasing` (`On`, `Off`, `OnPoisoned`); inspect with `Graph::ExplainAliasing()`.
- **Shader binary cache (Vulkan):** `RealizeInputs::ShaderCache` takes an `rhi::ShaderBinaryCache` (RhiSystem README), or `nullptr`. From Realize until the graph is destroyed, only the pipeline thread uses it: do not use it or give it to another graph in that time. Give each graph its own cache object; objects may share a folder.
- **Debug modes (Vulkan, non-Release builds via `LOOM_DEBUG_MODES_ENABLED`):** `RealizeInputs::Debug` provides `FullBarriers` (all-to-all barrier after passes, narrowable with `SetDebugBarriers`), `HostFence` (CPU-wait after every submit), and `Poison` (fills buffers/color images with a quiet NaN on creation/frame start to catch uninitialized reads).
- **GPU-predicated passes (`RunIf`):** `pass.RunIf(buffer, offset, sense)` (or on `PassGroupScope`) skips a dispatch or draw on the GPU using `VK_EXT_conditional_rendering` based on a 32-bit value written earlier in the frame. Cannot be used on Record passes or passes writing history rings.
- **Texture arrays (`BindArray`):** `pass.BindArray(name, elements, filler)` binds a `Texture2D name[N]` slot (N > 1) to N image keys. Each element is an optional use (`PassUse::Optional`): an element that is not recordable does not stop the pass, gets no barrier, and Tick writes the filler's view into its descriptor. The filler is a normal read, so it must be ready. The element count must equal the shader's array count, and `Bind` of an array binding is refused: both are LM312. Views are refused (LM118). Ordering sees every element as a read, so a writer of an element runs first. Bindless (`ArrayCount` 0) is out of scope. WebGPU still refuses arrays. Proof: `loom_tests` suite `BindArray` (no GPU) and `ImGuiTest --backend=loom` (the descriptor array on the GPU).
- **Mesh draws (`MeshShaders`):** `MeshShaders(module, task, mesh, fragment)` with `DrawMeshTasks`, `DrawMeshTasksIndirect`, and `DrawMeshTasksIndirectCount` (requires `VK_EXT_mesh_shader`). Mixes with classic draws in the same graph.
- **Async compute (Vulkan):** give a pass `QueueAffinity::AsyncCompute`, and give `RealizeInputs::AsyncComputeQueue` a queue (`Device::GetComputeQueue`). The app makes sure that only one thread submits to that queue. With no queue (and on WebGPU) those passes run on the graphics queue; `RunsAsyncCompute()` and `ExplainLastTick()` say which. Rules:
  - An async pass is a Dispatch pass, or a Record pass with only compute and transfer uses (else LM124). `RunIf` works.
  - Overlap is inside one frame only. `PlanQueues` (`src/runtime/PlanQueues.cpp`, device-free) cuts each lane's runs into segments where a hazard crosses queues. Each segment is one command buffer that waits on the other lane's segment timeline. Each queue gets one `vkQueueSubmit2` per frame.
  - The frame's last graphics batch waits for the compute lane, then signals the graph timeline. `LastSubmit()`, the frame slots and teardown still mean "the whole frame".
  - Barriers stay as `PlanBarriers` planned them. Each barrier goes to the lanes that use its copy, and the compute lane drops the graphics stages, which the semaphore wait covers. A `Frame` row that both queues use never aliases.
  - Timestamps: one timer pool per queue; `LatestTimings()` merges both lanes. A compute family with no timestamp bits records no compute scopes (explain says so).
  - Sync validation (SDK 1.4.363) reports no hazard across queues, even with no waits at all. Only a data check catches a missing cross-queue wait (`LoomAsyncTest`).

## Formats & Lodestone Stubs

Image declarations use Lodestone's `TextureFormat` (`include/LoomFormats.hpp`); `ToTextureFormat()` converts from foundation's `ImageFormat`.

Temporary workarounds waiting on Lodestone:

| Stub | Location | Replaced by |
|---|---|---|
| Prefer `true` for unconstrained boolean capability axes | `PrefersCapableValue` (`src/resolve/Helpers.cpp`) | Lodestone C25 (`PreferCapable()`) |
| Same-as root parsed from `SameAs:<root>` tag | `SameAsRootOf` (`src/bind/Helpers.cpp`) | Lodestone C27 |

## Tests

- **Unit tests (`loom_tests`, `tests/unit_tests/loom/`, no GPU):** Covers builders, all six compile stages, path lists, views, iteration/groups/rings, mesh draws, `RunIf`, async compute (`PlanQueues`, LM124), `DecideRuns`, `PlanBarriers`, `ParamsStore`, aliasing, and diagnostics.
- **Vulkan integration tests (`tests/integration_tests/`):**
  - `LoomComputeTest`: compute dispatches, variants, `LM701`, memory aliasing, debug modes, `RunIf`, parameter blocks, and one graph with bound buffers and with device addresses.
  - `LoomComputeTest` and `LoomImageTest` take `--sole-queue`: the same checks with `SoleQueue`.
  - `LoomImageTest`: storage/sampled images, history rings, `WhenInputsChange`, `OnTrigger`, an indirect dispatch from a history buffer, external `GpuWait`.
  - `LoomViewTest`: NV12 multi-planar image views.
  - `LoomMeshTest`: mesh shader draws (direct, indirect count, mixed with classic draws).
  - `LoomAsyncTest`: async compute, compute -> graphics -> compute every frame with a new seed, against the CPU; one frame only; the single-queue fallback; two graphs that share a buffer across two compute queues.
  - `LoomThreadsTest`: two threads that Compile, Realize and destroy at the same time, each graph's words against the CPU; LM709; `SoleQueue`: a graph that finishes while the general queue is blocked, two graphs that Tick at the same time, and the refusals.
  - `LoomDrawTest`: headless render pipeline (cull, depth prepass path list, GBuffer, lighting, fallback clear).
  - `LoomTriangleTest`: windowed swapchain presentation, resize/minimize, present modes, `FramePacer`.
  - `LoomIterateTest`: triggers, pass groups, a parallel scope, `AddIterated`, ping-pong rings, `StaticParams`.
  - `LoomHandleTest`: one graph with bound descriptors and with descriptor handles (a storage image then sampled, an import replaced while frames run, a history ring, an image that follows a resize), then tiles whose handles the shader reads from a buffer, evicted and loaded while frames run. Also the refusals. It runs without timestamps, whose full barriers would hide a missing one. It cannot prove layouts, because NVIDIA ignores them and the validation layer does not see them through a handle: `loom_tests` compares those. It does not prove that the submit has the wait of `WaitForUpload`.
- **WebGPU tests:** `WebGpuLoomComputeTest`, `WebGpuLoomImageTest` and `WebGpuLoomDrawTest` (built with `cmake --preset emscripten`, served from `build/emscripten/tests/integration_tests` and run in a WebGPU-enabled browser). `WebGpuLoomComputeTest` also covers `Graph::Write`, `LoomFrame` with the count of buffer writes, the frame slots, and the `RunIf` refusal, and `WebGpuLoomImageTest` an indirect dispatch from a history buffer. `WebGpuLoomDrawTest` runs `LoomDrawTest`'s graph (`LoomDrawPasses`) into an image and into a canvas that changes size, two indexed draws with params and blending, and Record passes (`RecordScene`: copies between two dispatches, targets, a depth that is tested and sampled, a canvas capture). `CountScene` has two `DrawIndirectCount` passes whose count, max and offsets each change the picture; a browser without the feature checks the refusal and the fallback path. `TimerScene` checks the time of each pass kind against its share of the work, or the one time of the frame on PowerVR. A pass is `window.__ddTestPassed` and no `[webgpu]` line in the console.
