#include "io/FileStorage.hpp"
#include "io/MappedFile.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
    using foundation::io::MappedFile;
    using foundation::io::MappedFileResult;
    using AccessOrdering = MappedFile::AccessOrdering;
    using AccessQualifier = MappedFile::AccessQualifier;
    using OpenOptions = MappedFile::OpenOptions;
    using ShareIntent = MappedFile::ShareIntent;
    using StorageIntent = MappedFile::StorageIntent;
    using OpenResult = std::expected<MappedFile, MappedFileResult>;

    // More than two steps of the 64 KB at which Windows can start a view
    constexpr uint64_t k_RangeFileSize = 200'000u;

    [[nodiscard]] std::filesystem::path MakeTempFilePath(std::string_view suffix);
    [[nodiscard]] OpenResult CreateTestFile(const std::filesystem::path& path, uint64_t byte_size);
    [[nodiscard]] OpenResult OpenAs(const std::filesystem::path& path, AccessQualifier qualifier, ShareIntent sharing);
    [[nodiscard]] OpenResult OpenRange(const std::filesystem::path& path,
                                       AccessQualifier qualifier,
                                       uint64_t offset,
                                       uint64_t size);
    [[nodiscard]] std::byte PatternByte(uint64_t position) noexcept;
    void WritePatternFile(const std::filesystem::path& path, uint64_t byte_size);
}

TEST(FileStorageTest, AFinishedFileIsCompressedInPlaceAndReadsTheSame)
{
    constexpr uint64_t k_Size = 1'000'000u;
    const std::filesystem::path path = MakeTempFilePath("compressed.bin");
    std::error_code ec{};
    std::filesystem::remove(path, ec);

    {
        OpenResult created = CreateTestFile(path, k_Size);
        ASSERT_TRUE(created.has_value());
        std::ranges::fill(created->WriteBytes(), std::byte{ 5 });
        ASSERT_EQ(created->FlushDurable(), MappedFileResult::Success);
        // another handle is open
        EXPECT_FALSE(foundation::io::CompressFile(path));
    }

    EXPECT_GE(foundation::io::SizeOnDisk(path).value_or(0u), k_Size);

    if (!foundation::io::CompressFile(path))
    {
        GTEST_SKIP() << "the volume of the temporary folder cannot compress";
    }

    EXPECT_LT(foundation::io::SizeOnDisk(path).value_or(k_Size), k_Size / 2u);
    EXPECT_EQ(std::filesystem::file_size(path), k_Size);

    {
        const OpenResult opened = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::Exclusive);
        ASSERT_TRUE(opened.has_value());
        EXPECT_EQ(std::ranges::count(opened->ReadBytes(), std::byte{ 5 }), static_cast<std::ptrdiff_t>(k_Size));
    }

    std::filesystem::remove(path, ec);
    EXPECT_FALSE(foundation::io::SizeOnDisk(path).has_value());
    EXPECT_FALSE(foundation::io::CompressFile(path));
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
        OpenResult created = CreateTestFile(path, k_Size);
        ASSERT_TRUE(created.has_value()) << foundation::io::ToString(created.error());
        EXPECT_TRUE(created->IsOpen());
        EXPECT_EQ(created->Qualifier(), AccessQualifier::ReadWrite);
        EXPECT_EQ(created->ByteSize(), k_Size);

        std::span<std::byte> dst = created->WriteBytes();
        ASSERT_EQ(dst.size(), expected.size());
        std::memcpy(dst.data(), expected.data(), expected.size());
        EXPECT_EQ(created->Flush(), MappedFileResult::Success);
    }

    {
        OpenResult opened = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(opened.has_value()) << foundation::io::ToString(opened.error());
        EXPECT_TRUE(opened->IsOpen());
        EXPECT_EQ(opened->Qualifier(), AccessQualifier::ReadOnly);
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
        OpenResult created = CreateTestFile(path, k_Size);
        ASSERT_TRUE(created.has_value());
        std::span<std::byte> dst = created->WriteBytes();
        std::memset(dst.data(), 0x11, dst.size());
        ASSERT_EQ(created->Flush(), MappedFileResult::Success);
    }

    {
        OpenResult rw = OpenAs(path, AccessQualifier::ReadWrite, ShareIntent::SingleWriter);
        ASSERT_TRUE(rw.has_value());
        std::span<std::byte> dst = rw->WriteBytes();
        ASSERT_EQ(dst.size(), static_cast<size_t>(k_Size));
        dst[0] = static_cast<std::byte>(0xAAu);
        dst[63] = static_cast<std::byte>(0x55u);
        ASSERT_EQ(rw->Flush(), MappedFileResult::Success);
    }

    {
        OpenResult ro = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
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

    OpenResult emptyCreate = CreateTestFile(missing, 0u);
    ASSERT_FALSE(emptyCreate.has_value());
    EXPECT_EQ(emptyCreate.error(), MappedFileResult::InvalidArguments);

    OpenResult emptyPath = OpenAs(std::filesystem::path{}, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
    ASSERT_FALSE(emptyPath.has_value());
    EXPECT_EQ(emptyPath.error(), MappedFileResult::InvalidArguments);

    OpenResult openMissingRo = OpenAs(missing, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
    ASSERT_FALSE(openMissingRo.has_value());
    EXPECT_EQ(openMissingRo.error(), MappedFileResult::OpenFailed);

    OpenResult openMissingRw = OpenAs(missing, AccessQualifier::ReadWrite, ShareIntent::SingleWriter);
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
    OpenResult created = CreateTestFile(path, k_Size);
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

TEST(MappedFileTest, ReaderSeesWritesWhileTheWriterIsOpen)
{
    const std::filesystem::path path = MakeTempFilePath("live.bin");
    {
        OpenResult writer = CreateTestFile(path, 4096u);
        ASSERT_TRUE(writer.has_value());
        const OpenResult reader = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(reader.has_value()) << foundation::io::ToString(reader.error());
        writer->WriteBytes()[4000] = std::byte{ 42u };
        EXPECT_EQ(reader->ReadBytes()[4000], std::byte{ 42u });
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, SharingRefusesASecondWriterAndCutsNoOpenFile)
{
    const std::filesystem::path path = MakeTempFilePath("share.bin");
    WritePatternFile(path, 4096u);
    {
        const OpenResult writer = OpenAs(path, AccessQualifier::ReadWrite, ShareIntent::SingleWriter);
        ASSERT_TRUE(writer.has_value());
        EXPECT_FALSE(OpenAs(path, AccessQualifier::ReadWrite, ShareIntent::SingleWriter).has_value());
        EXPECT_FALSE(OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::Exclusive).has_value());
    }
    {
        const OpenResult reader = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(reader.has_value());
        EXPECT_FALSE(CreateTestFile(path, 16u).has_value());
        EXPECT_EQ(reader->ReadBytes()[4095], PatternByte(4095u));
    }
    {
        const OpenResult reader = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::Exclusive);
        ASSERT_TRUE(reader.has_value());
        EXPECT_FALSE(OpenAs(path, AccessQualifier::ReadWrite, ShareIntent::SingleWriter).has_value());
        EXPECT_TRUE(OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::Exclusive).has_value());
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, CopyOnWriteKeepsItsWrites)
{
    const std::filesystem::path path = MakeTempFilePath("branch.bin");
    WritePatternFile(path, 4096u);
    {
        OpenResult first = OpenAs(path, AccessQualifier::CopyOnWrite, ShareIntent::Exclusive);
        OpenResult second = OpenAs(path, AccessQualifier::CopyOnWrite, ShareIntent::Exclusive);
        ASSERT_TRUE(first.has_value());
        ASSERT_TRUE(second.has_value());
        const std::byte changed = ~PatternByte(7u);
        first->WriteBytes()[7] = changed;
        EXPECT_EQ(first->ReadBytes()[7], changed);
        EXPECT_EQ(second->ReadBytes()[7], PatternByte(7u));
        EXPECT_EQ(first->Flush(), MappedFileResult::PrivateWrites);
        EXPECT_EQ(first->Flush(0u, 16u), MappedFileResult::PrivateWrites);
        EXPECT_EQ(first->FlushDurable(), MappedFileResult::PrivateWrites);
    }

    {
        const OpenResult after = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(after.has_value());
        after->Prefetch();
        EXPECT_EQ(after->ReadBytes()[7], PatternByte(7u));
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, RangeStartsAtTheAskedByte)
{
    const std::filesystem::path path = MakeTempFilePath("range.bin");
    WritePatternFile(path, k_RangeFileSize);

    for (const uint64_t offset : { uint64_t{ 0u }, uint64_t{ 1u }, uint64_t{ 65'535u }, uint64_t{ 65'536u }, uint64_t{ 131'077u } })
    {
        const OpenResult part = OpenRange(path, AccessQualifier::ReadOnly, offset, 5'000u);
        ASSERT_TRUE(part.has_value()) << offset;
        ASSERT_EQ(part->ReadBytes().size(), 5'000u);
        EXPECT_EQ(part->ByteOffset(), offset);
        EXPECT_EQ(part->ReadBytes().front(), PatternByte(offset));
        EXPECT_EQ(part->ReadBytes().back(), PatternByte(offset + 4'999u));

        const OpenResult rest = OpenRange(path, AccessQualifier::ReadOnly, offset, 0u);
        ASSERT_TRUE(rest.has_value()) << offset;
        EXPECT_EQ(rest->ByteSize(), k_RangeFileSize - offset);
        EXPECT_EQ(rest->ReadBytes().back(), PatternByte(k_RangeFileSize - 1u));
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, RangeOutsideTheFileIsRefused)
{
    const std::filesystem::path path = MakeTempFilePath("outside.bin");
    WritePatternFile(path, k_RangeFileSize);
    const uint64_t huge = std::numeric_limits<uint64_t>::max();

    for (const auto& [offset, size] : { std::pair{ k_RangeFileSize, uint64_t{ 0u } },
                                        std::pair{ k_RangeFileSize - 1u, uint64_t{ 2u } },
                                        std::pair{ uint64_t{ 1u }, huge },
                                        std::pair{ huge, uint64_t{ 1u } } })
    {
        const OpenResult part = OpenRange(path, AccessQualifier::ReadOnly, offset, size);
        ASSERT_FALSE(part.has_value());
        EXPECT_EQ(part.error(), MappedFileResult::InvalidArguments);
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, RangeWritesOnlyItsBytes)
{
    constexpr uint64_t k_Offset = 70'001u;
    const std::filesystem::path path = MakeTempFilePath("range_write.bin");
    WritePatternFile(path, k_RangeFileSize);
    {
        OpenResult part = OpenRange(path, AccessQualifier::ReadWrite, k_Offset, 3u);
        ASSERT_TRUE(part.has_value());
        std::ranges::fill(part->WriteBytes(), std::byte{ 0u });
        EXPECT_EQ(part->FlushDurable(1u, 2u), MappedFileResult::Success);
        EXPECT_EQ(part->FlushDurable(), MappedFileResult::Success);
        EXPECT_EQ(part->Flush(3u, 0u), MappedFileResult::Success);
        EXPECT_EQ(part->Flush(3u, 1u), MappedFileResult::InvalidArguments);
        EXPECT_EQ(part->FlushDurable(0u, 4u), MappedFileResult::InvalidArguments);
        part->Prefetch(1u, 100u);

        MappedFile moved{ std::move(*part) };
        EXPECT_EQ(moved.ByteOffset(), k_Offset);
        EXPECT_EQ(part->ByteOffset(), 0u);
    }
    {
        const OpenResult whole = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(whole.has_value());
        const std::span<const std::byte> bytes = whole->ReadBytes();
        int32_t wrongBytes = 0;

        for (uint64_t i = 0u; i < k_RangeFileSize; ++i)
        {
            const bool inRange = i >= k_Offset && i < k_Offset + 3u;
            wrongBytes += (bytes[i] == (inRange ? std::byte{ 0u } : PatternByte(i))) ? 0 : 1;
        }

        EXPECT_EQ(wrongBytes, 0);
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, CompressedFileKeepsItsBytes)
{
    const std::filesystem::path path = MakeTempFilePath("compressed.bin");
    std::error_code ignored{};
    std::filesystem::remove(path, ignored);

    {
        OpenResult created = MappedFile::Create(path,
                                                k_RangeFileSize,
                                                AccessOrdering::Default,
                                                ShareIntent::SingleWriter,
                                                StorageIntent::Compressed);
        ASSERT_TRUE(created.has_value()) << foundation::io::ToString(created.error());

        if (created->Storage() != StorageIntent::Compressed)
        {
            created->Close();
            std::filesystem::remove(path);
            GTEST_SKIP() << "The volume of the temporary folder does not compress files.";
        }

        const std::span<std::byte> bytes = created->WriteBytes();

        for (uint64_t i = 0u; i < k_RangeFileSize; ++i)
        {
            bytes[i] = PatternByte(i);
        }

        EXPECT_EQ(created->FlushDurable(), MappedFileResult::Success);
    }

    {
        const OpenResult opened = OpenAs(path, AccessQualifier::ReadOnly, ShareIntent::SingleWriter);
        ASSERT_TRUE(opened.has_value()) << foundation::io::ToString(opened.error());
        EXPECT_EQ(opened->Storage(), StorageIntent::Compressed);
        ASSERT_EQ(opened->ByteSize(), k_RangeFileSize);
        const std::span<const std::byte> bytes = opened->ReadBytes();
        uint64_t wrongBytes = 0u;

        for (uint64_t i = 0u; i < k_RangeFileSize; ++i)
        {
            wrongBytes += (bytes[i] != PatternByte(i)) ? 1u : 0u;
        }

        EXPECT_EQ(wrongBytes, 0u);
    }

    std::filesystem::remove(path);
}

TEST(MappedFileTest, CreateWithoutStorageIsRefused)
{
    const std::filesystem::path path = MakeTempFilePath("no_storage.bin");
    const OpenResult created = MappedFile::Create(path,
                                                  k_RangeFileSize,
                                                  AccessOrdering::Default,
                                                  ShareIntent::SingleWriter,
                                                  StorageIntent::Invalid);
    ASSERT_FALSE(created.has_value());
    EXPECT_EQ(created.error(), MappedFileResult::InvalidArguments);
    EXPECT_FALSE(std::filesystem::exists(path));
}

namespace
{
    std::filesystem::path MakeTempFilePath(std::string_view suffix)
    {
        return std::filesystem::temp_directory_path() / ("dd_mapped_file_test_" + std::string{ suffix });
    }

    OpenResult CreateTestFile(const std::filesystem::path& path, uint64_t byte_size)
    {
        return MappedFile::Create(path, byte_size, AccessOrdering::Default, ShareIntent::SingleWriter, StorageIntent::Plain);
    }

    OpenResult OpenAs(const std::filesystem::path& path, AccessQualifier qualifier, ShareIntent sharing)
    {
        return MappedFile::Open(path, OpenOptions{ .Qualifier = qualifier, .Sharing = sharing });
    }

    OpenResult OpenRange(const std::filesystem::path& path, AccessQualifier qualifier, uint64_t offset, uint64_t size)
    {
        return MappedFile::Open(path, OpenOptions{ .Qualifier = qualifier, .Offset = offset, .Size = size });
    }

    // A prime period, so that no step of 4 KB or 64 KB repeats it
    std::byte PatternByte(uint64_t position) noexcept
    {
        return static_cast<std::byte>(position % 251u);
    }

    void WritePatternFile(const std::filesystem::path& path, uint64_t byte_size)
    {
        OpenResult created = CreateTestFile(path, byte_size);
        ASSERT_TRUE(created.has_value());
        const std::span<std::byte> bytes = created->WriteBytes();

        for (uint64_t i = 0u; i < byte_size; ++i)
        {
            bytes[i] = PatternByte(i);
        }
    }
}
