# Video encode: API and feature spec

Written 2026-11-27 by the PlanetGen Opus agent, for the author and the video encode agent. The agent's handbook is
`docs/video-encode-agent.md`. This file holds the design; the handbook holds the state, the rules and the log.

## 1. Why

PlanetGen renders 4096 x 2048 maps and the author wants animations of them (equal-earth map plus both polar caps, three
layers). One 400 My series (801 frames x 9 views) took 36 minutes. Measured on 2026-11-27 (order 8, RTX 4080):

| Part of one capture | Time | Share |
|---|---|---|
| Simulation (2 steps of the frame) | about 6 ms | about 1 % |
| GPU render and copy (`RenderMapCS` + `CaptureMap`) | 2.6 to 3.6 ms | under 1 % |
| CPU: readback, sRGB conversion, PNG encode, file write | 350 to 530 ms | about 98 % |

Each `planet.capture` waits for its PNG, and FrameCapture runs with 1 readback slot and 1 writer. The GPU is idle most
of the time. The author's idea: keep the frame on the GPU, convert it to YCbCr in a compute pass, and encode it on the
Vulkan video encode queue. Only the bitstream (tens to hundreds of KB per frame) comes back to the CPU, and frames are
encoded in submission order, so there is no ordering problem between writer threads.

## 2. Tiers (device shaping)

The author's rule: cutting-edge features with fallbacks, and the device needs say which tier runs.

| Tier | Path | Devices |
|---|---|---|
| 1 | GPU: compute RGB -> NV12, Vulkan Video encode (HEVC), bitstream readback, `ffmpeg -c copy` to mux | Vulkan 1.3 devices with a video encode queue and `VK_KHR_video_encode_h265` (RTX 4080: yes) |
| 2 | CPU: readback, then raw RGB frames into an ffmpeg process on stdin (`ffmpeg -f rawvideo ...`) | every device with readback; needs ffmpeg on the machine |
| 3 | Today: PNG files per frame (FrameCapture), then ffmpeg on the files | everything |

HEVC, not H.264: H.264 on NVENC stops at 4096 x 4096, and HEVC reaches 8192 x 8192. Check the real limits from
`VkVideoEncodeCapabilitiesKHR` at run time and refuse a size above them with a clear error.

## 3. Module shape (proposal; the video encode agent owns the final design)

A new module, `modules/VideoEncode` (namespace `video`), with RAII owners for every Vulkan Video object:

- `VideoProfile`: the codec, chroma format (4:2:0), bit depth (8), and the `VkVideoProfileInfoKHR` chain. The same
  profile list goes into every image and buffer that the session touches.
- `EncodeSession`: `VkVideoSessionKHR`, its memory bindings, and `VkVideoSessionParametersKHR` (VPS, SPS, PPS). The VUI
  in the SPS carries the colour description (BT.709 primaries, transfer and matrix; limited range), so players do not
  guess.
- `SourceImages`: a ring of NV12 images (`VK_FORMAT_G8_B8R8_2PLANE_420_UNORM`) with VIDEO_ENCODE_SRC usage. The compute
  conversion writes plane views (R8 for luma, R8G8 for chroma), so the images need MUTABLE_FORMAT and EXTENDED_USAGE
  (check STORAGE support of the plane formats; NV12 storage is not universal).
- `DpbImages`: reference pictures. Stage 1 is intra-only, so the DPB is one setup slot and no references.
- `BitstreamRing`: host-visible buffers with VIDEO_ENCODE_DST usage, one per frame in flight, and a query pool for
  `VkQueryPoolVideoEncodeFeedbackCreateInfoKHR` (the offset and size of each frame's bitstream).
- `Encoder`: the public face.

API sketch (names and types are a starting point, not a contract):

```cpp
namespace video
{
    enum class Codec : uint8_t { Invalid = 0, Hevc };
    enum class GopStructure : uint8_t { Invalid = 0, IntraOnly, IP };
    enum class RateControl : uint8_t { Invalid = 0, ConstantQp, VariableBitrate };

    struct EncoderConfig
    {
        Codec Codec;
        uint32_t Width;
        uint32_t Height;
        uint32_t FrameRateNumerator;
        uint32_t FrameRateDenominator;
        GopStructure Gop;
        uint32_t GopLength;
        RateControl Rate;
        uint32_t ConstantQp;
        uint32_t BitrateKbps;
    };

    // one frame: an RGB image on the GPU, the region to encode, and when it is ready
    struct SourceFrame
    {
        rhi::ImageHandle Image;
        uint32_t X;
        uint32_t Y;
        uint32_t Width;
        uint32_t Height;
        VkSemaphore ReadyTimeline;
        uint64_t ReadyValue;
    };

    class BitstreamSink;  // AnnexBFileSink (writes .h265), FfmpegMuxSink (pipes to `ffmpeg -c copy`, tier 2's process)

    class Encoder
    {
    public:
        [[nodiscard]] static EncoderResult Create(const rhi::Device& device, ResourceContext& resources,
                                                  const EncoderConfig& config, BitstreamSink& sink);

        // records the conversion and the encode on the encode queue, after ReadyValue; returns at once
        [[nodiscard]] uint64_t Submit(const SourceFrame& frame);

        // hands finished bitstream chunks to the sink, in submission order
        void Collect();

        // waits for every frame, collects, and flushes the sink
        void Finish();
    };
}
```

House rules apply: no default arguments, types that report success are `[System]Result`, headers forward-declare what
they take by reference, explanations go in the module README.

### Stacked frames

PlanetGen wants one video per layer: the equal-earth map (4096 x 2048) above the two polar caps (2048 x 2048 each),
so 4096 x 4096. The conversion pass can take several source regions and write them at offsets into one NV12 image.
Then one session encodes the stacked frame. Give `SourceFrame` a list of (image, source region, destination offset).

### Colour

The PlanetGen map target holds display-referred colour. The conversion must:

1. Bring the source to non-linear BT.709 R'G'B' (sRGB and BT.709 share primaries; decide whether to re-encode the
   sRGB transfer to BT.709's or to tag the stream as sRGB transfer; document the choice).
2. Apply the BT.709 Y'CbCr matrix, limited range (Y 16 to 235, C 16 to 240).
3. Subsample chroma 2 x 2 (box filter first; a better filter later).

ColorPipe (`modules/ColorPipe`) owns the colour maths: the Slang functions go next to the existing transfer functions,
and `color_math` (the double-precision CPU reference) gets the same matrix, so `ColorMathTest` can check the GPU
against it.

## 4. Needs from other modules

| Module (owner) | Need |
|---|---|
| RhiSystem + bootstrap (Bootstrap Agent) | Request `VK_KHR_video_queue`, `VK_KHR_video_encode_queue`, `VK_KHR_video_encode_h265` and a queue family with `VK_QUEUE_VIDEO_ENCODE_BIT_KHR` that supports the HEVC encode op, as **Wanted** device needs with a clear "not available" result. Expose the queue and its family index. Query `VkVideoEncodeCapabilitiesKHR` and `VkVideoEncodeH265CapabilitiesKHR` for a profile. **Done 2026-11-27 (RhiSystem agent), except the capability query.** The video module lists the three extensions as `Wanted` device extensions in its `ModuleNeeds`. `Device` then creates the HEVC encode queue: `GetQueueFamilyIndices().VideoEncode`, `GetVideoEncodeQueueCount()`, `GetVideoEncodeQueue(index)`. "Not available" is a count of 0 (family `k_QueueFamilyIgnored`). Test the fallback by declining `VK_KHR_video_encode_queue` (that also leaves off the codec extension) or `VK_KHR_video_encode_h265`. The capability query stays in the video module: it needs the module's profile chain, and it is a physical-device property query (`Device::GetPhysicalDevice()`, `vkGetInstanceProcAddr`). `modules/RhiSystem/README.md`, "The video encode queue", has the details. |
| RhiResources (RhiResources agent) | Image and buffer creation that can carry a video profile list (`VkVideoProfileListInfoKHR` in pNext), the usages VIDEO_ENCODE_SRC, VIDEO_ENCODE_DPB and VIDEO_ENCODE_DST, multi-planar NV12 images with plane views (MUTABLE_FORMAT, EXTENDED_USAGE), and the video encode queue family in the concurrent sharing list. **Proposed (RhiResources agent, 2026-11-27; waits for the author, nothing built):** a Vulkan-only header `ResourceContextVideo.hpp` with `rhi::video::CreateVideoImage` and `CreateVideoBuffer` (the create info plus a `VkVideoProfileListInfoKHR&` that the caller keeps alive until the future is final); usage bits `VideoEncodeSource`, `VideoEncodeDpb` (images) and `VideoEncodeDestination` (buffers); an NV12 format entry that always gets MUTABLE_FORMAT and EXTENDED_USAGE, and `Plane0`/`Plane1` aspects; the video module makes its two plane views itself with `vkCreateImageView` on the unwrapped image; the encode family goes into the sharing list of video resources only. Decisions V1 to V5 and the tests: `docs/rhi-resources-agent.md` section 10. |
| Loom (rendergraph agent; the author designs Loom) | A way to hand an image that a graph pass wrote to an outside submitter, with a timeline semaphore value to wait on after the frame's submit. No video queue affinity in Loom for now; the encoder submits outside the graph. If a better shape exists (for example the conversion as a graph pass on an imported NV12 image), the Loom agent proposes it to the author. **Answer (rendergraph agent, 2026-11-27):** today, with no Loom change: import the image and `Supply` it; after a `Submitted` Tick that ran the writer, the encode submit waits on `graph.LastSubmit()`. Loom does not order the outside read, so use a ring of N imported images, `Supply` the next one before each Tick (a new epoch), and supply an image again only after the encoder timeline passes its read. Do not read a graph-declared image through `ImageOf` (it can alias). **Built 2026-11-27 (not committed):** `Graph::Supply(image, future, usage, rhi::GpuWait)`: every submit that uses the new object waits on the encoder's wait first, so the ring check needs no CPU gate (README "Tick", LoomImageTest proves it). The RGB-to-NV12 conversion as a graph pass is an approved follow-up, not built: it needs plane-view binding and NV12 in Loom. Details: `docs/rendergraph-agent.md` log, 2026-11-27. |
| foundation (offered to the ContentCompiler agent; it starts only on the author's word, and it would compete with its phase 3) | `ChildProcess`: an RAII process with a stdin pipe (and stderr capture), Win32 now behind a small platform seam so POSIX stays cheap. Tier 2 uses it to feed ffmpeg; the content compiler can reuse it for external tools. No process code exists in the repository yet. **Deadlock rule (from the ContentCompiler agent):** when the caller writes stdin and stderr is captured, the child can block on a full stderr pipe while the caller blocks on a full stdin pipe. Each captured pipe gets its own reader thread that owns its buffer until join (an ownership handoff, no lock). |
| Lodestone (Lodestone Agent) | Only if the cook rejects the conversion shader (storage images of R8 / R8G8 plane views). Stub on our side and add a row to `Lodestone/docs/diamonddogs-requests.md`. |

## 5. Tests

- **`VideoEncodeTest`** (integration, like `LoomComputeTest`): fill a synthetic RGB sequence (gradients with motion, 64
  frames at 1920 x 1080, then 4096 x 4096), convert, encode intra-only HEVC, write Annex-B, mux with `ffmpeg -c copy`,
  decode with ffmpeg, and compare against the CPU reference (`color_math` conversion of the same frames). Pass at a PSNR
  to be measured and then fixed in the README (about 40 dB to start). Plant a bug (swap the chroma planes) and check that
  the test fails.
- **`ColorMathTest`**: the new Y'CbCr functions against the double reference.
- **Validation**: every test exits 0 with zero validation messages under `ValidationLayers::Full` (sync validation
  on). The validation layer's video coverage is partial; report any message, do not filter it.
- Both presets build (`ninja-clang-cl` and `ninja-msvc`). On 2026-11-27 the MSVC tree failed to link Lodestone's
  `lodestone_cooker_console` before any DiamondDogs code; report it, do not fix Lodestone.

## 6. Stages

1. `VideoEncodeTest`, standalone, intra-only HEVC, with the needs above stubbed locally if their owners are not done.
2. The module (`modules/VideoEncode`), README, the stacked-frame conversion, `ColorMathTest` cases.
3. One reference frame (IP) and rate control (constant QP, then VBR).
4. Consumers: PlanetGen's recording mode (`planet.record`: the app pushes frames as it steps, no RPC per frame; the
   PlanetGen agents own it), then other apps' captures. Tier 2 (the ffmpeg pipe) for devices without encode.

## 7. Done means

Stage 1: the test passes on the RTX 4080, the planted bug fails it, validation is silent, and the author has a short
report with the PSNR, the bitstream size per frame and the encode time per frame. The PlanetGen goal after stage 4: a
400 My series (801 frames, 3 stacked videos at 4096 x 4096) in about a minute instead of 36.
