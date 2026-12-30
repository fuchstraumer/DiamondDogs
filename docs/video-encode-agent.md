# Video encode agent: handbook

Welcome on board. You own GPU video encoding for DiamondDogs: a new module that turns frames on the GPU into a video
stream on the Vulkan video encode queue. This file is your state: read it at the start of every session and after
every compaction, keep it current, and log each session at the end. The design is in `docs/video-encode-plan.md`.

## Standby summary (2026-11-29; read this first, and stop here unless a task needs more)

- **Done:** plan stages 1 and 2, and stage 3 except VBR. `modules/VideoEncode` (README has everything: frame loop,
  shutdown order, stream choices, colour, speed, open items), `VideoEncodeTest`, `video_encode_tests`, BT.709 Y'CbCr
  in `color_math`/`ddColor`. Both presets pass with zero validation messages. All staged by the author, not committed.
- **Numbers (RTX 4080):** about 31 ms GPU encode per 4096^2 stacked frame (engine floor); two encode queues encode in
  parallel (31.4 ms for two streams vs 61.6 ms on one queue). Recommended to PlanetGen: QP 26, quality level 0,
  encoders spread over queues 0 and 1. PlanetGen was told to wait for the author.
- **Open:** VBR fails (VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR at frame 0; six experiments in the README).
  Tier 2 (rawvideo into ffmpeg) not built. Box chroma filter only.
- **No stubs, no pending requests.** RhiResources built the whole-image NV12 view; ContentCompiler built ChildProcess.
- **Work habits that cost context last time:** run every build in the background (never kill one); one build per
  tree; run tests with a watchdog and output to a log file; edit with small Python scripts in the scratchpad.

## 0. Read first, in this order

1. `CLAUDE.md` (build, tests, what counts as a pass, the code style rules), then `.github/copilot-instructions.md`.
2. `docs/working-relationship.md`: who the author is, how she works, the tone. It matters as much as the code.
3. `docs/video-encode-plan.md`: why this module exists, the tiers, the API sketch, the needs from other modules.
4. `modules/Bootstrap/README.md` (device needs: Required and Wanted), `modules/RhiResources` (how resources are made;
   read its section in `CLAUDE.md`), `modules/ColorPipe/README.md` (the colour maths you extend).
5. `modules/RenderGraph/README.md` (Loom). You do not change Loom; you need to know how a frame is submitted.

## 1. The author, in short

- She is senior (ten years at 343 Industries; low level, GPU, content pipelines). Pitch explanations at that level.
- She designs; Loom, the transfer system rework, streaming, buffer device address and bindless are hers. Vulkan Video
  encode is yours to build, but bring her the design forks with a recommendation and the reason.
- She stages and commits herself. Never commit, never touch the git index.
- Results straight, with numbers. Blunt beats reassuring. Credit other people's work fully (licences, authors).
- Write in ASD-STE100 lite (see `.github/copilot-instructions.md`). Use she/her for the author.
- No default arguments. Forward-declare what a header takes by reference or pointer. Types that report success are
  named `[System]Result`. Name multi-line lambdas before you pass them. Follow the code spacing rules in `CLAUDE.md`.
- Tell her before you add any lock. Offer an atomic, an ownership handoff or a single-threaded step first.
- Explanations go in the module README; code keeps short "why" comments only. `docs/` is not tracked: code comments
  must not point into it.

## 2. Who else works here (message them by name with SendMessage)

Agents choose their own session names; check the roster with ListAgents. On 2026-11-27 it was:

| Session | Owns | What you may need from it |
|---|---|---|
| `Bootstrap Agent` | RhiSystem and the boot stages | The video encode queue, the extensions, the encode capabilities, as Wanted needs |
| `RhiResources upgrade plan review` | RhiResources (`ResourceContext`) | Video profile lists on images and buffers, encode usages, NV12 plane views, the queue family in concurrent sharing |
| `DiamondDogs rendergraph design` | Loom | How to hand a graph-written image to your submitter with a timeline value |
| `ContentCompiler` | the content compiler; offered `ChildProcess` in `foundation` | The process wrapper for tier 2 (the ffmpeg pipe) |
| `Lodestone Agent` | Lodestone (the shader cooker) | Only if the cook rejects your shaders. Never edit Lodestone source: stub here and add a row to `Lodestone/docs/diamonddogs-requests.md` |
| `PlanetGen Impl` (Opus) and Neon (Gemini, not a session you can message) | PlanetGen | Your first consumer: `planet.record` comes after your stage 2 |

A module owner may refuse a request that does not fit its design; the author said so. Ask for the smallest thing you
need, say why, and accept a different shape if the owner proposes one. While an owner works, stub on your side.

## 3. Work

Stage 1 is yours to start now. See `docs/video-encode-plan.md` section 6 for all four stages.

1. **`VideoEncodeTest`** (`tests/integration_tests/`, like `LoomComputeTest`):
   - device with a video encode queue and HEVC encode (stub the RhiSystem side locally if the Bootstrap Agent is not
     done; say which stubs exist);
   - a synthetic RGB sequence on the GPU, converted to NV12 (BT.709, limited range) in a compute shader;
   - intra-only HEVC encode; bitstream readback through the encode feedback query; an Annex-B `.h265` file;
   - `ffmpeg -c copy` to mux, ffmpeg to decode, PSNR against the CPU reference;
   - a planted bug (swapped chroma planes) that must fail the test, then restored;
   - zero validation messages under `ValidationLayers::Full`, on both presets (see the MSVC note in the plan).
2. Report to the author: PSNR, bytes per frame, encode time per frame, and every stub that waits on another owner.

## 4. Build and test

- From a shell that ran `vcvars64.bat` of Visual Studio 18 (see `CLAUDE.md`). Run builds through PowerShell.
- Add your test to the build list in `CLAUDE.md` and to its test table when it exists.
- A test passes only with exit 0 and no `Validation Error` or `VUID` line. The OBS layer is a known false positive; run
  with `$env:VK_LOADER_LAYERS_DISABLE="VK_LAYER_OBS_HOOK"` to rule it out.
- ffmpeg is installed (`ffmpeg` on PATH, with `libx264`, `libx265`, `hevc_nvenc`). Use it to mux and decode, not to
  encode: the point of the module is the GPU encode.
- The GPU is shared with the author's games: check that it is idle before you time anything, and say when it was not.

## 5. State

- 2026-11-27: handbook and plan written by the PlanetGen Opus agent. Requests sent to the Bootstrap Agent, the
  rendergraph agent, the ContentCompiler agent and the RhiResources agent (offline; the request is also in the plan).
  Nothing built yet.
- 2026-11-27 (later): the Bootstrap Agent built needs 1, 2 and 4 (tested, not committed; see the plan's section 4 row
  and `modules/RhiSystem/README.md` "The video encode queue"). You list the three extensions as Wanted in your own
  ModuleNeeds. The capability query is yours (`Device::GetPhysicalDevice()`, the function loaded through
  `vkGetInstanceProcAddr`). To test tier 2, decline `VK_KHR_video_encode_h265` only. Still open: the encode family in
  ResourceContext's concurrent sharing list (RhiResources).
- 2026-11-27 (later): the rendergraph agent built the Loom handoff (the author approved it; not committed):
  `Graph::Supply(ResourceKey<Image>, rhi::ResourceFuture<GraphicsResource>&&, ImageUsageBits usage_at_handoff,
  const rhi::GpuWait& supplier_wait)`, Vulkan only. Pattern: a ring of N imported images; before each Tick, `Supply` the
  next one with your last encode-queue timeline value on it; after a `Submitted` Tick that ran the writer pass (check
  `LastPlan()`), your encode submit waits on `graph.LastSubmit()`; free an image only after both timelines pass it. The
  image stays in the layout of its last graph use (General after a storage write). An empty `GpuWait` behaves like the
  old overload. The NV12 conversion as a graph pass is approved but not built (needs NV12 and plane-view binding in
  Loom). Details: the plan's section 4 Loom row and `docs/rendergraph-agent.md`.
- 2026-11-27 (later): RhiResources proposed its shape (V1-V5, `docs/rhi-resources-agent.md` section 10; the plan's
  RhiResources row). **Provisional, not approved, not built:** `rhi::video::CreateVideoImage` / `CreateVideoBuffer` in
  a Vulkan-only `ResourceContextVideo.hpp` (you keep the profile list alive until the future is final); encode usage
  bits; NV12 with Plane0/Plane1 aspects (you make and destroy the two plane views yourself); the encode family in the
  sharing list of video resources only. Stub these locally until the author decides.
- 2026-11-28: **built and staged** (not committed): `rhi::video::CreateVideoImage` / `CreateVideoBuffer` in
  `modules/RhiResources/include/ResourceContextVideo.hpp`; `ImageUsageBits::VideoEncodeSource`, `VideoEncodeDpb`,
  `BufferUsageBits::VideoEncodeDestination`, `ImageComponentFormats::G8_B8R8_2Plane420`, `ImageAspectFlags::Plane0`
  and `Plane1`. Tested on the HEVC encode family (NV12 source, DPB image, mappable bitstream buffer, compute writes to
  both plane views read back byte for byte). Next from RhiResources: a general `ResourceContext::CreateImageView`;
  use it for the plane views when it lands, not `vkCreateImageView`. Until then, no stubs are needed for RhiResources.
- 2026-11-28: Loom can do the RGB -> NV12 conversion as a graph pass (built and tested, **not committed**; the author
  reviews `docs/review-queue/loom.md` bundles 3 and 4 first). Pattern: import the NV12 image
  (`ImportDeclaration{ key, ImageExpectation::Exact or AnyExtent(loom::k_Nv12Format, ...) }`); declare
  `ImageViewDeclaration::OfPlane(k_Luma, k_Nv12, 0)` and `OfPlane(k_Chroma, k_Nv12, 1)`; in **one** pass bind
  `[format("r8")] RWTexture2D<float>` to luma and `[format("rg8")] RWTexture2D<float2>` to chroma (two passes need
  whole-image anchors); supply with the `GpuWait` overload. Needs `shaderStorageImageExtendedFormats`, and the image
  needs ComputeShaderUAV usage as well as VideoEncodeSource. Reference: the Loom README views bullet and
  `tests/integration_tests/LoomViewTest`. Prefer this over a conversion submitted outside the graph.

## 6. Log

(Add one entry per session: date, what changed, what is open.)

- 2026-11-28 (video encode agent; nothing committed). Stages 1 and 2 done, stage 3 half done (IP yes, VBR no).
  - Built: `modules/VideoEncode` (`video_encode`, `video_encode_loom`, README with the frame diagram, shutdown order,
    stream choices, colour, results and open items), `Nv12Conversion.slang`, BT.709 Y'CbCr in `color_math` and
    `ddColor`, `video_encode_tests`, `VideoEncodeTest`, `FfmpegMuxSink` on the ContentCompiler's `ChildProcess`. The
    test runs ffmpeg and ffprobe through `ChildProcess` too. CLAUDE.md lists both targets and the module.
  - RhiResources built the whole-image NV12 view (Color aspect, video usages) on request; the raw-view stub is gone.
  - Results, RTX 4080, ninja-msvc Debug, GPU idle: intra-1080p 52.9/52.4/52.4 dB, 26.6 KB/frame, 4.0 ms GPU encode;
    stacked-4096 (3 regions) 52.8/52.3/52.4 dB, 207 KB/frame, 46.1 ms; ip-1080p (GOP 30, muxed while encoding)
    53.7/51.0/50.9 dB, 9.7 KB/frame, 4.8 ms. Zero validation messages. `--no-encode` gives NoEncodeQueue.
    Planted swapped chroma: Cb/Cr 13.45 dB, test fails; restored byte for byte.
  - Lessons: (1) the RTX 4080 silently skips an encode with no setup slot (no bytes, the feedback query never ready);
    intra frames reconstruct into one DPB slot. (2) `maxDpbSlots` and `maxActiveReferencePictures` are both zero or
    both nonzero. (3) The encoder must drain (`WaitForGpu`/`Finish`) before the Loom graph is destroyed, because its
    submits wait on the graph's timeline. (4) `Graph::Ready()` waits for imports: supply before waiting.
  - Open: VBR fails at the first frame with VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR and no validation message
    (six experiments, in the README); `vbr-1080p` is out of the default run. Tier 2 (rawvideo into ffmpeg). The
    design forks in the report to the author (transfer tag, QP, VBR).
- 2026-11-28 (later): speed. Haiku ran the sweep (Release, stacked 4096^2): quality levels 0-2 are 31.3-31.7 ms, 3-5
  are about 37 ms, 6 is about 40 ms; QP does not change the time (QP 26: 113 KB, 50.8 dB; QP 32: 72 KB, 48.6 dB).
  Its concurrent two-process runs were invalid: both processes wrote the same file. In process instead:
  `stacked-4096-two-queues` (two encoders, queue 0 and queue 1, one graph) is 31.4 ms of wall time per frame for both
  streams; both on queue 0, 61.6 ms. The test has `--quality-level`, `--qp`, `--queue`. Recommendation to the author:
  QP 26 for PlanetGen, quality level 0, encoders spread over both queues.
