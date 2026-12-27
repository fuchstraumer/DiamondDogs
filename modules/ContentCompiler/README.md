# ContentCompiler: kinds, recipes and ingestion

Namespace `cc`. This module is the CPU core of the content compiler. It reads an authored graph from a file, turns it
into recipes, and runs them. A recipe is a node with a key. The key is a hash of everything that decides the node's
result.

The module depends on `foundation` only. It has no Vulkan, no `rhi` and no Loom. The key and descriptor code is in
`foundation/include/content` (see its README). The GPU half is a separate target, `content_compiler_gpu` (see "GPU
kinds").

## The idea

- An edit changes a key. A changed key is a new recipe. No code invalidates anything.
- Recipes are stored once. Two nodes with the same kind, quality, params and input keys are one recipe.
- The table only grows in v0. Ids start at 1. Id 0 is invalid.
- The executor and every call of the module run on one thread, with no lock. Only the work that a kind gives to
  `Context::Workers` runs on other threads.

## Files

| File | Holds |
|---|---|
| `ContentTypes.hpp` | `Quality`, `ArtifactKind`, `SlotUse`, `KindId`, `RecipeId`, `Slot`, `Output`. |
| `ContentDiagnostic.hpp` | `Severity`, `DiagnosticCode`, `Diagnostic`. |
| `SourceTable.hpp` | `SourceTable`: the open source files, by the hash of their contents. See "Source files". |
| `SourceKind.hpp` | `cc.Source`, the kind that gives a source file to a graph, and `MakeSourceNode`. |
| `src/OpenSourceFile*.cpp` | One per platform: Windows maps the file, others read a copy. |
| `ExecutorTypes.hpp` | What a kind's `Run` sees: `Inputs`, `Context`, `KindResult`, `Artifact`, `ArtifactRef`, `ContentError`. |
| `ArtifactTable.hpp` | `ArtifactTable`: every artifact, by slot and generation, with a holder count. |
| `ArtifactStore.hpp` | `ArtifactStore`: finished results on disk. See "The store on disk". |
| `src/WriteWholeFile*.cpp` | One per platform: Windows writes through a mapping and waits for the disk, others use a stream. |
| `Executor.hpp` | `Executor`, `Root`, `RootView`, `Transience`. See "Executor". |
| `src/NodeRow.hpp` | `NodeRow` and `NodeState`: one row per recipe. |
| `ParamsBox.hpp` | `ParamsBox`: one kind's params, type-erased. |
| `KindRegistry.hpp` | The `Kind` concept, `KindOps`, `KindRegistry`. |
| `RecipeParams.hpp` | `RecipeParams<P>`: the struct that a recipe key encodes as its parameters. |
| `RecipeTable.hpp` | `Recipe`, `RecipeTable`: the interner. |
| `Ingest.hpp` | `AuthoredGraph`, `Ingest`. |
| `GraphJson.hpp` | `ReadGraphJson`, `GraphFile`: an authored graph from a JSON file. See "Graph files". |
| `FieldKinds.hpp` | `field.Const`, `field.ScaleBias`, `field.Add`, and the field artifact. See "Field kinds". |
| `src/IngestValidation.*` | Phase 1 of `Ingest`: every refusal, and the topological sort. |
| `gpu/include/GpuKindTypes.hpp` | The types between a GPU kind and the batch: `GpuImageShape`, `GpuKindOps`, `GpuProgramId`, `GpuArtifactFacts`, `GpuRecordRequest`, `GpuRecordResult`. |
| `gpu/include/GpuBatch.hpp` | `GpuBatch`: the Loom programs, the GPU artifact table, the claims, `Record` and `Tick`. See "GPU kinds". |
| `gpu/include/GpuKind.hpp` | The `GpuKind` concept, `RegisterGpuKind<K>`, and `GpuRun<K>`, the body of each GPU kind's `Run`. |
| `gpu/include/GpuFieldKinds.hpp` | `gpufield.Const`, `gpufield.ScaleBias`, `gpufield.Add`, and `RegisterGpuFieldKinds`. |

## What a kind author writes

```cpp
struct ScaleKind
{
    static constexpr std::string_view Name{ "test.Scale" };
    static constexpr uint32_t Version{ 3 };
    using Params = ScaleParams;                      // needs a Describe<ScaleParams>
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

A kind can make more than one artifact, for example a height image and a normal image from one dispatch. Each one is
an `Output` with a name and the kind of artifact that it produces:

```cpp
static constexpr std::array Outputs
{
    cc::Output{ "Height", cc::ArtifactKind::GpuImage },
    cc::Output{ "Normal", cc::ArtifactKind::GpuImage },
    cc::Output{ "Stats", cc::ArtifactKind::CpuBytes },
};
```

The `Kind` concept checks all of this at compile time. A slot needs a name, a use and an accepted kind. Slot names must
differ inside one kind. A kind needs at least one output. An output needs a non-empty name and a `Produces` that is not
`Invalid`. Output names must differ inside one kind. A kind that breaks a rule does not compile, so `Register`
has no runtime error for these.

`Register<K>` is the only template that touches a kind. It builds a `KindOps` table. The table stores the name, the
version, a span over the kind's static slot array, a span over its static output array, the identity of the params
type, a `Run` function pointer, and a `DecodeParams` function pointer. `Run` takes the params as `const void*`.
`DecodeParams` decodes JSON into a default `Params` value and boxes it; the graph file reader calls it, because only
the kind knows its params type. The `Kind` concept therefore also needs a default-constructible `Params`.

A second `Register` of one name returns `DuplicateKindName`. `Register` after `Freeze` asserts.

## ParamsBox

`ParamsBox::Make(value)` copies a value to the heap and stores a pointer to a static table of operations for its type:
copy, destroy, encode to a `CanonicalSink`, and `FindNaN`. The box has no virtual functions.

- Heap storage is the v0 choice. A params struct is small, and a box is copied only when a recipe is created.
- The identity of a type is the address of a per-type token (`ParamsTypeIdentity<P>()`). It needs no RTTI. The token is
  not `const`, because the linker may fold equal `const` data into one address.
- Ingestion compares the identity in the box with the identity in the kind. A mismatch is `ParamsTypeMismatch`.

## What a recipe key hashes

The stream is the one that `foundation::content::MakeRecipeKey` writes for `RecipeParams<P>`:

1. the domain, the encoding version, the kind name and the kind version;
2. the struct `cc.RecipeParams` with the fields `Quality` and `Params`;
3. the inputs in slot order: the slot name, the key of the input recipe, and the name of the output that the slot
   reads.

An optional slot with no edge is absent from the list. A connected optional slot changes the key.

Every edge names the output that it reads, also for a kind with one output. Two consumers that are equal except for the
output that they read get two keys and two ids. The key uses the name of the output and not its index. Reordering the
outputs of a kind therefore keeps the keys of its readers, and renaming an output changes them.

`RecipeInputRef::Output` is the index of that output in the `Outputs` of the producer's kind. Ingestion resolves the
name to the index, and the executor uses the index. `RecipeTable::Intern` takes the index, looks up the name in the
registry through the kind of the source recipe, and asserts that the index is in range.

`Quality` is in every key, so Preview and Final are different recipes. A kind whose result does not depend on it states
`static constexpr cc::QualityUse QualityUsage{ cc::QualityUse::Ignored };`. Its recipes have the level `Any`, and one run
serves both. Its `Run` must not call `Context::Level`, which asserts. A kind that states nothing is `InKey`, because a
needless second run costs time and a wrongly shared result is wrong content. An input that depends on the quality still
gives its consumer two recipes, through the input keys.

`RecipeTable` writes the stream through the
type-erased path of `ParamsBox`, into a `BytesSink`. The tests make the same key through the typed path of
`MakeRecipeKey`. The two paths share no code, and the keys must be equal.

## Interning, and why bytes decide

`RecipeTable` stores the canonical bytes of each recipe. The key is XXH3-128 of those bytes. A lookup that finds a key
compares the bytes:

- equal bytes: the same `RecipeId`;
- other bytes: a `KeyCollision` diagnostic. The table never merges them.

A real 128-bit collision cannot be found, so the tests use `InternComputed`, which takes a key and bytes from the
caller. One test stores a recipe, then offers the same key with changed bytes. Another stores a recipe under the key
that a node of a graph will get, and ingests the graph.

`Get` returns a reference that stays valid for the life of the table (the table is a deque).

## Ingestion

`Ingest(graph, quality, registry, recipes)` has two phases.

**Phase 1 validates everything and collects every diagnostic.** It does not stop at the first. It checks, in this
order of output: node kinds and params (unknown kind, params type, NaN with its field path), edges (dangling, unknown
slot, a slot that already has an edge, unknown output, slot kind mismatch), required slots, and cycles.

| Code | `Nodes` holds |
|---|---|
| `UnknownKind`, `ParamsTypeMismatch`, `NaNParameter` | the node |
| `DanglingEdge` | the end of the edge that exists (none if both ends are missing) |
| `UnknownSlot`, `SlotAlreadyConnected`, `SlotKindMismatch` | the consumer |
| `UnknownOutput` | the producer |
| `MissingRequiredSlot` | the node |
| `CycleDetected` | the nodes of one cycle, in edge order, starting at the lowest index |

`FieldPath` of a NaN is relative to the kind's params, for example `Nested.Weights[2]`.

A dangling edge fills no slot, so the required slot behind it is also reported missing. An edge with an unknown output
fills no slot either, so the required slot behind it is also reported missing.

`UnknownOutput` names the output and the kind of the producer, and lists the outputs that the kind has.
`SlotKindMismatch` compares the `Accepts` of the slot with the `Produces` of the output that the edge names, not with
a property of the whole kind. `ValidatedGraph` stores the output index of each filled slot beside the producer.

`SlotAlreadyConnected` is not in the list of codes in the plan. Two edges into one slot needed a code.

**Phase 2 prepares, checks, then interns.** It runs only if phase 1 found nothing.

1. Prepare: visit the nodes in topological order (Kahn's algorithm; of the nodes that are ready, the lowest authored
   index goes first). Write the canonical bytes and the key of each node. A key depends on the keys of the inputs and
   not on their ids, so no node needs the table for this step.
2. Check: look every key up in the table, and compare the nodes of the graph with each other. A stored key with other
   bytes, or two nodes with one key and different bytes, is a `KeyCollision`. Equal key and equal bytes are one recipe.
3. Intern: only if the check found nothing, add the recipes in topological order.

The result does not depend on the order of the authored nodes. A refused graph adds nothing to the table, and that
includes `KeyCollision`.

A cycle diagnostic lists one cycle, not every node that Kahn's algorithm left. Nodes that sit downstream of a cycle
are not on it. The walk goes backward from the lowest unsorted node along the lowest unsorted predecessor until a node
repeats.

## Graph files

`ReadGraphJson(text, registry)` reads an authored graph from JSON. It checks the file, not the graph: a cycle, an
unknown slot or a missing input is for `Ingest` to find. The format, version 1:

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

- **Nodes have names, edges use the names.** A name is for the file only. `GraphFile::NodeNames` keeps them in authored
  order, so a diagnostic from `Ingest` (which holds node indices) can name the node. The name is not in the recipe key:
  renaming a node changes no key.
- **The structure members are lower case, like the `foundation::content` document envelope (`schema`, `version`,
  `data`).** The members inside `params` are the field names from the kind's `Describe`.
- **`params` is optional.** A node without it gets the default value of its params type. The reader decodes `{}` for
  it, so both cases take one path.
- **The params decode is strict.** An unknown field is an error, because a misspelled field would otherwise keep its
  default value without a word. A missing field keeps its default value. A warning from the decode is also an error.
- **Every member is checked.** An unknown member anywhere in the structure is `MalformedGraphFile`.
- **Every edge names its output**, as in `AuthoredEdge`, also for a kind with one output.
- **The reader parses with nlohmann::json, privately.** No `cc` header includes it. Each node's `params` object is
  written back to text and given to `DecodeParams`, because `DecodeJsonErased` takes text. That parses each params
  object twice. A graph has hundreds of nodes, not millions, so v0 accepts it.

Like `Ingest`, the reader collects every diagnostic and gives no graph when it found one. It stops early only when the
envelope is wrong (not JSON, a wrong schema or version, no `data`, or no `nodes` and `edges` arrays).

| Code | When | `Nodes` holds |
|---|---|---|
| `MalformedGraphFile` | not JSON, a missing member, a member of the wrong JSON type, or an unknown member | the node, for a node; else none |
| `UnsupportedGraphFile` | the schema is not `cc.AuthoredGraph`, or the version is not 1 | none |
| `DuplicateNodeName` | two nodes have one name | both nodes, the first one first |
| `UnknownKind` | the kind is not registered | the node |
| `UnknownNodeName` | an edge names a node that the file does not have | none; the message gives the edge index |
| `InvalidParams` | the params do not decode as the kind's params type | the node; `FieldPath` is the decode path |
| `SourceFileNotReadable` | the file of a `cc.Source` node is missing, empty or cannot be opened, or the caller gave no source table | the node |

## Source files

A file is an input, and never a parameter. A path in the params would let an edit of the file keep the key, and the
cache would return the old result. So a file enters a graph as a `cc.Source` node:

```json
{ "name": "planet", "kind": "cc.Source", "file": "runs/a/continuum.pcon" }
```

- `file` takes the place of `params`. A relative path starts at the base directory that the caller gives.
- `ReadGraphJson(text, registry, base_directory, sources)` calls `SourceTable::Add` for each one. `Add` opens the file
  and hashes all of it. The params of the node are that hash, so the path is not in the key: a moved file keeps its
  recipes, and a file that was saved with no change does too.
- The executor needs the same table: `executor.UseSources(sources)`.
- The output `Contents` is a `CpuBytes` artifact over the mapped file, with no copy. Read any `CpuBytes` artifact with
  `Artifact::ReadBytes`, not through `Bytes`.
- **The table keeps each file open until it is destroyed, and on Windows nobody can write to an open file.** So a run
  reads the bytes that were hashed. The cost: a program that writes to the same path fails. Write a new run to a new
  folder, or destroy the table first.
- A platform without mapped files reads a copy. The copy is the snapshot, so nothing is locked there.

## The store on disk

`ArtifactStore` keeps finished results in a folder, so that they survive the program. A kind asks for it, and the app opens the store:

```cpp
static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };

const auto store = cc::ArtifactStore::Open({ .Folder = folder, .MaxUnnamedBytes = cc::k_DefaultStoreBytes, .Origin = "card, driver, program" });
executor.UseStore(**store);
```

**Which kinds.** Only those whose run costs more than a file. A result on disk outlives the program, so a kind that changes and keeps its `Version` gives wrong
content until somebody deletes the folder. Put everything that changes the result into the key, for example the hash of a program that the kind starts. The
`Kind` concept refuses `Disk` for an output that is not `CpuBytes`.

**Loading.** When a row starts, the executor asks the store before it wants the inputs. A stored result makes the row `Succeeded` at once, in the same call, and none
of its inputs run or load. The outputs are mapped from the file, so nothing is copied, and they count 0 in the transient budget.

**Writing.** Only a `Committed` row is written. A scrub writes nothing; when an edit commits a result that a scrub made, it is written then, with no second run. The
write runs on the workers when the executor has them, else inside `Tick`. A worker that holds a long run delays it. `Idle` is false until each write has ended, and
a stop does not interrupt it. A write that fails costs only the file: the result is shown, and `LastProblem` says why.

**The file** is `<key>.ccresult`: a header, a table of outputs, the canonical bytes of the recipe, the origin text, then each output on a multiple of 64 bytes.

- It has a `.part` name until all of it is on the disk, and then it gets its real name in one step. `Open` removes `.part` files that a crash left.
- `Load` checks the head against its own hash, and compares the recipe byte for byte, as `RecipeTable` does. A file that fails is not used: the recipe runs, and
  the new result replaces it.
- `Load` does not check the contents of the outputs, because that reads the whole file. `Verify` does.
- The origin is for people. It is never compared, so do not copy a store from one card to another: the same key can have other bits there. Move a result as a
  source file.

**What is deleted.** `MaxUnnamedBytes` limits the results that have no name. Above it, the ones that were not used for the longest time go first (`Load` sets the time of
the file). It runs at `Open` and after each write.

- `AddName` protects a result for good, and a named result does not count. A name is a small text file with the key in it. A name is never moved to another
  result: remove it first.
- The result that was just written always stays, also when it alone is over the limit.
- If any name file cannot be read, nothing is deleted.
- On Windows a file that somebody shows cannot be deleted or replaced. It goes another time.
- Only files with the exact name of a result are ever deleted.

## Field kinds

`FieldKinds.hpp` holds three CPU kinds on a 2D grid of float samples. They prove the chain from a graph file to a
result with no GPU (phase 2 of the roadmap), and they are the CPU reference for the GPU field kinds that come later.
`RegisterFieldKinds(registry)` registers them, and returns the diagnostic of each kind that did not register.

A field artifact is `CpuBytes`: `Width` and `Height` as `uint32_t`, then `Width * Height` float samples, row by row.
`MakeFieldArtifact` writes it, and `ReadFieldArtifact` checks the header against the byte count and copies the samples
out (a copy, so that no code reads a float through a byte pointer).

| Kind | Params | Slots | Output `Field` |
|---|---|---|---|
| `field.Const` | `Width`, `Height` (both 0 by default), `Value` | none | every sample is `Value` |
| `field.ScaleBias` | `Scale` (1), `Bias` (0) | `Source` | `Source * Scale + Bias` |
| `field.Add` | none | `Left`, `Right` | `Left + Right` |

A run fails (`KindFailed`, with an error diagnostic) when:

- `field.Const` has a side of 0, or more than `k_MaxSampleCount` (4096 x 4096) samples. The default size is 0 on
  purpose: a node that leaves out its size fails instead of making a 1 x 1 field without a word.
- `field.Add` gets two fields of different sizes.
- an input does not hold a field (a wrong byte count, or a header larger than `k_MaxSampleCount`).

The grid is a v0 stand-in. A real field kind gets its domain (the lat-lon grid, a tile) from its input or its params
in phase 4, and the GPU kinds make `GpuImage` artifacts.

## GPU kinds (phase 3)

A GPU kind records a compute dispatch into a Loom graph. The `cc` core stays foundation-only: the GPU half is its own
target, `content_compiler_gpu` (`gpu/`), which links `content_compiler`, `loom_vulkan` and `rhi_resources`, the way
Loom splits `loom` and `loom_vulkan`.

**State (2026-11-28):** the core seam, the `gpu/` target, the shaders
(`assets/shaders/compute/ContentCompiler/ContentFields.slang`) and `ContentGpuTest` are built and tested, on clang-cl
Debug. A re-supply of a cached image works through `ResourceContext::ReferenceResource`.

### One Loom graph per authored graph shape

The author chose this granularity on 2026-11-27. A `GpuProgram` is one Loom graph made from the GPU nodes of one
authored graph:

| Authored | Loom (runtime keys, `FromName`) |
|---|---|
| GPU node `n` | dispatch pass `Cc<p>.Node<n>`, `RunPolicy::OnTrigger` |
| output `o` of node `n` | imported image `Cc<p>.Node<n>Out<o>`, `AnyExtent`; the pass writes it and dispatches over it |
| edge into slot `s` of node `n` | the pass binds the producer's output image to the slot's binding |
| the node's params | `ParamsKey` `Cc<p>.Node<n>Params`, when the kind has shader params |

`p` is the program id. A params edit keeps the shape, so it needs no new graph: the run supplies a new output image,
sets the params and triggers the pass. A structure edit (a node or an edge added or removed) needs a new program:
Compile and Realize again, new shader objects included, so its passes skip `PipelinePending` for a Tick or two. That
costs latency, not a hitch. Loom plans pipeline caches and better threading for Realize; they are not in scope now.

`GpuBatch::AddProgram(graph, registry)` builds and realizes a program. `GpuBatch::Bind(program, graph, ingest)` maps
each recipe of one ingest to its node in the program, and refuses a graph whose shape differs. Call it after each
`Ingest` of that graph, before a root wants its recipes.

### The seam in the core

- `Artifact::Gpu` is a `GpuArtifactId`, an index into the batch's artifact table. The core never reads it.
- `GpuArtifactOwner` is an interface with one call, `ReleaseGpuArtifact`. The artifact table calls it when the last
  holder of a GPU artifact releases it, so the core frees GPU objects without knowing what they are.
- `GpuSeam` holds the batch (a forward-declared `GpuBatch*`, never dereferenced by the core) and the owner. The
  executor overload that takes it passes the owner to its artifact table and the batch to each `Context`.
- `Context::Recipe()` gives a run its recipe id, so a GPU kind finds its node in the program.
- A run that fails or leaves an output unset gives its GPU outputs back to the owner, so a failed run leaks nothing.

### A run records; it does not wait for the GPU

`GpuRun<K>` (the body of each GPU kind's `Run`) does this, with no wait:

1. Find the program and node of the recipe.
2. Check the claims (below). When a row it needs is claimed by work that has not run yet, yield one Tick and try
   again.
3. For each output: create an image through `ResourceContext` (`R32Float`, storage usage, the extent that the kind
   computes from its params and its inputs' extents), and supply its create future to the output's import, in the
   `Discard` usage (it has no contents).
4. Set the params, trigger the pass, and set each output to a `GpuImage` artifact whose entry is `Recorded`.

An artifact's image is destroyed when the core releases it, no recorded pass still reads it (`DestroyIfUnneeded`), and the last
submit of its program has finished (`DestroyFinishedImages`). The executor can free a cached input after its consumer recorded and
before the batch submits that pass. The batch reads its programs' counters itself, for two reasons:

- `ResourceContext` waits for at most `k_MaxConsumerTimelines` (4) registered timelines, and Loom ignores a registration that fails.
  A batch has one timeline for each program, so a fifth program would have no protection.
- `AppendPendingValues` gives `LastSubmit()`, not `PendingValue()`. A program that is not triggered again never signals its pending
  value, and every destroy in the context would wait for it until that program goes.

The run then succeeds, so its dependents start in the same scheduler Tick and record into the same Loom Tick. Loom
orders them by their reads and writes and places every barrier. `GpuBatch::Tick` ticks each program's graph. After a
`Submitted` Tick it reads `LastPlan()`: for each triggered pass that ran, each output entry becomes `Ready`, with the
image from `ImageOf` and the wait `{timeline, value, Submitted}`. A pass that skipped for a reason that passes
(`NotCreated`, `PipelinePending`, `Propagated`) keeps its trigger, and its entries stay `Recorded`. A pass that skipped
for good (`Failed`, `PipelineFailed`) makes its entries `Failed`, with a diagnostic in the batch.

That last case is the cost of recording without a wait: the `cc` run succeeded, and the GPU failed later. The row
stays `Succeeded`; a viewer reads the entry's state through `GpuBatch::FactsOf` and shows the failure. It is rare (an
allocation that fails, a shader that does not compile) and it is a known gap of v0.

### Claims: one artifact per import row per Tick

An import row holds one image at a time, and a triggered pass reads its rows when Loom runs it, maybe Ticks later. So
each row has a holding (the artifact it holds now) and a claim count. A run claims each output row and each input row
it reads, and the claims stay until its pass ran or failed. A run may supply a row only when nobody claims it, and may
read a row only when the row holds its input artifact or nobody claims it. A run that cannot claim yields and tries
again next Tick. A pass that is still triggered is busy: a second recipe at the same node waits for it.

### Supplying a cached artifact again

An input row can hold another artifact than the one the run reads. For example, an edit makes a new result of the
producer, and an undo then brings back the old result from the cache. The run must then supply the cached image to
the row again. `Supply` takes a future, and the create future went to the graph long ago.
`ResourceContext::ReferenceResource(GraphicsResource)` gives a new future for a live resource, so `GpuBatch::Record`
does this in its commit step, for each input row that holds another artifact and has no claims:

- Supply the reference, in the usage `ComputeShaderUAV` (the image is in `General`; see "The v0 conventions").
- Pass the artifact's `Ready` wait (the submit of the pass that wrote it), so that every submit that reads it waits
  for that submit.
- Set the row's holding to the artifact.

Ownership does not move. The batch still destroys the image when the artifact table releases the artifact. A claimed
row is never supplied, so no pass that is still triggered reads a replaced image. The reference future is pending
until the worker resolves it, so the pass can skip `NotCreated` for a Tick; its trigger stays, and it runs on a later
Tick. Every check in `Record` comes before the commit, so a `Blocked` or `Failed` record changes no row.

### The v0 conventions

- **Fields are `R32Float` images, and every GPU field kind binds its images as storage** (`RWTexture2D`, a `ReadOnly`
  bind for inputs). So a field image is always in `General` between submits, and a supplier states
  `ComputeShaderUAV`, the usage of `General`, without asking Loom where it left the image. A sampled read would leave
  it in `ShaderReadOnly`; that needs Loom to report or fix an import's layout after its last use (a later request).
- A GPU node's inputs come from GPU nodes of the same program. `AddProgram` refuses a CPU node that feeds a GPU node.
- The kind's shader params are a plain C++ struct that the kind writes out, with the layout of the Slang uniforms.
  Loom checks the size and the alignment at `Set` (LM704).
- The app cooks the kinds' Slang module (`CC_GPU_FIELD_SHADER_MODULE`) into its own bundle, as with GpuPyramid.

### Tick order and teardown

Each frame: `scheduler.Tick()` (the runs record), `batch.Tick(dt)` (the Loom submits), then `ResourceContext::Tick`
with each program's timeline. Teardown: `Shutdown` and tick until `Idle`, destroy the roots, then the executor (its
artifact table releases every GPU artifact to the batch, which destroys each image behind the graphs' registered
timelines), then the batch (each graph waits for its last submit).

## Tests

`test_quality_use.cpp` (2 tests) and `test_source_files.cpp` (7) cover `QualityUse` and source files. The transient
budget has 4 tests in `test_executor.cpp`. Planted faults were caught: the newest result freed first, a committed result
freed, quality always in the key, and a second path with equal contents left open for writers.

`content_compiler_tests` covers the proofs of the T3 brief. The test kinds are in `test_kinds.hpp`. Their `Run`
functions exist only so that the kinds register.

`test_graph_json.cpp` (11 tests) and `test_field_kinds.cpp` (14 tests) cover the graph file reader, the field kinds and
the chain from a file to a result. Each test was seen to fail with a planted fault. Three tests carry the point of the
chain:

- **A file reads, ingests and runs to a field** (`RunsStarted` is 3).
- **An edit runs only the nodes that changed.** A second read with a new `Scale` keeps the `RecipeId` of the node
  upstream of the edit, and `RunsStarted` grows by 2, not 3. The planted fault starts a `Succeeded` row again in
  `addWant`.
- **A rename changes no recipe and runs nothing.** This one has no planted fault: the name never reaches
  `AuthoredNode`.

The test kinds `fieldtest.Ramp` (sample `i` is `i`) and `fieldtest.Bytes` (bytes that are not a field) live in
`test_field_kinds.cpp`.

`test_gpu_seam.cpp` (5 tests) covers the GPU seam of the core with no GPU: a recording `GpuArtifactOwner` and a
stand-in batch address. The last release of a GPU artifact reaches the owner once, a CPU artifact never does, a run
sees its recipe and the batch, and a run that fails or leaves an output unset gives its GPU outputs back at once.
Each test was seen to fail with a planted fault.

`ContentGpuTest` (integration, headless, synchronization validation on) runs the `gpufield.` kinds through the
executor and a `GpuBatch`, and compares every sample with the `field.` kinds on the same file:

1. The first run: a chain of three nodes, three runs.
2. An edit of `Scale`: the node upstream keeps its recipe, the edited node gets a new one, two nodes run again.
3. An undo: every recipe is cached, nothing runs, and the root shows the first result again.
4. Two edits in one frame: the second run finds its node busy, yields, and records on the next Tick.
5. A structure change: `Bind` refuses it, a new program runs it, and an `Add` of 4 x 4 and 2 x 2 fails with both sizes.
6. A re-supply: a cached producer whose row holds a newer image. Only the consumer runs, and it reads the cached
   image (12.5 in every sample).
7. A transient budget of 0: images are freed as soon as nobody wants them. One step frees a Ready image between the
   record and the submit of its reader.
8. A busy GPU: the queue waits for the CPU while an image that the waiting pass reads is freed. Then, with the programs still
   alive, `RetirementsPending` must reach 0. Planted faults, each caught: no hold (`VUID-vkDestroyImage-image-01000`), no claim
   check in `DestroyIfUnneeded` (`VUID-vkCmdDispatch-None-08114`), and the code before 2026-12-26, which kept 38 freed images forever.

## Executor (T4)

The types, the artifact table, `Root`, the run coroutine, and the four parts that decide correctness (`want`,
`unwant`, `cancel`, `complete`) are written. "How want walks" below traces `want`.

Three helpers are shared by the four parts:

- `drainUnwants` takes a list of rows, takes 1 from each row's `Wanted`, and cancels each `Waiting` row that reaches 0.
  A cancel adds the row's inputs to the same list. So a cancel cascade is a loop over a list, not a recursion.
- `releaseInputs` is called once for each row that leaves `Waiting`, `Ready` or `Running`. The row leaves the
  `Dependents` of each input that has not finished, and each input goes on the unwant list.
- `failDependents` starts from a row that is `Failed`. Every row that waits on it fails with `InputFailed` and the same
  `Origin`, and releases its inputs.

**Counts are per edge.** A row that reads two outputs of one input is in that input's `Dependents` twice, and counts 2
in its `Wanted` and in its own `Unresolved`. Every part counts the same way, so the numbers always match.

**Unwants wait until a walk ends.** `complete` and `want` collect their unwants in a list and drain it at the end.
During `want`, an early unwant could cancel a row that is still on the walk's stack, before that row has wanted its
own inputs. Its cancel would then release inputs that it never wanted.

**A status that is not `Succeeded` is a failure**, `Invalid` included. A `Succeeded` run with an output that is unset,
or that has another kind than the output declares, fails with `MissingOutput`. The diagnostics of each failure go into
the failure memo under a new `FailureId`, and every row that fails because of it shares that id.

**One row per recipe.** `rows[recipeId]` grows beside the recipe table. The row is the in-flight entry, the memory
cache and the failure memo, so no second table can disagree with it.

**Two counters.**

- `Unresolved`: the inputs that have not succeeded yet. This is the in-degree counter of Kahn's algorithm. At 0 the
  row is spawned. A `Spawn` during a `Tick` starts in that `Tick`, so a chain of nodes runs in one `Tick`.
- `Wanted`: the reasons to keep the row. Each root that targets it counts 1, and each dependent that is Waiting,
  Ready or Running counts 1.

| Event | Effect |
|---|---|
| `Wanted` 0 to 1 on an `Idle` row | It becomes `Waiting`. If the store on disk has its result, it is `Succeeded` at once. Else it wants each input in turn. |
| `Unresolved` reaches 0 on a wanted row | `Ready`: its run is spawned. |
| `Wanted` reaches 0 on a `Waiting` row | Cancelled: back to `Idle`, and it releases each input in turn. No frame exists yet. |
| `Wanted` reaches 0 on a `Ready` row | Its run cancels it when it starts. This avoids a second spawn if it is wanted again first. |
| The run starts | `Running`. From here only the run itself can end early (see "Stop and progress"). |
| `Wanted` reaches 0 on a `Running` row | If its kind is `StopsEarly`, the run is asked to stop. Else nothing: it finishes, and its result is cached, because it is correct. |
| The run returns `Stopped` | Nothing is stored. `Idle` if nobody wants the row, and it releases its inputs. If something wants it again, it starts again. |
| The run finishes | `Succeeded` or `Failed`. Each dependent is told; a failure fails the dependents with `InputFailed`. Then the row releases its inputs. |

Two old rules come free from `Wanted`. A running node pins its inputs, because it still counts in their `Wanted`. A
shared node is not cancelled by one requester, because the other requester still counts.

### How want walks

`want(recipe, transience)` adds one reason to keep a row. When that is the row's first reason, the row starts, and it
wants its own inputs, which may start them in turn. So one call can start a whole subgraph. It has three steps.

1. **`addWant`** on the target: `Wanted` plus 1, and the stronger transience kept. If `Wanted` went 0 to 1 on an `Idle`
   row, the row becomes `Waiting` at once and goes on the `starting` list.
2. **The loop.** Pop a row from `starting` and call **`startRow`** on it, until the list is empty:
   - If the store on disk has its result, the row is `Succeeded` now, its dependents are told, and it wants none of its inputs.
   - If any input is `Failed`, the row fails now with `InputFailed` and that input's `Origin`. It wants none of its
     inputs. `failDependents` fails every row that already waits on it.
   - Else, for each input edge: if the input has not succeeded, the row joins the input's `Dependents` and its own
     `Unresolved` goes up by 1. Then `addWant` on the input, which may put the input on `starting`.
   - If `Unresolved` is 0 (every input had succeeded already), the row is spawned: `Ready`.
3. **After the loop:** drain the unwants that the failures collected, then tell the roots about each row that failed.

Every walk list (`starting`, the unwants, the finished rows, `failDependents`' pending rows) is a `RecipeList`, a
`foundation::SmallVector<RecipeId, 16>`: 16 ids fill the 64 bytes that SmallVector copies inline, so a short walk makes
no heap allocation. `NodeRow::Dependents` stays a `std::vector`, because an inline buffer there grows every row (about
80 bytes now, 136 with 16 inline ids), and the right size waits for a count of dependents on a real graph.

The `starting` list is the explicit stack of an iterative depth-first walk. A recursive walk would use one machine
stack frame per row, and a chain of 10,000 rows would overflow it in Debug.

**The diamond.** `A` feeds `B` and `C`; `B` and `C` feed `D`. Nothing is cached. A root calls `want(D)`.

| Step | What runs | `starting` after | A | B | C | D |
|---|---|---|---|---|---|---|
| 1 | `addWant(D)`: 0 to 1, `Idle`, so `Waiting` | D | | | | W1 Waiting |
| 2 | pop D. B not done: D joins B's dependents, D.U 1, `addWant(B)` starts B. Same for C. D.U is 2, not 0 | B, C | | W1 Waiting | W1 Waiting | U2 |
| 3 | pop C. A not done: C joins A's dependents, C.U 1, `addWant(A)` starts A | B, A | W1 Waiting | | U1 | |
| 4 | pop A. No inputs, so A.U is 0: spawned | B | Ready | | | |
| 5 | pop B. A is `Ready`, not done: B joins A's dependents, B.U 1, `addWant(A)`: W 2, A is not `Idle`, so nothing more | (empty) | W2 | U1 | | |

`A` is on `starting` once, because only the 0-to-1 want of an `Idle` row pushes it. That is single-flight without an
in-flight table. Then `A` runs, and `complete` takes the rest: `B` and `C` reach `U0` and spawn in the same `Tick`,
then `D`.

**Why a row is `Waiting` before it is popped.** Suppose `P` reads `S` and `R`, in that slot order. `startRow(P)` pushes
`S`, then `R`, so `R` is popped first. `R` fails at once (its input failed long ago). `failDependents` fails `P`, and `releaseInputs(P)`
must take `P` out of `S`'s dependents. It looks only in inputs that are `Waiting`, `Ready` or `Running`. `S` has not
been popped yet, so if it were still `Idle`, `P` would stay in its dependents: a stale entry that `complete` would later
trip on.

**Why the unwants wait until the loop ends.** In the same case, `P`'s failure also unwants `S`. `S`'s count goes back to
0. If that unwant ran now, `S` would be cancelled while it is still on `starting`, before it had wanted its own inputs,
and its cancel would release inputs it never wanted: their counts would go below 0. After the loop, `S` has wanted its
inputs, so the cancel undoes exactly what the start did. `S` started for nothing, which costs a little work and no
correctness.

**Counts are per edge.** A row that reads outputs `A` and `B` of one `Pair` row is in the pair's dependents twice, and
counts 2 in the pair's `Wanted` and in its own `Unresolved`. `complete` takes 1 per dependents entry, and
`releaseInputs` releases once per edge, so every count returns to where it was.

**Transience.** Each row whose `Wanted` this call raises keeps the stronger of its old transience and the request's.
Rows below a row that had already started are not reached, so they keep theirs. The transient budget reads it.

**Blocking work.** A run blocks every other run, so a kind that computes for long gives that part to a worker thread:

```cpp
const Artifact& source = inputs.Get(0);
context.SetOutput(0, co_await context.Workers()->Run([&source] { return Compute(source.ReadBytes()); }));
```

The app makes the threads (`foundation::WorkerThreads`, its README has the rules) and calls `executor.UseWorkers(workers)`. Without
that call `Workers()` is null. The work may read the params and an `Artifact&` that the run got before, because both stay
until `Run` returns. It may call `Context::StopRequested` and `Context::SetProgress`. It must not make any other call of `Inputs` or `Context`:
the artifact table changes on the executor's thread at the same time. Teardown: the executor first, then the workers, then the scheduler.

### Stop and progress

A run that takes minutes must be able to end when nobody wants its result any more. A kind asks for this:

```cpp
static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };

// in Run, between steps, or in the work on a worker thread
context.SetProgress(static_cast<float>(step) / static_cast<float>(stepCount));

if (context.StopRequested())
{
    co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
}
```

- **Nothing is killed.** The executor asks, and the run answers when it looks. How often it looks decides how fast it stops. A kind that states nothing is
  `RunsToEnd` and is never asked.
- **Once a run has seen the request, it stays.** The state is one atomic: not requested, requested, seen. A new want takes the request back only while the run has
  not seen it, and then no work is lost. If the request could go away after that, a worker could return half a result because of it, and the run would look
  again, see no request, and store the half result as good.
- **A row that is wanted again after its run has seen the request runs from the start**, when the old run has ended. The rows that wait on it stay on its list, and
  its inputs never left.
- A run that saw the request may still finish and return `Succeeded`. Its result must be whole, and it is cached.
- `Stopped` with no request seen is a failure. Return `Stopped` and not `Failed` when the stop is the cause, for example a child process that the run ended: a
  failure is remembered, and the recipe does not run again.
- `RootView::State` and `RootView::Progress` show the target itself. `Root::CountUnfinished` counts the rows that still have to finish, the target included.

**The transient budget.** A `Succeeded` transient row with `Wanted` 0 goes on the unused list, which links the rows
themselves, oldest first. When the list holds more than the budget (`SetTransientBudget`, 256 MiB by default), the oldest
rows are freed: their outputs are released and the row is `Idle`, so the recipe runs again when it is wanted. A want
takes a row off the list.

- `Committed` rows are never freed. Commit a graph once before you scrub it, so that its slow inputs stay.
- The budget counts `Bytes` and `GpuByteSize`. Mapped source files count 0, because the system can drop their pages.
- A failure memo is never freed. It is small.

**What a kind writes.** `Run(const Params&, Inputs, Context&)` returns `foundation::Task<KindResult>`. It sets each
output with `context.SetOutput(index, artifact)` and reports diagnostics with `context.Report`. `KindResult` holds
only a status, so it is trivially copyable. A failure's diagnostics stay in the executor under a `FailureId`.

**Teardown.** Destroy every `Root` first. Then call `Shutdown()`, tick the scheduler until `Idle()`, and destroy the
executor, and after it the store. The destructor asserts `Idle()`, then releases each row's outputs. The artifact table's destructor runs
after that and asserts that no artifact is left: a hold that remains is a leak in a row or a root. Both asserts are
Debug only.

## Executor tests

`test_artifact_store.cpp` (19 tests) covers the store alone and through an executor, with a new session over the same folder as a restart. Twenty-two planted faults
were caught. The same tests pass with the stream backend of `WriteWholeFile`.

`test_stop_and_progress.cpp` (13 tests) and one test in `test_worker_kinds.cpp` cover stop and progress. Thirteen planted faults were caught, one of them as a
hang: without the check for a request, a kind that invents `Stopped` starts again without end.

`test_executor.cpp` (16 tests) and `test_artifact_table.cpp` (4) run the executor on the CPU, with the kinds in
`test_executor_kinds.*` (`exec.Number`, `Sum`, `Offset`, `Pair`, `Fail`, `Forget`, `Slow`). Each kind counts its runs
and logs its identifying number, so a test sees how often and in which order the executor ran it. `Slow` yields once,
so it stays `Running` across a `Tick`. Every test was proven able to fail with a planted fault (brief T4b).

Two proofs are weaker than the rest. "A retarget keeps the rows that the old and the new target share" sees a cancel
and restart only through the order of the runs, so it depends on the scheduler starting spawned roots first in, first
out. The generation bumps in `Add` and in `Release` cover each other: a test fails only when both are gone.

"A failure that fans out past the inline list size" fails a `Fail` node with 24 consumers, each with a consumer of
its own, so the lists of `failDependents` and `drainUnwants` grow past 16 and move to the heap.

`test_main.cpp` sends a Debug `assert` to stderr and exits (code 3) with no dialog, so an unattended run cannot block.