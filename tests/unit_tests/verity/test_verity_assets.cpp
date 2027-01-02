#include "PlanetDescriptor.hpp"
#include "PlanetDescriptor.reflect.hpp"
#include "SeaState.reflect.hpp"
#include "SeaStateData.hpp"
#include "io/TextFile.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetMerge.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <gtest/gtest.h>
#include <filesystem>
#include <format>
#include <iostream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{
using Json = nlohmann::json;

class VerityAssetsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::RegisterResult reg = vy::RegisterBuiltinAssetTypes(registry);
        ASSERT_TRUE(reg.Succeeded()) << reg.Message;
        registry.Freeze();

        const vy::AssetId unique = vy::GenerateAssetId();
        tempRoot = std::filesystem::temp_directory_path() / ("vy_assets_test_" + unique.ShortHex());
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
        std::filesystem::create_directories(tempRoot);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove_all(tempRoot, ec);
    }

    vy::TypeRegistry registry;
    std::filesystem::path tempRoot;
};
} // namespace

TEST_F(VerityAssetsTest, BuiltinTypesAreRegistered)
{
    ASSERT_NE(registry.FindByName(vy::k_NoiseGraphTypeName), nullptr);
    ASSERT_NE(registry.FindByName(vy::k_SeaStateTypeName), nullptr);
    ASSERT_NE(registry.FindByName(vy::k_PlanetDescriptorTypeName), nullptr);
    EXPECT_EQ(registry.FindByName(vy::k_NoiseGraphTypeName)->TypeInfo, nullptr);
    EXPECT_NE(registry.FindByName(vy::k_SeaStateTypeName)->TypeInfo, nullptr);
    EXPECT_NE(registry.FindByName(vy::k_PlanetDescriptorTypeName)->TypeInfo, nullptr);
}

TEST_F(VerityAssetsTest, SeaStateRoundTripsAndAdopts)
{
    ocean::SeaState state{};
    state.WindForce = 7.5f;
    state.Openness = 0.85f;
    state.SwellHeight = 2.25f;
    state.FoamAmount = 1.4f;

    vy::AssetHeader header;
    header.Type = std::string{ vy::k_SeaStateTypeName };
    header.SchemaVersion = 1;
    header.Id = vy::GenerateAssetId();
    header.Name = "Stormy Atlantic";

    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, state, {});
    ASSERT_TRUE(written.Succeeded());

    const vy::TypedAssetReadResult<ocean::SeaState> read =
        vy::ReadTypedAsset<ocean::SeaState>(written.JsonText, registry);
    ASSERT_TRUE(read.Succeeded());
    EXPECT_FLOAT_EQ(read.Value.WindForce, 7.5f);
    EXPECT_FLOAT_EQ(read.Value.Openness, 0.85f);
    EXPECT_FLOAT_EQ(read.Value.SwellHeight, 2.25f);
    EXPECT_FLOAT_EQ(read.Value.FoamAmount, 1.4f);

    // Adopt a legacy ocean.SeaState JSON file.
    const std::filesystem::path legacyPath = tempRoot / "storm.json";
    const std::string legacyJson =
        R"({"schema":"ocean.SeaState","version":1,"data":{"WindForce":6.0,"SwellHeight":1.5}})";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(legacyPath, legacyJson));

    const vy::AdoptResult adopted = vy::AdoptLegacyFile(legacyPath, tempRoot, "ocean/storm", registry);
    ASSERT_TRUE(adopted.Succeeded());
    EXPECT_TRUE(std::filesystem::exists(adopted.OutputPath));
    EXPECT_EQ(adopted.LogicalPath, "ocean/storm");
}

TEST_F(VerityAssetsTest, AdoptRealPlanetDescriptors)
{
    const std::filesystem::path worldsDir{ VERITY_PLANET_WORLDS_DIR };

    for (const std::string_view fileName : { std::string_view{ "our_planet.json" }, std::string_view{ "earth.json" } })
    {
        const std::filesystem::path sourcePath = worldsDir / fileName;
        ASSERT_TRUE(std::filesystem::exists(sourcePath)) << sourcePath.string();

        const vy::AdoptResult adopted =
            vy::AdoptLegacyFile(sourcePath, tempRoot, "worlds/" + std::string{ fileName }, registry);
        ASSERT_TRUE(adopted.Succeeded()) << "Failed to adopt " << fileName;

        const std::optional<std::string> text = foundation::io::ReadTextFile(adopted.OutputPath);
        ASSERT_TRUE(text.has_value());

        const vy::TypedAssetReadResult<planet::PlanetDescriptor> read =
            vy::ReadTypedAsset<planet::PlanetDescriptor>(*text, registry);
        ASSERT_TRUE(read.Succeeded()) << "Failed to read back adopted " << fileName;
        EXPECT_FALSE(read.Value.Name.empty());
    }
}

TEST_F(VerityAssetsTest, AVersion1PlanetGetsNoControls)
{
    vy::AssetHeader header;
    header.Type = std::string{ vy::k_PlanetDescriptorTypeName };
    header.SchemaVersion = 3;
    header.Id = vy::GenerateAssetId();
    header.Name = "Old world";

    planet::PlanetDescriptor world{};
    world.Seed = 99u;
    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, world, {});
    ASSERT_TRUE(written.Succeeded());

    Json old = Json::parse(written.JsonText);
    old["schema"] = 1;
    ASSERT_EQ(old["data"].erase("Controls"), 1u);

    const vy::TypedAssetReadResult<planet::PlanetDescriptor> read =
        vy::ReadTypedAsset<planet::PlanetDescriptor>(old.dump(), registry);
    ASSERT_TRUE(read.Succeeded());
    EXPECT_TRUE(read.Value == world);
}

TEST_F(VerityAssetsTest, AVersion2PlanetKeepsItsControls)
{
    vy::AssetHeader header;
    header.Type = std::string{ vy::k_PlanetDescriptorTypeName };
    header.SchemaVersion = 3;
    header.Id = vy::GenerateAssetId();
    header.Name = "Old world with controls";

    planet::PlanetDescriptor world{};
    world.Controls.Land = 0.25;
    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, world, {});
    ASSERT_TRUE(written.Succeeded());

    Json old = Json::parse(written.JsonText);
    old["schema"] = 2;
    ASSERT_EQ(old["data"]["Controls"].erase("Dryness"), 1u);

    const vy::TypedAssetReadResult<planet::PlanetDescriptor> read =
        vy::ReadTypedAsset<planet::PlanetDescriptor>(old.dump(), registry);
    ASSERT_TRUE(read.Succeeded());
    EXPECT_TRUE(read.Value == world);
}

TEST_F(VerityAssetsTest, NoiseGraphConversionAndThreeWayMerge)
{
    const std::string legacyGraph = R"({
        "schema": "graphdoc.GraphDocument",
        "version": 1,
        "data": {
            "settings": { "Seed": 42 },
            "nodes": [
                { "id": 1, "kind": "Perlin", "x": 0, "y": 0, "params": { "Octaves": 3 } },
                { "id": 2, "kind": "Add", "x": 100, "y": 0, "inputs": { "A": "1.Out" }, "params": { "Bias": 0.0 } }
            ]
        }
    })";

    std::string error;
    const std::string dataJson = vy::ConvertLegacyGraphDocumentJsonToNoiseGraphData(legacyGraph, error);
    ASSERT_FALSE(dataJson.empty()) << error;

    const std::string roundTrippedLegacy = vy::ConvertNoiseGraphDataToLegacyGraphDocumentJson(dataJson, error);
    ASSERT_FALSE(roundTrippedLegacy.empty()) << error;

    const Json parsedLegacy = Json::parse(roundTrippedLegacy, nullptr, false);
    ASSERT_FALSE(parsedLegacy.is_discarded());
    EXPECT_EQ(parsedLegacy["schema"], "graphdoc.GraphDocument");
    ASSERT_EQ(parsedLegacy["data"]["nodes"].size(), 2u);
    EXPECT_EQ(parsedLegacy["data"]["nodes"][0]["id"], 1u);
    EXPECT_EQ(parsedLegacy["data"]["nodes"][1]["id"], 2u);

    // Wrap in canonical Verity asset JSON and verify disjoint 3-way merge.
    vy::AssetDocument baseDoc;
    baseDoc.Header.Type = std::string{ vy::k_NoiseGraphTypeName };
    baseDoc.Header.SchemaVersion = 1;
    baseDoc.Header.Id = vy::GenerateAssetId();
    baseDoc.Header.Name = "BaseGraph";
    baseDoc.DataJson = dataJson;

    const vy::AssetWriteResult baseWritten = vy::WriteAssetDocument(baseDoc);
    ASSERT_TRUE(baseWritten.Succeeded());

    Json oursJson = Json::parse(baseWritten.JsonText, nullptr, false);
    Json theirsJson = Json::parse(baseWritten.JsonText, nullptr, false);
    oursJson["data"]["objects"]["1"]["params"]["Octaves"] = 6;
    theirsJson["data"]["objects"]["2"]["params"]["Bias"] = 0.25;

    const vy::MergeResult merged = vy::MergeAssetJson(baseWritten.JsonText, oursJson.dump(), theirsJson.dump());
    ASSERT_EQ(merged.Status, vy::MergeStatus::Clean);
    const Json mergedJson = Json::parse(merged.MergedJson, nullptr, false);
    ASSERT_FALSE(mergedJson.is_discarded());
    EXPECT_EQ(mergedJson["data"]["objects"]["1"]["params"]["Octaves"], 6);
    EXPECT_DOUBLE_EQ(mergedJson["data"]["objects"]["2"]["params"]["Bias"].get<double>(), 0.25);
}

TEST(SchemaLock, DumpSchemas)
{
    vy::TypeRegistry registry;
    const vy::RegisterResult reg = vy::RegisterBuiltinAssetTypes(registry);
    ASSERT_TRUE(reg.Succeeded()) << reg.Message;
    registry.Freeze();

    ASSERT_FALSE(registry.Types().empty());

    for (const vy::RegisteredType& entry : registry.Types())
    {
        if (entry.TypeInfo != nullptr)
        {
            EXPECT_NE(entry.SchemaHash, 0u) << entry.Name;
        }
    }

    if (::testing::GTEST_FLAG(filter) != "SchemaLock.DumpSchemas")
    {
        return;
    }

    const auto storageLabel = [](vy::StorageKind kind) noexcept -> const char*
    {
        switch (kind)
        {
        case vy::StorageKind::Leaf:
            return "leaf";
        case vy::StorageKind::Container:
            return "container";
        case vy::StorageKind::Invalid:
        default:
            return "invalid";
        }
    };

    Json schemas = Json::array();

    for (const vy::RegisteredType& entry : registry.Types())
    {
        schemas.push_back(Json
        {
            { "allow_prototype", entry.AllowPrototype },
            { "name", entry.Name },
            { "schema_hash", std::format("0x{:016x}", entry.SchemaHash) },
            { "schema_version", entry.SchemaVersion },
            { "storage", storageLabel(entry.Storage) },
        });
    }

    Json payload;
    payload["module"] = "verity_assets";
    payload["schemas"] = std::move(schemas);
    std::cout << "DD_SCHEMA_LOCK_BEGIN\n" << payload.dump(2) << "\nDD_SCHEMA_LOCK_END\n";
}
