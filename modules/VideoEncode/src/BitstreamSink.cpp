#include "BitstreamSink.hpp"
#include "VideoEncodeError.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <span>
#include <utility>

namespace video
{
    BitstreamSink::~BitstreamSink() = default;

    EncodeResult<std::unique_ptr<AnnexBFileSink>> AnnexBFileSink::Open(const std::filesystem::path& path)
    {
        std::ofstream file{ path, std::ios::binary | std::ios::trunc };

        if (!file.is_open())
        {
            return std::unexpected(EncodeError::SinkFailed);
        }

        return std::unique_ptr<AnnexBFileSink>(new AnnexBFileSink(std::move(file)));
    }

    AnnexBFileSink::~AnnexBFileSink() = default;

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
        file.flush();
        return file.good() ? EncodeError::Success : EncodeError::SinkFailed;
    }

    int64_t AnnexBFileSink::BytesWritten() const noexcept
    {
        return bytesWritten;
    }

    int64_t AnnexBFileSink::FramesWritten() const noexcept
    {
        return framesWritten;
    }

    AnnexBFileSink::AnnexBFileSink(std::ofstream file) noexcept :
        file{ std::move(file) }
    {
    }

    EncodeError AnnexBFileSink::writeBytes(std::span<const std::byte> bytes)
    {
        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

        if (!file.good())
        {
            return EncodeError::SinkFailed;
        }

        bytesWritten += static_cast<int64_t>(bytes.size());
        return EncodeError::Success;
    }
}
