#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_BITSTREAM_SINK_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_BITSTREAM_SINK_HPP
#include "VideoEncodeError.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <string>

namespace foundation::process
{
    class ChildProcess;
}

namespace video
{
    enum class FrameKind : uint8_t
    {
        Invalid = 0,
        Idr,
        Predicted,
    };

    /** @brief One encoded frame: Annex-B NAL units with start codes. The bytes are valid only during the call that
     *  receives them. */
    struct EncodedFrame
    {
        std::span<const std::byte> Bytes;
        int64_t FrameIndex{ -1 };
        FrameKind Kind{ FrameKind::Invalid };
    };

    /** @brief Receives the stream in order: the parameter sets once, then each frame in submission order, then Flush.
     *  The Encoder calls it on the thread that calls Collect and Finish. */
    class BitstreamSink
    {
    public:
        virtual ~BitstreamSink();

        /** @brief Receives the VPS, SPS and PPS NAL units, Annex-B, before the first frame. */
        [[nodiscard]] virtual EncodeError WriteParameterSets(std::span<const std::byte> parameter_sets) = 0;
        [[nodiscard]] virtual EncodeError WriteFrame(const EncodedFrame& frame) = 0;
        [[nodiscard]] virtual EncodeError Flush() = 0;
    };

    /** @brief Writes a raw Annex-B HEVC elementary stream (`.h265`), which `ffmpeg -c copy` muxes into a container. Each
     *  call writes its bytes at once, so that a long recording does not stay in memory. */
    class AnnexBFileSink final : public BitstreamSink
    {
    public:
        /** @brief Opens `path` for writing, and truncates it. Fails with SinkFailed when the file does not open. */
        [[nodiscard]] static EncodeResult<std::unique_ptr<AnnexBFileSink>> Open(const std::filesystem::path& path);

        ~AnnexBFileSink() override;
        AnnexBFileSink(const AnnexBFileSink&) = delete;
        AnnexBFileSink& operator=(const AnnexBFileSink&) = delete;

        [[nodiscard]] EncodeError WriteParameterSets(std::span<const std::byte> parameter_sets) override;
        [[nodiscard]] EncodeError WriteFrame(const EncodedFrame& frame) override;
        [[nodiscard]] EncodeError Flush() override;

        [[nodiscard]] int64_t BytesWritten() const noexcept;
        [[nodiscard]] int64_t FramesWritten() const noexcept;

    private:
        explicit AnnexBFileSink(std::ofstream file) noexcept;

        [[nodiscard]] EncodeError writeBytes(std::span<const std::byte> bytes);

        std::ofstream file;
        int64_t bytesWritten{ 0 };
        int64_t framesWritten{ 0 };
    };

    /** @brief Pipes the Annex-B stream into `ffmpeg -f hevc -i pipe:0 -c copy <output>`, which muxes it with no
     *  re-encode. ffmpeg must be on PATH. A write blocks until the pipe accepts every byte, so call Collect and Finish
     *  from a thread that may block. Flush waits for ffmpeg to finish the file, and fails when ffmpeg failed. */
    class FfmpegMuxSink final : public BitstreamSink
    {
    public:
        /** @brief Starts ffmpeg. The container follows the extension of `output` (`.mp4`, `.mkv`). Fails with
         *  SinkFailed when ffmpeg is not on PATH or does not start. */
        [[nodiscard]] static EncodeResult<std::unique_ptr<FfmpegMuxSink>> Open(const std::filesystem::path& output,
                                                                              int32_t frame_rate_numerator,
                                                                              int32_t frame_rate_denominator);

        ~FfmpegMuxSink() override;
        FfmpegMuxSink(const FfmpegMuxSink&) = delete;
        FfmpegMuxSink& operator=(const FfmpegMuxSink&) = delete;

        [[nodiscard]] EncodeError WriteParameterSets(std::span<const std::byte> parameter_sets) override;
        [[nodiscard]] EncodeError WriteFrame(const EncodedFrame& frame) override;
        [[nodiscard]] EncodeError Flush() override;

        /** @brief Returns what ffmpeg wrote to stderr, after Flush. Empty when it succeeded at `-v error`. */
        [[nodiscard]] const std::string& FfmpegErrors() const noexcept;

    private:
        explicit FfmpegMuxSink(std::unique_ptr<foundation::process::ChildProcess>&& process) noexcept;

        [[nodiscard]] EncodeError writeBytes(std::span<const std::byte> bytes);

        std::unique_ptr<foundation::process::ChildProcess> process;
        std::string ffmpegErrors;
        bool flushed{ false };
    };
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_BITSTREAM_SINK_HPP
