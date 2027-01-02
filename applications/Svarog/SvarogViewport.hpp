#pragma once
#ifndef DIAMOND_DOGS_SVAROG_SVAROG_VIEWPORT_HPP
#define DIAMOND_DOGS_SVAROG_SVAROG_VIEWPORT_HPP
#include "SvarogCamera.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogGraph.hpp"
#include "SvarogMeshes.hpp"
#include "UiLayout.hpp"
#include "containers/DenseHashMap.hpp"
#include "math/MathDouble.hpp"
#include "verity/VerityIds.hpp"
#include "world/runtime/WorldLowering.hpp"
#include <cstdint>
#include <optional>
#include <vector>

namespace input
{
class InputFrame;
}

namespace vy
{
class TypeRegistry;
class VerityHost;
}

namespace vy::ui
{
class LevelOutlinerPanel;
class WorldEditSession;
}

namespace svarog
{
inline constexpr const char* k_PrimitiveDragPayloadType{ "SVAROG_PRIMITIVE_SHAPE" };

/** @brief The 3D view of the level: camera, picking, gizmo, drag and drop, and the data that the graph draws. */
class SvarogViewport
{
public:
    /** @brief geometry must outlive the viewport. */
    explicit SvarogViewport(const SceneGeometry& _geometry);

    /** @brief Lowers the level again when the snapshot revision or the preview overlay changes. */
    void SyncWorld(const vy::VerityHost& host,
                   const vy::AssetId& level_id,
                   const vy::TypeRegistry& registry,
                   const vy::ui::WorldEditSession& session);
    void UpdateCamera(const input::InputFrame& input_frame, float delta_seconds);
    /** @brief Draws the gizmo, and handles picking and drops. Call it inside the ImGui frame. */
    void Interact(vy::ui::WorldEditSession& session,
                  vy::ui::LevelOutlinerPanel& outliner,
                  vy::AssetId& selected_item_id,
                  SvarogGizmo& gizmo);
    /** @brief The shape of a placed item, or Box for an id that is none. */
    [[nodiscard]] world::PrimitiveShape ShapeOf(const vy::AssetId& item_id) const noexcept;
    /** @brief Sets where the view is seen, in screen pixels: the part of the window that no panel covers. The camera,
     *  the picking and the scene are centred there. With none set, the view is the window. */
    void SetViewRect(const dd::ui::Rect& rect) noexcept;
    /** @brief Fills the instances and the camera for this frame. */
    void BuildScene(const vy::AssetId& selected_item_id, uint32_t backdrop_color);

    void FocusOn(const vy::AssetId& item_id) noexcept;
    /** @brief Where a new item goes: on the ground under the camera's target. */
    [[nodiscard]] math::Double3 SpawnPosition() const noexcept;

    [[nodiscard]] SvarogCamera& Camera() noexcept;
    [[nodiscard]] const SvarogCamera& Camera() const noexcept;
    [[nodiscard]] bool IsPlacedItem(const vy::AssetId& asset_id) const noexcept;
    [[nodiscard]] const SceneFrameData& Scene() const noexcept;
    [[nodiscard]] int32_t LoweredBoxCount() const noexcept;

private:
    [[nodiscard]] const world::runtime::LoweredPlaceholderBoxRow* findRow(
        const vy::AssetId& asset_id) const noexcept;
    [[nodiscard]] std::optional<vy::AssetId> pickItem(const math::Float2& cursor) const noexcept;

    SvarogCamera camera;
    const SceneGeometry* geometry{ nullptr };
    SceneFrameData scene;
    CameraViewport viewportSize{};
    dd::ui::Rect viewRect{};
    world::runtime::LoweredWorldTables tables{};
    foundation::DenseHashMap<vy::AssetId, int32_t, vy::AssetIdHasher> boxRowByAsset;
    std::vector<vy::AssetId> boxAssetByRow;
    vy::Revision lastSyncedRevision{};
    vy::AssetId lastSyncedLevel{};
    uint64_t lastOverlayGeneration{ 0u };
    bool hasSyncedWorld{ false };
};
} // namespace svarog

#endif // !DIAMOND_DOGS_SVAROG_SVAROG_VIEWPORT_HPP
