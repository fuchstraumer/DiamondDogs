#include "AssetKind.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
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
#include "verity/cook/CanonicalMesh.hpp"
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
