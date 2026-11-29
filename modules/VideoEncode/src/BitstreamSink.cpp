#include "BitstreamSink.hpp"
#include "VideoEncodeError.hpp"
#include <corecrt_wstdio.h>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <filesystem>
#include <memory>
#include <span>

namespace video
{
    BitstreamSink::~BitstreamSink() = default;

    EncodeResult<std::unique_ptr<AnnexBFileSink>> AnnexBFileSink::Open(const std::filesystem::path& path)
    {
        std::FILE* file = nullptr;

        if (_wfopen_s(&file, path.c_str(), L"wb") != 0 || file == nullptr)
        {
            return std::unexpected(EncodeError::SinkFailed);
        }

        return std::unique_ptr<AnnexBFileSink>(new AnnexBFileSink(file));
    }

    AnnexBFileSink::~AnnexBFileSink()
    {
        std::fclose(file);
    }

    EncodeError AnnexBFileSink::WriteParameterSets(std::span<const std::byte> parameter_sets)
    {
        return writeBytes(parameter_sets);
    }

    EncodeError AnnexBFileSink::WriteFrame(const EncodedFrame& frame)
    {
        const EncodeError written = writeBytes(frame.Bytes);

        if (written == EncodeError::Success)
        {
            ++framesWritten;
        }

        return written;
    }

    EncodeError AnnexBFileSink::Flush()
    {
        return std::fflush(file) == 0 ? EncodeError::Success : EncodeError::SinkFailed;
    }

    int64_t AnnexBFileSink::BytesWritten() const noexcept
    {
        return bytesWritten;
    }

    int64_t AnnexBFileSink::FramesWritten() const noexcept
    {
        return framesWritten;
    }

    AnnexBFileSink::AnnexBFileSink(std::FILE* _file) noexcept :
        file{ _file }
    {}

    EncodeError AnnexBFileSink::writeBytes(std::span<const std::byte> bytes)
    {
        const size_t written = std::fwrite(bytes.data(), 1u, bytes.size(), file);

        if (written != bytes.size())
        {
            return EncodeError::SinkFailed;
        }

        bytesWritten += static_cast<int64_t>(written);
        return EncodeError::Success;
    }
}
