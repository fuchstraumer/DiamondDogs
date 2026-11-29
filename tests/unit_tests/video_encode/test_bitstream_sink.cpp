#include "BitstreamSink.hpp"
#include "VideoEncodeError.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <vector>

// AnnexBFileSink writes the parameter sets, then each frame, byte for byte and in order.

TEST(AnnexBFileSinkTest, WritesEveryChunkInOrder)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "video_encode_tests_sink.h265";
    const std::array<std::byte, 6> parameterSets{ std::byte{ 0 }, std::byte{ 0 }, std::byte{ 0 }, std::byte{ 1 }, std::byte{ 0x40 }, std::byte{ 0x01 } };
    const std::array<std::byte, 5> firstFrame{ std::byte{ 0 }, std::byte{ 0 }, std::byte{ 1 }, std::byte{ 0x26 }, std::byte{ 0xAA } };
    const std::array<std::byte, 4> secondFrame{ std::byte{ 0 }, std::byte{ 0 }, std::byte{ 1 }, std::byte{ 0x02 } };

    {
        video::EncodeResult<std::unique_ptr<video::AnnexBFileSink>> sink = video::AnnexBFileSink::Open(path);
        ASSERT_TRUE(sink.has_value());

        EXPECT_EQ((*sink)->WriteParameterSets(parameterSets), video::EncodeError::Success);
        EXPECT_EQ((*sink)->WriteFrame(video::EncodedFrame{ firstFrame, 0, video::FrameKind::Idr }), video::EncodeError::Success);
        EXPECT_EQ((*sink)->WriteFrame(video::EncodedFrame{ secondFrame, 1, video::FrameKind::Predicted }), video::EncodeError::Success);
        EXPECT_EQ((*sink)->Flush(), video::EncodeError::Success);
        EXPECT_EQ((*sink)->FramesWritten(), 2);
        EXPECT_EQ((*sink)->BytesWritten(), 15);
    }

    std::ifstream file(path, std::ios::binary);
    const std::vector<char> bytes{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
    file.close();
    std::filesystem::remove(path);

    std::vector<std::byte> expected;
    expected.append_range(parameterSets);
    expected.append_range(firstFrame);
    expected.append_range(secondFrame);

    ASSERT_EQ(bytes.size(), expected.size());
    EXPECT_TRUE(std::equal(expected.begin(), expected.end(), reinterpret_cast<const std::byte*>(bytes.data())));
}

TEST(AnnexBFileSinkTest, OpenFailsForAMissingFolder)
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "video_encode_tests_no_such_folder" / "x.h265";
    const video::EncodeResult<std::unique_ptr<video::AnnexBFileSink>> sink = video::AnnexBFileSink::Open(path);

    ASSERT_FALSE(sink.has_value());
    EXPECT_EQ(sink.error(), video::EncodeError::SinkFailed);
}
