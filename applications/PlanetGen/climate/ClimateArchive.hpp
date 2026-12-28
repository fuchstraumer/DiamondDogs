#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_ARCHIVE_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_ARCHIVE_HPP

#include "io/MappedFile.hpp"
#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace planet::climate
{
inline constexpr std::array<char, 8> k_PclmMagic
{
    'D', 'D', 'P', 'C', 'L', 'M', '0', '1',
};
inline constexpr uint32_t k_PclmVersion = 1u;
inline constexpr uint64_t k_PclmAlignmentBytes = 64u;

enum class PclmElementType : uint32_t
{
    Invalid = 0u,
    Float32 = 1u,
    Uint8 = 2u,
};

enum class PclmError : uint8_t
{
    Invalid = 0,
    Success = 1,
    InvalidArguments,
    IoError,
    InvalidMagic,
    InvalidVersion,
    CorruptedArchive,
    ChannelNotFound,
    TypeMismatch,
};

[[nodiscard]] std::string_view ToString(PclmError error) noexcept;

struct PclmHeader
{
    char Magic[8];
    uint32_t Version;
    uint32_t Flags;
    uint32_t Order;
    uint32_t CellCount;
    uint32_t MonthCount;
    uint32_t ChannelCount;
    uint64_t TableOffsetBytes;
    uint64_t DataOffsetBytes;
    uint64_t TotalFileBytes;
    uint64_t Reserved0;
};

static_assert(sizeof(PclmHeader) == 64u);

struct PclmChannelEntry
{
    char Name[32];
    uint32_t Components;
    uint32_t ElementType;
    uint64_t ByteOffset;
    uint64_t ByteLength;
    uint64_t Reserved0;
};

static_assert(sizeof(PclmChannelEntry) == 64u);

struct PclmChannelSpec
{
    std::string_view Name;
    uint32_t Components;
    PclmElementType ElementType;
};

class ClimateArchiveWriter final
{
public:
    ClimateArchiveWriter() noexcept;
    ~ClimateArchiveWriter() noexcept;
    ClimateArchiveWriter(ClimateArchiveWriter&& other) noexcept;
    ClimateArchiveWriter& operator=(ClimateArchiveWriter&& other) noexcept;
    ClimateArchiveWriter(const ClimateArchiveWriter&) = delete;
    ClimateArchiveWriter& operator=(const ClimateArchiveWriter&) = delete;

    [[nodiscard]] static std::expected<ClimateArchiveWriter, PclmError> Create(
        const std::filesystem::path& path,
        uint32_t order,
        uint32_t cell_count,
        uint32_t month_count,
        std::span<const PclmChannelSpec> channels);

    [[nodiscard]] PclmError WriteFloatChannel(std::string_view channel_name,
                                              std::span<const float> values) noexcept;
    [[nodiscard]] PclmError WriteFloatChannel(int32_t channel_index,
                                              std::span<const float> values) noexcept;
    [[nodiscard]] PclmError WriteUint8Channel(std::string_view channel_name,
                                              std::span<const uint8_t> values) noexcept;
    [[nodiscard]] PclmError WriteUint8Channel(int32_t channel_index,
                                              std::span<const uint8_t> values) noexcept;
    [[nodiscard]] std::span<float> MapFloatChannel(std::string_view channel_name) noexcept;
    [[nodiscard]] std::span<float> MapFloatChannel(int32_t channel_index) noexcept;
    [[nodiscard]] std::span<uint8_t> MapUint8Channel(std::string_view channel_name) noexcept;
    [[nodiscard]] std::span<uint8_t> MapUint8Channel(int32_t channel_index) noexcept;
    [[nodiscard]] PclmError Finalize() noexcept;
    [[nodiscard]] uint64_t TotalFileBytes() const noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    void Close() noexcept;

private:
    foundation::io::MappedFile file;
    PclmHeader header{};
    std::vector<PclmChannelEntry> entries;
    bool finalized{ false };
};

class ClimateArchiveReader final
{
public:
    ClimateArchiveReader() noexcept;
    ~ClimateArchiveReader() noexcept;
    ClimateArchiveReader(ClimateArchiveReader&& other) noexcept;
    ClimateArchiveReader& operator=(ClimateArchiveReader&& other) noexcept;
    ClimateArchiveReader(const ClimateArchiveReader&) = delete;
    ClimateArchiveReader& operator=(const ClimateArchiveReader&) = delete;

    [[nodiscard]] static std::expected<ClimateArchiveReader, PclmError> Open(
        const std::filesystem::path& path);

    [[nodiscard]] const PclmHeader& Header() const noexcept;
    [[nodiscard]] std::span<const PclmChannelEntry> Channels() const noexcept;
    [[nodiscard]] std::optional<PclmChannelEntry> FindChannel(std::string_view channel_name) const noexcept;
    [[nodiscard]] std::span<const float> ReadFloatChannelView(std::string_view channel_name) const noexcept;
    [[nodiscard]] std::span<const float> ReadFloatChannelMonthView(std::string_view channel_name,
                                                                   uint32_t month_index) const noexcept;
    [[nodiscard]] std::span<const uint8_t> ReadUint8ChannelView(std::string_view channel_name) const noexcept;
    void Prefetch() const noexcept;
    [[nodiscard]] bool IsOpen() const noexcept;
    void Close() noexcept;

private:
    foundation::io::MappedFile file;
    PclmHeader header{};
    std::vector<PclmChannelEntry> entries;
};
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_ARCHIVE_HPP
