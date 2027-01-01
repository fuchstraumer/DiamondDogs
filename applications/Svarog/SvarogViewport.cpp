#include "SvarogViewport.hpp"
#include "ArcballCamera.hpp"
#include "InputFrame.hpp"
#include "SvarogCamera.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogGraph.hpp"
#include "SvarogMeshes.hpp"
#include "imgui.h"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/ui/LevelOutlinerPanel.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <span>
#include <utility>

namespace svarog
{
namespace
{
    constexpr double k_RestingHeight = 0.5;

    [[nodiscard]] math::Float3 Rotate(const math::Float3& value, const std::array<float, 4>& rotation) noexcept;
    [[nodiscard]] math::Float3 InverseRotate(const math::Float3& value,
                                             const std::array<float, 4>& rotation) noexcept;
} // namespace

SvarogViewport::SvarogViewport(const SceneGeometry& _geometry) :
    geometry{ &_geometry }
{
    scene.Instances.resize(static_cast<size_t>(k_ShapeCount) * k_MaxInstancesPerShape);
}

void SvarogViewport::SyncWorld(const vy::VerityHost& host,
                               const vy::AssetId& level_id,
                               const vy::TypeRegistry& registry,
                               const vy::ui::WorldEditSession& session)
{
    const vy::SnapshotHandle handle = host.ReadSnapshot();

    if (!handle.IsValid() || !level_id.IsValid())
    {
        return;
    }

    const vy::Revision currentRevision = handle->CommitRevision;

    if (currentRevision == lastSyncedRevision && level_id == lastSyncedLevel && overlayEpoch == lastOverlayEpoch)
    {
        return;
    }

    world::runtime::LoweredLevelResult lowered =
        world::runtime::LowerLevelFromSnapshot(*handle, level_id, &session.Overlay(), registry);

    if (lowered.Succeeded())
    {
        tables = std::move(lowered.Tables);
        sideTable = std::move(lowered.SideTable);
        lastSyncedRevision = currentRevision;
        lastSyncedLevel = level_id;
        lastOverlayEpoch = overlayEpoch;
    }
}

void SvarogViewport::UpdateCamera(const input::InputFrame& input_frame, float delta_seconds)
{
    // the panels are ImGui windows, so the view has the pointer when ImGui does not want it
    const bool viewportHovered = !ImGui::GetIO().WantCaptureMouse;
    camera.Update(input_frame, viewportSize, delta_seconds, viewportHovered);
}

void SvarogViewport::Interact(vy::ui::WorldEditSession& session,
                              vy::ui::LevelOutlinerPanel& outliner,
                              vy::AssetId& selected_item_id,
                              SvarogGizmo& gizmo)
{
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();
    const ImGuiIO& io = ImGui::GetIO();
    viewportSize = CameraViewport{ mainViewport->Size.x, mainViewport->Size.y };
    const math::Float2 cursor{ io.MousePos.x - mainViewport->Pos.x, io.MousePos.y - mainViewport->Pos.y };
    const bool viewportHovered = !io.WantCaptureMouse;
    bool gizmoEngaged = false;
    const world::runtime::LoweredPlaceholderBoxRow* selected = findRow(selected_item_id);

    if (selected != nullptr)
    {
        const GizmoView view
        {
            .Camera = camera.Rig(),
            .Viewport = viewportSize,
            .ScreenOrigin = math::Float2{ mainViewport->Pos.x, mainViewport->Pos.y },
        };
        const GizmoInput gizmoInput
        {
            .Cursor = cursor,
            .LeftDown = ImGui::IsMouseDown(ImGuiMouseButton_Left),
            .LeftPressed = ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt,
            .CancelPressed = ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsMouseClicked(ImGuiMouseButton_Right),
            .ViewportHovered = viewportHovered && !camera.IsDragging(),
        };
        const GizmoTransform item{ selected->FrameLocalPosition, selected->Rotation };
        const GizmoResult result =
            gizmo.UpdateAndDraw(ImGui::GetBackgroundDrawList(), view, gizmoInput, item);
        gizmoEngaged = result.Engaged;

        switch (result.Event)
        {
        case GizmoEvent::Preview:
            session.UpdateTransformPreview(selected_item_id, result.Transform.Position, result.Transform.Rotation);
            MarkOverlayDirty();
            break;
        case GizmoEvent::Commit:
            (void)session.CommitTransformDrag(selected_item_id,
                                              result.Transform.Position,
                                              result.Transform.Rotation);
            MarkOverlayDirty();
            break;
        case GizmoEvent::Cancel:
            session.CancelPreview(selected_item_id);
            MarkOverlayDirty();
            break;
        default:
            break;
        }
    }

    // Alt + left drag orbits, so it does not select
    if (viewportHovered && !gizmoEngaged && !io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        const std::optional<vy::AssetId> picked = pickItem(cursor);
        selected_item_id = picked.value_or(vy::AssetId{});
    }

    // a drop on the 3D view is a release of the payload over no window
    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    const bool overWindow = ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow |
                                                   ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    if (payload == nullptr || !payload->IsDataType(k_PrimitiveDragPayloadType) || overWindow ||
        !ImGui::IsMouseReleased(ImGuiMouseButton_Left))
    {
        return;
    }

    world::PrimitiveShape shape = world::PrimitiveShape::Box;
    std::memcpy(&shape, payload->Data, sizeof(shape));

    math::Double3 position = SpawnPosition();
    const std::optional<math::Float3> ground = camera.Rig().PickPlane(cursor, viewportSize);

    if (ground.has_value())
    {
        position = math::Double3{ ground->x, k_RestingHeight, ground->z };
    }

    const vy::ui::SpawnItemResult spawned = outliner.SpawnPrimitive(session, shape, position);

    if (spawned.Succeeded())
    {
        selected_item_id = spawned.ItemId;
        MarkOverlayDirty();
    }
}

void SvarogViewport::BuildScene(const vy::AssetId& selected_item_id)
{
    const ArcballCamera& rig = camera.Rig();
    const math::Float3 eye = rig.Position();
    const math::Float4x4 viewProjection = rig.ViewRotationProjection(viewportSize.Width / viewportSize.Height);

    for (int32_t row = 0; row < 4; ++row)
    {
        scene.Frame.ViewProjection[row] = viewProjection.Row(row);
    }

    scene.Frame.Eye = math::Float4{ eye.x, eye.y, eye.z, 1.0f };

    for (int32_t& count : scene.Counts)
    {
        count = 0;
    }

    const math::Double3 eyePosition{ eye.x, eye.y, eye.z };
    const world::runtime::LoweredPlaceholderBoxRow* selected = findRow(selected_item_id);

    for (const world::runtime::LoweredPlaceholderBoxRow& row : tables.PlaceholderBoxes)
    {
        const int32_t shape = ShapeIndex(row.Shape);

        if (!row.Visible || scene.Counts[shape] >= k_MaxInstancesPerShape)
        {
            continue;
        }

        const math::Float3 offset = world::runtime::CameraRelativePosition(row.FrameLocalPosition, eyePosition);
        const math::Float3 extent = row.HalfExtents * row.Scale;
        const size_t slot = static_cast<size_t>(shape) * k_MaxInstancesPerShape +
                            static_cast<size_t>(scene.Counts[shape]);
        ++scene.Counts[shape];

        scene.Instances[slot] = SceneInstance
        {
            .Rotation = math::Float4{ row.Rotation[0], row.Rotation[1], row.Rotation[2], row.Rotation[3] },
            .Offset = math::Float4{ offset.x, offset.y, offset.z, 0.0f },
            .Extent = math::Float4{ extent.x, extent.y, extent.z, 0.0f },
            .Color = math::Float4{ row.Color.x, row.Color.y, row.Color.z, &row == selected ? 1.0f : 0.0f },
        };
    }
}

void SvarogViewport::FocusOn(const vy::AssetId& item_id) noexcept
{
    const world::runtime::LoweredPlaceholderBoxRow* row = findRow(item_id);

    if (row != nullptr)
    {
        camera.Focus(row->FrameLocalPosition.ToFloat3());
    }
}

math::Double3 SvarogViewport::SpawnPosition() const noexcept
{
    const math::Float3& target = camera.Rig().Current.Target;
    return math::Double3{ target.x, k_RestingHeight, target.z };
}

SvarogCamera& SvarogViewport::Camera() noexcept
{
    return camera;
}

const SvarogCamera& SvarogViewport::Camera() const noexcept
{
    return camera;
}

bool SvarogViewport::IsPlacedItem(const vy::AssetId& asset_id) const noexcept
{
    return findRow(asset_id) != nullptr;
}

const SceneFrameData& SvarogViewport::Scene() const noexcept
{
    return scene;
}

int32_t SvarogViewport::LoweredBoxCount() const noexcept
{
    return static_cast<int32_t>(tables.PlaceholderBoxes.size());
}

void SvarogViewport::MarkOverlayDirty() noexcept
{
    ++overlayEpoch;
}

const world::runtime::LoweredPlaceholderBoxRow* SvarogViewport::findRow(
    const vy::AssetId& asset_id) const noexcept
{
    if (!asset_id.IsValid())
    {
        return nullptr;
    }

    for (const world::runtime::SideTableEntry& entry : sideTable.Entries)
    {
        if (entry.Table == world::runtime::LoweredTableKind::PlaceholderBox && entry.Asset == asset_id)
        {
            return &tables.PlaceholderBoxes[static_cast<size_t>(entry.RowIndex)];
        }
    }

    return nullptr;
}

std::optional<vy::AssetId> SvarogViewport::pickItem(const math::Float2& cursor) const noexcept
{
    const ArcballCamera::Ray ray = camera.Rig().CursorRay(cursor, viewportSize);
    const math::Double3 rayOrigin{ ray.Origin.x, ray.Origin.y, ray.Origin.z };
    std::optional<vy::AssetId> closestAsset;
    float closestDistance = 0.0f;

    for (int32_t rowIndex = 0; rowIndex < LoweredBoxCount(); ++rowIndex)
    {
        const world::runtime::LoweredPlaceholderBoxRow& row = tables.PlaceholderBoxes[static_cast<size_t>(rowIndex)];

        if (!row.Visible)
        {
            continue;
        }

        // the ray goes into the unit mesh's space, where its parameter is still the world distance
        const math::Float3 extent = row.HalfExtents * row.Scale;
        const math::Float3 fromItem = world::runtime::CameraRelativePosition(rayOrigin, row.FrameLocalPosition);
        const math::Float3 localOrigin = InverseRotate(fromItem, row.Rotation) / extent;
        const math::Float3 localDirection = InverseRotate(ray.Direction, row.Rotation) / extent;
        const VertexRange range = geometry->Shapes[ShapeIndex(row.Shape)];
        const std::span<const SceneVertex> vertices{ geometry->Vertices };
        const std::optional<float> distance =
            RayTriangles(localOrigin,
                         localDirection,
                         vertices.subspan(static_cast<size_t>(range.First), static_cast<size_t>(range.Count)));

        if (distance.has_value() && (!closestAsset.has_value() || *distance < closestDistance))
        {
            closestDistance = *distance;
            closestAsset = sideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, rowIndex);
        }
    }

    return closestAsset;
}

namespace
{
    math::Float3 Rotate(const math::Float3& value, const std::array<float, 4>& rotation) noexcept
    {
        const math::Quaternion quaternion{ rotation[0], rotation[1], rotation[2], rotation[3] };
        return math::FromVector(quaternion.RotateVector(math::ToVector(value)));
    }

    math::Float3 InverseRotate(const math::Float3& value, const std::array<float, 4>& rotation) noexcept
    {
        return Rotate(value, std::array<float, 4>{ -rotation[0], -rotation[1], -rotation[2], rotation[3] });
    }
} // namespace
} // namespace svarog
