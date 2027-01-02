#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_ASSET_COOK_RULES_HPP
#define DIAMOND_DOGS_VERITY_COOK_ASSET_COOK_RULES_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include "verity/cook/SnapshotCook.hpp"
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
#include <vector>

namespace cc
{
class KindRegistry;
} // namespace cc

namespace vy::cook
{
struct CookedMesh;

inline constexpr std::string_view k_CookedMaterialPayload{ "Material/Cooked" };
inline constexpr uint32_t k_CookedMaterialVersion = 3u;

/** @brief Shading and alpha classification computed from ShadingModel and AlphaMode.
 * Two-sided is cull state, and missing textures bind a 1x1 default at runtime; neither is a class. */
enum class MaterialClass : uint8_t
{
    Invalid = 0,
    StandardOpaque = 1,
    StandardMask = 2,
    FoliageOpaque = 3,
    FoliageMask = 4,
    UnlitOpaque = 5,
    UnlitMask = 6,
};

/** @brief Returns a stable text name for a MaterialClass value. */
[[nodiscard]] std::string_view ToString(MaterialClass material_class) noexcept;

/** @brief Classifies a material strictly from its ShadingModel and AlphaMode. */
[[nodiscard]] MaterialClass ClassifyMaterial(asset::MaterialShadingModel shading_model,
                                             asset::MaterialAlphaMode alpha_mode) noexcept;

/** @brief Selects the channel layout stored in a cooked material Surface texture. */
enum class MaterialSurfaceLayout : uint8_t
{
    Invalid = 0,
    SurfaceOrd = 1,
    SurfaceOrm = 2,
};

/** @brief Returns a stable text name for a MaterialSurfaceLayout value. */
[[nodiscard]] std::string_view ToString(MaterialSurfaceLayout layout) noexcept;

/** @brief Bitmask indicating which texture map slots are bound on a CookedMaterialData payload. */
enum class CookedMaterialTextureBit : uint32_t
{
    Invalid = 0u,
    BaseColor = 1u << 0u,
    Normal = 1u << 1u,
    Surface = 1u << 2u,
    Roughness = 1u << 3u,
    Metalness = 1u << 4u,
    Ao = 1u << 5u,
    Emissive = 1u << 6u,
    Fx = 1u << 7u,
    Height = 1u << 8u,
};

[[nodiscard]] constexpr CookedMaterialTextureBit operator|(CookedMaterialTextureBit lhs,
                                                           CookedMaterialTextureBit rhs) noexcept
{
    return static_cast<CookedMaterialTextureBit>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
}

[[nodiscard]] constexpr CookedMaterialTextureBit operator&(CookedMaterialTextureBit lhs,
                                                           CookedMaterialTextureBit rhs) noexcept
{
    return static_cast<CookedMaterialTextureBit>(static_cast<uint32_t>(lhs) & static_cast<uint32_t>(rhs));
}

/** @brief Error returned when reading a DDMT Material/Cooked buffer fails. */
enum class CookedMaterialError : uint8_t
{
    Invalid = 0,
    Success = 1,
    Truncated = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidValues = 5,
};

/** @brief Returns a stable text name for a CookedMaterialError value. */
[[nodiscard]] std::string_view ToString(CookedMaterialError error) noexcept;

/** @brief Renderer-ready Stage 3 cooked material parameters and bound-slot mask. */
struct CookedMaterialData
{
    asset::MaterialShadingModel ShadingModel{ asset::MaterialShadingModel::Standard };
    asset::MaterialAlphaMode AlphaMode{ asset::MaterialAlphaMode::Opaque };
    MaterialClass Class{ MaterialClass::StandardOpaque };
    MaterialSurfaceLayout SurfaceLayout{ MaterialSurfaceLayout::SurfaceOrd };
    bool DoubleSided{ false };
    float AlphaCutoff{ 0.5f };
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
    uint32_t BoundTexturesMask{ 0u };

    friend bool operator==(const CookedMaterialData&, const CookedMaterialData&) noexcept = default;
};

/** @brief Serializes CookedMaterialData into deterministic little-endian DDMT bytes. */
[[nodiscard]] std::vector<std::byte> WriteCookedMaterial(const CookedMaterialData& material);

/** @brief Validates and parses a DDMT Material/Cooked byte buffer. */
[[nodiscard]] std::expected<CookedMaterialData, CookedMaterialError> ReadCookedMaterial(
    std::span<const std::byte> bytes);

/** @brief Parameters for vy.MaterialPack carrying the ref-derived bound texture slot mask and surface layout. */
struct MaterialPackParams
{
    uint32_t BoundTexturesMask{ 0u };
    MaterialSurfaceLayout SurfaceLayout{ MaterialSurfaceLayout::SurfaceOrd };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::MaterialSurfaceLayout>
{
    using T = vy::cook::MaterialSurfaceLayout;

    static constexpr std::string_view Name = "vy.cook.MaterialSurfaceLayout";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "SurfaceOrd", T::SurfaceOrd },
        EnumCase<T>{ "SurfaceOrm", T::SurfaceOrm },
    };
};

template<>
struct Describe<vy::cook::MaterialPackParams>
{
    using T = vy::cook::MaterialPackParams;

    static constexpr std::string_view Name = "vy.cook.MaterialPackParams";
    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "BoundTexturesMask", &T::BoundTexturesMask },
        Field<T, vy::cook::MaterialSurfaceLayout>{ "SurfaceLayout", &T::SurfaceLayout },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Packs a flattened asset.Material cc.Asset into DDMT Material/Cooked without texture input edges. */
struct MaterialPackKind
{
    static constexpr std::string_view Name{ "vy.MaterialPack" };
    static constexpr uint32_t Version{ 4 };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MaterialPackParams>() };
    using Params = MaterialPackParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Asset", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Material", cc::ArtifactKind::CpuBytes, k_CookedMaterialPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for packing DDMT bytes. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Decodes the flattened material scalars, records params.BoundTexturesMask, and emits DDMT bytes. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};

/** @brief One lowered texture slot binding on a material, stored outside cooked DDMT bytes. */
struct LoweredMaterialTextureBinding
{
    CookedMaterialTextureBit Slot{ CookedMaterialTextureBit::Invalid };
    AssetId TextureAsset{};
    CookNodeOutput TextureOutput;
};

/** @brief Side-table entry mapping one authored StaticMesh slot name to a lowered material and its textures. */
struct MeshMaterialSlotBinding
{
    std::string SlotName;
    AssetId MaterialAsset{};
    CookNodeOutput MaterialOutput;
    std::vector<LoweredMaterialTextureBinding> Textures;
    bool UsedFallback{ false };
};

/** @brief Separate binding table produced at lowering that maps mesh material slots to cooked outputs. */
struct MeshMaterialBindingTable
{
    AssetId MeshAsset{};
    std::vector<MeshMaterialSlotBinding> Slots;
};

/** @brief Per-part material assignment after matching CookedMeshPart::MaterialSlotName by name. */
struct ResolvedPartMaterialBinding
{
    int32_t PartIndex{ -1 };
    std::string PartSlotName;
    AssetId MaterialAsset{};
    CookNodeOutput MaterialOutput;
    std::vector<LoweredMaterialTextureBinding> Textures;
    bool UsedFallback{ false };
};

/** @brief Builds the separate MeshMaterialBindingTable for a lowered asset.StaticMesh. */
[[nodiscard]] MeshMaterialBindingTable BuildMeshMaterialBindingTable(
    const SnapshotCookBuilder& builder,
    const AssetId& mesh_asset_id,
    std::vector<VerityDiagnostic>& out_diagnostics);

/** @brief Matches each CookedMeshPart::MaterialSlotName against bindings, falling back to default on miss. */
[[nodiscard]] std::vector<ResolvedPartMaterialBinding> ResolveMeshPartMaterials(
    const CookedMesh& cooked_mesh,
    const MeshMaterialBindingTable& bindings,
    std::vector<VerityDiagnostic>& out_diagnostics);

/** @brief Registered external tool keys used by RegisterCoreAssetCookRules. */
struct CoreAssetCookTools
{
    foundation::content::BlobKey BasisEncoderTool{};
    foundation::content::BlobKey MeshImporterTool{};
    int32_t MeshLodCount{ 3 };
    float MeshLodTargetRatio{ 0.5f };
    float MeshLodMaxError{ 0.02f };
    uint8_t BasisPackLevel{ 1u };
    MeshDrawPath DrawPath{ MeshDrawPath::Both };
};

/** @brief Registers all Stage 2 and Stage 3 core asset cc kinds into registry. */
[[nodiscard]] bool RegisterCoreAssetKinds(cc::KindRegistry& registry);

/** @brief Registers SnapshotCookBuilder rules for asset.Texture2D, asset.Material, and asset.StaticMesh. */
void RegisterCoreAssetCookRules(CookRuleRegistry& rules, CoreAssetCookTools* tools);

namespace detail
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
} // namespace detail
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_ASSET_COOK_RULES_HPP
