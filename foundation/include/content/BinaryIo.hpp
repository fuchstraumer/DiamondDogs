#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_CONTENT_BINARY_IO_HPP
#define DIAMOND_DOGS_FOUNDATION_CONTENT_BINARY_IO_HPP
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace foundation::content
{
/** @brief Sequential little-endian binary writer that builds an owned byte buffer in memory. */
class BinaryWriter final
{
public:
    BinaryWriter() = default;

    /** @brief Reserves at least byte_capacity bytes in the underlying buffer. */
    void Reserve(size_t byte_capacity);

    void WriteU8(uint8_t value);
    void WriteU16(uint16_t value);
    void WriteU32(uint32_t value);
    void WriteU64(uint64_t value);
    void WriteI32(int32_t value);
    void WriteFloat(float value);
    void WriteDouble(double value);
    void WriteBytes(std::span<const std::byte> data);

    /** @brief Writes a uint32_t byte length followed by the UTF-8 bytes of text. */
    void WriteStringU32(std::string_view text);

    /** @brief Appends a contiguous span of trivially copyable values using one bulk copy. */
    template<typename T>
        requires std::is_trivially_copyable_v<T>
    void WriteTrivialSpan(std::span<const T> items)
    {
        static_assert(std::endian::native == std::endian::little,
                      "BinaryWriter::WriteTrivialSpan requires a little-endian host");

        if (items.empty())
        {
            return;
        }

        WriteBytes(std::as_bytes(items));
    }

    /** @brief Appends one trivially copyable value in host little-endian layout. */
    template<typename T>
        requires std::is_trivially_copyable_v<T>
    void WriteTrivial(const T& value)
    {
        WriteTrivialSpan<T>(std::span<const T>{ &value, 1u });
    }

    [[nodiscard]] std::span<const std::byte> Bytes() const noexcept;
    [[nodiscard]] size_t Size() const noexcept;

    /** @brief Moves the accumulated buffer out and leaves this writer empty. */
    [[nodiscard]] std::vector<std::byte> TakeBytes() noexcept;

private:
    std::vector<std::byte> bytes;
};

/** @brief Bounds-checked little-endian binary reader over an immutable byte span. */
class BinaryReader final
{
public:
    explicit BinaryReader(std::span<const std::byte> bytes) noexcept;

    [[nodiscard]] size_t Cursor() const noexcept;
    [[nodiscard]] size_t Size() const noexcept;
    [[nodiscard]] size_t Remaining() const noexcept;
    [[nodiscard]] bool AtEnd() const noexcept;

    [[nodiscard]] bool Seek(size_t offset) noexcept;
    [[nodiscard]] bool Skip(size_t byte_count) noexcept;

    [[nodiscard]] bool MatchMagic(std::span<const std::byte> magic) noexcept;
    [[nodiscard]] bool MatchMagicBytes(std::span<const uint8_t> magic) noexcept;

    [[nodiscard]] bool ReadU8(uint8_t& out_value) noexcept;
    [[nodiscard]] bool ReadU16(uint16_t& out_value) noexcept;
    [[nodiscard]] bool ReadU32(uint32_t& out_value) noexcept;
    [[nodiscard]] bool ReadU64(uint64_t& out_value) noexcept;
    [[nodiscard]] bool ReadI32(int32_t& out_value) noexcept;
    [[nodiscard]] bool ReadFloat(float& out_value) noexcept;
    [[nodiscard]] bool ReadDouble(double& out_value) noexcept;
    [[nodiscard]] bool ReadBytes(size_t byte_count, std::span<const std::byte>& out_slice) noexcept;

    /** @brief Reads a uint32_t length-prefixed string, rejecting lengths above max_bytes. */
    [[nodiscard]] bool ReadStringU32(size_t max_bytes, std::string& out_text);

    [[nodiscard]] bool ReadU32At(size_t offset, uint32_t& out_value) const noexcept;
    [[nodiscard]] bool ReadU64At(size_t offset, uint64_t& out_value) const noexcept;

    /** @brief Reads one trivially copyable value in little-endian layout. */
    template<typename T>
        requires std::is_trivially_copyable_v<T>
    [[nodiscard]] bool ReadTrivial(T& out_value) noexcept
    {
        static_assert(std::endian::native == std::endian::little,
                      "BinaryReader::ReadTrivial requires a little-endian host");

        std::span<const std::byte> slice;

        if (!ReadBytes(sizeof(T), slice))
        {
            return false;
        }

        std::memcpy(&out_value, slice.data(), sizeof(T));
        return true;
    }

    /** @brief Reads count trivially copyable elements with overflow-safe bounds checks and one bulk copy. */
    template<typename T>
        requires std::is_trivially_copyable_v<T>
    [[nodiscard]] bool ReadTrivialArray(size_t count, std::vector<T>& out_items)
    {
        static_assert(std::endian::native == std::endian::little,
                      "BinaryReader::ReadTrivialArray requires a little-endian host");

        if (count > (Remaining() / sizeof(T)))
        {
            return false;
        }

        const size_t byteCount = count * sizeof(T);
        std::span<const std::byte> slice;

        if (!ReadBytes(byteCount, slice))
        {
            return false;
        }

        out_items.resize(count);

        if (byteCount > 0u)
        {
            std::memcpy(out_items.data(), slice.data(), byteCount);
        }

        return true;
    }

private:
    std::span<const std::byte> data;
    size_t cursor{ 0u };
};
} // namespace foundation::content

#endif // !DIAMOND_DOGS_FOUNDATION_CONTENT_BINARY_IO_HPP
