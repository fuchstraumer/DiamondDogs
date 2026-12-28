#include "ClimateArchive.hpp"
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
    [[nodiscard]] uint64_t ElementByteSize(planet::climate::PclmElementType element_type) noexcept;
    [[nodiscard]] std::string_view EntryNameView(const planet::climate::PclmChannelEntry& entry) noexcept;
    [[nodiscard]] int32_t FindChannelIndex(std::span<const planet::climate::PclmChannelEntry> entries,
                                           std::string_view channel_name) noexcept;
}

namespace planet::climate
{
std::string_view ToString(PclmError error) noexcept
{
    switch (error)
    {
    case PclmError::Invalid:
        return "Invalid";
    case PclmError::Success:
        return "Success";
    case PclmError::InvalidArguments:
        return "InvalidArguments";
    case PclmError::IoError:
        return "IoError";
    case PclmError::InvalidMagic:
        return "InvalidMagic";
    case PclmError::InvalidVersion:
        return "InvalidVersion";
    case PclmError::CorruptedArchive:
        return "CorruptedArchive";
    case PclmError::ChannelNotFound:
        return "ChannelNotFound";
    case PclmError::TypeMismatch:
        return "TypeMismatch";
    }

    return "Unknown";
}

ClimateArchiveWriter::ClimateArchiveWriter() noexcept = default;

ClimateArchiveWriter::~ClimateArchiveWriter() noexcept
{
    Close();
}

ClimateArchiveWriter::ClimateArchiveWriter(ClimateArchiveWriter&& other) noexcept = default;

ClimateArchiveWriter& ClimateArchiveWriter::operator=(ClimateArchiveWriter&& other) noexcept = default;

std::expected<ClimateArchiveWriter, PclmError> ClimateArchiveWriter::Create(
    const std::filesystem::path& path,
    uint32_t order,
    uint32_t cell_count,
    uint32_t month_count,
    std::span<const PclmChannelSpec> channels)
{
    if (path.empty() || cell_count == 0u || month_count == 0u || channels.empty())
    {
        return std::unexpected(PclmError::InvalidArguments);
    }

    const uint64_t tableOffset = sizeof(PclmHeader);
    const uint64_t tableBytes = static_cast<uint64_t>(channels.size()) * sizeof(PclmChannelEntry);
    const uint64_t dataOffset = AlignUp(tableOffset + tableBytes, k_PclmAlignmentBytes);

    std::vector<PclmChannelEntry> builtEntries;
    builtEntries.reserve(channels.size());
    uint64_t cursor = dataOffset;

    for (int32_t i = 0; i < static_cast<int32_t>(channels.size()); ++i)
    {
        const PclmChannelSpec& spec = channels[static_cast<size_t>(i)];
        const uint64_t elemBytes = ElementByteSize(spec.ElementType);

        if (spec.Name.empty() || spec.Name.size() >= sizeof(PclmChannelEntry::Name)
            || spec.Components == 0u || elemBytes == 0u)
        {
            return std::unexpected(PclmError::InvalidArguments);
        }

        if (FindChannelIndex(builtEntries, spec.Name) >= 0)
        {
            return std::unexpected(PclmError::InvalidArguments);
        }

        cursor = AlignUp(cursor, k_PclmAlignmentBytes);
        const uint64_t elemCount = static_cast<uint64_t>(cell_count) * static_cast<uint64_t>(spec.Components);

        if (elemCount == 0u || elemCount > std::numeric_limits<uint64_t>::max() / elemBytes)
        {
            return std::unexpected(PclmError::InvalidArguments);
        }

        const uint64_t byteLength = elemCount * elemBytes;

        if (cursor > std::numeric_limits<uint64_t>::max() - byteLength)
        {
            return std::unexpected(PclmError::InvalidArguments);
        }

        PclmChannelEntry entry{};
        std::memcpy(entry.Name, spec.Name.data(), spec.Name.size());
        entry.Components = spec.Components;
        entry.ElementType = static_cast<uint32_t>(spec.ElementType);
        entry.ByteOffset = cursor;
        entry.ByteLength = byteLength;
        entry.Reserved0 = 0u;

        builtEntries.push_back(entry);
        cursor += byteLength;
    }

    const uint64_t totalFileBytes = cursor;
    std::expected<foundation::io::MappedFile, foundation::io::MappedFileResult> mappedRes =
        foundation::io::MappedFile::Create(path,
                                           totalFileBytes,
                                           foundation::io::MappedFile::AccessOrdering::Sequential,
                                           foundation::io::MappedFile::ShareIntent::SingleWriter,
                                           foundation::io::MappedFile::StorageIntent::Plain);

    if (!mappedRes.has_value())
    {
        return std::unexpected(PclmError::IoError);
    }

    PclmHeader header{};
    std::memcpy(header.Magic, k_PclmMagic.data(), k_PclmMagic.size());
    header.Version = k_PclmVersion;
    header.Flags = 0u;
    header.Order = order;
    header.CellCount = cell_count;
    header.MonthCount = month_count;
    header.ChannelCount = static_cast<uint32_t>(channels.size());
    header.TableOffsetBytes = tableOffset;
    header.DataOffsetBytes = dataOffset;
    header.TotalFileBytes = totalFileBytes;
    header.Reserved0 = 0u;

    std::span<std::byte> bytes = mappedRes->WriteBytes();
    std::memcpy(bytes.data(), &header, sizeof(PclmHeader));
    std::memcpy(bytes.data() + static_cast<size_t>(tableOffset),
                builtEntries.data(),
                static_cast<size_t>(tableBytes));

    ClimateArchiveWriter writer{};
    writer.file = std::move(*mappedRes);
    writer.header = header;
    writer.entries = std::move(builtEntries);
    writer.finalized = false;
    return writer;
}

PclmError ClimateArchiveWriter::WriteFloatChannel(std::string_view channel_name,
                                                  std::span<const float> values) noexcept
{
    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return PclmError::ChannelNotFound;
    }

    return WriteFloatChannel(channelIndex, values);
}

PclmError ClimateArchiveWriter::WriteFloatChannel(int32_t channel_index,
                                                  std::span<const float> values) noexcept
{
    if (!IsOpen())
    {
        return PclmError::IoError;
    }

    if (channel_index < 0 || channel_index >= static_cast<int32_t>(entries.size()))
    {
        return PclmError::ChannelNotFound;
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channel_index)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Float32))
    {
        return PclmError::TypeMismatch;
    }

    const uint64_t providedBytes = static_cast<uint64_t>(values.size()) * sizeof(float);

    if (providedBytes != entry.ByteLength)
    {
        return PclmError::InvalidArguments;
    }

    std::span<std::byte> mappedBytes = file.WriteBytes();
    std::memcpy(mappedBytes.data() + static_cast<size_t>(entry.ByteOffset),
                values.data(),
                static_cast<size_t>(providedBytes));
    return PclmError::Success;
}

PclmError ClimateArchiveWriter::WriteUint8Channel(std::string_view channel_name,
                                                  std::span<const uint8_t> values) noexcept
{
    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return PclmError::ChannelNotFound;
    }

    return WriteUint8Channel(channelIndex, values);
}

PclmError ClimateArchiveWriter::WriteUint8Channel(int32_t channel_index,
                                                  std::span<const uint8_t> values) noexcept
{
    if (!IsOpen())
    {
        return PclmError::IoError;
    }

    if (channel_index < 0 || channel_index >= static_cast<int32_t>(entries.size()))
    {
        return PclmError::ChannelNotFound;
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channel_index)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Uint8))
    {
        return PclmError::TypeMismatch;
    }

    const uint64_t providedBytes = static_cast<uint64_t>(values.size());

    if (providedBytes != entry.ByteLength)
    {
        return PclmError::InvalidArguments;
    }

    std::span<std::byte> mappedBytes = file.WriteBytes();
    std::memcpy(mappedBytes.data() + static_cast<size_t>(entry.ByteOffset),
                values.data(),
                static_cast<size_t>(providedBytes));
    return PclmError::Success;
}

std::span<float> ClimateArchiveWriter::MapFloatChannel(std::string_view channel_name) noexcept
{
    return MapFloatChannel(FindChannelIndex(entries, channel_name));
}

std::span<float> ClimateArchiveWriter::MapFloatChannel(int32_t channel_index) noexcept
{
    if (!IsOpen() || channel_index < 0 || channel_index >= static_cast<int32_t>(entries.size()))
    {
        return std::span<float>{};
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channel_index)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Float32)
        || (entry.ByteOffset % alignof(float)) != 0u
        || (entry.ByteLength % sizeof(float)) != 0u)
    {
        return std::span<float>{};
    }

    std::span<std::byte> mappedBytes = file.WriteBytes();
    float* ptr = reinterpret_cast<float*>(mappedBytes.data() + static_cast<size_t>(entry.ByteOffset));
    const size_t floatCount = static_cast<size_t>(entry.ByteLength / sizeof(float));
    return std::span<float>{ ptr, floatCount };
}

std::span<uint8_t> ClimateArchiveWriter::MapUint8Channel(std::string_view channel_name) noexcept
{
    return MapUint8Channel(FindChannelIndex(entries, channel_name));
}

std::span<uint8_t> ClimateArchiveWriter::MapUint8Channel(int32_t channel_index) noexcept
{
    if (!IsOpen() || channel_index < 0 || channel_index >= static_cast<int32_t>(entries.size()))
    {
        return std::span<uint8_t>{};
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channel_index)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Uint8))
    {
        return std::span<uint8_t>{};
    }

    std::span<std::byte> mappedBytes = file.WriteBytes();
    uint8_t* ptr = reinterpret_cast<uint8_t*>(mappedBytes.data() + static_cast<size_t>(entry.ByteOffset));
    return std::span<uint8_t>{ ptr, static_cast<size_t>(entry.ByteLength) };
}

PclmError ClimateArchiveWriter::Finalize() noexcept
{
    if (!IsOpen())
    {
        return PclmError::IoError;
    }

    const foundation::io::MappedFileResult flushRes = file.Flush();

    if (flushRes != foundation::io::MappedFileResult::Success)
    {
        return PclmError::IoError;
    }

    finalized = true;
    return PclmError::Success;
}

uint64_t ClimateArchiveWriter::TotalFileBytes() const noexcept
{
    return header.TotalFileBytes;
}

bool ClimateArchiveWriter::IsOpen() const noexcept
{
    return file.IsOpen();
}

void ClimateArchiveWriter::Close() noexcept
{
    if (IsOpen())
    {
        file.Close();
    }

    entries.clear();
    header = PclmHeader{};
    finalized = false;
}

ClimateArchiveReader::ClimateArchiveReader() noexcept = default;

ClimateArchiveReader::~ClimateArchiveReader() noexcept
{
    Close();
}

ClimateArchiveReader::ClimateArchiveReader(ClimateArchiveReader&& other) noexcept = default;

ClimateArchiveReader& ClimateArchiveReader::operator=(ClimateArchiveReader&& other) noexcept = default;

std::expected<ClimateArchiveReader, PclmError> ClimateArchiveReader::Open(const std::filesystem::path& path)
{
    std::expected<foundation::io::MappedFile, foundation::io::MappedFileResult> mappedRes =
        foundation::io::MappedFile::Open(path, foundation::io::MappedFile::OpenOptions{});

    if (!mappedRes.has_value())
    {
        return std::unexpected(PclmError::IoError);
    }

    const std::span<const std::byte> bytes = mappedRes->ReadBytes();
    const uint64_t fileSize = static_cast<uint64_t>(bytes.size());

    if (fileSize < sizeof(PclmHeader))
    {
        return std::unexpected(PclmError::CorruptedArchive);
    }

    PclmHeader header{};
    std::memcpy(&header, bytes.data(), sizeof(PclmHeader));

    if (std::memcmp(header.Magic, k_PclmMagic.data(), k_PclmMagic.size()) != 0)
    {
        return std::unexpected(PclmError::InvalidMagic);
    }

    if (header.Version != k_PclmVersion)
    {
        return std::unexpected(PclmError::InvalidVersion);
    }

    if (header.TotalFileBytes > fileSize || header.TableOffsetBytes < sizeof(PclmHeader))
    {
        return std::unexpected(PclmError::CorruptedArchive);
    }

    const uint64_t tableBytes = static_cast<uint64_t>(header.ChannelCount) * sizeof(PclmChannelEntry);

    if (header.TableOffsetBytes > fileSize - tableBytes
        || header.DataOffsetBytes < header.TableOffsetBytes + tableBytes
        || header.DataOffsetBytes > fileSize)
    {
        return std::unexpected(PclmError::CorruptedArchive);
    }

    std::vector<PclmChannelEntry> entries(static_cast<size_t>(header.ChannelCount));

    if (tableBytes > 0u)
    {
        std::memcpy(entries.data(),
                    bytes.data() + static_cast<size_t>(header.TableOffsetBytes),
                    static_cast<size_t>(tableBytes));
    }

    for (int32_t i = 0; i < static_cast<int32_t>(entries.size()); ++i)
    {
        const PclmChannelEntry& entry = entries[static_cast<size_t>(i)];

        if (entry.ByteOffset < header.DataOffsetBytes || entry.ByteOffset > fileSize
            || entry.ByteLength > fileSize - entry.ByteOffset)
        {
            return std::unexpected(PclmError::CorruptedArchive);
        }

        if (EntryNameView(entry).empty())
        {
            return std::unexpected(PclmError::CorruptedArchive);
        }
    }

    ClimateArchiveReader reader{};
    reader.file = std::move(*mappedRes);
    reader.header = header;
    reader.entries = std::move(entries);
    return reader;
}

const PclmHeader& ClimateArchiveReader::Header() const noexcept
{
    return header;
}

std::span<const PclmChannelEntry> ClimateArchiveReader::Channels() const noexcept
{
    return std::span<const PclmChannelEntry>{ entries };
}

std::optional<PclmChannelEntry> ClimateArchiveReader::FindChannel(std::string_view channel_name) const noexcept
{
    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return std::nullopt;
    }

    return entries[static_cast<size_t>(channelIndex)];
}

std::span<const float> ClimateArchiveReader::ReadFloatChannelView(std::string_view channel_name) const noexcept
{
    if (!IsOpen())
    {
        return std::span<const float>{};
    }

    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return std::span<const float>{};
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channelIndex)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Float32))
    {
        return std::span<const float>{};
    }

    if ((entry.ByteOffset % alignof(float)) != 0u || (entry.ByteLength % sizeof(float)) != 0u)
    {
        return std::span<const float>{};
    }

    const std::span<const std::byte> bytes = file.ReadBytes();
    const float* ptr = reinterpret_cast<const float*>(bytes.data() + static_cast<size_t>(entry.ByteOffset));
    const size_t floatCount = static_cast<size_t>(entry.ByteLength / sizeof(float));
    return std::span<const float>{ ptr, floatCount };
}

std::span<const float> ClimateArchiveReader::ReadFloatChannelMonthView(
    std::string_view channel_name,
    uint32_t month_index) const noexcept
{
    if (!IsOpen() || month_index >= header.MonthCount)
    {
        return std::span<const float>{};
    }

    const std::span<const float> fullView = ReadFloatChannelView(channel_name);
    const size_t cellCount = static_cast<size_t>(header.CellCount);
    const size_t offset = static_cast<size_t>(month_index) * cellCount;

    if (cellCount == 0u || offset + cellCount > fullView.size())
    {
        return std::span<const float>{};
    }

    return fullView.subspan(offset, cellCount);
}

std::span<const uint8_t> ClimateArchiveReader::ReadUint8ChannelView(
    std::string_view channel_name) const noexcept
{
    if (!IsOpen())
    {
        return std::span<const uint8_t>{};
    }

    const int32_t channelIndex = FindChannelIndex(entries, channel_name);

    if (channelIndex < 0)
    {
        return std::span<const uint8_t>{};
    }

    const PclmChannelEntry& entry = entries[static_cast<size_t>(channelIndex)];

    if (entry.ElementType != static_cast<uint32_t>(PclmElementType::Uint8))
    {
        return std::span<const uint8_t>{};
    }

    const std::span<const std::byte> bytes = file.ReadBytes();
    const uint8_t* ptr = reinterpret_cast<const uint8_t*>(bytes.data() + static_cast<size_t>(entry.ByteOffset));
    return std::span<const uint8_t>{ ptr, static_cast<size_t>(entry.ByteLength) };
}

void ClimateArchiveReader::Prefetch() const noexcept
{
    file.Prefetch();
}

bool ClimateArchiveReader::IsOpen() const noexcept
{
    return file.IsOpen();
}

void ClimateArchiveReader::Close() noexcept
{
    file.Close();
    entries.clear();
    header = PclmHeader{};
}
}

namespace
{
    uint64_t AlignUp(uint64_t value, uint64_t alignment) noexcept
    {
        const uint64_t mask = alignment - 1u;
        return (value + mask) & ~mask;
    }

    uint64_t ElementByteSize(planet::climate::PclmElementType element_type) noexcept
    {
        switch (element_type)
        {
        case planet::climate::PclmElementType::Float32:
            return 4u;
        case planet::climate::PclmElementType::Uint8:
            return 1u;
        case planet::climate::PclmElementType::Invalid:
            return 0u;
        }

        return 0u;
    }

    std::string_view EntryNameView(const planet::climate::PclmChannelEntry& entry) noexcept
    {
        const char* end = static_cast<const char*>(std::memchr(entry.Name, '\0', sizeof(entry.Name)));

        if (end == nullptr)
        {
            return std::string_view{};
        }

        return std::string_view{ entry.Name, static_cast<size_t>(end - entry.Name) };
    }

    int32_t FindChannelIndex(std::span<const planet::climate::PclmChannelEntry> entries,
                             std::string_view channel_name) noexcept
    {
        if (channel_name.empty() || channel_name.size() >= sizeof(planet::climate::PclmChannelEntry::Name))
        {
            return -1;
        }

        char paddedName[sizeof(planet::climate::PclmChannelEntry::Name)]{};
        std::memcpy(paddedName, channel_name.data(), channel_name.size());

        for (int32_t i = 0; i < static_cast<int32_t>(entries.size()); ++i)
        {
            if (std::memcmp(entries[static_cast<size_t>(i)].Name, paddedName, sizeof(paddedName)) == 0)
            {
                return i;
            }
        }

        return -1;
    }
}
