#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/TypeRegistry.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <string>
#include <tuple>

namespace
{
struct SampleAssetV1
{
    int32_t Seed{ 0 };
    std::string Label;
};

struct SampleAssetV3
{
    int32_t Seed{ 0 };
    float Scale{ 1.0f };
};

bool MigrateStep(std::string& json_data, std::string& error_message)
{
    (void)json_data;
    (void)error_message;
    return true;
}
} // namespace

namespace foundation::reflect
{
template<>
struct Describe<SampleAssetV1>
{
    static constexpr std::string_view Name = "test.SampleAssetV1";
    static constexpr std::tuple Fields
    {
        Field<SampleAssetV1, int32_t>{ "Seed", &SampleAssetV1::Seed, {} },
        Field<SampleAssetV1, std::string>{ "Label", &SampleAssetV1::Label, {} },
    };
};

template<>
struct Describe<SampleAssetV3>
{
    static constexpr std::string_view Name = "test.SampleAssetV3";
    static constexpr std::tuple Fields
    {
        Field<SampleAssetV3, int32_t>{ "Seed", &SampleAssetV3::Seed, {} },
        Field<SampleAssetV3, float>{ "Scale", &SampleAssetV3::Scale, {} },
    };
};
} // namespace foundation::reflect

TEST(TypeRegistryTest, RegistersAndLooksUpTypesWithMatchingSchemaHash)
{
    vy::TypeRegistry registry;
    constexpr uint64_t k_HashV1 = foundation::reflect::SchemaHash<SampleAssetV1>();
    constexpr uint64_t k_HashV3 = foundation::reflect::SchemaHash<SampleAssetV3>();

    const vy::RegisterResult first = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.SampleV1",
        .ShortType = "sv1",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    ASSERT_TRUE(first.Succeeded()) << first.Message;

    // Pass migrations out of order to verify sorting and continuity check.
    const vy::RegisterResult second = registry.Register<SampleAssetV3, k_HashV3>(vy::TypeRegistrationSpec
    {
        .Name = "test.SampleV3",
        .ShortType = "sv3",
        .SchemaVersion = 3,
        .Storage = vy::StorageKind::Container,
        .Migrations =
        {
            vy::JsonMigrationStep{ .FromVersion = 2, .ToVersion = 3, .Migrate = &MigrateStep },
            vy::JsonMigrationStep{ .FromVersion = 1, .ToVersion = 2, .Migrate = &MigrateStep },
        },
        .Validator = nullptr,
    });
    ASSERT_TRUE(second.Succeeded()) << second.Message;

    ASSERT_EQ(registry.Types().size(), 2u);
    EXPECT_EQ(registry.FindByName("test.Missing"), nullptr);

    const vy::RegisteredType* found = registry.FindByName("test.SampleV1");
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->ShortType, "sv1");
    EXPECT_EQ(found->SchemaVersion, 1);
    EXPECT_EQ(found->SchemaHash, k_HashV1);
    EXPECT_EQ(found->Storage, vy::StorageKind::Leaf);
    EXPECT_NE(found->TypeInfo, nullptr);

    void* instance = found->CreateValue();
    ASSERT_NE(instance, nullptr);
    found->DestroyValue(instance);
}

TEST(TypeRegistryTest, RejectsDuplicateNameAndInvalidSpecs)
{
    vy::TypeRegistry registry;
    constexpr uint64_t k_HashV1 = foundation::reflect::SchemaHash<SampleAssetV1>();

    const vy::RegisterResult emptyName = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "",
        .ShortType = "sv1",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(emptyName.Code, vy::VerityCode::EmptyTypeName);

    const vy::RegisterResult emptyShort = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.NoShort",
        .ShortType = "",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(emptyShort.Code, vy::VerityCode::EmptyShortType);

    const vy::RegisterResult badStorage = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.BadStorage",
        .ShortType = "bs",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Invalid,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(badStorage.Code, vy::VerityCode::InvalidStorageKind);

    const vy::RegisterResult badVersion = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.BadVersion",
        .ShortType = "bv",
        .SchemaVersion = 0,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(badVersion.Code, vy::VerityCode::InvalidSchemaVersion);

    const vy::RegisterResult firstDup = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.Dup",
        .ShortType = "dup",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    ASSERT_TRUE(firstDup.Succeeded());

    const vy::RegisterResult secondDup = registry.Register<SampleAssetV1, k_HashV1>(vy::TypeRegistrationSpec
    {
        .Name = "test.Dup",
        .ShortType = "dup",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(secondDup.Code, vy::VerityCode::DuplicateTypeName);
}

TEST(TypeRegistryTest, RejectsInvalidMigrationChainsAndFrozenRegistrations)
{
    vy::TypeRegistry registry;
    constexpr uint64_t k_HashV3 = foundation::reflect::SchemaHash<SampleAssetV3>();

    const vy::RegisterResult missingStep = registry.Register<SampleAssetV3, k_HashV3>(vy::TypeRegistrationSpec
    {
        .Name = "test.MissingStep",
        .ShortType = "ms",
        .SchemaVersion = 3,
        .Storage = vy::StorageKind::Leaf,
        .Migrations =
        {
            vy::JsonMigrationStep{ .FromVersion = 1, .ToVersion = 2, .Migrate = &MigrateStep },
        },
        .Validator = nullptr,
    });
    EXPECT_EQ(missingStep.Code, vy::VerityCode::InvalidMigrationChain);

    const vy::RegisterResult gapped = registry.Register<SampleAssetV3, k_HashV3>(vy::TypeRegistrationSpec
    {
        .Name = "test.Gapped",
        .ShortType = "gap",
        .SchemaVersion = 3,
        .Storage = vy::StorageKind::Leaf,
        .Migrations =
        {
            vy::JsonMigrationStep{ .FromVersion = 1, .ToVersion = 3, .Migrate = &MigrateStep },
            vy::JsonMigrationStep{ .FromVersion = 2, .ToVersion = 3, .Migrate = &MigrateStep },
        },
        .Validator = nullptr,
    });
    EXPECT_EQ(gapped.Code, vy::VerityCode::InvalidMigrationChain);

    const vy::RegisterResult nullFn = registry.Register<SampleAssetV3, k_HashV3>(vy::TypeRegistrationSpec
    {
        .Name = "test.NullFn",
        .ShortType = "nfn",
        .SchemaVersion = 2,
        .Storage = vy::StorageKind::Leaf,
        .Migrations =
        {
            vy::JsonMigrationStep{ .FromVersion = 1, .ToVersion = 2, .Migrate = nullptr },
        },
        .Validator = nullptr,
    });
    EXPECT_EQ(nullFn.Code, vy::VerityCode::InvalidMigrationChain);

    EXPECT_FALSE(registry.IsFrozen());
    registry.Freeze();
    EXPECT_TRUE(registry.IsFrozen());

    const vy::RegisterResult afterFreeze = registry.Register<SampleAssetV3, k_HashV3>(vy::TypeRegistrationSpec
    {
        .Name = "test.AfterFreeze",
        .ShortType = "af",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_EQ(afterFreeze.Code, vy::VerityCode::RegistryFrozen);
}
