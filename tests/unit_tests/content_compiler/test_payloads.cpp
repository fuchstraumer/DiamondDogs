#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_kinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Task.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <string_view>
#include <vector>

using testing::ElementsAre;
using testing::HasSubstr;
using testing::IsEmpty;

static_assert(cc::PayloadsFit("Field2D/HeightM", "Field2D/HeightM"));
static_assert(!cc::PayloadsFit("Field2D/HeightM", "Field2D/TempC"));
static_assert(!cc::PayloadsFit("Field2D/HeightM", "Sphere/HeightM"));
// a tag that says less fits, in both directions
static_assert(cc::PayloadsFit("Field2D/HeightM", "Field2D"));
static_assert(cc::PayloadsFit("Field2D", "Field2D/HeightM"));
static_assert(cc::PayloadsFit("Field2D/HeightM/Bedrock", "Field2D"));
static_assert(cc::PayloadsFit("", "Field2D/HeightM"));
static_assert(cc::PayloadsFit("Field2D/HeightM", ""));
static_assert(cc::PayloadsFit("", ""));
// only whole parts count
static_assert(!cc::PayloadsFit("Field2D/HeightMax", "Field2D/HeightM"));
static_assert(!cc::PayloadsFit("Field", "Field2D"));

namespace
{
    // no inputs, one output for each payload that the tests connect
    struct MakerKind
    {
        static constexpr std::string_view Name{ "payload.Maker" };
        static constexpr uint32_t Version{ 1 };
        using Params = cctest::ScaleParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "Height", cc::ArtifactKind::CpuBytes, "Field2D/HeightM" },
            cc::Output{ "Temperature", cc::ArtifactKind::CpuBytes, "Field2D/TempC" },
            cc::Output{ "Checkpoint", cc::ArtifactKind::CpuBytes, "Checkpoint" },
            cc::Output{ "Untagged", cc::ArtifactKind::CpuBytes },
            cc::Output{ "Image", cc::ArtifactKind::GpuImage, "Field2D/TempC" },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs, cc::Context&);
    };

    struct HeightReaderKind
    {
        static constexpr std::string_view Name{ "payload.HeightReader" };
        static constexpr uint32_t Version{ 1 };
        using Params = cctest::ScaleParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Field2D/HeightM" },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs, cc::Context&);
    };

    // HeightReaderKind before its author added a tag: the name and the version are the same
    struct UntaggedHeightReaderKind : HeightReaderKind
    {
        static constexpr std::array Slots
        {
            cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
    };

    template<int32_t Number>
    struct BadTagKind : HeightReaderKind
    {
        static constexpr std::array<std::string_view, 5> Tags{ "/", "Field2D/", "/HeightM", "Field2D//HeightM", "Field2D/Height M" };
        static constexpr std::array Slots
        {
            cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, Tags[Number] },
        };
    };

    struct BadOutputTagKind : HeightReaderKind
    {
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes, "Field2D/" },
        };
    };

    static_assert(cc::Kind<MakerKind>);
    static_assert(cc::Kind<HeightReaderKind>);
    static_assert(cc::Kind<UntaggedHeightReaderKind>);
    static_assert(!cc::Kind<BadTagKind<0>>);
    static_assert(!cc::Kind<BadTagKind<1>>);
    static_assert(!cc::Kind<BadTagKind<2>>);
    static_assert(!cc::Kind<BadTagKind<3>>);
    static_assert(!cc::Kind<BadTagKind<4>>);
    static_assert(!cc::Kind<BadOutputTagKind>);

    template<typename Reader>
    cc::KindRegistry MakePayloadRegistry();

    // Maker.output -> HeightReader
    cc::AuthoredGraph GraphOf(std::string_view maker_output);

    std::vector<cc::Diagnostic> Check(const cc::AuthoredGraph& graph, const cc::KindRegistry& registry);
    cc::ParamsBox ReaderParams();
}

TEST(PayloadTest, AHeightSlotTakesAHeightAndAnUntaggedOutput)
{
    const cc::KindRegistry registry = MakePayloadRegistry<HeightReaderKind>();

    EXPECT_THAT(Check(GraphOf("Height"), registry), IsEmpty());
    EXPECT_THAT(Check(GraphOf("Untagged"), registry), IsEmpty());
}

TEST(PayloadTest, AHeightSlotRefusesATemperatureAndNamesBothTags)
{
    const std::vector<cc::Diagnostic> diagnostics = Check(GraphOf("Temperature"), MakePayloadRegistry<HeightReaderKind>());

    ASSERT_EQ(diagnostics.size(), 1u);
    EXPECT_EQ(diagnostics[0].Code, cc::DiagnosticCode::SlotPayloadMismatch);
    EXPECT_EQ(diagnostics[0].Level, cc::Severity::Error);
    EXPECT_THAT(diagnostics[0].Nodes, ElementsAre(1u));
    EXPECT_THAT(diagnostics[0].Message, HasSubstr("Field2D/TempC"));
    EXPECT_THAT(diagnostics[0].Message, HasSubstr("Field2D/HeightM"));
    EXPECT_THAT(diagnostics[0].Message, HasSubstr("payload.HeightReader"));
}

TEST(PayloadTest, AnotherLayoutIsRefused)
{
    const std::vector<cc::Diagnostic> diagnostics = Check(GraphOf("Checkpoint"), MakePayloadRegistry<HeightReaderKind>());

    EXPECT_THAT(cctest::CodesOf(diagnostics), ElementsAre(cc::DiagnosticCode::SlotPayloadMismatch));
}

TEST(PayloadTest, AWrongArtifactKindIsReportedOnceAndWithoutItsTag)
{
    const std::vector<cc::Diagnostic> diagnostics = Check(GraphOf("Image"), MakePayloadRegistry<HeightReaderKind>());

    EXPECT_THAT(cctest::CodesOf(diagnostics), ElementsAre(cc::DiagnosticCode::SlotKindMismatch));
}

TEST(PayloadTest, ASlotWithNoTagTakesEveryPayload)
{
    const cc::KindRegistry registry = MakePayloadRegistry<UntaggedHeightReaderKind>();

    EXPECT_THAT(Check(GraphOf("Temperature"), registry), IsEmpty());
    EXPECT_THAT(Check(GraphOf("Checkpoint"), registry), IsEmpty());
}

TEST(PayloadTest, TheFieldKindsTakeEveryFieldAndNothingElse)
{
    const cc::KindRegistry registry = MakePayloadRegistry<HeightReaderKind>();

    // Maker -> field.ScaleBias -> HeightReader
    const auto graphOf = [](std::string_view maker_output)
    {
        cc::AuthoredGraph graph;
        const uint32_t maker = cctest::AddNode(graph, MakerKind::Name, ReaderParams());
        const uint32_t scale = cctest::AddNode(graph, cc::field::ScaleBiasKind::Name,
                                               cc::ParamsBox::Make(cc::field::ScaleBiasParams{}));
        const uint32_t reader = cctest::AddNode(graph, HeightReaderKind::Name, ReaderParams());
        cctest::Connect(graph, maker, maker_output, scale, "Source");
        cctest::Connect(graph, scale, cc::field::k_FieldOutput, reader, "Height");

        return graph;
    };

    EXPECT_THAT(Check(graphOf("Height"), registry), IsEmpty());
    // the result of ScaleBias is a plain field, so its meaning is not checked any more
    EXPECT_THAT(Check(graphOf("Temperature"), registry), IsEmpty());
    EXPECT_THAT(cctest::CodesOf(Check(graphOf("Checkpoint"), registry)),
                ElementsAre(cc::DiagnosticCode::SlotPayloadMismatch));
}

TEST(PayloadTest, EveryOutputAndSlotOfTheFieldKindsHasTheFieldTag)
{
    const cc::KindRegistry registry = MakePayloadRegistry<HeightReaderKind>();

    for (const std::string_view name : { cc::field::ConstKind::Name, cc::field::ScaleBiasKind::Name, cc::field::AddKind::Name })
    {
        const cc::KindOps& kind = registry.Ops(*registry.Find(name));

        for (const cc::Slot& slot : kind.Slots)
        {
            EXPECT_EQ(slot.Payload, cc::field::k_FieldPayload) << name << " " << slot.Name;
        }

        EXPECT_EQ(kind.Outputs[0].Payload, cc::field::k_FieldPayload) << name;
    }
}

TEST(PayloadTest, ATagIsNotInTheKey)
{
    const cc::KindRegistry tagged = MakePayloadRegistry<HeightReaderKind>();
    const cc::KindRegistry untagged = MakePayloadRegistry<UntaggedHeightReaderKind>();
    cc::RecipeTable taggedTable;
    cc::RecipeTable untaggedTable;
    const auto taggedIngest = cc::Ingest(GraphOf("Height"), tagged, taggedTable);
    const auto untaggedIngest = cc::Ingest(GraphOf("Height"), untagged, untaggedTable);
    ASSERT_TRUE(taggedIngest.has_value());
    ASSERT_TRUE(untaggedIngest.has_value());

    // a stored result stays valid when its kind gets a tag
    EXPECT_EQ(taggedTable.Get(taggedIngest->NodeRecipes[1]).Key, untaggedTable.Get(untaggedIngest->NodeRecipes[1]).Key);
}

namespace
{
    // the tests only ingest
    foundation::Task<cc::KindResult> MakerKind::Run(const Params&, cc::Inputs, cc::Context&)
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    foundation::Task<cc::KindResult> HeightReaderKind::Run(const Params&, cc::Inputs, cc::Context&)
    {
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    template<typename Reader>
    cc::KindRegistry MakePayloadRegistry()
    {
        cc::KindRegistry registry;
        const bool allRegistered = registry.Register<MakerKind>().has_value() && registry.Register<Reader>().has_value();
        EXPECT_TRUE(allRegistered);
        EXPECT_THAT(cc::field::RegisterFieldKinds(registry), IsEmpty());
        registry.Freeze();

        return registry;
    }

    cc::AuthoredGraph GraphOf(std::string_view maker_output)
    {
        cc::AuthoredGraph graph;
        const uint32_t maker = cctest::AddNode(graph, MakerKind::Name, ReaderParams());
        const uint32_t reader = cctest::AddNode(graph, HeightReaderKind::Name, ReaderParams());
        cctest::Connect(graph, maker, maker_output, reader, "Height");

        return graph;
    }

    std::vector<cc::Diagnostic> Check(const cc::AuthoredGraph& graph, const cc::KindRegistry& registry)
    {
        cc::RecipeTable table;
        const auto result = cc::Ingest(graph, registry, table);

        return result.has_value() ? std::vector<cc::Diagnostic>{} : result.error();
    }

    cc::ParamsBox ReaderParams()
    {
        return cc::ParamsBox::Make(cctest::ScaleParams{ 1.0f });
    }
}
