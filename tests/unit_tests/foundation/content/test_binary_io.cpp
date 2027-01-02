#include "content/BinaryIo.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

namespace
{
struct TrivialRecord
{
    uint32_t Id{ 0u };
    float Weight{ 0.0f };
    int32_t Tag{ 0 };

    friend bool operator==(const TrivialRecord&, const TrivialRecord&) noexcept = default;
};
static_assert(sizeof(TrivialRecord) == 12);
} // namespace

TEST(BinaryIoTests, RoundTripsScalarsStringsAndBulkArrays)
{
    const std::array<std::byte, 4> magic
    {
        static_cast<std::byte>('D'),
        static_cast<std::byte>('D'),
        static_cast<std::byte>('I'),
        static_cast<std::byte>('O'),
    };
    const std::vector<TrivialRecord> records
    {
        TrivialRecord{ .Id = 7u, .Weight = 1.25f, .Tag = -3 },
        TrivialRecord{ .Id = 42u, .Weight = -9.5f, .Tag = 12 },
    };

    foundation::content::BinaryWriter writer;
    writer.Reserve(128u);
    writer.WriteBytes(magic);
    writer.WriteU8(0xABu);
    writer.WriteU16(0x1234u);
    writer.WriteU32(0x89ABCDEFu);
    writer.WriteU64(0x0123456789ABCDEFull);
    writer.WriteI32(-12345678);
    writer.WriteFloat(3.5f);
    writer.WriteDouble(-123.75);
    writer.WriteStringU32("diamond_dogs");
    writer.WriteTrivialSpan<TrivialRecord>(records);

    const std::vector<std::byte> payload = writer.TakeBytes();
    EXPECT_TRUE(writer.Bytes().empty());

    foundation::content::BinaryReader reader{ payload };
    EXPECT_TRUE(reader.MatchMagic(magic));

    uint8_t u8 = 0u;
    uint16_t u16 = 0u;
    uint32_t u32 = 0u;
    uint64_t u64 = 0u;
    int32_t i32 = 0;
    float f32 = 0.0f;
    double f64 = 0.0;
    std::string text;
    std::vector<TrivialRecord> decodedRecords;

    ASSERT_TRUE(reader.ReadU8(u8));
    ASSERT_TRUE(reader.ReadU16(u16));
    ASSERT_TRUE(reader.ReadU32(u32));
    ASSERT_TRUE(reader.ReadU64(u64));
    ASSERT_TRUE(reader.ReadI32(i32));
    ASSERT_TRUE(reader.ReadFloat(f32));
    ASSERT_TRUE(reader.ReadDouble(f64));
    ASSERT_TRUE(reader.ReadStringU32(64u, text));
    ASSERT_TRUE(reader.ReadTrivialArray<TrivialRecord>(records.size(), decodedRecords));
    EXPECT_TRUE(reader.AtEnd());

    EXPECT_EQ(u8, 0xABu);
    EXPECT_EQ(u16, 0x1234u);
    EXPECT_EQ(u32, 0x89ABCDEFu);
    EXPECT_EQ(u64, 0x0123456789ABCDEFull);
    EXPECT_EQ(i32, -12345678);
    EXPECT_FLOAT_EQ(f32, 3.5f);
    EXPECT_DOUBLE_EQ(f64, -123.75);
    EXPECT_EQ(text, "diamond_dogs");
    EXPECT_EQ(decodedRecords, records);

    uint32_t randomU32 = 0u;
    uint64_t randomU64 = 0u;
    ASSERT_TRUE(reader.ReadU32At(7u, randomU32));
    ASSERT_TRUE(reader.ReadU64At(11u, randomU64));
    EXPECT_EQ(randomU32, 0x89ABCDEFu);
    EXPECT_EQ(randomU64, 0x0123456789ABCDEFull);
}

TEST(BinaryIoTests, RejectsTruncatedOverlongAndOverflowingCounts)
{
    foundation::content::BinaryWriter writer;
    writer.WriteU32(100u);
    writer.WriteU32(0u);
    const std::vector<std::byte> bytes = writer.TakeBytes();

    foundation::content::BinaryReader reader{ bytes };
    std::string text;
    EXPECT_FALSE(reader.ReadStringU32(16u, text));

    ASSERT_TRUE(reader.Seek(0u));
    std::vector<TrivialRecord> items;
    EXPECT_FALSE(reader.ReadTrivialArray<TrivialRecord>(std::numeric_limits<size_t>::max(), items));
    EXPECT_FALSE(reader.ReadTrivialArray<TrivialRecord>((std::numeric_limits<size_t>::max() / sizeof(TrivialRecord)) + 1u,
                                                        items));
    EXPECT_FALSE(reader.ReadTrivialArray<TrivialRecord>(1u, items));

    uint32_t out = 0u;
    EXPECT_FALSE(reader.ReadU32At(bytes.size(), out));
    EXPECT_FALSE(reader.ReadU32At(bytes.size() - 3u, out));
    EXPECT_FALSE(reader.ReadU32At(std::numeric_limits<size_t>::max(), out));
}
