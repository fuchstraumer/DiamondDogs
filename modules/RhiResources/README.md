# RhiResources

`ResourceContext` creates and manages buffers, images, image views, samplers, and memory heaps, and transfers data into them. Any thread may call it; work runs asynchronously on internal threads and returns a future immediately. See [`HISTORY.md`](HISTORY.md) for benchmarks, hardware measurements, and design rationale.

## Architecture & Targets

- **`rhi_resource_types`:** Zero-RHI interface target (`ResourceTypes.hpp`, `RhiResourceFlags.hpp`); links `foundation` only and passes `bootstrap_assert_no_rhi`.
- **`rhi_resource_barriers`:** Zero-RHI static library (`ResourceBarriers.hpp`); links `rhi_types` and `rhi_resource_types` so Loom core translates usage changes without Vulkan headers.
- **`rhi_resources`:** Main module linking `rhi_resource_types`.
- **Worker thread (Vulkan):** Owns the EnTT registry and VMA allocator. Validates every message once, creates resources, writes host-visible data directly, and tracks retirements.
- **Transfer thread (Vulkan):** Owns its own allocator, mapped staging ring, 4 command pools, and transfer timeline semaphore. Records and submits device-local uploads, fills, and copies on the transfer queue, posting progress back to the worker without blocking.
- **Queue sharing:** Every resource uses concurrent sharing across graphics, compute, and transfer families (no queue-family ownership transfers). Video resources additionally include the video encode family.

## Futures, Descriptions & References

Every call returns one of three move-only types (`ResourceFuture.hpp`), backed by a fixed pool of `ResourceContextCreateInfo::MaxFutures` slots (default `k_DefaultMaxFutures = 4096`):

| Future Type | Returned By | `Get()` |
|---|---|---|
| `rhi::ResourceFuture<GraphicsResource>` | `CreateBuffer`, `CreateImage`, `CreateImageView`, `CreateSampler`, `CopyBuffer`, `CopyImage`, `ReferenceResource`, `CreateMemoryHeap`, `CreatePlacedBuffer`, `CreatePlacedImage`, `rhi::video::CreateVideo*` | `GraphicsResource` |
| `rhi::ResourceFuture<void*>` | `MapBuffer`, `MapBuffers` | Mapped pointer |
| `rhi::OperationFuture` | All other calls | None |

`State()`, `Error()`, `Completion()`, and `IsDone()` never block. `ResourceContext::Wait(future, timeout_ns)` blocks up to `timeout_ns` (or `rhi::k_WaitForever`) and returns the resulting `FutureState` (sleeping on the transfer timeline when `Created`).

| `FutureState` | Meaning |
|---|---|
| `Invalid` | Default-constructed or moved from. |
| `Pending` | Queued; worker has not processed the message yet. |
| `Created` | Object exists and commands may reference it; GPU transfer is still in flight. |
| `Complete` | Call and GPU transfer finished. |
| `Failed` | Permanent failure; inspect `Error()` (`rhi::ResourceError`, `rhi::ToString`). |

**Lifetime rule:** Destroy every future before destroying its `ResourceContext`. Dropping a future while work is in flight is safe (lock-free slot release; see `RHI-RES-01`). If the future table is full, calls immediately return a permanently failed slot 0 with `ResourceError::FutureTableFull` without blocking.

### `Description()` & `ReferenceResource`

- **`ResourceFuture<GraphicsResource>::Description()`:** Valid in `Created` and `Complete` states with zero locks or waits. Returns immutable creation facts (`ResourceDescription`: type, domain, effective usage including added `TransferDestination`, byte size or image format/extent/mips/layers/samples, and `InitialUsage`). `InitialUsage` is `usage_after_upload` (`CreateImage` with data), `copy_usage_after` (`CopyImage`), or `Invalid` (undefined contents). `CopyBuffer`/`CopyImage` name the clone `<src>_copy`.
- **`ReferenceResource(resource)`:** Issues a fresh `Complete` future (no transfer, null `GpuWait`) pointing to an existing live resource so callers (such as Loom `Graph::Supply`) can re-supply cached resources without holding permanent future slots. Ownership stays with the creator; `Get()` is rebuilt from the worker's registry; `Description().InitialUsage` is always `Invalid`. Fails with `StaleResource`, `ResourceRetiring`, or `WrongResourceKind` (for heaps). Works on image views and both backends.

### `ResourceError` Summary

| Category | Errors |
|---|---|
| Resolution | `StaleResource`, `WrongResourceKind`, `ResourceRetiring` |
| Create / View / Placement | `InvalidCreateInfo`, `UnsupportedUsage`, `MisalignedDeviceAddress`, `ViewCreationFailed`, `InvalidPlacement`, `HeapInUse`, `NotHostVisible` |
| Transfer / Set | `MissingTransferUsage`, `InvalidFillRange`, `CopySizeMismatch`, `CopyShapeMismatch`, `UnsupportedCopy`, `InvalidUsageTransition`, `TooManyWaits`, `InvalidWait`, `WaitOnHostWrite`, `InvalidRegion`, `InvalidTransferSet`, `RangeHazard` (Debug) |
| Backend / Timelines | `StagingFailed`, `RecordingFailed`, `SubmitFailed`, `TransferSetupFailed`, `FutureTableFull`, `InvalidTimeline`, `TimelineAlreadyRegistered`, `NoFreeTimelineSlot`, `TimelineNotRegistered` |

## Validation, Device Addresses & Debug Names

- **Single validation boundary:** The worker validates every `GraphicsResource` handle (entity alive + API handle matches registry; see `RHI-RES-08`) and every usage/region rule before forwarding to the transfer thread.
- **Buffer device addresses:** When `DeviceAddressesEnabled` is true (`GpuStage` enables it whenever the device supports `bufferDeviceAddress`), every shader-storage buffer (including placed buffers) automatically gets a `GraphicsResource::DeviceAddress`; other buffers get one only with `BufferUsageBits::DeviceAddress`. Without `DeviceAddressesEnabled`, requesting `DeviceAddress` fails with `UnsupportedUsage`. Every device address is enforced to be a multiple of `k_DeviceAddressAlignment` (32 bytes, max std430 alignment) across VMA, `GetBufferMemoryRequirements`, placed offsets, and post-create verification (`MisalignedDeviceAddress` on violation; see `RHI-RES-02`).
- **Refused usages:** Acceleration-structure, micromap, shader-binding-table, transform-feedback, and generated-commands buffer bits, plus `ImageUsageBits::FragmentDensityMapRead`, currently fail with `UnsupportedUsage`. `ShadingRateRead` is permitted if the caller enables its extension.
- **Debug names:** Copied on the calling thread into a fixed 64-byte `DebugName` (truncated past 62 chars). Derived views, samplers, and allocations append suffixes (e.g., `_image_view`). Forwarded to Vulkan only when validation is enabled.

## Maps, Readbacks & Host-Visible Writes

Avoid `MapBuffer -> Wait -> memcpy -> UnmapBuffer -> Wait` loops (each wait round-trips to the worker thread):

| Access Pattern | Recommended API |
|---|---|
| Repeated readback or per-frame UBO | Create with `ResourceCreationFlags::PersistentlyMapped`; map once via `MapBuffers`/`WaitAll`, keep pointer, never unmap. |
| One-shot multi-buffer readback | `MapBuffers` -> `WaitAll` -> `memcpy` -> `UnmapBuffers`. |
| Single one-shot buffer | `MapBuffer` / `UnmapBuffer`. |

- **GPU ordering:** Mapping does not wait for GPU copies; wait for the copy's future to reach `Complete` before reading. `SetBufferData` on host-visible buffers copies immediately and is **not** ordered against in-flight GPU reads—use per-frame-in-flight copies.
- **Batch semantics & coherency:** `MapBuffers` populates one future per range (isolated errors); `UnmapBuffers` returns one `OperationFuture` (unmaps all valid ranges, reports first error; safe to drop). All mappable buffers use host-coherent memory (`RequiredBufferMemory`), so no explicit host flush/invalidate is required.

## Transfers, Tickets & Staging Ring

- **Tickets & batches:** The worker assigns a monotonically increasing ticket on the transfer timeline (`++lastIssuedTicket`), stores `LastTransferTicket` on touched entities, sets the future to `Created`, and pushes to the transfer thread. The transfer thread packs up to 64 transfers per batch across 4 command-pool batches, inserts an ordering barrier before each transfer, and signals the batch's highest ticket on submit. Failed tickets are still signaled so the timeline never stalls; failed submits drain the queue and host-signal the timeline.
- **Consumer sync (`Completion()`):** Returns `rhi::GpuWait { Semaphore, Value, Submitted }`. Consumers on other queues must check `Submitted == true` (or `Complete`) before waiting on `Semaphore` at `Value`. `Value == 0` means no transfer occurred.
- **Transfer thread wake:** Sleeps on the transfer timeline and a host-signaled wake timeline via `VK_SEMAPHORE_WAIT_ANY_BIT` (lock-free; see `RHI-RES-03`).
- **Staging ring:** Single persistently mapped buffer (`StagingRingSize`, default 64 MiB, min 1 MiB) managed by `foundation::RingAllocator<uint64_t>` in FIFO ticket order without wrapping ranges. Buffer uploads align ranges to 16 bytes; image uploads align each piece to `lcm(texel_block_size, 4)`. Full rings flush the recording batch and wait on the oldest in-flight batch (`StagingRingStalls`). Uploads exceeding `StagingRingSize` allocate a temporary dedicated staging buffer (`StagingDedicatedUploads`; see `RHI-RES-04`).
- **Initialization failures:** `Initialize` returns `ResourceContextError` (`InvalidCreateInfo`, `TransferSetupFailed`) and starts no threads on failure. Zero-byte uploads fail with `StagingFailed`.

## Image Usage Handoff & Inbound Waits

`ResourceContext` does not track image layouts after creation. Every transfer on an existing image takes `rhi::ImageUsageTransition { Before, After }` (`ImageUsageBits`). Both must be non-zero and subsets of the image's creation usages (`InvalidUsageTransition` otherwise):

- **New images:** `CreateImage` with initial data transitions from `UNDEFINED` to `usage_after_upload` (automatically adding `TransferDestination`).
- **`ImageUsageBits::Discard`:** Valid **only** alone as `Before` on a write destination; transitions from `UNDEFINED` with empty source stage/access. Must cover whole mip levels on region uploads (`InvalidRegion` otherwise). Refused on reads, `After`, combined bits, or create usages.
- **Inbound waits:** Transfer calls accept `std::span<const rhi::TransferWait>` (max `k_MaxTransferWaits = 4`). Rejects `> 4` waits on the calling thread (`TooManyWaits`), null semaphore or value 0 (`InvalidWait`), and waits on host-visible `SetBufferData` (`WaitOnHostWrite`). `CopyBuffer(..., copy_contents=false)` ignores waits.
- **Deadlock & own-batch rules:** The caller guarantees every inbound wait's signal is already submitted (or will be submitted without depending on this transfer). A waiting transfer flushes the open batch and submits alone in its own batch (`pWaitSemaphoreInfos`) so earlier transfers are unaffected; later transfers on the same queue still serialize behind it (see `RHI-RES-05`).
- **In-frame copies:** Record current-frame target readbacks inside the render graph, not through `ResourceContext`.

## Regions & Transfer Sets

### Buffer & Image Regions

- **Buffers (`DestinationOffset`, `CopyBufferRegions`):** 1 to `k_MaxTransferRegions` (256) regions per call; offsets and sizes must be multiples of 4, in bounds, non-zero (for copies), and non-overlapping in destination (and non-overlapping src/dst for self-copies). Validated all-or-nothing (`InvalidRegion`). `CopyBufferContents` copies whole buffers without the 4-byte multiple rule (`CopySizeMismatch` if src > dst).
- **Images (`ImageRegion`, `CopyBufferToImageRegions`, `CopyImageToBufferRegions`, `CopyImageRegions`):** Non-zero extents/layers (`Z = 0, Depth = 1` for non-3D), block-compressed alignment to block edges (or mip edge), format-aligned buffer offsets, overflow-safe footprint checks, non-overlapping destination boxes. Same-image `CopyImageRegions` requires `src_usage == dst_usage`, non-overlapping src/dst boxes, and transitions via `GENERAL`. Barriers merge contiguous/overlapping layer ranges per mip level (up to 256 ranges in one `vkCmdPipelineBarrier2`); untouched subresources keep their existing layouts. Whole-resource copy calls share this path (transitioning only copied mips).

### Transfer Sets (`SubmitTransferSet`)

Batches up to `k_MaxTransferSetOps` (256) device-side ops into one message, one future, one ticket, one staging range, and two barrier calls per range (see `RHI-RES-06`):

| `TransferOpKind` | `TransferSetOp::Region` Variant Alternative |
|---|---|
| `UploadBuffer`, `FillBuffer`, `CopyBuffer` | `BufferCopyRegion` |
| `UploadImage`, `CopyBufferToImage`, `CopyImageToBuffer` | `BufferImageRegion` |
| `CopyImage` | `ImageCopyRegion` |

- `RangeEnds` partitions ops into sequential ranges; ops within a range run in parallel without intervening barriers.
- All uploads slice one caller-provided byte span copied once on the calling thread (`SourceOffset` / `BufferOffset`).
- Fails with `InvalidTransferSet` on invalid count/ranges/kind/variant/bounds, host-visible destination, or self-copy op.
- **Debug hazard validator:** In non-`NDEBUG` builds, fails with `RangeHazard` if any resource appears twice in one range with at least one write.

## Usage Bits & `ResourceBarriers`

- **Naming (`RhiResourceFlags.hpp`):** Shader bits follow `<Stage>Shader<Kind>` (`Vertex`, `TessellationControl`, `TessellationEvaluation`, `Geometry`, `Task`, `Mesh`, `Fragment`, `Compute`, `RayTracing` x `UBO`/`SRV`/`UAV`); fixed-function bits follow `<Consumer><Role>` (`DispatchIndirect`, `RenderTargetWrite`); groups use `All<...>`.
- **`TranslateUsageChanges(buffer_changes, image_changes, images_out)`:** Allocation-free translation into one `rhi::GlobalBarrier` + layout-changing `rhi::ImageBarrier`s. Read-to-read transitions without layout change emit nothing; source access keeps write bits only; `Discard` transitions from `UNDEFINED`. `SampledImage` covers pre-rasterization, fragment, and compute (use `RayTracingShaderSRV` for RT).

## Placed Resources (`rhi::placement`, Vulkan Only)

Free functions in `ResourcePlacement.hpp` support memory aliasing for transient render-graph targets:

- **Queries:** `GetImageMemoryRequirements` / `GetBufferMemoryRequirements` run lock-free on the calling thread via `vkGetDevice*MemoryRequirements` (matching create-path flags and 32-byte BDA alignment; returns zeros on invalid create info).
- **Heaps:** `CreateMemoryHeap` allocates a dedicated `DEVICE_LOCAL` block (`ResourceType::Heap`; AND `MemoryTypeBits` across aliased resources; see `RHI-RES-07`).
- **Placed creates:** `CreatePlacedImage` / `CreatePlacedBuffer` require `GPUOnly` domain, verify alignment, bounds, and `MemoryTypeBits` (`InvalidPlacement` on failure), and bind without `VmaAllocation`. First write to any aliased image **must** use `Before = ImageUsageBits::Discard`.
- **Lifetime:** Heaps track live placed count (decremented when placed resources finish retiring). Destroying a heap with count > 0 fails with `HeapInUse`. Overlap is caller-managed; shutdown frees placed resources before heaps. `Copy*` produces an independent non-placed resource; `Map*` fails with `NotHostVisible`.

## Video Encode Resources (`rhi::video`, Vulkan Only) & NV12

Free functions in `ResourceContextVideo.hpp` (`CreateVideoImage`, `CreateVideoBuffer`) accept a caller-owned `VkVideoProfileListInfoKHR` (forward-declared, must stay alive until future is final). Plain create/copy/placed calls refuse video usages (`InvalidCreateInfo`). Fails with `UnsupportedUsage` on WebGPU or devices without a video encode queue.

| Usage Bit | Vulkan Usage | Stage / Access | Layout |
|---|---|---|---|
| `ImageUsageBits::VideoEncodeSource` | `VIDEO_ENCODE_SRC_BIT_KHR` | `VIDEO_ENCODE` / read | `VIDEO_ENCODE_SRC_KHR` |
| `ImageUsageBits::VideoEncodeDpb` | `VIDEO_ENCODE_DPB_BIT_KHR` | `VIDEO_ENCODE` / read+write | `VIDEO_ENCODE_DPB_KHR` |
| `BufferUsageBits::VideoEncodeDestination` | `VIDEO_ENCODE_DST_BIT_KHR` | `VIDEO_ENCODE` / write | None |

- **NV12 (`G8_B8R8_2Plane420` + `UNorm`):** Vulkan-only (`InvalidCreateInfo` on WebGPU). Automatically sets `MUTABLE_FORMAT` and `EXTENDED_USAGE`. Uses `Plane0` / `Plane1` aspects for plane views and `Color` aspect for non-disjoint barriers. Refuses default `ViewInfo`, initial data, uploads, fills, and copies (`UnsupportedCopy`); create per-plane views via `CreateImageView` (`R8` / `R8G8`).

## Image Views (`CreateImageView`)

Creates a lightweight `ResourceType::ImageView` entity (`ViewOf { Image }`, parent `ViewCount`, shared checks in `ImageViewChecks.hpp` across both backends):

- Parent must be a live, non-retiring image (`WrongResourceKind` for buffers/samplers/views).
- **Single-plane images:** Aspect `Color` or matching depth/stencil; no format override (single-plane creates do not set `MUTABLE_FORMAT`). Cube views require cube parent with 6 layers; cube-array views fail with `UnsupportedUsage`.
- **Multi-planar (NV12):** Either a plane view (`Plane0` + `R8` or `Plane1` + `R8G8`, checked against optimal-tiling format features) or a whole-image Vulkan Video view (`Color`/`None`, native format, full range, usage subset of `{VideoEncodeSource, VideoEncodeDpb}`).
- **Destroy:** Destroying a view retires only the view (waiting on parent's last transfer ticket, consumer timelines, and `after`). Destroying the parent image tags the image and all its views `Retiring` together and frees views before the image on retirement.

## Destroy, Retirement, Consumer Timelines & Budgets

- **Retirement tracking:** `DestroyResource` frees immediately only if no work can still touch the entity; otherwise it tags `Retiring` (causing subsequent calls to fail with `ResourceRetiring`) and waits for: (1) `LastTransferTicket`, (2) pending values of registered consumer timelines, and (3) optional explicit `after` `GpuWait` (`DestroyResource(res, after)` removes the need to call `Tick` between submit and destroy; semaphore must outlive the destroy future).
- **Waiting & `Tick`:** Register up to `k_MaxConsumerTimelines` (4) timelines (`RegisterConsumerTimeline` / `UnregisterConsumerTimeline`). Call `Tick(pending_values)` once per frame before recording so destroys issued during recording wait for that frame. `Wait` on a retiring destroy sends `CheckRetirementsMessage` immediately and every 100 µs (Debug builds print stalled timelines once on timeout > 0). Shutdown waits for the transfer queue and frees all pending retirements; callers must wait for their own consumer timelines first.
- **Counters (`Counters()`):** Relaxed atomics (`ResourceContextCounters`): messages, recorded/failed transfers, batches, timeline reads, staged bytes, retirements, `ContextPushesBlocked` (queue capacity 64; see `RHI-RES-08`), `FuturesLive`, `FutureTableFull`, `StagingRingStalls`, `StagingDedicatedUploads`, `StagingRingBytesInUse`, `TransferSetsRecorded`, `TransferBarriersRecorded`.
- **Memory budgets (`MemoryBudgets()`):** Lock-free atomics refreshed each `Tick` via `VK_EXT_memory_budget` (process-wide `UsageBytes` when available, VMA estimate with `FromExtension = false` otherwise).
- **Memory priority (`MemoryPriority`):** `Low = 0.25`, `Normal = 0.5` (default), `High = 1.0`. Fixed at creation (`Invalid` fails). `Low` and `High` use dedicated VMA pools per memory type (Vulkan `VK_EXT_memory_priority` hint; ignored on placed resources and WebGPU; see `RHI-RES-07`).

## WebGPU Backend

Single-threaded (`src/webgpu/ResourceContextImpl.*`), matching the Vulkan contract without worker or transfer threads (see `RHI-RES-09`):

- **Ordered `DeferredOp` FIFO:** When empty, creates without data complete immediately and uploads/copies within the tick byte budget execute immediately. Once non-empty, all subsequent writes, copies, and destroys enqueue in FIFO order to preserve call ordering.
- **Per-frame `Tick(pending_values, upload_time_slice)`:** Calls `instance.ProcessEvents()`, completes futures up to the `OnSubmittedWorkDone` serial (`SubmitFailed` on device loss), drains deferred ops in `<= 256 KiB` chunks (`k_UploadChunkBytes`), and registers a new completion callback if work ran.
- **Pacing & progress rule:** Bounded by `UploadBytesPerTick` (default `StagingRingSize / 4`, validated `0 < budget <= StagingRingSize` on both backends) and `upload_time_slice` (default `k_NoUploadTimeSlice`). When `upload_time_slice > 0`, always writes at least one chunk per tick so large ops never stall. Tracked by `UploadOpsDeferred`, `UploadTicksAtBudget`, `UploadTicksAtTimeSlice`.
- **Sync & non-blocking `Wait`:** `Completion()` returns `{ empty, serial, Submitted = true }` (no-op on WebGPU's single ordered queue). `Wait()` **never blocks** on WebGPU—poll futures after `Tick`.
- **Supported vs. unsupported:** Supports buffers, images, `CreateImageView` (mip/layer views), `ReferenceResource`, and ordered destroys. Fails with `UnsupportedUsage` / `UnsupportedCopy` on heaps/placed resources, `FillBuffer`, `Map*`/`Unmap*`, `CopyBuffer`/`CopyImage`, `SubmitTransferSet`, image copies, and video resources/NV12.
