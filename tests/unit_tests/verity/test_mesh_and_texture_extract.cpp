#include "ArtifactTable.hpp"
#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "GraphJson.hpp"
#include "ImageDataFormats.hpp"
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
#include "content/Key.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "ufbx.h"
#include "verity/cook/AssetCookRules.hpp"
#include "verity/cook/BasisChannelPack.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/Ktx2Transcoder.hpp"
#include "verity/cook/Ktx2ValidateKind.hpp"
#include "verity/cook/MegapackMeshKind.hpp"
#include "verity/BlobStore.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <optional>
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
               ("dd_mesh_extract_" + std::string{ tag } + "_" + std::to_string(stamp));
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

struct IndependentFbxOracle
{
    int32_t PartCount{ 0 };
    int32_t TriangleCount{ 0 };
};

[[nodiscard]] IndependentFbxOracle CountFbxWithDirectUfbx(const std::filesystem::path& path);
[[nodiscard]] std::vector<std::byte> EncodePngRgba(int32_t width,
                                                   int32_t height,
                                                   std::span<const uint8_t> rgba);
[[nodiscard]] std::vector<std::byte> MakeSyntheticMegapackV3Quad();
[[nodiscard]] std::vector<std::byte> MakeSyntheticTwoNodeMegapackV3(bool duplicate_names);
[[nodiscard]] std::vector<std::byte> MakeRawR16Ktx2(int32_t width,
                                                    int32_t height,
                                                    std::span<const uint16_t> pixels);
[[nodiscard]] std::vector<std::byte> MakeRawR16MipChainKtx2(
    int32_t width,
    int32_t height,
    std::span<const std::vector<uint16_t>> mip_levels,
    bool byte_planes);
[[nodiscard]] std::string MakeUprightQuadFbx();
[[nodiscard]] std::vector<std::byte> MakeUprightMegapackV3Quad();
[[nodiscard]] std::vector<std::byte> RunBasisEncode(cc::Executor& executor,
                                                    foundation::Scheduler& scheduler,
                                                    cc::KindRegistry& kinds,
                                                    cc::SourceTable& sources,
                                                    const std::filesystem::path& temp_dir,
                                                    cc::RecipeTable& recipes,
                                                    const foundation::content::BlobKey& tool_key,
                                                    std::span<const std::byte> png_bytes,
                                                    const vy::cook::BasisEncodeParams& params);
[[nodiscard]] cc::ToolDescription MakeToolDesc(const std::filesystem::path& exe_path);
void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler);
void DrainExecutor(cc::Executor& executor, foundation::Scheduler& scheduler);
} // namespace

TEST(MeshAndTextureExtractTest, FbxExtractMatchesDirectUfbxOracleOnMultiMaterialAndNestedFixtures)
{
    const std::array<std::string_view, 3> fixtures
    {
        "blender_suzanne_multimaterial_7400_binary.fbx",
        "blender_279_nested_meshes_7400_binary.fbx",
        "max_pbr_metal_rough_material_7700_ascii.fbx",
    };

    TempDirGuard temp{ "fbx_oracle" };
    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto importerKey = tools.Add(MakeToolDesc(VERITY_MESH_IMPORTER_PATH));
    ASSERT_TRUE(importerKey.has_value());
    const auto crashToolKey = tools.Add(MakeToolDesc(VERITY_CRASH_TOOL_PATH));
    ASSERT_TRUE(crashToolKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    for (const std::string_view fixtureName : fixtures)
    {
        const std::filesystem::path fbxPath = std::filesystem::path{ VERITY_UFBX_DATA_DIR } / fixtureName;
        ASSERT_TRUE(std::filesystem::exists(fbxPath)) << fbxPath.string();

        const IndependentFbxOracle oracle = CountFbxWithDirectUfbx(fbxPath);
        ASSERT_GT(oracle.PartCount, 0);
        ASSERT_GT(oracle.TriangleCount, 0);

        const auto srcKey = sources.Add(fbxPath);
        ASSERT_TRUE(srcKey.has_value());

        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(*importerKey));
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                  .Params = cc::ParamsBox::Make(vy::cook::FbxMeshExtractParams{}),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Importer" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value()) << fixtureName;
        const cc::RecipeId extractId = ingested->NodeRecipes[2];

        cc::Root root{ executor };
        root.Retarget(extractId, cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded) << fixtureName;

        const auto taken = root.Take();
        ASSERT_TRUE(taken.has_value()) << fixtureName;
        ASSERT_EQ(taken->Outputs.size(), 1u);

        const auto decoded = vy::cook::ReadCanonicalMesh(taken->Outputs[0].ReadBytes());
        ASSERT_TRUE(decoded.has_value()) << fixtureName;
        EXPECT_EQ(std::ssize(decoded->Parts), oracle.PartCount) << fixtureName;
        EXPECT_EQ(static_cast<int32_t>(decoded->Indices.size() / 3u), oracle.TriangleCount) << fixtureName;
        EXPECT_EQ(vy::cook::ValidateCanonicalMesh(*decoded), vy::cook::CanonicalMeshError::Success);
    }

    DrainExecutor(executor, scheduler);
}

TEST(MeshAndTextureExtractTest, CrashingFbxImporterTripsBrokenKindsAndRecoversOnReset)
{
    TempDirGuard temp{ "fbx_crash" };
    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto importerKey = tools.Add(MakeToolDesc(VERITY_MESH_IMPORTER_PATH));
    ASSERT_TRUE(importerKey.has_value());
    const auto crashToolKey = tools.Add(MakeToolDesc(VERITY_CRASH_TOOL_PATH));
    ASSERT_TRUE(crashToolKey.has_value());

    const std::filesystem::path fbxPath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const auto srcKey = sources.Add(fbxPath);
    ASSERT_TRUE(srcKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    for (int32_t crashAttempt = 0; crashAttempt < 3; ++crashAttempt)
    {
        vy::cook::FbxMeshExtractParams crashParams{};
        crashParams.UnitScaleMeters = 1.0f + (0.01f * static_cast<float>(crashAttempt));

        cc::AuthoredGraph crashGraph;
        crashGraph.Nodes.push_back(cc::MakeToolNode(*crashToolKey));
        crashGraph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        crashGraph.Nodes.push_back(cc::AuthoredNode
                                   {
                                       .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                       .Params = cc::ParamsBox::Make(crashParams),
                                   });
        crashGraph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Importer" });
        crashGraph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

        const auto ingested = cc::Ingest(crashGraph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Failed);
    }

    const std::optional<cc::KindId> extractKindId = kinds.Find(vy::cook::FbxMeshExtractKind::Name);
    ASSERT_TRUE(extractKindId.has_value());
    const std::vector<cc::KindId> broken = executor.BrokenKinds();
    ASSERT_NE(std::ranges::find(broken, *extractKindId), broken.end());

    executor.ResetBrokenKind(*extractKindId);
    EXPECT_TRUE(executor.BrokenKinds().empty());

    cc::AuthoredGraph okGraph;
    okGraph.Nodes.push_back(cc::MakeToolNode(*importerKey));
    okGraph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    okGraph.Nodes.push_back(cc::AuthoredNode
                            {
                                .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                .Params = cc::ParamsBox::Make(vy::cook::FbxMeshExtractParams{}),
                            });
    okGraph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Importer" });
    okGraph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

    const auto okIngested = cc::Ingest(okGraph, kinds, recipes);
    ASSERT_TRUE(okIngested.has_value());

    {
        cc::Root okRoot{ executor };
        okRoot.Retarget(okIngested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(okRoot, scheduler);
        EXPECT_EQ(okRoot.View().State, cc::TargetState::Succeeded);
    }

    DrainExecutor(executor, scheduler);
}

TEST(MeshAndTextureExtractTest, PngDecodeToKtx2AndTranscodeMatchesSyntheticOracleWithinRmse)
{
    TempDirGuard temp{ "ktx2_rmse" };
    constexpr int32_t k_Size = 32;
    std::vector<uint8_t> rgba(static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size) * 4u);

    for (int32_t y = 0; y < k_Size; ++y)
    {
        for (int32_t x = 0; x < k_Size; ++x)
        {
            const size_t idx =
                ((static_cast<size_t>(y) * static_cast<size_t>(k_Size)) + static_cast<size_t>(x)) * 4u;
            rgba[idx] = static_cast<uint8_t>((x * 255) / (k_Size - 1));
            rgba[idx + 1u] = static_cast<uint8_t>((y * 255) / (k_Size - 1));
            rgba[idx + 2u] = 128u;
            rgba[idx + 3u] = 255u;
        }
    }

    const std::vector<std::byte> pngBytes = EncodePngRgba(k_Size, k_Size, rgba);
    ASSERT_FALSE(pngBytes.empty());

    const std::filesystem::path pngPath = temp.Path / "grad.png";
    {
        std::ofstream out{ pngPath, std::ios::binary | std::ios::trunc };
        out.write(reinterpret_cast<const char*>(pngBytes.data()), static_cast<std::streamsize>(pngBytes.size()));
    }

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto srcKey = sources.Add(pngPath);
    const auto encoderKey = tools.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(srcKey.has_value());
    ASSERT_TRUE(encoderKey.has_value());

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    graph.Nodes.push_back(cc::MakeToolNode(*encoderKey));

    vy::cook::BasisEncodeParams encParams{};
    encParams.Mode = vy::cook::BasisLayerMode::ColorSrgb;
    encParams.InputFormat = vy::cook::BasisInputFormat::Png;
    encParams.PackLevel = 1u;
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                              .Params = cc::ParamsBox::Make(encParams),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Tool", 2u, "Encoder" });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Contents", 2u, "Source" });

    cc::RecipeTable recipes;
    const auto ingested = cc::Ingest(graph, kinds, recipes);
    ASSERT_TRUE(ingested.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    std::vector<std::byte> ktx2Copy;
    {
        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);

        const auto taken = root.Take();
        ASSERT_TRUE(taken.has_value());
        ASSERT_EQ(taken->Outputs.size(), 1u);
        const std::span<const std::byte> bytes = taken->Outputs[0].ReadBytes();
        ktx2Copy.assign(bytes.begin(), bytes.end());
    }

    DrainExecutor(executor, scheduler);

    const auto bc7 = vy::cook::TranscodeKtx2ToGpuBlocks(ktx2Copy, vy::cook::TranscodeTargetFormat::Bc7Srgb);
    ASSERT_TRUE(bc7.has_value());
    EXPECT_EQ(bc7->Width, k_Size);
    EXPECT_EQ(bc7->Height, k_Size);
    EXPECT_EQ(bc7->ComponentFormat, ImageComponentFormats::BC7);
    EXPECT_TRUE(bc7->IsSrgb);
    ASSERT_GE(bc7->Mips.size(), 5u);
    EXPECT_EQ(bc7->Mips[0].Bytes.size(), static_cast<size_t>((k_Size / 4) * (k_Size / 4) * 16));

    const auto rgbaDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(ktx2Copy, vy::cook::TranscodeTargetFormat::Rgba8Srgb);
    ASSERT_TRUE(rgbaDecoded.has_value());
    ASSERT_EQ(rgbaDecoded->Mips[0].Bytes.size(), rgba.size());

    double sqErr = 0.0;

    for (size_t i = 0u; i < rgba.size(); ++i)
    {
        const double diff =
            static_cast<double>(static_cast<uint8_t>(rgbaDecoded->Mips[0].Bytes[i])) -
            static_cast<double>(rgba[i]);
        sqErr += (diff * diff);
    }

    const double rmse = std::sqrt(sqErr / static_cast<double>(rgba.size()));
    EXPECT_LT(rmse, 4.0);

    const std::array<uint16_t, 16> rawHeights
    {
        0u, 4096u, 8192u, 12288u,
        16384u, 20480u, 24576u, 28672u,
        32768u, 36864u, 40960u, 45056u,
        49152u, 53248u, 57344u, 65535u,
    };
    const std::vector<std::byte> r16Ktx2 = MakeRawR16Ktx2(4, 4, rawHeights);
    const auto r16Decoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(r16Ktx2, vy::cook::TranscodeTargetFormat::R16Unorm);
    ASSERT_TRUE(r16Decoded.has_value());
    EXPECT_EQ(r16Decoded->ComponentFormat, ImageComponentFormats::R16);
    ASSERT_EQ(r16Decoded->Mips.size(), 1u);
    ASSERT_EQ(r16Decoded->Mips[0].Bytes.size(), rawHeights.size() * sizeof(uint16_t));
    EXPECT_EQ(std::memcmp(r16Decoded->Mips[0].Bytes.data(),
                          rawHeights.data(),
                          rawHeights.size() * sizeof(uint16_t)),
              0);
}

TEST(MeshAndTextureExtractTest, R16BytePlanesDecodesIdenticallyToInterleavedAcrossAllMips)
{
    // Synthetic multi-mip ramp (8x4 -> 4x2 -> 2x1 -> 1x1) stored in both interleaved LE and
    // high-byte-then-low-byte plane layouts.
    const std::vector<std::vector<uint16_t>> mips
    {
        {
            0x0001u, 0x0123u, 0x1234u, 0x2345u, 0x3456u, 0x4567u, 0x5678u, 0x6789u,
            0x789Au, 0x89ABu, 0x9ABCu, 0xABCDu, 0xBCDEu, 0xCDEFu, 0xDEF0u, 0xEFFFu,
            0x0204u, 0x1315u, 0x2426u, 0x3537u, 0x4648u, 0x5759u, 0x686Au, 0x797Bu,
            0x8A8Cu, 0x9B9Du, 0xACAEu, 0xBDBFu, 0xCED0u, 0xDFE1u, 0xE0F2u, 0xFFFFu,
        },
        {
            0x0010u, 0x2030u, 0x4050u, 0x6070u,
            0x8090u, 0xA0B0u, 0xC0D0u, 0xE0FFu,
        },
        {
            0x3344u, 0xCCDDu,
        },
        {
            0x7F81u,
        },
    };

    const std::vector<std::byte> interleavedKtx2 = MakeRawR16MipChainKtx2(8, 4, mips, false);
    const std::vector<std::byte> bytePlanesKtx2 = MakeRawR16MipChainKtx2(8, 4, mips, true);

    const auto interleavedDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(interleavedKtx2, vy::cook::TranscodeTargetFormat::R16Unorm);
    const auto planesDecoded = vy::cook::DecodeR16BytePlanesKtx2(bytePlanesKtx2);

    ASSERT_TRUE(interleavedDecoded.has_value());
    ASSERT_TRUE(planesDecoded.has_value());
    EXPECT_EQ(planesDecoded->Width, interleavedDecoded->Width);
    EXPECT_EQ(planesDecoded->Height, interleavedDecoded->Height);
    EXPECT_EQ(planesDecoded->Format, vy::cook::TranscodeTargetFormat::R16Unorm);
    EXPECT_EQ(planesDecoded->ComponentFormat, ImageComponentFormats::R16);
    EXPECT_EQ(planesDecoded->DataType, ImageDataType::UNorm);
    EXPECT_FALSE(planesDecoded->IsSrgb);
    ASSERT_EQ(planesDecoded->Mips.size(), mips.size());
    ASSERT_EQ(interleavedDecoded->Mips.size(), mips.size());

    for (size_t level = 0u; level < mips.size(); ++level)
    {
        EXPECT_EQ(planesDecoded->Mips[level].Width, interleavedDecoded->Mips[level].Width) << level;
        EXPECT_EQ(planesDecoded->Mips[level].Height, interleavedDecoded->Mips[level].Height) << level;
        EXPECT_EQ(planesDecoded->Mips[level].RowPitchBytes,
                  interleavedDecoded->Mips[level].RowPitchBytes)
            << level;
        EXPECT_EQ(planesDecoded->Mips[level].Bytes, interleavedDecoded->Mips[level].Bytes) << level;
    }
}

TEST(MeshAndTextureExtractTest, Ktx2ValidateNormalizesR16BytePlanesIdenticallyToR16)
{
    TempDirGuard temp{ "ktx2_validate_r16_planes" };

    const std::vector<std::vector<uint16_t>> mips
    {
        {
            0x0001u, 0x0123u, 0x1234u, 0x2345u, 0x3456u, 0x4567u, 0x5678u, 0x6789u,
            0x789Au, 0x89ABu, 0x9ABCu, 0xABCDu, 0xBCDEu, 0xCDEFu, 0xDEF0u, 0xEFFFu,
            0x0204u, 0x1315u, 0x2426u, 0x3537u, 0x4648u, 0x5759u, 0x686Au, 0x797Bu,
            0x8A8Cu, 0x9B9Du, 0xACAEu, 0xBDBFu, 0xCED0u, 0xDFE1u, 0xE0F2u, 0xFFFFu,
        },
        {
            0x0010u, 0x2030u, 0x4050u, 0x6070u,
            0x8090u, 0xA0B0u, 0xC0D0u, 0xE0FFu,
        },
        {
            0x3344u, 0xCCDDu,
        },
        {
            0x7F81u,
        },
    };

    const std::vector<std::byte> interleavedKtx2 = MakeRawR16MipChainKtx2(8, 4, mips, false);
    const std::vector<std::byte> bytePlanesKtx2 = MakeRawR16MipChainKtx2(8, 4, mips, true);

    const std::filesystem::path r16Path = temp.Path / "ramp_r16.ktx2";
    const std::filesystem::path planesPath = temp.Path / "ramp_planes.ktx2";
    {
        std::ofstream f{ r16Path, std::ios::binary | std::ios::trunc };
        f.write(reinterpret_cast<const char*>(interleavedKtx2.data()),
                static_cast<std::streamsize>(interleavedKtx2.size()));
    }
    {
        std::ofstream f{ planesPath, std::ios::binary | std::ios::trunc };
        f.write(reinterpret_cast<const char*>(bytePlanesKtx2.data()),
                static_cast<std::streamsize>(bytePlanesKtx2.size()));
    }

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::Ktx2ValidateKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    const auto r16Key = sources.Add(r16Path);
    const auto planesKey = sources.Add(planesPath);
    ASSERT_TRUE(r16Key.has_value());
    ASSERT_TRUE(planesKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);

    const auto runValidate = [&](foundation::content::BlobKey key,
                                 asset::TextureSourceFormat fmt) -> std::vector<std::byte>
    {
        vy::cook::Ktx2ValidateParams params{};
        params.SourceFormat = fmt;
        params.ColorSpace = asset::TextureColorSpace::Linear;

        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeSourceNode(key));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::Ktx2ValidateKind::Name },
                                  .Params = cc::ParamsBox::Make(params),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Contents", 1u, "Source" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        EXPECT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[1], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);

        const auto taken = root.Take();
        EXPECT_TRUE(taken.has_value());
        const std::span<const std::byte> out = taken->Outputs[0].ReadBytes();
        return std::vector<std::byte>{ out.begin(), out.end() };
    };

    const std::vector<std::byte> cookedR16 = runValidate(*r16Key, asset::TextureSourceFormat::Ktx2R16);
    const std::vector<std::byte> cookedPlanes =
        runValidate(*planesKey, asset::TextureSourceFormat::Ktx2R16BytePlanes);
    DrainExecutor(executor, scheduler);

    // Both cooked outputs must decode identically through the standard R16Unorm path.
    const auto decodedR16 =
        vy::cook::TranscodeKtx2ToGpuBlocks(cookedR16, vy::cook::TranscodeTargetFormat::R16Unorm);
    const auto decodedPlanes =
        vy::cook::TranscodeKtx2ToGpuBlocks(cookedPlanes, vy::cook::TranscodeTargetFormat::R16Unorm);
    ASSERT_TRUE(decodedR16.has_value());
    ASSERT_TRUE(decodedPlanes.has_value());
    ASSERT_EQ(decodedR16->Mips.size(), mips.size());
    ASSERT_EQ(decodedPlanes->Mips.size(), mips.size());

    for (size_t level = 0u; level < mips.size(); ++level)
    {
        EXPECT_EQ(decodedPlanes->Mips[level].Bytes, decodedR16->Mips[level].Bytes) << level;
    }

    // RamBytes must account for decode memory on Ktx2R16BytePlanes.
    cc::ArtifactTable table;
    cc::Artifact art{};
    art.Kind = cc::ArtifactKind::CpuBytes;
    art.Bytes = bytePlanesKtx2;
    const cc::ArtifactRef artRef = table.Add(std::move(art));
    const std::array<cc::ArtifactRef, 1> refs{ artRef };
    const cc::Inputs in{ table, refs };
    vy::cook::Ktx2ValidateParams pR16{};
    pR16.SourceFormat = asset::TextureSourceFormat::Ktx2R16;
    vy::cook::Ktx2ValidateParams pPlanes{};
    pPlanes.SourceFormat = asset::TextureSourceFormat::Ktx2R16BytePlanes;
    EXPECT_GT(vy::cook::Ktx2ValidateKind::RamBytes(pPlanes, in),
              vy::cook::Ktx2ValidateKind::RamBytes(pR16, in));
    table.Release(artRef);
}

TEST(MeshAndTextureExtractTest, MegapackMeshV3FilteredNodeSubtractsTranslationOnly)
{
    const std::vector<std::byte> v3Bytes = MakeSyntheticTwoNodeMegapackV3(false);
    constexpr float k_Scale = 0.01f;

    // Unfiltered import leaves NodeB at its baked world-space position around (5, 0, 0).
    const auto unfiltered = vy::cook::DecodeMegapackMeshV3(v3Bytes, "", k_Scale);
    ASSERT_TRUE(unfiltered.has_value());
    ASSERT_EQ(unfiltered->Parts.size(), 2u);
    EXPECT_EQ(unfiltered->Parts[1].NodeName, "Plant_B");
    EXPECT_NEAR(unfiltered->Vertices[static_cast<size_t>(unfiltered->Parts[1].VertexOffset)].Position.x,
                5.0f * k_Scale,
                1.0e-5f);
    EXPECT_NEAR(unfiltered->Vertices[static_cast<size_t>(unfiltered->Parts[1].VertexOffset)].Position.y,
                0.0f,
                1.0e-5f);
    EXPECT_NEAR(unfiltered->Vertices[static_cast<size_t>(unfiltered->Parts[1].VertexOffset)].Position.z,
                0.0f,
                1.0e-5f);

    // Filtered import subtracts NodeToWorld[9..11] before unit scale and preserves authored orientation.
    const auto filtered = vy::cook::DecodeMegapackMeshV3(v3Bytes, "Plant_B", k_Scale);
    ASSERT_TRUE(filtered.has_value());
    ASSERT_EQ(filtered->Parts.size(), 1u);
    EXPECT_EQ(filtered->Parts[0].NodeName, "Plant_B");
    ASSERT_EQ(filtered->Vertices.size(), 3u);

    // First vertex was at (5, 0, 0) -> (0, 0, 0).
    EXPECT_NEAR(filtered->Vertices[0].Position.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[0].Position.y, 0.0f, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[0].Position.z, 0.0f, 1.0e-5f);

    // Second vertex was baked upright at (5, 2, 0) -> (0, 2 * scale, 0) (not rotated onto its side).
    EXPECT_NEAR(filtered->Vertices[1].Position.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[1].Position.y, 2.0f * k_Scale, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[1].Position.z, 0.0f, 1.0e-5f);

    // Authored normal (0, 0, 1) must stay (0, 0, 1), NOT un-rotated by NodeToWorld's 90-deg X rotation.
    EXPECT_NEAR(filtered->Vertices[0].Normal.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[0].Normal.y, 0.0f, 1.0e-5f);
    EXPECT_NEAR(filtered->Vertices[0].Normal.z, 1.0f, 1.0e-5f);

    // Duplicate node names matching SourceNodeFilter return an explicit error.
    const std::vector<std::byte> dupBytes = MakeSyntheticTwoNodeMegapackV3(true);
    const auto dupErr = vy::cook::DecodeMegapackMeshV3(dupBytes, "Plant_A", k_Scale);
    ASSERT_FALSE(dupErr.has_value());
    EXPECT_EQ(dupErr.error(), vy::cook::MegapackMeshError::AmbiguousNodeFilter);
}

TEST(MeshAndTextureExtractTest, MegapackMeshV3DecodesExactLod0ClustersAndSimdTangentsMatchAnalyticBasis)
{
    const std::vector<std::byte> v3Bytes = MakeSyntheticMegapackV3Quad();
    const auto decoded = vy::cook::DecodeMegapackMeshV3(v3Bytes, "", 1.0f);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->Parts.size(), 1u);
    EXPECT_EQ(decoded->Parts[0].NodeName, "Rock_Var1");
    EXPECT_EQ(decoded->Parts[0].MaterialSlotName, "M_Rock");
    EXPECT_EQ(decoded->Vertices.size(), 4u);
    EXPECT_EQ(decoded->Indices.size(), 6u);

    std::vector<vy::cook::CanonicalVertex> verts(12);
    std::vector<uint32_t> indices;

    for (int32_t i = 0; i < 12; ++i)
    {
        const int32_t col = i % 4;
        const int32_t row = i / 4;
        const float fx = static_cast<float>(col);
        const float fz = static_cast<float>(row);
        verts[static_cast<size_t>(i)].Position = math::Float3{ fx, 0.0f, fz };
        verts[static_cast<size_t>(i)].Normal = math::Float3{ 0.0f, 1.0f, 0.0f };
        verts[static_cast<size_t>(i)].Tangent = math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
        verts[static_cast<size_t>(i)].Uv0 = math::Float2{ fx * 0.25f, fz * 0.25f };
    }

    verts[0].Tangent = math::Float4{ 0.0f, 0.0f, 1.0f, -1.0f };

    for (int32_t r = 0; r < 2; ++r)
    {
        for (int32_t c = 0; c < 3; ++c)
        {
            const uint32_t v0 = static_cast<uint32_t>((r * 4) + c);
            const uint32_t v1 = v0 + 1u;
            const uint32_t v2 = v0 + 4u;
            const uint32_t v3 = v2 + 1u;
            indices.insert(indices.end(), { v0, v2, v1, v1, v2, v3 });
        }
    }

    vy::cook::ComputeMissingTangentsSimd(verts, indices);

    EXPECT_NEAR(verts[0].Tangent.z, 1.0f, 1.0e-5f);
    EXPECT_NEAR(verts[0].Tangent.w, -1.0f, 1.0e-5f);

    for (size_t i = 1u; i < verts.size(); ++i)
    {
        const math::Vector n = math::ToVector(verts[i].Normal);
        const math::Vector t = math::ToVector(math::Float3{ verts[i].Tangent.x,
                                                            verts[i].Tangent.y,
                                                            verts[i].Tangent.z });
        EXPECT_NEAR(t.Length<3>(), 1.0f, 1.0e-5f);
        EXPECT_NEAR(n.Dot<3>(t), 0.0f, 1.0e-5f);
        EXPECT_NEAR(verts[i].Tangent.x, 1.0f, 1.0e-5f);
        EXPECT_NEAR(std::fabs(verts[i].Tangent.w), 1.0f, 1.0e-5f);
    }
}

TEST(MeshAndTextureExtractTest, QuadUvAndNormalConventionAgreeAcrossFbxMegapackOpenGlAndDirectX)
{
    TempDirGuard temp{ "uv_normal_convention" };

    const std::filesystem::path fbxPath = temp.Path / "upright_quad.fbx";
    const std::string fbxText = MakeUprightQuadFbx();
    {
        std::ofstream fbxFile{ fbxPath, std::ios::binary | std::ios::trunc };
        ASSERT_TRUE(fbxFile.is_open());
        fbxFile.write(fbxText.data(), static_cast<std::streamsize>(fbxText.size()));
    }

    const std::vector<std::byte> megapackBytes = MakeUprightMegapackV3Quad();
    const auto megapackMesh = vy::cook::DecodeMegapackMeshV3(megapackBytes, "", 1.0f);
    ASSERT_TRUE(megapackMesh.has_value());
    ASSERT_EQ(megapackMesh->Vertices.size(), 4u);

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::FbxMeshExtractKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    const auto fbxKey = sources.Add(fbxPath);
    ASSERT_TRUE(fbxKey.has_value());

    cc::ToolTable tools;
    const auto importerTool = tools.Add(MakeToolDesc(std::filesystem::path{ VERITY_MESH_IMPORTER_PATH }));
    const auto encoderTool = tools.Add(MakeToolDesc(std::filesystem::path{ VERITY_BASIS_ENCODER_PATH }));
    ASSERT_TRUE(importerTool.has_value());
    ASSERT_TRUE(encoderTool.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    vy::cook::CanonicalMesh fbxMesh{};
    {
        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(*importerTool));
        graph.Nodes.push_back(cc::MakeSourceNode(*fbxKey));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                  .Params = cc::ParamsBox::Make(vy::cook::FbxMeshExtractParams{ .KeepTangents = true }),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Importer" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);

        const auto taken = root.Take();
        ASSERT_TRUE(taken.has_value());
        ASSERT_EQ(taken->Outputs.size(), 1u);
        const auto decoded = vy::cook::ReadCanonicalMesh(taken->Outputs[0].ReadBytes());
        ASSERT_TRUE(decoded.has_value());
        fbxMesh = *decoded;
    }

    ASSERT_EQ(fbxMesh.Vertices.size(), 4u);

    const auto checkImportedQuad = [](const vy::cook::CanonicalMesh& mesh)
    {
        for (const vy::cook::CanonicalVertex& v : mesh.Vertices)
        {
            const float expectedV = (v.Position.z < 0.5f) ? 0.0f : 1.0f;
            EXPECT_NEAR(v.Uv0.y, expectedV, 1.0e-5f);
            EXPECT_NEAR(v.Normal.x, 0.0f, 1.0e-5f);
            EXPECT_NEAR(v.Normal.y, 1.0f, 1.0e-5f);
            EXPECT_NEAR(v.Normal.z, 0.0f, 1.0e-5f);
            EXPECT_NEAR(v.Tangent.x, 1.0f, 1.0e-5f);
            EXPECT_NEAR(v.Tangent.y, 0.0f, 1.0e-5f);
            EXPECT_NEAR(v.Tangent.z, 0.0f, 1.0e-5f);
            EXPECT_NEAR(v.Tangent.w, -1.0f, 1.0e-5f);

            const math::Vector n = math::ToVector(v.Normal);
            const math::Vector t = math::ToVector(math::Float3{ v.Tangent.x, v.Tangent.y, v.Tangent.z });
            const math::Float3 b = math::FromVector(n.Cross(t) * v.Tangent.w);
            EXPECT_NEAR(b.x, 0.0f, 1.0e-5f);
            EXPECT_NEAR(b.y, 0.0f, 1.0e-5f);
            EXPECT_NEAR(b.z, 1.0f, 1.0e-5f);
        }
    };

    checkImportedQuad(fbxMesh);
    checkImportedQuad(*megapackMesh);

    constexpr int32_t k_Size = 16;
    std::vector<uint8_t> colorRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);

    for (int32_t row = 0; row < k_Size; ++row)
    {
        const bool isTop = (row < (k_Size / 2));

        for (int32_t col = 0; col < k_Size; ++col)
        {
            const size_t idx = static_cast<size_t>(((row * k_Size) + col) * 4);
            colorRgba[idx] = isTop ? 255u : 0u;
            colorRgba[idx + 1u] = 0u;
            colorRgba[idx + 2u] = isTop ? 0u : 255u;
            colorRgba[idx + 3u] = 255u;
        }
    }

    const std::vector<std::byte> colorPng = EncodePngRgba(k_Size, k_Size, colorRgba);
    ASSERT_FALSE(colorPng.empty());
    const vy::cook::BasisEncodeParams colorParams
    {
        .Mode = vy::cook::BasisLayerMode::ColorSrgb,
        .InputFormat = vy::cook::BasisInputFormat::Png,
        .PackLevel = 2,
        .MaxResolution = 64,
        .WrapMips = false,
    };
    const std::vector<std::byte> colorKtx2 =
        RunBasisEncode(executor, scheduler, kinds, sources, temp.Path, recipes, *encoderTool, colorPng, colorParams);
    ASSERT_FALSE(colorKtx2.empty());
    const auto colorDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(colorKtx2, vy::cook::TranscodeTargetFormat::Rgba8Srgb);
    ASSERT_TRUE(colorDecoded.has_value());

    const auto samplePixel = [](const vy::cook::TranscodedTexture& tex,
                                const math::Float2& uv) -> std::array<uint8_t, 4>
    {
        const int32_t px = std::clamp(static_cast<int32_t>(uv.x * static_cast<float>(tex.Width - 1)), 0, tex.Width - 1);
        const int32_t py = std::clamp(static_cast<int32_t>(uv.y * static_cast<float>(tex.Height - 1)), 0, tex.Height - 1);
        const size_t off = static_cast<size_t>(((py * tex.Width) + px) * 4);
        return std::array<uint8_t, 4>
        {
            static_cast<uint8_t>(tex.Mips[0].Bytes[off]),
            static_cast<uint8_t>(tex.Mips[0].Bytes[off + 1u]),
            static_cast<uint8_t>(tex.Mips[0].Bytes[off + 2u]),
            static_cast<uint8_t>(tex.Mips[0].Bytes[off + 3u]),
        };
    };

    for (const vy::cook::CanonicalMesh* meshPtr : std::array<const vy::cook::CanonicalMesh*, 2>{ &fbxMesh, &(*megapackMesh) })
    {
        for (const vy::cook::CanonicalVertex& v : meshPtr->Vertices)
        {
            const std::array<uint8_t, 4> px = samplePixel(*colorDecoded, v.Uv0);

            if (v.Position.z < 0.5f)
            {
                EXPECT_GT(px[0], 220u);
                EXPECT_LT(px[2], 35u);
            }
            else
            {
                EXPECT_LT(px[0], 35u);
                EXPECT_GT(px[2], 220u);
            }
        }
    }

    std::vector<uint8_t> dxNormalRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);
    std::vector<uint8_t> glNormalRgba(static_cast<size_t>(k_Size * k_Size * 4), 255u);
    std::vector<math::Float3> analyticWorldNormals(static_cast<size_t>(k_Size * k_Size));
    const float center = 0.5f * static_cast<float>(k_Size - 1);

    for (int32_t row = 0; row < k_Size; ++row)
    {
        for (int32_t col = 0; col < k_Size; ++col)
        {
            const float dx = (static_cast<float>(col) - center) / center;
            const float dy = (static_cast<float>(row) - center) / center;
            const float falloff = std::exp(-((dx * dx) + (dy * dy)) * 3.0f);
            const math::Vector unnormN{ dx * falloff * 0.7f, 1.0f, dy * falloff * 0.7f, 0.0f };
            const math::Vector rawN = unnormN * (1.0f / unnormN.Length<3>());
            const math::Float3 n3 = math::FromVector(rawN);
            const size_t pixelIdx = static_cast<size_t>((row * k_Size) + col);
            analyticWorldNormals[pixelIdx] = n3;

            const auto toUnorm8 = [](float v) noexcept -> uint8_t
            {
                return static_cast<uint8_t>(std::clamp(std::lround(((v * 0.5f) + 0.5f) * 255.0f), 0l, 255l));
            };

            const uint8_t rx = toUnorm8(n3.x);
            const uint8_t gyDx = toUnorm8(n3.z);
            const uint8_t gyGl = static_cast<uint8_t>(255u - gyDx);
            const uint8_t bz = toUnorm8(n3.y);
            const size_t off = pixelIdx * 4u;

            dxNormalRgba[off] = rx;
            dxNormalRgba[off + 1u] = gyDx;
            dxNormalRgba[off + 2u] = bz;
            dxNormalRgba[off + 3u] = 255u;

            glNormalRgba[off] = rx;
            glNormalRgba[off + 1u] = gyGl;
            glNormalRgba[off + 2u] = bz;
            glNormalRgba[off + 3u] = 255u;
        }
    }

    const std::vector<std::byte> dxNormalPng = EncodePngRgba(k_Size, k_Size, dxNormalRgba);
    const std::vector<std::byte> glNormalPng = EncodePngRgba(k_Size, k_Size, glNormalRgba);
    ASSERT_FALSE(dxNormalPng.empty());
    ASSERT_FALSE(glNormalPng.empty());

    const vy::cook::BasisEncodeParams dxParams
    {
        .Mode = vy::cook::BasisLayerMode::NormalBc5,
        .InputFormat = vy::cook::BasisInputFormat::Png,
        .PackLevel = 2,
        .MaxResolution = 64,
        .WrapMips = false,
    };
    vy::cook::BasisEncodeParams glParams
    {
        .Mode = vy::cook::BasisLayerMode::NormalBc5,
        .InputFormat = vy::cook::BasisInputFormat::Png,
        .PackLevel = 2,
        .MaxResolution = 64,
        .WrapMips = false,
    };
    glParams.PackG.Invert = true;

    const std::vector<std::byte> dxKtx2 =
        RunBasisEncode(executor, scheduler, kinds, sources, temp.Path, recipes, *encoderTool, dxNormalPng, dxParams);
    const std::vector<std::byte> glKtx2 =
        RunBasisEncode(executor, scheduler, kinds, sources, temp.Path, recipes, *encoderTool, glNormalPng, glParams);
    ASSERT_FALSE(dxKtx2.empty());
    ASSERT_FALSE(glKtx2.empty());

    const auto dxDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(dxKtx2, vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    const auto glDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(glKtx2, vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    ASSERT_TRUE(dxDecoded.has_value());
    ASSERT_TRUE(glDecoded.has_value());

    const auto computeWorldNormal = [](const vy::cook::CanonicalVertex& v,
                                       const vy::cook::TranscodedTexture& tex,
                                       int32_t col,
                                       int32_t row) -> math::Float3
    {
        const size_t off = static_cast<size_t>(((row * tex.Width) + col) * 4);
        const float nx = ((static_cast<float>(static_cast<uint8_t>(tex.Mips[0].Bytes[off])) / 255.0f) * 2.0f) - 1.0f;
        const float ny = ((static_cast<float>(static_cast<uint8_t>(tex.Mips[0].Bytes[off + 3u])) / 255.0f) * 2.0f) - 1.0f;
        const float nz = std::sqrt(std::max(0.0f, 1.0f - (nx * nx) - (ny * ny)));

        const math::Vector n = math::ToVector(v.Normal);
        const math::Vector t = math::ToVector(math::Float3{ v.Tangent.x, v.Tangent.y, v.Tangent.z });
        const math::Vector b = n.Cross(t) * v.Tangent.w;
        const math::Vector unnormWorld = (t * nx) + (b * ny) + (n * nz);
        return math::FromVector(unnormWorld * (1.0f / unnormWorld.Length<3>()));
    };

    constexpr float k_QuantizationTolerance = 0.03f;

    for (const vy::cook::CanonicalMesh* meshPtr : std::array<const vy::cook::CanonicalMesh*, 2>{ &fbxMesh, &(*megapackMesh) })
    {
        const vy::cook::CanonicalVertex& basisVert = meshPtr->Vertices[0];

        for (const vy::cook::TranscodedTexture* texPtr : std::array<const vy::cook::TranscodedTexture*, 2>{ &(*dxDecoded), &(*glDecoded) })
        {
            for (int32_t row = 0; row < k_Size; ++row)
            {
                for (int32_t col = 0; col < k_Size; ++col)
                {
                    const math::Float3 actual = computeWorldNormal(basisVert, *texPtr, col, row);
                    const math::Float3 expected = analyticWorldNormals[static_cast<size_t>((row * k_Size) + col)];
                    EXPECT_NEAR(actual.x, expected.x, k_QuantizationTolerance);
                    EXPECT_NEAR(actual.y, expected.y, k_QuantizationTolerance);
                    EXPECT_NEAR(actual.z, expected.z, k_QuantizationTolerance);
                }
            }

            const math::Float3 topSlope = computeWorldNormal(basisVert, *texPtr, 8, 4);
            const math::Float3 bottomSlope = computeWorldNormal(basisVert, *texPtr, 8, 11);
            const math::Float3 leftSlope = computeWorldNormal(basisVert, *texPtr, 4, 8);
            const math::Float3 rightSlope = computeWorldNormal(basisVert, *texPtr, 11, 8);
            EXPECT_LT(topSlope.z, -0.1f);
            EXPECT_GT(bottomSlope.z, 0.1f);
            EXPECT_LT(leftSlope.x, -0.1f);
            EXPECT_GT(rightSlope.x, 0.1f);
        }
    }

    DrainExecutor(executor, scheduler);
}

namespace
{
IndependentFbxOracle CountFbxWithDirectUfbx(const std::filesystem::path& path)
{
    ufbx_load_opts opts{};
    opts.target_axes = ufbx_axes_right_handed_y_up;
    opts.target_unit_meters = 1.0;
    opts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    opts.ignore_animation = true;

    ufbx_error err{};
    ufbx_scene* scene = ufbx_load_file(path.string().c_str(), &opts, &err);

    if (scene == nullptr)
    {
        return {};
    }

    IndependentFbxOracle oracle{};

    for (size_t n = 0u; n < scene->nodes.count; ++n)
    {
        const ufbx_node* node = scene->nodes.data[n];

        if (node == nullptr || node->mesh == nullptr)
        {
            continue;
        }

        const ufbx_mesh* mesh = node->mesh;

        for (size_t p = 0u; p < mesh->material_parts.count; ++p)
        {
            const ufbx_mesh_part& part = mesh->material_parts.data[p];

            if (part.num_triangles == 0u)
            {
                continue;
            }

            ++oracle.PartCount;
            oracle.TriangleCount += static_cast<int32_t>(part.num_triangles);
        }
    }

    ufbx_free_scene(scene);
    return oracle;
}

std::vector<std::byte> EncodePngRgba(int32_t width,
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

struct SyntheticPackedVertex
{
    float Position[3];
    float Normal[3];
    float TexCoord[2];
    float Tangent[4];
};
struct SyntheticPackedGroup
{
    uint32_t Depth;
    float Center[3];
    float Radius;
    float Error;
    uint32_t FirstCluster;
    uint32_t ClusterCount;
};
struct SyntheticPackedCluster
{
    float Center[3];
    float Radius;
    int8_t ConeAxis[3];
    int8_t ConeCutoff;
    uint32_t RefinedGroup;
    uint32_t VertexOffset;
    uint32_t TriangleOffset;
    uint32_t VertexCount;
    uint32_t TriangleCount;
};
struct SyntheticPackedNode
{
    uint32_t NameOffset;
    uint32_t FirstPart;
    uint32_t PartCount;
    float NodeToWorld[12];
    float BoundsMin[3];
    float BoundsMax[3];
};
struct SyntheticPackedPart
{
    uint32_t NodeIndex;
    uint32_t MaterialIndex;
    uint32_t FirstVertex;
    uint32_t VertexCount;
    uint32_t FirstGroup;
    uint32_t GroupCount;
    uint32_t FirstCluster;
    uint32_t ClusterCount;
    uint32_t FirstVertexReference;
    uint32_t VertexReferenceCount;
    uint32_t TriangleByteOffset;
    uint32_t TriangleByteCount;
    uint32_t LevelCount;
    float BoundsMin[3];
    float BoundsMax[3];
};
struct SyntheticPackedMaterial
{
    uint32_t NameOffset;
};
struct SyntheticPackedHeader
{
    uint32_t Magic;
    uint32_t Version;
    uint32_t VertexCount;
    uint32_t VertexStride;
    uint32_t GroupCount;
    uint32_t ClusterCount;
    uint32_t VertexReferenceCount;
    uint32_t TriangleByteCount;
    uint32_t LevelCount;
    float BoundsMin[3];
    float BoundsMax[3];
    uint32_t NodeCount;
    uint32_t PartCount;
    uint32_t MaterialCount;
    uint32_t StringTableByteCount;
};

std::vector<std::byte> MakeSyntheticMegapackV3Quad()
{
    const std::string strings = std::string{ "Rock_Var1" } + '\0' + "M_Rock" + '\0';
    const size_t strPad = (4u - (strings.size() & 3u)) & 3u;

    const std::array<SyntheticPackedVertex, 4> verts
    {
        SyntheticPackedVertex{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
    };
    const std::array<uint32_t, 4> vrefs{ 0u, 1u, 2u, 3u };
    const std::array<uint8_t, 6> tris{ 0u, 2u, 1u, 1u, 2u, 3u };
    const size_t triPad = (4u - (tris.size() & 3u)) & 3u;

    const SyntheticPackedNode node
    {
        .NameOffset = 0u,
        .FirstPart = 0u,
        .PartCount = 1u,
        .NodeToWorld = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f },
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
    };
    const SyntheticPackedPart part
    {
        .NodeIndex = 0u,
        .MaterialIndex = 0u,
        .FirstVertex = 0u,
        .VertexCount = 4u,
        .FirstGroup = 0u,
        .GroupCount = 1u,
        .FirstCluster = 0u,
        .ClusterCount = 1u,
        .FirstVertexReference = 0u,
        .VertexReferenceCount = 4u,
        .TriangleByteOffset = 0u,
        .TriangleByteCount = 6u,
        .LevelCount = 1u,
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
    };
    const SyntheticPackedMaterial mat{ .NameOffset = 10u };
    const SyntheticPackedGroup group
    {
        .Depth = 0u,
        .Center = { 0.5f, 0.0f, 0.5f },
        .Radius = 0.7071f,
        .Error = 0.0f,
        .FirstCluster = 0u,
        .ClusterCount = 1u,
    };
    const SyntheticPackedCluster cluster
    {
        .Center = { 0.5f, 0.0f, 0.5f },
        .Radius = 0.7071f,
        .ConeAxis = { 0, 127, 0 },
        .ConeCutoff = 127,
        .RefinedGroup = 0xFFFFFFFFu,
        .VertexOffset = 0u,
        .TriangleOffset = 0u,
        .VertexCount = 4u,
        .TriangleCount = 2u,
    };
    const SyntheticPackedHeader header
    {
        .Magic = 0x4B50534Du,
        .Version = 3u,
        .VertexCount = 4u,
        .VertexStride = sizeof(SyntheticPackedVertex),
        .GroupCount = 1u,
        .ClusterCount = 1u,
        .VertexReferenceCount = 4u,
        .TriangleByteCount = 6u,
        .LevelCount = 1u,
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
        .NodeCount = 1u,
        .PartCount = 1u,
        .MaterialCount = 1u,
        .StringTableByteCount = static_cast<uint32_t>(strings.size()),
    };

    std::vector<std::byte> out;
    const auto appendRaw = [&](const void* ptr, size_t count)
    {
        const auto* raw = static_cast<const std::byte*>(ptr);
        out.insert(out.end(), raw, raw + count);
    };

    appendRaw(&header, sizeof(header));
    appendRaw(&node, sizeof(node));
    appendRaw(&part, sizeof(part));
    appendRaw(&mat, sizeof(mat));
    appendRaw(strings.data(), strings.size());
    out.resize(out.size() + strPad, std::byte{ 0 });
    appendRaw(verts.data(), sizeof(verts));
    appendRaw(&group, sizeof(group));
    appendRaw(&cluster, sizeof(cluster));
    appendRaw(vrefs.data(), sizeof(vrefs));
    appendRaw(tris.data(), sizeof(tris));
    out.resize(out.size() + triPad, std::byte{ 0 });
    return out;
}

std::vector<std::byte> MakeSyntheticTwoNodeMegapackV3(bool duplicate_names)
{
    const std::string strings =
        std::string{ "Plant_A" } + '\0' + "Plant_B" + '\0' + "M_Plant" + '\0';
    const size_t strPad = (4u - (strings.size() & 3u)) & 3u;

    const std::array<SyntheticPackedVertex, 6> verts
    {
        // Plant_A at origin.
        SyntheticPackedVertex{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        // Plant_B baked upright at world position (5, 0, 0).
        SyntheticPackedVertex{ { 5.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 5.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 6.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
    };
    const std::array<uint32_t, 6> vrefs{ 0u, 1u, 2u, 3u, 4u, 5u };
    const std::array<uint8_t, 6> tris{ 0u, 1u, 2u, 0u, 1u, 2u };
    const size_t triPad = (4u - (tris.size() & 3u)) & 3u;

    const std::array<SyntheticPackedNode, 2> nodes
    {
        SyntheticPackedNode
        {
            .NameOffset = 0u,
            .FirstPart = 0u,
            .PartCount = 1u,
            .NodeToWorld = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f },
            .BoundsMin = { 0.0f, 0.0f, 0.0f },
            .BoundsMax = { 1.0f, 1.0f, 0.0f },
        },
        // 90 deg rotation around X axis + translation (5, 0, 0).
        SyntheticPackedNode
        {
            .NameOffset = duplicate_names ? 0u : 8u,
            .FirstPart = 1u,
            .PartCount = 1u,
            .NodeToWorld = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, -1.0f, 0.0f, 5.0f, 0.0f, 0.0f },
            .BoundsMin = { 5.0f, 0.0f, 0.0f },
            .BoundsMax = { 6.0f, 2.0f, 0.0f },
        },
    };
    const std::array<SyntheticPackedPart, 2> parts
    {
        SyntheticPackedPart
        {
            .NodeIndex = 0u,
            .MaterialIndex = 0u,
            .FirstVertex = 0u,
            .VertexCount = 3u,
            .FirstGroup = 0u,
            .GroupCount = 1u,
            .FirstCluster = 0u,
            .ClusterCount = 1u,
            .FirstVertexReference = 0u,
            .VertexReferenceCount = 3u,
            .TriangleByteOffset = 0u,
            .TriangleByteCount = 3u,
            .LevelCount = 1u,
            .BoundsMin = { 0.0f, 0.0f, 0.0f },
            .BoundsMax = { 1.0f, 1.0f, 0.0f },
        },
        SyntheticPackedPart
        {
            .NodeIndex = 1u,
            .MaterialIndex = 0u,
            .FirstVertex = 3u,
            .VertexCount = 3u,
            .FirstGroup = 1u,
            .GroupCount = 1u,
            .FirstCluster = 1u,
            .ClusterCount = 1u,
            .FirstVertexReference = 3u,
            .VertexReferenceCount = 3u,
            .TriangleByteOffset = 3u,
            .TriangleByteCount = 3u,
            .LevelCount = 1u,
            .BoundsMin = { 5.0f, 0.0f, 0.0f },
            .BoundsMax = { 6.0f, 2.0f, 0.0f },
        },
    };
    const SyntheticPackedMaterial mat{ .NameOffset = 16u };
    const std::array<SyntheticPackedGroup, 2> groups
    {
        SyntheticPackedGroup
        {
            .Depth = 0u,
            .Center = { 0.5f, 0.5f, 0.0f },
            .Radius = 0.71f,
            .Error = 0.0f,
            .FirstCluster = 0u,
            .ClusterCount = 1u,
        },
        SyntheticPackedGroup
        {
            .Depth = 0u,
            .Center = { 5.5f, 1.0f, 0.0f },
            .Radius = 1.12f,
            .Error = 0.0f,
            .FirstCluster = 1u,
            .ClusterCount = 1u,
        },
    };
    const std::array<SyntheticPackedCluster, 2> clusters
    {
        SyntheticPackedCluster
        {
            .Center = { 0.5f, 0.5f, 0.0f },
            .Radius = 0.71f,
            .ConeAxis = { 0, 127, 0 },
            .ConeCutoff = 127,
            .RefinedGroup = 0xFFFFFFFFu,
            .VertexOffset = 0u,
            .TriangleOffset = 0u,
            .VertexCount = 3u,
            .TriangleCount = 1u,
        },
        SyntheticPackedCluster
        {
            .Center = { 5.5f, 1.0f, 0.0f },
            .Radius = 1.12f,
            .ConeAxis = { 0, 0, 127 },
            .ConeCutoff = 127,
            .RefinedGroup = 0xFFFFFFFFu,
            .VertexOffset = 3u,
            .TriangleOffset = 3u,
            .VertexCount = 3u,
            .TriangleCount = 1u,
        },
    };
    const SyntheticPackedHeader header
    {
        .Magic = 0x4B50534Du,
        .Version = 3u,
        .VertexCount = 6u,
        .VertexStride = sizeof(SyntheticPackedVertex),
        .GroupCount = 2u,
        .ClusterCount = 2u,
        .VertexReferenceCount = 6u,
        .TriangleByteCount = 6u,
        .LevelCount = 1u,
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 6.0f, 2.0f, 0.0f },
        .NodeCount = 2u,
        .PartCount = 2u,
        .MaterialCount = 1u,
        .StringTableByteCount = static_cast<uint32_t>(strings.size()),
    };

    std::vector<std::byte> out;
    const auto appendRaw = [&](const void* ptr, size_t count)
    {
        const auto* raw = static_cast<const std::byte*>(ptr);
        out.insert(out.end(), raw, raw + count);
    };

    appendRaw(&header, sizeof(header));
    appendRaw(nodes.data(), sizeof(nodes));
    appendRaw(parts.data(), sizeof(parts));
    appendRaw(&mat, sizeof(mat));
    appendRaw(strings.data(), strings.size());
    out.resize(out.size() + strPad, std::byte{ 0 });
    appendRaw(verts.data(), sizeof(verts));
    appendRaw(groups.data(), sizeof(groups));
    appendRaw(clusters.data(), sizeof(clusters));
    appendRaw(vrefs.data(), sizeof(vrefs));
    appendRaw(tris.data(), sizeof(tris));
    out.resize(out.size() + triPad, std::byte{ 0 });
    return out;
}

std::vector<std::byte> MakeRawR16Ktx2(int32_t width,
                                      int32_t height,
                                      std::span<const uint16_t> pixels)
{
    constexpr std::array<uint8_t, 12> k_Magic
    {
        0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    };
    const size_t dataOffset = 80u + 24u;
    const size_t dataBytes = pixels.size() * sizeof(uint16_t);
    std::vector<std::byte> out(dataOffset + dataBytes, std::byte{ 0 });

    const auto putU32 = [&](size_t off, uint32_t v)
    {
        out[off] = static_cast<std::byte>(v & 0xFFu);
        out[off + 1u] = static_cast<std::byte>((v >> 8u) & 0xFFu);
        out[off + 2u] = static_cast<std::byte>((v >> 16u) & 0xFFu);
        out[off + 3u] = static_cast<std::byte>((v >> 24u) & 0xFFu);
    };
    const auto putU64 = [&](size_t off, uint64_t v)
    {
        putU32(off, static_cast<uint32_t>(v & 0xFFFFFFFFull));
        putU32(off + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFull));
    };

    for (size_t i = 0u; i < k_Magic.size(); ++i)
    {
        out[i] = static_cast<std::byte>(k_Magic[i]);
    }

    putU32(12u, 70u);
    putU32(16u, 2u);
    putU32(20u, static_cast<uint32_t>(width));
    putU32(24u, static_cast<uint32_t>(height));
    putU32(40u, 1u);
    putU32(44u, 0u);
    putU64(80u, dataOffset);
    putU64(88u, dataBytes);
    putU64(96u, dataBytes);
    std::memcpy(out.data() + dataOffset, pixels.data(), dataBytes);
    return out;
}

std::vector<std::byte> MakeRawR16MipChainKtx2(
    int32_t width,
    int32_t height,
    std::span<const std::vector<uint16_t>> mip_levels,
    bool byte_planes)
{
    constexpr std::array<uint8_t, 12> k_Magic
    {
        0xABu, 0x4Bu, 0x54u, 0x58u, 0x20u, 0x32u, 0x30u, 0xBBu, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
    };
    const size_t levelCount = mip_levels.size();
    const size_t indexEnd = 80u + (levelCount * 24u);
    size_t totalDataBytes = 0u;

    for (const std::vector<uint16_t>& mip : mip_levels)
    {
        totalDataBytes += mip.size() * sizeof(uint16_t);
    }

    std::vector<std::byte> out(indexEnd + totalDataBytes, std::byte{ 0 });

    const auto putU32 = [&](size_t off, uint32_t v)
    {
        out[off] = static_cast<std::byte>(v & 0xFFu);
        out[off + 1u] = static_cast<std::byte>((v >> 8u) & 0xFFu);
        out[off + 2u] = static_cast<std::byte>((v >> 16u) & 0xFFu);
        out[off + 3u] = static_cast<std::byte>((v >> 24u) & 0xFFu);
    };
    const auto putU64 = [&](size_t off, uint64_t v)
    {
        putU32(off, static_cast<uint32_t>(v & 0xFFFFFFFFull));
        putU32(off + 4u, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFull));
    };

    for (size_t i = 0u; i < k_Magic.size(); ++i)
    {
        out[i] = static_cast<std::byte>(k_Magic[i]);
    }

    putU32(12u, 70u);
    putU32(16u, 2u);
    putU32(20u, static_cast<uint32_t>(width));
    putU32(24u, static_cast<uint32_t>(height));
    putU32(40u, static_cast<uint32_t>(levelCount));
    putU32(44u, 0u);

    size_t writeOffset = indexEnd;

    for (size_t level = 0u; level < levelCount; ++level)
    {
        const std::vector<uint16_t>& mip = mip_levels[level];
        const size_t levelBytes = mip.size() * sizeof(uint16_t);
        const size_t entryOffset = 80u + (level * 24u);
        putU64(entryOffset, writeOffset);
        putU64(entryOffset + 8u, levelBytes);
        putU64(entryOffset + 16u, levelBytes);

        if (byte_planes)
        {
            const size_t pixelCount = mip.size();

            for (size_t i = 0u; i < pixelCount; ++i)
            {
                out[writeOffset + i] = static_cast<std::byte>((mip[i] >> 8u) & 0xFFu);
                out[writeOffset + pixelCount + i] = static_cast<std::byte>(mip[i] & 0xFFu);
            }
        }
        else
        {
            std::memcpy(out.data() + writeOffset, mip.data(), levelBytes);
        }

        writeOffset += levelBytes;
    }

    return out;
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

std::string MakeUprightQuadFbx()
{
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
        "    Geometry: 100, \"Geometry::UprightQuad\", \"Mesh\" {\n"
        "        Vertices: *12 {\n"
        "            a: 0,0,1, 1,0,1, 1,0,0, 0,0,0\n"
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
        "                a: 0,1,0, 0,1,0, 0,1,0, 0,1,0\n"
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
        "                a: 1,0,0, 1,0,0, 1,0,0, 1,0,0\n"
        "            }\n"
        "        }\n"
        "        LayerElementBinormal: 0 {\n"
        "            Version: 102\n"
        "            Name: \"map1\"\n"
        "            MappingInformationType: \"ByPolygonVertex\"\n"
        "            ReferenceInformationType: \"Direct\"\n"
        "            Binormals: *12 {\n"
        "                a: 0,0,-1, 0,0,-1, 0,0,-1, 0,0,-1\n"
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
        "    Model: 200, \"Model::UprightQuad\", \"Mesh\" {\n"
        "        Version: 232\n"
        "        Properties70:  {\n"
        "            P: \"Lcl Scaling\", \"Lcl Scaling\", \"\", \"A\",1,1,1\n"
        "        }\n"
        "    }\n"
        "}\n"
        "Connections:  {\n"
        "    C: \"OO\",100,200\n"
        "    C: \"OO\",200,0\n"
        "}\n";
}

std::vector<std::byte> MakeUprightMegapackV3Quad()
{
    const std::string strings = std::string{ "UprightQuad" } + '\0' + "M_Quad" + '\0';
    const size_t strPad = (4u - (strings.size() & 3u)) & 3u;

    const std::array<SyntheticPackedVertex, 4> verts
    {
        SyntheticPackedVertex{ { 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 1.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
        SyntheticPackedVertex{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, { 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f, 1.0f } },
    };
    const std::array<uint32_t, 4> vrefs{ 0u, 1u, 2u, 3u };
    const std::array<uint8_t, 6> tris{ 0u, 1u, 2u, 0u, 2u, 3u };
    const size_t triPad = (4u - (tris.size() & 3u)) & 3u;

    const SyntheticPackedNode node
    {
        .NameOffset = 0u,
        .FirstPart = 0u,
        .PartCount = 1u,
        .NodeToWorld = { 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f },
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
    };
    const SyntheticPackedPart part
    {
        .NodeIndex = 0u,
        .MaterialIndex = 0u,
        .FirstVertex = 0u,
        .VertexCount = 4u,
        .FirstGroup = 0u,
        .GroupCount = 1u,
        .FirstCluster = 0u,
        .ClusterCount = 1u,
        .FirstVertexReference = 0u,
        .VertexReferenceCount = 4u,
        .TriangleByteOffset = 0u,
        .TriangleByteCount = 6u,
        .LevelCount = 1u,
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
    };
    const SyntheticPackedMaterial mat{ .NameOffset = 12u };
    const SyntheticPackedGroup group
    {
        .Depth = 0u,
        .Center = { 0.5f, 0.0f, 0.5f },
        .Radius = 0.7071f,
        .Error = 0.0f,
        .FirstCluster = 0u,
        .ClusterCount = 1u,
    };
    const SyntheticPackedCluster cluster
    {
        .Center = { 0.5f, 0.0f, 0.5f },
        .Radius = 0.7071f,
        .ConeAxis = { 0, 127, 0 },
        .ConeCutoff = 127,
        .RefinedGroup = 0xFFFFFFFFu,
        .VertexOffset = 0u,
        .TriangleOffset = 0u,
        .VertexCount = 4u,
        .TriangleCount = 2u,
    };
    const SyntheticPackedHeader header
    {
        .Magic = 0x4B50534Du,
        .Version = 3u,
        .VertexCount = 4u,
        .VertexStride = sizeof(SyntheticPackedVertex),
        .GroupCount = 1u,
        .ClusterCount = 1u,
        .VertexReferenceCount = 4u,
        .TriangleByteCount = 6u,
        .LevelCount = 1u,
        .BoundsMin = { 0.0f, 0.0f, 0.0f },
        .BoundsMax = { 1.0f, 0.0f, 1.0f },
        .NodeCount = 1u,
        .PartCount = 1u,
        .MaterialCount = 1u,
        .StringTableByteCount = static_cast<uint32_t>(strings.size()),
    };

    std::vector<std::byte> out;
    const auto appendRaw = [&](const void* ptr, size_t count)
    {
        const auto* raw = static_cast<const std::byte*>(ptr);
        out.insert(out.end(), raw, raw + count);
    };

    appendRaw(&header, sizeof(header));
    appendRaw(&node, sizeof(node));
    appendRaw(&part, sizeof(part));
    appendRaw(&mat, sizeof(mat));
    appendRaw(strings.data(), strings.size());
    out.resize(out.size() + strPad, std::byte{ 0 });
    appendRaw(verts.data(), sizeof(verts));
    appendRaw(&group, sizeof(group));
    appendRaw(&cluster, sizeof(cluster));
    appendRaw(vrefs.data(), sizeof(vrefs));
    appendRaw(tris.data(), sizeof(tris));
    out.resize(out.size() + triPad, std::byte{ 0 });
    return out;
}

std::vector<std::byte> RunBasisEncode(cc::Executor& executor,
                                      foundation::Scheduler& scheduler,
                                      cc::KindRegistry& kinds,
                                      cc::SourceTable& sources,
                                      const std::filesystem::path& temp_dir,
                                      cc::RecipeTable& recipes,
                                      const foundation::content::BlobKey& tool_key,
                                      std::span<const std::byte> png_bytes,
                                      const vy::cook::BasisEncodeParams& params)
{
    static int32_t s_counter = 0;
    const std::string sourceName = "png_" + std::to_string(++s_counter);
    const std::filesystem::path pngPath = temp_dir / (sourceName + ".png");
    {
        std::ofstream pngFile{ pngPath, std::ios::binary | std::ios::trunc };

        if (!pngFile.is_open())
        {
            return {};
        }

        pngFile.write(reinterpret_cast<const char*>(png_bytes.data()),
                      static_cast<std::streamsize>(png_bytes.size()));
    }

    const auto srcKey = sources.Add(pngPath);

    if (!srcKey.has_value())
    {
        return {};
    }

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeToolNode(tool_key));
    graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                              .Params = cc::ParamsBox::Make(params),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Encoder" });
    graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

    const auto ingested = cc::Ingest(graph, kinds, recipes);

    if (!ingested.has_value())
    {
        return {};
    }

    cc::Root root{ executor };
    root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
    PumpRootUntilSettled(root, scheduler);

    if (root.View().State != cc::TargetState::Succeeded)
    {
        return {};
    }

    const auto taken = root.Take();

    if (!taken.has_value() || taken->Outputs.empty())
    {
        return {};
    }

    const std::span<const std::byte> bytes = taken->Outputs[0].ReadBytes();
    return std::vector<std::byte>{ bytes.begin(), bytes.end() };
}
} // namespace

TEST(MeshAndTextureExtractTest, ChannelPackParseAndFormatRoundTrip)
{
    std::array<vy::cook::ChannelPick, 4> picks{};
    std::string_view err;
    ASSERT_TRUE(vy::cook::ParsePackSpec("A.R,B.R,!C.G,=1", picks, err)) << err;
    EXPECT_EQ(picks[0].Input, vy::cook::ChannelPickInput::A);
    EXPECT_EQ(picks[0].Channel, vy::cook::ChannelPickLane::R);
    EXPECT_FALSE(picks[0].Invert);
    EXPECT_EQ(picks[1].Input, vy::cook::ChannelPickInput::B);
    EXPECT_EQ(picks[1].Channel, vy::cook::ChannelPickLane::R);
    EXPECT_EQ(picks[2].Input, vy::cook::ChannelPickInput::C);
    EXPECT_EQ(picks[2].Channel, vy::cook::ChannelPickLane::G);
    EXPECT_TRUE(picks[2].Invert);
    EXPECT_EQ(picks[3].Input, vy::cook::ChannelPickInput::Constant);
    EXPECT_FLOAT_EQ(picks[3].Constant, 1.0f);

    const std::string formatted = vy::cook::FormatPackSpec(picks);
    EXPECT_EQ(formatted, "A.R,B.R,!C.G,=1");

    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,B.R,C.G", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,B.R,C.G,D.A,A.R", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,B.X,C.G,D.A", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("E.R,B.R,C.G,D.A", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,B.R,C.G,=1.5", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,B.R,C.G,!=0.5", picks, err));
    EXPECT_FALSE(vy::cook::ParsePackSpec("A.R,,C.G,=1", picks, err));
}

TEST(MeshAndTextureExtractTest, ChannelPackFourInputsExactLevel0Bytes)
{
    constexpr int32_t k_Large = 8;
    constexpr int32_t k_Small = 4;

    const auto makeSolidRgba = [](int32_t w, int32_t h, std::array<uint8_t, 4> px) -> std::vector<uint8_t>
    {
        const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
        std::vector<uint8_t> data(count * 4u);

        for (size_t i = 0u; i < count; ++i)
        {
            const size_t base = i * 4u;
            data[base] = px[0];
            data[base + 1u] = px[1];
            data[base + 2u] = px[2];
            data[base + 3u] = px[3];
        }

        return data;
    };

    const std::vector<uint8_t> rgbaA = makeSolidRgba(k_Large, k_Large, { 17u, 201u, 33u, 44u });
    const std::vector<uint8_t> rgbaB = makeSolidRgba(k_Large, k_Large, { 55u, 66u, 77u, 88u });
    const std::vector<uint8_t> rgbaC = makeSolidRgba(k_Large, k_Large, { 99u, 100u, 111u, 122u });
    const std::vector<uint8_t> rgbaD = makeSolidRgba(k_Small, k_Small, { 133u, 144u, 155u, 166u });

    const std::array<vy::cook::ChannelPick, 4> picks
    {
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::R, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::B, vy::cook::ChannelPickLane::G, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::C, vy::cook::ChannelPickLane::B, true, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::D, vy::cook::ChannelPickLane::A, false, 1.0f },
    };

    std::array<std::array<vy::cook::ChannelPlane, 4>, 4> planes{};
    std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4> ptrs{};
    const std::array<std::pair<const std::vector<uint8_t>*, int32_t>, 4> inputs
    {
        std::pair{ &rgbaA, k_Large },
        std::pair{ &rgbaB, k_Large },
        std::pair{ &rgbaC, k_Large },
        std::pair{ &rgbaD, k_Small },
    };

    for (int32_t i = 0; i < 4; ++i)
    {
        const size_t idx = static_cast<size_t>(i);
        const uint32_t used = vy::cook::InputUsedChannelMask(picks, i);
        vy::cook::ExtractUsedChannelsFromRgba(*inputs[idx].first,
                                              inputs[idx].second,
                                              inputs[idx].second,
                                              used,
                                              planes[idx]);

        for (size_t c = 0u; c < 4u; ++c)
        {
            if ((used & (1u << static_cast<uint32_t>(c))) != 0u)
            {
                ptrs[idx][c] = &planes[idx][c];
            }
            else
            {
                EXPECT_TRUE(planes[idx][c].Pixels.empty());
            }
        }
    }

    int32_t outW = 0;
    int32_t outH = 0;
    std::vector<uint8_t> packed;
    ASSERT_EQ(vy::cook::PackChannelPlanes(picks, ptrs, outW, outH, packed),
              vy::cook::ChannelPackError::Success);
    ASSERT_EQ(outW, k_Large);
    ASSERT_EQ(outH, k_Large);
    const size_t largePixels = static_cast<size_t>(k_Large) * static_cast<size_t>(k_Large);
    ASSERT_EQ(packed.size(), largePixels * 4u);

    for (size_t p = 0u; p < largePixels; ++p)
    {
        const size_t off = p * 4u;
        EXPECT_EQ(packed[off], 17u);
        EXPECT_EQ(packed[off + 1u], 66u);
        EXPECT_EQ(packed[off + 2u], static_cast<uint8_t>(255u - 111u));
        EXPECT_EQ(packed[off + 3u], 166u);
    }

    // Verify bilinear upscale on a horizontal gradient from 4x4 to 8x8.
    vy::cook::ChannelPlane gradPlane{ .Width = 4, .Height = 4, .Pixels = std::vector<uint8_t>(16u, 0u) };

    for (int32_t y = 0; y < 4; ++y)
    {
        for (int32_t x = 0; x < 4; ++x)
        {
            gradPlane.Pixels[(static_cast<size_t>(y) * 4u) + static_cast<size_t>(x)] =
                static_cast<uint8_t>(x * 80);
        }
    }

    std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4> gradPtrs{};
    gradPtrs[0][0] = planes[0].data();
    gradPtrs[1][0] = &gradPlane;
    const std::array<vy::cook::ChannelPick, 4> gradPicks
    {
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::R, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::B, vy::cook::ChannelPickLane::R, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::Constant, vy::cook::ChannelPickLane::Invalid, false, 0.5f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::Constant, vy::cook::ChannelPickLane::Invalid, false, 1.0f },
    };
    ASSERT_EQ(vy::cook::PackChannelPlanes(gradPicks, gradPtrs, outW, outH, packed),
              vy::cook::ChannelPackError::Success);
    EXPECT_EQ(packed[1u], 0u);
    EXPECT_EQ(packed[(1u * 4u) + 1u], 20u);
    EXPECT_EQ(packed[(2u * 4u) + 1u], 60u);
    EXPECT_EQ(packed[(3u * 4u) + 1u], 100u);
    EXPECT_EQ(packed[(7u * 4u) + 1u], 240u);
    EXPECT_EQ(packed[2u], 128u);
    EXPECT_EQ(packed[3u], 255u);

    // Verify aspect ratio mismatch is refused.
    vy::cook::ChannelPlane widePlane{ .Width = 8, .Height = 4, .Pixels = std::vector<uint8_t>(32u, 0u) };
    std::array<std::array<const vy::cook::ChannelPlane*, 4>, 4> badPtrs{};
    badPtrs[0][0] = planes[0].data();
    badPtrs[1][0] = &widePlane;
    EXPECT_EQ(vy::cook::PackChannelPlanes(gradPicks, badPtrs, outW, outH, packed),
              vy::cook::ChannelPackError::AspectRatioMismatch);
}

TEST(MeshAndTextureExtractTest, ChannelPackSrgbMaskKeepsAlphaLinear)
{
    const std::array<vy::cook::ChannelPick, 4> picks
    {
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::R, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::G, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::B, false, 1.0f },
        vy::cook::ChannelPick{ vy::cook::ChannelPickInput::B, vy::cook::ChannelPickLane::R, false, 1.0f },
    };

    EXPECT_EQ(vy::cook::InputSrgbChannelMask(picks, 0, true), 0x7u);
    EXPECT_EQ(vy::cook::InputSrgbChannelMask(picks, 1, true), 0x0u);
    EXPECT_EQ(vy::cook::InputSrgbChannelMask(picks, 0, false), 0x0u);
    EXPECT_EQ(vy::cook::InputSrgbChannelMask(picks, 1, false), 0x0u);
}

TEST(MeshAndTextureExtractTest, ChannelPackRejectsUnwiredPickAndUnusedWireBeforeToolStarts)
{
    TempDirGuard temp{ "channel_pack_validate" };
    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    kinds.Freeze();

    cc::ToolTable tools;
    const auto crashTool = tools.Add(MakeToolDesc(std::filesystem::path{ VERITY_CRASH_TOOL_PATH }));
    ASSERT_TRUE(crashTool.has_value());

    std::vector<uint8_t> rgba(16ull * 16ull * 4ull, 128u);
    const std::vector<std::byte> ddtx = vy::cook::MakeRawRgbaImageBytes(16, 16, rgba);
    ASSERT_FALSE(ddtx.empty());
    const std::filesystem::path ddtxPath = temp.Path / "in.ddtx";
    {
        std::ofstream f{ ddtxPath, std::ios::binary | std::ios::trunc };
        ASSERT_TRUE(f.is_open());
        f.write(reinterpret_cast<const char*>(ddtx.data()), static_cast<std::streamsize>(ddtx.size()));
    }

    cc::SourceTable sources;
    const auto srcKey = sources.Add(ddtxPath);
    ASSERT_TRUE(srcKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    // Case 1: PackG references input B with no SourceB wire.
    {
        vy::cook::BasisEncodeParams params{};
        params.InputFormat = vy::cook::BasisInputFormat::Ddtx;
        params.PackG.Input = vy::cook::ChannelPickInput::B;

        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(*crashTool));
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                  .Params = cc::ParamsBox::Make(params),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Encoder" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Failed);
        ASSERT_NE(root.View().Error.Code, cc::ContentErrorCode::Invalid);
        const std::span<const cc::Diagnostic> diags = executor.FailureDiagnostics(root.View().Error.Failure);
        ASSERT_FALSE(diags.empty());
        EXPECT_EQ(diags[0].Code, cc::DiagnosticCode::InvalidParams);
        EXPECT_NE(diags[0].FieldPath.find("PackG"), std::string::npos);
        EXPECT_TRUE(executor.BrokenKinds().empty());
    }

    // Case 2: SourceB is wired, but no channel pick uses B.
    {
        vy::cook::BasisEncodeParams params{};
        params.InputFormat = vy::cook::BasisInputFormat::Ddtx;
        params.InputFormatB = vy::cook::BasisInputFormat::Ddtx;

        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(*crashTool));
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                  .Params = cc::ParamsBox::Make(params),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 3u, "Encoder" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 3u, "Source" });
        graph.Edges.push_back(cc::AuthoredEdge{ 2u, "Contents", 3u, "SourceB" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        ASSERT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[3], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        EXPECT_EQ(root.View().State, cc::TargetState::Failed);
        ASSERT_NE(root.View().Error.Code, cc::ContentErrorCode::Invalid);
        const std::span<const cc::Diagnostic> diags = executor.FailureDiagnostics(root.View().Error.Failure);
        ASSERT_FALSE(diags.empty());
        EXPECT_EQ(diags[0].Code, cc::DiagnosticCode::InvalidParams);
        EXPECT_NE(diags[0].FieldPath.find("SourceB"), std::string::npos);
        EXPECT_TRUE(executor.BrokenKinds().empty());
    }
}

TEST(MeshAndTextureExtractTest, ChannelPackReadGraphJsonPacksThreeGrayscalePngs)
{
    TempDirGuard temp{ "channel_pack_json" };
    constexpr int32_t k_Size = 16;

    const auto writeGrayPng = [&](const std::string& file_name, uint8_t value)
    {
        const size_t pixels = static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size);
        std::vector<uint8_t> rgba(pixels * 4u);

        for (size_t p = 0u; p < pixels; ++p)
        {
            rgba[p * 4u] = value;
            rgba[(p * 4u) + 1u] = value;
            rgba[(p * 4u) + 2u] = value;
            rgba[(p * 4u) + 3u] = 255u;
        }

        const std::vector<std::byte> png = EncodePngRgba(k_Size, k_Size, rgba);
        ASSERT_FALSE(png.empty());
        std::ofstream out{ temp.Path / file_name, std::ios::binary | std::ios::trunc };
        ASSERT_TRUE(out.is_open());
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    };

    writeGrayPng("r.png", 220u);
    writeGrayPng("g.png", 128u);
    writeGrayPng("b.png", 32u);

    constexpr std::string_view k_GraphJson = R"json(
{
  "schema": "cc.AuthoredGraph",
  "version": 1,
  "data": {
    "nodes": [
      { "name": "srcR", "kind": "cc.Source", "file": "r.png" },
      { "name": "srcG", "kind": "cc.Source", "file": "g.png" },
      { "name": "srcB", "kind": "cc.Source", "file": "b.png" },
      {
        "name": "pack",
        "kind": "vy.BasisTextureEncode",
        "params": {
          "Mode": "LinearData",
          "InputFormat": "Png",
          "InputFormatB": "Png",
          "InputFormatC": "Png",
          "PackLevel": 1,
          "MaxResolution": 64,
          "WrapMips": false,
          "PackR": { "Input": "A", "Channel": "R", "Invert": false, "Constant": 1.0 },
          "PackG": { "Input": "B", "Channel": "R", "Invert": false, "Constant": 1.0 },
          "PackB": { "Input": "C", "Channel": "R", "Invert": false, "Constant": 1.0 },
          "PackA": { "Input": "Constant", "Channel": "Invalid", "Invert": false, "Constant": 1.0 }
        }
      }
    ],
    "edges": [
      { "from": "srcR", "output": "Contents", "to": "pack", "slot": "Source" },
      { "from": "srcG", "output": "Contents", "to": "pack", "slot": "SourceB" },
      { "from": "srcB", "output": "Contents", "to": "pack", "slot": "SourceC" }
    ]
  }
}
)json";

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    auto graphFile = cc::ReadGraphJson(k_GraphJson, kinds, temp.Path, sources);
    ASSERT_TRUE(graphFile.has_value());

    cc::ToolTable tools;
    const auto encoderTool = tools.Add(MakeToolDesc(std::filesystem::path{ VERITY_BASIS_ENCODER_PATH }));
    ASSERT_TRUE(encoderTool.has_value());

    const uint32_t toolNodeIdx = static_cast<uint32_t>(graphFile->Graph.Nodes.size());
    graphFile->Graph.Nodes.push_back(cc::MakeToolNode(*encoderTool));
    graphFile->Graph.Edges.push_back(cc::AuthoredEdge{ toolNodeIdx, "Tool", 3u, "Encoder" });

    cc::RecipeTable recipes;
    const auto ingested = cc::Ingest(graphFile->Graph, kinds, recipes);
    ASSERT_TRUE(ingested.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    cc::Root root{ executor };
    root.Retarget(ingested->NodeRecipes[3], cc::Transience::Committed);
    PumpRootUntilSettled(root, scheduler);
    ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);

    const auto taken = root.Take();
    ASSERT_TRUE(taken.has_value());
    ASSERT_FALSE(taken->Outputs.empty());

    const auto decoded = vy::cook::TranscodeKtx2ToGpuBlocks(taken->Outputs[0].ReadBytes(),
                                                           vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    ASSERT_TRUE(decoded.has_value());
    ASSERT_EQ(decoded->Width, k_Size);
    ASSERT_EQ(decoded->Height, k_Size);

    const uint8_t r = static_cast<uint8_t>(decoded->Mips[0].Bytes[0]);
    const uint8_t g = static_cast<uint8_t>(decoded->Mips[0].Bytes[1]);
    const uint8_t b = static_cast<uint8_t>(decoded->Mips[0].Bytes[2]);
    const uint8_t a = static_cast<uint8_t>(decoded->Mips[0].Bytes[3]);
    EXPECT_NEAR(r, 220, 6);
    EXPECT_NEAR(g, 128, 6);
    EXPECT_NEAR(b, 32, 6);
    EXPECT_NEAR(a, 255, 2);
}

TEST(MeshAndTextureExtractTest, ChannelPackFour4096RamBytesBudget)
{
    constexpr uint64_t k_Edge = 4096ull;
    constexpr uint64_t k_Pixels = k_Edge * k_Edge;
    constexpr uint64_t k_StreamingSingleDecode = k_Pixels * 4ull;
    constexpr uint64_t k_FourSingleChannelPlanes = 4ull * k_Pixels;
    constexpr uint64_t k_PackedOutputRgba = k_Pixels * 4ull;
    constexpr uint64_t k_PeakStreamingPixelBytes =
        std::max(k_StreamingSingleDecode + (3ull * k_Pixels),
                 k_FourSingleChannelPlanes + k_PackedOutputRgba);

    // 112 MiB during decode (64 MiB RGBA + 3x16 MiB planes), 128 MiB during pack (4x16 MiB + 64 MiB output).
    EXPECT_EQ(k_PeakStreamingPixelBytes, 128ull * 1024ull * 1024ull);

    vy::cook::BasisEncodeParams params{};
    params.InputFormat = vy::cook::BasisInputFormat::Png;
    params.InputFormatB = vy::cook::BasisInputFormat::Png;
    params.InputFormatC = vy::cook::BasisInputFormat::Png;
    params.InputFormatD = vy::cook::BasisInputFormat::Png;
    params.MaxResolution = 4096;
    params.PackR = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::R, false, 1.0f };
    params.PackG = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::B, vy::cook::ChannelPickLane::R, false, 1.0f };
    params.PackB = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::C, vy::cook::ChannelPickLane::R, false, 1.0f };
    params.PackA = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::D, vy::cook::ChannelPickLane::R, false, 1.0f };

    const std::array<std::byte, 4> dummyBytes{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 }, std::byte{ 4 } };
    cc::ArtifactTable table;
    std::array<cc::ArtifactRef, 5> refs{};

    for (size_t i = 0u; i < 5u; ++i)
    {
        cc::Artifact artifact{};
        artifact.Kind = cc::ArtifactKind::CpuBytes;
        artifact.Bytes = std::vector<std::byte>{ dummyBytes.begin(), dummyBytes.end() };
        refs[i] = table.Add(std::move(artifact));
    }

    const std::array<cc::ArtifactRef, 5> oneRefs{ refs[0], refs[1], {}, {}, {} };
    const cc::Inputs oneInput{ table, oneRefs };
    const cc::Inputs fourInputs{ table, refs };

    const uint64_t ramOne = vy::cook::BasisEncodeKind::RamBytes(params, oneInput);
    const uint64_t ramFour = vy::cook::BasisEncodeKind::RamBytes(params, fourInputs);
    EXPECT_GT(ramFour, ramOne);
    EXPECT_GE(ramFour, k_PeakStreamingPixelBytes);
    // 4 inputs add 3 extra 16 MiB planes (+ encoded bytes) over 1 input.
    EXPECT_EQ(ramFour - ramOne, (3ull * k_Pixels) + (3ull * dummyBytes.size()));

    for (const cc::ArtifactRef& ref : refs)
    {
        table.Release(ref);
    }
}

TEST(MeshAndTextureExtractTest, BasisEncodeRamBytesParsesHeadersAndPacksFour4096Pngs)
{
    TempDirGuard temp{ "four_4096_png" };

    // Verify PNG IHDR and JPEG SOF dimension parsing inside BasisEncodeKind::RamBytes.
    const auto makePngHeaderOnly = [](uint32_t w, uint32_t h) -> std::vector<std::byte>
    {
        std::vector<std::byte> out(24u, std::byte{ 0 });
        const std::array<uint8_t, 16> prefix
        {
            0x89u, 0x50u, 0x4Eu, 0x47u, 0x0Du, 0x0Au, 0x1Au, 0x0Au,
            0x00u, 0x00u, 0x00u, 0x0Du, 'I', 'H', 'D', 'R',
        };
        for (size_t i = 0u; i < prefix.size(); ++i)
        {
            out[i] = static_cast<std::byte>(prefix[i]);
        }
        out[16] = static_cast<std::byte>((w >> 24u) & 0xFFu);
        out[17] = static_cast<std::byte>((w >> 16u) & 0xFFu);
        out[18] = static_cast<std::byte>((w >> 8u) & 0xFFu);
        out[19] = static_cast<std::byte>(w & 0xFFu);
        out[20] = static_cast<std::byte>((h >> 24u) & 0xFFu);
        out[21] = static_cast<std::byte>((h >> 16u) & 0xFFu);
        out[22] = static_cast<std::byte>((h >> 8u) & 0xFFu);
        out[23] = static_cast<std::byte>(h & 0xFFu);
        return out;
    };

    const auto makeJpegSof0Header = [](uint16_t w, uint16_t h) -> std::vector<std::byte>
    {
        const std::array<uint8_t, 13> bytes
        {
            0xFFu, 0xD8u,
            0xFFu, 0xC0u,
            0x00u, 0x09u,
            0x08u,
            static_cast<uint8_t>((h >> 8u) & 0xFFu), static_cast<uint8_t>(h & 0xFFu),
            static_cast<uint8_t>((w >> 8u) & 0xFFu), static_cast<uint8_t>(w & 0xFFu),
            0x03u, 0x00u,
        };
        std::vector<std::byte> out(bytes.size());
        for (size_t i = 0u; i < bytes.size(); ++i)
        {
            out[i] = static_cast<std::byte>(bytes[i]);
        }
        return out;
    };

    {
        cc::ArtifactTable table;
        auto addArt = [&](std::vector<std::byte> b) -> cc::ArtifactRef
        {
            cc::Artifact a{};
            a.Kind = cc::ArtifactKind::CpuBytes;
            a.Bytes = std::move(b);
            return table.Add(std::move(a));
        };

        const cc::ArtifactRef toolRef = addArt({ std::byte{ 1 } });
        const cc::ArtifactRef png16Ref = addArt(makePngHeaderOnly(16u, 16u));
        const cc::ArtifactRef png4kRef = addArt(makePngHeaderOnly(4096u, 4096u));
        const cc::ArtifactRef png8kRef = addArt(makePngHeaderOnly(8192u, 8192u));
        const cc::ArtifactRef jpg2kRef = addArt(makeJpegSof0Header(2048u, 1024u));

        vy::cook::BasisEncodeParams pPng{};
        pPng.InputFormat = vy::cook::BasisInputFormat::Png;
        pPng.MaxResolution = 4096;

        const std::array<cc::ArtifactRef, 5> r16{ toolRef, png16Ref, {}, {}, {} };
        const std::array<cc::ArtifactRef, 5> r4k{ toolRef, png4kRef, {}, {}, {} };
        const std::array<cc::ArtifactRef, 5> r8k{ toolRef, png8kRef, {}, {}, {} };
        const uint64_t ram16 = vy::cook::BasisEncodeKind::RamBytes(pPng, cc::Inputs{ table, r16 });
        const uint64_t ram4k = vy::cook::BasisEncodeKind::RamBytes(pPng, cc::Inputs{ table, r4k });
        const uint64_t ram8k = vy::cook::BasisEncodeKind::RamBytes(pPng, cc::Inputs{ table, r8k });
        EXPECT_LT(ram16, ram4k);
        EXPECT_LT(ram4k, ram8k);

        vy::cook::BasisEncodeParams pJpg{};
        pJpg.InputFormat = vy::cook::BasisInputFormat::Jpeg;
        pJpg.MaxResolution = 4096;
        const std::array<cc::ArtifactRef, 5> rJpg{ toolRef, jpg2kRef, {}, {}, {} };
        const uint64_t ramJpg = vy::cook::BasisEncodeKind::RamBytes(pJpg, cc::Inputs{ table, rJpg });
        EXPECT_GT(ramJpg, ram16);
        EXPECT_LT(ramJpg, ram4k);

        table.Release(toolRef);
        table.Release(png16Ref);
        table.Release(png4kRef);
        table.Release(png8kRef);
        table.Release(jpg2kRef);
    }

    // Real 4x4096 PNG encode through VerityBasisEncoder under RamBytes budget.
    constexpr int32_t k_Edge = 4096;
    const auto writeSolidPng = [&](const std::filesystem::path& path, uint8_t value)
    {
        std::vector<uint8_t> rgba(static_cast<size_t>(k_Edge) * static_cast<size_t>(k_Edge) * 4u, 255u);

        for (size_t i = 0u; i < rgba.size(); i += 4u)
        {
            rgba[i] = value;
            rgba[i + 1u] = value;
            rgba[i + 2u] = value;
        }

        const std::vector<std::byte> png = EncodePngRgba(k_Edge, k_Edge, rgba);
        ASSERT_FALSE(png.empty());
        std::ofstream out{ path, std::ios::binary | std::ios::trunc };
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    };

    const std::filesystem::path pA = temp.Path / "a_4096.png";
    const std::filesystem::path pB = temp.Path / "b_4096.png";
    const std::filesystem::path pC = temp.Path / "c_4096.png";
    const std::filesystem::path pD = temp.Path / "d_4096.png";
    writeSolidPng(pA, 220u);
    writeSolidPng(pB, 140u);
    writeSolidPng(pC, 60u);
    writeSolidPng(pD, 200u);

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    const auto kA = sources.Add(pA);
    const auto kB = sources.Add(pB);
    const auto kC = sources.Add(pC);
    const auto kD = sources.Add(pD);
    ASSERT_TRUE(kA.has_value() && kB.has_value() && kC.has_value() && kD.has_value());

    cc::ToolTable tools;
    const auto encKey = tools.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(encKey.has_value());

    vy::cook::BasisEncodeParams encParams{};
    encParams.Mode = vy::cook::BasisLayerMode::LinearData;
    encParams.InputFormat = vy::cook::BasisInputFormat::Png;
    encParams.InputFormatB = vy::cook::BasisInputFormat::Png;
    encParams.InputFormatC = vy::cook::BasisInputFormat::Png;
    encParams.InputFormatD = vy::cook::BasisInputFormat::Png;
    encParams.PackLevel = 0u;
    encParams.MaxResolution = k_Edge;
    encParams.PackR = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A, vy::cook::ChannelPickLane::R, false, 1.0f };
    encParams.PackG = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::B, vy::cook::ChannelPickLane::R, false, 1.0f };
    encParams.PackB = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::C, vy::cook::ChannelPickLane::R, false, 1.0f };
    encParams.PackA = vy::cook::ChannelPick{ vy::cook::ChannelPickInput::D, vy::cook::ChannelPickLane::R, false, 1.0f };

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeToolNode(*encKey));
    graph.Nodes.push_back(cc::MakeSourceNode(*kA));
    graph.Nodes.push_back(cc::MakeSourceNode(*kB));
    graph.Nodes.push_back(cc::MakeSourceNode(*kC));
    graph.Nodes.push_back(cc::MakeSourceNode(*kD));
    graph.Nodes.push_back(cc::AuthoredNode
                          {
                              .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                              .Params = cc::ParamsBox::Make(encParams),
                          });
    graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 5u, "Encoder" });
    graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 5u, "Source" });
    graph.Edges.push_back(cc::AuthoredEdge{ 2u, "Contents", 5u, "SourceB" });
    graph.Edges.push_back(cc::AuthoredEdge{ 3u, "Contents", 5u, "SourceC" });
    graph.Edges.push_back(cc::AuthoredEdge{ 4u, "Contents", 5u, "SourceD" });

    cc::RecipeTable recipes;
    const auto ingested = cc::Ingest(graph, kinds, recipes);
    ASSERT_TRUE(ingested.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    cc::Root root{ executor };
    root.Retarget(ingested->NodeRecipes[5], cc::Transience::Committed);
    PumpRootUntilSettled(root, scheduler);
    if (root.View().State != cc::TargetState::Succeeded)
    {
        for (const cc::Diagnostic& d : executor.FailureDiagnostics(root.View().Error.Failure))
        {
            ADD_FAILURE() << "BasisEncode failed: " << d.Message;
        }
    }
    ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);

    const auto taken = root.Take();
    ASSERT_TRUE(taken.has_value());
    const auto decoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(taken->Outputs[0].ReadBytes(),
                                           vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded->Width, k_Edge);
    EXPECT_EQ(decoded->Height, k_Edge);
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[0]), 220, 4);
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[1]), 140, 4);
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[2]), 60, 4);
    EXPECT_NEAR(static_cast<uint8_t>(decoded->Mips[0].Bytes[3]), 200, 4);

    DrainExecutor(executor, scheduler);
}

TEST(MeshAndTextureExtractTest, BasisEncodeNormalIdentityAndFlippedKtx2HashesArePinned)
{
    TempDirGuard temp{ "normal_hash_pin" };

    constexpr int32_t k_Size = 16;
    std::vector<uint8_t> rgba(static_cast<size_t>(k_Size) * static_cast<size_t>(k_Size) * 4u, 255u);

    for (int32_t y = 0; y < k_Size; ++y)
    {
        for (int32_t x = 0; x < k_Size; ++x)
        {
            const size_t idx = ((static_cast<size_t>(y) * static_cast<size_t>(k_Size)) + static_cast<size_t>(x)) * 4u;
            rgba[idx] = static_cast<uint8_t>(96 + (x * 4));
            rgba[idx + 1u] = static_cast<uint8_t>(64 + (y * 8));
            rgba[idx + 2u] = 255u;
            rgba[idx + 3u] = 255u;
        }
    }

    const std::vector<std::byte> png = EncodePngRgba(k_Size, k_Size, rgba);
    ASSERT_FALSE(png.empty());

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto encKey = tools.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(encKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    vy::cook::BasisEncodeParams idParams{};
    idParams.Mode = vy::cook::BasisLayerMode::NormalBc5;
    idParams.InputFormat = vy::cook::BasisInputFormat::Png;
    idParams.PackLevel = 1u;
    idParams.MaxResolution = 16;

    vy::cook::BasisEncodeParams flipParams = idParams;
    flipParams.PackG.Invert = true;

    const std::vector<std::byte> idKtx2 =
        RunBasisEncode(executor, scheduler, kinds, sources, temp.Path, recipes, *encKey, png, idParams);
    const std::vector<std::byte> flipKtx2 =
        RunBasisEncode(executor, scheduler, kinds, sources, temp.Path, recipes, *encKey, png, flipParams);
    DrainExecutor(executor, scheduler);

    ASSERT_FALSE(idKtx2.empty());
    ASSERT_FALSE(flipKtx2.empty());
    EXPECT_NE(idKtx2, flipKtx2);

    const std::string idHash = vy::ComputeBlobDigest(idKtx2).ToHex();
    const std::string flipHash = vy::ComputeBlobDigest(flipKtx2).ToHex();
    EXPECT_NE(idHash, flipHash);

    // Pinned BLAKE3 hashes for basis_universal v2.50 UASTC pack-level 1 normal encodes.
    EXPECT_EQ(idHash, "c81f62707424d0ad3dab9da34270a770d742c34fa7ff0c13c31d64c76d726ede");
    EXPECT_EQ(flipHash, "4f71bf1f056308da91caddd1bfa4b04398bd74ae998f6a0da89fd97a4b9b2638");
}
