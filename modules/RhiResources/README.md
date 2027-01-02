# RhiResources

`ResourceContext` creates and manages buffers, images and samplers, and moves data into them. Any thread can call
it. The context does the work on its own threads and returns a future at once.

## Threads and messages

- A call on `ResourceContext` becomes a message. The message goes onto an MWSR queue, and the call returns its future.
- The **worker thread** owns the EnTT registry and a VMA allocator. It validates each message, creates the objects,
  and writes host-visible data directly.
- The **transfer thread** owns its own allocator, the staging ring, command pools and timeline semaphore. It records
  and submits the uploads, fills and copies that device-local resources need, on the transfer queue. It sends a
  progress message back to the worker each time its completed ticket advances. That push never blocks.
- Every resource uses concurrent sharing across the queue families, so no ownership transfer exists.

## Futures

Each call returns one of three move-only types, declared in `ResourceFuture.hpp`:

| Type | Returned by | `Get()` |
|---|---|---|
| `rhi::ResourceFuture<GraphicsResource>` | `CreateBuffer`, `CreateImage`, `CreateSampler`, `CopyBuffer`, `CopyImage`, `ReferenceResource`, and the placement calls `CreateMemoryHeap`, `CreatePlacedBuffer`, `CreatePlacedImage` | The resource |
| `rhi::ResourceFuture<void*>` | `MapBuffer`, `MapBuffers` | The mapped pointer |
| `rhi::OperationFuture` | Every other call | None |

`State()`, `Error()`, `Completion()` and `IsDone()` never block. `ResourceContext::Wait(future, timeout_ns)` is the
blocking call. It returns the state at the end of the wait, so a state that is not `Complete` or `Failed` means a
timeout. Use `rhi::k_WaitForever` for no limit. A `Created` future sleeps on the transfer timeline, not in a spin.

| State | Means |
|---|---|
| `Invalid` | Default-constructed or moved from. |
| `Pending` | The worker has not processed the call yet. |
| `Created` | The object exists, so you can record commands that use it. Its transfer is still in flight. |
| `Complete` | The call is done, and its transfer finished on the GPU. |
| `Failed` | Permanent. `Error()` gives the `rhi::ResourceError`. |

### The description

`ResourceFuture<GraphicsResource>::Description()` returns a `ResourceDescription` (in `ResourceTypes.hpp`, which has
no Vulkan or RHI include). It holds the facts that never change after the create: the type, the domain, and for a
buffer the usage and the byte size that the caller asked for, and for an image the usage, the dimensions, the format,
the extent, the mip and layer counts and the sample count. Usage fields are the usage that the context really used,
so they include any bit that the context added (`TransferDestination` for initial data). For
an image, `InitialUsage` is the usage that the creating call left it in: `usage_after_upload` for `CreateImage` with
data, `copy_usage_after` for `CopyImage`, and `Invalid` for every other image (it has no defined contents yet). A
sampler has only `Type` set.

The description is valid in the `Created` and `Complete` states, as `Get()` is. The producer writes it in the same
call that stores the resource, before it publishes the state with a release store, so an owner that reads the state
with acquire sees the description. It takes no message, no lock and no wait. The description lives in an array beside
the slots, with the same index, so `FutureSlot` stays one cache line.

The context tracks no usage after the creating call. Whoever hands the resource on states its usage at that time.
`CopyBuffer` and `CopyImage` name the new resource after its source, with the suffix `_copy`.

`rhi_resource_types` is a CMake interface target for these plain types. It links `foundation` and no RHI, and
`bootstrap_assert_no_rhi` accepts it. `rhi_resources` links it publicly.

### Referencing a live resource

`ReferenceResource(resource)` returns a new future that names a resource that already exists. Why it exists: Loom's
`Graph::Supply` takes a `ResourceFuture<GraphicsResource>&&`, so after Loom takes the future of a create, the owner has no
future left to supply the same image again (to an old graph after an undo, or to a new graph after an edit). One future
per cached artifact is not an answer either, because the table holds 4096 slots. A reference gives a fresh future for
each supply.

- **Ownership does not move.** The creator still destroys the resource. Releasing a reference future does nothing to the
  resource. A reference is a name, not a share, so the creator must not destroy the resource while a graph still uses it.
- **No transfer.** The future completes at once, with no ticket, so `Completion()` returns a null wait. `Get()` is the
  resource that the context stored, with the same handles as the one you passed. The worker builds it from its registry
  and not from your copy, so a field that you changed (a wrong `DeviceAddress`, for one) does not come back.
- **One slot for each live future.** Each reference holds one slot of the future table until its future is released. A
  caller that keeps many references keeps that many slots.
- **The usage rule.** `Description()` holds the facts of the create call: the type, the domain, the usage that the context
  created the resource with, the size, the format and the extent. `InitialUsage` is always `Invalid`, even for an image
  that a create call uploaded. The context tracks no usage, so the supplier states the usage of the resource at the time
  that it supplies it.
- **Failures.** `StaleResource` for a destroyed or stale handle. `ResourceRetiring` when a destroy is queued or waits for
  the GPU. `WrongResourceKind` for a memory heap. This holds on both backends. A view works too (see "Image views"): its
  description is the facts of its image, with the format of the view and the type `ImageView`.

### The future table

A future holds no heap object. It is a pointer to its context's `FutureTable` and a slot index. The table is one
array of `ResourceContextCreateInfo::MaxFutures` slots (default `k_DefaultMaxFutures`, 4096), allocated at
`Initialize`. Each slot is 64 bytes, one cache line: an atomic word with the state, the error and two flag bits,
the ticket, the `GraphicsResource`, and the mapped pointer.

- **Allocation.** The free slots form a Treiber stack: a lock-free linked list whose head is one 64-bit atomic. The
  head packs a 32-bit tag above the 32-bit slot index, so that a pop that read a stale head fails its
  compare-exchange (the ABA problem). Each free slot stores the index of the next free slot.
- **A full table.** Slot 0 is never free. It is `Failed` with `FutureTableFull` from `Initialize` on. When the stack
  is empty, the call gets slot 0, sends no message, and returns at once. The `FutureTableFull` counter goes up. The
  call does not block, because a caller that waits for a slot can wait on itself.
- **Ownership handoff, with no lock.** Two parties touch a live slot: the owner (the future) and the producer (the
  worker or the transfer thread). The last one to finish frees the slot.
  - The owner's destructor sets the `Released` bit with `fetch_or`. If the state it replaced was final, the owner
    frees the slot.
  - The producer writes each state with a compare-exchange loop. If the state it wrote is final and `Released` was
    already set, the producer frees the slot.
  - The two operations are on the same atomic word, so exactly one of them sees the other's write. A future that you
    drop while its upload is on the GPU is safe: the transfer thread frees the slot when the upload completes.
- **No generation.** A future is move-only, and one future owns one slot. No second future can name a slot after it
  is freed, so a stale-slot check has nothing to catch.

**Lifetime rule:** destroy every future before the `ResourceContext` that made it. The table lives in the context.

`FuturesLive` counts the slots in use, including slots whose future was dropped but whose call is still in flight.

### Errors

`rhi::ResourceError` says why a future failed. `rhi::ToString` gives the name. The resolve step returns
`StaleResource`, `WrongResourceKind` or `ResourceRetiring`. A create returns `DescriptorTableFull` when the descriptor table has no free slot. The create checks return `InvalidCreateInfo` or
`UnsupportedUsage`, and a create returns `MisalignedDeviceAddress` when the driver breaks the address alignment. The transfer checks return `MissingTransferUsage`, `InvalidFillRange`, `CopySizeMismatch`,
`CopyShapeMismatch`, `UnsupportedCopy`, `InvalidUsageTransition`, `TooManyWaits`, `InvalidWait`, `WaitOnHostWrite` or
`InvalidRegion`. A transfer set adds `InvalidTransferSet` and, in debug builds, `RangeHazard`. `CreateImageView` returns
`InvalidCreateInfo`, `UnsupportedUsage` or `ViewCreationFailed` (see "Image views").
The placed creates return `InvalidPlacement`, and a destroy of a heap that still has
placed resources returns `HeapInUse`. A video create returns `UnsupportedUsage` for a device with no video encode queue, and
a plain create with a video usage returns `InvalidCreateInfo`. The transfer thread returns `StagingFailed`, `RecordingFailed` or
`SubmitFailed`. The timeline calls return `InvalidTimeline`, `TimelineAlreadyRegistered`, `NoFreeTimelineSlot` or
`TimelineNotRegistered`.

## Validation happens on the worker, once

Each message that takes a `GraphicsResource` from a caller resolves it first (`resolveBuffer`, `resolveImage`,
`resolveResource`). The resolve step checks two things:

1. The entity is alive in the registry.
2. The API handle in the `GraphicsResource` is the handle that the registry stores for that entity.

The second check catches a stale `GraphicsResource`. EnTT's 32-bit entity has a 12-bit version, which wraps after
4096 reuses of one index. The handle comparison is a second, independent answer.

The usage checks (transfer source, transfer destination, alignment) also run on the worker, before a message reaches
the transfer system.

With `DeviceAddressesEnabled`, every buffer that has a shader storage usage gets a `GraphicsResource::DeviceAddress`,
placed buffers included. The caller names no extra usage. Other buffers (uniform, index, staging) get one only with
`DeviceAddress` usage. The address is valid until the buffer retires. `GpuStage` turns the flag on when the device has the
`bufferDeviceAddress` feature, and `ResourceContext::DeviceAddressesEnabled` returns it. Without the flag, a buffer with `DeviceAddress` usage fails with `UnsupportedUsage`, because the
allocator then has no device address support, and VMA asserts on such a buffer.

Every device address is a multiple of `k_DeviceAddressAlignment` (32, the largest std430 alignment). Cooked shaders promise the std430
alignment on each access through a pointer, and a base address that breaks the promise is undefined behavior with no message.
Vulkan ties the address only to the driver's own alignment, which is 16 on an RTX 4080 and can be less. So the context does three things:

- `BufferMemoryAlignment` raises the alignment of the memory offset, for VMA and for placed buffers.
- `GetBufferMemoryRequirements` returns the raised alignment, and a placed create at another offset fails with `InvalidPlacement`.
- The create reads the final address, because the driver chooses where the memory starts. A wrong address frees the buffer and fails the
  future with `MisalignedDeviceAddress`, in every build.

`AddressBenchmark` (`tests/integration_tests`) times bound buffers against addresses. On an RTX 4080 (2026-12-24), a load through a Slang
`Ptr` costs about the same as a bound load. That needs the local Slang patch that Lodestone's README lists (shader-slang/slang#15384):
without it Slang marks a `float4` load `Aligned 4`, and it costs up to 3.9 times as much when the data is in cache.

The usages that need a device feature that the context does not enable are refused in all cases for now: every
acceleration structure, micromap, shader binding table, transform feedback and generated commands bit on a buffer, and
`FragmentDensityMapRead` on an image. `ShadingRateRead` is not refused, and its extension is the caller's to enable.

## Names

The create infos carry `Name` as a `std::string_view`. `CreateSampler` takes its name from `SamplerCreateInfo::Name`. `ResourceContext` copies the name into the message on the
calling thread, into a fixed 64-byte `DebugName` (63 chars and a length byte), so the caller's string only has to live until the call returns. Names
longer than 62 characters are truncated. Views, samplers and allocations are named after their resource, with a
suffix such as `_image_view`. Names reach Vulkan only when validation is on.

## Maps and readbacks

**Do not map in a loop of map, wait, copy, unmap, wait.** Each wait is a round trip to the worker thread. Choose by how often
the buffer is used:

| The buffer is | Do this |
|---|---|
| Used more than once (a readback every N steps, a parameter buffer) | Create it with `ResourceCreationFlags::PersistentlyMapped`. Map it once, and keep the future and its pointer. Never unmap it. |
| Used once, one of many | `MapBuffers`, `WaitAll`, every `memcpy`, then `UnmapBuffers`. |
| Used once, alone | `MapBuffer` and `UnmapBuffer`. |

A repeated readback, with `PersistentlyMapped` staging buffers:

```cpp
// once, after the staging buffers exist
resources.MapBuffers(ranges, maps);
const bool mapped = resources.WaitAll(maps, k_TimeoutNs) == rhi::FutureState::Complete;

// each time: start every copy, wait once, then read
for (size_t index = 0u; index < sources.size(); ++index)
{
    copies[index] = resources.CopyBufferContents(sources[index], ranges[index].Buffer, afterGraph);
}

if (resources.WaitAll(copies, k_TimeoutNs) == rhi::FutureState::Complete)
{
    // memcpy from each maps[index].Get()
}
```

- **Wait for the copy before you read.** A map does not wait for the GPU. You can ask for the map before the copy is done, but
  the bytes are valid only when the future of the copy is `Complete`.
- **One message for each batch.** `MapBuffers` fills one future for each range, so each pointer and each error is separate, and
  one bad range fails alone. `UnmapBuffers` has one future. It unmaps every good range, and fails with the first error.
- **You can drop the future of an unmap.** Nothing waits for a flush, so the next submit needs no wait for it.
- **Every mappable buffer is host-coherent** (`RequiredBufferMemory`). So no map, unmap or host write flushes or invalidates. On a device
  with no memory type that is both cached and coherent, host reads are slower. Desktop GPUs have one.

## Host-visible writes are not ordered against the GPU

`SetBufferData` on a host-visible buffer copies the data at once and reports `Complete`. Nothing orders that write
against GPU work that reads the buffer. If a frame in flight reads the buffer, the GPU sees a race. Keep one copy of
per-frame data for each frame in flight, and write only the copy that no submitted frame uses.

## Failures

- `Initialize` returns a `ResourceContextError`. On failure it starts no thread, and the context stays uninitialized.
- A transfer that cannot get its staging range or buffer fails with `StagingFailed`. An upload of 0 bytes also fails with it. One that cannot get its command pool or
  command buffer fails with `RecordingFailed`. Neither asserts.
- A failed submit fails every future in that batch with `SubmitFailed`. The transfer thread then waits for the transfer
  queue to go idle and signals the timeline from the host, so that later tickets and waiters do not stall.
- `TransferSetupFailed`: the transfer system could not create its timeline semaphore or a command pool.

## Transfers and tickets

The transfer system has one timeline semaphore. Every transfer gets a **ticket**, a value on that timeline.

1. The worker validates the message, then issues the next ticket (`++lastIssuedTicket`). It puts the ticket in the
   future's slot, sets the future to `Created`, and records the ticket on every entity that the transfer reads or
   writes (`LastTransferTicket`). Then it pushes the message to the transfer thread. This is the only path into the
   transfer system.
2. The transfer thread records transfers into a batch. It has 4 batches, each with its own command pool and one
   command buffer, and each holds at most 64 transfers. An ordering barrier goes before each transfer, so two
   transfers to one resource run in the order they were issued.
3. A submit signals the timeline to the highest ticket in the batch. Tickets increase in issue order, so one signal
   completes every transfer at or below it. A ticket that failed before recording is still signaled, by the next
   batch or by an empty submit, so that the timeline never has a gap.
4. Each loop of the transfer thread reads the timeline counter once (`vkGetSemaphoreCounterValue`). It retires every
   batch at or below that value and sets those futures to `Complete`. When no batch is ready, it sleeps until the
   oldest batch finishes or a new message arrives (see "How a message wakes the transfer thread"). When nothing is in
   flight, it blocks on its queue.

A consumer on another queue uses `Completion()`, which returns an `rhi::GpuWait`:

| Field | Value |
|---|---|
| `Semaphore` | The transfer timeline. |
| `Value` | The ticket. Wait for this value in your own submit. 0 means that the call made no transfer. |
| `Submitted` | True once the batch with this ticket was submitted. Before that, a GPU wait on the ticket can block forever. |

`Wait` on the CPU waits for the state to leave `Pending`, then for the ticket on the timeline, then for the final
state. Only the transfer thread writes the final state of a transfer. A future makes no Vulkan object of its own.

### How a message wakes the transfer thread

A thread cannot sleep on a semaphore and on a queue at the same time. So the transfer thread sleeps on two timelines
with `VK_SEMAPHORE_WAIT_ANY_BIT`: the transfer timeline, and a wake timeline that the host signals.

1. Before it sleeps, the thread stores the next wake value in `requestedWakeValue`. Then it checks the queue once more.
2. `pushAndWake` pushes the message, then reads `requestedWakeValue`. When it is not 0, it exchanges it to 0 and signals
   that value. A fence on each side guarantees that the push sees the request, or that the thread sees the message.
3. After the sleep, the thread also exchanges the value to 0. When it gets the value back, nobody signals it, and the next
   sleep uses it again. When it gets 0, a push took it, so the thread waits for that signal before it goes on.

There is no lock, and only one thread at a time pushes. A push to a thread that is awake costs one atomic load more. On an
RTX 4080, a transfer that arrives while a batch is in flight is submitted after about 80 to 100 µs. The earlier version
polled with a 0.5 ms timeout, which took 0.6 to 1 ms.

## The staging ring

An upload to a device-local resource copies its bytes into host-visible memory first. The transfer thread owns one
buffer for this, the staging ring. It is mapped for the life of the context, so an upload makes no buffer.

- **Size.** `ResourceContextCreateInfo::StagingRingSize` sets the size in bytes. The default is
  `k_DefaultStagingRingSize`, 64 MiB. A size below `k_MinStagingRingSize`, 1 MiB, makes `Initialize` return
  `InvalidCreateInfo`.
- **Ranges.** `RingAllocator<uint64_t>` (`foundation/include/containers/RingAllocator.hpp`) hands out byte ranges in
  FIFO order. It touches no memory and uses no lock, because only the transfer thread calls it. Each range has the
  ticket of its transfer as a tag. A range never wraps: when it does not fit at the end of the ring, the allocator skips
  the end and starts at offset 0. A ring with no live range restarts at offset 0.
- **One range for each transfer.** The transfer thread sums the staged size of all pieces of the transfer, and takes one
  range for them. A buffer upload packs its pieces in the range, and each piece lands at its own `DestinationOffset` in
  the destination. The range starts on a multiple of 16. An image upload starts each piece on a multiple of the least common multiple of the
  texel block size and 4. That value is not always a power of two. RGB32F has a 12-byte texel, so the allocator aligns
  with a modulo and not with a mask.
- **Release.** `pollCompletion` calls `ReleaseThrough` with the completed ticket. This frees every range whose tag is at
  or below it. The transfer thread signals a ticket that failed too, so the range of a failed transfer comes back.
  A transfer that waits on a timeline keeps its range until its ticket completes. The uploads behind it fill the ring
  and wait. If that wait is never signaled, a full ring blocks the transfer thread for good: the inbound wait rule
  (the caller submits the signal) prevents it, as it does for held batches.
- **A full ring stalls the transfer thread.** When a range does not fit, the thread polls the timeline once. If that
  frees nothing, it counts one stall (`StagingRingStalls`). Then it submits the recording batch, because the oldest
  ranges can belong to transfers that are recorded and not submitted. It waits for the oldest batch in flight, polls,
  and tries again. Each retry waits for one more batch, so the loop ends when the ring is empty. An empty ring always
  fits a range of at most `StagingRingSize` bytes.
- **An upload that is larger than the ring** cannot fit, so it gets a staging buffer of its own. The buffer is freed
  when the batch of the transfer retires. This counts in `StagingDedicatedUploads`. Chunking is not built.
- **Flush.** The thread calls `vmaFlushAllocation` for the range after it writes it. This does nothing on coherent
  memory.
- **Shutdown.** The ring buffer is freed after the last batch retires, with the allocator.

## Image usage handoff and inbound waits

The context does not track the layout of an image. It cannot know what other queues do to the image after a
transfer. The caller knows the last GPU use of the image, so the caller says it in every transfer call.

A transfer on an existing image takes an `rhi::ImageUsageTransition`, which has two fields:

| Field | Means |
|---|---|
| `Before` | The usage of the image on the GPU just before the transfer runs. |
| `After` | The usage that the image must have after the transfer. |

The usages are `ImageUsageBits`, the same words as `ResourceBarriers` uses. No Vulkan type is in the public calls.
The worker derives both layouts from the usages with `ImageLayoutOfUsage` (the context's `ImageLayoutFromUsageBits` is a
cast of it). The transfer thread uses the layouts as they come.

- **A new image.** The only source of `UNDEFINED` is a new image. `CreateImage(info)` makes an image with no data.
  `CreateImage(info, initial_data, usage_after_upload)` uploads from `UNDEFINED` and leaves the image in the layout of
  `usage_after_upload`. The context adds `TransferDestination` to the create usage.
- **An existing image.** `SetImageData`, `CopyImageToBuffer`, `CopyBufferToImage` and `CopyImageContents` take the
  transition for each image side. `CopyImage` takes the transition of the source and the resting usage of the new
  image. The new image starts from `UNDEFINED`.
- **Buffers.** `CopyBufferContents` is for two buffers. It fails with `WrongResourceKind` when a side is an image.
  `CopyBuffer` fails with `WrongResourceKind` for an image, and `CopyImage` fails with it for a buffer.
- **Discard.** `ImageUsageBits::Discard` as `Before` says that the old contents of the image do not matter. The
  transition starts from `UNDEFINED`. A barrier from `TranslateUsageChanges` gets no source stage and no source access. The
  caller must still order the transfer after earlier work on other queues, with inbound waits or with its own
  semaphores. A `Discard` upload that covers only part of the image leaves the rest of the image undefined. `Discard`
  is valid only as `Before` of an image that the transfer writes, and only alone. A transfer that reads the image needs
  defined contents. As `After`, as `Before` of a copy source, combined with another bit, in a create usage, or as
  `usage_after_upload`, it fails: with
  `InvalidUsageTransition` for the transitions, and with `InvalidCreateInfo` for a create call. On WebGPU (a future
  backend) a copy needs no layout, so `Discard` becomes a no-op there.

**Choose `Before` with care.** If `Before` does not match the layout that the image is in on the GPU, the barrier of the
transfer starts from the wrong old layout. Validation reports it at the submit.

The checks run on the worker, before the transfer exists. `Before` and `After` must each be non-zero. Each must be a
subset of the usage that the image was created with. Otherwise the future fails with `InvalidUsageTransition`. The
check stops a usage that gives a layout that validation rejects later, far from the cause.

### Inbound waits

A transfer can wait for GPU work on another queue. `SetBufferData`, `SetImageData`, `FillBuffer`, `CopyBuffer`,
`CopyImage`, `CopyBufferContents`, `CopyBufferRegions`, `CopyImageToBuffer`, `CopyBufferToImage`, `CopyImageContents`,
`CopyBufferToImageRegions`, `CopyImageToBufferRegions`, `CopyImageRegions` and `SubmitTransferSet` take
`std::span<const rhi::TransferWait> waits` as their last parameter. An empty span means no wait. The create calls,
the map and unmap calls and `DestroyResource` take none.

Each `rhi::TransferWait` has a `Semaphore` (a timeline) and a `Value`. The transfer does not start on the GPU until the
timeline reaches every value. A call takes at most `rhi::k_MaxTransferWaits` (4) waits. The message stores them in a
fixed array, so no heap memory is used.

**The caller owns this rule: an inbound wait must name a value whose signal is already submitted, or will be submitted
by work that does not wait for this transfer.** The context does not check it. If the rule is broken, the GPU can
deadlock: the transfer waits for a frame, and the frame waits for the transfer. The render graph will check the rule. A
signal from the host is also a submitted signal.

The calls fail in these ways:

| Error | Cause | Where it fails |
|---|---|---|
| `TooManyWaits` | More than 4 waits. | On the calling thread, before any message exists. The future is `Failed` when the call returns. |
| `InvalidWait` | A wait with a null semaphore or a value of 0. | On the worker. |
| `WaitOnHostWrite` | A wait on `SetBufferData` of a host-visible buffer. | On the worker. The worker writes that memory at once, and a wait would block the worker thread. |

`CopyBuffer` with `copy_contents` false makes no transfer, so it ignores its waits.

### The own-batch rule, and what it does not fix

A queue runs the commands of one submit in order, and a semaphore signal waits for all commands that were submitted
before it. So a blocked transfer would hold every transfer in its batch. To protect the transfers issued before it, a
transfer with waits goes in a batch of its own:

1. The transfer thread submits the open batch, if it holds a transfer. It does not submit an empty batch.
2. It records the waiting transfer alone in a fresh batch.
3. It submits that batch at once. Each wait is in `pWaitSemaphoreInfos`, with the all-transfer stage. When two waits
   name the same semaphore, only the larger value is used.
4. The batch signals its ticket as usual. Completion and retirement do not change.

The rule does not help the transfers issued **after** the waiting one. They go in later batches, and their signals come
after the blocked batch on the same queue. They cannot complete before the wait is released. The tickets stay in order,
which the completion code needs. A second transfer queue would remove this limit. It is not built.

### Regions

A transfer can move part of a buffer, and a box of texels of an image.

Buffers:

- **`DestinationOffset`.** Each `RhiBufferResourceData` piece has a `DestinationOffset`, the byte offset in the
  destination buffer where the piece starts. A call with several pieces gives each piece its own offset, because the
  context does not pack them. The bytes between the pieces do not change. A host-visible destination is written at
  once, at each offset. A device-local destination gets the pieces packed in staging, and each copy command has the
  `DestinationOffset` of its piece. A one-piece call at offset 0 writes from the start of the buffer.
- **`CopyBufferRegions`.** It takes a span of `BufferCopyRegion` (`SourceOffset`, `DestinationOffset`, `Size`) and
  copies each range on one transfer, so the call has one ticket. The regions go into one heap block for the call.
  The source and the destination can be the same buffer. A host-visible destination still goes through the transfer
  queue, because the source is on the GPU.
- **Limits.** One call takes from 1 to `k_MaxTransferRegions` (256) regions. Every offset and size is a multiple of 4.
  Every range is inside its buffer. A copy has no region of size 0. No two destination ranges of a call overlap, for
  copies and for upload pieces. In a copy inside one buffer, no source range overlaps a destination range either.
- **All or nothing.** The worker checks every region before it issues the ticket. One bad region fails the whole call
  with `InvalidRegion`, and nothing is recorded or written. These are input checks, so they stay in release builds.
  A call with no region, or with more than 256, fails on the calling thread.
- **`CopyBufferContents`** is the one-region case. The worker builds the region `{ 0, 0, source size }`. It still fails
  with `CopySizeMismatch` when the source is larger than the destination, and it does not apply the multiple-of-4
  rule, so a buffer of any size copies whole.
- **`CreateBuffer`** with initial data checks its pieces as `SetBufferData` does. A bad piece fails the create with
  `InvalidRegion`, and the worker destroys the buffer before it writes or stages anything.

Images:

- **Boxes.** An `ImageRegion` is a mip level, a range of layers, a texel offset (`X`, `Y`, `Z`) and an extent (`Width`,
  `Height`, `Depth`). Every extent and the layer count are above 0. An image that is not 3D has `Z` of 0 and `Depth` of
  1. `RhiImageResourceData` takes the same box, so `SetImageData` and the initial data of `CreateImage` can write a
  rectangle inside a mip level. `Depth` of 0 in a piece means the depth of the mip level, and a piece with no offset and
  the extent of the mip level writes the whole mip level, as before. The texels of a piece are tightly packed, layer
  after layer.
- **Three calls.** `CopyBufferToImageRegions` and `CopyImageToBufferRegions` take a span of `BufferImageRegion`: a
  `BufferOffset`, a `BufferRowTexels` and `BufferImageRows` (0 means tightly packed, as in Vulkan), and the box.
  `CopyImageRegions` takes `ImageCopyRegion`: the box of the source, and a destination with its own mip level, base
  layer and offset. The extent and the layer count come from the source box. The regions of a call go into one heap
  block and onto one transfer, as for buffers. A buffer and image copy of a depth and stencil image uses the depth
  aspect.
- **One image on both sides.** `CopyImageRegions` accepts the same image as source and destination. No two boxes may
  touch the same texels of the same subresource, a source box included, and `src_usage` must equal `dst_usage`. The
  image is in one layout during the copy, so the transfer thread uses `GENERAL` for it.
- **`Before` and `After` describe the touched subresources only.** The transfer thread groups the boxes by mip level,
  and merges the layer ranges that overlap or touch. It records one barrier for each merged range, before the copy and
  after it, in one `vkCmdPipelineBarrier2` for up to 256 ranges. The other mip levels and layers keep their layout, so
  they can be in another layout, or in use. After `CreateImage` with initial data, the subresources that no piece
  wrote are still `UNDEFINED`.
- **`Discard`.** `Discard` as `Before` throws away the whole subresource. Every box of the call must then cover its whole
  mip level, or the call fails with `InvalidRegion`. A create call is not checked: the new image has no contents.
- **Checks.** The worker checks every region before the ticket. Beyond the buffer rules, a call fails with
  `InvalidRegion` for an extent or a layer count of 0; a mip level, a layer range or a box outside the image; a
  block-compressed box that starts off a block edge, or that ends off one and not on the edge of the mip level; a
  buffer offset that is not a multiple of the staging alignment of the format; a row length or an image height that is
  below the box or not a multiple of the block size; a box whose last texel block is outside the buffer (or outside
  the bytes of an upload piece), counted with overflow-safe arithmetic; two boxes that overlap in the destination
  image of one call; and no piece in `SetImageData`. Two images of a `CopyImageRegions` call need the same aspect, the
  same texel size and the same compression, or the call fails with `CopyShapeMismatch`.
- **The whole-resource calls** are the same path. `CopyBufferToImage` and `CopyImageToBuffer` are one region of mip 0
  with every layer. `CopyImageContents` and `CopyImage` are one region for each mip level. Each still fails with
  `CopyShapeMismatch` for images of another shape. They skip the check of the buffer footprint: the caller sizes the
  buffer, as before. They now transition mip 0 only (or each mip level that they copy), and not the whole image.

### In-frame copies

In-frame copies are not for this API. A readback of the target of the current frame is work for the render graph. It
records the copy on its own command buffer. The copy calls of the context are for work outside a frame.

## Transfer sets

A transfer set is many transfers that the caller already ordered, submitted as one transfer. The render graph builds
one from its DAG. A single call costs one message, one future slot, one ticket, one staging range and one ordering
barrier. A set costs one of each, and its barriers are for each range, not for each transfer.

`SubmitTransferSet(const TransferSetDesc& set, std::span<const rhi::TransferWait> waits)` takes:

- **Ops.** A `TransferSetOp` is one region of one transfer. Its `Kind` says what it does (`UploadBuffer`, `UploadImage`,
  `FillBuffer`, `CopyBuffer`, `CopyBufferToImage`, `CopyImageToBuffer`, `CopyImage`), and the doc comment of
  `TransferOpKind` says which fields each kind reads. The region is one member, `Region`, a
  `std::variant<BufferCopyRegion, BufferImageRegion, ImageCopyRegion>`, so an op stores one region and not three.
  `Kind` decides the alternative:

  | Kinds | `Region` holds |
  |---|---|
  | `UploadBuffer`, `FillBuffer`, `CopyBuffer` | `BufferCopyRegion` |
  | `UploadImage`, `CopyBufferToImage`, `CopyImageToBuffer` | `BufferImageRegion` |
  | `CopyImage` | `ImageCopyRegion` |

  The worker checks that `Region` holds the alternative of the `Kind` before it reads any region, and fails the set with
  `InvalidTransferSet` when it does not. A caller that wants many regions of one resource gives many ops. An op never
  reads and writes one resource: a copy inside one buffer or one image goes through `CopyBufferRegions` or
  `CopyImageRegions`.
- **Ranges.** `RangeEnds` lists the end index of each range. The values rise, each range has at least one op, and the
  last value is the op count. The ops of one range are independent, so the transfer thread records them with no barrier
  between them. The ranges run in order, and each range sees the writes of the ranges before it.
- **Data.** One byte span for all uploads. The context copies it once, on the calling thread. `UploadBuffer` reads its
  bytes at `SourceOffset` of its `BufferCopyRegion`, and `UploadImage` reads its texels at `BufferOffset` of its
  `BufferImageRegion`. The transfer thread
  stages the whole span as one transfer does today: in the staging ring, or in a buffer of its own when it is larger
  than the ring. A set with no upload stages nothing.

The call makes two heap allocations on the calling thread, one for the ops and the range ends and one for the data, and
none for each op. At most `k_MaxTransferSetOps` (256) ops are allowed, so that one set cannot hold the transfer thread
for long.

### One future, one ticket

A set has one future and one ticket. Every resource that an op reads or writes gets that ticket as its
`LastTransferTicket`, so a destroy of any of them waits for the whole set. `Completion()` returns the ticket of the set.
The set counts as one transfer in `TransfersRecorded`, and in the 64 transfers of a batch.

### All or nothing

The worker checks every op before it issues the ticket, with the rules of the single call for that op: the kind of
resource, the transfer usages, the usage transitions, the region rules (`InvalidRegion`), and `Discard` that must cover
whole mip levels. The first bad op decides the error, and nothing is recorded. These errors are new for sets:

| Error | Cause | Where it fails |
|---|---|---|
| `InvalidTransferSet` | No op, more than 256 ops, or range ends that are not valid. | On the calling thread. |
| `InvalidTransferSet` | An op of an invalid kind, an op whose `Region` does not hold the alternative of its kind, or an upload whose bytes are not inside the data. | On the worker. |
| `InvalidTransferSet` | A destination in host-visible memory, or a copy that reads and writes one resource. | On the worker. |
| `RangeHazard` | Two ops of one range that write one resource, or that read and write one resource. | On the worker, in debug builds only. |

Sets are device side only. Host data goes through `SetBufferData`. A fill range must be non-empty, inside the buffer, and
a multiple of 4 in offset and size (`InvalidFillRange` for the multiple, and `InvalidRegion` for the rest). A set has no
whole-size fill. `TooManyWaits` and `InvalidWait` work as they do for every other call.

### The hazard validator

In a debug build (no `NDEBUG`), the worker checks each range before it issues the ticket. It writes the resource of each
read and each write into a fixed array of at most 512 entries, sorts it, and fails with `RangeHazard` when a resource
appears twice and one of the two appearances is a write. The rule is for each resource. Two writes to disjoint regions
of one buffer are still a hazard, because the graph's DAG would have put such ops in different ranges. The check
compares the answer of the graph with an independent one. It is a validator and not a defensive check, so a release
build does not run it. Two reads of one resource are no hazard.

### Recording

The transfer thread records a set as follows. The ordering barrier of a single transfer goes first. Then, for each range:

1. One `vkCmdPipelineBarrier2` with the layout transition of every image that the range touches, from the layout of
   `Before` to the transfer layout. A transition covers the touched subresources only. The transitions of one image
   with the same layouts and role merge their layer ranges, so that no subresource is in two barriers of one call. A range
   with no image has no such barrier.
2. The copies and fills of the range, each as one command, with no barrier between them.
3. One `vkCmdPipelineBarrier2` with the transition of every image from the transfer layout to the layout of `After`, and
   a memory barrier from transfer writes to later transfer reads and writes. The next range sees the writes of this
   range through it. The last range has no memory barrier, because the ordering barrier of the next transfer covers it.

That is two barrier calls for each range with an image, and not about three for each transfer. Recording allocates
nothing beyond the staging: the arrays are on the stack. `TransferBarriersRecorded` counts these calls (the ordering
barrier is not counted), and `TransferSetsRecorded` counts the sets.

### Usages from range to range

The context is stateless. An image that is in two ranges gets its usages from each op, so the `Before` of the later op
must be the `After` that the earlier op gave. The context does not check it, as it does not check the `Before` of any
single call. A wrong `Before` shows as a validation error at the submit.

### Batching and waits

A set without waits goes into the open batch as one entry. A full batch is submitted first. A set with waits takes a
batch of its own, as a single transfer with waits does: the open batch is submitted first, and the batch of the set is
submitted at once. The waits follow the inbound wait rule of the single calls, and the own-batch rule does not help the
transfers issued after the set, as before.

## Usage bits and barriers

`BufferUsageBits` and `ImageUsageBits` (`RhiResourceFlags.hpp`) name how a resource is used. They are the create usage,
and they are the words of a barrier. The names follow one rule, for both enums: a shader bit is `<Stage>Shader<Kind>`
(`ComputeShaderUAV`), a fixed-function bit is `<what uses it><role>` (`DispatchIndirect`, `RenderTargetWrite`), and a
group is `All<...>` (`AllShaderStorage`). The stages come in one order: `Vertex`, `TessellationControl`,
`TessellationEvaluation`, `Geometry`, `Task`, `Mesh`, `Fragment`, `Compute`, `RayTracing`. The kinds are `UBO`, `SRV` and
`UAV`. Transfer bits are `TransferSource` and `TransferDestination` for buffers and images both. The video bits
(`VideoEncodeSource`, `VideoEncodeDpb`, `VideoEncodeDestination`) are in the section "Video encode resources".

`ResourceBarriers.hpp` translates a change of usage into the RHI's barrier types. It is a static library,
`rhi_resource_barriers`, that links only `rhi_types` and `rhi_resource_types`, so code with no RHI (Loom's core) can call
it. It has no Vulkan include, and it records nothing: the caller records the result with `rhi::CommandBuffer::Barrier`.

- `TranslateUsageChanges(buffer_changes, image_changes, images_out)` returns one `rhi::GlobalBarrier` and the number of
  image barriers that it wrote into `images_out`. Buffer changes, and image changes that keep their layout, merge into
  the global barrier. An image change that changes the layout gives one `rhi::ImageBarrier` with the caller's range.
  It allocates nothing. `images_out` needs room for one barrier per image change.
- A change whose before and after usage both only read, with the same layout, gives nothing. The source access of every
  barrier keeps only write accesses, because a read makes nothing available. The source stages stay: a write after a
  read needs that execution dependency.
- `Discard` as the before usage starts from `UNDEFINED`, with no source stage and no source access. A before usage that
  has no layout and is not `Discard` starts no layout change, because it does not say where the image is.
- `StagesOfUsage`, `AccessesOfUsage` and `ImageLayoutOfUsage` give the parts. Each usage bit has a row in a table in
  `ResourceBarriers.cpp`, and a bit with no row (`DeviceAddress`, `Discard`) adds nothing. `SampledImage` names the
  pre-rasterization, fragment and compute stages, and not a ray tracing stage: a ray tracing caller uses
  `RayTracingShaderSRV`.

The context stores no usage and no layout. Every result is a function of the before and after usage that the caller
gives.

## Placed resources

Placed resources let two buffers or images share the same memory (aliasing). The render graph uses them for transient
targets whose lifetimes do not overlap. The calls are free functions in `ResourcePlacement.hpp`, namespace
`rhi::placement`. They are for the Vulkan backend only: WebGPU has no heaps and no memory placement, and its backend
aliases memory by reusing whole textures. `ResourceContext.hpp` has no placement call. It only declares the functions
as friends, so that they can reach the impl.

### Queries

`GetImageMemoryRequirements` and `GetBufferMemoryRequirements` return a `MemoryRequirements` (`Size`, `Alignment`,
`MemoryTypeBits`). They run on the calling thread with `vkGetDeviceImageMemoryRequirements` and
`vkGetDeviceBufferMemoryRequirements`. They send no message and take no lock, so a graph can pack offsets while it
compiles. The create path and the query both call `ToVkImageCreateInfo` or `ToVkBufferCreateInfo`, so the answer is for
the object that the create makes. Pass the usage that you create with. A create info that `CreateImage` refuses (an
extent of 0, an invalid format, a buffer size of 0) gives all zeros.

### Heaps

`CreateMemoryHeap` allocates one block of device-local memory. The worker calls `vmaAllocateMemory` with
`VMA_MEMORY_USAGE_UNKNOWN`, the required flag `DEVICE_LOCAL`, and the dedicated-memory flag. The AUTO usages cannot be
used, because VMA asserts when it does not know what the memory is for. A dedicated allocation starts at offset 0 of its
own `VkDeviceMemory`, so the offsets that you give are offsets into real device memory. The heap is a `GraphicsResource`
with `ResourceType::Heap`. A size or a `MemoryTypeBits` of 0 fails with `InvalidCreateInfo`. To make one heap for
several resources, AND their `MemoryTypeBits` together.

### Placed creates

`CreatePlacedImage` and `CreatePlacedBuffer` take a create info and a `Placement` (`Heap`, `Offset`). There are no
initial data overloads. The domain must be `GPUOnly`, or the future fails with `InvalidCreateInfo`.

On the worker:

1. The heap is resolved. A stale, retiring or non-heap resource fails as it does for any other call: `StaleResource`,
   `ResourceRetiring` or `WrongResourceKind`.
2. The context creates the raw `VkImage` or `VkBuffer`, and reads its real memory requirements.
3. It checks three things: the offset is a multiple of the alignment, the offset and the size are inside the heap, and the
   memory type of the heap is in `MemoryTypeBits`. A failure destroys the raw object and fails with `InvalidPlacement`.
4. It binds the memory with `vmaBindImageMemory2` or `vmaBindBufferMemory2` at the offset. It does not use
   `vmaCreateAliasingImage2`, because that call asserts on a bad placement and these checks must answer first.
5. Views, the sampler, names and the registry components follow the normal create path. A placed entity has a `PlacedIn`
   component and no `VmaAllocation`.

A placed resource has no data and no defined layout. **The first write of a placed image must use `Before =
ImageUsageBits::Discard`.** After another resource used the same memory, the old layout is meaningless, and a `Discard`
starts the transition from `UNDEFINED`. The inbound ordering is the same transfer queue, so the ordering barrier of the
transfer covers the hazard between two aliasing images that use the transfer system. Work on other queues needs the
caller's semaphores or inbound waits.

`CopyBuffer` and `CopyImage` of a placed resource make a normal resource with its own allocation, not another placed
one. `MapBuffer` and `UnmapBuffer` on a placed buffer fail with `NotHostVisible`.

### Placement count and HeapInUse

The heap counts its placed resources. The count goes up when a placed resource is created. It goes down when the placed
resource is **freed**, after its retirement, and not when its destroy is requested, because the GPU can use the memory
until then. `DestroyResource` on a heap with a count above 0 fails with `HeapInUse`, and the heap stays alive and
usable. A heap with a count of 0 goes through the normal destroy and retirement, and its free calls `vmaFreeMemory`.
A placed resource frees only its Vulkan object and its views, because `vmaDestroyImage` and `vmaDestroyBuffer` destroy
only the Vulkan object when the allocation is null. At shutdown the context frees every placed resource before any heap.

### Overlap is not checked

The context does not check which placements overlap. Overlap is the purpose of aliasing. The caller owns the lifetimes:
the GPU must be done with one aliasing resource before the next one is used, and the next one must start with a
`Discard` write.

## Video encode resources

The video module encodes frames with the video encode queue. It needs three kinds of resource: an NV12 image that the
encoder reads (the source frame), NV12 images that the encoder writes and reads back (the decoded picture buffer, DPB),
and a host-visible buffer that the encoder writes the bitstream to. The calls are free functions in
`ResourceContextVideo.hpp`, namespace `rhi::video`, and `ResourceContext` befriends them as it does for the placement
calls. They are for the Vulkan backend only. The WebGPU backend fails them, and every video usage bit, with
`UnsupportedUsage`.

- `CreateVideoImage(context, create_info, profiles)` and `CreateVideoBuffer(context, create_info, profiles)` take the same
  create infos as `CreateImage` and `CreateBuffer`, and no initial data. `profiles` is a `VkVideoProfileListInfoKHR`. The
  header forward-declares it, so it includes no Vulkan header.
- **The caller owns the profile list.** The message carries a pointer, and the worker puts it in the pNext chain of
  `VkImageCreateInfo` or `VkBufferCreateInfo`. The context does not copy the chain. The list must stay alive until the
  future is final.
- **A plain create refuses a video usage.** Vulkan needs the profile list for a resource with
  `ImageUsageBits::VideoEncodeSource`, `ImageUsageBits::VideoEncodeDpb` or `BufferUsageBits::VideoEncodeDestination`.
  `CreateImage`, `CreateBuffer`, the copy calls and the placed creates fail with `InvalidCreateInfo` for those usages.
- **The sharing list.** Every resource is shared across the graphics, compute and transfer families. A video create adds the
  video encode family to that list for that resource only, with no duplicate. No other resource has it. The family comes
  from `Device::GetQueueFamilyIndices().VideoEncode`, and the context stores it when `GetVideoEncodeQueueCount()` is above 0.
  A video create on a device with no encode queue (the three video extensions are `Wanted`, so a device can lack them)
  fails with `UnsupportedUsage` and makes nothing.

### Video usage bits

| Bit | Vulkan usage | Barrier stage | Barrier access | Layout |
|---|---|---|---|---|
| `ImageUsageBits::VideoEncodeSource` | `VK_IMAGE_USAGE_VIDEO_ENCODE_SRC_BIT_KHR` | `VK_PIPELINE_STAGE_2_VIDEO_ENCODE_BIT_KHR` | video encode read | `VK_IMAGE_LAYOUT_VIDEO_ENCODE_SRC_KHR` |
| `ImageUsageBits::VideoEncodeDpb` | `VK_IMAGE_USAGE_VIDEO_ENCODE_DPB_BIT_KHR` | the same stage | video encode read and write | `VK_IMAGE_LAYOUT_VIDEO_ENCODE_DPB_KHR` |
| `BufferUsageBits::VideoEncodeDestination` | `VK_BUFFER_USAGE_VIDEO_ENCODE_DST_BIT_KHR` | the same stage | video encode write | none |

The RHI enums (`rhi::PipelineStage`, `rhi::Access`, `rhi::ImageLayout`) have no video names, and they hold the Vulkan
values. `ResourceBarriers.cpp` therefore casts the Vulkan values, and the barrier tests check them against the Vulkan
constants. `ImageLayoutOfUsage` checks the video bits before the attachment and shader bits, so a usage word with a video
bit names the video layout. A barrier with the video encode stage is valid only in a command buffer for a queue that
supports video encode, so the video module records those barriers on its own queue. The video write access is in the
write mask, so a source access mask keeps it.

### NV12

`ImageComponentFormats::G8_B8R8_2Plane420` with `ImageDataType::UNorm` is `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` (NV12): a
full size 8-bit luma plane, and a half size plane of interleaved 8-bit chroma pairs. Only the Vulkan format table has a
row for it. A WebGPU image of this format fails with `InvalidCreateInfo`, because the table has no row.

- **Flags.** An image with a multi-planar format always gets `VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT` and
  `VK_IMAGE_CREATE_EXTENDED_USAGE_BIT`, so that a view of one plane has the usage of its plane format (storage on `R8` or
  `R8G8`) and not the usage of NV12. There is no flag for it in `ImageCreateInfo`.
- **Aspects.** `ImageAspectFlags::Plane0` and `Plane1` map to `VK_IMAGE_ASPECT_PLANE_0_BIT` and `_1_BIT`, for the range of a
  barrier and for the callers that make a plane view. A barrier on a non-disjoint multi-planar image names the color aspect.
- **No default view.** `ImageCreateInfo::ViewInfo` on a multi-planar image fails with `InvalidCreateInfo`. The plane views
  come from `CreateImageView`, one for each plane aspect (see "Image views"). Destroying the image retires them too.
- **No uploads, fills or copies.** The upload and copy paths do not know plane aspects. `CreateImage` with initial data on
  a multi-planar format fails with `InvalidCreateInfo`. `SetImageData`, `CopyImage` with contents, the copy calls with an
  image side, and the image ops of a transfer set fail with `UnsupportedCopy`. A caller that needs the bytes of a plane
  records its own `vkCmdCopyImageToBuffer` with the plane aspect (the test `VideoPlaneTest` shows it).
- **`ReferenceResource`** works for video resources as for any other.

## Image views

`CreateImageView(image, view_info)` makes a view of a live image. The view is its own resource, as a heap or a sampler is:
`Get()` has type `ImageView`, the view in `VkViewHandle` and the image in `VkHandle`. It has its own entity and its own
`VkImageView`, and it owns no memory. Why it exists: Loom's NV12 pass needs an R8 view of plane 0 and an R8G8 view of plane
1 of one image, with storage usage, and later mip-range and layer-range views. Loom makes one view for each epoch of the
parent image, so a view is cheap and many views of one image are normal use.

`ImageViewCreateInfo` names the view type (empty means the dimension of the image, as an array when the view has more than
one layer), the component mapping, the `Range` (aspect, mips, layers), a `FormatOverride` and a `Usage`. `ImageHandle` is
not read: the image comes from the call. `Usage` is the usage of the view, a subset of the usage of the image, and it goes
into `VkImageViewUsageCreateInfo`. Empty means the usage of the image.

**The checks.** The worker makes them before it makes anything (`ImageViewChecks.hpp`, the same code on both backends):

- `image` must be a live image that is not retiring. A view, a buffer or a sampler fails with `WrongResourceKind`. A view
  of a view is refused for this reason.
- The range must be inside the image, and a count of 0 is invalid. A 3D image has one layer for a view.
- The aspect. A multi-planar image takes `Plane0` or `Plane1`, one plane for each view, or a whole-image view (below). A
  single-plane image takes `Color`, or the depth and stencil aspects that its format has, and no plane.
- The format. A plane view needs the format of its plane: R8 for plane 0 and RG8 for plane 1 of NV12. The table is in
  `ImageViewChecks.cpp`, and a later multi-planar format adds one row. A plane view that names no format fails too: say
  the plane format. **A single-plane image takes no format override.** An override of a different format needs the
  mutable-format flag on the image, and no public create path sets that flag for a single-plane image (only a
  multi-planar format gets it), so a differing override fails with `InvalidCreateInfo`.
- A whole-image view of a multi-planar image is for Vulkan Video picture resources (`imageViewBinding`): aspect `Color`
  (or `None`), the image's own format, the full mip and layer range, and an explicit usage of only `VideoEncodeSource`
  and `VideoEncodeDpb`. Anything else fails with `InvalidCreateInfo`. Storage fails because the multi-planar format has no
  storage support, and sampling fails because it needs a YCbCr conversion, which the context does not make.
- The usage must be non-empty and a subset of the usage of the image. A plane view must also have the features that its
  usages need on the plane format (`vkGetPhysicalDeviceFormatProperties2`, optimal tiling), and a usage that a plane format
  never has (video encode) fails: `UnsupportedUsage`.
- The view type must fit the image (1D, 2D and 3D views for images of that dimension, a layer count of 1 for a type that
  is not an array, cube views only on an image that has a cube view of its own, with 6 layers). A cube array view fails with
  `UnsupportedUsage`, because it needs the `imageCubeArray` feature, which the context does not check.
- Vulkan can still refuse the view: `ViewCreationFailed`.

**The hierarchy.** It is one level, in the worker's registry, and it uses the pattern of `PlacedIn` and
`MemoryHeap::PlacementCount`. The view entity has `ViewOf { Image }`, and the image has `ViewCount`. The count goes up when
a view is made, and down when the objects of a view are freed, because the GPU can use a view until then. There is no usage
state: the link is ownership, not tracking.

**Destroy.**

- **A view alone.** `DestroyResource(view)` retires the view with the normal rule: the consumer timelines, the `after`
  wait, and the last transfer ticket of its image (a transfer to the image can still be in flight). The image keeps
  working, and a second view can be made.
- **The image and its views.** `DestroyResource(image)` tags the image and every view of it `Retiring` at once (one scan of
  the `ViewOf` entities, skipped when `ViewCount` is 0), so every later call that names one of them fails with
  `ResourceRetiring`, and after the retirement with `StaleResource`. The image gets one retirement entry. When it retires,
  it frees the `VkImageView` of every view first, and then the image. `ResourcesRetired` counts every entity that was freed.
- **A view destroyed before its image.** The view keeps its own entry. When the image retires first, it frees the view, and
  the entry of the view finds that its entity is gone, and only completes its future. Nothing is destroyed twice. The image
  entry is made later than the entry of the view, so it waits for at least the same timeline values. It also waits while
  the entry of one of its views waits for an `after` wait that the GPU has not reached, because an entry holds one `after`
  wait only.
- **Shutdown** frees the views before the images.
- A copy, an upload, a transfer set and `CreateImageView` itself refuse a view with `WrongResourceKind`.

**WebGPU.** `CreateImageView` makes the view with `Texture::CreateView`, with the same checks, so mip and layer views work.
A multi-planar image cannot exist there, so there is no plane view. The view `Usage` is checked but not passed to the
browser. The components are the same. A destroy of the image that waits in the operation queue tags its views `Retiring`
too, and when the destroy runs, its views go with it.

## The descriptor table (bindless)

With `DescriptorTableEnabled`, the context has one descriptor set that holds every image view and every sampler that a shader can read. A
shader gets a number, the handle, and not a binding. `GpuStage` turns the table on when the device has every feature in
`rhi::bindless::k_RequiredFeatures`. Vulkan 1.3 requires none of them, and `mutableDescriptorType` is an extension feature.

- **Slots.** A view with sampled or storage usage gets `GraphicsResource::ViewSlot`, and a sampler gets `SamplerSlot`. No flag is
  needed. An image has the slot of its own view, and a view from `CreateImageView` has another one. 0 means no slot.
- **Handles.** `SampledHandle`, `StorageHandle` and `SamplerHandle` turn a slot into the 8 bytes that a shader reads as a
  `DescriptorHandle`. Do not compute one yourself: the index depends on the profile.
- **Layouts.** A sampled image must be in the layout of `SampledImage` (`ImageLayout::ReadOnly`, where an upload leaves it), and a storage image in
  the layout of a UAV (`General`). Validation does not report a wrong layout here, GPU-assisted validation included, and NVIDIA ignores it.
- **No slot** for a view of depth and stencil together. A view with a swizzle has no storage descriptor.
- **Binding it.** `rhi::bindless::GetDescriptorTable` (`ResourceDescriptorTable.hpp`, Vulkan only) returns the set and its layout. Both live as
  long as the context. The profile `spirv-modern-mutable` reads it at set 3: samplers at binding 0, images at binding 2.

**Never wait for an upload to draw.** Each frame, look at `State()` of the create. Until it is `Complete`, give the shader another handle: the
parent tile, a view of coarser mips, or `k_PendingTextureHandle` (grey). The submit must still wait on the `Completion()` of each upload that it
reads. That wait makes the data visible to the queue, and it holds nothing, because its value was already reached.

**Before you destroy a texture,** remove its handle from everything that a shader can read. The slot stays as it is until the resource retires. Then
the worker writes a filler into it and puts it at the back of the free list, so a stale handle shows the filler for a long time.

| Handle | The shader sees |
|---|---|
| Zeros, or a stale handle | A magenta and black checkerboard, in the shape that the slot had: 2D, 2D array, cube or 3D |
| `k_PendingTextureHandle` | Mid-grey, 2D. It means "on its way". It is wrong as a height |
| The storage handle of a resource with no storage slot | Nothing: a write is ignored. This needs `nullDescriptor` |
| A stale sampler handle | A linear sampler that repeats |

- The table has `DescriptorViewSlots` (65,536) and `DescriptorSamplerSlots` (1,024). A create that finds it full fails with
  `DescriptorTableFull`, and makes nothing. The counters `DescriptorViewsInUse` and `DescriptorSamplersInUse` say how full it is.
- The worker alone takes slots, returns them and writes descriptors, so the table has no lock.
- `Initialize` makes the fillers and waits for their upload.
- Shaders: write `nonuniform(handle)` for a handle that differs between invocations. `NonUniformResourceIndex` on the index of the buffer that
  holds the handle does nothing, and no message says so.
- GPU-assisted validation reports neither a storage handle that is read as a texture, nor a handle that is read with the wrong shape (SDK 1.4.363).
- WebGPU has no table. Each handle is zeros there, and the `wgsl` profile binds its textures.

## Destroy and retirement

`DestroyResource` does not free at once when the GPU can still use the resource. The destroy records:

- the last ticket that touches the entity, while that ticket is above the completed ticket;
- the pending value of each registered consumer timeline, while that value is above the timeline's completed value;
- the `after` wait of `DestroyResource(resource, after)`, while the counter of its semaphore is below its value.

When nothing is recorded, the objects are freed at once. Otherwise the entity gets a `Retiring` tag and goes into
the retirement list. The resolve functions refuse a retiring entity, so every later call that names it fails. The
worker checks the list after each message, and frees an entry when all its values have passed. The destroy's future
completes only when the objects are freed.

`DestroyResource(resource)` covers only the pending values that the last `Tick` reported. A submit that `Tick` has not
reported yet is not covered, so the rule for that overload is: call `Tick` after the submit, before the destroy, on the
same thread. `DestroyResource(resource, after)` removes the rule. `after` is an `rhi::GpuWait`: a timeline and a value.
The worker stores it with the retirement entry, and frees the resource only when `vkGetSemaphoreCounterValue` of the
semaphore is at least the value. The semaphore does not need to be registered. Use the value that your last submit
signals. A null semaphore or a value of 0 fails the future with `InvalidWait`, and the resource stays alive and usable.
The worker reads the counter of each such entry after every message it processes, so a `Tick` or any other call frees
the resource soon after the GPU passes the value. The semaphore must live until the destroy future completes.

**Waiting for a destroy.** The worker sleeps on its queue, so it does not see the GPU pass a value. `Wait` on a retiring
destroy therefore sends a `CheckRetirementsMessage` at once and then every 100 µs. The worker reads the timelines and frees
what is ready, so the wait needs no `Tick`. A destroy that nobody waits for is freed by a later `Tick`. A loop that only
reads `State()` sends no message, so use `Wait` there.

The context worker does not wait on the timelines itself, and it has no wake timeline: many threads push to its queue, and
each push to a sleeping worker would pay about 25 µs for the signal. A timed wait is worse. On Windows with an RTX 4080, `vkWaitSemaphores` with any timeout up to
1 ms returns after 1 to 2 ms, and each message that arrives in that time would wait for it. A create and its `Wait` take
about 8 µs.

A value that no submit signals still holds its destroy. When a `Wait` on such a destroy times out, a debug build prints the
resource and each timeline, with the value that it needs and the value that it has. It prints once for each destroy. A
timeout of 0 is a poll and prints nothing.

At shutdown, `Destroy` waits for the transfer queue, then frees every entry in the list. The owner must wait for its
own timelines before it destroys the context.

## Consumer timelines and Tick

A consumer timeline is a timeline semaphore that a user of the resources signals, such as the renderer's frame
timeline. At most `k_MaxConsumerTimelines` (4) can be registered.

- `RegisterConsumerTimeline` adds one. The future fails with `TimelineAlreadyRegistered` or `NoFreeTimelineSlot`.
- `Tick` is the owner's per-frame call. It gives the pending value of each timeline: the value that the work recorded
  from now on signals at the latest. Call it before you record a frame, so that a destroy issued during recording
  waits for that frame. The worker reads each registered counter once per `Tick`, then frees what is ready.
  `CheckRetirementsMessage` is the only other message that reads them.
- `UnregisterConsumerTimeline` removes one. Call it only after the GPU passed every value you gave for it. Every
  retirement stops waiting on that timeline. You can destroy the semaphore when the future completes.

The context does not read a consumer timeline on its own. Without `Tick`, a retirement that waits on one is freed only
when a thread waits for its destroy.

## Counters

`Counters()` returns `ResourceContextCounters`. Each value is a relaxed atomic, so together they are not one snapshot.
They count messages, recorded and failed transfers, submitted batches, timeline counter reads (transfer and
consumer), staged bytes, retired and pending retirements, pushes that blocked on a full queue, live futures, and
calls that found the future table full. Three counters are for the staging ring: `StagingRingStalls`,
`StagingDedicatedUploads`, and `StagingRingBytesInUse` (the bytes between the oldest live range and the end of the
newest, as of the last poll of the timeline). Two counters are for transfer sets: `TransferSetsRecorded` and
`TransferBarriersRecorded`. The tests use them to prove that completion costs one counter read per loop,
not one per future, and that every future slot comes back.

The context queue holds 64 messages. A push to a full queue blocks until the worker takes one. The 64 comes from the
queue's 128-bit exit CAS, which has a 64-bit mask of completed writes. `ContextPushesBlocked` shows how often a call
blocked.

## Memory budget

`MemoryBudgets()` returns the heap budgets that the last `Tick` published. The worker publishes them once for each
`Tick`. Only the worker thread can query the allocator, because the allocator is externally synchronized. The caller
reads the values from atomics, so the call takes no lock and does not block. The values of the heaps are read one
after another, so they do not form one snapshot. `HeapCount` is 0 before the first `Tick`.

The boot stages ask for `VK_EXT_memory_budget` as a Wanted extension, so a device without it still creates. The
worker asks the driver for the budget only when the device has the extension. With the extension, `UsageBytes` is the
usage of the whole process: both allocators and all other memory use. Without the extension, VMA estimates the usage
from its own allocations, and `FromExtension` is false.

## Memory priority

`BufferCreateInfo::Priority`, `ImageCreateInfo::Priority` and `MemoryHeapCreateInfo::Priority` tell the driver what to keep on the
GPU when the memory of all processes does not fit. With `VK_EXT_pageable_device_local_memory`, the driver moves memory to the host
by itself, the lowest priority first.

| `MemoryPriority` | Value | Use |
|---|---|---|
| `Low` | 0.25 | Distant streamed tiles, caches, data that is cheap to load again |
| `Normal` (default) | 0.5 | Everything else. The same value as memory with no priority |
| `High` | 1.0 | Render targets and simulation state that every frame touches |

- **The driver moves whole memory blocks, not resources.** VMA gives each block in its default pools the priority 0.5, and it
  ignores the priority of a resource inside one. So `Low` and `High` have their own VMA pools, one per memory type, made on
  first use. The first `Low` or `High` resource of a type allocates a new block (32 MiB on the RTX 4080).
- A placed resource ignores its own priority, because the heap is the memory.
- The priority is fixed at the create. `Invalid` fails the create with `InvalidCreateInfo`.
- It is a hint. It does nothing on WebGPU, or on a device without `VK_EXT_memory_priority`.

## WebGPU backend

The WebGPU backend (`src/webgpu/ResourceContextImpl.hpp/.cpp`) obeys the same five contract rules as the Vulkan
backend, with no worker thread and no transfer thread:

- **One thread, no worker.** Every `ResourceContext` call runs on the calling thread. Creates with no initial data do
  not touch the GPU queue and complete at once.
- **One ordered operation queue.** Deferred operations (buffer uploads, image uploads, buffer-to-buffer copies, and
  destroys) share one FIFO queue (`std::deque<DeferredOp>`). When the queue is not empty, every call that writes to the
  GPU queue or destroys a resource goes to the back of the queue. When the queue is empty, an upload or copy that fits
  in the remaining byte budget of the current tick runs at once on the GPU queue. This preserves call order without
  per-resource tracking: a copy queued after a deferred upload sees the uploaded bytes, and a destroy queued after a
  deferred upload runs only after the upload's writes have reached the GPU queue.
- **`Tick` once per frame.** The application must call `Tick` once per frame. `Tick` is the only place where deferred
  work moves forward:
  1. It calls `instance.ProcessEvents()` and reads the shared completion record updated by `queue.OnSubmittedWorkDone`.
     Every in-flight future whose serial is at most the completed serial transitions to `Complete` (or fails with
     `SubmitFailed` if the callback reported a non-success status such as device loss).
  2. It resets the per-tick byte budget and drains the deferred operation queue in chunks of at most 256 KiB
     (`k_UploadChunkBytes`), splitting buffer uploads on 4-byte boundaries and image uploads on whole block rows.
  3. If any work was written to the GPU queue during the tick (either during `Tick` or by immediate calls since the
     previous `Tick`), it registers one `queue.OnSubmittedWorkDone` callback for the current serial and advances the
     serial. Each callback captures a `std::shared_ptr<CompletionRecord>` by value and never touches the context, so
     destroying the context with callbacks in flight is safe.
- **Two limits and the progress rule.** Upload work in `Tick` is bounded by two independent limits and stops at the
  first limit reached:
  - **Byte budget:** `ResourceContextCreateInfo::UploadBytesPerTick` (default `k_DefaultUploadBytesPerTick`,
    `k_DefaultStagingRingSize / 4`). `Initialize` fails with `InvalidCreateInfo` when `UploadBytesPerTick` is 0 or
    above `StagingRingSize` (validated on both Vulkan and WebGPU; Vulkan otherwise ignores the field). Images, buffers
    and buffer copies all count against the budget; destroys cost 0.
  - **Time slice:** `Tick(pending_values, upload_time_slice)` stops draining when `upload_time_slice` has elapsed on
    `MonotonicNanoseconds()`. The one-argument `Tick(pending_values)` forwards `k_NoUploadTimeSlice` and uses the byte
    budget only. A time slice of 0 or less stops all upload progress for that tick (and logs once per context in debug
    builds). Choose `UploadBytesPerTick` for steady staging memory pressure and pass the remaining frame time as
    `upload_time_slice` so slow frames and mobile devices yield on time.
  - **Progress rule:** when the deferred queue is not empty and `upload_time_slice > 0`, `Tick` writes at least one
    chunk before checking the time slice, and an operation larger than the whole byte budget still writes one chunk per
    tick. No operation ever stalls. `UploadOpsDeferred`, `UploadTicksAtBudget` and `UploadTicksAtTimeSlice` report which
    limit controls the device.
- **Serials, `Completion()`, and `GpuWait`.** Each tick that writes to the GPU queue has a monotonically rising serial
  (starting at 1). When an operation's writes reach the GPU queue, the context calls `SetTransferring(slot, serial)`
  and `SetSubmitted(slot)`, moving the future to `Created`. `future.Completion()` returns a `GpuWait` with an empty
  timeline handle, `Value = serial`, and `Submitted = true`. Because WebGPU has a single queue that executes
  submissions in order, a consumer on WebGPU needs no semaphore wait and treats `GpuWait` as a no-op.
- **`Wait` does not block.** On WebGPU, `ResourceContext::Wait` never blocks: it returns the future's current state at
  once, whatever timeout was passed. On the web, blocking the main thread prevents the browser event loop from
  delivering GPU callbacks. On WebGPU, poll the future after `Tick`. `Wait` does not block.
- **Image views.** `CreateImageView` works (mip and layer views, see "Image views"). A destroy of an image also destroys
  its views, and a view destroyed alone is queued behind the earlier operations like any destroy.
- **Destroy rule.** WebGPU keeps buffers and textures alive until submitted queue work that uses them finishes, so a
  destroy needs only queue order. When the deferred queue is empty, `DestroyResource` destroys the WebGPU object and
  completes at once; otherwise it is queued behind earlier operations, and the entity gets a `Retiring` tag at that moment. The resolve functions refuse a tagged entity with `ResourceRetiring`, as the Vulkan backend does, so a later write, copy or second destroy of the resource fails at once. `DestroyResource(resource, after)` still
  validates `after` (failing with `InvalidWait` if the semaphore is null or the value is 0), and then behaves the same
  as the plain destroy because WebGPU has one ordered queue.
- **Unsupported calls today.** Heaps and placed resources (`CreateMemoryHeap`, `CreatePlacedBuffer`,
  `CreatePlacedImage`), `FillBuffer`, the map and unmap calls, `CopyBuffer`, `CopyImage`, `SubmitTransferSet`, and
  image copy operations (`CopyImageToBuffer`, `CopyBufferToImage`, `CopyImageContents`, and their region variants) fail
  at once with `UnsupportedUsage` (or `UnsupportedCopy` for non-buffer `CopyResourceContentsMessage`). The video creates
  (`rhi::video::CreateVideoImage` and `CreateVideoBuffer`) and the three video usage bits fail with `UnsupportedUsage`
  too. `ReferenceResource` works on WebGPU.
