#include "verity/cook/AssetCookRules.hpp"
#include "AssetKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/FiniteCheck.hpp"
#include "reflect/MathReflect.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/ImageDecodeKind.hpp"
#include "verity/cook/MegapackMeshKind.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <nlohmann/json.hpp>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::MaterialPackKind>);

namespace vy::cook::detail
{
// Non-Ref scalar projection of asset::Material so cc::DecodeAsset enforces NotABuildInput.
struct MaterialCookScalars
{
    asset::MaterialShadingModel ShadingModel{ asset::MaterialShadingModel::Standard };
    asset::MaterialAlphaMode AlphaMode{ asset::MaterialAlphaMode::Opaque };
    asset::MaterialSurfacePacking SurfacePacking{ asset::MaterialSurfacePacking::Separate };
    float AlphaCutoff{ 0.5f };
    bool DoubleSided{ false };
    math::Float3 BaseColorFactor{ 1.0f, 1.0f, 1.0f };
    float Opacity{ 1.0f };
    float RoughnessFactor{ 0.5f };
    float MetalnessFactor{ 0.0f };
    float AoStrength{ 1.0f };
    float NormalStrength{ 1.0f };
    float CavityStrength{ 1.0f };
    math::Float3 EmissiveColor{ 0.0f, 0.0f, 0.0f };
    float EmissiveIntensity{ 0.0f };
    math::Float2 UvScale{ 1.0f, 1.0f };
    math::Float2 UvOffset{ 0.0f, 0.0f };
};
} // namespace vy::cook::detail

template<>
struct foundation::reflect::Describe<vy::cook::detail::MaterialCookScalars>
{
    using T = vy::cook::detail::MaterialCookScalars;

    static constexpr std::string_view Name{ "asset.Material" };
    static constexpr std::tuple Fields
    {
        Field<T, asset::MaterialShadingModel>{ "ShadingModel", &T::ShadingModel },
        Field<T, asset::MaterialAlphaMode>{ "AlphaMode", &T::AlphaMode },
        Field<T, asset::MaterialSurfacePacking>{ "SurfacePacking", &T::SurfacePacking },
        Field<T, float>{ "AlphaCutoff", &T::AlphaCutoff, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, bool>{ "DoubleSided", &T::DoubleSided },
        Field<T, math::Float3>{ "BaseColorFactor", &T::BaseColorFactor },
        Field<T, float>{ "Opacity", &T::Opacity, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "RoughnessFactor", &T::RoughnessFactor, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "MetalnessFactor", &T::MetalnessFactor, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "AoStrength", &T::AoStrength, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, float>{ "NormalStrength", &T::NormalStrength, { .Range = FieldRange{ 0.0, 4.0 } } },
        Field<T, float>{ "CavityStrength", &T::CavityStrength, { .Range = FieldRange{ 0.0, 1.0 } } },
        Field<T, math::Float3>{ "EmissiveColor", &T::EmissiveColor },
        Field<T, float>{ "EmissiveIntensity", &T::EmissiveIntensity, { .Range = FieldRange{ 0.0, 10000.0 } } },
        Field<T, math::Float2>{ "UvScale", &T::UvScale },
        Field<T, math::Float2>{ "UvOffset", &T::UvOffset },
    };
};

namespace
{
constexpr std::array<std::byte, 4> k_DdmtMagic
{
    static_cast<std::byte>('D'),
    static_cast<std::byte>('D'),
    static_cast<std::byte>('M'),
    static_cast<std::byte>('T'),
};
constexpr size_t k_DdmtBytes = 88;
constexpr std::string_view k_Texture2DType{ "asset.Texture2D" };
constexpr std::string_view k_MaterialType{ "asset.Material" };
constexpr std::string_view k_StaticMeshType{ "asset.StaticMesh" };

void AppendU32(std::vector<std::byte>& out, uint32_t value);
void AppendFloat(std::vector<std::byte>& out, float value);
[[nodiscard]] bool ReadU32(std::span<const std::byte> bytes, size_t& cursor, uint32_t& out_value) noexcept;
[[nodiscard]] bool ReadFloat(std::span<const std::byte> bytes, size_t& cursor, float& out_value) noexcept;
[[nodiscard]] bool ParseAssetJson(const vy::cook::SnapshotCookBuilder& builder,
                                  const vy::cook::LoweredAsset& asset,
                                  nlohmann::json& out_json);
[[nodiscard]] const vy::cook::LoweredBlobBinding* FindBlobBinding(const vy::cook::LoweredAsset& asset,
                                                                  std::string_view field_path) noexcept;
[[nodiscard]] vy::cook::LowerAssetResult MakeRuleError(vy::VerityCode code,
                                                       std::string path,
                                                       std::string message);

[[nodiscard]] asset::TextureSourceFormat ParseTextureSourceFormat(std::string_view text) noexcept;
[[nodiscard]] asset::TextureColorSpace ParseTextureColorSpace(std::string_view text) noexcept;
[[nodiscard]] asset::TextureChannelLayout ParseTextureChannelLayout(std::string_view text) noexcept;
[[nodiscard]] asset::TextureAddressMode ParseTextureAddressMode(std::string_view text) noexcept;
[[nodiscard]] asset::NormalYConvention ParseNormalYConvention(std::string_view text) noexcept;
[[nodiscard]] asset::MeshSourceFormat ParseMeshSourceFormat(std::string_view text) noexcept;

[[nodiscard]] vy::cook::LowerAssetResult CookTexture2DRule(vy::cook::SnapshotCookBuilder& builder,
                                                           const vy::cook::LoweredAsset& asset,
                                                           void* user_data);
[[nodiscard]] vy::cook::LowerAssetResult CookMaterialRule(vy::cook::SnapshotCookBuilder& builder,
                                                          const vy::cook::LoweredAsset& asset,
                                                          void* user_data);
[[nodiscard]] vy::cook::LowerAssetResult CookStaticMeshRule(vy::cook::SnapshotCookBuilder& builder,
                                                            const vy::cook::LoweredAsset& asset,
                                                            void* user_data);
} // namespace

namespace vy::cook
{
std::string_view ToString(CookedMaterialError error) noexcept
{
    switch (error)
    {
    case CookedMaterialError::Invalid:
        return "Invalid";
    case CookedMaterialError::Success:
        return "Success";
    case CookedMaterialError::Truncated:
        return "Truncated";
    case CookedMaterialError::InvalidMagic:
        return "InvalidMagic";
    case CookedMaterialError::UnsupportedVersion:
        return "UnsupportedVersion";
    case CookedMaterialError::InvalidValues:
        return "InvalidValues";
    }

    return "Unknown";
}

std::vector<std::byte> WriteCookedMaterial(const CookedMaterialData& material)
{
    if (material.ShadingModel == asset::MaterialShadingModel::Invalid ||
        material.AlphaMode == asset::MaterialAlphaMode::Invalid ||
        material.SurfacePacking == asset::MaterialSurfacePacking::Invalid)
    {
        return {};
    }

    std::vector<std::byte> out;
    out.reserve(k_DdmtBytes);

    out.insert(out.end(), k_DdmtMagic.begin(), k_DdmtMagic.end());
    AppendU32(out, k_CookedMaterialVersion);
    const uint32_t packedFlags =
        static_cast<uint32_t>(material.ShadingModel) |
        (static_cast<uint32_t>(material.AlphaMode) << 8u) |
        (static_cast<uint32_t>(material.SurfacePacking) << 16u) |
        (material.DoubleSided ? (1u << 24u) : 0u);
    AppendU32(out, packedFlags);
    AppendU32(out, material.BoundTexturesMask);
    AppendFloat(out, material.AlphaCutoff);
    AppendFloat(out, material.BaseColorFactor.x);
    AppendFloat(out, material.BaseColorFactor.y);
    AppendFloat(out, material.BaseColorFactor.z);
    AppendFloat(out, material.Opacity);
    AppendFloat(out, material.RoughnessFactor);
    AppendFloat(out, material.MetalnessFactor);
    AppendFloat(out, material.AoStrength);
    AppendFloat(out, material.NormalStrength);
    AppendFloat(out, material.CavityStrength);
    AppendFloat(out, material.EmissiveColor.x);
    AppendFloat(out, material.EmissiveColor.y);
    AppendFloat(out, material.EmissiveColor.z);
    AppendFloat(out, material.EmissiveIntensity);
    AppendFloat(out, material.UvScale.x);
    AppendFloat(out, material.UvScale.y);
    AppendFloat(out, material.UvOffset.x);
    AppendFloat(out, material.UvOffset.y);
    return out;
}

std::expected<CookedMaterialData, CookedMaterialError> ReadCookedMaterial(std::span<const std::byte> bytes)
{
    if (bytes.size() != k_DdmtBytes)
    {
        return std::unexpected(CookedMaterialError::Truncated);
    }

    for (size_t i = 0u; i < k_DdmtMagic.size(); ++i)
    {
        if (bytes[i] != k_DdmtMagic[i])
        {
            return std::unexpected(CookedMaterialError::InvalidMagic);
        }
    }

    size_t cursor = 4u;
    uint32_t version = 0u;
    uint32_t packedFlags = 0u;
    CookedMaterialData out{};

    if (!ReadU32(bytes, cursor, version) ||
        !ReadU32(bytes, cursor, packedFlags) ||
        !ReadU32(bytes, cursor, out.BoundTexturesMask) ||
        !ReadFloat(bytes, cursor, out.AlphaCutoff) ||
        !ReadFloat(bytes, cursor, out.BaseColorFactor.x) ||
        !ReadFloat(bytes, cursor, out.BaseColorFactor.y) ||
        !ReadFloat(bytes, cursor, out.BaseColorFactor.z) ||
        !ReadFloat(bytes, cursor, out.Opacity) ||
        !ReadFloat(bytes, cursor, out.RoughnessFactor) ||
        !ReadFloat(bytes, cursor, out.MetalnessFactor) ||
        !ReadFloat(bytes, cursor, out.AoStrength) ||
        !ReadFloat(bytes, cursor, out.NormalStrength) ||
        !ReadFloat(bytes, cursor, out.CavityStrength) ||
        !ReadFloat(bytes, cursor, out.EmissiveColor.x) ||
        !ReadFloat(bytes, cursor, out.EmissiveColor.y) ||
        !ReadFloat(bytes, cursor, out.EmissiveColor.z) ||
        !ReadFloat(bytes, cursor, out.EmissiveIntensity) ||
        !ReadFloat(bytes, cursor, out.UvScale.x) ||
        !ReadFloat(bytes, cursor, out.UvScale.y) ||
        !ReadFloat(bytes, cursor, out.UvOffset.x) ||
        !ReadFloat(bytes, cursor, out.UvOffset.y))
    {
        return std::unexpected(CookedMaterialError::Truncated);
    }

    if (version != k_CookedMaterialVersion)
    {
        return std::unexpected(CookedMaterialError::UnsupportedVersion);
    }

    out.ShadingModel = static_cast<asset::MaterialShadingModel>(packedFlags & 0xFFu);
    out.AlphaMode = static_cast<asset::MaterialAlphaMode>((packedFlags >> 8u) & 0xFFu);
    out.SurfacePacking = static_cast<asset::MaterialSurfacePacking>((packedFlags >> 16u) & 0xFFu);
    out.DoubleSided = ((packedFlags >> 24u) & 1u) != 0u;

    if (out.ShadingModel == asset::MaterialShadingModel::Invalid ||
        out.AlphaMode == asset::MaterialAlphaMode::Invalid ||
        out.SurfacePacking == asset::MaterialSurfacePacking::Invalid)
    {
        return std::unexpected(CookedMaterialError::InvalidValues);
    }

    return out;
}

foundation::Task<cc::KindResult> MaterialPackKind::Run(const Params&,
                                                       cc::Inputs inputs,
                                                       cc::Context& context)
{
    const std::expected<detail::MaterialCookScalars, std::vector<cc::Diagnostic>> decoded =
        cc::DecodeAsset<detail::MaterialCookScalars>(inputs.Get(0));

    if (!decoded.has_value())
    {
        for (const cc::Diagnostic& diag : decoded.error())
        {
            context.Report(diag);
        }

        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (!foundation::reflect::AllFinite(*decoded))
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "MaterialPackKind decoded non-finite material parameters",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    CookedMaterialData cooked{};
    cooked.ShadingModel = decoded->ShadingModel;
    cooked.AlphaMode = decoded->AlphaMode;
    cooked.SurfacePacking = decoded->SurfacePacking;
    cooked.DoubleSided = decoded->DoubleSided;
    cooked.AlphaCutoff = decoded->AlphaCutoff;
    cooked.BaseColorFactor = decoded->BaseColorFactor;
    cooked.Opacity = decoded->Opacity;
    cooked.RoughnessFactor = decoded->RoughnessFactor;
    cooked.MetalnessFactor = decoded->MetalnessFactor;
    cooked.AoStrength = decoded->AoStrength;
    cooked.NormalStrength = decoded->NormalStrength;
    cooked.CavityStrength = decoded->CavityStrength;
    cooked.EmissiveColor = decoded->EmissiveColor;
    cooked.EmissiveIntensity = decoded->EmissiveIntensity;
    cooked.UvScale = decoded->UvScale;
    cooked.UvOffset = decoded->UvOffset;

    for (uint32_t slotIndex = 1u; slotIndex <= 9u; ++slotIndex)
    {
        if (inputs.Has(slotIndex) && !inputs.Get(slotIndex).ReadBytes().empty())
        {
            cooked.BoundTexturesMask |= (1u << (slotIndex - 1u));
        }
    }

    std::vector<std::byte> bytes = WriteCookedMaterial(cooked);

    if (bytes.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::ToolFailed,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "MaterialPackKind failed to serialize DDMT output",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(bytes) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}

bool RegisterCoreAssetKinds(cc::KindRegistry& registry)
{
    return registry.Register<BasisEncodeKind>().has_value() &&
           registry.Register<ImageDecodeKind>().has_value() &&
           registry.Register<FbxMeshExtractKind>().has_value() &&
           registry.Register<MegapackMeshImportKind>().has_value() &&
           registry.Register<MeshOptimizeKind>().has_value() &&
           registry.Register<MeshBuildLodsKind>().has_value() &&
           registry.Register<MeshBuildMeshletsKind>().has_value() &&
           registry.Register<MaterialPackKind>().has_value();
}

void RegisterCoreAssetCookRules(CookRuleRegistry& rules, const CoreAssetCookTools* tools)
{
    void* userData = const_cast<CoreAssetCookTools*>(tools);
    rules.Register(k_Texture2DType, &CookTexture2DRule, userData);
    rules.Register(k_MaterialType, &CookMaterialRule, userData);
    rules.Register(k_StaticMeshType, &CookStaticMeshRule, userData);
}
} // namespace vy::cook

namespace
{
void AppendU32(std::vector<std::byte>& out, uint32_t value)
{
    out.push_back(static_cast<std::byte>(value & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 24u) & 0xFFu));
}

void AppendFloat(std::vector<std::byte>& out, float value)
{
    AppendU32(out, std::bit_cast<uint32_t>(value));
}

bool ReadU32(std::span<const std::byte> bytes, size_t& cursor, uint32_t& out_value) noexcept
{
    if ((bytes.size() - cursor) < 4u)
    {
        return false;
    }

    out_value = static_cast<uint32_t>(bytes[cursor]) |
                (static_cast<uint32_t>(bytes[cursor + 1u]) << 8u) |
                (static_cast<uint32_t>(bytes[cursor + 2u]) << 16u) |
                (static_cast<uint32_t>(bytes[cursor + 3u]) << 24u);
    cursor += 4u;
    return true;
}

bool ReadFloat(std::span<const std::byte> bytes, size_t& cursor, float& out_value) noexcept
{
    uint32_t bits = 0u;

    if (!ReadU32(bytes, cursor, bits))
    {
        return false;
    }

    out_value = std::bit_cast<float>(bits);
    return true;
}

bool ParseAssetJson(const vy::cook::SnapshotCookBuilder& builder,
                    const vy::cook::LoweredAsset& asset,
                    nlohmann::json& out_json)
{
    const cc::AuthoredGraph& graph = builder.Graph();

    if (asset.AssetNodeIndex >= graph.Nodes.size())
    {
        return false;
    }

    const cc::AssetParams* params = graph.Nodes[asset.AssetNodeIndex].Params.As<cc::AssetParams>();

    if (params == nullptr)
    {
        return false;
    }

    out_json = nlohmann::json::parse(params->Data, nullptr, false);
    return !out_json.is_discarded() && out_json.is_object();
}

const vy::cook::LoweredBlobBinding* FindBlobBinding(const vy::cook::LoweredAsset& asset,
                                                    std::string_view field_path) noexcept
{
    for (const vy::cook::LoweredBlobBinding& binding : asset.Blobs)
    {
        if (binding.FieldPath == field_path)
        {
            return &binding;
        }
    }

    return nullptr;
}

vy::cook::LowerAssetResult MakeRuleError(vy::VerityCode code,
                                         std::string path,
                                         std::string message)
{
    vy::cook::LowerAssetResult result{};
    result.Code = code;
    result.Diagnostics.push_back(vy::VerityDiagnostic
                                 {
                                     .Severity = vy::DiagnosticSeverity::Error,
                                     .Code = code,
                                     .Path = std::move(path),
                                     .Message = std::move(message),
                                 });
    return result;
}

asset::TextureSourceFormat ParseTextureSourceFormat(std::string_view text) noexcept
{
    if (text == "Png")
    {
        return asset::TextureSourceFormat::Png;
    }

    if (text == "Jpeg")
    {
        return asset::TextureSourceFormat::Jpeg;
    }

    if (text == "Ktx2Uastc")
    {
        return asset::TextureSourceFormat::Ktx2Uastc;
    }

    if (text == "Ktx2R16")
    {
        return asset::TextureSourceFormat::Ktx2R16;
    }

    if (text == "Exr")
    {
        return asset::TextureSourceFormat::Exr;
    }

    return asset::TextureSourceFormat::Invalid;
}

asset::TextureColorSpace ParseTextureColorSpace(std::string_view text) noexcept
{
    if (text == "Linear")
    {
        return asset::TextureColorSpace::Linear;
    }

    if (text == "Srgb")
    {
        return asset::TextureColorSpace::Srgb;
    }

    return asset::TextureColorSpace::Invalid;
}

asset::TextureChannelLayout ParseTextureChannelLayout(std::string_view text) noexcept
{
    if (text == "Rgba")
    {
        return asset::TextureChannelLayout::Rgba;
    }

    if (text == "NormalXxxY")
    {
        return asset::TextureChannelLayout::NormalXxxY;
    }

    if (text == "OrdAoRoughDispCavity")
    {
        return asset::TextureChannelLayout::OrdAoRoughDispCavity;
    }

    if (text == "OrmAoRoughMetal")
    {
        return asset::TextureChannelLayout::OrmAoRoughMetal;
    }

    if (text == "FxTranslucencyFuzz")
    {
        return asset::TextureChannelLayout::FxTranslucencyFuzz;
    }

    if (text == "SingleChannel")
    {
        return asset::TextureChannelLayout::SingleChannel;
    }

    return asset::TextureChannelLayout::Invalid;
}

asset::TextureAddressMode ParseTextureAddressMode(std::string_view text) noexcept
{
    if (text == "Wrap")
    {
        return asset::TextureAddressMode::Wrap;
    }

    if (text == "Clamp")
    {
        return asset::TextureAddressMode::Clamp;
    }

    return asset::TextureAddressMode::Invalid;
}

asset::NormalYConvention ParseNormalYConvention(std::string_view text) noexcept
{
    if (text == "OpenGlPositiveY")
    {
        return asset::NormalYConvention::OpenGlPositiveY;
    }

    if (text == "DirectXNegativeY")
    {
        return asset::NormalYConvention::DirectXNegativeY;
    }

    return asset::NormalYConvention::Invalid;
}

asset::MeshSourceFormat ParseMeshSourceFormat(std::string_view text) noexcept
{
    if (text == "Fbx")
    {
        return asset::MeshSourceFormat::Fbx;
    }

    if (text == "Obj")
    {
        return asset::MeshSourceFormat::Obj;
    }

    if (text == "MegapackMeshV3")
    {
        return asset::MeshSourceFormat::MegapackMeshV3;
    }

    return asset::MeshSourceFormat::Invalid;
}

vy::cook::LowerAssetResult CookTexture2DRule(vy::cook::SnapshotCookBuilder& builder,
                                             const vy::cook::LoweredAsset& asset,
                                             void* user_data)
{
    const auto* tools = static_cast<const vy::cook::CoreAssetCookTools*>(user_data);
    nlohmann::json data;

    if (!ParseAssetJson(builder, asset, data))
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             asset.Asset.ToUuidString(),
                             "Failed to parse asset.Texture2D cook JSON.");
    }

    const vy::cook::LoweredBlobBinding* sourceBlob = FindBlobBinding(asset, "SourceBlob");

    if (sourceBlob == nullptr)
    {
        return MakeRuleError(vy::VerityCode::BlobNotFound,
                             "SourceBlob",
                             "asset.Texture2D requires a SourceBlob.");
    }

    const asset::TextureSourceFormat format =
        ParseTextureSourceFormat(data.value("SourceFormat", std::string{}));

    if (format == asset::TextureSourceFormat::Ktx2Uastc || format == asset::TextureSourceFormat::Ktx2R16)
    {
        // Pre-packed Megascans KTX2 layers pass straight through without re-encoding.
        vy::cook::LowerAssetResult passThrough{};
        passThrough.Code = vy::VerityCode::Success;
        passThrough.Output = vy::cook::CookNodeOutput
        {
            .NodeIndex = sourceBlob->SourceNodeIndex,
            .OutputName = "Contents",
        };
        return passThrough;
    }

    if (format != asset::TextureSourceFormat::Png && format != asset::TextureSourceFormat::Jpeg)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SourceFormat",
                             "asset.Texture2D SourceFormat is not supported by the current cook rules.");
    }

    if (tools == nullptr || tools->BasisEncoderTool == foundation::content::BlobKey{})
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "BasisEncoderTool",
                             "CoreAssetCookTools.BasisEncoderTool is required to cook PNG/JPEG textures.");
    }

    const asset::TextureColorSpace colorSpace =
        ParseTextureColorSpace(data.value("ColorSpace", std::string{ "Srgb" }));
    const asset::TextureChannelLayout channelLayout =
        ParseTextureChannelLayout(data.value("ChannelLayout", std::string{ "Rgba" }));
    const asset::TextureAddressMode addressMode =
        ParseTextureAddressMode(data.value("AddressMode", std::string{ "Wrap" }));
    const asset::NormalYConvention normalY =
        ParseNormalYConvention(data.value("NormalY", std::string{ "OpenGlPositiveY" }));
    const int32_t maxResolution = std::clamp(data.value("MaxResolution", 4096), 16, 4096);

    vy::cook::ImageDecodeParams decodeParams{};
    decodeParams.NormalY = normalY;
    decodeParams.ChannelLayout = channelLayout;
    decodeParams.MaxResolution = maxResolution;

    const uint32_t decodeNode = builder.AddNode(cc::AuthoredNode
                                                {
                                                    .KindName = std::string{ vy::cook::ImageDecodeKind::Name },
                                                    .Params = cc::ParamsBox::Make(decodeParams),
                                                });
    builder.AddEdge(sourceBlob->SourceNodeIndex, "Contents", decodeNode, "Source");

    vy::cook::BasisEncodeParams encodeParams{};

    if (channelLayout == asset::TextureChannelLayout::NormalXxxY)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::NormalBc5;
    }
    else if (colorSpace == asset::TextureColorSpace::Srgb)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::ColorSrgb;
    }
    else
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::LinearData;
    }

    encodeParams.PackLevel = tools->BasisPackLevel;
    encodeParams.WrapMips = (addressMode == asset::TextureAddressMode::Wrap);

    const uint32_t toolNode = builder.AddToolKey(tools->BasisEncoderTool);
    const uint32_t encodeNode = builder.AddNode(cc::AuthoredNode
                                                {
                                                    .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                                    .Params = cc::ParamsBox::Make(encodeParams),
                                                });
    builder.AddEdge(toolNode, "Tool", encodeNode, "Encoder");
    builder.AddEdge(decodeNode, "Image", encodeNode, "Source");

    vy::cook::LowerAssetResult result{};
    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = encodeNode, .OutputName = "Ktx2" };
    return result;
}

vy::cook::LowerAssetResult CookMaterialRule(vy::cook::SnapshotCookBuilder& builder,
                                            const vy::cook::LoweredAsset& asset,
                                            void*)
{
    const uint32_t packNode = builder.AddNode(cc::AuthoredNode
                                              {
                                                  .KindName = std::string{ vy::cook::MaterialPackKind::Name },
                                                  .Params = cc::ParamsBox::Make(vy::cook::MaterialPackParams{}),
                                              });
    builder.AddEdge(asset.AssetNodeIndex, "Content", packNode, "Asset");

    for (const vy::cook::LoweredRefBinding& ref : asset.Refs)
    {
        for (size_t s = 1u; s < vy::cook::MaterialPackKind::Slots.size(); ++s)
        {
            if (ref.FieldPath == vy::cook::MaterialPackKind::Slots[s].Name)
            {
                builder.AddEdge(ref.TargetOutput.NodeIndex,
                                ref.TargetOutput.OutputName,
                                packNode,
                                ref.FieldPath);
                break;
            }
        }
    }

    vy::cook::LowerAssetResult result{};
    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = packNode, .OutputName = "Material" };
    return result;
}

vy::cook::LowerAssetResult CookStaticMeshRule(vy::cook::SnapshotCookBuilder& builder,
                                              const vy::cook::LoweredAsset& asset,
                                              void* user_data)
{
    const auto* tools = static_cast<const vy::cook::CoreAssetCookTools*>(user_data);
    nlohmann::json data;

    if (!ParseAssetJson(builder, asset, data))
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             asset.Asset.ToUuidString(),
                             "Failed to parse asset.StaticMesh cook JSON.");
    }

    const vy::cook::LoweredBlobBinding* sourceBlob = FindBlobBinding(asset, "SourceBlob");

    if (sourceBlob == nullptr)
    {
        return MakeRuleError(vy::VerityCode::BlobNotFound,
                             "SourceBlob",
                             "asset.StaticMesh requires a SourceBlob.");
    }

    const asset::MeshSourceFormat format =
        ParseMeshSourceFormat(data.value("SourceFormat", std::string{}));
    const std::string nodeFilter = data.value("SourceNodeFilter", std::string{});
    const float unitScale = data.value("UnitScaleMeters", 1.0f);
    const bool generateTangents = data.value("GenerateTangents", true);
    const bool buildClusters = data.value("BuildClusters", true);
    const int32_t maxClusterTris = std::clamp(data.value("MaxClusterTriangles", 124), 16, 124);
    const float debrisSize = std::clamp(data.value("DebrisRelativeSize", 0.001f), 0.0f, 0.25f);

    uint32_t extractNode = 0u;

    if (format == asset::MeshSourceFormat::Fbx)
    {
        if (tools == nullptr || tools->MeshImporterTool == foundation::content::BlobKey{})
        {
            return MakeRuleError(vy::VerityCode::InvalidOperation,
                                 "MeshImporterTool",
                                 "CoreAssetCookTools.MeshImporterTool is required to cook FBX meshes.");
        }

        vy::cook::FbxMeshExtractParams extractParams{};
        extractParams.SourceNodeFilter = nodeFilter;
        extractParams.UnitScaleMeters = unitScale;
        extractParams.KeepTangents = generateTangents;

        const uint32_t toolNode = builder.AddToolKey(tools->MeshImporterTool);
        extractNode = builder.AddNode(cc::AuthoredNode
                                      {
                                          .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                          .Params = cc::ParamsBox::Make(extractParams),
                                      });
        builder.AddEdge(toolNode, "Tool", extractNode, "Importer");
        builder.AddEdge(sourceBlob->SourceNodeIndex, "Contents", extractNode, "Source");
    }
    else if (format == asset::MeshSourceFormat::MegapackMeshV3)
    {
        vy::cook::MegapackMeshImportParams importParams{};
        importParams.SourceNodeFilter = nodeFilter;
        importParams.UnitScaleMeters = unitScale;

        extractNode = builder.AddNode(cc::AuthoredNode
                                      {
                                          .KindName = std::string{ vy::cook::MegapackMeshImportKind::Name },
                                          .Params = cc::ParamsBox::Make(importParams),
                                      });
        builder.AddEdge(sourceBlob->SourceNodeIndex, "Contents", extractNode, "Source");
    }
    else
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SourceFormat",
                             "asset.StaticMesh SourceFormat is not yet implemented (FBX and MegapackMeshV3 supported).");
    }

    vy::cook::MeshOptimizeParams optParams{};
    optParams.GenerateTangents = generateTangents;
    optParams.DebrisRelativeSize = debrisSize;
    optParams.OverdrawThreshold = 1.05f;

    const uint32_t optNode = builder.AddNode(cc::AuthoredNode
                                             {
                                                 .KindName = std::string{ vy::cook::MeshOptimizeKind::Name },
                                                 .Params = cc::ParamsBox::Make(optParams),
                                             });
    builder.AddEdge(extractNode, "Mesh", optNode, "Mesh");

    vy::cook::MeshBuildLodsParams lodParams{};

    if (tools != nullptr)
    {
        lodParams.LodCount = std::clamp(tools->MeshLodCount, 1, 4);
        lodParams.TargetRatio = std::clamp(tools->MeshLodTargetRatio, 0.1f, 0.9f);
        lodParams.MaxError = std::clamp(tools->MeshLodMaxError, 1.0e-5f, 1.0f);
    }

    const uint32_t lodNode = builder.AddNode(cc::AuthoredNode
                                             {
                                                 .KindName = std::string{ vy::cook::MeshBuildLodsKind::Name },
                                                 .Params = cc::ParamsBox::Make(lodParams),
                                             });
    builder.AddEdge(optNode, "Mesh", lodNode, "Mesh");

    uint32_t finalNode = lodNode;

    if (buildClusters)
    {
        vy::cook::MeshBuildMeshletsParams meshletParams{};
        meshletParams.MaxVertices = 64;
        meshletParams.MaxTriangles = maxClusterTris;
        meshletParams.ConeWeight = 0.25f;

        const uint32_t meshletNode = builder.AddNode(
            cc::AuthoredNode
            {
                .KindName = std::string{ vy::cook::MeshBuildMeshletsKind::Name },
                .Params = cc::ParamsBox::Make(meshletParams),
            });
        builder.AddEdge(lodNode, "Cooked", meshletNode, "Cooked");
        finalNode = meshletNode;
    }

    vy::cook::LowerAssetResult result{};
    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = finalNode, .OutputName = "Cooked" };
    return result;
}
} // namespace
