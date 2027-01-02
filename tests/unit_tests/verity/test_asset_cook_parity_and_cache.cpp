#include "ArtifactStore.hpp"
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
#include "assets/AssetTypes.hpp"
#include "async/Scheduler.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Proposal.hpp"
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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <memory>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
struct MaterialParitySource
{
    float Alpha{ 0.5f };
    int32_t Count{ 2 };
    vy::Ref<asset::Texture2D> Map{};
};

struct MaterialParityGood
{
    float Alpha{ 0.5f };
    int32_t Count{ 2 };
};

struct MaterialParityMissingField
{
    float Alpha{ 0.5f };
};

struct MaterialParityBadDefault
{
    float Alpha{ 0.25f };
    int32_t Count{ 2 };
};

struct MaterialParityBadRange
{
    float Alpha{ 0.5f };
    int32_t Count{ 2 };
};

struct MaterialParityBadType
{
    double Alpha{ 0.5 };
    int32_t Count{ 2 };
};

struct MaterialParityExtraField
{
    float Alpha{ 0.5f };
    int32_t Count{ 2 };
    float Stale{ 0.0f };
};
} // namespace

template<>
struct foundation::reflect::Describe<MaterialParitySource>
{
    using T = MaterialParitySource;

    static constexpr std::string_view Name{ "test.MaterialParitySource" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
        Field<T, vy::Ref<asset::Texture2D>>{ "Map", &T::Map },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityGood>
{
    using T = MaterialParityGood;

    static constexpr std::string_view Name{ "test.MaterialParityGood" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityMissingField>
{
    using T = MaterialParityMissingField;

    static constexpr std::string_view Name{ "test.MaterialParityMissingField" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityBadDefault>
{
    using T = MaterialParityBadDefault;

    static constexpr std::string_view Name{ "test.MaterialParityBadDefault" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityBadRange>
{
    using T = MaterialParityBadRange;

    static constexpr std::string_view Name{ "test.MaterialParityBadRange" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 2.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityBadType>
{
    using T = MaterialParityBadType;

    static constexpr std::string_view Name{ "test.MaterialParityBadType" };
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
    };
};

template<>
struct foundation::reflect::Describe<MaterialParityExtraField>
{
    using T = MaterialParityExtraField;

    static constexpr std::string_view Name{ "test.MaterialParityExtraField" };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Alpha", &T::Alpha, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, int32_t>{ "Count", &T::Count },
        Field<T, float>{ "Stale", &T::Stale },
    };
};

static_assert(vy::cook::detail::EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityGood>());
static_assert(vy::cook::detail::EveryProjectionFieldInSource<MaterialParitySource, MaterialParityGood>());
static_assert(!vy::cook::detail::EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityMissingField>());
static_assert(!vy::cook::detail::EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadDefault>());
static_assert(!vy::cook::detail::EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadRange>());
static_assert(!vy::cook::detail::EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadType>());
static_assert(!vy::cook::detail::EveryProjectionFieldInSource<MaterialParitySource, MaterialParityExtraField>());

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
               ("dd_asset_parity_" + std::string{ tag } + "_" + std::to_string(stamp));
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

struct ParityCookOutcome
{
    bool LowerSucceeded{ false };
    foundation::content::RecipeKey Key{};
    std::vector<std::string> SlotNames;
};

[[nodiscard]] std::vector<std::byte> ReadBinaryFile(const std::filesystem::path& path);
[[nodiscard]] std::vector<std::byte> EncodePngRgba(int32_t width,
                                                   int32_t height,
                                                   std::span<const uint8_t> rgba);
[[nodiscard]] std::vector<std::byte> MakeSolidPngBytes(int32_t width,
                                                       int32_t height,
                                                       uint8_t r,
                                                       uint8_t g,
                                                       uint8_t b,
                                                       uint8_t a);
[[nodiscard]] std::vector<std::byte> MakeCheckerboardPngBytes(int32_t width, int32_t height);
[[nodiscard]] std::vector<std::byte> Make16BitGrayPngBytes(int32_t width, int32_t height);
[[nodiscard]] std::vector<std::byte> MakeRawR16Ktx2Bytes(int32_t width,
                                                         int32_t height,
                                                         std::span<const uint16_t> pixels);
[[nodiscard]] uint32_t ComputeCrc32(std::span<const uint8_t> data) noexcept;
[[nodiscard]] uint32_t ComputeAdler32(std::span<const uint8_t> data) noexcept;
void AppendBeU32(std::vector<uint8_t>& out, uint32_t value);
void AppendPngChunk(std::vector<uint8_t>& out,
                    std::string_view chunk_type,
                    std::span<const uint8_t> payload);
[[nodiscard]] cc::ToolDescription MakeToolDesc(const std::filesystem::path& exe_path);
void PumpRootUntilSettled(cc::Root& root, foundation::Scheduler& scheduler);
void DrainExecutor(cc::Executor& executor, foundation::Scheduler& scheduler);
[[nodiscard]] vy::cook::CanonicalMesh MakeLargeGridMesh(int32_t cols, int32_t rows);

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

[[nodiscard]] bool MutateTexture2DField(std::string_view name,
                                        const vy::BlobRef& alt_blob,
                                        asset::Texture2D& mutated);
[[nodiscard]] bool MutateMaterialField(std::string_view name,
                                       const vy::Ref<asset::Texture2D>& valid_tex_ref,
                                       asset::Material& mutated);
[[nodiscard]] bool MutateStaticMeshField(std::string_view name,
                                         const vy::BlobRef& alt_blob,
                                         const vy::AssetId& base_mat_id,
                                         asset::StaticMesh& mutated);
[[nodiscard]] ParityCookOutcome LowerAndGetKey(const vy::Snapshot& snap,
                                               const vy::TypeRegistry& types,
                                               const vy::BlobStore& blobs,
                                               cc::SourceTable& sources,
                                               cc::ToolTable& tools,
                                               const vy::cook::CookRuleRegistry& rules,
                                               const cc::KindRegistry& kinds,
                                               const vy::AssetId& asset_id);
} // namespace

TEST(AssetCookParityAndCacheTest, B1_SchemaToCookParityCoversEveryReflectedField)
{
    TempDirGuard temp{ "b1_parity" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const std::vector<std::byte> pngA = MakeSolidPngBytes(16, 16, 200u, 100u, 50u, 255u);
    const std::vector<std::byte> pngB = MakeSolidPngBytes(16, 16, 50u, 100u, 200u, 255u);
    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const std::vector<std::byte> fbxA = ReadBinaryFile(suzannePath);
    std::vector<std::byte> fbxB = fbxA;
    fbxB.push_back(std::byte{ 0 });

    const vy::BlobWriteResult blobPngA = host.Blobs().Write(pngA);
    const vy::BlobWriteResult blobPngB = host.Blobs().Write(pngB);
    const vy::BlobWriteResult blobFbxA = host.Blobs().Write(fbxA);
    const vy::BlobWriteResult blobFbxB = host.Blobs().Write(fbxB);
    ASSERT_TRUE(blobPngA.Succeeded());
    ASSERT_TRUE(blobPngB.Succeeded());
    ASSERT_TRUE(blobFbxA.Succeeded());
    ASSERT_TRUE(blobFbxB.Succeeded());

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

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &cookTools);

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "parity" };
    const vy::AssetId baseTexId = vy::GenerateAssetId();
    const vy::AssetId baseMatId = vy::GenerateAssetId();
    const vy::AssetId baseMeshId = vy::GenerateAssetId();

    asset::Texture2D baseTex{};
    baseTex.SourceBlob = blobPngA.Ref;
    baseTex.SourceFormat = asset::TextureSourceFormat::Png;
    baseTex.ColorSpace = asset::TextureColorSpace::Srgb;

    asset::Material baseMat{};

    asset::StaticMesh baseMesh{};
    baseMesh.SourceBlob = blobFbxA.Ref;
    baseMesh.SourceFormat = asset::MeshSourceFormat::Fbx;
    baseMesh.MaxClusterTriangles = 124;

    {
        vy::Proposal seed{};
        seed.Proposer = proposer;
        seed.Description = "seed baselines";
        seed.Ops.push_back(vy::OpCreateAsset
                           {
                               .Asset = baseTexId,
                               .Type = std::string{ vy::k_AssetTexture2DTypeName },
                               .LogicalPath = "tex/base",
                               .Name = "BaseTex",
                               .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, baseTexId, baseTex, types),
                           });
        seed.Ops.push_back(vy::OpCreateAsset
                           {
                               .Asset = baseMatId,
                               .Type = std::string{ vy::k_AssetMaterialTypeName },
                               .LogicalPath = "mat/base",
                               .Name = "BaseMat",
                               .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, baseMatId, baseMat, types),
                           });
        seed.Ops.push_back(vy::OpCreateAsset
                           {
                               .Asset = baseMeshId,
                               .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                               .LogicalPath = "mesh/base",
                               .Name = "BaseMesh",
                               .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetStaticMeshTypeName, baseMeshId, baseMesh, types),
                           });
        ASSERT_TRUE(host.GetCommitter().Submit(seed).Succeeded());
    }

    const auto evalAsset = [&](std::string_view type_name, const auto& value) -> ParityCookOutcome
    {
        const vy::AssetId tempId = vy::GenerateAssetId();
        vy::Proposal p{};
        p.Proposer = proposer;
        p.Description = "parity variant";
        p.Ops.push_back(vy::OpCreateAsset
                        {
                            .Asset = tempId,
                            .Type = std::string{ type_name },
                            .LogicalPath = "parity/" + tempId.ToUuidString(),
                            .Name = "Variant",
                            .InitialDataJson = ExtractCanonicalDataJson(type_name, tempId, value, types),
                        });
        const vy::CommitResult committed = host.GetCommitter().Submit(p);

        if (!committed.Succeeded())
        {
            return ParityCookOutcome{ .LowerSucceeded = false };
        }

        const vy::SnapshotHandle snap = host.ReadSnapshot();
        return LowerAndGetKey(*snap, types, host.Blobs(), sources, tools, rules, kinds, tempId);
    };

    const ParityCookOutcome texBaseline = evalAsset(vy::k_AssetTexture2DTypeName, baseTex);
    ASSERT_TRUE(texBaseline.LowerSucceeded);

    size_t texFieldsChecked = 0u;
    std::apply(
        [&](const auto&... fields)
        {
            const auto checkField = [&](const auto& field)
            {
                asset::Texture2D mutated = baseTex;
                const std::string_view name = field.Name;
                ASSERT_TRUE(MutateTexture2DField(name, blobPngB.Ref, mutated))
                    << "Unhandled Texture2D field in parity test: " << name;

                const ParityCookOutcome outcome = evalAsset(vy::k_AssetTexture2DTypeName, mutated);
                const bool changedKeyOrErrored = (!outcome.LowerSucceeded) || (outcome.Key != texBaseline.Key);
                EXPECT_TRUE(changedKeyOrErrored) << "Texture2D field '" << name << "' was silently ignored";
                ++texFieldsChecked;
            };
            (checkField(fields), ...);
        },
        foundation::reflect::Describe<asset::Texture2D>::Fields);
    EXPECT_EQ(texFieldsChecked, std::tuple_size_v<decltype(foundation::reflect::Describe<asset::Texture2D>::Fields)>);

    const ParityCookOutcome matBaseline = evalAsset(vy::k_AssetMaterialTypeName, baseMat);
    ASSERT_TRUE(matBaseline.LowerSucceeded);

    const vy::Ref<asset::Texture2D> validTexRef{ .Id = baseTexId, .PathHint = "tex/base", .Object = {} };
    size_t matFieldsChecked = 0u;
    std::apply(
        [&](const auto&... fields)
        {
            const auto checkField = [&](const auto& field)
            {
                asset::Material mutated = baseMat;
                const std::string_view name = field.Name;
                ASSERT_TRUE(MutateMaterialField(name, validTexRef, mutated))
                    << "Unhandled Material field in parity test: " << name;

                const ParityCookOutcome outcome = evalAsset(vy::k_AssetMaterialTypeName, mutated);
                const bool changedKeyOrErrored = (!outcome.LowerSucceeded) || (outcome.Key != matBaseline.Key);
                EXPECT_TRUE(changedKeyOrErrored) << "Material field '" << name << "' was silently ignored";
                ++matFieldsChecked;
            };
            (checkField(fields), ...);
        },
        foundation::reflect::Describe<asset::Material>::Fields);
    EXPECT_EQ(matFieldsChecked, std::tuple_size_v<decltype(foundation::reflect::Describe<asset::Material>::Fields)>);

    const ParityCookOutcome meshBaseline = evalAsset(vy::k_AssetStaticMeshTypeName, baseMesh);
    ASSERT_TRUE(meshBaseline.LowerSucceeded);

    size_t meshFieldsChecked = 0u;
    std::apply(
        [&](const auto&... fields)
        {
            const auto checkField = [&](const auto& field)
            {
                asset::StaticMesh mutated = baseMesh;
                const std::string_view name = field.Name;
                ASSERT_TRUE(MutateStaticMeshField(name, blobFbxB.Ref, baseMatId, mutated))
                    << "Unhandled StaticMesh field in parity test: " << name;

                const ParityCookOutcome outcome = evalAsset(vy::k_AssetStaticMeshTypeName, mutated);

                if (name == "MaterialSlots")
                {
                    // MaterialSlots live in the separate MeshMaterialBindingTable, not in the mesh geometry key.
                    EXPECT_TRUE(outcome.LowerSucceeded);
                    EXPECT_EQ(outcome.Key, meshBaseline.Key);
                    EXPECT_NE(outcome.SlotNames, meshBaseline.SlotNames);
                }
                else
                {
                    const bool changedKeyOrErrored =
                        (!outcome.LowerSucceeded) || (outcome.Key != meshBaseline.Key);
                    EXPECT_TRUE(changedKeyOrErrored) << "StaticMesh field '" << name << "' was silently ignored";
                }

                ++meshFieldsChecked;
            };
            (checkField(fields), ...);
        },
        foundation::reflect::Describe<asset::StaticMesh>::Fields);
    EXPECT_EQ(meshFieldsChecked,
              std::tuple_size_v<decltype(foundation::reflect::Describe<asset::StaticMesh>::Fields)>);

    host.Close();
}

TEST(AssetCookParityAndCacheTest, B2_Ktx2ValidateRejectsPngOpenGlNormalAndOversizeHeader)
{
    TempDirGuard temp{ "b2_ktx2" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const std::vector<std::byte> pngBytes = MakeSolidPngBytes(16, 16, 128u, 128u, 255u, 255u);
    std::vector<uint16_t> r16Pixels(static_cast<size_t>(32) * static_cast<size_t>(32), 32768u);
    const std::vector<std::byte> r16Ktx2Bytes = MakeRawR16Ktx2Bytes(32, 32, r16Pixels);

    const vy::BlobWriteResult pngBlob = host.Blobs().Write(pngBytes);
    const vy::BlobWriteResult ktx2Blob = host.Blobs().Write(r16Ktx2Bytes);
    ASSERT_TRUE(pngBlob.Succeeded());
    ASSERT_TRUE(ktx2Blob.Succeeded());

    const vy::AssetId pngAsKtx2Id = vy::GenerateAssetId();
    const vy::AssetId glNormalKtx2Id = vy::GenerateAssetId();
    const vy::AssetId dxNormalKtx2Id = vy::GenerateAssetId();
    const vy::AssetId oversizeKtx2Id = vy::GenerateAssetId();
    const vy::AssetId validR16Id = vy::GenerateAssetId();

    asset::Texture2D pngAsKtx2{};
    pngAsKtx2.SourceBlob = pngBlob.Ref;
    pngAsKtx2.SourceFormat = asset::TextureSourceFormat::Ktx2Uastc;

    asset::Texture2D glNormalKtx2{};
    glNormalKtx2.SourceBlob = ktx2Blob.Ref;
    glNormalKtx2.SourceFormat = asset::TextureSourceFormat::Ktx2R16;
    glNormalKtx2.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::NormalX },
        .G = std::string{ asset::channel::NormalY },
        .B = std::string{ asset::channel::NormalZ },
        .A = {},
    };
    glNormalKtx2.NormalY = asset::NormalYConvention::OpenGlPositiveY;

    asset::Texture2D dxNormalKtx2{};
    dxNormalKtx2.SourceBlob = ktx2Blob.Ref;
    dxNormalKtx2.SourceFormat = asset::TextureSourceFormat::Ktx2R16;
    dxNormalKtx2.Channels = asset::TextureChannels
    {
        .R = std::string{ asset::channel::NormalX },
        .G = std::string{ asset::channel::NormalY },
        .B = std::string{ asset::channel::NormalZ },
        .A = {},
    };
    dxNormalKtx2.NormalY = asset::NormalYConvention::DirectXNegativeY;

    asset::Texture2D oversizeKtx2{};
    oversizeKtx2.SourceBlob = ktx2Blob.Ref;
    oversizeKtx2.SourceFormat = asset::TextureSourceFormat::Ktx2R16;
    oversizeKtx2.ColorSpace = asset::TextureColorSpace::Linear;
    oversizeKtx2.MaxResolution = 16;

    asset::Texture2D validR16{};
    validR16.SourceBlob = ktx2Blob.Ref;
    validR16.SourceFormat = asset::TextureSourceFormat::Ktx2R16;
    validR16.ColorSpace = asset::TextureColorSpace::Linear;
    validR16.MaxResolution = 32;

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "b2" };
    vy::Proposal seed{};
    seed.Proposer = proposer;
    seed.Description = "seed ktx2 cases";
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = pngAsKtx2Id,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/png_as_ktx2",
                           .Name = "PngAsKtx2",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, pngAsKtx2Id, pngAsKtx2, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = glNormalKtx2Id,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/gl_ktx2",
                           .Name = "GlKtx2",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, glNormalKtx2Id, glNormalKtx2, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = dxNormalKtx2Id,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/dx_ktx2",
                           .Name = "DxKtx2",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, dxNormalKtx2Id, dxNormalKtx2, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = oversizeKtx2Id,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/oversize_ktx2",
                           .Name = "OversizeKtx2",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, oversizeKtx2Id, oversizeKtx2, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = validR16Id,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/valid_r16",
                           .Name = "ValidR16",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, validR16Id, validR16, types),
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
    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, nullptr);

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);

    const auto cookTexture = [&](const vy::AssetId& id, std::vector<std::byte>& out_bytes) -> cc::TargetState
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx{};
        ctx.Snap = &(*snap);
        ctx.Types = &types;
        ctx.Blobs = &host.Blobs();
        ctx.Sources = &sources;
        ctx.Tools = &tools;
        ctx.Rules = &rules;

        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(id);
        EXPECT_TRUE(lowered.Succeeded());
        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        EXPECT_TRUE(ingested.Succeeded());

        cc::Root root{ executor };
        root.Retarget(ingested.Ingest.NodeRecipes[lowered.Output.NodeIndex], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        const cc::TargetState state = root.View().State;

        if (state == cc::TargetState::Succeeded)
        {
            const auto taken = root.Take();
            if (taken.has_value() && !taken->Outputs.empty())
            {
                const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
                out_bytes.assign(b.begin(), b.end());
            }
        }
        else
        {
            const std::span<const cc::Diagnostic> diags =
                executor.FailureDiagnostics(root.View().Error.Failure);
            EXPECT_FALSE(diags.empty());
        }

        return state;
    };

    std::vector<std::byte> ignored;
    EXPECT_EQ(cookTexture(pngAsKtx2Id, ignored), cc::TargetState::Failed);
    EXPECT_EQ(cookTexture(glNormalKtx2Id, ignored), cc::TargetState::Failed);
    EXPECT_EQ(cookTexture(oversizeKtx2Id, ignored), cc::TargetState::Failed);

    std::vector<std::byte> dxNormalOut;
    EXPECT_EQ(cookTexture(dxNormalKtx2Id, dxNormalOut), cc::TargetState::Succeeded);
    EXPECT_EQ(dxNormalOut, r16Ktx2Bytes);

    std::vector<std::byte> validOut;
    EXPECT_EQ(cookTexture(validR16Id, validOut), cc::TargetState::Succeeded);
    EXPECT_EQ(validOut, r16Ktx2Bytes);

    DrainExecutor(executor, scheduler);
    host.Close();
}

TEST(AssetCookParityAndCacheTest, B3B4_ChildEncoderDownsamplesSrgbInLinearLightAndRefuses16BitPng)
{
    TempDirGuard temp{ "b3_b4_encoder" };

    const std::vector<std::byte> checkerPng = MakeCheckerboardPngBytes(32, 32);
    ASSERT_FALSE(checkerPng.empty());
    const std::vector<std::byte> png16 = Make16BitGrayPngBytes(16, 16);
    ASSERT_FALSE(png16.empty());

    const std::filesystem::path checkerPath = temp.Path / "checker.png";
    const std::filesystem::path png16Path = temp.Path / "height16.png";
    {
        std::ofstream out{ checkerPath, std::ios::binary | std::ios::trunc };
        out.write(reinterpret_cast<const char*>(checkerPng.data()),
                  static_cast<std::streamsize>(checkerPng.size()));
    }
    {
        std::ofstream out{ png16Path, std::ios::binary | std::ios::trunc };
        out.write(reinterpret_cast<const char*>(png16.data()),
                  static_cast<std::streamsize>(png16.size()));
    }

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    cc::ToolTable tools;
    const auto checkerKey = sources.Add(checkerPath);
    const auto png16Key = sources.Add(png16Path);
    const auto encoderKey = tools.Add(MakeToolDesc(VERITY_BASIS_ENCODER_PATH));
    ASSERT_TRUE(checkerKey.has_value());
    ASSERT_TRUE(png16Key.has_value());
    ASSERT_TRUE(encoderKey.has_value());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    const auto runEncode = [&](foundation::content::BlobKey src_key,
                               vy::cook::BasisLayerMode mode,
                               int32_t max_res,
                               std::vector<std::byte>& out_ktx2,
                               std::string& out_error) -> cc::TargetState
    {
        vy::cook::BasisEncodeParams params{};
        params.Mode = mode;
        params.InputFormat = vy::cook::BasisInputFormat::Png;
        params.MaxResolution = max_res;
        params.PackLevel = 1u;

        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeToolNode(*encoderKey));
        graph.Nodes.push_back(cc::MakeSourceNode(src_key));
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                  .Params = cc::ParamsBox::Make(params),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Tool", 2u, "Encoder" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Contents", 2u, "Source" });

        const auto ingested = cc::Ingest(graph, kinds, recipes);
        EXPECT_TRUE(ingested.has_value());

        cc::Root root{ executor };
        root.Retarget(ingested->NodeRecipes[2], cc::Transience::Committed);
        PumpRootUntilSettled(root, scheduler);
        const cc::TargetState state = root.View().State;

        if (state == cc::TargetState::Succeeded)
        {
            const auto taken = root.Take();
            if (taken.has_value() && !taken->Outputs.empty())
            {
                const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
                out_ktx2.assign(b.begin(), b.end());
            }
        }
        else
        {
            for (const cc::Diagnostic& d : executor.FailureDiagnostics(root.View().Error.Failure))
            {
                out_error += d.Message;
                out_error += '\n';
            }
        }

        return state;
    };

    std::vector<std::byte> srgbKtx2;
    std::string srgbErr;
    ASSERT_EQ(runEncode(*checkerKey, vy::cook::BasisLayerMode::ColorSrgb, 16, srgbKtx2, srgbErr),
              cc::TargetState::Succeeded)
        << srgbErr;

    const auto srgbDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(srgbKtx2, vy::cook::TranscodeTargetFormat::Rgba8Srgb);
    ASSERT_TRUE(srgbDecoded.has_value());
    EXPECT_EQ(srgbDecoded->Width, 16);
    EXPECT_EQ(srgbDecoded->Height, 16);

    double srgbMean = 0.0;
    const size_t pixelCount =
        static_cast<size_t>(srgbDecoded->Width) * static_cast<size_t>(srgbDecoded->Height);

    for (size_t p = 0u; p < pixelCount; ++p)
    {
        srgbMean += static_cast<double>(static_cast<uint8_t>(srgbDecoded->Mips[0].Bytes[p * 4u]));
    }

    srgbMean /= static_cast<double>(pixelCount);
    EXPECT_NEAR(srgbMean, 188.0, 3.0);

    std::vector<std::byte> linearKtx2;
    std::string linearErr;
    ASSERT_EQ(runEncode(*checkerKey, vy::cook::BasisLayerMode::LinearData, 16, linearKtx2, linearErr),
              cc::TargetState::Succeeded)
        << linearErr;

    const auto linearDecoded =
        vy::cook::TranscodeKtx2ToGpuBlocks(linearKtx2, vy::cook::TranscodeTargetFormat::Rgba8Unorm);
    ASSERT_TRUE(linearDecoded.has_value());
    EXPECT_EQ(linearDecoded->Width, 16);
    EXPECT_EQ(linearDecoded->Height, 16);

    double linearMean = 0.0;

    for (size_t p = 0u; p < pixelCount; ++p)
    {
        linearMean += static_cast<double>(static_cast<uint8_t>(linearDecoded->Mips[0].Bytes[p * 4u]));
    }

    linearMean /= static_cast<double>(pixelCount);
    EXPECT_NEAR(linearMean, 128.0, 3.0);

    // 16-bit PNG must fail cleanly with "use Ktx2R16" and NOT count as a crash.
    std::vector<std::byte> ignored16;
    std::string err16;
    EXPECT_EQ(runEncode(*png16Key, vy::cook::BasisLayerMode::LinearData, 16, ignored16, err16),
              cc::TargetState::Failed);
    EXPECT_TRUE(err16.contains("use Ktx2R16")) << err16;
    EXPECT_TRUE(executor.BrokenKinds().empty());

    DrainExecutor(executor, scheduler);
}

TEST(AssetCookParityAndCacheTest, C1_MillionTriangleMeshCookRunsOffExecutorThreadWithIdenticalBytes)
{
    TempDirGuard temp{ "c1_workers" };

    // 500 x 1000 quads = 1,000,000 triangles.
    const vy::cook::CanonicalMesh grid = MakeLargeGridMesh(500, 1000);
    ASSERT_EQ(grid.Indices.size() / 3u, 1000000u);

    const std::vector<std::byte> ddmcBytes = vy::cook::WriteCanonicalMesh(grid);
    ASSERT_FALSE(ddmcBytes.empty());

    const std::filesystem::path ddmcPath = temp.Path / "grid_1m.ddmc";
    {
        std::ofstream out{ ddmcPath, std::ios::binary | std::ios::trunc };
        out.write(reinterpret_cast<const char*>(ddmcBytes.data()),
                  static_cast<std::streamsize>(ddmcBytes.size()));
    }

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    kinds.Freeze();

    cc::SourceTable sources;
    const auto srcKey = sources.Add(ddmcPath);
    ASSERT_TRUE(srcKey.has_value());

    const auto buildMeshGraph = [&]() -> cc::AuthoredGraph
    {
        cc::AuthoredGraph graph;
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        vy::cook::MeshOptimizeParams optParams{};
        optParams.GenerateTangents = false;
        optParams.DebrisRelativeSize = 0.0f;
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::MeshOptimizeKind::Name },
                                  .Params = cc::ParamsBox::Make(optParams),
                              });
        vy::cook::MeshBuildLodsParams lodParams{};
        lodParams.LodCount = 2;
        lodParams.TargetRatio = 0.5f;
        lodParams.MaxError = 0.02f;
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::MeshBuildLodsKind::Name },
                                  .Params = cc::ParamsBox::Make(lodParams),
                              });
        vy::cook::MeshBuildMeshletsParams meshletParams{};
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::MeshBuildMeshletsKind::Name },
                                  .Params = cc::ParamsBox::Make(meshletParams),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ 0u, "Contents", 1u, "Mesh" });
        graph.Edges.push_back(cc::AuthoredEdge{ 1u, "Mesh", 2u, "Mesh" });
        graph.Edges.push_back(cc::AuthoredEdge{ 2u, "Cooked", 3u, "Cooked" });
        return graph;
    };

    cc::RecipeTable recipesWorker;
    const auto ingestedWorker = cc::Ingest(buildMeshGraph(), kinds, recipesWorker);
    ASSERT_TRUE(ingestedWorker.has_value());

    foundation::Scheduler schedulerWorker;
    foundation::WorkerThreads workers{ schedulerWorker, 2 };
    cc::Executor executorWorker{ schedulerWorker, kinds, recipesWorker };
    executorWorker.UseSources(sources);
    executorWorker.UseWorkers(workers);

    double maxTickMs = 0.0;
    std::vector<std::byte> workerBytes;
    {
        cc::Root root{ executorWorker };
        root.Retarget(ingestedWorker->NodeRecipes[3], cc::Transience::Committed);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 120 };

        while (std::chrono::steady_clock::now() < deadline)
        {
            const auto t0 = std::chrono::steady_clock::now();
            schedulerWorker.Tick();
            const auto t1 = std::chrono::steady_clock::now();
            const double tickMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
            maxTickMs = std::max(maxTickMs, tickMs);

            const cc::TargetState state = root.View().State;

            if (state == cc::TargetState::Succeeded || state == cc::TargetState::Failed)
            {
                break;
            }

            std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
        }

        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);
        const auto taken = root.Take();
        ASSERT_TRUE(taken.has_value());
        const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
        workerBytes.assign(b.begin(), b.end());
    }

    DrainExecutor(executorWorker, schedulerWorker);

    // Every single scheduler tick must stay short because all 3 heavy kinds execute on WorkerThreads.
    EXPECT_LT(maxTickMs, 25.0) << "Max single Tick() duration was " << maxTickMs << " ms";

    // Re-run without workers and verify byte-for-byte identical cooked output.
    cc::RecipeTable recipesSync;
    const auto ingestedSync = cc::Ingest(buildMeshGraph(), kinds, recipesSync);
    ASSERT_TRUE(ingestedSync.has_value());

    foundation::Scheduler schedulerSync;
    cc::Executor executorSync{ schedulerSync, kinds, recipesSync };
    executorSync.UseSources(sources);

    std::vector<std::byte> syncBytes;
    {
        cc::Root root{ executorSync };
        root.Retarget(ingestedSync->NodeRecipes[3], cc::Transience::Committed);
        PumpRootUntilSettled(root, schedulerSync);
        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);
        const auto taken = root.Take();
        ASSERT_TRUE(taken.has_value());
        const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
        syncBytes.assign(b.begin(), b.end());
    }

    DrainExecutor(executorSync, schedulerSync);

    ASSERT_EQ(workerBytes.size(), syncBytes.size());
    EXPECT_TRUE(std::equal(workerBytes.begin(), workerBytes.end(), syncBytes.begin()));
}

TEST(AssetCookParityAndCacheTest, C3_RoughnessEditRunsMaterialPackOnlyWithoutReEncodingTextures)
{
    TempDirGuard temp{ "c3_material" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const std::vector<std::byte> pngBytes = MakeSolidPngBytes(16, 16, 200u, 150u, 100u, 255u);
    const vy::BlobWriteResult texBlob = host.Blobs().Write(pngBytes);
    ASSERT_TRUE(texBlob.Succeeded());

    const vy::AssetId texId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();

    asset::Texture2D texAsset{};
    texAsset.SourceBlob = texBlob.Ref;
    texAsset.SourceFormat = asset::TextureSourceFormat::Png;

    asset::Material matAsset{};
    matAsset.RoughnessFactor = 0.7f;
    matAsset.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texId, .PathHint = "tex/base", .Object = {} };

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "c3" };
    vy::Proposal seed{};
    seed.Proposer = proposer;
    seed.Description = "seed material";
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/base",
                           .Name = "BaseTex",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texId, texAsset, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/rock",
                           .Name = "RockMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, matAsset, types),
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
    ASSERT_TRUE(basisKey.has_value());

    vy::cook::CoreAssetCookTools cookTools{};
    cookTools.BasisEncoderTool = *basisKey;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &cookTools);

    // Edit RoughnessFactor and cook ONLY the material on a cold executor (no textures cached in memory).
    vy::Proposal edit{};
    edit.Proposer = proposer;
    edit.Description = "tweak roughness";
    edit.Ops.push_back(vy::OpSetField
                       {
                           .Asset = matId,
                           .Object = vy::ObjectId{ 0 },
                           .FieldPath = "RoughnessFactor",
                           .ValueJson = "0.25",
                       });
    ASSERT_TRUE(host.GetCommitter().Submit(edit).Succeeded());

    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    const vy::SnapshotHandle snap = host.ReadSnapshot();
    vy::cook::SnapshotCookContext ctx{};
    ctx.Snap = &(*snap);
    ctx.Types = &types;
    ctx.Blobs = &host.Blobs();
    ctx.Sources = &sources;
    ctx.Tools = &tools;
    ctx.Rules = &rules;

    vy::cook::SnapshotCookBuilder builder{ ctx };
    const vy::cook::LowerAssetResult loweredMat = builder.LowerAsset(matId);
    ASSERT_TRUE(loweredMat.Succeeded());
    // Texture must still be lowered as its own root in the builder graph.
    const vy::cook::LoweredAsset* loweredTex = builder.FindLowered(texId);
    ASSERT_NE(loweredTex, nullptr);

    const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested.Succeeded());

    {
        cc::Root matRoot{ executor };
        matRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMat.Output.NodeIndex], cc::Transience::Committed);
        PumpRootUntilSettled(matRoot, scheduler);
        ASSERT_EQ(matRoot.View().State, cc::TargetState::Succeeded);

        // Only cc.Asset + vy.MaterialPack should run (2 runs total — zero BasisTextureEncode / cc.Source runs).
        EXPECT_EQ(executor.RunsStarted(), 2u);

        const auto taken = matRoot.Take();
        ASSERT_TRUE(taken.has_value());
        const auto cooked = vy::cook::ReadCookedMaterial(taken->Outputs[0].ReadBytes());
        ASSERT_TRUE(cooked.has_value());
        EXPECT_NEAR(cooked->RoughnessFactor, 0.25f, 1.0e-5f);
        EXPECT_EQ(cooked->BoundTexturesMask,
                  static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::BaseColor));
    }

    DrainExecutor(executor, scheduler);
    host.Close();
}

TEST(AssetCookParityAndCacheTest, C2_DiskCacheHitsAcrossFreshExecutorWithZeroNewRuns)
{
    TempDirGuard temp{ "c2_disk_cache" };
    const std::filesystem::path projectDir = temp.Path / "project";
    const std::filesystem::path storeDir = temp.Path / "store";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const std::vector<std::byte> suzanneBytes = ReadBinaryFile(suzannePath);
    const std::vector<std::byte> pngBytes = MakeSolidPngBytes(16, 16, 180u, 90u, 45u, 255u);
    const vy::BlobWriteResult meshBlob = host.Blobs().Write(suzanneBytes);
    const vy::BlobWriteResult texBlob = host.Blobs().Write(pngBytes);
    ASSERT_TRUE(meshBlob.Succeeded());
    ASSERT_TRUE(texBlob.Succeeded());

    const vy::AssetId texId = vy::GenerateAssetId();
    const vy::AssetId matId = vy::GenerateAssetId();
    const vy::AssetId meshId = vy::GenerateAssetId();

    asset::Texture2D texAsset{};
    texAsset.SourceBlob = texBlob.Ref;
    texAsset.SourceFormat = asset::TextureSourceFormat::Png;

    asset::Material matAsset{};
    matAsset.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texId, .PathHint = "tex/albedo", .Object = {} };

    asset::StaticMesh meshAsset{};
    meshAsset.SourceBlob = meshBlob.Ref;
    meshAsset.SourceFormat = asset::MeshSourceFormat::Fbx;
    meshAsset.MaterialSlots.push_back(asset::StaticMeshSlot
                                      {
                                          .SlotName = "Monkey",
                                          .DefaultMaterial = vy::Ref<asset::Material>
                                          {
                                              .Id = matId,
                                              .PathHint = "mat/monkey",
                                              .Object = {},
                                          },
                                      });

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "c2" };
    vy::Proposal seed{};
    seed.Proposer = proposer;
    seed.Description = "seed disk cache";
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/albedo",
                           .Name = "Albedo",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texId, texAsset, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/monkey",
                           .Name = "MonkeyMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matId, matAsset, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = meshId,
                           .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                           .LogicalPath = "mesh/suzanne",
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

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &cookTools);

    auto store = cc::ArtifactStore::Open(cc::StoreOptions{ .Folder = storeDir, .MinFreeDiskBytes = 0u });
    ASSERT_TRUE(store.has_value());
    auto scratch = cc::ScratchFolder::Open(temp.Path / "scratch");
    ASSERT_TRUE(scratch.has_value());

    std::vector<std::byte> firstMeshBytes;
    std::vector<std::byte> firstMatBytes;
    std::vector<std::byte> firstTexBytes;

    // Pass 1: cold cache cooks all three roots and persists StoreUse::Disk outputs on shutdown/eviction.
    {
        cc::RecipeTable recipes;
        foundation::Scheduler scheduler;
        foundation::WorkerThreads workers{ scheduler, 2 };
        cc::Executor executor{ scheduler, kinds, recipes };
        executor.UseSources(sources);
        executor.UseWorkers(workers);
        executor.UseTools(tools, **scratch);
        executor.UseStore(**store);

        const vy::SnapshotHandle snap = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx{};
        ctx.Snap = &(*snap);
        ctx.Types = &types;
        ctx.Blobs = &host.Blobs();
        ctx.Sources = &sources;
        ctx.Tools = &tools;
        ctx.Rules = &rules;

        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult loweredMesh = builder.LowerAsset(meshId);
        ASSERT_TRUE(loweredMesh.Succeeded());
        const vy::cook::LoweredAsset* loweredMat = builder.FindLowered(matId);
        const vy::cook::LoweredAsset* loweredTex = builder.FindLowered(texId);
        ASSERT_NE(loweredMat, nullptr);
        ASSERT_NE(loweredTex, nullptr);

        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
        ASSERT_TRUE(ingested.Succeeded());

        {
            cc::Root meshRoot{ executor };
            cc::Root matRoot{ executor };
            cc::Root texRoot{ executor };
            meshRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMesh.Output.NodeIndex], cc::Transience::Committed);
            matRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMat->Output.NodeIndex], cc::Transience::Committed);
            texRoot.Retarget(ingested.Ingest.NodeRecipes[loweredTex->Output.NodeIndex], cc::Transience::Committed);
            PumpRootUntilSettled(meshRoot, scheduler);
            PumpRootUntilSettled(matRoot, scheduler);
            PumpRootUntilSettled(texRoot, scheduler);
            ASSERT_EQ(meshRoot.View().State, cc::TargetState::Succeeded);
            ASSERT_EQ(matRoot.View().State, cc::TargetState::Succeeded);
            ASSERT_EQ(texRoot.View().State, cc::TargetState::Succeeded);

            const auto mb = meshRoot.Take();
            const auto matb = matRoot.Take();
            const auto tb = texRoot.Take();
            ASSERT_TRUE(mb.has_value());
            ASSERT_TRUE(matb.has_value());
            ASSERT_TRUE(tb.has_value());
            firstMeshBytes.assign(mb->Outputs[0].ReadBytes().begin(), mb->Outputs[0].ReadBytes().end());
            firstMatBytes.assign(matb->Outputs[0].ReadBytes().begin(), matb->Outputs[0].ReadBytes().end());
            firstTexBytes.assign(tb->Outputs[0].ReadBytes().begin(), tb->Outputs[0].ReadBytes().end());
        }

        EXPECT_GT(executor.RunsStarted(), 0u);
        executor.SetTransientBudget(0u);
        DrainExecutor(executor, scheduler);
    }

    EXPECT_GT((*store)->Counts().Writes, 0);

    // Pass 2: brand-new Executor on the same ArtifactStore hits disk with zero kind runs!
    {
        cc::RecipeTable recipes2;
        foundation::Scheduler scheduler2;
        foundation::WorkerThreads workers2{ scheduler2, 2 };
        cc::Executor executor2{ scheduler2, kinds, recipes2 };
        executor2.UseSources(sources);
        executor2.UseWorkers(workers2);
        executor2.UseTools(tools, **scratch);
        executor2.UseStore(**store);

        const vy::SnapshotHandle snap = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx{};
        ctx.Snap = &(*snap);
        ctx.Types = &types;
        ctx.Blobs = &host.Blobs();
        ctx.Sources = &sources;
        ctx.Tools = &tools;
        ctx.Rules = &rules;

        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult loweredMesh = builder.LowerAsset(meshId);
        ASSERT_TRUE(loweredMesh.Succeeded());
        const vy::cook::LoweredAsset* loweredMat = builder.FindLowered(matId);
        const vy::cook::LoweredAsset* loweredTex = builder.FindLowered(texId);
        ASSERT_NE(loweredMat, nullptr);
        ASSERT_NE(loweredTex, nullptr);

        const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes2);
        ASSERT_TRUE(ingested.Succeeded());

        {
            cc::Root meshRoot{ executor2 };
            cc::Root matRoot{ executor2 };
            cc::Root texRoot{ executor2 };
            meshRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMesh.Output.NodeIndex], cc::Transience::Committed);
            matRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMat->Output.NodeIndex], cc::Transience::Committed);
            texRoot.Retarget(ingested.Ingest.NodeRecipes[loweredTex->Output.NodeIndex], cc::Transience::Committed);
            PumpRootUntilSettled(meshRoot, scheduler2);
            PumpRootUntilSettled(matRoot, scheduler2);
            PumpRootUntilSettled(texRoot, scheduler2);
            ASSERT_EQ(meshRoot.View().State, cc::TargetState::Succeeded);
            ASSERT_EQ(matRoot.View().State, cc::TargetState::Succeeded);
            ASSERT_EQ(texRoot.View().State, cc::TargetState::Succeeded);

            EXPECT_EQ(executor2.RunsStarted(), 0u);

            const auto mb = meshRoot.Take();
            const auto matb = matRoot.Take();
            const auto tb = texRoot.Take();
            ASSERT_TRUE(mb.has_value());
            ASSERT_TRUE(matb.has_value());
            ASSERT_TRUE(tb.has_value());
            EXPECT_TRUE(std::ranges::equal(mb->Outputs[0].ReadBytes(), firstMeshBytes));
            EXPECT_TRUE(std::ranges::equal(matb->Outputs[0].ReadBytes(), firstMatBytes));
            EXPECT_TRUE(std::ranges::equal(tb->Outputs[0].ReadBytes(), firstTexBytes));
        }

        DrainExecutor(executor2, scheduler2);
    }

    host.Close();
}

TEST(AssetCookParityAndCacheTest, A4B5_MeshMaterialBindingTableMatchesNamesAndSurvivesBadMaterialTexture)
{
    TempDirGuard temp{ "a4_b5_binding" };
    const std::filesystem::path projectDir = temp.Path / "project";

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(projectDir, types, hostOpts).Succeeded());

    const std::filesystem::path suzannePath =
        std::filesystem::path{ VERITY_UFBX_DATA_DIR } / "blender_suzanne_multimaterial_7400_binary.fbx";
    const std::vector<std::byte> suzanneBytes = ReadBinaryFile(suzannePath);
    const std::vector<std::byte> pngA = MakeSolidPngBytes(16, 16, 220u, 80u, 40u, 255u);
    const std::vector<std::byte> pngB = MakeSolidPngBytes(16, 16, 40u, 80u, 220u, 255u);
    const vy::BlobWriteResult meshBlob = host.Blobs().Write(suzanneBytes);
    const vy::BlobWriteResult texBlobA = host.Blobs().Write(pngA);
    const vy::BlobWriteResult texBlobB = host.Blobs().Write(pngB);
    ASSERT_TRUE(meshBlob.Succeeded());
    ASSERT_TRUE(texBlobA.Succeeded());
    ASSERT_TRUE(texBlobB.Succeeded());

    const vy::AssetId texAId = vy::GenerateAssetId();
    const vy::AssetId texBId = vy::GenerateAssetId();
    const vy::AssetId badExrTexId = vy::GenerateAssetId();
    const vy::AssetId matAId = vy::GenerateAssetId();
    const vy::AssetId matBId = vy::GenerateAssetId();
    const vy::AssetId badMatId = vy::GenerateAssetId();
    const vy::AssetId meshId = vy::GenerateAssetId();

    asset::Texture2D texA{};
    texA.SourceBlob = texBlobA.Ref;
    texA.SourceFormat = asset::TextureSourceFormat::Png;

    asset::Texture2D texB{};
    texB.SourceBlob = texBlobB.Ref;
    texB.SourceFormat = asset::TextureSourceFormat::Png;

    asset::Texture2D badExrTex{};
    badExrTex.SourceBlob = texBlobA.Ref;
    badExrTex.SourceFormat = asset::TextureSourceFormat::Exr;

    // Two materials with identical scalars but distinct BaseColorMap textures.
    asset::Material matA{};
    matA.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texAId, .PathHint = "tex/a", .Object = {} };

    asset::Material matB{};
    matB.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = texBId, .PathHint = "tex/b", .Object = {} };

    asset::Material badMat{};
    badMat.BaseColorMap = vy::Ref<asset::Texture2D>{ .Id = badExrTexId, .PathHint = "tex/exr", .Object = {} };

    // Suzanne has slots including "Monkey" and "LeftEye"; bind "Monkey" to matA, "LeftEye" to badMat (EXR!),
    // and bogus "Slot0" to matB to verify unmatched-slot warning + fallback behavior.
    asset::StaticMesh meshAsset{};
    meshAsset.SourceBlob = meshBlob.Ref;
    meshAsset.SourceFormat = asset::MeshSourceFormat::Fbx;
    meshAsset.MaterialSlots.push_back(asset::StaticMeshSlot
                                      {
                                          .SlotName = "Monkey",
                                          .DefaultMaterial = vy::Ref<asset::Material>{ .Id = matAId },
                                      });
    meshAsset.MaterialSlots.push_back(asset::StaticMeshSlot
                                      {
                                          .SlotName = "LeftEye",
                                          .DefaultMaterial = vy::Ref<asset::Material>{ .Id = badMatId },
                                      });
    meshAsset.MaterialSlots.push_back(asset::StaticMeshSlot
                                      {
                                          .SlotName = "Slot0",
                                          .DefaultMaterial = vy::Ref<asset::Material>{ .Id = matBId },
                                      });

    const vy::ProposerId proposer{ .Kind = vy::ProposerKind::User, .Name = "a4b5" };
    vy::Proposal seed{};
    seed.Proposer = proposer;
    seed.Description = "seed binding test";
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texAId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/a",
                           .Name = "TexA",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texAId, texA, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = texBId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/b",
                           .Name = "TexB",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, texBId, texB, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = badExrTexId,
                           .Type = std::string{ vy::k_AssetTexture2DTypeName },
                           .LogicalPath = "tex/exr",
                           .Name = "BadExr",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetTexture2DTypeName, badExrTexId, badExrTex, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matAId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/a",
                           .Name = "MatA",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matAId, matA, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = matBId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/b",
                           .Name = "MatB",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, matBId, matB, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = badMatId,
                           .Type = std::string{ vy::k_AssetMaterialTypeName },
                           .LogicalPath = "mat/bad",
                           .Name = "BadMat",
                           .InitialDataJson = ExtractCanonicalDataJson(vy::k_AssetMaterialTypeName, badMatId, badMat, types),
                       });
    seed.Ops.push_back(vy::OpCreateAsset
                       {
                           .Asset = meshId,
                           .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                           .LogicalPath = "mesh/suzanne",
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

    const vy::SnapshotHandle snap = host.ReadSnapshot();
    vy::cook::SnapshotCookContext ctx{};
    ctx.Snap = &(*snap);
    ctx.Types = &types;
    ctx.Blobs = &host.Blobs();
    ctx.Sources = &sources;
    ctx.Tools = &tools;
    ctx.Rules = &rules;

    vy::cook::SnapshotCookBuilder builder{ ctx };

    // B5: Mesh MUST succeed lowering despite LeftEye referencing a material with an unsupported EXR texture.
    const vy::cook::LowerAssetResult loweredMesh = builder.LowerAsset(meshId);
    ASSERT_TRUE(loweredMesh.Succeeded());
    EXPECT_FALSE(loweredMesh.Diagnostics.empty());

    std::vector<vy::VerityDiagnostic> bindingDiags;
    const vy::cook::MeshMaterialBindingTable table =
        vy::cook::BuildMeshMaterialBindingTable(builder, meshId, bindingDiags);
    ASSERT_EQ(table.Slots.size(), 3u);
    EXPECT_EQ(table.Slots[0].SlotName, "Monkey");
    EXPECT_FALSE(table.Slots[0].UsedFallback);
    EXPECT_EQ(table.Slots[0].MaterialAsset, matAId);
    ASSERT_EQ(table.Slots[0].Textures.size(), 1u);
    EXPECT_EQ(table.Slots[0].Textures[0].TextureAsset, texAId);

    EXPECT_EQ(table.Slots[1].SlotName, "LeftEye");
    EXPECT_TRUE(table.Slots[1].UsedFallback);
    EXPECT_FALSE(table.Slots[1].MaterialAsset.IsValid());

    EXPECT_EQ(table.Slots[2].SlotName, "Slot0");
    EXPECT_FALSE(table.Slots[2].UsedFallback);
    ASSERT_EQ(table.Slots[2].Textures.size(), 1u);
    EXPECT_EQ(table.Slots[2].Textures[0].TextureAsset, texBId);
    // Call #2: Even though matA and matB share identical DDMT bytes, the binding table distinguishes their textures.
    EXPECT_NE(table.Slots[0].Textures[0].TextureOutput.NodeIndex,
              table.Slots[2].Textures[0].TextureOutput.NodeIndex);

    const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);
    ASSERT_TRUE(ingested.Succeeded());

    std::vector<std::byte> cookedMeshBytes;
    {
        cc::Root meshRoot{ executor };
        meshRoot.Retarget(ingested.Ingest.NodeRecipes[loweredMesh.Output.NodeIndex], cc::Transience::Committed);
        PumpRootUntilSettled(meshRoot, scheduler);
        ASSERT_EQ(meshRoot.View().State, cc::TargetState::Succeeded);
        const auto taken = meshRoot.Take();
        ASSERT_TRUE(taken.has_value());
        const std::span<const std::byte> b = taken->Outputs[0].ReadBytes();
        cookedMeshBytes.assign(b.begin(), b.end());
    }

    const auto cookedMesh = vy::cook::ReadCookedMesh(cookedMeshBytes);
    ASSERT_TRUE(cookedMesh.has_value());

    std::vector<vy::VerityDiagnostic> resolveDiags;
    const std::vector<vy::cook::ResolvedPartMaterialBinding> resolved =
        vy::cook::ResolveMeshPartMaterials(*cookedMesh, table, resolveDiags);
    ASSERT_EQ(resolved.size(), cookedMesh->Parts.size());

    bool sawMonkeyMatched = false;
    bool sawLeftEyeFallback = false;

    for (const vy::cook::ResolvedPartMaterialBinding& partBinding : resolved)
    {
        if (partBinding.PartSlotName == "Monkey")
        {
            sawMonkeyMatched = true;
            EXPECT_FALSE(partBinding.UsedFallback);
            EXPECT_EQ(partBinding.MaterialAsset, matAId);
        }
        else if (partBinding.PartSlotName == "LeftEye")
        {
            sawLeftEyeFallback = true;
            EXPECT_TRUE(partBinding.UsedFallback);
        }
    }

    EXPECT_TRUE(sawMonkeyMatched);
    EXPECT_TRUE(sawLeftEyeFallback);

    // Unused authored slot "Slot0" must produce a warning diagnostic.
    bool sawUnusedSlot0Warning = false;

    for (const vy::VerityDiagnostic& d : resolveDiags)
    {
        if (d.Message.contains("Slot0"))
        {
            sawUnusedSlot0Warning = true;
            break;
        }
    }

    EXPECT_TRUE(sawUnusedSlot0Warning);

    DrainExecutor(executor, scheduler);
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

std::vector<std::byte> MakeSolidPngBytes(int32_t width,
                                         int32_t height,
                                         uint8_t r,
                                         uint8_t g,
                                         uint8_t b,
                                         uint8_t a)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);

    for (size_t i = 0u; i < rgba.size(); i += 4u)
    {
        rgba[i] = r;
        rgba[i + 1u] = g;
        rgba[i + 2u] = b;
        rgba[i + 3u] = a;
    }

    return EncodePngRgba(width, height, rgba);
}

std::vector<std::byte> MakeCheckerboardPngBytes(int32_t width, int32_t height)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);

    for (int32_t y = 0; y < height; ++y)
    {
        for (int32_t x = 0; x < width; ++x)
        {
            const uint8_t v = (((x + y) & 1) == 0) ? 0u : 255u;
            const size_t idx =
                ((static_cast<size_t>(y) * static_cast<size_t>(width)) + static_cast<size_t>(x)) * 4u;
            rgba[idx] = v;
            rgba[idx + 1u] = v;
            rgba[idx + 2u] = v;
            rgba[idx + 3u] = 255u;
        }
    }

    return EncodePngRgba(width, height, rgba);
}

uint32_t ComputeCrc32(std::span<const uint8_t> data) noexcept
{
    uint32_t crc = 0xFFFFFFFFu;

    for (const uint8_t byte : data)
    {
        crc ^= byte;

        for (int bit = 0; bit < 8; ++bit)
        {
            crc = ((crc & 1u) != 0u) ? ((crc >> 1u) ^ 0xEDB88320u) : (crc >> 1u);
        }
    }

    return ~crc;
}

uint32_t ComputeAdler32(std::span<const uint8_t> data) noexcept
{
    uint32_t a = 1u;
    uint32_t b = 0u;

    for (const uint8_t byte : data)
    {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }

    return (b << 16u) | a;
}

void AppendBeU32(std::vector<uint8_t>& out, uint32_t value)
{
    out.push_back(static_cast<uint8_t>((value >> 24u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<uint8_t>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<uint8_t>(value & 0xFFu));
}

void AppendPngChunk(std::vector<uint8_t>& out,
                    std::string_view chunk_type,
                    std::span<const uint8_t> payload)
{
    AppendBeU32(out, static_cast<uint32_t>(payload.size()));
    std::vector<uint8_t> crcInput;
    crcInput.reserve(4u + payload.size());

    for (size_t i = 0u; i < 4u; ++i)
    {
        crcInput.push_back(static_cast<uint8_t>(chunk_type[i]));
    }

    crcInput.insert(crcInput.end(), payload.begin(), payload.end());
    out.insert(out.end(), crcInput.begin(), crcInput.end());
    AppendBeU32(out, ComputeCrc32(crcInput));
}

std::vector<std::byte> Make16BitGrayPngBytes(int32_t width, int32_t height)
{
    // Minimal valid 16-bit grayscale PNG using an uncompressed zlib stored block.
    std::vector<uint8_t> png
    {
        137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u,
    };

    std::vector<uint8_t> ihdr;
    AppendBeU32(ihdr, static_cast<uint32_t>(width));
    AppendBeU32(ihdr, static_cast<uint32_t>(height));
    ihdr.push_back(16u); // bit depth 16
    ihdr.push_back(0u);  // grayscale
    ihdr.push_back(0u);  // deflate
    ihdr.push_back(0u);  // filter
    ihdr.push_back(0u);  // non-interlaced
    AppendPngChunk(png, "IHDR", ihdr);

    const size_t rowBytes = 1u + (static_cast<size_t>(width) * 2u);
    std::vector<uint8_t> raw(rowBytes * static_cast<size_t>(height), 0u);

    for (int32_t y = 0; y < height; ++y)
    {
        const size_t rowStart = static_cast<size_t>(y) * rowBytes;
        raw[rowStart] = 0u;

        for (int32_t x = 0; x < width; ++x)
        {
            const uint16_t val = static_cast<uint16_t>(((y * width) + x) * 16);
            raw[rowStart + 1u + (static_cast<size_t>(x) * 2u)] = static_cast<uint8_t>(val >> 8u);
            raw[rowStart + 2u + (static_cast<size_t>(x) * 2u)] = static_cast<uint8_t>(val & 0xFFu);
        }
    }

    std::vector<uint8_t> zlib;
    zlib.push_back(0x78u);
    zlib.push_back(0x01u);
    zlib.push_back(0x01u); // final stored block
    const uint16_t len = static_cast<uint16_t>(raw.size());
    const uint16_t nlen = static_cast<uint16_t>(~len);
    zlib.push_back(static_cast<uint8_t>(len & 0xFFu));
    zlib.push_back(static_cast<uint8_t>(len >> 8u));
    zlib.push_back(static_cast<uint8_t>(nlen & 0xFFu));
    zlib.push_back(static_cast<uint8_t>(nlen >> 8u));
    zlib.insert(zlib.end(), raw.begin(), raw.end());
    AppendBeU32(zlib, ComputeAdler32(raw));
    AppendPngChunk(png, "IDAT", zlib);
    AppendPngChunk(png, "IEND", {});

    std::vector<std::byte> out(png.size());
    std::memcpy(out.data(), png.data(), png.size());
    return out;
}

std::vector<std::byte> MakeRawR16Ktx2Bytes(int32_t width,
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

vy::cook::CanonicalMesh MakeLargeGridMesh(int32_t cols, int32_t rows)
{
    vy::cook::CanonicalMesh mesh{};
    const int32_t vx = cols + 1;
    const int32_t vz = rows + 1;
    mesh.Vertices.resize(static_cast<size_t>(vx) * static_cast<size_t>(vz));

    for (int32_t z = 0; z < vz; ++z)
    {
        const float fz = static_cast<float>(z) / static_cast<float>(rows);

        for (int32_t x = 0; x < vx; ++x)
        {
            const float fx = static_cast<float>(x) / static_cast<float>(cols);
            const size_t idx = (static_cast<size_t>(z) * static_cast<size_t>(vx)) + static_cast<size_t>(x);
            vy::cook::CanonicalVertex& v = mesh.Vertices[idx];
            v.Position = math::Float3{ fx * 100.0f, 0.25f * std::sin(fx * 6.0f), fz * 100.0f };
            v.Normal = math::Float3{ 0.0f, 1.0f, 0.0f };
            v.Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f };
            v.Uv0 = math::Float2{ fx, fz };
        }
    }

    mesh.Indices.reserve(static_cast<size_t>(cols) * static_cast<size_t>(rows) * 6u);

    for (int32_t z = 0; z < rows; ++z)
    {
        for (int32_t x = 0; x < cols; ++x)
        {
            const uint32_t v0 = static_cast<uint32_t>((z * vx) + x);
            const uint32_t v1 = v0 + 1u;
            const uint32_t v2 = v0 + static_cast<uint32_t>(vx);
            const uint32_t v3 = v2 + 1u;
            mesh.Indices.push_back(v0);
            mesh.Indices.push_back(v2);
            mesh.Indices.push_back(v1);
            mesh.Indices.push_back(v1);
            mesh.Indices.push_back(v2);
            mesh.Indices.push_back(v3);
        }
    }

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Parts.push_back(vy::cook::CanonicalMeshPart
                         {
                             .NodeName = "Grid",
                             .MaterialSlotName = "Ground",
                             .MaterialSlotIndex = 0,
                             .VertexOffset = 0,
                             .VertexCount = static_cast<int32_t>(mesh.Vertices.size()),
                             .IndexOffset = 0,
                             .IndexCount = static_cast<int32_t>(mesh.Indices.size()),
                             .Bounds = mesh.Bounds,
                         });
    return mesh;
}

bool MutateTexture2DField(std::string_view name,
                          const vy::BlobRef& alt_blob,
                          asset::Texture2D& mutated)
{
    if (name == "SourceBlob")
    {
        mutated.SourceBlob = alt_blob;
        return true;
    }

    if (name == "SourceFormat")
    {
        mutated.SourceFormat = asset::TextureSourceFormat::Jpeg;
        return true;
    }

    if (name == "ColorSpace")
    {
        mutated.ColorSpace = asset::TextureColorSpace::Linear;
        return true;
    }

    if (name == "Channels")
    {
        mutated.Channels = asset::TextureChannels
        {
            .R = std::string{ asset::channel::NormalX },
            .G = std::string{ asset::channel::NormalY },
            .B = std::string{ asset::channel::NormalZ },
            .A = {},
        };
        return true;
    }

    if (name == "AddressMode")
    {
        mutated.AddressMode = asset::TextureAddressMode::Clamp;
        return true;
    }

    if (name == "NormalY")
    {
        mutated.NormalY = asset::NormalYConvention::DirectXNegativeY;
        return true;
    }

    if (name == "MaxResolution")
    {
        mutated.MaxResolution = 512;
        return true;
    }

    if (name == "GenerateMips")
    {
        mutated.GenerateMips = false;
        return true;
    }

    if (name == "PreserveAlphaCoverage")
    {
        mutated.PreserveAlphaCoverage = true;
        return true;
    }

    if (name == "HeightMin")
    {
        mutated.HeightMin = -1.0f;
        return true;
    }

    if (name == "HeightMax")
    {
        mutated.HeightMax = 2.0f;
        return true;
    }

    return false;
}

bool MutateMaterialField(std::string_view name,
                         const vy::Ref<asset::Texture2D>& valid_tex_ref,
                         asset::Material& mutated)
{
    if (name == "ShadingModel")
    {
        mutated.ShadingModel = asset::MaterialShadingModel::Foliage;
        return true;
    }

    if (name == "AlphaMode")
    {
        mutated.AlphaMode = asset::MaterialAlphaMode::Mask;
        return true;
    }

    if (name == "AlphaCutoff")
    {
        mutated.AlphaCutoff = 0.25f;
        return true;
    }

    if (name == "DoubleSided")
    {
        mutated.DoubleSided = true;
        return true;
    }

    if (name == "BaseColorFactor")
    {
        mutated.BaseColorFactor = math::Float3{ 0.5f, 0.25f, 0.75f };
        return true;
    }

    if (name == "Opacity")
    {
        mutated.Opacity = 0.6f;
        return true;
    }

    if (name == "RoughnessFactor")
    {
        mutated.RoughnessFactor = 0.2f;
        return true;
    }

    if (name == "MetalnessFactor")
    {
        mutated.MetalnessFactor = 0.8f;
        return true;
    }

    if (name == "AoStrength")
    {
        mutated.AoStrength = 0.4f;
        return true;
    }

    if (name == "NormalStrength")
    {
        mutated.NormalStrength = 1.5f;
        return true;
    }

    if (name == "CavityStrength")
    {
        mutated.CavityStrength = 0.3f;
        return true;
    }

    if (name == "EmissiveColor")
    {
        mutated.EmissiveColor = math::Float3{ 0.9f, 0.1f, 0.1f };
        return true;
    }

    if (name == "EmissiveIntensity")
    {
        mutated.EmissiveIntensity = 5.0f;
        return true;
    }

    if (name == "UvScale")
    {
        mutated.UvScale = math::Float2{ 2.0f, 3.0f };
        return true;
    }

    if (name == "UvOffset")
    {
        mutated.UvOffset = math::Float2{ 0.1f, 0.2f };
        return true;
    }

    const std::array<std::pair<std::string_view, vy::Ref<asset::Texture2D> asset::Material::*>, 9> mapFields
    {
        std::pair{ std::string_view{ "BaseColorMap" }, &asset::Material::BaseColorMap },
        std::pair{ std::string_view{ "NormalMap" }, &asset::Material::NormalMap },
        std::pair{ std::string_view{ "SurfaceMap" }, &asset::Material::SurfaceMap },
        std::pair{ std::string_view{ "RoughnessMap" }, &asset::Material::RoughnessMap },
        std::pair{ std::string_view{ "MetalnessMap" }, &asset::Material::MetalnessMap },
        std::pair{ std::string_view{ "AoMap" }, &asset::Material::AoMap },
        std::pair{ std::string_view{ "EmissiveMap" }, &asset::Material::EmissiveMap },
        std::pair{ std::string_view{ "FxMap" }, &asset::Material::FxMap },
        std::pair{ std::string_view{ "HeightMap" }, &asset::Material::HeightMap },
    };

    for (const auto& [fieldName, memberPtr] : mapFields)
    {
        if (name == fieldName)
        {
            mutated.*memberPtr = valid_tex_ref;
            return true;
        }
    }

    return false;
}

bool MutateStaticMeshField(std::string_view name,
                           const vy::BlobRef& alt_blob,
                           const vy::AssetId& base_mat_id,
                           asset::StaticMesh& mutated)
{
    if (name == "SourceBlob")
    {
        mutated.SourceBlob = alt_blob;
        return true;
    }

    if (name == "SourceFormat")
    {
        mutated.SourceFormat = asset::MeshSourceFormat::MegapackMeshV3;
        return true;
    }

    if (name == "SubObjectLayout")
    {
        mutated.SubObjectLayout = asset::MeshSubObjectLayout::Variants;
        return true;
    }

    if (name == "SourceNodeFilter")
    {
        mutated.SourceNodeFilter = "Suzanne";
        return true;
    }

    if (name == "UnitScaleMeters")
    {
        mutated.UnitScaleMeters = 0.01f;
        return true;
    }

    if (name == "GenerateTangents")
    {
        mutated.GenerateTangents = false;
        return true;
    }

    if (name == "BuildClusters")
    {
        mutated.BuildClusters = false;
        return true;
    }

    if (name == "MaxClusterTriangles")
    {
        mutated.MaxClusterTriangles = 64;
        return true;
    }

    if (name == "DebrisRelativeSize")
    {
        mutated.DebrisRelativeSize = 0.05f;
        return true;
    }

    if (name == "MaterialSlots")
    {
        mutated.MaterialSlots.push_back(asset::StaticMeshSlot
                                        {
                                            .SlotName = "Monkey",
                                            .DefaultMaterial = vy::Ref<asset::Material>
                                            {
                                                .Id = base_mat_id,
                                                .PathHint = "mat/base",
                                                .Object = {},
                                            },
                                        });
        return true;
    }

    return false;
}

ParityCookOutcome LowerAndGetKey(const vy::Snapshot& snap,
                                 const vy::TypeRegistry& types,
                                 const vy::BlobStore& blobs,
                                 cc::SourceTable& sources,
                                 cc::ToolTable& tools,
                                 const vy::cook::CookRuleRegistry& rules,
                                 const cc::KindRegistry& kinds,
                                 const vy::AssetId& asset_id)
{
    vy::cook::SnapshotCookContext ctx{};
    ctx.Snap = &snap;
    ctx.Types = &types;
    ctx.Blobs = &blobs;
    ctx.Sources = &sources;
    ctx.Tools = &tools;
    ctx.Rules = &rules;

    vy::cook::SnapshotCookBuilder builder{ ctx };
    const vy::cook::LowerAssetResult lowered = builder.LowerAsset(asset_id);

    if (!lowered.Succeeded())
    {
        return ParityCookOutcome{ .LowerSucceeded = false };
    }

    cc::RecipeTable recipes;
    const vy::cook::CookIngestResult ingested = builder.Ingest(kinds, recipes);

    if (!ingested.Succeeded())
    {
        return ParityCookOutcome{ .LowerSucceeded = false };
    }

    ParityCookOutcome out{};
    out.LowerSucceeded = true;
    out.Key = recipes.Get(ingested.Ingest.NodeRecipes[lowered.Output.NodeIndex]).Key;

    std::vector<vy::VerityDiagnostic> diags;
    const vy::cook::MeshMaterialBindingTable table =
        vy::cook::BuildMeshMaterialBindingTable(builder, asset_id, diags);

    for (const vy::cook::MeshMaterialSlotBinding& slot : table.Slots)
    {
        out.SlotNames.push_back(slot.SlotName);
    }

    return out;
}
} // namespace
