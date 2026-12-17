# Debug views and G-buffer capture for agent tools: a proposal

Written 2026-11-07 by the tools agent, at her request ("think about how we could add basic hooks"). This is a proposal,
not a decision. The render graph and Lodestone designs are hers, so stages 3 to 5 need her answers before any code.

## What exists today

- **Final-image capture** (built 2026-11-07): `capture.screen`, `capture.region`, `capture.pixel`. These copy the
  swapchain image after the composite. `FrameCapture` can copy any image, not only the swapchain: a `CaptureSource` has the
  image, its layout, the stage and access of its last write, and its encoding.
- **Runtime debug modes** in `OceanFft`: `surfaceDebugMode` (11 names in `SurfaceDebugModeNames`), `atmosphereDebugMode`
  (10), and `ssrDebugMode`. Each is an integer in the view constants, so the shipping shader branches on it each frame.
  Scripts reach them through `surf_debug`, `atmos_debug` and `ssr_debug`. Tools cannot reach them yet.
- **G-buffer targets** in `OceanScene`: `gbufferNormalSigma`, `gbufferNormalSigmaFiltered`, `gbufferFoamSss`,
  `gbufferMotionFoam`, plus the HDR scene target and depth. `FrameCapture` converts only color formats (RGBA8, BGRA8,
  A2B10G10R10, RGBA16F) to sRGB PNG. It has no path for data such as normals, motion vectors or depth.
- **Lodestone tags:** `[ls_resource_tags(...)]` on a shader resource is stored in the manifest and is not interpreted.
  "Roles are interpreted, tags are not. A tag is stored and read by the renderer." This is a label that the renderer can
  read without a new Lodestone feature.
- **Loom anchors:** named points that do no work. A module publishes them (`GBuffer.Resolved`), and others insert work
  `After` or `Before` them. Loom also owns copies and readback ("copies, readback, and render attachments belong to the
  graph"), and `Explain()` has a JSON form for agents. `OceanFft` does not record through Loom yet.

## Proposed stages

Each stage is useful alone, and each later stage replaces part of an earlier one.

### Stage 1: the runtime debug modes as tools (no new design)

Expose the three existing modes through the registry, for example a `debug.view` command with `Surface`, `Atmosphere`
and `Ssr` fields, and a reply that lists the active mode names. An agent then switches a mode, waits a frame, and calls
`capture.screen`. This costs about an hour, it changes no shader, and it works today. **Recommended now.** The mode names
already exist in `SceneCommands.cpp`, so the descriptor can use them as enum cases, and a typo gets a suggestion.

**Built 2026-11-07:** `debug.view` with `Surface`, `Atmosphere` and `Ssr` mode names. The views go through the HDR composite
and the tonemapper, so the colors are not raw values: the normal view looks washed-out cyan, not `n * 0.5 + 0.5`. They show
where something happens. Stage 2 is for exact values.

### Stage 2: capture of named intermediate targets (hand-registered)

`capture.target {Name, Visualize}` copies one intermediate image at a fixed point in the frame, after the deferred resolve.
`OceanScene` registers its targets in a small table: the name, the image, the layout and last access at that point, and
how to show the values.

Data needs two outputs, because a PNG loses it:

- **Raw:** a `.bin` of the texels with a JSON header (format, size, channel names). The values stay exact. A numpy script
  reads it in three lines.
- **Visualized:** a PNG with a declared mapping, for example normals as `rgb * 0.5 + 0.5`, motion scaled into a range, depth
  as linearized grey. The mapping goes in the reply, so an agent knows what a color means.

The pixel command extends the same way: `capture.target_pixel {Name, X, Y}` returns the raw channels.

Cost: a format table in `FrameCapture` (RG16F, R32F, D32 and the G-buffer formats), and a copy point that runs after the
resolve. It is hand-wired, so each new target is a line in a table.

**Built 2026-11-07, at her request ("free to move on to stage 2"),** with three changes from this plan:

- The copy point is the end of the frame, after the composite, not after the resolve. Every target then holds this
  frame's final values, the exposure buffer included, and the copy needs only one place in the frame.
- The engine writes only the `.bin`. The reply carries the header (dtype, shape, channel names, the doc, a scale and bias
  per channel), and the sidecar's `capture_target` writes the `.json` header, the statistics and the picture. The
  engine states facts, and the sidecar draws.
- No `target_pixel` command: `capture_target` reads any texel from the `.bin` (`pixel_x`, `pixel_y`).

12 targets: `scene`, `hdr_lighting`, `normal_sigma`, `normal_sigma_filtered`, `foam_sss`, `motion_foam`, `seabed_color`,
`ocean_depth`, `seabed_depth`, `hiz`, and the buffers `exposure_state` and `exposure_ev`. `FrameCapture` gained a `Raw`
output, a depth aspect, buffer sources, and the stages that wait after the copy. Every captured image has transfer source
usage now, in every build. Found while building it: no pass reads `hiz`, so Loom's dead-write warning will flag it.

### Stage 3: Lodestone tags in place of the table (needs her answer)

Tag the G-buffer bindings in the resolve shader, for example `[ls_resource_tags("debug_view")]` on `NormalSigma`. The tool
surface reads the cooked manifest, finds every resource that carries the tag, and lists it under its reflected name. A
new target then needs only a tag in the shader, and the name can never differ from the shader's.

Open question for her: a tag is on a *binding* (a resource that a pass reads). A render target that no later pass samples
has no binding to tag. Is that acceptable (an untagged target is not viewable), or should the graph own the list
(stage 4)?

### Stage 4: a capture tap in Loom (her design, after Loom drives OceanFft)

A tap is a node that reads one resource `After` an anchor, and that the graph turns into a copy and a readback. The
graph already places barriers and owns readback, so the tap needs no hand-written layout or stage. With `Explain()` in
JSON, a tool can list the passes, anchors and resources of the frame, and the agent picks one:

```text
render.explain            -> passes, anchors, resources, with names and source locations
render.capture {Resource, After}
```

The dead-write and orphan warnings (Q3f) must count a tap as a reader only while it exists. Otherwise a target that only
a tap reads is dead without it, and alive with it, and the warning changes between runs.

### Stage 5: debug variants in place of runtime branches (her design)

Move the runtime debug modes to a Lodestone axis, so that the shipping variant has no debug branch. This follows her rule
that a validator costs nothing in shipped runtime code. The tool selects the debug variant through
`rhi::ShaderLibrary`. Costs to weigh: a pipeline change on the first use of a view, and more cooked variants (see
Lodestone `docs/permutation-explosion-plans.md`). An axis that only debug builds cook would keep the release bundle the
same size.

## Recommendation

Do stage 1 now, because it is small and needs no design. Do stage 2 when an agent first needs a G-buffer layer. Treat stages 3 to 5 as
questions for her, in that order. Stage 4 waits for Loom to record `OceanFft`.
