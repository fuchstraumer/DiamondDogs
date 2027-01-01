#include "verity/AssetValidator.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <vector>

namespace validatortest
{
struct Orbit
{
    float Obliquity{ 0.0f };
};

struct Planet
{
    validatortest::Orbit Orbit;
    int32_t Count{ 0 };
};

struct Item
{
    double Weight{ 0.0 };
};

struct Bag
{
    std::vector<Item> Items;
};
} // namespace validatortest

namespace foundation::reflect
{
template<>
struct Describe<validatortest::Orbit>
{
    using T = validatortest::Orbit;

    static constexpr std::string_view Name = "validatortest.Orbit";
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "Obliquity", &T::Obliquity, FieldMetadata{ .Range = FieldRange{ 0.0, 90.0 } } },
    };
};

template<>
struct Describe<validatortest::Planet>
{
    using T = validatortest::Planet;

    static constexpr std::string_view Name = "validatortest.Planet";
    static constexpr std::tuple Fields
    {
        Field<T, validatortest::Orbit>{ "Orbit", &T::Orbit },
        Field<T, int32_t>{ "Count", &T::Count, FieldMetadata{ .Range = FieldRange{ 1.0, 10.0 } } },
    };
};

template<>
struct Describe<validatortest::Item>
{
    using T = validatortest::Item;

    static constexpr std::string_view Name = "validatortest.Item";
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "Weight", &T::Weight, FieldMetadata{ .Range = FieldRange{ 0.0, k_NoLimit } } },
    };
};

template<>
struct Describe<validatortest::Bag>
{
    using T = validatortest::Bag;

    static constexpr std::string_view Name = "validatortest.Bag";
    static constexpr std::tuple Fields
    {
        Field<T, std::vector<validatortest::Item>>{ "Items", &T::Items },
    };
};
} // namespace foundation::reflect

namespace
{
vy::AssetId MakeId(uint64_t low)
{
    vy::AssetId id;
    id.High = 1;
    id.Low = low;
    return id;
}

vy::ProjectAssetEntry MakeEntry(uint64_t low, std::string type, std::string logical_path)
{
    vy::ProjectAssetEntry entry;
    entry.LogicalPath = std::move(logical_path);
    entry.DiskPath = "disk/" + entry.LogicalPath;
    entry.Document.Header.Id = MakeId(low);
    entry.Document.Header.Type = std::move(type);
    return entry;
}

vy::AssetRefRecord MakeRef(uint64_t target_low, std::string expected_type, std::string path_hint)
{
    vy::AssetRefRecord ref;
    ref.FieldPath = "Target";
    ref.TargetId = MakeId(target_low);
    ref.ExpectedType = std::move(expected_type);
    ref.PathHint = std::move(path_hint);
    return ref;
}

int CountCode(const std::vector<vy::VerityDiagnostic>& diagnostics, vy::VerityCode code)
{
    int count = 0;

    for (const vy::VerityDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.Code == code)
        {
            ++count;
        }
    }

    return count;
}

const vy::VerityDiagnostic* FindCode(const std::vector<vy::VerityDiagnostic>& diagnostics, vy::VerityCode code)
{
    for (const vy::VerityDiagnostic& diagnostic : diagnostics)
    {
        if (diagnostic.Code == code)
        {
            return &diagnostic;
        }
    }

    return nullptr;
}

vy::ValidationResult Validate(std::vector<vy::ProjectAssetEntry>& entries, const vy::BlobStore* store)
{
    const vy::TypeRegistry registry;
    return vy::ValidateProject(std::span<vy::ProjectAssetEntry>{ entries }, registry, store);
}
} // namespace

TEST(AssetValidatorTypedTest, ValidValuePasses)
{
    validatortest::Planet planet;
    planet.Orbit.Obliquity = 23.0f;
    planet.Count = 3;
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Planet>(), &planet, diagnostics);
    EXPECT_TRUE(diagnostics.empty());
}

TEST(AssetValidatorTypedTest, OutOfRangeFloatHasExactPath)
{
    validatortest::Planet planet;
    planet.Orbit.Obliquity = 120.0f;
    planet.Count = 3;
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Planet>(), &planet, diagnostics);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(diagnostics[0].Severity, vy::DiagnosticSeverity::Error);
    EXPECT_EQ(diagnostics[0].Path, "Orbit.Obliquity");
}

TEST(AssetValidatorTypedTest, OutOfRangeIntegerIsReported)
{
    validatortest::Planet planet;
    planet.Orbit.Obliquity = 10.0f;
    planet.Count = 11;
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Planet>(), &planet, diagnostics);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(diagnostics[0].Path, "Count");
}

TEST(AssetValidatorTypedTest, NaNOnRangedFieldIsNonFinite)
{
    validatortest::Planet planet;
    planet.Orbit.Obliquity = std::numeric_limits<float>::quiet_NaN();
    planet.Count = 3;
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Planet>(), &planet, diagnostics);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, vy::VerityCode::NonFiniteNumber);
    EXPECT_EQ(diagnostics[0].Path, "Orbit.Obliquity");
}

TEST(AssetValidatorTypedTest, SequenceElementPathIsIndexed)
{
    validatortest::Bag bag;
    bag.Items.resize(3);
    bag.Items[0].Weight = 1.0;
    bag.Items[1].Weight = 2.0;
    bag.Items[2].Weight = -5.0;
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Bag>(), &bag, diagnostics);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_EQ(diagnostics[0].Path, "Items[2].Weight");
}

TEST(AssetValidatorTypedTest, InfinityIsNonFinite)
{
    validatortest::Bag bag;
    bag.Items.resize(2);
    bag.Items[1].Weight = std::numeric_limits<double>::infinity();
    std::vector<vy::VerityDiagnostic> diagnostics;
    vy::ValidateTypedValueErased(foundation::reflect::GetTypeInfo<validatortest::Bag>(), &bag, diagnostics);
    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, vy::VerityCode::NonFiniteNumber);
    EXPECT_EQ(diagnostics[0].Path, "Items[1].Weight");
}

TEST(AssetValidatorProjectTest, CleanProjectHasNoDiagnostics)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "b.vy.json"));
    entries[0].Refs.push_back(MakeRef(2, "Star", "b.vy.json"));
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_TRUE(result.Diagnostics.empty());
    EXPECT_FALSE(result.HasErrors());
}

TEST(AssetValidatorProjectTest, DuplicateAssetIdNamesBothPaths)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(1, "Planet", "b.vy.json"));
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::DuplicateAssetId), 1);
    const vy::VerityDiagnostic* diagnostic = FindCode(result.Diagnostics, vy::VerityCode::DuplicateAssetId);
    ASSERT_NE(diagnostic, nullptr);
    EXPECT_EQ(diagnostic->Severity, vy::DiagnosticSeverity::Error);
    EXPECT_NE(diagnostic->Message.find("disk/a.vy.json"), std::string::npos);
    EXPECT_NE(diagnostic->Message.find("disk/b.vy.json"), std::string::npos);
}

TEST(AssetValidatorProjectTest, MissingTargetIsError)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries[0].Refs.push_back(MakeRef(99, "", ""));
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::MissingRefTarget), 1);
    EXPECT_TRUE(result.HasErrors());
}

TEST(AssetValidatorProjectTest, WrongExpectedTypeIsError)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "b.vy.json"));
    entries[0].Refs.push_back(MakeRef(2, "Moon", ""));
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::RefTypeMismatch), 1);
    EXPECT_TRUE(result.HasErrors());
}

TEST(AssetValidatorProjectTest, StalePathHintIsWarning)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "b.vy.json"));
    entries[0].Refs.push_back(MakeRef(2, "Star", "old/b.vy.json"));
    const vy::ValidationResult result = Validate(entries, nullptr);
    ASSERT_EQ(result.Diagnostics.size(), 1u);
    EXPECT_EQ(result.Diagnostics[0].Code, vy::VerityCode::StalePathHint);
    EXPECT_EQ(result.Diagnostics[0].Severity, vy::DiagnosticSeverity::Warning);
    EXPECT_FALSE(result.HasErrors());
}

TEST(AssetValidatorProjectTest, PathOnlyRefIsRepaired)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "b.vy.json"));
    vy::AssetRefRecord ref;
    ref.FieldPath = "Target";
    ref.PathHint = "b.vy.json";
    ref.WasPathOnly = true;
    entries[0].Refs.push_back(ref);
    const vy::ValidationResult result = Validate(entries, nullptr);
    ASSERT_EQ(result.Diagnostics.size(), 1u);
    EXPECT_EQ(result.Diagnostics[0].Code, vy::VerityCode::PathOnlyRefRepaired);
    EXPECT_EQ(result.Diagnostics[0].Severity, vy::DiagnosticSeverity::Warning);
    const vy::AssetId repaired = entries[0].Refs[0].TargetId;
    EXPECT_EQ(repaired, MakeId(2));
}

TEST(AssetValidatorProjectTest, PathOnlyRefWithoutMatchIsError)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    vy::AssetRefRecord ref;
    ref.FieldPath = "Target";
    ref.PathHint = "nowhere.vy.json";
    ref.WasPathOnly = true;
    entries[0].Refs.push_back(ref);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::MissingRefTarget), 1);
    EXPECT_FALSE(entries[0].Refs[0].TargetId.IsValid());
}

TEST(AssetValidatorProjectTest, PathOnlyRefAmbiguousIsError)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "same.vy.json"));
    entries.push_back(MakeEntry(3, "Star", "same.vy.json"));
    vy::AssetRefRecord ref;
    ref.FieldPath = "Target";
    ref.PathHint = "same.vy.json";
    ref.WasPathOnly = true;
    entries[0].Refs.push_back(ref);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::MissingRefTarget), 1);
}

TEST(AssetValidatorProjectTest, PrototypeCycleOfTwoIsReportedOnce)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Planet", "b.vy.json"));
    entries[0].Document.Header.Prototype = MakeId(2);
    entries[1].Document.Header.Prototype = MakeId(1);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::PrototypeCycle), 1);
}

TEST(AssetValidatorProjectTest, PrototypeSelfCycle)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries[0].Document.Header.Prototype = MakeId(1);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::PrototypeCycle), 1);
}

TEST(AssetValidatorProjectTest, PrototypeMissingAndWrongType)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "b.vy.json"));
    entries.push_back(MakeEntry(3, "Planet", "c.vy.json"));
    entries[0].Document.Header.Prototype = MakeId(2);
    entries[2].Document.Header.Prototype = MakeId(77);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::RefTypeMismatch), 1);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::MissingRefTarget), 1);
}

TEST(AssetValidatorProjectTest, ContainerCycle)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries.push_back(MakeEntry(2, "Planet", "b.vy.json"));
    entries[0].Document.Header.ContainerId = MakeId(2);
    entries[1].Document.Header.ContainerId = MakeId(1);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::ContainerCycle), 1);
}

TEST(AssetValidatorProjectTest, ContainerMissing)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
    entries[0].Document.Header.ContainerId = MakeId(55);
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::MissingRefTarget), 1);
}

TEST(AssetValidatorProjectTest, MissingBlobIsError)
{
    const vy::AssetId unique = vy::GenerateAssetId();
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / ("vy_validator_test_" + unique.ShortHex());
    std::filesystem::create_directories(root);
    {
        const vy::BlobStore store{ root };
        std::vector<vy::ProjectAssetEntry> entries;
        entries.push_back(MakeEntry(1, "Planet", "a.vy.json"));
        vy::BlobRef blob;
        blob.Digest.Bytes[0] = 7;
        blob.SizeBytes = 4;
        entries[0].Blobs.push_back(blob);
        const vy::ValidationResult withStore = Validate(entries, &store);
        EXPECT_EQ(CountCode(withStore.Diagnostics, vy::VerityCode::BlobNotFound), 1);
        const vy::ValidationResult withoutStore = Validate(entries, nullptr);
        EXPECT_TRUE(withoutStore.Diagnostics.empty());
    }
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST(AssetValidatorProjectTest, RefToDuplicateIdReportsDuplicateAssetId)
{
    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Planet", "disk/a.vy.json"));
    entries.push_back(MakeEntry(1, "Planet", "disk/b.vy.json"));
    entries.push_back(MakeEntry(2, "Star", "disk/c.vy.json"));
    entries[2].Refs.push_back(MakeRef(1, "Planet", ""));
    const vy::ValidationResult result = Validate(entries, nullptr);
    EXPECT_EQ(CountCode(result.Diagnostics, vy::VerityCode::DuplicateAssetId), 2);
    EXPECT_TRUE(result.HasErrors());
}

TEST(AssetValidatorProjectTest, ContainerPrototypeAndNonContainerTargetAreRejected)
{
    vy::TypeRegistry registry;
    constexpr uint64_t k_OrbitHash = foundation::reflect::SchemaHash<validatortest::Orbit>();
    vy::TypeRegistrationSpec containerSpec;
    containerSpec.Name = "Folder";
    containerSpec.ShortType = "fld";
    containerSpec.SchemaVersion = 1;
    containerSpec.Storage = vy::StorageKind::Container;
    const vy::RegisterResult containerReg = registry.Register<validatortest::Orbit, k_OrbitHash>(containerSpec);
    ASSERT_TRUE(containerReg.Succeeded());

    vy::TypeRegistrationSpec leafSpec;
    leafSpec.Name = "Planet";
    leafSpec.ShortType = "pln";
    leafSpec.SchemaVersion = 1;
    leafSpec.Storage = vy::StorageKind::Leaf;
    const vy::RegisterResult leafReg = registry.Register<validatortest::Orbit, k_OrbitHash>(leafSpec);
    ASSERT_TRUE(leafReg.Succeeded());
    registry.Freeze();

    std::vector<vy::ProjectAssetEntry> entries;
    entries.push_back(MakeEntry(1, "Folder", "folder_a.vy.json"));
    entries.push_back(MakeEntry(2, "Folder", "folder_b.vy.json"));
    entries.push_back(MakeEntry(3, "Planet", "planet.vy.json"));
    entries[0].Document.Header.Prototype = MakeId(2);
    entries[2].Document.Header.ContainerId = MakeId(1);
    const vy::ValidationResult validContainer = vy::ValidateProject(entries, registry, nullptr);
    EXPECT_EQ(CountCode(validContainer.Diagnostics, vy::VerityCode::InvalidStorageKind), 1);
    EXPECT_EQ(CountCode(validContainer.Diagnostics, vy::VerityCode::RefTypeMismatch), 0);

    entries[2].Document.Header.ContainerId = MakeId(3);
    const vy::ValidationResult badContainer = vy::ValidateProject(entries, registry, nullptr);
    EXPECT_EQ(CountCode(badContainer.Diagnostics, vy::VerityCode::RefTypeMismatch), 1);
}

TEST(AssetValidatorProjectTest, ValidateSnapshotDeltaMatchesValidateProjectAcrossRandomEdits)
{
    vy::TypeRegistry registry;
    constexpr uint64_t k_OrbitHash = foundation::reflect::SchemaHash<validatortest::Orbit>();

    vy::TypeRegistrationSpec folderSpec;
    folderSpec.Name = "Folder";
    folderSpec.ShortType = "fld";
    folderSpec.SchemaVersion = 1;
    folderSpec.Storage = vy::StorageKind::Container;
    ASSERT_TRUE((registry.Register<validatortest::Orbit, k_OrbitHash>(folderSpec).Succeeded()));

    vy::TypeRegistrationSpec planetSpec;
    planetSpec.Name = "Planet";
    planetSpec.ShortType = "pln";
    planetSpec.SchemaVersion = 1;
    planetSpec.Storage = vy::StorageKind::Leaf;
    ASSERT_TRUE((registry.Register<validatortest::Orbit, k_OrbitHash>(planetSpec).Succeeded()));

    vy::TypeRegistrationSpec starSpec;
    starSpec.Name = "Star";
    starSpec.ShortType = "str";
    starSpec.SchemaVersion = 1;
    starSpec.Storage = vy::StorageKind::Leaf;
    ASSERT_TRUE((registry.Register<validatortest::Orbit, k_OrbitHash>(starSpec).Succeeded()));
    registry.Freeze();

    auto makeSnapshotAsset = [](uint64_t low,
                                const std::string& type,
                                const std::string& logical_path) -> std::unique_ptr<vy::AssetSnapshot>
    {
        auto asset = std::make_unique<vy::AssetSnapshot>();
        asset->LogicalPath = logical_path;
        asset->DiskPath = "disk/" + logical_path;
        asset->Document.Header.Id = MakeId(low);
        asset->Document.Header.Type = type;
        asset->Document.Header.FormatVersion = 1;
        asset->Document.Header.SchemaVersion = 1;
        return asset;
    };

    auto countByCode = [](const std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        std::map<vy::VerityCode, int32_t> counts;

        for (const vy::VerityDiagnostic& diag : diagnostics)
        {
            ++counts[diag.Code];
        }

        return counts;
    };

    std::mt19937 rng{ 0xD1A304Du };
    const std::string types[3] = { "Planet", "Star", "Folder" };

    std::vector<std::unique_ptr<vy::AssetSnapshot>> owned;
    vy::Snapshot snapshot;

    // Seed a valid initial project of 12 assets (3 folders, 9 leaves).
    for (uint64_t i = 1; i <= 12; ++i)
    {
        const std::string type = i <= 3 ? "Folder" : (i % 2 == 0 ? "Planet" : "Star");
        auto asset = makeSnapshotAsset(i, type, "a/asset_" + std::to_string(i));

        if (i > 3)
        {
            asset->Document.Header.ContainerId = MakeId((i % 3) + 1);
            vy::AssetRefRecord ref;
            ref.FieldPath = "Link";
            ref.TargetId = MakeId(((i - 1) % 3) + 4);
            ref.PathHint = "a/asset_" + std::to_string(((i - 1) % 3) + 4);
            asset->Refs.push_back(std::move(ref));
        }

        owned.push_back(std::move(asset));
        snapshot.Assets[MakeId(i)] = owned.back().get();
    }

    snapshot.RebuildDependentMaps();

    uint64_t nextId = 13;

    // Perform 80 random single-asset mutations and verify ValidateSnapshotDelta matches ValidateProject
    // whenever starting from a clean project, or at minimum catches every new error/warning caused by the edit.
    for (int32_t step = 0; step < 80; ++step)
    {
        vy::Snapshot next = snapshot;
        std::vector<std::unique_ptr<vy::AssetSnapshot>> stepOwned;
        std::vector<vy::AssetId> modifiedIds;
        std::vector<vy::AssetId> deletedIds;

        std::vector<vy::AssetId> liveIds;

        for (const auto& [id, ptr] : snapshot.Assets)
        {
            if (ptr != nullptr)
            {
                liveIds.push_back(id);
            }
        }

        std::ranges::sort(liveIds);
        const int32_t action = static_cast<int32_t>(rng() % 6u);

        if (action == 0 || liveIds.size() < 4)
        {
            // Create a new asset with optional ref / proto / container.
            const uint64_t newLow = nextId++;
            const std::string& type = types[rng() % 3u];
            auto asset = makeSnapshotAsset(newLow, type, "created/item_" + std::to_string(newLow));

            if (!liveIds.empty() && (rng() % 2u) == 0)
            {
                const vy::AssetId target = liveIds[rng() % liveIds.size()];
                vy::AssetRefRecord ref;
                ref.FieldPath = "Ref";
                ref.TargetId = target;
                ref.PathHint = next.Find(target)->LogicalPath;
                asset->Refs.push_back(std::move(ref));
            }

            if (type != "Folder" && !liveIds.empty() && (rng() % 3u) == 0)
            {
                asset->Document.Header.Prototype = liveIds[rng() % liveIds.size()];
            }

            vy::AssetSnapshot* ptr = asset.get();
            stepOwned.push_back(std::move(asset));
            next.Assets[ptr->Document.Header.Id] = ptr;
            next.AddDependentEdges(*ptr);
            modifiedIds.push_back(ptr->Document.Header.Id);
        }
        else if (action == 1)
        {
            // Delete an existing asset.
            const vy::AssetId target = liveIds[rng() % liveIds.size()];
            const vy::AssetSnapshot* oldPtr = next.Find(target);
            next.RemoveDependentEdges(*oldPtr);
            next.Assets.erase(target);
            deletedIds.push_back(target);
        }
        else if (action == 2)
        {
            // Move an existing asset (may trigger StalePathHint on reverse ref dependents).
            const vy::AssetId target = liveIds[rng() % liveIds.size()];
            auto clone = std::make_unique<vy::AssetSnapshot>(*next.Find(target));
            next.RemoveDependentEdges(*next.Find(target));
            clone->LogicalPath = "moved/step_" + std::to_string(step);
            clone->DiskPath = "disk/" + clone->LogicalPath;
            vy::AssetSnapshot* ptr = clone.get();
            stepOwned.push_back(std::move(clone));
            next.Assets[target] = ptr;
            next.AddDependentEdges(*ptr);
            modifiedIds.push_back(target);
        }
        else if (action == 3)
        {
            // Change ContainerId (may trigger ContainerCycle, MissingRefTarget, or RefTypeMismatch).
            const vy::AssetId target = liveIds[rng() % liveIds.size()];
            auto clone = std::make_unique<vy::AssetSnapshot>(*next.Find(target));
            next.RemoveDependentEdges(*next.Find(target));

            if ((rng() % 4u) == 0)
            {
                clone->Document.Header.ContainerId = vy::AssetId{};
            }
            else
            {
                clone->Document.Header.ContainerId = liveIds[rng() % liveIds.size()];
            }

            vy::AssetSnapshot* ptr = clone.get();
            stepOwned.push_back(std::move(clone));
            next.Assets[target] = ptr;
            next.AddDependentEdges(*ptr);
            modifiedIds.push_back(target);
        }
        else if (action == 4)
        {
            // Change Prototype (may trigger PrototypeCycle, RefTypeMismatch, or InvalidStorageKind).
            const vy::AssetId target = liveIds[rng() % liveIds.size()];
            auto clone = std::make_unique<vy::AssetSnapshot>(*next.Find(target));
            next.RemoveDependentEdges(*next.Find(target));

            if ((rng() % 3u) == 0)
            {
                clone->Document.Header.Prototype = std::nullopt;
            }
            else
            {
                clone->Document.Header.Prototype = liveIds[rng() % liveIds.size()];
            }

            vy::AssetSnapshot* ptr = clone.get();
            stepOwned.push_back(std::move(clone));
            next.Assets[target] = ptr;
            next.AddDependentEdges(*ptr);
            modifiedIds.push_back(target);
        }
        else
        {
            // Edit Refs (add/replace/remove a ref, including stale hints and missing targets).
            const vy::AssetId target = liveIds[rng() % liveIds.size()];
            auto clone = std::make_unique<vy::AssetSnapshot>(*next.Find(target));
            next.RemoveDependentEdges(*next.Find(target));
            clone->Refs.clear();

            if ((rng() % 4u) != 0)
            {
                vy::AssetRefRecord ref;
                ref.FieldPath = "Link";
                const vy::AssetId refTarget = (rng() % 5u) == 0 ? MakeId(9999) : liveIds[rng() % liveIds.size()];
                ref.TargetId = refTarget;
                const vy::AssetSnapshot* tPtr = next.Find(refTarget);
                ref.PathHint = tPtr != nullptr ? ((rng() % 3u) == 0 ? "stale/path" : tPtr->LogicalPath) : "";
                ref.ExpectedType = (rng() % 4u) == 0 ? "Planet" : "";
                clone->Refs.push_back(std::move(ref));
            }

            vy::AssetSnapshot* ptr = clone.get();
            stepOwned.push_back(std::move(clone));
            next.Assets[target] = ptr;
            next.AddDependentEdges(*ptr);
            modifiedIds.push_back(target);
        }

        // Compare ValidateSnapshotDelta against full ValidateProject on the edited snapshot.
        std::vector<vy::ProjectAssetEntry> entries;

        for (const vy::AssetSnapshot* ptr : next.ListSortedById())
        {
            vy::ProjectAssetEntry entry;
            entry.LogicalPath = ptr->LogicalPath;
            entry.DiskPath = ptr->DiskPath;
            entry.Document = ptr->Document;
            entry.Refs = ptr->Refs;
            entry.Blobs = ptr->Blobs;
            entries.push_back(std::move(entry));
        }

        const vy::ValidationResult full = vy::ValidateProject(entries, registry, nullptr);
        const vy::ValidationResult delta =
            vy::ValidateSnapshotDelta(next, modifiedIds, deletedIds, registry, nullptr);

        EXPECT_EQ(countByCode(delta.Diagnostics), countByCode(full.Diagnostics))
            << "Mismatch at step " << step << " (action " << action << ")";

        // Do not commit the mutation into the running baseline so the next step starts clean.
        (void)stepOwned;
    }
}
