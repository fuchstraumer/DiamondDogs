#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CONTINUUM_ARCHIVE_HPP
#define DIAMOND_DOGS_PLANET_GEN_CONTINUUM_ARCHIVE_HPP

#include "io/MappedFile.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace planet::patch
{
inline constexpr std::array<char, 8> k_PconMagic
{
    'D', 'D', 'P', 'C', 'O', 'N', '0', '1',
};
inline constexpr uint32_t k_PconVersion = 1u;
inline constexpr uint64_t k_PconAlignmentBytes = 64u;

enum class PconElementType : uint32_t
{
    Invalid = 0u,
    Float32 = 1u,
    Uint8 = 2u,
    Uint16 = 3u,
    Int32 = 4u,
};

enum class PconError : uint8_t
{
    Invalid = 0,
    Success = 1,
    InvalidArguments,
    IoError,
    InvalidMagic,
    InvalidVersion,
    CorruptedArchive,
    ChannelNotFound,
    OutOfBounds,
    TypeMismatch,
};

[[nodiscard]] std::string_view ToString(PconError error) noexcept;

struct PconHeader
{
    char Magic[8];
    uint32_t Version;
    uint32_t Flags;
    uint32_t Order;
    uint32_t CellCount;
    uint32_t FrameCount;
    uint32_t MaxFrames;
    uint32_t ChannelCount;
    uint32_t Reserved0;
    uint64_t TableOffsetBytes;
    uint64_t DataOffsetBytes;
    uint64_t TotalFileBytes;
};

static_assert(sizeof(PconHeader) == 64u);

struct PconChannelEntry
{
    char Name[32];
    uint32_t Components;
    uint32_t ElementType;
    uint64_t ByteOffset;
    uint64_t FrameStrideBytes;
    uint64_t ByteLength;
};

static_assert(sizeof(PconChannelEntry) == 64u);

struct PconChannelSpec
{
    std::string Name;
    uint32_t Components;
    PconElementType ElementType;
};

class ContinuumArchiveWriter final
{
public:
    ContinuumArchiveWriter() noexcept;
    ~ContinuumArchiveWriter() noexcept;
    ContinuumArchiveWriter(ContinuumArchiveWriter&& other) noexcept;
    ContinuumArchiveWriter& operator=(ContinuumArchiveWriter&& other) noexcept;
    ContinuumArchiveWriter(const ContinuumArchiveWriter&) = delete;
    ContinuumArchiveWriter& operator=(const ContinuumArchiveWriter&) = delete;

    [[nodiscard]] static std::expected<ContinuumArchiveWriter, PconError> Create(
        const std::filesystem::path& path,
        uint32_t order,
        uint32_t cell_count,
        uint32_t max_frames,
        std::span<const PconChannelSpec> channels,
        foundation::io::MappedFile::StorageIntent storage);

    [[nodiscard]] PconError WriteFloatFrame(std::string_view channel_name,
                                            int32_t frame_index,
                                            std::span<const float> values) noexcept;
    /** Makes the first finished_frame_count frames visible to readers that open the file during the run. */
    [[nodiscard]] PconError PublishFrames(uint32_t finished_frame_count) noexcept;
    [[nodiscard]] PconError Finalize(uint32_t actual_frame_count) noexcept;
    [[nodiscard]] uint64_t TotalFileBytes() const noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    void Close() noexcept;

private:
    foundation::io::MappedFile file;
    PconHeader header{};
    std::vector<PconChannelEntry> entries;
    bool finalized{ false };
};

class ContinuumArchiveReader final
{
public:
    ContinuumArchiveReader() noexcept;
    ~ContinuumArchiveReader() noexcept;
    ContinuumArchiveReader(ContinuumArchiveReader&& other) noexcept;
    ContinuumArchiveReader& operator=(ContinuumArchiveReader&& other) noexcept;
    ContinuumArchiveReader(const ContinuumArchiveReader&) = delete;
    ContinuumArchiveReader& operator=(const ContinuumArchiveReader&) = delete;

    [[nodiscard]] static std::expected<ContinuumArchiveReader, PconError> Open(
        const std::filesystem::path& path);

    /** Reads the count of finished frames again, for a file that a run still writes, and returns it. */
    uint32_t RefreshFrameCount() noexcept;
    [[nodiscard]] const PconHeader& Header() const noexcept;
    [[nodiscard]] std::span<const PconChannelEntry> Channels() const noexcept;
    [[nodiscard]] std::optional<PconChannelEntry> FindChannel(std::string_view channel_name) const noexcept;
    [[nodiscard]] std::span<const float> ReadFloatFrameView(std::string_view channel_name,
                                                            int32_t frame_index) const noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    void Close() noexcept;

private:
    foundation::io::MappedFile file;
    PconHeader header{};
    std::vector<PconChannelEntry> entries;
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CONTINUUM_ARCHIVE_HPP
