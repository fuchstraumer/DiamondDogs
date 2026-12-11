#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_HPP
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "VideoEncodeError.hpp"
#include <cstdint>
#include <memory>

class ResourceContext;

namespace rhi
{
    class RhiSystem;
}

namespace video
{
    struct EncoderConfig;
    class BitstreamSink;
    struct EncoderImpl;

    /** @brief One NV12 source image of the encoder's ring, and the encoder's last read of it. Write the
      * image, then pass the slot to Submit. A writer on another queue waits on LastRead before it writes. */
    struct SourceSlot
    {
        int32_t Index{ -1 };
        GraphicsResource Image;
        rhi::GpuWait LastRead;
    };

    /** @brief What the encoder chose from the config and the device. Most of the time, we don't adjust
      * these since we're just trying to dump frames as fast possible, not worrying about disk footprint. */
    struct EncoderInfo
    {
        /** @brief The size of the source images and of the coded picture, aligned up for the encoder. The SPS
         *  conformance window crops the stream back to the config's size. */
        int32_t CodedWidth{ 0 };
        int32_t CodedHeight{ 0 };
        int32_t CtbSize{ 0 };
        int32_t MinTransformSize{ 0 };
        int32_t MaxTransformSize{ 0 };
        /** @brief The HEVC level, times ten: 51 is level 5.1. */
        int32_t LevelTimesTen{ 0 };
        int32_t QualityLevelCount{ 0 };
        int32_t MinQp{ 0 };
        int32_t MaxQp{ 0 };
        int32_t QueueFamilyIndex{ -1 };
        int64_t BitstreamBytesPerFrame{ 0 };
        /** @brief True when the driver changed a VPS, SPS or PPS value. The stream uses the driver's parameter sets. */
        bool ParameterSetsOverridden{ false };
        bool HasGpuTimes{ false };
    };

    struct EncoderStatistics
    {
        int64_t FramesSubmitted{ 0 };
        int64_t FramesCollected{ 0 };
        int64_t BitstreamBytes{ 0 };
        int64_t ParameterSetBytes{ 0 };
        /** @brief The GPU time of the collected frames' encode command buffers, from rhi::GpuTimers on the encode
         *  queue. Zero in Release, where the timers are compiled out, and when the timers are inactive
         *  (EncoderInfo::HasGpuTimes). */
        int64_t EncodeGpuNanoseconds{ 0 };
    };

    /** @brief Encodes NV12 images on the video encode queue into an HEVC stream. The encoder owns its session, a ring
     *  of NV12 source images, the DPB images, one bitstream buffer per frame in flight, and a timeline semaphore.
     *
     *  Per frame: NextSource, write the slot's image (a Loom pass, see VideoEncodeLoom.hpp), Submit after the write's
     *  timeline value, then Collect. Frames are encoded and handed to the sink in submission order. Every call is on
     *  one thread. The README explains the synchronization. */
    class Encoder
    {
    public:
        /** @brief Checks the config against the device's capabilities, then makes every object and writes the
         *  parameter sets to `sink`. `resources` and `sink` must outlive the encoder. Blocks until the resources exist. */
        [[nodiscard]] static EncodeResult<std::unique_ptr<Encoder>> Create(rhi::RhiSystem& rhi_system,
                                                                           ResourceContext& resources,
                                                                           const EncoderConfig& config,
                                                                           BitstreamSink& sink);

        /** @brief Waits for the GPU to finish every submitted frame, then destroys every object. It does not collect:
         *  call Finish first to keep the last frames. Destroy every graph that uses the source images first. */
        ~Encoder();

        Encoder(const Encoder&) = delete;
        Encoder& operator=(const Encoder&) = delete;
        Encoder(Encoder&&) = delete;
        Encoder& operator=(Encoder&&) = delete;

        /** @brief Returns the slot for the next frame. Its LastRead is the encode that last read the image. */
        [[nodiscard]] SourceSlot NextSource() const noexcept;

        /** @brief Records and submits the encode of the slot's image. The encode waits on `ready` (the timeline value of
         *  the image's write), and expects the image in the General layout. Blocks only when every frame in flight is
         *  still on the GPU: it then waits for the oldest one and collects it. */
        [[nodiscard]] EncodeError Submit(const SourceSlot& slot, const rhi::GpuWait& ready);

        /** @brief Hands every finished frame to the sink, in submission order, and stops at the first unfinished one.
         *  Does not block. */
        [[nodiscard]] EncodeError Collect();

        /** @brief Waits for every submitted frame, collects it, and flushes the sink. */
        [[nodiscard]] EncodeError Finish(uint64_t timeout_ns);

        /** @brief Waits until the GPU finished every submitted encode, and collects nothing. Call it before the writer of
         *  the source images (a Loom graph) is destroyed: each encode waits on the writer's timeline, and that
         *  semaphore must outlive every submit that waits on it. */
        [[nodiscard]] EncodeError WaitForGpu(uint64_t timeout_ns) const;

        /** @brief Returns the encode timeline and the value of the last submit. Value 0 before the first submit. */
        [[nodiscard]] rhi::GpuWait LastSubmit() const noexcept;

        [[nodiscard]] const EncoderInfo& Info() const noexcept;
        [[nodiscard]] EncoderStatistics Statistics() const noexcept;

    private:
        explicit Encoder(std::unique_ptr<EncoderImpl>&& _impl) noexcept;
        // good ol' PImpl because of how many implementation details would pollute the headers otherwise
        std::unique_ptr<EncoderImpl> impl;
    };
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_ENCODER_HPP
