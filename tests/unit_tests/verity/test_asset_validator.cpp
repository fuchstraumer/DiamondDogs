#include "verity/AssetValidator.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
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
