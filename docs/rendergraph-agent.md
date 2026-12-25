# Render graph agent: handbook

The working state of the agent that works with the author on Loom (`modules/RenderGraph`). Compacted 2026-11-30 from
1,688 lines; the full old file is `docs/rendergraph-agent-archive-2026-11.md` (history, grill transcripts, old
plans). Keep this file short: add a fact when you learn it, delete it when it stops being true, and move finished
history to the archive instead of growing the log.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell (the agent has no clock; it sees only date-change notices).
2. `CLAUDE.md`, `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
3. `modules/RenderGraph/README.md`: the module map. It is the reference for how Loom works; this file is the state.
4. This file. Then `git status`: she edits and commits between sessions, so the code may be ahead of this file.
5. Only when needed: `docs/rendergraph-api-spec.md` (the design record; section 9 is the build order),
   `../Lodestone/docs/loom-lodestone-guide.md` (sections 2.1-2.4 and 6, for Resolve and Bind),
   `docs/review-queue/loom.md` (bundles waiting for her review), `docs/rendergraph-commit-notes.md`.

## 2. How we work

- **Roles (since 2026-11-19):** the agent implements Loom; she reviews, stages, commits and makes the design calls.
  Bring each design fork as a question with a recommendation and the reason. She reserves some design work (below).
- **She ports applications to Loom herself** (OceanFft since 2026-11-24, to learn the API well enough to instruct
  other agents). Do not edit `applications/OceanFft/loom/OceanGraph.cpp`. Teach and review: outline questions, she
  answers, the agent corrects each wrong part and lets her answer again.
- **Her design areas:** the pipeline shape (Vulkan shader objects and WebGPU baked pipelines without hobbling either),
  Loom-owned persistent buffers with initial data (touches the RhiResources transfer boundary), vertex formats,
  debug taps, and anything in RhiResources' transfer/streaming/bindless/BDA work.
- **Never commit. Never touch the git index** unless she asks (she asked once, 2026-11-28, to stage bundles 2-4).
- **Review queue:** every finished change gets a bundle in `docs/review-queue/loom.md` (commit message, files,
  verification, what is not covered). She may merge bundles into one commit.
- **One builder at a time.** Other agents (RhiResources, PlanetGen, Bootstrap, Lodestone) share the build trees.
  Coordinate through messages before a long build; the RhiResources agent once held the slot for a day.
- **Cards** (study phase, later): system cards follow `docs/study/card-prompt.md`. Open files, not imported as far as
  known: `docs/study/loom-resolve-cards.csv`, `loom-resolve-cloze.csv`, `loom-bind-cards.csv`. A file she has
  imported is closed; write new cards to a new file.
- **Pitch:** she is a senior GPU engineer missing some textbook vocabulary, not foundations. Connect algorithms to
  hardware and to code she has built. Blunt and specific beats reassuring.

## 3. Standards and tool lessons

- **A test passes** only with exit 0 and zero `Validation Error` / `VUID` lines (OBS's layer is the one known false
  positive; see CLAUDE.md).
- **Every test proves it can fail:** plant the fault, see the test fail, restore byte for byte, touch the file (a
  restore with the old mtime makes ninja skip the rebuild; PowerShell `Copy-Item` keeps the old mtime).
- **Both presets after any header or CMake change.** Build from `cmd /c "<vcvars64.bat> >nul && cmake --build ..."`
  with `C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat` (VS 18, never
  VS 2022), run from the repo root, in the background, output to a scratchpad log. Rebuild the other preset before
  running its tests (a stale binary failed once).
- **Stale PCHs after an MSVC toolset update** ("Version differs in precompiled file"): delete that configuration's
  `cmake_pch.cxx.pch` files in the tree.
- **Never cut a file by `index()` of a name that also has a forward declaration** (it duplicated 1600 lines of
  Tick.cpp once; restore from the index with `git show :path`).
- **Never pipe a build into `Select-Object -First N`:** it kills ninja mid-build. Write the output to a file first.
- **Build explicit targets.** The usual set: `loom_tests`, `LoomComputeTest`, `LoomImageTest`, `LoomDrawTest`,
  `LoomTriangleTest` (`--frames=120 --resize`), `LoomViewTest`. Web: `cmake --preset emscripten`, then
  `WebGpuLoomComputeTest` and `WebGpuLoomImageTest`, served by `python -m http.server` on 127.0.0.1 and run in the
  browser pane.
- **Scripts:** Bash heredocs with quotes fail; write Python to the scratchpad and run it. Python writes with
  `newline=''` (it is Windows Python). Run executables by full path from `subprocess`.
- **PlanetGen's batch path enables validation only for `--verify`;** `--validation=full` and `--self-verify` run with
  no layer.
- **GPU-AV on shader objects works only through `VK_EXT_layer_settings`** (`gpuav_enable` beside `validate_sync` in
  `Instance.cpp`); the env var is ignored once the app chains layer settings.
- **Diagnostic severity:** Freeze's `MakeDiagnostic` and Bind's `MakeBindDiagnostic` use the catalog severity (since
  2026-12-04). Order builds its `Diagnostic` by hand and sets `Severity` itself.
- `AddEdge` has a default argument: her deliberate exception, not a rule.
- VS Code search skips the gitignored `docs/`.

## 4. State (2026-12-24)

**Cost of device addresses, measured 2026-12-25 (BARKBOX, PlanetClimate o8 two_island, 287,185 identical dispatches, GPU timers,
fastest of 3 or 4 interleaved runs). Slice sharing is BUILT (2026-12-25, she approved; not staged): core `src/runtime/AddressSlices`,
5.4 % without it, 2.5 % with it. Not measured on the laptop.** Addresses cost 5 % against bound buffers:
a fixed 0.3 to 0.6 us per dispatch, so only tiny dispatches notice. The laptop's two traces hold different passes: align them
by shader sequence before comparing (the "+8 to 10 %" was partly different work; aligned it is about 5 %).
- The blocks are in VRAM (memory type 4, device-local and mapped): not a PCIe cost.
- Shared slices (an unread field is a wildcard, so passes with compatible blocks share one): 2,312 slices become 161, cost 2.4 to 3 %. BUILT.
  Rows that can change epoch (imports, host-written) keep one slice per frame slot; the graph's own rows share across slots.
- Inline uniform blocks: the same gain, but a 256 B limit per block. Both together: 2.2 %.
- No gain: shared descriptor sets, dynamic offsets, and hot fields first in the group.
- Not tried: addresses in push constants (needs Lodestone; ScalarLevel + ScalarCross is 256 B or more today).
**Session 2026-12-24: buffer device addresses (brief `docs/agent-briefs/loom-device-addresses.md`, her three decisions in its
section 9). BUILT, not staged, not committed. It stops after the GPU scenario, as the brief says.**
- **Names (can land alone):** `BindingNameOf` returns the qualified name ("block.field") as a string, and compares go
  through `MatchesQualifiedName`. The C26 stub is gone. A tag with no `:` is a label. This repaired `PARAMETER_BLOCK`.
- **Bind:** `bind/AddressBlocks` classifies the uniform buffers (`PassLayout::Blocks`). It reads the resource list of the
  VARIANT, not `EnvironmentView::Bindings()` as the brief says: another variant can have another layout at the same
  placement. New: LM313, LM314, LM315, `BuiltInBinding::AddressBlock`, `BindingSlot::BlockBytes`. A BindByName name that
  is a block only on another profile is found exactly: `ModuleView::Bundle()` opens the other environments (miss path).
- **Vulkan:** `vulkan/src/AddressBlocks` (its own file, because Realize.cpp is large). `RealizeError::DeviceAddressesUnavailable`
  asks `ResourceContext::DeviceAddressesEnabled()` (the RhiResources agent added it at her request; it is in their staged
  bundle, so that bundle must be committed first).
- **Lodestone problem found:** two modules in one cook that both have module-scope aliases with different names fail with
  `HostTypeLayoutConflict` on `globalParams`. A PlanetGen conversion meets this at once. Groups avoid it.
- **Next:** `Erosion.Pass.StreamSolve`, then `MarkerTileSortAndP2GCS`; the PlanetGen agents convert the shaders.
- Rule for tests here: a plant must never dispatch to a bad address. I BROKE IT ONCE (2026-12-24): a plant gave the addresses
  stride 0 but not their block, so the other set instances read zeros and the GPU faulted. Before a GPU plant, work out what
  every set instance reads. The safe plant is a wrong copy of the right buffer (plants.py I: the ring copy never moves).
- She said on 2026-12-24 that no other agent builds in this repo at the moment, so no message before a build.


**Session 2026-12-21, deferred task 1 (not committed by me; check `git diff --cached`):**
- **`Graph::Write` (host-written rows), built as she approved.** A declared buffer with `CpuAccess::Upload`. Core
  `HostRows` (`include/HostRows.hpp`, `src/runtime/HostRows.cpp`): the contents, and per frame slot the count of leading
  bytes that the slot has not seen. Vulkan: `GraphImpl::HostCopies`, one persistently mapped buffer per frame slot,
  flushed by `FlushHostRows` just before `WriteDescriptors`; `FutureOfCopy` returns the current slot's object. WebGPU:
  one buffer, `Queue::WriteBuffer`. New: LM126 (Upload with history or a NoHistoryAction), LM508 (a pass writes an Upload
  buffer), LM708 (bad Write, once per key). A row is Pending until its first Write, so `Ready()` waits for it.
- Two old Order tests let a pass write an Upload buffer; they now use an import and an OnTrigger writer.
- **RhiResources (shared):** `PersistentlyMapped` buffers now require host-coherent memory, because nobody flushes them.
- **The old handbook claim "startup waits are not needed" was half right:** the wait also gave the app the handle it
  destroys. The apps now read the handles back from the graph before `graph.reset()` (`GraphImportsOf`, `ReclaimFrom`,
  `ReclaimGraphImports`).
- **Apps converted:** PlanetView (PlanetGraph, PlanetSky, TerrainLoom, main) and OceanFft (`OceanGraph.*`, main; she
  approved my edit of it, for this change). No `Wait` before `Supply` is left in either. `FoamMaterial::Load` and the PlanetGen
  graphs (`SphereGpu.cpp`, `ErosionGpu.cpp`) still wait: not in this task.
- **Verified, clang-cl Debug, OBS off, 0 validation lines:** loom_tests 370, LoomCompute (new `HOST_WRITES`, plain and
  poison), Image, Draw, Async, Mesh, Iterate, View, ContentGpu; PlanetView 400 frames and OceanFft 400 frames. Plant
  (Write marks slot 0 only) fails `HostRows.EachSlotGetsEveryWriteItHasNotSeen` and `HOST_WRITES`. PlanetView frame 300,
  old app source against new: at most 1 code value apart, as two old runs are. The GPU test found a real bug: the
  non-const `FutureOfCopy` overload did not know host rows. NOT run: msvc, a WebGPU run, startup or frame timing.
- **Not ours, found on the way:** `check_engine.py checks` fails 6 PNG capture checks on OceanFft Debug, and the
  2026-12-14 exe fails the same 6. PlanetView overexposes the planet from 15900 km, before and after.
- `build/emscripten` is configured again; `loom_webgpu` and `WebGpuLoomComputeTest` compile. No WebGPU run of Write.
**Session 2026-12-19 (COMMITTED by her: e9f3cf91, 1b0320a6; she then split SphereGraph.cpp and the erosion code):**
- The shader binary cache IS committed (she said so). Notes below that say "not committed" are stale.
- Her 083b45c8 removed `std::optional` from `FromName`. I fixed the callers it broke (ErosionGraph.cpp:122,
  test_runtime.cpp) and the dead checks (SequenceBuilder `iterationKey`, GpuKind.hpp, GpuBatch.cpp image keys).
  `GpuBatch.cpp:247` (`node.Pass` is still an optional field) left as is.
- **LM125** (new): Freeze `CheckRuntimeNames` reports a `FromName` name that is not Module.Name; `Resource` names it,
  no source line (kept `<source_location>` out of LoomKeys.hpp). I REMOVED her `assert` in `KeepKeyName` so the
  Debug test can run; told her, she may want it back.
- **Unused rows skipped** (new): `CompiledData::UnusedRows` (`compile::MarkUnusedRows`, after ComputeSpans): a
  declared buffer/image with no pass use, not a BindArray element, `CpuAccess::None`. Vulkan and WebGPU Realize make
  no object, set Readiness Complete, keep empty history-copy entries; `TargetOfImage` returns -1 for it. Before this,
  usage 0 failed Realize (VUID-VkBufferCreateInfo-None-09500, "graph did not become ready").
- Tests: `RuntimeKeys.ANameThatIsNotModuleDotNameIsLM125`, `ADeclaredRowThatNoPassUsesIsMarkedUnused`; plant
  (both calls removed) fails both. clang-cl Debug: loom_tests 364, LoomCompute/Image/Draw/Async, ContentGpu clean.
  NOT run: msvc, the WebGPU build.
- **SphereGraph cleanup (her file; she asked):** SmoothEdot and FlexureStep are DeclarePingPong + AddIterated;
  PtBatch (`Sphere.PtIter`, % 3) and Channel (`Sphere.Channel`, % 2, parity over two `StateSet`s) are AddIterated;
  ForearcDilate is AddIterated over plain `DilateA/B` (DilateB only for 2+ passes). Denude fix: no dilation pass
  writes `OceanStateScratch` now, so DenudeSink/Deposit always read OceanStepCS's undilated margin flag
  (`HasOceanNeighbour`, Ocean.slang). Old code gave them the dilated flag when the pass count was even (o9+).
  Proof: Release o6 30 My and o8 10 My `--dump-raw` bit-identical to a HEAD baseline. o9 not run.
  Left: FlexureSweeps forced even (changes numbers if removed; her call); Arc chain parity trick.
- **Loom gaps SphereGraph showed (design fork for her, not started):** (A) a ring cannot adopt existing keys, mix
  lifetimes, or take an outside first source; (B) AddIterated is one pass per iteration, so a 2-3 pass body needs
  `% N` and rings then step per pass. Recommendation: an AddIterated body form
  (`build(SequenceBuilder&, const Iteration&)`, ring steps once per iteration) first, then a ring "adopt keys" overload.
- Other SphereGraph antipatterns still open: `makeKey("Sphere.X")` runtime keys for literal names (use constexpr
  PassKeys); duplicate helpers `addByName`/`addMarkerPass`; `DeclareSameSizedPersistentBuffers` imports (misnamed);
  debug copies inside BicgIterGroup (PauseGroups?).

**Deferred tasks, in the order I proposed:**
1. DONE 2026-12-21: the apps' blocking waits before Supply, and `Graph::Write` (above).
2. DONE 2026-12-22: Tick measured (below). **CPU cost is CLOSED (she said she is not concerned about it at all, and
   the numbers agree). Do not propose CPU work on Tick again** unless a profile of a real app shows a problem. The
   per-segment work lists and the "TODO-SOON" note below are dropped with it. Descriptor sets by frequency stay open as a
   binding design, not as a speed item.
3. The AddIterated body form (gap B), if she says yes.
4. WebGPU parity step 6, then planet renderer features (her priorities, 2026-12-22).

**Tick measured 2026-12-22 (clang-cl Profile, uProf; staged Graph::Write code):** PlanetContinuumSphere o8, 100 My, same
arguments as run 24 (2026-12-17): `loom.tick` 4.53 % of one core (run 33) against 4.60 %. The GPU takes 44 ms per step.
PlanetView, 3000 frames: 54 and 74 us per frame in two runs (the noise is that large). The old baseline (runs 15/16)
used PlanetGenLoom, which no longer exists. `cpu_runner` stores a run and exits 0 even when the app fails: check the
app's own output (runs 25 to 28 are invalid, the sphere graph never became ready).

**2026-12-22, from her review of Graph::Write:** `FutureOfCopy` has no `const_cast` now (`FindFutureOfCopy`, a template on
the graph type). She does not want `const_cast`. Verified clang-cl Debug, 0 validation lines: loom_tests 370, Compute,
Image, Draw, View, Mesh, Async, Iterate, ContentGpu. Unstaged at the time of writing.
**DONE 2026-12-22: the slow Loom GPU tests.** A destroy waits for each registered consumer timeline, and only
`ResourceContext::Tick` reads those, so a test that blocked on a destroy while its graph lived always ran the full 5 s.
New fixture `tests/integration_tests/fixtures/DestroyAndWait.*` ticks while it waits, and a destroy that does not finish
fails the test: use it for each read-back beside a live graph. ContentGpuTest does not wait: it ticks after the submit,
so its destroy waits for a next submit that never comes. Times, Debug: LoomCompute 175 -> 0.6 s, ContentGpu 50 -> 0.4,
LoomAsync 46 -> 0.7, LoomImage 25 -> 0.5, LoomDraw 20 -> 0.4, LoomView and LoomIterate 10 -> 0.4. Same output lines.

**DONE 2026-12-22, her rules: the Vulkan `Tick.cpp` is split** (she committed Graph::Write as 521c17ce first; the split is
not staged). `vulkan/src/tick/`: Targets, Polling, Uploads, Submit. `vulkan/src/record/`: Barriers, Passes,
RasterRecording, RecordContext.cpp. One header per source file (she does not want one header for many files); the README's
Tick steps name the file of each step. Moves only: a script proved all 71 functions identical, and it failed on a plant.
Verified clang-cl Debug, 0 validation lines: the nine Loom programs, GpuPyramid, LoomTriangle (`--frames=120 --resize`),
PlanetView and OceanFft (400 frames each). NOT run: msvc, Release. Older notes that say `Tick.cpp` mean these files.
`Realize.cpp` (1,448 lines) is next in size: raise it with her before a large addition.

**Found and FIXED 2026-12-22 (she approved; not staged): her split (49686636 or de7e93f6) broke PlanetContinuumSphere.** `SphereMgSetup.cpp`
`ImportAndDeclareLevelBuffers` uses `sizes.CellF1` (level 0) where the old code used `f1` (this level's cells * 4), so
every coarse level import is LM701 and the graph never becomes ready. Fix applied:
`const int64_t levelF1 = cells * static_cast<int64_t>(sizeof(float));` in the level loop, and `levelF1` for the 15
`sizes.CellF1`. With it, o6 5 My prints the same results as the 2026-12-19 Release exe, 0 validation lines. The failure was
silent because `sphere_main.cpp` does not call `PrintDiagnostics(sink)` when `CreateSimResources` fails (suggested to her, not changed).

**Built and committed:** spec steps 1-7 (Freeze, Resolve, Bind, Size, Order, Layout, `Compile`; `DecideRuns`,
`PlanBarriers`, `ParamsStore`; `loom_vulkan` compute, images, history rings, Draw and Record passes, frame targets,
`LoomFrame`, resize); aliasing v1; path lists and `GatherDeviceNeeds`; async pipeline readiness; runtime keys;
`Supply` with a `GpuWait`; NV12 plane views; `BindByName` and binding tags; pass groups, `AddIterated`, rings,
`StaticParams`, `TriggerKey` (LM706/707), `PauseGroups`; debug modes (43f08377); the barrier fix (f84a992c: a
barrier for every read after a write; the VisibleTo skip was legal by the spec, but the NVIDIA driver did not honor
it). The README is the reference for each.

**RunIf (GPU-predicated passes), COMMITTED by her in b96994b3 (2026-12-09).** Her forks: skipped persistent writers allowed, history writers refused (LM507);
pass form and `PassGroupScope::RunIf` (passes added after the call); a missing extension fails boot (Required need)
and Realize (`RealizeError::ConditionalRenderingUnavailable`); timer scopes stay outside the block. New: LM122 (Record
pass), LM507, `BufferUse::Predicate`, `PredicateSense`, `bootstrap::DeviceCapability::ConditionalRendering` (Bootstrap
and BootstrapVulkan edits, small). Tests: `test_predicate.cpp` (11), LoomComputeTest `RUN_IF` (plant: swapped senses
fails). Verified msvc + clang-cl Debug: loom_tests 332/332, bootstrap 59, bootstrap_vulkan 16, LoomCompute, Image,
Draw, Iterate and View clean. Not covered: a predicated DRAW on the GPU; the indirect fallback (WebGPU parity).
README section "GPU-predicated passes (`RunIf`)"; plan record `docs/loom-conditional-rendering-plan.md`.

**loom_webgpu:** compute and images run. Not yet: Draw, Record, frame targets, `LoomFrame`, MDI, one params write per
Tick, timestamps, RunIf (WebGPU parity step 6). The WebGPU build has not run since the groups/AddIterated work.

**Users of Loom:** OceanFftLoom (her port: `OceanGraph.cpp`, `CdlodLoom.cpp`; do not edit `OceanGraph.cpp`), PlanetGen
(`PlanetGraph.cpp`, the sphere graph; converted to groups, AddIterated and rings). PlanetGen's convergence stop is
RunIf's first planned user.

**Mips shape B, BUILT 2026-12-09, not committed** (she said yes to the three questions). `gpu_pyramid_loom`
(`modules/GpuPyramid/loom`): `pyramid::LoomMipChain` (caller-owned; borrows a `MipGenerator`; one `MipTarget` per
object, kept until the chain dies, because a resized-away object can still be in flight), `DeclareMipChain(RecordBuilder&)`
(for paths, groups, or a plain graph with anchors: the chain is a second writer, LM502) and `AddMipChain(SequenceBuilder&)`.
`RecordContext::ImageInfoOf` returns the object's `ResourceDescription`. The callback adds one barrier (compute,
no access -> compute sampled read), because Loom's Storage use makes mip 0 visible to storage reads only. A plant
without it still passed sync validation, so that barrier is spec reasoning, not test-proven. The chain needs sampled
usage on the image: a Loom-created image gets it only if some pass samples it (Realize derives usage from uses);
the chain reports that in `Error()`. GpuPyramidTest has two Loom cases (paint copy -> chain -> readback copy, as one
sequence). Verified msvc + clang-cl Debug: GpuPyramidTest, loom_tests 332, LoomCompute, LoomImage clean.

**Mips B and mesh shaders: COMMITTED by her (5ff8f77e, 2abcbdfb).** Since then other agents (her choice, small
fixes): BC6H/BC7 formats and imported cube images (b45e8196), `VK_SHADER_CREATE_NO_TASK_SHADER_BIT_EXT` for a mesh
stage with no task stage in RhiSystem's ShaderProgram (0b4b0e1b; LoomMeshTest has no scenario for it yet). She cut the
README to about 270 lines (6f308859): keep README entries short; design history goes here.

**Async compute v1, BUILT 2026-12-14, not staged** (her grill Q1-Q13; plan `docs/loom-async-compute-plan.md`; README
"Async compute"). `QueueAffinity::AsyncCompute`, LM124, `RealizeInputs::AsyncComputeQueue`, `Graph::RunsAsyncCompute`,
core `PlanQueues` (segments, cross-queue timeline waits, LoomFrame and poison as frame-start graphics writes), per-queue
aliasing (`AliasCandidate::Queue`), Vulkan segments (one command buffer each, one `vkQueueSubmit2` per queue, an empty
join batch that signals the graph timeline), per-lane barrier stage filter, compute timers merged into
`LatestTimings`. Deviations from the grill, told to her: affinity is per pass only (every `Add*` already takes one;
groups and sequences have none, so Q10's inheritance has nothing to apply to); Q9's `AsyncComputeQueue` capability not
built (the device already creates every compute queue; the capability would need a new NeedKind in BootstrapVulkan);
Q12's import waits go on each lane's first segment, not the first segment that uses the row (earlier, still correct).
Tests: `test_queues.cpp` (9), `LoomAsyncTest` (async 8 frames, async 1 frame, fallback). FINDING: sync validation
(SDK 1.4.363, submit-time on) reports nothing for cross-queue plants, even with every wait dropped; the data check
caught each plant (compute side, graphics side, both). Verified msvc + clang-cl Debug: loom_tests 356, LoomAsync,
Compute, Image, Draw, View, Mesh, Iterate, GpuPyramid, ContentGpu, bootstrap 59, bootstrap_vulkan 16, all clean (OBS
off). Full builds fail only on the NoiseGraph cook (Lodestone HostTypeLayoutConflict on `Fractal<BASIS, RULE>`), not
Loom's.

**Mesh shaders, BUILT 2026-12-09 (now committed).** Her questions took the recommendations (same `DrawBuilder`, one
`MeshShader` capability, mips first). She said there is NO RhiSystem agent: RhiSystem is shared code, fix bugs there
and update its README. README section "Mesh draws (`MeshShaders`)". New: LM123, `DrawForm::DrawMeshTasks*`,
`IsMeshDraw`/`IsCountDraw`/`DrawArgumentStride` (Records.hpp), `ShaderRecord::TaskEntryPoint`/`Mesh`, task limits in
`LayoutLimits`, `RealizeError::MeshShaderUnavailable = 19`, `MeshFunctions`, `DrawBuffers`. Bugs the tests found and I
fixed: LM602 read `instances.back()` (now `[1]`, the fragment); four stage tables lacked `Amplification` (Slang's task
stage); the stage order gave the fragment shader `nextStage = TASK` (Pipelines.cpp now sorts task, mesh, fragment).
RhiSystem fixes: `ShaderProgram` binds null TASK/MESH for classic programs when the extension is on (plant: 08689 and
08690); the planner excludes `primitiveFragmentShadingRateMeshShader` from "all supported" (07033). Tests:
`test_mesh.cpp` (15), LoomMeshTest (3 scenarios). Not done: mesh in LoomDrawTest's GBuffer (LoomMeshTest's mixed
scenario covers the classic-plus-mesh case instead); a WebGPU vertex fallback path (a user's path list).

**COMMITTED by her (2026-12-14): async compute (bb52b49c), Tick round 1 (a3c6c55e), GPU timers cleanup (b4ed2cdf).**
**Not committed: the shader binary cache** (RhiSystem `ShaderBinaryCache.*`, `TestShaderBinaryCache.cpp`, Loom
`RealizeInputs::ShaderCache`, LoomComputeTest `SHADER_CACHE` scenario). Where the older notes below say "not staged"
for the first three, they are now committed. OceanGraph.cpp is now
`applications/OceanFft/OceanGraph.cpp` (not `loom/`); still hers.

**Tick performance pass, round 1 (2026-12-14), BUILT, not staged.** Her answers to the audit:
- Applied: `DecideHints` (DecideRuns overload; the Vulkan backend passes `AllRowsRecordable` and `AllPipelinesReady`
  from PollRows and PollPipelines; Debug asserts they equal the scans; the old overload scans, for tests and WebGPU).
  `RecordBatch` writes `VkImageMemoryBarrier2` and calls `vkCmdPipelineBarrier2` directly; `CopyAspects` [copy] is
  filled at Realize (`PrepareBarrierAspects`). RhiSystem `ShaderProgram::BindShaders`: one `vkCmdBindShadersEXT`
  (null handles for unused stages). `PassRuntime` arrays flattened into `GraphImpl::DescriptorSets`, `WrittenEpochs`,
  `InstanceGenerations` (offsets per pass). `bind::PassInstances` returns `SmallVector<…, 3>`.
- Refused: a cached barrier plan (she does not want the risk). If ever, follow the content compiler's rule: a cache
  miss is routine control flow, and a miss can never give wrong behavior. Make PlanBarriers itself faster instead.
- She said SmallVector only where it fits; flat arrays elsewhere. Do not overfit.

**DROPPED 2026-12-22 (CPU cost is closed):** per-segment work lists. PlanQueues writes, for each segment, the run indices
and the barrier indices it owns, so `RecordFrame`/`RecordBatch` stop walking every run and barrier once per segment
(today O(segments x (runs + barriers))).

**GPU timers cleanup (RhiSystem), proposed as one subagent pass:** precompute the pass-name hashes (ScopedGpuTimer
hashes each name every frame); `Collect` allocates a `Timings` vector per block, copies the block into `Latest`, and
pushes/pops a deque; `TakeCompleted` allocates per frame with async compute. Candidates: reuse block storage,
SmallVector or reserved storage, the flat map.

**GPU timers cleanup: DONE 2026-12-14 (subagent), not staged.** Pre-hashed `ScopedGpuTimer`, ring of reserved
blocks, `TakeCompleted(std::vector&)`; Loom `PassTimerHashes`, `TakenTimings`. OceanFftTest fails 25 checks with and
without it (proven against HEAD's GpuTimers): an ocean problem (CascadeLayouts, QuadtreeBuildIndirectArgsCS variants).

**Shader binary cache: BUILT 2026-12-14 (subagent), not staged; she said KEEP IT, OFF BY DEFAULT** (nothing passes a
cache; `RealizeInputs::ShaderCache` member default nullptr). Measured on her 4080: no gain over NVIDIA's warm disk
cache (LoomDrawTest 7.8 ms ours-warm vs 5.8-7.0 driver-warm; driver cold 23-100 ms). Helps only when the driver cache
is cold and ours warm. Design, her answers Q1-Q6: measure first (driver cache cold
and warm, with and without ours); `rhi::ShaderBinaryCache` in RhiSystem, as simple as possible, an explicit argument
to `ShaderProgram::CreateFromBinary`; Loom's pipeline worker is the only user (handoff, no lock); one entry per
program, key = SPIR-V, entry points, stages, nextStage, flags, set layouts, push ranges, specialization data; header
= magic, format version, shaderBinaryUUID/Version, driver version, key, checksum; temp file then rename; every
mismatch or error is a miss that rebuilds from SPIR-V; Vulkan only; tests in rhi_system_tests and a Loom GPU test.

**Apps to fix after her async commit (she asked; the "owner fixes the callers" job):** per-frame `SetBufferData` ->
`ResourceContext::Wait` -> `Supply` of a different ring buffer: `OceanGraph.cpp` 409-411, 434, 453 (hers: ask first
how she wants it changed), `PlanetView/src/TerrainLoom.cpp` 425-430. Startup `WaitFor`/`WaitForFuture` before
`Supply` in OceanGraph, PlanetGraph, PlanetSky, TerrainLoom: not needed, Supply takes a pending future. Each per-frame
Supply also costs Tick (epoch, PollRows rescan, global SupplyGeneration -> WriteDescriptors walk, MarkRowChanged,
sync reset). A blocking wait also cannot work on WebGPU. Design fork for her: Loom-owned host-written rows
(`graph.Write(key, bytes)` into a mapped copy per frame slot), so the wrong pattern is hard to write. Add a usage note
for agents in the README.

**Before round 1 measurements:** baseline is section 6 (runs 15/16: `Graph::Tick` 64 us per step, `RecordDispatch` 34,
barriers 13, `BindPassResources` 9); measure with `scripts/profiler` (`cpu_query --compare`).

**Other candidates, her call:** WebGPU parity step 6; an NVIDIA driver repro of the visibility bug (offered); a
Release build of the debug-mode refusal path; the LM506 hint text; the parked ergonomics round (only when she asks);
descriptor sets by frequency (deferred). WGSL immediates: her decision A2, Lodestone's work (section 5).

**Last full-list check (2026-12-04, SDK 1.4.363.1, driver 621.47, RTX 5080):** 23 of 25 clean on both presets. The two
failures are not Loom's: `resource_context_tests` (VUID-12482, overlapping copy regions) and `rhi_system_tests`
(`NvidiaStatisticsFollowTheShader` 1040 vs 1024). Report them to their owners only if she asks.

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
- **Persistence:** contents persist when any writer's run policy is not `EveryFrame` (LM503 uses this).
  CLOSED (her decision, 2026-12-07): KEEP `ResourceLifetime`, required and explicit; Q3i's "retire the field" is
  SUPERSEDED. Reason: an EveryFrame read-modify-write state buffer (most PlanetGen `Persistent` buffers) fits none of
  Q3i's sources. Inference may ADD persistence (history, import, `CpuAccess`, non-EveryFrame writer) but never removes
  it; only `Frame` resources alias.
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
- **WebGPU parity build order (her grill, 2026-11-26):** steps 1-5 done (image test, pipeline readiness, compile
  thread, async pipelines, path lists). Step 6: WebGPU Draw (MDI on its path), frame targets, `LoomFrame`, Record,
  one params write per Tick, timestamps. WebGPU `RecordContext`: a `RenderPassEncoder` when the pass declares
  targets, else the `CommandEncoder`; Loom ends its shared compute pass around the callback. No native Dawn build.
  A Vulkan `VkPipeline` path waits until a target device lacks shader objects.
- **WGSL params stay a uniform buffer:** Slang cannot put WGSL entry-point params in immediates (Lodestone's reply,
  2026-11-26). HER DECISION (2026-12-07): A2. File the drafted Slang issue
  (`Lodestone/docs/slang-issue-wgsl-entry-point-immediates.md`), write the patch ourselves as an upstream PR, and carry
  it in Lodestone's Slang submodule until it merges (Lodestone's work; she knows Slang devs at Khronos). WebGPU keeps
  the uniform buffer until then.

## 6. Open items

**PARKED, HER ERGONOMICS (2026-12-04, from writing CdlodLoom herself; not soon, no token budget):** the builder surface
grates on her, and she says she let her own ergonomics and opinions slide while agents scaled usage up. Record it and
weigh it in every future Loom API choice. (1) Lambda builders: she now wants scoped RAII objects (`loom::DispatchPass
pass = sequence.Dispatch(...)`, commit at scope end; `for (Iteration it : sequence.Iterate(...))`; an opened
sequence). The redundancy she named: a `SequenceKey`, then a named lambda, then `AddSequence(key, lambda)`. Q10's only
recorded reason is "no destructor commit"; Q8 (builders never fail) removes the classic objection, and a count of open
passes closes the interleave risk. She has been burned by lambda-heavy render graphs in production. (2) Params: a
`Params<CookProfile>` type per entry point that she must find in the host header and alias, plus a `ParamsKey` per
use ("death by a thousand annoyances"). (3) `Bind` and `Import` do not feel natural; she does not yet know the shape she
wants. Do a grilling round on the whole builder surface when she asks, not before.

**PARKED (her call, 2026-12-22): memory accounting per graph.** She wants to know how much memory each graph uses, in
each of its components; the value grows with the size of the engine. Not started, no date. It is for accounting, NOT for
speed: `HostRows` and Tick allocate nothing per frame, so an arena there gains nothing. My notes for the design:
- **Two sources.** CPU: a mimalloc heap per graph, with `FrameHeap` (`foundation/async`) as the model: a heap that is
  bound to a thread, counters, a snapshot, and a leak line in Debug. GPU: mimalloc never sees this memory. Loom knows
  the size of each buffer that it declares and makes; an image needs its allocation size from Vulkan.
- **Components to report:** CPU compiled data, runtime state and `HostRows` storage; GPU persistent rows, history
  copies, `HostCopies` (one per frame slot), params and LoomFrame buffers, and the alias heaps
  (`AliasLayout::HeapBytes` exists). Report imports apart: the app owns them, and two graphs can share one.
- **Open questions:** `std::vector` uses the global `operator new`, so CPU data needs an allocator or a bound heap
  around Compile and Realize; the compile thread allocates too. The GPU half needs no heap, so it can come first.
- **Output:** a snapshot struct that the agent tools and a panel can read, beside `ExplainAliasing()`.

**PARKED (her call, 2026-12-04): subgraph instances via a key scope.** The way to handle "instances of a repeated
subgraph" requests (two CDLOD terrains, shadow cascades, a second view). Today it works, but verbosely: the declaring
function makes every key with `FromName` under an instance prefix, and returns a handle struct of the keys a consumer
needs (`CdlodInstance { PassGroupKey Update; ResourceKey<Buffer> IndirectArgs; ... }`), as `DeclarePingPong` returns a
`ResourceRing`. The helper to build when a second user wants it: `const loom::KeyScope s = graph.OpenScope(instance);`
with `s.Buffer("Nodes")`, `s.Group("Update")` etc. returning always-valid keys (no optional), and the scope serving as
the `BindByName` prefix. No Freeze/Order change: an instance's rows and passes are ordinary; equal pipelines merge in
Layout. About a day. NOT for Materials: a material graph is a shader (Lodestone variants), a material instance is a
row of parameters indexed by instance/draw ID, drawn by one pass (MDI); a graph instance per material instance would
make the pass count grow with content.
**Round 3 (2026-12-04), design closed:** T1 `seq.OpenGroup(key)` returns a `[[nodiscard]] PassGroupScope` that closes
at scope end, with an explicit `Close()`. S6 a new `LoomIterateTest` (ping-pong prefix scan, in-place bitonic sort,
one scoped group, against the CPU) plus `loom_tests` rules and a README section. S7 HOLD: CLOSED (2026-12-08): PlanetGen
already converted (PlanetGraph, SphereGraph and continuum `main.cpp` use `OpenGroup`/`AddIterated`/rings).

**DEFERRED (her call, 2026-12-04, later): descriptor sets by frequency, together with sequence defaults (ergonomics
item 3).** The plan below stays; the CPU baseline is runs 15/16.
Both solve one problem: state that belongs to a sequence or to the graph is stated per pass today. This also helps the
BDA path: a table of device addresses can go in its own parameter block, at its own frequency.
- **The convention:** set 0 = the graph's frame-common globals; set 1 = the sequence (the entry-point group); set 2 =
  the pass. Lodestone reflects each ParameterBlock as its own group (`BindingSlot::Group`).
- **Today:** Realize makes one pipeline layout and its own sets per pass, per frame instance. `WriteDescriptors`
  (Tick.cpp) writes only the slots whose resource epoch changed. Every dispatch binds all of its sets from set 0. No
  set is shared between passes.
- **Step 1, Realize (mechanical):** dedupe `VkDescriptorSetLayout`s by content, so that pipeline layouts with the same
  layouts for sets 0..N are compatible and a bound set survives a pipeline change.
- **Step 2, the Bind stage (her design):** decide who owns each group. Set 0 must have one layout in the whole graph,
  and set 1 must bind the same keys in each pass of a sequence. A new diagnostic for each rule. Open questions: is
  the owner set by the index convention or by a tag on the ParameterBlock; what does a pass outside any sequence own;
  what happens to a history ring or a frame-slot instance in a shared set.
- **Step 3, Realize (mechanical):** one set 0 per frame instance, one set 1 per sequence instance, smaller pools.
- **Step 4, Tick (mechanical):** the recorder remembers the bound set and layout for each index, and binds only from
  the first set that changed. A Record pass (a user callback) clears this memory. Optional: `RecordContext::BindGlobals()`.
- **New user API:** graph-level binds for set 0; `Bind`/`BindByName` and pass defaults (policy, queue) on
  `SequenceBuilder` for set 1 (with the sequence prefix, `BindByName` on the sequence may be enough).
- **Constraints:** WebGPU's default `maxBindGroups` is 4, so nothing goes above set 3. Measure record time before
  and after with the profiler.
- **Baseline measured (2026-12-04), CPU profiler runs 15 (whole) and 16 (steady)** (`scripts/profiler` README, "CPU
  profiles"; AMD uProf timer sampling; `build/profiler_captures/cpu_profiles.db`): PlanetGenLoom **Profile** build,
  `--preset=earth --steps=8000 --validation=none`, warm shader cache. Steady state (from 2 s): 0.0854 ms of CPU per
  step (estimate, 5560 steps in the window; RelWithDebInfo run 14 was 0.123 ms, `/JMC` and `/Ob1`). Per step,
  inclusive: `Graph::Tick` 64 us, `RecordDispatch` 34 us, barriers 13 us (`RecordBatch` + `rhi::Barrier` 9.4 us,
  `PlanBarriers` 3.6 us), `BindPassResources` 9.0 us with `rhi::CommandBuffer::BindDescriptorSets` 7.7 us (9.1 %),
  `QueueSubmit` 5.6 us, `WriteDescriptors` 0.3 us (the epoch skip works). The NVIDIA driver is 69 % self: most of
  each `rhi::` call is driver time. So descriptor binding is about 9 %, barriers about 15 %. Steps 1 and 4 can at
  best remove most of the 9 %; compare with `cpu_query --compare 16 <new steady run>`, and repeat the baseline once
  first to see the noise.
- **Startup (same runs):** time to the first recorded dispatch 0.6 s warm. Cold (run 7, first run after a re-cook):
  shader objects end at 6.4 s, 4.8 s CPU in NVIDIA's `nvgpucomp64.dll` on Loom's compile thread; warm, 0.57 s.
  Loom Compile and Realize are about 3 ms each, bootstrap 0.18 s. So a cold start is all shader compilation: the
  case for a pipeline or shader cache of our own, or for compiling in parallel (one thread today).

**Small open items:** clang-cl `-Wswitch` in `src/LoomFormats.cpp:203` and `:285` (`G8B8R8TwoPlane420Unorm` not
handled). The NVIDIA shader cache goes cold after each re-cook of the bundle (cause not checked; cold start about 6 s
in `nvgpucomp64.dll` on Loom's one compile thread): input for a pipeline cache or parallel compiles later.

**Parked: the rest of the PlanetGraph ergonomics list** (`docs/loom-planetgraph-ergonomics.md`; the PlanetGen agent's
counts). Done: bind by name (`BindByName`, tags). Not reviewed with her yet, in the agent's order:
1. `Trigger(sequence)`, pass groups, and an enumeration of compiled passes; `Trigger` reports an unknown key. Fixes a
   silent bug class (a pass missing from a hand-kept list never runs).
2. Typed entry points: the generated header carries module and entry name in one constant (Lodestone request).
3. Sequence pass defaults (policy, queue), stated once on the sequence, overridable per pass.
4. Indexed key families from a base name and an index (on the CC-R5 runtime keys).
5. Small: named indirect-argument slots, thread-count helpers, named constructors for common declarations.
6. Hers: Loom-owned persistent buffers with initial data and Reset.
Done 2026-12-04: explain lists each bind with its source (`FrozenBind::Source`); `Runtime.AnAccessTagNarrowsAPlainBind`
proves the tag reaches Order (`LoomHashFill.slang` tags `Output2` `Access:WriteOnly`).


**Layout plant experiment (2026-12-04), LoomImageTest, msvc Debug, OBS off; plants removed, Tick.cpp as committed.**
The Khronos validation layer catches wrong layouts on NVIDIA, with shader objects. Each plant exited 0 with correct
output (the driver ignores layouts), so only the validation search caught it:
- descriptor states GENERAL, image is SHADER_READ_ONLY: `VUID-vkCmdDispatch-imageLayout-00344`, `VUID-vkCmdDraw-None-09600`.
- wrong barrier oldLayout: `VUID-VkImageMemoryBarrier2-oldLayout-01197` (and `-01213` for the planted TRANSFER_DST).
- transition to SHADER_READ_ONLY skipped: `-00344` and `-09600`.
- transition with no source dependency on the write: `SYNC-HAZARD-WRITE-AFTER-WRITE`.
So our own layout checker is not needed. The buffer plant (every memory-only barrier dropped, three GPU tests): no
hazard for any dispatch, only for the poison fills; only `OnPoisoned` aliasing failed on data. This is the remaining
gap: a missing barrier between dispatches is caught only by a data check (README "What synchronization validation
sees"). A checker of our own for this gap only: track the last write of each buffer and image range per dispatch, from
the bound descriptors and the reflected access, and report a read or write with no barrier between. Not started; her
call. The 2026-11-21 descriptor plant printed nothing on the same SDK; cause unknown.


**Deferred hardware work (her call, 2026-12-04):** she can swap in her 6900XT, but it is a big job in her case, so
save it for later (probably when rendering starts again), and run many probes in one session. Keep a list of AMD
probes here: image and descriptor layouts (NVIDIA ignores layouts), the depth write-to-read dependency alone, and a
GPU-AV run before and after the descriptor-frequency work. Also behind: benchmark data from her phone, and from WebGPU.

**Loom features not built (her list of later work, roughly in her order):** WebGPU parity step 6 (above); async
compute and queues (step 8, LAST, with PlanetGen terrain rendering); split barriers (timestamp driven); per-plane
barrier state for views (fork 2b: removes the two-plane ordering cost); views in paths; a Layout-level test of
ThreadsOver a view; placed-image poison and a GPU test of image aliasing; `BindPrevious` on imports; a frame-start
form for Record `Uses`; `DrawIndirect` byte offset; mip generation as a Loom pass; WGSL constants in `Params.cpp`;
the LM502 suggestion text; Realize checks (frame-target format vs fragment output, AtRealize group counts vs
`maxComputeWorkGroupCount`); a CPU-written declared buffer (`CpuAccess::Upload` plus a write call); Declare option (a)
(derive image `Format` and `Layers` from the shader; Layers waits on Lodestone C31); deferred cascade ticks
(per-layer history; idea only); debug tooling (GPU breadcrumbs, `VK_EXT_device_fault`).

**Lodestone stubs and requests:** R3 (`PrefersCapableValue`) until C25; the `SameAs:` tag
(C27 asks for `ls_same_as`; optional now); `k_Nv12Format` until C33. Requests filed for ergonomics: C28-C31.

**RhiSystem / RhiResources gaps Loom works around (raw Vulkan in `loom_vulkan`):** no indirect draws or dynamic-state
setters on `rhi::CommandBuffer`; Loom writes its own `vkCmdPipelineBarrier2` batches (`RecordBatch`, ready to move
behind a barrier surface); the core reads `ResourceTypes.hpp`/`RhiResourceFlags.hpp` by include path for
`SamplerCreateInfo` (ideal: a plain-types target); RhiResources copies refuse multi-planar images.

**Unproven on GPU:** image and descriptor layouts are checked by the validation layer on NVIDIA (plant experiment
2026-12-04), but the driver ignores them, so only another vendor shows real behavior; syncval on plain descriptor reads
with shader objects; the depth write-to-read dependency alone (the plant removed a whole batch).

**Closed 2026-12-07 (her answers):** (a) `Persistent` with only EveryFrame writers stays LM506 (first frame
undefined); TODO (small, not started): improve its hint to name the fixes (first-frame clear, initial data, Reset;
links to parked ergonomics item 6). (b) `ResourceLifetime` vs Q3i: keep the field (section 5). (c) GPU-AV: no new
validation level; turn it on with the layer's own switch on top of `Full`. UNVERIFIED (found 2026-12-09): section 3
records that the env var is ignored once the app chains `VK_EXT_layer_settings` (it does, for `validate_sync`), and
`Instance.cpp` no longer sets `gpuav_enable`. Check with one run before relying on it; if the outside switch is
ignored, GPU-AV needs a `DeviceConfig` flag after all (RhiSystem's area). Add one GPU-AV run to the AMD probe list.

**Warnings seen, not ours:** C4715 at `foundation/src/async/FrameHeap.cpp:253`; clang `-Wnonportable-include-path`
for `utility/Delegate.hpp` in `PassBuilders.hpp` and `Records.hpp`.

## 7. Log (compact; the archive has the older entries)

- 2026-11-03 to 12-05: the core stages, `loom_vulkan`, step 6-7, aliasing, paths, views, BindByName, groups and
  AddIterated (details in the archive).
- 2026-12-07: debug modes for PlanetGen's sphere hazard; the race was the VisibleTo read skip (driver); fixed and
  committed (f84a992c).
- 2026-12-07 (night): conditional rendering planned; WGSL params A2; closed `ResourceLifetime` (keep, Q3i
  superseded), LM506 (keep, hint TODO), GPU-AV (layer switch); S7 hold closed (PlanetGen had converted).
- 2026-12-09: RunIf built and verified on both presets; mips + mesh plan written; handbook pruned (old blocks moved to
  the archive's "Moved from the handbook on 2026-12-09").
