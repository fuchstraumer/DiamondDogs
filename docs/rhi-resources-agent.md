# RhiResources agent: handbook

Written 2026-11-01 by Opus, the agent that upgrades RhiResources per `docs/agent-briefs/rhi-transfer-tickets.md`. This
file holds the state, the author's decisions, the open items and the log for that work. `docs/audit.md` keeps only a
pointer here. Keep this file current: add a fact when you learn it, delete a fact when it stops being true.

## 1. Read at the start of every session (and after a compaction)

1. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
2. This file.
3. `modules/RhiResources/README.md`: how the module works now (threads, tickets, retirement, Tick, counters).
4. `docs/agent-briefs/rhi-transfer-tickets.md`: the plan for Steps 0, A, B and C.
5. `git status`. The author stages and commits herself, sometimes during a run. Never touch the index.

Tools in `docs/agent-scripts/` (run them through PowerShell; the Bash sandbox's writes outside the repos are not real):

- `rhi-build.cmd <preset> <config> [targets...]`: calls VS 18 `vcvars64.bat`, then `cmake --build`. Example:
  `cmd /c docs\agent-scripts\rhi-build.cmd ninja-msvc Debug resource_context_tests`. No targets builds everything.
- `rhi-run-tests.ps1 -Preset <preset>`: runs resource_context_tests and the seven GPU integration tests from their
  own folders, and prints exit code and validation count per test. Logs go to `logs/rhi-<preset>/`. The CPU-only
  suites (foundation, loom, platform_system, rhi_system, color_pipe) are not in it; run them by hand.
- `rhi-plant.py A|B|restore`: plants the Step A/B faults (section 8 log lists them) in `ResourceContextImpl.cpp` and
  `TransferSystem.cpp`, and restores them from `logs/rhi-plant-backup/`. Delete that backup folder before you plant
  again after source changes, or `restore` brings back old code. After a restore, grep for `PLANTED`: it must be 0.
- `ocean-async-on.txt`: a SceneCommands script. `OceanFft.exe --frames=240 --script=<it>` runs with async compute.
  OceanFft runs from `build\<preset>\applications\OceanFft\Debug`.

Habits that saved time:

- Long Bash heredocs and `python -c` with escapes fail here. Write a Python script with the Write tool, then run it.
  Scripts that patch sources: assert the match count, write with `newline=''` to keep line endings.
- An access violation with no message: add a temporary `AddVectoredExceptionHandler` that prints
  `std::to_string(std::stacktrace::current())` for code `0xC0000005` (needs `<windows.h>`, `<stacktrace>`). Back up
  the file first and restore it byte for byte; the Edit tool can turn CRLF into LF. No cdb is installed.

## 2. How to work with the author on RhiResources

- RhiResources was her module for a long time, and she wants to understand every part of the new design. When she
  asks how a part works, explain it from first principles, with the real names and values from the code.
- The transfer system rework, streaming, buffer device address and bindless are her design work. Steps A and B were
  implemented by the agent because she said so (2026-11-01, "stretch your wings"). Step C waits for her go-ahead.
- Locks: ask first. She accepted the MWSR queue's occasional blocking push (the Ithare design) and a Treiber stack.

- Builders plant faults while the author stages: she once staged a file with a plant in it (2026-11-21). After a
  builder run, compare the index with the working tree (`git status` shows `MM`) and tell her before she commits.

## 3. State (2026-11-21, end of day; the bullets after this block are older history)

- Committed by the author, 2026-11-21: `ResourceDescription` (`69b92176`); the barrier vocabulary, stage-first usage
  bits and `rhi_resource_barriers` (`25084e0c`); buffer regions (`96162cb1`); image regions and the `CreateBuffer`
  piece check (`87753563`); the BDA success tests, `DestroyResource(resource, GpuWait)`, transfer sets and the
  `std::variant` op (`9a32184b`). `resource_context_tests` 147, exit 0, zero validation lines, both presets.
- Every Loom ask (section 9) is built or deferred, and the Loom agent has taken what it needs (the author,
  2026-11-21). Loom's adoption is the Loom agent's work.
- Work list: nothing queued. Candidates to bring to the author: a stencil aspect path for buffer-image copies (removed
  as invalid); a `minImageTransferGranularity` check for coarse transfer queues; a Release build of the transfer set
  hazard validator's `NDEBUG` path (never compiled); turning off the shared PCH for `rhi_resource_barriers`.
  Deferred: create sets (measure first), memory tags per owner, chunked uploads (profile first), sparse residency
  (recommend against). Her design areas, plan only: streaming, BDA bindless, the transfer-system design.
- 2026-11-22: the author and a WebGPU port agent landed 21 commits after `9a32184b`. RhiResources now has
  `src/vulkan/` and `src/webgpu/` backends behind one `ResourceContextImpl` name; `ResourceContextCreateInfo` takes
  an `rhi::RhiContext*`; `FutureTable` waits through `WaitForTransferTimeline` (a no-op on WebGPU); padding was cut
  from the create infos (`ImageComponentMapping` is 2 bytes of bitfields; `ComponentSwizzle` has `Zero`/`One`). The
  WebGPU backend is the port agent's while its milestone runs: this agent audits read-only. The audit of its
  frame-budgeted uploads (2026-11-22) is in the log, section 8.
- 2026-11-28 (later): `CreateImageView` (section 11, brief `docs/agent-briefs/rhi-image-views.md`) built and staged,
  not committed, with `ReferenceResource` now building its result from the registry. `resource_context_tests` 172,
  exit 0, zero validation lines, both presets (rerun by Opus); WebGPU 15/15 (builder). Four planted faults caught.
  The builder found a hole in section 11's safety argument: a view destroyed with an `after` GpuWait holds a wait that
  the image's entry does not capture. Fixed: the image also waits for such view entries (`viewsStillWaitOnTimelines`),
  and `retireReady` repeats its pass until it frees nothing. No mutable single-plane image can be made, so a differing
  `FormatOverride` on one is refused. `ResourceType::ImageView` already existed mid-enum (OceanFft uses it as a tag).
  Cost note: `viewsOf` scans every `ViewOf` entity and allocates; fine for rare destroys. The final API went to the
  rendergraph agent. Loom's Vulkan view rows are built on it (LoomViewTest, both presets). Candidate, not asked yet:
  plane-aspect copies (buffer to and from one plane of a multi-planar image). Loom's test reads planes back through a
  sampling pass today; tell the rendergraph agent if it lands.
- 2026-11-28: `ReferenceResource` (with the WebGPU `Retiring` tag) and the video encode resources (section 10) are
  built and staged, not committed (brief `docs/agent-briefs/rhi-reference-and-video.md`). The author allowed staging
  for this round. `resource_context_tests` 160, exit 0, zero validation lines, both presets (rerun by Opus); WebGPU
  13/13 in the browser pane (builder). Four planted faults caught. Not verified: the full target list (OceanFft
  `static_assert` at `OceanSimulation.hpp:94`, not ours), OceanFftTest. Nits: the reference future returns the
  caller's `GraphicsResource` copy, not one rebuilt from the registry; the RHI barrier enums have no video names, so
  `ResourceBarriers.cpp` casts the Vulkan values (tested). Next: `CreateImageView` (section 11), after the Loom slot.
- 2026-11-27: the content compiler agent asks for a future for a resource that already exists (re-supply of cached
  artifacts to Loom). Proposed `ReferenceResource(GraphicsResource)`: worker resolve, Complete with no ticket, the
  description from the create info with no usage-after, StaleResource/ResourceRetiring, no ownership move. Waits for
  the author's approval of the name and shape.
- Full build stops at the NoiseGraph cook (`HostTypeLayoutConflict` on `Fractal<BASIS, RULE>`) while her shader work
  is open. Builders build an explicit target list.

- Steps 0, A and B are done and committed (`9f3a0be1`, ocean fixes in `a3a1f613`).
- Step C is done and committed: the `shared_ptr` replies are gone. Every call returns an `rhi::OperationFuture`,
  `rhi::ResourceFuture<GraphicsResource>` or `rhi::ResourceFuture<void*>` (`include/ResourceFuture.hpp`), backed by
  `rhi::FutureTable` (`src/FutureTable.hpp/.cpp`). The module README, section "Futures", explains it.
- Both presets build. `resource_context_tests` 42/42, every integration test, the CPU suites, and OceanFft (default and
  async compute, `--frames=240`): exit 0, zero validation messages, msvc and clang-cl.
- The usage handoff and inbound waits (brief `docs/agent-briefs/rhi-layouts-and-waits.md`, steps 1 and 2) are
  committed: `c4753857` (module) and `7e35fcfa` (callers and tests).
- Done and committed (`1f2d7b48`): `Discard` and placed resources (Parts 1 and 2 of
  `docs/agent-briefs/rhi-discard-and-transfer-sets.md`). Part 3, transfer sets, is on hold while the author thinks
  and works on the render graph.
- `ninja-msvc-static` `OceanFft_package` fails to link `lodestone_cooker_console.exe`: Lodestone builds SPIRV-Tools
  with `/MD` (request E5 in `Lodestone/docs/diamonddogs-requests.md`). The author never builds static: deferred.
- Next work is not chosen. Candidates: `Discard` usage (aliasing transient targets, the author expects it soon);
  graph-validated batched transfer ranges (a later iteration); the OceanFft startup fix (`docs/ocean-agent.md` item
  14), which the author puts with the content compiler and the render graph. Ask her.
- Committed with them: the `VulkanScene` frame timeline, `OceanScene::Destroy` resetting `atmosphere`, and
  `OceanFoam`'s compute-only barriers (`k_StepStages`).

Where the Step A/B code lives:

| File | Holds |
|---|---|
| `src/TransferSystem.hpp/.cpp` | The transfer thread: 4 `TransferBatch`es, `submitBatch` (`vkQueueSubmit2`, signals the highest ticket), `pollCompletion` (one counter read), `waitForOldestBatch` (0.5 ms), the empty submit for failed tickets. |
| `src/ResourceContextImpl.hpp/.cpp` | `enqueueTransfer<T>` (issues tickets), `LastTransferTicket`, `Retiring`, `consumerTimelines`, `retiring`, `retireReady`/`isReadyToRetire`/`retire`, the counters, copy validation. |
| `src/ResourceMessageTypesInternal.hpp` | `Ticket` on the 7 transfer messages; `TickMessage`, `RegisterConsumerTimelineMessage`, `UnregisterConsumerTimelineMessage`, `TransferProgressMessage`, `TransferSystemExitMessage`. |
| `include/ResourceFuture.hpp`, `src/FutureTable.hpp/.cpp` | Step C: the future types, `ResourceError`, `GpuWait`, and the slot table (Treiber free list, owner/producer handoff on one atomic word). |
| `include/ResourceContext.hpp` | `ConsumerTimelineValue`, `ResourceContextCounters`, `TransferSetupFailed`, the new calls. `k_MaxConsumerTimelines` is in `ResourceTypes.hpp`. |
| `tests/unit_tests/resource_context/test_retirement.cpp` | The 6 Step A/B tests. |
| `tests/unit_tests/resource_context/test_futures.cpp` | The 5 Step C tests: invalid and moved futures, a full table and slot reuse, a future dropped during its upload, the completion ticket, and every failure path's error. |

Deviations from the brief (the author has seen them): the queue stays at 64 slots (only a counter was added);
the transfer thread, not `Tick`, completes transfer replies; no immediate destroy (D3); no `submittedTicket` atomic
(`IsSubmitted()` covers it); each completion advance does a `try_push(TransferProgressMessage)` that never blocks.

What the author asked and was told (2026-11-01): a ticket is a snapshot of a monotonic counter that the worker owns;
every check is `completed >= ticket`. Details: tickets are per transfer, not per resource; the worker issues them at
dequeue, so `SemaphoreValue()` is 0 until then; a failed top ticket must still be signaled (the empty submit);
`IsSubmitted()` guards the wait-before-signal case.

## 4. Decisions (author)

- The owner passes the pending value of each consumer timeline in `Tick`. Consumer timelines register explicitly.
  Nothing hides an atomic in the API.
- A 64-bit atomic status is enough on the reply. No 128-bit atomic.
- The context queue stays at 64 slots and a push may block when it is full. Revisit if it shows up in counters.
- `DebugName` is 64 bytes: 63 chars and an `int8_t` length.
- Shutdown (no answer; the recommendation was used): wait for the transfer queue, then free every retirement.
- Image layouts and inbound waits (2026-11-02, all as recommended): a stateless context with a usage handoff
  (before and after usages from the caller; `TrackedImageLayout` goes away); `ImageUsageBits`, not layouts, in the
  API; in-frame copies belong to the render graph; at most 4 inbound waits in a fixed array; the "wait only on a
  submitted signal" rule is Loom's to check, not the context's; a transfer with waits goes in its own batch. A second
  transfer queue is not planned: it is rare, and drivers often multiplex one hardware queue. The brief is
  `docs/agent-briefs/rhi-layouts-and-waits.md`.
- Resource description (2026-11-21, as recommended): a `ResourceDescription` in the create future's slot, written
  by the worker before the state change. `GraphicsResource` stays small. The usage of an image after handoff is
  stated by the supplier at `Supply`. **No usage state tracking comes back, ever**: it is against the threaded event
  design, and tracking code spreads and makes obscure bugs (her words, 2026-11-21).
- Barrier surface (2026-11-21): B1 to B7 of `docs/agent-briefs/rhi-barrier-surface.md` as recommended. The full
  vocabulary now (ray tracing, acceleration structures, micromaps, device-generated commands, transform feedback and
  the rest; no video, no vendor-only values), even where WebGPU never uses it. Usage bits use one form in both enums:
  stage first, kind last (`ComputeShaderSRV`), stages in pipeline order. Brief: `docs/agent-briefs/rhi-barrier-vocabulary.md`.
- Shader-access sync validation (2026-11-21): stays off in `Instance`. Her reasons: too finicky, and it does not
  work with shader objects. Only `BarrierGpuTest` (pipelines, not shader objects) turns it on for its own device.
- Barrier allocations (2026-11-21, her suggestion refined): `SmallVector` with inline storage inside the convenience
  call; a translate-into-caller-span step for Loom, which must allocate nothing.
- ReferenceResource and video encode resources (2026-11-27, all as recommended): `ReferenceResource(GraphicsResource)`
  as proposed in section 3, and V1 to V5 of section 10. She accepts the reversal of the 2026-11-21 "no video" rule
  (encode usages only). "Get it done honestly." Brief: `docs/agent-briefs/rhi-reference-and-video.md`.
- WebGPU upload limits (2026-11-22): two limits, a byte budget (`UploadBytesPerTick`, default `StagingRingSize / 4`)
  and a time slice that the caller gives through a `Tick` overload (not a fraction of `dT`). Her reason: two
  independent controls are more robust, and the time limit responds to the current state of very different hardware.
  Each tick writes at least one chunk. Vulkan ignores both. Brief: `docs/agent-briefs/rhi-webgpu-uploads.md`.
- Backends (2026-11-02): split only what WebGPU and Vulkan cannot share (heaps, placement, memory requirements go in a
  Vulkan-only header). Calls that mean nothing on WebGPU stay shared and become no-ops there. Divergence between
  backends spirals fast. Validators that run per call in runtime code compile out of release builds; toolchain code
  such as Lodestone may pay for them always.
- Transfer system rework (2026-11-04): the author considers it done. It was the tickets, the staging ring, and the
  changes that made transfers asynchronous and waitable.
- Staging ring size and chunking (2026-11-04): keep the 64 MiB default and the dedicated buffer for an upload larger
  than the ring. For a large object the memcpy costs much more than the VMA create and free (about 10 ms against tens
  of µs for 85 MiB). Do not build chunking (one upload split into ring-sized pieces across batches, one ticket for all
  pieces) and do not change the default until profiling shows a real problem: staging memory peaks, stalls in
  `StagingRingStalls`, or a CPU write that does not overlap the GPU copy. WebGPU targets will later want a smaller
  ring and smaller assets. That is not needed now.

## 5. Open items

- The async compute submit in `OceanScene` waits on nothing. Frame N's simulation and foam step can rewrite their
  outputs (the foam clipmap is rewritten in place) while frame N-1's draws still sample them. Sync validation does not
  report it. Reported to the author 2026-11-01. She decided (2026-11-02) to leave it for the render graph.
- The transfer thread, not `Tick`, completes transfer futures. Step C kept this: the slot handoff makes it safe.
- Loom (now `modules/RenderGraph`, renamed 2026-11-03; check the path) has its own `include/ResourceFuture.hpp` (the `loom::` stub), the same file name as
  RhiResources' header. Loom links `rhi_resources` publicly, so a Loom file that includes `"ResourceFuture.hpp"` gets
  whichever include folder comes first. No Loom file includes it today. The author wires Loom herself; told her
  2026-11-02.
- `tests/integration_tests/ResourceContextTest` (out of the build) still uses the old reply API.
- No immediate-destroy path (brief item D3).
- Lines 305, 323, 331 and 347 of `docs/audit.md` are over 120 characters after the pointer rewrite. Left unwrapped on
  purpose, to keep her diff small.

### Done 2026-11-02: the OceanFft debug night (results in `docs/ocean-agent.md` section 8)

The author's usage for the ocean agent's family is gone for 48 hours, so this agent runs it. Another agent family
added deferred rendering and an atmosphere to OceanFft and broke it; she is moving to the render graph next, and wants
a fully working demo first: a reference for the render graph conversion in a day or two, and a visual test that would
also catch corruption from RhiResources (she thinks none comes from it now).

- When: tonight around 23:00, when her 5-hour limit resets. She starts it with a message; the agent cannot start on
  its own.
- How: Opus plans and reviews. First a Haiku exploration brief: how `SceneCommands` works (`applications/OceanFft/
  SceneCommands.cpp`, `--script`, `--stdin`, `--commands`, captures). It acts like a pseudo-MCP server: commands
  set the view, edit sim and shader parameters, and write captures to disk for the agent to look at. Then Sonnet
  debugs, one builder at a time.
- Bugs to fix:
  1. Corruption in the ocean surface (maybe NaN). Lead: the async compute submit waits on nothing (section 5), so
     check whether the corruption also appears with async compute off.
  2. A crash when deferred is toggled.
  3. The atmosphere is the wrong shade. Check the ColorPipe path (exposure, tonemapper, encode) as well as the LUTs.
  4. The EON shading math may be wrong. Check it against the EON paper; report before changing the look.
- Rules: read `docs/ocean-agent.md` first. The shading is hers: a bug fix that matches the paper is fine; ask before
  any other change to the look. A fix passes only with exit 0, zero validation messages, and captures that look right.
- After: leave notes for the ocean agent in `docs/ocean-agent.md` (its log), not here and not in `audit.md`.

### Vendor guidance candidates (2026-11-28; not approved, not built)

- **Image format lists.** Add `VkImageFormatListCreateInfo` to every image made with `MUTABLE_FORMAT` (today: every
  multi-planar image; for NV12 list R8 and RG8 from the plane table). AMD: `MUTABLE_FORMAT` without a format list turns
  off DCC (Vulkanised 2019, "Optimising a AAA Vulkan title on desktop", gpuopen.com). Small, correct on every vendor.
- **Exclusive sharing, tier 1** (single-family render targets and DPB images). Gain on AMD and Intel only: NVIDIA's
  "Vulkan Dos and Don'ts" says its driver ignores `VkSharingMode`. Needs an AMD GPU to measure. The 4080 probe is dropped.
- Storage usage turns off DCC on AMD, so NV12 sources gain nothing from exclusive sharing.
- Report: scratchpad `vendor-vulkan-guidance.md` (may be gone). Unread: NVIDIA "Advanced API Performance", AMD RDNA
  performance guide, AMD "Vulkan barriers explained".

## 6. The port onto RhiSystem (moved from `docs/audit.md` section 4.4)

Ported 2026-10-19 (second session). The design is unchanged: message-passing `ResourceContext`, reply objects,
EnTT registry, a worker thread, and a transfer system on its own thread. What changed:

- **VulpesRender to RhiSystem.** `ResourceContextCreateInfo` takes `rhi::Instance`, `rhi::Device`, the packed API
  version and a validation flag. Command pools are `rhi::CommandPool`, fences `rhi::Fence`, names go through
  `RhiSystem::SetObjectName`.
- **`thsvs` to sync2.** `ResourceBarriers.cpp` compiles (enum tests use `!= Invalid`). The transfer system records its
  own sync2 barriers, limited to the stages a transfer queue supports.
- **Old flag types to `RhiResourceFlags.hpp` (named `ResourceFlags.hpp` before 2026-11-19).** `CreateImage` takes `ImageCreateInfo`, `CreateSampler` takes
  `SamplerCreateInfo`. `CreateInfoWrappers` is replaced by `VulkanConversions` (our create infos to Vulkan values).
- `TransferSystem.hpp` moved from `include/` to `src/`: it includes internal message types and VMA.
- 24 real tests in `tests/unit_tests/resource_context` (buffers, images, samplers, copies, fills, maps, a 4-thread
  stress test, shutdown with queued work). The placeholders are deleted.

Defects found and fixed during the port (the module never ran, so none of these showed before):

| Defect | Effect |
|---|---|
| Every transfer process function built its `TransferCommand` as a local. | Nothing recorded was ever submitted. The destructor then waited one second and threw. |
| The batch fence was created after `vkQueueSubmit` and not passed to it. | Any wait on it never returned. |
| `ForceCompleteTransfers` joined the worker without telling it to exit, and `destroy()` restarted the worker. | Deadlock on shutdown. |
| `~ResourceContext` did nothing. | Worker threads still joinable at destruction: `std::terminate`. |
| `destroy()` discarded queued messages and cleared the registry without destroying objects. | Replies never completed; every live resource leaked. |
| Buffers and images were destroyed with `vkDestroy*`, not VMA. | Every allocation leaked. |
| The sampler destroy compared against the image handle. | Destroying a sampler always failed. |
| `createImage`/`createBufferView` and their callers both emplaced the same component. | EnTT assert on any image or buffer view. |
| The registry was read with `VkBufferCreateInfo`/`VkImageCreateInfo`, but the wrapper types were stored. | Every Set/Fill/Copy failed. |
| `SetBufferDataMessage`/`SetImageDataMessage` move operations dropped the reply. | Those replies never completed. |
| `IsCompleted()` returned true for every status but Invalid; `WaitForCompletion` waited for Completed only. | Pending read as done; a Failed reply waited until the timeout (forever by default). |
| A reply with a semaphore always waited on the semaphore. | Hang for any reply that never reached the transfer system. |
| `UploadBuffer::SetData` (images) sized the vector and also emplaced each copy; it used the image's layer count for every region. | Every region recorded twice; wrong layer counts. |
| The image upload asserted `sharingMode != EXCLUSIVE` (inverted). Copies named usage layouts instead of transfer layouts. | Assert, or invalid copies. |
| Image barriers in `ResourceBarriers.cpp` had an empty subresource range. Depth writes used the fragment shader stage. `RenderTargetRead|Write` mapped to a read-only layout. `SampledImage` alone mapped to no layout (assert). | Invalid barriers. |
| `setBufferDataHostOnly` existed but nothing called it, and it always unmapped. | Host-visible buffers went through staging; persistently mapped buffers lost their mapping. |
| Map ignored the offset; Unmap never completed its reply; `CopyBuffer` did nothing; `CopyImage` was never defined. | |
| `GraphicsResource` comparison operators were `constexpr` and defined in a `.cpp`. | Unusable from any other translation unit. |
| The transfer system's message dispatch used explicit specializations in class scope. | MSVC-only. |
| `foundation`: `mwsrQueue.hpp` defined a non-inline namespace-scope `thread_local`. | LNK2005 as soon as two translation units include the queue. |

**Open, found 2026-10-29 by the Lodestone agent** (`Lodestone/docs/loom-lodestone-guide.md` §7). Not patched: Loom
step 5 replaces this code (spec decision G5). Today's users cook plain `spirv` with one set, so none fails yet.

| Fault | Effect |
|---|---|
| `ManifestDescriptors.cpp` removes duplicates by binding number only and writes into the one set it gets; it ignores the group (`Word0`). | A layout with two sets loses writes, with no error. |
| The writer skips `Pointer` and does not skip `Handle`. `ShaderLibrary::CollectSetBindings` does the same. | On a modern profile, a texture is written as a sampled image at its container's binding (a uniform buffer), or at (0, 0). |
| `WriteManifestPointerAddresses` removes duplicates by `ScopeName`, and writes every container into one byte span. | The second pointer in a block is never written; the GPU reads garbage. |
| Name lookup tries `Name`, then `ScopeName` alone. | A host entry with a block's name matches every member of that block. The identity is the pair. |
| `SetWriteElements` handles five kinds; `CollectSetBindings` makes layouts for more. | Programs with combined samplers, texel buffers or inline uniforms get no descriptors. |
| An unbounded array (`ArrayCount()` 0) gets count 1 and no variable-count flag. | The writer fails its count check. |
| `ShaderLibrary`: no layout for the descriptor heap set; `LayoutMergeFailed` drops the merge error's detail; `Workgroup()` gives the first entry point only; default arguments on `Open` and `CreateProgram`. | Modern profiles cannot run; merge errors do not name the conflict. |

## 7. Port questions and design inputs (moved from `docs/audit.md` section 10)

### Questions (the port made a choice; each one is easy to reverse)

1. `CreateBuffer` and `CreateImage` lost their separate `userData` parameter, because `BufferCreateInfo::UserData`
   and `ImageCreateInfo::UserData` carry the same thing. Keep it that way?
2. Initial data is still pointer plus count, as in your API. The house style asks for `std::span`. Change it?
3. Every buffer and image gets `TRANSFER_SRC | TRANSFER_DST` usage, so that Set/Fill/Copy work on any resource.
   Before, `TRANSFER_DST` was added only with initial data, so `FillBuffer` on a buffer created empty always failed.
   Keep "always", or add a usage bit for it?
4. `DeviceAddressBuffer` and the raytracing usages are refused (the reply fails) until the device address design
   exists. VMA would also need `VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT`, and RhiSystem has no feature query.
5. `ResourceBarriers` now takes `rhi::CommandBufferHandle` and spans, and `ImageBarrierInfo` gained an `ImageRange`
   (a layout transition is invalid without an aspect mask). `ExecuteImageBarriers` and `ExecuteBarriers` were
   declared but never defined; now they batch into one `vkCmdPipelineBarrier2`.
6. `ImageLayoutFromUsageBits` changed order: read-only layout only when no attachment write is set; storage (UAV)
   before sampled, so an image that is both stays in GENERAL; `SampledImage` maps to read-only.

### Answers (author, 2026-10-20), and what changed

1. The `userData` parameter stays gone.
2. Initial data is a `std::span` of regions, and each region's `Data` is a `std::span<const std::byte>` (build it with
   `std::as_bytes`). Done.
3. Transfer usage is opt-in: `CopySource`/`CopyDestination` on buffers, `TransferSource` (new) and
   `TransferDestination` on images. The context adds the destination bit only when it stages data itself (initial
   data on a device-local resource, the target of `CopyBuffer`/`CopyImage`). Set, Fill and Copy fail the reply when
   the bit is missing. Done, with tests. `ImageLayoutFromUsageBits` now ranks the transfer bits last, so an
   uploaded texture rests in its shader layout.
4. The device address refusal stays until there is implementation progress.
5. and 6. Accepted as they are.
7. Depth range: the author picked [-1,1]. Claude's objection, recorded so it is not lost: on Vulkan, [-1,1] needs
   `VK_EXT_depth_clip_control`, and it gives less float precision than [0,1], not more (half of the float range maps
   near the middle of the depth range). The precision-best layout is reversed-Z with [0,1] and a float depth buffer.
   Revisit before the planet renderer depends on it.

### Inputs for the transfer, streaming, device address and bindless design

Facts that the port found, for the session that writes the design note.

Superseded by Step B (2026-11-01), kept for the history: the transfer queue now signals one timeline per
transfer system, at the transfer's ticket, not value 2 on a semaphore per reply; transfers record into 4
pooled batches, not one command pool per transfer. Section 3 and the module README are current.

- **Cross-queue visibility.** The transfer queue signals the reply's timeline semaphore (value 2), and a consumer
  must wait on it in its own submit. ComputeManifestTest shows the pattern. Nothing makes a host-side
  `WaitForCompletion` enough on its own for another queue, strictly speaking.
- **One `VkSemaphore` per reply**, created on the caller's thread, and one command pool plus one staging buffer per
  transfer. Fine for tests; the obvious cost centre for streaming. One timeline per transfer queue with increasing
  values would remove the per-reply semaphore.
- **Concurrent sharing.** Every buffer and image is `VK_SHARING_MODE_CONCURRENT` across the unique graphics, compute
  and transfer families, as `ResourceBarriers.hpp` assumed. This removes ownership transfers, but some drivers
  disable image compression for concurrent images. Worth measuring before streaming textures.
- **Queue choice.** A dedicated transfer family when it exists (it does here: 2 queues). Otherwise graphics queue 1,
  and queue 0 as the last resort, which races the application's submits (`todo-ship` in `TransferSystem.cpp`).
- **Layout tracking** follows only the transfer system (`TrackedImageLayout`). Barriers that the user records
  through `ResourceBarriers` are invisible to it, so a Set after a user transition starts from a stale layout.
- **Copies issued by the context cannot wait on user work.** `CopyBufferContents` after a dispatch has no way to
  wait for that dispatch's semaphore. The tests copy only what the transfer queue itself wrote.
- **No image readback.** `CopyImageToBuffer` is still "not implemented", so image uploads are checked for validity,
  not for content.
- **Two VMA allocators** (context thread and transfer thread), each externally synchronized.

## 8. Log

### 2026-11-01 (Opus: RhiResources review, Step 0 cleanup)

- Read `docs/agent-briefs/rhi-transfer-tickets.md` against the code. The author accepted the recommendations in
  principle (full sign-off pending): `Tick()` on both targets, tickets issued by the context worker at enqueue,
  validation moved off the transfer thread, a compile-time pimpl for WebGPU, a slot-table `ResourceFuture` without
  `shared_ptr`, and the order Step 0 (cleanup), A (retirement), B (tickets, plus pooled recording), C (futures).
- Step 0 done, not committed:
  - Fixed: create-info names were `string_view`s that the worker copied later (a dangling read), and a view was
    passed to Vulkan as a C string. Names are now copied on the calling thread into a fixed 64-byte `DebugName`.
  - Every message resolves its `GraphicsResource` through `resolveBuffer`, `resolveImage` or `resolveResource`, which
    also compare the API handle. Set, Fill and Copy did not compare it before.
  - Exhaustive dispatch: one `processMessage` overload per message type, in the context and in the transfer system.
  - `Initialize` returns `ResourceContextError`. Staging, command pool, command buffer and submit failures fail the
    reply instead of asserting.
  - Deleted: `ResourceLoader` (no user in the build), `Update` / `ForceCompleteTransfers`, `writeStatsJsonFile`,
    the stored `VkSamplerCreateInfo` and `VmaAllocationInfo` components. `ResourceDataArena` stays: the author asked
    whether a CPU blob arena belongs elsewhere.
  - New `modules/RhiResources/README.md`.
- Tests: both presets build. `resource_context_tests` 30/30 (three new tests; a planted fault in `resolveBuffer` made
  the new handle test fail), ComputeManifestTest, GpuPyramidTest, OceanFftTest, ColorMathTest, ColorPipeTest,
  TriangleTest and ImGuiTest `--frames=120 --resize`, plus foundation, rhi_system, platform_system and loom tests
  (msvc): exit 0 and zero validation messages each.
- Found, not fixed: `DeviceAddressUsageIsRefusedForNow` hits a VMA assert. Commit `68b4e96f` removed
  `DeviceAddressBuffer` from the refusal mask, and the fixture creates the context without device addresses. The
  `ninja-msvc-static` package was not built (the preset is not configured on this machine).
- Step 0, second pass (the author's review):
  - She cut `DebugName` to 63 chars and an `int8_t` length: one 64-byte line, now under a `static_assert`. Names
    keep 62 characters.
  - `DeviceAddressBuffer` usage now fails the reply when the context has no device addresses. The test is
    `DeviceAddressUsageIsRefusedWhenNotEnabled`, and it passes.
  - Deleted: `ResourceCreationFlags::UserDataAsNameString` (bit 0 stays unused), `ImageViewCreateInfo::Name`
    (ColorPipe's helpers lost their `view_name` argument and two default arguments; ColorPipe still names its
    views with `SetObjectName`), and `ResourceDataArena`.
  - Both presets build everything. `resource_context_tests` 31/31 with no filter, `color_pipe_tests` 46/46, and the
    seven integration tests: exit 0, zero validation messages, msvc and clang-cl.

### 2026-11-01 (Opus: RhiResources Steps A and B, retirement and tickets)

- Author's decisions: the owner passes pending values in `Tick`, and consumer timelines register explicitly; a frame
  timeline replaces the test fixture's fences; a Treiber stack is fine; the context queue stays at 64 slots and may
  block (the Ithare design), to revisit later. Shutdown (no answer) took the recommendation: wait for the transfer
  queue, then free every retirement.
- Step B, tickets: one transfer timeline. The worker issues the ticket at enqueue and records `LastTransferTicket` on
  each touched entity. The transfer thread records into 4 pooled batches (at most 64 transfers each), signals the
  highest ticket per submit, and completes replies from one counter read per loop. `k_TransferCompleteSemaphoreValue`
  is gone. `SemaphoreValue()` now returns the ticket; consumers (ColorMathTest, ComputeManifestTest) wait on it. New
  `IsSubmitted()`. Size and shape checks for copies moved to the worker.
- Step A, retirement: `RegisterConsumerTimeline`, `UnregisterConsumerTimeline`, `Tick`. A destroy waits for the
  entity's last ticket and each registered timeline's pending value; a `Retiring` entity is refused by the resolve
  functions. `Counters()` added. `mwsrQueue` gained a blocked-push counter.
- `VulkanScene` uses one frame timeline instead of a fence per slot. OceanScene's async-compute submit signals it.
- New `test_retirement.cpp` (6 tests). 256 fills: 4 batches, 2 completion reads. Planted faults (timelines ignored,
  a counter read per reply, no ticket wait, shutdown skips the list) each failed a test; all removed.
- Fixed, pre-existing: `OceanScene::Destroy` never reset `atmosphere`, so the atmosphere freed its LUTs through a
  deleted `ResourceContext` during member destruction (since `25a8851d`). The larger context made it fault
  (0xC0000005 at exit). It now resets with `environment`.
- Found, not fixed: with async compute on, `OceanFoam.cpp` records image barriers with a `VertexShader` /
  `FragmentShader` destination stage on the compute queue: 4x `VUID-vkCmdPipelineBarrier2-dstStageMask-09676`.
  Since `e4d825b5`.
- Tests: both presets build everything. `resource_context_tests` 37/37, the seven integration tests, and OceanFft
  `--frames=240`: exit 0, zero validation messages, msvc and clang-cl. `ninja-msvc-static` not built.

### 2026-11-01 (Opus: foam barriers, docs moved here)

- Fixed: `OceanFoam` recorded barriers with `VertexShader` / `FragmentShader` stages, and with async compute on they
  went into the compute-queue command buffer (4x `VUID-vkCmdPipelineBarrier2-dstStageMask-09676`, since `e4d825b5`).
  Its barriers now name only `OceanFoam::k_StepStages` (compute), like `OceanSimulation::k_TickStages`. The scene
  already orders the clipmap against the draws: `drawsToCompute` and `computeToDraws` on the graphics queue, and the
  `asyncTimeline` wait at vertex and fragment stages on the async path.
- Found, not fixed: the async compute submit has no wait on the previous frame's graphics (section 5).
- The author asked for this file: the RhiResources log entries moved here from `docs/audit.md`.

### 2026-11-02 (Opus: OceanFft debug night, ocean work)

- Done. Findings, fixes and open items are in `docs/ocean-agent.md`, section 8 (both passes); evidence in
  `docs/ocean-debug/`. No RhiResources fault was found. Nothing committed.
- Second pass: EON moved into the shared `ddEon` module (bit-identical), the author's pre-deferred subsurface terms
  restored, `k_PaperWhiteNits` deleted, twilight HDRI vs Bruneton captures sent.
- Incomplete thread: the ocean specular code is still duplicated between `OceanShading.slang` and
  `OceanDeferred.slang`. I asked whether to share it now; no answer yet (`docs/ocean-agent.md` section 7, item 11).
  This is ocean work: the ocean agent owns it when it is back (author, 2026-11-02).
- The author reviewed the look changes (2026-11-02): correct. The remaining ocean corruption and graphics bugs go to
  the ocean agent. This agent went back to RhiResources Step C the same day.

### 2026-11-02 (Opus: RhiResources Step C, futures)

- Plan approved by the author ("Yes, as recommended"): a full table returns a Failed future at once
  (`FutureTableFull`); `MaxFutures` with `k_DefaultMaxFutures = 4096`; three future types in `rhi::`;
  `ResourceError` through `Error()`; `ResourceContext::Wait(future, timeout_ns)` with `rhi::k_WaitForever` (no default
  arguments); one change converts every caller. No locks. The G3 heap slot stays out.
- Changes against the plan: no generation counter (move-only ownership makes a stale slot unreachable); no Timeout
  state (`Wait` returns the non-final state); `CreateSampler` takes its name from `SamplerCreateInfo::Name`.
- Futures must die before their context. Two tests read replies after `context.reset()`; they now release them first.
- The fixture gained `RecreateContext(max_futures)`. It destroys the old context first: two contexts would submit to
  one transfer queue from two threads.
- Planted faults, each one failed its test and was restored: `Release` that never frees (3 tests failed), `publish`
  that ignores the released bit (the dropped-future test), a wrong `InvalidFillRange` code (the failure-path test),
  `IsFullTableSlot` always false (the full-table test). The last one passed at first: the test read the state before
  the worker ran. The test now holds the overflow futures across a later call that it waits for.
- In the dropped-future test, 64 of 64 futures were still in flight when dropped, so the transfer-thread free path ran.
- Static package: blocked by Lodestone request E5 (SPIRV-Tools ignores the static runtime). Not a Step C fault.
- Nothing committed.
- Same day: brief on image layouts and inbound waits (decisions in section 4), written for a Sonnet builder:
  `docs/agent-briefs/rhi-layouts-and-waits.md`. The author confirmed B1-B6.
  Her notes for later: `Discard` is likely soon (transient targets that alias memory, such as a pass-scoped RGBA16F
  screen target); and a way for the graph to submit batched transfer work as ranges it already validated with its
  DAG. Neither is in this iteration. Dispatched one Sonnet builder, step 1 first.

### 2026-11-02 (Sonnet builder, reviewed by Opus: usage handoff and inbound waits)

- Done, not committed: brief `docs/agent-briefs/rhi-layouts-and-waits.md`, steps 1 and 2. `TrackedImageLayout` is
  gone; image transfers take `rhi::ImageUsageTransition { Before, After }`; `CreateImage` has a no-data overload and a
  data overload with `usage_after_upload`; `CopyBufferContents` split into four calls; every transfer call takes
  `std::span<const rhi::TransferWait>` as its last parameter (at most `k_MaxTransferWaits = 4`). New errors 25-28:
  `InvalidUsageTransition`, `TooManyWaits`, `WaitOnHostWrite` after `InvalidWait`.
- A transfer with waits is submitted alone, at once. The open batch is submitted first only when it holds a transfer.
- `resource_context_tests` 52/52; the full list, the CPU suites and OceanFft (async off and on) clean on both presets.
  The six wait tests passed 40 repeats. Planted faults: step 1's two layout faults fail only through the validation
  scan; the other six fail by assertion.
- Known limits (documented in the README): a held transfer's future is `Created` with `Submitted` true; later
  transfers complete only after the held batch; a wait that is never signaled holds a batch, and with 4 batches held
  the transfer thread blocks and shutdown hangs. Only the caller can prevent it (rule A5).
- Ocean finding logged in `docs/ocean-agent.md` item 13: SkyDome's mip-gen barrier transitions from `Undefined` after
  the upload.

### 2026-11-02 (Opus: OceanFft startup measurement)

- The author asked how much work async uploads in OceanFft would take. Measured instead of guessed: 95% of startup is
  the 16K HDRI decode in `OceanEnvironment::Create`; the waits cost under 0.2 s. Full tables, options and costs are in
  `docs/ocean-agent.md` (section 8 log, item 14). The author took the agent off this work; it goes with the content
  compiler.
- Method that worked: a `StartupClock` with flushed marks (left in `OceanScene.cpp`), temporary probes in
  `ExrLoader.cpp` and `OceanEnvironment.cpp` (removed, backups restored, both configs rebuilt), and a Python wrapper
  that timestamps each output line. RelWithDebInfo gives honest CPU numbers; Debug inflates CPU loops about 6x.

### 2026-11-02 (Opus, two Sonnet builders: `Discard` and placed resources)

- Done, not committed: Parts 1 and 2 of `docs/agent-briefs/rhi-discard-and-transfer-sets.md`. Part 3 (transfer
  sets) is on hold. Decisions D1, D2, D3 (provisional), D5 (validator compiled out of release) and D9 (backend split)
  are in the brief.
- Part 1: `ImageUsageBits::Discard` (bit 21), valid only as `Before` of an image the transfer writes. Review added the
  copy-source refusal (`DestinationTransitionIsValidForImage`) and removed a defensive Discard test in
  `UsageIsValidForImage`. A plant that maps Discard to the resting layout is not caught (the image is really in that
  layout in the tests); a wrong layout is caught only by the validation scan.
- Part 2: `include/ResourcePlacement.hpp` (`rhi::placement`): requirement queries on the calling thread through
  `vkGetDevice*MemoryRequirements` and the shared `ToVk*CreateInfo`; `CreateMemoryHeap` (one dedicated VMA allocation,
  `VMA_MEMORY_USAGE_UNKNOWN` + DEVICE_LOCAL, so offsets are real offsets); `CreatePlacedImage/Buffer` (vkCreate, real
  requirements, `PlacementFits`, then `vmaBind*Memory2`). The heap counts placements; the count drops at free, and a
  heap destroy with placements fails `HeapInUse`. Errors 29 `InvalidPlacement`, 30 `HeapInUse`. The create paths are
  split into begin, create and finish steps. `UnmapBuffer` on a placed buffer now fails `NotHostVisible` (it crashed).
- Gate: both presets, `resource_context_tests` 65/65, the integration tests, CPU suites, OceanFft: exit 0, zero
  validation. Placement tests 20 repeats clean. Plants: alignment (assert and validation), count at destroy request
  (assert). The "query uses other flags" plant is not detectable on the 4080 (requirements do not change with usage);
  a dropped sample count is caught.
- Not fixed, for the author's eye: the three placement create calls repeat the allocate-slot, full-table and push
  steps (about 6 lines each).

### 2026-11-03 (Opus, Sonnet builder: staging ring)

- Done, not committed: Job 1 of `docs/agent-briefs/rhi-ring-budget-sharing.md`. `foundation/include/containers/
  RingAllocator.hpp` (generic FIFO byte-range allocator, any alignment, tag-released); one mapped ring per transfer
  system (`StagingRingSize`, default 64 MiB, minimum 1 MiB); oversize uploads get a dedicated buffer; counters
  `StagingRingStalls`, `StagingDedicatedUploads`, `StagingRingBytesInUse`.
- Gate: both presets clean; foundation 164, resource_context 69 + 1 skipped (no 12-byte texel format on the 4080 is a
  transfer target in optimal tiling). Plants: early release caught by a deterministic held-upload test; a mask for the
  modulo caught only by the foundation model test (the GPU case cannot run here).
- Review: allocator logic checked by hand; README now says a never-signaled wait plus a full ring hangs the transfer
  thread (rule A5 covers it).
- Open: `docs/agent-scripts/rhi-run-tests.ps1` printed an empty exit code for the builder; check it before the next gate.
- Jobs 2 (memory budget) and 3 (sharing benchmark) have standalone briefs (`docs/agent-briefs/job2-memory-budget.md`,
  `job3-sharing-benchmark.md`) for another model family, at the author's request (usage budget). Opus reviews them.

### 2026-11-04 (Opus, Haiku builder: memory budget)

- Done, not committed: Job 2. `VK_EXT_memory_budget` is optional through a new `ExtensionPack::AddOptionalDeviceExtension`
  called in `Device::createDevice`; the worker allocator gets the budget flag; `Tick` publishes into atomics;
  `ResourceContext::MemoryBudgets()`. The 4080 has the extension: heap 0 device-local, budget 15280 MiB.
- Gate (builder, both presets): resource_context 73 + 1 skipped, rhi_system 44, integration tests exit 0, zero
  validation lines, 20 repeats clean. Plant (publish only at Construct) failed all four new tests.
- Review: the sequence is now stored with release and read first with acquire (the builder's comment claimed an order
  that relaxed atomics do not give); one missing blank line. Rebuilt and reran resource_context on both presets: clean.
- `rhi-run-tests.ps1` printed empty exit codes again. Fixed later the same day: `Start-Process -PassThru` loses the
  exit code unless the script reads `$proc.Handle` before the process ends. The script now does, and a planted `exit 3`
  came through as 3. Both presets: every suite exit 0, zero validation lines.

### 2026-11-04 (Opus, Haiku builder: image sharing benchmark)

- Done, not committed: `tests/integration_tests/SharingBenchmark` (main.cpp, SharingBenchmark.slang, CMakeLists.txt)
  and one line in `tests/integration_tests/CMakeLists.txt`. Validation run: exit 0, zero lines.
- Review changes (each one made the numbers mean something): targets moved from 4K to 8K, because at 4K the RGBA8 and
  D32 targets fit in the 4080's 64 MB L2; depth from a plane in the vertex shader, not per-pixel `SV_Depth` (that
  defeats depth compression in both modes); compute groups 16x16 with 2x2 texels per thread and a wave sum (8x8 groups
  were limited by group launches, about 60 us for every format); compute start timestamp at `AllCommands`; a mean
  column, because the timer ticks in steps of 1.024 us.
- Result (RelWithDebInfo, 3 runs, 200 samples, medians in us; exclusive = concurrent in every case):
  RGBA16F raster 264-287, compute 219-227; RGBA8 raster 131, compute 64; D32 raster 51-52, compute 70. The largest
  mean difference between modes inside one run is 7 us (RGBA16F raster, run 1), against 23 us between runs. RGBA16F
  writes 265 MB in 264 us, about 1 TB/s, above the 717 GB/s DRAM peak, so compression is on in both modes.
- Reading: on the RTX 4080 with this driver, concurrent sharing costs no compression. Ownership transfers for images
  are not worth building for NVIDIA. AMD drivers have turned off DCC for concurrent images in the past; measure there
  before a decision for AMD.

### 2026-11-21 (Opus, Sonnet builder: resource description)

- Done, not committed (brief `docs/agent-briefs/rhi-resource-description.md`): `ResourceDescription` in
  `ResourceTypes.hpp`; a parallel `descriptions` array in `FutureTable` (the slot stays one cache line);
  `StoreResource` and `CompleteWithResource` take the description; `ResourceFuture<GraphicsResource>::Description()`;
  every create path fills it, heaps included; copies are named `<source>_copy`; the `rhi_resource_types` INTERFACE
  target (passes `bootstrap_assert_no_rhi`). Loom must switch to that target itself.
- Gate (builder): both presets, resource_context 87, loom_tests 207, every integration test and `LoomComputeTest`
  exit 0, zero validation lines, 20 repeats clean. All three plants caught. Opus rerun on ninja-msvc: 87 passed, clean.
- Seen during the run: the full build fails in `modules/NoiseGraph` (`HostTypeLayoutConflict` on `Fractal<BASIS,
  RULE>`, the author's uncommitted shaders); the clang-cl build tree had PCHs from another MSVC toolset (36260 vs
  36257), and the builder deleted 18 stale Debug PCH files.
- Review notes: `Description()` is declared on the primary template, so calling it on `ResourceFuture<void*>` is a
  link error, not a compile error. A `requires` clause would make it a compile error; left as is.
- Barrier surface plan written: `docs/agent-briefs/rhi-barrier-surface.md` (decisions B1 to B7, not approved).
  Findings: `ResourceBarriers` has no callers; every barrier in the engine records through
  `rhi::CommandBuffer::Barrier`, which allocates three vectors per call (so Loom's Tick allocates today); RhiSystem's
  `RhiFlags.hpp`/`RhiTypes.hpp` are already plain; four defects in the usage table (depth reads early-only,
  `SampledImage` fragment-only, read-to-read barriers, read bits in source access masks).
- Barrier vocabulary built (Sonnet; brief `docs/agent-briefs/rhi-barrier-vocabulary.md`), not committed: `rhi_types`
  target; full stage/access/layout enums with value checks; `SmallVector` (16) in `CommandBuffer::Barrier`; both usage
  enums rewritten stage-first; `rhi_resource_barriers` with `TranslateUsageChanges`; the four defects fixed. Gate
  (builder, both presets): resource_context 106, rhi_system 50, loom 207, every suite and integration test, OceanFft
  default and async: exit 0, zero validation lines; 4 plants caught. Opus rerun on msvc: resource_context 106,
  rhi_system 50, loom 207, integration tests, clean.
- Found: synchronization validation does not check shader accesses between dispatches unless
  `syncval_shader_accesses_heuristic` is on. `BarrierGpuTest` turns it on for its own device only. `Instance` does not
  (RhiSystem; the author decides). `rhi_resource_barriers` gets the shared PCH, which includes `vulkan_core.h`, so its
  no-Vulkan rule is checked at link time only. The GPU barrier tests use embedded SPIR-V (GLSL in comments).
  Committed by the author as `25084e0c`.
- Region transfers Part A built (Sonnet; brief `docs/agent-briefs/rhi-regions-part-a.md`), not committed:
  `DestinationOffset`, `CopyBufferRegions` (one heap block, 256 cap), `InvalidRegion = 31`, worker validation (zero
  size, overflow-safe range, multiples of 4, overlap), `CopyBufferContents` as the no-region case. Gate (builder, both
  presets): resource_context 115, rhi_system 50, loom 207, integration tests, OceanFft: exit 0, zero validation lines;
  4 plants caught (plant 3 hung the process after the out-of-range copy; killed after 90 s).
- Open from review: `CreateBuffer` with initial data honors `DestinationOffset` but does not validate it, so a
  host-visible piece past the end writes out of bounds. The whole-source `CopyBufferContents` skips the multiple-of-4
  check on purpose (behavior unchanged). The author staged `ResourceContextImpl.cpp` while plant 3 was in it; the
  working tree is correct. She committed Part A as `96162cb1` with the correct code.
- Region transfers Part B built (Sonnet; brief `docs/agent-briefs/rhi-regions-part-b.md`), staged by the author, not
  committed: image rectangles in `SetImageData`/`CreateImage` (`RhiImageResourceData` all `int32_t`, new fields at the
  end), `CopyBufferToImageRegions`, `CopyImageToBufferRegions`, `CopyImageRegions` (same image allowed, in `GENERAL`),
  whole-resource calls as wrappers, touched-range barriers (`MergeTouchedRanges`), the `CreateBuffer` piece check.
  Gate (builder, both presets): resource_context 126, loom 207, integration tests, LoomComputeTest, OceanFft: exit 0,
  zero validation lines; 5 plants caught. Opus rerun on msvc: 126 and the integration tests, clean.
- Behavior change: buffer-image copies of a depth-stencil image now copy the depth aspect only (depth and stencil
  together in one region is invalid Vulkan). No stencil upload or readback path exists now.
- Open: `minImageTransferGranularity` of the transfer queue is not checked (fine on the RTX 4080; a coarse-granularity
  transfer queue could reject partial boxes). The upload path allocates one vector of touched ranges per call (uploads
  are not capped at 256 pieces). The test fixture now asks for `textureCompressionBC` as a wanted feature.
- Small items built (brief `docs/agent-briefs/rhi-small-items.md`): BDA success tests (`test_device_address.cpp`, 5
  tests, placed buffers too, no code fix needed) and `DestroyResource(resource, GpuWait after)`. resource_context 135.
- Transfer sets built (brief `docs/agent-briefs/rhi-transfer-sets.md`; D4/D6/D7/D8 as recommended, confirmed by the
  author): `SubmitTransferSet`, one region per op, one ticket, ranges with merged barriers, debug-only hazard validator,
  `InvalidTransferSet = 32`, `RangeHazard = 33`, two counters. resource_context 146, both presets, 40 repeats clean, 4
  plants caught. Opus rerun on msvc: 146, clean. Not compiled: the Release (`NDEBUG`) path. A range with no image
  transition skips its Before barrier; same-resource copies inside a set are refused. The op was 280 bytes; a
  `std::variant` region (author's request) made it 208, with a Kind/alternative check (`InvalidTransferSet`).
  resource_context 147.
- 2026-11-22 (read-only audit of `src/webgpu/ResourceContextImpl.cpp` at `df804150`, for the author). Bugs: (1) withdrawn:
  the untracked `WebGpuLoomComputeTest` does call `Tick` each frame; the real rule is "Tick once per frame";
  (2) `Wait(k_WaitForever)` on a deferred future spins forever (one thread, nothing advances it; the browser main
  thread cannot block); (3) `CopyResourceContents` and `DestroyResource` ignore `pendingUploads`: a copy reads the old
  bytes, and a destroy makes the later `WriteBuffer` hit a destroyed buffer while the future reports Success.
  Gaps: image uploads skip the budget; the budget is a fixed 4 MiB and ignores `StagingRingSize`; `aliveToken`
  (`shared_ptr<bool>`) is captured by nothing (dead); the sub-4-byte tail branch in `drainPendingUploads` is dead
  (pieces are validated to 4-byte multiples) and would write past the piece if reached; `BufferPiecesAreValid`
  allocates per call. Async direction recommended: completion from `OnSubmittedWorkDone` with
  `CallbackMode::AllowProcessEvents` pumped in `Tick` (no shared lifetime token needed), `mappedAtCreation` for
  create-with-data, a ring of `MapWrite|CopySrc` staging buffers recycled by `MapAsync`, and a pseudo-timeline ticket
  so `Completion()` means something on WebGPU. Corrections in the brief: `aliveToken`'s idea is right (other code
  calls `ProcessEvents`, and the browser cannot wait in `Destroy`), so the brief keeps one `shared_ptr` record per
  context that the callback writes and `Tick` reads; on Emscripten a mapped range is copied at `Unmap`, so a mapped
  staging ring saves nothing on the web and is out of scope. Brief for the port agent:
  `docs/agent-briefs/rhi-webgpu-uploads.md`. Open for the author: a time slice in `Tick` (recommended: a duration
  from the caller, measured with the monotonic clock, as a cap beside the byte budget; not `dT` itself).
- 2026-11-22 (review of the port agent's build of that brief, uncommitted, read-only). Design matches the brief. Open:
  (1) a queued destroy does not mark the entity, so later writes or copies resolve and queue behind it and hit a
  destroyed buffer (needs a `Retiring` tag that the resolves refuse, as Vulkan); a second destroy reports Success;
  (2) the immediate path writes up to the full byte budget (16 MiB default) inside the call, outside the time slice
  (cap it at `k_UploadChunkBytes`); (3) test 8 expects exactly one chunk per tick under a 1 ns slice, but browser
  timers quantize (100 µs Chrome without isolation, about 1 ms Firefox/Safari), so it is flaky (use an internal clock
  hook); (4) `FutureTable` gets a member only when `NDEBUG` is not defined (layout depends on the config); (5) the
  first `SetTransferring` on a deferred create uses an early serial, rewritten at the end (harmless on one queue).
  HEAD break, not the agent's: `test_transfer_sets.cpp:331` positional `BufferCreateInfo` initializer broke with
  `72ba4a6c`, so `resource_context_tests` does not link, and the agent's desktop 147/147 ran stale binaries. The
  mimalloc `LNK2005` claim is not checked (`foundation/CMakeLists.txt`, last touched by `32c7ba52`).

## 9. The Loom agent's requests (2026-11-21, resolved)

The Loom agent asked (2026-11-21) for: a resource description on the create future; one barrier surface (no
allocation per call, read and write apart, task/mesh/DGC stages, `Discard` as a first use, room for split barriers, a
backend split); region transfers; transfer sets; a plain types target; and answers on destroy ordering, create sets,
stale handles and debug names. Every item is built (commits in section 3) or deferred (create sets, memory tags,
sparse residency). Answers kept: stale handles were already caught (entt version plus Vulkan handle compare); the
destroy ordering rule (Tick after the submit, before the destroy, same thread) is removed by the `GpuWait` overload;
the persistent readback ring is Loom's to build. The full exchange was removed in the 2026-11-21 cleanup (`docs/` is not tracked); the Loom agent's own handbook (`docs/rendergraph-agent.md`) tracks its adoption.

## 10. Video encode resources (proposal, 2026-11-27; waits for the author)

The request came from PlanetGen Opus for the video encode module (`docs/video-encode-plan.md`, sections 3 and 4).
Nothing is built. Decisions V1 to V5 are for the author. The recommendation comes first in each.

- **V1. Where the API goes: a Vulkan-only header, as placement does.** Add `include/ResourceContextVideo.hpp`,
  namespace `rhi::video`, with free functions that `ResourceContext` befriends (the `rhi::placement` pattern):
  `CreateVideoImage(context, const ImageCreateInfo&, const VkVideoProfileListInfoKHR& profiles)` and
  `CreateVideoBuffer(context, const BufferCreateInfo&, const VkVideoProfileListInfoKHR& profiles)`. Each one returns
  `rhi::ResourceFuture<GraphicsResource>`. The WebGPU build does not compile the header. The shared create infos do not
  change. Why: a profile list is a Vulkan pNext chain, and her backend rule puts Vulkan-only parts in a Vulkan-only
  header.
- **V2. Profile lifetime: the caller keeps the profile list alive until the create future is final.** The message
  stores a pointer, and the worker puts it in the pNext chain of `VkImageCreateInfo`/`VkBufferCreateInfo`. It does not
  copy the chain: a deep copy of codec-specific chains is fragile. The video module's `VideoProfile` lives for the whole
  session, so the rule costs it nothing. Alternative: copy into a fixed struct for HEVC only. That does not scale to
  other codecs.
- **V3. Usages: add three bits.** `ImageUsageBits::VideoEncodeSource`, `ImageUsageBits::VideoEncodeDpb` and
  `BufferUsageBits::VideoEncodeDestination`, in the `<what uses it><role>` form. Each one maps to its usage flag, the
  `VIDEO_ENCODE` stage, the `VIDEO_ENCODE_READ`/`WRITE` access, and the image layouts `VIDEO_ENCODE_SRC`/`DPB`
  (`rhi_resource_barriers`). WebGPU refuses them with `UnsupportedUsage`. **This changes the 2026-11-21 decision "no
  video" in the barrier vocabulary**, so it needs her word. Encode only; decode waits for a need.
- **V4. NV12: a format entry, flags from the format, and plane views made by the video module.**
  - Add `ImageComponentFormats::G8_B8R8_2Plane420` (foundation) and its `VK_FORMAT_G8_B8R8_2PLANE_420_UNORM` row. The
    WebGPU table has no row, so WebGPU refuses it.
  - A multi-planar format always gets `MUTABLE_FORMAT | EXTENDED_USAGE` from the context. There is no new flag: the
    context knows the format. `EXTENDED_USAGE` lets the image take STORAGE when only the plane formats support it.
  - Add `ImageAspectFlags::Plane0` and `Plane1` (the enum has free bits).
  - Plane views: today an image has one view (`ViewInfo`), and `GraphicsResource` has one `VkViewHandle`. Recommended:
    the video module makes its two plane views itself with `vkCreateImageView` on the unwrapped `VkImage` (R8 for
    plane 0, R8G8 for plane 1), and destroys them before it destroys the image. The module is Vulkan-only, and it owns
    RAII for every Vulkan Video object already. Alternative: a general `CreateImageView` call with a new view resource
    kind. That is a bigger change, and Loom's NV12 pass (an approved follow-up) may want it later. Build it then.
  - The context does not check the format against the profile (`vkGetPhysicalDeviceVideoFormatPropertiesKHR`). That is
    the video module's job. The validation layer catches a mismatch.
- **V5. Queue family: add the encode family only to video resources.** `Construct` keeps the graphics, compute and
  transfer families for every resource. A video create adds `GetQueueFamilyIndices().VideoEncode` to that one
  resource's concurrent list (when the device made the queue). Why: concurrent sharing across more families can turn
  off image compression on some drivers, so do not widen every resource for one module. A video create on a device
  with no encode queue fails with `UnsupportedUsage`.

Tests when built (resource_context_tests, skipped with the reason when the device has no HEVC encode queue): an NV12
source image and a DPB image created with a profile; a bitstream buffer (host-visible, `VideoEncodeDestination`) that
maps; two plane views made on the image, a compute shader writes both, the readback matches; the encode family in the
sharing list of video resources only; a missing profile or a WebGPU build refuses. Zero validation lines.

## 11. Loom request: `CreateImageView` (2026-11-27; proposal, waits for the author)

The rendergraph agent asks for this. The author approved Loom's NV12 pass with a graph-declared view
(`ImageViewDeclaration` over one plane of an imported multi-planar image). Loom's Vulkan backend needs an R8 view of
plane 0 and an R8G8 view of plane 1 with storage usage, and later mip-range and layer-range views. Loom builds its
core with no GPU first, so there is no hurry. Proposed shape:

```cpp
/** @brief Makes a view of a live image. The view is its own resource: Get() has the view in VkViewHandle and the
 *  image in VkHandle. */
[[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateImageView(GraphicsResource image, const ImageViewCreateInfo& view_info);
```

- `ImageViewCreateInfo` exists already (view type, `Range` with the aspect, mips and layers, `FormatOverride`). Add
  `std::optional<ImageUsageBits> Usage`: the view's usage (`VkImageViewUsageCreateInfo`). A plane view needs it,
  because the NV12 image has usages (`VideoEncodeSource`) that the R8 format does not support. `nullopt` means the
  image's usage.
- Checks on the worker: the range is inside the image, the format override is compatible (a plane format for a plane
  aspect, the same size class for a mutable image), the usage is a subset of the image's usage. Failure:
  `InvalidCreateInfo` (or `ViewCreationFailed` when Vulkan refuses).
- A new `ResourceType::ImageView`. `DestroyResource(view)` retires the view alone, with the normal retirement rule.
- **Destroying the image also retires all its views**, with the same wait. Recommended over "refuse to destroy an
  image with live views": the owner then destroys one thing, and an old view handle fails with `StaleResource`.
- This lifts V4's "RhiResources makes no plane views": once it exists, the video module uses it instead of its own
  `vkCreateImageView`. `ImageCreateInfo::ViewInfo` stays refused on a multi-planar image.
- WebGPU: mip and layer views through `Texture::CreateView`. Multi-planar images are refused, as today.
- Tests: plane views written by compute (the B3 test, moved onto this call); a mip-range view and a layer view of an
  array image, each read by a compute shader; a bad range, an incompatible format and a usage that is not a subset are
  refused; destroying a view leaves the image working; destroying the image makes its views stale.
- **Approved 2026-11-27, as proposed.** (She had views in this API long ago, removed them with the MPI setup for lack
  of use, and wants them back now.) Hierarchy, as answered to her: a flat, one-level tree in the worker's registry,
  the same pattern as `PlacedIn` and `MemoryHeap::PlacementCount`. The view entity has `ViewOf { Image }`; the image
  has a `ViewCount` that goes up at create and down when a view's objects are freed. A view of a view is refused
  (`WrongResourceKind`). Image destroy: tag the image and every view of it `Retiring` at once (one scan of the
  `ViewOf` entities, skipped when `ViewCount` is 0), and give the image one retirement entry that destroys its
  views' `VkImageView`s first and then the image. A view destroyed earlier keeps its own entry; when that entry finds
  its entity already freed, it only completes its future. That is safe: the image entry captured its wait values
  later, so they are at least the view's. No usage state: the link is ownership, not tracking.
