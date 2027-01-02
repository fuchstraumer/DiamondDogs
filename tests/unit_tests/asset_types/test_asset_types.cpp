#include "assets/AssetTypes.hpp"
#include "reflect/FiniteCheck.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/VerityRefs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <utility>

namespace
{
using Json = nlohmann::json;

static_assert(!vy::ContainsLink<asset::Texture2D>());
static_assert(!vy::ContainsLink<asset::Material>());
static_assert(!vy::ContainsLink<asset::StaticMesh>());
static_assert(!vy::ContainsLink<asset::StaticMeshSlot>());

static_assert(foundation::reflect::AllFinite(asset::Texture2D{}));
static_assert(foundation::reflect::AllFinite(asset::Material{}));
} // namespace

TEST(AssetTypesTests, EnumToStringCoversValuesAndInvalid)
{
    EXPECT_EQ(asset::ToString(asset::TextureSourceFormat::Invalid), "Invalid");
    EXPECT_EQ(asset::ToString(asset::TextureSourceFormat::Ktx2Uastc), "Ktx2Uastc");
    EXPECT_EQ(asset::ToString(asset::TextureSourceFormat::Ktx2R16), "Ktx2R16");
    EXPECT_EQ(asset::ToString(asset::TextureColorSpace::Srgb), "Srgb");
    EXPECT_EQ(asset::ToString(asset::TextureChannelLayout::OrdAoRoughDispCavity), "OrdAoRoughDispCavity");
    EXPECT_EQ(asset::ToString(asset::TextureAddressMode::Clamp), "Clamp");
    EXPECT_EQ(asset::ToString(asset::NormalYConvention::DirectXNegativeY), "DirectXNegativeY");
    EXPECT_EQ(asset::ToString(asset::MaterialShadingModel::Foliage), "Foliage");
    EXPECT_EQ(asset::ToString(asset::MaterialAlphaMode::Mask), "Mask");
    EXPECT_EQ(asset::ToString(asset::MaterialSurfacePacking::MegascansOrd), "MegascansOrd");
    EXPECT_EQ(asset::ToString(asset::MeshSourceFormat::MegapackMeshV3), "MegapackMeshV3");
    EXPECT_EQ(asset::ToString(asset::MeshSubObjectLayout::Variants), "Variants");
}

TEST(AssetTypesTests, AllFiniteDetectsNonFiniteFieldsInCoreAssets)
{
    asset::Texture2D texture{};
    EXPECT_TRUE(foundation::reflect::AllFinite(texture));
    texture.HeightMax = std::numeric_limits<float>::quiet_NaN();
    EXPECT_FALSE(foundation::reflect::AllFinite(texture));

    asset::Material material{};
    EXPECT_TRUE(foundation::reflect::AllFinite(material));
    material.RoughnessFactor = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(foundation::reflect::AllFinite(material));

    asset::StaticMesh mesh{};
    EXPECT_TRUE(foundation::reflect::AllFinite(mesh));
    mesh.UnitScaleMeters = -std::numeric_limits<float>::infinity();
    EXPECT_FALSE(foundation::reflect::AllFinite(mesh));
}

TEST(AssetTypesTests, DistinctSchemaHashesForCoreAssetTypes)
{
    constexpr uint64_t textureHash = foundation::reflect::SchemaHash<asset::Texture2D>();
    constexpr uint64_t materialHash = foundation::reflect::SchemaHash<asset::Material>();
    constexpr uint64_t meshHash = foundation::reflect::SchemaHash<asset::StaticMesh>();
    constexpr uint64_t slotHash = foundation::reflect::SchemaHash<asset::StaticMeshSlot>();

    EXPECT_NE(textureHash, 0u);
    EXPECT_NE(materialHash, 0u);
    EXPECT_NE(meshHash, 0u);
    EXPECT_NE(slotHash, 0u);
    EXPECT_NE(textureHash, materialHash);
    EXPECT_NE(materialHash, meshHash);
    EXPECT_NE(meshHash, slotHash);
}

TEST(SchemaLock, DumpSchemas)
{
    struct SchemaEntry
    {
        const char* Name{ nullptr };
        uint64_t Hash{ 0u };
        int32_t Version{ 1 };
    };

    const std::array<SchemaEntry, 14> entries
    {
        SchemaEntry{ "asset.Material", foundation::reflect::SchemaHash<asset::Material>(), 1 },
        SchemaEntry{ "asset.MaterialAlphaMode", foundation::reflect::SchemaHash<asset::MaterialAlphaMode>(), 1 },
        SchemaEntry{ "asset.MaterialShadingModel", foundation::reflect::SchemaHash<asset::MaterialShadingModel>(), 1 },
        SchemaEntry{ "asset.MaterialSurfacePacking", foundation::reflect::SchemaHash<asset::MaterialSurfacePacking>(), 1 },
        SchemaEntry{ "asset.MeshSourceFormat", foundation::reflect::SchemaHash<asset::MeshSourceFormat>(), 1 },
        SchemaEntry{ "asset.MeshSubObjectLayout", foundation::reflect::SchemaHash<asset::MeshSubObjectLayout>(), 1 },
        SchemaEntry{ "asset.NormalYConvention", foundation::reflect::SchemaHash<asset::NormalYConvention>(), 1 },
        SchemaEntry{ "asset.StaticMesh", foundation::reflect::SchemaHash<asset::StaticMesh>(), 1 },
        SchemaEntry{ "asset.StaticMeshSlot", foundation::reflect::SchemaHash<asset::StaticMeshSlot>(), 1 },
        SchemaEntry{ "asset.Texture2D", foundation::reflect::SchemaHash<asset::Texture2D>(), 1 },
        SchemaEntry{ "asset.TextureAddressMode", foundation::reflect::SchemaHash<asset::TextureAddressMode>(), 1 },
        SchemaEntry{ "asset.TextureChannelLayout", foundation::reflect::SchemaHash<asset::TextureChannelLayout>(), 1 },
        SchemaEntry{ "asset.TextureColorSpace", foundation::reflect::SchemaHash<asset::TextureColorSpace>(), 1 },
        SchemaEntry{ "asset.TextureSourceFormat", foundation::reflect::SchemaHash<asset::TextureSourceFormat>(), 1 },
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
    payload["module"] = "asset_types";
    payload["schemas"] = std::move(schemas);
    std::cout << "DD_SCHEMA_LOCK_BEGIN\n" << payload.dump(2) << "\nDD_SCHEMA_LOCK_END\n";
}
