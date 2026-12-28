#include "ContinuumArchive.hpp"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    [[nodiscard]] uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept;
    [[nodiscard]] uint64_t ElementByteSize(planet::patch::PconElementType element_type) noexcept;
    [[nodiscard]] std::string_view EntryNameView(const planet::patch::PconChannelEntry& entry) noexcept;
    [[nodiscard]] int32_t FindChannelIndex(std::span<const planet::patch::PconChannelEntry> entries,
                                           std::string_view channel_name) noexcept;
}

namespace planet::patch
{
std::string_view ToString(PconError error) noexcept
{
    switch (error)
    {
    case PconError::Invalid:
        return "Invalid";
    case PconError::Success:
        return "Success";
    case PconError::InvalidArguments:
        return "InvalidArguments";
    case PconError::IoError:
        return "IoError";
    case PconError::InvalidMagic:
        return "InvalidMagic";
    case PconError::InvalidVersion:
        return "InvalidVersion";
    case PconError::CorruptedArchive:
        return "CorruptedArchive";
    case PconError::ChannelNotFound:
        return "ChannelNotFound";
    case PconError::OutOfBounds:
        return "OutOfBounds";
    case PconError::TypeMismatch:
        return "TypeMismatch";
    }

    return "Unknown";
}

ContinuumArchiveWriter::ContinuumArchiveWriter() noexcept = default;

ContinuumArchiveWriter::~ContinuumArchiveWriter() noexcept
{
    Close();
}

ContinuumArchiveWriter::ContinuumArchiveWriter(ContinuumArchiveWriter&& other) noexcept = default;

ContinuumArchiveWriter& ContinuumArchiveWriter::operator=(ContinuumArchiveWriter&& other) noexcept = default;

std::expected<ContinuumArchiveWriter, PconError> ContinuumArchiveWriter::Create(
    const std::filesystem::path& path,
    uint32_t order,
    uint32_t cell_count,
    uint32_t max_frames,
    std::span<const PconChannelSpec> channels,
    foundation::io::MappedFile::StorageIntent storage)
{
    if (path.empty() || cell_count == 0u || max_frames == 0u || channels.empty())
    {
        return std::unexpected(PconError::InvalidArguments);
    }

    const uint64_t tableOffset = sizeof(PconHeader);
    const uint64_t tableBytes = static_cast<uint64_t>(channels.size()) * sizeof(PconChannelEntry);
    const uint64_t dataOffset = AlignUp(tableOffset + tableBytes, k_PconAlignmentBytes);

    std::vector<PconChannelEntry> builtEntries;
    builtEntries.reserve(channels.size());

    uint64_t cursor = dataOffset;

    for (int32_t i = 0; i < static_cast<int32_t>(channels.size()); ++i)
    {
        const PconChannelSpec& spec = channels[static_cast<size_t>(i)];
        const uint64_t elemBytes = ElementByteSize(spec.ElementType);

        if (spec.Name.empty() || spec.Name.size() >= sizeof(PconChannelEntry::Name) ||
            spec.Components == 0u || elemBytes == 0u)
        {
            return std::unexpected(PconError::InvalidArguments);
        }

        if (FindChannelIndex(builtEntries, spec.Name) >= 0)
        {
            return std::unexpected(PconError::InvalidArguments);
        }

        cursor = AlignUp(cursor, k_PconAlignmentBytes);
        const uint64_t frameStride = static_cast<uint64_t>(cell_count) * static_cast<uint64_t>(spec.Components) * elemBytes;
        const uint64_t byteLength = frameStride * static_cast<uint64_t>(max_frames);

        if (frameStride == 0u || byteLength / static_cast<uint64_t>(max_frames) != frameStride ||
            cursor > std::numeric_limits<uint64_t>::max() - byteLength)
        {
            return std::unexpected(PconError::InvalidArguments);
        }

        PconChannelEntry entry{};
        std::memcpy(entry.Name, spec.Name.data(), spec.Name.size());
        entry.Components = spec.Components;
        entry.ElementType = static_cast<uint32_t>(spec.ElementType);
        entry.ByteOffset = cursor;
        entry.FrameStrideBytes = frameStride;
        entry.ByteLength = byteLength;

        builtEntries.push_back(entry);
        cursor += byteLength;
    }

    const uint64_t totalFileBytes = cursor;
    std::expected<foundation::io::MappedFile, foundation::io::MappedFileResult> mappedRes =
        foundation::io::MappedFile::Create(path,
                                           totalFileBytes,
                                           foundation::io::MappedFile::AccessOrdering::Sequential,
                                           foundation::io::MappedFile::ShareIntent::SingleWriter,
                                           storage);

    if (!mappedRes.has_value())
    {
        return std::unexpected(PconError::IoError);
    }

    PconHeader header{};
    std::memcpy(header.Magic, k_PconMagic.data(), k_PconMagic.size());
    header.Version = k_PconVersion;
    header.Flags = 0u;
    header.Order = order;
    header.CellCount = cell_count;
    header.FrameCount = 0u;
    header.MaxFrames = max_frames;
    header.ChannelCount = static_cast<uint32_t>(channels.size());
    header.Reserved0 = 0u;
    header.TableOffsetBytes = tableOffset;
    header.DataOffsetBytes = dataOffset;
    header.TotalFileBytes = totalFileBytes;

    std::span<std::byte> bytes = mappedRes->WriteBytes();
    std::memcpy(bytes.data(), &header, sizeof(PconHeader));
    std::memcpy(bytes.data() + static_cast<size_t>(tableOffset),
                builtEntries.data(),
                static_cast<size_t>(tableBytes));

    ContinuumArchiveWriter writer{};
    writer.file = std::move(*mappedRes);
    writer.header = header;
    writer.entries = std::move(builtEntries);
    writer.finalized = false;
    return writer;
}

PconError ContinuumArchiveWriter::WriteFloatFrame(std::string_view channel_name,
                                                  int32_t frame_index,
                                                  std::span<const float> values) noexcept
{
    if (!IsOpen())
    {
        return PconError::IoError;
    }

    if (frame_index < 0 || static_cast<uint32_t>(frame_index) >= header.MaxFrames)
    {
        return PconError::OutOfBounds;
    }

    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return PconError::ChannelNotFound;
    }

    const PconChannelEntry& entry = entries[static_cast<size_t>(channelIndex)];

    if (entry.ElementType != static_cast<uint32_t>(PconElementType::Float32))
    {
        return PconError::TypeMismatch;
    }

    const uint64_t expectedBytes = entry.FrameStrideBytes;
    const uint64_t providedBytes = static_cast<uint64_t>(values.size()) * sizeof(float);

    if (providedBytes != expectedBytes)
    {
        return PconError::InvalidArguments;
    }

    const uint64_t destOffset = entry.ByteOffset + static_cast<uint64_t>(frame_index) * entry.FrameStrideBytes;
    std::span<std::byte> mappedBytes = file.WriteBytes();
    std::memcpy(mappedBytes.data() + static_cast<size_t>(destOffset),
                values.data(),
                static_cast<size_t>(providedBytes));
    return PconError::Success;
}

PconError ContinuumArchiveWriter::PublishFrames(uint32_t finished_frame_count) noexcept
{
    if (!IsOpen())
    {
        return PconError::IoError;
    }

    if (finished_frame_count < header.FrameCount || finished_frame_count > header.MaxFrames)
    {
        return PconError::OutOfBounds;
    }

    header.FrameCount = finished_frame_count;
    std::byte* mappedCount = file.WriteBytes().data() + offsetof(PconHeader, FrameCount);
    std::atomic_ref<uint32_t> count{ *reinterpret_cast<uint32_t*>(mappedCount) };
    // the frames must be visible to a reader in another process before their count is
    count.store(finished_frame_count, std::memory_order_release);
    return PconError::Success;
}

PconError ContinuumArchiveWriter::Finalize(uint32_t actual_frame_count) noexcept
{
    if (!IsOpen())
    {
        return PconError::IoError;
    }

    if (actual_frame_count > header.MaxFrames)
    {
        return PconError::OutOfBounds;
    }

    header.FrameCount = actual_frame_count;
    std::span<std::byte> mappedBytes = file.WriteBytes();
    std::memcpy(mappedBytes.data(), &header, sizeof(PconHeader));

    const foundation::io::MappedFileResult flushRes = file.Flush();

    if (flushRes != foundation::io::MappedFileResult::Success)
    {
        return PconError::IoError;
    }

    finalized = true;
    return PconError::Success;
}

uint64_t ContinuumArchiveWriter::TotalFileBytes() const noexcept
{
    return header.TotalFileBytes;
}

bool ContinuumArchiveWriter::IsOpen() const noexcept
{
    return file.IsOpen();
}

void ContinuumArchiveWriter::Close() noexcept
{
    if (IsOpen())
    {
        if (!finalized)
        {
            [[maybe_unused]] const foundation::io::MappedFileResult flushRes = file.Flush();
        }

        file.Close();
    }

    entries.clear();
    header = PconHeader{};
    finalized = false;
}

ContinuumArchiveReader::ContinuumArchiveReader() noexcept = default;

ContinuumArchiveReader::~ContinuumArchiveReader() noexcept
{
    Close();
}

ContinuumArchiveReader::ContinuumArchiveReader(ContinuumArchiveReader&& other) noexcept = default;

ContinuumArchiveReader& ContinuumArchiveReader::operator=(ContinuumArchiveReader&& other) noexcept = default;

std::expected<ContinuumArchiveReader, PconError> ContinuumArchiveReader::Open(const std::filesystem::path& path)
{
    std::expected<foundation::io::MappedFile, foundation::io::MappedFileResult> mappedRes =
        foundation::io::MappedFile::Open(path, foundation::io::MappedFile::OpenOptions{});

    if (!mappedRes.has_value())
    {
        return std::unexpected(PconError::IoError);
    }

    const std::span<const std::byte> bytes = mappedRes->ReadBytes();
    const uint64_t fileSize = static_cast<uint64_t>(bytes.size());

    if (fileSize < sizeof(PconHeader))
    {
        return std::unexpected(PconError::CorruptedArchive);
    }

    PconHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(PconHeader));

    if (std::memcmp(header.Magic, k_PconMagic.data(), k_PconMagic.size()) != 0)
    {
        return std::unexpected(PconError::InvalidMagic);
    }

    if (header.Version != k_PconVersion)
    {
        return std::unexpected(PconError::InvalidVersion);
    }

    if (header.TotalFileBytes > fileSize || header.FrameCount > header.MaxFrames ||
        header.TableOffsetBytes < sizeof(PconHeader))
    {
        return std::unexpected(PconError::CorruptedArchive);
    }

    const uint64_t tableBytes = static_cast<uint64_t>(header.ChannelCount) * sizeof(PconChannelEntry);

    if (header.TableOffsetBytes > fileSize - tableBytes ||
        header.DataOffsetBytes < header.TableOffsetBytes + tableBytes ||
        header.DataOffsetBytes > fileSize)
    {
        return std::unexpected(PconError::CorruptedArchive);
    }

    std::vector<PconChannelEntry> entries(static_cast<size_t>(header.ChannelCount));

    if (tableBytes > 0u)
    {
        std::memcpy(entries.data(),
                    bytes.data() + static_cast<size_t>(header.TableOffsetBytes),
                    static_cast<size_t>(tableBytes));
    }

    for (int32_t i = 0; i < static_cast<int32_t>(entries.size()); ++i)
    {
        const PconChannelEntry& entry = entries[static_cast<size_t>(i)];

        if (entry.ByteOffset < header.DataOffsetBytes || entry.ByteOffset > fileSize ||
            entry.ByteLength > fileSize - entry.ByteOffset)
        {
            return std::unexpected(PconError::CorruptedArchive);
        }

        const std::string_view nameView = EntryNameView(entry);

        if (nameView.empty())
        {
            return std::unexpected(PconError::CorruptedArchive);
        }

        const uint64_t expectedLen = entry.FrameStrideBytes * static_cast<uint64_t>(header.MaxFrames);

        if (expectedLen > entry.ByteLength)
        {
            return std::unexpected(PconError::CorruptedArchive);
        }
    }

    ContinuumArchiveReader reader{};
    reader.file = std::move(*mappedRes);
    reader.header = header;
    reader.entries = std::move(entries);
    [[maybe_unused]] const uint32_t finishedFrames = reader.RefreshFrameCount();
    return reader;
}

uint32_t ContinuumArchiveReader::RefreshFrameCount() noexcept
{
    if (!IsOpen())
    {
        return 0u;
    }

    const std::byte* mappedCount = file.ReadBytes().data() + offsetof(PconHeader, FrameCount);
    // atomic_ref takes no const type before C++26; a load does not write
    uint32_t& count = *const_cast<uint32_t*>(reinterpret_cast<const uint32_t*>(mappedCount));
    header.FrameCount = std::min(std::atomic_ref<uint32_t>{ count }.load(std::memory_order_acquire), header.MaxFrames);
    return header.FrameCount;
}

const PconHeader& ContinuumArchiveReader::Header() const noexcept
{
    return header;
}

std::span<const PconChannelEntry> ContinuumArchiveReader::Channels() const noexcept
{
    return std::span<const PconChannelEntry>{ entries };
}

std::optional<PconChannelEntry> ContinuumArchiveReader::FindChannel(std::string_view channel_name) const noexcept
{
    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return std::nullopt;
    }

    return entries[static_cast<size_t>(channelIndex)];
}

std::span<const float> ContinuumArchiveReader::ReadFloatFrameView(std::string_view channel_name,
                                                                  int32_t frame_index) const noexcept
{
    if (!IsOpen() || frame_index < 0 || static_cast<uint32_t>(frame_index) >= header.FrameCount)
    {
        return std::span<const float>{};
    }

    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return std::span<const float>{};
    }

    const PconChannelEntry& entry = entries[static_cast<size_t>(channelIndex)];

    if (entry.ElementType != static_cast<uint32_t>(PconElementType::Float32))
    {
        return std::span<const float>{};
    }

    if ((entry.ByteOffset % alignof(float)) != 0u || (entry.FrameStrideBytes % sizeof(float)) != 0u)
    {
        return std::span<const float>{};
    }

    const uint64_t frameOffset = entry.ByteOffset + static_cast<uint64_t>(frame_index) * entry.FrameStrideBytes;
    const std::span<const std::byte> bytes = file.ReadBytes();
    const float* ptr = reinterpret_cast<const float*>(bytes.data() + static_cast<size_t>(frameOffset));
    const size_t floatCount = static_cast<size_t>(entry.FrameStrideBytes / sizeof(float));
    return std::span<const float>{ ptr, floatCount };
}

bool ContinuumArchiveReader::IsOpen() const noexcept
{
    return file.IsOpen();
}

void ContinuumArchiveReader::Close() noexcept
{
    file.Close();
    entries.clear();
    header = PconHeader{};
}
}

namespace
{
    uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
    {
        const uint64_t mask = alignment - 1u;
        return (value + mask) & ~mask;
    }

    uint64_t ElementByteSize(planet::patch::PconElementType element_type) noexcept
    {
        switch (element_type)
        {
        case planet::patch::PconElementType::Float32:
            return 4u;
        case planet::patch::PconElementType::Uint8:
            return 1u;
        case planet::patch::PconElementType::Uint16:
            return 2u;
        case planet::patch::PconElementType::Int32:
            return 4u;
        case planet::patch::PconElementType::Invalid:
            return 0u;
        }

        return 0u;
    }

    std::string_view EntryNameView(const planet::patch::PconChannelEntry& entry) noexcept
    {
        const char* end = static_cast<const char*>(std::memchr(entry.Name, '\0', sizeof(entry.Name)));

        if (end == nullptr)
        {
            return std::string_view{};
        }

        return std::string_view{ entry.Name, static_cast<size_t>(end - entry.Name) };
    }

    int32_t FindChannelIndex(std::span<const planet::patch::PconChannelEntry> entries,
                             std::string_view channel_name) noexcept
    {
        for (int32_t i = 0; i < static_cast<int32_t>(entries.size()); ++i)
        {
            if (EntryNameView(entries[static_cast<size_t>(i)]) == channel_name)
            {
                return i;
            }
        }

        return -1;
    }
}
