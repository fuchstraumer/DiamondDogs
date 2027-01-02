#pragma once
#ifndef DIAMOND_DOGS_WORLD_RUNTIME_WORLD_LOWERING_HPP
#define DIAMOND_DOGS_WORLD_RUNTIME_WORLD_LOWERING_HPP
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "world/WorldTypes.hpp"
#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace vy
{
class PreviewOverlay;
class TypeRegistry;
}

namespace world::runtime
{
/** @brief Identifies which flat runtime table a lowered row belongs to. */
enum class LoweredTableKind : uint8_t
{
    Invalid = 0,
    PlaceholderBox = 1,
    StaticMesh = 2,
};

/** @brief Cooked flat row for a placed placeholder box. Intentionally excludes authoring AssetId. */
struct LoweredPlaceholderBoxRow
{
    math::Double3 FrameLocalPosition{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    world::PrimitiveShape Shape{ world::PrimitiveShape::Box };
    math::Float3 HalfExtents{ 0.5f, 0.5f, 0.5f };
    math::Float3 Color{ 0.72f, 0.72f, 0.72f };
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };
    bool Visible{ true };

    friend bool operator==(const LoweredPlaceholderBoxRow&, const LoweredPlaceholderBoxRow&) noexcept = default;
};

/** @brief Cooked flat row for a placed static mesh. Intentionally excludes the placed item's authoring AssetId. */
struct LoweredStaticMeshRow
{
    math::Double3 FrameLocalPosition{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    vy::AssetId MeshAsset{};
    int32_t MaterialOverrideOffset{ 0 };
    int32_t MaterialOverrideCount{ 0 };
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };
    bool Visible{ true };

    friend bool operator==(const LoweredStaticMeshRow&, const LoweredStaticMeshRow&) noexcept = default;
};

/** @brief Flat cooked runtime representation of a level produced by LowerLevelFromSnapshot. */
struct LoweredWorldTables
{
    math::Double3 FrameOriginFromRoot{ 0.0, 0.0, 0.0 };
    std::array<float, 4> FrameRotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    std::vector<LoweredPlaceholderBoxRow> PlaceholderBoxes;
    std::vector<LoweredStaticMeshRow> StaticMeshes;
    std::vector<vy::AssetId> MaterialOverridePool;

    /** @brief Returns the material override slice in MaterialOverridePool for row, or empty if out of range. */
    [[nodiscard]] std::span<const vy::AssetId> MaterialOverridesFor(
        const LoweredStaticMeshRow& row) const noexcept;

    friend bool operator==(const LoweredWorldTables&, const LoweredWorldTables&) noexcept = default;
};

/** @brief Maps one lowered table row back to its originating authoring AssetId. */
struct SideTableEntry
{
    LoweredTableKind Table{ LoweredTableKind::Invalid };
    int32_t RowIndex{ -1 };
    vy::AssetId Asset{};
};

/** @brief External side table mapping cooked runtime rows back to authoring AssetIds so identical clones
 *  can share identical LoweredWorldTables while resolving to distinct assets. */
struct WorldLoweringSideTable
{
    std::vector<SideTableEntry> Entries;

    /** @brief Returns the AssetId owning (table, row_index), or an invalid AssetId if absent. */
    [[nodiscard]] vy::AssetId LookupAsset(LoweredTableKind table, int32_t row_index) const noexcept;
};

/** @brief Result of lowering a world.Level from a Verity snapshot (with optional live PreviewOverlay). */
struct LoweredLevelResult
{
    vy::VerityCode Code{ vy::VerityCode::Invalid };
    LoweredWorldTables Tables;
    WorldLoweringSideTable SideTable;
    std::vector<vy::VerityDiagnostic> Diagnostics;

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Code == vy::VerityCode::Success;
    }
};

/** @brief Lowers a world.Level and its contained world.PlacedItems into flat runtime tables plus an external
 *  side table. Used identically for live preview (overlay != nullptr) and cooking (overlay == nullptr). */
[[nodiscard]] LoweredLevelResult LowerLevelFromSnapshot(const vy::Snapshot& snapshot,
                                                        const vy::AssetId& level_id,
                                                        const vy::PreviewOverlay* overlay,
                                                        const vy::TypeRegistry& registry);

/** @brief Computes camera-relative single-precision coordinates by subtracting in double precision first. */
[[nodiscard]] math::Float3 CameraRelativePosition(
    const math::Double3& item_frame_local,
    const math::Double3& camera_frame_local) noexcept;
} // namespace world::runtime

#endif // !DIAMOND_DOGS_WORLD_RUNTIME_WORLD_LOWERING_HPP
