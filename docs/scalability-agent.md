# Scalability agent: handbook

Written 2026-11-24 by Opus, the agent that works with the author on performance scaling: knobs, settings and presets,
the governor (dynamic resolution and other per-frame quality changes), and how presentation sets the frame budget.
This file holds the state, the decisions, the open items and the log. The design is in `docs/scalability-plan.md`.
`docs/audit.md` keeps only a pointer line per session. Keep this file current: add a fact when you learn it, delete a
fact when it stops being true.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. The agent has no clock. Compare the date with section 6 (the log). The last session
   was 2026-11-24, and she expected a gap of a day or two at least.
2. `CLAUDE.md` and `.github/copilot-instructions.md` (rules), `docs/working-relationship.md` (the author and the tone).
3. This file, then `docs/scalability-plan.md` (the design draft).
4. What changed since the last session. She planned to work on these, so read them before you talk about the design:
   - OceanFft's conversion to Loom (`applications/OceanFft`, `git log`, `docs/ocean-agent.md`,
     `docs/rendergraph-agent.md` log);
   - new Loom features that affect budgeting and measuring (`modules/RenderGraph/README.md`, the Loom handbook,
     especially timings, `TargetExtents`, `g_LoomFrame`, dispatch group counts);
   - presentation and pacing (`docs/presentation-plan.md`, `foundation/include/timing/FramePacer.hpp`, the
     PlatformSystem README).
5. `git status`. She stages and commits herself. Never touch the index.

## 2. How we work

- **The design is a draft until she decides.** She said she will "chew on" the recommendations in
  `scalability-plan.md` section 11. Do not treat any fork as decided. Bring each fork as a question with a
  recommendation first, and record her answer here and in the plan.
- **Do not write requests into other modules' files.** The Lodestone and Loom requests stay in
  `scalability-plan.md` section 9 until she says to move them. Other agents are under active work in Lodestone and
  Loom, and she does not want their files stomped (her instruction, 2026-11-24). Loom's design is hers and the render
  graph agent's.
- **Wait for a real consumer.** She is converting OceanFft to Loom first "so that we actually have something to
  implement or test for". The first slice (plan section 12) starts on OceanFft or `LoomTriangleTest` after that.
- **She owns the pieces she reserves:** BDA, bindless, streaming, the transfer rework. The governor touches none of
  them.

## 3. State (2026-11-24)

- **Done:** the design draft `docs/scalability-plan.md` (binding time, the ceiling-and-value pattern, the three roles,
  the governor, the settings validator, local requests L1 to L3 and G1 to G5, WebGPU notes, forks, a first slice).
- **No code.** Nothing is staged or written for scalability.
- **She liked:** the binding time classification (she noted that it matches Lodestone's split of axes by when they
  become concrete) and the design as a whole ("you should add this as a design draft for sure").

Facts checked in the code on 2026-11-24 (check again; the code moves fast):

- Loom: `Graph::SetRenderScale(FrameTargetKey, float)` with `0 < scale <= 1`; `TargetExtents` holds target,
  allocation, pending and render extents; render = `min(target x render scale, allocation)`; a render scale change
  makes no image again. `g_LoomFrame` (`LoomFrameConstants`) gives shaders the time, dT, frame index and each target's
  three extents (this frame only).
- Loom: `RealizeInputs` takes `PassTimestamps` (no default); `Graph::LatestTimings()` returns an
  `rhi::GpuTimingBlock` (compiled out of Release).
- `foundation::FramePacer`: modes `Uncapped`, `FixedCadence`, `VrrCeiling`; `MaxFramesToDisplay` latency limit;
  `MinFrameInterval()`; `WaitForFrameStart` returns `FramePacerWait` statistics. `docs/vrr-pacing-plan.md` is replaced
  by `docs/presentation-plan.md` P4.
- Lodestone: `ls_resource_tags` is on resources only. Axes have kinds (`Capability`, `Tuning`, `Technique`,
  `ResourcePresence`). The policy file's `CookValues` sets the shipped notches per target.

## 4. Where to pick up

1. Read what changed (section 1, step 4). Update the "facts checked" list in section 3, and the parts of the plan that
   the new Loom features change (G3 dispatch group counts, G5 last frame's extents, G1 knob view, timings).
2. Ask her for her answers to the forks in plan section 11 (policy location, the governor and structural knobs,
   dynamic resolution in Loom, offline or online costs, the settings file format). Record them.
3. If she wants code: plan the first slice (plan section 12) with her. Step 1 is a pure governor step that reads frame
   intervals only and drives render scale, tested with recorded intervals and no GPU. Ask her who writes which part.

## 5. Open items

- The forks in plan section 11: all open.
- Requests L1 to L3 (Lodestone) and G1 to G5 (Loom): local to the plan, not sent.
- WebGPU: per-pass timings are optional there, and profiling data over ADB is not designed. The governor's floor
  (frame intervals only, render scale only) must work without them.
- Unknown: whether a `DispatchThreadsOver` an `OfTarget` image uses the allocation or the render extent today (G3).
  Check the code before you claim it.

## 6. Log

- 2026-11-24: design talk; read Loom, Bootstrap, RhiSystem (`ExtensionWrangler`), Lodestone `USAGE.md`; wrote
  `docs/scalability-plan.md` and this handbook. She went to finish OceanFft's Loom conversion and Loom features for
  budgeting and measuring.
- 2026-11-24 (later): side task at her request: an assessment of the Ocean UI (`OceanUi.cpp`, Endless Space 2 style
  start). Wrote `docs/ui-eval/ocean-ui-assessment.md` and captured each tab to `docs/ui-eval/before/`. She is
  collecting reference material; compare against it next. A shared UI kit would also serve the graphics settings menu
  (plan section 5).
- 2026-11-25: she gave ES2 references and said this is the UI direction for the editor as a whole. Wrote
  `docs/editor-ui-direction.md` (vizdev; the API is specced elsewhere).
- 2026-11-25 (her birthday, long session): ocean and color work, queued to this session by mistake; all logged in
  `docs/ocean-agent.md` section 8 (2026-11-25). Scalability itself did not move: the plan and its forks are as they
  were. Open from the side work: the trough modulation term (citation research by a Sonnet agent, its result to be
  saved as `docs/ocean-spectra-check/trough-modulation-research.md`), the cascade floor (she likes 5 cm). Her rule
  until the Loom conversion lands: no new render passes.
