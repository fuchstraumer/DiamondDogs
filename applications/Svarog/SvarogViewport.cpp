#include "SvarogViewport.hpp"
#include "ArcballCamera.hpp"
#include "InputFrame.hpp"
#include "SvarogCamera.hpp"
#include "SvarogGizmo.hpp"
#include "SvarogGraph.hpp"
#include "SvarogMeshes.hpp"
#include "TransferFunctions.hpp"
#include "imgui.h"
#include "math/Math.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/ui/LevelOutlinerPanel.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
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

    // an ImGui color (sRGB, red in the low byte) as the linear value that the backdrop draws
    [[nodiscard]] math::Float4 LinearFromSrgb(uint32_t color) noexcept;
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
    const uint64_t currentOverlayGeneration = session.Overlay().Generation();

    if (hasSyncedWorld &&
        currentRevision == lastSyncedRevision &&
        level_id == lastSyncedLevel &&
        currentOverlayGeneration == lastOverlayGeneration)
    {
        return;
    }

    world::runtime::LoweredLevelResult lowered =
        world::runtime::LowerLevelFromSnapshot(*handle, level_id, &session.Overlay(), registry);

    if (lowered.Succeeded())
    {
        tables = std::move(lowered.Tables);
        boxRowByAsset.clear();
        boxRowByAsset.reserve(tables.PlaceholderBoxes.size());
        boxAssetByRow.assign(tables.PlaceholderBoxes.size(), vy::AssetId{});

        for (const world::runtime::SideTableEntry& entry : lowered.SideTable.Entries)
        {
            if (entry.Table != world::runtime::LoweredTableKind::PlaceholderBox ||
                entry.RowIndex < 0 ||
                static_cast<size_t>(entry.RowIndex) >= boxAssetByRow.size() ||
                !entry.Asset.IsValid())
            {
                continue;
            }

            boxRowByAsset.emplace(entry.Asset, entry.RowIndex);
            boxAssetByRow[static_cast<size_t>(entry.RowIndex)] = entry.Asset;
        }

        lastSyncedRevision = currentRevision;
        lastSyncedLevel = level_id;
        lastOverlayGeneration = currentOverlayGeneration;
        hasSyncedWorld = true;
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
    const bool hasRect = !viewRect.IsEmpty();
    const math::Float2 viewOrigin = hasRect ? math::Float2{ viewRect.MinX, viewRect.MinY }
                                            : math::Float2{ mainViewport->Pos.x, mainViewport->Pos.y };
    viewportSize = hasRect ? CameraViewport{ viewRect.Width(), viewRect.Height() }
                           : CameraViewport{ mainViewport->Size.x, mainViewport->Size.y };
    const math::Float2 cursor{ io.MousePos.x - viewOrigin.x, io.MousePos.y - viewOrigin.y };
    const bool viewportHovered = !io.WantCaptureMouse;
    bool gizmoEngaged = false;
    const world::runtime::LoweredPlaceholderBoxRow* selected = findRow(selected_item_id);

    if (selected != nullptr)
    {
        const GizmoView view
        {
            .Camera = camera.Rig(),
            .Viewport = viewportSize,
            .ScreenOrigin = viewOrigin,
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
            break;
        case GizmoEvent::Commit:
            (void)session.CommitTransformDrag(selected_item_id,
                                              result.Transform.Position,
                                              result.Transform.Rotation);
            break;
        case GizmoEvent::Cancel:
            session.CancelPreview(selected_item_id);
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
    }
}

void SvarogViewport::BuildScene(const vy::AssetId& selected_item_id, uint32_t backdrop_color)
{
    const ArcballCamera& rig = camera.Rig();
    const math::Float3 eye = rig.Position();
    const math::Float4x4 viewProjection = rig.ViewRotationProjection(viewportSize.Width / viewportSize.Height);

    for (int32_t row = 0; row < 4; ++row)
    {
        scene.Frame.ViewProjection[row] = viewProjection.Row(row);
    }

    // The scene image covers the window. Scale and shift clip space so that the camera's frame lands on the view
    // rect; NDC has y up and the screen has y down.
    const ImGuiViewport* mainViewport = ImGui::GetMainViewport();

    if (!viewRect.IsEmpty() && mainViewport->Size.x > 0.0f && mainViewport->Size.y > 0.0f)
    {
        const float scaleX = viewRect.Width() / mainViewport->Size.x;
        const float scaleY = viewRect.Height() / mainViewport->Size.y;
        const float centerX = (0.5f * (viewRect.MinX + viewRect.MaxX)) - mainViewport->Pos.x;
        const float centerY = (0.5f * (viewRect.MinY + viewRect.MaxY)) - mainViewport->Pos.y;
        const float offsetX = (2.0f * centerX / mainViewport->Size.x) - 1.0f;
        const float offsetY = 1.0f - (2.0f * centerY / mainViewport->Size.y);
        const math::Vector x = math::ToVector(scene.Frame.ViewProjection[0]);
        const math::Vector y = math::ToVector(scene.Frame.ViewProjection[1]);
        const math::Vector w = math::ToVector(scene.Frame.ViewProjection[3]);
        scene.Frame.ViewProjection[0] = math::FromVector(
            (x * math::Vector::Replicate(scaleX)) + (w * math::Vector::Replicate(offsetX)));
        scene.Frame.ViewProjection[1] = math::FromVector(
            (y * math::Vector::Replicate(scaleY)) + (w * math::Vector::Replicate(offsetY)));
    }

    scene.Frame.Eye = math::Float4{ eye.x, eye.y, eye.z, 1.0f };
    scene.Frame.Backdrop = LinearFromSrgb(backdrop_color);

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

world::PrimitiveShape SvarogViewport::ShapeOf(const vy::AssetId& item_id) const noexcept
{
    const world::runtime::LoweredPlaceholderBoxRow* row = findRow(item_id);
    return row != nullptr ? row->Shape : world::PrimitiveShape::Box;
}

void SvarogViewport::SetViewRect(const dd::ui::Rect& rect) noexcept
{
    viewRect = rect;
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

const world::runtime::LoweredPlaceholderBoxRow* SvarogViewport::findRow(
    const vy::AssetId& asset_id) const noexcept
{
    if (!asset_id.IsValid())
    {
        return nullptr;
    }

    const auto found = boxRowByAsset.find(asset_id);

    if (found == boxRowByAsset.end())
    {
        return nullptr;
    }

    return &tables.PlaceholderBoxes[static_cast<size_t>(found->second)];
}

std::optional<vy::AssetId> SvarogViewport::pickItem(const math::Float2& cursor) const noexcept
{
    const ArcballCamera::Ray ray = camera.Rig().CursorRay(cursor, viewportSize);
    const math::Double3 rayOrigin{ ray.Origin.x, ray.Origin.y, ray.Origin.z };
    const math::Vector rayDirection = math::ToVector(ray.Direction);
    const math::Vector ones = math::Vector::Replicate(1.0f);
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
        const math::Quaternion invRotation =
            math::Quaternion{ row.Rotation[0], row.Rotation[1], row.Rotation[2], row.Rotation[3] }.Conjugate();
        const math::Vector invExtent = ones / (math::ToVector(row.HalfExtents) * math::ToVector(row.Scale));
        const math::Vector fromItem =
            math::ToVector(world::runtime::CameraRelativePosition(rayOrigin, row.FrameLocalPosition));
        const math::Float3 localOrigin = math::FromVector(invRotation.RotateVector(fromItem) * invExtent);
        const math::Float3 localDirection = math::FromVector(invRotation.RotateVector(rayDirection) * invExtent);
        const VertexRange range = geometry->Shapes[ShapeIndex(row.Shape)];
        const std::span<const SceneVertex> vertices{ geometry->Vertices };
        const std::optional<float> distance =
            RayTriangles(localOrigin,
                         localDirection,
                         vertices.subspan(static_cast<size_t>(range.First), static_cast<size_t>(range.Count)));

        if (distance.has_value() && (!closestAsset.has_value() || *distance < closestDistance))
        {
            closestDistance = *distance;
            closestAsset = boxAssetByRow[static_cast<size_t>(rowIndex)];
        }
    }

    return closestAsset;
}

namespace
{
    math::Float4 LinearFromSrgb(uint32_t color) noexcept
    {
        const auto channel = [color](uint32_t shift)
        {
            const double encoded = static_cast<double>((color >> shift) & 0xFFu) / 255.0;
            return static_cast<float>(color::SrgbDecode(encoded));
        };
        return math::Float4{ channel(0u), channel(8u), channel(16u), 1.0f };
    }
} // namespace
} // namespace svarog
