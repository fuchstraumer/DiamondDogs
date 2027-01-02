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
#include "content/BinaryIo.hpp"
#include "content/JsonDecode.hpp"
#include "content/Key.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/FiniteCheck.hpp"
#include "reflect/MathReflect.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/Ktx2ValidateKind.hpp"
#include "verity/cook/MegapackMeshKind.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::MaterialPackKind>);
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::BasisEncodeParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::Ktx2ValidateParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::FbxMeshExtractParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MegapackMeshImportParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MeshOptimizeParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MeshBuildLodsParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MeshBuildMeshletsParams>().empty());
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MaterialPackParams>().empty());

static_assert(foundation::reflect::RangeFits<&asset::Texture2D::MaxResolution,
                                             &vy::cook::BasisEncodeParams::MaxResolution>);
static_assert(foundation::reflect::RangeFits<&asset::Texture2D::MaxResolution,
                                             &vy::cook::Ktx2ValidateParams::MaxResolution>);
static_assert(foundation::reflect::RangeFits<&asset::StaticMesh::MaxClusterTriangles,
                                             &vy::cook::MeshBuildMeshletsParams::MaxTriangles>);
static_assert(foundation::reflect::RangeFits<&asset::StaticMesh::UnitScaleMeters,
                                             &vy::cook::FbxMeshExtractParams::UnitScaleMeters>);
static_assert(foundation::reflect::RangeFits<&asset::StaticMesh::UnitScaleMeters,
                                             &vy::cook::MegapackMeshImportParams::UnitScaleMeters>);
static_assert(foundation::reflect::RangeFits<&asset::StaticMesh::DebrisRelativeSize,
                                             &vy::cook::MeshOptimizeParams::DebrisRelativeSize>);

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

namespace
{
consteval bool FieldRangesEqual(const std::optional<foundation::reflect::FieldRange>& lhs,
                                const std::optional<foundation::reflect::FieldRange>& rhs) noexcept
{
    if (lhs.has_value() != rhs.has_value())
    {
        return false;
    }

    if (!lhs.has_value())
    {
        return true;
    }

    return lhs->Min == rhs->Min && lhs->Max == rhs->Max;
}

template<typename Source, typename Projection, typename SourceField>
consteval bool ProjectionMatchesSourceField(const Source& source_defaults,
                                            const Projection& projection_defaults,
                                            const SourceField& source_field) noexcept
{
    using SourceMember = std::remove_cvref_t<decltype(source_defaults.*(source_field.Pointer))>;

    if constexpr (vy::IsRefV<SourceMember>)
    {
        return true;
    }
    else
    {
        bool matched = false;

        std::apply(
            [&](const auto&... proj_fields)
            {
                auto checkOne = [&](const auto& proj_field)
                {
                    if (matched || proj_field.Name != source_field.Name)
                    {
                        return;
                    }

                    using ProjMember =
                        std::remove_cvref_t<decltype(projection_defaults.*(proj_field.Pointer))>;

                    if constexpr (std::is_same_v<SourceMember, ProjMember>)
                    {
                        const bool valuesEqual =
                            (source_defaults.*(source_field.Pointer)) ==
                            (projection_defaults.*(proj_field.Pointer));
                        const bool rangesEqual =
                            FieldRangesEqual(source_field.Metadata.Range, proj_field.Metadata.Range);
                        matched = valuesEqual && rangesEqual;
                    }
                };

                (checkOne(proj_fields), ...);
            },
            foundation::reflect::Describe<Projection>::Fields);

        return matched;
    }
}

template<typename Source, typename Projection>
consteval bool EverySourceFieldMatchesProjection() noexcept
{
    if (foundation::reflect::Describe<Source>::Name.empty() ||
        foundation::reflect::Describe<Projection>::Name.empty())
    {
        return false;
    }

    const Source sourceDefaults{};
    const Projection projectionDefaults{};

    return std::apply(
        [&](const auto&... source_fields)
        {
            return (ProjectionMatchesSourceField(sourceDefaults, projectionDefaults, source_fields) && ...);
        },
        foundation::reflect::Describe<Source>::Fields);
}

template<typename Source, typename Projection>
consteval bool EveryProjectionFieldInSource() noexcept
{
    if (foundation::reflect::Describe<Source>::Name.empty() ||
        foundation::reflect::Describe<Projection>::Name.empty())
    {
        return false;
    }

    return std::apply(
        [](const auto&... proj_fields)
        {
            auto inSource = [](const auto& proj_field)
            {
                bool found = false;

                std::apply(
                    [&](const auto&... source_fields)
                    {
                        auto checkOne = [&](const auto& source_field)
                        {
                            if (source_field.Name == proj_field.Name)
                            {
                                found = true;
                            }
                        };

                        (checkOne(source_fields), ...);
                    },
                    foundation::reflect::Describe<Source>::Fields);

                return found;
            };

            return (inSource(proj_fields) && ...);
        },
        foundation::reflect::Describe<Projection>::Fields);
}

static_assert(foundation::reflect::DescribesEveryMember<MaterialCookScalars>);
static_assert(EverySourceFieldMatchesProjection<asset::Material, MaterialCookScalars>());
static_assert(EveryProjectionFieldInSource<asset::Material, MaterialCookScalars>());

static_assert(EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityGood>());
static_assert(EveryProjectionFieldInSource<MaterialParitySource, MaterialParityGood>());
static_assert(!EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityMissingField>());
static_assert(!EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadDefault>());
static_assert(!EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadRange>());
static_assert(!EverySourceFieldMatchesProjection<MaterialParitySource, MaterialParityBadType>());
static_assert(!EveryProjectionFieldInSource<MaterialParitySource, MaterialParityExtraField>());
} // namespace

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

[[nodiscard]] const std::string* FindAssetCookJson(const vy::cook::SnapshotCookBuilder& builder,
                                                   const vy::cook::LoweredAsset& asset) noexcept;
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
[[nodiscard]] vy::cook::LowerAssetResult DecodeErrorToRuleError(
    const foundation::content::DecodeResult& decode_result,
    std::string_view fallback_path);

template<typename T>
[[nodiscard]] vy::cook::LowerAssetResult DecodeCookAssetStruct(
    const vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& asset,
    T& out_value)
{
    const std::string* jsonText = FindAssetCookJson(builder, asset);

    if (jsonText == nullptr)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             asset.Asset.ToUuidString(),
                             "Cook asset node has no JSON payload.");
    }

    const foundation::content::DecodeResult decoded = foundation::content::DecodeJsonErased(
        foundation::reflect::GetTypeInfo<T>(),
        &out_value,
        *jsonText,
        foundation::content::k_StrictDecodeOptions);

    if (!decoded.Succeeded())
    {
        return DecodeErrorToRuleError(decoded, asset.Asset.ToUuidString());
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

[[nodiscard]] vy::cook::CookedMaterialData BuildCookedMaterialFromScalars(
    const MaterialCookScalars& decoded,
    uint32_t bound_textures_mask) noexcept;
[[nodiscard]] bool PackMaterialAsset(const cc::Artifact& asset_artifact,
                                     uint32_t bound_textures_mask,
                                     cc::Context& context,
                                     std::vector<std::byte>& out_bytes);
[[nodiscard]] std::vector<vy::cook::LoweredMaterialTextureBinding> CollectMaterialTextureBindings(
    const vy::cook::LoweredAsset& material_asset);
[[nodiscard]] vy::cook::LowerAssetResult ValidateTexture2DCookOptions(const asset::Texture2D& texture);
[[nodiscard]] vy::cook::LowerAssetResult ValidateStaticMeshCookOptions(const asset::StaticMesh& mesh);
[[nodiscard]] vy::cook::LowerAssetResult AddStaticMeshExtractNode(
    vy::cook::SnapshotCookBuilder& builder,
    const asset::StaticMesh& mesh,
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

    foundation::content::BinaryWriter writer;
    writer.Reserve(k_DdmtBytes);

    writer.WriteBytes(k_DdmtMagic);
    writer.WriteU32(k_CookedMaterialVersion);
    const uint32_t packedFlags =
        static_cast<uint32_t>(material.ShadingModel) |
        (static_cast<uint32_t>(material.AlphaMode) << 8u) |
        (static_cast<uint32_t>(material.SurfacePacking) << 16u) |
        (material.DoubleSided ? (1u << 24u) : 0u);
    writer.WriteU32(packedFlags);
    writer.WriteU32(material.BoundTexturesMask);
    writer.WriteFloat(material.AlphaCutoff);
    writer.WriteFloat(material.BaseColorFactor.x);
    writer.WriteFloat(material.BaseColorFactor.y);
    writer.WriteFloat(material.BaseColorFactor.z);
    writer.WriteFloat(material.Opacity);
    writer.WriteFloat(material.RoughnessFactor);
    writer.WriteFloat(material.MetalnessFactor);
    writer.WriteFloat(material.AoStrength);
    writer.WriteFloat(material.NormalStrength);
    writer.WriteFloat(material.CavityStrength);
    writer.WriteFloat(material.EmissiveColor.x);
    writer.WriteFloat(material.EmissiveColor.y);
    writer.WriteFloat(material.EmissiveColor.z);
    writer.WriteFloat(material.EmissiveIntensity);
    writer.WriteFloat(material.UvScale.x);
    writer.WriteFloat(material.UvScale.y);
    writer.WriteFloat(material.UvOffset.x);
    writer.WriteFloat(material.UvOffset.y);
    return writer.TakeBytes();
}

std::expected<CookedMaterialData, CookedMaterialError> ReadCookedMaterial(std::span<const std::byte> bytes)
{
    if (bytes.size() != k_DdmtBytes)
    {
        return std::unexpected(CookedMaterialError::Truncated);
    }

    foundation::content::BinaryReader reader{ bytes };

    if (!reader.MatchMagic(k_DdmtMagic))
    {
        return std::unexpected(CookedMaterialError::InvalidMagic);
    }

    uint32_t version = 0u;
    uint32_t packedFlags = 0u;
    CookedMaterialData out{};

    if (!reader.ReadU32(version) ||
        !reader.ReadU32(packedFlags) ||
        !reader.ReadU32(out.BoundTexturesMask) ||
        !reader.ReadFloat(out.AlphaCutoff) ||
        !reader.ReadFloat(out.BaseColorFactor.x) ||
        !reader.ReadFloat(out.BaseColorFactor.y) ||
        !reader.ReadFloat(out.BaseColorFactor.z) ||
        !reader.ReadFloat(out.Opacity) ||
        !reader.ReadFloat(out.RoughnessFactor) ||
        !reader.ReadFloat(out.MetalnessFactor) ||
        !reader.ReadFloat(out.AoStrength) ||
        !reader.ReadFloat(out.NormalStrength) ||
        !reader.ReadFloat(out.CavityStrength) ||
        !reader.ReadFloat(out.EmissiveColor.x) ||
        !reader.ReadFloat(out.EmissiveColor.y) ||
        !reader.ReadFloat(out.EmissiveColor.z) ||
        !reader.ReadFloat(out.EmissiveIntensity) ||
        !reader.ReadFloat(out.UvScale.x) ||
        !reader.ReadFloat(out.UvScale.y) ||
        !reader.ReadFloat(out.UvOffset.x) ||
        !reader.ReadFloat(out.UvOffset.y))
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
    co_return cc::SucceedRun();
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

    asset::StaticMesh mesh{};

    if (!DecodeCookAssetStruct(builder, *meshAsset, mesh).Succeeded())
    {
        return table;
    }

    table.Slots.reserve(mesh.MaterialSlots.size());

    for (size_t i = 0u; i < mesh.MaterialSlots.size(); ++i)
    {
        MeshMaterialSlotBinding binding{};
        binding.SlotName = mesh.MaterialSlots[i].SlotName;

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
const std::string* FindAssetCookJson(const vy::cook::SnapshotCookBuilder& builder,
                                     const vy::cook::LoweredAsset& asset) noexcept
{
    const cc::AuthoredGraph& graph = builder.Graph();

    if (asset.AssetNodeIndex >= graph.Nodes.size())
    {
        return nullptr;
    }

    const cc::AssetParams* params = graph.Nodes[asset.AssetNodeIndex].Params.As<cc::AssetParams>();

    if (params == nullptr)
    {
        return nullptr;
    }

    return &params->Data;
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

vy::cook::LowerAssetResult DecodeErrorToRuleError(
    const foundation::content::DecodeResult& decode_result,
    std::string_view fallback_path)
{
    if (decode_result.Errors.empty())
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             std::string{ fallback_path },
                             "Failed to decode cook asset JSON.");
    }

    const foundation::content::DecodeIssue& issue = decode_result.Errors.front();
    const vy::VerityCode code =
        (issue.Kind == foundation::content::DecodeIssueKind::OutOfRange ||
         issue.Kind == foundation::content::DecodeIssueKind::UnknownEnumCase)
            ? vy::VerityCode::FieldOutOfRange
            : vy::VerityCode::InvalidOperation;
    std::string path = issue.Path.empty() ? std::string{ fallback_path } : issue.Path;
    return MakeRuleError(code, std::move(path), issue.Message);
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
        (void)cc::FailRun(context,
                          cc::DiagnosticCode::InvalidParams,
                          {},
                          "MaterialPackKind decoded non-finite material parameters");
        return false;
    }

    out_bytes = vy::cook::WriteCookedMaterial(BuildCookedMaterialFromScalars(*decoded, bound_textures_mask));

    if (out_bytes.empty())
    {
        (void)cc::FailRun(context,
                          cc::DiagnosticCode::ToolFailed,
                          {},
                          "MaterialPackKind failed to serialize DDMT output");
        return false;
    }

    return true;
}

[[nodiscard]] bool HasNormalChannels(const asset::TextureChannels& channels) noexcept
{
    bool hasNormalX = false;
    bool hasNormalY = false;

    const std::array<std::string_view, 4> lanes
    {
        channels.R,
        channels.G,
        channels.B,
        channels.A,
    };

    for (const std::string_view name : lanes)
    {
        if (name == asset::channel::NormalX)
        {
            hasNormalX = true;
        }
        else if (name == asset::channel::NormalY)
        {
            hasNormalY = true;
        }
    }

    return hasNormalX && hasNormalY;
}

vy::cook::LowerAssetResult ValidateTexture2DCookOptions(const asset::Texture2D& texture)
{
    if (texture.ColorSpace == asset::TextureColorSpace::Invalid ||
        texture.AddressMode == asset::TextureAddressMode::Invalid ||
        texture.NormalY == asset::NormalYConvention::Invalid)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "Texture2D",
                             "asset.Texture2D contains an invalid enum value.");
    }

    if (!texture.GenerateMips)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "GenerateMips",
                             "asset.Texture2D GenerateMips=false is not yet implemented.");
    }

    if (texture.PreserveAlphaCoverage)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "PreserveAlphaCoverage",
                             "asset.Texture2D PreserveAlphaCoverage=true is not yet implemented.");
    }

    if (texture.HeightMin != 0.0f)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "HeightMin",
                             "asset.Texture2D non-default HeightMin is not yet implemented.");
    }

    if (texture.HeightMax != 1.0f)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "HeightMax",
                             "asset.Texture2D non-default HeightMax is not yet implemented.");
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult ValidateStaticMeshCookOptions(const asset::StaticMesh& mesh)
{
    if (mesh.SubObjectLayout != asset::MeshSubObjectLayout::Single)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SubObjectLayout",
                             "asset.StaticMesh SubObjectLayout other than Single is not yet implemented.");
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult AddStaticMeshExtractNode(vy::cook::SnapshotCookBuilder& builder,
                                                    const asset::StaticMesh& mesh,
                                                    uint32_t source_node_index,
                                                    const vy::cook::CoreAssetCookTools* tools,
                                                    uint32_t& out_extract_node)
{
    if (mesh.SourceFormat == asset::MeshSourceFormat::Fbx)
    {
        if (tools == nullptr || tools->MeshImporterTool == foundation::content::BlobKey{})
        {
            return MakeRuleError(vy::VerityCode::InvalidOperation,
                                 "MeshImporterTool",
                                 "CoreAssetCookTools.MeshImporterTool is required to cook FBX meshes.");
        }

        vy::cook::FbxMeshExtractParams extractParams{};
        extractParams.SourceNodeFilter = mesh.SourceNodeFilter;
        extractParams.UnitScaleMeters = mesh.UnitScaleMeters;
        extractParams.KeepTangents = mesh.GenerateTangents;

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

    if (mesh.SourceFormat == asset::MeshSourceFormat::MegapackMeshV3)
    {
        vy::cook::MegapackMeshImportParams importParams{};
        importParams.SourceNodeFilter = mesh.SourceNodeFilter;
        importParams.UnitScaleMeters = mesh.UnitScaleMeters;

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
    asset::Texture2D texture{};
    vy::cook::LowerAssetResult decodeRes = DecodeCookAssetStruct(builder, asset, texture);

    if (!decodeRes.Succeeded())
    {
        return decodeRes;
    }

    const vy::cook::LoweredBlobBinding* sourceBlob = FindBlobBinding(asset, "SourceBlob");

    if (sourceBlob == nullptr)
    {
        return MakeRuleError(vy::VerityCode::BlobNotFound,
                             "SourceBlob",
                             "asset.Texture2D requires a SourceBlob.");
    }

    vy::cook::LowerAssetResult validation = ValidateTexture2DCookOptions(texture);

    if (!validation.Succeeded())
    {
        return validation;
    }

    const bool isNormal = HasNormalChannels(texture.Channels);

    if (texture.SourceFormat == asset::TextureSourceFormat::Ktx2Uastc ||
        texture.SourceFormat == asset::TextureSourceFormat::Ktx2R16 ||
        texture.SourceFormat == asset::TextureSourceFormat::Ktx2R16BytePlanes)
    {
        vy::cook::Ktx2ValidateParams validateParams{};
        validateParams.SourceFormat = texture.SourceFormat;
        validateParams.ColorSpace = texture.ColorSpace;
        validateParams.IsNormal = isNormal;
        validateParams.AddressMode = texture.AddressMode;
        validateParams.NormalY = texture.NormalY;
        validateParams.MaxResolution = texture.MaxResolution;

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

    if (texture.SourceFormat != asset::TextureSourceFormat::Png &&
        texture.SourceFormat != asset::TextureSourceFormat::Jpeg)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "SourceFormat",
                             "asset.Texture2D SourceFormat is not supported by the current cook rules.");
    }

    if (texture.NormalY == asset::NormalYConvention::DirectXNegativeY && !isNormal)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "NormalY",
                             "asset.Texture2D NormalY=DirectXNegativeY requires Normal.X and Normal.Y channels.");
    }

    if (tools == nullptr || tools->BasisEncoderTool == foundation::content::BlobKey{})
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "BasisEncoderTool",
                             "CoreAssetCookTools.BasisEncoderTool is required to cook PNG/JPEG textures.");
    }

    vy::cook::BasisEncodeParams encodeParams{};

    if (isNormal)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::NormalBc5;
    }
    else if (texture.ColorSpace == asset::TextureColorSpace::Srgb)
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::ColorSrgb;
    }
    else
    {
        encodeParams.Mode = vy::cook::BasisLayerMode::LinearData;
    }

    encodeParams.InputFormat = (texture.SourceFormat == asset::TextureSourceFormat::Png)
                                   ? vy::cook::BasisInputFormat::Png
                                   : vy::cook::BasisInputFormat::Jpeg;
    encodeParams.PackLevel = tools->BasisPackLevel;
    encodeParams.MaxResolution = texture.MaxResolution;
    encodeParams.WrapMips = (texture.AddressMode == asset::TextureAddressMode::Wrap);
    encodeParams.FlipNormalY = (isNormal &&
                                texture.NormalY == asset::NormalYConvention::OpenGlPositiveY);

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
    asset::StaticMesh mesh{};
    vy::cook::LowerAssetResult decodeRes = DecodeCookAssetStruct(builder, asset, mesh);

    if (!decodeRes.Succeeded())
    {
        return decodeRes;
    }

    const vy::cook::LoweredBlobBinding* sourceBlob = FindBlobBinding(asset, "SourceBlob");

    if (sourceBlob == nullptr)
    {
        return MakeRuleError(vy::VerityCode::BlobNotFound,
                             "SourceBlob",
                             "asset.StaticMesh requires a SourceBlob.");
    }

    vy::cook::LowerAssetResult validation = ValidateStaticMeshCookOptions(mesh);

    if (!validation.Succeeded())
    {
        return validation;
    }

    uint32_t extractNode = 0u;
    vy::cook::LowerAssetResult extractResult =
        AddStaticMeshExtractNode(builder, mesh, sourceBlob->SourceNodeIndex, tools, extractNode);

    if (!extractResult.Succeeded())
    {
        return extractResult;
    }

    vy::cook::MeshOptimizeParams optParams{};
    optParams.GenerateTangents = mesh.GenerateTangents;
    optParams.DebrisRelativeSize = mesh.DebrisRelativeSize;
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

    if (mesh.BuildClusters)
    {
        vy::cook::MeshBuildMeshletsParams meshletParams{};
        meshletParams.MaxVertices = 64;
        meshletParams.MaxTriangles = mesh.MaxClusterTriangles;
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
