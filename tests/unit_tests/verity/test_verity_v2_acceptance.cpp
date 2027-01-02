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
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "content/Key.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include "transcoder/basisu_file_headers.h"
#include "transcoder/basisu_transcoder.h"
#include "verity/AssetFile.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace vyaccept2
{
struct FoamPreset
{
    double Frequency{ 4.0 };
    double Coverage{ 0.55 };
    double RoughnessBias{ 0.25 };
    double NormalStrength{ 1.5 };
    int32_t TextureSize{ 64 };
};

struct FoamTexture
{
    double LayerScale{ 1.0 };
    vy::Ref<FoamPreset> Preset{};
    vy::Link<FoamPreset> PreviewLink{};
};

struct FoamTextureValues
{
    double LayerScale{ 1.0 };
};

struct FoamGraphPackParams
{
};

struct RawRgbaSourceParams
{
    uint32_t Width{ 64 };
    uint32_t Height{ 64 };
    uint32_t Seed{ 1 };
};

constexpr std::string_view k_FoamPresetType{ "vy.accept.FoamPreset" };
constexpr std::string_view k_FoamTextureType{ "vy.accept.FoamTexture" };
} // namespace vyaccept2

namespace foundation::reflect
{
template<>
struct Describe<vyaccept2::FoamPreset>
{
    using T = vyaccept2::FoamPreset;

    static constexpr std::string_view Name = vyaccept2::k_FoamPresetType;
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Frequency", &T::Frequency },
        Field<T, double>{ "Coverage", &T::Coverage },
        Field<T, double>{ "RoughnessBias", &T::RoughnessBias },
        Field<T, double>{ "NormalStrength", &T::NormalStrength },
        Field<T, int32_t>{ "TextureSize", &T::TextureSize },
    };
};

template<>
struct Describe<vyaccept2::FoamTexture>
{
    using T = vyaccept2::FoamTexture;

    static constexpr std::string_view Name = vyaccept2::k_FoamTextureType;
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "LayerScale", &T::LayerScale },
        Field<T, vy::Ref<vyaccept2::FoamPreset>>{ "Preset", &T::Preset },
        Field<T, vy::Link<vyaccept2::FoamPreset>>{ "PreviewLink", &T::PreviewLink },
    };
};

template<>
struct Describe<vyaccept2::FoamTextureValues>
{
    using T = vyaccept2::FoamTextureValues;

    static constexpr std::string_view Name = vyaccept2::k_FoamTextureType;
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "LayerScale", &T::LayerScale },
    };
};

template<>
struct Describe<vyaccept2::FoamGraphPackParams>
{
    static constexpr std::string_view Name = "vyaccept2.FoamGraphPackParams";
    static constexpr std::tuple<> Fields{};
};

template<>
struct Describe<vyaccept2::RawRgbaSourceParams>
{
    using T = vyaccept2::RawRgbaSourceParams;

    static constexpr std::string_view Name = "vyaccept2.RawRgbaSourceParams";
    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "Width", &T::Width },
        Field<T, uint32_t>{ "Height", &T::Height },
        Field<T, uint32_t>{ "Seed", &T::Seed },
    };
};
} // namespace foundation::reflect

namespace
{
constexpr float k_Pi = 3.14159265358979323846f;
constexpr float k_TwoPi = 2.0f * k_Pi;

[[nodiscard]] uint8_t QuantizeByte(float value) noexcept
{
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    return static_cast<uint8_t>(std::lround(clamped * 255.0f));
}

[[nodiscard]] float HashTileable(int32_t x, int32_t y, int32_t period, uint32_t seed) noexcept
{
    int32_t wx = x % period;

    if (wx < 0)
    {
        wx += period;
    }

    int32_t wy = y % period;

    if (wy < 0)
    {
        wy += period;
    }

    uint32_t h = static_cast<uint32_t>(wx) * 374761393u +
                 static_cast<uint32_t>(wy) * 668265263u +
                 seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return static_cast<float>(h & 0xFFFFFFu) / static_cast<float>(0x1000000u);
}

[[nodiscard]] float ValueNoiseTileable(float u, float v, int32_t period, uint32_t seed) noexcept
{
    const float fx = u * static_cast<float>(period);
    const float fy = v * static_cast<float>(period);
    const int32_t x0 = static_cast<int32_t>(std::floor(fx));
    const int32_t y0 = static_cast<int32_t>(std::floor(fy));
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);
    const float sx = tx * tx * (3.0f - 2.0f * tx);
    const float sy = ty * ty * (3.0f - 2.0f * ty);

    const float v00 = HashTileable(x0, y0, period, seed);
    const float v10 = HashTileable(x0 + 1, y0, period, seed);
    const float v01 = HashTileable(x0, y0 + 1, period, seed);
    const float v11 = HashTileable(x0 + 1, y0 + 1, period, seed);

    const float a = v00 + (v10 - v00) * sx;
    const float b = v01 + (v11 - v01) * sx;
    return a + (b - a) * sy;
}

[[nodiscard]] float CellularBubblesTileable(float u, float v, int32_t cells, uint32_t seed) noexcept
{
    const float fx = u * static_cast<float>(cells);
    const float fy = v * static_cast<float>(cells);
    const int32_t cx = static_cast<int32_t>(std::floor(fx));
    const int32_t cy = static_cast<int32_t>(std::floor(fy));

    float minDistSq = 10.0f;

    for (int32_t oy = -1; oy <= 1; ++oy)
    {
        for (int32_t ox = -1; ox <= 1; ++ox)
        {
            const int32_t nx = cx + ox;
            const int32_t ny = cy + oy;
            const float jx = HashTileable(nx, ny, cells, seed);
            const float jy = HashTileable(nx, ny, cells, seed + 17u);
            const float px = static_cast<float>(nx) + jx;
            const float py = static_cast<float>(ny) + jy;
            const float dx = px - fx;
            const float dy = py - fy;
            const float dSq = dx * dx + dy * dy;

            if (dSq < minDistSq)
            {
                minDistSq = dSq;
            }
        }
    }

    return std::clamp(1.0f - std::sqrt(minDistSq), 0.0f, 1.0f);
}

struct GeneratedFoamMaps
{
    int32_t Size{ 0 };
    std::vector<uint8_t> SurfaceRgba;
    std::vector<uint8_t> NormalXxxy;
};

[[nodiscard]] GeneratedFoamMaps GenerateProceduralFoam(const vyaccept2::FoamPreset& preset,
                                                       const vyaccept2::FoamTextureValues& values)
{
    const int32_t size = std::clamp(preset.TextureSize, 8, 256);
    const float freqScale = static_cast<float>(std::max(1.0, preset.Frequency * values.LayerScale));
    const int32_t basePeriod = std::max(2, static_cast<int32_t>(std::lround(freqScale)));
    const float coverage = std::clamp(static_cast<float>(preset.Coverage), 0.05f, 0.95f);
    const float roughBias = std::clamp(static_cast<float>(preset.RoughnessBias), 0.0f, 1.0f);
    const float normalStrength = std::clamp(static_cast<float>(preset.NormalStrength), 0.1f, 8.0f);

    const size_t pixelCount = static_cast<size_t>(size) * static_cast<size_t>(size);
    std::vector<float> heightField(pixelCount, 0.0f);
    std::vector<float> opacityField(pixelCount, 0.0f);
    std::vector<float> roughnessField(pixelCount, 0.0f);
    std::vector<float> luminanceField(pixelCount, 0.0f);

    for (int32_t y = 0; y < size; ++y)
    {
        const float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(size);

        for (int32_t x = 0; x < size; ++x)
        {
            const float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(size);
            const float bubble = CellularBubblesTileable(u, v, basePeriod, 101u);
            const float fbm0 = ValueNoiseTileable(u, v, basePeriod, 211u);
            const float fbm1 = ValueNoiseTileable(u, v, basePeriod * 2, 307u);
            const float fbm2 = ValueNoiseTileable(u, v, basePeriod * 4, 401u);
            const float fbm = fbm0 * 0.55f + fbm1 * 0.30f + fbm2 * 0.15f;

            const float raw = std::clamp(bubble * 0.55f + fbm * 0.45f, 0.0f, 1.0f);
            const float mask = std::clamp((raw - (1.0f - coverage)) / std::max(0.05f, coverage), 0.0f, 1.0f);
            const float height = std::clamp(mask * (0.4f + 0.6f * bubble), 0.0f, 1.0f);
            const float rough = std::clamp(roughBias + (1.0f - height) * 0.45f, 0.0f, 1.0f);
            const float luma = std::clamp(0.25f + mask * 0.65f + fbm1 * 0.10f, 0.0f, 1.0f);

            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x);
            opacityField[idx] = mask;
            heightField[idx] = height;
            roughnessField[idx] = rough;
            luminanceField[idx] = luma;
        }
    }

    GeneratedFoamMaps maps;
    maps.Size = size;
    maps.SurfaceRgba.resize(pixelCount * 4u);
    maps.NormalXxxy.resize(pixelCount * 4u);

    auto sampleHeight = [&](int32_t x, int32_t y) noexcept -> float
    {
        const int32_t wx = (x + size) % size;
        const int32_t wy = (y + size) % size;
        return heightField[static_cast<size_t>(wy) * static_cast<size_t>(size) + static_cast<size_t>(wx)];
    };

    for (int32_t y = 0; y < size; ++y)
    {
        for (int32_t x = 0; x < size; ++x)
        {
            const size_t idx = static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x);
            const size_t out = idx * 4u;

            maps.SurfaceRgba[out + 0] = QuantizeByte(opacityField[idx]);
            maps.SurfaceRgba[out + 1] = QuantizeByte(heightField[idx]);
            maps.SurfaceRgba[out + 2] = QuantizeByte(roughnessField[idx]);
            maps.SurfaceRgba[out + 3] = QuantizeByte(luminanceField[idx]);

            const float hL = sampleHeight(x - 1, y);
            const float hR = sampleHeight(x + 1, y);
            const float hD = sampleHeight(x, y - 1);
            const float hU = sampleHeight(x, y + 1);
            float nx = (hL - hR) * normalStrength;
            float ny = (hD - hU) * normalStrength;
            float nz = 1.0f;
            const float invLen = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
            nx *= invLen;
            ny *= invLen;
            nz *= invLen;

            const uint8_t encX = QuantizeByte(nx * 0.5f + 0.5f);
            const uint8_t encY = QuantizeByte(ny * 0.5f + 0.5f);
            const uint8_t encZ = QuantizeByte(nz * 0.5f + 0.5f);
            maps.NormalXxxy[out + 0] = encX;
            maps.NormalXxxy[out + 1] = encY;
            maps.NormalXxxy[out + 2] = encZ;
            maps.NormalXxxy[out + 3] = 255u;
        }
    }

    return maps;
}

struct FoamGraphPackKind
{
    static constexpr std::string_view Name{ "vy.accept.FoamGraphPack" };
    static constexpr uint32_t Version{ 1 };
    using Params = vyaccept2::FoamGraphPackParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Preset", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
        cc::Slot{ "Params", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Surface", cc::ArtifactKind::CpuBytes, vy::cook::k_RawRgbaPayload },
        cc::Output{ "Normal", cc::ArtifactKind::CpuBytes, vy::cook::k_RawRgbaPayload },
    };

    static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs inputs, cc::Context& context)
    {
        const auto preset = cc::DecodeAsset<vyaccept2::FoamPreset>(inputs.Get(0));

        if (!preset.has_value())
        {
            for (const cc::Diagnostic& diagnostic : preset.error())
            {
                context.Report(diagnostic);
            }

            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        const auto values = cc::DecodeAsset<vyaccept2::FoamTextureValues>(inputs.Get(1));

        if (!values.has_value())
        {
            for (const cc::Diagnostic& diagnostic : values.error())
            {
                context.Report(diagnostic);
            }

            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        const GeneratedFoamMaps maps = GenerateProceduralFoam(*preset, *values);

        cc::Artifact surfaceArtifact;
        surfaceArtifact.Kind = cc::ArtifactKind::CpuBytes;
        surfaceArtifact.Bytes = vy::cook::MakeRawRgbaImageBytes(maps.Size, maps.Size, maps.SurfaceRgba);

        cc::Artifact normalArtifact;
        normalArtifact.Kind = cc::ArtifactKind::CpuBytes;
        normalArtifact.Bytes = vy::cook::MakeRawRgbaImageBytes(maps.Size, maps.Size, maps.NormalXxxy);

        context.SetOutput(0, std::move(surfaceArtifact));
        context.SetOutput(1, std::move(normalArtifact));
        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }
};

struct RawRgbaSourceKind
{
    static constexpr std::string_view Name{ "vy.accept.RawRgbaSource" };
    static constexpr uint32_t Version{ 1 };
    using Params = vyaccept2::RawRgbaSourceParams;
    static constexpr std::array<cc::Slot, 0> Slots{};
    static constexpr std::array Outputs
    {
        cc::Output{ "Image", cc::ArtifactKind::CpuBytes, vy::cook::k_RawRgbaPayload },
    };

    static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs, cc::Context& context)
    {
        const int32_t w = static_cast<int32_t>(params.Width);
        const int32_t h = static_cast<int32_t>(params.Height);
        std::vector<uint8_t> rgba(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);

        for (int32_t y = 0; y < h; ++y)
        {
            for (int32_t x = 0; x < w; ++x)
            {
                const float angle = (static_cast<float>(x) / static_cast<float>(w)) * k_TwoPi;
                const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
                rgba[idx + 0] = QuantizeByte(0.5f + 0.45f * std::sin(angle + static_cast<float>(params.Seed)));
                rgba[idx + 1] = QuantizeByte(static_cast<float>(y) / static_cast<float>(h));
                rgba[idx + 2] = QuantizeByte(0.35f + 0.4f * std::cos(angle));
                rgba[idx + 3] = 255u;
            }
        }

        cc::Artifact artifact;
        artifact.Kind = cc::ArtifactKind::CpuBytes;
        artifact.Bytes = vy::cook::MakeRawRgbaImageBytes(w, h, rgba);
        context.SetOutput(0, std::move(artifact));
        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }
};

class TempDir
{
public:
    explicit TempDir(std::string_view prefix)
    {
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        root = std::filesystem::temp_directory_path() / (std::string{ prefix } + "_" + std::to_string(stamp));
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root / "assets", ec);
        std::filesystem::create_directories(root / "blobs", ec);
        std::filesystem::create_directories(root / "scratch", ec);
    }

    ~TempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    [[nodiscard]] const std::filesystem::path& Path() const noexcept
    {
        return root;
    }

private:
    std::filesystem::path root;
};

struct FoamCookOutputs
{
    uint32_t SurfaceNode{ 0 };
    uint32_t NormalNode{ 0 };
};

struct FoamRuleState
{
    cc::ToolDescription EncoderTool;
    std::map<vy::AssetId, FoamCookOutputs> NodesByAsset;
};

vy::cook::LowerAssetResult FoamTextureCookRule(vy::cook::SnapshotCookBuilder& builder,
                                               const vy::cook::LoweredAsset& asset,
                                               void* user_data)
{
    vy::cook::LowerAssetResult result{};
    auto* state = static_cast<FoamRuleState*>(user_data);

    if (state == nullptr || asset.Refs.empty())
    {
        result.Code = vy::VerityCode::InvalidOperation;
        return result;
    }

    const vy::cook::AddToolResult toolRes = builder.AddTool(state->EncoderTool);

    if (!toolRes.Succeeded())
    {
        result.Code = toolRes.Code;
        result.Diagnostics = toolRes.Diagnostics;
        return result;
    }

    cc::AuthoredNode packNode;
    packNode.KindName = std::string{ FoamGraphPackKind::Name };
    packNode.Params = cc::ParamsBox::Make(vyaccept2::FoamGraphPackParams{});
    const uint32_t packIndex = builder.AddNode(std::move(packNode));

    builder.AddEdge(asset.Refs[0].TargetOutput.NodeIndex,
                    asset.Refs[0].TargetOutput.OutputName,
                    packIndex,
                    "Preset");
    builder.AddEdge(asset.AssetNodeIndex, "Content", packIndex, "Params");

    cc::AuthoredNode surfaceNode;
    surfaceNode.KindName = std::string{ vy::cook::BasisEncodeKind::Name };
    surfaceNode.Params = cc::ParamsBox::Make(vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 1,
        .WrapMips = true,
    });
    const uint32_t surfaceIndex = builder.AddNode(std::move(surfaceNode));
    builder.AddEdge(toolRes.NodeIndex, "Tool", surfaceIndex, "Encoder");
    builder.AddEdge(packIndex, "Surface", surfaceIndex, "Source");

    cc::AuthoredNode normalNode;
    normalNode.KindName = std::string{ vy::cook::BasisEncodeKind::Name };
    normalNode.Params = cc::ParamsBox::Make(vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::NormalBc5,
        .PackLevel = 1,
        .WrapMips = true,
    });
    const uint32_t normalIndex = builder.AddNode(std::move(normalNode));
    builder.AddEdge(toolRes.NodeIndex, "Tool", normalIndex, "Encoder");
    builder.AddEdge(packIndex, "Normal", normalIndex, "Source");

    state->NodesByAsset[asset.Asset] = FoamCookOutputs{
        .SurfaceNode = surfaceIndex,
        .NormalNode = normalIndex,
    };

    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = surfaceIndex, .OutputName = "Ktx2" };
    return result;
}

[[nodiscard]] cc::ToolDescription EncoderToolDescription()
{
    const std::filesystem::path exePath{ VERITY_BASIS_ENCODER_PATH };
    return cc::ToolDescription{
        .Folder = exePath.parent_path(),
        .Program = exePath.filename().string(),
        .OtherFiles = {},
    };
}

[[nodiscard]] cc::ToolDescription CrashToolDescription()
{
    const std::filesystem::path exePath{ VERITY_CRASH_TOOL_PATH };
    return cc::ToolDescription{
        .Folder = exePath.parent_path(),
        .Program = exePath.filename().string(),
        .OtherFiles = {},
    };
}

void WaitUntilIdle(foundation::Scheduler& scheduler, cc::Executor& executor)
{
    while (!executor.Idle())
    {
        scheduler.Tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

[[nodiscard]] vy::Proposal MakeProposal(std::vector<vy::ProposalOp> ops, std::string description)
{
    vy::Proposal proposal;
    proposal.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "v2_acceptance" };
    proposal.Ops = std::move(ops);
    proposal.Description = std::move(description);
    return proposal;
}

[[nodiscard]] vy::OpCreateAsset MakeCreateOp(const vy::AssetId& id,
                                             std::string_view type,
                                             std::string_view logical_path,
                                             std::string_view name,
                                             std::string data_json,
                                             std::optional<vy::AssetId> prototype)
{
    vy::OpCreateAsset op;
    op.Asset = id;
    op.Type = std::string{ type };
    op.LogicalPath = std::string{ logical_path };
    op.Name = std::string{ name };
    op.InitialDataJson = std::move(data_json);
    op.Prototype = prototype;
    return op;
}

template<typename T>
[[nodiscard]] std::string EncodeData(const T& value)
{
    const vy::EncodeDataResult encoded =
        vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
    EXPECT_TRUE(encoded.Succeeded());
    return encoded.DataJson;
}

void RegisterAcceptanceTypes(vy::TypeRegistry& types)
{
    ASSERT_TRUE((types.Register<vyaccept2::FoamPreset>(
        vy::TypeRegistrationSpec{
            .Name = std::string{ vyaccept2::k_FoamPresetType },
            .ShortType = "foam_preset",
            .SchemaVersion = 1,
            .Storage = vy::StorageKind::Leaf,
            .Migrations = {},
            .Validator = nullptr,
        }).Succeeded()));

    ASSERT_TRUE((types.Register<vyaccept2::FoamTexture>(
        vy::TypeRegistrationSpec{
            .Name = std::string{ vyaccept2::k_FoamTextureType },
            .ShortType = "foam_texture",
            .SchemaVersion = 1,
            .Storage = vy::StorageKind::Leaf,
            .Migrations = {},
            .Validator = nullptr,
        }).Succeeded()));

    types.Freeze();
}

void RegisterAcceptanceKinds(cc::KindRegistry& kinds)
{
    ASSERT_TRUE(kinds.Register<cc::AssetKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<cc::ToolKind>().has_value());
    ASSERT_TRUE(kinds.Register<FoamGraphPackKind>().has_value());
    ASSERT_TRUE(kinds.Register<RawRgbaSourceKind>().has_value());
    ASSERT_TRUE(kinds.Register<vy::cook::BasisEncodeKind>().has_value());
    kinds.Freeze();
}

[[nodiscard]] bool HasAnyNonZeroByte(std::span<const uint8_t> bytes) noexcept
{
    return std::any_of(bytes.begin(), bytes.end(), [](uint8_t b) noexcept { return b != 0u; });
}

struct TranscodedSummary
{
    std::vector<uint8_t> Level0Rgba;
    double MeanR{ 0.0 };
    double MeanG{ 0.0 };
    double MeanB{ 0.0 };
    double MeanA{ 0.0 };
    double VarianceR{ 0.0 };
};

[[nodiscard]] TranscodedSummary VerifyAndTranscodeKtx2(std::span<const std::byte> ktx2_bytes,
                                                      uint32_t expected_size,
                                                      uint32_t expected_levels,
                                                      basist::transcoder_texture_format bc_format)
{
    basist::basisu_transcoder_init();
    basist::ktx2_transcoder transcoder;

    EXPECT_TRUE(transcoder.init(ktx2_bytes.data(), static_cast<uint32_t>(ktx2_bytes.size())));
    EXPECT_EQ(transcoder.get_width(), expected_size);
    EXPECT_EQ(transcoder.get_height(), expected_size);
    EXPECT_EQ(transcoder.get_levels(), expected_levels);
    EXPECT_EQ(transcoder.get_basis_tex_format(), basist::basis_tex_format::cUASTC_LDR_4x4);
    EXPECT_TRUE(transcoder.start_transcoding());

    for (uint32_t level = 0u; level < expected_levels; ++level)
    {
        basist::ktx2_image_level_info info{};
        EXPECT_TRUE(transcoder.get_image_level_info(info, level, 0u, 0u));
        const uint32_t bcBytes =
            basist::basis_compute_transcoded_image_size_in_bytes(bc_format, info.m_orig_width, info.m_orig_height);
        const uint32_t bytesPerBlock = basist::basis_get_bytes_per_block_or_pixel(bc_format);
        std::vector<uint8_t> blocks(bcBytes, 0u);
        EXPECT_TRUE(transcoder.transcode_image_level(
            level,
            0u,
            0u,
            blocks.data(),
            bcBytes / bytesPerBlock,
            bc_format,
            0u,
            0u,
            0u,
            -1,
            -1,
            nullptr));
        EXPECT_TRUE(HasAnyNonZeroByte(blocks)) << "mip level " << level;
    }

    TranscodedSummary summary;
    const uint32_t rgbaBytes = expected_size * expected_size * 4u;
    summary.Level0Rgba.resize(rgbaBytes, 0u);
    EXPECT_TRUE(transcoder.transcode_image_level(
        0u,
        0u,
        0u,
        summary.Level0Rgba.data(),
        expected_size * expected_size,
        basist::transcoder_texture_format::cTFRGBA32,
        0u,
        0u,
        0u,
        -1,
        -1,
        nullptr));

    const double count = static_cast<double>(expected_size) * static_cast<double>(expected_size);
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    double sumA = 0.0;

    for (size_t i = 0; i < rgbaBytes; i += 4u)
    {
        sumR += static_cast<double>(summary.Level0Rgba[i + 0]);
        sumG += static_cast<double>(summary.Level0Rgba[i + 1]);
        sumB += static_cast<double>(summary.Level0Rgba[i + 2]);
        sumA += static_cast<double>(summary.Level0Rgba[i + 3]);
    }

    summary.MeanR = sumR / count;
    summary.MeanG = sumG / count;
    summary.MeanB = sumB / count;
    summary.MeanA = sumA / count;

    double varSum = 0.0;

    for (size_t i = 0; i < rgbaBytes; i += 4u)
    {
        const double diff = static_cast<double>(summary.Level0Rgba[i + 0]) - summary.MeanR;
        varSum += diff * diff;
    }

    summary.VarianceR = varSum / count;
    return summary;
}

[[nodiscard]] bool HasDiagnosticCode(std::span<const cc::Diagnostic> diagnostics, cc::DiagnosticCode code) noexcept
{
    return std::any_of(diagnostics.begin(), diagnostics.end(), [code](const cc::Diagnostic& d) noexcept
    {
        return d.Code == code;
    });
}
} // namespace

TEST(VerityV2Acceptance, FoamGraphCooksToLayeredBasisBcTexturesAndSelectivelyRecooksOnBasePresetEdit)
{
    TempDir tempDir{ "verity_v2_accept_foam" };
    vy::TypeRegistry types;
    RegisterAcceptanceTypes(types);

    cc::KindRegistry kinds;
    RegisterAcceptanceKinds(kinds);

    vy::HostOptions hostOptions;
    hostOptions.EnableFileWatcher = false;
    hostOptions.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(tempDir.Path(), types, hostOptions).Succeeded());

    const vy::AssetId basePresetId{ .High = 0x1111111111114111ull, .Low = 0x8111111111111101ull };
    const vy::AssetId derivedPresetId{ .High = 0x1111111111114111ull, .Low = 0x8111111111111102ull };
    const vy::AssetId foamAssetId{ .High = 0x1111111111114111ull, .Low = 0x8111111111111103ull };
    const vy::AssetId unrelatedPresetId{ .High = 0x1111111111114111ull, .Low = 0x8111111111111104ull };
    const vy::AssetId unrelatedFoamId{ .High = 0x1111111111114111ull, .Low = 0x8111111111111105ull };

    const vyaccept2::FoamPreset basePresetData{
        .Frequency = 4.0,
        .Coverage = 0.55,
        .RoughnessBias = 0.25,
        .NormalStrength = 1.5,
        .TextureSize = 64,
    };
    const vyaccept2::FoamPreset derivedPresetData{
        .Frequency = 4.0,
        .Coverage = 0.55,
        .RoughnessBias = 0.40,
        .NormalStrength = 1.5,
        .TextureSize = 64,
    };
    const vyaccept2::FoamTexture foamTextureData{
        .LayerScale = 1.0,
        .Preset = vy::Ref<vyaccept2::FoamPreset>{ .Id = derivedPresetId },
        .PreviewLink = vy::Link<vyaccept2::FoamPreset>{ .Id = basePresetId },
    };
    const vyaccept2::FoamPreset unrelatedPresetData{
        .Frequency = 3.0,
        .Coverage = 0.45,
        .RoughnessBias = 0.30,
        .NormalStrength = 1.2,
        .TextureSize = 64,
    };
    const vyaccept2::FoamTexture unrelatedFoamData{
        .LayerScale = 1.5,
        .Preset = vy::Ref<vyaccept2::FoamPreset>{ .Id = unrelatedPresetId },
        .PreviewLink = {},
    };

    const vy::CommitResult seedCommit = host.GetCommitter().Submit(MakeProposal(
        {
            MakeCreateOp(basePresetId,
                         vyaccept2::k_FoamPresetType,
                         "ocean/foam_base",
                         "FoamBasePreset",
                         EncodeData(basePresetData),
                         std::nullopt),
            MakeCreateOp(derivedPresetId,
                         vyaccept2::k_FoamPresetType,
                         "ocean/foam_derived",
                         "FoamDerivedPreset",
                         R"({"RoughnessBias":0.4})",
                         basePresetId),
            MakeCreateOp(foamAssetId,
                         vyaccept2::k_FoamTextureType,
                         "ocean/foam_tex",
                         "FoamTextureAsset",
                         EncodeData(foamTextureData),
                         std::nullopt),
            MakeCreateOp(unrelatedPresetId,
                         vyaccept2::k_FoamPresetType,
                         "ocean/unrelated_preset",
                         "UnrelatedPreset",
                         EncodeData(unrelatedPresetData),
                         std::nullopt),
            MakeCreateOp(unrelatedFoamId,
                         vyaccept2::k_FoamTextureType,
                         "ocean/unrelated_foam",
                         "UnrelatedFoamAsset",
                         EncodeData(unrelatedFoamData),
                         std::nullopt),
        },
        "seed foam acceptance graph"));
    ASSERT_TRUE(seedCommit.Succeeded());

    FoamRuleState ruleState;
    ruleState.EncoderTool = EncoderToolDescription();

    vy::cook::CookRuleRegistry rules;
    rules.Register(vyaccept2::k_FoamTextureType, &FoamTextureCookRule, &ruleState);

    cc::SourceTable sources;
    cc::ToolTable tools;
    cc::RecipeTable recipes;
    std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> scratch =
        cc::ScratchFolder::Open(tempDir.Path() / "scratch");
    ASSERT_TRUE(scratch.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    cc::Root foamSurfaceRoot{ executor };
    cc::Root foamNormalRoot{ executor };
    cc::Root unrelatedSurfaceRoot{ executor };
    cc::Root unrelatedNormalRoot{ executor };

    cc::RecipeId foamSurfaceRecipe1{};
    cc::RecipeId foamNormalRecipe1{};
    cc::RecipeId unrelatedSurfaceRecipe1{};
    cc::RecipeId unrelatedNormalRecipe1{};
    TranscodedSummary surfaceSummary1;

    // 1. Initial cook of FoamTextureAsset and UnrelatedFoamAsset.
    vy::SnapshotHandle snap1 = host.ReadSnapshot();
    ASSERT_TRUE(snap1.IsValid());
    ruleState.NodesByAsset.clear();
    vy::cook::SnapshotCookBuilder builder1{ vy::cook::SnapshotCookContext{
        .Snap = snap1.Get(),
        .Types = &types,
        .Blobs = &host.Blobs(),
        .Sources = &sources,
        .Tools = &tools,
        .Rules = &rules,
    } };
    ASSERT_TRUE(builder1.LowerAsset(foamAssetId).Succeeded());
    ASSERT_TRUE(builder1.LowerAsset(unrelatedFoamId).Succeeded());

    const vy::cook::CookIngestResult ingest1 = builder1.Ingest(kinds, recipes);
    ASSERT_TRUE(ingest1.Succeeded());

    const FoamCookOutputs foamNodes1 = ruleState.NodesByAsset.at(foamAssetId);
    const FoamCookOutputs unrelatedNodes1 = ruleState.NodesByAsset.at(unrelatedFoamId);
    foamSurfaceRecipe1 = ingest1.Ingest.NodeRecipes[foamNodes1.SurfaceNode];
    foamNormalRecipe1 = ingest1.Ingest.NodeRecipes[foamNodes1.NormalNode];
    unrelatedSurfaceRecipe1 = ingest1.Ingest.NodeRecipes[unrelatedNodes1.SurfaceNode];
    unrelatedNormalRecipe1 = ingest1.Ingest.NodeRecipes[unrelatedNodes1.NormalNode];

    foamSurfaceRoot.Retarget(foamSurfaceRecipe1, cc::Transience::Committed);
    foamNormalRoot.Retarget(foamNormalRecipe1, cc::Transience::Committed);
    unrelatedSurfaceRoot.Retarget(unrelatedSurfaceRecipe1, cc::Transience::Committed);
    unrelatedNormalRoot.Retarget(unrelatedNormalRecipe1, cc::Transience::Committed);
    WaitUntilIdle(scheduler, executor);

    ASSERT_EQ(foamSurfaceRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(foamNormalRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(unrelatedSurfaceRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(unrelatedNormalRoot.View().State, cc::TargetState::Succeeded);

    const std::span<const std::byte> surfaceKtx2 =
        executor.Artifacts().Get(foamSurfaceRoot.View().Outputs[0]).ReadBytes();
    const std::span<const std::byte> normalKtx2 =
        executor.Artifacts().Get(foamNormalRoot.View().Outputs[0]).ReadBytes();

    surfaceSummary1 = VerifyAndTranscodeKtx2(
        surfaceKtx2, 64u, 7u, basist::transcoder_texture_format::cTFBC7_RGBA);
    const TranscodedSummary normalSummary1 = VerifyAndTranscodeKtx2(
        normalKtx2, 64u, 7u, basist::transcoder_texture_format::cTFBC5_RG);

    const GeneratedFoamMaps expectedMaps = GenerateProceduralFoam(
        derivedPresetData, vyaccept2::FoamTextureValues{ .LayerScale = foamTextureData.LayerScale });
    double expectedSumR = 0.0;
    double expectedNormalSumX = 0.0;
    double expectedNormalSumY = 0.0;

    for (size_t i = 0; i < expectedMaps.SurfaceRgba.size(); i += 4u)
    {
        expectedSumR += static_cast<double>(expectedMaps.SurfaceRgba[i + 0]);
        expectedNormalSumX += static_cast<double>(expectedMaps.NormalXxxy[i + 0]);
        expectedNormalSumY += static_cast<double>(expectedMaps.NormalXxxy[i + 1]);
    }

    const double texelCount = 64.0 * 64.0;
    const double expectedMeanR = expectedSumR / texelCount;
    const double expectedNormalMeanX = expectedNormalSumX / texelCount;
    const double expectedNormalMeanY = expectedNormalSumY / texelCount;
    EXPECT_NEAR(surfaceSummary1.MeanR, expectedMeanR, 8.0);
    EXPECT_GT(surfaceSummary1.VarianceR, 100.0);

    // Verify VerityBasisEncoder --normal swizzled RGB tangent normals to Basis BC5 XXXY (R=G=B=X, A=Y != 255).
    EXPECT_NEAR(normalSummary1.MeanR, expectedNormalMeanX, 8.0);
    EXPECT_NEAR(normalSummary1.MeanG, expectedNormalMeanX, 8.0);
    EXPECT_NEAR(normalSummary1.MeanB, expectedNormalMeanX, 8.0);
    EXPECT_NEAR(normalSummary1.MeanA, expectedNormalMeanY, 8.0);
    EXPECT_LT(normalSummary1.MeanA, 200.0);

    double normalVarA = 0.0;

    for (size_t i = 0; i < normalSummary1.Level0Rgba.size(); i += 4u)
    {
        const double diffA = static_cast<double>(normalSummary1.Level0Rgba[i + 3]) - normalSummary1.MeanA;
        normalVarA += diffA * diffA;
    }

    normalVarA /= texelCount;
    EXPECT_GT(normalVarA, 10.0);

    // 2. Identity invariance: move path and edit PreviewLink -> identical RecipeIds and 0 new runs.
    const uint64_t runsAfterInitial = executor.RunsStarted();
    vy::OpMoveAsset moveBase{ .Asset = basePresetId, .NewLogicalPath = "ocean/moved/foam_base_moved" };
    vy::OpMoveAsset moveFoam{ .Asset = foamAssetId, .NewLogicalPath = "ocean/moved/foam_tex_moved" };
    vy::OpSetField setPreviewLink{
        .Asset = foamAssetId,
        .Object = {},
        .FieldPath = "PreviewLink",
        .ValueJson = "null",
    };

    const vy::CommitResult renameMoveCommit = host.GetCommitter().Submit(
        MakeProposal({ moveBase, moveFoam, setPreviewLink },
                     "move assets and clear preview link"));
    ASSERT_TRUE(renameMoveCommit.Succeeded());

    snap1.Reset();
    vy::SnapshotHandle snap2 = host.ReadSnapshot();
    ASSERT_TRUE(snap2.IsValid());
    ruleState.NodesByAsset.clear();
    vy::cook::SnapshotCookBuilder builder2{ vy::cook::SnapshotCookContext{
        .Snap = snap2.Get(),
        .Types = &types,
        .Blobs = &host.Blobs(),
        .Sources = &sources,
        .Tools = &tools,
        .Rules = &rules,
    } };
    ASSERT_TRUE(builder2.LowerAsset(foamAssetId).Succeeded());
    ASSERT_TRUE(builder2.LowerAsset(unrelatedFoamId).Succeeded());

    const vy::cook::CookIngestResult ingest2 = builder2.Ingest(kinds, recipes);
    ASSERT_TRUE(ingest2.Succeeded());

    const FoamCookOutputs foamNodes2 = ruleState.NodesByAsset.at(foamAssetId);
    const FoamCookOutputs unrelatedNodes2 = ruleState.NodesByAsset.at(unrelatedFoamId);
    EXPECT_EQ(ingest2.Ingest.NodeRecipes[foamNodes2.SurfaceNode], foamSurfaceRecipe1);
    EXPECT_EQ(ingest2.Ingest.NodeRecipes[foamNodes2.NormalNode], foamNormalRecipe1);
    EXPECT_EQ(ingest2.Ingest.NodeRecipes[unrelatedNodes2.SurfaceNode], unrelatedSurfaceRecipe1);
    EXPECT_EQ(ingest2.Ingest.NodeRecipes[unrelatedNodes2.NormalNode], unrelatedNormalRecipe1);

    foamSurfaceRoot.Retarget(ingest2.Ingest.NodeRecipes[foamNodes2.SurfaceNode], cc::Transience::Committed);
    foamNormalRoot.Retarget(ingest2.Ingest.NodeRecipes[foamNodes2.NormalNode], cc::Transience::Committed);
    unrelatedSurfaceRoot.Retarget(ingest2.Ingest.NodeRecipes[unrelatedNodes2.SurfaceNode], cc::Transience::Committed);
    unrelatedNormalRoot.Retarget(ingest2.Ingest.NodeRecipes[unrelatedNodes2.NormalNode], cc::Transience::Committed);
    WaitUntilIdle(scheduler, executor);
    EXPECT_EQ(executor.RunsStarted(), runsAfterInitial);

    // 3. Selective re-cook on base prototype edit: FoamTextureAsset re-cooks, UnrelatedFoamAsset does not.
    const vy::CommitResult editCoverageCommit = host.GetCommitter().Submit(MakeProposal(
        {
            vy::OpSetField{
                .Asset = basePresetId,
                .Object = {},
                .FieldPath = "Coverage",
                .ValueJson = "0.85",
            },
        },
        "increase base foam coverage"));
    ASSERT_TRUE(editCoverageCommit.Succeeded());

    snap2.Reset();
    vy::SnapshotHandle snap3 = host.ReadSnapshot();
    ASSERT_TRUE(snap3.IsValid());
    ruleState.NodesByAsset.clear();
    vy::cook::SnapshotCookBuilder builder3{ vy::cook::SnapshotCookContext{
        .Snap = snap3.Get(),
        .Types = &types,
        .Blobs = &host.Blobs(),
        .Sources = &sources,
        .Tools = &tools,
        .Rules = &rules,
    } };
    ASSERT_TRUE(builder3.LowerAsset(foamAssetId).Succeeded());
    ASSERT_TRUE(builder3.LowerAsset(unrelatedFoamId).Succeeded());

    const vy::cook::CookIngestResult ingest3 = builder3.Ingest(kinds, recipes);
    ASSERT_TRUE(ingest3.Succeeded());

    const FoamCookOutputs foamNodes3 = ruleState.NodesByAsset.at(foamAssetId);
    const FoamCookOutputs unrelatedNodes3 = ruleState.NodesByAsset.at(unrelatedFoamId);
    const cc::RecipeId foamSurfaceRecipe3 = ingest3.Ingest.NodeRecipes[foamNodes3.SurfaceNode];
    const cc::RecipeId foamNormalRecipe3 = ingest3.Ingest.NodeRecipes[foamNodes3.NormalNode];
    const cc::RecipeId unrelatedSurfaceRecipe3 = ingest3.Ingest.NodeRecipes[unrelatedNodes3.SurfaceNode];
    const cc::RecipeId unrelatedNormalRecipe3 = ingest3.Ingest.NodeRecipes[unrelatedNodes3.NormalNode];

    EXPECT_NE(foamSurfaceRecipe3, foamSurfaceRecipe1);
    EXPECT_NE(foamNormalRecipe3, foamNormalRecipe1);
    EXPECT_EQ(unrelatedSurfaceRecipe3, unrelatedSurfaceRecipe1);
    EXPECT_EQ(unrelatedNormalRecipe3, unrelatedNormalRecipe1);

    foamSurfaceRoot.Retarget(foamSurfaceRecipe3, cc::Transience::Committed);
    foamNormalRoot.Retarget(foamNormalRecipe3, cc::Transience::Committed);
    unrelatedSurfaceRoot.Retarget(unrelatedSurfaceRecipe3, cc::Transience::Committed);
    unrelatedNormalRoot.Retarget(unrelatedNormalRecipe3, cc::Transience::Committed);
    WaitUntilIdle(scheduler, executor);

    ASSERT_EQ(foamSurfaceRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(foamNormalRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(unrelatedSurfaceRoot.View().State, cc::TargetState::Succeeded);
    ASSERT_EQ(unrelatedNormalRoot.View().State, cc::TargetState::Succeeded);

    const std::span<const std::byte> surfaceKtx2Updated =
        executor.Artifacts().Get(foamSurfaceRoot.View().Outputs[0]).ReadBytes();
    const TranscodedSummary surfaceSummary3 = VerifyAndTranscodeKtx2(
        surfaceKtx2Updated, 64u, 7u, basist::transcoder_texture_format::cTFBC7_RGBA);
    EXPECT_GT(surfaceSummary3.MeanR, surfaceSummary1.MeanR + 10.0);

    snap3.Reset();
    foamSurfaceRoot.Clear();
    foamNormalRoot.Clear();
    unrelatedSurfaceRoot.Clear();
    unrelatedNormalRoot.Clear();
    executor.Shutdown();
    WaitUntilIdle(scheduler, executor);
    host.Close();
}

TEST(VerityV2Acceptance, CrashingBasisEncoderBreaksKindKeepsHostAliveAndRecoversOnReset)
{
    TempDir tempDir{ "verity_v2_accept_crash" };
    vy::TypeRegistry types;
    RegisterAcceptanceTypes(types);

    cc::KindRegistry kinds;
    RegisterAcceptanceKinds(kinds);
    const std::optional<cc::KindId> basisKindId = kinds.Find(vy::cook::BasisEncodeKind::Name);
    ASSERT_TRUE(basisKindId.has_value());

    vy::HostOptions hostOptions;
    hostOptions.EnableFileWatcher = false;
    hostOptions.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(tempDir.Path(), types, hostOptions).Succeeded());

    const vy::AssetId presetId{ .High = 0x2222222222224222ull, .Low = 0x8222222222222201ull };
    ASSERT_TRUE(host.GetCommitter().Submit(MakeProposal(
        {
            MakeCreateOp(presetId,
                         vyaccept2::k_FoamPresetType,
                         "crash/preset",
                         "CrashPreset",
                         EncodeData(vyaccept2::FoamPreset{}),
                         std::nullopt),
        },
        "seed crash test preset")).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable tools;
    cc::RecipeTable recipes;
    std::expected<std::unique_ptr<cc::ScratchFolder>, cc::Diagnostic> scratch =
        cc::ScratchFolder::Open(tempDir.Path() / "scratch");
    ASSERT_TRUE(scratch.has_value());

    const std::expected<foundation::content::BlobKey, cc::Diagnostic> toolKey =
        tools.Add(EncoderToolDescription());
    ASSERT_TRUE(toolKey.has_value());

    const std::expected<foundation::content::BlobKey, cc::Diagnostic> crashToolKey =
        tools.Add(CrashToolDescription());
    ASSERT_TRUE(crashToolKey.has_value());

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeToolNode(*toolKey)); // 0
    graph.Nodes.push_back(cc::MakeToolNode(*crashToolKey)); // 1
    graph.Nodes.push_back(cc::AuthoredNode{
        .KindName = std::string{ RawRgbaSourceKind::Name },
        .Params = cc::ParamsBox::Make(vyaccept2::RawRgbaSourceParams{ .Width = 32, .Height = 32, .Seed = 7 }),
    }); // 2

    auto addEncode = [&](uint32_t encoder_node, vy::cook::BasisEncodeParams params) -> uint32_t
    {
        const uint32_t idx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::AuthoredNode{
            .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
            .Params = cc::ParamsBox::Make(params),
        });
        graph.Edges.push_back(cc::AuthoredEdge{ encoder_node, "Tool", idx, "Encoder" });
        graph.Edges.push_back(cc::AuthoredEdge{ 2u, "Image", idx, "Source" });
        return idx;
    };

    const uint32_t validNode = addEncode(0u, vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 1,
        .WrapMips = true,
    });
    const uint32_t crashNode0 = addEncode(1u, vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 0,
        .WrapMips = true,
    });
    const uint32_t crashNode1 = addEncode(1u, vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 1,
        .WrapMips = true,
    });
    const uint32_t crashNode2 = addEncode(1u, vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 2,
        .WrapMips = true,
    });
    const uint32_t recoveryNode = addEncode(0u, vy::cook::BasisEncodeParams{
        .Mode = vy::cook::BasisLayerMode::LinearData,
        .PackLevel = 3,
        .WrapMips = true,
    });

    const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
        cc::Ingest(graph, kinds, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 2 };
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);
    executor.UseWorkers(workers);
    executor.UseTools(tools, **scratch);

    cc::Root validRoot{ executor };
    validRoot.Retarget(ingest->NodeRecipes[validNode], cc::Transience::Committed);
    WaitUntilIdle(scheduler, executor);
    ASSERT_EQ(validRoot.View().State, cc::TargetState::Succeeded);

    cc::Root crashRoot{ executor };
    for (const uint32_t nodeIdx : { crashNode0, crashNode1, crashNode2 })
    {
        crashRoot.Retarget(ingest->NodeRecipes[nodeIdx], cc::Transience::Transient);
        WaitUntilIdle(scheduler, executor);
        const cc::RootView view = crashRoot.View();
        ASSERT_EQ(view.State, cc::TargetState::Failed);
        EXPECT_TRUE(HasDiagnosticCode(executor.FailureDiagnostics(view.Error.Failure),
                                      cc::DiagnosticCode::ToolCrashed));
    }

    const std::vector<cc::KindId> brokenAfter3 = executor.BrokenKinds();
    ASSERT_EQ(brokenAfter3.size(), 1u);
    EXPECT_EQ(brokenAfter3[0], *basisKindId);

    // 4th distinct run is refused immediately with KindBroken without launching a child process.
    cc::Root recoveryRoot{ executor };
    recoveryRoot.Retarget(ingest->NodeRecipes[recoveryNode], cc::Transience::Committed);
    WaitUntilIdle(scheduler, executor);
    EXPECT_EQ(recoveryRoot.View().State, cc::TargetState::Failed);
    EXPECT_EQ(recoveryRoot.View().Error.Code, cc::ContentErrorCode::KindBroken);
    EXPECT_TRUE(HasDiagnosticCode(executor.FailureDiagnostics(recoveryRoot.View().Error.Failure),
                                  cc::DiagnosticCode::KindBroken));

    // Host remains alive and earlier valid cached output remains usable.
    ASSERT_TRUE(host.GetCommitter().Submit(MakeProposal(
        {
            vy::OpSetField{
                .Asset = presetId,
                .Object = {},
                .FieldPath = "Coverage",
                .ValueJson = "0.70",
            },
        },
        "commit while basis kind is broken")).Succeeded());
    EXPECT_EQ(validRoot.View().State, cc::TargetState::Succeeded);
    (void)VerifyAndTranscodeKtx2(
        executor.Artifacts().Get(validRoot.View().Outputs[0]).ReadBytes(),
        32u,
        6u,
        basist::transcoder_texture_format::cTFBC7_RGBA);

    // Reset broken kind and verify recovery succeeds and produces valid BC7 blocks.
    executor.ResetBrokenKind(*basisKindId);
    EXPECT_TRUE(executor.BrokenKinds().empty());
    WaitUntilIdle(scheduler, executor);

    ASSERT_EQ(recoveryRoot.View().State, cc::TargetState::Succeeded);
    (void)VerifyAndTranscodeKtx2(
        executor.Artifacts().Get(recoveryRoot.View().Outputs[0]).ReadBytes(),
        32u,
        6u,
        basist::transcoder_texture_format::cTFBC7_RGBA);

    validRoot.Clear();
    crashRoot.Clear();
    recoveryRoot.Clear();
    executor.Shutdown();
    WaitUntilIdle(scheduler, executor);
    host.Close();
}

TEST(VerityV2Acceptance, RealMegascansMasterKtx2TranscodesThroughSourceNodeWhenPresent)
{
    const std::filesystem::path masterPath{ "E:/Megascans/packed/4k/olseA0/olseA0_basecolor.ktx2" };

    if (!std::filesystem::exists(masterPath))
    {
        GTEST_SKIP() << "Megascans master KTX2 not present at " << masterPath.string();
    }

    cc::KindRegistry kinds;
    RegisterAcceptanceKinds(kinds);

    cc::SourceTable sources;
    const std::expected<foundation::content::BlobKey, cc::Diagnostic> key = sources.Add(masterPath);
    ASSERT_TRUE(key.has_value());

    cc::AuthoredGraph graph;
    graph.Nodes.push_back(cc::MakeSourceNode(*key));

    cc::RecipeTable recipes;
    const std::expected<cc::IngestResult, std::vector<cc::Diagnostic>> ingest =
        cc::Ingest(graph, kinds, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    cc::Executor executor{ scheduler, kinds, recipes };
    executor.UseSources(sources);

    cc::Root root{ executor };
    root.Retarget(ingest->NodeRecipes[0], cc::Transience::Transient);
    WaitUntilIdle(scheduler, executor);
    ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);

    const std::span<const std::byte> ktx2Bytes =
        executor.Artifacts().Get(root.View().Outputs[0]).ReadBytes();
    ASSERT_FALSE(ktx2Bytes.empty());

    basist::basisu_transcoder_init();
    basist::ktx2_transcoder transcoder;
    ASSERT_TRUE(transcoder.init(ktx2Bytes.data(), static_cast<uint32_t>(ktx2Bytes.size())));
    EXPECT_EQ(transcoder.get_width(), 4096u);
    EXPECT_EQ(transcoder.get_height(), 4096u);
    EXPECT_EQ(transcoder.get_basis_tex_format(), basist::basis_tex_format::cUASTC_LDR_4x4);
    ASSERT_TRUE(transcoder.start_transcoding());

    const uint32_t mipLevel = std::min(4u, transcoder.get_levels() - 1u);
    basist::ktx2_image_level_info info{};
    ASSERT_TRUE(transcoder.get_image_level_info(info, mipLevel, 0u, 0u));

    const uint32_t bcBytes = basist::basis_compute_transcoded_image_size_in_bytes(
        basist::transcoder_texture_format::cTFBC7_RGBA, info.m_orig_width, info.m_orig_height);
    const uint32_t bytesPerBlock =
        basist::basis_get_bytes_per_block_or_pixel(basist::transcoder_texture_format::cTFBC7_RGBA);
    std::vector<uint8_t> blocks(bcBytes, 0u);
    ASSERT_TRUE(transcoder.transcode_image_level(
        mipLevel,
        0u,
        0u,
        blocks.data(),
        bcBytes / bytesPerBlock,
        basist::transcoder_texture_format::cTFBC7_RGBA,
        0u,
        0u,
        0u,
        -1,
        -1,
        nullptr));
    EXPECT_TRUE(HasAnyNonZeroByte(blocks));

    root.Clear();
    executor.Shutdown();
    WaitUntilIdle(scheduler, executor);
}
