#include "AssetKind.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "ToolKind.hpp"
#include "ToolTable.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Scheduler.hpp"
#include "async/WorkerThreads.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/AssetCookRules.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/Ktx2Transcoder.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#if defined(__clang__)
    #pragma clang diagnostic push
    #pragma clang diagnostic ignored "-Wall"
    #pragma clang diagnostic ignored "-Wextra"
    #pragma clang diagnostic ignored "-Wunused-function"
    #pragma clang diagnostic ignored "-Wmissing-field-initializers"
    #pragma clang diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
    #pragma warning(push, 0)
#endif
#include "stb_image_write.h"
#if defined(__clang__)
    #pragma clang diagnostic pop
#elif defined(_MSC_VER)
    #pragma warning(pop)
#endif

namespace
{
struct TempDirGuard
{
    std::filesystem::path Path;

    explicit TempDirGuard(std::string_view tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        Path = std::filesystem::temp_directory_path() /
               ("dd_asset_cook_" + std::string{ tag } + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::create_directories(Path, ec);
    }

    ~TempDirGuard()
    {
        std::error_code ec;
        std::filesystem::remove_all(Path, ec);
    }

    TempDirGuard(const TempDirGuard&) = delete;
    TempDirGuard& operator=(const TempDirGuard&) = delete;
};

[[nodiscard]] std::vector<std::byte> ReadBinaryFile(const std::filesystem::path& path);
[[nodiscard]] std::vector<std::byte> MakeSolidPngBytes(int32_t width,
                                                       int32_t height,
                                                       uint8_t r,
                                                       uint8_t g,
                                                       uint8_t b,
                                                       uint8_t a);
template<typename T>
[[nodiscard]] std::string ExtractCanonicalDataJson(std::string_view type_name,
                                                   const vy::AssetId& id,
                                                   const T& value,
                                                   const vy::TypeRegistry& registry)
{
    vy::AssetHeader header{};
    header.Id = id;
    header.Type = std::string{ type_name };
    header.SchemaVersion = 1;
    header.Name = "tmp";
    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
    EXPECT_TRUE(written.Succeeded());
    const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, registry);
    EXPECT_TRUE(read.Succeeded());
    return read.Document.DataJson;
}

[[nodiscard]] cc::ToolDescription MakeToolDesc(const std::filesystem::path& exe_path);
void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler);
void DrainExecutor(cc::Executor& executor, foundation::Scheduler& scheduler);
void VerifyCookedMeshGeometryInvariants(const vy::cook::CookedMesh& cooked,
                                        int32_t max_meshlet_verts,
                                        int32_t max_meshlet_tris);
[[nodiscard]] int32_t CountOpenEdgesByPosition(const vy::cook::CookedMesh& cooked, size_t lod_index);
[[nodiscard]] int32_t CountLodTriangles(const vy::cook::CookedMesh& cooked, size_t lod_index) noexcept;
} // namespace

TEST(AssetCookPipelineTest, FullDagCooksSuzanneMaterialChainAndPreservesKeysAcrossRenameAndCopy)
{
    TempDirGuard temp{ "full_dag" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    const vy::HostOpenResult opened = host.Open(projectDir, types, hostOpts);
    ASSERT_TRUE(opened.Succeeded());

    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const std::vector<std::byte> suzanneBytes = ReadBinaryFile(suzannePath);
    ASSERT_FALSE(suzanneBytes.empty());

    const std::vector<std::byte> pngBytes = MakeSolidPngBytes(16, 16, 180u, 90u, 45u, 255u);
    ASSERT_FALSE(pngBytes.empty());

    const vy::BlobWriteResult meshBlob = host.Blobs().Write(suzanneBytes);
    const vy::BlobWriteResult texBlob = host.Blobs().Write(pngBytes);
    ASSERT_EQ(meshBlob.Code, vy::VerityCode::Success);
    ASSERT_EQ(texBlob.Code, vy::VerityCode::Success);

    const vy::AssetId texId = vy::GenerateAssetId();
    const vy::AssetId parentMatId = vy::GenerateAssetId();
    const vy::AssetId childMatId = vy::GenerateAssetId();
    const vy::AssetId meshId = vy::GenerateAssetId();

    asset::Texture2D texAsset{};
    texAsset.SourceBlob = texBlob.Ref;
    texAsset.SourceFormat = asset::TextureSourceFormat::Png;
    texAsset.ColorSpace = asset::TextureColorSpace::Srgb;

    asset::Material parentMat{};
    parentMat.RoughnessFactor = 0.7f;
    parentMat.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texId, .PathHint = "textures/albedo", .Object = {} };

    asset::StaticMesh meshAsset{};
    meshAsset.SourceBlob = meshBlob.Ref;
    meshAsset.SourceFormat = asset::MeshSourceFormat::Fbx;
    meshAsset.GenerateTangents = true;
    meshAsset.BuildClusters = true;
    meshAsset.MaxClusterTriangles = 124;
    meshAsset.MaterialSlots.push_back(asset::StaticMeshSlot
                                      {
                                          .SlotName = "Monkey",
                                          .DefaultMaterial = vy::Ref<asset::Material>
                                          {
                                              .Id = childMatId,
                                              .PathHint = "materials/child",
                                              .Object = {},
                                          },
                                      });

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };

    vy::Proposal seed{};
    seed.Proposer = testProposer;
    seed.Description = "seed core assets";
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "textures/albedo",
                           .Name = "Albedo",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texId, texAsset, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = parentMatId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "materials/master",
                           .Name = "M_Master",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, parentMatId, parentMat, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = childMatId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "materials/child",
                           .Name = "MI_Child",
                           .InitialDataJson = R"({"BaseColorFactor":{"x":0.25,"y":0.5,"z":0.75}})",
                           .Prototype = parentMatId,
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = meshId,
                           .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                           .LogicalPath = "meshes/suzanne",
                           .Name = "Suzanne",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetStaticMeshTypeName, meshId, meshAsset, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(seed).Succeeded());

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto basisKey = tools.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    const auto importerKey = tools.Add(MakeToolDesc(VERITY_MESH_IMPORTER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    ASSERT_TRUE(importerKey.has_value());

    vy::cook::CoreAssetCookTools cookTools{};
    cookTools.BasisEncoderTool = *basisKey;
    cookTools.MeshImporterTool = *importerKey;
    cookTools.MeshLodCount = 3;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &cookTools);

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    std::vector<cc::IngestResult> ingestHolds;
    const auto lowerAndIngest = [&](const vy::Snapshot& snap,
                                    const vy::PreviewOverlay* overlay,
                                    const vy::AssetId& target_mesh,
                                    const vy::AssetId& target_mat,
                                    cc::RecipeTable& target_recipes,
                                    cc::RecipeId& out_mesh_recipe,
                                    cc::RecipeId& out_mat_recipe,
                                    std::vector<cc::IngestResult>& holds)
    {
        vy::cook::SnapshotCookContext ctx{};
        ctx.Snap = &snap;
        ctx.Types = &types;
        ctx.Blobs = &host.Blobs();
        ctx.Sources = &sources;
        ctx.Tools = &tools;
        ctx.Rules = &rules;
        ctx.Overlay = overlay;

        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult loweredMesh = builder.LowerAsset(target_mesh);
        ASSERT_TRUE(loweredMesh.Succeeded());
        const vy::cook::LoweredAsset* loweredMat = builder.FindLowered(target_mat);
        ASSERT_NE(loweredMat, nullptr);

        vy::cook::CookIngestResult ingested = builder.Ingest(kinds, target_recipes);
        ASSERT_TRUE(ingested.Succeeded());
        out_mesh_recipe = ingested.Ingest.NodeRecipes[loweredMesh.Output.NodeIndex];
        out_mat_recipe = ingested.Ingest.NodeRecipes[loweredMat->Output.NodeIndex];
        holds.push_back(std::move(ingested.Ingest));
    };

    cc::RecipeId meshRecipe1{};
    cc::RecipeId matRecipe1{};
    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        lowerAndIngest(*guard, nullptr, meshId, childMatId, recipes, meshRecipe1, matRecipe1, ingestHolds);
    }

    std::vector<std::byte> cookedMeshBytes1;
    std::vector<std::byte> cookedMatBytes1;
    {
        cc::Root meshRoot{ executor };
        cc::Root matRoot{ executor };
        meshRoot.Retarget(meshRecipe1, cc::Transience::Committed);
        matRoot.Retarget(matRecipe1, cc::Transience::Committed);
        PumpRootUntilSettled(meshRoot, scheduler);
        PumpRootUntilSettled(matRoot, scheduler);
        ASSERT_EQ(meshRoot.View().State, cc::TargetState::Succeeded);
        ASSERT_EQ(matRoot.View().State, cc::TargetState::Succeeded);

        const auto meshTaken = meshRoot.Take();
        const auto matTaken = matRoot.Take();
        ASSERT_TRUE(meshTaken.has_value());
        ASSERT_TRUE(matTaken.has_value());
        const std::span<const std::byte> mb = meshTaken->Outputs[0].ReadBytes();
        const std::span<const std::byte> matb = matTaken->Outputs[0].ReadBytes();
        cookedMeshBytes1.assign(mb.begin(), mb.end());
        cookedMatBytes1.assign(matb.begin(), matb.end());
    }

    const auto cookedMesh = vy::cook::ReadCookedMesh(cookedMeshBytes1);
    ASSERT_TRUE(cookedMesh.has_value());
    VerifyCookedMeshGeometryInvariants(*cookedMesh, 64, 124);

    const size_t lodCount = cookedMesh->Parts[0].Lods.size();
    ASSERT_GE(lodCount, 2u);
    const int32_t lod0OpenEdges = CountOpenEdgesByPosition(*cookedMesh, 0u);
    const int32_t lod0Tris = CountLodTriangles(*cookedMesh, 0u);
    const int32_t lod1Tris = CountLodTriangles(*cookedMesh, 1u);
    EXPECT_LT(lod1Tris, lod0Tris);

    for (size_t lodIdx = 1u; lodIdx < lodCount; ++lodIdx)
    {
        EXPECT_LE(CountOpenEdgesByPosition(*cookedMesh, lodIdx), lod0OpenEdges);
    }

    const auto cookedMat = vy::cook::ReadCookedMaterial(cookedMatBytes1);
    ASSERT_TRUE(cookedMat.has_value());
    EXPECT_NEAR(cookedMat->RoughnessFactor, 0.7f, 1.0e-5f);
    EXPECT_NEAR(cookedMat->BaseColorFactor.x, 0.25f, 1.0e-5f);
    EXPECT_NE(cookedMat->BoundTexturesMask & static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::BaseColor),
              0u);

    // Move assets to new logical paths -> every recipe key remains identical.
    vy::Proposal moveProp{};
    moveProp.Proposer = testProposer;
    moveProp.Description = "move assets";
    moveProp.Ops.push_back(vy::OpMoveAsset{ .Asset = texId, .NewLogicalPath = "textures/renamed/albedo2" });
    moveProp.Ops.push_back(vy::OpMoveAsset{ .Asset = childMatId, .NewLogicalPath = "materials/renamed/child2" });
    moveProp.Ops.push_back(vy::OpMoveAsset{ .Asset = meshId, .NewLogicalPath = "meshes/renamed/suzanne2" });
    ASSERT_TRUE(host.GetCommitter().Submit(moveProp).Succeeded());

    const vy::AssetId meshCopyId = vy::GenerateAssetId();
    vy::Proposal copyProp{};
    copyProp.Proposer = testProposer;
    copyProp.Description = "copy mesh";
    copyProp.Ops.push_back(vy::OpCreateAsset
                           {
                               .Asset = meshCopyId,
                               .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                               .LogicalPath = "meshes/suzanne_copy",
                               .Name = "Suzanne_Copy",
                               .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetStaticMeshTypeName, meshCopyId, meshAsset, types),
                           });
    ASSERT_TRUE(host.GetCommitter().Submit(copyProp).Succeeded());

    cc::RecipeId meshRecipeRenamed{};
    cc::RecipeId matRecipeRenamed{};
    cc::RecipeId meshRecipeCopy{};
    cc::RecipeId matRecipeCopy{};
    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        lowerAndIngest(*guard, nullptr, meshId, childMatId, recipes, meshRecipeRenamed, matRecipeRenamed, ingestHolds);
        lowerAndIngest(*guard, nullptr, meshCopyId, childMatId, recipes, meshRecipeCopy, matRecipeCopy, ingestHolds);
    }

    EXPECT_EQ(recipes.Get(meshRecipeRenamed).Key, recipes.Get(meshRecipe1).Key);
    EXPECT_EQ(recipes.Get(matRecipeRenamed).Key, recipes.Get(matRecipe1).Key);
    EXPECT_EQ(recipes.Get(meshRecipeCopy).Key, recipes.Get(meshRecipe1).Key);

    // PreviewOverlay scrub on parent material propagates to child material WITHOUT changing mesh key.
    vy::PreviewOverlay overlay;
    overlay.SetDataJson(parentMatId, R"({"RoughnessFactor":0.15})");

    cc::RecipeId meshRecipeScrub{};
    cc::RecipeId matRecipeScrub{};
    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        lowerAndIngest(*guard, &overlay, meshId, childMatId, recipes, meshRecipeScrub, matRecipeScrub, ingestHolds);
    }

    EXPECT_EQ(recipes.Get(meshRecipeScrub).Key, recipes.Get(meshRecipe1).Key);
    EXPECT_NE(recipes.Get(matRecipeScrub).Key, recipes.Get(matRecipe1).Key);

    {
        cc::Root scrubRoot{ executor };
        scrubRoot.Retarget(matRecipeScrub, cc::Transience::Transient);
        PumpRootUntilSettled(scrubRoot, scheduler);
        ASSERT_EQ(scrubRoot.View().State, cc::TargetState::Succeeded);

        const auto taken = scrubRoot.Take();
        ASSERT_TRUE(taken.has_value());
        const auto cookedMatScrub = vy::cook::ReadCookedMaterial(taken->Outputs[0].ReadBytes());
        ASSERT_TRUE(cookedMatScrub.has_value());
        EXPECT_NEAR(cookedMatScrub->RoughnessFactor, 0.15f, 1.0e-5f);
    }

    DrainExecutor(executor, scheduler);
    ingestHolds.clear();

    // Determinism check: clean Executor produces byte-identical cooked mesh output.
    cc::RecipeTable recipes2;
    std::vector<cc::IngestResult> ingestHolds2;
    cc::Executor executor2{ scheduler, kinds, recipes2 };
    executor2.UseSources(sources);
    executor2.UseWorkers(workers);
    executor2.UseTools(tools, **scratch);

    cc::RecipeId meshRecipeDet{};
    cc::RecipeId matRecipeDet{};
    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        lowerAndIngest(*guard, nullptr, meshId, childMatId, recipes2, meshRecipeDet, matRecipeDet, ingestHolds2);
    }

    std::vector<std::byte> cookedMeshBytes2;
    {
        cc::Root detRoot{ executor2 };
        detRoot.Retarget(meshRecipeDet, cc::Transience::Committed);
        PumpRootUntilSettled(detRoot, scheduler);
        ASSERT_EQ(detRoot.View().State, cc::TargetState::Succeeded);

        const auto taken = detRoot.Take();
        ASSERT_TRUE(taken.has_value());
        const std::span<const std::byte> mb = taken->Outputs[0].ReadBytes();
        cookedMeshBytes2.assign(mb.begin(), mb.end());
    }

    DrainExecutor(executor2, scheduler);
    ingestHolds2.clear();

    ASSERT_EQ(cookedMeshBytes1.size(), cookedMeshBytes2.size());
    EXPECT_TRUE(std::equal(cookedMeshBytes1.begin(), cookedMeshBytes1.end(), cookedMeshBytes2.begin()));

    host.Close();
}

namespace
{
std::vector<std::byte> EncodePngRgbaBuffer(int32_t width,
                                           int32_t height,
                                           std::span<const uint8_t> rgba)
{
    std::vector<std::byte> out;
    const auto writeCallback = [](void* ctx, void* data, int size)
    {
        auto* buffer = static_cast<std::vector<std::byte>*>(ctx);
        const auto* raw = static_cast<const std::byte*>(data);
        buffer->insert(buffer->end(), raw, raw + size);
    };
    const int ok = stbi_write_png_to_func(writeCallback, &out, width, height, 4, rgba.data(), width * 4);
    return (ok != 0) ? out : std::vector<std::byte>{};
}

int32_t CountGraphNodesOfKind(const cc::AuthoredGraph& graph, std::string_view kind_name) noexcept
{
    int32_t count = 0;

    for (const cc::AuthoredNode& node : graph.Nodes)
    {
        if (node.KindName == kind_name)
        {
            ++count;
        }
    }

    return count;
}

asset::Texture2D MakeLinearTextureAsset(const vy::BlobRef& blob,
                                        asset::TextureSourceFormat format,
                                        asset::TextureChannels channels)
{
    asset::Texture2D tex{};
    tex.SourceBlob = blob;
    tex.SourceFormat = format;
    tex.ColorSpace = asset::TextureColorSpace::Linear;
    tex.Channels = std::move(channels);
    tex.AddressMode = asset::TextureAddressMode::Wrap;
    tex.MaxResolution = 64;
    return tex;
}
} // namespace

TEST(AssetCookPipelineTest, SeparateOrmPngsCookIdenticalToHandPackedOrm)
{
    const std::filesystem::path basisExe = std::filesystem::path{ VERITY_BASIS_ENCODER_PATH };
    ASSERT_TRUE(std::filesystem::exists(basisExe)) << basisExe.string();

    TempDirGuard temp{ "orm_channel_match" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    constexpr int32_t k_Size = 16;
    std::vector<uint8_t> aoRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);
    std::vector<uint8_t> roughRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);
    std::vector<uint8_t> metalRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);
    std::vector<uint8_t> ormRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);

    for (int32_t y = 0; y < k_Size; ++y)
    {
        for (int32_t x = 0; x < k_Size; ++x)
        {
            const size_t idx = static_cast<size_t>((y * k_Size) + x) * 4u;
            const uint8_t ao = static_cast<uint8_t>(180 + ((x * 4) % 70));
            const uint8_t rough = static_cast<uint8_t>(40 + ((y * 11) % 180));
            const uint8_t metal = static_cast<uint8_t>((((x + y) & 1) == 0) ? 20u : 220u);

            aoRgba[idx] = ao;
            aoRgba[idx + 1u] = ao;
            aoRgba[idx + 2u] = ao;
            roughRgba[idx] = rough;
            roughRgba[idx + 1u] = rough;
            roughRgba[idx + 2u] = rough;
            metalRgba[idx] = metal;
            metalRgba[idx + 1u] = metal;
            metalRgba[idx + 2u] = metal;

            ormRgba[idx] = ao;
            ormRgba[idx + 1u] = rough;
            ormRgba[idx + 2u] = metal;
            ormRgba[idx + 3u] = 255u;
        }
    }

    const vy::BlobWriteResult aoBlob = host.Blobs().Write(EncodePngRgbaBuffer(k_Size, k_Size, aoRgba));
    const vy::BlobWriteResult roughBlob = host.Blobs().Write(EncodePngRgbaBuffer(k_Size, k_Size, roughRgba));
    const vy::BlobWriteResult metalBlob = host.Blobs().Write(EncodePngRgbaBuffer(k_Size, k_Size, metalRgba));
    const vy::BlobWriteResult ormBlob = host.Blobs().Write(EncodePngRgbaBuffer(k_Size, k_Size, ormRgba));
    ASSERT_TRUE(aoBlob.Succeeded() && roughBlob.Succeeded() && metalBlob.Succeeded() && ormBlob.Succeeded());

    const asset::Texture2D aoTex = MakeLinearTextureAsset(
        aoBlob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels{ .R = std::string{ asset::channel::Ao } });
    const asset::Texture2D roughTex = MakeLinearTextureAsset(
        roughBlob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels{ .R = std::string{ asset::channel::Roughness } });
    const asset::Texture2D metalTex = MakeLinearTextureAsset(
        metalBlob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels{ .R = std::string{ asset::channel::Metalness } });
    const asset::Texture2D ormTex = MakeLinearTextureAsset(
        ormBlob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels
        {
            .R = std::string{ asset::channel::Ao },
            .G = std::string{ asset::channel::Roughness },
            .B = std::string{ asset::channel::Metalness },
            .A = {},
        });

    const vy::AssetId aoId = vy::GenerateAssetId();
    const vy::AssetId roughId = vy::GenerateAssetId();
    const vy::AssetId metalId = vy::GenerateAssetId();
    const vy::AssetId ormId = vy::GenerateAssetId();
    const vy::AssetId matSeparateId = vy::GenerateAssetId();
    const vy::AssetId matPackedId = vy::GenerateAssetId();

    asset::Material matSeparate{};
    matSeparate.AoMap = vy::Ref<asset::Texture2D>{ .Id = aoId, .PathHint = "tex/ao" };
    matSeparate.RoughnessMap = vy::Ref<asset::Texture2D>{ .Id = roughId, .PathHint = "tex/rough" };
    matSeparate.MetalnessMap = vy::Ref<asset::Texture2D>{ .Id = metalId, .PathHint = "tex/metal" };

    asset::Material matPacked{};
    matPacked.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = ormId, .PathHint = "tex/orm" };

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };
    vy::Proposal prop{};
    prop.Proposer = testProposer;
    prop.Description = "seed ORM parity assets";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = aoId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/ao",
                           .Name = "AO",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, aoId, aoTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = roughId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/rough",
                           .Name = "Rough",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, roughId, roughTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = metalId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/metal",
                           .Name = "Metal",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, metalId, metalTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = ormId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/orm",
                           .Name = "ORM",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, ormId, ormTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matSeparateId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/separate",
                           .Name = "Separate",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matSeparateId, matSeparate, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matPackedId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/packed",
                           .Name = "Packed",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matPackedId, matPacked, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    const auto basisKey = toolTable.Add(MakeToolDesc(basisExe));
    ASSERT_TRUE(basisKey.has_value());
    vy::cook::CoreAssetCookTools tools{};
    tools.BasisEncoderTool = *basisKey;
    tools.BasisPackLevel = 1u;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(toolTable, **scratch);

    std::vector<std::byte> separateSurfaceKtx2;
    std::vector<std::byte> packedSurfaceKtx2;
    std::vector<std::byte> separateMatBytes;
    std::vector<std::byte> packedMatBytes;

    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        const vy::cook::LowerAssetResult sepRes = builder.LowerAsset(matSeparateId);
        ASSERT_TRUE(sepRes.Succeeded())
            << (sepRes.Diagnostics.empty() ? std::string{} : sepRes.Diagnostics[0].Message);
        // 3 standalone texture encode nodes + 1 repacked ORM encode node.
        const int32_t encodeCountAfterSep =
            CountGraphNodesOfKind(builder.Graph(), vy::cook::BasisEncodeKind::Name);
        EXPECT_EQ(encodeCountAfterSep, 4);

        const vy::cook::LowerAssetResult packRes = builder.LowerAsset(matPackedId);
        ASSERT_TRUE(packRes.Succeeded());
        // Only the ORM texture's own encode node is added (zero extra packing node for pass-through).
        EXPECT_EQ(CountGraphNodesOfKind(builder.Graph(), vy::cook::BasisEncodeKind::Name), 5);

        const vy::cook::LoweredAsset* loweredSep = builder.FindLowered(matSeparateId);
        const vy::cook::LoweredAsset* loweredPack = builder.FindLowered(matPackedId);
        ASSERT_NE(loweredSep, nullptr);
        ASSERT_NE(loweredPack, nullptr);
        ASSERT_EQ(loweredSep->DerivedOutputs.size(), 1u);
        EXPECT_EQ(loweredSep->DerivedOutputs[0].Name, "SurfaceMap");
        EXPECT_TRUE(loweredPack->DerivedOutputs.empty());

        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        ASSERT_TRUE(ingested.Succeeded());

        const auto cookRecipe = [&](const cc::RecipeId& id) -> std::vector<std::byte>
        {
            cc::Root root{ executor };
            root.Retarget(id, cc::Transience::Committed);
            PumpRootUntilSettled(root, scheduler);
            EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
            const auto taken = root.Take();
            EXPECT_TRUE(taken.has_value());
            if (!taken.has_value() || taken->Outputs.empty())
            {
                return {};
            }
            const std::span<const std::byte> bytes = taken->Outputs[0].ReadBytes();
            return { bytes.begin(), bytes.end() };
        };

        separateSurfaceKtx2 = cookRecipe(ingested.Ingest.NodeRecipes[loweredSep->DerivedOutputs[0].Output.NodeIndex]);
        packedSurfaceKtx2 = cookRecipe(ingested.Ingest.NodeRecipes[loweredPack->Refs[0].TargetOutput.NodeIndex]);
        separateMatBytes = cookRecipe(ingested.Ingest.NodeRecipes[sepRes.Output.NodeIndex]);
        packedMatBytes = cookRecipe(ingested.Ingest.NodeRecipes[packRes.Output.NodeIndex]);
    }

    ASSERT_FALSE(separateSurfaceKtx2.empty());
    ASSERT_EQ(separateSurfaceKtx2.size(), packedSurfaceKtx2.size());
    EXPECT_TRUE(std::equal(separateSurfaceKtx2.begin(), separateSurfaceKtx2.end(), packedSurfaceKtx2.begin()));

    const auto sepMat = vy::cook::ReadCookedMaterial(separateMatBytes);
    const auto packMat = vy::cook::ReadCookedMaterial(packedMatBytes);
    ASSERT_TRUE(sepMat.has_value());
    ASSERT_TRUE(packMat.has_value());
    EXPECT_EQ(sepMat->SurfaceLayout, vy::cook::MaterialSurfaceLayout::SurfaceOrm);
    EXPECT_EQ(packMat->SurfaceLayout, vy::cook::MaterialSurfaceLayout::SurfaceOrm);
    EXPECT_EQ(sepMat->BoundTexturesMask, static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface));
    EXPECT_EQ(packMat->BoundTexturesMask, static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface));

    DrainExecutor(executor, scheduler);
    host.Close();
}

TEST(AssetCookPipelineTest, CustomChannelNameWarnsAndIsIgnoredByMaterialCook)
{
    TempDirGuard temp{ "custom_channel" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const vy::BlobWriteResult blob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 128u, 128u, 128u, 255u));
    ASSERT_TRUE(blob.Succeeded());

    asset::Texture2D customTex{};
    customTex.SourceBlob = blob.Ref;
    customTex.SourceFormat = asset::TextureSourceFormat::Png;
    customTex.ColorSpace = asset::TextureColorSpace::Srgb;
    customTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::BaseColorR },
        .G = std::string{ asset::channel::BaseColorG },
        .B = std::string{ asset::channel::BaseColorB },
        .A = "CustomMask",
    };

    const vy::AssetId texId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();

    asset::Material mat{};
    mat.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texId, .PathHint = "tex/custom" };

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };
    vy::Proposal prop{};
    prop.Proposer = testProposer;
    prop.Description = "custom channel";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/custom",
                           .Name = "CustomTex",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texId, customTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/custom",
                           .Name = "CustomMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, mat, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    tools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(matId);
        ASSERT_TRUE(lowered.Succeeded());
        ASSERT_EQ(lowered.Diagnostics.size(), 1u);
        EXPECT_EQ(lowered.Diagnostics[0].Severity, vy::DiagnosticSeverity::Warning);
        const std::string& msg = lowered.Diagnostics[0].Message;
        EXPECT_NE(msg.find(matId.ToUuidString()), std::string::npos) << msg;
        EXPECT_NE(msg.find(texId.ToUuidString()), std::string::npos) << msg;
        EXPECT_NE(msg.find("CustomMask"), std::string::npos) << msg;
    }

    host.Close();
}

TEST(AssetCookPipelineTest, MegascansOrdPassesThroughWithoutPackingNode)
{
    TempDirGuard temp{ "ord_passthrough" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const vy::BlobWriteResult blob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 200u, 128u, 127u, 240u));
    ASSERT_TRUE(blob.Succeeded());

    const asset::Texture2D ordTex = MakeLinearTextureAsset(
        blob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels
        {
            .R = std::string{ asset::channel::Ao },
            .G = std::string{ asset::channel::Roughness },
            .B = std::string{ asset::channel::Displacement },
            .A = std::string{ asset::channel::Cavity },
        });

    const vy::AssetId ordId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();

    asset::Material mat{};
    mat.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = ordId, .PathHint = "tex/ord" };

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };
    vy::Proposal prop{};
    prop.Proposer = testProposer;
    prop.Description = "megascans ord";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = ordId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/ord",
                           .Name = "OrdTex",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, ordId, ordTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/ord",
                           .Name = "OrdMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, mat, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    tools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(matId);
        ASSERT_TRUE(lowered.Succeeded())
            << (lowered.Diagnostics.empty() ? std::string{} : lowered.Diagnostics[0].Message);
        EXPECT_EQ(CountGraphNodesOfKind(builder.Graph(), vy::cook::BasisEncodeKind::Name), 1);

        const vy::cook::LoweredAsset* loweredMat = builder.FindLowered(matId);
        ASSERT_NE(loweredMat, nullptr);
        EXPECT_TRUE(loweredMat->DerivedOutputs.empty());
    }

    host.Close();
}

TEST(AssetCookPipelineTest, MaterialSurfaceHeightColorSpaceSharedOrmAndSlotSemantics)
{
    TempDirGuard temp{ "mat_surface_rules" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const vy::BlobWriteResult pngBlob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 200u, 128u, 64u, 255u));
    ASSERT_TRUE(pngBlob.Succeeded());

    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const vy::BlobWriteResult fbxBlob = host.Blobs().Write(ReadBinaryFile(suzannePath));
    ASSERT_TRUE(fbxBlob.Succeeded());

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "rules" };

    const auto createTex = [&](std::string_view path, const asset::Texture2D& tex) -> vy::AssetId
    {
        const vy::AssetId id = vy::GenerateAssetId();
        vy::Proposal p{};
        p.Proposer = proposer;
        p.Description = "tex";
        p.Ops.push_back(vy::OpCreateAsset
                        {
                            .Asset = id,
                            .Type = std::string{ vy::k_AssetTexture2DTypeName },
                            .LogicalPath = std::string{ path },
                            .Name = std::string{ path },
                            .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, id, tex, types),
                        });
        EXPECT_TRUE(host.GetCommitter().Submit(p).Succeeded());
        return id;
    };

    const vy::AssetId ordId = createTex(
        "tex/ord",
        MakeLinearTextureAsset(pngBlob.Ref,
                               asset::TextureSourceFormat::Png,
                               asset::TextureChannels
                               {
                                   .R = std::string{ asset::channel::Ao },
                                   .G = std::string{ asset::channel::Roughness },
                                   .B = std::string{ asset::channel::Displacement },
                                   .A = std::string{ asset::channel::Cavity },
                               }));

    const vy::AssetId ormId = createTex(
        "tex/orm",
        MakeLinearTextureAsset(pngBlob.Ref,
                               asset::TextureSourceFormat::Png,
                               asset::TextureChannels
                               {
                                   .R = std::string{ asset::channel::Ao },
                                   .G = std::string{ asset::channel::Roughness },
                                   .B = std::string{ asset::channel::Metalness },
                                   .A = {},
                               }));

    asset::Texture2D srgbOrm = MakeLinearTextureAsset(pngBlob.Ref,
                                                      asset::TextureSourceFormat::Png,
                                                      asset::TextureChannels
                                                      {
                                                          .R = std::string{ asset::channel::Ao },
                                                          .G = std::string{ asset::channel::Roughness },
                                                          .B = std::string{ asset::channel::Metalness },
                                                          .A = {},
                                                      });
    srgbOrm.ColorSpace = asset::TextureColorSpace::Srgb;
    const vy::AssetId srgbOrmId = createTex("tex/srgb_orm", srgbOrm);

    asset::Texture2D srgbRoughG = MakeLinearTextureAsset(pngBlob.Ref,
                                                         asset::TextureSourceFormat::Png,
                                                         asset::TextureChannels
                                                         {
                                                             .R = {},
                                                             .G = std::string{ asset::channel::Roughness },
                                                             .B = {},
                                                             .A = {},
                                                         });
    srgbRoughG.ColorSpace = asset::TextureColorSpace::Srgb;
    const vy::AssetId srgbRoughGId = createTex("tex/srgb_rough_g", srgbRoughG);

    const vy::AssetId heightId = createTex(
        "tex/height",
        MakeLinearTextureAsset(pngBlob.Ref,
                               asset::TextureSourceFormat::Ktx2R16,
                               asset::TextureChannels{ .R = std::string{ asset::channel::Displacement } }));

    asset::Texture2D baseColorWithRoughA{};
    baseColorWithRoughA.SourceBlob = pngBlob.Ref;
    baseColorWithRoughA.SourceFormat = asset::TextureSourceFormat::Png;
    baseColorWithRoughA.ColorSpace = asset::TextureColorSpace::Srgb;
    baseColorWithRoughA.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::BaseColorR },
        .G = std::string{ asset::channel::BaseColorG },
        .B = std::string{ asset::channel::BaseColorB },
        .A = std::string{ asset::channel::Roughness },
    };
    const vy::AssetId baseColorRoughAId = createTex("tex/albedo_rough_a", baseColorWithRoughA);

    const vy::AssetId plainAlbedoId = createTex(
        "tex/plain_albedo",
        asset::Texture2D{ .SourceBlob = pngBlob.Ref, .SourceFormat = asset::TextureSourceFormat::Png });

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    const auto importerKey = toolTable.Add(MakeToolDesc(VERITY_MESH_IMPORTER_PATH));
    ASSERT_TRUE(basisKey.has_value() && importerKey.has_value());
    tools.BasisEncoderTool = *basisKey;
    tools.MeshImporterTool = *importerKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    struct MaterialCheckResult
    {
        bool Succeeded{ false };
        uint32_t BoundMask{ 0u };
        uint32_t BindingsMask{ 0u };
        vy::cook::MaterialSurfaceLayout Layout{ vy::cook::MaterialSurfaceLayout::Invalid };
        int32_t BasisNodeCount{ 0 };
        std::string FirstError;
    };

    const auto evalMaterial = [&](std::string_view tag, const asset::Material& mat) -> MaterialCheckResult
    {
        const vy::AssetId matId = vy::GenerateAssetId();
        const vy::AssetId meshId = vy::GenerateAssetId();

        asset::StaticMesh wrapperMesh{};
        wrapperMesh.SourceBlob = fbxBlob.Ref;
        wrapperMesh.SourceFormat = asset::MeshSourceFormat::Fbx;
        wrapperMesh.MaterialSlots.push_back(asset::StaticMeshSlot
                                            {
                                                .SlotName = "S0",
                                                .DefaultMaterial = vy::Ref<asset::Material>{ .Id = matId },
                                            });

        vy::Proposal p{};
        p.Proposer = proposer;
        p.Description = std::string{ tag };
        p.Ops.push_back(vy::OpCreateAsset
                        {
                            .Asset = matId,
                            .Type = std::string{ vy::k_AssetMaterialTypeName },
                            .LogicalPath = "mat/" + std::string{ tag },
                            .Name = std::string{ tag },
                            .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, mat, types),
                        });
        p.Ops.push_back(vy::OpCreateAsset
                        {
                            .Asset = meshId,
                            .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                            .LogicalPath = "mesh/" + std::string{ tag },
                            .Name = std::string{ tag },
                            .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetStaticMeshTypeName, meshId, wrapperMesh, types),
                        });
        EXPECT_TRUE(host.GetCommitter().Submit(p).Succeeded());

        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(matId);

        MaterialCheckResult out{};
        out.Succeeded = lowered.Succeeded();
        out.BasisNodeCount = CountGraphNodesOfKind(builder.Graph(), vy::cook::BasisEncodeKind::Name);

        if (!lowered.Succeeded())
        {
            if (!lowered.Diagnostics.empty())
            {
                out.FirstError = lowered.Diagnostics[0].Message;
            }

            return out;
        }

        const cc::AuthoredNode& packNode = builder.Graph().Nodes[lowered.Output.NodeIndex];
        const auto* packParams = packNode.Params.As<vy::cook::MaterialPackParams>();
        EXPECT_NE(packParams, nullptr);

        if (packParams != nullptr)
        {
            out.BoundMask = packParams->BoundTexturesMask;
            out.Layout = packParams->SurfaceLayout;
        }

        // Verify BoundTexturesMask == OR(CollectMaterialTextureBindings) via BuildMeshMaterialBindingTable.
        const vy::cook::LowerAssetResult meshLowered = builder.LowerAsset(meshId);
        EXPECT_TRUE(meshLowered.Succeeded());
        std::vector<vy::VerityDiagnostic> tableDiags;
        const vy::cook::MeshMaterialBindingTable table =
            vy::cook::BuildMeshMaterialBindingTable(builder, meshId, tableDiags);
        EXPECT_EQ(table.Slots.size(), 1u);

        if (!table.Slots.empty())
        {
            for (const vy::cook::LoweredMaterialTextureBinding& b : table.Slots[0].Textures)
            {
                out.BindingsMask |= static_cast<uint32_t>(b.Slot);
            }
        }

        EXPECT_EQ(out.BoundMask, out.BindingsMask) << "Mask mismatch on " << tag;
        return out;
    };

    // F2: ORD + R16 HeightMap -> ORD passes through (1 BasisEncode node), Height stays bound.
    {
        asset::Material m{};
        m.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = ordId };
        m.HeightMap = vy::Ref<asset::Texture2D>{ .Id = heightId };
        const MaterialCheckResult r = evalMaterial("ord_plus_height", m);
        ASSERT_TRUE(r.Succeeded) << r.FirstError;
        EXPECT_EQ(r.Layout, vy::cook::MaterialSurfaceLayout::SurfaceOrd);
        EXPECT_EQ(r.BasisNodeCount, 1);
        EXPECT_EQ(r.BoundMask,
                  static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface) |
                      static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Height));
    }

    // F2: Height-only material -> no surface bit, no packing node.
    {
        asset::Material m{};
        m.HeightMap = vy::Ref<asset::Texture2D>{ .Id = heightId };
        const MaterialCheckResult r = evalMaterial("height_only", m);
        ASSERT_TRUE(r.Succeeded) << r.FirstError;
        EXPECT_EQ(r.BasisNodeCount, 0);
        EXPECT_EQ(r.BoundMask, static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Height));
    }

    // F2: ORM + R16 HeightMap -> ORM passes through as SurfaceOrm, Height stays bound.
    {
        asset::Material m{};
        m.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = ormId };
        m.HeightMap = vy::Ref<asset::Texture2D>{ .Id = heightId };
        const MaterialCheckResult r = evalMaterial("orm_plus_height", m);
        ASSERT_TRUE(r.Succeeded) << r.FirstError;
        EXPECT_EQ(r.Layout, vy::cook::MaterialSurfaceLayout::SurfaceOrm);
        EXPECT_EQ(r.BasisNodeCount, 1);
        EXPECT_EQ(r.BoundMask,
                  static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface) |
                      static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Height));
    }

    // F4: Roughness in sRGB BaseColor.A -> packs surface, preserves BaseColor bit.
    {
        asset::Material m{};
        m.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = baseColorRoughAId };
        const MaterialCheckResult r = evalMaterial("roughness_in_basecolor_a", m);
        ASSERT_TRUE(r.Succeeded) << r.FirstError;
        EXPECT_EQ(r.BoundMask,
                  static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::BaseColor) |
                      static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface));
    }

    // F5: sRGB ORM refused on pass-through and sRGB Roughness in G refused on pack.
    {
        asset::Material m{};
        m.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = srgbOrmId };
        const MaterialCheckResult r = evalMaterial("srgb_orm_passthrough", m);
        EXPECT_FALSE(r.Succeeded);
        EXPECT_NE(r.FirstError.find("ColorSpace"), std::string::npos) << r.FirstError;
    }
    {
        asset::Material m{};
        m.RoughnessMap = vy::Ref<asset::Texture2D>{ .Id = srgbRoughGId };
        const MaterialCheckResult r = evalMaterial("srgb_rough_packed", m);
        EXPECT_FALSE(r.Succeeded);
        EXPECT_NE(r.FirstError.find("ColorSpace"), std::string::npos) << r.FirstError;
    }

    // F6: Shared ORM asset in AoMap + RoughnessMap + MetalnessMap passes through cleanly.
    {
        asset::Material m{};
        m.AoMap = vy::Ref<asset::Texture2D>{ .Id = ormId };
        m.RoughnessMap = vy::Ref<asset::Texture2D>{ .Id = ormId };
        m.MetalnessMap = vy::Ref<asset::Texture2D>{ .Id = ormId };
        const MaterialCheckResult r = evalMaterial("shared_orm_three_slots", m);
        ASSERT_TRUE(r.Succeeded) << r.FirstError;
        EXPECT_EQ(r.Layout, vy::cook::MaterialSurfaceLayout::SurfaceOrm);
        EXPECT_EQ(r.BasisNodeCount, 1);
        EXPECT_EQ(r.BoundMask, static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface));
    }

    // F7: Wrong-slot refusals (RoughnessMap, MetalnessMap, AoMap, NormalMap).
    {
        asset::Material m{};
        m.RoughnessMap = vy::Ref<asset::Texture2D>{ .Id = plainAlbedoId };
        EXPECT_FALSE(evalMaterial("bad_roughness_slot", m).Succeeded);
    }
    {
        asset::Material m{};
        m.MetalnessMap = vy::Ref<asset::Texture2D>{ .Id = plainAlbedoId };
        EXPECT_FALSE(evalMaterial("bad_metalness_slot", m).Succeeded);
    }
    {
        asset::Material m{};
        m.AoMap = vy::Ref<asset::Texture2D>{ .Id = plainAlbedoId };
        EXPECT_FALSE(evalMaterial("bad_ao_slot", m).Succeeded);
    }
    {
        asset::Material m{};
        m.NormalMap = vy::Ref<asset::Texture2D>{ .Id = plainAlbedoId };
        EXPECT_FALSE(evalMaterial("bad_normal_slot", m).Succeeded);
    }

    host.Close();
}

TEST(AssetCookPipelineTest, CookTexture2DRuleNormalLaneWiringAndOpenGlVsDirectX)
{
    TempDirGuard temp{ "normal_rule_lanes" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    // Normal (X=200, Y_dx=60, Y_gl=195): put Normal.X in R and Normal.Y in A for the swizzled test.
    const vy::BlobWriteResult raNormalBlob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 200u, 10u, 20u, 60u));
    const vy::BlobWriteResult dxNormalBlob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 200u, 60u, 255u, 255u));
    const vy::BlobWriteResult glNormalBlob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 200u, 195u, 255u, 255u));
    ASSERT_TRUE(raNormalBlob.Succeeded() && dxNormalBlob.Succeeded() && glNormalBlob.Succeeded());

    asset::Texture2D raTex{};
    raTex.SourceBlob = raNormalBlob.Ref;
    raTex.SourceFormat = asset::TextureSourceFormat::Png;
    raTex.ColorSpace = asset::TextureColorSpace::Linear;
    raTex.NormalY = asset::NormalYConvention::DirectXNegativeY;
    raTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::NormalX },
        .G = {},
        .B = {},
        .A = std::string{ asset::channel::NormalY },
    };

    asset::Texture2D dxTex = raTex;
    dxTex.SourceBlob = dxNormalBlob.Ref;
    dxTex.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::NormalX },
        .G = std::string{ asset::channel::NormalY },
        .B = std::string{ asset::channel::NormalZ },
        .A = {},
    };

    asset::Texture2D glTex = dxTex;
    glTex.SourceBlob = glNormalBlob.Ref;
    glTex.NormalY = asset::NormalYConvention::OpenGlPositiveY;

    const vy::AssetId raId = vy::GenerateAssetId();
    const vy::AssetId dxId = vy::GenerateAssetId();
    const vy::AssetId glId = vy::GenerateAssetId();

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "normal_rule" };
    vy::Proposal prop{};
    prop.Proposer = proposer;
    prop.Description = "normal rule tests";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = raId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/ra_normal",
                           .Name = "RaNormal",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, raId, raTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = dxId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/dx_normal",
                           .Name = "DxNormal",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, dxId, dxTex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = glId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/gl_normal",
                           .Name = "GlNormal",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, glId, glTex, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    tools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(toolTable, **scratch);

    const auto cookTex = [&](const vy::AssetId& id) -> std::vector<std::byte>
    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(id);
        EXPECT_TRUE(lowered.Succeeded());
        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        EXPECT_TRUE(ingested.Succeeded());

        cc::Root root{ executor };
        root.Retarget(ingested.Ingest.NodeRecipes[lowered.Output.NodeIndex], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);

        const auto taken = root.Take();
        EXPECT_TRUE(taken.has_value());
        const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
        return std::vector<std::byte>{ b.begin(), b.end() };
    };

    const std::vector<std::byte> raKtx2 = cookTex(raId);
    const std::vector<std::byte> dxKtx2 = cookTex(dxId);
    const std::vector<std::byte> glKtx2 = cookTex(glId);
    DrainExecutor(executor, scheduler);

    ASSERT_FALSE(raKtx2.empty());
    ASSERT_FALSE(dxKtx2.empty());
    ASSERT_FALSE(glKtx2.empty());

    // Swizzled {R: Normal.X, A: Normal.Y}, DirectX {R: X, G: Y}, and OpenGL {R: X, G: 255-Y}
    // must all cook to the exact same KTX2 bytes.
    EXPECT_EQ(raKtx2, dxKtx2);
    EXPECT_EQ(glKtx2, dxKtx2);

    const auto decoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(raKtx2, vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[0]), 200, 3);
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[3]), 60, 3);

    host.Close();
}

TEST(AssetCookPipelineTest, DuplicateSurfaceChannelNamesBothTextures)
{
    TempDirGuard temp{ "duplicate_channel" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const vy::BlobWriteResult blob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 100u, 128u, 128u, 255u));
    ASSERT_TRUE(blob.Succeeded());

    const asset::Texture2D texA = MakeLinearTextureAsset(
        blob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels{ .R = std::string{ asset::channel::Roughness } });
    const asset::Texture2D texB = MakeLinearTextureAsset(
        blob.Ref,
        asset::TextureSourceFormat::Png,
        asset::TextureChannels
        {
            .R = std::string{ asset::channel::Ao },
            .G = std::string{ asset::channel::Roughness },
        });

    const vy::AssetId texAId = vy::GenerateAssetId();
    const vy::AssetId texBId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();

    asset::Material mat{};
    mat.RoughnessMap = vy::Ref<asset::Texture2D>{ .Id = texAId, .PathHint = "tex/a" };
    mat.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = texBId, .PathHint = "tex/b" };

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };
    vy::Proposal prop{};
    prop.Proposer = testProposer;
    prop.Description = "duplicate channel";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texAId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/a",
                           .Name = "TexA",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texAId, texA, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texBId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/b",
                           .Name = "TexB",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texBId, texB, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/dup",
                           .Name = "DupMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, mat, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    tools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(matId);
        ASSERT_FALSE(lowered.Succeeded());
        ASSERT_EQ(lowered.Diagnostics.size(), 1u);
        const std::string& msg = lowered.Diagnostics[0].Message;
        EXPECT_NE(msg.find(matId.ToUuidString()), std::string::npos) << msg;
        EXPECT_NE(msg.find(texAId.ToUuidString()), std::string::npos) << msg;
        EXPECT_NE(msg.find(texBId.ToUuidString()), std::string::npos) << msg;
        EXPECT_NE(msg.find("Roughness"), std::string::npos) << msg;
    }

    host.Close();
}

TEST(AssetCookPipelineTest, Ktx2SourceRefusesRepacking)
{
    TempDirGuard temp{ "ktx2_repack" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const vy::BlobWriteResult blob = host.Blobs().Write(MakeSolidPngBytes(16, 16, 100u, 128u, 128u, 255u));
    ASSERT_TRUE(blob.Succeeded());

    const asset::Texture2D ktx2Tex = MakeLinearTextureAsset(
        blob.Ref,
        asset::TextureSourceFormat::Ktx2Uastc,
        asset::TextureChannels
        {
            .R = std::string{ asset::channel::Ao },
            .G = std::string{ asset::channel::Roughness },
        });

    const vy::AssetId texId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();

    asset::Material mat{};
    mat.SurfaceMap = vy::Ref<asset::Texture2D>{ .Id = texId, .PathHint = "tex/partial_ktx2" };

    const vy::ProposerId testProposer{ .Kind = vy::ProposerKind::User, .Name = "test" };
    vy::Proposal prop{};
    prop.Proposer = testProposer;
    prop.Description = "ktx2 repack";
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/partial_ktx2",
                           .Name = "PartialKtx2",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texId, ktx2Tex, types),
                       });
    prop.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/ktx2_repack",
                           .Name = "Ktx2RepackMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, mat, types),
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    vy::cook::CoreAssetCookTools tools{};
    const auto basisKey = toolTable.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(basisKey.has_value());
    tools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    {
        const vy::SnapshotHandle guard = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx
        {
            .Snap = guard.Get(),
            .Types = &types,
            .Blobs = &host.Blobs(),
            .Sources = &sources,
            .Tools = &toolTable,
            .Rules = &rules,
            .Overlay = nullptr,
        };
        vy::cook::SnapshotCookBuilder builder{ ctx };

        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(matId);
        ASSERT_FALSE(lowered.Succeeded());
        ASSERT_EQ(lowered.Diagnostics.size(), 1u);
        EXPECT_NE(lowered.Diagnostics[0].Message.find("repacking needs a PNG or JPEG source"), std::string::npos)
            << lowered.Diagnostics[0].Message;
    }

    host.Close();
}

TEST(AssetCookPipelineTest, MaterialClassCoversSixCombinationsTwoSidedAndRejectsInvalid)
{
    struct MaterialClassCase
    {
        asset::MaterialShadingModel ShadingModel;
        asset::MaterialAlphaMode AlphaMode;
        bool DoubleSided;
        vy::cook::MaterialClass Expected;
    };

    const std::array<MaterialClassCase, 12> cases
    {
        MaterialClassCase
        {
            asset::MaterialShadingModel::Standard,
            asset::MaterialAlphaMode::Opaque,
            false,
            vy::cook::MaterialClass::StandardOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Standard,
            asset::MaterialAlphaMode::Opaque,
            true,
            vy::cook::MaterialClass::StandardOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Standard,
            asset::MaterialAlphaMode::Mask,
            false,
            vy::cook::MaterialClass::StandardMask,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Standard,
            asset::MaterialAlphaMode::Mask,
            true,
            vy::cook::MaterialClass::StandardMask,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Foliage,
            asset::MaterialAlphaMode::Opaque,
            false,
            vy::cook::MaterialClass::FoliageOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Foliage,
            asset::MaterialAlphaMode::Opaque,
            true,
            vy::cook::MaterialClass::FoliageOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Foliage,
            asset::MaterialAlphaMode::Mask,
            false,
            vy::cook::MaterialClass::FoliageMask,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Foliage,
            asset::MaterialAlphaMode::Mask,
            true,
            vy::cook::MaterialClass::FoliageMask,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Unlit,
            asset::MaterialAlphaMode::Opaque,
            false,
            vy::cook::MaterialClass::UnlitOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Unlit,
            asset::MaterialAlphaMode::Opaque,
            true,
            vy::cook::MaterialClass::UnlitOpaque,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Unlit,
            asset::MaterialAlphaMode::Mask,
            false,
            vy::cook::MaterialClass::UnlitMask,
        },
        MaterialClassCase
        {
            asset::MaterialShadingModel::Unlit,
            asset::MaterialAlphaMode::Mask,
            true,
            vy::cook::MaterialClass::UnlitMask,
        },
    };

    for (const MaterialClassCase& tc : cases)
    {
        EXPECT_EQ(vy::cook::ClassifyMaterial(tc.ShadingModel, tc.AlphaMode), tc.Expected);

        vy::cook::CookedMaterialData lowRough{};
        lowRough.ShadingModel = tc.ShadingModel;
        lowRough.AlphaMode = tc.AlphaMode;
        lowRough.Class = tc.Expected;
        lowRough.DoubleSided = tc.DoubleSided;
        lowRough.RoughnessFactor = 0.15f;

        const std::vector<std::byte> lowBytes = vy::cook::WriteCookedMaterial(lowRough);
        ASSERT_FALSE(lowBytes.empty());
        const auto lowRead = vy::cook::ReadCookedMaterial(lowBytes);
        ASSERT_TRUE(lowRead.has_value());
        EXPECT_EQ(lowRead->Class, tc.Expected);
        EXPECT_EQ(lowRead->ShadingModel, tc.ShadingModel);
        EXPECT_EQ(lowRead->AlphaMode, tc.AlphaMode);
        EXPECT_EQ(lowRead->DoubleSided, tc.DoubleSided);

        vy::cook::CookedMaterialData highRough = lowRough;
        highRough.RoughnessFactor = 0.85f;
        const std::vector<std::byte> highBytes = vy::cook::WriteCookedMaterial(highRough);
        ASSERT_FALSE(highBytes.empty());
        const auto highRead = vy::cook::ReadCookedMaterial(highBytes);
        ASSERT_TRUE(highRead.has_value());
        EXPECT_EQ(highRead->Class, lowRead->Class);
        EXPECT_NEAR(highRead->RoughnessFactor, 0.85f, 1.0e-5f);
    }

    EXPECT_EQ(vy::cook::ClassifyMaterial(asset::MaterialShadingModel::Invalid,
                                         asset::MaterialAlphaMode::Opaque),
              vy::cook::MaterialClass::Invalid);
    EXPECT_EQ(vy::cook::ClassifyMaterial(asset::MaterialShadingModel::Standard,
                                         asset::MaterialAlphaMode::Invalid),
              vy::cook::MaterialClass::Invalid);

    vy::cook::CookedMaterialData invalidShading{};
    invalidShading.ShadingModel = asset::MaterialShadingModel::Invalid;
    invalidShading.AlphaMode = asset::MaterialAlphaMode::Opaque;
    invalidShading.Class = vy::cook::MaterialClass::StandardOpaque;
    EXPECT_TRUE(vy::cook::WriteCookedMaterial(invalidShading).empty());

    vy::cook::CookedMaterialData invalidAlpha{};
    invalidAlpha.ShadingModel = asset::MaterialShadingModel::Standard;
    invalidAlpha.AlphaMode = asset::MaterialAlphaMode::Invalid;
    invalidAlpha.Class = vy::cook::MaterialClass::StandardOpaque;
    EXPECT_TRUE(vy::cook::WriteCookedMaterial(invalidAlpha).empty());

    vy::cook::CookedMaterialData mismatchedClass{};
    mismatchedClass.ShadingModel = asset::MaterialShadingModel::Standard;
    mismatchedClass.AlphaMode = asset::MaterialAlphaMode::Opaque;
    mismatchedClass.Class = vy::cook::MaterialClass::UnlitMask;
    EXPECT_TRUE(vy::cook::WriteCookedMaterial(mismatchedClass).empty());
    EXPECT_FALSE(vy::cook::ToString(vy::cook::MaterialClass::StandardOpaque).empty());

    vy::cook::CookedMaterialData validMat{};
    validMat.ShadingModel = asset::MaterialShadingModel::Foliage;
    validMat.AlphaMode = asset::MaterialAlphaMode::Mask;
    validMat.Class = vy::cook::MaterialClass::FoliageMask;
    std::vector<std::byte> tampered = vy::cook::WriteCookedMaterial(validMat);
    ASSERT_EQ(tampered.size(), 88u);
    tampered[11] = static_cast<std::byte>((static_cast<uint8_t>(tampered[11]) & 0x01u) |
                                          (static_cast<uint8_t>(vy::cook::MaterialClass::StandardOpaque) << 1u));
    const auto tamperedRead = vy::cook::ReadCookedMaterial(tampered);
    ASSERT_FALSE(tamperedRead.has_value());
    EXPECT_EQ(tamperedRead.error(), vy::cook::CookedMaterialError::InvalidValues);

    vy::cook::MaterialPackParams packParams{};
    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();
    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kinds, recipes };

    const std::string badShadingJson = R"({"ShadingModel":"Invalid","AlphaMode":"Opaque"})";
    const std::string badAlphaJson = R"({"ShadingModel":"Standard","AlphaMode":"Invalid"})";

    for (const std::string& json : { badShadingJson, badAlphaJson })
    {
        cc::AuthoredGraph graph;
        const uint32_t assetIdx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::MakeAssetNode("asset.Material", json));
        const uint32_t matIdx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::MaterialPackKind::Name },
                                  .Params = cc::ParamsBox::Make(packParams),
                              });
        graph.Edges.push_back(cc::AuthoredEdge
                              {
                                  .FromNode = assetIdx,
                                  .FromOutput = "Content",
                                  .ToNode = matIdx,
                                  .ToSlot = "Asset",
                              });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value());
        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[matIdx], cc::Transience::Transient);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Failed);
    }

    DrainExecutor(executor, scheduler);
}

namespace
{
std::vector<std::byte> ReadBinaryFile(const std::filesystem::path& path)
{
    std::ifstream file{ path, std::ios::binary | std::ios::ate };

    if (!file.is_open())
    {
        return {};
    }

    const std::streamsize size = file.tellg();

    if (size <= 0)
    {
        return {};
    }

    file.seekg(0, std::ios::beg);
    std::vector<std::byte> out(static_cast<size_t>(size));

    if (!file.read(reinterpret_cast<char*>(out.data()), size))
    {
        return {};
    }

    return out;
}

std::vector<std::byte> MakeSolidPngBytes(int32_t width,
                                         int32_t height,
                                         uint8_t r,
                                         uint8_t g,
                                         uint8_t b,
                                         uint8_t a)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(width * height * 4));

    for (size_t i = 0u; i < rgba.size(); i += 4u)
    {
        rgba[i] = r;
        rgba[i + 1u] = g;
        rgba[i + 2u] = b;
        rgba[i + 3u] = a;
    }

    std::vector<std::byte> out;
    const auto writeCallback = [](void* ctx, void* data, int size)
    {
        auto* buffer = static_cast<std::vector<std::byte>*>(ctx);
        const auto* raw = static_cast<const std::byte*>(data);
        buffer->insert(buffer->end(), raw, raw + size);
    };
    const int ok = stbi_write_png_to_func(writeCallback, &out, width, height, 4, rgba.data(), width * 4);
    return (ok != 0) ? out : std::vector<std::byte>{};
}

cc::ToolDescription MakeToolDesc(const std::filesystem::path& exe_path)
{
    return cc::ToolDescription
    {
        .Folder = exe_path.parent_path(),
        .Program = exe_path.filename().string(),
    };
}

void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 60 };

    while (std::chrono::steady_clock::now() < deadline)
    {
        scheduler.Tick();
        const cc::TargetState state = root.View().State;

        if (state == cc::TargetState::Succeeded || state == cc::TargetState::Failed)
        {
            return;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{ 2 });
    }
}

void DrainExecutor(cc::Executor& executor, foundation::Scheduler& scheduler)
{
    executor.Shutdown();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 30 };

    while (!executor.Idle() && std::chrono::steady_clock::now() < deadline)
    {
        scheduler.Tick();
        std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
    }
}

void VerifyCookedMeshGeometryInvariants(const vy::cook::CookedMesh& cooked,
                                        int32_t max_meshlet_verts,
                                        int32_t max_meshlet_tris)
{
    EXPECT_EQ(vy::cook::ValidateCookedMesh(cooked), vy::cook::CookedMeshError::Success);
    ASSERT_FALSE(cooked.Parts.empty());
    ASSERT_FALSE(cooked.Vertices.empty());
    ASSERT_FALSE(cooked.Indices.empty());
    ASSERT_FALSE(cooked.Meshlets.empty());

    const math::Vector center = math::ToVector(cooked.Bounds.SphereCenter);

    for (const vy::cook::CanonicalVertex& v : cooked.Vertices)
    {
        EXPECT_GE(v.Position.x, cooked.Bounds.Min.x - 1.0e-5f);
        EXPECT_LE(v.Position.x, cooked.Bounds.Max.x + 1.0e-5f);
        EXPECT_GE(v.Position.y, cooked.Bounds.Min.y - 1.0e-5f);
        EXPECT_LE(v.Position.y, cooked.Bounds.Max.y + 1.0e-5f);
        EXPECT_GE(v.Position.z, cooked.Bounds.Min.z - 1.0e-5f);
        EXPECT_LE(v.Position.z, cooked.Bounds.Max.z + 1.0e-5f);

        const math::Vector delta = math::ToVector(v.Position) - center;
        EXPECT_LE(delta.Length<3>(), cooked.Bounds.SphereRadius + 1.0e-4f);

        const math::Vector n = math::ToVector(v.Normal);
        const math::Vector t = math::ToVector(math::Float3{ v.Tangent.x, v.Tangent.y, v.Tangent.z });
        EXPECT_NEAR(n.Length<3>(), 1.0f, 1.0e-3f);
        EXPECT_NEAR(t.Length<3>(), 1.0f, 1.0e-3f);
        EXPECT_NEAR(n.Dot<3>(t), 0.0f, 1.0e-3f);
        EXPECT_NEAR(std::fabs(v.Tangent.w), 1.0f, 1.0e-4f);
    }

    for (const vy::cook::CookedMeshPart& part : cooked.Parts)
    {
        ASSERT_FALSE(part.Lods.empty());

        for (size_t lodIdx = 0u; lodIdx < part.Lods.size(); ++lodIdx)
        {
            const vy::cook::CookedLod& lod = part.Lods[lodIdx];
            EXPECT_GT(lod.MeshletCount, 0);

            if (lodIdx > 0u)
            {
                EXPECT_LE(lod.IndexCount, part.Lods[lodIdx - 1u].IndexCount);
                EXPECT_GE(lod.SimplificationError, part.Lods[lodIdx - 1u].SimplificationError);
            }

            int32_t meshletTrisTotal = 0;

            for (int32_t m = 0; m < lod.MeshletCount; ++m)
            {
                const vy::cook::CookedMeshlet& ml =
                    cooked.Meshlets[static_cast<size_t>(lod.MeshletOffset) + static_cast<size_t>(m)];
                EXPECT_LE(static_cast<int32_t>(ml.VertexCount), max_meshlet_verts);
                EXPECT_LE(static_cast<int32_t>(ml.TriangleCount), max_meshlet_tris);
                meshletTrisTotal += static_cast<int32_t>(ml.TriangleCount);
            }

            EXPECT_EQ(meshletTrisTotal, lod.IndexCount / 3);
        }
    }
}

int32_t CountOpenEdgesByPosition(const vy::cook::CookedMesh& cooked, size_t lod_index)
{
    using PosKey = std::array<uint32_t, 3>;
    const auto makePosKey = [](const math::Float3& p) noexcept -> PosKey
    {
        const auto normBits = [](float v) noexcept -> uint32_t
        {
            return std::bit_cast<uint32_t>((v == 0.0f) ? 0.0f : v);
        };
        return PosKey{ normBits(p.x), normBits(p.y), normBits(p.z) };
    };

    std::map<std::pair<PosKey, PosKey>, int32_t> edgeCounts;

    for (const vy::cook::CookedMeshPart& part : cooked.Parts)
    {
        if (lod_index >= part.Lods.size())
        {
            continue;
        }

        const vy::cook::CookedLod& lod = part.Lods[lod_index];

        for (int32_t i = 0; (i + 2) < lod.IndexCount; i += 3)
        {
            const size_t base = static_cast<size_t>(lod.IndexOffset) + static_cast<size_t>(i);
            const std::array<PosKey, 3> pts
            {
                makePosKey(cooked.Vertices[cooked.Indices[base]].Position),
                makePosKey(cooked.Vertices[cooked.Indices[base + 1u]].Position),
                makePosKey(cooked.Vertices[cooked.Indices[base + 2u]].Position),
            };

            for (size_t e = 0u; e < 3u; ++e)
            {
                PosKey a = pts[e];
                PosKey b = pts[(e + 1u) % 3u];

                if (b < a)
                {
                    std::swap(a, b);
                }

                ++edgeCounts[std::make_pair(a, b)];
            }
        }
    }

    int32_t openCount = 0;

    for (const auto& [edge, count] : edgeCounts)
    {
        (void)edge;

        if (count == 1)
        {
            ++openCount;
        }
    }

    return openCount;
}

int32_t CountLodTriangles(const vy::cook::CookedMesh& cooked, size_t lod_index) noexcept
{
    int32_t total = 0;

    for (const vy::cook::CookedMeshPart& part : cooked.Parts)
    {
        if (lod_index < part.Lods.size())
        {
            total += (part.Lods[lod_index].IndexCount / 3);
        }
    }

    return total;
}
} // namespace
