# foundation/async

Single-threaded cooperative coroutine scheduler, per-scheduler mimalloc frame heap, monotonic timelines, and lock-free worker offload. For benchmarks, past behavior changes, and the deferred `Shared<T>` design, see [HISTORY.md](HISTORY.md).

## FrameHeap

Each `Scheduler` owns a `FrameHeap`, which wraps one mimalloc heap (`mi_heap_new`) and frame counters.

### Allocation path

- `BasePromise::operator new` calls `FrameHeap::AllocateFrame`, which reads the thread-local current-heap pointer.
- When the pointer is set, allocation uses the owner thread's cached `mi_theap_t` (avoiding mimalloc's TLS lookup). When null, it falls back to `mi_malloc`.
- Each frame reserves a 16-byte header immediately before the frame storing the owning `FrameHeap*` (null for fallback) and the offset from the raw allocation block. `operator delete` reads the header to update counters and calls `mi_free_size`.
- Frames are 32-byte aligned on desktop so coroutines can store `math::FloatVector8`. Because allocators guarantee 16 bytes, each block adds 32 extra bytes (header plus 16 bytes of padding). Web builds align to 16 bytes.
- The inline header avoids a lock-protected lookup table (`mi_heap_of` returns `mi_heap_t*`, not `FrameHeap*`).
- Global `::operator new` and `::operator delete` use mimalloc (`foundation/src/miMallocOverride.cpp`). C `malloc`/`free` remain the CRT's.

### Routing and nesting

- The `Scheduler` constructor binds its heap to the constructing thread (the owner thread) so that the first root frame allocates inside it before `Spawn`. The destructor restores the previous heap pointer.
- Multiple schedulers on one thread nest in LIFO order. Destroying them out of order asserts.
- `Tick` temporarily binds its own heap for the duration of the call and restores the previous heap on exit. Ticking an older scheduler while a newer one lives on the same thread routes child allocations into the older heap.

### Counters

- `FrameHeap::Snapshot()` and `Scheduler::FrameStatistics()` report live frames, live bytes, peak live bytes, and total frames for one heap. `foundation::FrameStatistics()` reports process-wide totals.
- Counters use relaxed atomics because another thread may free a frame.
- Counters are compiled only when `FOUNDATION_ASYNC_FRAME_STATISTICS == 1` (Debug, RelWithDebInfo, Profile). Release and MinSizeRel set it to `0`, removing all atomics from the allocation path and returning zeroed snapshots.

### Lifetime constraints

- No frame may outlive its `FrameHeap`. The destructor calls `mi_heap_delete`, so memory remains valid, but a later free would update destroyed counters. Debug builds print a warning to `stderr` if live frames remain.
- Coroutine frames must not be over-aligned (no `align_val_t` overload; enforced by `static_assert`).

## Timeline Failure

`Timeline` supports a terminal failed state for signalers that cannot recover (for example, a lost GPU device).

- Only the signaler calls `Fail()`, matching `Signal()`. `Failed()` reads the flag with acquire semantics.
- The failure flag occupies the top bit of the value's atomic word (leaving 63 value bits), so one `notify_all` wakes any blocked `Wait`.
- Parked frames resume on the first `Tick` that observes either the target value or failure. Both `co_await timeline.Until(n)` and `Wait` return `[[nodiscard]] TimelineWait::Reached` or `TimelineWait::Failed`.
- `Fail()` does not alter `Reached(n)` for targets already reached before failure.
- `rhi::GpuTimeline::Poll` calls `Fail()` once if `vkGetSemaphoreCounterValue` fails, logs one line, and ignores subsequent polls.

## Post, Yield, and Tick Order

`Scheduler::Post(handle)` queues a suspended frame onto the ready list. `co_await foundation::Yield()` (`Yield.hpp`) suspends the frame until the next `Tick`.

Each `Tick` executes in this order:

1. Poll registered sources.
2. Resume parked frames whose target value is reached or whose timeline failed.
3. Start roots spawned outside a `Tick`.
4. Drain the ready list: frames that yielded in the previous `Tick` run first (FIFO), followed by posted frames (FIFO). Because resumed frames may post again, this step repeats until the list is empty.
5. Destroy finished roots.

Rules:

- A root spawned during a `Tick` is appended to the ready list and starts after the running frame suspends or finishes. `Tick` asserts non-reentrancy.
- `Post` is owner-thread only and never resumes inline. Calling `Post` outside a `Tick` runs the frame in the next `Tick`.
- A frame that re-posts itself every resume will hang the current `Tick`; use `Yield()` to return control until the next `Tick`.
- `Yield()` binds its scheduler via `BindOwner`, like `Timeline::Until`. Awaiting it outside a scheduler-owned coroutine asserts.
- A frame that calls `Yield()` always resumes in a later `Tick`.
- `Post(handle, waiter)` behaves identically to `Post(handle)` but lets `DumpState` print a full backtrace for the frame. `DumpState` lists ready and yielded counts as `ready: N ticks` and `yielded: N ticks`.

## WorkerThreads

`WorkerThreads` offloads blocking work off the owner thread so coroutines stay responsive (unavailable on web builds):

```cpp
WorkerThreads workers{ scheduler, 2 };

const auto bend = [&plate]
{
    return SolveBending(plate);
};

const Bending bending = co_await workers.Run(bend);
```

- `Run` copies the callable into its coroutine frame and returns the result (move-only types supported). Captured references must remain valid until `Run` returns.
- The callable must not touch `Scheduler` or create/await coroutines.
- Jobs start in submission order but may finish in any order with multiple worker threads. Do not let completion timing affect deterministic simulation state.
- Completed jobs are noticed during `Poll` at the start of a `Tick` and resumed in that `Tick`.
- Started jobs cannot be cancelled externally; long-running jobs should poll their own stop flag (such as `Context::StopRequested` in ContentCompiler).

### Lock-free handoff

1. The owner thread writes a job pointer into a queue slot; one worker exchanges it out and takes ownership.
2. The worker writes the result and stores `Finished` as its final touch. `Poll` on the owner thread observes `Finished` and signals the job's timeline.

Workers deliberately do not signal the timeline directly: the timeline lives inside the coroutine frame, and the owner thread could resume and destroy the frame between the atomic store and `notify_all`.

The queue holds 256 slots. Idle workers sleep on their slot. When full, `Run` yields and retries on the next `Tick` so the owner thread never blocks.

### Teardown

Tick until every coroutine awaiting `Run` finishes, then destroy `WorkerThreads` before `Scheduler`. The destructor asserts that no work remains.

## Destroying a Task

Cancellation is cooperative: stop starting new work and let active frames finish. A `Task` must never destroy a frame that its `Scheduler` will later resume.

- In Debug builds, `Task`'s destructor and move assignment assert `!scheduler.HoldsFrame(frame)` via `detail::SchedulerHoldsFrame` (defined in `Scheduler.cpp` so `Task.hpp` only forward-declares `Scheduler`).
- `HoldsFrame` scans `parked`, `ready`, and `yielded`. It skips the currently draining batches (`draining`, `resuming`, `yieldedPreviously`) to avoid false positives on frames that already ran and were freed.
- The `Scheduler` destructor clears its queues before destroying live roots, so shutdown with active work does not assert.
- `HoldsFrameTest` (`test_post_and_yield.cpp`) verifies queue membership and release after resume.
