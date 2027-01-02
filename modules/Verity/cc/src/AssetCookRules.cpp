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
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/Ktx2ValidateKind.hpp"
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

namespace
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
} // namespace

template<>
struct foundation::reflect::Describe<MaterialCookScalars>
{
    using T = MaterialCookScalars;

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
constexpr uint64_t k_MaterialPackRamBytes = 4ull * 1024ull * 1024ull;
constexpr std::string_view k_Texture2DType{ "asset.Texture2D" };
constexpr std::string_view k_MaterialType{ "asset.Material" };
constexpr std::string_view k_StaticMeshType{ "asset.StaticMesh" };

struct MaterialTextureSlotEntry
{
    std::string_view FieldName;
    vy::cook::CookedMaterialTextureBit Bit;
};

constexpr std::array<MaterialTextureSlotEntry, 9> k_MaterialTextureSlots
{
    MaterialTextureSlotEntry{ "BaseColorMap", vy::cook::CookedMaterialTextureBit::BaseColor },
    MaterialTextureSlotEntry{ "NormalMap", vy::cook::CookedMaterialTextureBit::Normal },
    MaterialTextureSlotEntry{ "SurfaceMap", vy::cook::CookedMaterialTextureBit::Surface },
    MaterialTextureSlotEntry{ "RoughnessMap", vy::cook::CookedMaterialTextureBit::Roughness },
    MaterialTextureSlotEntry{ "MetalnessMap", vy::cook::CookedMaterialTextureBit::Metalness },
    MaterialTextureSlotEntry{ "AoMap", vy::cook::CookedMaterialTextureBit::Ao },
    MaterialTextureSlotEntry{ "EmissiveMap", vy::cook::CookedMaterialTextureBit::Emissive },
    MaterialTextureSlotEntry{ "FxMap", vy::cook::CookedMaterialTextureBit::Fx },
    MaterialTextureSlotEntry{ "HeightMap", vy::cook::CookedMaterialTextureBit::Height },
};

void AppendU32(std::vector<std::byte>& out, uint32_t value);
void AppendFloat(std::vector<std::byte>& out, float value);
[[nodiscard]] bool ReadU32(std::span<const std::byte> bytes, size_t& cursor, uint32_t& out_value) noexcept;
[[nodiscard]] bool ReadFloat(std::span<const std::byte> bytes, size_t& cursor, float& out_value) noexcept;
[[nodiscard]] bool ParseAssetJson(const vy::cook::SnapshotCookBuilder& builder,
                                  const vy::cook::LoweredAsset& asset,
                                  nlohmann::json& out_json);
[[nodiscard]] const vy::cook::LoweredBlobBinding* FindBlobBinding(const vy::cook::LoweredAsset& asset,
                                                                  std::string_view field_path) noexcept;
[[nodiscard]] vy::cook::CookedMaterialTextureBit FindMaterialTextureBit(std::string_view field_path) noexcept;
[[nodiscard]] vy::cook::LowerAssetResult MakeRuleError(vy::VerityCode code,
                                                       std::string path,
                                                       std::string message);
void AppendWarning(std::vector<vy::VerityDiagnostic>& diagnostics,
                   vy::VerityCode code,
                   std::string path,
                   std::string message);

[[nodiscard]] asset::TextureSourceFormat ParseTextureSourceFormat(std::string_view text) noexcept;
[[nodiscard]] asset::TextureColorSpace ParseTextureColorSpace(std::string_view text) noexcept;
[[nodiscard]] asset::TextureChannelLayout ParseTextureChannelLayout(std::string_view text) noexcept;
[[nodiscard]] asset::TextureAddressMode ParseTextureAddressMode(std::string_view text) noexcept;
[[nodiscard]] asset::NormalYConvention ParseNormalYConvention(std::string_view text) noexcept;
[[nodiscard]] asset::MeshSourceFormat ParseMeshSourceFormat(std::string_view text) noexcept;
[[nodiscard]] asset::MeshSubObjectLayout ParseMeshSubObjectLayout(std::string_view text) noexcept;

struct ParsedTexture2DOptions
{
    asset::TextureSourceFormat SourceFormat{ asset::TextureSourceFormat::Invalid };
    asset::TextureColorSpace ColorSpace{ asset::TextureColorSpace::Invalid };
    asset::TextureChannelLayout ChannelLayout{ asset::TextureChannelLayout::Invalid };
    asset::TextureAddressMode AddressMode{ asset::TextureAddressMode::Invalid };
    asset::NormalYConvention NormalY{ asset::NormalYConvention::Invalid };
    int32_t MaxResolution{ 4096 };
};

struct ParsedStaticMeshOptions
{
    asset::MeshSourceFormat SourceFormat{ asset::MeshSourceFormat::Invalid };
    std::string SourceNodeFilter;
    float UnitScaleMeters{ 1.0f };
    bool GenerateTangents{ true };
    bool BuildClusters{ true };
    int32_t MaxClusterTriangles{ 124 };
    float DebrisRelativeSize{ 0.001f };
};

[[nodiscard]] vy::cook::CookedMaterialData BuildCookedMaterialFromScalars(
    const MaterialCookScalars& decoded,
    uint32_t bound_textures_mask) noexcept;
[[nodiscard]] bool PackMaterialAsset(const cc::Artifact& asset_artifact,
                                     uint32_t bound_textures_mask,
                                     cc::Context& context,
                                     std::vector<std::byte>& out_bytes);
[[nodiscard]] std::vector<vy::cook::LoweredMaterialTextureBinding> CollectMaterialTextureBindings(
    const vy::cook::LoweredAsset& material_asset);
[[nodiscard]] vy::cook::LowerAssetResult ParseAndValidateTexture2DOptions(
    const nlohmann::json& data,
    ParsedTexture2DOptions& out_opts);
[[nodiscard]] vy::cook::LowerAssetResult ParseAndValidateStaticMeshOptions(
    const nlohmann::json& data,
    ParsedStaticMeshOptions& out_opts);
[[nodiscard]] vy::cook::LowerAssetResult AddStaticMeshExtractNode(
    vy::cook::SnapshotCookBuilder& builder,
    const ParsedStaticMeshOptions& opts,
    uint32_t source_node_index,
    const vy::cook::CoreAssetCookTools* tools,
    uint32_t& out_extract_node);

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

uint64_t MaterialPackKind::RamBytes(const Params&, const cc::Inputs&)
{
    return k_MaterialPackRamBytes;
}

foundation::Task<cc::KindResult> MaterialPackKind::Run(const Params& params,
                                                       cc::Inputs inputs,
                                                       cc::Context& context)
{
    std::vector<std::byte> bytes;

    if (!PackMaterialAsset(inputs.Get(0), params.BoundTexturesMask, context, bytes))
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(bytes) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}

MeshMaterialBindingTable BuildMeshMaterialBindingTable(
    const SnapshotCookBuilder& builder,
    const AssetId& mesh_asset_id,
    std::vector<VerityDiagnostic>& out_diagnostics)
{
    MeshMaterialBindingTable table{};
    table.MeshAsset = mesh_asset_id;

    const LoweredAsset* meshAsset = builder.FindLowered(mesh_asset_id);

    if (meshAsset == nullptr)
    {
        return table;
    }

    nlohmann::json data;

    if (!ParseAssetJson(builder, *meshAsset, data))
    {
        return table;
    }

    const auto slotsIt = data.find("MaterialSlots");

    if (slotsIt == data.end() || !slotsIt->is_array())
    {
        return table;
    }

    table.Slots.reserve(slotsIt->size());

    for (size_t i = 0u; i < slotsIt->size(); ++i)
    {
        const nlohmann::json& slotJson = (*slotsIt)[i];
        MeshMaterialSlotBinding binding{};

        if (slotJson.is_object())
        {
            binding.SlotName = slotJson.value("SlotName", std::string{});
        }

        const std::string expectedRefPath = "MaterialSlots[" + std::to_string(i) + "].DefaultMaterial";
        const LoweredRefBinding* matchedRef = nullptr;

        for (const LoweredRefBinding& ref : meshAsset->Refs)
        {
            if (ref.FieldPath == expectedRefPath)
            {
                matchedRef = &ref;
                break;
            }
        }

        if (matchedRef == nullptr)
        {
            binding.UsedFallback = true;
            table.Slots.push_back(std::move(binding));
            continue;
        }

        if (!matchedRef->Succeeded)
        {
            binding.UsedFallback = true;
            AppendWarning(out_diagnostics,
                          VerityCode::InvalidOperation,
                          expectedRefPath,
                          "Material slot '" + binding.SlotName +
                              "' failed to lower; assigned visible default fallback material.");
            table.Slots.push_back(std::move(binding));
            continue;
        }

        binding.MaterialAsset = matchedRef->TargetId;
        binding.MaterialOutput = matchedRef->TargetOutput;

        if (const LoweredAsset* matAsset = builder.FindLowered(matchedRef->TargetId); matAsset != nullptr)
        {
            binding.Textures = CollectMaterialTextureBindings(*matAsset);
        }

        table.Slots.push_back(std::move(binding));
    }

    return table;
}

std::vector<ResolvedPartMaterialBinding> ResolveMeshPartMaterials(
    const CookedMesh& cooked_mesh,
    const MeshMaterialBindingTable& bindings,
    std::vector<VerityDiagnostic>& out_diagnostics)
{
    std::vector<ResolvedPartMaterialBinding> resolved;
    resolved.reserve(cooked_mesh.Parts.size());
    std::vector<bool> slotMatched(bindings.Slots.size(), false);

    for (size_t partIdx = 0u; partIdx < cooked_mesh.Parts.size(); ++partIdx)
    {
        const CookedMeshPart& part = cooked_mesh.Parts[partIdx];
        ResolvedPartMaterialBinding entry{};
        entry.PartIndex = static_cast<int32_t>(partIdx);
        entry.PartSlotName = part.MaterialSlotName;

        const MeshMaterialSlotBinding* found = nullptr;

        for (size_t s = 0u; s < bindings.Slots.size(); ++s)
        {
            if (bindings.Slots[s].SlotName == part.MaterialSlotName)
            {
                found = &bindings.Slots[s];
                slotMatched[s] = true;
                break;
            }
        }

        if (found == nullptr)
        {
            entry.UsedFallback = true;
            AppendWarning(out_diagnostics,
                          VerityCode::InvalidOperation,
                          "MaterialSlots",
                          "Cooked mesh part '" + part.NodeName + "' material slot '" + part.MaterialSlotName +
                              "' has no matching SlotName binding; using visible default fallback material.");
        }
        else if (found->UsedFallback || !found->MaterialAsset.IsValid())
        {
            entry.UsedFallback = true;
        }
        else
        {
            entry.MaterialAsset = found->MaterialAsset;
            entry.MaterialOutput = found->MaterialOutput;
            entry.Textures = found->Textures;
            entry.UsedFallback = false;
        }

        resolved.push_back(std::move(entry));
    }

    for (size_t s = 0u; s < bindings.Slots.size(); ++s)
    {
        if (!slotMatched[s])
        {
            AppendWarning(out_diagnostics,
                          VerityCode::InvalidOperation,
                          "MaterialSlots[" + std::to_string(s) + "].SlotName",
                          "Authored material slot '" + bindings.Slots[s].SlotName +
                              "' did not match any material slot in the cooked mesh.");
        }
    }

    return resolved;
}

bool RegisterCoreAssetKinds(cc::KindRegistry& registry)
{
    return registry.Register<BasisEncodeKind>().has_value() &&
           registry.Register<Ktx2ValidateKind>().has_value() &&
           registry.Register<FbxMeshExtractKind>().has_value() &&
           registry.Register<MegapackMeshImportKind>().has_value() &&
           registry.Register<MeshOptimizeKind>().has_value() &&
           registry.Register<MeshBuildLodsKind>().has_value() &&
           registry.Register<MeshBuildMeshletsKind>().has_value() &&
           registry.Register<MaterialPackKind>().has_value();
}

void RegisterCoreAssetCookRules(CookRuleRegistry& rules, CoreAssetCookTools* tools)
{
    rules.Register(k_Texture2DType, &CookTexture2DRule, tools);
    rules.Register(k_MaterialType, &CookMaterialRule, tools);
    rules.RegisterWithRefPolicy(k_StaticMeshType,
                                &CookStaticMeshRule,
                                tools,
                                CookRefPolicy::RecordFailedRef);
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

vy::cook::CookedMaterialTextureBit FindMaterialTextureBit(std::string_view field_path) noexcept
{
    for (const MaterialTextureSlotEntry& entry : k_MaterialTextureSlots)
    {
        if (entry.FieldName == field_path)
        {
            return entry.Bit;
        }
    }

    return vy::cook::CookedMaterialTextureBit::Invalid;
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

void AppendWarning(std::vector<vy::VerityDiagnostic>& diagnostics,
                   vy::VerityCode code,
                   std::string path,
                   std::string message)
{
    diagnostics.push_back(vy::VerityDiagnostic
                          {
                              .Severity = vy::DiagnosticSeverity::Warning,
                              .Code = code,
                              .Path = std::move(path),
                              .Message = std::move(message),
                          });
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

asset::MeshSubObjectLayout ParseMeshSubObjectLayout(std::string_view text) noexcept
{
    if (text == "Single")
    {
        return asset::MeshSubObjectLayout::Single;
    }

    if (text == "Variants")
    {
        return asset::MeshSubObjectLayout::Variants;
    }

    if (text == "Assembly")
    {
        return asset::MeshSubObjectLayout::Assembly;
    }

    return asset::MeshSubObjectLayout::Invalid;
}

vy::cook::CookedMaterialData BuildCookedMaterialFromScalars(
    const MaterialCookScalars& decoded,
    uint32_t bound_textures_mask) noexcept
{
    vy::cook::CookedMaterialData cooked{};
    cooked.ShadingModel = decoded.ShadingModel;
    cooked.AlphaMode = decoded.AlphaMode;
    cooked.SurfacePacking = decoded.SurfacePacking;
    cooked.DoubleSided = decoded.DoubleSided;
    cooked.AlphaCutoff = decoded.AlphaCutoff;
    cooked.BaseColorFactor = decoded.BaseColorFactor;
    cooked.Opacity = decoded.Opacity;
    cooked.RoughnessFactor = decoded.RoughnessFactor;
    cooked.MetalnessFactor = decoded.MetalnessFactor;
    cooked.AoStrength = decoded.AoStrength;
    cooked.NormalStrength = decoded.NormalStrength;
    cooked.CavityStrength = decoded.CavityStrength;
    cooked.EmissiveColor = decoded.EmissiveColor;
    cooked.EmissiveIntensity = decoded.EmissiveIntensity;
    cooked.UvScale = decoded.UvScale;
    cooked.UvOffset = decoded.UvOffset;
    cooked.BoundTexturesMask = bound_textures_mask;
    return cooked;
}

bool PackMaterialAsset(const cc::Artifact& asset_artifact,
                       uint32_t bound_textures_mask,
                       cc::Context& context,
                       std::vector<std::byte>& out_bytes)
{
    const std::expected<MaterialCookScalars, std::vector<cc::Diagnostic>> decoded =
        cc::DecodeAsset<MaterialCookScalars>(asset_artifact);

    if (!decoded.has_value())
    {
        for (const cc::Diagnostic& diag : decoded.error())
        {
            context.Report(diag);
        }

        return false;
    }

    if (!foundation::reflect::AllFinite(*decoded))
    {
        context.Report(cc::Diagnostic{ .Level = cc::Severity::Error,
                                       .Code = cc::DiagnosticCode::InvalidParams,
                                       .Nodes = {},
                                       .FieldPath = {},
                                       .Message = "MaterialPackKind decoded non-finite material parameters" });
        return false;
    }

    out_bytes = vy::cook::WriteCookedMaterial(BuildCookedMaterialFromScalars(*decoded, bound_textures_mask));

    if (out_bytes.empty())
    {
        context.Report(cc::Diagnostic{ .Level = cc::Severity::Error,
                                       .Code = cc::DiagnosticCode::ToolFailed,
                                       .Nodes = {},
                                       .FieldPath = {},
                                       .Message = "MaterialPackKind failed to serialize DDMT output" });
        return false;
    }

    return true;
}

vy::cook::LowerAssetResult ParseAndValidateTexture2DOptions(
    const nlohmann::json& data,
    ParsedTexture2DOptions& out_opts)
{
    out_opts.SourceFormat = ParseTextureSourceFormat(data.value("SourceFormat", std::string{ "Png" }));
    out_opts.ColorSpace = ParseTextureColorSpace(data.value("ColorSpace", std::string{ "Srgb" }));
    out_opts.ChannelLayout = ParseTextureChannelLayout(data.value("ChannelLayout", std::string{ "Rgba" }));
    out_opts.AddressMode = ParseTextureAddressMode(data.value("AddressMode", std::string{ "Wrap" }));
    out_opts.NormalY = ParseNormalYConvention(data.value("NormalY", std::string{ "OpenGlPositiveY" }));
    out_opts.MaxResolution = data.value("MaxResolution", 4096);
    const bool generateMips = data.value("GenerateMips", true);
    const bool preserveAlphaCoverage = data.value("PreserveAlphaCoverage", false);
    const float heightMin = data.value("HeightMin", 0.0f);
    const float heightMax = data.value("HeightMax", 1.0f);

    if (out_opts.ColorSpace == asset::TextureColorSpace::Invalid ||
        out_opts.ChannelLayout == asset::TextureChannelLayout::Invalid ||
        out_opts.AddressMode == asset::TextureAddressMode::Invalid ||
        out_opts.NormalY == asset::NormalYConvention::Invalid)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "Texture2D",
                             "asset.Texture2D contains an invalid enum value.");
    }

    if (out_opts.MaxResolution < 16 || out_opts.MaxResolution > 4096)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "MaxResolution",
                             "asset.Texture2D MaxResolution must be in [16, 4096].");
    }

    if (!generateMips)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "GenerateMips",
                             "asset.Texture2D GenerateMips=false is not yet implemented.");
    }

    if (preserveAlphaCoverage)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "PreserveAlphaCoverage",
                             "asset.Texture2D PreserveAlphaCoverage=true is not yet implemented.");
    }

    if (heightMin != 0.0f)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "HeightMin",
                             "asset.Texture2D non-default HeightMin is not yet implemented.");
    }

    if (heightMax != 1.0f)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "HeightMax",
                             "asset.Texture2D non-default HeightMax is not yet implemented.");
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult ParseAndValidateStaticMeshOptions(
    const nlohmann::json& data,
    ParsedStaticMeshOptions& out_opts)
{
    out_opts.SourceFormat = ParseMeshSourceFormat(data.value("SourceFormat", std::string{ "Fbx" }));
    const asset::MeshSubObjectLayout subObjectLayout =
        ParseMeshSubObjectLayout(data.value("SubObjectLayout", std::string{ "Single" }));
    out_opts.SourceNodeFilter = data.value("SourceNodeFilter", std::string{});
    out_opts.UnitScaleMeters = data.value("UnitScaleMeters", 1.0f);
    out_opts.GenerateTangents = data.value("GenerateTangents", true);
    out_opts.BuildClusters = data.value("BuildClusters", true);
    out_opts.MaxClusterTriangles = data.value("MaxClusterTriangles", 124);
    out_opts.DebrisRelativeSize = data.value("DebrisRelativeSize", 0.001f);

    if (subObjectLayout != asset::MeshSubObjectLayout::Single)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SubObjectLayout",
                             "asset.StaticMesh SubObjectLayout other than Single is not yet implemented.");
    }

    if (out_opts.UnitScaleMeters < 1.0e-4f || out_opts.UnitScaleMeters > 1.0e4f)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "UnitScaleMeters",
                             "asset.StaticMesh UnitScaleMeters must be in [1e-4, 1e4].");
    }

    if (out_opts.MaxClusterTriangles < 16 || out_opts.MaxClusterTriangles > 124)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "MaxClusterTriangles",
                             "asset.StaticMesh MaxClusterTriangles must be in [16, 124].");
    }

    if (out_opts.DebrisRelativeSize < 0.0f || out_opts.DebrisRelativeSize > 0.25f)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "DebrisRelativeSize",
                             "asset.StaticMesh DebrisRelativeSize must be in [0, 0.25].");
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult AddStaticMeshExtractNode(vy::cook::SnapshotCookBuilder& builder,
                                                    const ParsedStaticMeshOptions& opts,
                                                    uint32_t source_node_index,
                                                    const vy::cook::CoreAssetCookTools* tools,
                                                    uint32_t& out_extract_node)
{
    if (opts.SourceFormat == asset::MeshSourceFormat::Fbx)
    {
        if (tools == nullptr || tools->MeshImporterTool == foundation::content::BlobKey{})
        {
            return MakeRuleError(vy::VerityCode::InvalidOperation,
                                 "MeshImporterTool",
                                 "CoreAssetCookTools.MeshImporterTool is required to cook FBX meshes.");
        }

        vy::cook::FbxMeshExtractParams extractParams{};
        extractParams.SourceNodeFilter = opts.SourceNodeFilter;
        extractParams.UnitScaleMeters = opts.UnitScaleMeters;
        extractParams.KeepTangents = opts.GenerateTangents;

        const uint32_t toolNode = builder.AddToolKey(tools->MeshImporterTool);
        out_extract_node = builder.AddNode(cc::AuthoredNode
                                           {
                                               .KindName = std::string{ vy::cook::FbxMeshExtractKind::Name },
                                               .Params = cc::ParamsBox::Make(extractParams),
                                           });
        builder.AddEdge(toolNode, "Tool", out_extract_node, "Importer");
        builder.AddEdge(source_node_index, "Contents", out_extract_node, "Source");
        return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
    }

    if (opts.SourceFormat == asset::MeshSourceFormat::MegapackMeshV3)
    {
        vy::cook::MegapackMeshImportParams importParams{};
        importParams.SourceNodeFilter = opts.SourceNodeFilter;
        importParams.UnitScaleMeters = opts.UnitScaleMeters;

        out_extract_node = builder.AddNode(cc::AuthoredNode
                                           {
                                               .KindName = std::string{ vy::cook::MegapackMeshImportKind::Name },
                                               .Params = cc::ParamsBox::Make(importParams),
                                           });
        builder.AddEdge(source_node_index, "Contents", out_extract_node, "Source");
        return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
    }

    return MakeRuleError(
        vy::VerityCode::InvalidOperation,
        "SourceFormat",
        "asset.StaticMesh SourceFormat is not yet implemented (FBX and MegapackMeshV3 supported).");
}

std::vector<vy::cook::LoweredMaterialTextureBinding> CollectMaterialTextureBindings(
    const vy::cook::LoweredAsset& material_asset)
{
    std::vector<vy::cook::LoweredMaterialTextureBinding> textures;

    for (const vy::cook::LoweredRefBinding& ref : material_asset.Refs)
    {
        if (!ref.Succeeded)
        {
            continue;
        }

        const vy::cook::CookedMaterialTextureBit bit = FindMaterialTextureBit(ref.FieldPath);

        if (bit == vy::cook::CookedMaterialTextureBit::Invalid)
        {
            continue;
        }

        textures.push_back(vy::cook::LoweredMaterialTextureBinding
                           {
                               .Slot = bit,
                               .TextureAsset = ref.TargetId,
                               .TextureOutput = ref.TargetOutput,
                           });
    }

    return textures;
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

    ParsedTexture2DOptions opts{};
    vy::cook::LowerAssetResult validation = ParseAndValidateTexture2DOptions(data, opts);

    if (!validation.Succeeded())
    {
        return validation;
    }

    if (opts.SourceFormat == asset::TextureSourceFormat::Ktx2Uastc ||
        opts.SourceFormat == asset::TextureSourceFormat::Ktx2R16)
    {
        vy::cook::Ktx2ValidateParams validateParams{};
        validateParams.SourceFormat = opts.SourceFormat;
        validateParams.ColorSpace = opts.ColorSpace;
        validateParams.ChannelLayout = opts.ChannelLayout;
        validateParams.AddressMode = opts.AddressMode;
        validateParams.NormalY = opts.NormalY;
        validateParams.MaxResolution = opts.MaxResolution;

        const uint32_t validateNode = builder.AddNode(cc::AuthoredNode
                                                      {
                                                          .KindName = std::string{ vy::cook::Ktx2ValidateKind::Name },
                                                          .Params = cc::ParamsBox::Make(validateParams),
                                                      });
        builder.AddEdge(sourceBlob->SourceNodeIndex, "Contents", validateNode, "Source");

        vy::cook::LowerAssetResult ktx2Result{};
        ktx2Result.Code = vy::VerityCode::Success;
        ktx2Result.Output = vy::cook::CookNodeOutput{ .NodeIndex = validateNode, .OutputName = "Ktx2" };
        return ktx2Result;
    }

    if (opts.SourceFormat != asset::TextureSourceFormat::Png &&
        opts.SourceFormat != asset::TextureSourceFormat::Jpeg)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SourceFormat",
                             "asset.Texture2D SourceFormat is not supported by the current cook rules.");
    }

    if (opts.NormalY == asset::NormalYConvention::DirectXNegativeY &&
        opts.ChannelLayout != asset::TextureChannelLayout::NormalXxxY)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "NormalY",
                             "asset.Texture2D NormalY=DirectXNegativeY requires ChannelLayout=NormalXxxY.");
    }

    if (tools == nullptr || tools->BasisEncoderTool == foundation::content::BlobKey{})
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "BasisEncoderTool",
                             "CoreAssetCookTools.BasisEncoderTool is required to cook PNG/JPEG textures.");
    }

    vy::cook::BasisEncodeParams encodeParams{};

    if (opts.ChannelLayout == asset::TextureChannelLayout::NormalXxxY)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::NormalBc5;
    }
    else if (opts.ColorSpace == asset::TextureColorSpace::Srgb)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::ColorSrgb;
    }
    else
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::LinearData;
    }

    encodeParams.InputFormat = (opts.SourceFormat == asset::TextureSourceFormat::Png)
                                   ? vy::cook::BasisInputFormat::Png
                                   : vy::cook::BasisInputFormat::Jpeg;
    encodeParams.PackLevel = tools->BasisPackLevel;
    encodeParams.MaxResolution = opts.MaxResolution;
    encodeParams.WrapMips = (opts.AddressMode == asset::TextureAddressMode::Wrap);
    encodeParams.FlipNormalY = (opts.ChannelLayout == asset::TextureChannelLayout::NormalXxxY &&
                                opts.NormalY == asset::NormalYConvention::DirectXNegativeY);

    const uint32_t toolNode = builder.AddToolKey(tools->BasisEncoderTool);
    const uint32_t encodeNode = builder.AddNode(cc::AuthoredNode
                                                {
                                                    .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                                    .Params = cc::ParamsBox::Make(encodeParams),
                                                });
    builder.AddEdge(toolNode, "Tool", encodeNode, "Encoder");
    builder.AddEdge(sourceBlob->SourceNodeIndex, "Contents", encodeNode, "Source");

    vy::cook::LowerAssetResult result{};
    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = encodeNode, .OutputName = "Ktx2" };
    return result;
}

vy::cook::LowerAssetResult CookMaterialRule(vy::cook::SnapshotCookBuilder& builder,
                                            const vy::cook::LoweredAsset& asset,
                                            void*)
{
    uint32_t boundMask = 0u;

    for (const vy::cook::LoweredRefBinding& ref : asset.Refs)
    {
        if (!ref.Succeeded)
        {
            continue;
        }

        const vy::cook::CookedMaterialTextureBit bit = FindMaterialTextureBit(ref.FieldPath);

        if (bit != vy::cook::CookedMaterialTextureBit::Invalid)
        {
            boundMask |= static_cast<uint32_t>(bit);
        }
    }

    vy::cook::MaterialPackParams packParams{};
    packParams.BoundTexturesMask = boundMask;

    // Referenced textures were already lowered as their own roots; keep them off MaterialPackKind inputs.
    const uint32_t packNode = builder.AddNode(cc::AuthoredNode
                                              {
                                                  .KindName = std::string{ vy::cook::MaterialPackKind::Name },
                                                  .Params = cc::ParamsBox::Make(packParams),
                                              });
    builder.AddEdge(asset.AssetNodeIndex, "Content", packNode, "Asset");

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

    ParsedStaticMeshOptions opts{};
    vy::cook::LowerAssetResult validation = ParseAndValidateStaticMeshOptions(data, opts);

    if (!validation.Succeeded())
    {
        return validation;
    }

    uint32_t extractNode = 0u;
    vy::cook::LowerAssetResult extractResult =
        AddStaticMeshExtractNode(builder, opts, sourceBlob->SourceNodeIndex, tools, extractNode);

    if (!extractResult.Succeeded())
    {
        return extractResult;
    }

    vy::cook::MeshOptimizeParams optParams{};
    optParams.GenerateTangents = opts.GenerateTangents;
    optParams.DebrisRelativeSize = opts.DebrisRelativeSize;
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

    if (opts.BuildClusters)
    {
        vy::cook::MeshBuildMeshletsParams meshletParams{};
        meshletParams.MaxVertices = 64;
        meshletParams.MaxTriangles = opts.MaxClusterTriangles;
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
