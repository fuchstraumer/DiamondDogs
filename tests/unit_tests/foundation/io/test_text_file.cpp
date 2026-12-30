#include <gtest/gtest.h>

#include "io/TextFile.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
    class TextFileTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
            m_Folder = std::filesystem::temp_directory_path() / (std::string{ "dd_textfile_" } + info->name());

            std::error_code ignored;
            std::filesystem::remove_all(m_Folder, ignored);
            std::filesystem::create_directories(m_Folder);
        }

        void TearDown() override
        {
            std::error_code ignored;
            std::filesystem::remove_all(m_Folder, ignored);
        }

        [[nodiscard]] std::filesystem::path PathOf(std::string_view name) const
        {
            return m_Folder / name;
        }

    private:
        std::filesystem::path m_Folder;
    };

    [[nodiscard]] std::vector<std::byte> BytesOf(std::initializer_list<uint8_t> values)
    {
        std::vector<std::byte> bytes;

        for (const uint8_t value : values)
        {
            bytes.push_back(static_cast<std::byte>(value));
        }

        return bytes;
    }
}

TEST_F(TextFileTest, TextRoundTripKeepsEveryByte)
{
    const std::filesystem::path path = PathOf("round.txt");
    const std::string text = "line one\r\nline two\n\0tail";
    const std::string withNul{ text.data(), 24u };

    ASSERT_TRUE(foundation::io::ReplaceTextFile(path, withNul));

    const std::optional<std::string> read = foundation::io::ReadTextFile(path);

    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(*read, withNul);
}

TEST_F(TextFileTest, BinaryRoundTripKeepsEveryByte)
{
    const std::filesystem::path path = PathOf("round.bin");
    const std::vector<std::byte> bytes = BytesOf({ 0u, 1u, 255u, 13u, 10u, 0u, 128u });

    ASSERT_TRUE(foundation::io::ReplaceBinaryFile(path, bytes));

    const std::optional<std::vector<std::byte>> read = foundation::io::ReadBinaryFile(path);

    ASSERT_TRUE(read.has_value());
    EXPECT_EQ(*read, bytes);
}

TEST_F(TextFileTest, EmptyFileRoundTrips)
{
    const std::filesystem::path path = PathOf("empty.txt");

    ASSERT_TRUE(foundation::io::ReplaceTextFile(path, std::string_view{}));

    const std::optional<std::string> read = foundation::io::ReadTextFile(path);

    ASSERT_TRUE(read.has_value());
    EXPECT_TRUE(read->empty());
}

TEST_F(TextFileTest, ReplaceOverwritesAnExistingFileAndLeavesNoPartFile)
{
    const std::filesystem::path path = PathOf("target.txt");

    ASSERT_TRUE(foundation::io::ReplaceTextFile(path, "a much longer first version of the text"));
    ASSERT_TRUE(foundation::io::ReplaceTextFile(path, "second"));

    EXPECT_EQ(foundation::io::ReadTextFile(path), std::optional<std::string>{ "second" });

    std::filesystem::path unfinished = path;
    unfinished += ".part";

    EXPECT_FALSE(std::filesystem::exists(unfinished));
}

TEST_F(TextFileTest, ReplaceOverwritesAStalePartFile)
{
    const std::filesystem::path path = PathOf("target.txt");
    std::filesystem::path unfinished = path;
    unfinished += ".part";

    {
        std::ofstream stale{ unfinished, std::ios::binary };
        stale << "left behind by a crash";
    }

    ASSERT_TRUE(foundation::io::ReplaceTextFile(path, "fresh"));

    EXPECT_EQ(foundation::io::ReadTextFile(path), std::optional<std::string>{ "fresh" });
    EXPECT_FALSE(std::filesystem::exists(unfinished));
}

TEST_F(TextFileTest, ReplaceFailsInAMissingFolderAndLeavesNothing)
{
    const std::filesystem::path path = PathOf("missing") / "target.txt";

    EXPECT_FALSE(foundation::io::ReplaceTextFile(path, "text"));
    EXPECT_FALSE(foundation::io::ReplaceBinaryFile(path, BytesOf({ 1u })));
    EXPECT_FALSE(std::filesystem::exists(PathOf("missing")));
}

TEST_F(TextFileTest, ReadRejectsDirectoriesAndMissingFiles)
{
    EXPECT_FALSE(foundation::io::ReadTextFile(PathOf("")).has_value());
    EXPECT_FALSE(foundation::io::ReadBinaryFile(PathOf("")).has_value());
    EXPECT_FALSE(foundation::io::ReadTextFile(PathOf("absent.txt")).has_value());
    EXPECT_FALSE(foundation::io::ReadBinaryFile(PathOf("absent.bin")).has_value());
}

TEST_F(TextFileTest, ReplaceFailsWhenTheTargetIsADirectory)
{
    const std::filesystem::path path = PathOf("folder");
    std::filesystem::create_directories(path);

    EXPECT_FALSE(foundation::io::ReplaceTextFile(path, "text"));
    EXPECT_TRUE(std::filesystem::is_directory(path));

    std::filesystem::path unfinished = path;
    unfinished += ".part";

    EXPECT_FALSE(std::filesystem::exists(unfinished));
}