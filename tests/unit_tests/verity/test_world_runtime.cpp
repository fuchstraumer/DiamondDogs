#include "assets/AssetTypes.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Proposal.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
#include "world/runtime/WorldRuntimeEcs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
using Json = nlohmann::json;

struct ScopedTempProject
{
    std::filesystem::path Root;

    explicit ScopedTempProject(std::string_view label)
    {
        Root = std::filesystem::temp_directory_path() /
               ("dd_world_runtime_" + std::string{ label } + "_" + vy::GenerateAssetId().ToUuidString());
        std::filesystem::create_directories(Root / "assets");
        std::filesystem::create_directories(Root / "blobs");
        std::filesystem::create_directories(Root / ".vy");
    }

    ~ScopedTempProject()
    {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

template<typename T>
std::string EncodeData(const T& value)
{
    const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
    EXPECT_TRUE(encoded.Succeeded());
    return encoded.DataJson;
}

class WorldRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(registry).Succeeded());
        registry.Freeze();
    }

    vy::TypeRegistry registry;
    vy::ProposerId editor{ .Kind = vy::ProposerKind::User, .Name = "editor" };
};

TEST_F(WorldRuntimeTest, PreviewOverlayMatchesCommittedLoweringIdentically)
{
    ScopedTempProject temp{ "parity" };
    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::AssetId frameId = vy::GenerateAssetId();
    const vy::AssetId levelId = vy::GenerateAssetId();
    const vy::AssetId boxId = vy::GenerateAssetId();
    const vy::AssetId meshId = vy::GenerateAssetId();
    const vy::AssetId meshAssetId = vy::GenerateAssetId();
    const vy::AssetId matOverrideId = vy::GenerateAssetId();

    world::Frame frame{};
    frame.OriginFromRoot = { 100.0, 20.0, -50.0 };
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = frameId, .PathHint = {}, .Object = {} };

    const std::array<std::byte, 4> meshBytes
    {
        std::byte{ 0x4Du },
        std::byte{ 0x45u },
        std::byte{ 0x53u },
        std::byte{ 0x48u },
    };
    const vy::BlobWriteResult meshBlob = host.Blobs().Write(std::span<const std::byte>{ meshBytes });
    ASSERT_TRUE(meshBlob.Succeeded());

    asset::Material overrideMat{};
    asset::StaticMesh staticMeshAsset{};
    staticMeshAsset.SourceBlob = meshBlob.Ref;

    world::PlacedItem box{};
    box.Position = { 1.0, 2.0, 3.0 };
    box.Payload = world::PlaceholderBoxPayload{
        .HalfExtents = { 0.5f, 1.0f, 1.5f },
        .Color = { 0.2f, 0.4f, 0.8f },
        .Scale = { 1.0f, 1.0f, 1.0f },
    };

    world::PlacedItem mesh{};
    mesh.Position = { 4.0, 5.0, 6.0 };
    mesh.Payload = world::StaticMeshPayload{
        .Mesh = vy::Ref<asset::StaticMesh>{ .Id = meshAssetId, .PathHint = "meshes/rock", .Object = {} },
        .MaterialOverrides = { vy::Ref<asset::Material>{ .Id = matOverrideId, .PathHint = "materials/moss", .Object = {} } },
        .Scale = { 2.0f, 2.0f, 2.0f },
    };

    vy::Proposal seed{};
    seed.Proposer = editor;
    seed.Description = "Seed world";
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = frameId,
        .Type = std::string{ vy::k_WorldFrameTypeName },
        .LogicalPath = "levels/frame",
        .Name = "Frame",
        .InitialDataJson = EncodeData(frame),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = levelId,
        .Type = std::string{ vy::k_WorldLevelTypeName },
        .LogicalPath = "levels/main",
        .Name = "Main",
        .InitialDataJson = EncodeData(level),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = boxId,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/box",
        .Name = "Box",
        .InitialDataJson = EncodeData(box),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0001",
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = matOverrideId,
        .Type = std::string{ vy::k_AssetMaterialTypeName },
        .LogicalPath = "materials/moss",
        .Name = "Moss",
        .InitialDataJson = EncodeData(overrideMat),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = meshAssetId,
        .Type = std::string{ vy::k_AssetStaticMeshTypeName },
        .LogicalPath = "meshes/rock",
        .Name = "Rock",
        .InitialDataJson = EncodeData(staticMeshAsset),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = meshId,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/mesh",
        .Name = "Mesh",
        .InitialDataJson = EncodeData(mesh),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0002",
        .Links = {},
    });
    ASSERT_TRUE(host.GetCommitter().Submit(std::move(seed)).Succeeded());

    const math::Double3 targetPos{ 12.5, -3.25, 42.0 };
    const std::array<float, 4> targetRot = world::CanonicalizeQuaternion({ 0.0f, 0.70710678f, 0.0f, 0.70710678f });

    Json patch = Json::object();
    patch["Position"] = Json{ { "x", targetPos.x }, { "y", targetPos.y }, { "z", targetPos.z } };
    patch["Rotation"] = Json::array({ targetRot[0], targetRot[1], targetRot[2], targetRot[3] });

    vy::PreviewOverlay overlay;
    overlay.SetDataJson(boxId, patch.dump());

    world::runtime::LoweredLevelResult previewLowered{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        previewLowered = world::runtime::LowerLevelFromSnapshot(*snap, levelId, &overlay, registry);
    }
    ASSERT_TRUE(previewLowered.Succeeded());
    ASSERT_EQ(previewLowered.Tables.PlaceholderBoxes.size(), 1u);
    ASSERT_EQ(previewLowered.Tables.StaticMeshes.size(), 1u);
    EXPECT_EQ(previewLowered.Tables.StaticMeshes[0].MeshAsset, meshAssetId);
    const std::span<const vy::AssetId> overrides =
        previewLowered.Tables.MaterialOverridesFor(previewLowered.Tables.StaticMeshes[0]);
    ASSERT_EQ(overrides.size(), 1u);
    EXPECT_EQ(overrides[0], matOverrideId);

    vy::Proposal commit{};
    commit.Proposer = editor;
    commit.Description = "Move box";
    commit.Ops.push_back(vy::OpSetField{
        .Asset = boxId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Position",
        .ValueJson = patch["Position"].dump(),
    });
    commit.Ops.push_back(vy::OpSetField{
        .Asset = boxId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Rotation",
        .ValueJson = patch["Rotation"].dump(),
    });
    ASSERT_TRUE(host.GetCommitter().Submit(std::move(commit)).Succeeded());

    world::runtime::LoweredLevelResult cookedLowered{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        cookedLowered = world::runtime::LowerLevelFromSnapshot(*snap, levelId, nullptr, registry);
    }
    ASSERT_TRUE(cookedLowered.Succeeded());

    EXPECT_EQ(previewLowered.Tables, cookedLowered.Tables);
    EXPECT_EQ(cookedLowered.Tables.FrameOriginFromRoot, frame.OriginFromRoot);

    host.Close();
}

TEST_F(WorldRuntimeTest, DisposableEcsRebuildMatchesHashAndDetectsMutation)
{
    world::runtime::LoweredWorldTables tables{};
    tables.FrameOriginFromRoot = { 10.0, 20.0, 30.0 };
    tables.PlaceholderBoxes.push_back(world::runtime::LoweredPlaceholderBoxRow{
        .FrameLocalPosition = { 1.0, 2.0, 3.0 },
        .Rotation = { 0.0f, 0.0f, 0.0f, 1.0f },
        .HalfExtents = { 0.5f, 0.5f, 0.5f },
        .Color = { 1.0f, 0.5f, 0.25f },
        .Scale = { 1.0f, 1.0f, 1.0f },
        .Visible = true,
    });
    const vy::AssetId crateMeshId = vy::GenerateAssetId();
    const vy::AssetId crateMatOverrideId = vy::GenerateAssetId();
    tables.MaterialOverridePool.push_back(crateMatOverrideId);
    tables.StaticMeshes.push_back(world::runtime::LoweredStaticMeshRow{
        .FrameLocalPosition = { -2.0, 4.0, 6.0 },
        .Rotation = { 0.0f, 0.0f, 0.0f, 1.0f },
        .MeshAsset = crateMeshId,
        .MaterialOverrideOffset = 0,
        .MaterialOverrideCount = 1,
        .Scale = { 1.5f, 1.5f, 1.5f },
        .Visible = true,
    });

    const vy::AssetId boxId = vy::GenerateAssetId();
    const vy::AssetId meshId = vy::GenerateAssetId();
    world::runtime::WorldLoweringSideTable sideTable{};
    sideTable.Entries.push_back({ world::runtime::LoweredTableKind::PlaceholderBox, 0, boxId });
    sideTable.Entries.push_back({ world::runtime::LoweredTableKind::StaticMesh, 0, meshId });

    world::runtime::WorldRuntimeEcs ecsA;
    ecsA.RebuildFromTables(tables, sideTable);
    EXPECT_EQ(ecsA.EntityCount(), 2);
    EXPECT_EQ(ecsA.BoxComponentCount(), 1);
    EXPECT_EQ(ecsA.MeshComponentCount(), 1);
    const uint64_t hashA = ecsA.ComputeRuntimeHash();

    // Completely new ECS instance rebuilt purely from the flat tables.
    world::runtime::WorldRuntimeEcs ecsB;
    ecsB.RebuildFromTables(tables, sideTable);
    EXPECT_EQ(ecsB.ComputeRuntimeHash(), hashA);

    // Plant an ECS-only fault without touching the tables or snapshot.
    ASSERT_TRUE(ecsB.DebugMutateFirstBoxPositionForTest({ 999.0, 2.0, 3.0 }));
    EXPECT_NE(ecsB.ComputeRuntimeHash(), hashA);

    // Rebuild clears the fault and restores the exact original hash.
    ecsB.RebuildFromTables(tables, sideTable);
    EXPECT_EQ(ecsB.ComputeRuntimeHash(), hashA);
}

TEST_F(WorldRuntimeTest, SideTableMapsIdenticalClonesToDistinctAssetsAndEntities)
{
    ScopedTempProject temp{ "clones" };
    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = false;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::AssetId frameId = vy::GenerateAssetId();
    const vy::AssetId levelId = vy::GenerateAssetId();
    const vy::AssetId cloneA = vy::GenerateAssetId();
    const vy::AssetId cloneB = vy::GenerateAssetId();

    world::Frame frame{};
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = frameId, .PathHint = {}, .Object = {} };

    world::PlacedItem identical{};
    identical.Position = { 3.0, 4.0, 5.0 };
    identical.Payload = world::PlaceholderBoxPayload{};

    const std::string itemData = EncodeData(identical);

    vy::Proposal seed{};
    seed.Proposer = editor;
    seed.Description = "Seed clones";
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = frameId,
        .Type = std::string{ vy::k_WorldFrameTypeName },
        .LogicalPath = "levels/frame",
        .Name = "Frame",
        .InitialDataJson = EncodeData(frame),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = levelId,
        .Type = std::string{ vy::k_WorldLevelTypeName },
        .LogicalPath = "levels/main",
        .Name = "Main",
        .InitialDataJson = EncodeData(level),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = cloneA,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/clone-a",
        .Name = "Clone A",
        .InitialDataJson = itemData,
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0001",
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = cloneB,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/clone-b",
        .Name = "Clone B",
        .InitialDataJson = itemData,
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0002",
        .Links = {},
    });
    ASSERT_TRUE(host.GetCommitter().Submit(std::move(seed)).Succeeded());

    world::runtime::LoweredLevelResult lowered{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        lowered = world::runtime::LowerLevelFromSnapshot(*snap, levelId, nullptr, registry);
    }
    ASSERT_TRUE(lowered.Succeeded());
    ASSERT_EQ(lowered.Tables.PlaceholderBoxes.size(), 2u);
    EXPECT_EQ(lowered.Tables.PlaceholderBoxes[0], lowered.Tables.PlaceholderBoxes[1]);

    EXPECT_EQ(lowered.SideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, 0), cloneA);
    EXPECT_EQ(lowered.SideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, 1), cloneB);

    world::runtime::WorldRuntimeEcs ecs;
    ecs.RebuildFromTables(lowered.Tables, lowered.SideTable);
    const std::optional<uint32_t> entityA = ecs.FindEntityForAsset(cloneA);
    const std::optional<uint32_t> entityB = ecs.FindEntityForAsset(cloneB);
    ASSERT_TRUE(entityA.has_value());
    ASSERT_TRUE(entityB.has_value());
    EXPECT_NE(*entityA, *entityB);
    EXPECT_EQ(ecs.FindAssetForEntity(*entityA), cloneA);
    EXPECT_EQ(ecs.FindAssetForEntity(*entityB), cloneB);

    host.Close();
}

TEST(WorldLoweringMathTest, FarFrameCameraRelativePositionMatchesNearOrigin)
{
    const math::Double3 delta{ 12.5, -3.75, 8.125 };
    const math::Double3 nearCam{ 0.0, 0.0, 0.0 };
    const math::Double3 nearItem = delta;

    const math::Double3 farCam{ 6371000.0, -6371000.0, 6371000.0 };
    const math::Double3 farItem = farCam + delta;

    const math::Float3 nearRel = world::runtime::CameraRelativePosition(nearItem, nearCam);
    const math::Float3 farRel = world::runtime::CameraRelativePosition(farItem, farCam);

    for (size_t i = 0u; i < 3u; ++i)
    {
        EXPECT_LT(std::fabs(farRel[i] - nearRel[i]), 1.0e-3f);
    }
}
} // namespace
