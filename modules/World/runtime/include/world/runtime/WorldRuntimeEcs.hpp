#pragma once
#ifndef DIAMOND_DOGS_WORLD_RUNTIME_WORLD_RUNTIME_ECS_HPP
#define DIAMOND_DOGS_WORLD_RUNTIME_WORLD_RUNTIME_ECS_HPP
#include "verity/VerityIds.hpp"
#include "world/runtime/WorldLowering.hpp"
#include <array>
#include <cstdint>
#include <memory>
#include <optional>

namespace world::runtime
{
/** @brief Disposable EnTT runtime world rebuilt purely from LoweredWorldTables and a side table.
 *  Keeps entt::registry strictly behind a pimpl so no third-party ECS headers leak into public API. */
class WorldRuntimeEcs
{
public:
    WorldRuntimeEcs();
    ~WorldRuntimeEcs();

    WorldRuntimeEcs(const WorldRuntimeEcs&) = delete;
    WorldRuntimeEcs& operator=(const WorldRuntimeEcs&) = delete;
    WorldRuntimeEcs(WorldRuntimeEcs&&) noexcept;
    WorldRuntimeEcs& operator=(WorldRuntimeEcs&&) noexcept;

    /** @brief Clears the ECS completely and spawns entities purely from the flat lowered tables. */
    void RebuildFromTables(const LoweredWorldTables& tables, const WorldLoweringSideTable& side_table);

    /** @brief Returns the authoring AssetId mapped to entity_id, or an invalid AssetId if absent. */
    [[nodiscard]] vy::AssetId FindAssetForEntity(uint32_t entity_id) const noexcept;

    /** @brief Returns the entity handle mapped to asset_id, or std::nullopt if absent. */
    [[nodiscard]] std::optional<uint32_t> FindEntityForAsset(const vy::AssetId& asset_id) const noexcept;

    /** @brief Returns the total number of spawned entities. */
    [[nodiscard]] int32_t EntityCount() const noexcept;

    /** @brief Returns the number of spawned placeholder box entities. */
    [[nodiscard]] int32_t BoxComponentCount() const noexcept;

    /** @brief Returns the number of spawned static mesh entities. */
    [[nodiscard]] int32_t MeshComponentCount() const noexcept;

    /** @brief Returns the frame-local position of a box entity, or std::nullopt if absent. */
    [[nodiscard]] std::optional<std::array<double, 3>> TryGetBoxPosition(uint32_t entity_id) const noexcept;

    /** @brief Test helper: mutates the first placeholder box entity's position directly in ECS only. */
    [[nodiscard]] bool DebugMutateFirstBoxPositionForTest(const std::array<double, 3>& new_position) noexcept;

    /** @brief Computes a deterministic BLAKE3-derived 64-bit hash over all runtime components in canonical row order. */
    [[nodiscard]] uint64_t ComputeRuntimeHash() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace world::runtime

#endif // !DIAMOND_DOGS_WORLD_RUNTIME_WORLD_RUNTIME_ECS_HPP
