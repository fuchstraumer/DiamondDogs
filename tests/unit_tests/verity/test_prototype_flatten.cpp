#include <gtest/gtest.h>

#include "content/JsonDecode.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/PrototypeFlatten.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace flattentest
{
    struct Target
    {
        int32_t Value{ 0 };
    };

    struct Nested
    {
        float Roughness{ 0.5f };
        int32_t Layers{ 2 };
    };

    struct FlatMode
    {
        float Height{ 1.0f };
    };

    struct WaveMode
    {
        float Amplitude{ 2.0f };
        float Frequency{ 3.0f };
    };

    using ModeVariant = std::variant<FlatMode, WaveMode>;

    struct AuthoredMaterial
    {
        std::string Title;
        float Gain{ 1.0f };
        std::optional<std::string> Note;
        std::vector<int32_t> Weights;
        Nested Surface;
        ModeVariant Mode{ FlatMode{} };
        vy::Ref<Target> BaseRef;
        vy::Link<Target> NavLink;
        vy::BlobRef MaskBlob;
        vy::AssetId OwnerId;
    };

    struct CookMaterialValue
    {
        std::string Title;
        float Gain{ 1.0f };
        std::optional<std::string> Note;
        std::vector<int32_t> Weights;
        Nested Surface;
        ModeVariant Mode{ FlatMode{} };
    };

    struct AuthoredWithRefArray
    {
        std::string Title;
        std::vector<vy::Ref<Target>> Inputs;
    };

    struct CookWithRefArrayValue
    {
        std::string Title;
    };

    struct LayoutNode
    {
        int32_t Value{ 0 };
        float X{ 0.0f };
        float Y{ 0.0f };
    };

    struct LayoutAsset
    {
        std::string Title;
        LayoutNode Primary;
        std::vector<LayoutNode> Nodes;
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<flattentest::Target>
    {
        using T = flattentest::Target;

        static constexpr std::string_view Name = "flattentest.Target";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Value", &T::Value },
        };
    };

    template<>
    struct Describe<flattentest::Nested>
    {
        using T = flattentest::Nested;

        static constexpr std::string_view Name = "flattentest.Nested";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Roughness", &T::Roughness },
            Field<T, int32_t>{ "Layers", &T::Layers },
        };
    };

    template<>
    struct Describe<flattentest::FlatMode>
    {
        using T = flattentest::FlatMode;

        static constexpr std::string_view Name = "flattentest.FlatMode";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Height", &T::Height },
        };
    };

    template<>
    struct Describe<flattentest::WaveMode>
    {
        using T = flattentest::WaveMode;

        static constexpr std::string_view Name = "flattentest.WaveMode";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Amplitude", &T::Amplitude },
            Field<T, float>{ "Frequency", &T::Frequency },
        };
    };

    template<>
    struct Describe<flattentest::AuthoredMaterial>
    {
        using T = flattentest::AuthoredMaterial;

        static constexpr std::string_view Name = "flattentest.Material";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Title", &T::Title },
            Field<T, float>{ "Gain", &T::Gain },
            Field<T, std::optional<std::string>>{ "Note", &T::Note },
            Field<T, std::vector<int32_t>>{ "Weights", &T::Weights },
            Field<T, flattentest::Nested>{ "Surface", &T::Surface },
            Field<T, flattentest::ModeVariant>{ "Mode", &T::Mode },
            Field<T, vy::Ref<flattentest::Target>>{ "BaseRef", &T::BaseRef },
            Field<T, vy::Link<flattentest::Target>>{ "NavLink", &T::NavLink },
            Field<T, vy::BlobRef>{ "MaskBlob", &T::MaskBlob },
            Field<T, vy::AssetId>{ "OwnerId", &T::OwnerId },
        };
    };

    template<>
    struct Describe<flattentest::CookMaterialValue>
    {
        using T = flattentest::CookMaterialValue;

        static constexpr std::string_view Name = "flattentest.CookMaterialValue";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Title", &T::Title },
            Field<T, float>{ "Gain", &T::Gain },
            Field<T, std::optional<std::string>>{ "Note", &T::Note },
            Field<T, std::vector<int32_t>>{ "Weights", &T::Weights },
            Field<T, flattentest::Nested>{ "Surface", &T::Surface },
            Field<T, flattentest::ModeVariant>{ "Mode", &T::Mode },
        };
    };

    template<>
    struct Describe<flattentest::AuthoredWithRefArray>
    {
        using T = flattentest::AuthoredWithRefArray;

        static constexpr std::string_view Name = "flattentest.WithRefArray";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Title", &T::Title },
            Field<T, std::vector<vy::Ref<flattentest::Target>>>{ "Inputs", &T::Inputs },
        };
    };

    template<>
    struct Describe<flattentest::CookWithRefArrayValue>
    {
        using T = flattentest::CookWithRefArrayValue;

        static constexpr std::string_view Name = "flattentest.CookWithRefArrayValue";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Title", &T::Title },
        };
    };

    template<>
    struct Describe<flattentest::LayoutNode>
    {
        using T = flattentest::LayoutNode;

        static constexpr std::string_view Name = "flattentest.LayoutNode";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Value", &T::Value },
            Field<T, float>{ "X", &T::X, FieldMetadata{ .NonCook = true } },
            Field<T, float>{ "Y", &T::Y, FieldMetadata{ .NonCook = true } },
        };
    };

    template<>
    struct Describe<flattentest::LayoutAsset>
    {
        using T = flattentest::LayoutAsset;

        static constexpr std::string_view Name = "flattentest.LayoutAsset";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Title", &T::Title },
            Field<T, flattentest::LayoutNode>{ "Primary", &T::Primary },
            Field<T, std::vector<flattentest::LayoutNode>>{ "Nodes", &T::Nodes },
        };
    };
}

namespace
{
    constexpr uint64_t k_MaterialHash = foundation::reflect::SchemaHash<flattentest::AuthoredMaterial>();
    constexpr uint64_t k_TargetHash = foundation::reflect::SchemaHash<flattentest::Target>();
    constexpr uint64_t k_WithRefArrayHash =
        foundation::reflect::SchemaHash<flattentest::AuthoredWithRefArray>();

    constexpr std::string_view k_RootUuid = "11111111-1111-4111-8111-111111111111";
    constexpr std::string_view k_MidUuid = "22222222-2222-4222-8222-222222222222";
    constexpr std::string_view k_ChildUuid = "33333333-3333-4333-8333-333333333333";
    constexpr std::string_view k_OtherChildUuid = "44444444-4444-4444-8444-444444444444";
    constexpr std::string_view k_TargetAUuid = "55555555-5555-4555-8555-555555555555";
    constexpr std::string_view k_TargetBUuid = "66666666-6666-4666-8666-666666666666";
    constexpr std::string_view k_DigestHex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    [[nodiscard]] vy::AssetId IdOf(std::string_view text)
    {
        return vy::ParseAssetId(text).value_or(vy::AssetId{});
    }

    [[nodiscard]] std::unique_ptr<vy::AssetSnapshot> MakeAsset(vy::AssetId id,
                                                               std::string_view type,
                                                               std::string_view name,
                                                               std::string_view logical_path,
                                                               std::optional<vy::AssetId> prototype,
                                                               std::string_view data_json)
    {
        auto asset = std::make_unique<vy::AssetSnapshot>();
        asset->Document.Header.FormatVersion = 1;
        asset->Document.Header.Type = std::string{ type };
        asset->Document.Header.SchemaVersion = 1;
        asset->Document.Header.Id = id;
        asset->Document.Header.Name = std::string{ name };
        asset->Document.Header.Prototype = prototype;
        asset->Document.DataJson = std::string{ data_json };
        asset->LogicalPath = std::string{ logical_path };
        return asset;
    }

    class PrototypeFlattenTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            vy::TypeRegistrationSpec materialSpec;
            materialSpec.Name = "flattentest.Material";
            materialSpec.ShortType = "mat";
            materialSpec.SchemaVersion = 1;
            materialSpec.Storage = vy::StorageKind::Leaf;
            ASSERT_TRUE((registry.Register<flattentest::AuthoredMaterial, k_MaterialHash>(materialSpec).Succeeded()));

            vy::TypeRegistrationSpec targetSpec;
            targetSpec.Name = "flattentest.Target";
            targetSpec.ShortType = "tgt";
            targetSpec.SchemaVersion = 1;
            targetSpec.Storage = vy::StorageKind::Leaf;
            ASSERT_TRUE((registry.Register<flattentest::Target, k_TargetHash>(targetSpec).Succeeded()));

            vy::TypeRegistrationSpec refArraySpec;
            refArraySpec.Name = "flattentest.WithRefArray";
            refArraySpec.ShortType = "wra";
            refArraySpec.SchemaVersion = 1;
            refArraySpec.Storage = vy::StorageKind::Leaf;
            ASSERT_TRUE(
                (registry.Register<flattentest::AuthoredWithRefArray, k_WithRefArrayHash>(refArraySpec)
                     .Succeeded()));

            registry.Freeze();
        }

        vy::TypeRegistry registry;
    };
}

TEST_F(PrototypeFlattenTest, ThreeLevelFlattenMergesAndReplacesCorrectly)
{
    auto targetA = MakeAsset(IdOf(k_TargetAUuid), "flattentest.Target", "TargetA", "targets/a", std::nullopt,
                             R"({"Value":1})");
    auto targetB = MakeAsset(IdOf(k_TargetBUuid), "flattentest.Target", "TargetB", "targets/b", std::nullopt,
                             R"({"Value":2})");

    auto root = MakeAsset(IdOf(k_RootUuid),
                          "flattentest.Material",
                          "Root",
                          "mat/root",
                          std::nullopt,
                          R"({"Title":"Root","Gain":1.0,"Note":"keep","Weights":[1,2,3],)"
                          R"("Surface":{"Roughness":0.8,"Layers":4},)"
                          R"("Mode":{"$type":"flattentest.FlatMode","Height":5.0},)"
                          R"("BaseRef":{"ref":{"id":"55555555-5555-4555-8555-555555555555"}}})");

    auto mid = MakeAsset(IdOf(k_MidUuid),
                         "flattentest.Material",
                         "Mid",
                         "mat/mid",
                         IdOf(k_RootUuid),
                         R"({"Gain":2.5,"Surface":{"Roughness":0.3},)"
                         R"("Mode":{"$type":"flattentest.WaveMode","Amplitude":4.0,"Frequency":7.0}})");

    auto child = MakeAsset(IdOf(k_ChildUuid),
                           "flattentest.Material",
                           "Child",
                           "mat/child",
                           IdOf(k_MidUuid),
                           R"({"Note":null,"Weights":[9],)"
                           R"("BaseRef":{"ref":{"id":"66666666-6666-4666-8666-666666666666"}}})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_TargetAUuid)] = targetA.get();
    snapshot.Assets[IdOf(k_TargetBUuid)] = targetB.get();
    snapshot.Assets[IdOf(k_RootUuid)] = root.get();
    snapshot.Assets[IdOf(k_MidUuid)] = mid.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = child.get();

    const vy::FlattenedAssetResult flattened = vy::FlattenAsset(snapshot, IdOf(k_ChildUuid), registry);

    ASSERT_TRUE(flattened.Succeeded());
    EXPECT_EQ(flattened.Type, "flattentest.Material");
    EXPECT_EQ(flattened.FlattenedDataJson,
              R"({"BaseRef":{"ref":{"id":"66666666-6666-4666-8666-666666666666"}},)"
              R"("Gain":2.5,)"
              R"("MaskBlob":{"blob":{"digest":"0000000000000000000000000000000000000000000000000000000000000000","size":0}},)"
              R"("Mode":{"$type":"flattentest.WaveMode","Amplitude":4.0,"Frequency":7.0},)"
              R"("NavLink":{"link":{}},)"
              R"("Note":null,)"
              R"("OwnerId":null,)"
              R"("Surface":{"Layers":4,"Roughness":0.3},)"
              R"("Title":"Root",)"
              R"("Weights":[9]})");

    ASSERT_EQ(flattened.EffectiveRefs.size(), 1u);
    EXPECT_EQ(flattened.EffectiveRefs[0].FieldPath, "BaseRef");
    EXPECT_EQ(flattened.EffectiveRefs[0].TargetId, IdOf(k_TargetBUuid));
    EXPECT_EQ(flattened.EffectiveRefs[0].ExpectedType, "flattentest.Target");
}

TEST_F(PrototypeFlattenTest, RejectsCycleMissingPrototypeAndTypeMismatch)
{
    auto cycleA = MakeAsset(IdOf(k_RootUuid), "flattentest.Material", "A", "mat/a", IdOf(k_MidUuid), R"({})");
    auto cycleB = MakeAsset(IdOf(k_MidUuid), "flattentest.Material", "B", "mat/b", IdOf(k_RootUuid), R"({})");

    vy::Snapshot cycleSnapshot;
    cycleSnapshot.Assets[IdOf(k_RootUuid)] = cycleA.get();
    cycleSnapshot.Assets[IdOf(k_MidUuid)] = cycleB.get();

    const vy::FlattenedAssetResult cycleResult = vy::FlattenAsset(cycleSnapshot, IdOf(k_RootUuid), registry);
    EXPECT_FALSE(cycleResult.Succeeded());
    EXPECT_EQ(cycleResult.Code, vy::VerityCode::PrototypeCycle);

    auto orphan = MakeAsset(IdOf(k_ChildUuid), "flattentest.Material", "Orphan", "mat/orphan",
                            IdOf(k_RootUuid), R"({})");
    vy::Snapshot missingSnapshot;
    missingSnapshot.Assets[IdOf(k_ChildUuid)] = orphan.get();

    const vy::FlattenedAssetResult missingResult =
        vy::FlattenAsset(missingSnapshot, IdOf(k_ChildUuid), registry);
    EXPECT_FALSE(missingResult.Succeeded());
    EXPECT_EQ(missingResult.Code, vy::VerityCode::MissingRefTarget);

    auto wrongProto = MakeAsset(IdOf(k_TargetAUuid), "flattentest.Target", "T", "tgt/a", std::nullopt, R"({})");
    auto badChild = MakeAsset(IdOf(k_ChildUuid), "flattentest.Material", "Bad", "mat/bad",
                              IdOf(k_TargetAUuid), R"({})");
    vy::Snapshot mismatchSnapshot;
    mismatchSnapshot.Assets[IdOf(k_TargetAUuid)] = wrongProto.get();
    mismatchSnapshot.Assets[IdOf(k_ChildUuid)] = badChild.get();

    const vy::FlattenedAssetResult mismatchResult =
        vy::FlattenAsset(mismatchSnapshot, IdOf(k_ChildUuid), registry);
    EXPECT_FALSE(mismatchResult.Succeeded());
    EXPECT_EQ(mismatchResult.Code, vy::VerityCode::RefTypeMismatch);
}

TEST_F(PrototypeFlattenTest, CookDataJsonIsInvariantToIdentityRenameMoveAndLinks)
{
    auto targetA = MakeAsset(IdOf(k_TargetAUuid), "flattentest.Target", "TargetA", "targets/a", std::nullopt,
                             R"({"Value":1})");
    auto targetB = MakeAsset(IdOf(k_TargetBUuid), "flattentest.Target", "TargetB", "targets/b", std::nullopt,
                             R"({"Value":2})");

    const std::string dataA =
        std::string{ R"({"Title":"Shared","Gain":1.5,"Note":"ok","Weights":[3,4],)" } +
        R"("Surface":{"Roughness":0.25,"Layers":2},)" +
        R"("Mode":{"$type":"flattentest.WaveMode","Amplitude":2,"Frequency":5},)" +
        R"("BaseRef":{"ref":{"id":"55555555-5555-4555-8555-555555555555","path":"old/path"}},)" +
        R"("NavLink":{"link":{"id":"55555555-5555-4555-8555-555555555555","path":"nav/one"}},)" +
        R"("MaskBlob":{"blob":{"digest":")" + std::string{ k_DigestHex } + R"(","size":128}},)" +
        R"("OwnerId":"11111111-1111-4111-8111-111111111111"})";

    const std::string dataB =
        std::string{ R"({"Title":"Shared","Gain":1.5,"Note":"ok","Weights":[3,4],)" } +
        R"("Surface":{"Roughness":0.25,"Layers":2},)" +
        R"("Mode":{"$type":"flattentest.WaveMode","Amplitude":2,"Frequency":5},)" +
        R"("BaseRef":{"ref":{"id":"55555555-5555-4555-8555-555555555555","path":"renamed/path"}},)" +
        R"("NavLink":{"link":{"id":"66666666-6666-4666-8666-666666666666","path":"nav/two"}},)" +
        R"("MaskBlob":{"blob":{"digest":")" + std::string{ k_DigestHex } + R"(","size":128}},)" +
        R"("OwnerId":"22222222-2222-4222-8222-222222222222"})";

    auto assetA = MakeAsset(IdOf(k_ChildUuid), "flattentest.Material", "OriginalName", "folder/a",
                            std::nullopt, dataA);
    auto assetB = MakeAsset(IdOf(k_OtherChildUuid), "flattentest.Material", "RenamedClone", "other/b",
                            std::nullopt, dataB);

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_TargetAUuid)] = targetA.get();
    snapshot.Assets[IdOf(k_TargetBUuid)] = targetB.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = assetA.get();
    snapshot.Assets[IdOf(k_OtherChildUuid)] = assetB.get();

    const vy::CookAssetPayload cookA = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry);
    const vy::CookAssetPayload cookB = vy::PrepareAssetForCook(snapshot, IdOf(k_OtherChildUuid), registry);

    ASSERT_TRUE(cookA.Succeeded());
    ASSERT_TRUE(cookB.Succeeded());
    EXPECT_EQ(cookA.CookDataJson, cookB.CookDataJson);

    ASSERT_EQ(cookA.Refs.size(), 1u);
    EXPECT_EQ(cookA.Refs[0].FieldPath, "BaseRef");
    EXPECT_EQ(cookA.Refs[0].TargetId, IdOf(k_TargetAUuid));
    EXPECT_EQ(cookA.Refs[0].ExpectedType, "flattentest.Target");

    ASSERT_EQ(cookA.Blobs.size(), 1u);
    EXPECT_EQ(cookA.Blobs[0].FieldPath, "MaskBlob");
    EXPECT_EQ(cookA.Blobs[0].Blob.SizeBytes, 128);

    // Strictly decode CookDataJson into a pure C++ value struct containing a std::variant.
    flattentest::CookMaterialValue decoded{};
    const foundation::content::DecodeResult decodeResult =
        foundation::content::DecodeJsonErased(foundation::reflect::GetTypeInfo<flattentest::CookMaterialValue>(),
                                              &decoded,
                                              cookA.CookDataJson,
                                              foundation::content::k_StrictDecodeOptions);

    ASSERT_TRUE(decodeResult.Succeeded());
    EXPECT_EQ(decoded.Title, "Shared");
    EXPECT_EQ(decoded.Gain, 1.5f);
    ASSERT_TRUE(decoded.Note.has_value());
    EXPECT_EQ(*decoded.Note, "ok");
    EXPECT_EQ(decoded.Weights, (std::vector<int32_t>{ 3, 4 }));
    EXPECT_EQ(decoded.Surface.Roughness, 0.25f);
    EXPECT_EQ(decoded.Surface.Layers, 2);
    ASSERT_TRUE(std::holds_alternative<flattentest::WaveMode>(decoded.Mode));
    EXPECT_EQ(std::get<flattentest::WaveMode>(decoded.Mode).Amplitude, 2.0f);
    EXPECT_EQ(std::get<flattentest::WaveMode>(decoded.Mode).Frequency, 5.0f);
}

TEST_F(PrototypeFlattenTest, TwoAssetsWithSharedPrototypeAndEqualEffectiveValuesProduceIdenticalCookJson)
{
    auto proto = MakeAsset(IdOf(k_RootUuid),
                           "flattentest.Material",
                           "Proto",
                           "mat/proto",
                           std::nullopt,
                           R"({"Title":"Base","Gain":2.0,"Surface":{"Roughness":0.5,"Layers":3}})");

    auto childA = MakeAsset(IdOf(k_ChildUuid),
                            "flattentest.Material",
                            "ChildA",
                            "mat/a",
                            IdOf(k_RootUuid),
                            R"({"Gain":4.0})");

    auto childB = MakeAsset(IdOf(k_OtherChildUuid),
                            "flattentest.Material",
                            "ChildB",
                            "mat/b",
                            IdOf(k_RootUuid),
                            R"({"Title":"Base","Gain":4.0,"Surface":{"Roughness":0.5,"Layers":3}})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_RootUuid)] = proto.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = childA.get();
    snapshot.Assets[IdOf(k_OtherChildUuid)] = childB.get();

    const vy::CookAssetPayload cookA = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry);
    const vy::CookAssetPayload cookB = vy::PrepareAssetForCook(snapshot, IdOf(k_OtherChildUuid), registry);

    ASSERT_TRUE(cookA.Succeeded());
    ASSERT_TRUE(cookB.Succeeded());
    EXPECT_EQ(cookA.CookDataJson, cookB.CookDataJson);
}

TEST_F(PrototypeFlattenTest, RefArrayExtractsAllEdgesAndStripsEntireField)
{
    auto targetA = MakeAsset(IdOf(k_TargetAUuid), "flattentest.Target", "TargetA", "targets/a", std::nullopt,
                             R"({"Value":1})");
    auto targetB = MakeAsset(IdOf(k_TargetBUuid), "flattentest.Target", "TargetB", "targets/b", std::nullopt,
                             R"({"Value":2})");

    auto owner = MakeAsset(IdOf(k_ChildUuid),
                           "flattentest.WithRefArray",
                           "Owner",
                           "mat/owner",
                           std::nullopt,
                           R"({"Title":"ArrayTest",)"
                           R"("Inputs":[)"
                           R"({"ref":{"id":"55555555-5555-4555-8555-555555555555"}},)"
                           R"({"ref":{"id":"66666666-6666-4666-8666-666666666666"}}]})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_TargetAUuid)] = targetA.get();
    snapshot.Assets[IdOf(k_TargetBUuid)] = targetB.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = owner.get();

    const vy::CookAssetPayload cook = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry);

    ASSERT_TRUE(cook.Succeeded());
    EXPECT_EQ(cook.CookDataJson, R"({"Title":"ArrayTest"})");
    ASSERT_EQ(cook.Refs.size(), 2u);
    EXPECT_EQ(cook.Refs[0].FieldPath, "Inputs[0]");
    EXPECT_EQ(cook.Refs[0].TargetId, IdOf(k_TargetAUuid));
    EXPECT_EQ(cook.Refs[0].ExpectedType, "flattentest.Target");
    EXPECT_EQ(cook.Refs[1].FieldPath, "Inputs[1]");
    EXPECT_EQ(cook.Refs[1].TargetId, IdOf(k_TargetBUuid));
    EXPECT_EQ(cook.Refs[1].ExpectedType, "flattentest.Target");

    flattentest::CookWithRefArrayValue decoded{};
    const foundation::content::DecodeResult decodeResult =
        foundation::content::DecodeJsonErased(
            foundation::reflect::GetTypeInfo<flattentest::CookWithRefArrayValue>(),
            &decoded,
            cook.CookDataJson,
            foundation::content::k_StrictDecodeOptions);

    ASSERT_TRUE(decodeResult.Succeeded());
    EXPECT_EQ(decoded.Title, "ArrayTest");
}

TEST_F(PrototypeFlattenTest, AllowPrototypeFalseIsRefusedByValidateAndFlatten)
{
    vy::TypeRegistry localRegistry;
    vy::TypeRegistrationSpec graphSpec;
    graphSpec.Name = "flattentest.NoProtoGraph";
    graphSpec.ShortType = "npg";
    graphSpec.SchemaVersion = 1;
    graphSpec.Storage = vy::StorageKind::Leaf;
    graphSpec.AllowPrototype = false;
    graphSpec.NonCookObjectFields = { "x", "y" };
    ASSERT_TRUE(localRegistry.RegisterObjectType(std::move(graphSpec)).Succeeded());
    localRegistry.Freeze();

    auto base = MakeAsset(IdOf(k_RootUuid), "flattentest.NoProtoGraph", "Base", "graphs/base",
                          std::nullopt, R"({"objects":{"1":{"kind":"noise.Perlin","x":0,"y":0}}})");
    auto child = MakeAsset(IdOf(k_ChildUuid), "flattentest.NoProtoGraph", "Child", "graphs/child",
                           IdOf(k_RootUuid), R"({"objects":{}})");

    std::vector<vy::ProjectAssetEntry> entries;
    vy::ProjectAssetEntry baseEntry;
    baseEntry.Document = base->Document;
    baseEntry.LogicalPath = base->LogicalPath;
    baseEntry.DiskPath = "graphs/base.npg.vy.json";
    entries.push_back(std::move(baseEntry));

    vy::ProjectAssetEntry childEntry;
    childEntry.Document = child->Document;
    childEntry.LogicalPath = child->LogicalPath;
    childEntry.DiskPath = "graphs/child.npg.vy.json";
    entries.push_back(std::move(childEntry));

    const vy::ValidationResult validation = vy::ValidateProject(entries, localRegistry, nullptr);
    bool sawPrototypeNotAllowed = false;

    for (const vy::VerityDiagnostic& diagnostic : validation.Diagnostics)
    {
        if (diagnostic.Severity == vy::DiagnosticSeverity::Error &&
            diagnostic.Code == vy::VerityCode::PrototypeNotAllowed)
        {
            sawPrototypeNotAllowed = true;
            break;
        }
    }

    EXPECT_TRUE(sawPrototypeNotAllowed);

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_RootUuid)] = base.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = child.get();

    const vy::FlattenedAssetResult flattened = vy::FlattenAsset(snapshot, IdOf(k_ChildUuid), localRegistry);
    EXPECT_FALSE(flattened.Succeeded());
    EXPECT_EQ(flattened.Code, vy::VerityCode::PrototypeNotAllowed);
}

TEST_F(PrototypeFlattenTest, RecursiveNonCookAndObjectFieldsStripFromCookDataJson)
{
    vy::TypeRegistry localRegistry;
    constexpr uint64_t k_LayoutHash = foundation::reflect::SchemaHash<flattentest::LayoutAsset>();

    vy::TypeRegistrationSpec layoutSpec;
    layoutSpec.Name = "flattentest.LayoutAsset";
    layoutSpec.ShortType = "lay";
    layoutSpec.SchemaVersion = 1;
    layoutSpec.Storage = vy::StorageKind::Leaf;
    ASSERT_TRUE((localRegistry.Register<flattentest::LayoutAsset, k_LayoutHash>(layoutSpec).Succeeded()));

    vy::TypeRegistrationSpec graphSpec;
    graphSpec.Name = "flattentest.Graph";
    graphSpec.ShortType = "grp";
    graphSpec.SchemaVersion = 1;
    graphSpec.Storage = vy::StorageKind::Leaf;
    graphSpec.AllowPrototype = false;
    graphSpec.NonCookObjectFields = { "x", "y" };
    ASSERT_TRUE(localRegistry.RegisterObjectType(std::move(graphSpec)).Succeeded());
    localRegistry.Freeze();

    auto layoutA = MakeAsset(IdOf(k_RootUuid),
                             "flattentest.LayoutAsset",
                             "LayoutA",
                             "layout/a",
                             std::nullopt,
                             R"({"Title":"Demo","Primary":{"Value":7,"X":1,"Y":2},)"
                             R"("Nodes":[{"Value":3,"X":4,"Y":5}]})");
    auto layoutB = MakeAsset(IdOf(k_ChildUuid),
                             "flattentest.LayoutAsset",
                             "LayoutB",
                             "layout/b",
                             std::nullopt,
                             R"({"Title":"Demo","Primary":{"Value":7,"X":11,"Y":22},)"
                             R"("Nodes":[{"Value":3,"X":14,"Y":25}]})");

    auto graphA = MakeAsset(IdOf(k_TargetAUuid),
                            "flattentest.Graph",
                            "GraphA",
                            "graphs/a",
                            std::nullopt,
                            R"({"objects":{"1":{"kind":"noise.Perlin","x":0,"y":0,"params":{"x":0.5,"y":0.75}}}})");
    auto graphB = MakeAsset(IdOf(k_TargetBUuid),
                            "flattentest.Graph",
                            "GraphB",
                            "graphs/b",
                            std::nullopt,
                            R"({"objects":{"1":{"kind":"noise.Perlin","x":10,"y":20,"params":{"x":0.5,"y":0.75}}}})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_RootUuid)] = layoutA.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = layoutB.get();
    snapshot.Assets[IdOf(k_TargetAUuid)] = graphA.get();
    snapshot.Assets[IdOf(k_TargetBUuid)] = graphB.get();

    const vy::CookAssetPayload cookLayoutA = vy::PrepareAssetForCook(snapshot, IdOf(k_RootUuid), localRegistry);
    const vy::CookAssetPayload cookLayoutB = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), localRegistry);
    ASSERT_TRUE(cookLayoutA.Succeeded());
    ASSERT_TRUE(cookLayoutB.Succeeded());
    EXPECT_EQ(cookLayoutA.CookDataJson, cookLayoutB.CookDataJson);
    EXPECT_EQ(cookLayoutA.CookDataJson, R"({"Nodes":[{"Value":3}],"Primary":{"Value":7},"Title":"Demo"})");

    const vy::CookAssetPayload cookGraphA =
        vy::PrepareAssetForCook(snapshot, IdOf(k_TargetAUuid), localRegistry);
    const vy::CookAssetPayload cookGraphB =
        vy::PrepareAssetForCook(snapshot, IdOf(k_TargetBUuid), localRegistry);
    ASSERT_TRUE(cookGraphA.Succeeded());
    ASSERT_TRUE(cookGraphB.Succeeded());
    EXPECT_EQ(cookGraphA.CookDataJson, cookGraphB.CookDataJson);
    EXPECT_EQ(cookGraphA.CookDataJson,
              R"({"objects":{"1":{"kind":"noise.Perlin","params":{"x":0.5,"y":0.75}}}})");
}

TEST_F(PrototypeFlattenTest, PreviewOverlayOnBasePrototypeFlowsToChildWithoutMutatingSnapshot)
{
    const std::string originalRootJson =
        R"({"Title":"Base","Gain":2.0,"Surface":{"Roughness":0.5,"Layers":3}})";
    auto root = MakeAsset(IdOf(k_RootUuid),
                          "flattentest.Material",
                          "Root",
                          "mat/root",
                          std::nullopt,
                          originalRootJson);
    auto child = MakeAsset(IdOf(k_ChildUuid),
                           "flattentest.Material",
                           "Child",
                           "mat/child",
                           IdOf(k_RootUuid),
                           R"({"Title":"Child"})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_RootUuid)] = root.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = child.get();

    const vy::CookAssetPayload baseline = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry);
    ASSERT_TRUE(baseline.Succeeded());

    vy::PreviewOverlay overlay;
    EXPECT_TRUE(overlay.Empty());
    overlay.SetDataJson(IdOf(k_RootUuid), R"({"Gain":9.5,"Surface":{"Roughness":0.1}})");
    EXPECT_FALSE(overlay.Empty());

    const vy::FlattenedAssetResult flattened =
        vy::FlattenAsset(snapshot, IdOf(k_ChildUuid), registry, &overlay);
    ASSERT_TRUE(flattened.Succeeded());
    EXPECT_EQ(flattened.FlattenedDataJson,
              R"({"BaseRef":{"ref":{}},)"
              R"("Gain":9.5,)"
              R"("MaskBlob":{"blob":{"digest":"0000000000000000000000000000000000000000000000000000000000000000","size":0}},)"
              R"("Mode":{"$type":"flattentest.FlatMode","Height":1.0},)"
              R"("NavLink":{"link":{}},)"
              R"("Note":null,)"
              R"("OwnerId":null,)"
              R"("Surface":{"Layers":3,"Roughness":0.1},)"
              R"("Title":"Child",)"
              R"("Weights":[]})");

    const vy::CookAssetPayload cooked =
        vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry, &overlay);
    ASSERT_TRUE(cooked.Succeeded());
    EXPECT_EQ(cooked.CookDataJson,
              R"({"Gain":9.5,)"
              R"("Mode":{"$type":"flattentest.FlatMode","Height":1.0},)"
              R"("Note":null,)"
              R"("Surface":{"Layers":3,"Roughness":0.1},)"
              R"("Title":"Child",)"
              R"("Weights":[]})");
    EXPECT_EQ(root->Document.DataJson, originalRootJson);

    overlay.ClearAsset(IdOf(k_RootUuid));
    EXPECT_TRUE(overlay.Empty());
    const vy::CookAssetPayload restored =
        vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry, &overlay);
    ASSERT_TRUE(restored.Succeeded());
    EXPECT_EQ(restored.CookDataJson, baseline.CookDataJson);
}

TEST_F(PrototypeFlattenTest, FlattenAssetFailsWhenEffectiveEdgeDiagnosticsContainError)
{
    auto badRefAsset = MakeAsset(IdOf(k_ChildUuid),
                                 "flattentest.Material",
                                 "BadRef",
                                 "mat/bad-ref",
                                 std::nullopt,
                                 R"({"Title":"BadRef","BaseRef":{"ref":{"id":"not-a-uuid"}}})");

    auto badBlobAsset = MakeAsset(IdOf(k_OtherChildUuid),
                                  "flattentest.Material",
                                  "BadBlob",
                                  "mat/bad-blob",
                                  std::nullopt,
                                  R"({"Title":"BadBlob","MaskBlob":{"blob":{"digest":"short","size":12}}})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_ChildUuid)] = badRefAsset.get();
    snapshot.Assets[IdOf(k_OtherChildUuid)] = badBlobAsset.get();

    const vy::FlattenedAssetResult badRefResult = vy::FlattenAsset(snapshot, IdOf(k_ChildUuid), registry);
    EXPECT_FALSE(badRefResult.Succeeded());
    EXPECT_EQ(badRefResult.Code, vy::VerityCode::ParseError);
    EXPECT_FALSE(badRefResult.Diagnostics.empty());

    const vy::FlattenedAssetResult badBlobResult =
        vy::FlattenAsset(snapshot, IdOf(k_OtherChildUuid), registry);
    EXPECT_FALSE(badBlobResult.Succeeded());
    EXPECT_EQ(badBlobResult.Code, vy::VerityCode::ParseError);
    EXPECT_FALSE(badBlobResult.Diagnostics.empty());
}

TEST_F(PrototypeFlattenTest, A15IntegerFloatAndExplicitDefaultProduceIdenticalCookDataJson)
{
    auto intForm = MakeAsset(IdOf(k_RootUuid),
                             "flattentest.Material",
                             "IntForm",
                             "mat/int-form",
                             std::nullopt,
                             R"({"Gain":6})");

    auto floatForm = MakeAsset(IdOf(k_MidUuid),
                               "flattentest.Material",
                               "FloatForm",
                               "mat/float-form",
                               std::nullopt,
                               R"({"Gain":6.0})");

    auto explicitDefaultForm = MakeAsset(IdOf(k_ChildUuid),
                                         "flattentest.Material",
                                         "ExplicitDefaultForm",
                                         "mat/explicit-default",
                                         std::nullopt,
                                         R"({"Gain":6.0,"Title":"","Note":null,"Weights":[],)"
                                         R"("Surface":{"Roughness":0.5,"Layers":2},)"
                                         R"("Mode":{"$type":"flattentest.FlatMode","Height":1.0}})");

    vy::Snapshot snapshot;
    snapshot.Assets[IdOf(k_RootUuid)] = intForm.get();
    snapshot.Assets[IdOf(k_MidUuid)] = floatForm.get();
    snapshot.Assets[IdOf(k_ChildUuid)] = explicitDefaultForm.get();

    const vy::CookAssetPayload cookInt = vy::PrepareAssetForCook(snapshot, IdOf(k_RootUuid), registry);
    const vy::CookAssetPayload cookFloat = vy::PrepareAssetForCook(snapshot, IdOf(k_MidUuid), registry);
    const vy::CookAssetPayload cookDefault = vy::PrepareAssetForCook(snapshot, IdOf(k_ChildUuid), registry);

    ASSERT_TRUE(cookInt.Succeeded());
    ASSERT_TRUE(cookFloat.Succeeded());
    ASSERT_TRUE(cookDefault.Succeeded());
    EXPECT_EQ(cookInt.CookDataJson, cookFloat.CookDataJson);
    EXPECT_EQ(cookFloat.CookDataJson, cookDefault.CookDataJson);
}
