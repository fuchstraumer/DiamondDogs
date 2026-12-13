# Scalability plan: knobs, settings and the governor (design draft)

Written 2026-11-24 by Opus, from a design talk with the author. Status: **draft**. Nothing here is decided until she
says so. The requests to Lodestone and Loom stay in section 9 of this file for now: both modules are under active
work by other agents, and this draft must not change their files or their request lists. Move each row to its home
when she says so.

## 1. Goal

Make performance scaling simpler than in the engines she has shipped on (Slipspace, UE5). Scaling has four axes, all
under one model:

- the device (capability paths, done in Loom and bootstrap);
- the graphics menu (settings and presets);
- dynamic resolution, and other per-frame quality changes;
- presentation (pacing mode, VRR ceiling, latency limit).

## 2. Why the usual systems feel lacking

1. **The knobs are untyped globals.** A CVar does not record what a change costs. One change sets a uniform, and
   another one recreates pipelines and render targets (a hitch). The menu treats both the same way.
2. **The meaning lives in three places.** The `.ini` holds the values, C++ the meaning, and the shader the
   permutation. They drift. A setting can ask for a permutation that was never compiled.
3. **Dynamic resolution is a separate system.** It moves one knob (screen percentage) with its own heuristics, and
   knows nothing about the other knobs or the pacing mode.
4. **Nobody knows the costs.** "High" against "Epic" is tuned by hand. The menu shows no milliseconds and no VRAM.
   Settings combine without limit, so QA tests a few presets and hopes.

## 3. Binding time

Classify each knob by **when it can become concrete**. This is the same idea as Lodestone's split of static and
varying shader axes by the time each one is first known (her observation, 2026-11-24). Binding time sets the cost of
a change, who may make it, and how it is tested.

| Binding time | Example | Who changes it | Cost of a change | Mechanism |
|---|---|---|---|---|
| **Device** | BDA path, mesh shaders, wave ops | Nobody (`Declined` for tests only) | Device creation | Loom path alternatives, bootstrap needs. Exists. |
| **Structural** | Shadow map size, technique swap, max sample count, history on or off, an `OfTarget` image's declared scale | The menu, the device profile | A recompile: pipelines and allocations (a hitch) | Axes, graph pins, `ls_extent`, `Enable`, declarations |
| **Frame** | Render scale, a sample count under its ceiling, LOD bias, step counts | The governor, every frame | Zero | Params (`Set<T>`), `SetRenderScale`, `g_LoomFrame` |
| **Presentation** | Pacing mode, cadence, VRR ceiling, latency limit | The menu (and the display) | A `FramePacer::Configure`; a present mode change in place | `FramePacerSettings`, `Swapchain` |

The toolchain can **derive** the binding time of a shader knob. An axis is structural. A Params field is per frame.
`ls_*` size expressions read only axes and constants, so a frame knob cannot size a resource: that holds by
construction today. So a shader annotation never needs to state the binding time.

## 4. The pattern: a ceiling with a value under it

Most scalable features have the same shape:

- **a structural ceiling,** which sets allocations and array sizes, chosen by the menu or the device profile;
- **a frame value** in `[floor, ceiling]`, moved every frame by the governor.

Examples:

- **Dynamic resolution.** Loom has it in this shape already (step 7, `TargetExtents.hpp`): an `OfTarget` image's
  declared scale sets the allocation (structural), and `Graph::SetRenderScale(target, scale)` with `0 < scale <= 1`
  sets the render extent (frame). A render scale change makes no image again. `g_LoomFrame` gives every shader the
  target, allocation and render extents.
- **A sample count.** The axis `MAX_SAMPLES` in `{8, 16, 32}` sizes the arrays; a Params field
  `samples` in `[1, MAX_SAMPLES]` runs the loop.
- **A static knob** is the case where floor equals ceiling. **A pure technique swap** has no frame value.

The shader author chooses the shape. Lodestone's rule (USAGE 1.4) already says when a value must be an axis: when it
changes a loop count that must fold, an array size, a workgroup size, a resource set or a capability. A knob that the
governor must drive must be a uniform, with an axis ceiling where the code needs a static bound. This is a real
trade-off per knob (folded code against a governable value), and the pattern makes it visible.

## 5. Three roles

UE mixes these. Keep them apart.

1. **Knob.** Declared where its validity is known:
   - in the shader, for shader data (section 9, L1);
   - in the C++ module, for CPU knobs (draw distance, particle budget, streaming pool size);
   - by Loom and the pacer, for their own knobs (render scale, pacing).
   A knob has a typed key and a domain: notches (axis values, enum cases) or a range.
2. **Setting and preset.** Authored data in a text file that diffs. A transform maps "Shadows: High" to knob values:
   notches for structural knobs, `[floor, ceiling]` bounds for frame knobs, and the pacing settings. This is the
   authoring/runtime split applied to settings: the menu's shape is never the runtime shape.
3. **Governor.** A closed loop against a frame budget. It moves frame knobs only, and only inside the bounds that the
   menu set. Dynamic resolution is the governor's first knob, not a separate system.

**The governor never starts a recompile.** At most it suggests a lower preset after misses that last, and the user or
a load screen applies it. A governor that recompiles during play causes the hitch that the system exists to remove.

## 6. What the infrastructure already gives

- **A graph pin is a structural setting.** Lodestone shares an axis across modules when the name, kind and values
  agree. A shared `ShadowQuality` enum axis plus one `graph.Pin` reaches every module that declares it. LM206 catches
  a pin that no module declares.
- **A setting can never ask for a missing shader.** No runtime compiler exists, and the policy file's `CookValues`
  sets the notches that ship for each target. The menu can read its choices from the manifest: wgsl offers only the
  notches cooked for wgsl.
- **The menu can show the VRAM cost of a choice before it applies.** Compile needs no device, and Size computes the
  bytes of every resource. Compile with the candidate pins, then sum the bytes (`OfTarget` images at the current
  allocation). Aliasing makes the number tighter later.
- **Applying a structural setting is a hot reload with other pins.** Q2: a structural change is an explicit
  recompile. R10: Realize keeps the keys that did not change. One mechanism serves both.
- **Cost traces to passes.** Loom knows which passes bind which Params key and which axes each pass resolved.
  `PassTimestamps::On` and `Graph::LatestTimings()` give per-pass GPU times. So the governor can see "pass X costs
  2.1 ms and reads knobs A and B". UE's DRS sees one number.
- **The budget comes from the pacer.** `FramePacer` knows the mode, the minimum frame interval and the latency limit
  (section 7.1).
- **Tests stay linear.** Compile (no GPU) every preset × every path on CI: that catches LM401, LM302 and the like when
  an extent or a technique changes. GPU tests per preset. Each frame knob at its floor and at its ceiling
  (`capture_diff` exists).
- **Calibration by sweep.** AgentTools `set`, `get` and `gpu_timings`, with `scripts/profiler`, can sweep each knob
  and store cost curves in SQLite. The menu then shows numbers ("+1.3 ms on this GPU"), not adjectives.

## 7. The governor

### 7.1 The budget depends on the pacing mode

The pacing mode decides what a miss costs, so it decides the budget's shape:

| Pacing mode | What a miss costs | Budget |
|---|---|---|
| `FixedCadence` | Judder: a hard deadline | `1 / CadenceHz` minus headroom; the governor must stay under it |
| `VrrCeiling` | A slower frame inside the VRR window: soft | Aim at the ceiling interval; the hard edge is the bottom of the VRR range (below it, frame doubling) |
| `Uncapped` | Nothing fixed | A target rate that the user chooses, or no governor |

`MaxFramesToDisplay` (the latency limit) changes how much of a frame the CPU and GPU can overlap, so the governor
reads the measured interval, not a model of it.

### 7.2 What it reads, and what it decides

- **Which side is the bottleneck.** GPU time (from the timestamps) against the frame interval. When the CPU is the
  bottleneck, a lower render scale gains nothing: cut CPU knobs, or nothing.
- **An ordered ladder of knobs.** The settings file gives the order: which knob to cut first for the least visible
  loss. Render scale is usually not first: a step count in a volumetric pass can cost less to see.
- **Hysteresis.** Cut fast, restore slowly, and never restore into a value that missed in the last N seconds.
- **Cost per knob.** Offline sweep curves first (section 6). An online estimate from the timestamps later, used only by
  the governor.

### 7.3 Where it runs

On the frame thread, between the pacer's `WaitForFrameStart` and `loom.Tick`, as a pure step: last frame's timings
and intervals in, knob values out (`Set<T>`, `SetRenderScale`). Pure means it is tested with recorded timings and no
GPU, like `DecideRuns`. No locks.

## 8. The settings file and its validator

- A text file (TOML or JSON, to decide) with the settings, their presets, the governor ladder and the bounds.
- The validator runs in the content pipeline, never in shipped runtime code:
  - each preset value lies in its knob's domain;
  - each notch it names is cooked for the target;
  - each frame knob's bounds lie inside its domain, and under its ceiling at every ceiling notch that the preset can
    meet;
  - every knob the ladder names exists, and is a frame knob.
- Device profiles (a preset chosen from the device) are presets with a selection rule. They read the enabled set,
  never the physical device.

## 9. Requests (local to this draft for now)

**Do not copy these to `Lodestone/docs/diamonddogs-requests.md` or to Loom's handbook until the author says so.**

### Lodestone

| # | Request | Why |
|---|---|---|
| L1 | A domain on Params fields (entry point `uniform` parameters and uniform struct members), for example `[ls_knob_range("1", "MAX_SAMPLES")]`, with string expressions as in `ls_extent`. The manifest records the range per variant. | The shader knows the valid range (a loop bound must not pass a groupshared array). Expressions over axes let the cook prove that the range top equals the ceiling in every variant. Today `ls_resource_tags` exists only on resources, and knobs are mostly Params fields and axes. |
| L2 | Only the domain goes in the shader, never the policy (menu, presets, ladder). | A tuning pass must not change the cook. |
| L3 | (Maybe) a way to mark an axis as a scalability knob, or to name the setting it belongs to. | Axes already carry a domain and a kind (`Tuning`, `Technique`). This may need nothing new: a graph pin on a shared axis may be enough. Decide after the first real setting. |

### Loom

| # | Request | Why |
|---|---|---|
| G1 | A knob view of the compiled graph: for each Params key and each resolved axis, the passes that read it. | Cost attribution: the governor and the menu join this with `LatestTimings()`. |
| G2 | Compile with candidate pins and report the bytes per resource (and the sum), with no device. | The VRAM column in the menu. Size has the numbers today; this is a query, not new work. |
| G3 | Dispatches over a render-scaled image: decide whether a `DispatchThreadsOver` an `OfTarget` image dispatches over the allocation (the shader tests the render extent from `g_LoomFrame`) or over the render extent. | At render scale 0.5, a dispatch over the allocation does four times the needed groups unless each group exits early. Group counts per Tick from the render extent remove that cost. |
| G4 | Render scale above 1 (supersampling): today the ceiling is each `OfTarget` image's declared scale, and `SetRenderScale` takes `scale <= 1`. Decide whether the ceiling is stated as that declared scale (so the menu sets it, structurally). | It fits the ceiling pattern (section 4) with no new runtime path. |
| G5 | History across a render scale change: a pass that reprojects history must know last frame's render extent. | `g_LoomFrame` has this frame's extents only. Last frame's must come from somewhere, or TAA smears when the governor moves. |

## 10. WebGPU

The core (knobs, settings, validator, governor as a pure step) needs nothing from WebGPU. Two parts wait for it:

- per-pass timings on WebGPU (timestamp queries are optional there);
- moving profiling data off an Android device over ADB to the calibration store.

The governor must work with **no per-pass timings**: frame intervals alone, with render scale as the only knob. That
is the floor of the design, and every platform reaches it.

## 11. Forks for the author (recommendation first)

1. **Where the policy lives.** Recommended: domains in shaders and C++, presets and the ladder in a separate settings
   file that the content pipeline validates. Other: everything in shader tags (simpler, but tuning changes the cook).
2. **Can the governor touch structural knobs?** Recommended: no. It suggests, and applies only at a load screen or
   with the user's yes.
3. **Dynamic resolution in Loom or beside it?** Recommended: in Loom, as now (`SetRenderScale`, `TargetExtents`). G3
   and G5 finish it. The governor only calls the hook.
4. **Cost numbers: offline sweeps or online estimates?** Recommended: offline sweeps first (deterministic, the agent
   tools exist), then an online estimate for the governor only.
5. **The settings file format.** Recommended: TOML, like Lodestone's policy file, so one person reads one syntax for
   both. JSON fits the boot config better; decide with the content compiler's format choice.

## 12. A first slice (when she wants one)

1. One frame knob end to end: render scale, driven by a governor step that reads frame intervals only, against
   `VrrCeiling` and `FixedCadence`, in `LoomTriangleTest` or OceanFft. Tests with recorded intervals, no GPU.
2. One structural setting: a shared enum axis in OceanFft's cook, applied by graph pin and recompile, with the VRAM
   number from G2.
3. One sweep: the render scale cost curve on the 4080 through the agent tools (check that the GPU is idle first).

## 13. Log

- 2026-11-24: first draft, from the design talk. She approved writing it as a draft, with the requests kept local.
  She noted that binding time matches Lodestone's split of axes by when they become concrete, that Loom now exposes
  a render scale, that presentation has VRR and pacing, and that WebGPU profiling (over ADB) comes later.
