#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "ToolKind.hpp"
#include "ToolTable.hpp"
#include "async/Scheduler.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "process/ChildProcess.hpp"
#include "verity/cook/AssetCookRules.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/Ktx2Transcoder.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <limits>
#include <map>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
struct TempDirGuard
{
    std::filesystem::path Path;

    explicit TempDirGuard(std::string_view tag)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        Path = std::filesystem::temp_directory_path() /
               ("dd_mesh_harden_" + std::string{ tag } + "_" + std::to_string(stamp));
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

struct CookHarness
{
    TempDirGuard Temp;
    cc::KindRegistry Kinds;
    cc::SourceTable Sources;
    cc::ToolTable Tools;
    cc::RecipeTable Recipes;
    foundation::Scheduler Scheduler;
    foundation::WorkerThreads Workers;
    std::unique_ptr<cc::ScratchFolder> Scratch;
    std::unique_ptr<cc::Executor> Exec;
    foundation::content::BlobKey ImporterKey{};

    explicit CookHarness(std::string_view tag);
    ~CookHarness();
    CookHarness(const CookHarness&) = delete;
    CookHarness& operator=(const CookHarness&) = delete;
};

struct FbxExtractOutput
{
    cc::TargetState State{ cc::TargetState::Invalid };
    std::vector<cc::Diagnostic> Diagnostics;
    std::optional<vy::cook::CanonicalMesh> Mesh;
};

struct BinaryFbxNodeWriter
{
    std::vector<std::byte>* Out{ nullptr };
    size_t HeaderOffset{ 0u };
    uint32_t PropCount{ 0u };
    size_t PropStartOffset{ 0u };
    size_t PropEndOffset{ 0u };
    bool HasChildren{ false };

    BinaryFbxNodeWriter(std::vector<std::byte>& out_buf, std::string_view name);
    void AddInt64(int64_t value);
    void AddDouble(double value);
    void AddString(std::string_view value);
    void AddDoubleArray(std::span<const double> values);
    void AddInt32Array(std::span<const int32_t> values);
    void BeginChildren();
    void Finish() const;
};

void WriteU32LE(std::vector<std::byte>& out, size_t offset, uint32_t value) noexcept;
void AppendRawBytes(std::vector<std::byte>& out, const void* ptr, size_t count);
void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler);

[[nodiscard]] FbxExtractOutput RunFbxExtract(CookHarness& harness,
                                             const std::filesystem::path& fbx_path,
                                             const vy::cook::FbxMeshExtractParams& params);

[[nodiscard]] std::optional<vy::cook::CanonicalMesh> RunMeshOptimize(
    CookHarness& harness,
    const std::filesystem::path& ddmc_path,
    const vy::cook::MeshOptimizeParams& params);

[[nodiscard]] std::optional<vy::cook::CookedMesh> RunMeshBuildLods(
    CookHarness& harness,
    const std::filesystem::path& ddmc_path,
    const vy::cook::MeshBuildLodsParams& params);

void WriteBinaryFile(const std::filesystem::path& path, std::span<const std::byte> bytes);
void WriteTextFile(const std::filesystem::path& path, std::string_view text);

void AppendFlatQuad(vy::cook::CanonicalMesh& mesh,
                    const math::Float3& p0,
                    const math::Float3& p1,
                    const math::Float3& p2,
                    const math::Float3& p3);
void AppendFlatTriangle(vy::cook::CanonicalMesh& mesh,
                        const math::Float3& p0,
                        const math::Float3& p1,
                        const math::Float3& p2);
[[nodiscard]] vy::cook::CanonicalMesh MakeFlatChamferedBoxWithDebris(int32_t& out_box_tris);
[[nodiscard]] vy::cook::CanonicalMesh MakeMultiMaterialPlateWithInsetAndLooseSquares(
    int32_t& out_plate_tris,
    int32_t& out_inset_tris);
[[nodiscard]] vy::cook::CanonicalMesh MakeCurvedGridMesh(int32_t cells, float scale);
[[nodiscard]] vy::cook::CanonicalMesh MakeTwoPartMeshWithTinyPart();
[[nodiscard]] int32_t CountOpenEdgesByPosition(const vy::cook::CookedMesh& cooked, size_t lod_index);
[[nodiscard]] std::string MakeSlantedQuadTangentFbx(float bitangent_sign);
void AppendGridModelNode(std::vector<std::byte>& out, int32_t inst);
void WriteBinaryGridFbx(const std::filesystem::path& path,
                        int32_t grid_cells,
                        int32_t instance_count);
[[nodiscard]] std::vector<std::byte> MakeRawR16Ktx2Header(uint32_t width,
                                                          uint32_t height,
                                                          uint32_t level_count,
                                                          uint32_t supercompression,
                                                          uint64_t byte_length,
                                                          uint64_t uncompressed_length);
} // namespace

TEST(MeshCookHardeningTest, A1_PositionRemappedDebrisFilterKeepsFlatChamferedBoxAndPrunesLooseTriangle)
{
    CookHarness harness{ "a1_debris" };
    int32_t boxTris = 0;
    const vy::cook::CanonicalMesh input = MakeFlatChamferedBoxWithDebris(boxTris);
    ASSERT_EQ(vy::cook::ValidateCanonicalMesh(input), vy::cook::CanonicalMeshError::Success);
    ASSERT_EQ(static_cast<int32_t>(input.Indices.size() / 3u), boxTris + 1);

    const std::filesystem::path ddmcPath = harness.Temp.Path / "chamfer_box.ddmc";
    WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(input));

    vy::cook::MeshOptimizeParams params{};
    params.DebrisRelativeSize = 0.001f;
    const std::optional<vy::cook::CanonicalMesh> optimized = RunMeshOptimize(harness, ddmcPath, params);
    ASSERT_TRUE(optimized.has_value());
    EXPECT_EQ(static_cast<int32_t>(optimized->Indices.size() / 3u), boxTris);
    EXPECT_LE(optimized->Bounds.Max.x, 5.01f);
}

TEST(MeshCookHardeningTest, A1b_WholeMeshDebrisFilterKeepsInsetMaterialPatchesAndPrunesLoosePatches)
{
    CookHarness harness{ "a1b_debris_multimat" };
    int32_t plateTris = 0;
    int32_t insetTris = 0;
    const vy::cook::CanonicalMesh input =
        MakeMultiMaterialPlateWithInsetAndLooseSquares(plateTris, insetTris);
    ASSERT_EQ(vy::cook::ValidateCanonicalMesh(input), vy::cook::CanonicalMeshError::Success);
    ASSERT_EQ(input.Parts.size(), 2u);
    ASSERT_EQ(input.Parts[0].IndexCount / 3, plateTris + 40);
    ASSERT_EQ(input.Parts[1].IndexCount / 3, insetTris);

    const std::filesystem::path ddmcPath = harness.Temp.Path / "multimat_plate.ddmc";
    WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(input));

    vy::cook::MeshOptimizeParams params{};
    params.DebrisRelativeSize = 0.001f;
    const std::optional<vy::cook::CanonicalMesh> optimized = RunMeshOptimize(harness, ddmcPath, params);
    ASSERT_TRUE(optimized.has_value());
    ASSERT_EQ(optimized->Parts.size(), 2u);
    EXPECT_EQ(optimized->Parts[0].IndexCount / 3, plateTris);
    EXPECT_EQ(optimized->Parts[1].IndexCount / 3, insetTris);
    EXPECT_EQ(static_cast<int32_t>(optimized->Indices.size() / 3u), plateTris + insetTris);
    EXPECT_LE(optimized->Bounds.Max.x, 5.01f);
}

TEST(MeshCookHardeningTest, F8_DebrisAreaRuleKeepsCactusSpinesAndSoloBoltAndPrunesRockSpecks)
{
    CookHarness harness{ "f8_debris_area" };
    vy::cook::MeshOptimizeParams params{};
    params.DebrisRelativeSize = 0.001f;

    // 1. 5,000 loose spines on a cactus (same part, >0.1% of part area): all survive.
    {
        vy::cook::CanonicalMesh cactus{};
        // 1 m x 2 m x 1 m cactus body (surface area = 10 m^2, whole diag ~ 2.45 m, threshold ~ 2.45 mm).
        AppendFlatQuad(cactus, { -0.5f, 0.0f, 0.5f }, { 0.5f, 0.0f, 0.5f }, { 0.5f, 2.0f, 0.5f }, { -0.5f, 2.0f, 0.5f });
        AppendFlatQuad(cactus, { 0.5f, 0.0f, -0.5f }, { -0.5f, 0.0f, -0.5f }, { -0.5f, 2.0f, -0.5f }, { 0.5f, 2.0f, -0.5f });
        AppendFlatQuad(cactus, { -0.5f, 0.0f, -0.5f }, { -0.5f, 0.0f, 0.5f }, { -0.5f, 2.0f, 0.5f }, { -0.5f, 2.0f, -0.5f });
        AppendFlatQuad(cactus, { 0.5f, 0.0f, 0.5f }, { 0.5f, 0.0f, -0.5f }, { 0.5f, 2.0f, -0.5f }, { 0.5f, 2.0f, 0.5f });
        AppendFlatQuad(cactus, { -0.5f, 2.0f, 0.5f }, { 0.5f, 2.0f, 0.5f }, { 0.5f, 2.0f, -0.5f }, { -0.5f, 2.0f, -0.5f });
        AppendFlatQuad(cactus, { -0.5f, 0.0f, -0.5f }, { 0.5f, 0.0f, -0.5f }, { 0.5f, 0.0f, 0.5f }, { -0.5f, 0.0f, 0.5f });
        const int32_t bodyTris = static_cast<int32_t>(cactus.Indices.size() / 3u);

        // 5,000 loose 2 mm x 2 mm spine triangles (diag ~ 2 mm < 2.45 mm, area = 2e-6 m^2 each -> 0.01 m^2 = 0.1%+; use 2.2 mm -> 0.12%).
        constexpr int32_t k_SpineCount = 5000;
        constexpr float k_SpineLen = 0.0022f;

        for (int32_t i = 0; i < k_SpineCount; ++i)
        {
            const int32_t col = i % 100;
            const int32_t row = i / 100;
            const float x = -0.45f + (static_cast<float>(col) * 0.009f);
            const float y = 0.1f + (static_cast<float>(row) * 0.036f);
            const float z = 0.51f;
            AppendFlatTriangle(cactus,
                               { x, y, z },
                               { x + k_SpineLen, y, z },
                               { x, y + k_SpineLen, z });
        }

        cactus.Bounds = vy::cook::ComputeCanonicalBounds(cactus.Vertices);
        cactus.Parts.push_back(vy::cook::CanonicalMeshPart
                               {
                                   .NodeName = "Cactus",
                                   .MaterialSlotName = "CactusMat",
                                   .MaterialSlotIndex = 0,
                                   .VertexOffset = 0,
                                   .VertexCount = static_cast<int32_t>(cactus.Vertices.size()),
                                   .IndexOffset = 0,
                                   .IndexCount = static_cast<int32_t>(cactus.Indices.size()),
                                   .Bounds = cactus.Bounds,
                               });
        const std::filesystem::path ddmcPath = harness.Temp.Path / "cactus.ddmc";
        WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(cactus));

        const std::optional<vy::cook::CanonicalMesh> opt = RunMeshOptimize(harness, ddmcPath, params);
        ASSERT_TRUE(opt.has_value());
        EXPECT_EQ(static_cast<int32_t>(opt->Indices.size() / 3u), bodyTris + k_SpineCount);
    }

    // 2. Twenty stray 1 mm specks on a 2 m rock (same part, <0.1% of part area): all pruned.
    {
        vy::cook::CanonicalMesh rock{};
        AppendFlatQuad(rock, { -1.0f, -1.0f, 1.0f }, { 1.0f, -1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, { -1.0f, 1.0f, 1.0f });
        AppendFlatQuad(rock, { 1.0f, -1.0f, -1.0f }, { -1.0f, -1.0f, -1.0f }, { -1.0f, 1.0f, -1.0f }, { 1.0f, 1.0f, -1.0f });
        AppendFlatQuad(rock, { -1.0f, -1.0f, -1.0f }, { -1.0f, -1.0f, 1.0f }, { -1.0f, 1.0f, 1.0f }, { -1.0f, 1.0f, -1.0f });
        AppendFlatQuad(rock, { 1.0f, -1.0f, 1.0f }, { 1.0f, -1.0f, -1.0f }, { 1.0f, 1.0f, -1.0f }, { 1.0f, 1.0f, 1.0f });
        AppendFlatQuad(rock, { -1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, -1.0f }, { -1.0f, 1.0f, -1.0f });
        AppendFlatQuad(rock, { -1.0f, -1.0f, -1.0f }, { 1.0f, -1.0f, -1.0f }, { 1.0f, -1.0f, 1.0f }, { -1.0f, -1.0f, 1.0f });
        const int32_t rockTris = static_cast<int32_t>(rock.Indices.size() / 3u);

        for (int32_t i = 0; i < 20; ++i)
        {
            const float x = 1.5f + (static_cast<float>(i) * 0.01f);
            AppendFlatQuad(rock,
                           { x, 0.0f, 0.001f },
                           { x + 0.001f, 0.0f, 0.001f },
                           { x + 0.001f, 0.0f, 0.0f },
                           { x, 0.0f, 0.0f });
        }

        rock.Bounds = vy::cook::ComputeCanonicalBounds(rock.Vertices);
        rock.Parts.push_back(vy::cook::CanonicalMeshPart
                             {
                                 .NodeName = "Rock",
                                 .MaterialSlotName = "RockMat",
                                 .MaterialSlotIndex = 0,
                                 .VertexOffset = 0,
                                 .VertexCount = static_cast<int32_t>(rock.Vertices.size()),
                                 .IndexOffset = 0,
                                 .IndexCount = static_cast<int32_t>(rock.Indices.size()),
                                 .Bounds = rock.Bounds,
                             });
        const std::filesystem::path ddmcPath = harness.Temp.Path / "rock.ddmc";
        WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(rock));

        const std::optional<vy::cook::CanonicalMesh> opt = RunMeshOptimize(harness, ddmcPath, params);
        ASSERT_TRUE(opt.has_value());
        EXPECT_EQ(static_cast<int32_t>(opt->Indices.size() / 3u), rockTris);
    }

    // 3. 5 mm bolt as its own part on a 10 m plate: bolt survives.
    {
        vy::cook::CanonicalMesh mesh{};
        AppendFlatQuad(mesh, { -5.0f, 0.0f, 5.0f }, { 5.0f, 0.0f, 5.0f }, { 5.0f, 0.0f, -5.0f }, { -5.0f, 0.0f, -5.0f });
        const int32_t plateVerts = static_cast<int32_t>(mesh.Vertices.size());
        const int32_t plateIndices = static_cast<int32_t>(mesh.Indices.size());

        AppendFlatQuad(mesh, { 0.0f, 0.01f, 0.005f }, { 0.005f, 0.01f, 0.005f }, { 0.005f, 0.01f, 0.0f }, { 0.0f, 0.01f, 0.0f });
        const int32_t boltVerts = static_cast<int32_t>(mesh.Vertices.size()) - plateVerts;
        const int32_t boltIndices = static_cast<int32_t>(mesh.Indices.size()) - plateIndices;

        mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
        mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                             {
                                 .NodeName = "Plate",
                                 .MaterialSlotName = "Steel",
                                 .MaterialSlotIndex = 0,
                                 .VertexOffset = 0,
                                 .VertexCount = plateVerts,
                                 .IndexOffset = 0,
                                 .IndexCount = plateIndices,
                                 .Bounds = vy::cook::ComputeCanonicalBounds(
                                     std::span<const vy::cook::CanonicalVertex>{ mesh.Vertices.data(),
                                                                                 static_cast<size_t>(plateVerts) }),
                             });
        mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                             {
                                 .NodeName = "Bolt",
                                 .MaterialSlotName = "Brass",
                                 .MaterialSlotIndex = 1,
                                 .VertexOffset = plateVerts,
                                 .VertexCount = boltVerts,
                                 .IndexOffset = plateIndices,
                                 .IndexCount = boltIndices,
                                 .Bounds = vy::cook::ComputeCanonicalBounds(
                                     std::span<const vy::cook::CanonicalVertex>{ mesh.Vertices.data() + plateVerts,
                                                                                 static_cast<size_t>(boltVerts) }),
                             });
        const std::filesystem::path ddmcPath = harness.Temp.Path / "plate_bolt.ddmc";
        WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(mesh));

        const std::optional<vy::cook::CanonicalMesh> opt = RunMeshOptimize(harness, ddmcPath, params);
        ASSERT_TRUE(opt.has_value());
        ASSERT_EQ(opt->Parts.size(), 2u);
        EXPECT_EQ(opt->Parts[0].IndexCount, plateIndices);
        EXPECT_EQ(opt->Parts[1].IndexCount, boltIndices);
    }
}

TEST(MeshCookHardeningTest, A2_WholeMeshLodsKeepSuzanneWatertightAndPreserveVanishingPart)
{
    CookHarness harness{ "a2_lods" };
    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const FbxExtractOutput extracted = RunFbxExtract(harness, suzannePath, vy::cook::FbxMeshExtractParams{});
    ASSERT_EQ(extracted.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(extracted.Mesh.has_value());

    const std::filesystem::path ddmcPath = harness.Temp.Path / "suzanne.ddmc";
    WriteBinaryFile(ddmcPath, vy::cook::WriteCanonicalMesh(*extracted.Mesh));
    const std::optional<vy::cook::CanonicalMesh> opt =
        RunMeshOptimize(harness, ddmcPath, vy::cook::MeshOptimizeParams{});
    ASSERT_TRUE(opt.has_value());

    const std::filesystem::path optPath = harness.Temp.Path / "suzanne_opt.ddmc";
    WriteBinaryFile(optPath, vy::cook::WriteCanonicalMesh(*opt));

    vy::cook::MeshBuildLodsParams lodParams{};
    lodParams.LodCount = 3;
    lodParams.TargetRatio = 0.5f;
    lodParams.MaxError = 0.02f;
    const std::optional<vy::cook::CookedMesh> cooked = RunMeshBuildLods(harness, optPath, lodParams);
    ASSERT_TRUE(cooked.has_value());
    ASSERT_GT(cooked->Parts.size(), 1u);
    ASSERT_GE(cooked->Parts[0].Lods.size(), 2u);

    const int32_t open0 = CountOpenEdgesByPosition(*cooked, 0u);

    for (size_t lodIdx = 1u; lodIdx < cooked->Parts[0].Lods.size(); ++lodIdx)
    {
        EXPECT_LE(CountOpenEdgesByPosition(*cooked, lodIdx), open0);
    }

    const vy::cook::CanonicalMesh twoPart = MakeTwoPartMeshWithTinyPart();
    const std::filesystem::path twoPartPath = harness.Temp.Path / "two_part.ddmc";
    WriteBinaryFile(twoPartPath, vy::cook::WriteCanonicalMesh(twoPart));

    vy::cook::MeshBuildLodsParams aggressive{};
    aggressive.LodCount = 4;
    aggressive.TargetRatio = 0.25f;
    aggressive.MaxError = 0.5f;
    const std::optional<vy::cook::CookedMesh> twoCooked = RunMeshBuildLods(harness, twoPartPath, aggressive);
    ASSERT_TRUE(twoCooked.has_value());
    ASSERT_EQ(twoCooked->Parts.size(), 2u);
    EXPECT_EQ(vy::cook::ValidateCookedMesh(*twoCooked), vy::cook::CookedMeshError::Success);
    EXPECT_EQ(twoCooked->Parts[0].Lods.size(), twoCooked->Parts[1].Lods.size());
    ASSERT_GE(twoCooked->Parts[0].Lods.size(), 2u);
    EXPECT_LE(twoCooked->Parts[0].Lods[1].IndexCount * 10, twoCooked->Parts[0].Lods[0].IndexCount * 7);

    for (const vy::cook::CookedLod& lod : twoCooked->Parts[1].Lods)
    {
        EXPECT_GT(lod.IndexCount, 0);
    }
}

TEST(MeshCookHardeningTest, A3_PerNodeMaterialsKeepDistinctNamesAcrossMeshInstances)
{
    CookHarness harness{ "a3_inst_mat" };
    const std::filesystem::path fbxPath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "max_instanced_material_7700_ascii.fbx";
    ASSERT_TRUE(std::filesystem::exists(fbxPath));

    const FbxExtractOutput extracted = RunFbxExtract(harness, fbxPath, vy::cook::FbxMeshExtractParams{});
    ASSERT_EQ(extracted.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(extracted.Mesh.has_value());

    std::map<std::string, std::string> nodeToMaterial;

    for (const vy::cook::CanonicalMeshPart& part : extracted.Mesh->Parts)
    {
        nodeToMaterial[part.NodeName] = part.MaterialSlotName;
    }

    EXPECT_EQ(nodeToMaterial["Green"], "GreenMat");
    EXPECT_EQ(nodeToMaterial["Red"], "RedMat");
    EXPECT_EQ(nodeToMaterial["Blue"], "BlueMat");
}

TEST(MeshCookHardeningTest, A5_NonUniformScaleTransformsFbxTangentsAndBitangentsWithExactSign)
{
    CookHarness harness{ "a5_tangent" };

    for (const float expectedSign : std::array<float, 2>{ 1.0f, -1.0f })
    {
        const std::string tag = (expectedSign > 0.0f) ? "pos" : "neg";
        const std::filesystem::path fbxPath = harness.Temp.Path / ("slanted_" + tag + ".fbx");
        WriteTextFile(fbxPath, MakeSlantedQuadTangentFbx(expectedSign));

        const FbxExtractOutput extracted = RunFbxExtract(harness, fbxPath, vy::cook::FbxMeshExtractParams{});
        ASSERT_EQ(extracted.State, cc::TargetState::Succeeded);
        ASSERT_TRUE(extracted.Mesh.has_value());
        ASSERT_FALSE(extracted.Mesh->Vertices.empty());

        const float invSqrt17 = 1.0f / std::sqrt(17.0f);
        const float expectedTx = 4.0f * invSqrt17;
        const float expectedTz = -1.0f * invSqrt17;

        for (const vy::cook::CanonicalVertex& v : extracted.Mesh->Vertices)
        {
            EXPECT_NEAR(v.Tangent.x, expectedTx, 1.0e-3f);
            EXPECT_NEAR(v.Tangent.y, 0.0f, 1.0e-3f);
            EXPECT_NEAR(v.Tangent.z, expectedTz, 1.0e-3f);
            EXPECT_NEAR(v.Tangent.w, -expectedSign, 1.0e-4f);
        }
    }
}

TEST(MeshCookHardeningTest, A6_FbxLodGroupImportsOnlyLevelZeroAndReportsSkippedLevels)
{
    CookHarness harness{ "a6_lod_group" };
    const std::filesystem::path fbxPath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "maya_lod_group_7500_binary.fbx";
    ASSERT_TRUE(std::filesystem::exists(fbxPath));

    const FbxExtractOutput extracted = RunFbxExtract(harness, fbxPath, vy::cook::FbxMeshExtractParams{});
    ASSERT_EQ(extracted.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(extracted.Mesh.has_value());
    // LOD_Group_1 (pPlatonic1 LOD 0 = 120 tris) + LOD_Group_2 (pSphere1 LOD 0 = 24 tris), skipping all LOD 1/2 nodes.
    EXPECT_EQ(static_cast<int32_t>(extracted.Mesh->Indices.size() / 3u), 144);

    vy::cook::FbxMeshExtractParams platonicFilter{};
    platonicFilter.SourceNodeFilter = "pPlatonic1";
    const FbxExtractOutput platonicOnly = RunFbxExtract(harness, fbxPath, platonicFilter);
    ASSERT_EQ(platonicOnly.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(platonicOnly.Mesh.has_value());
    EXPECT_EQ(static_cast<int32_t>(platonicOnly.Mesh->Indices.size() / 3u), 120);

    const std::filesystem::path outPath = harness.Temp.Path / "maya_lod_direct.ddmc";
    const foundation::process::ChildProcessDescription desc
    {
        .Program = std::filesystem::path{ VERITY_MESH_IMPORTER_PATH },
        .Arguments = { fbxPath.string(), outPath.string() },
        .WorkingDirectory = harness.Temp.Path,
        .Stdin = foundation::process::StdinMode::Empty,
        .Stdout = foundation::process::OutputMode::Capture,
        .Stderr = foundation::process::OutputMode::Capture,
        .SuppressErrorDialogs = true,
    };
    auto child = foundation::process::ChildProcess::Start(desc);
    ASSERT_TRUE(child.has_value());
    const auto exit = child->Wait();
    ASSERT_TRUE(exit.has_value());
    EXPECT_EQ(exit->ExitCode, 0);
    EXPECT_NE(exit->Stdout.Bytes.find("skipped LOD level"), std::string::npos);
}

TEST(MeshCookHardeningTest, Call4_FbxSourceNodeFilterSubtractsTranslationAndRefusesDuplicates)
{
    CookHarness harness{ "call4_fbx_filter" };
    auto writeTwoNodeFbx = [&](const std::filesystem::path& path,
                               std::string_view name_a,
                               std::string_view name_b)
    {
        const std::string fbx =
            "; FBX 7.4.0 project file\n"
            "FBXHeaderExtension:  {\n"
            "    FBXHeaderVersion: 1003\n"
            "    FBXVersion: 7400\n"
            "}\n"
            "GlobalSettings:  {\n"
            "    Version: 1000\n"
            "    Properties70:  {\n"
            "        P: \"UnitScaleFactor\", \"double\", \"Number\", \"\",100\n"
            "    }\n"
            "}\n"
            "Objects:  {\n"
            "    Geometry: 100, \"Geometry::Geo\", \"Mesh\" {\n"
            "        Vertices: *9 { a: 0,0,0, 1,0,0, 0,1,0 }\n"
            "        PolygonVertexIndex: *3 { a: 0,1,-3 }\n"
            "        GeometryVersion: 124\n"
            "    }\n"
            "    Model: 200, \"Model::" + std::string{ name_a } + "\", \"Mesh\" {\n"
            "        Version: 232\n"
            "        Properties70:  {\n"
            "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",5,2,-3\n"
            "        }\n"
            "    }\n"
            "    Model: 201, \"Model::" + std::string{ name_b } + "\", \"Mesh\" {\n"
            "        Version: 232\n"
            "        Properties70:  {\n"
            "            P: \"Lcl Translation\", \"Lcl Translation\", \"\", \"A\",-2,0,0\n"
            "        }\n"
            "    }\n"
            "}\n"
            "Connections:  {\n"
            "    C: \"OO\",100,200\n"
            "    C: \"OO\",100,201\n"
            "    C: \"OO\",200,0\n"
            "    C: \"OO\",201,0\n"
            "}\n";
        WriteTextFile(path, fbx);
    };

    const std::filesystem::path distinctPath = harness.Temp.Path / "two_nodes.fbx";
    writeTwoNodeFbx(distinctPath, "NodeA", "NodeB");

    const FbxExtractOutput unfiltered =
        RunFbxExtract(harness, distinctPath, vy::cook::FbxMeshExtractParams{});
    ASSERT_EQ(unfiltered.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(unfiltered.Mesh.has_value());
    ASSERT_EQ(unfiltered.Mesh->Parts.size(), 2u);
    EXPECT_NEAR(unfiltered.Mesh->Parts[0].Bounds.Min.x, 5.0f, 1.0e-4f);
    EXPECT_NEAR(unfiltered.Mesh->Parts[0].Bounds.Min.y, 2.0f, 1.0e-4f);
    EXPECT_NEAR(unfiltered.Mesh->Parts[0].Bounds.Min.z, -3.0f, 1.0e-4f);

    vy::cook::FbxMeshExtractParams filterA{};
    filterA.SourceNodeFilter = "NodeA";
    const FbxExtractOutput filtered = RunFbxExtract(harness, distinctPath, filterA);
    ASSERT_EQ(filtered.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(filtered.Mesh.has_value());
    ASSERT_EQ(filtered.Mesh->Parts.size(), 1u);
    EXPECT_NEAR(filtered.Mesh->Parts[0].Bounds.Min.x, 0.0f, 1.0e-4f);
    EXPECT_NEAR(filtered.Mesh->Parts[0].Bounds.Min.y, 0.0f, 1.0e-4f);
    EXPECT_NEAR(filtered.Mesh->Parts[0].Bounds.Min.z, 0.0f, 1.0e-4f);

    const std::filesystem::path dupPath = harness.Temp.Path / "dup_nodes.fbx";
    writeTwoNodeFbx(dupPath, "DupNode", "DupNode");

    vy::cook::FbxMeshExtractParams filterDup{};
    filterDup.SourceNodeFilter = "DupNode";
    const FbxExtractOutput dupOut = RunFbxExtract(harness, dupPath, filterDup);
    EXPECT_EQ(dupOut.State, cc::TargetState::Failed);
}

TEST(MeshCookHardeningTest, A7_FourMillionTriangleGridImportsAndOomFailsCleanlyWithoutCrashStrike)
{
    CookHarness harness{ "a7_large_fbx" };

    // 1415 x 1415 quads = 4,004,450 triangles in one binary FBX 7400 file.
    const std::filesystem::path bigGridPath = harness.Temp.Path / "grid_4m.fbx";
    WriteBinaryGridFbx(bigGridPath, 1415, 1);

    const FbxExtractOutput bigOut = RunFbxExtract(harness, bigGridPath, vy::cook::FbxMeshExtractParams{});
    ASSERT_EQ(bigOut.State, cc::TargetState::Succeeded);
    ASSERT_TRUE(bigOut.Mesh.has_value());
    EXPECT_EQ(static_cast<int32_t>(bigOut.Mesh->Indices.size() / 3u), 1415 * 1415 * 2);

    // Small file on disk (low RamBytes limit) that expands via 90 instances into >1 GB in RAM.
    const std::filesystem::path oomPath = harness.Temp.Path / "oom_instances.fbx";
    WriteBinaryGridFbx(oomPath, 224, 90);

    const FbxExtractOutput oomOut = RunFbxExtract(harness, oomPath, vy::cook::FbxMeshExtractParams{});
    EXPECT_EQ(oomOut.State, cc::TargetState::Failed);

    bool sawMemoryMessage = false;

    for (const cc::Diagnostic& diag : oomOut.Diagnostics)
    {
        if (diag.Message.contains("mesh needs more memory than its limit"))
        {
            sawMemoryMessage = true;
            break;
        }
    }

    EXPECT_TRUE(sawMemoryMessage);
    EXPECT_TRUE(harness.Exec->BrokenKinds().empty());

    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const FbxExtractOutput followUp = RunFbxExtract(harness, suzannePath, vy::cook::FbxMeshExtractParams{});
    EXPECT_EQ(followUp.State, cc::TargetState::Succeeded);
}

TEST(MeshCookHardeningTest, A8_LodErrorIsCumulativeInMetresAndDoublesWithScale)
{
    CookHarness harness{ "a8_lod_error" };
    const vy::cook::CanonicalMesh mesh1x = MakeCurvedGridMesh(16, 1.0f);
    const vy::cook::CanonicalMesh mesh2x = MakeCurvedGridMesh(16, 2.0f);

    const std::filesystem::path path1x = harness.Temp.Path / "grid_1x.ddmc";
    const std::filesystem::path path2x = harness.Temp.Path / "grid_2x.ddmc";
    WriteBinaryFile(path1x, vy::cook::WriteCanonicalMesh(mesh1x));
    WriteBinaryFile(path2x, vy::cook::WriteCanonicalMesh(mesh2x));

    vy::cook::MeshBuildLodsParams params{};
    params.LodCount = 4;
    params.TargetRatio = 0.5f;
    params.MaxError = 0.5f;

    const std::optional<vy::cook::CookedMesh> cooked1x = RunMeshBuildLods(harness, path1x, params);
    const std::optional<vy::cook::CookedMesh> cooked2x = RunMeshBuildLods(harness, path2x, params);
    ASSERT_TRUE(cooked1x.has_value());
    ASSERT_TRUE(cooked2x.has_value());
    ASSERT_GE(cooked1x->Parts[0].Lods.size(), 3u);
    ASSERT_EQ(cooked1x->Parts[0].Lods.size(), cooked2x->Parts[0].Lods.size());

    EXPECT_FLOAT_EQ(cooked1x->Parts[0].Lods[0].SimplificationError, 0.0f);
    EXPECT_GT(cooked1x->Parts[0].Lods[1].SimplificationError, 0.0f);
    EXPECT_LE(cooked1x->Parts[0].Lods[1].IndexCount * 10, cooked1x->Parts[0].Lods[0].IndexCount * 7);

    for (size_t i = 1u; i < cooked1x->Parts[0].Lods.size(); ++i)
    {
        const float err1 = cooked1x->Parts[0].Lods[i].SimplificationError;
        const float err2 = cooked2x->Parts[0].Lods[i].SimplificationError;
        EXPECT_GE(err1, cooked1x->Parts[0].Lods[i - 1u].SimplificationError);
        EXPECT_NEAR(err2, err1 * 2.0f, 1.0e-4f);
    }
}

TEST(MeshCookHardeningTest, A9_DamagedCanonicalCookedAndR16FilesRefusedBeforeAllocation)
{
    vy::cook::CanonicalMesh canon = MakeCurvedGridMesh(2, 1.0f);
    ASSERT_EQ(vy::cook::ValidateCanonicalMesh(canon), vy::cook::CanonicalMeshError::Success);

    vy::cook::CanonicalMesh overflowVerts = canon;
    overflowVerts.Parts[0].VertexOffset = std::numeric_limits<int32_t>::max();
    overflowVerts.Parts[0].VertexCount = 4;
    EXPECT_EQ(vy::cook::ValidateCanonicalMesh(overflowVerts), vy::cook::CanonicalMeshError::InvalidCounts);

    vy::cook::CanonicalMesh overflowIdx = canon;
    overflowIdx.Parts[0].IndexOffset = std::numeric_limits<int32_t>::max();
    overflowIdx.Parts[0].IndexCount = 3;
    EXPECT_EQ(vy::cook::ValidateCanonicalMesh(overflowIdx), vy::cook::CanonicalMeshError::InvalidCounts);

    vy::cook::CanonicalMesh crossPart = MakeTwoPartMeshWithTinyPart();
    crossPart.Indices[static_cast<size_t>(crossPart.Parts[1].IndexOffset)] = 0u;
    EXPECT_EQ(vy::cook::ValidateCanonicalMesh(crossPart), vy::cook::CanonicalMeshError::IndexOutOfRange);

    vy::cook::CookedMesh cooked{};
    cooked.Bounds = canon.Bounds;
    cooked.Vertices = canon.Vertices;
    cooked.Indices = canon.Indices;
    vy::cook::CookedMeshPart part{};
    part.VertexOffset = 0;
    part.VertexCount = static_cast<int32_t>(canon.Vertices.size());
    part.Bounds = canon.Bounds;
    part.Lods.push_back(vy::cook::CookedLod
                        {
                            .IndexOffset = 0,
                            .IndexCount = static_cast<int32_t>(canon.Indices.size()),
                            .SimplificationError = 0.0f,
                            .MeshletOffset = 0,
                            .MeshletCount = 1,
                        });
    cooked.Parts.push_back(std::move(part));
    cooked.MeshletVertices = { 0u, 1u, 2u };
    cooked.MeshletTriangles = { 0u, 1u, 2u };
    cooked.Meshlets.push_back(vy::cook::CookedMeshlet
                              {
                                  .VertexOffset = 0u,
                                  .TriangleOffset = 0u,
                                  .VertexCount = 3u,
                                  .TriangleCount = 1u,
                              });
    ASSERT_EQ(vy::cook::ValidateCookedMesh(cooked), vy::cook::CookedMeshError::Success);

    vy::cook::CookedMesh badMeshletVertOverflow = cooked;
    badMeshletVertOverflow.Meshlets[0].VertexOffset = std::numeric_limits<uint32_t>::max();
    EXPECT_EQ(vy::cook::ValidateCookedMesh(badMeshletVertOverflow), vy::cook::CookedMeshError::IndexOutOfRange);

    vy::cook::CookedMesh badMeshletLocal = cooked;
    badMeshletLocal.MeshletTriangles[2] = 3u;
    EXPECT_EQ(vy::cook::ValidateCookedMesh(badMeshletLocal), vy::cook::CookedMeshError::IndexOutOfRange);

    vy::cook::CookedMesh badLodOverflow = cooked;
    badLodOverflow.Parts[0].Lods[0].IndexOffset = std::numeric_limits<int32_t>::max();
    EXPECT_EQ(vy::cook::ValidateCookedMesh(badLodOverflow), vy::cook::CookedMeshError::InvalidCounts);

    const std::vector<std::byte> hugeEdge = MakeRawR16Ktx2Header(32768u, 4u, 1u, 0u, 32u, 32u);
    const auto hugeEdgeRes = vy::cook::TranscodeKtx2ToGpuBlocks(hugeEdge, vy::cook::TranscodeTargetFormat::R16Unorm);
    ASSERT_FALSE(hugeEdgeRes.has_value());
    EXPECT_EQ(hugeEdgeRes.error(), vy::cook::Ktx2TranscodeError::InvalidKtx2Header);

    const std::vector<std::byte> badMips = MakeRawR16Ktx2Header(4u, 4u, 10u, 0u, 32u, 32u);
    const auto badMipsRes = vy::cook::TranscodeKtx2ToGpuBlocks(badMips, vy::cook::TranscodeTargetFormat::R16Unorm);
    ASSERT_FALSE(badMipsRes.has_value());
    EXPECT_EQ(badMipsRes.error(), vy::cook::Ktx2TranscodeError::InvalidKtx2Header);

    const std::vector<std::byte> shortPayload = MakeRawR16Ktx2Header(16384u, 16384u, 1u, 0u, 16u, 16u);
    const auto shortRes = vy::cook::TranscodeKtx2ToGpuBlocks(shortPayload, vy::cook::TranscodeTargetFormat::R16Unorm);
    ASSERT_FALSE(shortRes.has_value());
    EXPECT_EQ(shortRes.error(), vy::cook::Ktx2TranscodeError::TranscodeLevelFailed);
}

namespace
{
CookHarness::CookHarness(std::string_view tag) :
    Temp{ tag },
    Workers{ Scheduler, 2 }
{
    EXPECT_TRUE(Kinds.Register<cc::AssetKind>().has_value());
    EXPECT_TRUE(Kinds.Register<cc::SourceKind>().has_value());
    EXPECT_TRUE(Kinds.Register<cc::ToolKind>().has_value());
    EXPECT_TRUE(vy::cook::RegisterCoreAssetKinds(Kinds));
    Kinds.Freeze();

    const std::filesystem::path exePath{ VERITY_MESH_IMPORTER_PATH };
    const auto added = Tools.Add(cc::ToolDescription
                                 {
                                     .Folder = exePath.parent_path(),
                                     .Program = exePath.filename().string(),
                                 });
    EXPECT_TRUE(added.has_value());

    if (added.has_value())
    {
        ImporterKey = *added;
    }

    auto opened = cc::ScratchFolder::Open(Temp.Path / "scratch");
    EXPECT_TRUE(opened.has_value());

    if (opened.has_value())
    {
        Scratch = std::move(*opened);
    }

    Exec = std::make_unique<cc::Executor>(Scheduler, Kinds, Recipes);
    Exec->UseSources(Sources);
    Exec->UseWorkers(Workers);
    Exec->UseTools(Tools, *Scratch);
}

CookHarness::~CookHarness()
{
    if (Exec)
    {
        Exec->Shutdown();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 30 };

        while (!Exec->Idle() && std::chrono::steady_clock::now() < deadline)
        {
            Scheduler.Tick();
            std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
        }
    }
}

BinaryFbxNodeWriter::BinaryFbxNodeWriter(std::vector<std::byte>& out_buf, std::string_view name) :
    Out{ &out_buf },
    HeaderOffset{ out_buf.size() },
    PropStartOffset{ out_buf.size() + 13u + name.size() },
    PropEndOffset{ out_buf.size() + 13u + name.size() }
{
    Out->resize(HeaderOffset + 13u, std::byte{ 0 });
    (*Out)[HeaderOffset + 12u] = static_cast<std::byte>(name.size());
    AppendRawBytes(*Out, name.data(), name.size());
}

void BinaryFbxNodeWriter::AddInt64(int64_t value)
{
    Out->push_back(static_cast<std::byte>('L'));
    AppendRawBytes(*Out, &value, sizeof(value));
    ++PropCount;
    PropEndOffset = Out->size();
}

void BinaryFbxNodeWriter::AddDouble(double value)
{
    Out->push_back(static_cast<std::byte>('D'));
    AppendRawBytes(*Out, &value, sizeof(value));
    ++PropCount;
    PropEndOffset = Out->size();
}

void BinaryFbxNodeWriter::AddString(std::string_view value)
{
    Out->push_back(static_cast<std::byte>('S'));
    const uint32_t len = static_cast<uint32_t>(value.size());
    AppendRawBytes(*Out, &len, sizeof(len));
    AppendRawBytes(*Out, value.data(), value.size());
    ++PropCount;
    PropEndOffset = Out->size();
}

void BinaryFbxNodeWriter::AddDoubleArray(std::span<const double> values)
{
    Out->push_back(static_cast<std::byte>('d'));
    const uint32_t count = static_cast<uint32_t>(values.size());
    const uint32_t encoding = 0u;
    const uint32_t byteLen = static_cast<uint32_t>(values.size() * sizeof(double));
    AppendRawBytes(*Out, &count, sizeof(count));
    AppendRawBytes(*Out, &encoding, sizeof(encoding));
    AppendRawBytes(*Out, &byteLen, sizeof(byteLen));
    AppendRawBytes(*Out, values.data(), values.size() * sizeof(double));
    ++PropCount;
    PropEndOffset = Out->size();
}

void BinaryFbxNodeWriter::AddInt32Array(std::span<const int32_t> values)
{
    Out->push_back(static_cast<std::byte>('i'));
    const uint32_t count = static_cast<uint32_t>(values.size());
    const uint32_t encoding = 0u;
    const uint32_t byteLen = static_cast<uint32_t>(values.size() * sizeof(int32_t));
    AppendRawBytes(*Out, &count, sizeof(count));
    AppendRawBytes(*Out, &encoding, sizeof(encoding));
    AppendRawBytes(*Out, &byteLen, sizeof(byteLen));
    AppendRawBytes(*Out, values.data(), values.size() * sizeof(int32_t));
    ++PropCount;
    PropEndOffset = Out->size();
}

void BinaryFbxNodeWriter::BeginChildren()
{
    HasChildren = true;
}

void BinaryFbxNodeWriter::Finish() const
{
    if (HasChildren)
    {
        const std::array<std::byte, 13> sentinel{};
        Out->insert(Out->end(), sentinel.begin(), sentinel.end());
    }

    WriteU32LE(*Out, HeaderOffset, static_cast<uint32_t>(Out->size()));
    WriteU32LE(*Out, HeaderOffset + 4u, PropCount);
    WriteU32LE(*Out, HeaderOffset + 8u, static_cast<uint32_t>(PropEndOffset - PropStartOffset));
}

void WriteU32LE(std::vector<std::byte>& out, size_t offset, uint32_t value) noexcept
{
    out[offset] = static_cast<std::byte>(value & 0xFFu);
    out[offset + 1u] = static_cast<std::byte>((value >> 8u) & 0xFFu);
    out[offset + 2u] = static_cast<std::byte>((value >> 16u) & 0xFFu);
    out[offset + 3u] = static_cast<std::byte>((value >> 24u) & 0xFFu);
}

void AppendRawBytes(std::vector<std::byte>& out, const void* ptr, size_t count)
{
    const auto* raw = static_cast<const std::byte*>(ptr);
    out.insert(out.end(), raw, raw + count);
}

void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 120 };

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

FbxExtractOutput RunFbxExtract(CookHarness& harness,
                               const std::filesystem::path& fbx_path,
                               const vy::cook::FbxMeshExtractParams& params)
{
    FbxExtractOutput result{};
    const auto srcKey = harness.Sources.Add(fbx_path);

    if (!srcKey.has_value())
    {
        return result;
    }

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeToolNode(harness.ImporterKey));
    graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                              .Params = cc::ParamsBox::Make(params),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Importer" });
    graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

    const auto ingested = cc::Ingest(graph, harness.Kinds, harness.Recipes);

    if (!ingested.has_value())
    {
        return result;
    }

    cc::Root root{ *harness.Exec };
    root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
    PumpRootUntilSettled(root, harness.Scheduler);

    const cc::RootView view = root.View();
    result.State = view.State;

    if (view.State == cc::TargetState::Failed)
    {
        const std::span<const cc::Diagnostic> diags = harness.Exec->FailureDiagnostics(view.Error.Failure);
        result.Diagnostics.assign(diags.begin(), diags.end());
    }

    if (view.State == cc::TargetState::Succeeded)
    {
        const auto taken = root.Take();

        if (taken.has_value() && !taken->Outputs.empty())
        {
            const auto decoded = vy::cook::ReadCanonicalMesh(taken->Outputs[0].ReadBytes());

            if (decoded.has_value())
            {
                result.Mesh = *decoded;
            }
        }
    }

    return result;
}

std::optional<vy::cook::CanonicalMesh> RunMeshOptimize(CookHarness& harness,
                                                       const std::filesystem::path& ddmc_path,
                                                       const vy::cook::MeshOptimizeParams& params)
{
    const auto srcKey = harness.Sources.Add(ddmc_path);

    if (!srcKey.has_value())
    {
        return std::nullopt;
    }

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::MeshOptimizeKind::Name },
                              .Params = cc::ParamsBox::Make(params),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Contents", 1u, "Mesh" });

    const auto ingested = cc::Ingest(graph, harness.Kinds, harness.Recipes);

    if (!ingested.has_value())
    {
        return std::nullopt;
    }

    cc::Root root{ *harness.Exec };
    root.Retarget(ingested->NodeRecipes[1], cc::Transience::Committed);
    PumpRootUntilSettled(root, harness.Scheduler);

    if (root.View().State != cc::TargetState::Succeeded)
    {
        return std::nullopt;
    }

    const auto taken = root.Take();

    if (!taken.has_value() || taken->Outputs.empty())
    {
        return std::nullopt;
    }

    const auto decoded = vy::cook::ReadCanonicalMesh(taken->Outputs[0].ReadBytes());
    return decoded.has_value() ? std::optional<vy::cook::CanonicalMesh>{ *decoded } : std::nullopt;
}

std::optional<vy::cook::CookedMesh> RunMeshBuildLods(CookHarness& harness,
                                                     const std::filesystem::path& ddmc_path,
                                                     const vy::cook::MeshBuildLodsParams& params)
{
    const auto srcKey = harness.Sources.Add(ddmc_path);

    if (!srcKey.has_value())
    {
        return std::nullopt;
    }

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::MeshBuildLodsKind::Name },
                              .Params = cc::ParamsBox::Make(params),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Contents", 1u, "Mesh" });

    const auto ingested = cc::Ingest(graph, harness.Kinds, harness.Recipes);

    if (!ingested.has_value())
    {
        return std::nullopt;
    }

    cc::Root root{ *harness.Exec };
    root.Retarget(ingested->NodeRecipes[1], cc::Transience::Committed);
    PumpRootUntilSettled(root, harness.Scheduler);

    if (root.View().State != cc::TargetState::Succeeded)
    {
        return std::nullopt;
    }

    const auto taken = root.Take();

    if (!taken.has_value() || taken->Outputs.empty())
    {
        return std::nullopt;
    }

    const auto decoded = vy::cook::ReadCookedMesh(taken->Outputs[0].ReadBytes());
    return decoded.has_value() ? std::optional<vy::cook::CookedMesh>{ *decoded } : std::nullopt;
}

void WriteBinaryFile(const std::filesystem::path& path, std::span<const std::byte> bytes)
{
    std::ofstream out{ path, std::ios::binary | std::ios::trunc };
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void WriteTextFile(const std::filesystem::path& path, std::string_view text)
{
    std::ofstream out{ path, std::ios::binary | std::ios::trunc };
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

void AppendFlatQuad(vy::cook::CanonicalMesh& mesh,
                    const math::Float3& p0,
                    const math::Float3& p1,
                    const math::Float3& p2,
                    const math::Float3& p3)
{
    AppendFlatTriangle(mesh, p0, p1, p2);
    AppendFlatTriangle(mesh, p0, p2, p3);
}

void AppendFlatTriangle(vy::cook::CanonicalMesh& mesh,
                        const math::Float3& p0,
                        const math::Float3& p1,
                        const math::Float3& p2)
{
    const math::Vector v0 = math::ToVector(p0);
    const math::Vector cross = (math::ToVector(p1) - v0).Cross(math::ToVector(p2) - v0);
    const float len = cross.Length<3>();
    const math::Float3 n = (len > 1.0e-8f) ? math::FromVector(cross * (1.0f / len)) : math::Float3{ 0.0f, 1.0f, 0.0f };

    const uint32_t base = static_cast<uint32_t>(mesh.Vertices.size());
    const std::array<math::Float3, 3> pts{ p0, p1, p2 };
    const std::array<math::Float2, 3> uvs
    {
        math::Float2{ 0.0f, 0.0f },
        math::Float2{ 1.0f, 0.0f },
        math::Float2{ 0.0f, 1.0f },
    };

    for (size_t i = 0u; i < 3u; ++i)
    {
        mesh.Vertices.push_back(vy::cook::CanonicalVertex
                                {
                                    .Position = pts[i],
                                    .Normal = n,
                                    .Tangent = math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f },
                                    .Uv0 = uvs[i],
                                });
        mesh.Indices.push_back(base + static_cast<uint32_t>(i));
    }
}

vy::cook::CanonicalMesh MakeFlatChamferedBoxWithDebris(int32_t& out_box_tris)
{
    vy::cook::CanonicalMesh mesh{};
    constexpr float k_H = 5.0f;
    constexpr float k_C = 4.996f;

    // Six flat-shaded faces of a 10 m box with 4 mm corner cuts.
    AppendFlatQuad(mesh, { -k_C, -k_C, k_H }, { k_C, -k_C, k_H }, { k_C, k_C, k_H }, { -k_C, k_C, k_H });
    AppendFlatQuad(mesh, { k_C, -k_C, -k_H }, { -k_C, -k_C, -k_H }, { -k_C, k_C, -k_H }, { k_C, k_C, -k_H });
    AppendFlatQuad(mesh, { k_H, -k_C, k_C }, { k_H, -k_C, -k_C }, { k_H, k_C, -k_C }, { k_H, k_C, k_C });
    AppendFlatQuad(mesh, { -k_H, -k_C, -k_C }, { -k_H, -k_C, k_C }, { -k_H, k_C, k_C }, { -k_H, k_C, -k_C });
    AppendFlatQuad(mesh, { -k_C, k_H, k_C }, { k_C, k_H, k_C }, { k_C, k_H, -k_C }, { -k_C, k_H, -k_C });
    AppendFlatQuad(mesh, { -k_C, -k_H, -k_C }, { k_C, -k_H, -k_C }, { k_C, -k_H, k_C }, { -k_C, -k_H, k_C });

    // Eight 4 mm corner chamfer triangles sharing exact positions (not indices) with the 3 adjacent faces.
    for (const float sx : std::array<float, 2>{ -1.0f, 1.0f })
    {
        for (const float sy : std::array<float, 2>{ -1.0f, 1.0f })
        {
            for (const float sz : std::array<float, 2>{ -1.0f, 1.0f })
            {
                const math::Float3 px{ sx * k_H, sy * k_C, sz * k_C };
                const math::Float3 py{ sx * k_C, sy * k_H, sz * k_C };
                const math::Float3 pz{ sx * k_C, sy * k_C, sz * k_H };

                if ((sx * sy * sz) > 0.0f)
                {
                    AppendFlatTriangle(mesh, px, py, pz);
                }
                else
                {
                    AppendFlatTriangle(mesh, px, pz, py);
                }
            }
        }
    }

    out_box_tris = static_cast<int32_t>(mesh.Indices.size() / 3u);

    // One tiny loose debris triangle 5 m away (size 1 mm << 0.1% of bounds).
    AppendFlatTriangle(mesh,
                       { 10.0f, 0.0f, 0.0f },
                       { 10.001f, 0.0f, 0.0f },
                       { 10.0f, 0.001f, 0.0f });

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "ChamferBox",
                             .MaterialSlotName = "Mat",
                             .MaterialSlotIndex = 0,
                             .VertexOffset = 0,
                             .VertexCount = static_cast<int32_t>(mesh.Vertices.size()),
                             .IndexOffset = 0,
                             .IndexCount = static_cast<int32_t>(mesh.Indices.size()),
                             .Bounds = mesh.Bounds,
                         });
    return mesh;
}

vy::cook::CanonicalMesh MakeMultiMaterialPlateWithInsetAndLooseSquares(int32_t& out_plate_tris,
                                                                       int32_t& out_inset_tris)
{
    constexpr int32_t k_PatchCount = 20;
    constexpr float k_PatchSize = 0.005f;
    constexpr float k_PatchSpacing = 0.4f;

    std::vector<float> xBreaks;
    xBreaks.reserve(2u + (static_cast<size_t>(k_PatchCount) * 2u));
    xBreaks.push_back(-5.0f);

    for (int32_t i = 0; i < k_PatchCount; ++i)
    {
        const float x0 = -4.0f + (static_cast<float>(i) * k_PatchSpacing);
        xBreaks.push_back(x0);
        xBreaks.push_back(x0 + k_PatchSize);
    }

    xBreaks.push_back(5.0f);
    const std::array<float, 4> zBreaks{ -5.0f, 0.0f, k_PatchSize, 5.0f };

    vy::cook::CanonicalMesh plateMesh{};
    vy::cook::CanonicalMesh patchMesh{};

    for (size_t rz = 0u; rz < 3u; ++rz)
    {
        const float z0 = zBreaks[rz];
        const float z1 = zBreaks[rz + 1u];

        for (size_t cx = 0u; (cx + 1u) < xBreaks.size(); ++cx)
        {
            const float x0 = xBreaks[cx];
            const float x1 = xBreaks[cx + 1u];
            const bool isInsetPatch = (rz == 1u) && ((cx % 2u) == 1u);
            vy::cook::CanonicalMesh& target = isInsetPatch ? patchMesh : plateMesh;
            AppendFlatQuad(target,
                           { x0, 0.0f, z1 },
                           { x1, 0.0f, z1 },
                           { x1, 0.0f, z0 },
                           { x0, 0.0f, z0 });
        }
    }

    out_plate_tris = static_cast<int32_t>(plateMesh.Indices.size() / 3u);
    out_inset_tris = static_cast<int32_t>(patchMesh.Indices.size() / 3u);

    // Twenty loose 5 mm squares 1 m past the plate edge in the plate's part (<0.1% of plate area).
    for (int32_t i = 0; i < k_PatchCount; ++i)
    {
        const float x0 = 6.0f + (static_cast<float>(i) * 0.02f);
        const float x1 = x0 + k_PatchSize;
        AppendFlatQuad(plateMesh,
                       { x0, 0.0f, k_PatchSize },
                       { x1, 0.0f, k_PatchSize },
                       { x1, 0.0f, 0.0f },
                       { x0, 0.0f, 0.0f });
    }

    vy::cook::CanonicalMesh mesh{};
    const int32_t plateVertCount = static_cast<int32_t>(plateMesh.Vertices.size());
    const int32_t plateIdxCount = static_cast<int32_t>(plateMesh.Indices.size());
    const int32_t patchVertCount = static_cast<int32_t>(patchMesh.Vertices.size());
    const int32_t patchIdxCount = static_cast<int32_t>(patchMesh.Indices.size());

    mesh.Vertices.insert(mesh.Vertices.end(), plateMesh.Vertices.begin(), plateMesh.Vertices.end());
    mesh.Indices.insert(mesh.Indices.end(), plateMesh.Indices.begin(), plateMesh.Indices.end());

    const uint32_t patchVertOffset = static_cast<uint32_t>(plateVertCount);
    mesh.Vertices.insert(mesh.Vertices.end(), patchMesh.Vertices.begin(), patchMesh.Vertices.end());

    for (const uint32_t idx : patchMesh.Indices)
    {
        mesh.Indices.push_back(patchVertOffset + idx);
    }

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "Plate",
                             .MaterialSlotName = "PlateMat",
                             .MaterialSlotIndex = 0,
                             .VertexOffset = 0,
                             .VertexCount = plateVertCount,
                             .IndexOffset = 0,
                             .IndexCount = plateIdxCount,
                             .Bounds = vy::cook::ComputeCanonicalBounds(plateMesh.Vertices),
                         });
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "Patches",
                             .MaterialSlotName = "PatchMat",
                             .MaterialSlotIndex = 1,
                             .VertexOffset = plateVertCount,
                             .VertexCount = patchVertCount,
                             .IndexOffset = plateIdxCount,
                             .IndexCount = patchIdxCount,
                             .Bounds = vy::cook::ComputeCanonicalBounds(patchMesh.Vertices),
                         });
    return mesh;
}

vy::cook::CanonicalMesh MakeCurvedGridMesh(int32_t cells, float scale)
{
    vy::cook::CanonicalMesh mesh{};
    const int32_t stride = cells + 1;
    const float invCells = 1.0f / static_cast<float>(cells);

    for (int32_t z = 0; z < stride; ++z)
    {
        for (int32_t x = 0; x < stride; ++x)
        {
            const float u = static_cast<float>(x) * invCells;
            const float v = static_cast<float>(z) * invCells;
            const float px = (u - 0.5f) * scale;
            const float pz = (v - 0.5f) * scale;
            const float py =
                (0.2f * std::sin(u * std::numbers::pi_v<float>) * std::sin(v * std::numbers::pi_v<float>)) * scale;

            mesh.Vertices.push_back(vy::cook::CanonicalVertex
                                    {
                                        .Position = math::Float3{ px, py, pz },
                                        .Normal = math::Float3{ 0.0f, 1.0f, 0.0f },
                                        .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                                        .Uv0 = math::Float2{ u, v },
                                    });
        }
    }

    for (int32_t z = 0; z < cells; ++z)
    {
        for (int32_t x = 0; x < cells; ++x)
        {
            const uint32_t i0 = static_cast<uint32_t>((z * stride) + x);
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + static_cast<uint32_t>(stride);
            const uint32_t i3 = i2 + 1u;
            mesh.Indices.insert(mesh.Indices.end(), { i0, i2, i1, i1, i2, i3 });
        }
    }

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "Dome",
                             .MaterialSlotName = "Mat",
                             .MaterialSlotIndex = 0,
                             .VertexOffset = 0,
                             .VertexCount = static_cast<int32_t>(mesh.Vertices.size()),
                             .IndexOffset = 0,
                             .IndexCount = static_cast<int32_t>(mesh.Indices.size()),
                             .Bounds = mesh.Bounds,
                         });
    return mesh;
}

vy::cook::CanonicalMesh MakeTwoPartMeshWithTinyPart()
{
    vy::cook::CanonicalMesh mesh = MakeCurvedGridMesh(16, 4.0f);
    const int32_t tinyVertOffset = static_cast<int32_t>(mesh.Vertices.size());
    const int32_t tinyIndexOffset = static_cast<int32_t>(mesh.Indices.size());

    // Tiny 2-triangle detail part that aggressive whole-mesh simplification would prune if unprotected.
    const std::array<math::Float3, 4> pts
    {
        math::Float3{ 3.0f, 0.0f, 0.0f },
        math::Float3{ 3.01f, 0.0f, 0.0f },
        math::Float3{ 3.0f, 0.0f, 0.01f },
        math::Float3{ 3.01f, 0.0f, 0.01f },
    };

    for (const math::Float3& p : pts)
    {
        mesh.Vertices.push_back(vy::cook::CanonicalVertex
                                {
                                    .Position = p,
                                    .Normal = math::Float3{ 0.0f, 1.0f, 0.0f },
                                    .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                                    .Uv0 = math::Float2{ 0.0f, 0.0f },
                                });
    }

    const uint32_t b = static_cast<uint32_t>(tinyVertOffset);
    mesh.Indices.insert(mesh.Indices.end(), { b, b + 2u, b + 1u, b + 1u, b + 2u, b + 3u });

    const std::span<const vy::cook::CanonicalVertex> tinySpan
    {
        mesh.Vertices.data() + tinyVertOffset,
        4u,
    };
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "TinyBadge",
                             .MaterialSlotName = "BadgeMat",
                             .MaterialSlotIndex = 1,
                             .VertexOffset = tinyVertOffset,
                             .VertexCount = 4,
                             .IndexOffset = tinyIndexOffset,
                             .IndexCount = 6,
                             .Bounds = vy::cook::ComputeCanonicalBounds(tinySpan),
                         });
    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    return mesh;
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

std::string MakeSlantedQuadTangentFbx(float bitangent_sign)
{
    const std::string by = (bitangent_sign > 0.0f) ? "1.0" : "-1.0";
    return
        "; FBX 7.4.0 project file\n"
        "FBXHeaderExtension:  {\n"
        "    FBXHeaderVersion: 1003\n"
        "    FBXVersion: 7400\n"
        "}\n"
        "GlobalSettings:  {\n"
        "    Version: 1000\n"
        "    Properties70:  {\n"
        "        P: \"UnitScaleFactor\", \"double\", \"Number\", \"\",100\n"
        "    }\n"
        "}\n"
        "Objects:  {\n"
        "    Geometry: 100, \"Geometry::SlantedQuad\", \"Mesh\" {\n"
        "        Vertices: *12 {\n"
        "            a: 0,0,0, 1,0,-1, 1,1,-1, 0,1,0\n"
        "        }\n"
        "        PolygonVertexIndex: *4 {\n"
        "            a: 0,1,2,-4\n"
        "        }\n"
        "        GeometryVersion: 124\n"
        "        LayerElementNormal: 0 {\n"
        "            Version: 101\n"
        "            MappingInformationType: \"ByPolygonVertex\"\n"
        "            ReferenceInformationType: \"Direct\"\n"
        "            Normals: *12 {\n"
        "                a: 0.70710678,0,0.70710678, 0.70710678,0,0.70710678,"
        "                   0.70710678,0,0.70710678, 0.70710678,0,0.70710678\n"
        "            }\n"
        "        }\n"
        "        LayerElementUV: 0 {\n"
        "            Version: 101\n"
        "            Name: \"map1\"\n"
        "            MappingInformationType: \"ByPolygonVertex\"\n"
        "            ReferenceInformationType: \"Direct\"\n"
        "            UV: *8 {\n"
        "                a: 0,0, 1,0, 1,1, 0,1\n"
        "            }\n"
        "        }\n"
        "        LayerElementTangent: 0 {\n"
        "            Version: 102\n"
        "            Name: \"map1\"\n"
        "            MappingInformationType: \"ByPolygonVertex\"\n"
        "            ReferenceInformationType: \"Direct\"\n"
        "            Tangents: *12 {\n"
        "                a: 0.70710678,0,-0.70710678, 0.70710678,0,-0.70710678,"
        "                   0.70710678,0,-0.70710678, 0.70710678,0,-0.70710678\n"
        "            }\n"
        "        }\n"
        "        LayerElementBinormal: 0 {\n"
        "            Version: 102\n"
        "            Name: \"map1\"\n"
        "            MappingInformationType: \"ByPolygonVertex\"\n"
        "            ReferenceInformationType: \"Direct\"\n"
        "            Binormals: *12 {\n"
        "                a: 0," + by + ",0, 0," + by + ",0, 0," + by + ",0, 0," + by + ",0\n"
        "            }\n"
        "        }\n"
        "        Layer: 0 {\n"
        "            Version: 100\n"
        "            LayerElement:  {\n"
        "                Type: \"LayerElementNormal\"\n"
        "                TypedIndex: 0\n"
        "            }\n"
        "            LayerElement:  {\n"
        "                Type: \"LayerElementUV\"\n"
        "                TypedIndex: 0\n"
        "            }\n"
        "            LayerElement:  {\n"
        "                Type: \"LayerElementTangent\"\n"
        "                TypedIndex: 0\n"
        "            }\n"
        "            LayerElement:  {\n"
        "                Type: \"LayerElementBinormal\"\n"
        "                TypedIndex: 0\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "    Model: 200, \"Model::ScaledQuad\", \"Mesh\" {\n"
        "        Version: 232\n"
        "        Properties70:  {\n"
        "            P: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\",4,1,1\n"
        "        }\n"
        "    }\n"
        "}\n"
        "Connections:  {\n"
        "    C: \"OO\",100,200\n"
        "    C: \"OO\",200,0\n"
        "}\n";
}

void AppendGridModelNode(std::vector<std::byte>& out, int32_t inst)
{
    BinaryFbxNodeWriter model{ out, "Model" };
    model.AddInt64(200 + static_cast<int64_t>(inst));
    std::string modelName = "Grid_" + std::to_string(inst);
    modelName.push_back('\0');
    modelName.push_back('\1');
    modelName.append("Model");
    model.AddString(modelName);
    model.AddString("Mesh");
    model.BeginChildren();
    {
        BinaryFbxNodeWriter props{ out, "Properties70" };
        props.BeginChildren();
        {
            BinaryFbxNodeWriter trans{ out, "P" };
            trans.AddString("Lcl Translation");
            trans.AddString("Lcl Translation");
            trans.AddString("");
            trans.AddString("A");
            trans.AddDouble(static_cast<double>(inst) * 100.0);
            trans.AddDouble(0.0);
            trans.AddDouble(0.0);
            trans.Finish();
        }
        props.Finish();
    }
    model.Finish();
}

void WriteBinaryGridFbx(const std::filesystem::path& path,
                        int32_t grid_cells,
                        int32_t instance_count)
{
    const size_t stride = static_cast<size_t>(grid_cells) + 1u;
    const size_t vertCount = stride * stride;
    const size_t quadCount = static_cast<size_t>(grid_cells) * static_cast<size_t>(grid_cells);

    std::vector<double> vertices;
    vertices.reserve(vertCount * 3u);

    for (size_t z = 0u; z < stride; ++z)
    {
        for (size_t x = 0u; x < stride; ++x)
        {
            vertices.push_back(static_cast<double>(x));
            vertices.push_back(0.0);
            vertices.push_back(static_cast<double>(z));
        }
    }

    std::vector<int32_t> polyIndices;
    polyIndices.reserve(quadCount * 4u);

    for (int32_t z = 0; z < grid_cells; ++z)
    {
        for (int32_t x = 0; x < grid_cells; ++x)
        {
            const int32_t i0 = (z * static_cast<int32_t>(stride)) + x;
            const int32_t i1 = i0 + 1;
            const int32_t i2 = i0 + static_cast<int32_t>(stride) + 1;
            const int32_t i3 = i0 + static_cast<int32_t>(stride);
            polyIndices.push_back(i0);
            polyIndices.push_back(i1);
            polyIndices.push_back(i2);
            polyIndices.push_back(~i3);
        }
    }

    std::vector<std::byte> out;
    out.reserve((vertices.size() * sizeof(double)) + (polyIndices.size() * sizeof(int32_t)) + 4096u);

    constexpr std::array<uint8_t, 27> k_Header
    {
        'K', 'a', 'y', 'd', 'a', 'r', 'a', ' ', 'F', 'B', 'X', ' ', 'B', 'i', 'n', 'a', 'r', 'y', ' ', ' ', 0x00u,
        0x1Au, 0x00u,
        0xE8u, 0x1Cu, 0x00u, 0x00u,
    };
    AppendRawBytes(out, k_Header.data(), k_Header.size());

    BinaryFbxNodeWriter objects{ out, "Objects" };
    objects.BeginChildren();
    {
        BinaryFbxNodeWriter geom{ out, "Geometry" };
        geom.AddInt64(100);
        geom.AddString(std::string_view{ "Grid\0\1Geometry", 14u });
        geom.AddString("Mesh");
        geom.BeginChildren();
        {
            BinaryFbxNodeWriter vertsNode{ out, "Vertices" };
            vertsNode.AddDoubleArray(vertices);
            vertsNode.Finish();

            BinaryFbxNodeWriter idxNode{ out, "PolygonVertexIndex" };
            idxNode.AddInt32Array(polyIndices);
            idxNode.Finish();
        }
        geom.Finish();

        for (int32_t inst = 0; inst < instance_count; ++inst)
        {
            AppendGridModelNode(out, inst);
        }
    }
    objects.Finish();

    BinaryFbxNodeWriter conns{ out, "Connections" };
    conns.BeginChildren();

    for (int32_t inst = 0; inst < instance_count; ++inst)
    {
        BinaryFbxNodeWriter cGeom{ out, "C" };
        cGeom.AddString("OO");
        cGeom.AddInt64(100);
        cGeom.AddInt64(200 + static_cast<int64_t>(inst));
        cGeom.Finish();

        BinaryFbxNodeWriter cRoot{ out, "C" };
        cRoot.AddString("OO");
        cRoot.AddInt64(200 + static_cast<int64_t>(inst));
        cRoot.AddInt64(0);
        cRoot.Finish();
    }

    conns.Finish();

    const std::array<std::byte, 13> rootEnd{};
    out.insert(out.end(), rootEnd.begin(), rootEnd.end());
    WriteBinaryFile(path, out);
}

std::vector<std::byte> MakeRawR16Ktx2Header(uint32_t width,
                                            uint32_t height,
                                            uint32_t level_count,
                                            uint32_t supercompression,
                                            uint64_t byte_length,
                                            uint64_t uncompressed_length)
{
    constexpr std::array<uint8_t, 12> k_Magic
    {
        0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    };
    const size_t dataOffset = 80u + 24u;
    std::vector<std::byte> out(dataOffset + static_cast<size_t>(byte_length), std::byte{ 0 });

    const auto putU64 = [&](size_t off, uint64_t v)
    {
        WriteU32LE(out, off, static_cast<uint32_t>(v & 0xFFFFFFFFull));
        WriteU32LE(out, off + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFull));
    };

    for (size_t i = 0u; i < k_Magic.size(); ++i)
    {
        out[i] = static_cast<std::byte>(k_Magic[i]);
    }

    WriteU32LE(out, 12u, 70u);
    WriteU32LE(out, 16u, 2u);
    WriteU32LE(out, 20u, width);
    WriteU32LE(out, 24u, height);
    WriteU32LE(out, 40u, level_count);
    WriteU32LE(out, 44u, supercompression);
    putU64(80u, dataOffset);
    putU64(88u, byte_length);
    putU64(96u, uncompressed_length);
    return out;
}
} // namespace
