# VideoEncode: HEVC on the GPU

`video_encode` turns NV12 images on the GPU into an HEVC stream on the Vulkan video encode queue. Only the bitstream
(tens to hundreds of KB per frame) comes back to the CPU. `video_encode_loom` adds the RGB to NV12 conversion to a Loom
graph. The design and the tiers are in the video encode plan; this file explains the code.

## The parts

| File | Contains |
|---|---|
| `include/Encoder.hpp` | `video::Encoder`: the session, the source ring, the DPB, the bitstream ring, the timeline. |
| `include/EncoderConfig.hpp` | `EncoderConfig`. Every field is a choice: there are no defaults. |
| `include/BitstreamSink.hpp` | `BitstreamSink`, `AnnexBFileSink` (a raw `.h265`), `FfmpegMuxSink` (ffmpeg muxes while we encode). |
| `include/VideoEncodeNeeds.hpp` | The device needs, all Wanted. |
| `src/HevcParameters.*` | Everything that needs no device: the config checks, the level, CTB and transform sizes, the coded extent, the VPS, SPS and PPS, and the GOP plan. `video_encode_tests` covers it. |
| `src/VideoFunctions.*` | The Vulkan Video entry points. The loader does not export them. |
| `loom/` | `DeclareNv12Conversion`, `SetNv12ConversionParams`, `SupplyNextSource`. |
| `assets/shaders/compute/VideoEncode/Nv12Conversion.slang` | `ConvertToNv12CS`. A consumer cooks `VIDEO_ENCODE_SHADER_MODULE` with `VIDEO_ENCODE_SHADER_INCLUDE_DIRS`. The module is also registered, so `diamond_dogs_add_shader_cook` includes it. |

## One frame

```mermaid
sequenceDiagram
    participant A as App
    participant L as Loom graph (graphics queue)
    participant E as Encoder (encode queue)
    participant S as Sink
    A->>E: NextSource: slot i, LastRead = encode timeline value of slot i
    A->>L: Supply(Nv12, slot i image, Discard, LastRead)
    A->>L: Tick: source passes, ConvertToNv12CS per region
    Note over L: waits on LastRead, writes the planes, leaves the image in General, signals graph value G
    A->>E: Submit(slot, graph.LastSubmit() = G)
    Note over E: waits on G at the encode stage, General to VIDEO_ENCODE_SRC, encode, signals value N
    A->>E: Collect
    E->>S: frames whose value passed, in submission order
```

- **No CPU gate.** The graph waits on the encoder's last read of an image before it writes it again, and the encoder
  waits on the graph's write before it reads. Both waits are on the GPU.
- **Ring of `FramesInFlight` slots.** Each slot has a source image, a bitstream buffer, a command buffer and a feedback
  query. Submit blocks only when every slot is still on the GPU: it waits for the oldest and collects it.
- **The source image is supplied as `Discard`** each frame. The conversion writes every texel that the stream shows,
  so the old contents do not matter, and the graph's first barrier starts from Undefined. The encoder expects the
  image in General, the layout of the graph's storage write.
- **Encodes on one queue are ordered by a global barrier** at the start of each command buffer (encode writes before
  encode reads and writes), because one frame's reconstructed picture is the next frame's reference.

### Shutdown order

1. `Encoder::Finish` (or `WaitForGpu` on a failure path): every encode waits on the graph's timeline, so the semaphore
   must outlive those submits.
2. Destroy the graph: its plane views of the source images go.
3. Destroy the encoder: it destroys the images, which retire their own views.

Reversing 1 and 2 gives `VUID-vkDestroySemaphore-semaphore-05149`. VideoEncodeTest hit it, and its order is the model.

## The stream

- **Profile:** HEVC Main, 4:2:0, 8-bit. The capabilities, the formats and the level limit come from the device at
  `Create`, and a config that the device cannot encode fails there with a named `EncodeError`.
- **Coded extent:** the size aligned up to the smallest coding block and to `encodeInputPictureGranularity` (16 on the
  RTX 4080, so 1080 becomes 1088). The SPS conformance window crops it back; ffprobe reports 1920 x 1080.
- **Level:** the lowest Main tier level whose picture size, dimension and luma sample rate hold the stream (H.265 Table
  A.8). 1080p60 is level 4.1, and the 4096 x 4096 stacked frame is level 6.
- **Parameter sets:** we build the VPS, SPS and PPS, and the driver may override them (the RTX 4080 does). The stream
  always uses the driver's bytes, read with `vkGetEncodedVideoSessionParametersKHR`, and `EncoderInfo` says whether
  they changed.
- **GOP:** `IntraOnly` makes every frame IDR. `IntraPredicted` starts each GOP with IDR and follows with P frames, each
  referencing the frame before it, through two DPB slots that alternate.
- **Intra frames still reconstruct into a DPB slot.** With no setup slot (legal in the spec), the RTX 4080 driver
  skipped the encode in silence: no validation message, no bitstream bytes, and a feedback query that never became
  available. So intra-only uses one DPB slot, and the session declares one active reference, because
  `maxDpbSlots` and `maxActiveReferencePictures` must both be zero or both be nonzero.
- **Rate control:** `ConstantQp` turns rate control off, and every slice gets the QP. `VariableBitrate` fails on the
  RTX 4080 (see "Open").

## Colour

The conversion keeps the source's R'G'B' values: it does not re-encode the transfer function. An sRGB-encoded source
(an UNORM display target) stays sRGB-encoded, and the VUI tags the stream with `StreamTransfer`: `Srgb` is
transfer_characteristics 13, which is exact for that source. `Bt709` is there for content that really is BT.709.
`SourceEncoding::Linear` applies the sRGB encode first, for a source that reads back linear (an `_SRGB` format).

Then BT.709 Y'CbCr (`ddColor`'s `Bt709RgbToYCbCr`, with `color_math`'s `RgbToYCbCr` as the double reference),
limited range (Y' 16 to 235, Cb and Cr 16 to 240), and a 2x2 box filter of Cb and Cr. The box puts each chroma sample
at the centre of its four luma samples, and the VUI says so (chroma_sample_loc_type 1). The primaries and the matrix
are tagged BT.709.

## Stacked frames

`Nv12ConversionDeclaration::Regions` takes several sources, each with its own offset and destination. Each region is
one pass, and anchors chain the passes, because they all write the one NV12 row. PlanetGen's frame is the 4096 x 2048
map above the two 2048 x 2048 polar caps; VideoEncodeTest's `stacked-4096` scenario is that layout.

## Sinks

- `AnnexBFileSink` writes a raw elementary stream. `ffmpeg -framerate N -i x.h265 -c copy x.mp4` muxes it.
- `FfmpegMuxSink` starts `ffmpeg -f hevc -framerate N/D -i pipe:0 -c copy <output>` through foundation's
  `ChildProcess`, and writes each frame to its stdin. A write blocks until the pipe takes the bytes, so the thread that
  calls `Collect` and `Finish` must be allowed to block. `Flush` waits for ffmpeg, and fails when ffmpeg did.

## Stubs and requests

None open. RhiResources' `CreateImageView` makes the whole-image NV12 views (Color aspect, video usages only) since
2026-11-28; before that the encoder made them with `vkCreateImageView`.

## Results (RTX 4080, 2026-11-28, GPU idle)

| Scenario | Frames | PSNR Y / Cb / Cr | Bytes per frame | GPU encode per frame |
|---|---|---|---|---|
| intra-1080p, QP 20 | 64 | 52.9 / 52.4 / 52.4 dB | 26.6 KB | 4.1 ms |
| stacked-4096 (3 regions), QP 20 | 8 | 52.8 / 52.3 / 52.4 dB | 207 KB | 46.2 ms |
| ip-1080p, GOP 30, QP 20, muxed while encoding | 64 | 53.7 / 51.0 / 50.9 dB | 9.7 KB | 5.3 ms |

### Speed (Release, 2026-11-28, GPU idle; the stacked 4096 x 4096 frame)

| Setting | GPU encode per frame | Bytes per frame | PSNR Y |
|---|---|---|---|
| Quality level 0, 1 or 2, QP 20 | 31.3 to 31.7 ms | 207 KB | 52.8 dB |
| Quality level 3, 4 or 5, QP 20 | 36.3 to 37.1 ms | 202 KB | 52.9 dB |
| Quality level 6, QP 20 | 40.0 to 40.5 ms | 194 KB | 53.2 dB |
| Quality level 0, QP 26 | 31.6 ms | 113 KB | 50.8 dB |
| Quality level 0, QP 32 | 31.3 ms | 72 KB | 48.6 dB |

- About 31 ms (530 Mpixel/s) is the floor of one encode engine. The quality level changes it by at most 30 %, and the
  QP not at all. The QP changes the size: QP 26 is about half the bytes of QP 20, for 2 dB.
- **The second encode queue doubles the throughput.** The RTX 4080 has two NVENC engines, and its two encode queues
  reach both. `stacked-4096-two-queues` encodes two streams of the same frames from one graph submit: one per queue,
  31.4 ms of wall time per frame for both; both on queue 0, 61.6 ms. So put the encoders on different queues
  (`EncoderConfig::QueueIndex`). Two encoders on one queue must be driven from one thread.

The GPU time comes from `rhi::GpuTimers`: one scope, `VideoEncode`, around each encode command buffer on the encode
queue, which also shows as a debug label in Nsight, PIX and RenderDoc. The timers are compiled out of Release, so
`EncodeGpuNanoseconds` is zero there and `HasGpuTimes` is false: measure speed in RelWithDebInfo. The tables above were
measured with the encoder's own timestamps before 2026-11-29 (Release).

Each frame slot has its own `rhi::CommandPool` with one command buffer, and the pool is reset before the slot records
again. RhiSystem's pools have no per-buffer reset, and the slot's last encode has always finished by then. The pass floor is 40 dB
for each plane. The PSNR is against the double-precision reference of the whole conversion, so it includes the
conversion's rounding (at most one code value) and the encode's loss.

## Open

- **VariableBitrate:** `vkEndCommandBuffer` returns `VK_ERROR_INVALID_VIDEO_STD_PARAMETERS_KHR` for the first frame, with
  no validation message. Tried, each with no change: no `cu_qp_delta_enabled_flag`, no H.265 rate control struct, the
  GOP-remaining hint, intra-only frames, the reset in its own coding scope, and no VPS or VUI timing. `vbr-1080p` stays
  in the test, out of the default run, as the repro.
- Tier 2 (CPU readback into `ffmpeg -f rawvideo`) for devices with no encode queue.
- A better chroma filter than the box.
