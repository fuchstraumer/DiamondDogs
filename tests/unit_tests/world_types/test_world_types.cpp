#include "io/TextFile.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/MathReflect.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/VerityIds.hpp"
#include "world/WorldSave.hpp"
#include "world/WorldTypes.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <system_error>
#include <utility>

namespace
{
using Json = nlohmann::json;

static_assert(foundation::reflect::FirstDefaultOutsideRange<world::FlatPlaneFrame>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::Frame>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::CameraPose>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::Level>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::PlaceholderBoxPayload>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::StaticMeshPayload>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::PlacedItem>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<world::WorldSaveState>().empty());

class WorldSaveTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::AssetId unique = vy::GenerateAssetId();
        tempDir = std::filesystem::temp_directory_path() / ("dd_world_save_test_" + unique.ShortHex());
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
        std::filesystem::create_directories(tempDir);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(tempDir, ec);
    }

    std::filesystem::path tempDir;
};
}

TEST(WorldQuaternionTests, PositiveAndNegativeMatchAndNormalize)
{
    const std::array<float, 4> q{ 0.0f, 1.0f, 0.0f, -2.0f };
    const std::array<float, 4> negQ{ 0.0f, -1.0f, 0.0f, 2.0f };

    const std::array<float, 4> c1 = world::CanonicalizeQuaternion(q);
    const std::array<float, 4> c2 = world::CanonicalizeQuaternion(negQ);

    for (size_t index = 0u; index < 4u; ++index)
    {
        EXPECT_FLOAT_EQ(c1[index], c2[index]);
    }

    EXPECT_GT(c1[3], 0.0f);
    EXPECT_TRUE(world::IsUnitCanonicalQuaternion(c1));
}

TEST(WorldQuaternionTests, DegenerateAndZeroWCanonicalizeDeterministically)
{
    const std::array<float, 4> identity{ 0.0f, 0.0f, 0.0f, 1.0f };
    EXPECT_EQ(world::CanonicalizeQuaternion({ 0.0f, 0.0f, 0.0f, 0.0f }), identity);
    EXPECT_EQ(world::CanonicalizeQuaternion({ std::nanf(""), 0.0f, 0.0f, 1.0f }), identity);

    const std::array<float, 4> zeroW{ 0.0f, -1.0f, 0.0f, 0.0f };
    const std::array<float, 4> canon = world::CanonicalizeQuaternion(zeroW);
    EXPECT_FLOAT_EQ(canon[1], 1.0f);
    EXPECT_FLOAT_EQ(canon[3], 0.0f);
    EXPECT_TRUE(world::IsUnitCanonicalQuaternion(canon));

    EXPECT_FALSE(world::IsUnitCanonicalQuaternion({ 0.0f, 0.0f, 0.0f, -1.0f }));
    EXPECT_FALSE(world::IsUnitCanonicalQuaternion({ 0.0f, 0.0f, 0.0f, 2.0f }));
}

TEST_F(WorldSaveTest, RoundTripAndSchemaHashMismatchRefusal)
{
    const std::filesystem::path savePath = tempDir / "world_save.json";
    world::WorldSaveState state{};
    state.LevelId = vy::GenerateAssetId();
    state.Pose = world::CameraPose
    {
        .Position = { 12.25, 3.5, -44.75 },
        .YawDeg = 37.5f,
        .PitchDeg = -22.0f,
    };
    state.TimeOfDayHours = 14.5f;

    ASSERT_EQ(world::SaveWorldState(savePath, state), world::WorldSaveError::Success);

    const auto loaded = world::LoadWorldState(savePath);
    ASSERT_TRUE(loaded.has_value()) << world::ToString(loaded.error());
    EXPECT_EQ(loaded->LevelId, state.LevelId);
    EXPECT_DOUBLE_EQ(loaded->Pose.Position[0], state.Pose.Position[0]);
    EXPECT_DOUBLE_EQ(loaded->Pose.Position[1], state.Pose.Position[1]);
    EXPECT_DOUBLE_EQ(loaded->Pose.Position[2], state.Pose.Position[2]);
    EXPECT_FLOAT_EQ(loaded->Pose.YawDeg, state.Pose.YawDeg);
    EXPECT_FLOAT_EQ(loaded->Pose.PitchDeg, state.Pose.PitchDeg);
    EXPECT_FLOAT_EQ(loaded->TimeOfDayHours, state.TimeOfDayHours);

    // Planted fault: mutate the stored schemaHash and verify LoadWorldState refuses with SchemaHashMismatch.
    const std::optional<std::string> raw = foundation::io::ReadTextFile(savePath);
    ASSERT_TRUE(raw.has_value());
    Json parsed = Json::parse(*raw, nullptr, false);
    ASSERT_FALSE(parsed.is_discarded());
    parsed["schemaHash"] = "0000000000000000";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(savePath, parsed.dump(4) + "\n"));

    const auto rejected = world::LoadWorldState(savePath);
    ASSERT_FALSE(rejected.has_value());
    EXPECT_EQ(rejected.error(), world::WorldSaveError::SchemaHashMismatch);
}

TEST(MathReflectTests, ReflectedVectorTypesHaveDistinctSchemaHashes)
{
    constexpr uint64_t float2Hash = foundation::reflect::SchemaHash<math::Float2>();
    constexpr uint64_t float3Hash = foundation::reflect::SchemaHash<math::Float3>();
    constexpr uint64_t float4Hash = foundation::reflect::SchemaHash<math::Float4>();
    constexpr uint64_t double2Hash = foundation::reflect::SchemaHash<math::Double2>();
    constexpr uint64_t double3Hash = foundation::reflect::SchemaHash<math::Double3>();

    EXPECT_NE(float2Hash, float3Hash);
    EXPECT_NE(float3Hash, float4Hash);
    EXPECT_NE(float3Hash, double3Hash);
    EXPECT_NE(double2Hash, double3Hash);
    EXPECT_EQ(foundation::reflect::k_FieldCount<math::Float3>, 3u);
    EXPECT_EQ(foundation::reflect::k_FieldCount<math::Double3>, 3u);
}

TEST(SchemaLock, DumpSchemas)
{
    struct SchemaEntry
    {
        const char* Name{ nullptr };
        uint64_t Hash{ 0u };
        int32_t Version{ 1 };
    };

    const std::array<SchemaEntry, 9> entries
    {
        SchemaEntry{ "world.CameraPose", foundation::reflect::SchemaHash<world::CameraPose>(), 1 },
        SchemaEntry{ "world.Frame", foundation::reflect::SchemaHash<world::Frame>(), 1 },
        SchemaEntry{ "world.ItemPayload", foundation::reflect::SchemaHash<world::ItemPayload>(), 1 },
        SchemaEntry{ "world.Level", foundation::reflect::SchemaHash<world::Level>(), 1 },
        SchemaEntry{ "world.PlacedItem", foundation::reflect::SchemaHash<world::PlacedItem>(), 1 },
        SchemaEntry{ "world.PlaceholderBoxPayload", foundation::reflect::SchemaHash<world::PlaceholderBoxPayload>(), 1 },
        SchemaEntry{ "world.PrimitiveShape", foundation::reflect::SchemaHash<world::PrimitiveShape>(), 1 },
        SchemaEntry{ "world.StaticMeshPayload", foundation::reflect::SchemaHash<world::StaticMeshPayload>(), 1 },
        SchemaEntry{ "world.WorldSaveState", foundation::reflect::SchemaHash<world::WorldSaveState>(), 1 },
    };

    for (const SchemaEntry& entry : entries)
    {
        EXPECT_NE(entry.Hash, 0u) << entry.Name;
    }

    if (::testing::GTEST_FLAG(filter) != "SchemaLock.DumpSchemas")
    {
        return;
    }

    Json schemas = Json::array();

    for (const SchemaEntry& entry : entries)
    {
        schemas.push_back(Json
        {
            { "name", entry.Name },
            { "schema_hash", std::format("0x{:016x}", entry.Hash) },
            { "schema_version", entry.Version },
        });
    }

    Json payload;
    payload["module"] = "world_types";
    payload["schemas"] = std::move(schemas);
    std::cout << "DD_SCHEMA_LOCK_BEGIN\n" << payload.dump(2) << "\nDD_SCHEMA_LOCK_END\n";
}
