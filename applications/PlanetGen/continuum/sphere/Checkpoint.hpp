#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CHECKPOINT_HPP
#define DIAMOND_DOGS_PLANETGEN_CHECKPOINT_HPP

#include "content/HashSink.hpp"
#include "io/MappedFile.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace continuum::sphere
{

enum class CheckpointError : uint8_t
{
    Invalid = 0,
    Success = 1,
    CannotCreate,
    CannotOpen,
    CannotFinish,
    NotACheckpoint,
    OtherVersion,
    Damaged,
};

template<typename T>
using CheckpointResult = std::expected<T, CheckpointError>;

[[nodiscard]] std::string_view ToString(CheckpointError error) noexcept;

struct CheckpointHeader
{
    char Magic[8];
    uint32_t Version;
    uint32_t Order;
    uint32_t CellCount;
    uint32_t BlockCount;
    int32_t Step;
    int32_t ActiveLipSource;
    double StepMy;
    foundation::content::Hash128 StartHash;
    uint64_t TotalBytes;
};

static_assert(sizeof(CheckpointHeader) == 64u);

struct CheckpointBlockEntry
{
    char Name[32];
    uint64_t ByteOffset;
    uint64_t ByteSize;
};

static_assert(sizeof(CheckpointBlockEntry) == 48u);

struct CheckpointBlockSpec
{
    std::string_view Name;
    uint64_t ByteSize;
};

// What the caller knows about the moment. Create fills in the rest of the header.
struct CheckpointMoment
{
    uint32_t Order;
    uint32_t CellCount;
    int32_t Step;
    int32_t ActiveLipSource;
    double StepMy;
    foundation::content::Hash128 StartHash;
};

/** Writes the state of a run as named blocks. The file has a temporary name until Finish, so that a run that
 * dies leaves no checkpoint that looks whole. */
class CheckpointWriter final
{
public:
    ~CheckpointWriter() noexcept;
    CheckpointWriter(CheckpointWriter&& other) noexcept;
    CheckpointWriter& operator=(CheckpointWriter&& other) = delete;
    CheckpointWriter(const CheckpointWriter&) = delete;
    CheckpointWriter& operator=(const CheckpointWriter&) = delete;

    [[nodiscard]] static CheckpointResult<CheckpointWriter> Create(const std::filesystem::path& path,
                                                                   const CheckpointMoment& moment,
                                                                   std::span<const CheckpointBlockSpec> blocks);

    /** Returns the bytes of a block to fill, or an empty span when no block has that name. */
    [[nodiscard]] std::span<std::byte> Block(std::string_view name) noexcept;
    [[nodiscard]] CheckpointError Finish();

private:
    CheckpointWriter() noexcept;

    foundation::io::MappedFile file;
    std::filesystem::path finalPath;
    std::filesystem::path partPath;
    std::vector<CheckpointBlockEntry> entries;
};

class CheckpointReader final
{
public:
    [[nodiscard]] static CheckpointResult<CheckpointReader> Open(const std::filesystem::path& path);

    [[nodiscard]] const CheckpointHeader& Header() const noexcept;
    [[nodiscard]] std::optional<std::span<const std::byte>> Block(std::string_view name) const noexcept;
    [[nodiscard]] std::vector<CheckpointBlockSpec> Blocks() const;

private:
    CheckpointReader() noexcept;

    foundation::io::MappedFile file;
    CheckpointHeader header;
    std::vector<CheckpointBlockEntry> entries;
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_CHECKPOINT_HPP
