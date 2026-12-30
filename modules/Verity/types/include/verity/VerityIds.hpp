#pragma once
#ifndef DIAMOND_DOGS_VERITY_TYPES_VERITY_IDS_HPP
#define DIAMOND_DOGS_VERITY_TYPES_VERITY_IDS_HPP
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace vy
{
/** @brief A 128-bit random identifier assigned when an asset is created. */
struct AssetId
{
    uint64_t High{ 0 };
    uint64_t Low{ 0 };

    /** @brief Returns true when at least one bit of the identifier is set. */
    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        return High != 0 || Low != 0;
    }

    /** @brief Formats the identifier as a 36-character lowercase UUID v4 string. */
    [[nodiscard]] std::string ToUuidString() const;

    /** @brief Returns the first 6 lowercase hex characters of the identifier for file names. */
    [[nodiscard]] std::string ShortHex() const;

    friend constexpr bool operator==(const AssetId&, const AssetId&) noexcept = default;
    friend constexpr auto operator<=>(const AssetId&, const AssetId&) noexcept = default;
};

/** @brief Parses a strict 36-character UUID string into an AssetId. */
[[nodiscard]] std::optional<AssetId> ParseAssetId(std::string_view text) noexcept;

/** @brief Generates a new RFC 4122 version 4 AssetId using the OS cryptographic RNG. */
[[nodiscard]] AssetId GenerateAssetId() noexcept;

/** @brief A per-asset monotonically increasing identifier for an internal object. Zero is invalid. */
struct ObjectId
{
    uint64_t Value{ 0 };

    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        return Value != 0;
    }

    friend constexpr bool operator==(const ObjectId&, const ObjectId&) noexcept = default;
    friend constexpr auto operator<=>(const ObjectId&, const ObjectId&) noexcept = default;
};

/** @brief A monotonically increasing commit revision number within a host session. */
struct Revision
{
    uint64_t Value{ 0 };

    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        return Value != 0;
    }

    friend constexpr bool operator==(const Revision&, const Revision&) noexcept = default;
    friend constexpr auto operator<=>(const Revision&, const Revision&) noexcept = default;
};

/** @brief A 256-bit BLAKE3 content digest identifying an immutable blob. */
struct BlobDigest
{
    std::array<uint8_t, 32> Bytes{};

    /** @brief Returns true when at least one byte of the digest is non-zero. */
    [[nodiscard]] constexpr bool IsValid() const noexcept
    {
        for (const uint8_t byte : Bytes)
        {
            if (byte != 0)
            {
                return true;
            }
        }

        return false;
    }

    /** @brief Formats the digest as a 64-character lowercase hexadecimal string. */
    [[nodiscard]] std::string ToHex() const;

    friend constexpr bool operator==(const BlobDigest&, const BlobDigest&) noexcept = default;
    friend constexpr auto operator<=>(const BlobDigest&, const BlobDigest&) noexcept = default;
};

/** @brief Parses a strict 64-character hexadecimal string into a BlobDigest. */
[[nodiscard]] std::optional<BlobDigest> ParseBlobDigest(std::string_view text) noexcept;

struct AssetIdHasher
{
    [[nodiscard]] size_t operator()(const AssetId& id) const noexcept;
};

struct ObjectIdHasher
{
    [[nodiscard]] size_t operator()(const ObjectId& id) const noexcept;
};

struct BlobDigestHasher
{
    [[nodiscard]] size_t operator()(const BlobDigest& digest) const noexcept;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_TYPES_VERITY_IDS_HPP
