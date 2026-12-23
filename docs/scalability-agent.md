# Scalability agent: handbook

Written 2026-11-24 by Opus, the agent that works with the author on performance scaling: knobs, settings and presets,
the governor (dynamic resolution and other per-frame quality changes), and how presentation sets the frame budget.
This file holds the state, the decisions, the open items and the log. The design is in `docs/scalability-plan.md`.
`docs/audit.md` keeps only a pointer line per session. Keep this file current: add a fact when you learn it, delete a
fact when it stops being true.

## 1. Read at the start of every session (and after a compaction)

1. Run `Get-Date` in PowerShell. The agent has no clock. Compare the date with section 6 (the log). The last session
   was 2026-12-21.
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

Facts checked in the code on 2026-12-21 (check again; the code moves fast):

- **OceanFft runs on Loom.** It is the first real consumer. Nothing outside the unit tests calls `SetRenderScale`.
- **Render scale below 1 does not give a correct picture today** (read from the code, not run):
  - `ColorCompositeFS` loads the scene 1:1 into a full-size swapchain pass, so nothing upscales.
  - Five screen samples use a UV over the render extent on an allocation-size image, with no `RenderToAllocation`:
    `SceneTaa.slang:61` and `OceanLighting.slang:184, 186, 307, 327`.
  - What works: draws use the render extent, and the app fills each pass's `Push.Dimensions` from it.
- **G3 is answered:** `DispatchThreadsOver` an `OfTarget` image covers the allocation (`GroupsOverImage`,
  vulkan `Tick.cpp`). The shaders exit early past `Push.Dimensions`, so the waste is empty groups.
- **Loom cannot declare an image that ignores the render scale.** Every `OfTarget` attachment uses the render extent
  (`ExtentOfAttachment`). An upscaler needs images at the full output size (proposed as G6, not decided).
- **GPU timers compile out of Release** (`RHI_GPU_TIMERS_ENABLED`), so `LatestTimings()` is empty in a shipped build.
- **No recompile path.** R10 (Realize keeps unchanged keys) is "built later" in the Loom spec. OceanFft builds its graph
  once. `Graph::Ready()` polls a new graph with no block, and `RealizeInputs::ShaderCache` saves shader binaries.
- **The C++ knob domain exists:** `foundation::reflect` descriptors with `FieldRange` (`OceanSettings.reflect.hpp`).
  Look values and quality values share those structs, and snapshots write every field.
- **Structural axes that exist:** `IFFT_SIZE` {128, 256, 512} and `SEA_STATE_MASK_SIZE` {256, 512, 1024}, both tuning.
  Foam resolution (1024) is a C++ constant.
- **Costs at 1600x900** (`docs/ocean-agent.md` section 4): about 1.2 ms on the desktop 4080, 2.5 ms on the laptop 4080.
- `FramePacer` is in OceanFft's loop. WebGPU Loom is still compute-only.

## 4. Where to pick up

1. Get her answers to the questions of 2026-12-21 (section 5), and record them here and in the plan.
2. Then slice 1: the governor as a pure step, tested with recorded frames and no GPU.

## 5. Open items

- The forks in plan section 11: all open.
- Requests L1 to L3 (Lodestone) and G1 to G5 (Loom): local to the plan, not sent.
- WebGPU: per-pass timings are optional there, and profiling data over ADB is not designed. The governor's floor
  (frame intervals only, render scale only) must work without them.
- Questions put to her on 2026-12-21, with the recommendation. None is decided:
  1. What sets the pressure: desktop at 4K and high refresh first, phones later.
  2. The upscaler: TAA upscales to the output size. History then stays full size, so G5 mostly goes away.
  3. G6: an image declares that it ignores the render scale. Loom API, so hers.
  4. Release builds keep one GPU time per frame per queue. Per-pass scopes stay out.
  5. The governor never writes authored settings. It writes a separate layer, and captures can lock it.
  6. Quality never changes the content: `IFFT_SIZE` is a preset choice at most, never the governor's.
  7. A structural change builds a second graph and swaps when `Ready()`; the old graph runs until then.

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
- 2026-12-21: resumed after four weeks. Checked the plan against the Loom port and rewrote section 3. Brought her a
  plan and seven questions (section 5). No code.
