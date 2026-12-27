# foundation/async — History & Design Log

Topic-indexed record of benchmarks, behavior changes, and unbuilt designs for `foundation/async`. For current behavior, see [README.md](README.md).

## Quick Index

| ID | Subsystem | Outcome | Summary | Symbols / Flags |
|---|---|---|---|---|
| `ASYNC-FRAMEHEAP-01` | FrameHeap | Measured | Atomic frame counters added ~8 ns/frame in Release (27 ns vs. 19 ns); compiled out in Release/MinSizeRel | `FOUNDATION_ASYNC_FRAME_STATISTICS`, `FrameHeap` |
| `ASYNC-TICK-01` | Scheduler | Fixed | Roots spawned during `Tick` now run in the same `Tick` instead of waiting for the next (300-link chain was 5 s at 60 Hz) | `Scheduler::Spawn`, `Scheduler::Tick` |
| `ASYNC-SHARED-01` | Shared | Deferred | Single-owner, multi-awaiter `Shared<T>` design (not built; ContentCompiler used rows and counters instead) | `Shared<T>`, `Task<T>`, `DumpState` |

---

## FrameHeap

### [ASYNC-FRAMEHEAP-01] Atomic Frame-Counter Overhead (`Measured` · 2026-11)
- **Symbols / Files:** `FrameHeap`, `FOUNDATION_ASYNC_FRAME_STATISTICS`, `foundation/CMakeLists.txt`
- **Evidence:** Each frame allocation updated two sets of relaxed atomic counters (process-wide and per-heap). Across three Release runs of one million small tasks each, this added about 8 ns per frame (27 ns with heap counters vs. 19 ns without). With the heap counters removed, both paths measured identically.
- **Decision:** Release and MinSizeRel builds compile counters out via `FOUNDATION_ASYNC_FRAME_STATISTICS=0`. `RelWithDebInfo` defines `NDEBUG` but keeps `FOUNDATION_ASYNC_FRAME_STATISTICS=1`.

---

## Scheduler

### [ASYNC-TICK-01] Same-Tick Start for Roots Spawned Inside `Tick` (`Fixed` · 2026-11-07)
- **Symbols / Files:** `Scheduler::Spawn`, `Scheduler::Tick`
- **Problem:** Previously, a root spawned from a running frame waited until the next `Tick` to start. A chain where each root spawned the next took one `Tick` per link (300 links took 5 s at 60 Hz).
- **Fix:** `Spawn` called during a `Tick` appends the root to the ready list (like `Post`), so it starts after the running frame suspends or finishes. Roots spawned outside a `Tick` still start in step 3 of the next `Tick`. `Tick` asserts that it is not reentrant.

---

## Shared

### [ASYNC-SHARED-01] `Shared<T>`: One Result, Many Awaiters (`Deferred` · 2026-11-06)
- **Symbols / Files:** `Shared<T>`, `Task<T>`, `DumpState`
- **Decision:** Designed on 2026-11-06 but never built; no consumer exists. On 2026-11-07, the ContentCompiler executor chose rows and counters instead: a node read by many nodes stores its result once and passes it to each reader on start. This design is preserved for a future consumer that needs multiple awaiters on one coroutine.
- **Design constraints:** `Task<T>` supports one awaiter; `Shared<T>` wraps a `Task<T>` for owner-thread-only multi-awaiter use (plain fields, no atomics, no locks):
  - **Lazy:** The first awaiter starts it. An unawaited `Shared` never runs.
  - **Run to completion:** Cancellation is cooperative; nothing cancels a started `Shared` externally.
  - **Borrowed ownership:** One owner holds the `Shared` (e.g., an in-flight table). There is no reference count.
  - **Return type:** `co_await shared` returns `const T&`. `T` must be non-void.
  - **Zero waiter allocation:** The awaiter object lives inside the awaiting coroutine frame and serves as its intrusive waiter-list node.
  - **Fast path:** Awaiting a finished `Shared` sets `await_ready` to true and returns the result immediately.
- **Ordering rules and traps:**
  1. **Reference lifetime:** The returned `const T&` is valid only until the awaiter's next suspension. The owner may destroy the `Shared` at any safe point after that (`const T& r = co_await shared; co_await Yield(); Use(r);` is a use-after-free). Copy the value to keep it across a suspension.
  2. **No self-destruction:** Code running inside the `Shared` must never destroy the `Shared`, because the active frame belongs to it.
  3. **Safe destruction point:** The owner may destroy a `Shared` only when `Started() == false`, or when `Done()` and `PendingWaiters() == 0`. A woken waiter remains pending until its `await_resume` runs; sitting on the ready list after `Done()` is not safe. The destructor asserts this condition.
  4. **Wake order:** Detach the waiter list, post every waiter except the first, then symmetrically transfer to the first. The first waiter may finish immediately and destroy its frame (containing a list node), so waking code must not touch the list after transfer. Remaining waiters run later in the same `Tick`, in arrival order.
  5. **No destroying suspended waiters:** A suspended waiter's frame holds an intrusive list node; waking it would write through a dangling pointer. Cooperative cancellation prevents this during normal execution; only teardown can violate it (rule 6).
  6. **Teardown order:** Drain before destroying. Neither destruction order is safe while work is in flight: destroying the `Shared` owner first frees a parked frame (`Tick` resumes freed memory), while destroying the `Scheduler` first causes frames to outlive their `FrameHeap` and leaves awaiting roots on waiter lists. Stop new work, tick until every `Shared` reaches a safe point, then destroy the owner before the `Scheduler`. Timeline failure prevents lost devices from hanging the drain.
  7. **Single scheduler:** All awaiters must share one scheduler; awaiting from another scheduler asserts.
  8. **Backtraces:** Wrapped task frames record only the first awaiter as `Awaiting`. `DumpState` displays other waiters separately. Clearing a frame on completion prevents dangling `Awaiting` pointers.
