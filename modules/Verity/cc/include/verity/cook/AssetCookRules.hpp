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
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <tuple>
#include <vector>

namespace cc
{
class KindRegistry;
} // namespace cc

namespace vy::cook
{
class CookRuleRegistry;

inline constexpr std::string_view k_CookedMaterialPayload{ "Material/Cooked" };
inline constexpr uint32_t k_CookedMaterialVersion = 1u;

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
    asset::MaterialSurfacePacking SurfacePacking{ asset::MaterialSurfacePacking::Separate };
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

/** @brief Empty params struct for vy.MaterialPack. */
struct MaterialPackParams
{
};

/** @brief Packs a flattened asset.Material cc.Asset plus optional upstream textures into DDMT Material/Cooked. */
struct MaterialPackKind
{
    static constexpr std::string_view Name{ "vy.MaterialPack" };
    static constexpr uint32_t Version{ 1 };
    using Params = MaterialPackParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Asset", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Asset" },
        cc::Slot{ "BaseColorMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "NormalMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "SurfaceMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "RoughnessMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "MetalnessMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "AoMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "EmissiveMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "FxMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
        cc::Slot{ "HeightMap", cc::SlotUse::Optional, cc::ArtifactKind::CpuBytes, "" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Material", cc::ArtifactKind::CpuBytes, k_CookedMaterialPayload },
    };

    /** @brief Decodes the flattened material scalars, records bound texture slots, and emits DDMT bytes. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};

/** @brief Registered external tool keys used by RegisterCoreAssetCookRules. */
struct CoreAssetCookTools
{
    foundation::content::BlobKey BasisEncoderTool{};
    foundation::content::BlobKey MeshImporterTool{};
    int32_t MeshLodCount{ 3 };
    float MeshLodTargetRatio{ 0.5f };
    float MeshLodMaxError{ 0.02f };
    uint8_t BasisPackLevel{ 1u };
};

/** @brief Registers all Stage 2 and Stage 3 core asset cc kinds into registry. */
[[nodiscard]] bool RegisterCoreAssetKinds(cc::KindRegistry& registry);

/** @brief Registers SnapshotCookBuilder rules for asset.Texture2D, asset.Material, and asset.StaticMesh. */
void RegisterCoreAssetCookRules(CookRuleRegistry& rules, const CoreAssetCookTools* tools);
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::MaterialPackParams>
{
    using T = vy::cook::MaterialPackParams;

    static constexpr std::string_view Name = "vy.cook.MaterialPackParams";
    static constexpr std::tuple<> Fields{};
};
} // namespace foundation::reflect

#endif // !DIAMOND_DOGS_VERITY_COOK_ASSET_COOK_RULES_HPP
