#include "io/MappedFile.hpp"
#include <gtest/gtest.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace
{
    using foundation::io::MappedFile;
    using foundation::io::MappedFileAccess;
    using foundation::io::MappedFileResult;

    [[nodiscard]] std::filesystem::path MakeTempFilePath(std::string_view suffix);
}

TEST(MappedFileTest, CreateWriteFlushAndReopenReadOnly)
{
    const std::filesystem::path path = MakeTempFilePath("roundtrip.bin");
    std::error_code ec{};
    std::filesystem::remove(path, ec);

    constexpr uint64_t k_Size = 256u;
    std::vector<std::byte> expected(static_cast<size_t>(k_Size));

    for (size_t i = 0u; i < expected.size(); ++i)
    {
        expected[i] = static_cast<std::byte>((i * 37u + 13u) & 0xFFu);
    }

    {
        std::expected<MappedFile, MappedFileResult> created = MappedFile::CreateReadWrite(path, k_Size);
        ASSERT_TRUE(created.has_value()) << foundation::io::ToString(created.error());
        EXPECT_TRUE(created->IsOpen());
        EXPECT_EQ(created->Access(), MappedFileAccess::ReadWrite);
        EXPECT_EQ(created->ByteSize(), k_Size);

        std::span<std::byte> dst = created->WriteBytes();
        ASSERT_EQ(dst.size(), expected.size());
        std::memcpy(dst.data(), expected.data(), expected.size());
        EXPECT_EQ(created->Flush(), MappedFileResult::Success);
    }

    {
        std::expected<MappedFile, MappedFileResult> opened = MappedFile::OpenReadOnly(path);
        ASSERT_TRUE(opened.has_value()) << foundation::io::ToString(opened.error());
        EXPECT_TRUE(opened->IsOpen());
        EXPECT_EQ(opened->Access(), MappedFileAccess::ReadOnly);
        EXPECT_EQ(opened->ByteSize(), k_Size);
        EXPECT_TRUE(opened->WriteBytes().empty());

        std::span<const std::byte> src = opened->ReadBytes();
        ASSERT_EQ(src.size(), expected.size());
        EXPECT_EQ(std::memcmp(src.data(), expected.data(), expected.size()), 0);
    }

    std::filesystem::remove(path, ec);
}

TEST(MappedFileTest, OpenReadWriteModifiesInPlace)
{
    const std::filesystem::path path = MakeTempFilePath("modify.bin");
    std::error_code ec{};
    std::filesystem::remove(path, ec);

    constexpr uint64_t k_Size = 64u;
    {
        std::expected<MappedFile, MappedFileResult> created = MappedFile::CreateReadWrite(path, k_Size);
        ASSERT_TRUE(created.has_value());
        std::span<std::byte> dst = created->WriteBytes();
        std::memset(dst.data(), 0x11, dst.size());
        ASSERT_EQ(created->Flush(), MappedFileResult::Success);
    }

    {
        std::expected<MappedFile, MappedFileResult> rw = MappedFile::OpenReadWrite(path);
        ASSERT_TRUE(rw.has_value());
        std::span<std::byte> dst = rw->WriteBytes();
        ASSERT_EQ(dst.size(), static_cast<size_t>(k_Size));
        dst[0] = static_cast<std::byte>(0xAAu);
        dst[63] = static_cast<std::byte>(0x55u);
        ASSERT_EQ(rw->Flush(), MappedFileResult::Success);
    }

    {
        std::expected<MappedFile, MappedFileResult> ro = MappedFile::OpenReadOnly(path);
        ASSERT_TRUE(ro.has_value());
        std::span<const std::byte> src = ro->ReadBytes();
        EXPECT_EQ(static_cast<uint8_t>(src[0]), 0xAAu);
        EXPECT_EQ(static_cast<uint8_t>(src[1]), 0x11u);
        EXPECT_EQ(static_cast<uint8_t>(src[63]), 0x55u);
    }

    std::filesystem::remove(path, ec);
}

TEST(MappedFileTest, ReportsErrorCodesForInvalidArgumentsAndMissingFiles)
{
    const std::filesystem::path missing = MakeTempFilePath("does_not_exist_12345.bin");
    std::error_code ec{};
    std::filesystem::remove(missing, ec);

    std::expected<MappedFile, MappedFileResult> emptyCreate = MappedFile::CreateReadWrite(missing, 0u);
    ASSERT_FALSE(emptyCreate.has_value());
    EXPECT_EQ(emptyCreate.error(), MappedFileResult::InvalidArguments);

    std::expected<MappedFile, MappedFileResult> emptyPath = MappedFile::OpenReadOnly(std::filesystem::path{});
    ASSERT_FALSE(emptyPath.has_value());
    EXPECT_EQ(emptyPath.error(), MappedFileResult::InvalidArguments);

    std::expected<MappedFile, MappedFileResult> openMissingRo = MappedFile::OpenReadOnly(missing);
    ASSERT_FALSE(openMissingRo.has_value());
    EXPECT_EQ(openMissingRo.error(), MappedFileResult::OpenFailed);

    std::expected<MappedFile, MappedFileResult> openMissingRw = MappedFile::OpenReadWrite(missing);
    ASSERT_FALSE(openMissingRw.has_value());
    EXPECT_EQ(openMissingRw.error(), MappedFileResult::OpenFailed);

    MappedFile closed{};
    EXPECT_FALSE(closed.IsOpen());
    EXPECT_EQ(closed.Flush(), MappedFileResult::InvalidArguments);
    EXPECT_TRUE(closed.ReadBytes().empty());
    EXPECT_TRUE(closed.WriteBytes().empty());
}

TEST(MappedFileTest, MoveTransfersOwnershipCleanly)
{
    const std::filesystem::path path = MakeTempFilePath("move.bin");
    std::error_code ec{};
    std::filesystem::remove(path, ec);

    constexpr uint64_t k_Size = 128u;
    std::expected<MappedFile, MappedFileResult> created = MappedFile::CreateReadWrite(path, k_Size);
    ASSERT_TRUE(created.has_value());

    MappedFile moved{ std::move(*created) };
    EXPECT_FALSE(created->IsOpen());
    EXPECT_EQ(created->ByteSize(), 0u);
    EXPECT_TRUE(moved.IsOpen());
    EXPECT_EQ(moved.ByteSize(), k_Size);

    MappedFile assigned{};
    assigned = std::move(moved);
    EXPECT_FALSE(moved.IsOpen());
    EXPECT_TRUE(assigned.IsOpen());
    EXPECT_EQ(assigned.ByteSize(), k_Size);

    assigned.Close();
    EXPECT_FALSE(assigned.IsOpen());

    std::filesystem::remove(path, ec);
}

namespace
{
    std::filesystem::path MakeTempFilePath(std::string_view suffix)
    {
        return std::filesystem::temp_directory_path() / ("dd_mapped_file_test_" + std::string{ suffix });
    }
}
