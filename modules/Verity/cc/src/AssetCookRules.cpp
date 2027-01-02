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
#include "verity/cook/BasisChannelPack.hpp"
#include "verity/cook/BasisEncodeKind.hpp"
#include "verity/cook/FbxMeshExtractKind.hpp"
#include "verity/cook/Ktx2ValidateKind.hpp"
#include "verity/cook/MegapackMeshKind.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/MeshPackKind.hpp"
#include "verity/cook/RuntimeMesh.hpp"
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
static_assert(foundation::reflect::FirstDefaultOutsideRange<vy::cook::MeshPackParams>().empty());
static_assert(foundation::reflect::DescribesEveryMember<vy::cook::MeshPackParams>);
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

static_assert(
    foundation::reflect::FirstUnhandled<asset::Texture2D,
                                        &asset::Texture2D::SourceBlob,
                                        &asset::Texture2D::SourceFormat,
                                        &asset::Texture2D::ColorSpace,
                                        &asset::Texture2D::Channels,
                                        &asset::Texture2D::AddressMode,
                                        &asset::Texture2D::NormalY,
                                        &asset::Texture2D::MaxResolution,
                                        &asset::Texture2D::GenerateMips,
                                        &asset::Texture2D::PreserveAlphaCoverage,
                                        &asset::Texture2D::HeightMin,
                                        &asset::Texture2D::HeightMax>()
        .empty(),
    "AssetCookRules: every asset::Texture2D field must be cooked or explicitly validated/excused");

static_assert(
    foundation::reflect::FirstUnhandled<asset::StaticMesh,
                                        &asset::StaticMesh::SourceBlob,
                                        &asset::StaticMesh::SourceFormat,
                                        &asset::StaticMesh::SubObjectLayout,
                                        &asset::StaticMesh::SourceNodeFilter,
                                        &asset::StaticMesh::UnitScaleMeters,
                                        &asset::StaticMesh::GenerateTangents,
                                        &asset::StaticMesh::BuildClusters,
                                        &asset::StaticMesh::MaxClusterTriangles,
                                        &asset::StaticMesh::DebrisRelativeSize,
                                        &asset::StaticMesh::MaterialSlots>()
        .empty(),
    "AssetCookRules: every asset::StaticMesh field must be cooked or explicitly validated/excused");

static_assert(
    foundation::reflect::FirstUnhandled<asset::Material,
                                        &asset::Material::ShadingModel,
                                        &asset::Material::AlphaMode,
                                        &asset::Material::AlphaCutoff,
                                        &asset::Material::DoubleSided,
                                        &asset::Material::BaseColorFactor,
                                        &asset::Material::Opacity,
                                        &asset::Material::RoughnessFactor,
                                        &asset::Material::MetalnessFactor,
                                        &asset::Material::AoStrength,
                                        &asset::Material::NormalStrength,
                                        &asset::Material::CavityStrength,
                                        &asset::Material::EmissiveColor,
                                        &asset::Material::EmissiveIntensity,
                                        &asset::Material::UvScale,
                                        &asset::Material::UvOffset,
                                        &asset::Material::BaseColorMap,
                                        &asset::Material::NormalMap,
                                        &asset::Material::SurfaceMap,
                                        &asset::Material::RoughnessMap,
                                        &asset::Material::MetalnessMap,
                                        &asset::Material::AoMap,
                                        &asset::Material::EmissiveMap,
                                        &asset::Material::FxMap,
                                        &asset::Material::HeightMap>()
        .empty(),
    "AssetCookRules: every asset::Material field must be cooked or explicitly validated/excused");

namespace
{
// Non-Ref scalar projection of asset::Material so cc::DecodeAsset enforces NotABuildInput.
struct MaterialCookScalars
{
    asset::MaterialShadingModel ShadingModel{ asset::MaterialShadingModel::Standard };
    asset::MaterialAlphaMode AlphaMode{ asset::MaterialAlphaMode::Opaque };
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

struct SurfaceChannelSlotSpec
{
    std::string_view ChannelName;
    float DefaultValue;
};

struct SurfaceLayoutSpec
{
    vy::cook::MaterialSurfaceLayout Layout;
    std::string_view Name;
    std::array<SurfaceChannelSlotSpec, 4> Channels;
    asset::TextureColorSpace ColorSpace;
};

constexpr std::array<SurfaceLayoutSpec, 2> k_SurfaceLayouts
{
    SurfaceLayoutSpec
    {
        .Layout = vy::cook::MaterialSurfaceLayout::SurfaceOrd,
        .Name = "SurfaceOrd",
        .Channels =
        {
            SurfaceChannelSlotSpec{ asset::channel::Ao, 1.0f },
            SurfaceChannelSlotSpec{ asset::channel::Roughness, 1.0f },
            SurfaceChannelSlotSpec{ asset::channel::Displacement, 0.5f },
            SurfaceChannelSlotSpec{ asset::channel::Cavity, 1.0f },
        },
        .ColorSpace = asset::TextureColorSpace::Linear,
    },
    SurfaceLayoutSpec
    {
        .Layout = vy::cook::MaterialSurfaceLayout::SurfaceOrm,
        .Name = "SurfaceOrm",
        .Channels =
        {
            SurfaceChannelSlotSpec{ asset::channel::Ao, 1.0f },
            SurfaceChannelSlotSpec{ asset::channel::Roughness, 1.0f },
            SurfaceChannelSlotSpec{ asset::channel::Metalness, 1.0f },
            SurfaceChannelSlotSpec{ {}, 1.0f },
        },
        .ColorSpace = asset::TextureColorSpace::Linear,
    },
};

constexpr std::array<std::string_view, 18> k_KnownChannels
{
    asset::channel::BaseColorR,
    asset::channel::BaseColorG,
    asset::channel::BaseColorB,
    asset::channel::Opacity,
    asset::channel::NormalX,
    asset::channel::NormalY,
    asset::channel::NormalZ,
    asset::channel::Ao,
    asset::channel::Roughness,
    asset::channel::Metalness,
    asset::channel::Displacement,
    asset::channel::Cavity,
    asset::channel::Translucency,
    asset::channel::Fuzz,
    asset::channel::Transmission,
    asset::channel::EmissiveR,
    asset::channel::EmissiveG,
    asset::channel::EmissiveB,
};

struct SurfaceChannelProvider
{
    const vy::cook::LoweredRefBinding* Ref{ nullptr };
    const vy::cook::LoweredAsset* LoweredTexture{ nullptr };
    asset::Texture2D Texture{};
    int32_t LaneIndex{ 0 };
    std::string ChannelName;
};

struct SurfaceInputTexture
{
    const vy::cook::LoweredRefBinding* Ref{ nullptr };
    const vy::cook::LoweredAsset* LoweredTexture{ nullptr };
    asset::Texture2D Texture{};
};

[[nodiscard]] bool IsKnownChannelName(std::string_view name) noexcept;
[[nodiscard]] bool IsSurfaceChannelName(std::string_view name) noexcept;
[[nodiscard]] bool IsSurfaceSlotBit(vy::cook::CookedMaterialTextureBit bit) noexcept;
[[nodiscard]] bool TextureHasChannel(const asset::TextureChannels& channels,
                                     std::string_view channel_name) noexcept;
[[nodiscard]] bool FindNormalChannelLanes(const asset::TextureChannels& channels,
                                          int32_t& out_x_lane,
                                          int32_t& out_y_lane) noexcept;
[[nodiscard]] vy::cook::LowerAssetResult ValidateMaterialSlotSemantics(
    const std::string& material_id,
    const vy::cook::LoweredRefBinding& ref,
    const asset::Texture2D& texture,
    vy::cook::CookedMaterialTextureBit bit);
[[nodiscard]] const SurfaceLayoutSpec& FindSurfaceLayoutSpec(vy::cook::MaterialSurfaceLayout layout) noexcept;
[[nodiscard]] bool MatchesSurfaceLayoutExactly(const asset::TextureChannels& channels,
                                               const SurfaceLayoutSpec& spec) noexcept;
[[nodiscard]] vy::cook::ChannelPickInput ChannelPickInputForIndex(int32_t index) noexcept;
[[nodiscard]] vy::cook::ChannelPickLane ChannelPickLaneForIndex(int32_t index) noexcept;
[[nodiscard]] vy::cook::BasisInputFormat BasisInputFormatForSource(asset::TextureSourceFormat format) noexcept;
void SetBasisInputFormat(vy::cook::BasisEncodeParams& params,
                         int32_t index,
                         vy::cook::BasisInputFormat format) noexcept;
void SetBasisPackPick(vy::cook::BasisEncodeParams& params,
                      int32_t lane,
                      const vy::cook::ChannelPick& pick) noexcept;
[[nodiscard]] vy::cook::LowerAssetResult TryRegisterSurfaceChannelProvider(
    const std::string& material_id,
    vy::cook::CookedMaterialTextureBit bit,
    SurfaceChannelProvider candidate,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask);
[[nodiscard]] vy::cook::LowerAssetResult CollectTextureSurfaceChannels(
    const std::string& material_id,
    const vy::cook::LoweredRefBinding& ref,
    const vy::cook::LoweredAsset* lowered_tex,
    const asset::Texture2D& texture,
    vy::cook::CookedMaterialTextureBit bit,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask,
    std::vector<vy::VerityDiagnostic>& out_warnings);
[[nodiscard]] vy::cook::LowerAssetResult CollectMaterialSurfaceProviders(
    const vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& material_asset,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask,
    std::vector<vy::VerityDiagnostic>& out_warnings);
[[nodiscard]] vy::cook::LowerAssetResult CollectSurfacePackInputs(
    const std::string& material_id,
    const SurfaceLayoutSpec& layout,
    const std::vector<SurfaceChannelProvider>& providers,
    std::array<const SurfaceChannelProvider*, 4>& out_lane_providers,
    std::vector<SurfaceInputTexture>& out_inputs);
void ConfigureSurfacePackParams(const SurfaceLayoutSpec& layout,
                                const std::vector<SurfaceInputTexture>& inputs,
                                const std::array<const SurfaceChannelProvider*, 4>& lane_providers,
                                uint8_t pack_level,
                                vy::cook::BasisEncodeParams& out_params) noexcept;
[[nodiscard]] vy::cook::LowerAssetResult BuildSurfacePackNode(
    vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& material_asset,
    const SurfaceLayoutSpec& layout,
    const std::vector<SurfaceChannelProvider>& providers,
    const vy::cook::CoreAssetCookTools* tools,
    uint32_t& out_encode_node,
    vy::AssetId& out_primary_asset);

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
    uint32_t bound_textures_mask,
    vy::cook::MaterialSurfaceLayout surface_layout) noexcept;
[[nodiscard]] bool PackMaterialAsset(const cc::Artifact& asset_artifact,
                                     uint32_t bound_textures_mask,
                                     vy::cook::MaterialSurfaceLayout surface_layout,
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
[[nodiscard]] vy::cook::LowerAssetResult ResolveMaterialSurface(
    vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& asset,
    const std::vector<SurfaceChannelProvider>& surface_providers,
    uint32_t surface_source_mask,
    const vy::cook::CoreAssetCookTools* tools,
    uint32_t& out_bound_mask,
    vy::cook::MaterialSurfaceLayout& out_layout,
    std::vector<vy::cook::DerivedNodeBinding>& out_derived);
[[nodiscard]] vy::cook::LowerAssetResult CookMaterialRule(vy::cook::SnapshotCookBuilder& builder,
                                                          const vy::cook::LoweredAsset& asset,
                                                          void* user_data);
[[nodiscard]] vy::cook::LowerAssetResult CookStaticMeshRule(vy::cook::SnapshotCookBuilder& builder,
                                                            const vy::cook::LoweredAsset& asset,
                                                            void* user_data);
} // namespace

namespace vy::cook
{
std::string_view ToString(MaterialClass material_class) noexcept
{
    switch (material_class)
    {
    case MaterialClass::Invalid:
        return "Invalid";
    case MaterialClass::StandardOpaque:
        return "StandardOpaque";
    case MaterialClass::StandardMask:
        return "StandardMask";
    case MaterialClass::FoliageOpaque:
        return "FoliageOpaque";
    case MaterialClass::FoliageMask:
        return "FoliageMask";
    case MaterialClass::UnlitOpaque:
        return "UnlitOpaque";
    case MaterialClass::UnlitMask:
        return "UnlitMask";
    }

    return "Unknown";
}

MaterialClass ClassifyMaterial(asset::MaterialShadingModel shading_model,
                               asset::MaterialAlphaMode alpha_mode) noexcept
{
    switch (shading_model)
    {
    case asset::MaterialShadingModel::Standard:
        switch (alpha_mode)
        {
        case asset::MaterialAlphaMode::Opaque:
            return MaterialClass::StandardOpaque;
        case asset::MaterialAlphaMode::Mask:
            return MaterialClass::StandardMask;
        case asset::MaterialAlphaMode::Invalid:
            return MaterialClass::Invalid;
        }
        return MaterialClass::Invalid;
    case asset::MaterialShadingModel::Foliage:
        switch (alpha_mode)
        {
        case asset::MaterialAlphaMode::Opaque:
            return MaterialClass::FoliageOpaque;
        case asset::MaterialAlphaMode::Mask:
            return MaterialClass::FoliageMask;
        case asset::MaterialAlphaMode::Invalid:
            return MaterialClass::Invalid;
        }
        return MaterialClass::Invalid;
    case asset::MaterialShadingModel::Unlit:
        switch (alpha_mode)
        {
        case asset::MaterialAlphaMode::Opaque:
            return MaterialClass::UnlitOpaque;
        case asset::MaterialAlphaMode::Mask:
            return MaterialClass::UnlitMask;
        case asset::MaterialAlphaMode::Invalid:
            return MaterialClass::Invalid;
        }
        return MaterialClass::Invalid;
    case asset::MaterialShadingModel::Invalid:
        return MaterialClass::Invalid;
    }

    return MaterialClass::Invalid;
}

std::string_view ToString(MaterialSurfaceLayout layout) noexcept
{
    switch (layout)
    {
    case MaterialSurfaceLayout::Invalid:
        return "Invalid";
    case MaterialSurfaceLayout::SurfaceOrd:
        return "SurfaceOrd";
    case MaterialSurfaceLayout::SurfaceOrm:
        return "SurfaceOrm";
    }

    return "Unknown";
}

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
    const MaterialClass expectedClass = ClassifyMaterial(material.ShadingModel, material.AlphaMode);

    if (expectedClass == MaterialClass::Invalid ||
        material.Class != expectedClass ||
        material.SurfaceLayout == MaterialSurfaceLayout::Invalid)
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
        (static_cast<uint32_t>(material.SurfaceLayout) << 16u) |
        (material.DoubleSided ? (1u << 24u) : 0u) |
        (static_cast<uint32_t>(material.Class) << 25u);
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
    out.SurfaceLayout = static_cast<MaterialSurfaceLayout>((packedFlags >> 16u) & 0xFFu);
    out.DoubleSided = ((packedFlags >> 24u) & 1u) != 0u;
    out.Class = static_cast<MaterialClass>((packedFlags >> 25u) & 0x7Fu);

    const bool validSurfaceLayout =
        (out.SurfaceLayout == MaterialSurfaceLayout::SurfaceOrd ||
         out.SurfaceLayout == MaterialSurfaceLayout::SurfaceOrm);
    const MaterialClass expectedClass = ClassifyMaterial(out.ShadingModel, out.AlphaMode);

    if (expectedClass == MaterialClass::Invalid ||
        out.Class != expectedClass ||
        !validSurfaceLayout)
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

    if (!PackMaterialAsset(inputs.Get(0), params.BoundTexturesMask, params.SurfaceLayout, context, bytes))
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
           registry.Register<MeshPackKind>().has_value() &&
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
    uint32_t bound_textures_mask,
    vy::cook::MaterialSurfaceLayout surface_layout) noexcept
{
    vy::cook::CookedMaterialData cooked{};
    cooked.ShadingModel = decoded.ShadingModel;
    cooked.AlphaMode = decoded.AlphaMode;
    cooked.Class = vy::cook::ClassifyMaterial(decoded.ShadingModel, decoded.AlphaMode);
    cooked.SurfaceLayout = surface_layout;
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
                       vy::cook::MaterialSurfaceLayout surface_layout,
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

    if (vy::cook::ClassifyMaterial(decoded->ShadingModel, decoded->AlphaMode) ==
        vy::cook::MaterialClass::Invalid)
    {
        (void)cc::FailRun(context,
                          cc::DiagnosticCode::InvalidParams,
                          {},
                          "MaterialPackKind requires valid ShadingModel and AlphaMode");
        return false;
    }

    out_bytes = vy::cook::WriteCookedMaterial(
        BuildCookedMaterialFromScalars(*decoded, bound_textures_mask, surface_layout));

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

bool TextureHasChannel(const asset::TextureChannels& channels,
                       std::string_view channel_name) noexcept
{
    return channels.R == channel_name ||
           channels.G == channel_name ||
           channels.B == channel_name ||
           channels.A == channel_name;
}

bool FindNormalChannelLanes(const asset::TextureChannels& channels,
                            int32_t& out_x_lane,
                            int32_t& out_y_lane) noexcept
{
    out_x_lane = -1;
    out_y_lane = -1;

    const std::array<std::string_view, 4> lanes
    {
        channels.R,
        channels.G,
        channels.B,
        channels.A,
    };

    for (int32_t i = 0; i < 4; ++i)
    {
        if (lanes[static_cast<size_t>(i)] == asset::channel::NormalX)
        {
            out_x_lane = i;
        }
        else if (lanes[static_cast<size_t>(i)] == asset::channel::NormalY)
        {
            out_y_lane = i;
        }
    }

    return out_x_lane >= 0 && out_y_lane >= 0;
}

vy::cook::LowerAssetResult ValidateMaterialSlotSemantics(
    const std::string& material_id,
    const vy::cook::LoweredRefBinding& ref,
    const asset::Texture2D& texture,
    vy::cook::CookedMaterialTextureBit bit)
{
    if (bit == vy::cook::CookedMaterialTextureBit::Roughness &&
        !TextureHasChannel(texture.Channels, asset::channel::Roughness))
    {
        return MakeRuleError(
            vy::VerityCode::FieldOutOfRange,
            ref.FieldPath,
            "Material '" + material_id + "' RoughnessMap texture '" + ref.TargetId.ToUuidString() +
                "' does not supply channel 'Roughness'.");
    }

    if (bit == vy::cook::CookedMaterialTextureBit::Metalness &&
        !TextureHasChannel(texture.Channels, asset::channel::Metalness))
    {
        return MakeRuleError(
            vy::VerityCode::FieldOutOfRange,
            ref.FieldPath,
            "Material '" + material_id + "' MetalnessMap texture '" + ref.TargetId.ToUuidString() +
                "' does not supply channel 'Metalness'.");
    }

    if (bit == vy::cook::CookedMaterialTextureBit::Ao &&
        !TextureHasChannel(texture.Channels, asset::channel::Ao))
    {
        return MakeRuleError(
            vy::VerityCode::FieldOutOfRange,
            ref.FieldPath,
            "Material '" + material_id + "' AoMap texture '" + ref.TargetId.ToUuidString() +
                "' does not supply channel 'AO'.");
    }

    if (bit == vy::cook::CookedMaterialTextureBit::Normal)
    {
        int32_t xLane = -1;
        int32_t yLane = -1;

        if (!FindNormalChannelLanes(texture.Channels, xLane, yLane))
        {
            return MakeRuleError(
                vy::VerityCode::FieldOutOfRange,
                ref.FieldPath,
                "Material '" + material_id + "' NormalMap texture '" + ref.TargetId.ToUuidString() +
                    "' must supply both 'Normal.X' and 'Normal.Y' channels.");
        }
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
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

bool IsKnownChannelName(std::string_view name) noexcept
{
    for (const std::string_view known : k_KnownChannels)
    {
        if (known == name)
        {
            return true;
        }
    }

    return false;
}

bool IsSurfaceChannelName(std::string_view name) noexcept
{
    for (const SurfaceLayoutSpec& layout : k_SurfaceLayouts)
    {
        for (const SurfaceChannelSlotSpec& slot : layout.Channels)
        {
            if (!slot.ChannelName.empty() && slot.ChannelName == name)
            {
                return true;
            }
        }
    }

    return false;
}

bool IsSurfaceSlotBit(vy::cook::CookedMaterialTextureBit bit) noexcept
{
    return bit == vy::cook::CookedMaterialTextureBit::Surface ||
           bit == vy::cook::CookedMaterialTextureBit::Roughness ||
           bit == vy::cook::CookedMaterialTextureBit::Metalness ||
           bit == vy::cook::CookedMaterialTextureBit::Ao;
}

const SurfaceLayoutSpec& FindSurfaceLayoutSpec(vy::cook::MaterialSurfaceLayout layout) noexcept
{
    for (const SurfaceLayoutSpec& spec : k_SurfaceLayouts)
    {
        if (spec.Layout == layout)
        {
            return spec;
        }
    }

    return k_SurfaceLayouts[0];
}

bool MatchesSurfaceLayoutExactly(const asset::TextureChannels& channels,
                                 const SurfaceLayoutSpec& spec) noexcept
{
    const std::array<std::string_view, 4> lanes
    {
        channels.R,
        channels.G,
        channels.B,
        channels.A,
    };

    for (int32_t i = 0; i < 4; ++i)
    {
        if (lanes[static_cast<size_t>(i)] != spec.Channels[static_cast<size_t>(i)].ChannelName)
        {
            return false;
        }
    }

    return true;
}

vy::cook::ChannelPickInput ChannelPickInputForIndex(int32_t index) noexcept
{
    switch (index)
    {
    case 0:
        return vy::cook::ChannelPickInput::A;
    case 1:
        return vy::cook::ChannelPickInput::B;
    case 2:
        return vy::cook::ChannelPickInput::C;
    case 3:
        return vy::cook::ChannelPickInput::D;
    default:
        return vy::cook::ChannelPickInput::Invalid;
    }
}

vy::cook::ChannelPickLane ChannelPickLaneForIndex(int32_t index) noexcept
{
    switch (index)
    {
    case 0:
        return vy::cook::ChannelPickLane::R;
    case 1:
        return vy::cook::ChannelPickLane::G;
    case 2:
        return vy::cook::ChannelPickLane::B;
    case 3:
        return vy::cook::ChannelPickLane::A;
    default:
        return vy::cook::ChannelPickLane::Invalid;
    }
}

vy::cook::BasisInputFormat BasisInputFormatForSource(asset::TextureSourceFormat format) noexcept
{
    if (format == asset::TextureSourceFormat::Png)
    {
        return vy::cook::BasisInputFormat::Png;
    }

    if (format == asset::TextureSourceFormat::Jpeg)
    {
        return vy::cook::BasisInputFormat::Jpeg;
    }

    return vy::cook::BasisInputFormat::Invalid;
}

void SetBasisInputFormat(vy::cook::BasisEncodeParams& params,
                         int32_t index,
                         vy::cook::BasisInputFormat format) noexcept
{
    switch (index)
    {
    case 0:
        params.InputFormat = format;
        break;
    case 1:
        params.InputFormatB = format;
        break;
    case 2:
        params.InputFormatC = format;
        break;
    case 3:
        params.InputFormatD = format;
        break;
    default:
        break;
    }
}

void SetBasisPackPick(vy::cook::BasisEncodeParams& params,
                      int32_t lane,
                      const vy::cook::ChannelPick& pick) noexcept
{
    switch (lane)
    {
    case 0:
        params.PackR = pick;
        break;
    case 1:
        params.PackG = pick;
        break;
    case 2:
        params.PackB = pick;
        break;
    case 3:
        params.PackA = pick;
        break;
    default:
        break;
    }
}

vy::cook::LowerAssetResult TryRegisterSurfaceChannelProvider(
    const std::string& material_id,
    vy::cook::CookedMaterialTextureBit bit,
    SurfaceChannelProvider candidate,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask)
{
    for (const SurfaceChannelProvider& existing : out_providers)
    {
        if (existing.ChannelName != candidate.ChannelName)
        {
            continue;
        }

        if (existing.Ref->TargetId == candidate.Ref->TargetId &&
            existing.LaneIndex == candidate.LaneIndex)
        {
            if (IsSurfaceSlotBit(bit))
            {
                out_surface_source_mask |= static_cast<uint32_t>(bit);
            }

            return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
        }

        return MakeRuleError(
            vy::VerityCode::FieldOutOfRange,
            candidate.Ref->FieldPath,
            "Material '" + material_id + "' has duplicate channel '" +
                candidate.ChannelName + "' supplied by both texture '" +
                existing.Ref->TargetId.ToUuidString() + "' (" + existing.Ref->FieldPath +
                ") and texture '" + candidate.Ref->TargetId.ToUuidString() + "' (" +
                candidate.Ref->FieldPath + ").");
    }

    if (IsSurfaceSlotBit(bit))
    {
        out_surface_source_mask |= static_cast<uint32_t>(bit);
    }

    out_providers.push_back(std::move(candidate));
    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult CollectTextureSurfaceChannels(
    const std::string& material_id,
    const vy::cook::LoweredRefBinding& ref,
    const vy::cook::LoweredAsset* lowered_tex,
    const asset::Texture2D& texture,
    vy::cook::CookedMaterialTextureBit bit,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask,
    std::vector<vy::VerityDiagnostic>& out_warnings)
{
    const std::array<std::string_view, 4> lanes
    {
        texture.Channels.R,
        texture.Channels.G,
        texture.Channels.B,
        texture.Channels.A,
    };

    for (int32_t laneIdx = 0; laneIdx < 4; ++laneIdx)
    {
        const std::string_view channelName = lanes[static_cast<size_t>(laneIdx)];

        if (channelName.empty())
        {
            continue;
        }

        if (!IsKnownChannelName(channelName))
        {
            AppendWarning(
                out_warnings,
                vy::VerityCode::FieldOutOfRange,
                ref.FieldPath,
                "Material '" + material_id + "' texture '" + ref.TargetId.ToUuidString() + "' (" +
                    ref.FieldPath + ") uses custom channel '" + std::string{ channelName } +
                    "', which is ignored during material cooking.");
            continue;
        }

        if (!IsSurfaceChannelName(channelName))
        {
            continue;
        }

        SurfaceChannelProvider candidate
        {
            .Ref = &ref,
            .LoweredTexture = lowered_tex,
            .Texture = texture,
            .LaneIndex = laneIdx,
            .ChannelName = std::string{ channelName },
        };
        vy::cook::LowerAssetResult regRes = TryRegisterSurfaceChannelProvider(material_id,
                                                                              bit,
                                                                              std::move(candidate),
                                                                              out_providers,
                                                                              out_surface_source_mask);

        if (!regRes.Succeeded())
        {
            return regRes;
        }
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult CollectMaterialSurfaceProviders(
    const vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& material_asset,
    std::vector<SurfaceChannelProvider>& out_providers,
    uint32_t& out_surface_source_mask,
    std::vector<vy::VerityDiagnostic>& out_warnings)
{
    out_providers.clear();
    out_surface_source_mask = 0u;
    out_warnings.clear();

    const std::string materialId = material_asset.Asset.ToUuidString();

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

        const vy::cook::LoweredAsset* loweredTex = builder.FindLowered(ref.TargetId);

        if (loweredTex == nullptr)
        {
            continue;
        }

        asset::Texture2D texture{};
        vy::cook::LowerAssetResult decodeRes = DecodeCookAssetStruct(builder, *loweredTex, texture);

        if (!decodeRes.Succeeded())
        {
            return decodeRes;
        }

        vy::cook::LowerAssetResult slotRes = ValidateMaterialSlotSemantics(materialId, ref, texture, bit);

        if (!slotRes.Succeeded())
        {
            return slotRes;
        }

        // HeightMap stays its own 16-bit binding and never feeds surface ORD/ORM packing.
        if (bit == vy::cook::CookedMaterialTextureBit::Height)
        {
            continue;
        }

        vy::cook::LowerAssetResult collectRes = CollectTextureSurfaceChannels(materialId,
                                                                              ref,
                                                                              loweredTex,
                                                                              texture,
                                                                              bit,
                                                                              out_providers,
                                                                              out_surface_source_mask,
                                                                              out_warnings);

        if (!collectRes.Succeeded())
        {
            return collectRes;
        }
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult CollectSurfacePackInputs(
    const std::string& material_id,
    const SurfaceLayoutSpec& layout,
    const std::vector<SurfaceChannelProvider>& providers,
    std::array<const SurfaceChannelProvider*, 4>& out_lane_providers,
    std::vector<SurfaceInputTexture>& out_inputs)
{
    out_lane_providers = { nullptr, nullptr, nullptr, nullptr };
    out_inputs.clear();

    for (size_t outLane = 0u; outLane < 4u; ++outLane)
    {
        const std::string_view wanted = layout.Channels[outLane].ChannelName;

        if (wanted.empty())
        {
            continue;
        }

        for (const SurfaceChannelProvider& provider : providers)
        {
            if (provider.ChannelName == wanted)
            {
                out_lane_providers[outLane] = &provider;
                break;
            }
        }
    }

    for (size_t outLane = 0u; outLane < 4u; ++outLane)
    {
        const SurfaceChannelProvider* provider = out_lane_providers[outLane];

        if (provider == nullptr)
        {
            continue;
        }

        // Source RGB lanes carry the texture's ColorSpace; source alpha is always linear.
        if (provider->LaneIndex < 3 && provider->Texture.ColorSpace != layout.ColorSpace)
        {
            return MakeRuleError(
                vy::VerityCode::FieldOutOfRange,
                provider->Ref->FieldPath,
                "Material '" + material_id + "' texture '" + provider->Ref->TargetId.ToUuidString() +
                    "' (" + provider->Ref->FieldPath + ") supplies '" + provider->ChannelName +
                    "' with incompatible ColorSpace for " + std::string{ layout.Name } + ".");
        }

        if (BasisInputFormatForSource(provider->Texture.SourceFormat) == vy::cook::BasisInputFormat::Invalid)
        {
            return MakeRuleError(
                vy::VerityCode::InvalidOperation,
                provider->Ref->FieldPath,
                "Material '" + material_id + "' texture '" + provider->Ref->TargetId.ToUuidString() +
                    "' (" + provider->Ref->FieldPath + "): repacking needs a PNG or JPEG source.");
        }

        const auto matchesId = [provider](const SurfaceInputTexture& existing)
        {
            return existing.Ref->TargetId == provider->Ref->TargetId;
        };

        if (std::ranges::none_of(out_inputs, matchesId))
        {
            out_inputs.push_back(SurfaceInputTexture
                                 {
                                     .Ref = provider->Ref,
                                     .LoweredTexture = provider->LoweredTexture,
                                     .Texture = provider->Texture,
                                 });
        }
    }

    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

void ConfigureSurfacePackParams(const SurfaceLayoutSpec& layout,
                                const std::vector<SurfaceInputTexture>& inputs,
                                const std::array<const SurfaceChannelProvider*, 4>& lane_providers,
                                uint8_t pack_level,
                                vy::cook::BasisEncodeParams& out_params) noexcept
{
    out_params = vy::cook::BasisEncodeParams{};
    out_params.Mode = (layout.ColorSpace == asset::TextureColorSpace::Srgb)
                          ? vy::cook::BasisLayerMode::ColorSrgb
                          : vy::cook::BasisLayerMode::LinearData;
    out_params.PackLevel = pack_level;
    out_params.MaxResolution = inputs[0].Texture.MaxResolution;
    out_params.WrapMips = (inputs[0].Texture.AddressMode == asset::TextureAddressMode::Wrap);

    for (size_t i = 0u; i < inputs.size(); ++i)
    {
        const vy::cook::BasisInputFormat fmt = BasisInputFormatForSource(inputs[i].Texture.SourceFormat);
        SetBasisInputFormat(out_params, static_cast<int32_t>(i), fmt);
        out_params.MaxResolution = std::max(out_params.MaxResolution, inputs[i].Texture.MaxResolution);
    }

    for (size_t outLane = 0u; outLane < 4u; ++outLane)
    {
        const SurfaceChannelProvider* provider = lane_providers[outLane];

        if (provider == nullptr)
        {
            SetBasisPackPick(out_params,
                             static_cast<int32_t>(outLane),
                             vy::cook::ChannelPick
                             {
                                 .Input = vy::cook::ChannelPickInput::Constant,
                                 .Channel = vy::cook::ChannelPickLane::R,
                                 .Invert = false,
                                 .Constant = layout.Channels[outLane].DefaultValue,
                             });
            continue;
        }

        int32_t inputIdx = -1;

        for (size_t i = 0u; i < inputs.size(); ++i)
        {
            if (inputs[i].Ref->TargetId == provider->Ref->TargetId)
            {
                inputIdx = static_cast<int32_t>(i);
                break;
            }
        }

        SetBasisPackPick(out_params,
                         static_cast<int32_t>(outLane),
                         vy::cook::ChannelPick
                         {
                             .Input = ChannelPickInputForIndex(inputIdx),
                             .Channel = ChannelPickLaneForIndex(provider->LaneIndex),
                             .Invert = false,
                             .Constant = 1.0f,
                         });
    }
}

vy::cook::LowerAssetResult BuildSurfacePackNode(
    vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& material_asset,
    const SurfaceLayoutSpec& layout,
    const std::vector<SurfaceChannelProvider>& providers,
    const vy::cook::CoreAssetCookTools* tools,
    uint32_t& out_encode_node,
    vy::AssetId& out_primary_asset)
{
    const std::string materialId = material_asset.Asset.ToUuidString();
    std::vector<SurfaceInputTexture> inputs;
    std::array<const SurfaceChannelProvider*, 4> laneProviders{};
    vy::cook::LowerAssetResult inputRes =
        CollectSurfacePackInputs(materialId, layout, providers, laneProviders, inputs);

    if (!inputRes.Succeeded())
    {
        return inputRes;
    }

    if (tools == nullptr || tools->BasisEncoderTool == foundation::content::BlobKey{})
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "BasisEncoderTool",
                             "CoreAssetCookTools.BasisEncoderTool is required to pack surface textures.");
    }

    vy::cook::BasisEncodeParams encodeParams{};
    ConfigureSurfacePackParams(layout, inputs, laneProviders, tools->BasisPackLevel, encodeParams);

    constexpr std::array<std::string_view, 4> k_SourceSlots
    {
        "Source",
        "SourceB",
        "SourceC",
        "SourceD",
    };

    const uint32_t toolNode = builder.AddToolKey(tools->BasisEncoderTool);
    out_encode_node = builder.AddNode(cc::AuthoredNode
                                      {
                                          .KindName = std::string{ vy::cook::BasisEncodeKind::Name },
                                          .Params = cc::ParamsBox::Make(encodeParams),
                                      });
    builder.AddEdge(toolNode, "Tool", out_encode_node, "Encoder");

    for (size_t i = 0u; i < inputs.size(); ++i)
    {
        const vy::cook::LoweredBlobBinding* sourceBlob =
            FindBlobBinding(*inputs[i].LoweredTexture, "SourceBlob");

        if (sourceBlob == nullptr)
        {
            return MakeRuleError(
                vy::VerityCode::BlobNotFound,
                "SourceBlob",
                "Material '" + materialId + "' texture '" + inputs[i].Ref->TargetId.ToUuidString() +
                    "' requires a SourceBlob for surface repacking.");
        }

        builder.AddEdge(sourceBlob->SourceNodeIndex,
                        "Contents",
                        out_encode_node,
                        k_SourceSlots[i]);
    }

    out_primary_asset = inputs[0].Ref->TargetId;
    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

std::vector<vy::cook::LoweredMaterialTextureBinding> CollectMaterialTextureBindings(
    const vy::cook::LoweredAsset& material_asset)
{
    std::vector<vy::cook::LoweredMaterialTextureBinding> textures;
    const vy::cook::DerivedNodeBinding* derivedSurface = nullptr;

    for (const vy::cook::DerivedNodeBinding& derived : material_asset.DerivedOutputs)
    {
        if (derived.Name == "SurfaceMap")
        {
            derivedSurface = &derived;
            break;
        }
    }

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

        if (derivedSurface != nullptr && IsSurfaceSlotBit(bit))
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

    if (derivedSurface != nullptr)
    {
        textures.push_back(vy::cook::LoweredMaterialTextureBinding
                           {
                               .Slot = vy::cook::CookedMaterialTextureBit::Surface,
                               .TextureAsset = derivedSurface->SourceAsset,
                               .TextureOutput = derivedSurface->Output,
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

    int32_t normalXLane = -1;
    int32_t normalYLane = -1;
    const bool isNormal = FindNormalChannelLanes(texture.Channels, normalXLane, normalYLane);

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

    if (isNormal)
    {
        SetBasisPackPick(encodeParams,
                         0,
                         vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A,
                                                ChannelPickLaneForIndex(normalXLane),
                                                false,
                                                1.0f });
        SetBasisPackPick(encodeParams,
                         1,
                         vy::cook::ChannelPick{ vy::cook::ChannelPickInput::A,
                                                ChannelPickLaneForIndex(normalYLane),
                                                texture.NormalY == asset::NormalYConvention::OpenGlPositiveY,
                                                1.0f });
        const vy::cook::ChannelPick constOne{ vy::cook::ChannelPickInput::Constant,
                                              vy::cook::ChannelPickLane::R,
                                              false,
                                              1.0f };
        SetBasisPackPick(encodeParams, 2, constOne);
        SetBasisPackPick(encodeParams, 3, constOne);
    }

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

vy::cook::LowerAssetResult ResolveMaterialSurface(
    vy::cook::SnapshotCookBuilder& builder,
    const vy::cook::LoweredAsset& asset,
    const std::vector<SurfaceChannelProvider>& surface_providers,
    uint32_t surface_source_mask,
    const vy::cook::CoreAssetCookTools* tools,
    uint32_t& out_bound_mask,
    vy::cook::MaterialSurfaceLayout& out_layout,
    std::vector<vy::cook::DerivedNodeBinding>& out_derived)
{
    out_layout = vy::cook::MaterialSurfaceLayout::SurfaceOrd;
    out_derived.clear();

    if (surface_providers.empty())
    {
        return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
    }

    const auto suppliesMetalness = [](const SurfaceChannelProvider& provider)
    {
        return provider.ChannelName == asset::channel::Metalness;
    };

    if (std::ranges::any_of(surface_providers, suppliesMetalness))
    {
        out_layout = vy::cook::MaterialSurfaceLayout::SurfaceOrm;
    }

    const SurfaceLayoutSpec& layoutSpec = FindSurfaceLayoutSpec(out_layout);
    const SurfaceChannelProvider* passThroughProvider = nullptr;
    bool singleTextureForLayout = true;

    for (const SurfaceChannelProvider& provider : surface_providers)
    {
        bool fillsLayoutLane = false;

        for (const SurfaceChannelSlotSpec& slot : layoutSpec.Channels)
        {
            if (!slot.ChannelName.empty() && slot.ChannelName == provider.ChannelName)
            {
                fillsLayoutLane = true;
                break;
            }
        }

        if (!fillsLayoutLane)
        {
            continue;
        }

        if (passThroughProvider == nullptr)
        {
            passThroughProvider = &provider;
        }
        else if (passThroughProvider->Ref->TargetId != provider.Ref->TargetId)
        {
            singleTextureForLayout = false;
            break;
        }
    }

    if (singleTextureForLayout &&
        passThroughProvider != nullptr &&
        MatchesSurfaceLayoutExactly(passThroughProvider->Texture.Channels, layoutSpec))
    {
        if (passThroughProvider->Texture.ColorSpace != layoutSpec.ColorSpace)
        {
            return MakeRuleError(
                vy::VerityCode::FieldOutOfRange,
                passThroughProvider->Ref->FieldPath,
                "Material '" + asset.Asset.ToUuidString() + "' texture '" +
                    passThroughProvider->Ref->TargetId.ToUuidString() + "' (" +
                    passThroughProvider->Ref->FieldPath + ") has incompatible ColorSpace for " +
                    std::string{ layoutSpec.Name } + ".");
        }

        out_bound_mask |= static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface);

        if (surface_source_mask != static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface))
        {
            out_bound_mask &= ~surface_source_mask;
            out_bound_mask |= static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface);
            out_derived.push_back(vy::cook::DerivedNodeBinding
                                  {
                                      .Name = "SurfaceMap",
                                      .SourceAsset = passThroughProvider->Ref->TargetId,
                                      .Output = passThroughProvider->Ref->TargetOutput,
                                  });
        }

        return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
    }

    uint32_t packEncodeNode = 0u;
    vy::AssetId primaryAsset{};
    vy::cook::LowerAssetResult packRes = BuildSurfacePackNode(builder,
                                                              asset,
                                                              layoutSpec,
                                                              surface_providers,
                                                              tools,
                                                              packEncodeNode,
                                                              primaryAsset);

    if (!packRes.Succeeded())
    {
        return packRes;
    }

    out_bound_mask &= ~surface_source_mask;
    out_bound_mask |= static_cast<uint32_t>(vy::cook::CookedMaterialTextureBit::Surface);
    out_derived.push_back(vy::cook::DerivedNodeBinding
                          {
                              .Name = "SurfaceMap",
                              .SourceAsset = primaryAsset,
                              .Output = vy::cook::CookNodeOutput
                              {
                                  .NodeIndex = packEncodeNode,
                                  .OutputName = "Ktx2",
                              },
                          });
    return vy::cook::LowerAssetResult{ .Code = vy::VerityCode::Success };
}

vy::cook::LowerAssetResult CookMaterialRule(vy::cook::SnapshotCookBuilder& builder,
                                            const vy::cook::LoweredAsset& asset,
                                            void* user_data)
{
    const auto* tools = static_cast<const vy::cook::CoreAssetCookTools*>(user_data);

    std::vector<SurfaceChannelProvider> surfaceProviders;
    uint32_t surfaceSourceMask = 0u;
    std::vector<vy::VerityDiagnostic> warnings;
    vy::cook::LowerAssetResult collectRes =
        CollectMaterialSurfaceProviders(builder, asset, surfaceProviders, surfaceSourceMask, warnings);

    if (!collectRes.Succeeded())
    {
        return collectRes;
    }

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

    vy::cook::MaterialSurfaceLayout chosenLayout = vy::cook::MaterialSurfaceLayout::SurfaceOrd;
    std::vector<vy::cook::DerivedNodeBinding> derivedOutputs;
    vy::cook::LowerAssetResult surfaceRes = ResolveMaterialSurface(builder,
                                                                   asset,
                                                                   surfaceProviders,
                                                                   surfaceSourceMask,
                                                                   tools,
                                                                   boundMask,
                                                                   chosenLayout,
                                                                   derivedOutputs);

    if (!surfaceRes.Succeeded())
    {
        return surfaceRes;
    }

    vy::cook::MaterialPackParams packParams{};
    packParams.BoundTexturesMask = boundMask;
    packParams.SurfaceLayout = chosenLayout;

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
    result.DerivedOutputs = std::move(derivedOutputs);
    result.Diagnostics = std::move(warnings);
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

    const vy::cook::MeshDrawPath drawPath =
        (tools != nullptr) ? tools->DrawPath : vy::cook::MeshDrawPath::Both;

    if (drawPath == vy::cook::MeshDrawPath::Invalid)
    {
        return MakeRuleError(vy::VerityCode::FieldOutOfRange,
                             "DrawPath",
                             "CoreAssetCookTools.DrawPath cannot be Invalid.");
    }

    if ((drawPath == vy::cook::MeshDrawPath::Meshlets || drawPath == vy::cook::MeshDrawPath::Both) &&
        !mesh.BuildClusters)
    {
        return MakeRuleError(vy::VerityCode::InvalidOperation,
                             "BuildClusters",
                             "asset.StaticMesh requires BuildClusters=true for DrawPath=" +
                                 std::string{ vy::cook::ToString(drawPath) } + ".");
    }

    uint32_t finalNode = lodNode;

    if (drawPath != vy::cook::MeshDrawPath::Indexed)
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

    vy::cook::MeshPackParams packParams{};
    packParams.DrawPath = drawPath;

    const uint32_t packNode = builder.AddNode(
        cc::AuthoredNode
        {
            .KindName = std::string{ vy::cook::MeshPackKind::Name },
            .Params = cc::ParamsBox::Make(packParams),
        });
    builder.AddEdge(finalNode, "Cooked", packNode, "Cooked");

    vy::cook::LowerAssetResult result{};
    result.Code = vy::VerityCode::Success;
    result.Output = vy::cook::CookNodeOutput{ .NodeIndex = finalNode, .OutputName = "Cooked" };
    result.DerivedOutputs.push_back(vy::cook::DerivedNodeBinding
                                    {
                                        .Name = "RuntimeMesh",
                                        .SourceAsset = asset.Asset,
                                        .Output = vy::cook::CookNodeOutput
                                        {
                                            .NodeIndex = packNode,
                                            .OutputName = "Runtime",
                                        },
                                    });
    return result;
}
} // namespace
