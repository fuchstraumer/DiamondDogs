#include "io/TextFile.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/BlobStore.hpp"
#include "verity/VerityIds.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace
{
std::vector<std::byte> MakeBytes(std::string_view text)
{
    std::vector<std::byte> bytes;
    bytes.reserve(text.size());

    for (const char ch : text)
    {
        bytes.push_back(static_cast<std::byte>(ch));
    }

    return bytes;
}

class BlobStoreTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::AssetId unique = vy::GenerateAssetId();
        tempRoot = std::filesystem::temp_directory_path() / ("vy_blob_test_" + unique.ShortHex());
        std::filesystem::remove_all(tempRoot);
        std::filesystem::create_directories(tempRoot);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
    }

    std::filesystem::path tempRoot;
};
} // namespace

TEST_F(BlobStoreTest, EmptyInputMatchesKnownBlake3Vector)
{
    const vy::BlobDigest digest = vy::ComputeBlobDigest({});
    EXPECT_EQ(digest.ToHex(), "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
}

TEST_F(BlobStoreTest, WriteReadRoundTripAndIdempotentDuplicate)
{
    const vy::BlobStore store{ tempRoot / "blobs" };
    const std::vector<std::byte> payload = MakeBytes("hello verity content store");

    const vy::BlobWriteResult first = store.Write(payload);
    ASSERT_TRUE(first.Succeeded()) << first.Message;
    EXPECT_TRUE(first.Ref.Digest.IsValid());
    EXPECT_EQ(first.Ref.SizeBytes, static_cast<int64_t>(payload.size()));
    EXPECT_TRUE(store.Exists(first.Ref.Digest));

    const vy::BlobWriteResult duplicate = store.Write(payload);
    ASSERT_TRUE(duplicate.Succeeded()) << duplicate.Message;
    EXPECT_EQ(duplicate.Ref, first.Ref);

    const vy::BlobReadResult read = store.Read(first.Ref);
    ASSERT_TRUE(read.Succeeded()) << read.Message;
    EXPECT_EQ(read.Bytes, payload);
}

TEST_F(BlobStoreTest, DetectsCorruptedTruncatedAndMissingBlobs)
{
    const vy::BlobStore store{ tempRoot / "blobs" };
    const std::vector<std::byte> payload = MakeBytes("integrity check payload");

    const vy::BlobWriteResult written = store.Write(payload);
    ASSERT_TRUE(written.Succeeded()) << written.Message;

    const std::filesystem::path blobPath = store.PathOf(written.Ref.Digest);

    // Flip one byte to simulate silent corruption.
    std::vector<std::byte> corrupted = payload;
    corrupted[0] = static_cast<std::byte>(static_cast<uint8_t>(corrupted[0]) ^ 0xFFu);
    ASSERT_TRUE(foundation::io::ReplaceBinaryFile(blobPath, corrupted));

    const vy::BlobReadResult badDigest = store.Read(written.Ref);
    EXPECT_EQ(badDigest.Code, vy::VerityCode::BlobDigestMismatch);

    // Truncate to simulate partial write.
    const std::vector<std::byte> truncated(payload.begin(), payload.begin() + 5);
    ASSERT_TRUE(foundation::io::ReplaceBinaryFile(blobPath, truncated));

    const vy::BlobReadResult badSize = store.Read(written.Ref);
    EXPECT_EQ(badSize.Code, vy::VerityCode::BlobSizeMismatch);

    // Missing blob.
    std::filesystem::remove(blobPath);
    const vy::BlobReadResult missing = store.Read(written.Ref);
    EXPECT_EQ(missing.Code, vy::VerityCode::BlobNotFound);

    // Invalid digest.
    const vy::BlobReadResult invalid = store.Read(vy::BlobRef{});
    EXPECT_EQ(invalid.Code, vy::VerityCode::BlobInvalidDigest);
}

TEST_F(BlobStoreTest, ListAllReturnsStoredDigestsAndIgnoresPartFiles)
{
    const std::filesystem::path blobsRoot = tempRoot / "blobs";
    const vy::BlobStore store{ blobsRoot };

    const vy::BlobWriteResult a = store.Write(MakeBytes("alpha"));
    const vy::BlobWriteResult b = store.Write(MakeBytes("beta"));
    const vy::BlobWriteResult empty = store.Write({});
    ASSERT_TRUE(a.Succeeded());
    ASSERT_TRUE(b.Succeeded());
    ASSERT_TRUE(empty.Succeeded());

    const std::filesystem::path partPath = store.PathOf(a.Ref.Digest).string() + ".part";
    ASSERT_TRUE(foundation::io::ReplaceBinaryFile(partPath, MakeBytes("partial")));

    // Place a valid-named .bin inside the wrong shard directory; ListAll must skip it.
    const std::filesystem::path wrongShardDir = blobsRoot / "00" / "00";
    std::filesystem::create_directories(wrongShardDir);
    const std::string fakeHex = "ff" + std::string(62, '1');
    ASSERT_TRUE(foundation::io::ReplaceBinaryFile(wrongShardDir / (fakeHex + ".bin"), MakeBytes("wrong")));

    const std::vector<vy::BlobDigest> listed = store.ListAll();
    ASSERT_EQ(listed.size(), 3u);
    EXPECT_EQ(std::ranges::find(listed, a.Ref.Digest) != listed.end(), true);
    EXPECT_EQ(std::ranges::find(listed, b.Ref.Digest) != listed.end(), true);
    EXPECT_EQ(std::ranges::find(listed, empty.Ref.Digest) != listed.end(), true);
}

TEST_F(BlobStoreTest, ConstexprBlake3MatchesThirdPartyBlake3)
{
    const std::array<size_t, 10> lengths
    {
        0u, 1u, 63u, 64u, 65u, 1023u, 1024u, 1025u, 2048u, 3000u,
    };

    for (const size_t length : lengths)
    {
        std::vector<uint8_t> raw(length);
        std::vector<std::byte> bytes(length);

        for (size_t i = 0u; i < length; ++i)
        {
            const uint8_t value = static_cast<uint8_t>(i % 251u);
            raw[i] = value;
            bytes[i] = static_cast<std::byte>(value);
        }

        const vy::BlobDigest reference = vy::ComputeBlobDigest(bytes);

        foundation::reflect::detail::Blake3Hasher hasher;
        hasher.Update(std::span<const uint8_t>{ raw });
        const std::array<uint8_t, 32> actual = hasher.Finalize();

        EXPECT_EQ(actual, reference.Bytes) << "Mismatch at length " << length;
    }
}
