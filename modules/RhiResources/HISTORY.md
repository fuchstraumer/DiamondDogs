# RhiResources: Architecture History, Measurements & Tradeoffs

Topic-indexed record of hardware measurements, rejected designs, and implementation rationale extracted from `README.md`. Read [`README.md`](README.md) first for the current API contract.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| RHI-RES-01 | Futures | Decided | 64-byte cache-line `FutureSlot`, ABA-tagged Treiber stack, permanent slot 0 `FutureTableFull`, lock-free `Released` bit handoff, side-array `ResourceDescription` | `FutureTable`, `FutureSlot`, `ResourceDescription`, `k_DefaultMaxFutures` |
| RHI-RES-02 | DeviceAddress | Measured | RTX 4080 `AddressBenchmark` (2026-12-24): Slang `Ptr` matches bound buffers only with `Aligned 4` fix (3.9x cache penalty without); enforced 32-byte alignment | `k_DeviceAddressAlignment`, `MisalignedDeviceAddress`, `AddressBenchmark` |
| RHI-RES-03 | Threading | Measured | `VK_SEMAPHORE_WAIT_ANY_BIT` wake timeline cut RTX 4080 submit latency from 0.6-1 ms to 80-100 us; why worker thread never waits on timelines | `requestedWakeValue`, `pushAndWake`, `CheckRetirementsMessage` |
| RHI-RES-04 | StagingRing | Decided | Non-power-of-two modulo alignment for 12-byte RGB32F texels, FIFO full-ring stall flush loop, dedicated overflow buffer instead of chunking | `RingAllocator`, `StagingRingStalls`, `StagingDedicatedUploads` |
| RHI-RES-05 | Transfers | Caveat | Own-batch rule isolates earlier transfers from inbound waits, but later transfers still serialize behind a blocked wait on one transfer queue | `TransferWait`, `k_MaxTransferWaits`, `pWaitSemaphoreInfos` |
| RHI-RES-06 | TransferSet | Decided | 2 barrier calls per range vs ~3 per transfer, stack-only recording, Debug-only `RangeHazard` independent DAG validator | `SubmitTransferSet`, `RangeHazard`, `TransferBarriersRecorded` |
| RHI-RES-07 | VMA / Memory | Decided | Dedicated `VMA_MEMORY_USAGE_UNKNOWN` heaps + `vmaBind*Memory2` (avoiding VMA asserts); separate `Low`/`High` priority VMA pools (32 MiB RTX 4080 blocks) | `CreateMemoryHeap`, `CreatePlacedImage`, `MemoryPriority` |
| RHI-RES-08 | Queue / Registry | Decided | 64-entry MWSR context queue (128-bit exit CAS mask); EnTT 12-bit version wrap (4096 reuses) caught by API handle comparison | `ContextPushesBlocked`, `resolveResource` |
| RHI-RES-09 | WebGPU | Decided | Teardown-safe `shared_ptr<CompletionRecord>`, 256 KiB chunked drain, byte-budget + time-slice progress guarantee, non-blocking `Wait` | `k_UploadChunkBytes`, `UploadBytesPerTick`, `UploadOpsDeferred` |

---

## Futures & Memory Layout

### [RHI-RES-01] `FutureTable` Cache-Line Layout, Treiber Stack & Lock-Free Release
- **Design:** Each `FutureSlot` is exactly 64 bytes (one cache line) storing an atomic state/error/flags word, the transfer ticket, the `GraphicsResource`, and the mapped pointer. `ResourceDescription` lives in a parallel array indexed by the same slot index so `FutureSlot` does not spill across cache lines.
- **Allocation:** Free slots live in a lock-free Treiber stack whose 64-bit atomic head packs a 32-bit ABA tag above the 32-bit slot index. Slot 0 is never pushed to the free list; it stays permanently `Failed` (`FutureTableFull`) so full-table callers never block (blocking could deadlock a caller waiting on itself).
- **Lock-free ownership handoff:** The future destructor sets `Released` with `fetch_or`; the producer transitions states with a CAS loop. Because both touch the same atomic word, exactly one side sees both `Released` and a final state and frees the slot. Move-only futures own one slot exclusively, so no generation counter is needed.

---

## Device Addresses & Benchmarks

### [RHI-RES-02] `AddressBenchmark` (2026-12-24, RTX 4080) & 32-Byte BDA Alignment
- **Problem:** Vulkan guarantees only driver-chosen buffer alignment (16 bytes on RTX 4080, potentially lower elsewhere), while cooked shaders rely on 32-byte `std430` alignment for pointer accesses. Misaligned bases cause silent UB.
- **Fix:** `BufferMemoryAlignment` and `GetBufferMemoryRequirements` raise alignment to `k_DeviceAddressAlignment = 32`, placed creates validate offsets against it (`InvalidPlacement`), and post-create checks verify the driver-returned address in every build (`MisalignedDeviceAddress`).
- **Benchmark (`AddressBenchmark`, RTX 4080, 2026-12-24):** Loads through Slang `Ptr` match bound-buffer loads only with the local Slang patch listed in Lodestone's README (`shader-slang/slang#15384`). Without that patch, Slang emits `Aligned 4` on `float4` loads, costing up to **3.9x** as much when data is cache-resident.

---

## Threading, Wake Latency & Timelines

### [RHI-RES-03] Transfer Wake Timeline vs. Worker Thread Sleep Tradeoff
- **Transfer thread wake (`VK_SEMAPHORE_WAIT_ANY_BIT`):** A single thread cannot sleep on both a Vulkan timeline semaphore and an MWSR queue. The transfer thread sleeps on the transfer timeline plus a host-signaled wake timeline (`requestedWakeValue` exchanged with fences so either `pushAndWake` sees the request or the thread sees the message; zero locks, single producer).
  - **Measured (RTX 4080):** Transfer arriving while a batch is in flight submits in **~80–100 us**, down from **0.6–1.0 ms** under the earlier 0.5 ms polling timeout.
- **Why the worker thread does not wait on timelines:** Many threads push to the worker queue; a wake timeline would pay ~25 us per host signal on every sleeping-worker wake. Timed `vkWaitSemaphores` is worse: on Windows with an RTX 4080, any timeout up to 1 ms returns after **1–2 ms**, stalling incoming messages (whereas a normal create + `Wait` takes **~8 us**). Instead, `Wait` on a retiring destroy sends `CheckRetirementsMessage` immediately and every 100 us.

---

## Transfers, Staging Ring & Transfer Sets

### [RHI-RES-04] Staging Ring Alignment & Overflow Policy
- **Modulo alignment:** Image upload staging offsets must align to `lcm(texel_block_size, 4)`. Because `RGB32F` has a 12-byte texel (not a power of two), `RingAllocator` aligns with modulo arithmetic rather than bitmasks.
- **Full-ring recovery:** When a range does not fit, the transfer thread polls the timeline once; if nothing frees, it increments `StagingRingStalls`, flushes the currently recording batch (whose ranges may hold the tail), waits on the oldest in-flight batch, and retries until the ring drains.
- **Large uploads:** Uploads larger than `StagingRingSize` allocate a temporary dedicated staging buffer (`StagingDedicatedUploads`), freed when the batch retires. Multi-chunk streaming over the ring is intentionally not built yet.

### [RHI-RES-05] Inbound Wait Own-Batch Rule & Head-of-Line Limit
- **Rationale:** Because a Vulkan queue executes commands in submission order and signals only after all prior commands finish, a transfer carrying `TransferWait`s would delay every unrelated transfer in its batch. Flushing the open batch and submitting the waiting transfer alone protects all transfers issued **before** it.
- **Known limitation:** Transfers issued **after** the waiting transfer still serialize behind it on the single transfer queue so tickets remain monotonic. Removing that head-of-line block requires a second transfer queue (not built).

### [RHI-RES-06] `TransferSet` Barrier Reduction & Debug `RangeHazard` Validator
- **Barrier savings:** Single transfers pay one message, future, ticket, staging range, and ~3 barriers each. `SubmitTransferSet` pays one of each for the whole DAG and records **2 `vkCmdPipelineBarrier2` calls per image-touching range** (pre-transfer layout transitions merged across contiguous layer ranges + post-transfer layout transitions and inter-range transfer memory barrier), using stack-only arrays during recording.
- **Validator vs. defensive check:** In non-`NDEBUG` builds, the worker writes up to 512 resource read/write entries per range onto the stack, sorts them, and rejects duplicate entries with any write (`RangeHazard`). Even disjoint buffer sub-ranges fail because the render graph DAG should have placed them in separate ranges. Compiled out of Release builds because it validates an independent derivation rather than untrusted external input.

---

## VMA, Placed Resources & Memory Priority

### [RHI-RES-07] VMA Constraints for Placed Heaps & Priority Pools
- **Memory heaps:** `CreateMemoryHeap` allocates with `VMA_MEMORY_USAGE_UNKNOWN`, `DEVICE_LOCAL`, and dedicated-memory flags because VMA asserts under `VMA_MEMORY_USAGE_AUTO` when the resource type is unknown. Dedicated allocations start at offset 0 of their own `VkDeviceMemory`.
- **Placed binding:** `CreatePlacedImage` / `CreatePlacedBuffer` create raw Vulkan objects, check alignment/bounds/memory-type bits, and bind with `vmaBindImageMemory2` / `vmaBindBufferMemory2` instead of `vmaCreateAliasingImage2` (which asserts on invalid placements before returning an error).
- **Priority pools:** VMA assigns priority 0.5 to every default pool block and ignores per-resource priority inside them. `MemoryPriority::Low` (0.25) and `High` (1.0) therefore allocate dedicated VMA pools per memory type on first use (32 MiB initial block size on RTX 4080).

---

## Queue Sizing, Entity Resolution & WebGPU

### [RHI-RES-08] 64-Entry Context Queue & EnTT Version Wrap Guard
- **Queue capacity (64):** Bounded by the MWSR queue's 128-bit exit CAS, which carries a 64-bit completed-write bitmask. Saturation is observable via `ContextPushesBlocked`.
- **Stale handle defense:** EnTT's 32-bit entity ID allocates 12 bits to version, which wraps after 4096 slot reuses. `resolveBuffer`/`resolveImage`/`resolveResource` compare the stored Vulkan/WebGPU API handle against the caller's `GraphicsResource` as an independent second check.

### [RHI-RES-09] WebGPU Teardown Safety & Upload Pacing
- **Teardown safety:** Each `queue.OnSubmittedWorkDone` callback captures a `std::shared_ptr<CompletionRecord>` by value and never touches `ResourceContextImpl`, so destroying the context with browser callbacks still pending is safe.
- **Pacing:** `Tick` drains deferred operations in `k_UploadChunkBytes` (256 KiB) chunks, bounded by both `UploadBytesPerTick` (staging pressure) and `upload_time_slice` (frame time on slow/mobile GPUs), while guaranteeing at least one chunk per tick when `upload_time_slice > 0` so oversized uploads cannot starve.
- **Non-blocking `Wait`:** Browser main threads cannot block waiting for GPU callbacks without deadlocking the event loop, so `Wait()` returns the current `FutureState` immediately on WebGPU.
