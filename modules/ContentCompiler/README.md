# ContentCompiler (`cc`)

`ContentCompiler` is a demand-driven, content-addressed DAG compiler. It parses authored node graphs, interns deduplicated recipes keyed by a 128-bit hash (XXH3, not cryptographic) of everything that affects their output, and executes only what changed.

The core target (`content_compiler`) depends only on `foundation` (no Vulkan, RHI, or Loom; key/descriptor primitives live in `foundation/include/content/`). GPU compute kinds live in a separate target, `content_compiler_gpu` (`gpu/`).

For design rationale, subtle executor invariant proofs, GPU retirement traps, and test-verification notes, see [`HISTORY.md`](HISTORY.md).

---

## Core Model

- **Content-addressed deduplication:** Every edit produces a new recipe key and a new recipe ID—no explicit invalidation logic exists. Two nodes with identical kind, quality, parameters, and input keys intern to the same `RecipeId` (IDs start at `1`; `0` is invalid).
- **Single-threaded core:** The executor and all `cc` APIs run on one thread with no locks. Long-running CPU work offloads explicitly to `foundation::WorkerThreads` via `Context::Workers()`.
- **Unified state:** One `NodeRow` per `RecipeId` holds the in-flight execution state, in-memory artifact cache, and failure memo, preventing cache/state desynchronization.

---

## Technical Layout

| Path | Responsibility |
|---|---|
| `include/ContentTypes.hpp`, `ContentDiagnostic.hpp` | Core enums/IDs (`Quality`, `ArtifactKind`, `SlotUse`, `KindId`, `RecipeId`, `Slot`, `Output`) and diagnostic codes. |
| `include/KindRegistry.hpp`, `ParamsBox.hpp`, `RecipeParams.hpp` | Compile-time `Kind` concept, type-erased `KindOps`, heap-boxed `ParamsBox`, and `RecipeParams<P>` key wrapper. |
| `include/RecipeTable.hpp`, `Ingest.hpp`, `src/IngestValidation.*` | Recipe interner (XXH3-128 + canonical byte comparison), 2-phase graph validation, Kahn topological sort, and cycle extraction. |
| `include/GraphJson.hpp` | JSON graph loader (`ReadGraphJson`, schema v1) using private `nlohmann::json`. |
| `include/SourceTable.hpp`, `SourceKind.hpp`, `src/OpenSourceFile*.cpp` | Content-hashed external file registry (`cc.Source`, zero-copy mmap on Windows, copy read elsewhere). |
| `include/Executor.hpp`, `ExecutorTypes.hpp`, `src/NodeRow.hpp` | Demand-driven coroutine executor (`Executor`, `Root`, `RootView`, `Transience`, `Context`, `Inputs`). |
| `src/GpuMemoryQueue.*` | Decides which runs that need GPU memory may start, so that together they fit the budget. |
| `include/ArtifactTable.hpp`, `ArtifactStore.hpp`, `src/WriteWholeFile*.cpp` | Ref-counted in-memory artifact table and persistent disk cache (`.ccresult`, mapped/stream writers). |
| `include/FieldKinds.hpp` | Built-in 2D float-grid CPU kinds (`field.Const`, `field.ScaleBias`, `field.Add`). |
| `gpu/include/GpuKindTypes.hpp`, `GpuKind.hpp`, `GpuBatch.hpp`, `GpuFieldKinds.hpp` | `content_compiler_gpu`: Loom-backed `GpuProgram` per graph shape, async record/tick batch, and `gpufield.*` kinds. |

---

## Defining and Registering Kinds

A kind is a static C++ descriptor type verified at compile time by the `cc::Kind` concept:

```cpp
struct ScaleKind
{
    static constexpr std::string_view Name{ "test.Scale" };
    static constexpr uint32_t Version{ 3 };
    using Params = ScaleParams; // default-constructible, with Describe<ScaleParams>
    static constexpr std::array Slots
    {
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
    };

    static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
};

registry.Register<ScaleKind>();
registry.Freeze();
```

- **Compile-time rules:** Slot names must be unique per kind; at least one output is required; output names must be non-empty and unique with a valid `Produces` kind; `Params` must be default-constructible (for JSON decoding). Registering a duplicate name returns `DuplicateKindName`; registering after `Freeze()` asserts.
- **Multiple outputs:** A single kind may declare multiple `Output` entries (e.g., `Height`, `Normal`, `Stats`) of mixed `CpuBytes` and `GpuImage` kinds.
- **Optional opt-ins on the kind struct:**
  - `QualityUsage`: defaults to `QualityUse::InKey` (separate recipes for `Preview` vs. `Final`). Set `QualityUse::Ignored` to share one recipe (`Quality::Any`); calling `Context::Level()` in an ignored kind asserts. Upstream quality-sensitive inputs still split downstream keys.
  - `StopUsage`: defaults to `StopUse::RunsToEnd`. Set `StopUse::StopsEarly` to enable cooperative cancellation.
  - `StoreUsage`: set `StoreUse::Disk` to cache results in `ArtifactStore` (compile-time restricted to `CpuBytes` outputs only).
  - `static uint64_t GpuMemoryBytes(const Params&)`: the GPU memory that one run needs, computed from its parameters. The run waits until that fits the budget. A wrong signature does not compile.
- **Type erasure (`KindOps` and `ParamsBox`):** `Register<K>` generates a static `KindOps` function table (`Run`, `DecodeParams`, slot/output spans, params type token). `ParamsBox::Make(value)` stores a heap copy plus a static vtable (copy, destroy, `CanonicalSink` encode, `FindNaN`). Type identity uses the address of a non-`const` per-type variable (`ParamsTypeIdentity<P>()`)—RTTI-free and safe from linker ICF folding.

---

## Recipe Keys, Interning, and Ingestion

### Canonical Key Layout (`MakeRecipeKey` / `RecipeTable`)

Every recipe's canonical byte stream encodes, in order:
1. Domain, encoding version, kind name, and kind version.
2. `cc.RecipeParams` containing `Quality` and `Params`.
3. Connected input slots in declared slot order: `(slot name, input recipe key, producer output name)`. Disconnected optional slots are omitted.

Keys hash the **output name** (not index), so reordering a kind's `Outputs` preserves cache keys while renaming an output invalidates them. Ingestion resolves names to indices (`RecipeInputRef::Output`) for fast execution.

`RecipeTable` hashes canonical bytes with XXH3-128 and compares full canonical bytes on every lookup: matching bytes return the existing `RecipeId`; differing bytes with the same hash raise `KeyCollision` without merging. The table is backed by a `std::deque`, so references from `Get()` remain valid for the table's lifetime.

### Two-Phase Ingestion (`Ingest`)

- **Phase 1 (Validate all):** Collects every diagnostic in deterministic order without early exit: node kinds/params (`UnknownKind`, `ParamsTypeMismatch`, `NaNParameter` with relative `FieldPath` like `Nested.Weights[2]`) → edges (`DanglingEdge`, `UnknownSlot`, `SlotAlreadyConnected`, `UnknownOutput`, `SlotKindMismatch` checked per output) → `MissingRequiredSlot` (also fires when an edge failed) → `CycleDetected` (walks backward from the lowest Kahn-unsorted node to report one exact cycle, excluding downstream non-cycle nodes).

  | Code | `Diagnostic::Nodes` contains |
  |---|---|
  | `UnknownKind`, `ParamsTypeMismatch`, `NaNParameter`, `MissingRequiredSlot` | the node |
  | `DanglingEdge` | the end of the edge that exists (none if both are missing) |
  | `UnknownSlot`, `SlotAlreadyConnected`, `SlotKindMismatch` | the consumer |
  | `UnknownOutput` | the producer |
  | `CycleDetected` | the nodes of one cycle in edge order, starting at the lowest index |
  | `MalformedGraphFile`, `InvalidParams`, `SourceFileNotReadable` (graph files) | the node, if the problem is in one |
  | `DuplicateNodeName` (graph files) | both nodes, the first one first |
  | `UnknownNodeName`, `UnsupportedGraphFile` (graph files) | none; the message has the edge index or the version |

- **Phase 2 (Prepare → Check → Intern):** Runs only if Phase 1 passed. Computes canonical bytes and keys in deterministic Kahn order (lowest authored index first), checks all keys against `RecipeTable` and each other for collisions, and interns all recipes atomically. Rejected graphs never mutate `RecipeTable`.

---

## Graph JSON and Source Files

### Graph Files (`ReadGraphJson`, Schema v1)

```json
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "ground", "kind": "field.Const", "params": { "Width": 4, "Height": 2, "Value": 1.0 } },
      { "name": "raised", "kind": "field.ScaleBias", "params": { "Scale": 2.0, "Bias": 0.5 } },
      { "name": "total", "kind": "field.Add" }
    ],
    "edges": [
      { "from": "ground", "output": "Field", "to": "raised", "slot": "Source" },
      { "from": "ground", "output": "Field", "to": "total", "slot": "Left" },
      { "from": "raised", "output": "Field", "to": "total", "slot": "Right" }
    ]
  }
}
```

- Structural keys are lowercase (`schema`, `version`, `data`); `params` fields use the kind's `Describe` names.
- Node names exist only for file edges and diagnostics (`GraphFile::NodeNames`); renaming a node never changes recipe keys.
- `params` is optional (decoded as `{}` for defaults). Decoding is strict: unknown fields or decode warnings produce `InvalidParams`, and unknown structural keys produce `MalformedGraphFile`. Every edge must specify `output`.
- Structural validation only (`MalformedGraphFile`, `UnsupportedGraphFile`, `DuplicateNodeName`, `UnknownKind`, `UnknownNodeName`, `InvalidParams`, `SourceFileNotReadable`); graph semantics (cycles, missing slots) are validated by `Ingest`.

### External Files (`cc.Source` and `SourceTable`)

External files enter as `cc.Source` nodes (`"file": "relative/path"` in place of `"params"`), never as path parameters. `SourceTable::Add` opens the file and hashes its contents; the hash becomes the node's parameter, so moving a file or saving identical bytes preserves cache keys. Pass the table to `executor.UseSources(sources)`. Output `Contents` is a zero-copy mapped `CpuBytes` artifact—always read `CpuBytes` artifacts via `Artifact::ReadBytes()` (not `.Bytes`).

---

## Executor, Cancellation, Budget, and Disk Cache

### Execution State Machine (`Executor`)

Each `NodeRow` tracks two per-edge counters:
- **`Unresolved`:** Unfinished input edges (Kahn in-degree). Reaching `0` spawns the coroutine in the same `Tick`, allowing chains to complete within a single `Tick`.
- **`Wanted`:** Active demand count (1 per `Root` targeting the row + 1 per `Waiting`/`Ready`/`Running` dependent edge). Automatically pins inputs while a consumer runs and prevents one requester from cancelling a shared node.

| Trigger | Transition |
|---|---|
| `Wanted` 0 → 1 on `Idle` | Enters `Waiting` immediately. If `ArtifactStore` hits, transitions to `Succeeded` immediately without starting inputs; otherwise wants each input. |
| `Unresolved` → 0 while wanted | Enters `Ready` and spawns coroutine. A run that states GPU memory enters `Queued` first, and becomes `Ready` when its memory fits. |
| `Wanted` → 0 while `Waiting` or `Queued` | Cancels back to `Idle` and releases inputs. |
| `Wanted` → 0 while `Ready` | Cancels itself upon coroutine start (avoids double-spawn if re-wanted before start). |
| Coroutine begins | Enters `Running`. |
| `Wanted` → 0 while `Running` | Requests stop if `StopsEarly`; otherwise runs to completion and caches result. |
| Returns `Stopped` | Stores nothing; releases inputs to `Idle` (or restarts from scratch if re-wanted). |
| Returns `Succeeded` / `Failed` | Notifies dependents (failures propagate `InputFailed` sharing one `FailureId`), then releases inputs. Unset or wrong-kind outputs fail with `MissingOutput`. |

`want()` executes an iterative DFS using `foundation::SmallVector<RecipeId, 16>` (`RecipeList`) to avoid debug stack overflow on deep chains. Unwants triggered by immediate failures during the walk are queued and drained only after the walk ends (see [`HISTORY.md`](HISTORY.md#cc-exec-01)).

### Worker Offload and Cooperative Cancellation

```cpp
const Artifact& source = inputs.Get(0);
context.SetOutput(0, co_await context.Workers()->Run([&source] { return Compute(source.ReadBytes()); }));
```

Register workers via `executor.UseWorkers(workers)`. Worker lambdas may read captured params/artifacts and call `Context::StopRequested()` and `Context::SetProgress()`, but must not call any other `Inputs` or `Context` methods.

Cancellation is cooperative (`StopsEarly` kinds only): `StopRequested()` reads a sticky 3-state atomic (`NotRequested → Requested → Seen`). A new `want()` can retract `Requested`, but once `Seen`, the run cannot un-see it—preventing partial results from being cached. Returning `Stopped` without seeing a request is treated as a failure. Return `Stopped` (not `Failed`) when aborting due to cancellation, because failures are memoized permanently. `Root::CountUnfinished()` counts remaining rows in the target subgraph.

### GPU Memory Budget (`SetGpuMemoryBudget`)

The budget limits the sum of `GpuMemoryBytes()` over the runs in progress. A run with every input ready waits as `Queued` (`TargetState::WaitingForMemory`) until its memory fits, and holds the memory until `Run` ends in any way. No coroutine exists while it waits, so a cancel is immediate.

- **Default `0`:** runs that state memory take turns. An app that never sets a budget is slow, not out of memory.
- **A run larger than the whole budget** starts when no other run holds memory, and runs alone.
- **Order:** oldest first. A smaller run may pass the oldest one only while older runs alone keep the oldest from starting. So a slider stays usable during a long run, and small runs cannot starve a large one.
- **Not counted:** kinds that state nothing (the `gpufield.*` kinds), and finished results. The transient budget counts those.
- **The statement is trusted.** Nothing measures what a run allocates. It sees the parameters only, not the inputs.
- **Where the number comes from:** `ResourceContext::MemoryBudgets()` has it (`BudgetBytes - UsageBytes` of the device-local heap, less a reserve for rendering). Read it only while `GpuMemoryInUse()` is `0`. During a run the driver's numbers already include what that run allocated, and the queue would count the same memory twice. No app does this yet.

### Transient Budget (`SetTransientBudget`)

`Succeeded` transient rows with `Wanted == 0` sit on an intrusive LRU list (default budget `256 MiB`, counting `Bytes` and `GpuByteSize`; mapped source/store files count `0`). Exceeding the budget evicts oldest rows back to `Idle`. `Committed` rows and failure memos are never evicted—commit a graph once before scrubbing parameters to pin slow upstream inputs.

**A commit does not reach inputs that finished before it (known gap).** `want()` raises transience on the target and on the rows that the call starts. If a scrub already made the inputs, a later commit keeps and stores only the target: its inputs stay transient, can be evicted, and are not written to disk.

### Persistent Disk Cache (`ArtifactStore`)

```cpp
const auto store = cc::ArtifactStore::Open({
    .Folder = folder,
    .MaxUnnamedBytes = cc::k_DefaultStoreBytes,
    .Origin = "gpu, driver, app"
});
executor.UseStore(**store);
```

- **Format (`<key>.ccresult`):** Header, output table, canonical recipe bytes, human-readable `Origin`, and 64-byte-aligned output payloads. Written atomically via `.part` (`Open` cleans orphaned `.part` files).
- **Load & write rules:** Only `Committed` rows of `StoreUse::Disk` kinds are written (offloaded to workers if available, where a long run can delay the write; `Idle()` stays false until writes finish; write failures record `LastProblem` without failing the result). `Load` verifies header hash and recipe bytes byte-for-byte, maps outputs zero-copy, and touches mtime for LRU; `Verify()` additionally hashes output payloads.
- **Eviction & pins:** Unnamed entries exceeding `MaxUnnamedBytes` evict oldest-first at `Open` and after each write (the just-written file is always kept). `AddName` permanently pins a key via a small name file (excluded from the budget; remove before reassigning). If any name file is unreadable, eviction aborts safely.

### Built-In CPU Field Kinds (`FieldKinds.hpp`)

`RegisterFieldKinds(registry)` registers three 2D float-grid kinds (`uint32_t Width, Height` + row-major `float` samples via `MakeFieldArtifact` / `ReadFieldArtifact`, max `4096 × 4096`): `field.Const` (default size `0 × 0` intentionally fails if omitted), `field.ScaleBias` (`Scale = 1, Bias = 0`), and `field.Add` (matching dimensions required).

### Teardown Order

Destroy all `Root` objects → call `Shutdown()` and tick the scheduler until `Idle()` → destroy `Executor` (asserts `Idle()` in Debug; `ArtifactTable` asserts zero leaked holds) → destroy `WorkerThreads` and `ArtifactStore` → destroy scheduler.

---

## GPU Kinds (`content_compiler_gpu`)

`content_compiler_gpu` links `content_compiler`, `loom_vulkan`, and `rhi_resources` to execute compute kinds (`assets/shaders/compute/ContentCompiler/ContentFields.slang`, cooked via `CC_GPU_FIELD_SHADER_MODULE`) inside Loom graphs.

### Architecture: One `GpuProgram` per Graph Shape

`GpuBatch::AddProgram(graph, registry)` builds and realizes one Loom graph for all GPU nodes in an authored graph:
- Each GPU node `n` becomes an `OnTrigger` dispatch pass (`Cc<p>.Node<n>`), its outputs become `AnyExtent` imported images (`Cc<p>.Node<n>Out<o>`), edges bind producer output images to consumer slots, and shader params use `Cc<p>.Node<n>Params`.
- **Param edits** keep the graph shape and reuse the existing program (zero re-realization). **Topology edits** require calling `AddProgram` again; `GpuBatch::Bind(program, graph, ingest)` maps recipes to nodes and rejects mismatched shapes.

### Core Seam & Async Record-Without-Wait

The CPU core never touches Vulkan types: `Artifact::Gpu` holds an opaque `GpuArtifactId`, and `GpuSeam` passes a forward-declared `GpuBatch*` plus a `GpuArtifactOwner` (`ReleaseGpuArtifact`) callback so `ArtifactTable` frees GPU images on final release or failed runs.

`GpuRun<K>` records into Loom without stalling for the GPU:
1. Checks row **claims** (each import row holds one image and an active claim count). If an input or output row is claimed by an unsubmitted pass, yields one `Tick` and retries.
2. Creates `R32Float` storage images via `ResourceContext` (`Discard` usage), supplies them to output imports, uploads params, triggers the pass, and returns `Recorded` `GpuImage` artifacts.
3. Dependent GPU runs execute in the same `Tick` and record into the same Loom submission; Loom inserts barriers automatically.
4. `GpuBatch::Tick(dt)` submits each program and inspects `LastPlan()`: executed passes mark outputs `Ready` with `{timeline, value, Submitted}`; transient skips (`NotCreated`, `PipelinePending`, `Propagated`) retain their triggers; permanent skips (`Failed`, `PipelineFailed`) mark outputs `Failed` with batch diagnostics.
5. **Re-supplying cached images (e.g. undo):** When an input row holds a different image and has zero claims, `GpuBatch::Record` calls `ResourceContext::ReferenceResource` in `ComputeShaderUAV` usage with the artifact's `Ready` wait semaphore.
6. **Image retirement:** `GpuBatch` tracks each program's submit timeline directly (`DestroyIfUnneeded` / `DestroyFinishedImages`), destroying images only after core release, zero active claims, and GPU completion.

### Frame Loop & Teardown (GPU)

- **Per frame:** `scheduler.Tick()` (records passes) → `batch.Tick(dt)` (submits Loom graphs) → `ResourceContext::Tick()` (with program timelines).
- **Teardown:** `Shutdown()` and tick until `Idle()` → destroy `Root`s → destroy `Executor` (releases GPU artifacts to batch) → destroy `GpuBatch` (waits for last submits).

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **Append-only v0 `RecipeTable`:** Recipes are never garbage-collected during a session (only their cached artifacts are evicted).
- **Non-`const` type-identity token:** `ParamsTypeIdentity<P>()` intentionally uses a non-`const` static variable so MSVC/clang-cl ICF cannot fold identical `const` tokens from distinct parameter structs to the same address.
- **Windows file locking (`SourceTable` and `ArtifactStore`):** Memory-mapped files stay open on Windows, preventing external processes from overwriting a live source file or deleting an actively displayed `.ccresult` file. Write new runs to a new folder or destroy `SourceTable` first.
- **Disk cache `Version` & `Origin` discipline:** `ArtifactStore` outlives the process and does **not** include `Origin` in the cache key. Always bump `Kind::Version` (or hash external binaries into the key) when output semantics change, and never copy a store across different GPUs/drivers (transfer results as `cc.Source` files instead).
- **Double JSON parse of `params`:** `ReadGraphJson` parses with `nlohmann::json`, then re-serializes each node's `params` to text for `DecodeJsonErased` (acceptable for graphs of hundreds of nodes in v0).
- **Async GPU failure gap (v0):** Because `GpuRun` succeeds upon recording, a later `PipelineFailed` or allocation failure during `GpuBatch::Tick` leaves the `cc` row `Succeeded`; viewers must inspect `GpuBatch::FactsOf` for GPU failure state.
- **GPU v0 layout and boundary conventions:** All GPU field images are `R32Float` bound as `RWTexture2D` (`ReadOnly` for inputs) so they always rest in `General` (`ComputeShaderUAV`) between submits. Sampled reads (`ShaderReadOnly`) are not yet supported. `AddProgram` rejects CPU nodes feeding GPU nodes directly.
- **`GpuBatch` manages its own timelines:** `ResourceContext` caps registered consumer timelines at `k_MaxConsumerTimelines` (4) and `AppendPendingValues` can stall on un-triggered programs; `GpuBatch` tracks retirement per program to avoid both traps.

---

## Tests

- **CPU unit suite (`content_compiler_tests`):** Covers `KindRegistry`, `ParamsBox`, `RecipeTable` (including `InternComputed` collision tests), `Ingest`, `GraphJson` (11 tests), `FieldKinds` (14 tests), `QualityUse` (2), `SourceTable` (7), `ArtifactTable` (4), `Executor` (16 + 4 budget tests), `StopUse`/progress (13 + 1 worker test), GPU memory (8 on the queue alone, 12 through the executor), `ArtifactStore` (19, mapped and stream backends), and CPU-only `GpuSeam` (5). `test_main.cpp` redirects Debug asserts to stderr and exits with code `3` (never opens blocking dialogs).
- **GPU integration (`ContentGpuTest`):** Headless Vulkan with synchronization validation verifying 3-node chains against CPU `field.*` reference across edits, undo, same-frame double edits, topology changes, cached-image re-supply, zero transient budget, and busy-GPU image retirement (`RetirementsPending == 0`).
