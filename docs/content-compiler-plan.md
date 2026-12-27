# Content compiler: plan and long-term conclusions

Started 2026-10-23 (tenth session). Inputs: `docs/our-machinery/SYNTHESIS.md` (the recipe and executor review), the
noise plan (`C:\SoftwareDev\CUDA_Noise\noise-audit-and-slang-plan.md`, sections 7.1 to 7.4), and a second opinion
from an agent of another model family (`docs/other-agent-convo.md`). Opus's review of that second opinion is below.
Nothing here is code yet. The open forks (CC1 to CC7) wait for the author.

## What it is

Four layers:
- **Recipes:** content as data. A recipe stores its kind, the kind's version, its parameters, and the keys of its
  inputs. The recipes form a Merkle DAG.
- **The executor:** C++20 coroutines. It walks the DAG from each requested output.
- **The cache:** content-addressed and never authoritative. A verify mode regenerates a sample and compares it.
- **The store** (Truth-style, name open): it holds what a person authored, never what was derived from it.

The first consumer is the noise graph in mode A (one kernel per node, at preview resolution). Lodestone is the same
machine for one domain.

## Rules to keep (agreed by both reviews)

1. **The graph is never the runtime data structure.** The store holds the authored graph. The recipe layer hashes it.
   Coarse nodes compile to a schedule; fine subgraphs (noise math) compile to a flat program: a fused Slang kernel,
   or later a CPU tile program. Lodestone already works this way (source in, manifest out).
2. **Two hashes per node: the recipe key and the artifact hash.** The recipe key = hash(kind, kind version, canonical
   parameters, input keys). The artifact hash = hash of the output. A node whose inputs changed, but whose inputs'
   artifact hashes did not, does not run again ("early cutoff", Salsa's red-green algorithm). Limits:
   - A source file's key is already the hash of its bytes, so a saved-but-unchanged file cuts off with no extra work.
   - Hashing a GPU output needs a readback or a GPU hash pass. For GPU artifacts, use recipe keys only until a profile
     shows that early cutoff would pay for the hash.
3. **Canonical parameter encoding.** Hash field by field through the `constexpr` type descriptor, never with a
   `memcpy` of a struct (padding bytes). Sort unordered sets. The kind version is in the key, so a change to a kind's
   code invalidates only that kind's results. **Corrected 2026-10-24 (T2 design):** floats are encoded by their exact
   bits, and NaN is rejected at ingestion. The earlier "normalize `-0.0` to `+0.0`" was wrong, because `1/x` and
   `sign(x)` separate the two values, so the normalization could give a wrong cache hit. See "T2 design" for the rule
   behind it.
4. **Single-flight:** one row per recipe. A second consumer of the same key joins the row: it adds to the row's
   counters and waits for the row to finish (changed 2026-11-07 from "a shared task"; see "T4 design: rows and
   counters"). This also fixes the old noise code's aliasing fault (H3: a node with two consumers was overwritten).
5. **Errors are results.** A node returns `expected<Artifact, ContentError>` with diagnostic records (node id,
   severity, file, value). A failure is remembered per key in memory, so a broken node is not retried until its
   inputs change. The viewer shows the **last known good** artifact with a stale mark, or the error texture when
   none exists. A fallback never enters the cache under a real key.
6. **Determinism for verify mode:**
   - no iteration over hash maps with pointer or unordered order inside a kind;
   - no contraction differences between builds: check that `/fp:precise` (MSVC) and `-ffp-contract=off` (clang-cl)
     give the same results, and pin the flags on the content compiler's sources;
   - fixed reduction order in parallel kinds;
   - each random seed comes from the recipe key, never from global state.
   GPU artifacts cannot be byte-exact across drivers. Each kind declares its verify comparison: exact, or a tolerance
   (as the ColorPipe and OceanFft tests do).
7. **Quality is part of the request.** *(Dropped 2026-12-27: resolution belongs in the params. Module `HISTORY.md`, CC-INGEST-02.)* Preview resolution and final resolution are different requests with different
   keys. Mode A runs at preview resolution, and mode B (fused) at final resolution.
8. **Several roots.** The viewport output and each pinned or inspected node are roots. A new request cancels the
   stale walk of the root that it replaces (`stop_token`).
9. **Scrubbing does not fill the cache.** Requests marked transient keep results in a bounded memory tier and never
   write to disk. The value that the edit commits is cached normally.
10. **Cycles are refused at ingestion.** A Merkle key cannot exist for a cycle, because a key needs its input keys
    first. The store-to-recipe step sorts the graph topologically and rejects a cycle with the node ids. The executor
    needs no cycle check while dependencies are static (see CC8).
12. **Live editing goes through the pipeline too.** A slider edit becomes a new recipe and a transient request (rules 7
    and 9). It never writes a runtime struct directly. A shortcut that does brings back the 1:1 mapping between
    editor and runtime that froze Slipspace's VFX code. The authored shape and the runtime shape meet only in
    versioned transforms, so the runtime format can change by rebuilding the transforms, with the old path running
    beside the new one.
11. **Keys are interned.** The executor walks 32-bit recipe ids, and the 128-bit key is the identity. Lodestone's
    `ContentInterner` is the pattern (a hash never decides equality: the bytes do).

## Existing pieces: `modules/TaskGraph` (shelved, out of the build)

`TaskGraph` has `Task.hpp`, `CoroutineAllocator`, `IScheduler.hpp`, and `UnifiedTimelineSemaphore.hpp`, unchanged
since `964d8d1f` (2025-08-26). The author's sketch: one timeline value that CPU and GPU work can both signal and wait
on, without a lock. Review (2026-10-23):
- **The idea is right, and the content compiler needs it.** A task waits for "timeline T reached value N", and does not
  care whether a CPU task or a GPU submit reaches it.
- **A Vulkan timeline semaphore already covers three of the four `SemaphoreType` values.** The host can signal it
  (`vkSignalSemaphore`) and wait on it (`vkWaitSemaphores`), and a queue can do both. `GPUToCPU` and `CPUToGPU` are the
  same object used from different sides. The direction matters for the signaler, not for the waiter.
- **For CPU-only timelines, use `std::atomic<uint64_t>` with `wait` and `notify_all`**, not `std::counting_semaphore`.
  `acquire` consumes counts, so two waiters for the same value each take a count, and one of them wakes late or never.
  A timeline is a monotonic value. Every waiter compares against it and consumes nothing.
- **A signal must not move the value back.** `exchange` lets `signal(5)` then `signal(3)` lower the value. Use a
  compare-exchange loop that keeps the maximum.
- **The executor needs the suspending form.** `co_await timeline.Reached(value)` suspends the coroutine, not the thread.
  A CPU signal resumes its waiters (or posts them to the reactor). A Vulkan timeline is checked once per reactor tick
  with `vkGetSemaphoreCounterValue` (CC3). The blocking `wait` stays for threads that may stall.
- It never compiled (`getValue` uses `SemaphoreType::GPU_Vulkan`, which the enum does not declare).
- `RhiResources` already returns timeline semaphore values (`k_TransferCompleteSemaphoreValue`), so a transfer is
  already a timeline value that a GPU kind can await.

## The timeline on WebGPU and WASM (2026-10-23)

Read from VeloxRhi (`include/async/Future.hpp`, `src/async/Scheduler.cpp`, `src/async/AsyncTasks.cpp`): an awaitable
starts a WebGPU request with a callback, the callback sets a ready bit (`MarkReady`, a compare-exchange on a tagged
slot), and `Scheduler::Tick` resumes the ready frames on the owner thread. An abandoned frame is destroyed, not
resumed.

**The rule that unifies the backends: a timeline is a monotonic counter in CPU memory, plus a list of parked
waiters. Backends differ only in what advances the counter.**
- **Vulkan:** the reactor tick reads `vkGetSemaphoreCounterValue` and advances the counter. GPU-to-GPU waits still use
  the `VkSemaphore` in the submit.
- **WebGPU** has no timeline semaphore and one in-order queue. Submit N, then `queue.OnSubmittedWorkDone`, and its
  callback advances the counter to N. GPU-to-GPU order is implicit in the queue. CPU-to-GPU has no host-signaled wait,
  so the coroutine that submits awaits the CPU timeline first. Every wait on WebGPU is a CPU-side wait.
- **CPU:** the signaling task advances the counter.

Consequences:
- **A signal only advances the counter and marks waiters ready. It never resumes a frame.** The owner's tick resumes
  it. A waiter on the GPU-owner thread must resume there. This is Velox's `MarkReady` and `Tick`.
- **The suspending awaitable is the main API.** On the browser's main thread, `Atomics.wait` (and so
  `std::atomic::wait`) is not allowed. A blocking wait exists only for worker threads.
- **One code path for atomics.** Velox selects plain stores under `__EMSCRIPTEN__`. With pthreads those must be
  atomic, and without shared memory Emscripten lowers atomics to plain operations anyway. Delete the `#ifdef`.
- **Two kinds of task.** Velox's `Future` starts eagerly (`suspend_never`), because it wraps an operation that is
  already started. A recipe task starts lazily (`suspend_always`), so the executor decides when it runs, and an
  unneeded or cancelled node never starts.
- WebGPU callbacks run only when the owner thread returns to its event loop (browser) or calls `ProcessEvents`
  (Dawn native). The owner yields every frame, which the coroutine design already does.

## Threads on the web (2026-10-23)

- WASM threads need `SharedArrayBuffer`, which needs a cross-origin isolated page: `Cross-Origin-Opener-Policy:
  same-origin` and `Cross-Origin-Embedder-Policy: require-corp`. GitHub Pages cannot set headers. It does not need
  paid hosting:
  - Cloudflare Pages and Netlify (free tiers) set headers from a `_headers` file;
  - on GitHub Pages, a service worker (`coi-serviceworker`) adds the headers, at the cost of one reload on the first
    visit.
  With `require-corp`, serve every asset from the same origin.
- **One thread owns the WebGPU device.** WebGPU objects belong to the JS context that created them, and they do not
  move between workers. (Confirm with a spike.) Other threads do CPU work and send messages to the owner. This is
  CC3's single reactor, and it is the hard rule on the web.
- Run the engine in a worker with an `OffscreenCanvas` (Emscripten `PROXY_TO_PTHREAD`), so the page's main thread
  only forwards input. The engine thread still yields to its event loop every frame.
- Emscripten pthreads come from a pool of workers (`PTHREAD_POOL_SIZE`). A mutex on the browser's main thread
  busy-waits. That is one more reason that reactors never block.
- Memory growth with pthreads is slower to access from JS. Reserve a fixed maximum, as the frugal-memory rule says.

## `foundation/async` (proposed 2026-10-24)

The author proposed an `async` area in foundation for the coroutine core. Agreed. The layout keeps templates to one
place:
- `Promise.hpp`: `BasePromise` (the scheduler pointer and the continuation) and `FinalAwaiter`. It forward-declares
  `Scheduler`.
- `Task.hpp`: `Task<T>`, which starts lazily. It is the one template, together with the promise's `await_transform`.
  `await_transform` gives each awaiter its scheduler before it suspends, so the call site is `co_await x.Until(n)`.
- `Scheduler.hpp`: the parked list and `Tick`. It stores only `std::coroutine_handle<>`.
- `Timeline.hpp`: `Timeline` and `TimelineAwaiter`. These are plain structs, with their bodies in source files.
  `await_suspend` takes `std::coroutine_handle<>`.
- Backend awaitables (WebGPU, Vulkan) live in their RHI modules. `async` includes no graphics header.

From VeloxRhi:
- **Take:** the ownership model of `Future` (the handle owner, and the abandon handoff), `FinalAwaiter` with
  symmetric transfer, and the tick that resumes or destroys a frame.
- **Not yet:** the tagged slot (needed only for callbacks from outside APIs, so it comes with a WebGPU backend),
  `SlotMap`, and `CoroutinePool`. Frames use `operator new` (mimalloc) with counters, and a pool comes only when a
  profile asks for it.
- **Leave out:** the WebGPU awaitables, `MapSession`, and the CRTP base. The CRTP base existed only because each
  awaitable carried its own scheduler pointer. With `await_transform`, the common code is one non-template function.

## Async debugging and visualization (proposed 2026-10-24)

Rules: the owner thread writes every record (no atomics in the trace). Runtime code stores pointers and ids. Names,
graphs and files are made later, in an export step. The cost is compiled in for Debug and RelWithDebInfo, as with
`GpuTimers`.

- **Phase 1 (with `Task` and `Scheduler`):**
  - **The async backtrace.** `BindOwner(owner, awaiting_promise)` also stores the parent promise, so each frame can
    walk the chain of awaiting promises. The physical stack shows only `Tick` and `resume`. The async backtrace shows
    root, parent, child. Prior art: folly's async stack traces.
  - **Frame accounting.** `promise_type::operator new(size)` counts frames and bytes (live, peak, total), and records
    the size for each coroutine function. This is Velox's allocator insight, made into a table.
  - **`Scheduler::DumpState()`:** one text line for each parked frame (function, timeline, target, current value,
    ticks parked). It is readable by people and agents.
  - **Checks:** a leak report of live frames at shutdown, an assert when a frame resumes off the owner thread, an
    assert when a parked frame is destroyed, and an assert on a resume after done.
- **Phase 2:** a trace ring for each scheduler (created, started, suspended on X, resumed, completed, destroyed,
  observed signal), exported as Chrome trace JSON for Perfetto, with flow arrows for continuation and wake-up.
  Golden-trace tests compare the event sequence as text.
- **Phase 3:** a Graphviz DOT snapshot of the await graph (tasks to children to timelines) when a stall is detected,
  an ImGui panel, and a `.natvis` for `Task` and the parked list.
- **Function names with no annotations.** MSVC, Clang and GCC all store the resume function pointer as the first word
  of a frame. Record it, and symbolize it in the export (DbgHelp `SymFromAddr` on Windows, the names section on WASM,
  with a fallback to addresses). This depends on an implementation detail, so it is debug-only, and a test proves it:
  symbolize a known coroutine and check its name.

## T2 design: keys and descriptors (draft, 2026-10-24)

**The rule behind every encoding choice: a harmless edit that changes a key costs a cache miss, and a meaningful edit
that keeps a key gives wrong content.** So when a choice is in doubt, choose the encoding that misses.

What a recipe key hashes, in order:
1. a domain tag and the encoding version (`"dd.recipe"`, 1), so a recipe key never equals a blob key of the same bytes;
2. the kind's name (the string, not a hash) and the kind's version;
3. the parameters, walked through their descriptor: the type name, then for each field its name, a type tag, and its
   value;
4. the inputs in slot order, each as its slot name and its key.

Encoding rules:
- Integers and bools are fixed width and little-endian, with a type tag.
- Floats use their exact bits. `-0.0` and `+0.0` differ. NaN is refused at ingestion, with a diagnostic.
- Enums are encoded by case name, not by value. When a case is inserted, the values of the later cases shift, so a
  value encoding would let the new case hit the cache entries of the old one (the same fault as Lodestone's
  `EnumAxisTest`).
- Field names are in the encoding. Two `float` fields that swap places in the struct then change the key.
- Strings and arrays carry a length prefix. Optionals carry a presence byte. Variants carry the alternative's name.
- **A file is never a parameter.** A source file is an input, keyed by the hash of its bytes. A path in the
  parameters would let an edit to the file keep the key.

Types:
- `Key<Tag>`: 128 bits (two `uint64_t`), equality, ordering, a hash for maps, and 32-character hex text. The tags are
  `RecipeTag`, `BlobTag` and `ArtifactTag`, because a mix-up between them fails in silence.
- `Describe<T>`: a `constexpr` name and a tuple of `Field{ "Name", &T::Member }`. Enums describe their case names.
  C++26 reflection replaces the hand-written descriptors later, and nothing downstream changes.
- `CanonicalSink`: a small interface with `BeginStruct`, `Field`, `WriteInt`, `WriteFloat`, `WriteString` and the
  others, implemented in source files. `HashSink` feeds XXH3-128 (streaming, so no buffer, and `xxhash.h` stays in a
  source file). `TextSink` writes the same walk as text, so that "why did my key change" is a diff of two texts.
- The only template is the walk over a descriptor's fields.

Proof:
- known-answer keys for fixed parameters, run on both compilers, so an encoding change fails the test and forces a
  version bump;
- a field swap changes the key;
- an enum case inserted before another does not change the other's key;
- `-0.0` and `+0.0` give different keys;
- two struct types with the same fields give different keys;
- `TextSink` output for a known struct matches a fixed text.

**Frozen 2026-11-01.** The author approved D1 to D8:
- D1: enums by case name.
- D2: floats by exact bits; NaN refused at ingestion.
- D3: field names in the encoding.
- D4: descriptors written by hand (`Describe<T>`). No reflection library. C++26 reflection replaces the bodies when
  MSVC and Clang ship it.
- D5: all of it in foundation: `reflect/` (descriptors) and `content/` (keys, sinks).
- D6: `Key<Tag>` with `RecipeTag`, `BlobTag`, `ArtifactTag`.
- D7: a file is never a parameter.
- D8: Loom's params walk uses `Describe<T>`, not a `LOOM_PARAMS_FIELDS` macro. Loom computes field offsets once per
  type at runtime from the member pointers.

Also agreed:
- A field may carry metadata (range, units, tooltip). The key walk ignores it, so a new slider range never
  invalidates content.
- Generators emit `Describe<T>` in the same form as hand-written ones, so both kinds coexist. Two sources, later:
  a Python script for our authored types when the typing hurts, and Lodestone's planned uniform-struct header
  generator, which can emit the descriptor beside each struct from its own reflection data (a request row when it
  starts; better than a second pass that parses generated C++).
- Reflection describes authored types only. Runtime structs need none, except Loom params blocks.

## Composition: archetypes from primitives (the author's direction, 2026-11-06; not designed, not in v0)

A user builds an archetype from a collection of primitives (`Transform`, `Texture`, `ValueTransform`, `PhysicsBody`).
The user never needs to know that an ECS exists. C++ types then grow with the primitives, not with their combinations.
A new C++ type is still necessary sometimes.

Opus's proposed rules, for review:

- **Composition ends at ingestion.** Ingestion flattens an archetype into recipes, and the executor never sees an
  archetype. A noise subgraph uses the same mechanism: it is a macro that expands at ingestion.
- **It composes data, not computation.** A new primitive needs a `Describe` and a transform. New computation still needs
  a kind in C++.
- **Primitives are authored types, not runtime components (vocabulary agreed by the author, 2026-11-06).** The word marks
  the layer: "primitive" is authored, "component" is runtime. A 1:1 mapping from a primitive to a runtime ECS component
  brings back the Slipspace fault. The transforms choose the runtime layout.
- **Not Turing complete, on purpose.** The author's goal is small operations that compose, like a language. Rule 10
  (no cycles) is what makes it total: every walk ends, and every recipe has a key. A repeat is a macro with a count, which
  expands at ingestion, and the count is in the key. Do not add recursion or unbounded loops to the authored graph.
- **Keys:** one recipe for each primitive, so an edit to a `Texture` does not rebuild a `PhysicsBody`. A key comes from
  flattened values, so two archetypes that flatten to the same values share a result.

Source: Tobias Persson, "The Anti-Feature Dream" (Our Machinery blog, 2018-12-05). Local copy:
`C:\SoftwareDev\DocParse\output_raw\machinery_posts\the-anti-feature-dream.md`. What it adds, and where we differ:

- **Its final note is the primitive and component split, in its first form.** It keeps a "mesh" in the editor interface,
  and it does not define a mesh as a core concept on the engine side. The word "primitive" and the rule against a 1:1
  mapping are ours.
- **Its blocks cross layers:** assets, a visual script that issues draws and dispatches, and engine systems. Our blocks
  are per layer: primitives, kinds, components. Most of its examples are tools, so paint logic and tool UI are in its
  scope. They are not in the content compiler's scope. A brush stroke is an authored change to the store.
- **It keeps engine systems.** `EntityGroupAuxiliaryBuffer` must be an engine system, because it needs notification of
  transform changes. This matches "a new C++ type is still necessary sometimes".
- **Its compute steps are kinds.** It describes the bucket sort for culling volumes as a data transform: one shader, a
  buffer in, a buffer out.
- **Its graph compiles to render graph modules, and it declares GPU resources as nodes.** That needs resources named at
  runtime, which is the same open issue as Q5 (Loom's `consteval` keys).
- **It ships predefined tools, and its author doubts the usability.** So we ship predefined archetypes too. Usability is
  the risk that this plan does not address yet.

Other Our Machinery posts, read 2026-11-06 (same local folder): `creation-graphs.md` and `more-on-creation-graphs.md` and
`the-machinery-asset-pipeline.md` (Persson), `subgraphs-and-function-graphs.md` (Karl Zylinski),
`summer-fun-with-creation-graphs.md` (guest post, Karll Henning). Release notes searched only: `beta-2020-9.md`,
`release-2021-10.md`, `release-2022-2.md`.

- **A technical artist's report (Henning).** Three difficulties: discoverability, organization, and visualization of the
  data at a node. He also wrote some nodes himself, so "no programmer" did not fully hold. This is one person's
  experiments, on the vendor's blog. It is not production evidence.
- **Same idea as our keys:** `validity_hash` is 64 bits, from a node's local settings and its input hashes. Differences:
  each node computes its own hash, and caching is the node author's choice. Persson calls caching one of the hardest parts
  to get right.
- **Same idea as our expansion rule:** Zylinski's `import_flattened` expands subgraphs before the interpreter, and the
  interpreter does not know what a subgraph is. His open problems: recursion overflows the expansion, and compile caching
  must know the input values.
- **Compile and execute were separated late:** a 2020 rewrite split the compile step from the wire data, because GPU
  simulations were wrongly shared between viewports. Rule 1 and recipes keep these apart from the start.
- **Brush strokes moved out of the graph:** 2022 auxiliary data lets strokes change without invalidating the graph.
- **Throttling came late:** a central scheduler (2021) stopped heavy graph work from using all resources.
- **Who sees the graph:** a technical artist rigs prototypes for each object type, and for an artist it runs automatically.
- **Open questions that this reading raised for `cc`:**
  - **Several outputs: decided, in T4 (the author, 2026-11-06).** `RecipeInputRef` gains an output index, and the key
    encoding includes it. The author approved this change to key bytes. A kind declares its outputs, like `Slots`, with an
    `ArtifactKind` for each, and ingestion checks each edge against them. T4 chooses the shape of `Result`, and it stays
    small and trivially copyable.
  - **Cache policy for each kind.** Every result is cached in the draft. A cheap kind may not be worth the GPU memory.
  - **Semantic slot types.** `Slot::Accepts` knows only `ArtifactKind`, so a mask and a normal map are both `GpuImage`.

Traps to settle when this is designed:

0. **A cycle in definitions.** Rule 10 checks recipes, but expansion comes first. Subgraph A that contains B that contains A
   never finishes expanding. Check the definition references before expansion.
1. **Order and repeats.** A set of primitives is sorted for its key (rule 3), but a `ValueTransform` stack has a
   meaningful order. Two `Texture`s need role names (`Albedo`, `Normal`).
2. **Dependencies between primitives.** `PhysicsBody` can require `Transform`. Each primitive declares this, and ingestion
   refuses a bad archetype.
3. **Transforms that read two primitives** (a mesh and a body make a collider). Each declares what it reads. Test each
   transform, not each archetype. Otherwise this repeats the unvalidated `#ifdef` variants of Slipspace.
4. **Authored data outlives code.** A renamed primitive field breaks saved archetypes, so this needs a schema version and
   a migration step. `Describe` has none today.
5. **`ValueTransform` can become an inner language.** Long stacks need fusing by the pipeline, like mode B, and a limit.
6. **Authority on reimport.** Persson refuses edits to an imported link hierarchy, because a reimport then cannot say which
   side is the authority. A primitive that a DCC file feeds needs the same rule: overrides go on instances only.

## Beyond content: one graph compiler, several backends (direction from the author, 2026-11-06; not designed)

The author's plan for a Slipspace FX system was in effect creation graphs for FX. A Niagara stack can be drawn and edited
as a graph, and a placed effect is one instantiation, with its own parameters and state. So the concept is more general
than the content compiler. The content compiler is not the home of FX work. Each system could specialize or reuse the
framework. This corrects Opus's claim that a particle simulation "isn't a recipe".

| Layer | Noise | FX | Shared? |
|---|---|---|---|
| Authored graph, primitives, expansion, validation | yes | yes | yes |
| Compile a definition, with recipes and keys | yes | yes | yes |
| Artifact | texture, fused kernel | kernels, state layout, schedule | same mechanism (`CpuBytes`, `GpuImage`, `GpuBuffer`) |
| Evaluate | memoized, on demand | every frame, for many instances | **no** |
| Instance state | none | yes | **no** |

Concepts to keep, not to build yet:

- **Binding time.** A parameter belongs to one of: compile (in the key), instance (a placement), or frame. If an instance
  parameter enters the key, each placement makes its own recipes. If a value leaves the key and the artifact still depends
  on it, the result is a wrong cache hit. So a move between binding times changes the kind version. v0 has compile only,
  which is correct for v0.
- **A feedback edge has a delay.** A simulation reads last frame's state. Each tick's graph stays a DAG, so rule 10 holds:
  every cycle must cross a delay of one tick, and the delay is state, not a wire.
- **A bake is a recipe.** Seed, frame count and definition make a key, so a simulation baked to a flipbook is cacheable.
- **The per-frame step is not a row.** It has no reuse to memoize, and one program runs over many instances as a batch.

Limit on the build: **the first proof is noise mode B and planet tiles, not an FX system.** Mode B compiles a graph to a
program, and a tile is a per-placement instantiation, so binding time arrives through the noise work. Extract a shared
layer only when a second consumer exists. Design scope can grow freely. Build scope needs a consumer.

## Editor (deferred, noted 2026-11-01)

The author wants to design the editor early, to avoid Slipspace and UE5 pain and keep their wins: the editor sits
over the engine (UE5), and play-in-editor. Its runtime type registry is generated from `Describe<T>`, never a second
registration (own `TypeInfo` chosen 2026-11-05; `entt::meta` can be generated from `Describe<T>` if a later system needs it). It edits the store, never runtime structs (rule 12).
The ocean presets are a good first consumer: a generic ImGui panel and a text serializer that diffs.

## Async core state (2026-10-24)

The author wrote `Promise.hpp`, `Task.hpp` and `Timeline`. Opus wrote `Scheduler`, the `TimelineAwaiter` bodies,
`Task::operator co_await`, and `tests/unit_tests/foundation/async/test_task_scheduler.cpp` (8 tests). Both presets
pass Debug, with 79 of 79 foundation tests. A planted bug (resume only the first ready frame) failed
`EveryFrameWaitingForOneTargetResumes`. Nothing is committed.

Scheduler rules, as built:
- Every call happens on the owner thread (the thread of the first call). This is asserted.
- `Tick` order:
  - resume the frames that were parked before this tick and have reached their target;
  - start the spawned roots;
  - destroy the finished roots.
- A target that is reached during a tick resumes its frame on the next tick. This keeps the order deterministic for
  traces.
- The destructor reports live roots in Debug, then destroys them. That also destroys the frames below them.

**Follow-up done (Sonnet, 2026-10-24; Opus reviewed the diff; uncommitted):**
- `TimelineSource`, plus `Scheduler::AddSource` / `RemoveSource`. Sources are polled first in `Tick`.
- `rhi::GpuTimeline`.
- Frame statistics, as process-wide relaxed counters on `BasePromise::operator new` / `delete`.
- `FrameSymbolizer`. It uses DbgHelp below Release, with the session owned by the Scheduler.
- 6 more scheduler tests and 2 GpuTimeline tests.

Results: foundation 85 of 85 and rhi_system 44 of 44 on both presets, the full suite 16 of 16 on `ninja-msvc` Debug,
and zero validation messages. Each new test failed against a planted bug.

The symbol names of the leaf frame:
- MSVC: `` `anonymous namespace'::LeafAwaitsTimeline$_ResumeCoro$1 ``
- clang-cl: `` `anonymous namespace'::LeafAwaitsTimeline ``

Open items:
- A `GpuTimeline` must be destroyed after its last GPU signal and before the device. Nothing enforces this yet.
- `Poll` asserts on a lost device. The assert opens a dialog in an unattended run, so turn it into an error state
  later.
- The statistics are process-wide, not counted for each scheduler.
- `SymSetOptions` is process-global.

### Next brief for Sonnet (dispatched and done, kept for reference)

1. **Poll sources:** a `TimelineSource` interface in foundation, `Scheduler::AddSource` / `RemoveSource`, and `Tick`
   polls each source before it resumes frames. `GpuTimeline` in RhiSystem, over `rhi::TimelineSemaphore`:
   `Mirror`, `Semaphore`, `NextSignalValue`, `Poll`. Test it in `rhi_system_tests` with a real queue submit that
   signals the semaphore, and a coroutine that resumes after it.
2. **Frame accounting:** a static `operator new` / `operator delete` on `BasePromise` with relaxed atomic counters
   (live frames, live bytes, peak bytes, total frames), and a `FrameStatistics()` snapshot. Test: a known chain
   changes the counters by exact amounts.
3. **Frame names:** `DescribeFrame(const void* frame_address)` reads the resume pointer and symbolizes it with
   DbgHelp in Debug and RelWithDebInfo, or prints the address elsewhere. `DumpState` uses it. Test: the leaf frame's
   name contains `LeafAwaitsTimeline`, on both compilers.
4. **More tests:** a move-only result (`Task<std::unique_ptr<int>>`), a chain of `Task<void>`, and a child spawned
   inside a running root.

## `cc` API draft v0 (2026-11-02, for review)

Module `modules/ContentCompiler`, namespace `cc` (the author's choice, 2026-11-02). Signatures and contracts only.
Nothing here is code yet. Questions Q1 to Q7 at the end wait for the author.

### Layers and who owns what

| Layer | Type | Owns | Task |
|---|---|---|---|
| Kinds | `cc::KindRegistry` | one type-erased `KindOps` table per kind; read-only after `Freeze()` | T3 |
| Recipes | `cc::RecipeTable` | the interner: `RecipeKey` to `RecipeId` (32-bit), each recipe's kind, params, input ids | T3 |
| Ingestion | `cc::Ingest` | authored graph in, recipe ids out; cycle, NaN and type refusal | T3 |
| Executor | `cc::Executor` | the single-flight table, the memory cache, the failure memo; runs on one `foundation::Scheduler` | T4 |
| Roots | `cc::Root` | one viewer slot: the current target, its cancellation, the last known good result | T4 |

**Threading:** every `cc` call happens on the scheduler's owner thread (CC3), and asserts it, as `Scheduler` does.
No locks and no atomics in v0. A request from another thread is a message to the owner thread later.

### What a kind author writes

```cpp
struct FbmParams
{
    int32_t Octaves{ 6 };
    float Frequency{ 1.0f };
    float Lacunarity{ 2.0f };
    float Gain{ 0.5f };
    uint32_t Seed{ 0 };
};

// Describe<FbmParams> as in T2

struct FbmKind
{
    static constexpr std::string_view Name{ "noise.Fbm" };
    static constexpr uint32_t Version{ 1 };
    using Params = FbmParams;
    static constexpr std::array Slots{ cc::Slot{ "Domain", cc::SlotUse::Optional } };

    static foundation::Task<cc::Result> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
};

cc::KindRegistry registry;
registry.Register<FbmKind>();    // explicit, at startup; a duplicate name is refused
registry.Freeze();                // read-only from here, so the executor needs no lock
```

- `Register<K>` is the only template that touches a kind. It builds the `KindOps` table: decode params from the
  authored form, encode them for the key (T2's `Encode`), `FindNaN`, construct, destroy, and call `Run`. After that,
  everything is type-erased by `KindId`.
- `Run` receives **ready inputs**. The executor resolves every input before it calls `Run` (static dependencies,
  CC8), so a kind never awaits another recipe itself. A kind that needs to find inputs while it runs is two recipes
  (scan, then use).
- `cc::Inputs` is a span of `ArtifactRef` in slot order, with `Get(slotIndex)` and `Find("Domain")`.
- `cc::Context` gives the kind: the request's `Quality`, a `std::stop_token`, a diagnostics emitter, and the GPU
  services (`context.Gpu()`, asserts that the executor has them).

### Results and artifacts

```cpp
using Result = std::expected<ArtifactRef, ContentError>;

enum class ArtifactKind : uint8_t { Invalid = 0, CpuBytes, GpuImage, GpuBuffer };

struct GpuReady                     // the same idea as loom::GpuWait; see Q5
{
    rhi::TimelineSemaphoreHandle Timeline;
    uint64_t Value{ 0 };
};

struct Artifact
{
    ArtifactKind Kind{ ArtifactKind::Invalid };
    ArtifactHash Hash{};            // zero for GPU artifacts in v0 (rule 2: no GPU hash pass yet)
    GpuReady Ready{};               // GPU artifacts: a consumer waits on this in its own submit
    // payload: CPU bytes, or the ResourceContext handle of the image or buffer
};

struct ContentError
{
    ContentErrorCode Code{ ContentErrorCode::Invalid };   // KindFailed, InputFailed, Cancelled, ...
    RecipeId Origin{};                                     // the node that failed first
    std::vector<Diagnostic> Diagnostics;                   // severity, node, field path, message
};
```

- `ArtifactRef` is a handle into the executor's artifact table (slot and generation), not a pointer. The table owns
  every artifact. A `Root` holds a reference, so the artifact it shows is never evicted under it. Plain counts, no
  atomics (one thread).
- **Two meanings of "done", made explicit.** A GPU kind's task completes when its work is *recorded*. The GPU
  finishes it later, at `Ready`. So a chain of GPU nodes records in one tick, and nobody on the CPU waits for the GPU
  between them.
- A node whose input failed does not run. It returns `InputFailed`, with `Origin` set to the first failure.

### Ingestion

```cpp
struct IngestResult
{
    std::vector<RecipeId> NodeRecipes;     // in the authored graph's node order
};

std::expected<IngestResult, std::vector<Diagnostic>> Ingest(const AuthoredGraph& graph, Quality quality,
                                                             const KindRegistry& registry, RecipeTable& recipes);
```

- **Quality enters every key here (rule 7).** The key encodes a `cc.RecipeParams` struct, `{ Quality, Params }`.
  Preview and final recipes of one node are different recipes, by construction.
- Ingestion sorts topologically, refuses a cycle (the node ids on it), an unknown kind, a slot type mismatch, and a
  NaN (with its field path). It refuses the whole graph, not part of it. The last good ingestion stays live.
- Interning makes an edit cheap: the unchanged nodes get the same keys, so the same ids, so the executor's cache
  still holds them. **No invalidation code exists anywhere.** An edit changes a key, and a changed key is a new
  recipe. That is the reason for the Merkle keys.
- `AuthoredGraph` is the store's shape (rule 1): nodes with a kind name, params in their authored form, and edges by
  slot name. Ingestion is the one transform from it to recipes. v0 builds it in C++ until the store exists.

### The executor and roots

**Superseded on 2026-11-07 by "T4 design: rows and counters".** Kept for the history of the decision.

```cpp
enum class Transience : uint8_t { Invalid = 0, Committed, Transient };

class Executor
{
public:
    Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes,
             GpuServices* gpu);       // nullptr: CPU kinds only (a GPU kind's request fails with NoGpu)

    foundation::Task<Result> Request(RecipeId recipe, Transience transience, std::stop_token stop);
};

class Root
{
public:
    explicit Root(Executor& executor);

    void Retarget(RecipeId recipe, Transience transience);   // cancels the walk it replaces (rule 8)
    [[nodiscard]] RootView View() const;                      // last known good artifact, a stale mark, the error
};
```

- **Single-flight (rule 4).** `Request` looks up the recipe in the in-flight table. If a task for it runs, the new
  request awaits that task. `foundation::Task<T>` has one awaiter, so this needs a new primitive: a
  **shared, multi-awaiter result** (an owner-thread waiter list, resumed in order when the result arrives). See Q6.
- **Memory cache:** recipe id to `ArtifactRef`. **Failure memo:** recipe key to `ContentError`. A failed recipe is
  not retried; when its inputs change, its key changes, so the new recipe runs (rule 5, for free).
- **Transient** results go to a small bounded tier. **Committed** results go to the main cache (rule 9). No disk
  cache in v0.
- **Cancellation** stops the walk from starting new nodes. A node that already started finishes (GPU work cannot be
  pulled back), and its result is cached, because it is still correct.

### The GPU seam (open; frozen only after Loom's freeze stage settles)

Loom's resources are named by `consteval` keys, but content artifacts are created at runtime, one per recipe. So a
GPU kind cannot be a Loom pass until Loom can take resources that are named at runtime (its `Import` is the nearest
fit).

Proposed v0: GPU kinds record into a `cc::GpuBatch` that the executor owns. Each kind declares what it reads and
writes through the batch (the same shape as Loom's `Bind`), and the batch places the barriers. The executor submits
one batch per tick and signals one timeline value, which becomes `Ready` for every artifact in it. Later, the
batch's inside becomes a Loom graph, and no kind changes. This is Q5.

### Walkthrough: noise mode A, one slider edit

The graph: `Perlin -> FbmA -> Warp <- FbmB`, then `Output`. The artist drags `FbmA.Gain`.

1. The edit becomes a transient change (rule 12): nothing writes a runtime struct.
2. `Ingest(graph, Preview)`. Perlin and FbmB keep their keys and ids. FbmA has a new key. Warp and Output have new
   keys, because their input keys changed.
3. `root.Retarget(outputId, Transient)` cancels the walk for the previous drag position.
4. The executor walks from Output. Perlin and FbmB are cache hits. FbmA runs: its mode A kernel (cooked by
   Lodestone) records a dispatch into the tick's batch. Warp's inputs are now "recorded", so Warp records after
   FbmA in the same batch. Output records last.
5. The tick ends. The batch submits once and signals timeline value N. All three new artifacts have `Ready = N`.
6. The viewer's `root.View()` gives the Output artifact. Its frame waits on N in its own submit. Until a result
   exists, the view shows the last known good one.
7. If Warp's kernel failed, `View()` shows the last good Output with a stale mark, and the error names Warp.

Gaps this found (now in the draft, or questions):
- "Done" had two meanings (recorded vs GPU-complete). Now explicit as `Ready`.
- Each per-node preview (mode A gives one per node) is its own `Root`. Many roots are fine (rule 8).
- **Regions and tiles are not in v0.** Every node makes one whole preview texture. Planet tiles need a region that
  passes from consumer to producer, and domain edges widen it (aprons, noise plan section 7.2 step 5). That
  region becomes part of the recipe. It is the first v1 design question.
- Ingestion hashes the whole graph on each edit. That is fine for hundreds of nodes. Incremental ingestion waits for
  a profile.

### Not in v0

Early cutoff (needs a trace table: recipe key to artifact hash; GPU artifacts have no hash yet), the disk cache,
the store, verify mode, mode B (fused kernels), regions and tiles, requests from other threads.

### T3 and T4, mapped to this draft

- **T3:** `KindRegistry`, `KindOps`, `RecipeTable`, `AuthoredGraph`, `Ingest`. Proofs: a diamond interns its shared
  node once; a cycle is refused with its node ids; NaN is refused with its field path; an unchanged node keeps its
  id across two ingestions; preview and final give different ids.
- **T4:** the shared result primitive, `Executor`, `Root`, the caches, cancellation, `GpuBatch`. Proofs: a diamond
  runs its shared node once; a failed node is not retried until its inputs change; a cancelled walk starts no new
  node; a root keeps showing the last good artifact while a new walk fails.

### State (2026-11-02)

- **T3 is built** (Sonnet, two rounds, reviewed by Opus): `modules/ContentCompiler` (`content_compiler`, tests in
  `content_compiler_tests`, 48 tests), plus `ByteStreamSink` and `BytesSink` in foundation (one byte layout, two
  destinations). Ingestion prepares every key, checks collisions against the table and inside the graph, then
  appends, so a refused graph adds nothing. `foundation_tests` 134 and `content_compiler_tests` 48 pass on both
  presets. Brief: `docs/agent-briefs/t3-recipes-and-ingestion.md`.
- Additions beyond the brief: `SlotAlreadyConnected` (the brief required the refusal and forgot the code),
  `RecipeTable::Prepare` / `Lookup` / `InternComputed`, `RecipeParams.hpp`.
- **T4 waits for CC7** (deferred by the author, 2026-11-02). Q6 (the shared result primitive) goes with it.

### Decisions (the author, 2026-11-07)

- **Executor shape: rows and counters.** Frames exist only where a node runs. Each row holds `UnresolvedInputs` (the
  in-degree counter of Kahn's algorithm), `Dependents` (direct readers), `PendingReaders` (release at zero), `Interest`,
  the strongest transience, and the outcome. A second request joins a row that is already running. No transitive
  closure: `cc` has no hazards, because an artifact is immutable and has one producer. Her reason: Kahn's lets us tune
  the tie-break and build further passes over the order, and it removes most of the `Shared<T>` rules.
  Consequences: A3 (`Shared<T>`) and A4 (`WhenAll`) are not built for the executor. E1 to E5 are rewritten with T4.
  E6 (strongest transience) stays. Rule 1 becomes "a running node pins its inputs"; rule 6 becomes "drain the running
  nodes before teardown".
- **A `Spawn` from a running frame starts in the same `Tick`.** Approved; a chain of 300 nodes must not take 300 ticks.
- **CC7: the Loom Order model.** Opus writes the executor skeleton and asks questions on the parts that decide
  correctness (counters, pins, teardown). She answers, then writes those parts or delegates them. She may delegate
  more, and she wants to understand each part as it lands. Sonnet writes tests.
- **CC-R1 done by Opus.** `rhi::GpuWait` already existed in `modules/RhiResources/include/ResourceFuture.hpp`, so the
  move was the deletion of Loom's stub `ResourceFuture.hpp`. `cc`'s `GpuReady` is `rhi::GpuWait`.
- **Batch 1 approved:** the output index, the `Task` destructor assert, and CC-R1.

### Batch 1 results (2026-11-07, not committed)

- **T4a, several outputs per kind** (Sonnet, brief `docs/agent-briefs/t4a-recipe-outputs.md`, reviewed by Opus). A kind
  declares `Outputs` (name, `Produces`); `K::Output` is gone. `AuthoredEdge::FromOutput` names the output.
  `RecipeInputRef::Output` is the index, for the executor. The key hashes the output **name**, so reordering a kind's
  outputs keeps old keys. New code `UnknownOutput`. `k_EncodingVersion` is 2, so every recipe key and every blob key
  changed (no key is stored anywhere yet). The known answers come from
  `tests/unit_tests/foundation/content/known_answer_keys.py`, which reproduces the three version-1 keys with `--old`.
  Seven planted faults caught and restored.
- **`Task` destroy assert** (Opus). `Scheduler::HoldsFrame` plus an assert in `Task`'s destructor and move assignment.
  Details in `foundation/include/async/README.md`, "Destroying a Task". One planted fault caught and restored.
- **CC-R1** (Opus): Loom's stub `ResourceFuture.hpp` deleted; `rhi::GpuWait` is the one type.
- Counts, Debug, both presets, verified by Opus after the agent: `foundation_tests` 239, `content_compiler_tests` 55,
  `loom_tests` 76.
- **Same-`Tick` `Spawn`** (Opus, 2026-11-07, not committed). A `Spawn` during a `Tick` goes on the ready list. The
  old test `ARootThatSpawnsARootStartsTheNewRootOnALaterTick` pinned the old behavior and was rewritten.
  `AChainOf300SpawnsRunsInOneTick` is the motivating case. Planted fault (`ticking` never set) failed both tests; the
  chain reached 1 of 301 links. Restored. `foundation_tests` 240, `content_compiler_tests` 55, `rhi_system_tests` 44,
  both presets, zero validation messages.
- **Next:** the T4 section rewrite for rows and counters, then the executor skeleton with her questions (CC7).

### T4 design: rows and counters (2026-11-07, for review)

This replaces "The executor and roots" and "What `Shared<T>` means for the executor" (E1 to E5) below. E6 stays.

**One row per recipe.** `rows[recipeId]` is a dense vector beside the recipe table, grown when a request reaches a new
id. The row is the in-flight entry, the memory cache and the failure memo at once, so there is no separate table for
each, and nothing to keep consistent between them.

```cpp
enum class NodeState : uint8_t { Invalid = 0, Idle, Waiting, Ready, Running, Succeeded, Failed };

struct NodeRow
{
    NodeState State;
    int32_t Wanted;                     // roots that target this row + dependents that are Waiting, Ready or Running
    int32_t Unresolved;                 // inputs that have not succeeded yet: the in-degree counter of Kahn's algorithm
    std::vector<RecipeId> Dependents;   // rows to tell when this row finishes; empty once it has finished
    Transience Strongest;               // E6: Committed wins over Transient
    std::vector<ArtifactRef> Outputs;   // one per kind output, Succeeded only
    ContentError Error;                 // Failed only
};
```

**One counter replaces interest and pins.** `Wanted` counts the reasons to keep a row: each root that targets it, and
each dependent that will read it and has not finished. The rules:

| Event | Effect |
|---|---|
| `Wanted` goes 0 to 1 on an `Idle` row | Start it: `Waiting`, count `Unresolved`, add itself to each unfinished input's `Dependents`, and add 1 to each input's `Wanted` (which may start that input in turn). |
| `Unresolved` reaches 0 on a wanted row | `Ready`: spawn its run. A `Spawn` during a `Tick` starts in that `Tick`, so a chain runs in one `Tick`. |
| `Wanted` reaches 0 on a `Waiting` row | Cancel it: back to `Idle`, remove it from its inputs' `Dependents`, take 1 from each input's `Wanted` (which may cancel that input in turn). No frame exists, so nothing is destroyed. |
| `Wanted` reaches 0 on a `Ready` row | Nothing yet. Its run checks `Wanted` when it starts and returns the row to `Idle`. This avoids a second spawn when the row is wanted again before the run starts. |
| The run starts | `Running`. It is never cancelled from here: the GPU work cannot be pulled back, and the result is correct. |
| The run finishes | `Succeeded` with its outputs, or `Failed` with its error. Each dependent: on success, `Unresolved` minus 1; on failure, it fails at once with `InputFailed` and the same `Origin`, without running. Then take 1 from each input's `Wanted`. |
| `Wanted` is 0 on a `Succeeded` row | Its artifacts may be evicted (transient tier, bounded) unless a root holds them. Committed rows stay in v0. |

- **A running node's inputs cannot be evicted.** The running node still counts in their `Wanted`. This is the old rule 1
  ("a running node pins its inputs") with no extra state.
- **E5 dissolves.** Walks A and B share node X. A is retargeted: its target's `Wanted` drops, and the cancel cascades
  down, but X keeps B's count, so X keeps going. Nobody receives a `Cancelled` meant for someone else, because
  `Cancelled` is not a result any more: a cancelled row is simply `Idle`.
- **Failures are memoized** like successes. A failed row is never retried: an edit changes the key, so the edited node is
  a new row (rule 5, for free). `InputFailed` is memoized too, because its input's failure is permanent.
- **Every walk is iterative** (an explicit stack), never recursive. A chain of 10,000 nodes must not overflow the stack
  in Debug.
- **Teardown:** `Shutdown()` releases every root's request. The cascade cancels every `Waiting` row, each `Ready` run
  exits when it starts, and each `Running` run finishes. The owner ticks the scheduler until `Idle()`, then destroys the
  executor. The destructor asserts `Idle()`.

**Frames:** one small root coroutine per running node (`runNode`), plus the kind's `Run` frame. Nothing waits in a
frame for another node.

**What a kind sees** (replaces the placeholders in `ExecutorTypes.hpp`):
- `Run(const Params&, Inputs, Context&) -> Task<KindResult>`. `KindResult` holds `KindStatus { Succeeded, Failed }`
  and nothing else, so it is trivially copyable.
- The artifacts go through `context.SetOutput(outputIndex, artifact)`, one for each output of the kind. A `Succeeded`
  run that leaves an output unset fails with `MissingOutput`.
- Diagnostics go through `context.Report(diagnostic)`. The executor keeps them in the failure memo under a `FailureId`,
  so `ContentError` stays `{ Code, Origin, FailureId }`.
- `Inputs` gives each slot's artifact (`Has(slot)`, `Get(slot)`), already resolved through the edge's output index.

**Walkthrough: a diamond.** `A` feeds `B` and `C`; `B` and `C` feed `D`. A root requests `D`.

1. `D.Wanted` 0 to 1. `D` waits on `B` and `C`: `D.Unresolved` = 2. `B.Wanted` = 1, `C.Wanted` = 1.
2. `B` starts: `B.Unresolved` = 1, `A.Wanted` = 1. `C` starts: `C.Unresolved` = 1, `A.Wanted` = 2. `A` was started by
   `B` already, so `C` only adds its count and its name to `A.Dependents`. `A.Unresolved` = 0: `A` is `Ready`, spawned
   once. Single-flight with no in-flight table.
3. `A` succeeds. `B` and `C` reach `Unresolved` 0 and are spawned. They start in the same `Tick`.
4. `B` succeeds: `A.Wanted` = 1, `D.Unresolved` = 1. `C` succeeds: `A.Wanted` = 0, `D.Unresolved` = 0, `D` spawned.
5. `D` succeeds: `B.Wanted` = 0, `C.Wanted` = 0. `D.Wanted` = 1, from the root. The root shows `D`.

Now the root retargets to `D2`, which differs from `D` only in `D`'s own params. `D2` reads `B` and `C`, which are
`Succeeded`, so `D2` is spawned at once. Releasing `D` drops `D.Wanted` to 0, and `D` stays cached.

**Roots** hold their target, its last good outputs (each pinned by a count in the artifact table), and the last error.
A root registers with the executor, and the executor tells each root whose target finishes.

**Skeleton written (Opus, 2026-11-07, not committed).** `ExecutorTypes.hpp` (real types replace the placeholders;
`Run` returns `Task<KindResult>`), `ArtifactTable`, `Executor.hpp`, `src/NodeRow.hpp`, `src/Executor.cpp` (`Root`,
`runNode`, `spawnRun`, `notifyRoots`). `want`, `unwant`, `cancel` and `complete` are stubs that assert, with their
contracts as comments. Builds clean on both presets; `foundation_tests` 240, `content_compiler_tests` 55. No executor
or artifact table test yet. Questions for the author, 2026-11-07: T4-Q1 one `Wanted` counter for interest and pins;
T4-Q2 a `Ready` row cancels at run start; T4-Q3 outputs through `Context::SetOutput`; T4-Q4 memoize `InputFailed`;
T4-Q5 dense rows by `RecipeId`; T4-Q6 who writes the four parts.

### Async work for CC7 (design, 2026-11-02)

What `foundation/async` must gain before the executor (T4) can be written, in build order:

| # | Piece | Why the executor needs it | Size |
|---|---|---|---|
| A1 | `FrameHeap`: frames on a per-scheduler mimalloc heap | per-scheduler frame accounting (closes "statistics are process-wide"), locality, the hook for pools later | small |
| A2 | `Scheduler::Post(handle)` and `co_await scheduler.Yield()` | a ready list for A3 and A4; `Yield` lets a long walk give the frame back (a tick budget) | small |
| A3 | `Shared<T>`: one result, many awaiters | single-flight (rule 4). `Task<T>` has one awaiter | medium |
| A4 | `WhenAll`: start N tasks, resume when all are done | a node's inputs resolve together, not one after another | medium |
| A5 | `TimelineSource::Poll` reports a lost device | a lost device must fail GPU artifacts as `ContentError`, not assert | small |

Not needed: exceptions (errors are results; `unhandled_exception` stays `terminate`), and preemptive cancellation.
**Cancellation is cooperative only:** the executor checks the `stop_token` before it starts a node. Never destroy a
suspended frame that the scheduler has parked; `Task`'s destructor comment ("we will handle cancellation later")
becomes an assert that the frame is not parked.

#### A1. `FrameHeap` design

How a coroutine frame is allocated (C++20):
- The compiler calls `promise_type::operator new(size)`. If the promise declares `operator new(size, Args...)` whose
  `Args` match the coroutine's parameters, the compiler calls that one instead (the "leading allocator" rule). For a
  member function coroutine, the first argument is the object (`*this`).
- `operator delete(frame, size)` is called when the frame is destroyed.
- HALO (heap elision) almost never applies to us: a frame owned by the scheduler escapes its caller.

mimalloc v3.5.4 (in `third_party/mimalloc`) has first-class heaps: `mi_heap_new()` makes a heap that any thread may
allocate from and free into, and `mi_heap_theap(heap)` returns the calling thread's fast handle for it
(`mi_theap_malloc`, no thread-local lookup). `mi_free_size(p, size)` frees a block from any heap.

The design:
- `class FrameHeap` (in `foundation/async`): owns one `mi_heap_t*`, caches the owner thread's `mi_theap_t*`, and keeps
  its own counters (live frames, live bytes, peak, total). `Scheduler` owns one.
- **Routing: a thread-local "current frame heap".** The scheduler sets it for its owner thread when it binds that
  thread (the first call). `BasePromise::operator new` uses the current heap, else `mi_malloc`. Reason: no
  coroutine signature changes, and the cost is one thread-local read. The leading-allocator overload stays possible
  later for a coroutine that must choose its heap.
- `BasePromise::operator delete` uses `mi_free_size`, which finds the owning heap by itself, so the frame needs no
  header. Every frame goes through the mimalloc API directly, so this does not depend on the global `new` override
  (which matters for WASM).
- The scheduler's destructor calls `mi_heap_delete` (moves live blocks to the main heap), never `mi_heap_destroy`
  (which frees blocks without running their destructors).
- Frame alignment: assert `alignof(std::max_align_t)` is enough; an over-aligned frame needs the `align_val_t`
  overload, add it only when a frame needs it.

**What it buys, in numbers (estimates, to be measured).** A mimalloc small allocation plus free costs about 10 to
20 ns. A mode A edit that walks 300 nodes makes about 600 frames (the executor's node task plus the kind's `Run`):
about 6 to 12 microseconds, against a 16,700 microsecond frame at 60 Hz. So the allocator is not where the
responsiveness comes from. That comes from the executor design: no CPU wait on the GPU, one submit per tick,
single-flight, cancellation, and `Yield` with a tick budget (A2). A1's value is per-scheduler accounting, locality,
and a clean place for a size-class pool if a profile ever asks. **Proof for A1** includes a micro-benchmark (create
and destroy 1M small `Task<void>` frames: global `new` vs `FrameHeap`), reported straight, whichever way it comes out.

**A1 and A2 built (2026-11-02, Sonnet, reviewed by Opus).** Brief: `docs/agent-briefs/a1-a2-frame-heap-post-yield.md`.
`foundation_tests` 146, `rhi_system_tests` 44, `content_compiler_tests` 48 pass on both presets. Measured, Release
`ninja-msvc`, 1M `Task<void>` frames, three runs each, machine not idle (a game at about 3 cores):
- scheduler heap 26.9 to 28.2 ns per frame; default heap 18.6 to 19.0 ns per frame. **The routed path is about 8 ns
  slower.**
- Cause, confirmed by removing only the per-heap counters: the second set of relaxed atomic counters. Without them
  both paths measure 18.9 to 19.8 ns. The mimalloc heap itself costs nothing extra.
- The estimate above (10 to 20 ns per frame) holds for the allocator; the counters were not in it.
Second pass, same conditions (a game running, total load 38 to 43%), ns per frame, three runs: scheduler heap 27.0
to 27.8; `mi_malloc` 19.7 to 21.6; `HeapAlloc` 84.6 to 86.9; CRT `malloc` 87.4 to 90.3. mimalloc is about 4x the
Windows allocator for frames. **Found on the way:** the project's global `new`/`delete` and `malloc` are NOT mimalloc.
`foundation/src/miMallocOverride.cpp` exists but no CMake file compiles it; `mi_is_in_heap_region` is false for
pointers from `::operator new` and `std::malloc`. Every allocation outside coroutine frames goes to the UCRT. Whether
to turn the override on is an open decision for the author.

**Plan: turn the override on (approved 2026-11-02, "keep it simple": one executable, targeted builds).**
1. Add `src/miMallocOverride.cpp` (it exists, one include of `mimalloc-new-delete.h`) to foundation's source list.
   MSVC searches user libraries before the default CRT libraries, so the first unresolved `operator new` pulls this
   object from `foundation.lib`, and every executable that links foundation gets mimalloc `new`/`delete`.
   `malloc` stays the CRT's (a static mimalloc cannot replace it on Windows). No per-executable helper.
2. Proof that cannot rot: a `foundation_tests` test that `mi_is_in_heap_region(::operator new(64))` is true. Planted
   bug: remove the file from the list.
3. Run the whole suite on both presets, plus OceanFft and `OceanFft_package` in Release. Watch for `LNK2005`
   (a duplicate `operator new`) and for a crash on free: a block allocated by one allocator and freed by the other.
   Slang is a DLL with its own CRT heap; as long as no pointer crosses that boundary with ownership, nothing changes.
4. Measure one real number before and after: `resource_context_tests` wall time, and OceanFft's CPU frame time.
   Report it straight, with the machine load.
If step 3 fails, stop and report; the fallback is the per-executable object, not a workaround.

**Done (2026-11-02, Sonnet, reviewed by Opus).** 14 targets build and pass on both presets; OceanFft and its package
run 300 frames in Release. No LNK2005, no crash on free. `resource_context_tests` Release wall time, a game running:
4.18 to 4.43 s before, 4.30 to 4.53 s after, so neutral within noise. That test waits on the GPU and the transfer
thread, so it was a poor choice of allocator benchmark. Caveat: a Debug `/INCREMENTAL` link that ran once without the
override kept the CRT `new` after the file came back; a clean link (delete the `.ilk`) fixed it. The proof test
covers `foundation_tests` only.
Known limits: `Tick` does not rebind the thread's current heap, so with two schedulers on one thread the newest one
receives every frame; a frame that outlives its `FrameHeap` writes to dead counters (Debug prints a line).

**F1, F2, A5 built (2026-11-03, Sonnet, reviewed by Opus).** Brief: `docs/agent-briefs/a1-followups-and-a5-lost-device.md`.
Frame counters exist only below Release (`FOUNDATION_ASYNC_FRAME_STATISTICS`). `Tick` rebinds its heap. A timeline
has a terminal failed state (the top bit of its word, so values are 63 bits); `co_await Until(n)` and `Wait` return
`TimelineWait { Reached, Failed }`; `GpuTimeline::Poll` fails its mirror on a read error instead of asserting.
Release benchmark, machine nearly idle (CPU 7 to 11%): scheduler heap 13.9 to 14.4 ns per frame, `mi_malloc` 13.6 to
14.1, `HeapAlloc` 67.8 to 71.3, CRT `malloc` 70.9 to 80.0. Opus fixed a C4715 in `AllocateFromBackend`.

#### A3 and A4 in one paragraph each

- **`Shared<T>`:** the author approved the recommendations on 2026-11-06. `foundation/include/async/README.md`, section
  "Shared<T>", holds the decisions and eight ordering rules. The executor's in-flight table maps a recipe id to a
  `Shared<Result>`. **Correction:** the earlier rule "resume every waiter before erasing the entry, with an assert" is
  not enough. A node task that erases its own entry frees the frame that runs it, and a woken waiter can still sit on the
  ready list. The replacement is the reap step below.
- **`WhenAll`:** takes a span of `Task<T>`, starts each one, and counts finishes with a plain integer; the last one
  resumes the parent. The results come back in input order. Owner thread only. Trap: a child can finish during the
  start loop. Start the count at N + 1 and drop the extra one after the loop, or the parent resumes while the loop
  still runs and destroys the state that the loop reads.

#### What `Shared<T>` means for the executor (T4 rules, found 2026-11-06)

**Superseded on 2026-11-07 by "T4 design: rows and counters".** E6 stays. Kept for the reasoning.

These go in `modules/ContentCompiler/README.md` when T4 lands.

- **E1. Insert in the cache before the result wakes anyone.** A new request checks the cache first, so it never needs a
  `Shared` that is about to be reaped.
- **E2. The reap step.** After each `scheduler.Tick()`, the executor destroys every in-flight entry at a safe point
  (rule 3). The owner calls `executor.Reap()`, or it is part of one `executor.Tick()` that also ticks the scheduler. No
  coroutine erases an entry.
- **E3. Copy the result out of `co_await`:** `Result result = co_await shared;`, never `const Result&` (rule 1).
- **E4. Shutdown drains** (rule 6): retarget nothing, stop all roots, tick until the table is empty, destroy the
  executor, then the scheduler.
- **E5. Open: a shared node and a cancelled starter.** Walks A and B share node X, and A started it with A's `stop_token`.
  A is cancelled, so X's walk stops and returns `Cancelled`. B is not cancelled, and it receives `Cancelled` anyway. The
  draft's `Request(recipe, transience, stop)` has this fault. Recommendation for T4: `Cancelled` never enters the cache or
  the failure memo. The entry moves to a graveyard list that the reap step clears, so a lookup does not find it. A waiter
  that gets `Cancelled` while its own token is not stopped requests the recipe again. The alternative, an interest
  count for each node, is more state on every path, for a case that only happens during a retarget.
- **E6. Open: a transient starter and a committed joiner.** A drag starts X as transient, and a commit joins it. The result
  must land in the main cache: the entry keeps the strongest transience of its requesters.

**Proofs for A3:** a diamond of waiters runs the task once; every waiter reads the same result; a late awaiter of a
finished `Shared` does not suspend; the first waiter destroying its own frame does not break the wake; waiters resume in
arrival order within one tick; `PendingWaiters` stays above 0 until the last posted waiter runs; a chain of 10,000 nested
`Shared` awaits does not overflow the stack in Debug on both compilers (this tests the symmetric transfer).

#### Reflection update (the author, 2026-11-06)

Commits 8adac955, 09358501, feb61405. `Describe<T>` fields have metadata, which recipe keys ignore. `GetTypeInfo<T>()`
needs no registration. `content::EncodeErased` is byte-identical to `Encode<T>`. `ResolvePath` and `SetValue` work by
path. Rules for `cc`: `foundation/include/reflect` and `content` are shared, and any change to encoded bytes needs her
approval. No `vector<bool>` in params. A descriptor for an authoring-header type goes in `<Type>.reflect.hpp`, with
fields in struct order. No second registration or erased walker. `ParamsOps` gains a `const reflect::TypeInfo*` only when
something uses it. The tools registry and `cc` do not depend on each other. `foundation/include/reflect/README.md` is the
reference.

### Questions for the author

- **Q1. The old module.** `modules/ContentCompiler` already exists (out of the build, kept as a reference by CC5).
  Recommendation: delete it now; git history keeps it. Alternative: rename it to `modules/ContentCompilerLegacy`.
- **Q2. Registration.** Recommendation: explicit `Register<K>()` calls at startup. Static self-registration breaks
  when the linker drops an unreferenced object file from a static library, and its order is undefined.
- **Q3. Quality in the key at ingestion** (`{ Quality, Params }`). Recommendation: yes, as written.
- **Q4. Inputs resolved before `Run`.** Recommendation: yes. Kinds stay simple, and the walk owns all waiting.
- **Q5. The GPU seam.** Recommendation: `cc::GpuBatch` in v0, Loom inside it later. Also: move `GpuWait` /
  `GpuReady` to one shared type in `rhi`, so Loom and `cc` use the same one. The requests to Loom are CC-R1 to CC-R5 in
  `docs/rendergraph-api-spec.md`, "Requests from the content compiler" (2026-11-07).
- **Q6. The shared result primitive** (multi-awaiter, owner thread). It belongs in `foundation/async`, beside
  `Task`. You wrote `Task`; do you want this one too? It is small and a good coroutine exercise.
- **Q7. CC7: the executor core.** Yours, or Opus drafts and you review?

## Libraries

- **xxHash** is already in `Lodestone/third_party`. Lodestone's `ContentHash` uses `XXH3_64bits`. The content
  compiler uses `XXH3_128bits` for keys. BLAKE3 waits for a disk cache that other machines share.
- **No external scheduler** (Taskflow, enkiTS, TBB). Each one owns a thread pool and its waits.
- **Later, with a mesh consumer:** meshoptimizer (MIT) and MikkTSpace (zlib-style license). Both are pure functions on
  spans, so each function maps to one kind.
- **Text format:** TOML (toml++, in Lodestone) or JSON (nlohmann, in DiamondDogs). Decide with the store.

## CPU evaluation (later; no consumer yet)

The likely consumers: height queries on the CPU (collision, placement, the planet's LOD decisions) and small previews.
- **First form: a tile interpreter.** A flat instruction list, each instruction a kernel over a tile of 64 to 256
  values. Dispatch costs once per tile, not once per value, and the compiler vectorizes the kernels. It runs on WASM,
  where a native JIT cannot write executable pages. This is the "tape interpreter" mode D of the noise plan.
- **One source for both processors.** If the tile kernels are written by hand in C++, every node exists twice and the
  two copies drift. Slang can emit C++ source with no LLVM. A Lodestone C++ target could then generate the CPU kernels
  from the same node source, ahead of time. CPU and GPU then agree within a tolerance, which the noise plan's mode A
  versus mode B test already measures.
- **Native JIT only with a profile:** AsmJit or copy-and-patch, built over the same instruction list. LLVM ORC: no.
  Slang's host-callable target needs slang-llvm, which our Slang build does not include.

## State trees (far future)

The shared parts: the store, the type descriptors, the text format, the diagnostics, the "graph compiles to a flat
plan with a fixed scratch layout" rule, and a trace ring for live debugging. The executor is different: content is
pulled once and has no state, and a state tree is ticked each frame and has state per actor. The hard part is not
the compile. It is moving live actors to a new plan without losing their state. Design that when a consumer exists.

**Deferred (author, 2026-10-23).** No actors are planned. Plants and similar objects that react to the procgen or
climate simulation read simulation output, and they do not act back on the world. They are consumers of content, not
state trees.

## Forks for the author (from the conversation)

- **CC1. The first slice:** keys, recipes, a compiled-in kind registry, and the executor with a memory cache. Then
  one CPU kind and one GPU kind. Not yet: the store, the disk cache, the text format, mode B.
- **CC2. Keys:** XXH3-128, plus the canonical encoding in rule 3.
- **CC3. The executor thread:** one reactor thread. GPU kinds `co_await` a timeline value, which the reactor checks
  once per tick. No pool until a profile asks for it.
- **CC4. Errors:** rule 5.
- **CC5. The old module:** write a new module. Keep `modules/ContentCompiler` out of the build as a reference, and
  delete it when the new one runs.
- **CC6. Lodestone:** later, a kind that wraps the three-argument `RunCook` and its `DiagnosticSink`.
- **CC7. Who writes what:** the author writes the executor core, Opus designs the key and recipe layer with her, and
  Sonnet ports the registry, the descriptors and the tests.
- **CC8 (new). Static or dynamic dependencies.** Static: a recipe lists its inputs before it runs (Bazel). Dynamic: a
  kind discovers inputs while it runs (Shake), for example a glTF file that names its textures. Recommendation:
  static first. An import that discovers files is two recipes: "scan" returns a list of recipes, and the second
  step depends on that list. Lodestone's depfile is this pattern.

## First tasks (proposed 2026-10-24, not approved yet)

| # | Task | Needs | Owner (proposed) | Proof |
|---|---|---|---|---|
| T0 | Adopt Lodestone's isolated Slang build. Move to our mimalloc (v3.5.4), and fix the Debug page-map assert. | Lodestone's `LODESTONE_ISOLATE_SLANG` | Sonnet; Haiku measures | Both presets and the static package build. The suite passes in Debug. Build times before and after. |
| T1 | `Timeline` in foundation: the counter, CPU signal (compare-exchange max), parked waiters, the awaitable, a blocking wait for threads. | none | the author (CC7) | Monotonic under racing signals. Several waiters for one value all resume. A cross-thread signal resumes on the owner's tick. |
| T2 | Keys: a 128-bit key (XXH3-128), the canonical encoder, a first `constexpr` type descriptor. | none | Opus with the author, then Sonnet | See "T2 design" proofs (corrected: `-0.0` and `+0.0` give different keys; NaN is refused). A struct with garbage padding gives the key of a clean one. Known-answer keys pin the encoding. |
| T3 | Recipes, the interner (bytes decide equality), the kind registry, ingestion with topological sort and cycle refusal. | T2 | Sonnet | A diamond interns its shared node once. A cycle is refused with its node ids. |
| T4 | The executor: lazy tasks, single-flight table, memory cache, failure memo, cancellation, one reactor. Frames come from a per-executor arena through the promise's `operator new` arguments. | T1, T3 | the author, or Opus drafts and she reviews | A diamond runs its shared node once. A failed node is not retried until its inputs change. A cancelled walk starts no new node. |
| T5 | First kinds: one CPU kind, and GpuPyramid as the first GPU kind (it exists and has a CPU reference). | T4, the Vulkan timeline source | Sonnet | The kind's output matches `GpuPyramidTest`'s reference, and a second request is a cache hit. |

The old `modules/ContentCompiler` stays out of the build as a reference (CC5).

T0 was dispatched to Sonnet on 2026-10-24, with xxHash added to it: DiamondDogs reads Lodestone's copy
(`xxHash::xxhash`), linked to `foundation_tests` only for now.

### T1 design notes (for the author, 2026-10-24)

- **The contract:** `value` never decreases. `Reached(n)` means `value >= n`. A wait consumes nothing.
  `Signal(n)` means "all work up to n is done" and publishes it (release), and a waiter that sees it reads that
  work (acquire).
- **One signaler for each timeline**, or signals in order. Two signalers can publish n = 7 before the work for n = 5
  is done. Vulkan has the same rule (a host signal must be greater than the current value). With one signaler,
  `Signal` is `assert(n >= current); value.store(n, release); value.notify_all();`, with no compare-exchange.
  Work that completes out of order needs a counter (a latch), not a timeline.
- **The reactor parks waiters, not the timeline.** The awaiter's `await_suspend` adds (timeline, target, handle) to
  the owner's parked list. The tick polls the sources (Vulkan counter reads), then resumes each waiter whose target
  is reached. One code path serves CPU, Vulkan and WebGPU, and the list needs no atomics. Collect the ready waiters
  before you resume them, because a resumed coroutine can park again during the walk.
- **The scheduler reaches the awaiter through the promise's `await_transform`**, so the call site stays
  `co_await timeline.Until(n)`. This is the "domain boundary" `todo` in Velox's `Future.hpp`.
- **Known limit:** an idle reactor with parked waiters must keep ticking (an editor ticks per frame anyway). Push
  notification (an intrusive waiter list in the timeline) is the upgrade if a profile asks for it.
- **The blocking wait** is for workers only: `observed = load(acquire); while (observed < n) { wait(observed);
  observed = load(acquire); }`. It is forbidden on the browser's main thread.
- **Only the owner destroys a parked frame**, on its tick, after it removes the parked entry (Velox's abandon rule).

## Reading list

- Mokhov, Mitchell, Peyton Jones, "Build Systems à la Carte" (ICFP 2018). It classifies build systems by scheduler
  and by rebuild strategy. This design is a suspending scheduler with constructive traces. Read this first.
- Salsa (rust-analyzer) and Adapton: demand-driven incremental computation, and early cutoff.
- Halide (Ragan-Kelley et al.): the separation of the algorithm from its schedule, and fusion against
  materialization.
- Xu and Kjolstad, "Copy-and-Patch Compilation" (OOPSLA 2021), only if a native JIT is ever needed.
