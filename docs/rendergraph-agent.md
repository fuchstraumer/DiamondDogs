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
- **The usual set:** `loom_tests`, LoomCompute and Image (also with `--sole-queue`), Draw, View, Mesh, Async, Threads, Iterate, `ContentGpuTest`, `GpuPyramidTest`,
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
- **GPU-AV on shader objects** works only through `VK_EXT_layer_settings` (`gpuav_enable` beside `validate_sync` in
  `Instance.cpp`); the env var is ignored once the app chains layer settings.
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

## 4. State (2026-12-28)

**In flight: `Graph::CancelTrigger` (2026-12-28), in the working tree, for her review.** The content compiler agent asked for it: a trigger
waits behind a `Failed` row and fires when the row is supplied again. Pass, family, sequence and group keys, both backends
(`SetTriggered` in `DecideRuns.cpp`). Tests: `loom_tests`, `LoomImageTest`, `LoomIterateTest`, `WebGpuLoomImageTest`; 7 of 7 plants caught.
When it is committed, `GpuBatch` can cancel in place of its own wait (the other agent's work).

**OceanFft's shaders for `wgsl` (item 5): DONE, committed in `0117ab07`, checked 2026-12-28** with the new Lodestone and Slang.
- Picture: 36 of 36 captures have the same bytes as `before1`. A plant in `OceanSurfaceMeshGBufferFS` changed 15 of them, so the mesh path is covered.
- All 11 web modules cook for `wgsl` and pass Tint. Quadtree needs `spirv` and `wgsl` in ONE cook, because no axis varies on `wgsl` and its
  inert claim needs a target that measures it. The wave axis is off for `wgsl` (`docs/picture-check/pin.toml`).
- A cooker in our native tree has no Tint (`TargetValidatorUnavailable`). Use Lodestone's own:
  `../Lodestone/build/ninja-clang-cl/tools/cooker_console/RelWithDebInfo`, which the emscripten tree uses too.
- No WGSL output has run in a browser. The build has no `wgsl` target for these modules yet: that is the next step, not approved.
- **`OceanFftTest`, `OceanFftBenchmark` and the `OceanSimulation` class are deleted (2026-12-28, her call).** The test had been broken since at
  least 2026-12-14 and drove pre-Loom code. No test checks the FFT numbers now. With the phone work, write a small Loom test of the ocean's own
  passes against the CPU (256 and 512, with and without waves, fused = unfused), on Vulkan and in the browser. The CPU reference is in git:
  `git show 0117ab07:tests/integration_tests/OceanFftTest/main.cpp`.

**WebGPU parity (item 3) is complete and committed**, with two later changes: `14e46f99` (one time for the whole frame on PowerVR) and `7ec2f71a`
(the web `Tick` honours `FrameSlots`). All three web tests pass on her phone (item 5 says how to run them). Left on the web: the `RunIf` fork
(hers), views and texture arrays; WebGPU has no mesh draws. The branch on this machine is `workstream0`. The CC requests are all committed.

**Built:** all six Compile stages, paths, runtime keys, `BindByName` and tags, groups, `AddIterated`, rings, `RunIf`, mesh draws,
memory aliasing, async compute, NV12 views, `BindArray`, mip chains (`gpu_pyramid_loom`), debug modes, the shader binary cache
(off by default: no gain over NVIDIA's own cache), `Graph::Write` (host-written rows), device addresses, `SoleQueue`,
buffer `Supply` with a wait. WebGPU: compute, `LoomFrame`, draws (indirect count too), Record passes, pass times, canvas and offscreen targets. The README covers each.

**Device addresses (2026-12-24 and 25):**
- A `Pointer` slot is an ordinary slot with a row, so edges and barriers never depend on the form (`loom_tests` suite `Addresses`).
  `bind/AddressBlocks` finds the blocks from the resource list of the VARIANT, not of the module.
- `runtime/AddressSlices` shares a slice between passes when no field needs two addresses; a field that a pass does not read
  matches anything. Rows whose object can change (imports, host-written) keep a slice per frame slot. The graph's own buffers
  never change epoch: a feature that recreates one must revisit `ObjectCanChange`.
- **Cost, PlanetClimate o8 on BARKBOX, 287,185 equal dispatches:** 5.4 % over bound buffers without sharing, 2.5 % with it. It is
  a fixed 0.1 to 0.6 us per dispatch (the first addresses miss the constant cache), not slower loads. The blocks are in VRAM.
  No gain: shared descriptor sets, dynamic offsets, hot fields first. Inline uniform blocks gain the same as sharing, up to
  256 B; both together 2.2 %. Not tried: push constants (needs Lodestone). NOT measured on the laptop after the fix.
- **Refused today, by her decision:** plain data in a group with addresses (LM313), addresses in push constants (LM314).

**The content compiler's requests: all committed 2026-12-26** (CC-R8 `53461223`, CC-R7 `6fefbae8`, CC-R6 `7d541363`). The use: a
simulation graph on its own thread and compute queue beside the editor's graph. The rules are in the README ("Threads",
"Sharing a resource between graphs"). Still open:
- `SphereGpu.cpp:401` submits to the general queue itself, so PlanetGen cannot use a `SoleQueue` yet. Uploads do too, on a
  device with no transfer queue and one graphics queue.
- The apps that call `vkDeviceWaitIdle`. `GpuBatch` makes one graph per shape, so it can pass the four-timeline limit.
- Not tested: a supplied row that each lane first uses in a different frame.

1. **Group data** (`Graph::Set` for the plain data of a group): lifts LM313. Lodestone's own example shaders need it.
2. **Bindless:** waits for the descriptor heap in RhiResources. Then Loom writes the handles into the same blocks and binds the
   heap. Bind already accepts handles as stored values; Realize refuses them (`PlacementNotBound`).
3. **WebGPU parity (her call, 2026-12-26): a to d done.** Settled decisions: section 5. One review each:
   - a. Baseline: committed 2026-12-27 (`c8ab4497`, and `e1303286` for Vulkan). The old tests passed as they were; `Graph::Write` works in the
     browser. Three faults fixed: `RunIf` was ignored (the pass always ran; Realize now refuses it), an indirect dispatch read
     its arguments from the first copy of a history ring, and `EmptyCopyCount` counted the wrong way (CPU cost only).
     Vulkan had the same indirect fault (dispatch and draw arguments, count, indices, predicate). Fixed 2026-12-27: all of
     them go through `BufferOfRow`, which takes this frame's copy. `LoomImageTest` covers the dispatch only.
   - b. DONE 2026-12-27 (`81079763`). LoomFrame is the first slice of the params buffer. `ParamsBytes` mirrors the
     buffer, and Tick sends the changed range in one write. `TargetCount` is 0 until c.
   - c. DONE 2026-12-27 (`12767dd6`): draws, canvas and offscreen targets. The baked pipelines stay private (her yes).
     **Do not suggest a `VkPipeline` path for Vulkan, or one pipeline shape for both: she calls it the third rail.**
     Core fault found: `Bind` took the params block of the first stage only, so WGSL fragment params did not compile
     (`FindUniformConstants`). A pass with params in both stages is LM302 on WGSL.
     Not tested: a depth image that Loom binds. Its layout says `Depth`, which needs `texture_depth_2d` in the WGSL.
     Open, for her: a blend over a target that the same pass clears is LM503 (`ColorTargetAccess` in `order/Accesses.cpp`).
   - d. DONE 2026-12-27, in three parts:
     1. **Record passes: DONE 2026-12-27 (`a3107937`).** README, "Record passes". `RecordScene` in `WebGpuLoomDrawTest`
        tests them. Also fixed: buffers and images never got the copy and vertex usages of a Record pass; nothing checked the count of
        a Record pass's color targets (now LM601 in the core, both backends). `CompiledData::FindUse` replaces three loops.
        An attachment that is an `AnyExtent` import rendered 1x1 on both backends: fixed 2026-12-27, the extent comes from the
        supplied object (`LoomImportPasses`, in both draw tests). On the web such an import must be the pass's only attachment.
        Not tested: a Record pass that reads a history ring, one that loads a frame target, and vertex buffers.
     2. **`DrawIndirectCount`: DONE 2026-12-27 (`21332bee`).** `RecordIndirectCountDraw`, and Realize refuses it without the
        feature (`DrawIndirectCountUnavailable`). `WebGpuLoomDrawTest` asks for it as Wanted: CountPath and `CountScene` run in her
        Chrome only; the built-in browser takes SinglePath and checks the refusal. Core and Vulkan did not change.
     3. **Timestamps: DONE 2026-12-27 (`be86b725`).** Her choice: split the compute pass when timestamps are on. She would
        use timing inside a pass only on mobile, where profiling is not set up at all. `webgpu/src/PassTimers`; README, "Pass
        times". `GpuTiming.hpp` (RhiSystem) now has the result types of both backends.
        Lessons: the Emscripten binding does not pass on an undefined timestamp index, so a pass must write both. Two draws with no
        hazard overlap, and the second reads 0: a timer test needs a real dependency between its passes.
        With this, step d is complete.
     Two browsers, both on the RTX 4080. The app's browser (Chrome 156) is the baseline: `timestamp-query`,
     `indirect-first-instance`, no multi-draw. Her Chrome (159, `enable-unsafe-webgpu`, through Claude in Chrome) also has
     `chromium-experimental-multi-draw-indirect`, `-timestamp-query-inside-passes` and `-sampling-resource-table`.
   - `RunIf` has no WebGPU equal (no conditional rendering): refused today. Bring her the fork (keep that, or zeroed
     indirect arguments).
4. **AddIterated body form** (`build(SequenceBuilder&, const Iteration&)`; the ring steps once per iteration): removes the
   `% N` tricks for 2 and 3 pass bodies. After it, a ring that adopts existing keys. She has not answered yet.
5. **OceanFft on a phone (her long-term goal, asked 2026-12-27). The shader step is done; the other steps are not approved.** Pixel 10 Pro XL, in Chrome, through WebGPU.
   The older plan and the phone pitfalls are in `docs/velox-integration-plan.md` (sections 4 and 5). I measured the shaders:
   - Cooked each of the 15 modules of OceanFft's bundle with `--target=wgsl` (the emscripten tree's host cooker). As they are, 1 of 15
     cooks (`ColorComposite`). WGSL has no read-write `rgba16float` storage texture, and every output is a `RWTexture`.
   - In a scratch copy I changed 26 declarations to `WTexture*` and 42 writes to `.Store()`. Then `OceanEnvironment`, `ColorBloom`,
     `HillaireAtmosphere` and `OceanDeferred` cook too: 5 of 15. NOT applied to the repository, and not checked on Vulkan.
   - What stops the others, at the first error only: `OceanFft` a `bool` in its params; `SeaStateMask` an `rg16f` storage image;
     `OceanAtmosphere` two `+=` on an output; `SceneTemporal` a `subgroupAdd` in non-uniform control flow; `SceneDeferred`
     `InterlockedOr` on a plain uint; `Quadtree` wave operations with no other path; `OceanRender` the mesh stages are in the same module;
     `NvproPyramid` an array of storage textures; `ImGuiDraw` `@interpolate` on a built-in; `Nv12Conversion` not needed.
   - Limits: `WebGpuDeviceStage` gives the device the limits of the adapter: 1,024 threads and 32 KB of group memory on her phone. The FFT at
     N = 512 needs 48 KB, so it cannot run there. N = 256 needs 24 KB at most and fits, the fused kernels included.
   - **Shaders: her direction (2026-12-27).** Lodestone's own features do the remapping: `IWriteStorageTexture2D`, `IAtomicBuffer<T>`, the
     Capability axes, the policy file. Read `../Lodestone/USAGE.md` in full first. The Lodestone agent owns Lodestone and its Slang
     submodule: never edit them. `docs/lodestone-wgsl-proposal.md` is superseded: use its measurements only.
   - **Shader changes made 2026-12-27 (her yes), committed in `0117ab07`.** Write-only outputs are `WTexture*` with `.Store()`; `Transpose` is
     a `uint`; `NodeCounts` and `TileArgs` are `IAtomicBuffer<uint>`; `s_NextCount` and `s_ClassMask` are `Atomic<uint>`; the quadtree counts with
     `WaveActiveSum(1u)` and `WavePrefixSum(1u)`; the task and mesh stages are in the new module `OceanSurfaceMesh`, which imports `OceanRender`.
     All cook for `spirv`: only Quadtree and 3 SceneDeferred shaders have other instructions (the moved mesh stages were not compared). For
     `wgsl`, with the old tools, 8 of 11 cooked; OceanRender and SeaStateMask needed `rg16f`, and Quadtree the inert axis fix. Both exist now.
     Lodestone now records `texture-formats-tier1` as a capability of a `wgsl` variant that writes `rg16f`. `BootstrapWebGpu` knows the name; check
     that Loom's web capability callback passes it, and that the device stage asks for it (Wanted).
     Other news from Lodestone: `IWriteStorageTexture2D` has `GetDimensions()`; `USAGE.md` 1.8 has the `wgsl` limits.
     The wave axis must be off for `wgsl` in SceneTemporal and Quadtree (their wave paths diverge): add it to the policy files with the `wgsl` target.
     **Before a build here, look at `git -C ../Lodestone status`:** our build compiles that checkout, unfinished edits included.
     Picture check: `docs/picture-check` (not tracked): `shots.py <folder>` captures three seas as raw targets in about 10 s, `shotcmp.py <a> <b>`
     compares, and `before1` is the baseline. Two launches give the same bytes. Foam needs the GaleFoam sea with
     `ocean.settings.Sea.Choppiness` at 1.8 (from her; the default sea has none). `cookr.py` and `cookpin.py` cook modules alone, with a cooker
     in the scratchpad that has the OLD Lodestone and Slang (`COOKER=cooker0`): good for a before and after.
     Left: the pyramid, `ImGuiDraw`, and `BindingGroup` (3 groups at most on `wgsl`).
   - C++: the Loom passes hardly touch Vulkan, but their modules link `loom_vulkan`, and `ocean_simulation` links `rhi_system`. ColorPipe's
     composite, GpuPyramid, ImGui and the app shell are Vulkan only. `WebInputSource` (`modules/WebPlatform`, 2026-12-27) is the web input source.
   - **Phone check: DONE 2026-12-27** (PowerVR DXT-48-1536, driver 6967606, Android 17, Chrome 159, no flags). All three web tests
     pass, with the whole-frame time. Before it, the timer scene failed (`LoomTimer.Light` read 0.066 ms).
     - The cause is the phone, not Loom: plain JavaScript shows it. When work is queued behind a pass, later timestamps land after that work.
       Two empty compute passes around a frame are right, also with frames queued behind it. The split between passes is not. Separate command
       buffers or submits do not help. Only `onSubmittedWorkDone` between passes does.
     - **Her decision (2026-12-27): whole-frame time on this GPU** (`PassTimers`, `CanTimePasses`: the vendor `img-tec`). To test it on a
       desktop, make `GPUAdapterInfo.prototype.vendor` return `img-tec` in the page.
     - **Roadmap, her yes, after OceanFft runs on the phone ("OceanFft: the slideshow: the movie"): a profiling mode** that waits for the GPU
       after each pass. In JavaScript it read 48 to 51 ms for a 45 ms pass, and 358 to 362 ms for a 358 ms pass. A Tick on the web cannot
       block, so one graph frame must spread over several Ticks. This would be her first mobile profiler.
     - **The web `Tick` now honours `FrameSlots`** (2026-12-27): it returns `NoFrameSlot` past the limit, and carries the refused time. Before
       that, my timer test queued minutes of work and hung Chrome on the phone. Vulkan differs: a refused Tick there counts in `Time`, but
       its `DeltaTime` is lost. Not changed.
     - WebGPU features: `shader-f16`, `subgroups` (32 to 128), `subgroup-size-control`, `timestamp-query`, `texture-formats-tier2`, ASTC.
       32 KB of group memory, 1,024 threads, 8 storage textures, 128 MB storage bindings. No multi-draw, no sampling resource table.
     - The canvas wants `rgba8unorm` there. Ours has another format, and Chrome warns of an extra copy.
     - How: `adb` is `Google.PlatformTools` from winget (find it under `%LOCALAPPDATA%/Microsoft/WinGet/Packages` if PATH is old).
       `adb reverse tcp:8791 tcp:8791`, `adb forward tcp:9333 localabstract:chrome_devtools_remote`, open the page with
       `am start -a android.intent.action.VIEW -d <url> -p com.android.chrome`, then use the DevTools protocol (Python `websockets`,
       `origin=None`) for the console and `__ddTest*`. List only our `localhost` tabs: the port shows all of hers.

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
  The WebGPU render pipelines are private to the backend (2026-12-27). No Vulkan `VkPipeline` path: do not raise it.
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
- LM506's hint should name the fixes (first-frame clear, initial data, Reset).
- A checker for the one gap in sync validation: a missing barrier between compute dispatches shows only as wrong data.
- Startup waits are left in `FoamMaterial::Load`, `SphereGpu.cpp` and `ErosionGpu.cpp`.
- FlexureSweeps is forced even in the sphere graph (removal changes numbers).
- `vulkan/src/Realize.cpp` is 1,473 lines: raise a split before a large addition.
- An NVIDIA driver repro of the visibility bug (offered). Cold shader compiles take about 6 s on Loom's one compile thread.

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
