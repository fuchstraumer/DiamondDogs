# Content compiler agent: handbook

Written 2026-11-07 by Opus, the planner and coordinator for the content compiler (`modules/ContentCompiler`,
namespace `cc`). This file stores what the other documents do not: the state, her open questions, the traps, the test
gaps and the log. Keep it current: add a fact when you learn it, and delete a fact when it stops being true.

| The topic | Lives in |
|---|---|
| The design, the rules, the decisions and their dates, T4 rows and counters | `docs/content-compiler-plan.md` |
| Kinds, recipes, keys, ingestion, the executor event table | `modules/ContentCompiler/README.md` |
| Why the code is as it is: rejected designs, proofs, bugs, fault audits | `modules/ContentCompiler/HISTORY.md` (read its Quick Index, then one card) |
| Scheduler, `Post`/`Yield`, `WorkerThreads`, the `Task` destroy assert, `Shared<T>` (not built) | `foundation/include/async/README.md` |
| Key encoding (version 2), known answers | `foundation/include/content/README.md` |
| `Describe`, `TypeInfo`, paths | `foundation/include/reflect/README.md` |
| What `cc` asks of Loom (CC-R1 to CC-R5) | `docs/rendergraph-api-spec.md`, "Requests from the content compiler" |
| **The current plan:** runs of minutes, segments, keys, stop, the disk store, coroutines, Loom requests CC-R6 to R8 | `docs/content-compiler-long-runs.md` |
| **The first long kind** (tectonics as a child process): for review | `docs/content-compiler-tectonics-plan.md` |
| Briefs given to Sonnet | `docs/agent-briefs/t2-*.md`, `t3-*.md`, `t4a-recipe-outputs.md` |

Do not copy those documents here. `docs/audit.md` gets one pointer line per session, not details.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. Compare with the log in section 5.
2. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
3. This file. Section 3, "Resume here", says what to do next.
4. Section 11 of this file: the noise graph editor. It is the plan that we build now. `docs/content-compiler-long-runs.md` waits until PlanetGen has settled.
5. `modules/ContentCompiler/README.md`, and `foundation/include/async/README.md` before you change the executor.
6. `docs/content-compiler-plan.md` only for a question of design: "Rules to keep", "T4 design: rows and counters". The rest is history.
7. `git status`. She stages and commits during a run. Never touch the index, and commit only when she asks.

## 2. How we work on this stage

- **The Loom Order model (CC7, decided 2026-11-07).** Opus writes the skeleton and asks questions on the parts that
  decide correctness. She answers, then writes those parts or delegates them. She may delegate more, because Loom fills
  her plate, and she still wants to understand each part as it lands. Teach first: concrete numbers, a small worked
  graph (the diamond in the plan), and the link to work she has done (Kahn's in-degree from Loom Order).
- **The agent writes its own code, with no builder subagent** (`working-relationship.md`, 2026-12-15). Build with one compiler per turn, clang-cl.
- **She takes messages to other agents herself when she says so.** Ask a peer only on her word, and treat its answer as input, not as her decision.
- **Design scope can grow; build scope needs a consumer** (her words on 2026-11-06, in the plan section "Beyond
  content"). Since 2026-12-28 the first consumer is the noise graph editor (section 11). PlanetGen's long runs come later.

## 3. State (2026-12-28, on the laptop, branch `workstream1` at `4d04c938`)

### Resume here

**Now (2026-12-30): Verity asks for five things, and they come before the NoiseLab stack below.** Verity (`vy`, `modules/Verity`) is the content store. V0 and V1 are committed at `b3125d13`; V2 is "Verity feeds `cc`".
The contract is `D:\docparse-storage\plans\verity-content-store.md`, sections 9 and 13. Her order: refuse `vy::Link` in params; schema hash in kind keys; `cc.Asset`; `cc.Tool`; child-process kinds with a restart limit.
**Requests 1 to 3 are committed (`3d4255c5`). 4 and 5 are built (2026-12-30), not committed.** `HISTORY.md`, CC-INGEST-06 to 08 and CC-EXEC-13. `Describe<T>::NotABuildInput` marks `vy::AssetId`; stored kinds state `ParamsSchema`.
**The schema hash is not in the keys (her decision, 2026-12-30).** A schema change raises a compile error, and migration functions in the content pipeline translate old data (remap an enum value, change metadata). Not every change needs a rebuild. Section 13, item 2 of the Verity plan still says the opposite.
**`cc.Asset`** takes the type name and the canonical JSON in its parameters. No digest and no table.
**Missing for V2, on Verity's side:** the step from a snapshot to `cc::AuthoredGraph`: flatten prototypes, turn each `Ref` into an input, drop `Link`, IDs and path hints. A type with a `Ref` or `Link` field cannot be decoded in a kind until that step has a form for it.
**Her answers (2026-12-30): both defaults stay,** 3 crashes in 600 s, and `Root::Retry` on a broken kind is refused until `ResetBrokenKind`. **Next: the Verity agent does the rest of V2.** This role waits for its requests, and V3 items 6 to 8 come after that.
**Split:** this role then does the V3 requests 6 to 8 of the plan's section 13. The Verity agent does the step from a snapshot to a `cc` graph (`MakeAssetNode`, `MakeToolNode` and `cc::Ingest`), the variant JSON form, and the plan's section 13 text.
**For the Verity agent, not sent:** `VerityV1AcceptanceTests.RealChildProcessKills...` can fail rarely under load (once in more than 60 runs). No data is lost. The kill can land after a journaled commit and before its `COMMIT` line. `AdvanceOracleTailIfNeeded` then replays the operations after the last `COMMIT`, and also applies the ones that the host had refused (`SKIP` lines, which the test does not read). Seed `0xc0ffee01`, operations 112 to 115.
**V2 test still open:** a real encoder kind (the foam chain) on `RunTool`. No shipped kind uses it yet, and no app shows `BrokenKinds()`.
She is fine with `cc` linking `verity_types` if a request needs it. `foundation` cannot: `verity_types` links it.
Checked against the code on 2026-12-30, before building:
   - `VerityRefs.hpp` is in `modules/Verity/types` (target `verity_types`), not in `foundation`. `content_compiler` depends on `foundation` only.
   - `ContainsLink<T>()` lets `vy::Ref` through. A `Ref` in `Params` would put the asset's id and path hint in the recipe key. It also does not compile for a type that contains itself through a vector (`SchemaHash` handles that).
   - `AssetSnapshot::ContentHash` hashes the whole file (id, name, tags, path hints), so it cannot be the key of `cc.Asset`. No code flattens prototypes yet.
   - A `SnapshotHandle` kept by a cached artifact stops all reclamation and uses one of 64 reader slots. `SourceTable` never drops an entry.
   - `noise.Graph` has no `Describe`, so it cannot be decoded as a struct.
   - `ChildProcess::Wait` blocks with no timeout; `Terminate` is safe from another thread.

0. **A clean-up pass by another agent ("Curator") changed `cc` and `GraphDocument` on 2026-12-28.** She explained it, and I read and tested it. What changed for an app:
   - `GraphDocument::Nodes()` is a flat span of `DocumentNode`. **A pointer from `Find()` or a reference into `Nodes()` dies at the next edit** (before, a `shared_ptr` kept the node). The inspector must copy the parameters first.
   - Undo is a list of deltas and not snapshots. A drag of one node in one step is one delta. **A drag of several nodes adds one delta for each node and frame**, so the canvas moves a selection once, at the release.
   - `LiveGraph::Refusal()` keeps the reason of a refusal until an edit works. A refused graph is not tried again without an edit.
   - `GpuProgramHold` is a counted handle (`IsValid()`, `Id()`). Destroy every hold, so also every `GpuGraphBinder`, before the `GpuBatch`.
   - A program's shape is its GPU nodes only (`HISTORY.md`, CC-GPU-08).
1. **NoiseLab step 3 (save, load, recovery) is built and tested (2026-12-28).** She staged most of it while it was in progress. Check `git log`, and apply review notes first if she has some.
   - **Her naming rule (2026-12-28):** a constructor parameter that would shadow a member takes a `_` prefix. It is in the style file. Older constructors still have the old form.
   - **The Curator's rewrite (`4d04c938`) left out `FrameAssembler::StartFrame()`.** All input was sent again in each frame. Fixed in `LabApp`; `lab-files.ps1` finds it. `docs/curator-field-guide.md`, CFG-ARCH-01, does not name that call.
   - **After it: the release flicker is fixed** (a moved node or a dropped wire was drawn at its old state for one frame; `NodeCanvas::released`). She confirmed it.
   - **The stack, agreed with her on 2026-12-28. Take it from the top:**
     1. **Sphere domain.** A plane or a HEALPix patch in place of `GridArea` (section 12, item 2). First, because a warp moves positions, and the domain decides what a position is.
     2. **Warp and turbulence** by moved positions, not by image (section 12, item 3). `NodesDomain.slang` has the math for fused graphs; it has no kernel and no `cc` kind.
     3. **More nodes and small gaps.** Proposals: scale, move and rotate the domain; slope from the gradient; tiling noise (`BasisSimplex4` and `NoiseFractal4` exist, so a torus in 4D is possible); a preview range outside -1 to 1; image export. Show her the list first.
     4. **Agent tools in NoiseLab, last** (her words: "appending the agent tools to the end"). Today only OceanFft links `modules/AgentTools`. Needed: commands for the document (kinds, add, remove, move, connect, set, undo, save, open) through `GraphDocument`,
        so a refusal has its reason; each action one undo step; a capture of the window and of one node, with its minimum, maximum and mean; the agent waits while she drags; check what the sidecar assumes about OceanFft. She wants to watch in her own window.
     Then the demo itself: port `complexplanet`, the globe with tiles, fused shaders.
   - **The goal: the `complexplanet` demo** (section 12). She does not want to rush it. Ask then: (a) the finest detail in metres a texel; (b) a globe or a map (I would pick the globe); (c) does she
     still have the settings of her `complexplanet` picture; (d) was there more after the cut in the Curator's text (`ImGuiLoomRenderer`, `Attach()`).
   - **Known:** previews cut off values outside -1 to 1; wires can pass behind nodes; a right click on a node does nothing; `cc::GraphAutosave` has no user; `ResourceContext::Tick` drops values after the fourth without a word.
   - **Writing style:** `.github/copilot-instructions.md`, "ASD-STE100 lite". Read it before docs or comments.
2. **Keep the two domains apart (her rule, 2026-12-28).** The document is the editing domain, and `cc` is the runtime. One transform with a fixed order is between them (`modules/GraphDocument/README.md`). I wanted
   to change the runtime for a need of the editor, and she caught it: "It's the same philosophy we already wrote `cc` for, you goofball!" Ask first whether the UI layer can do it.
3. **The store exists now: Verity (2026-12-30).** The old rule "stay away from The Truth" has ended. Verity has its own agent work: change `modules/Verity` only with her yes, and bring findings to her.
4. **Explain each round in plain English** (she asked on 2026-12-26): what was wrong, what it does now, what she would notice. No type names first. She likes compile-time invariants
   (`k_IsLegalMove`), and does not mind some more lines for them.

**Waiting, not lost:**

- Tectonics: `docs/content-compiler-tectonics-plan.md`, with four questions for her. Check it against the new PlanetGen code first ("Corrections" at its end).
- Section 7, step F (graphs that grow while they run): design only, until planet tiles need it. The noise editor does not.
- **Split `src/Executor.cpp`** (about 1,800 lines; her note, not a priority). Seams: the life of results and recipes (unused list, writes, sweep, commits), the start of runs (memory
  queue, `runNode`), and `Root`.
- **For the owners of the `planet.*` kinds:** the climate kinds boot a device, but look like CPU kinds. They must state `GpuUsage` before one of them is stored on disk. Not sent.

**Rules of thumb from the last rounds**

- A new state of a row: add the struct with `IsUnfinished` and `Shown`, add it to the variant in `RowState`, and add its moves to `k_IsLegalMove`.
- An app keeps the `IngestResult` while its graph is open. Without it, the recipes and the commits of the graph end.
- NoiseLab calls `CheckMemory`. It keeps unsaved work with `graphdoc::RecoveryFolder`, and not with `GraphAutosave`.

### Who does what

- **This session** works on the laptop, behind the scenes, so that PlanetGen can later cross over into a core module that uses the `cc` graph.
- **`PlanetGen Impl`** (Opus, BARKBOX) owns `applications/PlanetGen/continuum`, `erosion`, `patch`, `descriptor`. **Neon** owns `climate`.
  Stay out of `continuum`, its tests and `test_tectonics.py`: she has staged work there on BARKBOX.
- **The Loom agent** built CC-R6 to R8 (`RealizeInputs::SoleQueue`, a buffer `Supply` with a wait, the "Threads" section of the RenderGraph README), and
  she merged it on 2026-12-26. `cc` does not use it yet. She talks to that agent herself: send it nothing without her word.
- BARKBOX is reachable over SSH (`docs/lan-ssh.md`). Read there, and write nothing.

### In the tree

- **All `cc` work is committed on `workstream1`.** Section 7: `f10b9e66` (A and B), `cf28d1e7` (`CancelTrigger`), `0a882c71` and `f2b2709e` (states as types), `7bf79e7f` (C), `310bbd4a` (D),
  `e424e3e4` (a commit ends with its graph, `Root::Take`). `workstream0` was merged in `07288a94`. `master` has everything up to `5ae8bfbb`.
- Another message to the Loom agent needs her word.
- **Branches (2026-12-28):** each machine has one. All agents on this laptop use `workstream1`; BARKBOX uses `workstream0`. She merges both into `master`. The laptop sessions share this
  checkout, so one build runs in a tree at a time.
- `docs/` is ignored by git. Plans that live for a short time, such as `content-compiler-tectonics-plan.md`, stay out of git on purpose. Do not ask her to add them.
- `third_party/slang/` is untracked and not mine. Leave it out of a commit.

### Committed on 2026-12-26 (`20fbd933`, documents and scripts in `03d4cc91`)

Module READMEs have the rules. The main test of each row was seen to fail with a planted fault, or against the old code. Not tried with a fault: the refusals of a
bad `cc.Source` node in a graph file, the root that keeps its outputs after its row is freed, and the worker kind test in `cc`.

| Change | What |
|---|---|
| `Inputs::Get` | `ArtifactTable::entries` is a deque, so a reference survives an `Add` while a run is suspended. |
| Transient budget | `Executor::SetTransientBudget` (256 MiB), the longest unused freed first. Committed rows are never freed. |
| GPU image lifetime | `GpuBatch` holds a released image until the last submit of its program has finished. Before, no freed image gave its memory back (38 in the test), and a fifth program had no protection. |
| Source files | `cc.Source`, `SourceTable`, `Artifact::ReadBytes`, `"file"` in graph files. The key is the hash of the contents. |
| `WorkerThreads` | In `foundation/async`: `co_await workers.Run(work)`, no lock. `Executor::UseWorkers`, `Context::Workers`. |

**Results with steps 1 to 3 of section 11 and the clean-up** (2026-12-28, clang-cl Debug, zero validation messages): `content_compiler_tests` 286, `foundation_tests` 414, `graph_document_tests` 41, `planet_patch_tests` 29,
`ContentGpuTest` sixteen scenarios, `NoiseKindsTest` 49 nodes (25 planted faults, all caught). MSVC was not run.

**Results before that** (2026-12-28, clang-cl Debug, `build/ninja-clang-cl`, zero validation messages). On `e424e3e4`: `content_compiler_tests` 286, `foundation_tests` 414, `planet_patch_tests` 29,
`ContentGpuTest` fourteen scenarios, the climate kinds test. After `CancelTrigger`: `loom_tests` 383, `rhi_system_tests` 69, `LoomImageTest`, `LoomComputeTest`, `LoomDrawTest`, `LoomMeshTest`.
**MSVC and Release were not run.** No test covers: a node that waits until its inputs are triggered, the wait for all programs at the end of `GpuBatch`, a lost device.

### Built before, committed

Keys (encoding version 2), recipes, ingestion, several outputs per kind, the executor (rows and counters), graph files, three CPU field kinds, the GPU seam,
`GpuBatch` on Loom with three GPU field kinds, `foundation::ChildProcess`. `ContentCooker` is a stub.

### Open since the merge of `dev/lodestone` (2026-12-26). PlanetGen's code: ask her first

- `planet.ExtractContinuumPatch` still has the path `RunDir` in its params, so a second run into one folder can return the old patch. It needs two `cc.Source`
  slots (the JSON and the archive) and a `ContinuumArchiveReader` over bytes: one parser with two sources, which that agent accepts.
- `RefreshFrameCount` reads an archive that still grows. `cc` must never cache it.

### Tags to propose (their owners decide; nothing was sent or changed)

| Kind | Tag |
|---|---|
| `planet.ConnectedOceanPatch`, slot `Height` | `Field2D/HeightM` |
| `planet.ExtractContinuumPatch`, output `StartM` | `Field2D/HeightM` |
| `planet.ExtractContinuumPatch`, the other outputs; `planet.ClimateTile` | `Field2D/` and the quantity with its unit |
| `planet.ClimateSphere` | A layout of its own, such as `Sphere/TempC`. It is stored as an N x 1 `Field2D` today, so a sphere fits every patch slot. |

### Gaps that remain

- **Small:** kind versions are by hand and drift (14 commits touched the climate after its kinds went to version 2). A planet's key must come from
  `PlanetConstants`, not from the descriptor (`planetgen-descriptor-plan.md`, item 4). `planet.ClimateTile` boots a device and solves a whole climate for each tile.
- **The store:** a kind that starts a program which writes its own file pays for a second copy (1.8 GB at order 9), and nothing was timed. The names have no
  user interface. Nothing marks a result of an older program yet.
- **The memory budget:** only the GPU field kinds state it. Both default budgets come from the machine, so an app need not set one.
- **RAM and disk:** committed results that are not on disk stay in RAM: about 19 MB for each committed erosion patch and 12.6 MB for a climate
  sphere of order 8 (computed from the sizes, not measured). All `planet.*` kinds are `MemoryOnly`. `StoreUse::Disk` on them would end that; it is Neon's and PlanetGen's code.
- **GPU:** no test for a lost device, or for the teardown of two programs that wait for each other.
- **Large:** no CPU to GPU edge. Artifacts have no domain (a sphere field is stored as N x 1). No variable count of
  inputs. No early cutoff, no verify mode, no store of authored graphs. Noise mode A and B are not kinds yet.

## 4. Traps and open items

- **Artifacts and threads.** Work on a worker may read the params and an `Artifact&` that the run got before. It must not call `Inputs` or `Context`.
- **`ResourceContext` knows 4 consumer timelines** (`k_MaxConsumerTimelines`), and Loom ignores a registration that fails. A graph that reports
  `PendingValue()` and then stops blocks every destroy in the context. Report `LastSubmit().Value`.
- **A GPU test that passes can pass by luck.** Block the queue with a submit that waits on a timeline of the CPU (scenario 8 of `ContentGpuTest`). I explained one
  uncaught fault wrongly before I did that.
- **`Executor::Idle()` is true while runs wait for memory.** It is made for the teardown. To know that a graph is done, look at the state of each root.
- **Started runs finish**, except for a kind that is `StopUse::StopsEarly`.
- **`HoldsFrame` can miss** a bad destroy in the batch that the running `Tick` resumes now. It never reports a good one.
  The assert itself has no test, because a Debug assert opens a dialog.
- **Key encoding version 2 changed every blob key too** (`HashBlob` hashes the version). The next change of it makes every stored result a miss.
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

**Scripts of this role** are in `docs/agent-scripts/cc/` (ignored by git):

- `shard.ps1 -only graph_document`: one of the sharded suites.
- `all.ps1`: `content_compiler_tests`, `foundation_tests` and `graph_document_tests` in shards, `planet_patch_tests` and `ContentGpuTest`, all at once, with a count of validation messages. About 10 to 20 s.
  A leftover `GTEST_TOTAL_SHARDS` makes a run skip tests and still exit 0: check the counts.
- `noise.ps1 [-Gallery <folder>]` builds and runs `NoiseKindsTest`, and `noise_sheet.py` makes a picture of the gallery (`py -3.13`, which has numpy and Pillow).
- `faults.cmd core|store|commit|document|noise [up to 9 names]`: planted faults. It compiles a changed copy of one file outside the tree, and links it in front of the built libraries. Build the tree first.
  The whole `core` set takes 5 minutes: name only the faults that a change can affect. A name that starts with `t_` in `core` must not compile. Known to pass: `b_order_ignored`, `b_no_wait_at_the_end`.
- **The laptop has a slow mode** (about five times slower, probably its power profile). `planet_patch_tests` takes 3.5 s in the fast one and 19 s in the slow one. Look at that number before you
  look for a regression.
- `faults.cmd tools [up to 9 names]`: outside programs (39 faults, nine take about 40 s). A crash or dialog fault only shows with the error mode of a desktop app; the test sets it.
- `faults_schema.py <temp folder> [names]` (`py -3.13`, 35 s, needs no build): faults in headers that a `static_assert` must find.
- `lab.ps1 [-Name x] [-Frames n] [-NoBuild] [-Extra ...]`: builds and runs NoiseLab in a window and prints the path of the capture. `lab-stress.ps1 [-Rounds n] [-Edits n]`: random edits beside `ImGuiTest --stress`, and a comparison of the pictures.
- `lab-files.ps1`: drives a real NoiseLab window with messages: crash, restore, close, save, the shortcuts, the Open dialog (40 s). `units.ps1 [-Only platform_system]`: the small suites at once.
- `faults.cmd lab [names]`: canvas, Inspector, menu, edits, and the readers of `GpuBatch` (30 faults, 40 s). `faults.cmd retire`: NoiseLab with a held GPU, for the order in which images go (40 s, run it twice; it opens windows).
- `wire-edit/`: the measurement of section 11, step 1. `both.ps1 <out folder>` compiles `measure.cpp` in Release and Debug beside the tree (5 s). Run `measure.exe` alone: GPU timings disturb each other.
  `MEASURE_PLANT=1` with `MEASURE_VALIDATE=1` must print a validation message. That works in Debug only: Release has no validation.
- `build-release.cmd <targets>`: as `cc-build.cmd`, in Release.
- `edlib.py`: `edit(path, [(old, new)])`, exactly one match each, for LF and CRLF files.
- Climate: `planet_climate_tests.exe --gtest_filter=PlanetClimateM4.ContentCompilerClimateKindsRun`, from its own folder.
- Web: `/d/emsdk/upstream/emscripten/em++ -std=c++23 -msimd128 -Wall -Ifoundation/include -Imodules/ContentCompiler/include -Imodules/ContentCompiler/src <file> -c`.

**Build and test.** `docs/agent-scripts/cc-build.cmd <targets>` builds Debug in `build/ninja-clang-cl`, and `cc-run.ps1` runs several test programs at once and
counts validation messages.

- **`python` on the laptop is LLVM's embedded one.** It ignores the folder of the script, so `import` of a file beside it fails. `py -3.13` is the normal one (from Neon's handbook, not tried here).
- **`cmd` on the laptop does not run a program from the current folder** without a path.
- **Small variants beside the tree** are the fast way for faults in one source file: compile that file and its test alone against `foundation.lib`, all
  variants at once. Faults in the tree build one after another.

- **`%errorlevel%` inside a `cmd` `for` block is read when the block is parsed**, so it reports a stale exit code. Read
  exit codes in PowerShell with `$LASTEXITCODE`.
- **A restored file can keep an older timestamp, and ninja then skips the rebuild.** After restoring a planted fault,
  touch the file or check that the object rebuilt.
- **She edits Loom while agents build.** A Loom failure in a build that ran during her edit may be her work in progress
  (it was, on 2026-11-07). Check `git diff` and the file's write time before blaming a change.
- **Check what exists before planning a move.** CC-R1 planned to move `GpuWait`; `rhi::GpuWait` already existed.
- **The known-answer keys come from `tests/unit_tests/foundation/content/known_answer_keys.py`.** Run it with `--old`
  to prove it still reproduces the version-1 keys before you trust its new output.

## 5. Log

- **2026-12-28, NoiseLab step 3.** The format, `DocumentFile`, `RecoveryFolder`, file dialogs, the bar and the questions. **Tests with simulated input did not see that a real window took no input after 1024 events: drive the real window too.** A test with 1000
  nodes found an 86 s load. No MSVC or Release build.

- **2026-12-28, NoiseLab step 2 and a review.** The review found that rule 2 of the previews was broken: `ResourceContext::Tick` reads four values, and the app's came after those of the batch. My note "no fault proves this" was the sign,
  and I had left it. **When no fault can break a rule, first check that the rule holds.** I did not take one advice (an empty `Ready` once the work is finished): that wait is the only GPU dependency. Every fault of `lab` was caught.

- **2026-12-28 (end of step 1).** All suites pass in Debug, NoiseLab builds in Release, OceanFft builds and was not run. She staged it, and liked the previews: she has not seen a node graph do that so easily, in UE5 or Slipspace. Compacted at her request before step 2.
- **2026-12-28 (night, the app).** Step 4, part 1: `NodeCanvas` in EditorUi (17 tests, five planted faults caught), `AppImages` in `imgui_loom`, `GraphSettings`, and `applications/NoiseLab` with live previews. Found an old race in `imgui_loom`: it took a ticket for a submitted upload. She said that all agents share `ImGuiModule`, and was very happy about previews on each node.
- **2026-12-28 (after the reinit).** Read the clean-up of the other agent against her explanation. All suites pass. `NoiseKindsTest` did not compile with the new `Nodes()` (not on that agent's list of tests): fixed. Rewrote the document faults for the delta undo: two of them found a gap in the tests, and one new test closes both. `d_merge_never` passes on purpose (it costs memory only). Wrote the plan for the app.
- **2026-12-28 (late).** Steps 2 and 3 of section 11 built, and committed by her as `2a88c316` and `ca05306a`. Compacted at her request before the app, while the source tree had other changes in it.
- **2026-12-28 (night).** Read everything after the compaction; git agreed with this file. Measured step 1 of section 11, and changed no engine code in that part. Then, on her word: the cleanup of old programs, `modules/GraphDocument`, and the noise kernels and kinds. My reference was wrong once (Jordan), and not the shader. The numbers weaken my speed argument and leave the others. Found that the
  noise kernels do not cook. She pointed me to Lodestone's `USAGE.md`, because the Loom agent made many mistakes with it.
- **2026-12-28 (evening).** Section 7 is done except E and F. Talked about what comes next: she chose noise graphs before tectonics, and asked for this plan (section 11). Compacted at her request.
- **2026-12-28 (merge).** Merged `workstream0` on her word while she reviews steps A and B. All suites pass, and the merge changed one line of `cc`: the store asks for plain files. `git stash push`
  with paths fails halfway here, because `docs` is ignored: the stash is complete, but the files stay and are staged. Compare them with the stash, then restore those paths from HEAD.
- **2026-12-28.** Built steps A and B of section 10. The crash was seen in a test before the fix. Found on the way: an image that two programs share was freed too early, and a failed
  pass stayed triggered in Loom. She asked for Loom errors in one package at the end of the turn; there was one, a missing call and not an error. Sent on her word. Compacted while she waits for that work and the merge.
- **2026-12-28.** Read everything again after the compaction. All work of the last round is committed and merged. Built nothing. She chose section 7 before tectonics, and the default for driver changes. Found by reading: the tectonics plan would get no
  checkpoint from the last segment, and its main promise needs options per segment (the plan, "Corrections"). No app runs an `Executor` or a `GpuBatch` today.
- **2026-12-27.** Wrote the tectonics plan and section 10. She asked whether section 7 should come first, and whether we both got distracted: the order "tectonics, then the GPU items"
  was mine in "Resume here", and I followed it without asking again. Compacted at her request.
- **2026-12-27.** Built parts 5 and 6 of section 9. The save tests found two faults in the JSON code of `foundation` that would have damaged saved graphs (`HISTORY.md`,
  CC-INGEST-04).
- **2026-12-27.** Built the payload tags. The open question of section 8 (layout or meaning) is answered with both, general part first. Trap: a shard variable that my own script
  left set made a fault look like a race (`HISTORY.md`, CC-TEST-01).
- **2026-12-27.** Built section 9, parts 1 to 4, after the compaction. 48 planted faults caught; four passed at first and got tests. A compile of single files with em++
  (`D:\emsdk\upstream\emscripten\em++`) found that `writeStored` was not a coroutine on the web. The fault script is `faults6.py` in the scratchpad.
- **2026-12-27.** She read the budget code and asked for the same for RAM and disk, and for a warning and a safe exit in place of a crash. Section 9 is the result. She called this
  kind of "boring" core work what pays off in reliability months later. Compacted at her request before the build.
- **2026-12-27.** She asked whether kinds should state their memory now. Checked: the climate kinds hold the thread for a whole run, so two never overlap; the GPU field
  kinds end when they record (item 3). She agreed: tectonics states it from birth, GPU field kinds with item 3 (required there), climate when it stops blocking (Neon's).
  Removed `Quality`, and fixed the commit gap.
- **2026-12-27.** Read the review of the docs agent (section 7) and checked it (section 8). Built the GPU memory budget and corrected the README. She asked whether
  `VK_EXT_memory_budget` helps: it does, and `ResourceContext` has it since 2026-11-04.
- **2026-12-26.** Built the store on disk. Three choices of mine beyond the plan, told to her: a kind opts in; a stored result is looked up before its inputs are
  wanted; the size limit counts only results with no name.
- **2026-12-26.** Built stop and progress. She asked for a plain English review after each round: she knows what `cc` is for, and the source details are what
  she loses. **She understands coroutines, and why we use them.** I read her wrong and explained what one is. What is hard is the C++ API (the promise type,
  `get_return_object`, `suspend_never` and `suspend_always`) and applying it correctly in code, and that needs constant practice. So show the API at work in
  our own code.

- **2026-12-26.** New instance on the laptop; the context of the last one was lost. Read all `cc` documents and code, and surveyed PlanetGen. Four fixes, then
  `WorkerThreads`. BARKBOX's copies of this file and of the plan equalled the laptop's; 76 documents that the laptop did not have are now in `docs/`.
  The roadmap with phases 1 to 4 and the questions G2 and G5 are on neither machine, so they were probably only in the chat. Asked
  `PlanetGen Impl` ten questions on her word; its answers shaped `content-compiler-long-runs.md`. She agreed to all three forks there. Two of my statements were wrong
  and she or a peer found it: I blamed Loom for a block that is PlanetGen's own loop (`Tick` never blocks), and I said that `ResourceContext`
  protected a freed image. The Loom agent planned CC-R6 to R8, and its warning about timelines led to the leak in `GpuBatch`. She agreed to
  its picks. Compacted at her request at the end of the day.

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
  - PlanetGen (crust sim on Loom, HEALPix) is a separate track (since 2026-12-22 it has four `cc` kinds: section 3a).
- **2026-11-09.** The noise shaders work is its own agent now (handbook `docs/noise-shaders-agent.md`), detached from
  this session at her request. She directs it; this role does not.

---

## 6. Quick Update (2026-12-27 — Docs Reorganization, No Code Changes)

- Rewrote `modules/ContentCompiler/README.md` into a concise, present-tense technical spec in **ASD-STE100 lite** (architecture, file layout, kinds, keys/ingestion, graph JSON/sources, executor/cancellation/budget/disk cache, GPU kinds, key caveats, and tests).
- Moved design rationale, executor `want()` invariant proofs and diamond trace, GPU timeline-retirement traps, and planted-fault test-verification notes into a sibling, git-tracked `modules/ContentCompiler/HISTORY.md` with a top-of-file **Quick Index** (`ID | Subsystem | Outcome | Summary | Symbols / Flags`) for low-context lookup.
- Updated `CLAUDE.md` with the `README.md` vs. `HISTORY.md` split and ASD-STE100 lite prose rule. Going forward, keep `README.md` strictly current-state and append new design decisions, sweeps, or bug post-mortems as indexed cards in `HISTORY.md`.

---

## 7. Architectural Review & Refactoring Priorities (2026-12-27 — Author-Approved Direction)

Follow-up architecture review against the scaling roadmap (RenderGraphs, PlanetGen multi-stage pipelines, and UE PCG-style wide procgen noise graphs). Author reviewed and confirmed all seven items below; incorporate into the refactoring plan before expanding kind count:

1. **Decouple `GpuBatch` from whole-`AuthoredGraph` 1:1 Loom graphs:**
   - Current single-`GpuProgram`-per-graph-shape design breaks on frequent topology edits, clobbers `RecipeId → (Program, Node)` mappings when two graphs share a recipe, forbids CPU ↔ GPU interleaving, and creates a VRAM bandwidth cliff on 100-node PCG graphs.
   - **Direction:** Move toward compiling connected GPU islands with explicit/automatic CPU↔GPU boundaries, and reusable per-kind compute pipelines or fused subgraph lowering for wide noise/PCG chains. Fix multi-graph recipe mapping clobbering in `Bind`.
2. **Semantic payload typing + generalized GPU resource descriptors (do before adding more kinds):**
   - `ArtifactKind` (`CpuBytes`, `GpuImage`, `GpuBuffer`) cannot catch mismatched payloads at Phase-1 `IngestValidation`; `GpuImageShape` hardcodes 2D `R32Float` in `General`/`ComputeShaderUAV`.
   - **Author's direction:** Do **not** add compile-time C++ declared payload types (breaks runtime authored graphs). Add a **string-based key/tag** on `Slot`/`Output` for semantic payload type checked in Phase-1 `IngestValidation` as a stepping stone toward a fuller payload-descriptor system, and expand `GpuImageShape` to cover real image formats/dimensions/mips/layers/buffers and sampled vs. storage usage.
3. **Distinct `Recorded` state on `NodeRow` for async GPU passes (high priority):**
   - Returning `KindStatus::Succeeded` at record time poisons the cache if `GpuBatch::Tick` later hits `PipelineFailed` or allocation failure, and breaks downstream CPU consumers / `ArtifactStore` / `RootView` error reporting.
   - **Author's direction:** Add a distinct `Recorded` state on `NodeRow` so same-batch GPU dependents can still chain into the same Loom `Tick`, while CPU dependents, `RootView`, and `ArtifactStore` wait for `Ready`, and late GPU failures cleanly transition the row to `Failed` + `failDependents`.
4. **Reclaimable transient recipes & mimalloc arenas for scrubbing/heavy recipes:**
   - `SetTransientBudget` evicts `Artifact` bytes, not `RecipeTable` entries, `Executor::rows`, or `GpuBatch` mappings—60 Hz interactive slider scrubbing leaks hundreds of MB of permanent transient recipe metadata.
   - **Author's direction:** Combine both approaches—support reclaiming `Idle` transient recipes (slot reuse + generation counters like `ArtifactTable`) as a baseline refinement, and use dedicated **mimalloc arenas** for transient scrub scratch / realized recipes with significant RAM footprints.
5. **Prepare for dynamic / hardware-adaptive graph expansion (`AuthoredGraph`):**
   - `Executor` currently holds `const RecipeTable*` (strictly static/applicative DAG), which blocks data-dependent fanout (PlanetGen tile trees, PCG spatial partitioning/loops).
   - **Author's direction:** Keep `RecipeTable` / `Executor` open to dynamic subgraph expansion (`AuthoredGraph` subgraphs expanded optimally for the current platform and hardware, e.g., choosing how to evaluate complex compute chains).
6. **Re-evaluate hardcoded 2-value `Quality` (`Preview` / `Final`) in core recipe keys:**
   - Real domains (PlanetGen HEALPix orders, tile resolutions, solver fidelity) are multi-axis/numeric rather than binary, so most kinds will set `QualityUse::Ignored` and carry resolution/LOD in `Params`.
   - **Direction:** Revisit whether `Quality` belongs baked into `cc.RecipeParams` or should become an editor/graph-level parameter override.
7. **`ArtifactStore` in-memory LRU index & cross-machine `Origin` safety:**
   - Rescanning the store directory on every `FinishWrite` (`deleteOverLimit`) will hit an NTFS cliff if disk caching is used on fine-grained tiles/PCG outputs; also `Origin` is unchecked across machines (laptop vs. BARKBOX).
   - **Author's direction:** Add a reusable **LRU container to `foundation` containers** (`todo` for `foundation`) and use it to index `ArtifactStore` in memory at `Open` instead of rescanning on every write; add optional backend/determinism fingerprint checking for non-deterministic GPU results.

---

## 8. Check of section 7 against the code (2026-12-27, by the `cc` agent; read, not run)

All seven items are real. Additions and corrections:

| Item | What the code says |
|---|---|
| 1 | Worse than written. **Two equal GPU nodes in one graph** are one recipe, and `Bind` keeps only the last node. A consumer linked to the other node finds a row that does not hold the image, and `SupplyAgain` asserts, because the image is still `Recorded`. Two programs that share a recipe reach the same assert. `ContentGpuTest` has no such graph. Also, a held image waits only for the timeline and the claims of the program that made it, not of another program that reads it. |
| 2 | **Tags done 2026-12-27; `GpuImageShape` is open.** Agreed. All four `planet.*` kinds pass `CpuBytes` only, so a temperature fits a height slot. Open: does a tag name the layout or the meaning? `cc.Source` makes any bytes, so it needs a rule. |
| 3 | Agreed. It cannot reach `ArtifactStore`, because a stored kind has only `CpuBytes` outputs. Add: a failure is remembered for the session, so a failed allocation needs a way to be tried again. |
| 4 | Agreed on reclaim. An arena frees all at once and recipes die one by one, so an arena fits scratch and not the recipes. `IngestResult` holds ids without a count, so reclaim needs a rule for who holds an id. |
| 5 | Agreed. Rule to keep: if two ways to expand can give other bits, the choice is in the key. |
| 6 | **Done 2026-12-27.** Agreed, and it had a deadline. No kind calls `Context::Level`, and the climate kinds do not state `Ignored`, so Preview and Final solve twice. Removing `Quality` changes every key, so do it before the first long kind stores a planet. |
| 7 | `containers/LruCache.hpp` exists since 2026-11-08 and nothing uses it. Its limit is a count of entries; the store needs a limit in bytes, and pins. An index in memory does not see the writes of a second process. |

**Found on the way: a commit does not reach the inputs.** `addWant` raises `Strongest` only on rows that this call starts, and on the target. If a scrub made the slow
inputs, a later commit keeps and stores only the target. The inputs stay transient: they can be freed, and they are never written to disk.
The old README stated the rule for transience; the store made it matter. **Fixed 2026-12-27** (`HISTORY.md`, CC-EXEC-05). What remains: a scrub result larger than the
transient budget (256 MiB; a checkpoint of order 8 is 450 MB) is evicted when its last consumer ends, so a later commit cannot save it. A rule for that is her decision.

The README and `HISTORY.md` corrections from this check are made (2026-12-27).

---

## 9. RAM and disk limits: the plan (approved by the author, 2026-12-27)

**All six parts are built (2026-12-27).** Beyond the plan, told to her: the default RAM budget (available RAM less an eighth of the total); a run that states more than the machine's
RAM fails; the default disk reserve (10 GiB); a limit on results that wait for the disk; after a failed write only the newest result stays, not all; `Root::Retry`.

**Why.** Her words: Unreal "kept freaking crashing" while it converted assets, because it took all system RAM, and once asked for 200 GB. `cc` must only use RAM for work
that runs now, clean up after itself, and never take the machine or somebody's work down with it. An estimate may be inexact; some guard is better than none.

**Facts, checked in the code on 2026-12-27**

- `foundation` has no query for system memory, free disk space or CPU caches.
- **A committed result never leaves RAM, also when it is on disk.** This is our own small copy of the Unreal failure.
- Her laptop: 31.8 GB of RAM, a commit limit of 104.5 GB. "Available virtual memory" says that all is well long after the machine crawls. Budget against RAM.
- `WriteWholeFileMapped` makes the file at its full size first, so a full disk fails cleanly today. The store's 64 GiB limit does not look at the free space.
- `ChildProcess` puts each child in a job object (`CreateKillOnCloseJob`), and the job has no memory limit.
- A `Queued` row has no coroutine, but it pins its inputs in RAM.

**Build now, in this order. Tests first, planted faults after, as always.**

1. **A RAM budget.**
   - `foundation` gets a small query: total and available RAM, the commit limit and what is left of it, and the memory of this process. No elevation is needed
     (`GlobalMemoryStatusEx`, `GetProcessMemoryInfo`). One source file per platform, as with `ChildProcess`. `content_compiler` also builds for the web, so it needs a version there.
   - A kind states `RamBytes(const Params&, const Inputs&)`, the same form as `GpuMemoryBytes`. A kind that starts a program states the RAM of that program.
   - One queue for both, not two. A run gets all that it needs at once or nothing, so two runs can never wait for each other. `GpuMemoryQueue` becomes a queue over two amounts.
   - Trap: each rule must hold per resource. A run that is too large for the GPU budget must be alone among runs that hold GPU memory, and not among all. A run may pass the oldest
     one only if it does not take from what the oldest one waits for, or if older runs alone hold that one back.
   - Open, pick a default and tell her: the default budget. For the GPU it is 0 (take turns), because the core cannot know the card. For RAM the core can ask the system.
2. **A disk reserve.** Before a write, compare the exact file size with the free space (`std::filesystem::space`, `available`) less a reserve. Delete old unnamed results to make
   room, then refuse with an error of its own. Another program can take the space in between, so the create at full size stays the real guard.
3. **Results leave RAM when they are on disk.**
   - A row that is stored and that nobody wants can be freed, `Committed` or not. A want loads it again from the file, mapped, which costs no private RAM.
   - A result of a `StoreUse::Disk` kind that is not stored yet is written before it is freed. This bends "a scrub writes nothing", for these kinds only. It closes the hole that a
     450 MB scrub result is lost before the commit (`HISTORY.md`, CC-EXEC-05).
   - Traps: `NodeRow::IsStored` is set when the write is queued, not when it has ended, so this needs a state of its own, and a failed write must keep the result. `writeStored`
     relies on "a Committed row is never freed", so the write must hold its artifacts. A row can be wanted again during its write. `freeUnusedOverBudget` loops until it is under the
     budget, and must not spin on a row that waits for its write.
   - What stays: committed results of `MemoryOnly` kinds are still never freed. Count them, and tell her the number that a session can reach.
4. **A hard limit for programs that we start.**
   - `ChildProcessDescription` gets a limit in bytes, and 0 means none. In the job: `JOB_OBJECT_LIMIT_JOB_MEMORY` with `JobMemoryLimit`. It covers the child and everything that it starts,
     and it counts committed memory. An allocation above it fails inside the child.
   - `ChildExit` reports the peak (`PeakJobMemoryUsed`), so a kind can compare what it stated with what was used. That is how wrong estimates get found.
   - Test it with a mode of `child_process_helper` that allocates. A child may crash when an allocation fails: that is a failed run with a clear message. `cc` remembers
     failures for the whole session (section 8, item 3), so this one needs a way to be tried again.

**Later, after the payload tags**

5. **A pressure warning.** `cc` cannot prove a leak. It knows what its results and running kinds should use, so it can see that the process grows well past that. Then: start no new work,
   free and store what it can, report it. **The app decides whether to exit**, not `cc`.
6. **Save the authored graph.** Results can be made again; three hours of edits cannot, and nothing saves a graph today. The file is tiny, so save it after each edit, not only in an
   emergency: one request of 200 GB is faster than any warning.

CPU cache sizes (her idea, for non-temporal stores in SIMD kernels) are easy to add to the same query when a kernel needs them. She said that it is not important now.

---

## 10. What is left of section 7: the order (all of it before tectonics, her decision of 2026-12-28)

Done: item 6 (`Quality`), the tags of item 2, and steps A and B below (2026-12-28; `HISTORY.md`, CC-EXEC-09, CC-GPU-04, CC-GPU-05). The rest, with the ones that give wrong results first:

| Step | What | Why here |
|---|---|---|
| A | **The crash with two equal GPU nodes** (section 8, item 1), and the same recipe in two programs. First a test that crashes: it was found by reading and never seen. | The only known crash |
| B | **Item 3, a `Recorded` state.** A GPU run counts as done when it is recorded. If the GPU fails later, `cc` still says "succeeded". With it: GPU field kinds must state their memory, and the memory stays held until the GPU has finished. | Wrong results that look right. Do it with A: both change how `GpuBatch` maps recipes to nodes |
| C | **Done 2026-12-28** (`HISTORY.md`, CC-EXEC-11). Item 4, recipes of a scrub are freed. | |
| D | **Done 2026-12-28** (`HISTORY.md`, CC-STORE-03 to 05). Item 7: the index of the store, compression, the card and driver in the key. | |
| E | **Item 1, GPU islands,** CPU to GPU edges, and `GpuImageShape` for real formats, mips, layers, buffers and sampled reads. | A large design. It needs a talk with her first, and noise graphs as the consumer |
| F | **Item 5, graphs that grow while they run.** | Design only, until planet tiles need it. Rule: if two ways to expand can give other bits, the choice is in the key |

**E is now part of the noise graph editor (section 11, steps 1 and 5). F waits for planet tiles.** Tectonics comes after the editor.
No app runs an `Executor` or a `GpuBatch` today (checked 2026-12-28), so only tests reach this code.

### Results of another card or driver (part of D)

**Her decision (2026-12-28):** a flag on content that is built with the GPU, for engineers and not for users. The default is to make it again after a driver change. A kind can opt out.

**The rule, decided 2026-12-28:** make a result again when the old data can be *wrong*. Keep it when it is only *not repeatable*. Planets opt out: a run on a new driver gives another
planet and not a more correct one, and a kept checkpoint is still a valid start. Two different cards never share a result. She called it "the correct path", and was glad that planets
showed this case before the opposite became an invariant.

**How it is built (she agreed, 2026-12-28):** the driver is in the recipe key of the kinds that keep the default, and the store compares nothing.

- Everything below such a result misses too, CPU kinds included. A comparison in the store would leave those old.
- An old result keeps its own key. So a new run cannot overwrite a file that has a name, and a return to the old driver finds the old results.
- The card is in the key of every GPU kind, with or without the flag (`content-compiler-long-runs.md`: never share a key between two cards).

---

## 11. The noise graph editor: the plan (agreed with the author, 2026-12-28)

**Goal.** A small app in which she builds a noise graph from nodes, over `cc`, and sees each node live. It is the first real user of `cc`, and it brings tests for graphs that are built and
edited at runtime.

**Decided by her**

- Noise graphs before tectonics. PlanetGen still changes too much.
- No store ("The Truth") in the near term. Undo is local to the graph document, so that a store can replace it later (first with snapshots, and with deltas since the clean-up of 2026-12-28).
- We write the canvas and the wiring ourselves, and iterate on them locally for a good while. No node editor library.

### What exists (checked 2026-12-28, by reading)

| Part | State |
|---|---|
| Noise shaders (`assets/shaders/compute/Noise`, its README, `docs/noise-shaders-agent.md`) | A good library. Kernels for one node exist only for the sources: `NoiseBasisCS`, `NoiseFractalCS`, `NoiseCellularCS`. They write `float4` (value, gradient) to a **buffer** over a `PlaneGrid`. `cc` fields are `R32Float` images. |
| Kernels for add, mix, curve, select and the other value nodes | None. The node types exist (`NodesValue.slang`), but only for a fused graph. |
| C++ kinds for noise | None. |
| Parameter panel | Almost free: each kind has a reflected `Params`, and `EditorUi`'s `Inspector` draws those and sends `EditProposal`s (`Preview` while dragging, `Commit` at the release: `Transient` and `Committed`). |
| Saving | `GraphAutosave`, `WriteGraphJson`. They accept unfinished graphs. Node positions have no place in the file yet. |
| Canvas | None. "The graph canvas" is one line in `docs/editor-agent.md`. |

### Three problems that an editor meets at once

1. **One loose node stops everything.** `Ingest` refuses the whole graph if one required slot is open, and a new node always starts like that. Needed: run the complete part, and mark the
   nodes that are not complete and everything below them, with the reason for each.
2. **Each new wire rebuilds the GPU side.** `GpuBatch` has one Loom graph for each graph shape, and it is never removed. My direction: **one small reusable program for each kind of node**, so a wire
   only decides which image goes in. That is the first half of step E. It should also remove most of the special cases for equal nodes and shared recipes, and it lets CPU and GPU nodes mix.
   The price: more and smaller submits. Loom orders passes by row, so a chain of nodes needs one submit for each level. **Measure both before the change.**
3. **Warp does not fit "one texture for each node".** It asks its input for values at moved positions, also outside of the texture. It needs sampled images with a border. Not in the first version.

### The order

1. **Done 2026-12-28, with another result: see "Step 1: the numbers".** Measure, then change `GpuBatch`. The time of `AddProgram` for a wire edit (5, 20, 100 nodes), against the time of one submit for each level. If the numbers agree with the direction: programs by
   kind. All scenarios of `ContentGpuTest` must still pass. Show her the numbers before the change.
2. **Done 2026-12-28:** `modules/GraphDocument`. **A graph document with no UI.** Add, remove, connect, disconnect, set a parameter, undo, redo. It gives `cc` the part that is complete, and the reasons for the rest. **The test that she wants:** thousands
   of random edits, and after each group the results must equal those of the same graph built from scratch in a new session. Include edits while runs are in progress.
3. **Done 2026-12-28:** `noise_kinds` in `modules/NoiseGraph` (21 kinds), and `NoiseKindsTest`. **The first noise kinds,** and the kernels that are missing. `R32Float` output. Test against the CPU kinds or the numbers in the noise README.
4. **The app:** canvas, inspector, a live preview on each node (a color map pass to a format that ImGui can show), autosave, `CheckMemory` once a second.
5. **Warp,** with the second half of step E: sampled reads, borders, real formats and mips.

Graphs that grow while they run (step F) are not needed for any of this.

### Step 1: the numbers (2026-12-28)

Release, no validation, 512 x 512 images, the three toy field kinds, a root on every node, medians of 25, two runs that agree. Every last image was checked. The reusable programs were driven
directly, without the executor (it adds about 0.1 ms for 100 nodes).

| Case | Today | Reusable, per kind, 16 lanes | Reusable, one graph for all kinds |
|---|---|---|---|
| One wire, one node runs again: 5, 20, 100 nodes | 1.5, 1.6, 2.4 ms | 0.1 ms, any size | 0.1 ms |
| of that, `AddProgram` on the calling thread | 0.14, 0.18, 0.4 ms (**Debug: 1.8, 6, 27 ms**) | 0 | 0 |
| All of 100 nodes in 7 levels, no new wire | 0.8 to 0.9 ms, 1 submit | 0.9 ms, 13 submits | 0.75 to 0.8 ms, 7 submits |
| All of a chain of 100 | 0.9 to 1.2 ms, 1 submit | 3.7 ms with 2 frame slots | 2.2 ms with 16 slots, 2.8 ms with 4 |

- Most of today's 1.5 ms is the wait for the new program's shader objects, on Loom's thread. Real noise shaders cost more: `NoiseCellularCS` 1.7 ms and the fused sample graph 12 ms, for each create, also when
  the same shader was made just before.
- Each program that stays takes about 0.4 MB (20 and 100 nodes) and makes each later `Tick` slower: 31 programs of 100 nodes take 0.05 to 0.07 ms idle.
- One submit costs 0.01 to 0.02 ms of CPU.
- **Speed alone is not a reason in Release.** The premise "a wire rebuild is expensive" was mine and was too strong. The reasons are the programs that pile up, the special cases (equal nodes, shared recipes),
  CPU and GPU nodes in one graph, and Debug.
- Debug numbers of the reusable programs are not usable: the laptop changed its speed during that run.

**What we did (her decision, 2026-12-28):** `GpuBatch` keeps one program for each graph shape, and removes the ones that are no longer used (`HISTORY.md`, CC-GPU-07). She wants the faster backend too, later, as a job
of its own. **My plan for it, when it comes:** a program for each kind, with 16 lanes (that many nodes of the kind in one submit), made when the kind is first used. The one graph for all kinds is only 0.15 ms faster, and must make
the shaders of every kind at the start. **The trap:** `Tick` must not block, and a level needs a free frame slot. So use about 16 slots, and continue a long chain in the next frame.

### The noise kernels did not cook with today's Lodestone (found and fixed 2026-12-28: one module for each rule)

`noise_shaders` fails with `HostTypeLayoutConflict`: `NoiseKernels.slang` has `Fractal<BASIS, RULE>` in a `ParameterBlock`, so the block has another layout for each rule. Lodestone refuses that on purpose (its tests
expect it): a struct that the host fills has one layout for each module. It is our use of the axes and not a fault of Lodestone. Two ways out: a small module for each rule, with `BASIS` as the only axis (this fits "one
`cc` kind for each rule"), or one parameter struct for all rules. `NoiseCellularKernels` and `NoiseSampleGraph` cook. Read `../Lodestone/USAGE.md` (sections 1.4, 1.8 and 1.9) before a new kernel.

### Step 4: where to start

- **Part 1 is built (2026-12-28), not committed:** the canvas, live previews, drag, wire, delete, undo. Read `applications/NoiseLab/README.md`. **Next, part 2:** a menu that adds nodes (`MenuRequest` arrives already), and the Inspector on the selected node. It needs `TypeInfo` and a copy that can be
  written from `cc::ParamsBox`: she said yes to that. Hide the `Grid` of each source there, because the document has one area. **Part 3:** save and load with positions, autosave. `CheckMemory` runs already.
- **She said yes to small windows and captures for this app** (2026-12-28). `lab.ps1` builds, runs and captures. `lab-stress.ps1` compares pictures after random edits. Look at the capture yourself each time.
- **Subgraphs, comments and reroute points: not now.** "A literal can of worms."
- **A rough first version on the screen early**, so that she can react to the look before it is polished. Then small steps, each with a picture.
- **The canvas goes into `modules/EditorUi` (her decision, 2026-12-28).** She lets me change that module as I see fit for this. Node graphs will come again, and this is only the first version, so it must generalize. This replaces every line in this file that
  puts the canvas in a target of its own. The canvas knows no `cc`, no `GraphDocument` and no noise: it reads a flat description of nodes, pins and wires, and it returns edits. An adapter in the app joins it to the document. Same rule as the `Inspector` (`docs/editor-api-spec.md`, E7).
- **Read before UI work:** `D:\docparse-storage\notes\2026-12-26-editorui-design-polish.md` (local on the laptop). Her four decisions: a hairline only below value fields, neutral fills with the tint only on the thumb, sentence case with full words, icons drawn with `ImDrawList`.
  No raw `ImGui::Button` or `Checkbox` in an app. **The UI goes through ColorPipe's composite, as in OceanFft:** PlanetStartEditor drew it straight to the swapchain, and that made it much too bright.
- **What it is made of:** `GraphDocument` (edits, undo, `CheckWire` during a drag), `LiveGraph` with `GpuGraphBinder`, `noise_kinds` (cook `NOISE_NODE_SHADER_MODULES` into the bundle), and `EditorUi`'s `Inspector` for the parameters.
  `NoiseKindsTest` has a small complete example of all of it except the UI.
- **What it needs that does not exist:** the canvas (in `modules/EditorUi`), a preview (a color map pass from `R32Float` to a format that ImGui shows), and save and load of a document with positions.
- **An image that the viewer still reads (solved by reading, not tested):** the app registers the timeline of its own graph with `RegisterConsumerTimeline`, and gives its pending value to `ResourceContext::Tick`. `GpuBatch` destroys with `DestroyResource(image)`, which
  waits for every registered timeline. No change in `cc`.
- **ImGui on Loom has 64 texture slots** (`Texture2D[64]`), fonts included. So the previews of all nodes go into one atlas image, and not into a texture for each node.
  **`imgui_loom::Renderer` can only show textures that ImGui made** (fonts). Every slot is made in `createTexture`. It needs a small addition: a slot for an image of the app.
- **The Inspector needs more from `cc::ParamsBox`:** the `TypeInfo` of the parameters, and a copy that can be written. `ParamsBox` has only `Data()` (const) and a type name. A small addition, for step 2 of the app.
- **My proposal for her:** one size and area for the whole document, as a setting that `ExtractRuntimePart` writes into each source node.
- **Not run in step 3:** the WGSL cook (`assets/scripts/cook_noise_wgsl.ps1`), MSVC and Release.

### Open, ask her when the step comes

- **One area for the whole graph.** Each source node has its own size, origin and extent now, and two inputs of one node must have the same size. An editor wants one area for the document. It belongs in the editing domain: a
  setting of the document that `ExtractRuntimePart` writes into each source node. Decide with her in step 4.
- **She gave the noise kernels to the agent** (2026-12-28): she has written them half a dozen times, and shipped simplex gradient noise in Halo Infinite, to push particles around in a random vector field.
- **The look of the canvas.** I write it, on `EditorUi` and its theme: previews inside nodes, zoom, tests with no window. Read `docs/editor-ui-direction.md` first (her words on what must not hurt to
  look at), and show her a picture early. It goes in `modules/EditorUi`, with her yes (see "Step 4").
- **The names** of the app and of the document module. `NoiseLab`, `GraphDocument` and `graphdoc` are only my working names.
- **What `modules/GraphDocument` does not do yet** (its README, "Not Yet"): save and load with positions, `cc.Source` nodes, and roots only for the nodes that are visible. Step 4 needs the first one.

### Rules that apply

- Ask before a windowed app or a long GPU run: she uses the same GPU. Headless and short is fine.
- `third_party/imgui` changes only with her yes.
- The authored graph is never the runtime graph: the document is authored data, and `cc` gets a copy through `Ingest`.

---

## 12. The path to the `complexplanet` demo (her request, 2026-12-28; a plan, nothing is built)

**Goal.** libnoise's `complexplanet` as a NoiseLab graph: a whole planet, and any place on it at high resolution.

**Why (her words, 2026-12-28).** "I really love complexplanet as an ancient demo of the oldschool procedural noise approach." Ebert et al., *Texturing and Modeling: A Procedural Approach*, "has been on my desk forever". PlanetGen shows
planets from simulation (tectonics, erosion, ecosystems). This demo is "a contrasting approach, to show it's strength and weaknesses (for one, it's far faster, and can scale far better as you noted)".

**Decided by her:** the structure of `complexplanet` with our better noise, and not its exact look. So libnoise's output is a reference for the character of each group, not a target to match.

**Her own planet from `complexplanet`:** `docs/reference/complexplanet-by-the-author.jpg` (2000 x 1000, equirectangular). It is the reference for the character of the continents: ribbons of land around flooded basins, island
chains, wide shelves, small bright highlands. "i think this is so fun, and so cool".

**The contrast is part of the demo.** Compare both planets on the same terms: time to a first globe, time per tile, bytes stored, finest detail, hypsometry (elevation histogram), and drainage. The expected weakness of noise is
drainage: a point evaluated alone does not know what is upstream, so rivers do not connect. Show that plainly. PlanetGen's side is read-only for this role; ask her before using its output.

**Do we need batches or streaming? My answer: tiles made on demand, and no giant image.** Earth at 10 m a texel is about 5e12 texels, 20 TB as R32F. At 1 m it is 100 times that. A noise planet has no
data to stream: each tile can be computed again from the graph and its address. So: evaluate only the visible tiles, at the level that the view needs, with a budget and a cache. The disk store is for tiles that are
slow or baked. Batches are needed only inside a frame (many small tiles in one dispatch), and for an offline export.

**What is there:** nearly all node kinds (section 11), deduplication (this is libnoise's `Cache`), memory budgets, the disk store, HEALPix patches and float-safe offsets (`PlanetGeo`, `ddHealpix`), `cc`'s states and cancel.
**What is missing:** turbulence and warp (12 uses), a sphere domain (all sources sample the plane z = 0), subgraphs or another way to handle about 100 nodes, save and load, and a request for a tile.

**The order**
1. NoiseLab step 3: save, load, autosave. A graph of 100 nodes must not be lost.
2. **A domain in place of `GridArea`:** plane, or a patch of the sphere (HEALPix face, level, x, y), evaluated in 3D. The graph's settings already write the area into each source, so nodes do not change. Test: the edges of two
   neighbour patches are equal, and a child patch equals its parent at shared points.
3. **Warp by position, not by image.** At tile edges a sampled image needs a border of unknown width, and nested turbulence makes it grow. If the source gets moved positions (a position field as an input), a tile needs no
   neighbour. This changes section 11, step 5: try this first.
4. Port `complexplanet` as a file, group by group (continents, terrain types, mountains, hills, plains, badlands, rivers), with our bases and rules. Compare each group with libnoise's by eye and by its elevation histogram.
5. The globe: patches of one level in a view, then a quadtree with a budget (the visible set, the parent shown until the child is ready, cancel of tiles that left the view).
6. Fused shaders (mode B) for tiles: 100 passes and 100 images for each tile are too many. The editor keeps one pass for each node; a finished graph is cooked to one kernel.

**Risks to measure first:** float precision (32-bit positions on a unit sphere end near 0.5 m on Earth, so deep octaves need the integer cell and the fraction apart); the cost of about 100 nodes a tile; the cook time of a fused graph.

**Questions for her:** Is the demo a globe to fly around, or a map with a zoom? Which finest texel size?
