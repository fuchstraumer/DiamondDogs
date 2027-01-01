# ContentCompiler — Engineering History, Invariants, and Traps

Topic-indexed log of design decisions, subtle invariant proofs, GPU retirement bugs, and test-verification audits for `ContentCompiler`. Read the **Quick Index** first, then jump to specific `[CC-...]` entries.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| CC-INGEST-01 | Ingestion | Decided | Added `SlotAlreadyConnected` beyond original plan; dual-path key parity (`ParamsBox` vs `MakeRecipeKey`) | `IngestValidation.*`, `RecipeTable.cpp` |
| CC-INGEST-02 | Ingestion | Rejected | Built-in Preview/Final quality in every key; removed 2026-12-27 | `Quality`, `QualityUse`, `RecipeParams` |
| CC-INGEST-03 | Ingestion | Decided | Payload tags: layout and meaning in one tag, a tag that says less fits, not in the key (2026-12-27) | `PayloadsFit`, `SlotPayloadMismatch` |
| CC-INGEST-04 | Graph files | Fixed | What a saved graph lost on the way back: `-0.0`, NaN and infinity, source paths (2026-12-27) | `WriteGraphJson`, `AcceptNonFinite`, `NodeFiles` |
| CC-INGEST-05 | Graph files | Decided | Autosave on the calling thread, once a second, with a flush (2026-12-27) | `GraphAutosave`, `SaveGraphFile` |
| CC-INGEST-06 | Keys | Decided | The schema hash of the parameters is a compile error for stored kinds and is not in the key; asset IDs refused in `Params` (2026-12-30) | `ParamsSchema`, `StoredSchemaIsPinned`, `NotABuildInput` |
| CC-INGEST-07 | Assets | Decided | `cc.Asset` holds the content in its parameters, and not a digest with a table beside it (2026-12-30) | `AssetKind`, `DecodeAsset` |
| CC-INGEST-08 | Tools | Decided | A tool is a declared set of files, held open; the artifact holds the key and no path (2026-12-30) | `ToolTable`, `ToolKind` |
| CC-EXEC-01 | Executor | Verified | `want()` walk invariants: why rows enter `Waiting` before pop, why `drainUnwants` defers, and diamond trace | `Executor.cpp`, `NodeRow.hpp` |
| CC-EXEC-02 | Executor | Fixed | Sticky 3-state stop atomic prevents partial-result caching; unrequested `Stopped` caused infinite restart hang | `Executor.cpp`, `test_stop_and_progress.cpp` |
| CC-EXEC-03 | Executor | Tuned | `SmallVector<RecipeId, 16>` (`64 B` inline) for walk lists vs `std::vector` for `NodeRow::Dependents` (`80` vs `136 B`) | `NodeRow.hpp`, `Executor.cpp` |
| CC-EXEC-04 | Executor | Decided | GPU memory budget: who may pass a waiting large run, and why the order is the queue order (2026-12-27) | `MemoryQueue`, `SetGpuMemoryBudget` |
| CC-EXEC-05 | Executor | Fixed | A commit did not reach inputs that a scrub had made (2026-12-27) | `commitUpstream` |
| CC-EXEC-06 | Executor | Decided | RAM budget in the same queue: one line per memory, the default from the machine, refusal above the machine's RAM (2026-12-27) | `MemoryQueue`, `SetRamBudget`, `NotEnoughRam` |
| CC-EXEC-07 | Executor | Decided | Results leave RAM once on disk; the limit on results that wait for the disk; a write that failed (2026-12-27) | `StoreState`, `freeUnusedOverBudget`, `PinnedBytes` |
| CC-EXEC-08 | Executor | Decided | Memory pressure: two causes, hysteresis, every run waits, the app decides to exit (2026-12-27) | `CheckMemory`, `PressureOf` |
| CC-EXEC-09 | Executor | Decided | `Recorded`: a GPU run is a result when it is submitted, and holds its memory until the GPU has finished (2026-12-28) | `NodeState::Recorded`, `GpuInputUse`, `GpuRunListener` |
| CC-EXEC-10 | Executor | Decided | The states of a row are structs in a variant, and only legal moves compile (2026-12-28) | `RowState`, `k_IsLegalMove` |
| CC-EXEC-11 | Executor | Decided | Open graphs keep recipes, and a sweep frees the rest (2026-12-28) | `RecipeHold`, `FreeUnusedRecipes` |
| CC-EXEC-12 | Executor | Decided | A commit ends with its graph, and `Take` moves a result out (2026-12-28) | `endCommitsOfClosedGraphs`, `Root::Take`, `CopiedBytes` |
| CC-EXEC-13 | Executor | Decided | Child-process kinds: the crash limit, the second check on the worker, error dialogs, and the timeout clock (2026-12-30) | `RunTool`, `KindHealth`, `ChildWatchdog`, `SuppressErrorDialogs` |
| CC-STORE-01 | Store | Decided | Free space is checked before a write, and nothing is deleted in vain (2026-12-27) | `MakeRoomFor`, `MinFreeDiskBytes` |
| CC-STORE-02 | Store | Fixed | On the web, `writeStored` was not a coroutine (2026-12-27) | `writeStored` |
| CC-STORE-03 | Store | Decided | An index in memory in place of a scan per write; names in a folder of their own; `LruCache` does not fit (2026-12-28) | `ResultIndex`, `FolderScans` |
| CC-STORE-04 | Store | Decided | Results are compressed after the write, not while (2026-12-28) | `CompressFiles`, `CompressFile` |
| CC-STORE-05 | Store | Decided | The card and the driver are in the key of GPU kinds; the store compares nothing (2026-12-28) | `GpuUse`, `GpuIdentity` |
| CC-GPU-01 | GPU | Decided | One Loom `GpuProgram` per authored graph shape (2026-11-27); `R32Float` `General` layout convention | `GpuBatch.*`, `GpuKind.hpp` |
| CC-GPU-02 | GPU | Fixed | Direct per-program timeline retirement fixed 38 leaked freed images (2026-12-26) and avoided `k_MaxConsumerTimelines=4` / `PendingValue` traps | `DestroyIfUnneeded`, `DestroyFinishedImages`, `ContentGpuTest` |
| CC-GPU-03 | GPU | Verified | Cached-image re-supply via `ResourceContext::ReferenceResource` with pre-commit checks | `GpuBatch::Record` |
| CC-GPU-04 | GPU | Fixed | Two equal nodes crashed; an image that two programs read was freed too early (2026-12-28) | `GpuBatch::Record`, `UsedBy` |
| CC-GPU-05 | GPU | Fixed | A pass that failed stayed triggered in Loom: it could run later on a destroyed image, or block its readers forever (2026-12-28) | `TriggerRecorded`, `CancelTrigger`, `ShaderRefusal` |
| CC-GPU-06 | GPU | Decided | The states of a GPU node are structs in a variant, a trial for `NodeRow` (2026-12-28) | `ProgramNodeState`, `TakeState` |
| CC-GPU-07 | GPU | Decided | Programs of closed graph shapes are removed; one program for each kind was measured and put off (2026-12-28) | `OpenGraph`, `GpuProgramHold`, `RemoveProgram` |
| CC-GPU-08 | GPU | Decided | The shape of a program is its GPU nodes only, and a hold is a counted handle in place of a `shared_ptr` (2026-12-28) | `ExtractGpuShape`, `GpuProgramHold`, `Holds` |
| CC-GPU-09 | GPU | Fixed | Program eviction destroyed a timeline semaphore that an application graph still waited on (2026-12-28) | `AddReader`, `RetiringProgram`, `ContentGpuTest` 17 |
| CC-TEST-01 | Tests | Audited | Planted-fault verification record across CPU/GPU suites and two known weaker test assertions | `content_compiler_tests`, `ContentGpuTest` |

---

## Ingestion and Keys

### [CC-INGEST-01] `SlotAlreadyConnected` & Dual-Path Key Parity (`Decided`)
- **Symbols / Files:** `src/IngestValidation.cpp`, `src/RecipeTable.cpp`, `test_recipe_table.cpp`
- **Notes:**
  - `SlotAlreadyConnected` was added beyond the original T3 code list because two edges targeting one input slot required a dedicated diagnostic.
  - `RecipeTable` encodes recipe keys through the type-erased `ParamsBox` → `BytesSink` path, while unit tests independently construct keys through the typed `foundation::content::MakeRecipeKey` path. The two paths share no encoding code and must produce identical bytes and keys.

### [CC-INGEST-02] Built-in Preview/Final Quality (`Rejected` · 2026-12-27)
- **Symbols / Files:** removed `Quality`, `QualityUse`, `Context::Level`, `RecipeParams.hpp`, `test_quality_use.cpp`
- **What it was:** every key had a two-value quality, and a kind could state that it ignored it.
- **Why it went:** no kind ever read it. The climate kinds did not state that they ignored it, so Preview and Final would have solved the same climate twice. Real resolutions are numbers (a HEALPix order), and they belong in the parameters.
- **Cost:** every recipe key changed. It was done before any real result was on disk. The encoding version did not change, because blob keys use it too.

### [CC-INGEST-03] Payload Tags (`Decided` · 2026-12-27)
- **Symbols / Files:** `ContentTypes.hpp` (`PayloadsFit`), `KindRegistry.hpp` (`PayloadIsWellFormed`), `IngestValidation.cpp` (`CheckEdge`), `test_payloads.cpp`
- **Rejected, C++ payload types:** authored graphs are data, and a graph file cannot name a C++ type (the author's decision).
- **Rejected, a tag for the layout only:** a temperature has the layout of a height, so the mistake that the tags are for would pass.
- **Rejected, a tag for the meaning only:** `field.ScaleBias` works on every field, and would need a list of all meanings.
- **Chosen:** both, general part first, and a tag that says less fits in both directions. Kinds without tags connect as before, so each owner can add tags one kind at a time.
- **Not in the key:** a tag does not change the bytes. In the key, each new tag would discard every stored result of that kind.
- **Known hole:** a general kind forgets the meaning. A rule such as "this output has the tag of that slot" would close it. No kind needs it yet.
- **Planted faults:** 15, all caught; two unchanged copies passed. Nine of them were in headers and stop the test file from compiling.

### [CC-INGEST-04] What a Saved Graph Lost (`Fixed` · 2026-12-27)
- **Symbols / Files:** `src/GraphJson.cpp`, `foundation/content/JsonWriter.cpp`, `JsonDecode.*` (`AcceptNonFinite`), `test_graph_save.cpp`
- **`-0.0` lost its sign:** `std::to_chars` writes `-0`, and a parser reads the integer 0. The key changed, so a reload would have made the node again. The writer writes `-0.0` now.
- **One NaN or infinity kept the whole file from opening:** the sink writes them as strings, and the decoder refuses those (right for tools). The graph loader accepts them now, and `Ingest` names a NaN field.
- **The path of a `cc.Source` node was not kept:** the node has only the hash of the contents. `GraphFile::NodeFiles` keeps the authored path.
- **A value outside its `Describe` range is saved, and a reload refuses it with its field path.** A file that needs one correction by hand is better than no file.
- **Proof:** 2,000 floats with random bits come back bit for bit, and a saved graph has the same recipe keys.

### [CC-INGEST-05] Autosave (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/GraphAutosave.cpp`, `src/MoveIntoPlace.*`
- **No thread:** a flushed save of 60 KB took 3.6 ms (median of 60, a Python copy of the steps, on the author's laptop), and 2.4 ms without the flush. Once a second, that does not need a worker.
- **Rejected, a write for each edit:** a slider edits on every frame.
- **The unfinished file always has the same name**, so a file that a crash left is replaced and never collects.

### [CC-INGEST-06] Schema Hash and Identities in Parameters (`Decided` · 2026-12-30)
- **Symbols / Files:** `include/KindRegistry.hpp` (`StoredSchemaIsPinned`, `ParamsAreBuildInputs`), `foundation/include/reflect/BuildInput.hpp`
- **Rejected, the schema hash in every key** (Verity's plan asked for it; built, measured against the tests, and taken out before a commit). The encoded values already contain type names, field names, order and integer widths, so a renamed, added, removed, reordered or retyped field changes the key without it. The hash adds only what the values do not show: the cases of an enum, the element type of an empty list or optional, and the inactive alternatives of a variant. In return, one new enum case would recompute every result of the kinds that use the enum.
- **The author's rule:** a schema change raises a compile error, and migration functions translate the old data. Many changes need no rebuild.
- **The pin is for stored kinds only.** A result in memory ends with the process, and a number in each of about 50 noise kinds would only be pasted again.
- **Rejected, `vy::ContainsLink` in the concept:** it accepts `vy::Ref`, which contains the ID and a path hint, it does not compile for a type that contains itself through a vector, and `cc` would depend on `verity_types`. A mark on the descriptor needs neither side to know the other.

### [CC-INGEST-07] `cc.Asset` Holds Its Content (`Decided` · 2026-12-30)
- **Symbols / Files:** `include/AssetKind.hpp`, `src/AssetKind.cpp`
- **Requested by Verity:** a kind like `cc.Source`, keyed by the BLAKE3 digest of the content, with the bytes in a table.
- **Why there is no table:** each edit of an asset would add an entry, and an entry must live as long as any recipe that can run again. The content in the parameters has exactly that lifetime, and a digest that does not match its bytes cannot exist.
- **Why there is no BLAKE3 digest:** the recipe key is XXH3-128 of the canonical bytes. A stronger digest inside it adds nothing, and `RecipeTable` compares the full bytes. A published cache that needs a digest can compute it from the content.
- **Cost:** three copies of the text in RAM, and one more hash of it per ingest.
- **Trap:** Verity writes a variant as `{"type", "value": {...}}`, and `foundation`'s `JsonDecode` does not read that form. The strict decode refuses it. No asset type has a variant yet (`test_asset_in_cc.cpp`).

### [CC-INGEST-08] `cc.Tool` Is a Set of Files (`Decided` · 2026-12-30)
- **Symbols / Files:** `include/ToolTable.hpp`, `include/ToolKind.hpp`
- **Requested by Verity:** a source kind for outside programs, keyed by the hash of the binary.
- **Why a set:** the work of most encoders is in a DLL. With the hash of the exe alone, a new DLL would keep every old result. The author agreed.
- **Why the output is the key and not a path:** a path in the bytes would be visible to the kinds. `RunTool` looks the path up.
- **Rejected for now, a copy of the declared files into a private folder:** a missing declaration would then fail at the first run, and not go unnoticed. It costs a copy of the tool for each session (ffmpeg has more than 100 MB).

---

## Executor Invariants and Traps

### [CC-EXEC-01] `want()` Iterative DFS Invariants & Diamond Walkthrough (`Verified`)
- **Symbols / Files:** `src/Executor.cpp` (`want`, `addWant`, `startRow`, `drainUnwants`, `releaseInputs`, `failDependents`), `src/NodeRow.hpp`
- **Invariant 1 — Transition to `Waiting` *before* popping:** Suppose `P` reads `S` then `R`. `startRow(P)` pushes `S`, then `R`, so `R` pops first. If `R` fails immediately (cached failed input), `failDependents` fails `P`, and `releaseInputs(P)` removes `P` from every input that is `Waiting`/`Ready`/`Running`. Because `S` has not popped yet, leaving `S` as `Idle` would leave a stale `P` entry in `S`'s `Dependents`, crashing `complete()` later.
- **Invariant 2 — Defer `drainUnwants` until the loop ends:** In the same failure of `P`, `P` unwants `S` (bringing `S.Wanted` back to `0`). Cancelling `S` immediately while `S` is still on `starting`—before `S` has wanted its own inputs—would cause `releaseInputs(S)` to decrement input counts `S` never incremented (underflow below `0`). Deferring `drainUnwants` lets `S` finish wanting its inputs so the subsequent cancel unwinds them cleanly.
- **Diamond trace (`A → B, C → D`, uncached, `want(D)`):**

  | Step | Action | `starting` stack | A | B | C | D |
  |---|---|---|---|---|---|---|
  | 1 | `addWant(D)` (`0→1`, `Idle→Waiting`) | `D` | | | | `W1 Waiting` |
  | 2 | Pop `D`; subscribe to `B, C` (`D.U=2`), start `B, C` | `B, C` | | `W1 Waiting` | `W1 Waiting` | `U2` |
  | 3 | Pop `C`; subscribe to `A` (`C.U=1`), start `A` | `B, A` | `W1 Waiting` | | `U1` | |
  | 4 | Pop `A`; `A.U=0` → spawn (`Ready`) | `B` | `Ready` | | | |
  | 5 | Pop `B`; subscribe to `A` (`B.U=1`), `addWant(A)` (`W2`, already non-`Idle`) | *(empty)* | `W2` | `U1` | | |

  Single-flight deduplication falls out naturally because only the `0→1` transition on `Idle` pushes onto `starting`.

### [CC-EXEC-02] Sticky 3-State Stop Atomic & Phantom-`Stopped` Hang (`Fixed`)
- **Symbols / Files:** `src/Executor.cpp`, `test_stop_and_progress.cpp`
- **Trap 1 (Partial-result corruption):** If a new `want()` could clear a stop request *after* a worker thread already observed it, the worker could exit early with a partial result, and the coroutine could re-check `StopRequested()`, see `false`, and cache the corrupted partial output as `Succeeded`. Making `Seen` irreversible prevents this.
- **Trap 2 (Infinite restart hang):** Caught via planted fault: without verifying that a stop request was actually seen, a buggy kind returning `Stopped` spontaneously caused the executor to restart it in an infinite loop. Unrequested `Stopped` now fails the row.

### [CC-EXEC-03] Walk List vs. `NodeRow::Dependents` Container Sizing (`Tuned`)
- **Symbols / Files:** `src/NodeRow.hpp`, `src/Executor.cpp`
- **Trade-off:** Temporary walk lists (`starting`, unwant queue, finished list, `failDependents` queue) use `foundation::SmallVector<RecipeId, 16>` (`64` inline bytes, zero heap allocs on short walks; tested past 16 with a 24-consumer fanout). `NodeRow::Dependents` stays `std::vector` because 16 inline IDs would bloat every persistent row by 56 B before real graph fanout profiles are measured. The row was ~80 B when this was decided (2026-11-27), and is 120 B now (2026-12-27, clang-cl, release library).

### [CC-EXEC-04] GPU Memory Budget: Passing Without Starvation (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/MemoryQueue.*` (`GpuMemoryQueue` at that time), `src/Executor.cpp` (`spawnRun`, `startQueuedRuns`), `test_gpu_memory.cpp`
- **Rejected, strict order:** one waiting order 9 run would block every small GPU step behind it for the minutes that the run before it takes.
- **Rejected, first that fits:** a steady stream of small runs could keep a large one waiting forever.
- **Rejected, a limit on the count of passes:** a scrub uses up the count in a second, and then waits as with strict order.
- **Chosen:** a run may pass the oldest one only while the runs older than it are enough to hold it back. When they end, nothing else may pass, and the runs that passed are the last ones it waits for.
- **Trap:** "older" is the order of joining the queue, not of starting. With A running and B, C waiting (all large), B starts after C joined. By start order B would look like a run that passed C, and small runs would freeze for all of B.
- **Memory is released before `complete()`**, so that a dependent can use what its input held.
- **Planted faults:** 18, all caught. Two unchanged copies passed.

### [CC-EXEC-05] A Commit Did Not Reach Finished Inputs (`Fixed` · 2026-12-27)
- **Symbols / Files:** `src/Executor.cpp` (`commitUpstream`), `test_executor.cpp`, `test_artifact_store.cpp`
- **Bug:** `want()` raised transience on the target and on rows that the call started. After a scrub, a commit kept and stored the target only, and its slow inputs could be evicted.
- **The walk goes through evicted rows.** A cheap middle step can be gone while the slow result above it is still in memory.
- **The walk visits every upstream row on each commit**, with no early exit at a `Committed` row. That row's inputs can have been evicted and made again by a later scrub, so its state proves nothing about them.
- **Planted faults:** 8 on the walk, all caught.

### [CC-EXEC-06] One Queue for GPU Memory and RAM (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/MemoryQueue.*`, `src/Executor.cpp` (`memoryNeedOf`, `startQueuedRuns`, `runNode`), `test_gpu_memory.cpp`
- **Rejected, two queues:** a run could hold one memory and wait for the other, and two such runs wait forever.
- **Each rule holds per memory.** The first waiting run that needs a memory protects that memory only. A run that needs just RAM continues while the oldest waits for the GPU.
- **Trap:** only the first in line decides. A later waiting run that older runs hold back must not open the memory again, or small runs starve the first one. The first test set missed this fault.
- **Default RAM budget:** available RAM less an eighth of the total, read while no run holds RAM. A fixed part of the total would ignore what other programs use. If RAM runs overlap without a gap, the number stays old until a gap comes. No test covers the condition "no run holds RAM".
- **Budget against RAM and not the commit limit:** the author's laptop has 31.8 GB of RAM and a commit limit of 104.5 GB.
- **A run that states more than the machine's RAM fails and does not run alone.** It cannot work, and it would make the machine crawl. For the GPU the core does not know the size of the card.

### [CC-EXEC-07] Results Leave RAM When They Are on Disk (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/NodeRow.hpp` (`StoreState`), `src/Executor.cpp` (`finishWrite`, `freeUnusedOverBudget`, `hasNewerUnsaved`), `test_artifact_store.cpp`
- **Before:** a `Committed` result stayed in RAM for the session, also when it was on disk. A scrub result above the budget was lost before the commit.
- **A row that is `Writing` is never on the unused list.** So it cannot be freed under the writer, and the loop cannot spin on it.
- **Writing every scrub result needs a limit of its own.** A slider can make 450 MB results faster than a disk takes them, and the waiting ones would fill the RAM. Hence the limit of four times the budget, and the rule for the newest unsaved result.
- **A failed write keeps the newest result only.** Keeping all of them would fill the RAM on a full disk.
- **A kept result does not count against the budget**, or it would push out every small result on each step.
- **What stays:** `Committed` results that are not on disk.
- **A stored result can be lost to the store's size limit** after it left RAM. It is then made again.

### [CC-EXEC-08] Memory Pressure (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/MemoryPressure.cpp`, `src/Executor.cpp` (`CheckMemory`, `unusedBudget`), `test_gpu_memory.cpp`
- **Two causes, because the advice differs:** close other programs, or save and restart this one.
- **Rejected, a baseline of the process at start:** an app that loads its textures later would look like a leak. The limit is a plain amount that the executor cannot explain.
- **Commit and not resident memory for the process:** a leak that was paged out has left the resident number.
- **Every run waits, also one that states nothing.** All kinds state nothing today, so the check would otherwise stop no work.
- **The end is at a safer number than the start**, or the freed memory would end the pressure, start a run, and bring it back.
- **Planted faults** for this card, CC-INGEST-04 and CC-INGEST-05: 37, all caught; four unchanged copies passed.

### [CC-EXEC-09] The `Recorded` State (`Decided` · 2026-12-28)
- **Symbols / Files:** `src/NodeRow.hpp`, `src/Executor.cpp` (`record`, `OnRecordedRunEnded`, `fail`), `ExecutorTypes.hpp`, `test_recorded_runs.cpp`
- **Bug:** a GPU run counted as `Succeeded` when it was recorded. If the GPU side failed later, the row stayed `Succeeded`, with an image that never got contents.
- **A run is a result when it is submitted, not when the GPU has finished.** In a scrub the target changes each frame. If a result needed a finished GPU, the root would change its target first each time, and would show nothing until the slider stops. The report must therefore come inside `GpuBatch::Tick`, and not from a coroutine that polls on the next `Tick`.
- **The memory is another matter:** it is held until the GPU has finished.
- **An early dependent stays on a list of its input until it releases it**, because it must fail with the input. If it has a coroutine, it fails when that ends, and takes the cause of its input. Its run holds the input artifacts, so they stay readable until then.
- **Trap:** a retry while such a dependent still runs would count wants twice. The retry waits.
- **Trap:** one recipe can hold memory twice (evicted and run again while the GPU works on the first run). `MemoryQueue::Release` frees one of them.
- **Default GPU budget:** GPU kinds must state their memory now. With the old default of 0 they would have taken turns, one node per submit. So the default comes from the driver, as the RAM default comes from the machine.
- **Planted faults:** 39 in the executor, the queue and the batch. 37 caught, two listed as not covered in CC-GPU-04 and CC-GPU-05. One more passed because its line did nothing, and the line is gone.

### [CC-EXEC-10] Row States as Types (`Decided` · 2026-12-28)
- **Symbols / Files:** `src/NodeRow.hpp`, `src/Executor.cpp`
- **Before:** an enum, and every field in every state. Fourteen places set the enum, and each one had to reset the fields of the old state by hand.
- **Now (the author's idea, after the trial in CC-GPU-06):** one struct per state. `RowFailed` needs an error and `RowRunning` needs a `Context` to exist. No behavior changed. A row is 120 bytes and was 144 (clang, Release).
- **Stricter than the trial:** the variant is private, so nothing can go around `Move`.
- **A side effect:** a run has its `Context` as soon as it is `Running`. Before, the pointer was null while the run was refused, and again between the end of `Run()` and the next state.
- **Proof:** six illegal changes do not compile (two moves, a direct assignment, a failure without an error, a run without a context, the outputs of a failure). The faults of CC-EXEC-09 are caught as before.
- **What it does not catch:** the counters and lists between rows. Tests cover these. One was missing and is new: a commit that is cancelled must not make a later scrub `Committed`.

### [CC-EXEC-11] When a Recipe Is Freed (`Decided` · 2026-12-28)
- **Symbols / Files:** `RecipeHold`, `RecipeTable::FreeUnused`, `Executor::FreeUnusedRecipes`, `test_recipe_lifetime.cpp`, `ContentGpuTest` scenario 14
- **Problem:** each step of a slider left a recipe, a row, a map entry in `GpuBatch` and an artifact slot for the whole session.
- **The rule (the author's decision):** a graph keeps its recipes while it is open. Anything else goes when nothing uses it.
- **Chosen, a sweep (mark and free):** nine places hold a recipe id. A count for each of them would be one more fact between rows that no type protects. The sweep runs when the table has doubled, so its cost for each new recipe is constant on average. The time of one sweep was not measured.
- **Rejected, an arena for the recipes:** an arena frees all at once, and recipes go one by one.
- **Trap:** ids were in topological order by accident. `rowOf` grew the rows on demand, which was safe only because a target had the largest id. With slots used again, the rows could move during a walk. Now only `want()` grows them.
- **Trap:** a scrub of tiny results never reaches the byte budget, so its results would keep every recipe. Hence the limit on their count.
- **Trap:** a row of a Loom program keeps the id of an image that is gone. Without a generation in `GpuArtifactId`, a new image in that slot looked like the old one, and the pass read a destroyed image (seen with a planted fault).
- **Planted faults:** 22, all caught. Three of them needed new tests first. At the end of `ContentGpuTest` the batch has 17 image slots and 0 recipes. Without the reuse of slots it has 533, and without `ForgetRecipe` 446 recipes. A scrub of 30,000 steps takes 6.7 s in Debug, sweeps included.

### [CC-EXEC-12] The End of a Commit, and `Take` (`Decided` · 2026-12-28)
- **Symbols / Files:** `RecipeTable::takeReleased`, `Executor::endCommitsOfClosedGraphs`, `Executor::letGo`, `Root::Take`, `ArtifactTable::Take`
- **Problem:** a committed result that is not on disk stayed in RAM for the whole session, also after its graph was closed.
- **The rule (the author agreed):** a commit lasts as long as its graph is open. **Rejected as the only way, a "consume" call:** it frees memory only if each client remembers it. `Take` exists beside the rule, to save a copy.
- **Take reports what it copied**, because the author expects to look for this in a profiler later.
- **Trap:** a result must be written to disk before the check that it can be freed. In the other order, a commit whose graph was closed during the run was never saved.
- **Trap:** `Take` must not move a result that is not saved yet, or a run of hours is lost to the store. It copies then.
- **Trap:** a root can show an old result of a recipe that has run again since. Only the row that still has the same artifacts lets go of them.
- **Planted faults:** 21, all caught. Three of them needed new tests first.

### [CC-EXEC-13] Kinds That Start Outside Programs (`Decided` · 2026-12-30)
- **Symbols / Files:** `src/ToolRun.cpp`, `src/KindHealth.*`, `src/ChildWatchdog.*`, `Executor::noteChildCrash`, `Executor::ResetBrokenKind`, `ChildProcessDescription::SuppressErrorDialogs`
- **The limit is 3 crashes in 600 s, and not Erlang's 1 restart in 5 s:** an encoder can run for a minute before it crashes, and such crashes never fall into 5 s. The compile-time rule on the window has the same reason: children that hang one after another end one timeout apart.
- **Trap, the check at the start of a run is not enough.** 40 rows can pass it and then wait for 2 workers. All 40 programs would crash. The worker looks at the flag again just before it starts the child.
- **Trap, a refusal can arrive after the reset.** The run then has no failure to share, and starts again (`wasRefusedTooLate`).
- **Trap, error dialogs.** With the default error mode, a child with a missing DLL opens a dialog and hangs. The child inherits the mode of the process and not of the thread (measured), so `SetErrorMode` is on the whole process. Shells and GoogleTest set another mode, which hides the problem: the test sets mode 0.
- **Trap, Windows Error Reporting** keeps a crashed child for 4.0 to 4.5 s. With `JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION`, it ends in 0.03 to 0.05 s. A crash report of the child itself still appears.
- **Trap, a process that the child leaves behind** keeps the pipes open, and `Wait` never returns. `RunTool` ends the job after each run.
- **Rejected, stdin for input:** a write blocks behind a child that hangs, and then no watchdog runs without a second thread. Input goes through files.
- **Rejected, polling on the executor thread in place of a worker:** nothing would limit how many programs run at once.
- **No lock and no thread was added.** The flag is one relaxed atomic.
- **Planted faults:** 39 for behaviour and 6 for the compile-time rules, all caught. Four passed at first and needed better tests.

---

## Store on Disk

### [CC-STORE-01] Free Space Before a Write (`Decided` · 2026-12-27)
- **Symbols / Files:** `src/ArtifactStore.cpp` (`MakeRoomFor`, `deleteOldest`), `test_artifact_store.cpp`
- **Rejected, delete and then look:** on a disk that other programs filled, that deletes every unnamed result and still refuses. The sum of the deletable files is compared first.
- **Limit:** a file that this session has mapped cannot be deleted on Windows, but it is in that sum. Then some results are deleted and the write is still refused.
- **Test trap:** the first tests made 1 GiB files and read the real free space. They failed when eight copies ran at once. `MakeRoomFor` now also takes the free space as an argument.

### [CC-STORE-02] `writeStored` Was Not a Coroutine on the Web (`Fixed` · 2026-12-27)
- The web build has no `WorkerThreads`, so the only `co_await` in the function was compiled out. Without a `co_` keyword it is a plain function that returns no `Task`. The final `co_return` makes it a coroutine in every build.
- Found by a compile of single files with em++. Nothing builds the module for the web regularly.

### [CC-STORE-03] The Index of the Store (`Decided` · 2026-12-28)
- **Before:** each write listed the whole folder, read each name file, and sorted all results by time. With the limit reached, that is every write.
- **Now:** `ResultIndex` has the results in the order of use, with their bytes on the disk. `Open` fills it, and nothing lists the folder again.
- **Rejected, `foundation::containers::LruCache`:** it has a fixed count of entries and evicts by itself. The store has a limit in bytes, and results with a name must stay.
- **Trap:** a second program can give a name after our `Open`. A name that we do not know would let us delete a result that somebody wants to keep. So the names are read again before each delete. They moved to a folder of their own, or that read would list every result again. No app used the store yet, so nothing reads the old place.
- **Trap:** `std::filesystem::remove` returns false without an error for a file that is already gone. Its space is free too, so it leaves the index.

### [CC-STORE-04] Compression After the Write (`Decided` · 2026-12-28)
- **Rejected, `StorageIntent::Compressed`:** such a file does not take its full size when it is created. A disk that fills during the write would then fail in the middle of a mapped write, and not cleanly at the start.
- **The cost of the second step, measured** (192 MB, laptop SSD, NTFS; while the write / after it): smooth floats 2.8 / 2.6 s, noisy floats 4.2 / 3.6 s, half zeros 2.1 / 2.0 s. Plain is 0.4 to 0.5 s. Noisy floats did not get smaller.
- `Idle()` waits for the write, so an exit after a large commit takes longer: about 60 to 100 MB per second.

### [CC-STORE-05] Another Card or Driver (`Decided` · 2026-12-28)
- **The rule (the author's decision):** a new driver makes GPU results again. A kind can opt out, for results that would be different and not more correct. Two cards never share.
- **Chosen, the identity in the recipe key.** Then everything below such a result misses too, an old result keeps its name, and a return to the old driver finds the old results.
- **Rejected, a comparison of `Origin` in the store:** the CPU results below would stay old.
- **The card is its model** (vendor and device id), and not the single card: equal models with equal drivers are taken to give equal results. Nobody has tested that on two cards.
- The keys of CPU kinds did not change. The keys of all GPU kinds did.

---

## GPU Batch Design and Retirement Bugs

### [CC-GPU-04] Equal Nodes and Shared Recipes (`Fixed` · 2026-12-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`Record`, `EndRun`, `DestroyIfUnneeded`), `ContentGpuTest` scenarios 9 and 10
- **Bug:** equal nodes are one recipe, and `Bind` keeps one node for it. A reader linked to the other node found a row without the image, and `SupplyAgain` asserted because the image was only recorded. Two programs with a shared recipe reached the same assert. Found by reading on 2026-12-27, seen with a test on 2026-12-28.
- **Fix:** such a reader is `Blocked` until the image is submitted, and then takes it as a cached image. Cost: one submit later.
- **Rejected, supplying one image to both rows in one submit:** Loom orders passes by row, so it would put no barrier between the write and the read.
- **Second bug:** a released image waited only for the program that had made it. It now waits for every program that used it. Without this the validation layer reports a destroy in use.
- **Not covered by a test:** the wait for all programs in the destructor (a program can wait for the timeline of another one).

### [CC-GPU-05] A Trigger Outlives Its Failure (`Fixed` · 2026-12-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`TriggerRecorded`), `ContentGpuTest` scenario 11
- **Trap:** Loom clears a trigger only when the pass runs. A pass with a failed input stays triggered, and runs as soon as the input row gets a good image, on an output image that is destroyed by then. A planted fault crashed the test program.
- **Rejected, `Enable(pass, false)`:** a disabled pass counts as a skipped writer, so readers of a good image in its row are skipped forever (`Propagated`).
- **Chosen:** the batch waits for its images itself, and triggers a pass only when no image and no input of it has failed. Loom then sees no failed row of ours.
- **A failure after the trigger** (a shader that the driver refuses) needs `Graph::CancelTrigger`, for the failed pass and for each triggered reader. The first version left them triggered, because the failed pass can never run. But Loom also skips every reader of a row whose pass is stuck. A run that read a good image from another program in that row never ended (scenario 13, seen to fail first).
- **Rejected, `CancelTrigger` in place of the wait:** a run can fail while one of its images is still on its way, and the batch must receive that image to destroy it.
- **How scenario 13 works:** `ShaderRefusal.cpp` defines `vkGetDeviceProcAddr` in the test program, so that one shader create fails with no validation message. It found that `RhiAssert` ended the program in Debug before Loom could report LM705.
- **Not covered by a test:** the check that a node waits until its inputs are triggered (the images have always arrived in order), and a lost program.

### [CC-GPU-06] Node States as Types (`Decided` · 2026-12-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`ProgramNodeState`, `TakeState`, `TriggerNode`, `CompleteRun`, `FailRun`)
- **Before:** two bools (`Busy`, `IsTriggered`) and four fields that were valid only in some states. `EndRun` reset six of them by hand, and one `if` decided whether to cancel the trigger.
- **Now (the author's idea):** one struct per state in a `std::variant`. `FailRun` has an overload for each state that can fail, and only the triggered one cancels. No behavior changed.
- **Proof:** two planted faults (complete a run that still waits for images, read the images after the trigger) no longer compile. The other faults of the batch give the same results as before.
- **What it does not catch:** facts that are stored twice. `GpuProgram::InFlight` lists the nodes that are not free, and a node that stayed on it passed every test. A Debug assert compares the two now.
- **Trap:** a pointer from `std::get_if` dangles after `TakeState`.

### [CC-GPU-07] Programs of Closed Shapes (`Decided` · 2026-12-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`OpenGraph`, `RemoveClosedPrograms`, `RemoveProgram`), `ContentGpuTest` scenario 15
- **Before:** each wire edit left a program for the whole session (about 0.4 MB, and a little time in every `Tick`).
- **Put off, one reusable program for each kind of node:** measured in Release with 512 x 512 images. One wire: 1.5 to 2.4 ms today, 0.1 ms with reusable programs. All of 100 nodes in 7 levels: 0.9 ms both ways. A chain of 100: 0.9 to 1.2 ms today, 2.2 to 3.7 ms with a submit for each level. A person cannot see 2 ms after a wire is dropped, and an editor gives `cc` a graph only then (the author's point: keep the editing domain out of the runtime). It is worth a new look when CPU and GPU nodes must mix, or when warp changes the images.
- **Why a program goes only when the batch is quiet:** images, waits in Loom's rows and submits of other programs can refer to its timeline. Quiet is simple to prove, and an editor is quiet many times a second.
- **Trap, a wait that stays in Loom:** a pass that did not run leaves the wait of its input in the row. The timeline is destroyed later, and the next pass would wait for it. Such rows forget their image, so the next reader supplies it again.
- **Trap, a shared recipe:** two open graphs can share a recipe, and the program that was bound last has it. When that one goes, the recipe moves to the other program.
- **Planted faults:** nine of ten caught. **Not covered:** the check that no run is blocked (`WasAsked`), because it needs a GPU that finishes inside one `Tick`.

### [CC-GPU-08] The Shape is the GPU Part Only (`Decided` · 2026-12-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`ExtractGpuShape`, `HasShapeOf`, `holdProgram`, `releaseProgram`), `gpu/include/GpuKindTypes.hpp` (`GpuProgramHold`), `ContentGpuTest` scenario 15
- **Before:** the shape contained every node of the graph, so a new CPU node made a new GPU program. The hold was a `shared_ptr`, and the batch counted its copies with `use_count()`.
- **Now:** a program knows its GPU nodes and the edges between them. The hold is a handle that adds to and takes from `GpuProgram::Holds`. It points to the batch, so every hold must go before the batch. A Debug assert checks that.
- **A shared recipe moves to an open program first,** and to a closed one only if no open program has it (a change to CC-GPU-07).

### [CC-GPU-09] A Removed Program and the Graphs That Read (`Fixed` · 2026-12-28)

- **Found by a review.** `FactsOf()` gives `Ready`, a wait on the timeline of a program. `RemoveClosedPrograms()` knew only the submits of the batch, and destroyed the timeline while a submit of the app waited for it (`VUID-vkDestroySemaphore-semaphore-05149`).
- **Now** the app registers its graph with `AddReader()`. An evicted program is retired, and destroyed once every submit the readers had made has completed.
- **A supply whose pass has not run** is the reader's part: compare `Ready` after each `Tick()` of the batch, and supply again if it changed.
- **Rejected: an empty `Ready` as soon as the CPU sees the value.** Loom plans no barrier for a new object that keeps its layout, so this wait is the only GPU dependency between the write and the read.

### [CC-GPU-01] One Loom Graph per Authored Shape (`Decided` · 2026-11-27 / 2026-11-28)
- **Symbols / Files:** `gpu/include/GpuBatch.hpp`, `gpu/src/GpuBatch.cpp`, `assets/shaders/compute/ContentCompiler/ContentFields.slang`
- **Decision:** Chose one `GpuProgram` (Loom graph) per authored graph shape (2026-11-27). Parameter edits reuse the compiled graph with zero re-realization; topology edits compile/realize a fresh program (skipping `PipelinePending` for 1–2 ticks as latency, not a hitch). Initial phase-3 core seam, `gpu/` target, shaders, and `ContentGpuTest` verified on clang-cl Debug on 2026-11-28.
- **Layout constraint:** All GPU field images use `R32Float` storage bindings (`General` / `ComputeShaderUAV`) because Loom does not yet report or pin an import's exit layout after sampled (`ShaderReadOnly`) reads.

### [CC-GPU-02] Direct Per-Program Timeline Retirement & 38-Image Leak (`Fixed` · 2026-12-26)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`DestroyIfUnneeded`, `DestroyFinishedImages`), `ContentGpuTest`
- **Bug:** Before 2026-12-26, freed GPU images were retained indefinitely (`38` leaked images in `ContentGpuTest` step 8).
- **Why `GpuBatch` does not register timelines with `ResourceContext`:**
  1. `ResourceContext` enforces `k_MaxConsumerTimelines = 4` (and Loom silently ignores failed registrations), so a 5th `GpuProgram` would have no destruction synchronization.
  2. `AppendPendingValues` uses `LastSubmit()`, not `PendingValue()`; an idle program that is never triggered again would never signal a pending value, blocking all `ResourceContext` destructions until program teardown.
- **Planted faults verified in `ContentGpuTest` step 8 (busy GPU):** Removing completion hold triggered `VUID-vkDestroyImage-image-01000`; removing claim check in `DestroyIfUnneeded` triggered `VUID-vkCmdDispatch-None-08114`; pre-2026-12-26 code failed `RetirementsPending == 0`.

### [CC-GPU-03] Cached-Image Re-Supply Commit Discipline (`Verified` · 2026-11-28)
- **Symbols / Files:** `gpu/src/GpuBatch.cpp` (`GpuBatch::Record`)
- **Rule:** All claim and shape checks run before committing any `ReferenceResource` supply or row-holding update, so a `Blocked` or `Failed` record never mutates row state. The pending reference future may skip `NotCreated` for one Tick while the worker thread resolves it; the pass retains its trigger and executes on a subsequent Tick.

---

## Test Verification Notes

### [CC-TEST-01] Planted-Fault Audit & Known Weak Proofs (`Audited`)
- **Symbols / Files:** `tests/unit_tests/content_compiler/*`, `ContentGpuTest`
- **Planted-fault coverage verified across suites:**
  - `test_artifact_store.cpp` (19 tests): 22 planted faults caught (mapped and stream backends).
  - `test_stop_and_progress.cpp` (13 tests + 1 worker test): 13 planted faults caught (including the infinite-restart hang).
  - `test_source_files.cpp`, `test_executor.cpp` budget tests: caught newest-first eviction, evicting committed rows, and duplicate-content source path left unlocked.
  - `test_graph_json.cpp` (11), `test_field_kinds.cpp` (14), `test_gpu_seam.cpp` (5), `test_executor.cpp` (16), `test_artifact_table.cpp` (4): every test verified failing against planted faults (except the node-rename invariance test, where names never enter `AuthoredNode`).
  - RAM budget, disk reserve, results that leave RAM, `Root::Retry`, `ChildProcess` memory limit and `MemoryInfo` (2026-12-27): 48 planted faults caught, four unchanged copies passed. Four of the faults passed at first, and each got a test.
- **`foundation_tests`, `MWSRQueueTest.StressTestBoundedHighContention` (2026-12-28):** failed once in a loaded run. The test compared the items before it joined the reader thread. The join comes first now. The failure did not come back in ten copies at once, with the old test or the new one, so the cause is known from reading only.
- **Trap:** `GTEST_TOTAL_SHARDS` that stays set in a shell makes the next run skip most tests and still exit 0. Check the count of tests.
- **Two weaker proofs to keep in mind:**
  1. *"A retarget keeps the rows that the old and the new target share"* detects cancel+restart only via execution ordering, relying on the scheduler running spawned roots FIFO.
  2. Generation-counter bumps in `ArtifactTable::Add` and `ArtifactTable::Release` mask each other; the stale-handle test only fails when *both* bumps are removed.
