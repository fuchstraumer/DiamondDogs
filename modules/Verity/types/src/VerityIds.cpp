#include "verity/VerityIds.hpp"
#include <cstdlib>
#include <cstring>
#include <span>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#elif defined(__linux__)
#include <sys/random.h>
#else
#include <stdlib.h>
#endif

namespace vy
{
namespace
{
    constexpr std::array<char, 16> k_HexDigits
    {
        '0', '1', '2', '3', '4', '5', '6', '7',
        '8', '9', 'a', 'b', 'c', 'd', 'e', 'f',
    };

    int32_t HexNibble(char ch) noexcept;
    void WriteByteHex(uint8_t byte, char* out) noexcept;
    bool ParseHexBytes(std::string_view text, std::span<uint8_t> out) noexcept;
    uint64_t ReadBigEndian64(const uint8_t* bytes) noexcept;
    void WriteBigEndian64(uint64_t value, uint8_t* out) noexcept;
    void FillRandomBytes(std::span<uint8_t, 16> bytes) noexcept;
    uint64_t Mix64(uint64_t value) noexcept;
} // namespace

std::string AssetId::ToUuidString() const
{
    std::array<uint8_t, 16> bytes{};
    WriteBigEndian64(High, bytes.data());
    WriteBigEndian64(Low, bytes.data() + 8);

    std::string result(36, '-');
    int32_t outIndex = 0;

    for (int32_t byteIndex = 0; byteIndex < 16; ++byteIndex)
    {
        if (byteIndex == 4 || byteIndex == 6 || byteIndex == 8 || byteIndex == 10)
        {
            ++outIndex;
        }

        WriteByteHex(bytes[static_cast<size_t>(byteIndex)], result.data() + outIndex);
        outIndex += 2;
    }

    return result;
}

std::string AssetId::ShortHex() const
{
    std::string result(6, '0');
    const uint8_t b0 = static_cast<uint8_t>((High >> 56) & 0xFFu);
    const uint8_t b1 = static_cast<uint8_t>((High >> 48) & 0xFFu);
    const uint8_t b2 = static_cast<uint8_t>((High >> 40) & 0xFFu);

    WriteByteHex(b0, result.data());
    WriteByteHex(b1, result.data() + 2);
    WriteByteHex(b2, result.data() + 4);

    return result;
}

std::optional<AssetId> ParseAssetId(std::string_view text) noexcept
{
    if (text.size() != 36)
    {
        return std::nullopt;
    }

    if (text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-')
    {
        return std::nullopt;
    }

    std::array<uint8_t, 16> bytes{};
    int32_t textIndex = 0;

    for (int32_t byteIndex = 0; byteIndex < 16; ++byteIndex)
    {
        if (byteIndex == 4 || byteIndex == 6 || byteIndex == 8 || byteIndex == 10)
        {
            ++textIndex;
        }

        const int32_t high = HexNibble(text[static_cast<size_t>(textIndex)]);
        const int32_t low = HexNibble(text[static_cast<size_t>(textIndex + 1)]);

        if (high < 0 || low < 0)
        {
            return std::nullopt;
        }

        bytes[static_cast<size_t>(byteIndex)] = static_cast<uint8_t>((high << 4) | low);
        textIndex += 2;
    }

    AssetId id{};
    id.High = ReadBigEndian64(bytes.data());
    id.Low = ReadBigEndian64(bytes.data() + 8);

    return id;
}

AssetId GenerateAssetId() noexcept
{
    std::array<uint8_t, 16> bytes{};
    FillRandomBytes(bytes);

    // Set RFC 4122 version 4 and variant 10 bits.
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x40u);
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);

    AssetId id{};
    id.High = ReadBigEndian64(bytes.data());
    id.Low = ReadBigEndian64(bytes.data() + 8);

    return id;
}

std::string BlobDigest::ToHex() const
{
    std::string result(64, '0');

    for (int32_t index = 0; index < 32; ++index)
    {
        WriteByteHex(Bytes[static_cast<size_t>(index)], result.data() + (index * 2));
    }

    return result;
}

std::optional<BlobDigest> ParseBlobDigest(std::string_view text) noexcept
{
    if (text.size() != 64)
    {
        return std::nullopt;
    }

    BlobDigest digest{};

    if (!ParseHexBytes(text, digest.Bytes))
    {
        return std::nullopt;
    }

    return digest;
}

size_t AssetIdHasher::operator()(const AssetId& id) const noexcept
{
    return static_cast<size_t>(Mix64(id.High ^ Mix64(id.Low)));
}

size_t ObjectIdHasher::operator()(const ObjectId& id) const noexcept
{
    return static_cast<size_t>(Mix64(id.Value));
}

size_t BlobDigestHasher::operator()(const BlobDigest& digest) const noexcept
{
    uint64_t word = 0;
    std::memcpy(&word, digest.Bytes.data(), sizeof(word));
    return static_cast<size_t>(word);
}

namespace
{
    int32_t HexNibble(char ch) noexcept
    {
        if (ch >= '0' && ch <= '9')
        {
            return ch - '0';
        }

        if (ch >= 'a' && ch <= 'f')
        {
            return (ch - 'a') + 10;
        }

        if (ch >= 'A' && ch <= 'F')
        {
            return (ch - 'A') + 10;
        }

        return -1;
    }

    void WriteByteHex(uint8_t byte, char* out) noexcept
    {
        out[0] = k_HexDigits[static_cast<size_t>((byte >> 4) & 0x0Fu)];
        out[1] = k_HexDigits[static_cast<size_t>(byte & 0x0Fu)];
    }

    bool ParseHexBytes(std::string_view text, std::span<uint8_t> out) noexcept
    {
        if (text.size() != out.size() * 2)
        {
            return false;
        }

        for (size_t index = 0; index < out.size(); ++index)
        {
            const int32_t high = HexNibble(text[index * 2]);
            const int32_t low = HexNibble(text[(index * 2) + 1]);

            if (high < 0 || low < 0)
            {
                return false;
            }

            out[index] = static_cast<uint8_t>((high << 4) | low);
        }

        return true;
    }

    uint64_t ReadBigEndian64(const uint8_t* bytes) noexcept
    {
        uint64_t value = 0;

        for (int32_t index = 0; index < 8; ++index)
        {
            value = (value << 8) | static_cast<uint64_t>(bytes[index]);
        }

        return value;
    }

    void WriteBigEndian64(uint64_t value, uint8_t* out) noexcept
    {
        for (int32_t index = 7; index >= 0; --index)
        {
            out[index] = static_cast<uint8_t>(value & 0xFFu);
            value >>= 8;
        }
    }

    void FillRandomBytes(std::span<uint8_t, 16> bytes) noexcept
    {
#if defined(_WIN32)
        const NTSTATUS status = BCryptGenRandom(
            nullptr,
            reinterpret_cast<PUCHAR>(bytes.data()),
            static_cast<ULONG>(bytes.size()),
            BCRYPT_USE_SYSTEM_PREFERRED_RNG);

        if (status != 0)
        {
            std::abort();
        }
#elif defined(__linux__)
        size_t filled = 0;

        while (filled < bytes.size())
        {
            const ssize_t count = getrandom(bytes.data() + filled, bytes.size() - filled, 0);

            if (count <= 0)
            {
                std::abort();
            }

            filled += static_cast<size_t>(count);
        }
#else
        arc4random_buf(bytes.data(), bytes.size());
#endif
    }

    uint64_t Mix64(uint64_t value) noexcept
    {
        value ^= value >> 30;
        value *= 0xbf58476d1ce4e5b9ull;
        value ^= value >> 27;
        value *= 0x94d049bb133111ebull;
        value ^= value >> 31;
        return value;
    }
} // namespace
} // namespace vy
