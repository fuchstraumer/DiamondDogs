#include "containers/DenseHashMap.hpp"
#include "reflect/BuildInput.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

namespace
{
struct TargetAsset
{
    int32_t Value{ 0 };
};

struct TargetWithLink
{
    vy::Link<TargetAsset> Preview;
};

struct CleanStruct
{
    vy::Ref<TargetAsset> Source;
    vy::BlobRef Data;
    int32_t Count{ 0 };
};

struct StructWithRefToLinkedTarget
{
    vy::Ref<TargetWithLink> Source;
};

struct StructWithDirectLink
{
    vy::Link<TargetAsset> Nav;
};

struct StructWithNestedLink
{
    StructWithDirectLink Nested;
};

struct StructWithVectorLink
{
    std::vector<vy::Link<TargetAsset>> Items;
};

struct StructWithOptionalLink
{
    std::optional<vy::Link<TargetAsset>> MaybeLink;
};

struct StructWithVariantLink
{
    std::variant<CleanStruct, StructWithDirectLink> Choice;
};

struct StructWithCleanVariant
{
    std::variant<CleanStruct, TargetAsset> Choice;
};
} // namespace

namespace foundation::reflect
{
template<>
struct Describe<TargetAsset>
{
    static constexpr std::string_view Name = "test.TargetAsset";
    static constexpr std::tuple Fields
    {
        Field<TargetAsset, int32_t>{ "Value", &TargetAsset::Value, {} },
    };
};

template<>
struct Describe<TargetWithLink>
{
    static constexpr std::string_view Name = "test.TargetWithLink";
    static constexpr std::tuple Fields
    {
        Field<TargetWithLink, vy::Link<TargetAsset>>{ "Preview", &TargetWithLink::Preview, {} },
    };
};

template<>
struct Describe<CleanStruct>
{
    static constexpr std::string_view Name = "test.CleanStruct";
    static constexpr std::tuple Fields
    {
        Field<CleanStruct, vy::Ref<TargetAsset>>{ "Source", &CleanStruct::Source, {} },
        Field<CleanStruct, vy::BlobRef>{ "Data", &CleanStruct::Data, {} },
        Field<CleanStruct, int32_t>{ "Count", &CleanStruct::Count, {} },
    };
};

template<>
struct Describe<StructWithRefToLinkedTarget>
{
    static constexpr std::string_view Name = "test.StructWithRefToLinkedTarget";
    static constexpr std::tuple Fields
    {
        Field<StructWithRefToLinkedTarget, vy::Ref<TargetWithLink>>{
            "Source", &StructWithRefToLinkedTarget::Source, {}
        },
    };
};

template<>
struct Describe<StructWithDirectLink>
{
    static constexpr std::string_view Name = "test.StructWithDirectLink";
    static constexpr std::tuple Fields
    {
        Field<StructWithDirectLink, vy::Link<TargetAsset>>{ "Nav", &StructWithDirectLink::Nav, {} },
    };
};

template<>
struct Describe<StructWithNestedLink>
{
    static constexpr std::string_view Name = "test.StructWithNestedLink";
    static constexpr std::tuple Fields
    {
        Field<StructWithNestedLink, StructWithDirectLink>{ "Nested", &StructWithNestedLink::Nested, {} },
    };
};

template<>
struct Describe<StructWithVectorLink>
{
    static constexpr std::string_view Name = "test.StructWithVectorLink";
    static constexpr std::tuple Fields
    {
        Field<StructWithVectorLink, std::vector<vy::Link<TargetAsset>>>{
            "Items", &StructWithVectorLink::Items, {}
        },
    };
};

template<>
struct Describe<StructWithOptionalLink>
{
    static constexpr std::string_view Name = "test.StructWithOptionalLink";
    static constexpr std::tuple Fields
    {
        Field<StructWithOptionalLink, std::optional<vy::Link<TargetAsset>>>{
            "MaybeLink", &StructWithOptionalLink::MaybeLink, {}
        },
    };
};

template<>
struct Describe<StructWithVariantLink>
{
    static constexpr std::string_view Name = "test.StructWithVariantLink";
    static constexpr std::tuple Fields
    {
        Field<StructWithVariantLink, std::variant<CleanStruct, StructWithDirectLink>>{
            "Choice", &StructWithVariantLink::Choice, {}
        },
    };
};

template<>
struct Describe<StructWithCleanVariant>
{
    static constexpr std::string_view Name = "test.StructWithCleanVariant";
    static constexpr std::tuple Fields
    {
        Field<StructWithCleanVariant, std::variant<CleanStruct, TargetAsset>>{
            "Choice", &StructWithCleanVariant::Choice, {}
        },
    };
};
} // namespace foundation::reflect

// Compile-time checks for Ref/Link traits and ContainsLink.
static_assert(vy::IsRefV<vy::Ref<TargetAsset>>);
static_assert(!vy::IsRefV<vy::Link<TargetAsset>>);
static_assert(vy::IsLinkV<vy::Link<TargetAsset>>);
static_assert(!vy::IsLinkV<vy::Ref<TargetAsset>>);
static_assert(vy::IsBlobRefV<vy::BlobRef>);
static_assert(std::same_as<vy::RefTargetT<vy::Ref<TargetAsset>>, TargetAsset>);
static_assert(std::same_as<vy::RefTargetT<vy::Link<TargetAsset>>, TargetAsset>);

static_assert(!vy::ContainsLink<int32_t>());
static_assert(!vy::ContainsLink<CleanStruct>());
static_assert(!vy::ContainsLink<StructWithRefToLinkedTarget>());
static_assert(!vy::ContainsLink<StructWithCleanVariant>());
static_assert(vy::ContainsLink<vy::Link<TargetAsset>>());
static_assert(vy::ContainsLink<StructWithDirectLink>());
static_assert(vy::ContainsLink<StructWithNestedLink>());
static_assert(vy::ContainsLink<StructWithVectorLink>());
static_assert(vy::ContainsLink<StructWithOptionalLink>());
static_assert(vy::ContainsLink<StructWithVariantLink>());

// Kinds of the content compiler refuse Ref and Link, and accept content digests.
static_assert(foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<vy::AssetId>()));
static_assert(foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<CleanStruct>()));
static_assert(foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<StructWithVectorLink>()));
static_assert(!foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<vy::BlobRef>()));

static_assert(foundation::reflect::SchemaHash<CleanStruct>() != 0);
static_assert(foundation::reflect::SchemaHash<TargetWithLink>() != 0);

TEST(VerityIdsTest, GenerateAssetIdProducesUniqueValidUuidV4)
{
    foundation::DenseHashMap<vy::AssetId, int32_t, vy::AssetIdHasher> seen;
    seen.reserve(1000);

    for (int32_t index = 0; index < 1000; ++index)
    {
        const vy::AssetId id = vy::GenerateAssetId();
        ASSERT_TRUE(id.IsValid());

        const std::string text = id.ToUuidString();
        ASSERT_EQ(text.size(), 36u);
        EXPECT_EQ(text[8], '-');
        EXPECT_EQ(text[13], '-');
        EXPECT_EQ(text[18], '-');
        EXPECT_EQ(text[23], '-');
        // RFC 4122 version 4 nibble.
        EXPECT_EQ(text[14], '4');
        // RFC 4122 variant 10xx nibble.
        const char variant = text[19];
        EXPECT_TRUE(variant == '8' || variant == '9' || variant == 'a' || variant == 'b')
            << "Unexpected variant nibble: " << variant;

        EXPECT_EQ(text.substr(0, 6), id.ShortHex());

        const std::optional<vy::AssetId> parsed = vy::ParseAssetId(text);
        ASSERT_TRUE(parsed.has_value());
        EXPECT_EQ(*parsed, id);

        const auto [iter, inserted] = seen.try_emplace(id, index);
        EXPECT_TRUE(inserted) << "Duplicate AssetId generated at index " << index;
    }
}

TEST(VerityIdsTest, ParseAssetIdAcceptsUppercaseAndRejectsMalformed)
{
    const std::optional<vy::AssetId> upper =
        vy::ParseAssetId("3F9A1C52-8D0E-4A77-B1D2-6C4F0E9A2B11");
    ASSERT_TRUE(upper.has_value());
    EXPECT_EQ(upper->ToUuidString(), "3f9a1c52-8d0e-4a77-b1d2-6c4f0e9a2b11");
    EXPECT_EQ(upper->ShortHex(), "3f9a1c");

    EXPECT_FALSE(vy::ParseAssetId("").has_value());
    EXPECT_FALSE(vy::ParseAssetId("3f9a1c528d0e4a77b1d26c4f0e9a2b11").has_value());
    EXPECT_FALSE(vy::ParseAssetId("3f9a1c52-8d0e-4a77-b1d2-6c4f0e9a2b1").has_value());
    EXPECT_FALSE(vy::ParseAssetId("3f9a1c52-8d0e-4a77-b1d2-6c4f0e9a2b110").has_value());
    EXPECT_FALSE(vy::ParseAssetId("3f9a1c52_8d0e-4a77-b1d2-6c4f0e9a2b11").has_value());
    EXPECT_FALSE(vy::ParseAssetId("3f9a1c52-8d0e-4a77-b1d2-6c4f0e9a2b1g").has_value());

    const vy::AssetId invalid{};
    EXPECT_FALSE(invalid.IsValid());
}

TEST(VerityIdsTest, BlobDigestHexRoundTripAndValidation)
{
    const vy::BlobDigest empty{};
    EXPECT_FALSE(empty.IsValid());

    constexpr std::string_view k_Hex =
        "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262";
    const std::optional<vy::BlobDigest> parsed = vy::ParseBlobDigest(k_Hex);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_TRUE(parsed->IsValid());
    EXPECT_EQ(parsed->ToHex(), k_Hex);

    EXPECT_FALSE(vy::ParseBlobDigest("").has_value());
    EXPECT_FALSE(vy::ParseBlobDigest("af1349b9").has_value());
    EXPECT_FALSE(vy::ParseBlobDigest(std::string(64, 'z')).has_value());
}

TEST(VerityIdsTest, MakeAssetFileNameSanitizesSlug)
{
    const std::optional<vy::AssetId> id =
        vy::ParseAssetId("3f9a1c52-8d0e-4a77-b1d2-6c4f0e9a2b11");
    ASSERT_TRUE(id.has_value());

    EXPECT_EQ(vy::MakeAssetFileName("Foam Texture__Graph!", *id, "noise"),
              "foam-texture-graph.3f9a1c.noise.vy.json");
    EXPECT_EQ(vy::MakeAssetFileName("!!!", *id, "seastate"),
              "asset.3f9a1c.seastate.vy.json");
}

TEST(VerityIdsTest, HashersWorkInDenseHashMap)
{
    foundation::DenseHashMap<vy::ObjectId, int32_t, vy::ObjectIdHasher> objects;
    objects.emplace(vy::ObjectId{ 1 }, 10);
    objects.emplace(vy::ObjectId{ 2 }, 20);
    EXPECT_EQ(objects.at(vy::ObjectId{ 2 }), 20);

    const std::optional<vy::BlobDigest> digest =
        vy::ParseBlobDigest("af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262");
    ASSERT_TRUE(digest.has_value());
    foundation::DenseHashMap<vy::BlobDigest, int64_t, vy::BlobDigestHasher> blobs;
    blobs.emplace(*digest, 42);
    EXPECT_EQ(blobs.at(*digest), 42);
}

TEST(VerityIdsTest, ReflectedRefsMatchRuntimeSchemaHash)
{
    const uint64_t compileHash = foundation::reflect::SchemaHash<CleanStruct>();
    const uint64_t runtimeHash =
        foundation::reflect::SchemaHashOf(foundation::reflect::GetTypeInfo<CleanStruct>());
    EXPECT_EQ(compileHash, runtimeHash);
}

TEST(VerityIdsTest, RefAndLinkIncludeTargetTypeNameInSchemaHash)
{
    struct OwnerRefA
    {
        vy::Ref<TargetAsset> Target;
    };

    struct OwnerRefB
    {
        vy::Ref<TargetWithLink> Target;
    };

    EXPECT_EQ(foundation::reflect::GetTypeInfo<vy::Ref<TargetAsset>>().Name, "vy.Ref<test.TargetAsset>");
    EXPECT_EQ(foundation::reflect::GetTypeInfo<vy::Link<TargetAsset>>().Name, "vy.Link<test.TargetAsset>");
    EXPECT_EQ(foundation::reflect::GetTypeInfo<vy::Ref<void>>().Name, "vy.Ref<void>");

    const uint64_t hashA = foundation::reflect::SchemaHashOf(
        foundation::reflect::GetTypeInfo<vy::Ref<TargetAsset>>());
    const uint64_t hashB = foundation::reflect::SchemaHashOf(
        foundation::reflect::GetTypeInfo<vy::Ref<TargetWithLink>>());
    EXPECT_NE(hashA, hashB);

    const uint64_t refHash = foundation::reflect::SchemaHash<vy::Ref<TargetAsset>>();
    const uint64_t linkHash = foundation::reflect::SchemaHash<vy::Link<TargetAsset>>();
    EXPECT_NE(refHash, linkHash);

    (void)sizeof(OwnerRefA);
    (void)sizeof(OwnerRefB);
}
