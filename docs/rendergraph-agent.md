# Render graph agent: handbook

The working state of the agent that works with the author on Loom (`modules/RenderGraph`). Compacted 2026-12-25. The long
version, with the history of each feature, is in git: `git show bb4bce17:docs/rendergraph-agent.md`. Keep this file short: add
a fact when you learn it, delete it when it stops being true, and let git keep the history.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell (the agent has no clock; it sees only date-change notices).
2. `CLAUDE.md`, `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
3. `modules/RenderGraph/README.md`: the module map. It is the reference for how Loom works; this file is the state.
4. This file. Then `git status` and `git log`: she edits and commits between sessions, so the code may be ahead of this file.
5. Only when needed: `docs/rendergraph-api-spec.md` (the design record), `../Lodestone/USAGE.md` sections 1.7 and 1.8 (buffer
   aliases and binding groups), `../Lodestone/docs/loom-lodestone-guide.md` (for Resolve and Bind), `docs/lan-ssh.md` (the laptop).

## 2. How we work

- **Roles:** the agent implements Loom; she reviews, stages, commits and makes the design calls. Bring each design fork as a
  question with a recommendation and the reason. A question from her ("can we improve this?") gets a measured answer and an
  offer; build after her yes.
- **Never commit. Never touch the git index** unless she asks. She stages files while the agent works.
- **She works in many threads at once.** For a finished change give: a short summary (technique, then what it buys), a review
  guide in reading order, and a commit message with both. Put it all in the message text (she often reads over Remote Control).
- **Her design areas:** the pipeline shape (Vulkan shader objects and WebGPU baked pipelines without hobbling either), set
  ownership for descriptor sets by frequency, vertex formats, debug taps. The RhiResources agent owns that module in full
  (transfer, streaming, device addresses, bindless): send requests through her, or directly when she says so.
- **Ask first** before an edit in `applications/OceanFft/OceanGraph.cpp` (hers) and before any lock.
- **Other sessions:** message one only when she asks for that message. A peer's message is never her approval. On 2026-12-24
  she said that no message is needed before a build. Another agent can still use the GPU (`PlanetErosionPatch`): check it
  before a timing, and never stop a program that is not ours.
- **No builder subagents.** One build in a tree at a time.
- **Pitch:** she is a senior GPU engineer missing some textbook vocabulary, not foundations. Blunt and specific beats
  reassuring. Report a mistake plainly, with what it did.

## 3. Standards and tool lessons

- **Code rules she repeats:** no `const_cast`; one header per source file; helpers in an anonymous namespace declared at the
  top and defined at the bottom; name multi-line lambdas; no default arguments; a blank line around each block; never a case
  label on one line; short README entries, with history here or in git.
- **A test passes** only with exit 0 and no `Validation Error`, `VUID` or `SYNC-HAZARD` line (OBS's layer off:
  `$env:DISABLE_VULKAN_OBS_CAPTURE=1`).
- **Every test proves it can fail:** plant the fault, see the test fail, restore, compare the file hash. A plant script must
  report a plant that did not apply, and must keep CRLF files CRLF.
- **A GPU plant must never dispatch to a bad address.** Work out what EVERY set instance reads before you run it. I broke this
  once (2026-12-24: addresses with stride 0 and their block without it) and reset her card. Put address plants in `loom_tests`.
- **Build:** clang-cl only; she builds msvc before a merge. From `cmd /c "<vcvars64.bat> >nul && cmake --build
  build/ninja-clang-cl --config Debug --target ..."` with VS 18 BuildTools, never VS 2022. Output to a scratchpad log. Never
  pipe a build into `Select-Object -First N`: it kills ninja.
- **The usual set:** `loom_tests`, LoomCompute and Image (also with `--sole-queue`), Draw, View, Mesh, Async, Threads, Iterate, Handle, `ContentGpuTest`, `GpuPyramidTest`,
  `LoomTriangleTest --frames=120 --resize`, `ImGuiTest --backend=loom --frames=120 --resize`: about 10 s in total. `VideoEncodeTest` takes over a minute in Debug: run its scenarios in parallel (`--scenario=<name>`). Then OceanFft and
  PlanetView (`--frames=400`; PlanetView
  needs `--capture=<dir> --time-my=<t>`), and PlanetContinuumSphere (`--order=6 --span-my=3 --validation=full`).
- **Read-backs beside a live graph** use `tests/integration_tests/fixtures/DestroyAndWait`: a plain wait on a destroy runs its
  full timeout, because only `ResourceContext::Tick` reads the graph's timeline.
- **To measure another branch,** clone with `--shared` into the scratchpad and link the submodules with junctions. Remove
  each junction (`[IO.Directory]::Delete(link)`) before you delete the clone.
- **GPU timing A/B:** interleave the variants, wait for an idle GPU, compare the fastest runs, and check that the dispatch
  counts and the results are equal. Loom's timers are off in Release (`RHI_GPU_TIMERS_ENABLED`). Two GPU traces of one app can
  hold different passes: align them by shader sequence before you compare totals.
- **GPU-assisted validation:** `VK_LAYER_GPUAV_ENABLE=1` (RhiSystem README). It is slow.
- **Web tests:** `cmake --build build/emscripten --config Debug --target WebGpuLoomComputeTest WebGpuLoomImageTest
  WebGpuLoomDrawTest loom_tests` (`EMSDK` is set; no vcvars). Serve `build/emscripten/tests/integration_tests` with `python -m http.server` on 127.0.0.1, open
  `<Test>/Debug/<Test>.html` in the built-in browser, read `window.__ddTestPassed`, then the console. An exception in the
  browser stops the page: "not done" is a fail.
  **A hidden page gets no animation frames, so the test does not start.** Show the pane (`show_pane`, "preview"). In Chrome, open
  the `Debug/` folder listing, replace `requestAnimationFrame` with a `setTimeout`, and `document.write` the test's html.
  Plants can run at once, one iframe each: add a `<base href>` to the html that you write. `loom_tests` runs under node. Serve plants from the scratchpad.
- Look at the build's exit code before you trust the tests after it: a failed build leaves the old exe, which passes.
- `lldb` with commands on stdin gives stacks; `cdb.exe` does not start on this machine. Bash heredocs with quotes fail: write
  Python to the scratchpad.

## 4. State (2027-01-02, early morning)

**Staged, waits for her review: bindless textures, steps A and B** (`docs/agent-briefs/loom-bindless.md`, `docs/bindless-design.md`). Handles bound by name,
`ReadsByHandle`, `WaitForUpload`, LM128, LM605, LM711, and one read-only image layout in all of Loom. Tests: suites `Handles` and `ReadsByHandle`, `LoomHandleTest`.
- It needs RhiResources' layout change in `DescriptorTable.cpp` and RhiSystem's change in `DevicePlanner.cpp`. Both are that agent's, not committed, not in my staging.
- It needs Lodestone's D5 (not committed there) for `LoomTiles.slang`. She commits Lodestone on 2027-01-02.
- She asked me not to message RhiResources again: she does it herself.
- Not proven: that the submit has the wait of `WaitForUpload` (a plant that drops it is not seen), and that wait on a compute lane. Not run: msvc, WebGPU, PlanetView.

Earlier work is committed: `dfbff573` (`OpenParallel`, LM127) and `4b06c84c` (a full barrier when pass timestamps are on). This machine has an RTX 5080
now; older notes say 4080.

**PlanetGen uses `OpenParallel`** in five places of `SphereMgSetup.cpp`: set-up 3.39 -> 3.24 ms per step, same bits.

**The NVIDIA timestamp fault** (RTX 5080, driver 621.47; the same symptom on the older card in December 2026): the END timestamp of a pass, just before a
barrier, can stop the barrier from holding back the next dispatch. Our code follows the spec and validation is clean.
- The fix is in `RecordBatch` (`TimesPasses`): all commands, MEMORY_WRITE to MEMORY_READ | MEMORY_WRITE. All-commands stages alone do not help, and a
  top-of-pipe end stamp also hides the fault. A Record callback with its own timers has no such fix. Release has no timers.
- **Do not undo it or narrow it.** To see the fault without it: run four copies of `LoomComputeTest` at once (about 1 run in 7 fails).
- It costs about 1 ms of 18 ms per step in the sphere, so compare speeds in Release or Nsight.
- **With timers on, a barrier with too narrow a scope is hidden.** Test scopes with `PassTimestamps::Off` and in `loom_tests`.
- It was probably also why the `ADDRESSES` cases failed under GPU-assisted validation: with the fix, 6 of 6 runs are clean.
- She told NVIDIA in public, and may have a contact in devtech. A small standalone repro does not exist: offered, "not now".

**The web build is broken, not by us:** `foundation/src/system/OsRandomEmscripten.cpp` (`b3125d13`) calls `arc4random_buf`, which Emscripten does not have.
Step 4.1 needs it fixed first: tell her, or fix it with her yes. Because of it, `OpenParallel` has not run on WebGPU.

### 4.1 Next: the ocean on her phone

Her goal: OceanFft on a Pixel 10 Pro XL, in Chrome, through WebGPU ("OceanFft: the slideshow: the movie"). She left the choice of the next
step to me (2026-12-28). **My choice: the ocean's FFT in the browser, checked against the CPU.** It is the first WGSL ocean shader that runs, and
it replaces the FFT check that we deleted. If the water looks wrong on the phone later, it says at once whether the FFT is the cause.

1. **Unhook the simulation passes from Vulkan.** `OceanSimulationLoom.cpp` uses only the Loom builders. Its one tie is `GpuPyramidLoom.hpp`, for
   the mip chains (`GpuPyramid.hpp` includes `vulkan.h`). Make the passes build against `loom` alone, with the mip chains left out on the web
   (`OceanSimulationDeclaration::MipChains` can be null already, and `Foam` can be off).
2. **One graph, two tests**, as `LoomDrawPasses` does for the draw tests: a Vulkan test and a WebGPU test that run the real
   `OceanSimulationGraph` and compare Displacement and Derivatives (mip 0) with a double-precision CPU transform. The reference code is in git:
   `git show 0117ab07:tests/integration_tests/OceanFftTest/main.cpp`. Take the reference and the comparison, not the harness. N = 256 and 512 on
   the desktop, 256 on the phone, with and without wave operations. Plant faults in both.
3. **Run it on the phone** (she must plug it in). Then bring her the plan for the next piece.

After that, in rough order, none approved: the `wgsl` cook of the whole bundle, the pyramid (named levels, at most 4 per dispatch), ColorPipe's
composite, the web shell of the app, ImGui, a phone tier of settings.

**Shader facts:**
- The shader step is done (`0117ab07`). All 11 web modules cook for `wgsl` and pass Tint: `docs/picture-check/cook_wgsl.py`. Not in the 11:
  `NvproPyramid` (array of storage textures), `ImGuiDraw`, `OceanSurfaceMesh` (no mesh stage in WGSL), `Nv12Conversion`, and
  `OceanAtmosphere` (nothing uses it). No WGSL ocean shader has run yet.
- The wave axis is off for `wgsl` in Quadtree and SceneTemporal, because their wave paths diverge (`docs/picture-check/pin.toml`). It goes into the
  policy files with the `wgsl` target. Quadtree needs `spirv` and `wgsl` in ONE cook: its inert claim needs a target that measures the axis.
- A cooker from our native tree has no Tint (`TargetValidatorUnavailable`). Lodestone's own build has it, and the emscripten tree uses that one:
  `../Lodestone/build/ninja-clang-cl/tools/cooker_console/RelWithDebInfo`.
- A `wgsl` variant that writes `rg16f` (SeaStateMask, OceanRender) records `texture-formats-tier1`. The device stage must ask for that feature
  (Wanted), and Loom's `Supports` callback must pass it.
- `BindingGroup` on `wgsl`: 3 groups at most beside module scope.
- Unused shaders: `QuadtreeUpdateCS` and `QuadtreeBuildIndirectArgsCS` (offered to delete, no answer), and the unfused FFT
  (`OceanTickCS`, `IfftRadix4CS`, `OceanResolveCS`: keep, the FFT test can compare them with the fused kernels).
- **Lodestone:** read `../Lodestone/USAGE.md` in full and ask its agent before you suspect a bug. Never edit it or its Slang. Its L1, L2, L4,
  L5 work and the `rg16f` Slang patch were not committed on 2026-12-28. Our build compiles that checkout: look at its `git status` before a build.
- **Picture check** (`docs/picture-check`, not tracked): `shots.py <folder>` captures three seas as raw targets in about 10 s, `shotcmp.py <a> <b>`
  compares, `before1` is the baseline. Two launches give the same bytes. Foam needs the GaleFoam sea with choppiness 1.8 (from her).

**Phone facts** (PowerVR DXT-48-1536, Android 17, Chrome 159, no flags; the three Loom web tests pass, 2026-12-27):
- 1,024 threads per group, 32 KB of group memory, 8 storage textures, 128 MB storage bindings. The FFT at 512 needs 48 KB, so it cannot run;
  256 needs 24 KB at most. It has `shader-f16`, `subgroups` (32 to 128), `subgroup-size-control`, `timestamp-query`, tier 2 formats, ASTC. It has no
  multi-draw. The canvas wants `rgba8unorm`; ours has another format, and Chrome warns of an extra copy.
- Pass timestamps land after the work queued behind the pass. Her decision: one time for the whole frame on this GPU (`CanTimePasses`, vendor
  `img-tec`). To test that on a desktop, make `GPUAdapterInfo.prototype.vendor` return `img-tec`.
- **Never queue unlimited GPU work there:** it hung her Chrome once. The web `Tick` honours `FrameSlots` since then.
- Roadmap, her yes, after OceanFft runs there: a profiling mode that waits for the GPU after each pass, spread over several Ticks.
- How to run: `adb` is `Google.PlatformTools` from winget (under `%LOCALAPPDATA%/Microsoft/WinGet/Packages` if PATH is old).
  `adb reverse tcp:8791 tcp:8791`, `adb forward tcp:9333 localabstract:chrome_devtools_remote`, open the page with
  `am start -a android.intent.action.VIEW -d <url> -p com.android.chrome`, then the DevTools protocol (Python `websockets`, `origin=None`) for the
  console and `__ddTest*`. List only our `localhost` tabs: the port shows all of hers.
- The older plan and the phone pitfalls: `docs/velox-integration-plan.md`, sections 4 and 5. `WebInputSource` (`modules/WebPlatform`) is the web input.

### 4.2 What Loom has

All six Compile stages, paths, runtime keys, `BindByName` and tags, groups, `AddIterated`, rings, `RunIf`, mesh draws, memory aliasing, async
compute, NV12 views, `BindArray`, mip chains (`gpu_pyramid_loom`), debug modes, the shader binary cache (off: no gain over NVIDIA's own),
`Graph::Write`, device addresses, `SoleQueue`, buffer `Supply` with a wait, `CancelTrigger`. WebGPU: compute, `LoomFrame`, draws (indirect count
too), Record passes, pass times, canvas and offscreen targets. The README covers each.

**WebGPU, still open:**
- `RunIf` has no WebGPU equal, and Realize refuses it. Bring her the fork: keep that, or zeroed indirect arguments. Views and texture arrays
  are not built.
- A pass with params in both stages is LM302 on WGSL. A blend over a target that the same pass clears is LM503 (open, for her).
- Not tested: a depth image that Loom binds (needs `texture_depth_2d`), a Record pass that reads a history ring or loads a frame target,
  vertex buffers.
- Two browsers on this machine. The app's browser is the baseline: `timestamp-query`, no multi-draw. Her Chrome
  (`enable-unsafe-webgpu`, through Claude in Chrome) also has the experimental multi-draw. A timer test needs a real dependency between its passes.

**Device addresses, traps:**
- Bind finds the address blocks from the resource list of the VARIANT, not of the module.
- The graph's own buffers never change epoch: a feature that recreates one must revisit `ObjectCanChange`.
- Cost: 0.1 to 0.6 us per dispatch. On 287,185 small dispatches 5.4 %, and 2.5 % with shared slices. No gain from shared descriptor sets, dynamic
  offsets or hot fields first. Push constants not tried (needs Lodestone).

**The content compiler:** its requests are committed, and it uses `CancelTrigger` (`cf28d1e7`). Still open:
- `SphereGpu.cpp` submits to the general queue itself, so PlanetGen cannot use a `SoleQueue` yet.
- `GpuBatch` makes one graph per shape, so it can pass the four-timeline limit.
- Not tested: a supplied row that each lane first uses in a different frame.

### 4.3 Later, only when she asks

**A smarter barrier planner. She is certain that we want it in one or two months (said 2027-01-01), when more draw and compute code comes together.
Not yet: wait for her word, and bring it up when a graph has many passes that could overlap.**
- **The idea:** `RecordBatch` merges the buffer barriers of a batch into one global barrier, but `PlanBarriers` tracks each resource alone. So a pass that rewrites
  a buffer of the last Tick gets a barrier, though an earlier one in this Tick already covers that old use. Drop a batch when every conflicting access
  is older than the last barrier that covers its scope.
- **The prototype:** `docs/loom-smarter-barriers-prototype.patch` (not tracked by git, made against `4b06c84c`, `PlanBarriers.cpp` only). It is measuring code,
  not code to ship: switches from environment variables (`LOOM_EXP_GLOBAL=1` turns it on), static state, and it claims coverage only for compute
  storage accesses. It does not handle async lanes, and it keeps every batch with a layout change or an alias takeover.
- **Measured in the sphere, order 8:** 17,123 -> 15,828 barriers (MgSetup 66 -> 30 per Tick, V-cycle 50 -> 50), 17.9 -> 17.6 ms per step, same bits. To skip
  only the repeated reads (PlanetGen's "part B") removes 33 and gains nothing.
- **Keep each barrier as narrow as it is now.** `DrawIndirect` with `IndirectCommandRead` added to every barrier cost 1.4 ms per step, about 2 us each.
  `UniformRead` is free.
- **A limit:** every barrier waits for all earlier compute, so a long pass still cannot run beside a chain of dependent passes. That needs split barriers.
- **Also tried:** edges from the hazards of a sequence, in place of its chain: 489 -> 399 levels, same results, but `GalInvertCS` still ran alone at the end.
  It is a complement to `OpenParallel`, not a replacement.


1. **Group data** (`Graph::Set` for the plain data of a group): lifts LM313, her decision to refuse for now.
2. **Bindless, still open** (textures and samplers are done, see section 4): bindless buffers, a handle that Loom itself writes into an app's buffer (it would
   lift LM128 for rings and OfTarget images), the typed heap profile, and conversions of existing passes. No speed gain is measured or promised.
3. **`AddIterated` body form** (`build(SequenceBuilder&, const Iteration&)`): removes the `% N` tricks for 2 and 3 pass bodies. No answer yet.

**Small, mine:** Loom's comments say that a `Failed` row stops a pass "for good" (`FramePlan.hpp`, `DecideRuns.cpp`, LM702). It stops it until the
next `Supply`. I told her that I would fix the wording. In what she reads, say "slot", not "row": "row" always trips her up.

**Closed. Do not raise again:** the CPU cost of Tick (measured 2026-12-22: 4.5 % of one core in the sphere simulation; she is not
concerned about it), a cached barrier plan (she refused the risk), retiring `ResourceLifetime`.

**Reported to her, not ours to fix:** Lodestone fails a cook with `HostTypeLayoutConflict` when two modules have module-scope
buffer aliases with different names (binding groups avoid it); `cpu_runner` stores a run and exits 0 even when the app fails.

## 5. Decisions that still constrain the code

Settled designs are in the README. These are the rules that a change can break by accident:

- **Core links no RHI** (`bootstrap_assert_no_rhi` on `loom` and `loom_tests`). Backends own Realize, barriers,
  descriptors and submit. `RecordContext` is per backend.
- **Run order is level-major** (Kahn levels, then declaration order); one barrier batch per level boundary plus a
  frame-start batch. Passes in one level have no hazard (LM502 guarantees it).
- **Data-flow edges exist only for a row with one writer.** Two writers need explicit order (anchors, sequences), and
  so do their readers. Whole-image views share their parent's row, so two passes writing two planes need anchors.
- **`Previous` reads get no edge and no hazard check:** history copies are separate memory (rings). Never alias a
  history copy. `BindFrameStart` is the explicit "read before this frame's writers" form (LM506).
- **Persistence:** contents persist when any writer's run policy is not `EveryFrame` (LM503 uses this). `ResourceLifetime` stays, required and
  explicit (her decision): an EveryFrame read-modify-write buffer, as in PlanetGen, fits no inference. Inference may add persistence, never remove
  it, and only `Frame` resources alias.
- **Skips:** strict whole frames by default; `PipelinePending`/`NotCreated` propagate (Q3g). No "render as pipelines
  arrive" mode (persistent state drifts). Startup gates on `Ready()`.
- **Paths:** chosen once per device, before Freeze. Inputs are path-local; outputs (`Produces`) are the contract.
  Shader-only differences are Lodestone capability axes, not paths.
- **Pipelines:** one compiled entry per equal description (`==`, no hash, no cache across recompiles) until her
  pipeline-shape design. Pipeline creation is to move onto foundation's `Scheduler` as coroutines after the ISA cache
  (her direction); the per-graph thread is short term.
- **Bind:** an explicit `Bind` always wins over `BindByName`. Access priority: `Bind` modifier, then `Access:` tag,
  then reflected. `BindByName` resolves at Freeze; names with no key finish in the Bind stage (which therefore takes
  the `FrozenGraph` mutably).
- **WebGPU:** Loom ends its shared compute pass around a Record callback. No native Dawn build. The baked render pipelines are private to the
  backend. **Never raise a Vulkan `VkPipeline` path, or one pipeline shape for both: she calls it the third rail.**
- **WGSL params stay a uniform buffer** until Slang can put entry-point params in immediates. Her decision: we write the Slang patch as an upstream PR, and
  Lodestone carries it (`Lodestone/docs/slang-issue-wgsl-entry-point-immediates.md`). That is Lodestone's work.

## 6. Open items

**PARKED, HER ERGONOMICS (2026-12-04, from writing CdlodLoom herself):** the builder surface grates on her. Weigh this in every new Loom API, and do a
grilling round on the whole surface when she asks, not before.
1. Lambda builders: she wants scoped RAII objects (`loom::DispatchPass pass = sequence.Dispatch(...)`, commit at scope end; `for (Iteration it :
   sequence.Iterate(...))`). `OpenGroup` and `OpenParallel` already have that form. Builders never fail, so a commit in a destructor is safe; a count of open passes
   stops interleaving. Lambda-heavy render graphs have burned her in production.
2. Params: a `Params<CookProfile>` type to find and alias per entry point, plus a `ParamsKey` per use ("death by a thousand annoyances").
3. `Bind` and `Import` do not feel natural. She does not know yet what shape she wants.

**PARKED (her call, 2026-12-22): memory accounting per graph.** How much memory each graph uses, by component. For accounting, not for speed.
- CPU: a mimalloc heap per graph, as `FrameHeap` (`foundation/async`) does it: compiled data, runtime state, `HostRows`. `std::vector` uses the global
  `operator new`, so it needs an allocator or a bound heap around Compile and Realize, and the compile thread allocates too.
- GPU: needs no heap, so it can come first: persistent buffers, history copies, `HostCopies`, params and LoomFrame buffers, alias heaps
  (`AliasLayout::HeapBytes`). An image needs its size from Vulkan. Report imports apart: the app owns them.
- Output: a snapshot struct for the agent tools and a panel, beside `ExplainAliasing()`.

**PARKED (her call, 2026-12-04): subgraph instances via a key scope**, for two CDLOD terrains, shadow cascades or a second view. Today: make each key with
`FromName` under an instance prefix, and return a struct of the keys, as `DeclarePingPong` does. The helper, when a second user wants it (about a day):
`const loom::KeyScope s = graph.OpenScope(instance);` with `s.Buffer("Nodes")` and so on, and the scope as the `BindByName` prefix. No change to Freeze or
Order. Not for materials: an instance there is a record of parameters, drawn by one pass.

**DEFERRED (her call, 2026-12-04): descriptor sets by frequency, with sequence defaults.** For the binding design, not for speed:
binding is about 9 % of a small CPU cost, and shared sets gave no GPU gain (2026-12-25). State that belongs to a sequence or to
the graph is stated per pass today.
- **Convention:** set 0 = the graph's frame-common globals; set 1 = the sequence; set 2 = the pass. WebGPU's `maxBindGroups` is 4.
- **Step 1, Realize (mechanical):** dedupe set layouts by content, so that a bound set survives a pipeline change.
- **Step 2, Bind (her design):** who owns each group. Set 0 has one layout in the whole graph; set 1 binds the same keys in each
  pass of a sequence; a diagnostic for each rule. Open: owner by index or by a tag; a pass outside any sequence; a history
  ring or a frame-slot instance in a shared set.
- **Steps 3 and 4 (mechanical):** shared sets per frame and sequence instance; the recorder binds only from the first set that
  changed, and a Record pass clears its memory.
- **New API:** graph-level binds for set 0; binds and pass defaults (policy, queue) on `SequenceBuilder` for set 1.

**Smaller items, her call:**
- A checker for the one gap in sync validation: a missing barrier between compute dispatches shows only as wrong data.
- Startup waits are left in `FoamMaterial::Load`, `SphereGpu.cpp` and `ErosionGpu.cpp`.
- Cold shader compiles take about 6 s on Loom's one compile thread.

**Features not built (roughly her order):** split barriers; per-plane barrier state for views; views in paths; image poison and a
GPU test of image aliasing; `BindPrevious` on imports; a frame-start form for Record `Uses`; `DrawIndirect` byte offset;
Loom-owned persistent buffers with initial data and Reset (hers); Realize checks (frame-target format against the fragment
output, AtRealize group counts); image `Format` and `Layers` derived from the shader (Lodestone C31); typed entry points and
indexed key families (`docs/loom-planetgraph-ergonomics.md`).

**AMD session (she swaps in her 6900 XT once, for many probes):** image and descriptor layouts (NVIDIA ignores them; the
validation layer does catch wrong ones), the depth write-to-read dependency alone, one GPU-AV run, the cost of device addresses.

**Lodestone stubs:** `PrefersCapableValue` until C25; the `SameAs:` tag until C27.

**Raw Vulkan in `loom_vulkan`, because RhiSystem has no form for it:** indirect draws, dynamic state, barrier batches
(`RecordBatch`). RhiResources copies refuse multi-planar images.
