#include "verity/BlobStore.hpp"
#include "io/TextFile.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <blake3.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    bool IsTwoHexDirName(const std::filesystem::path& path) noexcept;
    bool IsHexChar(char ch) noexcept;
} // namespace

BlobDigest ComputeBlobDigest(std::span<const std::byte> bytes) noexcept
{
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);

    if (!bytes.empty())
    {
        blake3_hasher_update(&hasher, bytes.data(), bytes.size());
    }

    BlobDigest digest{};
    blake3_hasher_finalize(&hasher, digest.Bytes.data(), digest.Bytes.size());
    return digest;
}

BlobStore::BlobStore(std::filesystem::path _blobs_root) :
    blobsRoot{ std::move(_blobs_root) }
{
}

const std::filesystem::path& BlobStore::Root() const noexcept
{
    return blobsRoot;
}

std::filesystem::path BlobStore::PathOf(const BlobDigest& digest) const
{
    const std::string hex = digest.ToHex();
    const std::string level0 = hex.substr(0, 2);
    const std::string level1 = hex.substr(2, 2);
    return blobsRoot / level0 / level1 / (hex + ".bin");
}

BlobWriteResult BlobStore::Write(std::span<const std::byte> bytes) const
{
    const BlobDigest digest = ComputeBlobDigest(bytes);
    const int64_t byteSize = static_cast<int64_t>(bytes.size());
    const std::filesystem::path targetPath = PathOf(digest);

    std::error_code ec;
    const bool alreadyExists = std::filesystem::is_regular_file(targetPath, ec) && !ec;

    if (alreadyExists)
    {
        const uintmax_t existingSize = std::filesystem::file_size(targetPath, ec);

        if (!ec && existingSize == bytes.size())
        {
            const std::optional<std::vector<std::byte>> existingBytes =
                foundation::io::ReadBinaryFile(targetPath);

            if (existingBytes.has_value() && ComputeBlobDigest(*existingBytes) == digest)
            {
                return BlobWriteResult
                {
                    .Code = VerityCode::Success,
                    .Ref = BlobRef{ .Digest = digest, .SizeBytes = byteSize },
                    .Message = {},
                };
            }
        }
    }

    ec.clear();
    std::filesystem::create_directories(targetPath.parent_path(), ec);

    if (ec)
    {
        return BlobWriteResult
        {
            .Code = VerityCode::BlobIoError,
            .Ref = {},
            .Message = "Failed to create blob directory for " + digest.ToHex() + ": " + ec.message(),
        };
    }

    if (!foundation::io::ReplaceBinaryFile(targetPath, bytes))
    {
        return BlobWriteResult
        {
            .Code = VerityCode::BlobIoError,
            .Ref = {},
            .Message = "Failed to write blob file for " + digest.ToHex() + ".",
        };
    }

    return BlobWriteResult
    {
        .Code = VerityCode::Success,
        .Ref = BlobRef{ .Digest = digest, .SizeBytes = byteSize },
        .Message = {},
    };
}

BlobReadResult BlobStore::Read(const BlobRef& expected) const
{
    if (!expected.Digest.IsValid() || expected.SizeBytes < 0)
    {
        return BlobReadResult
        {
            .Code = VerityCode::BlobInvalidDigest,
            .Bytes = {},
            .Message = "Blob reference has an invalid digest or negative size.",
        };
    }

    const std::filesystem::path targetPath = PathOf(expected.Digest);

    if (!Exists(expected.Digest))
    {
        return BlobReadResult
        {
            .Code = VerityCode::BlobNotFound,
            .Bytes = {},
            .Message = "Blob not found: " + expected.Digest.ToHex(),
        };
    }

    std::optional<std::vector<std::byte>> bytes = foundation::io::ReadBinaryFile(targetPath);

    if (!bytes.has_value())
    {
        return BlobReadResult
        {
            .Code = VerityCode::BlobIoError,
            .Bytes = {},
            .Message = "Failed to read blob: " + expected.Digest.ToHex(),
        };
    }

    const int64_t actualSize = static_cast<int64_t>(bytes->size());

    if (actualSize != expected.SizeBytes)
    {
        return BlobReadResult
        {
            .Code = VerityCode::BlobSizeMismatch,
            .Bytes = {},
            .Message = "Blob size mismatch for " + expected.Digest.ToHex() + ": expected " +
                       std::to_string(expected.SizeBytes) + ", got " + std::to_string(actualSize) + ".",
        };
    }

    const BlobDigest actualDigest = ComputeBlobDigest(*bytes);

    if (actualDigest != expected.Digest)
    {
        return BlobReadResult
        {
            .Code = VerityCode::BlobDigestMismatch,
            .Bytes = {},
            .Message = "Blob digest mismatch for " + expected.Digest.ToHex() + ": actual " +
                       actualDigest.ToHex() + ".",
        };
    }

    return BlobReadResult
    {
        .Code = VerityCode::Success,
        .Bytes = std::move(*bytes),
        .Message = {},
    };
}

bool BlobStore::Exists(const BlobDigest& digest) const
{
    if (!digest.IsValid())
    {
        return false;
    }

    std::error_code ec;
    return std::filesystem::is_regular_file(PathOf(digest), ec) && !ec;
}

std::vector<BlobDigest> BlobStore::ListAll() const
{
    std::vector<BlobDigest> digests;
    std::error_code rootEc;

    if (!std::filesystem::is_directory(blobsRoot, rootEc) || rootEc)
    {
        return digests;
    }

    const std::filesystem::directory_iterator endIter;
    std::error_code iter0Ec;

    for (std::filesystem::directory_iterator iter0{ blobsRoot, iter0Ec };
         !iter0Ec && iter0 != endIter;
         iter0.increment(iter0Ec))
    {
        std::error_code entry0Ec;

        if (!iter0->is_directory(entry0Ec) || entry0Ec || !IsTwoHexDirName(iter0->path()))
        {
            continue;
        }

        const std::string level0Name = iter0->path().filename().string();
        std::error_code iter1Ec;

        for (std::filesystem::directory_iterator iter1{ iter0->path(), iter1Ec };
             !iter1Ec && iter1 != endIter;
             iter1.increment(iter1Ec))
        {
            std::error_code entry1Ec;

            if (!iter1->is_directory(entry1Ec) || entry1Ec || !IsTwoHexDirName(iter1->path()))
            {
                continue;
            }

            const std::string level1Name = iter1->path().filename().string();
            std::error_code iter2Ec;

            for (std::filesystem::directory_iterator iter2{ iter1->path(), iter2Ec };
                 !iter2Ec && iter2 != endIter;
                 iter2.increment(iter2Ec))
            {
                std::error_code entry2Ec;

                if (!iter2->is_regular_file(entry2Ec) || entry2Ec)
                {
                    continue;
                }

                const std::filesystem::path fileName = iter2->path().filename();

                if (fileName.extension() != ".bin")
                {
                    continue;
                }

                const std::string stem = fileName.stem().string();
                const std::optional<BlobDigest> parsed = ParseBlobDigest(stem);

                if (!parsed.has_value() || !parsed->IsValid())
                {
                    continue;
                }

                const std::string canonicalHex = parsed->ToHex();

                if (canonicalHex.substr(0, 2) != level0Name || canonicalHex.substr(2, 2) != level1Name)
                {
                    continue;
                }

                digests.push_back(*parsed);
            }
        }
    }

    std::ranges::sort(digests);
    return digests;
}

namespace
{
    bool IsHexChar(char ch) noexcept
    {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
    }

    bool IsTwoHexDirName(const std::filesystem::path& path) noexcept
    {
        const std::string name = path.filename().string();
        return name.size() == 2 && IsHexChar(name[0]) && IsHexChar(name[1]);
    }
} // namespace
} // namespace vy
