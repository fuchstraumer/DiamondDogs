# Content compiler: runs that take minutes (the plan, 2026-12-26)

Written by the content compiler agent (Opus). **State 2026-12-26: the author agreed to every fork in this file, the Loom ones included.** Steps 1 to 4 of the
build order are built. Inputs: the PlanetGen
agent's answers of 2026-12-26, `planetgen-clocks-plan.md`, `planetgen-shared-history.md`, and the code. "Checked" means that I read it
in the code.

**Decided by her:** the first long run is a child process; the key has the hash of the exe and its shader bundle; results of an older
program stay until a size limit, and a named one is never deleted. **Her aim for the end state: coroutines, wherever they fit** ("i will
always take a chance to use coroutines more").

## The problem

`cc` was made for small nodes that finish inside one Tick. A tectonics run at order 8 takes about 11 minutes. PlanetGen's
stages own a device, large Loom graphs and loops that wait for the GPU. Today `cc` can hold none of that.

## The shape

- **`cc` decides which results exist** and when one must be made again. **Loom decides how** one result is computed.
- **One segment is one recipe.** Checkpoint in, `until`, options, edits; checkpoint out. The passes of a step share state and
  order, so nothing smaller than a segment is a node.
- **A checkpoint is not a frame.** It is saved before the work that is due at its moment. A frame needs that work first: the drive,
  one velocity solve, sea level, basins and bending. So the "world" that climate and erosion read is a recipe of its own: resume the
  checkpoint and take the first frame.
- **A change of order is a recipe.** The split is a pure CPU function today: checkpoint in, checkpoint out.
- **One erosion region is one recipe.** Tiles swap edges in each step, which is a cycle. A later region reads the recorded edge of an
  earlier one. Where a lake reaches back upstream over the border, both regions belong in one recipe.

```
start options --> [segment 0-50] --> [segment 50-100] --> ... --> [split to order 9] --> [segment 430-445]
                        |                   |                                                   |
                     [world]             [world]                                             [world] --> climate, patches
```

- **Rock history** needs several moments. Pass it along the chain (history in, history plus one moment out). Then no recipe needs a
  variable count of inputs. Today the patch cut reads every second saved frame, so the save interval is in the key of the CUT, not
  of the tectonics.

## The key of a segment

| Part | Why |
|---|---|
| The key of the checkpoint before it | the history |
| Every option that is not on a tested "only watches" list | the hash in the checkpoint covers the start only (checked: `HashOfStart`). Wear, Argand, gravity and more change bits later and are not in it |
| `until`, edits, the span | the step length comes from the strongest drive of the whole span, until the adaptive step exists |
| The hash of the exe and of its shader bundle | fork 2, decided |

"Only watches" today, by the PlanetGen agent's list: output folder, save and checkpoint interval, validation, `dump-*`, `loom-*`.
`gal-assemble` is not neutral. An option that nobody listed is in the key: a needless run is better than a wrong planet.

**Never share a key between two cards.** The same program and card give the same bits (proven at order 8). Another card may not, and
a small difference grows into a sister planet. Move the result by the hash of its contents, and store the card and driver with it.

## "Keep this planet, new physics from here on"

A change of the program changes the key of every segment. Without care, one edit makes every kept planet again, as another planet.

The answer needs no new mechanism. A kept checkpoint enters the graph as `cc.Source`, by the hash of its contents. The recipes below it
then depend on what the checkpoint IS, and not on which program made it. The old history stays, and only the segments after it run
with the new program. This is the author's own practice today (`tools/move_planets.py`), written as a graph.

## What `cc` lacks, in build order

1. **A worker lane. BUILT 2026-12-26:** `foundation::WorkerThreads`, `Executor::UseWorkers`, `Context::Workers`. No lock. A long run
   takes one thread for all of its time, so the app needs one more thread than long runs at once.
2. **Stop and progress. BUILT 2026-12-26.** The module README, "Stop and progress", has the rules.
3. **A store on disk. BUILT 2026-12-26.** The module README, "The store on disk", has the rules. The plan for it was: A result becomes a file named by its recipe key, and an artifact maps it (`Artifact::ReadBytes` can do that since
   2026-12-26). It has the name `.part` until it is whole. A checkpoint is 450 MB at order 8 and 1.8 GB at order 9.
4. **A memory budget for running kinds. BUILT 2026-12-27.** The module README, "GPU Memory Budget", has the rules. The plan for it was: A large kind states its GPU memory. A `Ready` row waits until it fits. Count memory and not runs:
   order 8 (about 3 GB) beside order 9 (about 8 GB) worked on a 16 GB card, and two order 9 runs do not fit.
5. **The first long kind** (fork 1). The plan is `docs/content-compiler-tectonics-plan.md`, and it is newer than the text here: a change of order needs no recipe of its own. The RAM and disk limits that it needs are built (2026-12-27).

1 to 4 need nothing from PlanetGen and can be tested with small kinds on the CPU.

### Stop and progress: the design (step 2, built)

One thing was built differently: the request is not a flag but three states, and a new want takes it back only while the run has not seen it. A flag that is
cleared after the run saw it could make the run store half a result.

- **A kind asks for it** with a static member, as with `StoreUsage`. A kind that states nothing always finishes, as today.
- **`Context::StopRequested()`** reads an atomic in the run's frame. Work on a worker thread may call it, and the run looks at it between steps. The executor sets it when
  `Wanted` of a `Running` row reaches 0 (`drainUnwants`).
- **`KindStatus::Stopped`** is a new result. The row goes back to `Idle`, releases its inputs, and nothing is memoized. Outputs that the run set are dropped, and GPU ones
  go back to their owner, as for a failure. `Stopped` with no request is a `KindFailed`: a kind must not invent it.
- **The hard case: the row is wanted again before the stopped run ends.** `addWant` sees `Running` and does nothing today, and new dependents join the list. If the
  run then returns `Stopped`, those dependents would wait forever. So `complete` must look at `Wanted`: 0 gives `Idle`; more than 0 starts the row again, and
  its dependents stay on the list. Clearing the flag in `addWant` is only a hint, because the run may have seen it already. The inputs stay pinned until then.
- **Progress** is one atomic value from 0 to 1 in the run's frame, which the kind sets from any thread. `Root::View` shows the target's own value. What to show for a target that
  still waits for its inputs is open: the state and the count of rows that are not done is enough for a first version.
- **Tests, each with a planted fault:** a stopped run leaves `Idle` and runs again later; the hard case above, with a dependent; a run that ignores the flag finishes and is
  cached; `Stopped` with no request fails; outputs of a stopped run are released; teardown stops a long run, so `Shutdown` takes one step and not eleven minutes.

## Running a long stage beside the editor, in one process

**Corrected 2026-12-26 after a question of the author.** The first version blamed Loom. Loom is not in the way.

- **`Graph::Tick` never blocks** (checked). It returns a status: `NoFrameSlot` and `NothingToRun` mean "come back later".
- **PlanetGen's loop around it blocks.** `TickGroup` calls `WaitForFrameSlot` or `yield` until the status is `Submitted`, and
  readbacks wait. Two copies: `SphereGpu.cpp` and `GpuBicgStabRunner.cpp`.
- **A graph can live on any thread, one thread at a time.** The rule that remains is Vulkan's: two threads may not submit to one queue
  at the same moment (`Queue.hpp`). Loom's main work, and the swapchain's present, use the general queue.

So there are two ways. They can be combined.

### Way 1. One thread, coroutines (the plan for the end state)

Needs nothing from Loom. The editor's graph and the stage's graph tick in turn on one thread, so the queue is never shared.

1. **The two `TickGroup` functions become one `foundation::Task<TickGroupResult>`.** `NoFrameSlot` and `NothingToRun` do
   `co_await foundation::Yield()` in place of a wait. `Submitted` returns. The deadline stays.
2. **Readbacks wait the same way:** poll the future, yield while it is pending.
3. **The callers follow, from the inside out:** the solver's callbacks, `RunGpuBicgStab`, one step, one segment. Each keeps its loop, and the
   compiler makes the state machine. A callback that returns `bool` becomes one that returns a `Task`.
4. **The command line program ticks a scheduler until the run is done.** Test: the same bits as before, at orders 5 and 8. This step is safe
   to do alone, before `cc` runs anything in the process.
5. **CPU work of a slow update goes to a worker thread** (`foundation::WorkerThreads`): sea level, basins and bending, about 0.12 s for each
   update at order 8 (derived: 62 to 91 s for 232 more updates). It submits nothing, so it has no queue problem. Its result enters at a
   fixed time, never "when it is ready".
6. **The budget.** A yield ends at the next scheduler Tick. A step has 20 to 25 submits. With one Tick per frame at 60 Hz a step can take
   0.4 s, against 0.1 s today. So the editor ticks the scheduler until a time budget is spent. To be measured.

### Way 2. The stage on its own thread and the compute queue (her idea, 2026-12-26)

The stage ticks freely on a thread of its own, and all its passes are `AsyncCompute`. The editor shows the last finished copy until a newer one is
complete. Neither waits for the other. It is the same shape as "observers get a copy" in `planetgen-clocks-plan.md`.

1. The stage's graph copies what the editor shows into a free one of three snapshot slots, as its last pass.
2. It publishes the slot with its `LastSubmit()`: a timeline and a value.
3. The editor looks at the counter each frame. When the value is reached, it supplies that slot to its own graph. Until then it draws the old one.
4. The stage may use a slot again when the editor's last submit that read it has passed.

**No queue ownership transfer is needed.** RhiResources makes every resource with concurrent sharing (its README). A snapshot image stays in
one layout (`General`), as the field images of `GpuBatch` do. The semaphore wait does the rest.

**What Loom lacked for it. BUILT and merged on 2026-12-26**; the RenderGraph README, "Threads" and "Sharing a resource between graphs", is the truth now. The two
tables stay for the reasons.

| # | Request | Why (checked) |
|---|---|---|
| CC-R6 | A graph whose passes all run on the compute queue submits nothing to the general queue. | `SubmitSegments` always ends with a join batch on `graph.Queue`. It has no commands and only signals the graph's timeline. The swapchain presents on that queue from the editor's thread, and Vulkan forbids two threads on one queue at one moment. The signal could go on the last compute batch. A graph with a graphics pass or a frame target stays as it is. |
| CC-R7 | `Supply(ResourceKey<Buffer>, future, supplier_wait)`, like the image form. | The image form takes a `GpuWait` from outside. The buffer form does not, and PlanetGen's fields are buffers. |
| CC-R8 | The README says which calls may come from which thread: `Realize`, `Tick` and the destructor of two graphs on two threads, with one `ResourceContext`. | The RhiResources side is settled (the author, 2026-12-26, and checked): every call is a message on the lock-free queue, and a `Tick` changes only the timelines that it names. So each thread can report its own. Only Loom's own rule is not written down. |

**The Loom agent's plan, as the author agreed to it on 2026-12-26.** It is built. `cc` does not use it yet.

| # | Plan | Forks, decided |
|---|---|---|
| CC-R6 | `RealizeInputs::SoleQueue`: the whole graph runs on that one queue through the one-queue path. Better than my idea: the join is only one of the ways to the general queue (the first segment, LoomFrame, clears, and the fallback are others). | A new field; Realize refuses draws, frame targets and the general queue; the mark on a pass is ignored. |
| CC-R7 | One overload. The wait stays also when the CPU has seen the value, because it makes the writes visible to the reading queue. | Drop the wait once each queue has waited and that submit has finished. Without it, a reader waits on a dead semaphore when the simulation's graph goes first. It changes the image form too, so VideoEncode and ImGui need their tests. |
| CC-R8 | Each graph has its own pipeline thread and state. To fix first: four function pointers in `ShaderProgram.cpp` are filled without synchronization (relaxed atomics). To write down: `vkDeviceWaitIdle` needs all queues quiet. | A failed timeline registration: report it to the sink, and raise the limit of 4. Refusing at Realize would break an app with five graphs. |

Rules for us from it: the simulation reports `LastSubmit().Value`, never `PendingValue()`; it needs the reverse wait before it writes a snapshot slot that
the editor has read; `SphereGpu.cpp` submits to the general queue itself, and `SoleQueue` cannot catch that.

All ways share one GPU with the editor. None of them stops a long dispatch from delaying a frame.

## Forks (all decided 2026-12-26: a, a, a)

**1. Where does the first long kind run?**
- **a. As a child process (pick).** `PlanetContinuumSphere` already takes `--resume`, `--stop-my` and `--checkpoint-every-my`, and
  `PlanetStartEditor` already starts it that way. Its own device and memory, a crash that cannot take the editor down, a stop that always
  works, and no change to PlanetGen or Loom. It proves the keys, the segments, the store and the stop. Cost: files between stages,
  and it is not the end state ("one world, one app").
- b. In the process, as a library, with coroutines (section above). It is where we want to end, and nothing in Loom stops it. It needs the loop
  cut into Begin, Advance and Finish (about 50 locals become a struct, by the agent's count), its waits turned into `co_await`, and the
  device passed in. The reason to wait is only that this code changes daily now.
- The kind keeps its slots and outputs when a becomes b, so the graphs stay the same.

**2. What identifies the program in the key?**
- **a. The hash of the exe and its shader bundle (pick, and the PlanetGen agent's).** Nobody can forget it. Every rebuild misses, also one
  that changed no physics, but kept checkpoints do not care (section above). Check first that two builds of the same source give
  the same exe; a linker can write a time stamp into it.
- b. A physics number raised by hand, with the shader hash. Few misses. A forgotten raise gives a wrong planet in silence, and the climate
  kinds already show that it happens. A small known planet can catch some of it, but not a change that only order 8 can see.
- Start with a, and go to b when the misses hurt.

**3. What happens to results of an older program?**
- **a. Keep them until a size limit, and never delete one that has a name (pick, and the PlanetGen agent's).** `cc` never overwrites: an old
  result has its own key. What is missing is a list of names, and a mark in the viewer that says "made by an older program".
- b. Delete at once what no graph wants. Small disk, and the planets that she likes are gone.

## Not in this plan

Erosion regions and the record of an edge (a design of the PlanetGen agent, not built). Noise and small GPU nodes, which stay on
`GpuBatch`. State that stays on the GPU between segments: an optimization that must give the bits of the file path.
