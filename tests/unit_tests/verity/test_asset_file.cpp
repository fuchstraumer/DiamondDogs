#include <gtest/gtest.h>

#include "content/JsonDecode.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityRefs.hpp"

#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace assettest
{
    struct Target
    {
        int32_t Dummy{ 0 };
    };

    enum class Mode : uint8_t
    {
        Invalid = 0,
        Fast,
        Slow,
    };

    struct Sample
    {
        std::string Label;
        float Gain{ 1.0f };
        double Scale{ 1.0 };
        int32_t Count{ 7 };
        Mode Kind{ Mode::Fast };
        std::vector<int32_t> Values;
        std::optional<std::string> Note;
        vy::Ref<Target> Source;
        vy::Link<Target> Nav;
        vy::BlobRef Blob;
        vy::AssetId Owner;
        vy::ObjectId Object;
    };

    struct Evolving
    {
        int32_t Velocity{ 0 };
        float Drag{ 0.0f };
    };

    struct LinearAlt
    {
        float Slope{ 1.0f };
        int32_t Steps{ 4 };
    };

    struct CurveAlt
    {
        float Power{ 2.0f };
    };

    using ShapeVariant = std::variant<LinearAlt, CurveAlt, Mode>;

    struct VariantHolder
    {
        std::string Name;
        ShapeVariant Shape{ LinearAlt{} };
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<assettest::Target>
    {
        using T = assettest::Target;

        static constexpr std::string_view Name = "assettest.Target";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Dummy", &T::Dummy },
        };
    };

    template<>
    struct Describe<assettest::Mode>
    {
        static constexpr std::string_view Name = "assettest.Mode";
        static constexpr std::array<EnumCase<assettest::Mode>, 3> Cases
        {
            EnumCase<assettest::Mode>{ "Invalid", assettest::Mode::Invalid },
            EnumCase<assettest::Mode>{ "Fast", assettest::Mode::Fast },
            EnumCase<assettest::Mode>{ "Slow", assettest::Mode::Slow },
        };
    };

    template<>
    struct Describe<assettest::Sample>
    {
        using T = assettest::Sample;

        static constexpr std::string_view Name = "assettest.Sample";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Label", &T::Label },
            Field<T, float>{ "Gain", &T::Gain },
            Field<T, double>{ "Scale", &T::Scale },
            Field<T, int32_t>{ "Count", &T::Count },
            Field<T, assettest::Mode>{ "Kind", &T::Kind },
            Field<T, std::vector<int32_t>>{ "Values", &T::Values },
            Field<T, std::optional<std::string>>{ "Note", &T::Note },
            Field<T, vy::Ref<assettest::Target>>{ "Source", &T::Source },
            Field<T, vy::Link<assettest::Target>>{ "Nav", &T::Nav },
            Field<T, vy::BlobRef>{ "Blob", &T::Blob },
            Field<T, vy::AssetId>{ "Owner", &T::Owner },
            Field<T, vy::ObjectId>{ "Object", &T::Object },
        };
    };

    template<>
    struct Describe<assettest::Evolving>
    {
        using T = assettest::Evolving;

        static constexpr std::string_view Name = "assettest.Evolving";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Velocity", &T::Velocity },
            Field<T, float>{ "Drag", &T::Drag },
        };
    };

    template<>
    struct Describe<assettest::LinearAlt>
    {
        using T = assettest::LinearAlt;

        static constexpr std::string_view Name = "assettest.LinearAlt";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Slope", &T::Slope },
            Field<T, int32_t>{ "Steps", &T::Steps },
        };
    };

    template<>
    struct Describe<assettest::CurveAlt>
    {
        using T = assettest::CurveAlt;

        static constexpr std::string_view Name = "assettest.CurveAlt";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Power", &T::Power },
        };
    };

    template<>
    struct Describe<assettest::VariantHolder>
    {
        using T = assettest::VariantHolder;

        static constexpr std::string_view Name = "assettest.VariantHolder";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Name", &T::Name },
            Field<T, assettest::ShapeVariant>{ "Shape", &T::Shape },
        };
    };
}

namespace
{
    constexpr uint64_t k_SampleHash = foundation::reflect::SchemaHash<assettest::Sample>();
    constexpr uint64_t k_EvolvingHash = foundation::reflect::SchemaHash<assettest::Evolving>();

    constexpr std::string_view k_AssetUuid = "0f8fad5b-d9cb-469f-a165-70867728950e";
    constexpr std::string_view k_TargetUuid = "6ba7b810-9dad-41d1-80b4-00c04fd430c8";
    constexpr std::string_view k_OwnerUuid = "7c9e6679-7425-40de-944b-e07fc1f90ae7";
    constexpr std::string_view k_DigestHex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

    // schema 1 stored "Speed". Schema 2 renamed it. Schema 3 added "Drag"
    bool RenameSpeed(std::string& json, std::string& error)
    {
        const size_t position = json.find("\"Speed\"");

        if (position == std::string::npos)
        {
            error = "no Speed field";

            return false;
        }

        json.replace(position, 7u, "\"Velocity\"");

        return true;
    }

    bool AddDrag(std::string& json, std::string& error)
    {
        if (json.empty() || json.front() != '{')
        {
            error = "not an object";

            return false;
        }

        json.insert(1u, "\"Drag\":0.5,");

        return true;
    }

    bool BreakJson(std::string& json, std::string& error)
    {
        static_cast<void>(error);
        json = "{ not json";

        return true;
    }

    [[nodiscard]] vy::AssetId IdOf(std::string_view text)
    {
        return vy::ParseAssetId(text).value_or(vy::AssetId{});
    }

    class AssetFileTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            vy::TypeRegistrationSpec sample;
            sample.Name = "assettest.Sample";
            sample.ShortType = "smp";
            sample.SchemaVersion = 1;
            sample.Storage = vy::StorageKind::Leaf;
            const vy::RegisterResult sample_result = m_Registry.Register<assettest::Sample, k_SampleHash>(sample);
            ASSERT_TRUE(sample_result.Succeeded());

            vy::TypeRegistrationSpec evolving;
            evolving.Name = "assettest.Evolving";
            evolving.ShortType = "evo";
            evolving.SchemaVersion = 3;
            evolving.Storage = vy::StorageKind::Leaf;
            evolving.Migrations.push_back(vy::JsonMigrationStep{ 1, 2, &RenameSpeed });
            evolving.Migrations.push_back(vy::JsonMigrationStep{ 2, 3, &AddDrag });
            const vy::RegisterResult evolving_result =
                m_Registry.Register<assettest::Evolving, k_EvolvingHash>(evolving);
            ASSERT_TRUE(evolving_result.Succeeded());

            vy::TypeRegistrationSpec broken;
            broken.Name = "assettest.Broken";
            broken.ShortType = "brk";
            broken.SchemaVersion = 2;
            broken.Storage = vy::StorageKind::Leaf;
            broken.Migrations.push_back(vy::JsonMigrationStep{ 1, 2, &BreakJson });
            const vy::RegisterResult broken_result = m_Registry.Register<assettest::Evolving, k_EvolvingHash>(broken);
            ASSERT_TRUE(broken_result.Succeeded());

            m_Registry.Freeze();
        }

        [[nodiscard]] static vy::AssetHeader HeaderOf(std::string_view type, int32_t schema)
        {
            vy::AssetHeader header;
            header.Type = std::string{ type };
            header.SchemaVersion = schema;
            header.Id = IdOf(k_AssetUuid);
            header.Name = "Example";
            header.Tags = { "zeta", "alpha", "alpha" };

            return header;
        }

        [[nodiscard]] static assettest::Sample MakeSample()
        {
            assettest::Sample sample;
            sample.Label = "tab\t \"quoted\"";
            sample.Gain = 0.1f;
            sample.Scale = 2.5;
            sample.Count = -3;
            sample.Kind = assettest::Mode::Slow;
            sample.Values = { 3, 1, 2 };
            sample.Note = "hello";
            sample.Source.Id = IdOf(k_TargetUuid);
            sample.Source.PathHint = "ocean/foam";
            sample.Source.Object = vy::ObjectId{ 4 };
            sample.Nav.Id = IdOf(k_TargetUuid);
            sample.Nav.PathHint = "ocean/nav";
            sample.Blob.Digest = vy::ParseBlobDigest(k_DigestHex).value_or(vy::BlobDigest{});
            sample.Blob.SizeBytes = 99;
            sample.Owner = IdOf(k_OwnerUuid);
            sample.Object = vy::ObjectId{ 12 };

            return sample;
        }

        vy::TypeRegistry m_Registry;
    };
}

TEST_F(AssetFileTest, CanonicalRoundTripIsByteIdentical)
{
    const assettest::Sample sample = MakeSample();
    const vy::AssetWriteResult first = vy::WriteTypedAsset(HeaderOf("assettest.Sample", 1), sample, {});

    ASSERT_TRUE(first.Succeeded());
    EXPECT_EQ(first.JsonText.back(), '\n');

    const vy::TypedAssetReadResult<assettest::Sample> read =
        vy::ReadTypedAsset<assettest::Sample>(first.JsonText, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_EQ(read.Value.Label, sample.Label);
    EXPECT_EQ(read.Value.Gain, sample.Gain);
    EXPECT_EQ(read.Value.Count, -3);
    EXPECT_EQ(read.Value.Kind, assettest::Mode::Slow);
    EXPECT_EQ(read.Value.Values, sample.Values);
    EXPECT_EQ(read.Value.Note, sample.Note);
    EXPECT_EQ(read.Value.Source, sample.Source);
    EXPECT_EQ(read.Value.Nav, sample.Nav);
    EXPECT_EQ(read.Value.Blob, sample.Blob);
    EXPECT_EQ(read.Value.Owner, sample.Owner);
    EXPECT_EQ(read.Value.Object, sample.Object);

    const vy::AssetWriteResult second =
        vy::WriteTypedAsset(read.Read.Document.Header, read.Value, read.Read.Document.Links);

    ASSERT_TRUE(second.Succeeded());
    EXPECT_EQ(first.JsonText, second.JsonText);
}

TEST_F(AssetFileTest, HeaderKeysAreInFileOrderAndTagsAreSorted)
{
    const assettest::Sample sample;
    const vy::AssetWriteResult written = vy::WriteTypedAsset(HeaderOf("assettest.Sample", 1), sample, {});

    ASSERT_TRUE(written.Succeeded());

    const std::string& text = written.JsonText;
    const size_t type_at = text.find("\"type\"");
    const size_t schema_at = text.find("\"schema\"");
    const size_t id_at = text.find("\"id\"");
    const size_t tags_at = text.find("\"tags\"");
    const size_t prototype_at = text.find("\"prototype\": null");
    const size_t data_at = text.find("\"data\"");

    EXPECT_EQ(text.find("{\n    \"vy\": 1,\n"), 0u);
    EXPECT_LT(type_at, schema_at);
    EXPECT_LT(schema_at, id_at);
    EXPECT_LT(id_at, tags_at);
    EXPECT_LT(tags_at, prototype_at);
    EXPECT_LT(prototype_at, data_at);
    EXPECT_NE(text.find("\"alpha\",\n        \"zeta\""), std::string::npos);
    EXPECT_EQ(text.find("\"in\""), std::string::npos);
    EXPECT_EQ(text.find("\"sortKey\""), std::string::npos);
    EXPECT_EQ(text.find("\"links\""), std::string::npos);
}

TEST_F(AssetFileTest, DataKeyOrderInTheInputDoesNotChangeTheOutput)
{
    const std::string ordered =
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Count":1,"Label":"a"}})";
    const std::string shuffled =
        R"({"data":{"Label":"a","Count":1},"id":"0f8fad5b-d9cb-469f-a165-70867728950e","schema":1,)"
        R"("type":"assettest.Sample","vy":1})";
    const vy::AssetReadResult left = vy::ReadAssetDocument(ordered, m_Registry);
    const vy::AssetReadResult right = vy::ReadAssetDocument(shuffled, m_Registry);

    ASSERT_TRUE(left.Succeeded());
    ASSERT_TRUE(right.Succeeded());
    EXPECT_EQ(vy::WriteAssetDocument(left.Document).JsonText, vy::WriteAssetDocument(right.Document).JsonText);
}

TEST_F(AssetFileTest, RefLinkAndBlobHaveTheFileShape)
{
    const assettest::Sample sample = MakeSample();
    const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<assettest::Sample>(),
                                                                   &sample);

    ASSERT_TRUE(encoded.Succeeded());
    EXPECT_NE(encoded.DataJson.find(R"("Source":{"ref":{"id":"6ba7b810-9dad-41d1-80b4-00c04fd430c8","object":4,)"
                                    R"("path":"ocean/foam"}})"),
              std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Nav":{"link":{"id":"6ba7b810-9dad-41d1-80b4-00c04fd430c8",)"
                                    R"("path":"ocean/nav"}})"),
              std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Blob":{"blob":{"digest":")" + std::string{ k_DigestHex } + R"(","size":99}})"),
              std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Owner":"7c9e6679-7425-40de-944b-e07fc1f90ae7")"), std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Object":12)"), std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Kind":"Slow")"), std::string::npos);
    EXPECT_NE(encoded.DataJson.find(R"("Gain":0.1,)"), std::string::npos);
}

TEST_F(AssetFileTest, ReaderCollectsRefsLinksAndBlobs)
{
    const assettest::Sample sample = MakeSample();
    const vy::AssetLinkEntry link{ "parent", IdOf(k_OwnerUuid), "ocean" };
    const vy::AssetLinkEntry links[] = { link };
    const vy::AssetWriteResult written = vy::WriteTypedAsset(HeaderOf("assettest.Sample", 1), sample, links);

    ASSERT_TRUE(written.Succeeded());

    const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    ASSERT_EQ(read.Document.Links.size(), 1u);
    EXPECT_EQ(read.Document.Links[0].Key, "parent");
    ASSERT_EQ(read.Blobs.size(), 1u);
    EXPECT_EQ(read.Blobs[0], sample.Blob);
    ASSERT_EQ(read.Refs.size(), 3u);

    const vy::AssetRefRecord* source = nullptr;
    const vy::AssetRefRecord* nav = nullptr;
    const vy::AssetRefRecord* top_link = nullptr;

    for (const vy::AssetRefRecord& record : read.Refs)
    {
        source = record.FieldPath == "Source" ? &record : source;
        nav = record.FieldPath == "Nav" ? &record : nav;
        top_link = record.FieldPath == "links.parent" ? &record : top_link;
    }

    ASSERT_NE(source, nullptr);
    ASSERT_NE(nav, nullptr);
    ASSERT_NE(top_link, nullptr);
    EXPECT_FALSE(source->IsLink);
    EXPECT_EQ(source->ExpectedType, "assettest.Target");
    EXPECT_EQ(source->TargetObject.Value, 4u);
    EXPECT_EQ(source->PathHint, "ocean/foam");
    EXPECT_TRUE(nav->IsLink);
    EXPECT_EQ(nav->ExpectedType, "assettest.Target");
    EXPECT_TRUE(top_link->IsLink);
    EXPECT_EQ(top_link->TargetId, IdOf(k_OwnerUuid));
}

TEST_F(AssetFileTest, MissingFieldsKeepTheCppDefaults)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e","data":{}})";
    const vy::TypedAssetReadResult<assettest::Sample> read = vy::ReadTypedAsset<assettest::Sample>(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_EQ(read.Value.Count, 7);
    EXPECT_EQ(read.Value.Gain, 1.0f);
    EXPECT_EQ(read.Value.Kind, assettest::Mode::Fast);
    EXPECT_TRUE(read.Read.Refs.empty());
}

TEST_F(AssetFileTest, MigrationRunsFromV1ToV3InMemory)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Evolving","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("name":"x","tags":[],"prototype":null,"data":{"Speed":2}})";
    const std::string expected_v3 =
        "{\n"
        "    \"vy\": 1,\n"
        "    \"type\": \"assettest.Evolving\",\n"
        "    \"schema\": 3,\n"
        "    \"id\": \"0f8fad5b-d9cb-469f-a165-70867728950e\",\n"
        "    \"name\": \"x\",\n"
        "    \"tags\": [],\n"
        "    \"prototype\": null,\n"
        "    \"data\": {\n"
        "        \"Drag\": 0.5,\n"
        "        \"Velocity\": 2\n"
        "    }\n"
        "}\n";
    const vy::TypedAssetReadResult<assettest::Evolving> read =
        vy::ReadTypedAsset<assettest::Evolving>(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_TRUE(read.Read.Document.WasMigrated);
    EXPECT_FALSE(read.Read.Document.ReadOnly);
    EXPECT_EQ(read.Read.Document.OriginalSchemaVersion, 1);
    EXPECT_EQ(read.Read.Document.Header.SchemaVersion, 3);
    EXPECT_EQ(read.Value.Velocity, 2);
    EXPECT_EQ(read.Value.Drag, 0.5f);
    EXPECT_EQ(vy::WriteAssetDocument(read.Read.Document).JsonText, expected_v3);
}

TEST_F(AssetFileTest, MigrationFromV2SkipsTheFirstStep)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Evolving","schema":2,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Velocity":9}})";
    const vy::TypedAssetReadResult<assettest::Evolving> read =
        vy::ReadTypedAsset<assettest::Evolving>(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_EQ(read.Value.Velocity, 9);
    EXPECT_EQ(read.Value.Drag, 0.5f);
}

TEST_F(AssetFileTest, MigrationFailureAndInvalidJsonAreReported)
{
    // a v1 file of the type whose step cannot find "Speed"
    const std::string missing =
        R"({"vy":1,"type":"assettest.Evolving","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Other":2}})";
    const vy::AssetReadResult failed = vy::ReadAssetDocument(missing, m_Registry);

    EXPECT_FALSE(failed.Succeeded());
    EXPECT_EQ(failed.Code, vy::VerityCode::MigrationFailed);

    const std::string broken =
        R"({"vy":1,"type":"assettest.Broken","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e","data":{}})";
    const vy::AssetReadResult invalid = vy::ReadAssetDocument(broken, m_Registry);

    EXPECT_EQ(invalid.Code, vy::VerityCode::MigrationFailed);
}

TEST_F(AssetFileTest, NewerSchemaOpensReadOnlyWithAWarning)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":2,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"FutureField":{"z":1,"a":2}}})";
    const vy::AssetReadResult read = vy::ReadAssetDocument(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_TRUE(read.Document.ReadOnly);
    EXPECT_EQ(read.Document.Header.SchemaVersion, 2);
    EXPECT_EQ(read.Document.DataJson, R"({"FutureField":{"a":2,"z":1}})");
    ASSERT_EQ(read.Diagnostics.size(), 1u);
    EXPECT_EQ(read.Diagnostics[0].Code, vy::VerityCode::NewerSchemaReadOnly);
    EXPECT_EQ(read.Diagnostics[0].Severity, vy::DiagnosticSeverity::Warning);
}

TEST_F(AssetFileTest, BadFilesAreRejectedWithoutThrowing)
{
    const vy::AssetReadResult malformed = vy::ReadAssetDocument("{ \"vy\": 1,", m_Registry);
    const vy::AssetReadResult not_object = vy::ReadAssetDocument("[1, 2]", m_Registry);
    const vy::AssetReadResult future_format = vy::ReadAssetDocument(
        R"({"vy":2,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e"})", m_Registry);
    const vy::AssetReadResult bad_id = vy::ReadAssetDocument(
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"nope"})", m_Registry);
    const vy::AssetReadResult no_type = vy::ReadAssetDocument(
        R"({"vy":1,"type":"","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e"})", m_Registry);
    const vy::AssetReadResult bad_schema = vy::ReadAssetDocument(
        R"({"vy":1,"type":"assettest.Sample","schema":0,"id":"0f8fad5b-d9cb-469f-a165-70867728950e"})", m_Registry);
    const vy::AssetReadResult unknown_type = vy::ReadAssetDocument(
        R"({"vy":1,"type":"assettest.Nothing","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e"})", m_Registry);
    const vy::AssetReadResult wrong_shape = vy::ReadAssetDocument(
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Count":"many"}})", m_Registry);

    EXPECT_EQ(malformed.Code, vy::VerityCode::ParseError);
    EXPECT_EQ(not_object.Code, vy::VerityCode::ParseError);
    EXPECT_EQ(future_format.Code, vy::VerityCode::UnsupportedFormatVersion);
    EXPECT_EQ(bad_id.Code, vy::VerityCode::InvalidHeader);
    EXPECT_EQ(no_type.Code, vy::VerityCode::InvalidHeader);
    EXPECT_EQ(bad_schema.Code, vy::VerityCode::InvalidHeader);
    EXPECT_EQ(unknown_type.Code, vy::VerityCode::UnknownAssetType);
    EXPECT_EQ(wrong_shape.Code, vy::VerityCode::ParseError);
    ASSERT_FALSE(wrong_shape.Diagnostics.empty());
    EXPECT_EQ(wrong_shape.Diagnostics[0].Path, "Count");
}

TEST_F(AssetFileTest, PathOnlyRefsAreCaptured)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Source":{"path":"ocean/foam"},"Nav":{"link":{"path":"ocean/nav"}}}})";
    const vy::TypedAssetReadResult<assettest::Sample> read = vy::ReadTypedAsset<assettest::Sample>(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    ASSERT_EQ(read.Read.Refs.size(), 2u);

    for (const vy::AssetRefRecord& record : read.Read.Refs)
    {
        EXPECT_TRUE(record.WasPathOnly);
        EXPECT_FALSE(record.TargetId.IsValid());
        EXPECT_EQ(record.ExpectedType, "assettest.Target");
    }

    EXPECT_EQ(read.Value.Source.PathHint, "ocean/foam");
    EXPECT_EQ(read.Value.Nav.PathHint, "ocean/nav");
}

TEST_F(AssetFileTest, UntypedRefsInRawDataAreScanned)
{
    // "Future" is not a field of Sample, but its ref still belongs in the index
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Future":[{"ref":{"id":"6ba7b810-9dad-41d1-80b4-00c04fd430c8"}}]}})";
    const vy::AssetReadResult read = vy::ReadAssetDocument(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    ASSERT_EQ(read.Refs.size(), 1u);
    EXPECT_EQ(read.Refs[0].FieldPath, "Future[0]");
    EXPECT_EQ(read.Refs[0].TargetId, IdOf(k_TargetUuid));
}

TEST_F(AssetFileTest, NonFiniteFloatCannotBeWritten)
{
    assettest::Sample sample;
    sample.Gain = std::numeric_limits<float>::quiet_NaN();

    const vy::AssetWriteResult written = vy::WriteTypedAsset(HeaderOf("assettest.Sample", 1), sample, {});

    EXPECT_FALSE(written.Succeeded());
    EXPECT_EQ(written.Code, vy::VerityCode::NonFiniteNumber);
    ASSERT_FALSE(written.Diagnostics.empty());
    EXPECT_EQ(written.Diagnostics[0].Path, "Gain");
}

TEST_F(AssetFileTest, ContainerAndSortKeyAreWrittenWhenSet)
{
    vy::AssetHeader header = HeaderOf("assettest.Sample", 1);
    header.ContainerId = IdOf(k_OwnerUuid);
    header.SortKey = "0010";
    header.Prototype = IdOf(k_TargetUuid);

    const assettest::Sample sample;
    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, sample, {});

    ASSERT_TRUE(written.Succeeded());

    const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    EXPECT_EQ(read.Document.Header.ContainerId, header.ContainerId);
    EXPECT_EQ(read.Document.Header.SortKey, "0010");
    EXPECT_EQ(read.Document.Header.Prototype, header.Prototype);
    EXPECT_EQ(read.Document.Header.Tags, (std::vector<std::string>{ "alpha", "zeta" }));
}

TEST_F(AssetFileTest, ReaderAcceptsWrappedLinkEntries)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":1,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{},)"
        R"("links":{"preview":{"link":{"id":"7c9e6679-7425-40de-944b-e07fc1f90ae7","path":"ocean/preview"}}}})";
    const vy::AssetReadResult read = vy::ReadAssetDocument(text, m_Registry);

    ASSERT_TRUE(read.Succeeded());
    ASSERT_EQ(read.Document.Links.size(), 1u);
    EXPECT_EQ(read.Document.Links[0].Key, "preview");
    EXPECT_EQ(read.Document.Links[0].Id, IdOf(k_OwnerUuid));
    EXPECT_EQ(read.Document.Links[0].PathHint, "ocean/preview");
    ASSERT_EQ(read.Refs.size(), 1u);
    EXPECT_TRUE(read.Refs[0].IsLink);
    EXPECT_EQ(read.Refs[0].FieldPath, "links.preview");
    EXPECT_EQ(read.Refs[0].TargetId, IdOf(k_OwnerUuid));
}

TEST_F(AssetFileTest, ReadTypedAssetSkipsDecodeWhenNewerSchemaIsReadOnly)
{
    const std::string text =
        R"({"vy":1,"type":"assettest.Sample","schema":2,"id":"0f8fad5b-d9cb-469f-a165-70867728950e",)"
        R"("data":{"Count":"future-string-shape"}})";
    const vy::TypedAssetReadResult<assettest::Sample> read =
        vy::ReadTypedAsset<assettest::Sample>(text, m_Registry);

    ASSERT_TRUE(read.Read.Succeeded());
    EXPECT_TRUE(read.Read.Document.ReadOnly);
    EXPECT_FALSE(read.Decoded);
    ASSERT_EQ(read.Read.Diagnostics.size(), 1u);
    EXPECT_EQ(read.Read.Diagnostics[0].Code, vy::VerityCode::NewerSchemaReadOnly);
}

TEST_F(AssetFileTest, StructVariantMatchesFoundationStrictDecode)
{
    assettest::VariantHolder source;
    source.Name = "ramp";
    source.Shape = assettest::LinearAlt{ .Slope = 0.5f, .Steps = 8 };

    const foundation::reflect::TypeInfo& info = foundation::reflect::GetTypeInfo<assettest::VariantHolder>();
    const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(info, &source);

    ASSERT_TRUE(encoded.Succeeded());
    EXPECT_EQ(encoded.DataJson,
              R"({"Name":"ramp","Shape":{"$type":"assettest.LinearAlt","Slope":0.5,"Steps":8}})");

    assettest::VariantHolder fromVerity{};
    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    std::vector<vy::VerityDiagnostic> diagnostics;
    const vy::VerityCode vyCode =
        vy::DecodeTypedDataErased(info, &fromVerity, encoded.DataJson, refs, blobs, diagnostics);

    ASSERT_EQ(vyCode, vy::VerityCode::Success);
    ASSERT_TRUE(std::holds_alternative<assettest::LinearAlt>(fromVerity.Shape));
    EXPECT_EQ(std::get<assettest::LinearAlt>(fromVerity.Shape).Slope, 0.5f);
    EXPECT_EQ(std::get<assettest::LinearAlt>(fromVerity.Shape).Steps, 8);

    assettest::VariantHolder fromFoundation{};
    const foundation::content::DecodeResult fndResult =
        foundation::content::DecodeJsonErased(info,
                                              &fromFoundation,
                                              encoded.DataJson,
                                              foundation::content::k_StrictDecodeOptions);

    ASSERT_TRUE(fndResult.Succeeded());
    EXPECT_EQ(fromFoundation.Name, "ramp");
    ASSERT_TRUE(std::holds_alternative<assettest::LinearAlt>(fromFoundation.Shape));
    EXPECT_EQ(std::get<assettest::LinearAlt>(fromFoundation.Shape).Slope, 0.5f);
    EXPECT_EQ(std::get<assettest::LinearAlt>(fromFoundation.Shape).Steps, 8);
}

TEST_F(AssetFileTest, EnumVariantMatchesFoundationStrictDecode)
{
    assettest::VariantHolder source;
    source.Name = "mode";
    source.Shape = assettest::Mode::Slow;

    const foundation::reflect::TypeInfo& info = foundation::reflect::GetTypeInfo<assettest::VariantHolder>();
    const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(info, &source);

    ASSERT_TRUE(encoded.Succeeded());
    EXPECT_EQ(encoded.DataJson,
              R"({"Name":"mode","Shape":{"$type":"assettest.Mode","value":"Slow"}})");

    assettest::VariantHolder fromVerity{};
    std::vector<vy::AssetRefRecord> refs;
    std::vector<vy::BlobRef> blobs;
    std::vector<vy::VerityDiagnostic> diagnostics;
    const vy::VerityCode vyCode =
        vy::DecodeTypedDataErased(info, &fromVerity, encoded.DataJson, refs, blobs, diagnostics);

    ASSERT_EQ(vyCode, vy::VerityCode::Success);
    ASSERT_TRUE(std::holds_alternative<assettest::Mode>(fromVerity.Shape));
    EXPECT_EQ(std::get<assettest::Mode>(fromVerity.Shape), assettest::Mode::Slow);

    assettest::VariantHolder fromFoundation{};
    const foundation::content::DecodeResult fndResult =
        foundation::content::DecodeJsonErased(info,
                                              &fromFoundation,
                                              encoded.DataJson,
                                              foundation::content::k_StrictDecodeOptions);

    ASSERT_TRUE(fndResult.Succeeded());
    EXPECT_EQ(fromFoundation.Name, "mode");
    ASSERT_TRUE(std::holds_alternative<assettest::Mode>(fromFoundation.Shape));
    EXPECT_EQ(std::get<assettest::Mode>(fromFoundation.Shape), assettest::Mode::Slow);
}

TEST_F(AssetFileTest, DecodeRejectsOutOfRangeFloat32)
{
    const foundation::reflect::TypeInfo& info = foundation::reflect::GetTypeInfo<assettest::Sample>();

    for (const std::string_view json : { std::string_view{ R"({"Gain":1e100})" },
                                         std::string_view{ R"({"Gain":-1e100})" } })
    {
        assettest::Sample decoded{};
        std::vector<vy::AssetRefRecord> refs;
        std::vector<vy::BlobRef> blobs;
        std::vector<vy::VerityDiagnostic> diagnostics;
        const vy::VerityCode code =
            vy::DecodeTypedDataErased(info, &decoded, json, refs, blobs, diagnostics);

        EXPECT_EQ(code, vy::VerityCode::ParseError);
        ASSERT_FALSE(diagnostics.empty());
        EXPECT_EQ(diagnostics[0].Path, "Gain");
    }
}

TEST_F(AssetFileTest, Float32RoundTripsCleanly)
{
    const foundation::reflect::TypeInfo& info = foundation::reflect::GetTypeInfo<assettest::Sample>();
    const std::array<float, 5> values{ 0.1f, 3.1415927f, -42.5f, 1e-30f, 0.0f };

    for (const float value : values)
    {
        assettest::Sample source{};
        source.Gain = value;

        const vy::EncodeDataResult encoded = vy::EncodeTypedDataErased(info, &source);
        ASSERT_TRUE(encoded.Succeeded());

        assettest::Sample decoded{};
        std::vector<vy::AssetRefRecord> refs;
        std::vector<vy::BlobRef> blobs;
        std::vector<vy::VerityDiagnostic> diagnostics;
        const vy::VerityCode code =
            vy::DecodeTypedDataErased(info, &decoded, encoded.DataJson, refs, blobs, diagnostics);

        ASSERT_EQ(code, vy::VerityCode::Success);
        EXPECT_EQ(decoded.Gain, value);
    }
}
