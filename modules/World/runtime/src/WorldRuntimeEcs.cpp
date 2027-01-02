#include "world/runtime/WorldRuntimeEcs.hpp"
#include "containers/DenseHashMap.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "verity/VerityIds.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
#include <array>
#include <blake3.h>
#include <cstdint>
#include <cstring>
#include <entt/entt.hpp>
#include <memory>
#include <optional>
#include <vector>

namespace world::runtime
{
namespace
{
struct RuntimeTransformComponent
{
    math::Double3 FrameLocalPosition{ 0.0, 0.0, 0.0 };
    std::array<float, 4> Rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    bool Visible{ true };
};

struct RuntimeBoxComponent
{
    world::PrimitiveShape Shape{ world::PrimitiveShape::Box };
    math::Float3 HalfExtents{ 0.5f, 0.5f, 0.5f };
    math::Float3 Color{ 0.72f, 0.72f, 0.72f };
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };
};

struct RuntimeStaticMeshComponent
{
    vy::AssetId MeshAsset{};
    int32_t MaterialOverrideOffset{ 0 };
    int32_t MaterialOverrideCount{ 0 };
    math::Float3 Scale{ 1.0f, 1.0f, 1.0f };
};

template<typename T>
void HashValue(blake3_hasher& hasher, const T& value) noexcept
{
    blake3_hasher_update(&hasher, &value, sizeof(T));
}

void HashDouble3(blake3_hasher& hasher, const math::Double3& value) noexcept
{
    HashValue(hasher, value.x == 0.0 ? 0.0 : value.x);
    HashValue(hasher, value.y == 0.0 ? 0.0 : value.y);
    HashValue(hasher, value.z == 0.0 ? 0.0 : value.z);
}

void HashFloat3(blake3_hasher& hasher, const math::Float3& value) noexcept
{
    HashValue(hasher, value.x == 0.0f ? 0.0f : value.x);
    HashValue(hasher, value.y == 0.0f ? 0.0f : value.y);
    HashValue(hasher, value.z == 0.0f ? 0.0f : value.z);
}

void HashFloat4(blake3_hasher& hasher, const std::array<float, 4>& value) noexcept
{
    for (const float component : value)
    {
        HashValue(hasher, component == 0.0f ? 0.0f : component);
    }
}

void HashAssetId(blake3_hasher& hasher, const vy::AssetId& id) noexcept
{
    HashValue(hasher, id.High);
    HashValue(hasher, id.Low);
}
} // namespace

struct WorldRuntimeEcs::Impl
{
    entt::registry Registry;
    math::Double3 FrameOriginFromRoot{ 0.0, 0.0, 0.0 };
    std::array<float, 4> FrameRotation{ 0.0f, 0.0f, 0.0f, 1.0f };
    std::vector<entt::entity> BoxEntities;
    std::vector<entt::entity> MeshEntities;
    std::vector<vy::AssetId> MaterialOverridePool;
    foundation::DenseHashMap<uint32_t, vy::AssetId> EntityToAsset;
    foundation::DenseHashMap<vy::AssetId, uint32_t, vy::AssetIdHasher> AssetToEntity;
};

WorldRuntimeEcs::WorldRuntimeEcs() :
    impl{ std::make_unique<Impl>() }
{
}

WorldRuntimeEcs::~WorldRuntimeEcs() = default;

WorldRuntimeEcs::WorldRuntimeEcs(WorldRuntimeEcs&&) noexcept = default;
WorldRuntimeEcs& WorldRuntimeEcs::operator=(WorldRuntimeEcs&&) noexcept = default;

void WorldRuntimeEcs::RebuildFromTables(const LoweredWorldTables& tables,
                                        const WorldLoweringSideTable& side_table)
{
    impl->Registry.clear();
    impl->BoxEntities.clear();
    impl->MeshEntities.clear();
    impl->EntityToAsset.clear();
    impl->AssetToEntity.clear();

    impl->FrameOriginFromRoot = tables.FrameOriginFromRoot;
    impl->FrameRotation = tables.FrameRotation;
    impl->MaterialOverridePool = tables.MaterialOverridePool;

    impl->BoxEntities.reserve(tables.PlaceholderBoxes.size());

    for (const LoweredPlaceholderBoxRow& row : tables.PlaceholderBoxes)
    {
        const entt::entity entity = impl->Registry.create();
        impl->Registry.emplace<RuntimeTransformComponent>(entity, RuntimeTransformComponent
        {
            .FrameLocalPosition = row.FrameLocalPosition,
            .Rotation = row.Rotation,
            .Visible = row.Visible,
        });
        impl->Registry.emplace<RuntimeBoxComponent>(entity, RuntimeBoxComponent
        {
            .Shape = row.Shape,
            .HalfExtents = row.HalfExtents,
            .Color = row.Color,
            .Scale = row.Scale,
        });
        impl->BoxEntities.push_back(entity);
    }

    impl->MeshEntities.reserve(tables.StaticMeshes.size());

    for (const LoweredStaticMeshRow& row : tables.StaticMeshes)
    {
        const entt::entity entity = impl->Registry.create();
        impl->Registry.emplace<RuntimeTransformComponent>(entity, RuntimeTransformComponent
        {
            .FrameLocalPosition = row.FrameLocalPosition,
            .Rotation = row.Rotation,
            .Visible = row.Visible,
        });
        impl->Registry.emplace<RuntimeStaticMeshComponent>(entity, RuntimeStaticMeshComponent
        {
            .MeshAsset = row.MeshAsset,
            .MaterialOverrideOffset = row.MaterialOverrideOffset,
            .MaterialOverrideCount = row.MaterialOverrideCount,
            .Scale = row.Scale,
        });
        impl->MeshEntities.push_back(entity);
    }

    impl->EntityToAsset.reserve(side_table.Entries.size());
    impl->AssetToEntity.reserve(side_table.Entries.size());

    for (const SideTableEntry& entry : side_table.Entries)
    {
        if (!entry.Asset.IsValid() || entry.RowIndex < 0)
        {
            continue;
        }

        const size_t rowIndex = static_cast<size_t>(entry.RowIndex);
        entt::entity entity = entt::null;

        if (entry.Table == LoweredTableKind::PlaceholderBox && rowIndex < impl->BoxEntities.size())
        {
            entity = impl->BoxEntities[rowIndex];
        }
        else if (entry.Table == LoweredTableKind::StaticMesh && rowIndex < impl->MeshEntities.size())
        {
            entity = impl->MeshEntities[rowIndex];
        }

        if (entity != entt::null)
        {
            const uint32_t rawEntity = static_cast<uint32_t>(entt::to_integral(entity));
            impl->EntityToAsset.emplace(rawEntity, entry.Asset);
            impl->AssetToEntity.emplace(entry.Asset, rawEntity);
        }
    }
}

vy::AssetId WorldRuntimeEcs::FindAssetForEntity(uint32_t entity_id) const noexcept
{
    const auto found = impl->EntityToAsset.find(entity_id);
    if (found == impl->EntityToAsset.end())
    {
        return vy::AssetId{};
    }

    return found->second;
}

std::optional<uint32_t> WorldRuntimeEcs::FindEntityForAsset(const vy::AssetId& asset_id) const noexcept
{
    const auto found = impl->AssetToEntity.find(asset_id);
    if (found == impl->AssetToEntity.end())
    {
        return std::nullopt;
    }

    return found->second;
}

int32_t WorldRuntimeEcs::EntityCount() const noexcept
{
    return static_cast<int32_t>(impl->BoxEntities.size() + impl->MeshEntities.size());
}

int32_t WorldRuntimeEcs::BoxComponentCount() const noexcept
{
    return static_cast<int32_t>(impl->BoxEntities.size());
}

int32_t WorldRuntimeEcs::MeshComponentCount() const noexcept
{
    return static_cast<int32_t>(impl->MeshEntities.size());
}

std::optional<math::Double3> WorldRuntimeEcs::TryGetBoxPosition(uint32_t entity_id) const noexcept
{
    const entt::entity entity{ entity_id };
    if (!impl->Registry.valid(entity))
    {
        return std::nullopt;
    }

    const RuntimeTransformComponent* transform = impl->Registry.try_get<RuntimeTransformComponent>(entity);
    if (transform == nullptr || !impl->Registry.all_of<RuntimeBoxComponent>(entity))
    {
        return std::nullopt;
    }

    return transform->FrameLocalPosition;
}

bool WorldRuntimeEcs::DebugMutateFirstBoxPositionForTest(const math::Double3& new_position) noexcept
{
    if (impl->BoxEntities.empty())
    {
        return false;
    }

    RuntimeTransformComponent* transform =
        impl->Registry.try_get<RuntimeTransformComponent>(impl->BoxEntities.front());
    if (transform == nullptr)
    {
        return false;
    }

    transform->FrameLocalPosition = new_position;
    return true;
}

uint64_t WorldRuntimeEcs::ComputeRuntimeHash() const
{
    blake3_hasher hasher;
    blake3_hasher_init(&hasher);

    HashDouble3(hasher, impl->FrameOriginFromRoot);
    HashFloat4(hasher, impl->FrameRotation);

    const uint64_t boxCount = static_cast<uint64_t>(impl->BoxEntities.size());
    HashValue(hasher, boxCount);
    for (const entt::entity entity : impl->BoxEntities)
    {
        const RuntimeTransformComponent& transform = impl->Registry.get<RuntimeTransformComponent>(entity);
        const RuntimeBoxComponent& box = impl->Registry.get<RuntimeBoxComponent>(entity);
        HashDouble3(hasher, transform.FrameLocalPosition);
        HashFloat4(hasher, transform.Rotation);
        const uint8_t visibleByte = transform.Visible ? 1u : 0u;
        HashValue(hasher, visibleByte);
        const uint8_t shapeByte = static_cast<uint8_t>(box.Shape);
        HashValue(hasher, shapeByte);
        HashFloat3(hasher, box.HalfExtents);
        HashFloat3(hasher, box.Color);
        HashFloat3(hasher, box.Scale);
    }

    const uint64_t meshCount = static_cast<uint64_t>(impl->MeshEntities.size());
    HashValue(hasher, meshCount);
    for (const entt::entity entity : impl->MeshEntities)
    {
        const RuntimeTransformComponent& transform = impl->Registry.get<RuntimeTransformComponent>(entity);
        const RuntimeStaticMeshComponent& mesh = impl->Registry.get<RuntimeStaticMeshComponent>(entity);
        HashDouble3(hasher, transform.FrameLocalPosition);
        HashFloat4(hasher, transform.Rotation);
        const uint8_t visibleByte = transform.Visible ? 1u : 0u;
        HashValue(hasher, visibleByte);
        HashAssetId(hasher, mesh.MeshAsset);
        const size_t overrideOffset =
            (mesh.MaterialOverrideOffset >= 0) ? static_cast<size_t>(mesh.MaterialOverrideOffset) : 0u;
        const size_t overrideCount =
            (mesh.MaterialOverrideCount > 0 &&
             overrideOffset <= impl->MaterialOverridePool.size() &&
             static_cast<size_t>(mesh.MaterialOverrideCount) <=
                 (impl->MaterialOverridePool.size() - overrideOffset))
                ? static_cast<size_t>(mesh.MaterialOverrideCount)
                : 0u;
        const uint64_t overrideCountU64 = static_cast<uint64_t>(overrideCount);
        HashValue(hasher, overrideCountU64);

        for (size_t i = 0u; i < overrideCount; ++i)
        {
            HashAssetId(hasher, impl->MaterialOverridePool[overrideOffset + i]);
        }

        HashFloat3(hasher, mesh.Scale);
    }

    std::array<uint8_t, BLAKE3_OUT_LEN> digest{};
    blake3_hasher_finalize(&hasher, digest.data(), digest.size());

    uint64_t result = 0u;
    std::memcpy(&result, digest.data(), sizeof(result));
    return result;
}
} // namespace world::runtime
