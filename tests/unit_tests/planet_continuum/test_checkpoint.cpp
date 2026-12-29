#include <gtest/gtest.h>

#include "Checkpoint.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
#include <span>
#include <string_view>
#include <utility>

namespace
{
    using continuum::sphere::CheckpointBlockSpec;
    using continuum::sphere::CheckpointError;
    using continuum::sphere::CheckpointMoment;
    using continuum::sphere::CheckpointReader;
    using continuum::sphere::CheckpointResult;
    using continuum::sphere::CheckpointWriter;
    using StorageIntent = foundation::io::MappedFile::StorageIntent;

    constexpr std::array<float, 5> k_Values{ 1.0f, -2.0f, 3.5f, 0.0f, 7.25f };
    constexpr std::array<CheckpointBlockSpec, 2> k_Blocks
    {
        CheckpointBlockSpec{ "Values", sizeof(k_Values) },
        CheckpointBlockSpec{ "Nothing", 0u },
    };
    constexpr CheckpointMoment k_Moment
    {
        .Order = 5u,
        .CellCount = 12288u,
        .Step = 77,
        .ActiveLipSource = 3,
        .StepMy = 0.1016370001,
        .StartHash = { .Low = 11u, .High = 22u },
    };

    class Checkpoint : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
            folder = std::filesystem::temp_directory_path() / "planet_checkpoint_tests" / info->name();
            std::filesystem::remove_all(folder);
            std::filesystem::create_directories(folder);
            path = folder / "state.ckpt";
        }

        void TearDown() override
        {
            std::filesystem::remove_all(folder);
        }

        void WriteWhole() const
        {
            CheckpointResult<CheckpointWriter> writer = CheckpointWriter::Create(path, k_Moment, k_Blocks, StorageIntent::Compressed);
            ASSERT_TRUE(writer.has_value());
            std::ranges::copy(std::as_bytes(std::span{ k_Values }), writer->Block("Values").begin());
            ASSERT_EQ(writer->Finish(), CheckpointError::Success);
        }

        [[nodiscard]] CheckpointError OpenError() const
        {
            const CheckpointResult<CheckpointReader> reader = CheckpointReader::Open(path);
            return reader.has_value() ? CheckpointError::Success : reader.error();
        }

        std::filesystem::path folder;
        std::filesystem::path path;
    };
}

TEST_F(Checkpoint, ReadsBackWhatWasWritten)
{
    WriteWhole();
    const CheckpointResult<CheckpointReader> reader = CheckpointReader::Open(path);
    ASSERT_TRUE(reader.has_value());
    EXPECT_EQ(reader->Header().Order, k_Moment.Order);
    EXPECT_EQ(reader->Header().Step, k_Moment.Step);
    EXPECT_EQ(reader->Header().ActiveLipSource, k_Moment.ActiveLipSource);
    EXPECT_EQ(reader->Header().StepMy, k_Moment.StepMy);
    EXPECT_EQ(reader->Header().StartHash.High, k_Moment.StartHash.High);

    const std::optional<std::span<const std::byte>> values = reader->Block("Values");
    ASSERT_TRUE(values.has_value());
    EXPECT_TRUE(std::ranges::equal(*values, std::as_bytes(std::span{ k_Values })));
    const std::optional<std::span<const std::byte>> nothing = reader->Block("Nothing");
    ASSERT_TRUE(nothing.has_value());
    EXPECT_TRUE(nothing->empty());
    EXPECT_FALSE(reader->Block("Value").has_value());
}

TEST_F(Checkpoint, UnfinishedWriterLeavesNoFile)
{
    {
        const CheckpointResult<CheckpointWriter> writer = CheckpointWriter::Create(path, k_Moment, k_Blocks, StorageIntent::Compressed);
        ASSERT_TRUE(writer.has_value());
    }

    EXPECT_TRUE(std::filesystem::is_empty(folder));
}

TEST_F(Checkpoint, UnfinishedWriterKeepsTheOldFile)
{
    WriteWhole();

    {
        const CheckpointResult<CheckpointWriter> writer = CheckpointWriter::Create(path, k_Moment, k_Blocks, StorageIntent::Compressed);
        ASSERT_TRUE(writer.has_value());
    }

    EXPECT_EQ(OpenError(), CheckpointError::Success);
}

TEST_F(Checkpoint, RefusesACutFile)
{
    WriteWhole();
    std::filesystem::resize_file(path, std::filesystem::file_size(path) - 1u);
    EXPECT_EQ(OpenError(), CheckpointError::Damaged);
}

TEST_F(Checkpoint, RefusesAnotherFile)
{
    std::ofstream(path, std::ios::binary) << "this is a text file that is longer than the header of a checkpoint is";
    EXPECT_EQ(OpenError(), CheckpointError::NotACheckpoint);
}

TEST_F(Checkpoint, RefusesTwoBlocksWithOneName)
{
    constexpr std::array<CheckpointBlockSpec, 2> k_Twice
    {
        CheckpointBlockSpec{ "Same", 4u },
        CheckpointBlockSpec{ "Same", 8u },
    };
    EXPECT_FALSE(CheckpointWriter::Create(path, k_Moment, k_Twice, StorageIntent::Plain).has_value());
}
