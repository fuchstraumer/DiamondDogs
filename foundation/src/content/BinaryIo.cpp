#include "content/BinaryIo.hpp"
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace foundation::content
{
void BinaryWriter::Reserve(size_t byte_capacity)
{
    bytes.reserve(byte_capacity);
}

void BinaryWriter::WriteU8(uint8_t value)
{
    bytes.push_back(static_cast<std::byte>(value));
}

void BinaryWriter::WriteU16(uint16_t value)
{
    bytes.push_back(static_cast<std::byte>(value & 0xFFu));
    bytes.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
}

void BinaryWriter::WriteU32(uint32_t value)
{
    bytes.push_back(static_cast<std::byte>(value & 0xFFu));
    bytes.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
    bytes.push_back(static_cast<std::byte>((value >> 16u) & 0xFFu));
    bytes.push_back(static_cast<std::byte>((value >> 24u) & 0xFFu));
}

void BinaryWriter::WriteU64(uint64_t value)
{
    WriteU32(static_cast<uint32_t>(value & 0xFFFFFFFFull));
    WriteU32(static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFull));
}

void BinaryWriter::WriteI32(int32_t value)
{
    WriteU32(std::bit_cast<uint32_t>(value));
}

void BinaryWriter::WriteFloat(float value)
{
    WriteU32(std::bit_cast<uint32_t>(value));
}

void BinaryWriter::WriteDouble(double value)
{
    WriteU64(std::bit_cast<uint64_t>(value));
}

void BinaryWriter::WriteBytes(std::span<const std::byte> data)
{
    if (data.empty())
    {
        return;
    }

    const size_t start = bytes.size();
    bytes.resize(start + data.size());
    std::memcpy(bytes.data() + start, data.data(), data.size());
}

void BinaryWriter::WriteStringU32(std::string_view text)
{
    WriteU32(static_cast<uint32_t>(text.size()));

    if (!text.empty())
    {
        WriteBytes(std::as_bytes(std::span{ text.data(), text.size() }));
    }
}

std::span<const std::byte> BinaryWriter::Bytes() const noexcept
{
    return bytes;
}

size_t BinaryWriter::Size() const noexcept
{
    return bytes.size();
}

std::vector<std::byte> BinaryWriter::TakeBytes() noexcept
{
    return std::move(bytes);
}

BinaryReader::BinaryReader(std::span<const std::byte> bytes) noexcept :
    data{ bytes }
{
}

size_t BinaryReader::Cursor() const noexcept
{
    return cursor;
}

size_t BinaryReader::Size() const noexcept
{
    return data.size();
}

size_t BinaryReader::Remaining() const noexcept
{
    return data.size() - cursor;
}

bool BinaryReader::AtEnd() const noexcept
{
    return cursor == data.size();
}

bool BinaryReader::Seek(size_t offset) noexcept
{
    if (offset > data.size())
    {
        return false;
    }

    cursor = offset;
    return true;
}

bool BinaryReader::Skip(size_t byte_count) noexcept
{
    if (byte_count > Remaining())
    {
        return false;
    }

    cursor += byte_count;
    return true;
}

bool BinaryReader::MatchMagic(std::span<const std::byte> magic) noexcept
{
    std::span<const std::byte> slice;

    if (!ReadBytes(magic.size(), slice))
    {
        return false;
    }

    return std::memcmp(slice.data(), magic.data(), magic.size()) == 0;
}

bool BinaryReader::MatchMagicBytes(std::span<const uint8_t> magic) noexcept
{
    return MatchMagic(std::as_bytes(magic));
}

bool BinaryReader::ReadU8(uint8_t& out_value) noexcept
{
    if (Remaining() < 1u)
    {
        return false;
    }

    out_value = static_cast<uint8_t>(data[cursor]);
    cursor += 1u;
    return true;
}

bool BinaryReader::ReadU16(uint16_t& out_value) noexcept
{
    if (Remaining() < 2u)
    {
        return false;
    }

    out_value = static_cast<uint16_t>(static_cast<uint16_t>(data[cursor]) |
                                      (static_cast<uint16_t>(data[cursor + 1u]) << 8u));
    cursor += 2u;
    return true;
}

bool BinaryReader::ReadU32(uint32_t& out_value) noexcept
{
    if (!ReadU32At(cursor, out_value))
    {
        return false;
    }

    cursor += 4u;
    return true;
}

bool BinaryReader::ReadU64(uint64_t& out_value) noexcept
{
    if (!ReadU64At(cursor, out_value))
    {
        return false;
    }

    cursor += 8u;
    return true;
}

bool BinaryReader::ReadI32(int32_t& out_value) noexcept
{
    uint32_t bits = 0u;

    if (!ReadU32(bits))
    {
        return false;
    }

    out_value = std::bit_cast<int32_t>(bits);
    return true;
}

bool BinaryReader::ReadFloat(float& out_value) noexcept
{
    uint32_t bits = 0u;

    if (!ReadU32(bits))
    {
        return false;
    }

    out_value = std::bit_cast<float>(bits);
    return true;
}

bool BinaryReader::ReadDouble(double& out_value) noexcept
{
    uint64_t bits = 0u;

    if (!ReadU64(bits))
    {
        return false;
    }

    out_value = std::bit_cast<double>(bits);
    return true;
}

bool BinaryReader::ReadBytes(size_t byte_count, std::span<const std::byte>& out_slice) noexcept
{
    if (byte_count > Remaining())
    {
        return false;
    }

    out_slice = data.subspan(cursor, byte_count);
    cursor += byte_count;
    return true;
}

bool BinaryReader::ReadStringU32(size_t max_bytes, std::string& out_text)
{
    uint32_t length = 0u;

    if (!ReadU32(length) || static_cast<size_t>(length) > max_bytes)
    {
        return false;
    }

    std::span<const std::byte> slice;

    if (!ReadBytes(static_cast<size_t>(length), slice))
    {
        return false;
    }

    out_text.assign(reinterpret_cast<const char*>(slice.data()), slice.size());
    return true;
}

bool BinaryReader::ReadU32At(size_t offset, uint32_t& out_value) const noexcept
{
    if (offset > data.size() || (data.size() - offset) < 4u)
    {
        return false;
    }

    out_value = static_cast<uint32_t>(data[offset]) |
                (static_cast<uint32_t>(data[offset + 1u]) << 8u) |
                (static_cast<uint32_t>(data[offset + 2u]) << 16u) |
                (static_cast<uint32_t>(data[offset + 3u]) << 24u);
    return true;
}

bool BinaryReader::ReadU64At(size_t offset, uint64_t& out_value) const noexcept
{
    uint32_t low = 0u;
    uint32_t high = 0u;

    if (!ReadU32At(offset, low) || !ReadU32At(offset + 4u, high))
    {
        return false;
    }

    out_value = static_cast<uint64_t>(low) | (static_cast<uint64_t>(high) << 32u);
    return true;
}
} // namespace foundation::content
