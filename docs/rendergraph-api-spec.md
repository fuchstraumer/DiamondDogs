# Rendergraph API spec (working draft)

Started 2026-10-28. Status: questions, round 1. No code yet. The author implements; the agent guides and reviews.

This file is the running record. Each decision goes into "Decisions" with its date when the author answers it.

## Goals (from the author, 2026-10-28)

- Highly declarative. Nice to write, intuitive. Each call does what its name says, with no hidden behavior.
- Validate eagerly at each ingestion surface, then trust inside. Bad input returns early with a clear diagnostic.
- Resources arrive as futures. A pass does not record until its resources are ready. No blocking create calls,
  because WebGPU cannot block.
- Easy for agents: the API and its errors guide the caller to the right GPU use, and make the wrong use hard.
- Inspired by Our Machinery's render graph. Must later host a WebGPU backend (VeloxRhi).

## Facts gathered (2026-10-28)

### RhiResources today

- `ResourceContext` create calls do not block. Each one pushes a message and returns a `shared_ptr` reply at once.
  The callers block: `WaitUntilResourceIsKnown`, and `WaitForCompletion` (a spin, then `vkWaitSemaphores`).
- `GraphicsResourceReply` already has the two readiness levels that a graph needs:
  - `Transferring`: the object exists, and `GetResource()` is valid. Commands can be recorded.
  - `Completed`: the upload is on the GPU.
- `ComputeManifestTest` already uses the right pattern: record once the handle is known, then wait on the reply's
  timeline semaphore (value `k_TransferCompleteSemaphoreValue` = 2) in the consumer's own submit.
- `GraphicsResource` holds `VkHandle`, `VkViewHandle`, `VkSamplerHandle`, `DeviceAddress` as `uint64_t`, and an EnTT
  entity. `CreateSampler` has no semaphore.
- The planned rework (`rhi-resources-design.md`): one timeline per transfer queue, replies hold (semaphore, ticket),
  the constant goes away. Retirement by consumer timelines comes first.
- No reply has a failure state that a poller can read without blocking. (To confirm when the stub is written.)

### ShaderLibrary today

- `ShaderLibrary::ModuleIndex(name)` gives the full `lodestone::ManifestIndex`: names, placement, kind, array count,
  shape, access, sample type, stride, merged layouts.
- `ManifestProgram` exposes `Program()`, `PipelineLayout()`, `SetLayouts()`, `Workgroup()` (first entry point only),
  `PushConstants()` (one range from offset 0).
- `WriteManifestDescriptors(device, set, index, variant, entry_points, resources)` writes a set by reflected name. It
  returns `std::optional<std::string>` as its error.

### OceanFft today (the largest consumer)

- `OceanScene::recordCommands()` records about 13 passes by hand, with `vkCmdPipelineBarrier2` through
  `rhi::CommandBuffer::Barrier` and inline barrier arrays.
- **It already uses async compute.** Simulation and foam record on a compute command buffer and signal
  `asyncTimeline`.
- Run-once and conditional passes exist: simulation init, atmosphere LUT precompute.
- The deferred path adds compute passes: specular AA, Hi-Z, deferred lighting, TAA, auto exposure.

### VeloxRhi

- Brief decisions: by-value `SubpassBuilder` that commits in its destructor; resource-declared edges plus
  `FrameStart`/`FrameEnd` sentinels; pull-based dirty epochs; `OverrideSubpass` for technique swaps; one queue; no
  manual barriers.
- `rendergraph-lodestone-integration.md` decided: V1 (access on `Bind` is an optional narrowing of the reflected
  ceiling), V3 (unpinned axis warns and uses the declared default). It found the epoch fault in the brief (§4.4).
- Graph code exists in `include/graph/` but is not built. The integration plan brings Velox's `async/` (`Scheduler`,
  `Future`) to DiamondDogs in step 2.
- The note is WebGPU-shaped (WGSL, bind groups, `maxBindGroups` 4). Its concepts carry over to Vulkan; its binding
  details do not.

### Our Machinery

- Pass = `setup_pass` (declare create, read, write) + `execute_pass` (record with a sort key). The setup runs each
  frame. A pass that registers itself runs; a pass that does not, opts out.
- Module add order is the main order. The builder reorders only for a read of a pass not yet added.
- Root passes are never culled. Other passes are culled when no one reads their outputs.
- The builder derives barriers, transient lifetimes, async compute, and multi-GPU placement.

## Decisions

2026-10-28, round 1, accepted as recommended:

- **Q1 Node kinds.** Declarative Dispatch and Draw nodes are the default; the graph records them. A Record node takes a
  callback with a restricted recorder: declared resources only, no barriers. ImGui and draw lists use it.
- **Q2 Lifetime.** Compile once, execute many. A structural change (resize, pin, hot reload) is an explicit recompile.
  Change from frame to frame comes only through declared run policies.
- **Q3 Culling (part).** No automatic culling. A node whose outputs no one reads, and that is not a graph output, is
  a compile warning.
- **Q4 Readiness.** Record when every handle exists (`Transferring`). The submit waits on the GPU for uploads that are
  not complete, but only for transfers that the reply reports as submitted. Skips propagate to readers. A future is
  pending, ready, or failed; failed is permanent and gives a diagnostic. A root node declares a fallback (for example
  a clear), so the frame still presents.
- **Q5 Future type.** A small polled `ResourceFuture<T>`: `State()`, `Get()`, no blocking call. It wraps the reply
  now, and (semaphore, ticket) after the rework. An adapter to Velox `async::Future` can come later.
- **Q6 Ownership.** Graph-declared resources (the graph creates them at Realize; size can be derived from reflection)
  and imported futures (the caller creates them; the graph checks them against the reflected footprint).
- **Q7 Queues.** v1 runs on the graphics queue. Each node has a queue-affinity field from day one. Async compute is
  the second step, proven on OceanFft.
- **Q8 Errors.** Builder calls never fail mid-chain; each records `std::source_location`. `Compile` returns
  `expected<CompiledGraph, Diagnostics>`, collects all errors within a stage, and stops at the stage boundary. A
  diagnostic has a stable code, the node and binding path, both sides of the validator, and a fix hint. Text and
  JSON forms, and a graph dump.
- **Q9 Neutrality.** The declaration API holds no Vulkan types. Only the executor is Vulkan.
- **Q10 Commit.** `graph.AddDispatch("Name", [&](DispatchBuilder& node) { ... })`. The end of the lambda commits. No
  destructor commit.

2026-10-28, **Q3 order: reversed by the author.** The graph orders nodes from declared dependencies, not from
declaration order. Fixed anchors (`BeginFrame`, `EndFrame`) and named targets let a node state where it belongs.
Reason: in Slipspace, a frame ordered by call order became one huge function of `add` calls, and `FrameGraph&`
parameters had to be traced up through lambdas. That was brittle, and the maintainers had to hold the frame order in
their heads. With declared dependencies, a new pass states its own place (input ZPP, output GBuffer resolve), and
the graph validates the result at compile. Details: Q3a-Q3g, round 1b.

2026-10-28, round 1b, accepted as recommended ("no notes"):

- **Q3a Anchors.** First-class named anchors that do no work. The graph supplies `BeginFrame` and `EndFrame`; a
  module declares its own (`GBuffer.Resolved`). A node states `After(anchor)` and `Before(anchor)`. An undeclared
  anchor is a compile error with "did you mean". Anchors are the extension points: a module publishes where others
  may insert work.
- **Q3b Unordered hazard.** A write-write or read-write hazard between two nodes with no ordering path is a compile
  error: both nodes, both source locations, the resource, and a suggested anchor. A cycle is an error that prints the
  cycle. The graph never picks an order in silence.
- **Q3c Tie-break.** Stable topological sort; ties break by declaration order. A debug `ShuffleUnordered` mode
  randomizes hazard-free order to expose accesses that Record nodes hide.
- **Q3d Sequences.** `Sequence("PostProcess")`: inside, source order is the order. The sequence sits between anchors
  and can expose its own anchors. No dependencies from pass to pass by name. Locality rule: source order within one
  file; anchors and data flow across files.
- **Q3e Explain.** `CompiledGraph::Explain()` prints the resolved order and each edge with its reason and source
  location. `Explain(node)` gives upstream and downstream. JSON forms for agents. Required from day one.
- **Q3f Warnings.** Dead write: no reader before the next write or before `EndFrame`, and not a graph output.
  Orphan: no path to a graph output. Each names the node and its source location.
- **Q3g Skip propagation.** A skipped initializing writer (write-only, or clear) skips its readers. A skipped
  read-modify-write node does not: its readers get degraded but valid content. The V1 access narrowing supplies the
  distinction.

2026-10-31 (Q3h, provisional) and 2026-11-03 (Q3i), accepted:

- **Q3h Single-writer data flow (provisional).** A resource with exactly one writer pass in the frame gets an edge
  from that writer to each reader pass. Reason `DataFlow`; `Where` is the reader's statement. A resource with two or
  more writers gets no data edges: the author orders the writers with anchors or a sequence, and LM502 reports each
  pair left unordered. Writers and readers are counted as passes, not as accesses. A `ReadWrite` access is both, and
  a pass gets no edge to itself. A `BindPrevious` read reads the last frame and gets no edge. Provisional: the author
  checks that the rule does not hurt usability. Aliasing (Q3i) removes the main reason for two writers on one key,
  scratch reuse; read-modify-write chains go in a sequence.
- **Q3i Transient by inference.** (SUPERSEDED in part, 2026-12-07: `ResourceLifetime` stays, required and explicit;
  inference only adds persistence; only `Frame` resources alias. See the rendergraph handbook, section 5.) A resource keeps its contents across frames only when `HistoryDepth > 0`, it is
  `Imported`, it is a graph output, or it has initial data. Every other resource is transient: no author flag. Its
  contents live from its first writer to its last reader in the sorted order. Its first access in the frame is a
  `Discard` (starts from `UNDEFINED`), and two transients whose lifetimes do not overlap can share memory (placed
  resources). A mistake fails loudly: a transient read before its first write, or `Keep`-loaded, is LM503; a
  `BindPrevious` without history is LM306. The lifetime and aliasing plan is a stage after Order.

2026-10-28, round 2, accepted as recommended:

- **R1 Keys.** Typed key constants in a small header per module: `constexpr ResourceKey<Image> k_GBufferAlbedo{
  "GBuffer.Albedo" };`, and `AnchorKey` the same way. A typo is a C++ compile error. Graph compile checks one
  publisher per key and the kind. The string is for diagnostics and a future data-driven graph. Reason (author):
  Slipspace had only `FrameGraph&` plumbing and no compile-time type safety, on an engine that built only slightly
  faster than UE5. Compile-time errors save builds.
- **R2 Params.** `.Params(key)` on a node, `graph.Set(slot, value)` before the tick, copied into a graph ring at
  record. Reflection decides push constant or uniform. A uniform walk checks the CPU field table against the reflected
  layout. A slot not set before the first tick is an error. Future: Lodestone generates the shared C++ structs (after
  vertex pulling and the shim system), maybe templated.
- **R3 Descriptors.** Sets allocated at Realize, written with `WriteManifestDescriptors`, one set per history slot.
  One narrow interface, so bindless and BDA replace only that piece. The hard part of bindless is Lodestone's.
- **R4 History.** `.History(1)` and `ReadPrevious(key)`. With no previous content, the node states
  `OnNoHistory::Skip` or `OnNoHistory::Clear`. Explicit argument, no default.
- **R5 Present.** The graph does not own the swapchain. The same graph runs headless on an offscreen target.
- **R6 Run policies.** Required argument on every `Add*`: `EveryFrame`, `Once`, `WhenInputsChange`, `OnTrigger`. A
  disabled node is a skip under Q3g.
- **R7 Lifetime.** Required `ResourceLifetime::Frame` or `ResourceLifetime::Persistent`. v1 aliases nothing. Aliasing matters later
  for mobile memory on WebGPU.
- **R8 Proof.** OceanFft compute chain in `OceanFftTest` first, then the ColorPipe composite headless, then a
  windowed present, then async compute.
- **R9 Threading.** v1: builder, compile, and execute on one thread. No locks. Parallel recording later, by ownership
  handoff only.
- **R10 Hot reload.** Designed for (recompile, Realize keeps unchanged keys); built later.
- **R11 Name.** The module is **Loom**. Vocabulary: Graph, Pass, Anchor, Sequence, Module.

2026-10-28, **new requirement from the author: the tick is inverted.** Loom's entry point is `Tick(dT)`. It fits a
desktop main loop and also an `emscripten_` callback (push model), where control must return to the browser. Reason:
this is very hard to invert later. Details: T1-T4.

2026-10-28, round 3, accepted as recommended:

- **T1 Tick never blocks.** `Tick(dT)` returns a `TickResult`: `Submitted`, `NoFrameSlot`, `TargetNotReady`,
  `NothingToRun`, or `Failed` with diagnostics. Every wait inside it is a poll. A desktop loop that wants to wait
  calls `WaitForFrameSlot(timeout)` itself, outside Tick.
- **T2 Frame target (amends R5).** A `FrameTarget` interface (`TryAcquire`, `Present`, neither blocks), imported at
  compile. The swapchain, an offscreen target, and a web canvas implement it. Loom holds it; Loom does not own it.
- **T3 No pumping.** Tick does Loom's work only. The app calls each tick in order: simulation, `Set(...)`,
  `resources.Tick()`, `loom.Tick(dT)`. No hooks into the app.
- **T4 Time.** `dT` is `std::chrono::duration<double>`. Loom publishes `k_FrameTime` (time, dT, frame index) as a
  built-in params key.

2026-10-28, spec draft v0, S1-S9 accepted as recommended. On S1 the author said: the default-argument rule means
"think hard about why, and make it worth it". `source_location` is worth it.

2026-10-28, corrections made while writing the step 1 guide (agent proposals; the author accepted them on 2026-10-29,
with round G):

- `GraphBuilder`'s constructor takes only a name. The `ShaderLibrary` arrives through `CompileInputs`, so Freeze and
  the builder have no shader or GPU dependency.
- A frame target is imported by key at build time. The `FrameTarget&` object is given to `Graph::Realize`. This keeps
  Compile pure. T2 otherwise stands.
- LM105 and LM106 mean "not exactly one" (none, or two). New: LM108 a graph pin set twice (S9), LM109 a value out of
  range (negative history depth, zero layers, a scale <= 0, a byte count <= 0).
- Builders write into a local record, and the template commits it by move at the end of the lambda. No builder holds
  a reference into graph storage, so a nested `AddDispatch` inside `AddSequence` cannot invalidate one.

2026-10-29, round G, from `Lodestone/docs/loom-lodestone-guide.md` (the Lodestone agent's answer to section 11).
Accepted as recommended. The guide is the reference for every Lodestone call; this log records only what changes in
Loom.

- **G1 Formats (replaces S3's reason, keeps its answer).** Declarations use Lodestone's `TextureFormat`. Loom's public
  headers may include the client contract headers `ShaderLibraryTypes.hpp` and `ResourceFlags.hpp` (standard library
  only, no Vulkan, WebGPU or Slang). `ShaderManifest*.hpp` stays out of public headers. Reason: reflection reports a
  `TextureFormat`, so a storage check is `==`, and a sampled check is one `constexpr` scalar-class function. A second
  vocabulary (foundation's `ImageFormat`) adds a mapping that can drift. Foundation's `ImageFormat` stays for asset
  loading. A missing format is a request to Lodestone.
- **G2 Capability axes.** Accept Lodestone request R3: after `ForDevice`, on each capability axis that still varies,
  take the more capable value. Without the rule, `SingleFor` reports an ambiguity on every capable device.
- **G3 Bind forms from day one.** The slot table carries `PlacementKind`, `StoredValueContainer` and `ValueOffset`
  (guide §3 `BindingSlot`). The step 3 test bundle cooks for `spirv` and `spirv-modern-mutable`. Loom reads
  `Profile::Forms` and refuses a profile whose forms the executor cannot write. `ResourceFuture` reserves a heap slot
  index field; its design belongs to the author's RhiResources rework.
- **G4 SPIR-V ownership.** Realize copies the SPIR-V words. `CompiledGraph` has no lifetime tie to the bundle, so hot
  reload can replace the bundle.
- **G5 Old descriptor code.** The faults in `ManifestDescriptors.cpp` and `ShaderLibrary.cpp` (guide §7) are not
  patched. Loom step 5 replaces them. The audit's open findings list them, so they are not lost.
- **G6 Pins.** Loom merges graph pins and pass pins itself (pass value first, one value per axis) and builds one query.
  A second `Where` on one axis joins the values; it does not replace them (guide §6.1). Freeze collects the
  `PinAxisNotDeclared` notes over the whole graph, and a graph pin that no module declares is LM206.
- **G7 `AxisValue::Type(name)`** for interface axes (vertex pulling, technique swaps), beside `Unsigned`, `Boolean` and
  `EnumCase`.
- **G8 Params (amends R2).** `.Params(key)` means the entry point constants and takes no binding name. A uniform block
  binds by name like any other binding. Push constant or uniform follows the target, with no rule in Loom.
- **G9 Identity across bundles.** Compiled data is keyed by (module name, entry point name, pin values as names), never
  by `VariantKey`, which is valid inside one bundle only.
- **G10 Derived facts come from Lodestone.** `DescribeCreation` is the LM402 test. `RequiredBufferUsage` and `Roles`
  give buffer usage. `EntryPointInstanceView::Workgroup()` feeds `DispatchThreadsOver`. `lodestone::NearestName`
  gives every suggestion, Loom's own keys included.
- **G11 The device-free bundle.** Compile takes a device-free bundle (`BundleView`, profile, environments, manifest
  indices) through `CompileInputs`. A Vulkan factory at Realize creates layouts and shader objects. This is the split
  of `rhi::ShaderLibrary` in guide §1.

## Open questions

None open. Step 1 (section 9) is with the author.

### Requests from the content compiler (2026-11-07, not decided)

Written by the content compiler planner. The content compiler (`cc`) produces GPU artifacts, and Loom passes read
them. In v0 a `cc` GPU kind is not a Loom pass: `cc` records into its own batch, submits it, and signals its own
timeline (`docs/content-compiler-plan.md`, "The GPU seam"). Loom sees a `cc` artifact only as an imported, supplied
resource. The `cc` executor design (rows and counters, or `Shared<T>`) does not change any request here.

| # | Request | Why | Cost now |
|---|---|---|---|
| CC-R1 | One `GpuWait` type for Loom and `cc`. **Done 2026-11-07:** `rhi::GpuWait` (with `FutureState` and `ResourceFuture<T>`) was already in `modules/RhiResources/include/ResourceFuture.hpp`. Loom's stub of the same file name was deleted; nothing included it, and Loom's include folder comes first, so it hid the real header from Loom files. | Two copies of a three-field struct drift. `cc`'s `GpuReady` is the same struct. | Done. |
| CC-R2 | The submit waits on the `Completion()` of every supplied future that is `Created` and not `Complete`, from any timeline. Do not limit it to transfer uploads. | Spec 5.1 step 7 says "uploads". A `cc` artifact is complete at the `cc` batch timeline, not at the transfer timeline. The `Submitted` rule (Q4) stays as it is. | Wording, and one loop over imports in Tick. |
| CC-R3 | `Import` and `Supply` for buffers, not only images. | `cc` produces `GpuBuffer` artifacts. The spec says "one overload per kind"; `Declarations.hpp` has only the image form. | One overload each, when step 5 types `Supply`. |
| CC-R4 | Loom reports the last use of a supplied resource: the frame timeline value of the last submit that bound it. Shape to decide; for example `GpuWait LastUse(ResourceKey<Image> key)`. | When `Supply` replaces a future, the supplier must not free the old resource until the frames that read it retire. Without this, `cc` must guess, or keep every artifact for N frames. ResourceContext needs the same fact for its retirement work. | Loom has a frame-slot fence (5.1 step 1). This is one value per import, written at submit. |
| CC-R5 | Keep the rule that no stage after Freeze depends on a key being `consteval`. Identity is name hash (S6); the name is only for diagnostics. | A later data-driven graph (a compiled noise or FX schedule) makes keys at runtime. `Records.hpp` stores `KeyRef` views, which are safe only because names are literals today. This is a constraint to keep, not work to do. | Built 2026-11-27 (not committed): constexpr `HashArxSv`, `FromName(graph, name)` per key type (refuses bad names), `KeyNames` shared by the builder and each `CompiledGraph`. |

What `cc` does not ask for:

- No runtime keys now. `Supply(key, future)` with a fixed key that names the role ("Noise.Height") already handles an
  artifact whose identity changes on each edit. The epoch stamp reruns the `WhenInputsChange` readers.
- No change to Order. `cc` has no hazards (an artifact is immutable and has one producer), so it needs no reachability
  matrix.
- No coroutines in Loom. Loom polls (T1), and that stays.
- Tick order (T3) gains one entry: simulation, `Set(...)`, `resources.Tick()`, `content.Tick()`, `loom.Tick(dT)`. The
  `cc` batch then submits before the Loom frame that reads it, so its `GpuWait` is `Submitted` when Loom checks it.

---

# Spec draft v0 (2026-10-28)

Everything in this section follows from the decisions above. Where the draft had to choose something the decisions
do not cover, section 10 lists it. Signatures are shapes for the author to type and change. They follow the house
style: PascalCase API, snake_case parameters, `int32_t` counts, `Invalid = 0` in every enum, no default arguments
(one exception, S1), no implementation in headers (one exception, S4).

## 1. Layers

| Layer | Thread | Blocks | Output |
|---|---|---|---|
| Keys (`constexpr` in a module header) | C++ compile | - | Typed names. A malformed name is a C++ compile error. |
| `GraphBuilder` | app | no | Recorded declarations, each with its `source_location`. Never fails mid-chain. |
| `Compile` (pure, no GPU) | app (later any) | no | `CompiledGraph`, or a stage error plus diagnostic records. |
| `Graph::Realize` | app | no | A runtime `Graph`. Graph-declared resources are requested from `ResourceContext` and arrive as futures. |
| `Graph::Tick(dT)` | app | **never** | A `TickResult`, and at most one submitted frame. |

Compile runs the six stages from the integration note (§3.1): Freeze, Resolve, Bind, Size, Order, Layout. Each stage
has a typed input and output, so a unit test can feed a stage directly (section 9, step 1).

## 2. Keys

```cpp
namespace loom
{

    // tags for ResourceKey
    struct Buffer;
    struct Image;
    struct Sampler;

    template<typename Kind>
    struct ResourceKey
    {
        consteval ResourceKey(std::string_view _name);

        std::string_view Name;
        uint64_t Hash;
    };

    struct AnchorKey { consteval AnchorKey(std::string_view _name); std::string_view Name; uint64_t Hash; };
    struct PassKey { consteval PassKey(std::string_view _name); std::string_view Name; uint64_t Hash; };
    struct SequenceKey { consteval SequenceKey(std::string_view _name); std::string_view Name; uint64_t Hash; };
    struct FrameTargetKey { consteval FrameTargetKey(std::string_view _name); std::string_view Name; uint64_t Hash; };

    template<typename T>
    struct ParamsKey { consteval ParamsKey(std::string_view _name); std::string_view Name; uint64_t Hash; };

    inline constexpr AnchorKey k_BeginFrame{ "Loom.BeginFrame" };
    inline constexpr AnchorKey k_EndFrame{ "Loom.EndFrame" };
    inline constexpr ParamsKey<FrameTime> k_FrameTime{ "Loom.FrameTime" };

}
```

- The `consteval` constructor checks the name form (`Module.Name`, no spaces, not empty) and computes the hash. A bad
  name is therefore a C++ compile error, the earliest ingestion surface there is.
- Identity is the name hash. Two headers that spell the same name are the same key. Compile then finds two
  publishers and reports both (LM102).
- `PassKey` exists for `Trigger`, `Explain` and diagnostics. No builder call takes a `PassKey` as a dependency
  (Q3d), so a dependency from pass to pass cannot be written.
- `ParamsKey<T>` needs a field table for `T`: `LOOM_PARAMS_FIELDS(SpectrumParams, Amplitude, WindDirection, ...)`,
  which records name, `offsetof`, and size for the Bind-stage uniform walk (R2).

## 3. Declarations

Declarations are aggregates with designated initializers and **no default member initializers**. A field the caller
leaves out is value-initialized, and every enum reserves `0` for `Invalid`, so Freeze sees the missing field and names
it with the call's source location (LM101). The house enum rule thus gives required fields with no extra machinery.

```cpp
enum class ResourceLifetime : uint8_t { Invalid = 0, Frame, Persistent };
enum class CpuAccess : uint8_t { Invalid = 0, None, Upload, Readback };   // the usages that no binding shows
enum class OnNoHistory : uint8_t { Invalid = 0, Skip, Clear };

struct SizeSource
{
    static SizeSource Derived() noexcept;
    static SizeSource Bytes(int64_t byte_count) noexcept;
    ...
};

struct ExtentSource
{
    static ExtentSource Derived() noexcept;
    static ExtentSource Fixed(int32_t width, int32_t height, int32_t depth) noexcept;
    static ExtentSource OfTarget(FrameTargetKey target, float scale) noexcept;
    ...
};

struct BufferDeclaration
{
    ResourceKey<Buffer> Key;
    ResourceLifetime Lifetime;
    SizeSource Size;
    CpuAccess Cpu;
    int32_t HistoryDepth;      // 0: no history
    OnNoHistory NoHistory;     // required when HistoryDepth > 0
};

struct ImageDeclaration
{
    ResourceKey<Image> Key;
    ResourceLifetime Lifetime;
    TextureFormat Format;      // lodestone::TextureFormat, from ResourceFlags.hpp (S3, G1)
    ExtentSource Extent;
    MipSource Mips;
    int32_t Layers;
    CpuAccess Cpu;
    int32_t HistoryDepth;
    OnNoHistory NoHistory;
};

struct ImportDeclaration          // the caller creates it, Loom checks it (Q6)
{
    ResourceKey<Image> Key;       // one overload per kind
    ImageExpectation Expect;      // what the caller promises; checked when the future is Created
};

struct OutputDeclaration          // a root: never an orphan, and it states its fallback (Q4)
{
    FrameTargetKey Target;
    OutputFallback OnSkip;        // OutputFallback::Clear(color), or OutputFallback::KeepLast()
};
```

## 4. Builder

```cpp
class GraphBuilder
{
public:
    explicit GraphBuilder(std::string_view _name) noexcept;   // no library: Freeze needs no shader (G11)

    // AxisValue: Unsigned, Boolean, EnumCase, Type (G7)
    void Pin(std::string_view axis_name, AxisValue axis_value, std::source_location where = std::source_location::current());

    void Declare(const BufferDeclaration& declaration, std::source_location where = ...);
    void Declare(const ImageDeclaration& declaration, std::source_location where = ...);
    void Declare(const SamplerDeclaration& declaration, std::source_location where = ...);
    void Import(const ImportDeclaration& declaration, std::source_location where = ...);
    void Import(FrameTargetKey target, std::source_location where = ...);   // the FrameTarget& goes to Realize
    void Output(const OutputDeclaration& declaration, std::source_location where = ...);

    void DeclareAnchor(AnchorKey anchor, std::source_location where = ...);
    void OrderAnchors(AnchorKey earlier, AnchorKey later, std::source_location where = ...);

    template<typename Build>
    void AddDispatch(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build);   // S4
    template<typename Build>
    void AddDraw(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build);
    template<typename Build>
    void AddRecord(PassKey pass, RunPolicy run_policy, QueueAffinity queue_affinity, Build&& build);
    template<typename Build>
    void AddSequence(SequenceKey sequence, Build&& build);
};
```

Pass builders. Every call records; none returns an error. Every call also takes a final
`std::source_location where = std::source_location::current()` (S1); the listing below leaves it out. The `Add*`
templates take it too, and forward it into the child builder (S4).

```cpp
class DispatchBuilder
{
public:
    void Shader(std::string_view module_name, std::string_view entry_point);
    void Pin(std::string_view axis_name, AxisValue axis_value);          // node pin, refines graph pins

    void After(AnchorKey anchor);
    void Before(AnchorKey anchor);

    void Bind(std::string_view binding_name, ResourceKey<Buffer> resource);
    void Bind(std::string_view binding_name, ResourceKey<Buffer> resource, Narrow narrow);   // V1: narrow only
    void Bind(std::string_view binding_name, ResourceKey<Image> resource);
    void Bind(std::string_view binding_name, ResourceKey<Image> resource, Narrow narrow);
    void Bind(std::string_view binding_name, ResourceKey<Sampler> resource);
    void BindPrevious(std::string_view binding_name, ResourceKey<Image> resource);           // R4
    template<typename T>
    void Params(ParamsKey<T> params);                                    // G8: the entry point constants; a uniform block binds by name

    void DispatchThreadsOver(ResourceKey<Image> resource);               // V6
    void DispatchThreads(int32_t x, int32_t y, int32_t z);
    void DispatchIndirect(ResourceKey<Buffer> arguments);
};
```

- `DrawBuilder` adds `Shaders(module, vertex, fragment)`, `Color(slot, image, LoadOp, StoreOp)`, `Depth(...)`,
  `RasterState(...)`, and `Draw`, `DrawIndexed`, `DrawIndirect`. Color target formats come from the images; Layout
  checks them against the reflected targets (integration note §4.7).
- `RecordBuilder` declares uses with no shader: `Uses(image, Access, UseAs)`, then `Record(foundation::Delegate<void(
  RecordContext&)>)`. `RecordContext` returns handles for declared keys only and has no barrier call (Q1).
- `SequenceBuilder` has `After`, `Before`, `AddDispatch`, `AddDraw`, `AddRecord`, and `ExposeAnchor(AnchorKey)`. An
  exposed anchor sits between the pass before it and the pass after it in the sequence (Q3d).

## 5. Runtime

**As built in step 5 (2026-11-21).** The draft below is the design. The built shape differs as follows; the code and
`modules/RenderGraph/README.md` are the reference.

- **Two targets.** `loom` (core) links no RHI, and `bootstrap_assert_no_rhi` enforces it. It holds `Compile`,
  `CompiledGraph`, and the core runtime: `FramePlan`, `DecideRuns`, `CommitRuns`, `PlanBarriers` and `ParamsStore`,
  all plain data. `loom_vulkan` holds `Graph`, `Realize` and `Tick`. A later `loom_webgpu` reads the same `FramePlan`.
- **`Compile`** returns `std::optional<CompiledGraph>`, and `CompileInputs` is `{ Bundle, Supports, SupportsUser,
  ShaderLimits, Limits }`. `CompiledGraph` is opaque, and owns copies of the code (G4).
- **`Realize(CompiledGraph&&, const RealizeInputs&)`** returns `std::expected<std::unique_ptr<Graph>, RealizeError>`.
  `RealizeInputs` is `{ Resources, Device, FrameSlots, Timestamps, Sink }`. `FrameSlots` and `Timestamps` have no
  defaults. Frame targets come with step 7. `RealizeError` names each feature that a later step adds ("NotYet").
- **Readiness crosses the split as data.** The backend polls its futures and gives the core one `ResourceState`
  (`ResourceReadiness` and an epoch) per row. The core never sees a future, and the submit waits stay in the
  backend.
- **Built:** `Tick`, `WaitForFrameSlot` (returns `bool`), `Set<T>` (compares the bytes: only new bytes are a change),
  `Supply` for imported buffers and images (an image's form takes its handoff `ImageUsageBits`), `Enable`, `Trigger`,
  `ExplainLastTick` (text), `Timeline`, `PendingValue`, `LastSubmit`, `BufferOf`, `ImageOf`, `LastPlan`, and
  `LatestTimings` (per-pass timestamps). **Not built yet:** `Explain` on a `Graph`, and `ExplainLastTick` as JSON.
- **Skip reasons built:** `Policy`, `Disabled`, `NotCreated`, `Failed`, `Propagated`, `NoHistory` (step 6).
- **Step 6 (2026-11-21):** images and samplers with per-use layouts, history rings as D + 1 copies with sets per ring
  phase (R3), `OnNoHistory` (`Skip`, `Clear`), `WhenInputsChange` and `OnTrigger`. The decisions are in the Loom
  agent's handbook, section 5.2; the README is the reference.
- **One pipeline path.** Shader objects only. A `VkPipeline` mode was tried so that sync validation could see
  descriptor accesses. It did not help: no planted barrier fault was reported, even with
  `syncval_shader_accesses_heuristic` on. It was removed (2026-11-21).

```cpp
[[nodiscard]] LoomResult<CompiledGraph> Compile(const GraphBuilder& builder, const CompileInputs& inputs, DiagnosticSink& sink);   // S2

class Graph
{
public:
    [[nodiscard]] static LoomResult<Graph> Realize(CompiledGraph&& compiled, rhi::ResourceContext& resources, const rhi::Device& device,
        std::span<const FrameTargetBinding> frame_targets);   // (FrameTargetKey, FrameTarget&) pairs

    [[nodiscard]] TickResult Tick(std::chrono::duration<double> delta_time);
    [[nodiscard]] LoomError WaitForFrameSlot(std::chrono::nanoseconds timeout);   // desktop only, never inside Tick (T1)

    template<typename T>
    void Set(ParamsKey<T> params, const T& value);
    void Supply(ResourceKey<Image> resource, rhi::ResourceFuture<rhi::GraphicsResource> future);   // one per kind
    void Trigger(PassKey pass);
    void Enable(PassKey pass, bool enabled);

    void Explain(ExplainSink& sink) const;                  // Q3e: order and every edge with its reason
    void Explain(PassKey pass, ExplainSink& sink) const;
    void ExplainLastTick(ExplainSink& sink) const;          // each pass: ran, or skipped and why
};
```

- `CompileInputs` holds the device-free bundle (G11) and the device's capability function and limits for `ForDevice`.
  Compile copies what it needs into Loom's own tables (the slot table, guide §3).
- `Realize` copies the SPIR-V words (G4), and does not block. It sends every create to `ResourceContext` and keeps the futures. A graph-declared
  resource is a future like an import, so readiness (Q4) has one path.
- `Supply` can be called again for the same key (a streamed texture). The new future stamps an epoch, so
  `WhenInputsChange` readers run again (integration note §4.4).
- `TickResult` holds the status and the counts of passes that ran and skipped. `ExplainLastTick` gives each skip with
  its reason: `NotCreated(key)`, `Failed(key)`, `Policy`, `Disabled`, `Propagated(from pass)`, `NoHistory`. This is
  the "why didn't my pass run" answer, and an agent can read it as JSON.

### 5.1 What one Tick does

1. Poll the frame-slot fence. Not signaled: return `NoFrameSlot`.
2. Poll the futures that changed state. Stamp epochs for new and re-supplied resources.
3. Decide each pass in order: run policy, enabled, readiness, history, then propagation (Q3g).
4. `TryAcquire` each frame target that a running pass writes. Not acquired: return `TargetNotReady`; nothing has been
   recorded yet, so nothing is lost.
5. Copy params into the ring. A params key that was never set is LM703, and the tick fails.
6. Record: barriers from the compiled access, then each pass. Outputs whose writer skipped get their fallback.
7. Submit with the waits: frame target acquire, and uploads that are Created but not Complete and already submitted.
8. `Present`. Return `Submitted`.

**As built in step 5 (no frame targets, so no steps 4 and 8):**

1. Frame slot: the graph's timeline against the value that this slot last signaled. Not reached: `NoFrameSlot`.
2. Poll (`PollRows`). A `Created` future whose transfer is not submitted yet counts as `Pending` (Q4). LM701 and
   LM702 are reported once per epoch. A `Supply` adds one to the row's epoch.
3. `DecideRuns`: enabled, run policy, readiness, then Q3g propagation. A `Policy` skip does not propagate. No pass
   runs: `NothingToRun`.
4. `ParamsStore::CheckRuns`: LM703 gives `Failed`, before anything is recorded.
5. `PlanBarriers`, then the descriptor sets of this frame slot, written again only where a row's epoch changed.
6. Record: one `vkCmdPipelineBarrier2` per batch, with one merged global barrier (B5), then the passes of that
   level. **Batches:** the run order is
   level-major (Kahn levels; anchors add no level), and LM502 proves that one level has no internal hazard, so one
   batch goes before each level that needs one. Per-row state carried across Ticks makes the first batch the
   frame-start batch ("level -1"). The rules: read after write, write after write, and write after reads (an
   execution dependency).
7. Submit. Each row that a running pass uses and that is `Created`, not `Complete`, adds a wait on its
   `Completion()` (CC-R2), with one wait per semaphore at the highest value. The submit signals the graph's timeline.
   `CommitRuns` marks the `Once` passes that ran. Return `Submitted`.

## 6. ResourceFuture (stub for RhiResources)

Shape only. The author owns the RhiResources upgrade; this is the face that Loom needs.

```cpp
namespace rhi
{

    enum class FutureState : uint8_t
    {
        Invalid = 0,
        Pending,    // the message is queued
        Created,    // the object exists: commands can be recorded
        Complete,   // the contents are on the GPU
        Failed      // permanent
    };

    struct GpuWait
    {
        TimelineSemaphoreHandle Semaphore;
        uint64_t Value;
        bool Submitted;   // Loom waits only on a submitted signal (Q4)
    };

    template<typename T>
    class ResourceFuture
    {
    public:
        [[nodiscard]] FutureState State() const noexcept;
        [[nodiscard]] const T& Get() const noexcept;         // Created or Complete only; Loom checks State first
        [[nodiscard]] GpuWait Completion() const noexcept;
        [[nodiscard]] ResourceError Error() const noexcept;  // Failed only
    };

}
```

- Stub today, over `GraphicsResourceReply`: Invalid and Pending map to `Pending`, Transferring maps to `Created`,
  Completed maps to `Complete`. Today a reply cannot fail without blocking, so the stub never reports `Failed`.
  `Submitted` is true once the reply reaches Transferring, because the transfer thread has submitted by then. Check
  that claim against `TransferSystem.cpp` when the stub is typed.
- After the rework: (semaphore, ticket) from the transfer timeline, as `rhi-resources-design.md` proposes.
- G3: the resource that `Get()` returns needs a heap slot index beside its view handle and device address, for the
  modern profiles (Handle placement). The stub reserves the field; the author designs it with bindless.
- `foundation/async` already has `Scheduler`, `Task`, `Timeline` and `TimelineSource` (polled at the start of each
  scheduler Tick). A later adapter can expose a future as a `TimelineSource`, so a coroutine can `co_await` it. Loom
  itself only polls.

## 7. OceanFft sketch

Illustrative. The real pass and binding names come from `OceanSimulation.cpp` and the cooked manifest.

```cpp
// OceanKeys.hpp: the module's public face. Other modules include this, and nothing else.
namespace ocean
{

    inline constexpr loom::ResourceKey<loom::Image> k_Displacement{ "Ocean.Displacement" };
    inline constexpr loom::ResourceKey<loom::Image> k_Derivatives{ "Ocean.Derivatives" };
    inline constexpr loom::AnchorKey k_SimulationDone{ "Ocean.SimulationDone" };

}

// OceanLoom.cpp
void ocean::RegisterLoom(loom::GraphBuilder& graph)
{
    graph.Pin("IFFT_SIZE", loom::AxisValue::Unsigned(512u));

    graph.Declare(loom::ImageDeclaration{
        .Key = k_Spectrum,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Format = lodestone::TextureFormat::RGBA32Float,
        .Extent = loom::ExtentSource::Derived(),
        .Mips = loom::MipSource::One(),
        .Layers = 4,
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,   // NoHistory left out: required only when HistoryDepth > 0
    });

    graph.DeclareAnchor(k_SimulationDone);

    graph.AddDispatch(k_SpectrumInit, loom::RunPolicy::WhenInputsChange, loom::QueueAffinity::Graphics, [&](loom::DispatchBuilder& pass) {
        pass.Shader("OceanFft", "SpectrumInitCS");
        pass.After(loom::k_BeginFrame);
        pass.Bind("h0K", k_Spectrum, loom::Narrow::WriteOnly);
        pass.Params(k_SpectrumParams);
        pass.DispatchThreadsOver(k_Spectrum);
    });

    graph.AddSequence(k_SimulationTick, [&](loom::SequenceBuilder& tick) {
        tick.After(loom::k_BeginFrame);
        tick.Before(k_SimulationDone);

        tick.AddDispatch(k_SpectrumUpdate, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [&](loom::DispatchBuilder& pass) {
            pass.Shader("OceanFft", "SpectrumUpdateCS");
            pass.Bind("h0K", k_Spectrum, loom::Narrow::ReadOnly);
            pass.Bind("WaveData", k_WaveData, loom::Narrow::WriteOnly);
            pass.Params(loom::k_FrameTime);
            pass.DispatchThreadsOver(k_Spectrum);
        });

        tick.AddDispatch(k_Ifft, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [&](loom::DispatchBuilder& pass) {
            pass.Shader("OceanFft", "IfftRadix4CS");   // wave ops: a capability axis; the more capable value wins when the device has it (G2)
            pass.Bind("IfftInput", k_WaveData);
            pass.DispatchThreadsOver(k_Spectrum);
        });

        tick.AddDispatch(k_Resolve, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [&](loom::DispatchBuilder& pass) {
            pass.Shader("OceanFft", "ResolveCS");
            pass.Bind("WaveData", k_WaveData, loom::Narrow::ReadOnly);
            pass.Bind("Displacement", k_Displacement, loom::Narrow::WriteOnly);
            pass.Bind("Derivatives", k_Derivatives, loom::Narrow::WriteOnly);
            pass.DispatchThreadsOver(k_Displacement);
        });
    });
}
```

What Compile derives here, so the author can check the design against it:

- `SpectrumUpdate` follows `SpectrumInit` from data (h0K, read after write), not from the sequence.
- `SpectrumInit` runs again when `k_SpectrumParams` changes or Realize recreates `k_Spectrum` (new `IFFT_SIZE`).
- The foam module writes `After(ocean::k_SimulationDone)` and binds `k_Displacement` read-only. It names no ocean pass.
- If `SpectrumInit` is skipped (for example, `k_Spectrum` is not Created yet), every reader of `k_Spectrum` skips,
  because `SpectrumInit` is its initializing writer (Q3g).

## 8. Diagnostics

A stage builds a `Diagnostic` record; a sink formats it (text, JSON). Compile never formats a string (house rule).

```cpp
struct Diagnostic
{
    DiagnosticCode Code;
    DiagnosticSeverity Severity;   // Invalid, Error, Warning
    std::source_location Where;
    KeyRef Pass;                   // name and hash; empty when not about a pass
    KeyRef Resource;
    std::string_view Binding;      // a view into the manifest or the caller's literal
    DiagnosticValue Expected;      // the shader side of a validator
    DiagnosticValue Actual;        // the CPU side
    std::string_view Suggestion;   // lodestone::NearestName (G10), or empty
};
```

Catalog v0. The number is the stable code; the hundreds digit is the stage.

| Code | Stage | Severity | Fact |
|---|---|---|---|
| LM101 | Freeze | Error | A required field is `Invalid` (names the field). |
| LM102 | Freeze | Error | A key has two publishers (both locations). |
| LM103 | Freeze | Error | A key is used and never declared, imported, or published (nearest key). |
| LM104 | Freeze | Error | An anchor is used and never declared (nearest anchor). |
| LM105 | Freeze | Error | A pass does not have exactly one shader, or a Record pass does not have exactly one recorder. |
| LM106 | Freeze | Error | A pass does not have exactly one dispatch or draw statement. |
| LM107 | Freeze | Error | A key is declared with two kinds. |
| LM108 | Freeze | Error | A graph pin is set twice (S9). |
| LM109 | Freeze | Error | A value is out of range (negative history depth, zero layers, a scale <= 0, a byte count <= 0). |
| LM201 | Resolve | Error | Unknown module or entry point (nearest name). |
| LM202 | Resolve | Error | Stage does not match the pass kind (a fragment shader in a dispatch). |
| LM203 | Resolve | Error | No variant matches the pins (`NoVariantForConstraints`; names a pin whose removal gives a match, Lodestone R1). |
| LM204 | Resolve | Error | More than one variant matches (`AmbiguousVariant`; names the axes that still vary, Lodestone R2). |
| LM205 | Resolve | Warning | An axis is unpinned and G2 does not choose it; the declared default (`AxisDefault`) is used (V3). |
| LM206 | Resolve | Warning | A graph pin names an axis that no resolved module declares (G6). |
| LM207 | Resolve | Error | Variants match the pins, but the device can run none of them (`NoVariantFitsDevice`; names the capability). |
| LM301 | Bind | Error | A `Bind` name is in no variant of the entry point (nearest name). |
| LM302 | Bind | Error | A binding of the selected variant has no `Bind`. |
| LM303 | Bind | Error | A narrowing widens the reflected access (V1). |
| LM304 | Bind | Error | The kind does not match (a buffer key on a texture binding). |
| LM305 | Bind | Error | A params struct field differs from the reflected member (name, offset, or size). |
| LM306 | Bind | Error | `BindPrevious` on a resource with `HistoryDepth` 0. |
| LM401 | Size | Error | Two bindings derive different sizes for one resource. |
| LM402 | Size | Error | A derived size or extent has no source (no binding states it). |
| LM403 | Size | Error | The format or the dimension does not fit a binding or a target (storage format `==`, sampled scalar class, color or depth target, 1D/2D/3D). Component count is not checked. |
| LM501 | Order | Error | A cycle (prints it). |
| LM502 | Order | Error | A hazard with no ordering path (both passes, the resource, a suggested anchor). |
| LM503 | Order | Error | A read before any write in the frame, and not `BindPrevious`, and no initial data. An import has initial data, and a writer whose run policy is not `EveryFrame` keeps its contents across frames (step 5). |
| LM504 | Order | Warning | Dead write. |
| LM505 | Order | Warning | Orphan pass. |
| LM601 | Layout | Error | A device limit is exceeded (names the limit and the value). |
| LM602 | Layout | Error | The attachments do not match the fragment shader's outputs (a slot on one side only, the scalar class, fewer components written than the format holds, a depth write with no depth target). |
| LM603 | Layout | Error | A vertex input. Loom has no vertex format statement yet; draws use vertex pulling (decided 2026-11-20; revisit for WebGPU). |
| LM604 | Layout | Error | A pass reads an image that it also writes as a target (a feedback loop). A read-only depth target and an input attachment are not loops. Added 2026-11-20. |
| LM701 | Runtime | Error | A supplied future does not match its `ImportDeclaration` (checked when Created). For a buffer: the kind, and `Description().ByteSize >= ByteSize` (Expected and Actual carry both sizes). |
| LM702 | Runtime | Error | A future Failed; the passes that depend on it stop for good. |
| LM703 | Runtime | Error | A params key was never set before the tick. |
| LM704 | Runtime | Error | `Set` with a type other than the key's. |

## 9. Implementation order

Each step ends with a review point. Each test proves that it can fail (plant the fault, see the code, restore).

1. **Keys, declarations, `GraphBuilder`, Freeze.** Test `loom_tests` (no GPU): LM101 through LM109.
2. **Order stage, fed directly with binding tables** (no shaders). Anchors, sequences, exposed anchors, the
   tie-break, cycles, hazards, dead writes, orphans, and `Explain` text. This is the heart of Loom, and it is pure,
   so it comes before anything touches a GPU.
3. **Resolve and Bind** against the `HashFill` bundle from `ComputeManifestTest`, cooked for `spirv` and
   `spirv-modern-mutable` (G3), on the device-free bundle (G11). LM2xx and LM3xx. The Lodestone calls are in
   `Lodestone/docs/loom-lodestone-guide.md` §2; L1, L2, L9, L13 and L15 have landed. Lodestone requests R1 to R4
   (guide §5) are small and not needed to start; stub on the DiamondDogs side until they land.
4. **Size and Layout.** LM4xx and LM6xx.
5. **`ResourceFuture` stub, Realize, Tick, compute only, headless.** Port `ComputeManifestTest`'s dispatch to Loom.
   Every output word matches the CPU. Both presets, zero validation messages, sync validation on.
   **Done 2026-11-21** (`7803cc04`). `LoomComputeTest` runs two levels (`HashFillCS` writes `Output`, `HashAgainCS`
   reads it), three Ticks on two frame slots, and both `HASH_TWICE` variants. Every word matches the CPU, with zero
   validation messages on both presets. Sync validation does not see shader-object descriptor accesses, so the
   barrier plants are proven in `loom_tests` (`test_runtime.cpp`), not by the layer; on the GPU only the missing level
   batch shows, as wrong data. Also in this step: Kahn levels and level-major run order, the LM503 persistence rule
   (a writer whose policy is not `EveryFrame` is a source), and buffer imports (CC-R3).
6. **OceanFft compute chain in `OceanFftTest`**, against the double-precision references (R8).
   **Done 2026-11-21 as images, samplers, history rings and the run policies**, proven by `LoomImageTest` and
   `loom_tests`; the OceanFft port itself is the author's conversion work. On this machine no test proves the
   backend's image barriers or descriptor layouts: the driver ignores layouts and the layer does not check them for
   these dispatches (README, "What synchronization validation sees").
7. **Draw and Record passes, `FrameTarget`.** ColorPipe composite headless, then a windowed present with
   `--frames=120 --resize`.
   **Written 2026-11-23** (7a core, 7b Vulkan backend, 7c GPU tests; waiting for the author's review). The proof is
   `LoomDrawTest` (cull, `DrawIndirectCount` prepass, GBuffer, light into an offscreen target, every pixel against the
   CPU, and the Clear fallback) and `LoomTriangleTest` (the same graph on a swapchain, `--frames=150 --resize`), with
   zero validation messages on both presets. The ColorPipe composite is not ported: it belongs to the author's
   conversion work. Present fences (swapchain maintenance1) replace the device-idle waits where the device has them.
   Three GPU plants (the acquire wait, the frame-end batch, the batch before GBuffer) are caught.
8. **Queue affinity: async compute** (Q7), with OceanFft's simulation and foam.

## 10. Points the draft had to choose (S1-S9)

| # | Point | Recommendation |
|---|---|---|
| S1 | `std::source_location where = std::source_location::current()` is a default argument, and the only way to capture the caller's location. | Accept it as the one exception. The caller never writes it and it chooses no behavior. A macro wrapper is worse. |
| S2 | Q8 said `expected<CompiledGraph, Diagnostics>`. The house rule says the unexpected value is an error enum, and a sink formats. | `LoomResult<CompiledGraph> Compile(..., DiagnosticSink& sink)`. The enum says which stage stopped; the records go to the sink. Same information, house shape. |
| S3 | The neutral format type for declarations (Q9 forbids `VkFormat`). | Lodestone's shader-facing `TextureFormat`, as integration note L12 recommends. Loom maps it to Vulkan in the executor. |
| S4 | The Q10 lambda needs a template in the header, against "no implementation in headers". | A two-line template that builds, calls, and commits through a non-template member. Alternative: `foundation::Delegate::Create(&lambda)` at each call site, which is noisy. |
| S5 | `ocean::RegisterLoom(GraphBuilder&)` is a function that takes the builder. Is it the Slipspace plumbing again? | No, if it stays one level deep: the app lists the module registrations flat, and their order means nothing (Loom orders). A registration that calls another registration is the smell to watch. |
| S6 | Key identity by name hash, not by address. | Yes. It works across translation units, and a data-driven graph can produce the same keys. LM102 catches a collision. |
| S7 | Binding names are strings at the call site. | Strings checked at Compile (LM301, with nearest name), until Lodestone generates C++ headers (R2). Then a generated constant replaces each literal. |
| S8 | Future states `Created` and `Complete`, not one `Ready`. | Two names, because Loom records at one and waits on the GPU for the other. "Ready" would hide which one. |
| S9 | Builder calls that write the same `Pin` twice, or a pass `Pin` that contradicts a graph `Pin`. | Graph pin twice: error at Freeze. A pass pin refines a graph pin (integration note §5), so a different value on a pass is allowed and shows in `Explain`. |

## 11. How Loom uses Lodestone (for the Lodestone agent)

**Answered 2026-10-29** by `Lodestone/docs/loom-lodestone-guide.md`, checked against Lodestone `dfee780`. Read the
guide, not this section, for the Lodestone calls. Round G in the decisions log records what changed in Loom. This
section stays as the question that was asked.

Written 2026-10-29 for the agent that works in `../Lodestone`. It says what Loom reads from a bundle, at which stage,
and where the current client surface is awkward for that use. The item numbers L1 to L18 are from
`docs/rendergraph-lodestone-integration.md` §9 (written for VeloxRhi; most apply unchanged). Lodestone owns the
answers. Loom adapts to what Lodestone decides, and keeps Lodestone's rules (for example: plain integer indices, no
strong index types).

### 11.1 The shape of the use

Loom reads the bundle **once, at Compile**, and never at Tick. Compile turns names into numbers. After Compile, Loom
holds only plain values: a variant key, a list of binding slots, a push constant range, the SPIR-V words. Realize
creates the Vulkan objects from those values. Tick touches no Lodestone type.

So Loom wants Lodestone to be a **query and description surface**, with no Vulkan in it. Loom owns every Vulkan call.
The same Lodestone surface then serves VeloxRhi on WebGPU (bind groups) with no change.

### 11.2 What each Loom stage asks

| Loom stage | Question | Lodestone today (as Loom understands it) | Wanted |
|---|---|---|---|
| Resolve | Find a module by name, then an entry point by name. On a miss, the nearest name. | `BundleView::FindModule`. | L9 `ModuleView::FindEntryPoint`. L13 the nearest-name suggestion in a client header. |
| Resolve | Is the entry point's stage the pass kind (compute for a dispatch)? | On the entry point record. | Nothing new. |
| Resolve | Select exactly one variant from the graph pins plus the pass pins. On zero or many, say why. | `ManifestQueryBuilder`; `First()` fails with no constraints (L1). | L1 fixed. L2 `Single()`, whose error names the pins that matched nothing (LM203) or the axes that still vary (LM204). L15 the declared default of an axis, for LM205. L3 axis relevance per entry point, so a pin that does not matter to this entry point is not an ambiguity. |
| Resolve | Which axes does the device decide? | F3 capability filter (C5, mostly done). | One call that takes the device's capabilities and returns the filtered query, so Loom does not re-implement the filter. |
| Bind | For the selected variant: every binding with its name, kind, set, binding, array count, reflected access (read, write, read-write), and for images the storage format or the sampled scalar kind and dimension. | `ResolvedResource`, `MergedLayoutView`. | One flat, index-addressed list per variant, in a stable order. Loom maps each `Bind("name", key)` to an index **once** at Compile. |
| Bind | Is a name in some *other* variant of the entry point? (LM301 must tell "typo" from "not in this variant".) | Not known. | A way to ask "is this binding name in any variant of this entry point". |
| Bind | Params: is the struct a push constant range or a uniform block? Its members by exact path, with offset and size. | C1 (push constants), C7 (`Members().Find(path)`). | Nothing new. C6 (generated headers) later replaces the string compare. |
| Size | Can a binding state an extent or a byte size? | L11, L18, `ls_extent` attributes. | The attribute values resolved per variant, on the binding record. |
| Layout | The thread group size of a compute entry point, per variant. | Unknown to Loom. | On the entry point record, per variant. `DispatchThreadsOver(image)` divides by it. |
| Layout | The merged layout of a raster pipeline (stage mask per binding). | L8. | L8 finished. |
| Realize | The SPIR-V words of the variant. | `ShaderLibrary`. | Nothing new. |

Loom checks a format against reflection with foundation's `ImageComponentFormats` and `ImageDataType` (two axes, so
a diagnostic can name the axis that is wrong). It maps Lodestone's format to those two inside Loom's Bind stage. No
Loom public header includes a Lodestone header.

### 11.3 Where the current client surface is awkward

These are the author's concerns, stated from Loom's side. They are questions, not a design.

1. **`WriteManifestDescriptors` does three jobs in one call, every time it is called.** It looks up names in the
   manifest, matches resources to bindings, and writes a `VkDescriptorSet`. It reports a failure as
   `std::optional<std::string>`. Loom wants the lookup and match at Compile (once, with structured diagnostics) and
   only the write at Realize. The write is Vulkan, so it belongs to DiamondDogs, not Lodestone. What Loom needs from
   Lodestone is the binding list of 11.2, addressable by index, so that the DiamondDogs writer takes `(slot index,
   handle)` pairs and does no string work.
2. **`rhi::ShaderLibrary` mixes a bundle loader with Vulkan object creation.** For Loom, the bundle reading and the
   query would ideally be usable with no device (Loom's Freeze, Resolve and Bind tests run with no GPU). Question:
   can every query in 11.2 run on a `BundleView` loaded from bytes, with no `VkDevice`? If yes, Loom takes the bundle
   view at Compile and asks `ShaderLibrary` only for shader objects at Realize.
3. **Errors.** Loom turns each Lodestone failure into a Loom diagnostic (LM2xx, LM3xx). A Lodestone error enum, plus
   the data that the message needs (the names, the axes, the nearest name), converts cleanly. A string does not.
4. **Stable identity across a re-cook (hot reload, R10, C3).** Loom keys its compiled data by (module, entry point,
   variant key). Does a variant key stay the same for the same pin values after a re-cook that adds an axis value? Loom
   does not need hot reload now, but Compile is designed to re-run on a new bundle, and must know what it can keep.

### 11.4 What Loom does not need

- No runtime cook (C3 stays deferred for Loom).
- No Lodestone help with barriers, layouts, or ordering. Loom derives those from the reflected access in 11.2.
- No resource creation vocabulary (usage flags). Loom derives usage from the bindings, plus `CpuAccess` on the
  declaration (L17 would move that into the shader later).
