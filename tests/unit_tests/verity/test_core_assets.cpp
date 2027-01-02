#include "assets/AssetTypes.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <gtest/gtest.h>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
class CoreAssetsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::RegisterResult reg = vy::RegisterBuiltinAssetTypes(registry);
        ASSERT_TRUE(reg.Succeeded()) << reg.Message;
        registry.Freeze();
    }

    [[nodiscard]] vy::AssetHeader makeHeader(std::string_view type_name, std::string_view name) const
    {
        const vy::RegisteredType* type = registry.FindByName(type_name);
        vy::AssetHeader header;
        header.Id = vy::GenerateAssetId();
        header.Type = std::string{ type_name };
        header.SchemaVersion = (type != nullptr) ? type->SchemaVersion : 1;
        header.Name = std::string{ name };
        return header;
    }

    template<typename T>
    vy::ProjectAssetEntry makeEntry(std::string logical_path, const vy::AssetHeader& header, const T& value)
    {
        const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
        EXPECT_TRUE(written.Succeeded());
        const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, registry);
        EXPECT_TRUE(read.Succeeded());

        vy::ProjectAssetEntry entry;
        entry.LogicalPath = std::move(logical_path);
        entry.DiskPath = entry.LogicalPath + ".vy.json";
        entry.Document = read.Document;
        entry.Refs = read.Refs;
        entry.Blobs = read.Blobs;
        return entry;
    }

    template<typename T>
    vy::AssetSnapshot makeSnapshot(std::string logical_path, const vy::AssetHeader& header, const T& value)
    {
        const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
        EXPECT_TRUE(written.Succeeded());
        const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, registry);
        EXPECT_TRUE(read.Succeeded());

        vy::AssetSnapshot assetSnap;
        assetSnap.LogicalPath = std::move(logical_path);
        assetSnap.DiskPath = assetSnap.LogicalPath + ".vy.json";
        assetSnap.Document = read.Document;
        return assetSnap;
    }

    vy::TypeRegistry registry;
};
} // namespace

TEST_F(CoreAssetsTest, RoundTripsTextureMaterialAndStaticMeshWithTypedRefs)
{
    asset::Texture2D baseColorTex{};
    baseColorTex.SourceFormat = asset::TextureSourceFormat::Ktx2Uastc;
    baseColorTex.ColorSpace = asset::TextureColorSpace::Srgb;
    baseColorTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::BaseColorR },
        .G = std::string{ asset::channel::BaseColorG },
        .B = std::string{ asset::channel::BaseColorB },
        .A = std::string{ asset::channel::Opacity },
    };
    baseColorTex.AddressMode = asset::TextureAddressMode::Clamp;
    baseColorTex.MaxResolution = 4096;
    const vy::AssetHeader baseColorHeader = makeHeader(vy::k_AssetTexture2DTypeName, "Volcanic BaseColor");

    asset::Texture2D normalTex{};
    normalTex.SourceFormat = asset::TextureSourceFormat::Ktx2Uastc;
    normalTex.ColorSpace = asset::TextureColorSpace::Linear;
    normalTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::NormalX },
        .G = std::string{ asset::channel::NormalY },
        .B = std::string{ asset::channel::NormalZ },
        .A = {},
    };
    normalTex.AddressMode = asset::TextureAddressMode::Clamp;
    normalTex.NormalY = asset::NormalYConvention::DirectXNegativeY;
    const vy::AssetHeader normalHeader = makeHeader(vy::k_AssetTexture2DTypeName, "Volcanic Normal");

    asset::Texture2D ordTex{};
    ordTex.SourceFormat = asset::TextureSourceFormat::Ktx2Uastc;
    ordTex.ColorSpace = asset::TextureColorSpace::Linear;
    ordTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::Ao },
        .G = std::string{ asset::channel::Roughness },
        .B = std::string{ asset::channel::Displacement },
        .A = std::string{ asset::channel::Cavity },
    };
    ordTex.AddressMode = asset::TextureAddressMode::Clamp;
    const vy::AssetHeader ordHeader = makeHeader(vy::k_AssetTexture2DTypeName, "Volcanic ORD");

    asset::Material material{};
    material.ShadingModel = asset::MaterialShadingModel::Standard;
    material.AlphaMode = asset::MaterialAlphaMode::Opaque;
    material.RoughnessFactor = 0.85f;
    material.NormalStrength = 1.15f;
    material.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = baseColorHeader.Id, .PathHint = "textures/basecolor", .Object = {} };
    material.NormalMap = vy::Ref<asset::Texture2D>{ .Id = normalHeader.Id, .PathHint = "textures/normal", .Object = {} };
    material.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = ordHeader.Id, .PathHint = "textures/ord", .Object = {} };
    const vy::AssetHeader materialHeader = makeHeader(vy::k_AssetMaterialTypeName, "Volcanic Rock");

    asset::StaticMesh mesh{};
    mesh.SourceFormat = asset::MeshSourceFormat::MegapackMeshV3;
    mesh.SubObjectLayout = asset::MeshSubObjectLayout::Variants;
    mesh.MaxClusterTriangles = 124;
    mesh.DebrisRelativeSize = 0.001f;
    mesh.MaterialSlots.push_back(asset::StaticMeshSlot
    {
        .SlotName = "MatID_1",
        .DefaultMaterial = vy::Ref<asset::Material>{ .Id = materialHeader.Id, .PathHint = "materials/volcanic", .Object = {} },
    });
    const vy::AssetHeader meshHeader = makeHeader(vy::k_AssetStaticMeshTypeName, "Volcanic Formation");

    std::vector<vy::ProjectAssetEntry> project
    {
        makeEntry("textures/basecolor", baseColorHeader, baseColorTex),
        makeEntry("textures/normal", normalHeader, normalTex),
        makeEntry("textures/ord", ordHeader, ordTex),
        makeEntry("materials/volcanic", materialHeader, material),
        makeEntry("meshes/volcanic_formation", meshHeader, mesh),
    };

    const vy::ValidationResult validation = vy::ValidateProject(project, registry, nullptr);
    EXPECT_FALSE(validation.HasErrors());

    const vy::AssetWriteResult writtenMesh = vy::WriteTypedAsset(meshHeader, mesh, {});
    ASSERT_TRUE(writtenMesh.Succeeded());
    const vy::TypedAssetReadResult<asset::StaticMesh> readMesh =
        vy::ReadTypedAsset<asset::StaticMesh>(writtenMesh.JsonText, registry);
    ASSERT_TRUE(readMesh.Succeeded());
    EXPECT_EQ(readMesh.Value, mesh);
}

TEST_F(CoreAssetsTest, MaterialPrototypeChainSupportsMaterialInstancesAndPreviewOverlay)
{
    const vy::AssetHeader texHeader = makeHeader(vy::k_AssetTexture2DTypeName, "Rock Albedo");
    const asset::Texture2D tex{};
    vy::AssetSnapshot texSnap = makeSnapshot("textures/rock_albedo", texHeader, tex);

    asset::Material master{};
    master.ShadingModel = asset::MaterialShadingModel::Standard;
    master.RoughnessFactor = 0.9f;
    master.NormalStrength = 1.25f;
    master.BaseColorFactor = { 0.8f, 0.78f, 0.75f };
    const vy::AssetHeader masterHeader = makeHeader(vy::k_AssetMaterialTypeName, "M_RockMaster");
    vy::AssetSnapshot masterSnap = makeSnapshot("materials/m_rock_master", masterHeader, master);

    vy::AssetHeader volcanicHeader = makeHeader(vy::k_AssetMaterialTypeName, "MI_Volcanic");
    volcanicHeader.Prototype = masterHeader.Id;
    vy::AssetSnapshot volcanicSnap{};
    volcanicSnap.LogicalPath = "materials/mi_volcanic";
    volcanicSnap.DiskPath = "materials/mi_volcanic.vy.json";
    volcanicSnap.Document.Header = volcanicHeader;
    volcanicSnap.Document.DataJson =
        std::string{ R"({"BaseColorMap":{"ref":{"id":")" } + texHeader.Id.ToUuidString() +
        R"(","path":"textures/rock_albedo"}},"RoughnessFactor":0.75})";

    vy::AssetHeader wetHeader = makeHeader(vy::k_AssetMaterialTypeName, "MI_VolcanicWet");
    wetHeader.Prototype = volcanicHeader.Id;
    vy::AssetSnapshot wetSnap{};
    wetSnap.LogicalPath = "materials/mi_volcanic_wet";
    wetSnap.DiskPath = "materials/mi_volcanic_wet.vy.json";
    wetSnap.Document.Header = wetHeader;
    wetSnap.Document.DataJson = R"({"RoughnessFactor":0.35})";

    vy::Snapshot snapshot;
    snapshot.Assets.emplace(texHeader.Id, &texSnap);
    snapshot.Assets.emplace(masterHeader.Id, &masterSnap);
    snapshot.Assets.emplace(volcanicHeader.Id, &volcanicSnap);
    snapshot.Assets.emplace(wetHeader.Id, &wetSnap);

    const vy::FlattenedAssetResult flat = vy::FlattenAsset(snapshot, wetHeader.Id, registry);
    ASSERT_TRUE(flat.Succeeded());

    asset::Material resolved{};
    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    std::vector<vy::VerityDiagnostic> diagnostics;
    ASSERT_EQ(vy::DecodeTypedDataErased(foundation::reflect::GetTypeInfo<asset::Material>(),
                                        &resolved,
                                        flat.FlattenedDataJson,
                                        refs,
                                        blobs,
                                        diagnostics),
              vy::VerityCode::Success);
    EXPECT_FLOAT_EQ(resolved.NormalStrength, 1.25f);
    EXPECT_FLOAT_EQ(resolved.RoughnessFactor, 0.35f);
    EXPECT_EQ(resolved.BaseColorMap.Id, texHeader.Id);

    // Scrubbing the parent material in PreviewOverlay flows through flattening to the child material instance.
    vy::PreviewOverlay overlay;
    overlay.SetDataJson(masterHeader.Id, R"({"NormalStrength":2.0})");
    const vy::FlattenedAssetResult scrubbed = vy::FlattenAsset(snapshot, wetHeader.Id, registry, &overlay);
    ASSERT_TRUE(scrubbed.Succeeded());

    asset::Material scrubbedResolved{};
    refs.clear();
    blobs.clear();
    diagnostics.clear();
    ASSERT_EQ(vy::DecodeTypedDataErased(foundation::reflect::GetTypeInfo<asset::Material>(),
                                        &scrubbedResolved,
                                        scrubbed.FlattenedDataJson,
                                        refs,
                                        blobs,
                                        diagnostics),
              vy::VerityCode::Success);
    EXPECT_FLOAT_EQ(scrubbedResolved.NormalStrength, 2.0f);
    EXPECT_FLOAT_EQ(scrubbedResolved.RoughnessFactor, 0.35f);
}

TEST_F(CoreAssetsTest, MaterialV1MigratesToV2RemovingSurfacePacking)
{
    const vy::AssetId id = vy::GenerateAssetId();
    const std::string v1Json =
        std::string{ R"({"vy":1,"type":"asset.Material","schema":1,"id":")" } +
        id.ToUuidString() +
        R"(","name":"LegacyMat","tags":[],"prototype":null,"data":{"AlphaCutoff":0.5,"AlphaMode":"Opaque","AoMap":null,"AoStrength":1,"BaseColorFactor":{"x":1,"y":1,"z":1},"BaseColorMap":null,"CavityStrength":1,"DoubleSided":false,"EmissiveColor":{"x":0,"y":0,"z":0},"EmissiveIntensity":0,"EmissiveMap":null,"FxMap":null,"HeightMap":null,"MetalnessFactor":0,"MetalnessMap":null,"NormalMap":null,"NormalStrength":1,"Opacity":1,"RoughnessFactor":0.75,"RoughnessMap":null,"ShadingModel":"Standard","SurfaceMap":null,"SurfacePacking":"MegascansOrd","UvOffset":{"x":0,"y":0},"UvScale":{"x":1,"y":1}}})";

    const vy::TypedAssetReadResult<asset::Material> read =
        vy::ReadTypedAsset<asset::Material>(v1Json, registry);
    ASSERT_TRUE(read.Succeeded())
        << (read.Read.Diagnostics.empty() ? std::string{} : read.Read.Diagnostics[0].Message);
    EXPECT_TRUE(read.Read.Document.WasMigrated);
    EXPECT_EQ(read.Read.Document.Header.SchemaVersion, 2);
    EXPECT_FLOAT_EQ(read.Value.RoughnessFactor, 0.75f);
}

TEST_F(CoreAssetsTest, RenameAndPathHintChangeKeepCookCanonicalBytesIdentical)
{
    const vy::AssetHeader texHeaderA = makeHeader(vy::k_AssetTexture2DTypeName, "Cliff Albedo");
    const asset::Texture2D tex{};
    vy::AssetSnapshot texSnapA = makeSnapshot("textures/cliff_albedo", texHeaderA, tex);

    asset::Material matA{};
    matA.RoughnessFactor = 0.65f;
    matA.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texHeaderA.Id, .PathHint = "textures/cliff_albedo", .Object = {} };
    const vy::AssetHeader matHeaderA = makeHeader(vy::k_AssetMaterialTypeName, "Cliff Material");
    vy::AssetSnapshot matSnapA = makeSnapshot("materials/cliff", matHeaderA, matA);

    asset::StaticMesh meshA{};
    meshA.MaterialSlots.push_back(asset::StaticMeshSlot
    {
        .SlotName = "Surface",
        .DefaultMaterial = vy::Ref<asset::Material>{ .Id = matHeaderA.Id, .PathHint = "materials/cliff", .Object = {} },
    });
    const vy::AssetHeader meshHeaderA = makeHeader(vy::k_AssetStaticMeshTypeName, "Cliff Rock");
    vy::AssetSnapshot meshSnapA = makeSnapshot("meshes/cliff_rock", meshHeaderA, meshA);

    vy::Snapshot snapA;
    snapA.Assets.emplace(texHeaderA.Id, &texSnapA);
    snapA.Assets.emplace(matHeaderA.Id, &matSnapA);
    snapA.Assets.emplace(meshHeaderA.Id, &meshSnapA);

    const vy::CookAssetPayload cookMatA = vy::PrepareAssetForCook(snapA, matHeaderA.Id, registry);
    const vy::CookAssetPayload cookMeshA = vy::PrepareAssetForCook(snapA, meshHeaderA.Id, registry);
    ASSERT_TRUE(cookMatA.Succeeded());
    ASSERT_TRUE(cookMeshA.Succeeded());

    // Clone with brand-new AssetIds, renamed display names, and moved logical paths / PathHints.
    const vy::AssetHeader texHeaderB = makeHeader(vy::k_AssetTexture2DTypeName, "Renamed Albedo");
    vy::AssetSnapshot texSnapB = makeSnapshot("archive/renamed_albedo", texHeaderB, tex);

    asset::Material matB = matA;
    matB.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texHeaderB.Id, .PathHint = "archive/renamed_albedo", .Object = {} };
    const vy::AssetHeader matHeaderB = makeHeader(vy::k_AssetMaterialTypeName, "Renamed Material");
    vy::AssetSnapshot matSnapB = makeSnapshot("archive/renamed_mat", matHeaderB, matB);

    asset::StaticMesh meshB = meshA;
    meshB.MaterialSlots[0].DefaultMaterial =
        vy::Ref<asset::Material>{ .Id = matHeaderB.Id, .PathHint = "archive/renamed_mat", .Object = {} };
    const vy::AssetHeader meshHeaderB = makeHeader(vy::k_AssetStaticMeshTypeName, "Renamed Rock");
    vy::AssetSnapshot meshSnapB = makeSnapshot("archive/renamed_rock", meshHeaderB, meshB);

    vy::Snapshot snapB;
    snapB.Assets.emplace(texHeaderB.Id, &texSnapB);
    snapB.Assets.emplace(matHeaderB.Id, &matSnapB);
    snapB.Assets.emplace(meshHeaderB.Id, &meshSnapB);

    const vy::CookAssetPayload cookMatB = vy::PrepareAssetForCook(snapB, matHeaderB.Id, registry);
    const vy::CookAssetPayload cookMeshB = vy::PrepareAssetForCook(snapB, meshHeaderB.Id, registry);
    ASSERT_TRUE(cookMatB.Succeeded());
    ASSERT_TRUE(cookMeshB.Succeeded());

    EXPECT_EQ(cookMatA.CookDataJson, cookMatB.CookDataJson);
    EXPECT_EQ(cookMeshA.CookDataJson, cookMeshB.CookDataJson);
    ASSERT_EQ(cookMatB.Refs.size(), 1u);
    EXPECT_EQ(cookMatB.Refs[0].TargetId, texHeaderB.Id);
    ASSERT_EQ(cookMeshB.Refs.size(), 1u);
    EXPECT_EQ(cookMeshB.Refs[0].TargetId, matHeaderB.Id);
}

TEST_F(CoreAssetsTest, ValidatorsRejectInvalidFieldsAndDanglingRefs)
{
    auto validateValue = [this](std::string_view type_name, const void* value)
    {
        const vy::RegisteredType* type = registry.FindByName(type_name);
        EXPECT_NE(type, nullptr);
        std::vector<vy::VerityDiagnostic> diagnostics;
        vy::ValidateRegisteredValue(*type, value, diagnostics);
        return diagnostics;
    };

    asset::Texture2D badTex{};
    badTex.SourceFormat = asset::TextureSourceFormat::Invalid;
    badTex.MaxResolution = 8;
    badTex.HeightMin = 2.0f;
    badTex.HeightMax = 1.0f;
    EXPECT_GE(validateValue(vy::k_AssetTexture2DTypeName, &badTex).size(), 3u);

    asset::Material badMat{};
    badMat.ShadingModel = asset::MaterialShadingModel::Invalid;
    badMat.RoughnessFactor = 1.5f;
    badMat.UvScale = { 0.0f, 1.0f };
    badMat.BaseColorFactor.x = std::numeric_limits<float>::quiet_NaN();
    EXPECT_GE(validateValue(vy::k_AssetMaterialTypeName, &badMat).size(), 4u);

    // Reflected FieldRange produces a single diagnostic per out-of-range scalar (no duplicate hook error).
    asset::Material singleRangeErrorMat{};
    singleRangeErrorMat.AlphaCutoff = 2.0f;
    const std::vector<vy::VerityDiagnostic> alphaDiags =
        validateValue(vy::k_AssetMaterialTypeName, &singleRangeErrorMat);
    ASSERT_EQ(alphaDiags.size(), 1u);
    EXPECT_EQ(alphaDiags[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(alphaDiags[0].Path, "AlphaCutoff");

    asset::StaticMesh badMesh{};
    badMesh.SourceFormat = asset::MeshSourceFormat::Invalid;
    badMesh.UnitScaleMeters = -1.0f;
    badMesh.MaxClusterTriangles = 512;
    badMesh.DebrisRelativeSize = 0.5f;
    EXPECT_GE(validateValue(vy::k_AssetStaticMeshTypeName, &badMesh).size(), 4u);

    // Cross-asset check rejects a dangling Material ref on StaticMesh.
    asset::StaticMesh danglingMesh{};
    danglingMesh.MaterialSlots.push_back(asset::StaticMeshSlot
    {
        .SlotName = "Missing",
        .DefaultMaterial = vy::Ref<asset::Material>{ .Id = vy::GenerateAssetId(), .PathHint = {}, .Object = {} },
    });
    const vy::AssetHeader danglingHeader = makeHeader(vy::k_AssetStaticMeshTypeName, "Dangling Mesh");
    std::vector<vy::ProjectAssetEntry> project
    {
        makeEntry("meshes/dangling", danglingHeader, danglingMesh),
    };
    const vy::ValidationResult projectValidation = vy::ValidateProject(project, registry, nullptr);
    EXPECT_TRUE(projectValidation.HasErrors());
}

TEST_F(CoreAssetsTest, TextureChannelsValidatorRejectsEmptyAndDuplicateNames)
{
    const vy::RegisteredType* type = registry.FindByName(vy::k_AssetTexture2DTypeName);
    ASSERT_NE(type, nullptr);

    asset::Texture2D emptyChannels{};
    emptyChannels.Channels = asset::TextureChannels{};
    std::vector<vy::VerityDiagnostic> emptyDiags;
    vy::ValidateRegisteredValue(*type, &emptyChannels, emptyDiags);
    ASSERT_FALSE(emptyDiags.empty());
    EXPECT_EQ(emptyDiags[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(emptyDiags[0].Path, "Channels");

    asset::Texture2D dupChannels{};
    dupChannels.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::Ao },
        .G = std::string{ asset::channel::Roughness },
        .B = std::string{ asset::channel::Ao },
        .A = {},
    };
    std::vector<vy::VerityDiagnostic> dupDiags;
    vy::ValidateRegisteredValue(*type, &dupChannels, dupDiags);
    ASSERT_FALSE(dupDiags.empty());
    EXPECT_EQ(dupDiags[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(dupDiags[0].Path, "Channels.B");

    asset::Texture2D customChannels{};
    customChannels.Channels = asset::TextureChannels
    {
        .R = "Wetness",
        .G = "wetness",
        .B = {},
        .A = {},
    };
    std::vector<vy::VerityDiagnostic> customDiags;
    vy::ValidateRegisteredValue(*type, &customChannels, customDiags);
    EXPECT_TRUE(customDiags.empty());
}

TEST_F(CoreAssetsTest, Texture2DMigratesAllV1ChannelLayoutsToV2)
{
    struct Case
    {
        std::string_view OldLayout;
        asset::TextureChannels Expected;
    };

    const std::vector<Case> cases
    {
        Case
        {
            "Rgba",
            asset::TextureChannels
            {
                .R = std::string{ asset::channel::BaseColorR },
                .G = std::string{ asset::channel::BaseColorG },
                .B = std::string{ asset::channel::BaseColorB },
                .A = std::string{ asset::channel::Opacity },
            },
        },
        Case
        {
            "NormalXxxY",
            asset::TextureChannels
            {
                .R = std::string{ asset::channel::NormalX },
                .G = std::string{ asset::channel::NormalY },
                .B = std::string{ asset::channel::NormalZ },
                .A = {},
            },
        },
        Case
        {
            "OrdAoRoughDispCavity",
            asset::TextureChannels
            {
                .R = std::string{ asset::channel::Ao },
                .G = std::string{ asset::channel::Roughness },
                .B = std::string{ asset::channel::Displacement },
                .A = std::string{ asset::channel::Cavity },
            },
        },
        Case
        {
            "OrmAoRoughMetal",
            asset::TextureChannels
            {
                .R = std::string{ asset::channel::Ao },
                .G = std::string{ asset::channel::Roughness },
                .B = std::string{ asset::channel::Metalness },
                .A = {},
            },
        },
        Case
        {
            "FxTranslucencyFuzz",
            asset::TextureChannels
            {
                .R = "Translucency.R",
                .G = "Translucency.G",
                .B = "Translucency.B",
                .A = std::string{ asset::channel::Fuzz },
            },
        },
        Case
        {
            "SingleChannel",
            asset::TextureChannels
            {
                .R = std::string{ asset::channel::Displacement },
                .G = {},
                .B = {},
                .A = {},
            },
        },
    };

    for (const Case& entry : cases)
    {
        const vy::AssetId id = vy::GenerateAssetId();
        const std::string v1Json =
            std::string{ R"({"vy":1,"type":"asset.Texture2D","schema":1,"id":")" } +
            id.ToUuidString() +
            R"(","name":"Legacy Tex","tags":[],"prototype":null,"data":{"AddressMode":"Wrap","ChannelLayout":")" +
            std::string{ entry.OldLayout } +
            R"(","ColorSpace":"Linear","GenerateMips":true,"HeightMax":1,"HeightMin":0,"MaxResolution":4096,"NormalY":"OpenGlPositiveY","PreserveAlphaCoverage":false,"SourceBlob":null,"SourceFormat":"Png"}})";

        const vy::TypedAssetReadResult<asset::Texture2D> read =
            vy::ReadTypedAsset<asset::Texture2D>(v1Json, registry);
        ASSERT_TRUE(read.Succeeded()) << "Failed migrating " << entry.OldLayout;
        EXPECT_EQ(read.Read.Document.Header.SchemaVersion, 2);
        EXPECT_EQ(read.Value.Channels, entry.Expected) << "Mismatch for " << entry.OldLayout;
    }

    const vy::AssetId badId = vy::GenerateAssetId();
    const std::string badJson =
        std::string{ R"({"vy":1,"type":"asset.Texture2D","schema":1,"id":")" } +
        badId.ToUuidString() +
        R"(","name":"Bad Legacy Tex","tags":[],"prototype":null,"data":{"AddressMode":"Wrap","ChannelLayout":"Invalid","ColorSpace":"Linear","GenerateMips":true,"HeightMax":1,"HeightMin":0,"MaxResolution":4096,"NormalY":"OpenGlPositiveY","PreserveAlphaCoverage":false,"SourceBlob":null,"SourceFormat":"Png"}})";

    const vy::TypedAssetReadResult<asset::Texture2D> badRead =
        vy::ReadTypedAsset<asset::Texture2D>(badJson, registry);
    EXPECT_FALSE(badRead.Succeeded());

    // A v1 Texture2D missing ChannelLayout defaults to RGBA, matching pre-v2 deserialization.
    const vy::AssetId omittedId = vy::GenerateAssetId();
    const std::string omittedJson =
        std::string{ R"({"vy":1,"type":"asset.Texture2D","schema":1,"id":")" } +
        omittedId.ToUuidString() +
        R"(","name":"Legacy Omitted Layout","tags":[],"prototype":null,"data":{"AddressMode":"Wrap","ColorSpace":"Srgb","GenerateMips":true,"HeightMax":1,"HeightMin":0,"MaxResolution":4096,"NormalY":"OpenGlPositiveY","PreserveAlphaCoverage":false,"SourceBlob":null,"SourceFormat":"Png"}})";

    const vy::TypedAssetReadResult<asset::Texture2D> omittedRead =
        vy::ReadTypedAsset<asset::Texture2D>(omittedJson, registry);
    ASSERT_TRUE(omittedRead.Succeeded());
    EXPECT_EQ(omittedRead.Read.Document.Header.SchemaVersion, 2);
    EXPECT_EQ(omittedRead.Value.Channels,
              (asset::TextureChannels{
                  .R = std::string{ asset::channel::BaseColorR },
                  .G = std::string{ asset::channel::BaseColorG },
                  .B = std::string{ asset::channel::BaseColorB },
                  .A = std::string{ asset::channel::Opacity },
              }));
}
