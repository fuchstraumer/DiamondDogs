# GraphDocument (`graphdoc`)

Editable authored node-graph layer and one-way runtime projection into `ContentCompiler` (`cc`). Depends on `content_compiler` only (no UI, no RHI). Module and namespace names are working names.

---

## Domain Split

| | Editing (`GraphDocument`) | Runtime (`cc`) |
|---|---|---|
| Owns | Nodes with stable IDs and canvas positions, wires, delta undo stack | Deduplicated recipes, execution state, cached artifacts |
| Incomplete graphs | Allowed (open required slots, NaN parameters) | Rejected by `Ingest` |
| Optimized for | Fast edit validation, drag coalescing, and undo/redo | Content-addressed deduplication, caching, and async execution |

**`cc` knows nothing about the editor; editors mutate only `GraphDocument`.** Data flows one way:

```
GraphDocument -> ExtractRuntimePart -> cc::Ingest -> GraphBinder::Open -> one cc::Root per complete node
                 complete subgraph     independent   GPU program bind     live evaluation handles
                 + NodeProblem list    validation    (GpuGraphBinder)
```

Keep editor-specific state in `GraphDocument` or `ExtractRuntimePart`; change `cc` only when the runtime itself needs a new capability.

---

## Technical Layout

| Path | Responsibility |
|---|---|
| `include/GraphDocumentTypes.hpp` | `NodeId`, `CanvasPosition`, `DocumentNode`, `Wire`, and `EditResult`. |
| `include/GraphDocument.hpp`, `src/GraphDocument.cpp` | Contiguous node/wire storage, edit validation, $O(V + E)$ cycle checks, and delta-based undo/redo. |
| `include/RuntimePart.hpp`, `src/RuntimePart.cpp` | `ExtractRuntimePart`: pure Kahn traversal projecting complete nodes into `cc::AuthoredGraph` and reporting `NodeProblem`s. |
| `include/LiveGraph.hpp`, `src/LiveGraph.cpp` | One-way synchronization into `cc::Executor`, per-node `cc::Root` ownership, and refusal tracking (`Refusal()`). |
| `include/DocumentJson.hpp`, `src/DocumentJson.cpp` | `WriteDocumentJson` and `ReadDocumentJson`: deterministic JSON serialization and graceful-degradation reader. |
| `include/DocumentFile.hpp`, `src/DocumentFile.cpp` | File lifecycle (`New`, `Open`, `Save`, `Restore`), external-edit detection, and revision-cached dirty tracking. |
| `include/RecoveryFolder.hpp`, `src/RecoveryFolder.cpp` | Per-process crash-recovery autosave folder (Win32 only). |
| `gpu/` (`graph_document_gpu`) | `GpuGraphBinder`: binds each ingested graph to `cc::GpuBatch` and retains its `GpuProgramHold`. |

---

## Document Invariants

- **Wires are always valid and acyclic.** `Connect` rejects invalid nodes, slots, outputs, artifact-kind mismatches, payload-tag mismatches, and cycles without mutating the document. `CheckWire` runs the same validation read-only for drag-hover feedback. Connecting to an occupied slot replaces the existing wire.
- **Node IDs are stable and never reused.** Undoing a removal restores the node with its original `NodeId`, parameters, position, and incident wires.
- **Delta-based undo/redo.** Every mutating edit records an invertible delta (capped at `k_MaxUndoSteps = 1000` steps). `BeginStep()` / `EndStep()` groups edits into one undo step and coalesces consecutive same-node moves or parameter drags (a drag of several nodes alternates between them and does not coalesce, so a canvas should move a selection once, at the release); `CancelStep()` reverts the open step without clearing redo history. No-op edits record no step.
- **Settings of the whole graph.** `GraphSettings` holds one value (for noise: the area that every source covers) and a function that writes it into the parameters of a node. The document does not know what it means. `RuntimeParamsOf()` applies it on the way to `cc`, and the node keeps its own parameters. `SetSettings()` is an undo step.
- **Separate change revisions.** `Revision()` increments on every edit (including moves, undo, and redo). `GraphRevision()` increments only on changes that affect evaluation (excluding pure `MoveNode` edits and their undo/redo/cancel).

---

## Files

```json
{
    "id": 2,
    "kind": "doc.Mix",
    "x": 300,
    "y": -20,
    "inputs": {
        "Left": "1.Value",
        "Right": "3.Value"
    }
}
```

A file has `schema` (`graphdoc.GraphDocument`), `version` (1) and `data`, with the `settings` and the `nodes`. A wire is stored at the node that reads it: input, then source node and output.

- **Equal content gives equal text.** Nodes are in the order of their ids, and inputs in the order of the slots. The view, the selection and the undo steps are not stored.
- **A damaged part is left out and reported** in `DocumentRead::Problems`, and the rest opens. A file that is not JSON, has another schema or has a newer version does not open. `DocumentFile` gives a document with problems no path, so a save cannot replace the original without a question.
- **A parameter that the file does not have takes its default without a report,** so a kind can get a new parameter. Do not rename or remove one without a new version.
- **`GraphSettings::ReplacedField`** is not stored for each node, because the settings replace it.
- **`GraphDocument::ReplaceWith()`** changes the whole content: no history, new `Generation()`. Observers that store a `NodeId` must drop it then. `LiveGraph` reuses no root across generations.
- **`DocumentFile::IsChanged()` compares texts,** so an undo to the saved state counts as unchanged.
- **`RecoveryFolder`** has one file for each run, named by process id and start time, so it never offers the work of a program that still runs.

---

## Frame Loop

```cpp
const std::vector<cc::Diagnostic> refused =
    live.Update(document, document.IsStepOpen() ? cc::Transience::Transient : cc::Transience::Committed);
scheduler.Tick();
batch.Tick(dt);
```

- `Update()` is a no-op when `GraphRevision()` has not changed (unless transitioning from `Transient` to `Committed` on an unrefused revision).
- `RootOf(node)` returns `nullptr` for incomplete nodes; `Problems()` lists each `OpenSlot`, `NaNParameter`, or `InputNotComplete` (with root upstream `Cause`).
- When `Ingest` or `GraphBinder::Open` refuses a graph, `Update()` returns the diagnostics once and retains them in `Refusal()` until a subsequent edit succeeds; existing roots continue showing their previous outputs.
- When all nodes are removed or become incomplete, `Update()` still calls `GraphBinder::Open` with an empty graph so `GpuGraphBinder` releases its previous `GpuProgramHold`.

---

## Current Limitations

- No `cc.Source` file-node workflow yet.
- Every complete node holds a `cc::Root`, so all complete nodes evaluate even if not currently visible.

---

## Tests

- **`graph_document_tests`:** Unit coverage for `GraphDocument`, `ExtractRuntimePart`, and `LiveGraph`, plus `RandomEditTest` (16 seeds × 600 mid-flight edits checked every 12 edits against both a fresh `Session` with rebuilt IDs and an independent `DirectResults` oracle, across default and zero transient budgets).
- **`ContentGpuTest` (scenario 16):** 600 random edits driving GPU field kinds end-to-end through `GraphDocument`, `LiveGraph`, and `GpuGraphBinder`.
