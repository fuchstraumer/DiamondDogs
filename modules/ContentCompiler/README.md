# ContentCompiler (`cc`)

`ContentCompiler` is a demand-driven, content-addressed DAG compiler. It validates authored node graphs, interns deduplicated recipes keyed by a 128-bit hash (XXH3, non-cryptographic) of everything affecting their output, and executes only what changed.

The core target (`content_compiler`) depends only on `foundation` (no Vulkan, RHI, or Loom; key/descriptor primitives live in `foundation/include/content/`). GPU compute kinds live in a separate target, `content_compiler_gpu` (`gpu/`).

For design rationale, executor invariant proofs, GPU retirement traps, and test-verification notes, see [`HISTORY.md`](HISTORY.md).

---

## Core Model

- **Content-addressed deduplication:** Every edit produces a new recipe key and a new `RecipeId`—no explicit invalidation logic exists. Two nodes with identical kind, parameters, and input keys intern to the same `RecipeId` (IDs start at `1`; `0` is invalid).
- **Single-threaded core:** The executor and all `cc` APIs run on one thread with no locks. Long-running CPU work offloads explicitly to `foundation::WorkerThreads` via `Context::Workers()`.
- **Unified state:** One `NodeRow` per `RecipeId` holds execution state, cached artifacts, and failure memos, preventing cache/state desynchronization.

---

## Technical Layout

| Path | Responsibility |
|---|---|
| `include/ContentTypes.hpp`, `ContentDiagnostic.hpp` | Core enums/IDs (`ArtifactKind`, `SlotUse`, `GpuUse`, `KindId`, `RecipeId`, `Slot`, `Output`, `PayloadsFit`) and diagnostic codes. |
| `include/KindRegistry.hpp`, `ParamsBox.hpp` | Compile-time `Kind` concept, type-erased `KindOps`, and heap-boxed `ParamsBox`. |
| `include/RecipeTable.hpp`, `RecipeHold.hpp`, `Ingest.hpp`, `src/IngestValidation.*` | Recipe interner (XXH3-128 + canonical byte comparison), `RecipeHold` lifetime pin, 2-phase validation, Kahn topological sort, and cycle extraction. |
| `include/GraphJson.hpp`, `GraphAutosave.hpp` | JSON graph loader and writer (`ReadGraphJson`, `WriteGraphJson`, schema v1) using private `nlohmann::json`; `SaveGraphFile` and `GraphAutosave`. |
| `include/AssetKind.hpp` | `cc.Asset`: one authored asset as a node, and `DecodeAsset<T>` for the kinds that read it. |
| `include/SourceTable.hpp`, `SourceKind.hpp`, `src/OpenSourceFile*.cpp` | Content-hashed external file registry (`cc.Source`, zero-copy mmap on Windows, copy read elsewhere). |
| `include/Executor.hpp`, `ExecutorTypes.hpp`, `include/MemoryPressure.hpp` | Demand-driven coroutine executor (`Executor`, `Root`, `RootView`, `Transience`, `Context`, `Inputs`) and `MemoryReport` pressure checks. |
| `src/NodeRow.hpp`, `src/MemoryQueue.*` | Explicit `RowState` variant FSM (`k_IsLegalMove`) and dual-resource (GPU + RAM) admission queue. |
| `include/ArtifactTable.hpp`, `ArtifactStore.hpp`, `src/ResultIndex.*`, `src/WriteWholeFile*.cpp` | Ref-counted in-memory artifact table and persistent disk cache (`.ccresult`, in-memory byte-budgeted LRU index, mapped/stream writers). |
| `include/ToolTable.hpp`, `ToolKind.hpp`, `ToolRun.hpp`, `ScratchFolder.hpp`, `src/KindHealth.*`, `src/ChildWatchdog.*` | Outside programs: `cc.Tool`, `RunTool`, the working folders, the crash limit of a kind and the timeout of a child. |
| `include/FieldKinds.hpp` | Built-in 2D float-grid CPU kinds (`field.Const`, `field.ScaleBias`, `field.Add`). |
| `gpu/include/GpuKindTypes.hpp`, `GpuKind.hpp`, `GpuBatch.hpp`, `GpuFieldKinds.hpp` | `content_compiler_gpu`: Loom-backed `GpuProgram` per GPU subgraph shape, `GpuProgramHold`, async record/tick batch, and `gpufield.*` kinds. |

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
- **`Params` hold values, never identities:** A type whose descriptor has `NotABuildInput = true` is refused anywhere inside `Params`, at compile time. `vy::AssetId` has it, so `vy::Ref` and `vy::Link` are refused too: an asset ID or path hint in a key would make a rename or a copy recompute the result. Pass the content of another asset through a slot.
- **Multiple outputs:** A single kind may declare multiple `Output` entries (e.g., `Height`, `Normal`, `Stats`) of mixed `CpuBytes` and `GpuImage` kinds.
- **Payload tags:** `Slot` and `Output` accept an optional fourth string describing the payload from general layout to specific semantic quantity (with units):

  ```cpp
  cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Field2D/HeightM" },
  ```

  `Ingest` rejects edges whose tags do not match (`PayloadsFit`). Two tags fit when one is a whole-segment prefix of the other:

  | Output | Slot | Result |
  |---|---|---|
  | `Field2D/HeightM` | `Field2D/HeightM` or `Field2D` | Fits |
  | `Field2D/TempC` | `Field2D/HeightM` | Rejected: conflicting semantic quantity |
  | `Checkpoint` | `Field2D` | Rejected: incompatible layout |
  | `Field2D` | `Field2D/HeightM` | Fits: generic layout matches specific slot |
  | *(empty)* | *(any)* | Fits: unchecked |

  Tags allow ASCII letters, digits, `_`, `-`, and `.`, separated by single `/` delimiters (invalid tags fail compilation). Tags are excluded from recipe keys so they can be added without bumping `Version`; bump `Version` whenever payload bytes change.
- **Optional opt-ins on the kind struct:**
  - `StopUsage`: defaults to `StopUse::RunsToEnd`. Set `StopUse::StopsEarly` to enable cooperative cancellation.
  - `StoreUsage`: set `StoreUse::Disk` to cache results in `ArtifactStore` (compile-time restricted to `CpuBytes` outputs).
  - `ParamsSchema`: required for `StoreUse::Disk`. It is the literal value of `foundation::reflect::SchemaHash<Params>()`. When `Params` or a type inside it changes, the kind no longer compiles, and clang prints the stated and the new value. Decide whether old results are now wrong, bump `Version` if so, then paste the new value. The check cannot see whether `Version` was bumped. The hash is not in the recipe key, so a change that a migration can translate keeps its results.
  - `ChildProcess`: required for a kind that starts an outside program (see "Outside Programs").
  - `GpuUsage`: controls whether GPU device/driver identity is included in the recipe key (see "GPU Identity in Recipe Keys").
  - `GpuInputUsage`: defaults to `GpuInputUse::Submitted` (starts once GPU inputs are submitted). `Recorded` starts in the same `Tick` for kinds recording into the same `GpuBatch` (required for `GpuKind`).
  - `static uint64_t GpuMemoryBytes(const Params&, const Inputs&)`: declares per-run GPU memory need for `MemoryQueue` admission.
  - `static uint64_t RamBytes(const Params&, const Inputs&)`: declares per-run RAM need (including child processes).
- **Type erasure (`KindOps` and `ParamsBox`):** `Register<K>` generates a static `KindOps` table (`Run`, `DecodeParams`, slot/output spans, params type token). `ParamsBox::Make(value)` stores a heap copy plus a static vtable (copy, destroy, `CanonicalSink` encode, `FindNaN`). Type identity uses the address of a non-`const` per-type variable (`ParamsTypeIdentity<P>()`)—RTTI-free and safe from linker ICF folding.

---

## Recipe Keys, Interning, and Ingestion

### Canonical Key Layout (`MakeRecipeKey` / `RecipeTable`)

Every recipe's canonical byte stream encodes, in order:
1. Domain, encoding version, kind name, and kind version.
2. The kind's `Params`.
3. Connected input slots in declared slot order: `(slot name, input recipe key, producer output name)`. Disconnected optional slots are omitted.
4. For GPU kinds (`GpuUse::CardAndDriver` or `CardOnly`): GPU device identity (and driver identity for `CardAndDriver`).

Keys hash the **output name** (not index), so reordering `Outputs` preserves cache keys while renaming an output invalidates them. Ingestion resolves names to indices (`RecipeInputRef::Output`) for fast execution.

`RecipeTable` hashes canonical bytes with XXH3-128 and compares full canonical bytes on every lookup: matching bytes return the existing `RecipeId`; differing bytes with the same hash raise `KeyCollision` without merging. References from `Get()` remain valid until the recipe is reclaimed.

There is no built-in preview/final quality flag. Kinds that support multiple resolutions encode resolution directly in `Params`.

### GPU Identity in Recipe Keys (`GpuUse`)

Different GPU models never share cached results. Across driver updates, recompute results that could be *wrong*, and retain results that are merely *non-identical*:

| `GpuUsage` | Hashed into key | Effect of a driver update |
|---|---|---|
| `NoGpu` | Nothing | Unchanged |
| `CardAndDriver` | Card + driver | Invalidates key (recomputes) |
| `CardOnly` | Card only | Unchanged (for long stochastic/chaotic simulations where a new driver yields a different valid run, not a more correct one) |

- Defaults to `CardAndDriver` for any kind with a GPU slot, GPU output, or `GpuMemoryBytes`, and `NoGpu` otherwise. Declaring `NoGpu` on a GPU kind fails compilation.
- Kinds that invoke the GPU internally (e.g., spawning a GPU child process or booting a device directly) must explicitly opt into `CardAndDriver` or `CardOnly`.
- Downstream consumers (including CPU kinds) inherit key changes automatically via their input keys. Previous results keep their old keys, so rolling back a driver reuses them and named results are never overwritten.
- `RegisterGpuKind` supplies `GpuIdentity` to `KindRegistry`. Without a `GpuBatch`, call `KindRegistry::SetGpuIdentity` before `Freeze()` (`Freeze()` asserts if any disk-cached GPU kind lacks an identity).

### Recipe Lifetime (`RecipeHold` and `FreeUnusedRecipes`)

Open graphs pin their recipes through `IngestResult::Hold` (`RecipeHold`). Retain the active `IngestResult` while the graph is open, and replace it after retargeting roots to the next edit:

```cpp
cc::IngestResult edited = *cc::Ingest(graph, registry, recipes);
root.Retarget(edited.NodeRecipes[node], cc::Transience::Transient);
open = std::move(edited); // previous edit's unshared recipes become eligible for reclamation
```

`Executor::FreeUnusedRecipes()` reclaims every recipe (and forgets its failure memo) not reachable from:
- an active `RecipeHold`;
- any `Root` (its target, currently shown outputs, or error origin);
- any `NodeRow` that is wanted, unfinished, or holds cached outputs.

`Root::Retarget()` triggers `FreeUnusedRecipes()` automatically when the table exceeds `k_MinRecipesBeforeFree` (4096) and has doubled since the previous sweep.

- **Generational IDs:** Freed slots are recycled with an incremented `Generation`. `RecipeTable::Get` and `Executor` assert on stale IDs.
- **No ID-order assumptions:** After slot reuse, an input can have a higher numeric `RecipeId::Value` than its consumer.
- **Small-result cap:** Because the transient budget tracks bytes rather than recipe metadata, at most `k_MaxResultsOfClosedGraphs` (4096) unwanted results from closed graphs are retained.
- **One executor per table:** Binding a second executor to the same `RecipeTable` asserts.

### Two-Phase Ingestion (`Ingest`)

- **Phase 1 (Validate all):** Collects every diagnostic in deterministic order without early exit: node kinds/params (`UnknownKind`, `ParamsTypeMismatch`, `NaNParameter` with relative `FieldPath` like `Nested.Weights[2]`) → edges (`DanglingEdge`, `UnknownSlot`, `SlotAlreadyConnected`, `UnknownOutput`, then `SlotKindMismatch` or `SlotPayloadMismatch`) → `MissingRequiredSlot` (also fires when an edge failed) → `CycleDetected` (walks backward from the lowest Kahn-unsorted node to isolate one exact cycle).

  | Code | `Diagnostic::Nodes` contains |
  |---|---|
  | `UnknownKind`, `ParamsTypeMismatch`, `NaNParameter`, `MissingRequiredSlot` | The offending node |
  | `DanglingEdge` | Whichever endpoint exists (empty if both are out of range) |
  | `UnknownSlot`, `SlotAlreadyConnected`, `SlotKindMismatch`, `SlotPayloadMismatch` | The consumer node |
  | `UnknownOutput` | The producer node |
  | `CycleDetected` | Cycle nodes in edge order, starting at the lowest index |
  | `MalformedGraphFile`, `InvalidParams`, `SourceFileNotReadable` (graph files) | The offending node, when node-scoped |
  | `DuplicateNodeName` (graph files) | Both nodes, earlier index first |
  | `UnknownNodeName`, `UnsupportedGraphFile` (graph files) | Empty (message includes edge index or version) |

- **Phase 2 (Prepare → Check → Intern):** Runs only if Phase 1 passed. Encodes canonical bytes and keys in deterministic Kahn order (lowest authored index first), checks for hash collisions against `RecipeTable` and within the batch, and interns all recipes atomically. Rejected graphs never mutate `RecipeTable`.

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

- Structural keys are lowercase (`schema`, `version`, `data`); `params` fields use each kind's `Describe` names.
- Node names exist only for file edges and diagnostics (`GraphFile::NodeNames`); renaming a node never changes recipe keys.
- `params` is optional (decoded as `{}` for defaults). Decoding is strict: unknown fields or decode warnings produce `InvalidParams`, and unknown structural keys produce `MalformedGraphFile`. Every edge must specify `output`.
- Performs structural validation only (`MalformedGraphFile`, `UnsupportedGraphFile`, `DuplicateNodeName`, `UnknownKind`, `UnknownNodeName`, `InvalidParams`, `SourceFileNotReadable`); graph semantics (cycles, missing slots) are validated by `Ingest`.

### Saving and Autosave (`SaveGraphFile`, `GraphAutosave`)

```cpp
cc::GraphAutosave autosave{ folder / "planet.autosave.json", cc::k_DefaultAutosaveNanoseconds };

autosave.MarkChanged();                                                                                // after each edit
const std::vector<cc::Diagnostic> problems = autosave.Tick(file, foundation::MonotonicNanoseconds());  // once per frame
const std::vector<cc::Diagnostic> last = autosave.SaveNow(file);                                       // before exit
```

- **Cadence:** Writes immediately on the first edit, then at most once per interval (default 1 s), guaranteeing the final state of a slider drag is saved.
- **Atomic writes:** Serializes to `<file>.part`, flushes to disk, and renames over the target. On failure, the existing file stays intact and the next interval retries.
- **Incomplete graphs:** Cycles, open slots, and non-finite float parameters (`NaN`, `±Inf`) round-trip cleanly on save/load; `Ingest` subsequently reports cycles, open slots, and `NaN` parameters.
- **Refused on save:** Missing or duplicate node names, out-of-range edge endpoints, `cc.Source` nodes missing a path in `GraphFile::NodeFiles`, or invalid UTF-8.
- **Path resolution:** Keep autosave files in the original graph's directory so relative `cc.Source` paths resolve identically.

`ReplaceTextFile()` (`TextFile.hpp`) is the same atomic write for any text. `GraphDocument` saves its files with it.

### Authored Assets (`cc.Asset`)

`MakeAssetNode(type, data_json)` brings one authored asset into a graph. A consuming kind takes it through a slot tagged `Asset` or `Asset/<type>`, and reads it with `DecodeAsset<T>`:

```cpp
const std::expected<ocean::SeaState, std::vector<cc::Diagnostic>> sea = cc::DecodeAsset<ocean::SeaState>(inputs.Get(0));
```

- **The key comes from the type name and the content.** `data_json` is the canonical JSON of the value, with prototypes flattened. It must not contain an asset ID, a name or a path hint, so a rename or a copy keeps the key. `cc` cannot check that: whoever makes the node must see to it.
- **The recipe owns a copy of the content.** No snapshot of the content store stays pinned, and no table has to outlive the graph. The content is in RAM up to three times (parameters, canonical bytes, artifact), so use it for authored values. Bulk data goes through `cc.Source`.
- **`DecodeAsset` refuses** another type, an unknown field and a value outside its `Range`, and reports `AssetNotReadable` with the field path. A missing field keeps its default.
- **`T` must not contain an asset ID** (`NotABuildInput`), at compile time.

### External Files (`cc.Source` and `SourceTable`)

External files enter as `cc.Source` nodes (`"file": "relative/path"` in place of `"params"`), never as path parameters. `SourceTable::Add` opens the file and hashes its contents; the hash becomes the node's parameter, so moving a file or saving identical bytes preserves cache keys. Pass the table to `executor.UseSources(sources)`. Output `Contents` is a zero-copy mapped `CpuBytes` artifact—always read `CpuBytes` artifacts via `Artifact::ReadBytes()` (not `.Bytes`). `Contents` carries no payload tag; consuming kinds validate the raw bytes themselves.

---

## Executor, Cancellation, Budget, and Disk Cache

### Execution State Machine (`Executor`)

Each `NodeRow` stores a `RowState` (`std::variant` over eight discrete state structs):

| State | Per-state payload |
|---|---|
| `RowIdle`, `RowQueued`, `RowReady` | None |
| `RowWaiting` | `Unresolved` input edge count |
| `RowRunning` | Active coroutine `Context*` |
| `RowRecorded` | Recorded `RowOutputs` |
| `RowSucceeded` | `RowOutputs`, `StoreState`, intrusive LRU links |
| `RowFailed` | `ContentError` |

- **`RowState::Move<From...>(to)`** is the sole state-transition path. Illegal transitions fail compilation via `k_IsLegalMove<From, To>`; Debug builds assert the runtime source state matches `From...`.
- Pointers into a `RowState` alternative dangle after any `Move()` or `rows` reallocation.
- `Wanted`, `Dependents`, `EarlyDependents`, and `Strongest` live on `NodeRow` across states.

Two counters govern scheduling and cancellation:
- **`Unresolved`:** Unfinished input edges (Kahn in-degree). Reaching `0` spawns the coroutine in the same `Tick`, allowing chains to complete in one `Tick`.
- **`Wanted`:** Active demand count (`1` per `Root` targeting the row + `1` per `Waiting`/`Queued`/`Ready`/`Running` dependent edge). Pins inputs while consumers execute and prevents one requester from cancelling a shared node.

| Trigger | Transition |
|---|---|
| `Wanted` 0 → 1 on `Idle` | Enters `Waiting`. If `ArtifactStore` hits, transitions straight to `Succeeded` without wanting inputs; otherwise wants each input. |
| `Unresolved` → 0 while wanted | Enters `Ready` and spawns coroutine (or `Queued` first if memory-budgeted or under pressure). |
| `Wanted` → 0 while `Waiting` or `Queued` | Cancels back to `Idle` and releases inputs. |
| `Wanted` → 0 while `Ready` | Cancels on coroutine entry (avoids double-spawn if re-wanted before start). |
| Coroutine begins | Enters `Running`. |
| Returns `Recorded` | Enters `Recorded`: outputs exist, GPU submission pending. Dependents with `GpuInputUse::Recorded` start in the same `Tick`; other dependents, roots, and `Idle()` wait. |
| `GpuBatch` reports a `Recorded` run | Submitted → `Succeeded`. Failed → `Failed` and cascades to all dependents (including early starters). |
| `Wanted` → 0 while `Running` | Requests stop if `StopsEarly`; otherwise runs to completion and caches result. |
| Returns `Stopped` | Discards outputs; releases inputs to `Idle` (or restarts if re-wanted). |
| Returns `Succeeded` / `Failed` | Notifies dependents (failures propagate `InputFailed` sharing one `FailureId`), then releases inputs. Unset or wrong-kind outputs fail with `MissingOutput`. |

`want()` runs an iterative DFS over `foundation::SmallVector<RecipeId, 16>` (`RecipeList`) to avoid stack overflow on deep chains. Unwants from immediate failures defer until the walk ends (see [`HISTORY.md`](HISTORY.md#cc-exec-01)).

### Worker Offload and Cooperative Cancellation

```cpp
const Artifact& source = inputs.Get(0);
context.SetOutput(0, co_await context.Workers()->Run([&source] { return Compute(source.ReadBytes()); }));
```

Register workers via `executor.UseWorkers(workers)`. Worker lambdas may read captured params/artifacts and call `Context::StopRequested()` and `Context::SetProgress()`, but must not call other `Inputs` or `Context` methods.

Cancellation is cooperative (`StopsEarly` kinds only): `StopRequested()` reads a sticky 3-state atomic (`NotRequested → Requested → Seen`). A new `want()` can retract `Requested`, but once `Seen`, the run cannot un-see it—preventing partial results from being cached. Returning `Stopped` without observing a stop request fails the row. Return `Stopped` (not `Failed`) on cancellation, because failures are memoized until retry or reclamation.

### Memory Budgets (`SetGpuMemoryBudget`, `SetRamBudget`)

`MemoryQueue` caps the sum of declared `GpuMemoryBytes()` and `RamBytes()` across active runs. Ready runs whose demand exceeds remaining budget wait in `RowQueued` (`TargetState::WaitingForMemory`) with no coroutine allocated, so cancellation is immediate. Recorded GPU runs retain their budget until the GPU finishes execution.

- **Atomic dual-resource grant:** Runs needing both RAM and GPU memory acquire both simultaneously, preventing deadlock.
- **Oversized runs:** A run exceeding an entire budget starts once no other run holds that resource; runs using only the other resource continue concurrently.
- **Anti-starvation order:** FIFO per resource. A smaller run may bypass the queue head only while older active runs alone block the head, keeping interactive scrubs responsive without starving large jobs.
- **Dynamic defaults:** Without explicit `SetGpuMemoryBudget` / `SetRamBudget`, defaults query `GpuArtifactOwner::AvailableGpuBytes()` (largest device-local heap budget minus usage minus 1/8 reserve; serializes if unavailable) and available system RAM minus 1/8 total RAM whenever a run waits with zero currently held.
- **Exceeding machine RAM:** Runs declaring more RAM than the machine possesses fail immediately with `NotEnoughRam`.
- **Self-reported:** In-process kinds are trusted. For a kind that uses `RunTool`, `RamBytes()` is also the hard memory limit of the child.

### Memory Pressure (`CheckMemory`)

Call `executor.CheckMemory()` roughly once per second to cross-check declared budgets against actual OS and process memory:

```cpp
const cc::MemoryReport report = executor.CheckMemory();

if (report.Pressure != cc::MemoryPressure::Normal)
{
    ShowWarning(cc::MessageOf(report));
    problems = autosave.SaveNow(file);
}
```

| Pressure | Enters | Exits (hysteresis) |
|---|---|---|
| `MachineIsLow` | Available RAM (or commit) `< 1/16` of total | Available `>= 1/8` of total |
| `ProcessIsLarge` | Unexplained process memory `> 1/4` of total RAM (`SetUnexplainedMemoryLimit`) | `< 3/4` of limit |

Under pressure, no new runs start (`TargetState::WaitingForMemory`) and all unreferenced freeable results are evicted (writing `StoreUse::Disk` kinds first). Active runs finish normally, and scheduling resumes automatically once pressure clears. `Executor` never exits the process—policy stays in the application.

### Eviction Policy (`SetTransientBudget`)

Results displayed by a `Root` or read by an unfinished run are always pinned. Other unused results follow:

| Unwanted result | Eviction rule |
|---|---|
| `Transient` | Evicted LRU when exceeding `transientBudget` (default `256 MiB`). |
| `Transient`, `StoreUse::Disk` | Written to disk before eviction. |
| Already on disk | Evicted on write completion; reloaded results stay within `transientBudget` and remap zero-copy on next demand. |
| `Committed`, not on disk | Pinned while its graph (`IngestResult`) remains open (`PinnedBytes()`); becomes transient once closed. |

`transientBudget` counts `Bytes` and `GpuByteSize`; memory-mapped files count as `0`.

- **Backpressure on slow/full disks:** Pending writes may queue up to `4x` the transient budget (one larger result is always allowed). Above that cap—or after a write failure—only the newest unsaved result stays pinned while older unsaved results are dropped.
- **Commit lifetime and propagation:** Commits expire when their `IngestResult` closes (detected on the next `Retarget` or `CheckMemory`). Committing a target promotes all existing or in-flight upstream rows to `Committed` without restarting already-evicted inputs.

### Taking Ownership (`Root::Take`)

To transfer finished CPU outputs out of `cc` without duplicating large buffers:

```cpp
if (!root.View().Stale)
{
    std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();
}
```

- Moves buffers with `CopiedBytes == 0` when no other root, active run, or pending disk write references them; copies otherwise. Persistent non-zero `CopiedBytes` indicates another active holder.
- Memory-mapped artifacts share their mapping without copying (treat as read-only).
- Clears the root's shown result and releases its target if they matched; a later demand recomputes or reloads from disk.
- Refuses GPU outputs (`TakeError::GpuResult`), since `GpuBatch` owns GPU images.

### Failures and `Root::Retry`

Failures are memoized until explicitly retried or reclaimed. `Root::Retry()` clears the failure on the target and every row sharing its `FailureId`, then restarts them (waiting if an active run is still referencing a failed row).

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
- **Load & write rules:** `StoreUse::Disk` rows write on commit or before transient eviction (offloaded to workers when available; `Idle()` stays false until writes finish; failures record `LastProblem` without failing the row). `Load` verifies header hash and recipe bytes byte-for-byte, maps outputs zero-copy, and updates mtime for LRU; `Verify()` also hashes payload bytes.
- **Free disk space:** Writes preserve at least `MinFreeDiskBytes` (default 10 GiB), evicting oldest unnamed entries only if doing so frees enough space; otherwise fails with `NotEnoughDiskSpace` without deleting anything. Files are pre-sized before writing so full-disk errors fail cleanly.
- **Compression (`CompressFiles`, enabled by default):** Applies transparent filesystem compression on NTFS after writing files `>= 64 KiB` on the worker thread; budget tracks on-disk size.
- **In-memory index & pins:** `Open` scans the directory once (`StoreCounts::FolderScans == 1`) and maintains an in-memory byte-budgeted LRU (`ResultIndex`). `AddName` pins a key via a file under `names/` (excluded from budget). Multiple stores sharing one directory remain safe: `names/` is re-read before deletion and missing files return `Missing`, though combined unnamed size may temporarily exceed the budget until the next `Open`.

### Outside Programs (`cc.Tool`, `RunTool`)

A kind that starts a program (an encoder, an importer) states its limits, takes the program through a slot, and calls `RunTool`:

```cpp
struct EncodeKind
{
    static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
    static constexpr cc::ChildProcessRules ChildProcess{ .TimeoutSeconds = 120 };
    static constexpr std::array Slots
    {
        cc::Slot{ "Encoder", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
        cc::Slot{ "Image", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
    };
    static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);
    // Name, Version, Params, Outputs and Run as for each kind
};

cc::ToolRun run;
run.Arguments = { "in.png", "out.ktx2" };
run.InputFiles = { { "in.png", inputs.Get(1).ReadBytes() } };
run.OutputFiles = { "out.ktx2" };
cc::ToolResult made = co_await cc::RunTool(context, inputs.Get(0), std::move(run));

if (made.Status != cc::KindStatus::Succeeded)
{
    co_return cc::KindResult{ .Status = made.Status }; // RunTool() reported the problem
}
```

```cpp
const auto encoder = tools.Add({ .Folder = folder, .Program = "encoder.exe", .OtherFiles = { "codec.dll" } }); // cc::ToolTable
const uint32_t node = addNode(cc::MakeToolNode(*encoder));
executor.UseWorkers(workers);
executor.UseTools(tools, **scratch); // cc::ScratchFolder::Open(parent)
```

- **A tool is a declared set of files.** The key is the hash of each file name and its contents, with the program first. A moved folder keeps the key; a new DLL changes it. The files stay open, so nobody can replace them (a rebuild of the tool fails) until the `ToolTable` is destroyed.
- **What the key does not contain:** a DLL that is not in the list, the environment variables, and what the program reads from elsewhere on the machine. `cc` cannot detect these.
- **Compile-time rules for `ChildProcess`:** `TimeoutSeconds` is stated and `CrashWindowSeconds` is at least `MaxCrashes * TimeoutSeconds`; the kind is `StopsEarly`; it states `RamBytes()`; it has a required slot with `k_ToolPayload`.
- **Each run works in an empty folder of its own,** which is deleted after the run. File names are plain names with no folder. `ScratchFolder::Open` deletes what ended processes left in the parent.
- **A run occupies one worker thread** until the child ends, so the worker count limits how many programs run at once. The worker looks at the timeout and the stop request every 20 ms.
- **The end of the child** ends every process that it started.

| The program | The row | Counts as a crash |
|---|---|---|
| Exits with 0 and wrote each output file | Succeeds | No |
| Exits with another code, or an output is missing, or stdout is above 4 MiB | `ToolFailed`, with the end of stderr | No |
| Crashes (also: a DLL is missing, or an allocation above `RamBytes()` makes it crash) | `ToolCrashed` | Yes |
| Runs longer than `TimeoutSeconds` | `ToolTimedOut` | Yes |
| Is not wanted anymore | Stops, with no failure | No |

**Broken kinds:** `MaxCrashes` crashes within `CrashWindowSeconds` (3 in 600 by default) break the kind for the session. Its rows then fail with `ContentErrorCode::KindBroken` and start nothing; runs that wait for a worker are refused too. Results that exist, in memory or on disk, stay usable. All refused rows share one `FailureId`. `Executor::BrokenKinds()` lists the kinds, and `ResetBrokenKind(kind)` forgets the crashes and starts every refused row that a root still wants. `Root::Retry()` alone is refused again.

- A machine that slept, or an app that stopped in a debugger, does not use up the timeout: a gap counts as one second at most.
- `abort()` in a Debug CRT exits with 3, which looks like an error exit and does not count.
- `RunTool` and `ScratchFolder` exist on Windows only.

### Built-In CPU Field Kinds (`FieldKinds.hpp`)

`RegisterFieldKinds(registry)` registers three 2D float-grid kinds tagged `k_FieldPayload` (`Field2D`) (`uint32_t Width, Height` + row-major `float` samples via `MakeFieldArtifact` / `ReadFieldArtifact`, max `4096 × 4096`): `field.Const` (default size `0 × 0` intentionally fails if omitted), `field.ScaleBias` (`Scale = 1, Bias = 0`), and `field.Add` (matching dimensions required).

### Teardown Order

Destroy all `Root` objects (may trigger disk writes) → call `Shutdown()` and tick the scheduler until `Idle()` → destroy `Executor` (asserts `Idle()`; `ArtifactTable` asserts zero leaked holds) → destroy `WorkerThreads`, `ArtifactStore`, `ScratchFolder` and `ToolTable` → destroy scheduler.

---

## GPU Kinds (`content_compiler_gpu`)

`content_compiler_gpu` links `content_compiler`, `loom_vulkan`, and `rhi_resources` to execute compute kinds (`assets/shaders/compute/ContentCompiler/ContentFields.slang`, cooked via `CC_GPU_FIELD_SHADER_MODULE`) inside Loom graphs.

### Architecture: One `GpuProgram` per GPU Subgraph Shape

`GpuBatch::OpenGraph(graph, registry, ingest)` projects the GPU subgraph of an authored graph, reuses an existing managed `GpuProgram` with matching GPU node kinds and edges (or compiles a new one via `AddProgram`), binds recipes, and returns a `GpuProgramHold`:
- Each GPU node becomes an `OnTrigger` dispatch pass (`Cc<p>.Node<n>`), its outputs become `AnyExtent` imported images (`Cc<p>.Node<n>Out<o>`), GPU edges bind producer outputs to consumer slots, and shader parameters use `Cc<p>.Node<n>Params`.
- **Pure-CPU edits** do not change the GPU subgraph shape and reuse the existing `GpuProgram` without re-realization.
- **Param edits** reuse the existing program. **GPU topology edits** compile a new program; closed programs are cached LRU up to `k_MaxClosedPrograms` (8) for fast undo/redo and evicted by `Tick()` once the batch is quiet.
- **Shared recipes:** Equal GPU nodes or multiple programs sharing a recipe execute in the node bound last; other readers consume that image on a subsequent submit because Loom orders passes per import row.

### Core Seam & Async Record-Without-Wait

The CPU core never touches Vulkan types: `Artifact::Gpu` stores an opaque `GpuArtifactId`, and `GpuSeam` passes a forward-declared `GpuBatch*` plus a `GpuArtifactOwner` (`ReleaseGpuArtifact`) callback so `ArtifactTable` releases GPU images on final drop or failed runs.

`GpuRun<K>` records into Loom without stalling for the GPU:
1. Checks import-row **claims** (each row tracks its current image and active claim count). If an unsubmitted pass still holds an input or output row, or produces an input in another row, yields one `Tick` and retries.
2. Requests `R32Float` storage images from `ResourceContext`, uploads parameters, and returns `KindStatus::Recorded`.
3. Dependent GPU runs execute in the same `Tick` and record into the same Loom submission; Loom inserts barriers automatically.
4. `GpuBatch::Tick(dt)` supplies and triggers each recorded node once its images exist and all upstream inputs are triggered. Nodes with failed images or inputs are never triggered; post-trigger failures cancel the Loom trigger (`Graph::CancelTrigger`).
5. Submits each program and inspects `LastPlan()`: `Ran` marks outputs `Ready` with `{timeline, value, Submitted}`; transient skips remain triggered; `Failed` / `PipelineFailed` mark outputs `Failed`. A submission failure marks the program lost permanently.
   Each GPU node uses an explicit 3-state variant (`ProgramNodeState`, consumed by value via `TakeState<S>`):

   | State | Data | Transitions |
   |---|---|---|
   | `NodeFree` | None | `Record` → `NodeWaitingForImages` |
   | `NodeWaitingForImages` | `InFlightRun`, image futures | `TriggerNode` → `NodeTriggered`; `FailRun` → `NodeFree` |
   | `NodeTriggered` | `InFlightRun` | `CompleteRun` → `NodeFree`; `FailRun` → `NodeFree` + `CancelTrigger` |

6. Reports submitted, failed, and GPU-finished runs to `Executor` via `GpuRunListener` in topological order.
7. **Re-supplying cached images (e.g. undo):** When an input row holds a different image with zero claims, `Record` calls `ResourceContext::ReferenceResource` in `ComputeShaderUAV` usage with the artifact's `Ready` wait semaphore.
8. **Image retirement:** `GpuBatch` polls each program's submit timeline directly (`DestroyIfUnneeded` / `DestroyFinishedImages`), destroying images only after core release, zero active claims across all programs, and GPU completion in every program that read or wrote the image.

"Submitted" (rather than "GPU finished") completes a result because GPU semaphores order downstream readers; waiting for completion would stall interactive scrubbing.

### Frame Loop & Teardown (GPU)

- **Per frame:** `scheduler.Tick()` (records passes) → `batch.Tick(dt)` (submits Loom graphs) → `ResourceContext::Tick()`.
- **Teardown:** `Shutdown()`, then tick scheduler and batch until `Idle()` → destroy `Root`s and `GpuProgramHold`s → destroy `Executor` (releases GPU artifacts to batch) → destroy `GpuBatch` (waits for last submits).

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **Generic kinds erase semantic payload tags:** `field.ScaleBias` accepts `Field2D/TempC` and emits generic `Field2D`, which can then connect to a `Field2D/HeightM` slot. Validation checks edges individually without propagating tags through kinds.
- **Closed-program eviction waits for batch idle:** `OpenGraph` caches up to `k_MaxClosedPrograms` (8) closed graph shapes for undo/redo; excess closed programs evict on `Tick()` once all programs are quiet (no in-flight or blocked passes and GPU caught up).
- **Non-`const` type-identity token:** `ParamsTypeIdentity<P>()` intentionally uses a non-`const` static variable so MSVC/clang-cl ICF cannot fold identical `const` tokens from distinct parameter structs to the same address.
- **Windows file locking (`SourceTable` and `ArtifactStore`):** Memory-mapped files stay open on Windows, preventing external processes from overwriting a live source file or deleting an actively displayed `.ccresult` file. Write new runs to a new folder or destroy `SourceTable` first.
- **Disk cache and `Version`:** `ArtifactStore` outlives the process. Always bump `Kind::Version` (or hash external binaries into the key) when output semantics change. `Origin` is informational metadata only and is never compared.
- **Double JSON parse of `params`:** `ReadGraphJson` parses with `nlohmann::json`, then re-serializes each node's `params` to text for `DecodeJsonErased` (acceptable for graphs of hundreds of nodes in v0).
- **CPU kinds reading GPU inputs:** Start once GPU work is submitted (not finished) and must synchronize on `GpuArtifactFacts::Ready` themselves.
- **GPU v0 layout and boundary conventions:** All GPU field images are `R32Float` bound as `RWTexture2D` (`ReadOnly` for inputs) so they always rest in `General` (`ComputeShaderUAV`) between submits. Sampled reads (`ShaderReadOnly`) are not yet supported. `AddProgram` rejects CPU nodes feeding GPU nodes directly.
- **`GpuBatch` manages its own timelines:** `ResourceContext` caps registered consumer timelines at `k_MaxConsumerTimelines` (4) and `AppendPendingValues` can stall on un-triggered programs; `GpuBatch` tracks retirement per program directly to avoid both traps. An app puts its own timelines in front of the batch's values.
- **A graph of the app that waits for `GpuArtifactFacts::Ready` must be a reader (`GpuBatch::AddReader`),** or evicting a program destroys a timeline semaphore that an in-flight submit references. After each `GpuBatch::Tick()`, the app re-supplies an image whose `Ready` changed.

---

## Tests

- **CPU unit suite (`content_compiler_tests`):** Covers `KindRegistry`, `ParamsBox`, `RecipeTable` (including `InternComputed` collision tests), `Ingest`, payload tags, graph save/load, `GraphJson`, `FieldKinds`, `SourceTable`, `ArtifactTable`, `Executor` (state machine, budgets, commits), cooperative cancellation/progress, `MemoryQueue` (GPU + RAM), `Root::Retry`, `CheckMemory`, recorded runs with a fake GPU backend, recipe/commit lifetime and `Root::Take`, `ArtifactStore` (mapped and stream backends), and CPU-only `GpuSeam`. `test_main.cpp` redirects Debug asserts to stderr and exits with code `3`.
- **GPU integration (`ContentGpuTest`):** Headless Vulkan with synchronization validation verifying 3-node chains against CPU `field.*` reference across edits, undo, same-frame double edits, topology changes, cached-image re-supply, zero transient budget, busy-GPU image retirement, equal nodes, recipes shared across programs, refused images, refused shaders, long scrubs, GPU program lifecycle/eviction (including pure-CPU edit reuse), and 600 random edits via `GraphDocument` + `LiveGraph`.
