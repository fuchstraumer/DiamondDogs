#include "Checkpoint.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace continuum::sphere
{

namespace
{
    constexpr std::array<char, 8> k_CheckpointMagic{ 'D', 'D', 'C', 'K', 'P', 'T', '0', '1' };
    // Raise it when the meaning of a block changes, for example the layout of a marker.
    constexpr uint32_t k_CheckpointVersion = 9u;
    constexpr uint64_t k_BlockAlignment = 64u;

    [[nodiscard]] uint64_t AlignUp(uint64_t value) noexcept;
    [[nodiscard]] std::string_view NameOf(const CheckpointBlockEntry& entry) noexcept;
    [[nodiscard]] const CheckpointBlockEntry* FindEntry(std::span<const CheckpointBlockEntry> entries,
                                                        std::string_view name) noexcept;
}

std::string_view ToString(CheckpointError error) noexcept
{
    switch (error)
    {
    case CheckpointError::Invalid:
        return "Invalid";
    case CheckpointError::Success:
        return "Success";
    case CheckpointError::CannotCreate:
        return "the file cannot be created";
    case CheckpointError::CannotOpen:
        return "the file cannot be opened, or a program still writes it";
    case CheckpointError::CannotFinish:
        return "the file cannot be written to the disk";
    case CheckpointError::NotACheckpoint:
        return "the file is not a checkpoint";
    case CheckpointError::OtherVersion:
        return "another version of the program wrote the file";
    case CheckpointError::Damaged:
        return "the file is damaged";
    }

    return "Unknown";
}

CheckpointWriter::CheckpointWriter() noexcept = default;

CheckpointWriter::CheckpointWriter(CheckpointWriter&& other) noexcept = default;

CheckpointWriter::~CheckpointWriter() noexcept
{
    if (file.IsOpen())
    {
        file.Close();
        std::error_code ignored{};
        std::filesystem::remove(partPath, ignored);
    }
}

CheckpointResult<CheckpointWriter> CheckpointWriter::Create(const std::filesystem::path& path,
                                                            const CheckpointMoment& moment,
                                                            std::span<const CheckpointBlockSpec> blocks,
                                                            foundation::io::MappedFile::StorageIntent storage)
{
    CheckpointWriter writer{};
    writer.finalPath = path;
    writer.partPath = path;
    writer.partPath += ".part";
    writer.entries.reserve(blocks.size());
    uint64_t cursor = AlignUp(sizeof(CheckpointHeader) + (blocks.size() * sizeof(CheckpointBlockEntry)));

    for (const CheckpointBlockSpec& block : blocks)
    {
        CheckpointBlockEntry entry{};
        const bool nameFits = !block.Name.empty() && block.Name.size() < sizeof(entry.Name);

        if (!nameFits || FindEntry(writer.entries, block.Name) != nullptr)
        {
            return std::unexpected(CheckpointError::CannotCreate);
        }

        std::memcpy(entry.Name, block.Name.data(), block.Name.size());
        entry.ByteOffset = cursor;
        entry.ByteSize = block.ByteSize;
        writer.entries.push_back(entry);
        cursor = AlignUp(cursor + block.ByteSize);
    }

    using foundation::io::MappedFile;
    std::expected<MappedFile, foundation::io::MappedFileResult> created =
        MappedFile::Create(writer.partPath,
                           cursor,
                           MappedFile::AccessOrdering::Sequential,
                           MappedFile::ShareIntent::Exclusive,
                           storage);

    if (!created.has_value())
    {
        return std::unexpected(CheckpointError::CannotCreate);
    }

    writer.file = std::move(*created);

    CheckpointHeader header{};
    std::memcpy(header.Magic, k_CheckpointMagic.data(), k_CheckpointMagic.size());
    header.Version = k_CheckpointVersion;
    header.Order = moment.Order;
    header.CellCount = moment.CellCount;
    header.BlockCount = static_cast<uint32_t>(blocks.size());
    header.Step = moment.Step;
    header.ActiveLipSource = moment.ActiveLipSource;
    header.StepMy = moment.StepMy;
    header.StartHash = moment.StartHash;
    header.TotalBytes = cursor;

    const std::span<const std::byte> entryBytes = std::as_bytes(std::span{ writer.entries });
    const std::span<std::byte> bytes = writer.file.WriteBytes();
    std::memcpy(bytes.data(), &header, sizeof(header));
    std::ranges::copy(entryBytes, bytes.subspan(sizeof(header)).begin());
    return writer;
}

std::span<std::byte> CheckpointWriter::Block(std::string_view name) noexcept
{
    const CheckpointBlockEntry* entry = FindEntry(entries, name);

    if (entry == nullptr)
    {
        return {};
    }

    return file.WriteBytes().subspan(entry->ByteOffset, entry->ByteSize);
}

CheckpointError CheckpointWriter::Finish()
{
    const foundation::io::MappedFileResult flushed = file.FlushDurable();

    if (flushed != foundation::io::MappedFileResult::Success)
    {
        return CheckpointError::CannotFinish;
    }

    file.Close();
    std::error_code failed{};
    std::filesystem::rename(partPath, finalPath, failed);

    if (failed)
    {
        std::error_code ignored{};
        std::filesystem::remove(partPath, ignored);
        return CheckpointError::CannotFinish;
    }

    return CheckpointError::Success;
}

CheckpointReader::CheckpointReader() noexcept = default;

CheckpointResult<CheckpointReader> CheckpointReader::Open(const std::filesystem::path& path)
{
    using foundation::io::MappedFile;
    const MappedFile::OpenOptions options
    {
        .Qualifier = MappedFile::AccessQualifier::ReadOnly,
        .Ordering = MappedFile::AccessOrdering::Sequential,
        .Sharing = MappedFile::ShareIntent::Exclusive,
        .Offset = 0u,
        .Size = 0u,
    };
    std::expected<MappedFile, foundation::io::MappedFileResult> opened = MappedFile::Open(path, options);

    if (!opened.has_value())
    {
        return std::unexpected(CheckpointError::CannotOpen);
    }

    const std::span<const std::byte> bytes = opened->ReadBytes();
    CheckpointReader reader{};

    if (bytes.size() < sizeof(CheckpointHeader))
    {
        return std::unexpected(CheckpointError::NotACheckpoint);
    }

    std::memcpy(&reader.header, bytes.data(), sizeof(CheckpointHeader));

    if (std::memcmp(reader.header.Magic, k_CheckpointMagic.data(), k_CheckpointMagic.size()) != 0)
    {
        return std::unexpected(CheckpointError::NotACheckpoint);
    }

    if (reader.header.Version != k_CheckpointVersion)
    {
        return std::unexpected(CheckpointError::OtherVersion);
    }

    const uint64_t tableBytes = static_cast<uint64_t>(reader.header.BlockCount) * sizeof(CheckpointBlockEntry);

    if (reader.header.TotalBytes != bytes.size() || tableBytes > bytes.size() - sizeof(CheckpointHeader))
    {
        return std::unexpected(CheckpointError::Damaged);
    }

    reader.entries.resize(reader.header.BlockCount);
    std::ranges::copy(bytes.subspan(sizeof(CheckpointHeader), tableBytes),
                      std::as_writable_bytes(std::span{ reader.entries }).begin());

    for (const CheckpointBlockEntry& entry : reader.entries)
    {
        if (entry.ByteOffset > bytes.size() || entry.ByteSize > bytes.size() - entry.ByteOffset)
        {
            return std::unexpected(CheckpointError::Damaged);
        }
    }

    reader.file = std::move(*opened);
    return reader;
}

const CheckpointHeader& CheckpointReader::Header() const noexcept
{
    return header;
}

std::optional<std::span<const std::byte>> CheckpointReader::Block(std::string_view name) const noexcept
{
    const CheckpointBlockEntry* entry = FindEntry(entries, name);

    if (entry == nullptr)
    {
        return std::nullopt;
    }

    return file.ReadBytes().subspan(entry->ByteOffset, entry->ByteSize);
}

std::vector<CheckpointBlockSpec> CheckpointReader::Blocks() const
{
    std::vector<CheckpointBlockSpec> blocks;
    blocks.reserve(entries.size());

    for (const CheckpointBlockEntry& entry : entries)
    {
        blocks.push_back(CheckpointBlockSpec{ .Name = NameOf(entry), .ByteSize = entry.ByteSize });
    }

    return blocks;
}

namespace
{
    uint64_t AlignUp(uint64_t value) noexcept
    {
        return (value + k_BlockAlignment - 1u) & ~(k_BlockAlignment - 1u);
    }

    std::string_view NameOf(const CheckpointBlockEntry& entry) noexcept
    {
        const std::string_view whole{ entry.Name, sizeof(entry.Name) };
        return whole.substr(0u, whole.find('\0'));
    }

    const CheckpointBlockEntry* FindEntry(std::span<const CheckpointBlockEntry> entries,
                                          std::string_view name) noexcept
    {
        const auto found = std::ranges::find(entries, name, NameOf);
        return (found != entries.end()) ? &*found : nullptr;
    }
}

}
