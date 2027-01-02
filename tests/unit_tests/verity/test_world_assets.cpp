#include "assets/AssetTypes.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetMerge.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include "world/WorldTypes.hpp"
#include <gtest/gtest.h>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace
{
class WorldAssetsTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::RegisterResult reg = vy::RegisterBuiltinAssetTypes(registry);
        ASSERT_TRUE(reg.Succeeded()) << reg.Message;
        registry.Freeze();
    }

    vy::AssetHeader makeHeader(std::string_view type_name, std::string_view name)
    {
        vy::AssetHeader header;
        header.Id = vy::GenerateAssetId();
        header.Type = std::string{ type_name };
        header.SchemaVersion = 1;
        header.Name = std::string{ name };
        return header;
    }

    template<typename T>
    vy::ProjectAssetEntry makeEntry(std::string logical_path, const vy::AssetHeader& header, const T& value)
    {
        const vy::AssetWriteResult written = vy::WriteTypedAsset(header, value, {});
        EXPECT_TRUE(written.Succeeded());
        const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, registry);
        EXPECT_TRUE(read.Succeeded());

        vy::ProjectAssetEntry entry;
        entry.LogicalPath = std::move(logical_path);
        entry.DiskPath = entry.LogicalPath + ".vy.json";
        entry.Document = read.Document;
        entry.Refs = read.Refs;
        entry.Blobs = read.Blobs;
        return entry;
    }

    vy::TypeRegistry registry;
};
}

TEST_F(WorldAssetsTest, RoundTripsFrameLevelAndPlacedItem)
{
    world::Frame frame{};
    frame.OriginFromRoot = { 10.5, 2.0, -30.25 };
    frame.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.25f, 0.0f, 1.0f });
    const vy::AssetHeader frameHeader = makeHeader(vy::k_WorldFrameTypeName, "Main Frame");

    world::Level level{};
    level.Frame.Id = frameHeader.Id;
    level.StartPose.Position = { 1.0, 2.5, 8.0 };
    level.StartPose.YawDeg = 20.0f;
    level.StartPose.PitchDeg = -10.0f;
    level.TimeOfDayHours = 15.25f;
    const vy::AssetHeader levelHeader = makeHeader(vy::k_WorldLevelTypeName, "Main Level");

    world::PlacedItem item{};
    item.Position = { 3.5, 0.5, -4.0 };
    item.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.5f, 0.0f, 0.8660254f });
    item.Payload = world::PlaceholderBoxPayload
    {
        .HalfExtents = { 1.0f, 2.0f, 3.0f },
        .Color = { 0.2f, 0.4f, 0.6f },
        .Scale = { 1.5f, 1.5f, 1.5f },
    };
    vy::AssetHeader itemHeader = makeHeader(vy::k_WorldPlacedItemTypeName, "Box A");
    itemHeader.ContainerId = levelHeader.Id;
    itemHeader.SortKey = "0010";

    std::vector<vy::ProjectAssetEntry> project
    {
        makeEntry("world/main_frame", frameHeader, frame),
        makeEntry("world/main_level", levelHeader, level),
        makeEntry("world/box_a", itemHeader, item),
    };

    const vy::ValidationResult validation = vy::ValidateProject(project, registry, nullptr);
    EXPECT_FALSE(validation.HasErrors());

    const vy::AssetWriteResult writtenItem = vy::WriteTypedAsset(itemHeader, item, {});
    ASSERT_TRUE(writtenItem.Succeeded());
    const vy::TypedAssetReadResult<world::PlacedItem> readItem =
        vy::ReadTypedAsset<world::PlacedItem>(writtenItem.JsonText, registry);
    ASSERT_TRUE(readItem.Succeeded());
    EXPECT_EQ(readItem.Read.Document.Header.ContainerId, levelHeader.Id);
    EXPECT_EQ(readItem.Read.Document.Header.SortKey, "0010");
    EXPECT_DOUBLE_EQ(readItem.Value.Position[0], 3.5);
    ASSERT_TRUE(std::holds_alternative<world::PlaceholderBoxPayload>(readItem.Value.Payload));
}

TEST_F(WorldAssetsTest, ValidatorRejectsInvalidFieldsAndDanglingReferences)
{
    world::Frame badFrame{};
    badFrame.Rotation = { 0.0f, 0.0f, 0.0f, 2.0f };
    const vy::AssetHeader badFrameHeader = makeHeader(vy::k_WorldFrameTypeName, "Bad Frame");

    world::Frame negWFrame{};
    negWFrame.Rotation = { 0.0f, 0.0f, 0.0f, -1.0f };
    const vy::AssetHeader negWFrameHeader = makeHeader(vy::k_WorldFrameTypeName, "Neg W Frame");

    world::Level badLevel{};
    badLevel.Frame.Id = vy::GenerateAssetId();
    badLevel.TimeOfDayHours = 25.0f;
    const vy::AssetHeader badLevelHeader = makeHeader(vy::k_WorldLevelTypeName, "Bad Level");

    world::PlacedItem badItem{};
    badItem.Payload = world::PlaceholderBoxPayload
    {
        .HalfExtents = { 0.5f, 0.5f, 0.5f },
        .Color = { 0.5f, 0.5f, 0.5f },
        .Scale = { -1.0f, 1.0f, 1.0f },
    };
    vy::AssetHeader badItemHeader = makeHeader(vy::k_WorldPlacedItemTypeName, "Bad Item");
    badItemHeader.ContainerId = vy::GenerateAssetId();

    std::vector<vy::ProjectAssetEntry> project
    {
        makeEntry("world/bad_frame", badFrameHeader, badFrame),
        makeEntry("world/neg_w_frame", negWFrameHeader, negWFrame),
        makeEntry("world/bad_level", badLevelHeader, badLevel),
        makeEntry("world/bad_item", badItemHeader, badItem),
    };

    const vy::ValidationResult result = vy::ValidateProject(project, registry, nullptr);
    EXPECT_TRUE(result.HasErrors());
    // Cross-asset validation catches the dangling Frame ref and dangling ContainerId.
    EXPECT_GE(result.Diagnostics.size(), 2u);

    auto validateValue = [this](std::string_view type_name, const void* value)
    {
        const vy::RegisteredType* type = registry.FindByName(type_name);
        EXPECT_NE(type, nullptr);
        std::vector<vy::VerityDiagnostic> diagnostics;
        vy::ValidateRegisteredValue(*type, value, diagnostics);
        return diagnostics;
    };

    EXPECT_FALSE(validateValue(vy::k_WorldFrameTypeName, &badFrame).empty());
    EXPECT_FALSE(validateValue(vy::k_WorldFrameTypeName, &negWFrame).empty());
    EXPECT_FALSE(validateValue(vy::k_WorldLevelTypeName, &badLevel).empty());
    EXPECT_FALSE(validateValue(vy::k_WorldPlacedItemTypeName, &badItem).empty());
}

TEST_F(WorldAssetsTest, PrototypeOverrideOnPlacedItemInheritsPayloadAndRotation)
{
    const vy::AssetId meshAssetId = vy::GenerateAssetId();
    const vy::AssetId matOverrideId = vy::GenerateAssetId();

    world::PlacedItem proto{};
    proto.Position = { 0.0, 0.0, 0.0 };
    proto.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.3f, 0.0f, 0.9539392f });
    proto.Payload = world::StaticMeshPayload
    {
        .Mesh = vy::Ref<asset::StaticMesh>{ .Id = meshAssetId, .PathHint = "meshes/rock", .Object = {} },
        .MaterialOverrides =
        {
            vy::Ref<asset::Material>{ .Id = matOverrideId, .PathHint = "materials/wet_rock", .Object = {} },
        },
        .Scale = { 2.0f, 2.0f, 2.0f },
    };
    const vy::AssetHeader protoHeader = makeHeader(vy::k_WorldPlacedItemTypeName, "Rock Proto");
    const vy::AssetWriteResult protoWritten = vy::WriteTypedAsset(protoHeader, proto, {});
    ASSERT_TRUE(protoWritten.Succeeded());

    vy::AssetHeader childHeader = makeHeader(vy::k_WorldPlacedItemTypeName, "Rock Instance");
    childHeader.Prototype = protoHeader.Id;
    vy::AssetDocument childDoc;
    childDoc.Header = childHeader;
    childDoc.DataJson = R"({"Position":{"x":5.0,"y":1.0,"z":-2.0}})";

    const vy::AssetReadResult protoRead = vy::ReadAssetDocument(protoWritten.JsonText, registry);
    ASSERT_TRUE(protoRead.Succeeded());

    vy::AssetSnapshot protoSnap;
    protoSnap.Document = protoRead.Document;
    protoSnap.LogicalPath = "world/rock_proto";
    protoSnap.DiskPath = "world/rock_proto.vy.json";

    vy::AssetSnapshot childSnap;
    childSnap.Document = childDoc;
    childSnap.LogicalPath = "world/rock_instance";
    childSnap.DiskPath = "world/rock_instance.vy.json";

    vy::Snapshot snapshot;
    snapshot.Assets.emplace(protoHeader.Id, &protoSnap);
    snapshot.Assets.emplace(childHeader.Id, &childSnap);

    const vy::FlattenedAssetResult flat = vy::FlattenAsset(snapshot, childHeader.Id, registry);
    ASSERT_TRUE(flat.Succeeded());

    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    std::vector<vy::VerityDiagnostic> diagnostics;
    world::PlacedItem resolved{};
    const vy::VerityCode decoded = vy::DecodeTypedDataErased(foundation::reflect::GetTypeInfo<world::PlacedItem>(),
                                                             &resolved,
                                                             flat.FlattenedDataJson,
                                                             refs,
                                                             blobs,
                                                             diagnostics);
    ASSERT_EQ(decoded, vy::VerityCode::Success);
    EXPECT_DOUBLE_EQ(resolved.Position[0], 5.0);
    EXPECT_FLOAT_EQ(resolved.Rotation[1], proto.Rotation[1]);
    ASSERT_TRUE(std::holds_alternative<world::StaticMeshPayload>(resolved.Payload));
    const world::StaticMeshPayload& resolvedPayload = std::get<world::StaticMeshPayload>(resolved.Payload);
    EXPECT_EQ(resolvedPayload.Mesh.Id, meshAssetId);
    ASSERT_EQ(resolvedPayload.MaterialOverrides.size(), 1u);
    EXPECT_EQ(resolvedPayload.MaterialOverrides[0].Id, matOverrideId);
}

TEST_F(WorldAssetsTest, RotationMergeConflictIsAtomic)
{
    const vy::AssetHeader header = makeHeader(vy::k_WorldPlacedItemTypeName, "Crate");

    world::PlacedItem baseItem{};
    baseItem.Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };

    world::PlacedItem oursItem = baseItem;
    oursItem.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.70710678f, 0.0f, 0.70710678f });

    world::PlacedItem theirsItem = baseItem;
    theirsItem.Rotation = world::CanonicalizeQuaternion({ 0.70710678f, 0.0f, 0.0f, 0.70710678f });

    const vy::AssetWriteResult baseText = vy::WriteTypedAsset(header, baseItem, {});
    const vy::AssetWriteResult oursText = vy::WriteTypedAsset(header, oursItem, {});
    const vy::AssetWriteResult theirsText = vy::WriteTypedAsset(header, theirsItem, {});
    ASSERT_TRUE(baseText.Succeeded());
    ASSERT_TRUE(oursText.Succeeded());
    ASSERT_TRUE(theirsText.Succeeded());

    const vy::MergeResult merged = vy::MergeAssetJson(baseText.JsonText, oursText.JsonText, theirsText.JsonText);
    ASSERT_EQ(merged.Status, vy::MergeStatus::Conflict);
    ASSERT_EQ(merged.Conflicts.size(), 1u);
    EXPECT_EQ(merged.Conflicts[0].FieldPath, "data.Rotation");
}

TEST_F(WorldAssetsTest, FarFramePreservesDoublePrecisionWithoutChangingItemBytes)
{
    world::PlacedItem item{};
    item.Position = { 1.25, 0.5, -2.5 };
    const vy::AssetHeader itemHeader = makeHeader(vy::k_WorldPlacedItemTypeName, "Local Box");
    const vy::AssetWriteResult itemBefore = vy::WriteTypedAsset(itemHeader, item, {});
    ASSERT_TRUE(itemBefore.Succeeded());

    world::Frame nearFrame{};
    nearFrame.OriginFromRoot = { 0.0, 0.0, 0.0 };
    world::Frame farFrame{};
    farFrame.OriginFromRoot = { 6371000.0, 0.0, 0.0 };
    const vy::AssetHeader frameHeader = makeHeader(vy::k_WorldFrameTypeName, "Surface Frame");

    const vy::AssetWriteResult farWritten = vy::WriteTypedAsset(frameHeader, farFrame, {});
    ASSERT_TRUE(farWritten.Succeeded());
    const vy::TypedAssetReadResult<world::Frame> farRead =
        vy::ReadTypedAsset<world::Frame>(farWritten.JsonText, registry);
    ASSERT_TRUE(farRead.Succeeded());
    EXPECT_DOUBLE_EQ(farRead.Value.OriginFromRoot[0], 6371000.0);

    const vy::AssetWriteResult itemAfter = vy::WriteTypedAsset(itemHeader, item, {});
    ASSERT_TRUE(itemAfter.Succeeded());
    EXPECT_EQ(itemBefore.JsonText, itemAfter.JsonText);
}
