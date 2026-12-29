# ContentCompiler (`cc`)

`ContentCompiler` is a demand-driven, content-addressed DAG compiler. It parses authored node graphs, interns deduplicated recipes keyed by a 128-bit hash (XXH3, not cryptographic) of everything that affects their output, and executes only what changed.

The core target (`content_compiler`) depends only on `foundation` (no Vulkan, RHI, or Loom; key/descriptor primitives live in `foundation/include/content/`). GPU compute kinds live in a separate target, `content_compiler_gpu` (`gpu/`).

For design rationale, subtle executor invariant proofs, GPU retirement traps, and test-verification notes, see [`HISTORY.md`](HISTORY.md).

---

## Core Model

- **Content-addressed deduplication:** Every edit produces a new recipe key and a new recipe ID—no explicit invalidation logic exists. Two nodes with identical kind, parameters, and input keys intern to the same `RecipeId` (IDs start at `1`; `0` is invalid).
- **Single-threaded core:** The executor and all `cc` APIs run on one thread with no locks. Long-running CPU work offloads explicitly to `foundation::WorkerThreads` via `Context::Workers()`.
- **Unified state:** One `NodeRow` per `RecipeId` holds the in-flight execution state, in-memory artifact cache, and failure memo, preventing cache/state desynchronization.

---

## Technical Layout

| Path | Responsibility |
|---|---|
| `include/ContentTypes.hpp`, `ContentDiagnostic.hpp` | Core enums/IDs (`ArtifactKind`, `SlotUse`, `KindId`, `RecipeId`, `Slot`, `Output`) and diagnostic codes. |
| `include/KindRegistry.hpp`, `ParamsBox.hpp` | Compile-time `Kind` concept, type-erased `KindOps`, and heap-boxed `ParamsBox`. |
| `include/RecipeTable.hpp`, `Ingest.hpp`, `src/IngestValidation.*` | Recipe interner (XXH3-128 + canonical byte comparison), 2-phase graph validation, Kahn topological sort, and cycle extraction. |
| `include/RecipeHold.hpp` | Keeps the recipes of an open graph in the table. |
| `include/GraphJson.hpp`, `GraphAutosave.hpp` | JSON graph loader and writer (`ReadGraphJson`, `WriteGraphJson`, schema v1) using private `nlohmann::json`; `SaveGraphFile` and `GraphAutosave`. |
| `include/SourceTable.hpp`, `SourceKind.hpp`, `src/OpenSourceFile*.cpp` | Content-hashed external file registry (`cc.Source`, zero-copy mmap on Windows, copy read elsewhere). |
| `include/Executor.hpp`, `ExecutorTypes.hpp` | Demand-driven coroutine executor (`Executor`, `Root`, `RootView`, `Transience`, `Context`, `Inputs`). |
| `include/MemoryPressure.hpp` | `MemoryReport`, the rule for memory pressure, and its message for the user. |
| `src/NodeRow.hpp` | The states of a row as types, and every legal move between them (`k_IsLegalMove`). |
| `src/MemoryQueue.*` | Decides which runs that need GPU memory or RAM may start, so that together they fit both budgets. |
| `include/ArtifactTable.hpp`, `ArtifactStore.hpp`, `src/WriteWholeFile*.cpp` | Ref-counted in-memory artifact table and persistent disk cache (`.ccresult`, mapped/stream writers). |
| `src/ResultIndex.*` | The results of the store on disk, in the order of their last use. |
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
- **Payload tags:** a `Slot` and an `Output` may have a fourth value that tells what the bytes are, from general to exact: the layout, then the meaning.

  ```cpp
  cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Field2D/HeightM" },
  ```

  Ingestion refuses an edge if the tags do not fit. Two tags fit if one is the start of the other, in whole parts:

  | Output | Slot | Result |
  |---|---|---|
  | `Field2D/HeightM` | `Field2D/HeightM` or `Field2D` | fits |
  | `Field2D/TempC` | `Field2D/HeightM` | refused: another meaning |
  | `Checkpoint` | `Field2D` | refused: another layout |
  | `Field2D` | `Field2D/HeightM` | fits: the meaning is not known |
  | no tag | any | fits: nothing is checked |

  Put the unit in the meaning. A tag has letters, digits, `_`, `-` and `.`, with one `/` between parts; another form does not compile. The tag is not in the recipe key, so a tag can be added to a kind without a new `Version`. If the bytes change, raise the `Version`.
- **Optional opt-ins on the kind struct:**
  - `StopUsage`: defaults to `StopUse::RunsToEnd`. Set `StopUse::StopsEarly` to enable cooperative cancellation.
  - `StoreUsage`: set `StoreUse::Disk` to cache results in `ArtifactStore` (compile-time restricted to `CpuBytes` outputs only).
  - `GpuUsage`: which part of the GPU identity is in the key (see "Another Card or Driver").
  - `GpuInputUsage`: defaults to `GpuInputUse::Submitted`: the run starts when the GPU has the work that makes its GPU inputs. `Recorded` is for kinds that record into the same `GpuBatch`, and every `GpuKind` must have it.
  - `static uint64_t GpuMemoryBytes(const Params&, const Inputs&)`: the GPU memory that one run needs, computed from its parameters and its finished inputs. The run waits until that fits the budget. A wrong signature does not compile.
  - `static uint64_t RamBytes(const Params&, const Inputs&)`: the same for RAM. A kind that starts a program states the RAM of that program.
- **Type erasure (`KindOps` and `ParamsBox`):** `Register<K>` generates a static `KindOps` function table (`Run`, `DecodeParams`, slot/output spans, params type token). `ParamsBox::Make(value)` stores a heap copy plus a static vtable (copy, destroy, `CanonicalSink` encode, `FindNaN`). Type identity uses the address of a non-`const` per-type variable (`ParamsTypeIdentity<P>()`)—RTTI-free and safe from linker ICF folding.

---

## Recipe Keys, Interning, and Ingestion

### Canonical Key Layout (`MakeRecipeKey` / `RecipeTable`)

Every recipe's canonical byte stream encodes, in order:
1. Domain, encoding version, kind name, and kind version.
2. The kind's `Params`.
3. Connected input slots in declared slot order: `(slot name, input recipe key, producer output name)`. Disconnected optional slots are omitted.
4. Only for a kind that uses the GPU: the card, and the driver unless the kind keeps its results over a driver change (see "Another Card or Driver").

Keys hash the **output name** (not index), so reordering a kind's `Outputs` preserves cache keys while renaming an output invalidates them. Ingestion resolves names to indices (`RecipeInputRef::Output`) for fast execution.

`RecipeTable` hashes canonical bytes with XXH3-128 and compares full canonical bytes on every lookup: matching bytes return the existing `RecipeId`; differing bytes with the same hash raise `KeyCollision` without merging. References from `Get()` are valid until the recipe is freed.

There is no built-in preview or final quality. A kind that can work at several resolutions has the resolution in its `Params`, so each resolution is a recipe of its own.

### Another Card or Driver (`GpuUse`)

The rule: make a result again when the old one can be *wrong*, and keep it when it is only *not repeatable*. Two models of card never share a result.

| `GpuUsage` of the kind | In the key | A new driver |
|---|---|---|
| `NoGpu` | nothing | changes nothing |
| `CardAndDriver` | the card and the driver | makes the result again |
| `CardOnly` | the card | changes nothing. For a long simulation, where another driver gives another result and not a better one |

- **The default** is `CardAndDriver` for a kind with a GPU slot, a GPU output or `GpuMemoryBytes`, and `NoGpu` for the others. A kind that touches the GPU and states `NoGpu` does not compile.
- **A kind that hides its GPU work must state it.** A kind that starts a program which uses the GPU, or that boots a device itself, looks like a CPU kind.
- **What reads such a result has a new key too**, CPU kinds included, because the keys of the inputs are in its key.
- **An old result keeps its own key.** A return to the old driver finds it, and a result with a name is never overwritten.
- `RegisterGpuKind` gives the registry its `GpuIdentity`. Without a `GpuBatch`, call `KindRegistry::SetGpuIdentity` before `Freeze()`. `Freeze()` asserts if a kind stores GPU results on disk and there is no identity.

### How Long a Recipe Lives

**An open graph keeps its recipes.** `IngestResult` has a `RecipeHold`: keep the result while the graph is open, and replace it after each edit.

```cpp
cc::IngestResult edited = *cc::Ingest(graph, registry, recipes);
root.Retarget(edited.NodeRecipes[node], cc::Transience::Transient);
open = std::move(edited); // the recipes of the old step can go now
```

`Executor::FreeUnusedRecipes()` frees every other recipe that nothing needs, directly or as an input. These need a recipe:

- a hold;
- a root: its target, what it shows, and the origin of its error;
- a row that somebody wants, that has not finished, or that has a cached result.

`Root::Retarget()` calls it when the table has more than 4096 recipes and has doubled since the last call. It visits every recipe.

- **An id has a generation.** A slot is used again, and an old id never finds the new recipe. `RecipeTable::Get` and the executor assert on an old id.
- **An input can have a larger id than its reader.** Do not use the order of ids.
- **A failure is forgotten with its recipe.** The same step runs again later.
- **A result of a few bytes keeps a recipe of some hundred bytes**, and the transient budget counts bytes only. So at most `k_MaxResultsOfClosedGraphs` (4096) unwanted results of closed graphs stay.
- **One executor per table.** The executor decides what is unused, so a second one asserts.

### Two-Phase Ingestion (`Ingest`)

- **Phase 1 (Validate all):** Collects every diagnostic in deterministic order without early exit: node kinds/params (`UnknownKind`, `ParamsTypeMismatch`, `NaNParameter` with relative `FieldPath` like `Nested.Weights[2]`) → edges (`DanglingEdge`, `UnknownSlot`, `SlotAlreadyConnected`, `UnknownOutput`, then `SlotKindMismatch` or `SlotPayloadMismatch`, checked per output) → `MissingRequiredSlot` (also fires when an edge failed) → `CycleDetected` (walks backward from the lowest Kahn-unsorted node to report one exact cycle, excluding downstream non-cycle nodes).

  | Code | `Diagnostic::Nodes` contains |
  |---|---|
  | `UnknownKind`, `ParamsTypeMismatch`, `NaNParameter`, `MissingRequiredSlot` | the node |
  | `DanglingEdge` | the end of the edge that exists (none if both are missing) |
  | `UnknownSlot`, `SlotAlreadyConnected`, `SlotKindMismatch`, `SlotPayloadMismatch` | the consumer |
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

### Saving a Graph (`SaveGraphFile`, `GraphAutosave`)

Results can be made again; edits cannot. An editor marks each edit, and calls `Tick` once per frame:

```cpp
cc::GraphAutosave autosave{ folder / "planet.autosave.json", cc::k_DefaultAutosaveNanoseconds };

autosave.MarkChanged();                                                                     // after each edit
const std::vector<cc::Diagnostic> problems = autosave.Tick(file, foundation::MonotonicNanoseconds());  // each frame
const std::vector<cc::Diagnostic> last = autosave.SaveNow(file);                            // before exit
```

- **When it writes:** at once for the first edit, then at most once per interval (one second). The last edit of a slider drag is always saved.
- **The file is always whole.** The text goes to `<file>.part`, is flushed to the disk, and is renamed over the old file. If anything fails, the old file stays, the diagnostic says why, and the next interval tries again.
- **An unfinished graph can be saved:** cycles, open slots, and NaN or infinite parameters. A reload opens it, and `Ingest` names the problem.
- **Refused, because the reader could not open it:** node names that are missing or not unique, an edge to a node that does not exist, a `cc.Source` node with no path in `GraphFile::NodeFiles`, and text that is not UTF-8.
- **Keep the file in the folder of the original.** The paths of `cc.Source` nodes are relative to the folder that the graph is read from.

### External Files (`cc.Source` and `SourceTable`)

External files enter as `cc.Source` nodes (`"file": "relative/path"` in place of `"params"`), never as path parameters. `SourceTable::Add` opens the file and hashes its contents; the hash becomes the node's parameter, so moving a file or saving identical bytes preserves cache keys. Pass the table to `executor.UseSources(sources)`. Output `Contents` is a zero-copy mapped `CpuBytes` artifact—always read `CpuBytes` artifacts via `Artifact::ReadBytes()` (not `.Bytes`). `Contents` has no payload tag, because a file can be anything: a kind that reads one must check the bytes itself.

---

## Executor, Cancellation, Budget, and Disk Cache

### Execution State Machine (`Executor`)

The state of a `NodeRow` is a `RowState`: exactly one of eight structs, each with only its own data.

| State | Data |
|---|---|
| `RowIdle`, `RowQueued`, `RowReady` | none |
| `RowWaiting` | the count of unfinished inputs |
| `RowRunning` | the `Context` of the run |
| `RowRecorded` | the outputs |
| `RowSucceeded` | the outputs, whether they are on disk, and the links of the list of unused results |
| `RowFailed` | the error |

- **`RowState::Move<From...>(to)` is the only way to change the state.** A move that is not in `k_IsLegalMove` does not compile. In Debug, a move from another state than `From` asserts.
- **A pointer into a state dangles after a move**, and after `rows` grows.
- **`Wanted`, `Dependents`, `EarlyDependents` and `Strongest` are members of the row**, because they apply to several states. No type protects them.

Two counters decide when a row starts and when it is cancelled:
- **`Unresolved`:** Unfinished input edges (Kahn in-degree). Reaching `0` spawns the coroutine in the same `Tick`, allowing chains to complete within a single `Tick`.
- **`Wanted`:** Active demand count (1 per `Root` targeting the row + 1 per `Waiting`/`Ready`/`Running` dependent edge). Automatically pins inputs while a consumer runs and prevents one requester from cancelling a shared node.

| Trigger | Transition |
|---|---|
| `Wanted` 0 → 1 on `Idle` | Enters `Waiting` immediately. If `ArtifactStore` hits, transitions to `Succeeded` immediately without starting inputs; otherwise wants each input. |
| `Unresolved` → 0 while wanted | Enters `Ready` and spawns coroutine. A run that states memory enters `Queued` first, and becomes `Ready` when its memory fits. |
| `Wanted` → 0 while `Waiting` or `Queued` | Cancels back to `Idle` and releases inputs. |
| `Wanted` → 0 while `Ready` | Cancels itself upon coroutine start (avoids double-spawn if re-wanted before start). |
| Coroutine begins | Enters `Running`. |
| Returns `Recorded` | Enters `Recorded`: the outputs exist, and the GPU does not have the work yet. Dependents with `GpuInputUse::Recorded` start in the same `Tick`; the others, roots and `Idle()` wait. |
| The batch reports a `Recorded` run | Submitted: `Succeeded`. Failed: `Failed`, with every dependent, also those that started. |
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

### Memory Budgets (`SetGpuMemoryBudget`, `SetRamBudget`)

Two budgets limit the sums of `GpuMemoryBytes()` and `RamBytes()` over the runs in progress. A run with every input ready waits as `Queued` (`TargetState::WaitingForMemory`) until its memory fits, and holds the memory until `Run` ends in any way. A recorded run holds it until the GPU has finished the work. No coroutine exists while it waits, so a cancel is immediate.

- **Both or nothing:** a run that needs both memories gets them at once, so two runs never wait for each other.
- **A run larger than a whole budget** starts when no other run holds that memory. Runs that need only the other memory continue beside it.
- **Order:** oldest first, for each memory. A run may pass the first one in line for a memory only while older runs alone keep that one from starting. So a slider stays usable during a long run, and small runs cannot starve a large one.
- **GPU default, from the driver:** `GpuArtifactOwner::AvailableGpuBytes()`. `GpuBatch` returns `ResourceContext::MemoryBudgets()` of the largest device-local heap: the budget less the usage, less an eighth of the budget for everything else. If nobody knows (an executor with no GPU side, or before the first `ResourceContext::Tick`), runs that state GPU memory take turns.
- **RAM default, from the machine:** the RAM that is available, less an eighth of the machine's RAM. The executor asks for each default only when a run waits and no run holds that memory, because the machine's numbers already include what a run has taken. `SetRamBudget` and `SetGpuMemoryBudget` replace them with a fixed number.
- **More RAM than the machine has:** the run fails at once with `NotEnoughRam`, and never starts.
- **Not counted:** kinds that state nothing (all CPU kinds today), and finished results. The transient budget counts those.
- **The statement is trusted.** Nothing measures what a run in this process allocates. A kind that starts a program can compare its statement with `ChildExit::PeakMemoryBytes`, and can set `MaxMemoryBytes` as a hard limit.

### Memory Pressure (`CheckMemory`)

The budgets trust what a kind states. `CheckMemory()` compares with the real numbers. An app calls it about once a second:

```cpp
const cc::MemoryReport report = executor.CheckMemory();

if (report.Pressure != cc::MemoryPressure::Normal)
{
    ShowWarning(cc::MessageOf(report));
    problems = autosave.SaveNow(file);
}
```

| Pressure | Starts | Ends |
|---|---|---|
| `MachineIsLow` | Less than a sixteenth of the machine's RAM (or of the same amount of commit) is available, whoever uses it. | An eighth is available. |
| `ProcessIsLarge` | More than a quarter of the machine's RAM is in this process and is neither a result nor stated by a run (`SetUnexplainedMemoryLimit`). | Less than three quarters of that limit. |

While there is pressure, no new run starts (`TargetState::WaitingForMemory`), and every result that nobody wants is freed, after a write to disk if its kind asks for one. Runs in progress continue. Work starts again by itself when a later call finds the pressure gone. **The executor never exits the program:** that is the app's decision.

- **It cannot prove a leak.** The memory of the app itself, and runs of kinds that state nothing, count as unexplained. An app that is large by design raises the limit.
- **One huge request is faster than any check.** For that there are the budgets, and `MaxMemoryBytes` for a program that a kind starts.
- **Nothing happens without the call.** No app makes it yet.

### When Results Leave Memory (`SetTransientBudget`)

A result that a root shows, or that an unfinished run reads, always stays. The others:

| Result that nobody wants | What happens |
|---|---|
| `Transient` | Stays within the budget (default `256 MiB`, the longest unused freed first). |
| `Transient`, `StoreUse::Disk` | The same, but it is written to disk before it is freed. |
| On disk | Freed when its write ends. After it was loaded from disk or shown, it stays within the budget like a `Transient` one. The next want maps the file, with no run. |
| `Committed`, not on disk | Stays while its graph is open. `PinnedBytes()` counts these. After that it is like a `Transient` one. |

The budget counts `Bytes` and `GpuByteSize`. Mapped files count `0`.

**A disk that is slow or full does not fill the RAM.** Results that wait for their write may use four times the budget (one larger result may always wait). Above that, or after a write failed, only the newest unsaved result stays, and older ones are freed unsaved. A commit tries a failed write again, and a scrub does not.

**A commit ends with its graph.** The executor notices a closed graph at its next call, for example the next `Retarget` or `CheckMemory`. A graph that is opened again needs a new commit. A commit that was made before the graph was closed is still written to disk.

**A commit covers everything above its target.** Each upstream row that has a result, or is getting one, becomes `Committed` too, and is written to disk if its kind asks for it. A commit starts no run for an input that was already evicted.

### Taking a Result (`Root::Take`)

An app that wants to own a finished result takes it. Do not copy the bytes out of a view: `cc` would keep its own copy too.

```cpp
if (!root.View().Stale)
{
    std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();
}
```

- **The memory is moved if nobody else needs it.** `TakenResult::CopiedBytes` is 0 then. It is copied if another root shows it, if a run reads it, or if it still has to be written to disk.
- **If `CopiedBytes` is not 0 again and again,** something else still uses the result. Look for a second root first.
- **A mapped file is shared and never copied.** The app must not write to it.
- **The root lets go:** it shows nothing, and has no target if that was the shown result. A later want runs the recipe again, or loads it from disk.
- **All outputs of the kind are taken together.** The inputs stay as they are.
- **A result on the GPU cannot be taken** (`TakeError::GpuResult`), because `GpuBatch` owns the image.

### Failures and `Root::Retry`

A failure is remembered, so a failed run does not start again on each want. If a run that reads a failed row has not ended yet, the retry waits for it. `Root::Retry()` forgets the failure of its target, and of every row that failed with it, and runs them again. Every root that shows one of those rows follows.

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
- **Load & write rules:** Rows of `StoreUse::Disk` kinds are written when they are `Committed`, or when the transient budget is about to free them (offloaded to workers if available, where a long run can delay the write; `Idle()` stays false until writes finish; write failures record `LastProblem` without failing the result). `Load` verifies header hash and recipe bytes byte-for-byte, maps outputs zero-copy, and touches mtime for LRU; `Verify()` additionally hashes output payloads.
- **Free disk space:** a write must leave `MinFreeDiskBytes` free (default 10 GiB). If it does not fit, the oldest unnamed results are deleted, but only if that makes enough room. Otherwise the write fails with `NotEnoughDiskSpace` and deletes nothing. Another program, or a second write, can take the space after the check. The file is therefore created at its full size, and a full disk fails there. For the same reason a file is compressed after it is written, and not while.
- **Compression (`CompressFiles`, on by default):** the file system compresses each result of 64 KiB or more after it is written, on the worker thread (NTFS; other platforms store it plain). The limit counts the bytes on the disk.
- **Eviction & pins:** Unnamed entries exceeding `MaxUnnamedBytes` evict oldest-first at `Open` and after each write (the just-written file is always kept). `AddName` permanently pins a key via a small file in the folder `names` (excluded from the budget; remove before reassigning). If any name file is unreadable, eviction aborts safely. The store lists its folder once, in `Open`, and then keeps an index in memory (`StoreCounts::FolderScans`).
- **Two stores on one folder** are safe: the names are read again before a delete, and a file that is gone is a miss. Each store counts only the results that it knows, so together they can exceed the limit until the next `Open`.

### Built-In CPU Field Kinds (`FieldKinds.hpp`)

`RegisterFieldKinds(registry)` registers three 2D float-grid kinds with the payload tag `k_FieldPayload` (`Field2D`) (`uint32_t Width, Height` + row-major `float` samples via `MakeFieldArtifact` / `ReadFieldArtifact`, max `4096 × 4096`): `field.Const` (default size `0 × 0` intentionally fails if omitted), `field.ScaleBias` (`Scale = 1, Bias = 0`), and `field.Add` (matching dimensions required).

### Teardown Order

Destroy all `Root` objects (this can start writes) → call `Shutdown()` and tick the scheduler until `Idle()` → destroy `Executor` (asserts `Idle()` in Debug; `ArtifactTable` asserts zero leaked holds) → destroy `WorkerThreads` and `ArtifactStore` → destroy scheduler.

---

## GPU Kinds (`content_compiler_gpu`)

`content_compiler_gpu` links `content_compiler`, `loom_vulkan`, and `rhi_resources` to execute compute kinds (`assets/shaders/compute/ContentCompiler/ContentFields.slang`, cooked via `CC_GPU_FIELD_SHADER_MODULE`) inside Loom graphs.

### Architecture: One `GpuProgram` per Graph Shape

`GpuBatch::AddProgram(graph, registry)` builds and realizes one Loom graph for all GPU nodes in an authored graph:
- Each GPU node `n` becomes an `OnTrigger` dispatch pass (`Cc<p>.Node<n>`), its outputs become `AnyExtent` imported images (`Cc<p>.Node<n>Out<o>`), edges bind producer output images to consumer slots, and shader params use `Cc<p>.Node<n>Params`.
- **Equal nodes** are one recipe, so one of them runs, and `Bind` picks the last one. The same holds for a recipe in two programs. A reader that is linked to the other node takes the image one submit later, because Loom orders passes by row and does not know that two rows hold one image.
- **Param edits** keep the graph shape and reuse the existing program (zero re-realization). **A wire edit** makes another shape, with a program of its own.
- **`GpuBatch::OpenGraph(graph, registry, ingest)` does it all:** it finds the program of the shape or makes one, and maps the recipes to its nodes. Keep the `GpuProgramHold` while the graph is open. The programs of the last `k_MaxClosedPrograms` (8) closed shapes stay, so an undo of a wire makes no program. `Tick` removes the others when no work is recorded and the GPU has finished every submit.
- **When a program goes, its timeline goes.** `GpuArtifactFacts::Ready` of its images is empty from then on: there is nothing to wait for. A submit of your own that waits for `Ready` must have finished by then.
- **`AddProgram` and `Bind`** are the two halves, for tests. Such a program stays as long as the batch.

### Core Seam & Async Record-Without-Wait

The CPU core never touches Vulkan types: `Artifact::Gpu` holds an opaque `GpuArtifactId`, and `GpuSeam` passes a forward-declared `GpuBatch*` plus a `GpuArtifactOwner` (`ReleaseGpuArtifact`) callback so `ArtifactTable` frees GPU images on final release or failed runs.

`GpuRun<K>` records into Loom without stalling for the GPU:
1. Checks row **claims** (each import row holds one image and an active claim count). If an unsubmitted pass still needs an input or output row, or makes an input for another row, yields one `Tick` and retries.
2. Asks `ResourceContext` for `R32Float` storage images, uploads params, and returns `KindStatus::Recorded` with `GpuImage` artifacts.
3. Dependent GPU runs execute in the same `Tick` and record into the same Loom submission; Loom inserts barriers automatically.
4. `GpuBatch::Tick(dt)` supplies and triggers a recorded node when its images exist and the nodes that it reads are triggered. A node whose image or input failed is never triggered, because Loom keeps a trigger until the pass has run. If a node fails after its trigger, the batch cancels the trigger (`Graph::CancelTrigger`).
5. It then submits each program and reads `LastPlan()`: a pass that ran marks its outputs `Ready` with `{timeline, value, Submitted}`; a pass that skipped for a passing cause stays triggered; `Failed` and `PipelineFailed` mark the outputs `Failed`. If Loom cannot submit at all, the program is lost: its runs fail, and it never ticks again.
   A node of a program is in one of three states, and each state is a struct with only its own data (`ProgramNodeState`, a `std::variant`):

   | State | Data | Ends with |
   |---|---|---|
   | `NodeFree` | none | `Record`: waiting |
   | `NodeWaitingForImages` | the run and its image futures | `TriggerNode`: triggered. `FailRun`: free |
   | `NodeTriggered` | the run | `CompleteRun`: free. `FailRun`: free, and Loom's trigger is cancelled |

   Each function takes the state that it ends by value (`TakeState`), so a move from the wrong state does not compile. A pointer into the old state dangles after `TakeState`.
6. At the end of the `Tick`, it tells the executor (`GpuRunListener`) which runs were submitted, which failed and why, and which the GPU has finished. A run is reported after the runs that it reads from.
7. **Re-supplying cached images (e.g. undo):** When an input row holds a different image and has zero claims, `GpuBatch::Record` calls `ResourceContext::ReferenceResource` in `ComputeShaderUAV` usage with the artifact's `Ready` wait semaphore.
8. **Image retirement:** `GpuBatch` tracks each program's submit timeline directly (`DestroyIfUnneeded` / `DestroyFinishedImages`), destroying images only after core release, zero active claims in any program, and GPU completion in every program that used the image.

"Submitted" and not "finished" makes a result, because the GPU orders a reader behind the work. A viewer that scrubs would otherwise never see a result: its target changes before the GPU has finished the last one.

### Frame Loop & Teardown (GPU)

- **Per frame:** `scheduler.Tick()` (records passes) → `batch.Tick(dt)` (submits Loom graphs) → `ResourceContext::Tick()` (with program timelines).
- **Teardown:** `Shutdown()`, then tick the scheduler and the batch until `Idle()` → destroy `Root`s → destroy `Executor` (releases GPU artifacts to batch) → destroy `GpuBatch` (waits for last submits).

---

## Key Shortcuts, Caveats, and Non-Obvious Behavior

- **A general kind forgets the meaning:** `field.ScaleBias` takes `Field2D/TempC` and makes a plain `Field2D`, which then fits a height slot. Ingestion checks one edge at a time and does not carry a tag through a kind.
- **A wire edit costs one new program:** 0.1 to 0.4 ms on the calling thread in Release (5 to 100 nodes), and 27 ms in Debug at 100 nodes. The shader objects follow on a thread of Loom.
- **Non-`const` type-identity token:** `ParamsTypeIdentity<P>()` intentionally uses a non-`const` static variable so MSVC/clang-cl ICF cannot fold identical `const` tokens from distinct parameter structs to the same address.
- **Windows file locking (`SourceTable` and `ArtifactStore`):** Memory-mapped files stay open on Windows, preventing external processes from overwriting a live source file or deleting an actively displayed `.ccresult` file. Write new runs to a new folder or destroy `SourceTable` first.
- **Disk cache and `Version`:** `ArtifactStore` outlives the process. Always bump `Kind::Version` (or hash external binaries into the key) when output semantics change. `Origin` is only a text for people: nothing compares it.
- **Double JSON parse of `params`:** `ReadGraphJson` parses with `nlohmann::json`, then re-serializes each node's `params` to text for `DecodeJsonErased` (acceptable for graphs of hundreds of nodes in v0).
- **A CPU kind with a GPU input** starts when the GPU has the work, not when it has finished. It must wait for `GpuArtifactFacts::Ready` itself.
- **GPU v0 layout and boundary conventions:** All GPU field images are `R32Float` bound as `RWTexture2D` (`ReadOnly` for inputs) so they always rest in `General` (`ComputeShaderUAV`) between submits. Sampled reads (`ShaderReadOnly`) are not yet supported. `AddProgram` rejects CPU nodes feeding GPU nodes directly.
- **`GpuBatch` manages its own timelines:** `ResourceContext` caps registered consumer timelines at `k_MaxConsumerTimelines` (4) and `AppendPendingValues` can stall on un-triggered programs; `GpuBatch` tracks retirement per program to avoid both traps.

---

## Tests

- **CPU unit suite (`content_compiler_tests`):** Covers `KindRegistry`, `ParamsBox`, `RecipeTable` (including `InternComputed` collision tests), `Ingest`, payload tags (8 tests), graph saves (11 tests), `GraphJson` (11 tests), `FieldKinds` (14 tests), `SourceTable` (7), `ArtifactTable` (4), `Executor` (16 + 4 budget + 3 commit tests), `StopUse`/progress (13 + 1 worker test), memory budgets (14 on the queue alone, 13 GPU and 5 RAM through the executor), `Root::Retry` (3), memory pressure (8), recorded runs with a fake GPU side (19), the life of a recipe, a commit and a taken result (22), `ArtifactStore` (34, mapped and stream backends), and CPU-only `GpuSeam` (5). `test_main.cpp` redirects Debug asserts to stderr and exits with code `3` (never opens blocking dialogs).
- **GPU integration (`ContentGpuTest`):** Headless Vulkan with synchronization validation verifying 3-node chains against CPU `field.*` reference across edits, undo, same-frame double edits, topology changes, cached-image re-supply, zero transient budget, busy-GPU image retirement (`RetirementsPending == 0`), equal nodes, a recipe that two programs share, a refused image, a refused shader, a long scrub over two programs that leaves no bookkeeping behind, many wire edits that leave eight programs, random edits of a `GraphDocument`, and memory that is held until the GPU has finished.
