#pragma once
#ifndef DIAMOND_DOGS_VERITY_BLOB_STORE_HPP
#define DIAMOND_DOGS_VERITY_BLOB_STORE_HPP
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstddef>
#include <filesystem>
#include <span>
#include <vector>

namespace vy
{
/** @brief Computes the 256-bit BLAKE3 digest of a byte span. */
[[nodiscard]] BlobDigest ComputeBlobDigest(std::span<const std::byte> bytes) noexcept;

/** @brief Content-addressed store for immutable binary payloads under `<blobs_root>/<2>/<2>/<hex>.bin`. */
class BlobStore
{
public:
    explicit BlobStore(std::filesystem::path _blobs_root);

    /** @brief Returns the root directory of the blob store. */
    [[nodiscard]] const std::filesystem::path& Root() const noexcept;

    /** @brief Returns the disk path for a given blob digest. */
    [[nodiscard]] std::filesystem::path PathOf(const BlobDigest& digest) const;

    /** @brief Stores bytes under their BLAKE3 digest atomically and returns the resulting BlobRef. */
    [[nodiscard]] BlobWriteResult Write(std::span<const std::byte> bytes) const;

    /** @brief Reads a blob and verifies both its byte size and BLAKE3 digest against expected. */
    [[nodiscard]] BlobReadResult Read(const BlobRef& expected) const;

    /** @brief Returns true when a regular file exists at the path for digest. */
    [[nodiscard]] bool Exists(const BlobDigest& digest) const;

    /** @brief Scans `<blobs_root>/<2>/<2>` for `.bin` files and returns all valid digests, ignoring `.part` files. */
    [[nodiscard]] std::vector<BlobDigest> ListAll() const;

private:
    std::filesystem::path blobsRoot;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_BLOB_STORE_HPP
