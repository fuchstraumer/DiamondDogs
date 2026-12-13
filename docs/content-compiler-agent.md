# Content compiler agent: handbook

Written 2026-11-07 by Opus, the planner and coordinator for the content compiler (`modules/ContentCompiler`,
namespace `cc`). This file stores what the other documents do not: the state, her open questions, the traps, the test
gaps and the log. Keep it current: add a fact when you learn it, and delete a fact when it stops being true.

| The topic | Lives in |
|---|---|
| The design, the rules, the decisions and their dates, T4 rows and counters | `docs/content-compiler-plan.md` |
| Kinds, recipes, keys, ingestion, the executor event table | `modules/ContentCompiler/README.md` |
| Scheduler, `Post`/`Yield`, same-`Tick` `Spawn`, the `Task` destroy assert, `Shared<T>` (not built) | `foundation/include/async/README.md` |
| Key encoding (version 2), known answers | `foundation/include/content/README.md` |
| `Describe`, `TypeInfo`, paths | `foundation/include/reflect/README.md` |
| What `cc` asks of Loom (CC-R1 to CC-R5) | `docs/rendergraph-api-spec.md`, "Requests from the content compiler" |
| Briefs given to Sonnet | `docs/agent-briefs/t2-*.md`, `t3-*.md`, `t4a-recipe-outputs.md` |

Do not copy those documents here. `docs/audit.md` gets one pointer line per session, not details.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. Compare with the log in section 7.
2. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
3. This file.
4. `docs/content-compiler-plan.md`, sections "Decisions (the author, 2026-11-07)", "Batch 1 results" and "T4 design:
   rows and counters". The older sections are history; read them only when a question needs them.
5. `git status`. She stages and commits during a run. Never touch the index.

## 2. How we work on this stage

- **The Loom Order model (CC7, decided 2026-11-07).** Opus writes the skeleton and asks questions on the parts that
  decide correctness. She answers, then writes those parts or delegates them. She may delegate more, because Loom fills
  her plate, and she still wants to understand each part as it lands. Teach first: concrete numbers, a small worked
  graph (the diamond in the plan), and the link to work she has done (Kahn's in-degree from Loom Order).
- **Opus plans, reviews, and writes small or subtle core code. Sonnet ports and tests from a brief. Haiku does narrow
  checked jobs.** One building agent at a time. Read every diff before calling work done; a report is a claim.
- **Briefs that worked:** `t4a-recipe-outputs.md`. It lists the files the agent may edit, each proof with the exact
  fault to plant, and "stop and report" points. Sonnet followed it well and reported its own deviations.
- **Design scope can grow; build scope needs a consumer** (her words on 2026-11-06, in the plan section "Beyond
  content"). The first consumers are noise mode A, then mode B and planet tiles. FX is a later second consumer.

## 3. State (2026-11-28)

Phase 3 is done and staged for her one commit (2026-11-28, at her request): the review bundle lists the files. The
GPU module is in the build again, and re-supply works on CC-RR1 (`ed78f92d`).

`ChildProcess` is done and staged (2026-11-28): `foundation/include/process/`, README beside the header. Next, on her
word: MSVC builds of `ChildProcess`, of `content_compiler_gpu` and `ContentGpuTest`
(only clang-cl was run). The planted fault patterns are in the scratchpad `gpufaults.ps1` (seven faults, a 120 s run
timeout, restore by hash); write them again if the scratchpad is cleared.

| Piece | State |
|---|---|
| T2 keys, T3 recipes and ingestion | Built, committed earlier. |
| T4a several outputs per kind (key encoding version 2) | Committed. |
| `Task` destroy assert (`Scheduler::HoldsFrame`), same-`Tick` `Spawn` | Committed. |
| CC-R1: Loom's stub `ResourceFuture.hpp` deleted | Done. `rhi::GpuWait` is the one type. |
| T4 executor | Committed (`822a4de4`): all four parts written by Opus (`want` 2026-11-27), with 19 tests plus the fan-out test. |
| T5a (phase 2): graph files, field kinds | Committed (`c910f47e`): `ReadGraphJson` (`GraphJson.hpp/.cpp`, nlohmann private to `cc`), `KindOps::DecodeParams` (`Kind` now needs a default-constructible `Params`), `field.Const`/`ScaleBias`/`Add` (`FieldKinds.hpp/.cpp`), `Executor::RunsStarted()`, 5 new `DiagnosticCode`s. Tests by Sonnet, brief `docs/agent-briefs/t5a-graph-file-and-field-kinds.md`. Her five design choices approved as they are (2026-11-27). |
| Phase 3 core seam | Committed (`10cbee6e`): `GpuArtifactId`, `GpuArtifactOwner`, `GpuSeam`, `Artifact::Gpu`, `Context::Recipe()/Gpu()`, the executor overload, the owner in `ArtifactTable`, failed runs release GPU outputs, README section "GPU kinds (phase 3)". |
| Phase 3 seam tests, diagnostic codes | Staged 2026-11-28: `test_gpu_seam.cpp` (5 tests), `GpuProgramRefused`, `GpuGraphShapeChanged`, `GpuPassFailed`. |
| Phase 3 GPU module | Built and tested 2026-11-28 (clang-cl Debug), staged: `modules/ContentCompiler/gpu/`, `ContentFields.slang` (not in the shared cook, on purpose), `ContentGpuTest` (six scenarios, all pass, zero validation messages). Re-supply gives a Ready image back to its row as a `ReferenceResource`, stating `ComputeShaderUAV`, with the artifact's Ready wait. |
| CC-RR1 `ReferenceResource` | Committed by her in `ed78f92d`. `cc` uses it in `GpuBatchState::SupplyAgain`. |
| CC-R5 runtime Loom keys | Built 2026-11-27, in the tree, not committed: she reviews it first. `ResourceKey<Buffer\|Image\|Sampler>::FromName(GraphBuilder&, std::string_view)`, `BaseKey::FromName` (PassKey, SequenceKey and the rest), `ParamsKey<T>::FromName`; each returns `std::optional`, empty when the name is not `Module.Name` (empty, no dot, a dot at either end). `cc` reports that refusal where it ingests the kind. `HashArxSv` is constexpr: a runtime key equals the literal key of the same name. The builder keeps one copy of each name, shared with every `CompiledGraph` and `Graph` made from it, so source strings and the builder can die after Compile. Typed runtime keys work in `Supply`, `Set`, `Enable`, `Trigger`. Tests: `RuntimeKeys.*` in `test_runtime.cpp`; Loom README section "Keys". |

Last result (2026-11-27): `content_compiler_tests` 105 pass, exit 0, clang-cl Debug, `build/content-compiler-agent`.
MSVC was not run that day (down on her side). The last result on both presets (2026-11-07): `foundation_tests` 240,
`content_compiler_tests` 55, `rhi_system_tests` 44, `loom_tests` 76, zero validation messages.

## 4. Questions T4-Q1 to Q6 (asked 2026-11-07, answered 2026-11-08)

**Answered 2026-11-08: she approved every recommendation below.** She writes `want` herself, to learn the system;
Opus writes `unwant`, `cancel` and `complete`. She asked for an explainer of the core elements first (given in chat
2026-11-08). Found while writing it: `want` must handle an input that is already `Failed` (a memo), or the row waits
forever. The contract comment in `src/Executor.cpp` now says so, and the failure cascade is shared with `complete`.

The recommendation comes first in each. The plan section "T4 design: rows and counters" has the walkthrough.

1. **One counter, `Wanted`, for interest and pins.** `Wanted` = roots that target the row + dependents that are
   Waiting, Ready or Running. Two counters always move together, except that a root adds interest with no pin, and the
   root's hold in the artifact table covers that case. Teaching point: reference counting leaks only on cycles, and rule
   10 makes the graph a DAG, so the count is exact.
2. **A `Ready` row is cancelled when its run starts, not in `unwant`.** Otherwise a row cancelled and wanted again
   before its run starts gets a second spawn. The alternative is a run ticket on the row.
3. **Outputs through `context.SetOutput(index, artifact)`; `KindResult` holds a status only** (trivially copyable).
   Diagnostics through `context.Report`, kept under a `FailureId`.
4. **Memoize `InputFailed`** like any failure: the input's failure is permanent.
5. **Rows dense by `RecipeId`.** About 80 bytes a row, so 100,000 recipes is about 8 MB. The recipe table never shrinks
   in v0.
6. **Who writes the four parts.** Recommendation: she writes `want` (an iterative walk with Kahn counting, closest to
   her Loom Order work). Opus writes `unwant`, `cancel` and `complete`, and she reviews.

## 5. Next, after her answers

1. The four parts, per her answer to Q6.
2. Executor tests (Sonnet brief, each with a planted fault): a diamond runs its shared node once; a failed node is not
   retried and its dependents get `InputFailed` with the right `Origin`; a retarget that shares a node with the old
   target does not cancel it (the old E5 case); a cancelled `Waiting` row starts no work; a `Ready` row whose `Wanted`
   fell to 0 does no work and is not spawned twice; a root keeps its last good outputs while a new target fails; a
   chain of 10,000 rows does not overflow the stack in Debug on both compilers; teardown (`Shutdown`, tick until
   `Idle`) leaves `ArtifactTable::LiveCount()` at 0; `MissingOutput` when `Run` leaves an output unset. Also unit tests
   for `ArtifactTable` (stale generation, slot reuse, holder counts).
3. T5: a CPU kind first, then GpuPyramid as the first GPU kind. The GPU seam (`cc::GpuBatch`, Q5 in the plan) is still
   open, and `cc` depends on foundation only today: a GPU artifact needs `rhi::GpuWait`, so decide where that dependency
   lives before T5's GPU half.

## 6. Open items and traps

- **Not designed in code yet:** eviction of the transient tier (bounded, LRU, rows with `Wanted` 0); the cache policy
  per kind; GPU artifacts; `Inputs::Find(name)` (dropped from the draft: kinds use slot indices).
- **Started runs always finish** (no stop token in `Context`). A kind that wants to stop early needs a decision first.
- **`HoldsFrame` can miss** a bad destroy in the batch that the running `Tick` resumes now. It never reports a good one.
  The assert itself has no test, because a Debug assert opens a dialog.
- **Key encoding version 2 changed every blob key too** (`HashBlob` hashes the version). Nothing stores keys yet.
- **Regions and tiles** are the first v1 design question (planet tiles). Binding time (compile, instance, frame) comes
  with them; see the plan section "Beyond content".
- **`third_party/basis_universal` is dirty on purpose** (her note, 2026-11-27, through PlanetGen). The Megascans asset
  session built it and capped its threading for the 5k-asset conversion jobs. Do not commit, reset or clean it. It
  gets fixed when `cc` starts to use basis (a `cc` task): then restore the submodule and set the thread count through
  the API instead.
- **NVIDIA cannot prove the re-supply usage.** A planted re-supply with `Discard` in place of `ComputeShaderUAV`
  passed (exit 0, no validation message): the driver keeps the contents through the move to UNDEFINED. Only a device
  that drops them (or a layout check in Loom) can catch it. Loom's README says the same of image layouts.
- **Another agent's CMake edits make my tree configure again** and rebuild Lodestone's Slang (390 steps, about 10
  minutes per build). Check `git status` for root or `third_party` CMake edits before a fault loop.
- **A stray empty `test_ingest.cpp` at the repository root**, created 2026-11-07 12:33, not by an agent of this stage.
  Told her; left alone.

Build and test traps learned this session:

- **`%errorlevel%` inside a `cmd` `for` block is read when the block is parsed**, so it reports a stale exit code. Read
  exit codes in PowerShell with `$LASTEXITCODE`.
- **A restored file can keep an older timestamp, and ninja then skips the rebuild.** After restoring a planted fault,
  touch the file or check that the object rebuilt.
- **She edits Loom while agents build.** A Loom failure in a build that ran during her edit may be her work in progress
  (it was, on 2026-11-07). Check `git diff` and the file's write time before blaming a change.
- **Check what exists before planning a move.** CC-R1 planned to move `GpuWait`; `rhi::GpuWait` already existed.
- **Parameters:** multi-word parameters are snake_case with no prefix; single-word ones take `_`.
- **The known-answer keys come from `tests/unit_tests/foundation/content/known_answer_keys.py`.** Run it with `--old`
  to prove it still reproduces the version-1 keys before you trust its new output.

## 7. Log

- **2026-11-28 (ChildProcess).** She approved the four forks as recommended: the destructor closes stdin and waits
  (never kills), a kill-on-close job, an argument list with no shell, a 4 MiB cap per captured stream. Built
  `foundation::process::ChildProcess` (Win32 seam, one reader thread per captured stream, no lock, a 1 MiB stdin pipe,
  `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, a suspended start until the child is in the job, `Terminate` safe from a watchdog
  thread) and `FindOnPath`. 14 tests against `child_process_helper`, 0.46 s; `foundation_tests` 304 pass. Seven planted
  faults all caught (see the review bundle). Trap: the kill-on-close fault leaves a sleeping orphan that keeps the
  helper exe open, so the next link fails with "permission denied"; the fault script must wait for it. Not tested:
  the handle list and the suspended start. Users next: the video agent (`VideoEncodeTest` runs ffmpeg through
  `std::system` today; `FfmpegMuxSink`; tier 2), and PlanetGen's timelapse (it prints an ffmpeg command for her).

- **2026-11-28 (phase 3 done).** Hooked the two CMake lines back in. The GPU module compiled (the old note "never
  compiled" was wrong: its objects had built before). Fixed two warnings in the test (an unused key, now a scenario 2
  check; signed and unsigned run counts). CC-RR1 committed (`ed78f92d`), so step 7: `GpuBatch::Record` gives a Ready
  cached image back to its row as a reference (`GpuBatchState::SupplyAgain`), in the commit step only, so a refused
  record changes no row. Scenario 6 expects the CPU result now. `ContentGpuTest`: six scenarios pass, exit 0, zero
  validation messages (91 samples each of 3.5, 4.5, 3.5, 6.5; structure; re-supply 64 of 12.5). Planted faults, each
  restored by hash: G1 no Ready wait (0 samples, 5 failures), G2 no Trigger (2 failures), G3 no shape check in `Bind`
  (1), G4 no re-supply (17.5 against 12.5, 64 of 64), G5 `Blocked` as `Failed` (1), G6 `+ scale` (5), all caught; G7
  re-supply as `Discard` not caught (section 6). G3 showed that scenario 5 printed its pass line after a failure; fixed.
  Each fault build took about 10 minutes, because another agent's CMake edits made the tree configure again. She
  stopped one build for the cost. README updated (Files rows, re-supply, tests); two `CLAUDE.md` rows. At her request
  Opus staged its own files and hunks for one commit.

- **2026-11-06.** Vocabulary (primitive and component), composition ends at ingestion, the anti-feature dream, one graph
  compiler with several backends. All in the plan.
- **2026-11-07.** She chose rows and counters, same-`Tick` `Spawn`, and the Loom Order model for CC7. Batch 1 (outputs,
  the `Task` assert, CC-R1) and same-`Tick` `Spawn` built and staged by her. T4 skeleton written, six questions asked.
  This handbook written at her request before a compaction.
- **2026-11-08.** She staged the skeleton and approved T4-Q1 to Q6 as recommended; she writes `want`. Explainer given.
  `want` contract gained the failed-input case. She asked whether a subagent can port the CUDA noise shaders to Slang
  (plan in `C:\SoftwareDev\CUDA_Noise\noise-audit-and-slang-plan.md`); proposed as its own session, not this role.
- **2026-11-09.** Opus wrote `unwant`, `cancel`, `complete` and three shared helpers (`drainUnwants`,
  `releaseInputs`, `failDependents`). `cancel` now takes the unwant list. `want`'s contract gained: count per edge,
  finish a row's inputs before the next pop, check for a failed input first, and drain unwants only after the walk.
  `Executor.cpp` compiles clean on both presets. Nothing runs it yet: no test, and `want` still asserts. **HEAD does
  not build**: her commit `158978f6` forward-declares `AuthoredGraph`, `KindRegistry` and `PreparedRecipe` inside
  `cc::detail` in `src/IngestValidation.hpp`, but they live in `cc`. Fixed by Opus at her request (declarations moved to a `namespace cc` block). After the fix,
  Debug, both presets, exit 0: `content_compiler_tests` 55, `foundation_tests` 245.
- **2026-11-27 (phase 1).** She approved phase 1 and asked to read about `want`. Opus wrote `want` (`addWant`,
  `startRow`; rows go `Waiting` when pushed, unwants drain after the walk) and the README section "How want walks".
  Sonnet wrote 19 tests from brief `docs/agent-briefs/t4b-executor-tests.md`: `content_compiler_tests` 55 to 74. No
  executor defect found. Opus added a Debug assert in `~ArtifactTable` (no live artifact left), which makes a leaked
  root hold fail (proven: planted skip of `Release` in `releaseShown` exits 3; restored, 74 pass). **Builds go to
  `build/content-compiler-agent`** (clang-cl, her request: other agents keep the preset trees). MSVC was down on her
  side that day, so only clang-cl was run. She staged `Executor.cpp`, `Executor.hpp` and the README during the run.
  Then, at her request, Opus swapped the walk lists to `RecipeList` (`foundation::SmallVector<RecipeId, 16>`, 80
  bytes: 16 header + 64 inline), forward-declared in `Executor.hpp`. 74 pass. Then Opus added
  `AFailureThatFansOutPastTheInlineListSizeFailsEveryRowBelowIt` (24 x 2 rows below one `Fail`; pending and unwants
  reach 24, finished 49): 75 pass. Planted fault (no `pending.push_back` in `failDependents`) fails it and four
  others; restored, 75 pass. `NodeRow::Dependents` stays `std::vector` until a count of dependents
  per row on complexplanet picks N.
- **2026-11-27 (phase 2).** She said "move on to Phase 2" (the roadmap's phase 2 includes G4, JSON through
  `JsonDecode`; G1, G2, G5 still unanswered in words). Messaged the Loom agent for CC-R5 at her request; it accepted
  (see section 3). Choices made by Opus, for her review: node names in the file (edges use names; names not in keys);
  lower-case structure members, `Describe` names inside `params`; strict params decode (unknown field is an error, a
  warning is an error, a missing field keeps its default); `params` optional (decodes `{}`); field artifact = `uint32`
  W, H + floats; `field.Const` size defaults to 0 so a missing size fails; `RunsStarted` counter for "what an edit ran
  again". Built clean on clang-cl, 75 pass before the new tests. Sonnet wrote 25 tests from brief T5a
  (`test_graph_json.cpp` 11, `test_field_kinds.cpp` 14): 100 pass, exit 0, clang-cl only (MSVC down on her side). Every
  planted fault failed; no module defect. Opus re-planted E2 (`addWant` restarts a `Succeeded` row): only
  `AnEditRunsOnlyTheNodesThatChanged` fails; restored by hash, 100 pass. Trap seen: a fault that makes a kind succeed
  where the test expects failure can reach `FailureDiagnostics` with id 0 and assert; the tests now check the error code
  with `ASSERT_EQ` first. Open for her: G1, G2, G5 (phase 3 needs G1).
  - Later the same day: the Loom agent reported CC-R5 built (loom_tests 288/288 on both compilers; not committed,
    she reviews it). I read `LoomKeys.hpp`: the `FromName` factories are there as reported. G1's "wait for Loom keys"
    is now a wait for her review only.
  - **She answered G1: `GpuBatch` on Loom directly.** Granularity (a): one Loom graph per authored graph's GPU shape
    (a pass per GPU node, an `AnyExtent` imported image per output, a `ParamsKey` per node, every pass `OnTrigger`; a
    params edit is Supply + Set + Trigger, a structure edit is Compile + Realize again). Pipeline caches and better
    threading and caching of Realize state are planned in Loom but not in scope now. Build in our own
    `build/content-compiler-agent` (many agents build at once). Phase 3 started.
  - Phase 3 so far: the design is in the module README ("GPU kinds (phase 3)"); the core seam is written
    (`GpuArtifactId`, `GpuArtifactOwner`, `GpuSeam`, `Context::Recipe/Gpu`, the executor overload, the owner in
    `ArtifactTable`, failed runs release GPU outputs). 100 pass on clang-cl. RhiResources answered CC-RR1: it proposes
    `ReferenceResource(GraphicsResource)` (Pending until the worker resolves it, then Complete; the name and shape go
    to her). **Stopped** at her request (through PlanetGen) to write `docs/review-queue/content-compiler.md`. Next,
    on her word: seam unit tests, then `content_compiler_gpu` and `ContentGpuTest` as the README plans.
  - She committed both bundles (`c910f47e` phase 2, `10cbee6e` the GPU seam). `test_field_kinds.cpp` and the test
    CMake lines were staged, not committed, at that time. She approved the five phase 2 design choices as they are.
  - Resumed. **Seam tests done:** `test_gpu_seam.cpp` (5 tests, a recording owner, a stand-in batch address);
    `content_compiler_tests` 105 pass on clang-cl. Five planted faults (no owner call; owner for CPU artifacts; no recipe
    in `Context`; no batch in `Context`; no release loop in `complete`) each failed the expected tests; restored by
    hash, 105 pass.
  - **Written, not yet built clean:** `modules/ContentCompiler/gpu/` (`CMakeLists.txt`, `GpuKindTypes.hpp`,
    `GpuBatch.hpp/.cpp`, `GpuKind.hpp` with `GpuRun<K>` and `RegisterGpuKind<K>`, `GpuFieldKinds.hpp/.cpp`),
    `assets/shaders/compute/ContentCompiler/ContentFields.slang`, `tests/integration_tests/ContentGpuTest/` (six
    scenarios, see the file header), three new codes in `ContentDiagnostic.hpp` (`GpuProgramRefused`,
    `GpuGraphShapeChanged`, `GpuPassFailed`), `add_subdirectory(gpu)` in the cc CMake file, and
    `ADD_SUBDIRECTORY(ContentGpuTest)` in `tests/integration_tests/CMakeLists.txt`. The shader module is not
    registered for the shared cook (a fault in it must not break other apps).
  - **Build state at the pause (2026-11-27 ~22:55):** the first build hit a race inside Lodestone's Slang build
    (`slang-embed` could not open a generated prelude; a retry passed). The second found one error of mine (fixed: the
    test needs `RhiSystem.hpp`). The third failed in `rhi_resources` (`CreateVideoBufferMessage` unknown): the video
    encode agent was editing RhiResources at that minute. She paused me until the other agents finish. **Next:** build
    `ContentGpuTest content_compiler_tests` in `build/content-compiler-agent`; fix compile errors in the GPU module (none
    seen yet, because the build never reached it); run `ContentGpuTest` from its folder; check for `Validation Error`
    and `VUID_NAME`; then planted faults (ready `Facts.Ready` skipped in `FinishRun`; the trigger removed; `Bind`'s shape
    check removed; the re-supply branch made a `continue`; `Blocked` treated as `Failed`; `* scale` to `+ scale` in the
    shader); then README Files rows and the review bundle.
  - At her request, Opus then took `add_subdirectory(gpu)` and `ADD_SUBDIRECTORY(ContentGpuTest)` out of the CMake files
    (temporarily, to free the other agents: a build of every target must not fail on code that never compiled). Both
    CMake files equal HEAD again; the files stay in the tree, untracked. `content_compiler_tests` rebuilt after the
    change: 105 pass. Section 3, "Resume here", has the steps to go on.
- **2026-11-27.** Back after 18 days (148 commits, none to `cc` code). Orientation facts:
  - `want` still asserts; she offered to hand it and the rest of `cc` to Opus. My `unwant`/`cancel`/`complete` and the
    `IngestValidation.hpp` fix are committed (by her).
  - Loom is mature: six Compile stages, Vulkan and WebGPU backends, path lists, aliasing. CC-R2 (wait on any
    `Created` supply), CC-R3 (`BufferImportDeclaration`, buffer `Supply`) and CC-R4 (`LastSubmit`) are built.
    **CC-R5 is not:** `LoomKeys.hpp` hashes with `consteval HashArxSv`, so no runtime-named resource exists, and a
    `cc` GPU kind cannot be a Loom pass. Loom fits as the viewer that imports `cc` artifacts.
  - New neighbours: `RhiContext` (Vulkan and WebGPU), `Bootstrap` (`ContentStage` opens bundles with no device),
    `ContentCooker` (stub, links no RHI), `EditorUi` (`EditProposal`, `Inspector`; unwired), `JsonDecode` for
    reflected types (an authored graph can be a JSON file), `SmallVector` across the engine.
  - Noise library (other agent): bases, `Fractal` + 5 rules, `Cellular3`, value nodes, `Warp`, `Affine`; kernels
    `NoiseBasisCS`, `NoiseFractalCS`, `NoiseCellularCS`, one fused sample graph. Not there: per-node mode A kernels,
    `Sampled` leaves, `Turbulence`, a lat-lon or sphere grid.
  - complexplanet (libnoise) uses Cache 26, ScaleBias 25, Turbulence 12, RidgedMulti 11, Add 9, Select 7, Perlin 6,
    Curve 5, Exponent 4, Multiply 4, Terrace 3, Max 3, Clamp 3, Billow 3, Const 2, Blend 2, Min 2, Voronoi 1. `Cache`
    is free in `cc` (shared recipes). Turbulence is the main shader gap.
  - PlanetGen (crust sim on Loom, HEALPix) is a separate track and not a `cc` consumer yet.
- **2026-11-09.** The noise shaders work is its own agent now (handbook `docs/noise-shaders-agent.md`), detached from
  this session at her request. She directs it; this role does not.
