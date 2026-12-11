#include "BitstreamSink.hpp"
#include "process/ChildProcess.hpp"
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <span>
#include <string>
#include <utility>

namespace video
{
    EncodeResult<std::unique_ptr<FfmpegMuxSink>> FfmpegMuxSink::Open(const std::filesystem::path& output, int32_t frame_rate_numerator,
                                                                    int32_t frame_rate_denominator)
    {
        const std::expected<std::filesystem::path, foundation::process::ProcessResult> ffmpeg = foundation::process::FindOnPath("ffmpeg");

        if (!ffmpeg.has_value())
        {
            return std::unexpected(EncodeError::SinkFailed);
        }

        // the raw HEVC demuxer has no timing of its own, so the input frame rate sets the timestamps
        const foundation::process::ChildProcessDescription description
        {
            .Program = *ffmpeg,
            .Arguments = { "-v", "error", "-y", "-f", "hevc", "-framerate", std::format("{}/{}", frame_rate_numerator, frame_rate_denominator),
                           "-i", "pipe:0", "-c", "copy", output.string() },
            .WorkingDirectory = {},
            .Stdin = foundation::process::StdinMode::Pipe,
            .Stdout = foundation::process::OutputMode::Discard,
            .Stderr = foundation::process::OutputMode::Capture,
        };

        std::expected<foundation::process::ChildProcess, foundation::process::ProcessResult> started = foundation::process::ChildProcess::Start(description);

        if (!started.has_value())
        {
            return std::unexpected(EncodeError::SinkFailed);
        }

        std::unique_ptr<foundation::process::ChildProcess> process = std::make_unique<foundation::process::ChildProcess>(std::move(*started));
        return std::unique_ptr<FfmpegMuxSink>(new FfmpegMuxSink(std::move(process)));
    }

    // the child's destructor closes stdin and waits, so an unflushed sink still leaves a finished file
    FfmpegMuxSink::~FfmpegMuxSink() = default;

    EncodeError FfmpegMuxSink::WriteParameterSets(std::span<const std::byte> parameter_sets)
    {
        return writeBytes(parameter_sets);
    }

    EncodeError FfmpegMuxSink::WriteFrame(const EncodedFrame& frame)
    {
        return writeBytes(frame.Bytes);
    }

    EncodeError FfmpegMuxSink::Flush()
    {
        if (flushed)
        {
            return EncodeError::SinkFailed;
        }

        flushed = true;
        const std::expected<foundation::process::ChildExit, foundation::process::ProcessResult> exit = process->Wait();

        if (!exit.has_value())
        {
            return EncodeError::SinkFailed;
        }

        ffmpegErrors = exit->Stderr.Bytes;
        return (exit->ExitCode == 0 && !exit->Terminated) ? EncodeError::Success : EncodeError::SinkFailed;
    }

    const std::string& FfmpegMuxSink::FfmpegErrors() const noexcept
    {
        return ffmpegErrors;
    }

    FfmpegMuxSink::FfmpegMuxSink(std::unique_ptr<foundation::process::ChildProcess>&& _process) noexcept :
        process{ std::move(_process) }
    {}

    EncodeError FfmpegMuxSink::writeBytes(std::span<const std::byte> bytes)
    {
        if (flushed)
        {
            return EncodeError::SinkFailed;
        }

        return process->WriteStdin(bytes) == foundation::process::ProcessResult::Success ? EncodeError::Success : EncodeError::SinkFailed;
    }
}
