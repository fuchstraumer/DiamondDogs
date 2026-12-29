# GraphDocument (`graphdoc`)

The graph as its author edits it, and the one-way handover to the content compiler (`cc`). No UI, no RHI. The names of the module and the namespace are working names.

## Two Domains

| | Editing: `GraphDocument` | Runtime: `cc` |
|---|---|---|
| Holds | nodes with stable ids and positions, wires, undo steps | recipes, runs, results |
| May be unfinished | yes: slots can be open | no: `Ingest` refuses the graph |
| Made for | quick checks and undo | sharing, caching, running |

**`cc` knows nothing of the editor. An editor writes only to the document.** Data goes one way, in a fixed order:

```
GraphDocument -> ExtractRuntimePart -> cc::Ingest -> GraphBinder::Open -> one cc::Root for each complete node
                 complete part, and    the second,   a GPU program
                 a reason for each     independent   (GpuGraphBinder)
                 other node            check
```

Put a new need of the editor in the document or in the transform. Change `cc` only when the runtime itself must do something new.

## Files

| Path | Responsibility |
|---|---|
| `include/GraphDocument.hpp` | Edits, checks and undo. |
| `include/RuntimePart.hpp` | `ExtractRuntimePart`: a pure function from a document to the graph that `cc` takes, and the `NodeProblem`s. |
| `include/LiveGraph.hpp` | Runs one document in an `Executor`, and has the roots. |
| `gpu/` (`graph_document_gpu`) | `GpuGraphBinder`: gives each graph to `cc::GpuBatch`, and keeps its program. |

## Rules of the Document

- **Wires are always valid.** `Connect` refuses a wrong slot, output, artifact kind or payload tag, and a cycle. `CheckWire` gives the same answer and changes nothing, for the time that a wire is dragged. A new wire replaces the one in its slot.
- **An id is never used again.** An undo of a removal brings back the same id.
- **One undo step for each edit**, or for all edits between `BeginStep` and `EndStep` (a slider drag, a removed selection). `CancelStep` takes them back. An edit that changes nothing makes no step. The newest 1000 steps stay.
- **An undo step is a copy of the state that shares its nodes.** Nothing outside sees that, so a store can replace it later.
- **`Revision` grows with every change, `GraphRevision` only with the ones that `cc` must hear of.** The move of a node is not one.

## In a Frame

```cpp
problems = live.Update(document, document.IsStepOpen() ? cc::Transience::Transient : cc::Transience::Committed);
scheduler.Tick();
batch.Tick(dt);
```

`Update` does nothing if the document has not changed. `RootOf(node)` is null for a node that is not complete, and `Problems()` tells why: `OpenSlot`, `NaNParameter`, or `InputNotComplete` with the node upstream to fix.

A refusal from `Update` is a defect or a limit of the GPU side, not a mistake of the author. The nodes then keep what they showed.

## Not Yet

- No save and load: positions have no place in `cc`'s graph file, and a document has no node names.
- No `cc.Source` nodes (files).
- Every complete node has a root, so every node runs, also one that nobody looks at.

## Tests

- **`graph_document_tests`:** the document, the transform and the live graph. `RandomEditTest` makes 600 random edits for each of 16 seeds while runs are in progress. Every 12 edits, each node must show what the same graph shows in a new session, and what a direct computation from the document gives. It also fails if too little was compared.
- **`ContentGpuTest`, scenario 16:** 600 random edits with the GPU field kinds.
- 25 planted faults, all caught. Three of them passed at first, and each got a test.
