# Tools agent: handbook

Written 2026-11-06 by Opus, the agent that builds the agent tool surface. This file stores what the other documents do
not: the state, her open questions, the edge cases, the test gaps and the log. Keep it current: add a fact when you
learn it, and delete a fact when it stops being true.

| The topic | Lives in |
|---|---|
| The plan, the step order, the design decisions, facts about other systems | `docs/agent-tools-plan.md` |
| How the registry and the transport work, and the protocol | `modules/AgentTools/README.md` |
| How sockets work, and the `Send` trap | `foundation/include/net/README.md` |
| Field paths and `SetValue` | `foundation/include/reflect/README.md` |

Do not copy those documents here. `docs/audit.md` gets one pointer line per session, not details.

## 1. Read at the start of every session (and after a compaction)

1. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
2. This file.
3. `docs/agent-tools-plan.md`, and the module README if the work touches it.
4. `git status`. She stages during a run. Never touch the index.

## 2. State (2026-11-06)

| Step | State |
|---|---|
| 7a Registry | Built, and changed after her review. She has not said that the review is finished. |
| 7b Transport | Built and tested. Staged by her, not committed. |
| Socket in foundation | Built and tested at her request. Staged by her, not committed. |
| Wake signal (`SocketWaker`) | Built and tested 2026-11-07 at her request. Not staged when written. |
| 7c Python sidecar | Built overnight 2026-11-07 at her request: `scripts/agent_sidecar`. Moved to the official MCP SDK (`mcp` 2.3.0) the same day, at her request. |
| 7d Capture, pause, debug views | Built overnight 2026-11-07: `capture.screen`, `capture.region`, `capture.pixel`, `frame.pause`, `debug.view`, `app.quit`, `--window=WxH`, `--borderless`. `FrameCapture` gained regions, a linear downsample, tracked results and `Collect`. Live shaders not started. |
| Repeatable time (A/B) | Built 2026-11-07 at her request: `frame.time`, `frame.step`, `frame.repeatable`, and the sidecar's `hold_time`, `step_time`, `capture_diff`. Not staged when written. |
| Debug views and G-buffer capture | `docs/debug-view-capture-proposal.md`. Stage 1 (`debug.view`) built. Stage 2 (`capture.target`, 12 raw targets, the sidecar's `capture_target`) built 2026-11-07 at her request. Stages 3 to 5 need her answers. |
| Auto exposure applied | Built 2026-11-07 at her request: `OceanAutoExposureCS` writes the composite's EV (ColorPipe `ExposureSource::Consumer`), and `ocean.exposure` is a tool object. Not staged when written. |
| GPU timings | Built 2026-11-07 at her request ("an auspicious gap"): `frame.timings` and the sidecar's `gpu_timings`. Reads the blocks the timings panel already collects; only frames from the request on count. Not staged when written. |
| 6 Clang checker and generator | Not started. The fork in section 3 is open. |

Last full result, on MSVC and clang-cl, Debug and Release, all exit 0:

- `foundation_tests` 233 Debug, 226 Release.
- `agent_tools_tests` 65, `sea_state_tests` 17, `content_compiler_tests` 48, `loom_tests` 68.
- `OceanFft --tool-port=0` with `tools-client.py`: every check passes, zero validation lines.
- `OceanFftTest` and `OceanFftBenchmark` built, and not run in the last round. `OceanFftTest` last ran before the
  transport (MSVC Debug, exit 0, zero validation lines).

## 3. Her open questions and decisions

Nobody has decided these. Do not decide them for her.

1. **`mwsrQueue::try_push`:** add a form that keeps the item when the queue is full? That removes the raw pointers in
   `ToolServer`. It is her code, so it stays until she answers. My recommendation is yes, as a new overload, because the
   current form loses an item in silence.
2. **Generator fork (step 6):** generate the `.reflect.hpp` files from field comments with tags, or keep a checker only?
3. **Module name:** `AgentTools` and namespace `agent` are placeholders. She has not chosen. She likes names with a
   metaphor.
4. **Async sockets:** she thinks the async task type can make socket I/O easy "once I finish that all up". She said
   that it is not needed now. When she returns to it, tell her that `Poll` reports readiness and IOCP reports completion,
   so an IOCP path is a second backend.
5. **`.github/copilot-instructions.md:228`:** this line still says "error enum", and the rule is now `[System]Result`.
   This is her file. I told her, and she has not changed it.
6. ~~`CLAUDE.md` tables~~ Done 2026-11-09 at her request ("cleaning up and updating Claude.md"): the live modules, the
   build targets, the test table (seven rows and `check_engine.py`), the code table (nine rows), the sidecar's Python.
7. **Crash in a test:** `RefusesAPortOutOfRange` calls `.error()` with no check, so a bug there crashes the test instead
   of failing it. I offered the one-line fix. She did not answer.

Questions from the overnight run (2026-11-07):

8. ~~MCP SDK or hand-written protocol?~~ Answered 2026-11-07: use the SDK. She installed `mcp` 2.3.0 with pip into the
   user site-packages of `C:\Python315`.
9. **Default window size.** I added `--window` and `--borderless`, and left 1920x1080 as the default, because her husband's
   package runs on a laptop. Should the default change?
10. **Choppiness and other scene values.** `choppiness` (the `GaleFoam` preset sets 1.4) and the foam and shading fields
    are not in the registry. Only `ocean.sea` is. Expose more objects, or keep the surface small?
11. **The debug-view proposal**, stages 3 to 5: tags on bindings or a graph-owned list, a Loom tap node, debug variants.
12. ~~Auto exposure is not applied~~ Answered 2026-11-07: she asked me to hook it up ("make sure it actually sees use").
    It was added unfinished in her commit 25a8851d. Built: section 4, "Auto exposure".
13. **Next capture work.** Stage 2 built 2026-11-07 ("free to move on to stage 2"), which also accepted the hand-written
    target table until Loom taps replace it. 2026-11-09, at her request: the CPU tests (`frame_capture_tests`) and the
    ticket template (sidecar README, "Investigation tickets for small models"). She declined the async path of
    `frame.timings`: async compute waits for Loom ("we simply aren't doing enough work to make it worth it").
14. **The default look changed.** Auto exposure is on by default (her `useAutoExposure{ true }`), so the default view is
    now metered: +1.65 EV at the check camera, 35 code values brighter on average than the old fixed EV 0. Keep it on by
    default, or default to off, or keep on with a compensation? Not decided by me.
15. **Metering is a plain mean** over every texel, sky included, with the per-texel log clamped to [-8, 4]. Her plan
    (`docs/hdr-plan.md`) is weighted metering on the pyramid, and a histogram if the mean fails. That design is hers. Night
    will still lift toward mid-gray (the ocean agent saw this), because nothing limits the EV range yet.

16. ~~Hi-Z is unread~~ Answered 2026-11-07: leave it as is. It is dead code, and it may be a good test case for Loom's
    dead-write validation later. Do not remove the pass, its capture target or its check. Note: Hi-Z does not fix
    depth precision (another agent said that it would); it is an acceleration structure for marches and culling.

Her answers so far, which the plan does not record:

- "Go ahead and build this as planned" accepted these: a 5 ms poll, no token, one client, 32 requests per frame,
  `--tool-port=0` printing the port, newline framing, and the transport inside `AgentTools`.
- Old `*Error` enums that have `Success` stay (`ColorPipeError`, `JsonWriterError` and others). Do not rename them.
- Async I/O is not needed now. Her words: if we choke on a few KB of JSON, "we have other problems".
- The sidecar uses the official MCP SDK (2026-11-07). She dislikes managing Python environments, so the sidecar runs on
  the `C:\Python315` user install, which also has numpy and Pillow. Do not add a venv or a requirements step unless she asks.
- UDP is not needed yet. She said that TCP and UDP will "likely come up eventually". I left UDP out, and she accepted that
  with "Yes, move it".

## 4. Edge cases

The module README lists the main ones. These are not in it.

**Known, and accepted for now:**

- **A key can look like a path.** `{"a.b":1}` flattens to the same path as `{"a":{"b":1}}`, and `{"Eye[0]":1}` works as an
  element. If both forms appear, `DuplicateArgument` catches it. One form alone works as an alias. An empty key `{"":1}`
  becomes an empty path, which I expect `reflect::SetValue` to refuse, and which no test covers.
- **`frame.wait` has no limit on count.** Each call costs almost nothing, so no byte limit stops it. A client can grow
  `Waits` and the server's `Routes` map without bound. The sidecar is ours, so this is not a problem today.
- **Reply overflow has no hard bound.** `ReplyOverflow` depends on the read pause to stay small. Replies that are already
  in flight can still add to it.
- **Requests from a closed client still run,** which includes a `tool.set`. Only the reply is dropped.
- **A failed `SendUnsent` closes the connection with no message.** The socket thread logs nothing, so a failure looks like
  a clean disconnect. Add a log line if this confuses a debugging session.
- **Refused client.** The refusal is sent, and then the socket closes. A client that already sent data gets a reset and
  can lose the refusal text (`WinError 10053`). Seen by accident with the Python client.
- **Scene startup.** `main` starts the server before the scene exists, so that a client can connect during the slow
  startup. Ping works then. Tool requests wait until the first frame.
- **`frame.wait`:** `Pump` runs after `TickWaits` in the same frame, so a wait starts counting on the next frame.
  In the one run that I looked at, `Frames=10` moved the frame number from 1 to 12.

**Measured 2026-11-06 with temporary timing in `ToolServer.cpp`, since removed. 2000 calls each, `--size=128`:**

| Run | `server.ping` median | `frame.info` min / median / p99 / max | Frame wait median | Reply wait median, max |
|---|---|---|---|---|
| MSVC Release, 5 ms poll | 0.023 ms | 4.84 / 5.03 / 5.97 / 6.04 ms | not captured | not captured |
| MSVC Debug, 5 ms poll | 0.169 ms | 4.86 / 5.05 / 5.94 / 14.99 ms | 2.36 ms | 2.41 ms, 5.18 ms |
| MSVC Release, 1 ms poll | 0.023 ms | 1.49 / 4.02 / 5.26 / 5.52 ms | 3.23 ms | 0.85 ms, 1.81 ms |
| MSVC Release, wake (2026-11-07) | 0.024 ms | 3.55 / 4.16 / 4.45 / 4.64 ms | not measured | not measured |
| clang-cl Release, wake | 0.024 ms | 0.11 / 4.16 / 4.42 / 4.58 ms | not measured | not measured |

- **The socket costs about 20 us.** Ping is the proof. The handler costs 2 to 30 us.
- **The 5 ms round trip was the poll timeout.** A request woke the poll. The poll then restarted for 5 ms, and a queued reply
  could not wake it. The frame wait and the reply wait added up to the timeout. `SocketWaker` fixed this on 2026-11-07:
  the round trip is now one frame, as predicted.
- **The floor is one frame.** Only the frame thread can run a handler, and a back-to-back client sends just after a pump, so
  it waits about a whole frame. At 240 Hz that is 4.16 ms. A client that sends at a random time waits half a frame on
  average.
- **4.4 ms was vsync, not a frame cost.** The median pump interval is 4.164 ms, and the display runs at 239 to 240 Hz. The default
  present mode is `VerticalSync`, which is why Debug and Release match. 4.4 ms also counted 31 frames as 30.
- **Test binary: about 30 ms per round trip before the wake.** The idle 5 ms poll took 15.1 ms there, the default Windows
  timer tick. The test's pump loop also waits 15 ms, and that half remains (about 15 ms now). In OceanFft the same poll takes 5.01 ms, so something in that process raises the timer
  resolution. `foundation::PrecisionTimer` calls `timeBeginPeriod(1)`, which is my best guess. I did not confirm that OceanFft
  creates one. A headless tool should expect 15 ms.
- **Spikes come from the frame, not the transport.** Reply wait never passed 5.18 ms. Pump intervals above 8 ms: 13 of 4999 in
  Debug, 1 of 4999 in Release. The one `frame.info` spike in these runs was 14.99 ms in Debug, and only the frame wait can
  produce that. The 26 ms spike from the earlier run did not return. I did not find what makes those frames slow. The GPU
  was at 36% when I looked, from something other than this run.
- **Frame-wait maximums (5011 ms and 1399 ms) are startup,** from a request that arrives before the first frame.

**A minimized window stops the tool surface.** She decided 2026-11-07 to handle this later, maybe as a headless rendering
mode that ticks without a swapchain. Tested in Release. `acquireImage` fails, `Render` returns early, and `update`
never runs. So:

- The process stays alive, and ping answers.
- `frame.info` gets no answer until the window is restored. Its request stays queued, and it runs then.
- `--frames` still counts these passes, because `main` counts `Render` calls. I read this in the code, and did not test it.
- The minimized path has no sleep that I can see, so it may spin on `WaitDeviceIdle`. I did not measure this.

**Raw targets (stage 2, 2026-11-07):**

- **The copy point is the end of the frame,** after the composite. So `exposure_ev` is the value that this frame's
  composite used, in both modes. A copy after the resolve, as the proposal said, would have missed the manual fill,
  which happens inside `RecordComposite`.
- **The barrier back blocks all later work** (`AllCommands`, `MemoryRead | MemoryWrite`). The next frame's first
  barrier on each target starts from `Undefined` with a narrow source stage, so it does not chain with the copy's
  transition. A narrower stage would need a per-target answer. Synchronization validation reports nothing with it.
- **A buffer capture also needs a barrier after the copy:** the next frame's compute pass writes the exposure buffers,
  and a write after the copy's read is a hazard. `RecordTrackedBufferCopy` adds `Copy` to `source.DstStages`.
- **Transfer source usage on every captured image, in every build.** A usage flag can limit a driver's choice of
  compressed layouts. I did not measure a cost here. A flag set only with `--tool-port` would avoid it; I chose simple.
  Her call if it matters.
- **No pass reads `hiz`.** `OceanHiZDownsampleCS` writes it each frame, and nothing binds it for reading. Loom's
  dead-write warning will flag it. The check uses it anyway: Hi-Z must equal the 2x2 maximum of `ocean_depth`, bit for
  bit, which proves the depth aspect, the R32F copy and the half size.
- **`scene` equals `hdr_lighting` in repeatable mode** (the resolve copies with TAA off), so no check can tell the two
  apart there. A plant that swaps them would pass.
- **One capture per frame,** as before. A screen capture and a target capture of one held time come from two frames.

**Auto exposure (2026-11-07):**

- **The pass writes the EV.** `OceanAutoExposureCS` now also writes `CompositeExposureEv[0] = log2(0.18 / adapted) +
  compensation`, into ColorPipe's EV buffer. ColorPipe's `ExposureSource::Consumer` skips its own fill. Nothing returns
  to the CPU. `Ev` is the compensation with `Auto` on, and the exposure with it off: the panel slider already said
  "stops of exposure compensation".
- **The adaptation used a fixed 0.016 s.** At 240 Hz that adapted four times faster than `Speed` says. It now takes the
  frame's real time (or `--dt`). Repeatable mode passes 1 s at a speed of 1e4, so the history term is exactly 0.
- **Instant was not exact.** `prev + (target - prev) * 1` can round one float away from `target`. I rewrote it as
  `target + (prev - target) * exp(-dt * speed)`, which is exactly `target` when the exponential is 0.
- **The state buffer was never cleared.** GPU-only memory has no defined content, and the pass reads the previous
  adapted luminance from it. The first pass after a (re)creation now fills it with zero, which the shader treats as "no
  history".
- **Measured:** the GPU's mean log2 luminance is within 2.4e-7 of numpy's double mean at 1280x720. The image at the
  metered EV equals the image at that float set by hand, byte for byte. Compensation +1 gives +1.0000001.
- **The first check launch now turns auto exposure off,** next to `taa off`, because a paused sea keeps adapting. Three
  checks failed until I did: they compare paused captures outside repeatable mode.

**Repeatable time, the foam (2026-11-09):**

- **Compare raw targets, not PNGs, for repeatability.** An 8-bit PNG hid a float difference that was there on every run.
  `capture_target scene` shows it.
- **Accumulated state breaks "the same time, whatever came before".** The foam drift was the sum of the steps. Now a
  tool-set time places it at `velocity x commandedTime` (`OceanFoam::AdvanceTo`, flag `foamDriftPinned`). Any other
  state that integrates per frame (a new effect with a phase or an offset) needs the same treatment.
- **A wave-wide branch makes output depend on wave packing.** Keep the branch for the sampling (derivatives), and select
  the result per pixel. `ssr` takes a number: `ssr off` does nothing, which cost me one probe.

**GPU timings (2026-11-07):**

- **Only frames from the request on.** `frameNumber` rises after recording, so a request that runs in `update()` of
  frame F keeps F, and frame F records later with F. Blocks below F are frames already in flight. Async blocks use the
  next timeline value. Through the sidecar a `set` and the `frame.timings` after it are always two requests, so the set
  is in every measured frame.
- **The samples are floats, and the JSON writes each float as its shortest float text.** Python reads `23.55` as the
  nearest double, which is not the float. My numpy check failed on every scope that was not zero until it read the
  samples through float32. An agent that recomputes statistics must do the same.
- **The reply comes a few frames after the last measured frame,** when `collectGpuTimings` takes its block. The sidecar
  allows 10 more frames in its timeout.
- **Release has no timers.** The command fails with the timers' reason. RelWithDebInfo has them, and it is the build to
  measure.
- **The busy time is the sum of the top scopes,** as `TopLevelNanoseconds` gives it. Work outside every scope is not in
  it, and neither are the gaps between scopes.

**Capture edge cases (2026-11-07):**

- **Paused is not static.** TAA jitters the projection by a Halton(2,3) offset keyed to `frameNumber`, which keeps running
  while paused. Two paused captures differ by 1 to 2 code values over the water, and by up to 78 at edges. With `taa off`
  they are byte-identical. I first read this as a capture bug. `frame.repeatable` (2026-11-07) fixes it for tools.
- **TAA without jitter still has a history.** My first repeatable mode kept the TAA resolve with zero jitter, and
  restarted it on a time change. Two paths to time 10 then differed in up to 9000 pixels by 1 code value after 0 frames,
  and still in 2 pixels after 16. The blend of a frame with its own older copies converges slowly in rgba16f. Turning
  the resolve off made every path byte-identical at once. Without jitter, the resolve adds nothing.
- **SSR reads the previous frame** (`HistoryColorTexture`), so the first frame at a new time reflects the old one.
  `SettleFrames` defaults to 2 for that. Through the sidecar, 0 already measured exact, because a capture records at
  least one frame after the reply.
- **Exact time.** `frame.time` takes a double, and the shaders get its float. The scene keeps the double
  (`commandedTime`), and `frame.step` adds N x step to it in double, so 7 steps of 1/60 from 3.3 equal a jump to
  3.3 + 7/60. Adding to the float lands one float lower (3.4166665 against 3.4166667). A time the sea reached by running
  is only a float, and a step from it starts from that float.
- **Foam is history.** `frame.time` requests a foam replay. `frame.step` advances the foam instead. With foam on, a held
  frame and a stepped frame can differ. No check covers foam: it is off by default, and tools cannot turn it on.
- **One capture per frame.** `FrameCapture` has one readback slot per frame in flight. Tool captures queue, and a script,
  burst or scheduled capture takes the frame first.
- **A capture can stall the frame.** `Collect` hands the slot to the writer, and it waits while the writer has a job for
  every slot. A Debug PNG at 3440x1440 takes seconds, so captures back to back slow the frames. The script path had the
  same stall before this work.
- **Only one encoding runs end to end.** This display gives `LinearExtendedSRGB` (scRGB, RGBA16F). Since 2026-11-09
  `frame_capture_tests` covers every format and encoding on the CPU, and it found that the HDR10 path applied the
  **transpose** of the BT.2020 to BT.709 matrix: `math::Float3x3 * Float3` multiplies a row vector (its header says so),
  and the capture code wrote rows for a column vector. White came out as (1.518, 0.445, 1.038). Every HDR10 capture
  before the fix had wrong colors. A capture on a real SDR or HDR10 swapchain is still not checked against a PNG.
- **The gamut matrix has 4 decimals,** so a gray can be off by 1e-4 of its value (below 0.03 of a code). `color_math`
  can derive it exactly; FrameCapture does not link `color_math`, and I did not add the dependency.
- **The downsample clamps before it averages**, as the encode would. A bright highlight above paper white therefore counts
  as 1.0 in its block. This is consistent with the full-size PNG, and it is not an HDR-correct average.
- **Debug views pass through the tonemapper**, so their colors are not raw values.
- **A fully developed gale looks calm from 18 m.** My first "crossed gale" (force 9, full fetch) produced waves 150 to 200 m
  long, which read as gentle undulation. The demo's own `GaleFoam` preset uses a short fetch and 4 m depth. An agent that
  tunes a sea should compare on a contact sheet, not trust the parameters.

## 5. What the sidecar (7c) must do

- Read the port from the demo's stdout: `tool server listening on 127.0.0.1:<port>`. The line comes before startup work.
- Keep the socket open until the last reply. The server treats end of file as a closed client, so a half-close loses the
  replies.
- Treat a connection abort as "retry". A second client can get a reset in place of the -32001 message.
- **Python trap:** `socket.close()` does not close the socket while a `makefile()` object exists. Close the reader first.
  This produced a false failure on all four configurations in my first client run, because the old connection stayed
  open and the new client was refused.
- Put a timeout on every tool call, and say "the window may be minimized" when ping still works. Nothing else reports it.
- Use ping to tell apart "the frame is stuck" (ping works, `frame.info` does not) and "the engine is gone". Ping cannot
  overtake a full queue: above 63 unanswered requests the socket is not read.
- Do not send batches or notifications, and use integer ids. The server refuses the others.

All of the above is built into `scripts/agent_sidecar/diamond_dogs_mcp.py` (2026-11-07). Its README lists the tools.

## 6. Test gaps

A plant is a bug that I add on purpose, to prove that a test can fail. The plants ran on MSVC Debug only, except the
unsent-limit plant, which also ran in Release.

| Behavior | How it is proven |
|---|---|
| 18 `ToolServer` and `ToolRpc` plants | Each caught (2026-11-07, MSVC Debug, after the move and the wake). |
| 7 socket plants, 2 waker plants | Each caught. One socket plant as a crash (section 3, item 7). |
| The drain at stop | **No test.** I restructured the loop to remove the special path. The race that it closes is too narrow to hit on demand. |
| The cap on bytes per send | **Caught only some of the time.** Runs of 300 with the client not reading: 65 or 124 to 128 normally, 130 to 195 without the cap, 191 to 300 without the limit. The threshold is 150. Before the wake, batches were larger, and the cap made a clear difference. |
| The wake that a pop sends | `RepliesBeyondTheQueueSizeWaitAndKeepTheirOrder`: under 50 ms normally, about 950 ms without it. |
| 6 capture plants | Each caught by `check_engine.py checks` (MSVC Debug, 1280x720): region offset, downsample average, pixel channels, hide_ui, name check, `Collect`. The name-check plant really wrote `../escape.png`, which shows why the check exists. |
| 6 repeatable-time plants (`tools-plant-time.py`) | 5 caught by `check_engine.py checks`: jitter kept, TAA resolve kept, step added to the float, step from the float base, step reply one frame early. **Not catchable:** slow exposure adaptation, because nothing reads the exposure (question 12). My first checks caught only 1 of 6: they ran with `taa off`, and used 9.5 and 4.0, which are exact in binary. Rerun after stage 2: 6 of 6 caught (2026-11-07). The exposure plant is caught now that the image uses the exposure, but narrowly: about 390 pixels by 1 code value. |
| 7 target and exposure plants (`tools-plant-targets.py`) | 5 caught (2026-11-07, MSVC Debug, 1280x720): Rec.709 luminance weights (mean off by 0.046), middle gray 0.5, compensation ignored, ColorPipe filling in Consumer mode, depth copied with the color aspect (Hi-Z mismatch and 4 validation lines). **Not caught:** the old adaptation formula (one float of error, below every check), and **the missing barrier from the exposure write to the composite**: synchronization validation reported nothing, and the image stayed identical. By the spec it is a read-after-write hazard (no memory barrier covers the compute write for the fragment read). I kept the barrier. I do not know why the layer misses it. |
| `scene` against `hdr_lighting` | **No check can tell them apart** in repeatable mode. |
| 8 `frame.timings` plants (`tools-plant-timings.py`) | 6 caught (2026-11-07, MSVC Debug, 1280x720): frames from before the request measured, first frame two frames early (both by the Auto Exposure scope test), the median of an even count as the upper middle, the mean over one more sample, samples in nanoseconds, every scope at depth 0. **Not caught, and not reachable here:** no cap on the frame count (one collect gets at most one new graphics block, so a request never sees too many), and a repeated scope keeping its last time (no OceanFft scope opens twice in a frame). The median plant failed only 5 of 21 scopes: timestamps are quantized, so the two middle samples are often equal. |
| Repeatability of a held time | **Fixed 2026-11-09.** The PNG check failed about 1 run in 5 at 3440x1440, but in float the held time differed on every run: after steps, 11 to 20 `hdr_lighting` values by one float16 step, growing with each pass. Two causes, both foam: (A) the foam drift added up the steps, and `frame.time` left it where it was, so steps and a jump sampled the foam texture at different offsets; (B) `WaveActiveAnyTrue` decided per wave whether to keep the foam material, so 74 to 200 `foam_sss` and `motion_foam` values changed between frames of one held time. Not SSR (`ssr 0` changed nothing). Now `check_engine.py` compares the raw `scene`, `foam_sss` and `motion_foam` bytes, 5 frames apart and after steps. Plants (`tools-plant-repeatable.py`, MSVC Debug): 3 of 4 caught: the drift accumulating again, `frame.time` not pinning it, the wave deciding the material. **Not catchable:** steps not pinning the drift. Steps of 1/32 s are exact in binary, so the sum equals `v x T` bit for bit, and with steps like 1/60 s the sum differs by a few double ulps, below one float32 step of `FoamDrift`. The step pin only keeps the meaning clean. |
| The async compute queue in `frame.timings` | **No check.** OceanFft runs its simulation on the graphics queue by default, so every check saw `AsyncSubmissions` 0. The filter by timeline value is written, not exercised. |
| `frame.timings` while a game runs | **Not detectable.** A timestamp counts another process's work. Measured with World of Warships running: Specular AA at a 6.7 ms median and a 9 us minimum in one 30-frame run. |
| The exposure state clear | **No test.** A missing clear shows only when fresh memory holds a positive float. I did not check what fresh memory holds here. |
| Foam replay on `frame.time` | **No check.** Foam is off by default, and no tool turns it on. |
| `capture_diff` | 5 sidecar tests on known images. Against the engine, it reports identical and different captures as expected. |
| `FrameCapture` conversions | `frame_capture_tests` (2026-11-09): 21 tests, no GPU, against `color_math` in double. The conversions moved to `src/CaptureConversion.cpp` so that a test can reach them. Found the transposed HDR10 matrix (section 4). Plants (`tools-plant-conversion.py`, MSVC Debug): 12 of 12 caught: the transposed matrix, a truncating encode, the encode breakpoint, BGRA not swizzled, the 10-bit order flipped in the decode only, PQ without the 80-nit scale, the scale applied to sRGB, the edge-block divisor, no clamp before the average, NaN through the clamp, lower-case hex, one scheduled capture too many. |
| Sidecar | 30 tests against a fake engine (22 after the SDK move, then the time, diff and target tools) (`test_sidecar.py`), plus `check_engine.py` against the real engine. No plants were run on the sidecar. |
| `blocked request is lost` | Caught as a 240 s timeout of the plant run, not as a named failure. |
| `SocketWaker` accept check | **No test.** It refuses a connection from another process. Nothing can make one arrive on demand. |
| `SO_EXCLUSIVEADDRUSE` | **No plant.** I expect a second bind to fail without the flag too, because `SO_REUSEADDR` is off, so that test cannot prove the flag. |
| Bound to 127.0.0.1 only | Only `tools-client.py`, with `Get-NetTCPConnection`. No unit test. |
| `TCP_NODELAY` | **No test.** |
| Move of a queued string | Only `ViewOf` and the real paths. Queued strings are heap-owned, so a planted bug needs a new design to show. |
| Duplicate keys in JSON | Known limit. No test. |

## 7. Tools

Copies in `docs/agent-scripts/`. Run them through PowerShell.

- `tools-matrix.ps1`: builds and runs every test on all four configurations, runs `tools-client.py` on each, tests bad
  ports, and repeats the server tests 30 times. About 15 minutes. Foundation changes cost more.
- `tools-plant-capture.py`: the six capture plants, through `check_engine.py`. About 15 minutes.
- `tools-plant-time.py`, `tools-plant-targets.py`: the repeatable-time plants and the target and exposure plants. About
  25 and 35 minutes. Shader plants cost a Lodestone cook each.
- `tools-plant-timings.py`: the eight `frame.timings` plants. About 45 minutes.
- `tools-plant-repeatable.py`: the four foam repeatability plants. `tools-plant-conversion.py`: the twelve conversion
  plants, through `frame_capture_tests` only. About 5 minutes.
- `tools-client.py <OceanFft.exe> <log file>`: the end-to-end client. It opens a window, and it prints round trips.
- `tools-plant.py`, `tools-plant-socket.py`, `tools-plant-waker.py`: plant, build, run and restore. Run them from a `vcvars64.bat` shell. Each
  reports `restored` at the end. If a run dies early, check the file for the planted text.

What these runs taught me:

- **Tell her how long a background run will take, and keep tests short.** She killed a run at 20 minutes because it looked
  hung (2026-11-06). It was not: one test took 29 s in Debug, and the repeat step multiplied it by 30. A test that parses
  many large replies should compare their prefixes.
- **Tell her before a plant runs.** She stages during runs, and a plant changes a source file for a few minutes.
- **A killed plant run can leave a bug on disk.** Check the files first. Run `grep` for the planted text.
- **A plant can "pass" because the test is flaky.** On 2026-11-07, three plants failed only because the test they hit failed
  some of the time anyway. Print the real numbers (a temporary `printf` of the count) with and without each plant before
  you choose a threshold. Then repeat the test at least 20 times on all four configurations.
- **Check a plant before you trust a pass.** `1024u * 1024u * 1024u * 1024u` wraps to 0, so my "no limit" plant set the
  limit to 0, and a test that should fail passed. A plant that does not fail needs as much suspicion as the test.
- Long Bash heredocs failed here. Write a Python script with the Write tool, assert every match, and keep line endings.

## 8. My mistakes, so that I do not repeat them

- I missed `.github/copilot-instructions.md:228`, which already banned `Result<void>`. Read the style file for the rule,
  not only for the format.
- I said that the `SceneCommands.hpp` header trim was the bigger gain with no measurement, and corrected it later.
- I told her that ping works when the queue is full. It does not. I found this while writing the code, and I corrected it.
- I wrote "the poll does not add to the round trip" in the plan with no measurement, and removed it the same hour.
- I told her that a 5 ms poll "costs little". It set the whole round trip. Measure a latency claim before you make it.
- I claimed that the unsent limit "bounds every buffer". `DispatchLines` checked a count that only grew after it returned,
  so one pass could go far past the limit. Fixed 2026-11-07: the loop drains replies before each line.
- I used `math::Float3x3 * Float3` for the HDR10 gamut matrix without reading its convention (row vector), and shipped
  it untested because this display is scRGB. A unit test against `color_math` found it on its first run (2026-11-09).
  Read a math operator's convention before you write a matrix for it, and test every branch on the CPU.
- My plan assumed that `try_push` keeps its item, and that a 16 MiB count bounds memory. Both were false on Windows or in
  this code. Tests found the second one, and reading the queue found the first.

**SDK facts (mcp 2.3.0, 2026-11-07).** I read the installed package, because version 2 differs from the v1 API:

- `FastMCP` is now `mcp.server.mcpserver.MCPServer`. `mcp.server.fastmcp` raises on import.
- A sync tool runs on a worker thread, so tool calls can overlap. The sidecar's tools are async and hand their work to
  `EngineThread`, one thread that owns the engine connection. `test_tool_calls_at_the_same_time_reach_the_engine_one_at_a_time`
  checks it, and a plant with 6 workers fails it.
- A `ToolError` becomes `isError` with the text "Error executing tool NAME: MESSAGE". Any other exception becomes only
  "Error executing tool NAME", and the SDK logs the traceback to stderr.
- A union `int | float | bool | str` keeps the JSON type. Without `int`, 9 becomes 9.0 (a plant proved it).
- The stdio transport writes `\r\n` on Windows: its `TextIOWrapper` has no `newline` argument. JSON parsers read the
  `\r` as whitespace. `mcp_client.py`, `check_engine.py` and Claude Code accept it.
- The in-process `Client(server)` must open and close in one task, so each test runs its own `asyncio.run`.
- The handshake still offers 2024-11-05 to 2025-11-25. The 2026-07-28 revision is stateless and needs no `initialize`.

## 9. Log

- **2026-11-06.** Registry review: forward declarations, no `expected<void, E>`, `[System]Result` names. Transport (7b) built:
  `ToolServer`, `ToolRpc`, `ToolRequests`, `OceanFft --tool-port=N`. The test run found that the unsent-byte limit did nothing
  until each `send` had a cap. `ToolSocket` moved to `foundation/include/net` at her request, with `std::byte` spans. This
  file created at her request.
- **2026-11-07.** Measured the round trip: the socket costs about 20 us, and the 5 ms was my poll timeout. Added `SocketWaker`
  in foundation at her request: `frame.info` went from 5.03 ms to 4.16 ms, one frame at 240 Hz. Found and fixed a late
  unsent-byte check in `DispatchLines`. The minimized window waits for a headless mode, her idea.
- **2026-11-07, overnight.** At her request: the Python MCP sidecar (12 tools, standard library only), capture tools
  (screen with a linear downsample, region, pixel), `frame.pause`, `app.quit`, `debug.view`, `--window`, `--borderless`,
  and the debug-view proposal. Verified with exact comparisons at 3440x1440. Demo captures in `docs/tools-captures/`: the
  default sea, a shallow gale and a glassy swell, and three debug views of the gale.
- **2026-11-07.** At her request, the sidecar moved to the official MCP SDK (`mcp` 2.3.0). The engine code did not change.
  The tools have typed signatures, and the SDK writes their schemas. 22 tests through the SDK's client, 2 plants caught,
  and `check_engine.py checks` passes on MSVC Debug at 1280x720 through Python 3.15.
- **2026-11-07.** Claude Code end to end. She registered the sidecar from `C:\WINDOWS\system32`. A `claude mcp add` with no
  `-s` stores the server for the current folder, so the repository did not see it. I added it again here at local scope:
  `claude mcp list` reports Connected. A headless `claude -p` child (Haiku, only `mcp__diamond-dogs__*` allowed) first failed
  with "OAuth session expired"; she signed in to the CLI, and then it ran launch, get, set, wait_frames, capture_screen,
  capture_pixel and engine_stop with no isError. The capture came back inline as 160x90 (1280x720 / 8), and the engine
  exited 0. A server added during a session loads only in a new session.
- **2026-11-07.** Repeatable time, at her request ("set the T used by the engine"): `frame.time`, `frame.step`,
  `frame.repeatable` in OceanFft, and `hold_time`, `step_time`, `capture_diff` in the sidecar (15 tools). Every path to
  one paused time is byte-identical at 1280x720, with TAA on. 5 of 6 plants caught after I fixed checks that first
  caught 1. Found that auto exposure is computed and never applied (question 12). Matrix: MSVC Debug full pass; the
  other three stopped at `loom` on her in-progress `OrderedGraph.cpp`, so I built only OceanFft and OceanFftTest there:
  `check_engine.py checks` and `OceanFftTest` pass on all four, zero validation lines, Release at 3440x1440.
- **2026-11-07.** Stage 2 and auto exposure, at her request. `capture.target` (12 raw targets, `.bin` at the end of the
  frame) and the sidecar's `capture_target` (16 tools). Auto exposure now drives the composite through ColorPipe's
  `ExposureSource::Consumer`, and `ocean.exposure` is a tool object. Fixed on the way: a fixed 0.016 s adaptation step,
  an inexact "instant" adaptation, and a state buffer that was never cleared. Plants: 5 of 7 target and exposure plants
  caught, 6 of 6 time plants. Matrix on all four configurations, all exit 0 with zero validation lines: unit suites
  (her `loom` builds again), `color_pipe_tests`, ColorPipeTest, OceanFftTest, `tools-client`, `check_engine` (Release at
  3440x1440: GPU mean log luminance within 7.7e-7 of numpy).
- **2026-11-07.** GPU timings, at her request. `frame.timings` (engine) and `gpu_timings` (sidecar, 17 tools, 0.4.0):
  median, mean, min, max and every sample per scope, only frames from the request on. 33 sidecar tests. Plants: 6 of 8
  caught, and the 2 others cannot happen in OceanFft today. Matrix: all four configurations and MSVC RelWithDebInfo pass,
  zero validation lines, except one intermittent 1-pixel repeatability failure on MSVC Release (test gaps). First
  numbers (1280x720, RelWithDebInfo, validation off, GPU at 39% before the run, so provisional): busy 837 us of a 4167 us
  frame; Surface GBuffer 325 us; Auto Exposure 223 us (one-workgroup metering, about 27% of the frame); Hi-Z 5 us. With
  World of Warships running, scopes read up to 57 ms: check that the GPU is idle first. She chose to keep the dead Hi-Z
  pass as a Loom dead-write test case.
- **2026-11-09.** At her request, the intermittent repeatability failure. Found two foam causes (test gaps row), fixed
  both with her yes: the drift is pinned to a tool-set time, and the foam material is selected per pixel. The checks now
  compare raw targets. A probe of 8 histories now gives 12 identical raw targets in each.
- **2026-11-09.** At her request: `frame_capture_tests` (21 tests, conversions moved to `src/CaptureConversion.cpp`),
  which found and fixed a transposed BT.2020 to BT.709 matrix in HDR10 captures; 12 of 12 plants caught. The ticket
  template for small models (sidecar README), tried once with headless Haiku on the worked example: 26 s, expected
  answer, two small deviations (parallel calls, a verdict line). CLAUDE.md tables updated (Q6). Matrix: both presets,
  Debug and Release, `frame_capture_tests`, `color_pipe_tests` and `check_engine.py checks` pass. The 4
  "validation" lines in check_engine's output are pydantic's "1 validation error for ...Arguments" from the bad-input
  refusals, not Vulkan. A grep for `Validation Error` must be case-sensitive there.
