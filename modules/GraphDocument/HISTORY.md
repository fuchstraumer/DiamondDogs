# GraphDocument: history

Decisions, rejected designs and bugs of `graphdoc`. Read the Quick Index first, then one card.

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| GD-DOC-01 | Document | Decided | Undo stores the change of each edit, and not a snapshot of the document (2026-12-28) | `EditDelta`, `UndoStep`, `applyAndInvert` |
| GD-LIVE-01 | LiveGraph | Fixed | The last GPU program stayed open after all nodes were removed (2026-12-28) | `LiveGraph::Update`, `GraphBinder::Open` |
| GD-DOC-02 | Document | Fixed | Each wire of a file cost a full cycle check (2026-12-28) | `resolve`, `reads`, `indexOf` |
| GD-FILE-01 | Files | Decided | An own format, wires stored at the reader, recovery in one folder (2026-12-28) | `DocumentJson`, `RecoveryFolder` |

## Document

### [GD-DOC-01] Undo by Deltas (`Decided` · 2026-12-28)
- **Before:** an undo step was a copy of the document that shared its nodes through `shared_ptr`. Each copy still had a pointer for every node and all wires.
- **Now:** a step is a list of changes, each of which can be reversed. The nodes are in one flat vector. An undo of a move no longer makes `cc` read the graph again.
- **Consequence 1:** a pointer to a node is valid only until the next edit.
- **Consequence 2:** only consecutive changes of the same node merge. A drag of several nodes in one step adds one delta for each node and frame. The undo is still correct, but the step grows.

## LiveGraph

### [GD-LIVE-01] An Empty Graph Kept its Program (`Fixed` · 2026-12-28)
- **Before:** `Update()` did not call the binder for an empty graph, so the binder kept the hold of the last program.
- **Now:** the binder hears of an empty graph too, and lets go of the program.

## Files

### [GD-FILE-01] The File Format (`Decided` · 2026-12-28)
- **Not `cc.AuthoredGraph`:** a position is data of the editor, and `cc` must not know the editor.
- **Wires at the reader, one line each:** a separate list of wires takes six lines for each wire, and removing a node changes two places.
- **Recovery in one folder and not beside the file:** a file beside a graph shows up in git, and a graph without a name has no folder. `cc::GraphAutosave` still has no user.

### [GD-DOC-02] A Cycle Check for Each Wire (`Fixed` · 2026-12-28)
- **Before:** reading 1000 nodes and 2000 wires took 86 s in Debug. Each wire started a full search, and an assert in `indexOf` checked the order of all nodes for each lookup.
- **Now:** 0.5 s. A wire into a node that nothing reads cannot make a loop. The assert runs once for each edit.
