#include "assets/AssetTypes.hpp"
#include "reflect/Describe.hpp"
#include "reflect/FiniteCheck.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/VerityRefs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <format>
#include <iostream>
#include <limits>
#include <nlohmann/json.hpp>
#include <string_view>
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
static_assert(foundation::reflect::FirstDefaultOutsideRange<asset::Texture2D>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<asset::Material>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<asset::StaticMesh>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<asset::StaticMeshSlot>().empty());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::TextureSourceFormat>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::TextureColorSpace>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::TextureChannelLayout>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::TextureAddressMode>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::NormalYConvention>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::MaterialShadingModel>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::MaterialAlphaMode>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::MaterialSurfacePacking>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::MeshSourceFormat>());
static_assert(foundation::reflect::EnumCasesCoverEnumerators<asset::MeshSubObjectLayout>());
template<typename EnumT>
[[nodiscard]] std::string_view ReflectedEnumName(EnumT value)
{
    const foundation::reflect::TypeInfo& info = foundation::reflect::GetTypeInfo<EnumT>();
    const foundation::reflect::EnumCaseInfo* found =
        foundation::reflect::FindEnumCase(info, static_cast<int64_t>(value));
    return (found != nullptr) ? found->Name : std::string_view{};
}
} // namespace

TEST(AssetTypesTests, ReflectedEnumCasesCoverValuesAndInvalid)
{
    EXPECT_EQ(ReflectedEnumName(asset::TextureSourceFormat::Invalid), "Invalid");
    EXPECT_EQ(ReflectedEnumName(asset::TextureSourceFormat::Ktx2Uastc), "Ktx2Uastc");
    EXPECT_EQ(ReflectedEnumName(asset::TextureSourceFormat::Ktx2R16), "Ktx2R16");
    EXPECT_EQ(ReflectedEnumName(asset::TextureSourceFormat::Ktx2R16BytePlanes), "Ktx2R16BytePlanes");
    EXPECT_EQ(ReflectedEnumName(asset::TextureColorSpace::Srgb), "Srgb");
    EXPECT_EQ(ReflectedEnumName(asset::TextureChannelLayout::OrdAoRoughDispCavity), "OrdAoRoughDispCavity");
    EXPECT_EQ(ReflectedEnumName(asset::TextureAddressMode::Clamp), "Clamp");
    EXPECT_EQ(ReflectedEnumName(asset::NormalYConvention::DirectXNegativeY), "DirectXNegativeY");
    EXPECT_EQ(ReflectedEnumName(asset::MaterialShadingModel::Foliage), "Foliage");
    EXPECT_EQ(ReflectedEnumName(asset::MaterialAlphaMode::Mask), "Mask");
    EXPECT_EQ(ReflectedEnumName(asset::MaterialSurfacePacking::MegascansOrd), "MegascansOrd");
    EXPECT_EQ(ReflectedEnumName(asset::MeshSourceFormat::MegapackMeshV3), "MegapackMeshV3");
    EXPECT_EQ(ReflectedEnumName(asset::MeshSubObjectLayout::Variants), "Variants");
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
    constexpr uint64_t k_TextureHash = foundation::reflect::SchemaHash<asset::Texture2D>();
    constexpr uint64_t k_MaterialHash = foundation::reflect::SchemaHash<asset::Material>();
    constexpr uint64_t k_MeshHash = foundation::reflect::SchemaHash<asset::StaticMesh>();
    constexpr uint64_t k_SlotHash = foundation::reflect::SchemaHash<asset::StaticMeshSlot>();

    EXPECT_NE(k_TextureHash, 0u);
    EXPECT_NE(k_MaterialHash, 0u);
    EXPECT_NE(k_MeshHash, 0u);
    EXPECT_NE(k_SlotHash, 0u);
    EXPECT_NE(k_TextureHash, k_MaterialHash);
    EXPECT_NE(k_MaterialHash, k_MeshHash);
    EXPECT_NE(k_MeshHash, k_SlotHash);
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
