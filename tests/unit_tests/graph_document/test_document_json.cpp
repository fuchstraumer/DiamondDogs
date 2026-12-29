#include "DocumentJson.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <vector>

namespace
{
    using graphdoc::DocumentRead;
    using graphdoc::EditResult;
    using graphdoc::FileProblemKind;
    using graphdoc::GraphDocument;
    using graphdoc::GraphSettings;
    using graphdoc::NodeId;
    using nlohmann::json;

    cc::ParamsBox KeepParams(const cc::ParamsBox& node_params, const cc::ParamsBox&)
    {
        return node_params;
    }

    std::string Replaced(std::string text, std::string_view old, std::string_view now)
    {
        const size_t at = text.find(old);
        EXPECT_NE(at, std::string::npos) << old;

        return at == std::string::npos ? text : text.replace(at, old.size(), now);
    }

    class DocumentJsonTest : public ::testing::Test
    {
    protected:
        DocumentJsonTest()
        {
            doctest::RegisterDocumentKinds(registry);
            settings = GraphSettings{ .Value = cc::ParamsBox::Make(doctest::ScaleParams{ .Factor = 9, .Bias = 8 }),
                                      .Apply = &KeepParams };
        }

        // Two numbers, and a mix of both. The mix is node 2, so a wire comes from a later node.
        GraphDocument MakeSmall() const
        {
            GraphDocument document{ registry, settings };
            const NodeId first = document.AddNode("doc.Number", { 0.0f, 10.5f }).value();
            const NodeId mix = document.AddNode("doc.Mix", { 300.0f, -20.0f }).value();
            const NodeId second = document.AddNode("doc.Number", { 0.0f, 200.0f }).value();
            EXPECT_EQ(document.Connect({ second, "Value", mix, "Right" }), EditResult::Success);
            EXPECT_EQ(document.Connect({ first, "Value", mix, "Left" }), EditResult::Success);
            EXPECT_EQ(document.SetParams(second, cc::ParamsBox::Make(doctest::NumberParams{ .Value = 5, .Scale = 0.1f })),
                      EditResult::Success);

            return document;
        }

        std::string TextOf(const GraphDocument& document) const
        {
            return graphdoc::WriteDocumentJson(document).value();
        }

        DocumentRead Read(std::string_view text) const
        {
            return graphdoc::ReadDocumentJson(text, registry, settings);
        }

        // Reads a damaged copy of the small document, which must still open with this one problem.
        GraphDocument ReadWithProblem(std::string_view old, std::string_view now, FileProblemKind kind) const
        {
            DocumentRead read = Read(Replaced(TextOf(MakeSmall()), old, now));
            EXPECT_TRUE(read.Document.has_value());
            EXPECT_EQ(read.Problems.size(), 1u);

            for (const graphdoc::FileProblem& problem : read.Problems)
            {
                EXPECT_EQ(problem.Kind, kind) << graphdoc::ToString(problem.Kind) << ": " << problem.Message;
                EXPECT_TRUE(problem.Message.ends_with('.')) << problem.Message;
            }

            return read.Document.has_value() ? std::move(*read.Document) : GraphDocument{ registry, settings };
        }

        FileProblemKind RefusalOf(std::string_view text) const
        {
            const DocumentRead read = Read(text);
            EXPECT_FALSE(read.Document.has_value());
            EXPECT_EQ(read.Problems.size(), 1u);

            return read.Problems.empty() ? FileProblemKind::Invalid : read.Problems.front().Kind;
        }

        cc::KindRegistry registry;
        GraphSettings settings;
    };
}

TEST_F(DocumentJsonTest, TheTextOfASmallDocument)
{
    // This is the format. A change here needs a new version, or old files no longer open.
    constexpr std::string_view k_Expected = R"({
    "schema": "graphdoc.GraphDocument",
    "version": 1,
    "data": {
        "settings": {
            "Factor": 9,
            "Bias": 8
        },
        "nodes": [
            {
                "id": 1,
                "kind": "doc.Number",
                "x": 0,
                "y": 10.5,
                "params": {
                    "Value": 1,
                    "Scale": 1
                }
            },
            {
                "id": 2,
                "kind": "doc.Mix",
                "x": 300,
                "y": -20,
                "inputs": {
                    "Left": "1.Value",
                    "Right": "3.Value"
                }
            },
            {
                "id": 3,
                "kind": "doc.Number",
                "x": 0,
                "y": 200,
                "params": {
                    "Value": 5,
                    "Scale": 0.1
                }
            }
        ]
    }
}
)";
    EXPECT_EQ(TextOf(MakeSmall()), k_Expected);
}

TEST_F(DocumentJsonTest, ReadingBackGivesTheSameDocument)
{
    const std::string text = TextOf(MakeSmall());
    DocumentRead read = Read(text);
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_TRUE(read.Problems.empty());
    EXPECT_EQ(TextOf(*read.Document), text);
    EXPECT_EQ(read.Document->Wires().size(), 2u);
    EXPECT_EQ(read.Document->Settings().As<doctest::ScaleParams>()->Factor, 9);
    EXPECT_FALSE(read.Document->CanUndo());
    // the ids go on after the largest one
    EXPECT_EQ(read.Document->AddNode("doc.Number", {}).value(), NodeId{ 4 });

    // Git gives such a file back with other line ends
    std::string windowsText;

    for (const char letter : text)
    {
        windowsText += letter == '\n' ? "\r\n" : std::string(1, letter);
    }

    read = Read(windowsText);
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_EQ(TextOf(*read.Document), text);
}

TEST_F(DocumentJsonTest, NumbersThatJsonDoesNotHaveComeBack)
{
    for (const float value : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
                               -std::numeric_limits<float>::infinity(), -0.0f, std::numeric_limits<float>::denorm_min(),
                               std::numeric_limits<float>::max() })
    {
        GraphDocument document = MakeSmall();
        ASSERT_EQ(document.SetParams({ 1 }, cc::ParamsBox::Make(doctest::NumberParams{ .Value = 1, .Scale = value })),
                  EditResult::Success);
        const std::string text = TextOf(document);
        const DocumentRead read = Read(text);
        ASSERT_TRUE(read.Document.has_value()) << value;
        EXPECT_TRUE(read.Problems.empty()) << value;
        EXPECT_EQ(TextOf(*read.Document), text);
    }
}

TEST_F(DocumentJsonTest, AFileThatIsNotOursIsRefused)
{
    const std::string text = TextOf(MakeSmall());
    EXPECT_EQ(RefusalOf(""), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf("[]"), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf("{}"), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf(text.substr(0, text.size() / 2)), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf(Replaced(text, "graphdoc.GraphDocument", "cc.AuthoredGraph")), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf(Replaced(text, "\"version\": 1", "\"version\": 2")), FileProblemKind::NewerVersion);
    EXPECT_EQ(RefusalOf(Replaced(text, "\"version\": 1", "\"version\": \"1\"")), FileProblemKind::NotADocument);
    EXPECT_EQ(RefusalOf(Replaced(text, "\"nodes\"", "\"knots\"")), FileProblemKind::Malformed);
}

TEST_F(DocumentJsonTest, ADamagedPartIsReportedAndTheRestOpens)
{
    // an unknown kind also takes the wire from that node with it
    const DocumentRead unknown = Read(Replaced(TextOf(MakeSmall()), "doc.Number", "doc.Gone"));
    ASSERT_TRUE(unknown.Document.has_value());
    EXPECT_EQ(unknown.Document->Nodes().size(), 2u);
    EXPECT_EQ(unknown.Document->Wires().size(), 1u);
    ASSERT_EQ(unknown.Problems.size(), 2u);
    EXPECT_EQ(unknown.Problems.front().Kind, FileProblemKind::UnknownKind);
    EXPECT_EQ(unknown.Problems.front().Node, NodeId{ 1 });
    EXPECT_TRUE(unknown.Problems.front().Message.contains("doc.Gone"));
    EXPECT_EQ(unknown.Problems.back().Kind, FileProblemKind::RefusedWire);

    EXPECT_EQ(ReadWithProblem("3.Value", "3.Other", FileProblemKind::RefusedWire).Wires().size(), 1u);
    EXPECT_EQ(ReadWithProblem("3.Value", "2.Value", FileProblemKind::RefusedWire).Wires().size(), 1u);
    EXPECT_EQ(ReadWithProblem("3.Value", "Value", FileProblemKind::Malformed).Wires().size(), 1u);
    EXPECT_EQ(ReadWithProblem("\"Right\"", "\"Middle\"", FileProblemKind::RefusedWire).Wires().size(), 1u);
    EXPECT_EQ(ReadWithProblem("\"x\": 300", "\"x\": true", FileProblemKind::Malformed).Find({ 2 })->Position.Y, -20.0f);
    ReadWithProblem("\"x\": 300", "\"x\": 1e300", FileProblemKind::Malformed);
    ReadWithProblem("\"x\": 300", "\"x\": 300, \"note\": 1", FileProblemKind::Malformed);
    ReadWithProblem("\"settings\"", "\"nodes\": [], \"settings\"", FileProblemKind::Malformed);

    // the other values of the node stay
    const GraphDocument wrongValue = ReadWithProblem("\"Value\": 5", "\"Value\": \"five\"", FileProblemKind::BadValue);
    EXPECT_EQ(wrongValue.Find({ 3 })->Params.As<doctest::NumberParams>()->Value, 1);
    EXPECT_EQ(wrongValue.Find({ 3 })->Params.As<doctest::NumberParams>()->Scale, 0.1f);
    ReadWithProblem("\"Value\": 5", "\"Valu\": 5", FileProblemKind::BadValue);
    ReadWithProblem("\"Factor\": 9", "\"Factor\": 1e3", FileProblemKind::BadValue);
    // too large for its type, so it is moved into the range
    const GraphDocument clamped = ReadWithProblem("\"Value\": 5", "\"Value\": 5000000000", FileProblemKind::BadValue);
    EXPECT_EQ(clamped.Find({ 3 })->Params.As<doctest::NumberParams>()->Value, std::numeric_limits<int32_t>::max());

    // without any value the node opens with its defaults, and says so
    const GraphDocument bare =
        ReadWithProblem(R"("y": 10.5,
                "params": {
                    "Value": 1,
                    "Scale": 1
                })", R"("y": 10.5)", FileProblemKind::Malformed);
    EXPECT_EQ(bare.Nodes().size(), 3u);
}

TEST_F(DocumentJsonTest, TwoNodesWithOneIdKeepTheFirst)
{
    const DocumentRead read = Read(Replaced(TextOf(MakeSmall()), "\"id\": 3", "\"id\": 1"));
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_EQ(read.Document->Nodes().size(), 2u);
    // the second node, and the wire from it
    ASSERT_EQ(read.Problems.size(), 2u);
    EXPECT_EQ(read.Problems.front().Kind, FileProblemKind::BadNodeId);

    for (const std::string_view id : { "0", "-3", "1.5", "4294967295", "\"3\"" })
    {
        const DocumentRead bad = Read(Replaced(TextOf(MakeSmall()), "\"id\": 3", "\"id\": " + std::string{ id }));
        ASSERT_TRUE(bad.Document.has_value()) << id;
        EXPECT_EQ(bad.Problems.front().Kind, FileProblemKind::BadNodeId) << id;
    }
}

TEST_F(DocumentJsonTest, AFileWithoutANewerParameterTakesItsDefault)
{
    // a kind that got a parameter must still open its old files without a warning
    const DocumentRead read = Read(Replaced(TextOf(MakeSmall()), "\"Factor\": 9,", ""));
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_TRUE(read.Problems.empty());
    EXPECT_EQ(read.Document->Settings().As<doctest::ScaleParams>()->Bias, 8);
}

TEST_F(DocumentJsonTest, AFieldThatTheSettingsReplaceIsNotStored)
{
    settings.ReplacedField = "Factor";
    GraphDocument document{ registry, settings };
    ASSERT_TRUE(document.AddNode("doc.Scale", {}).has_value());
    const std::string text = TextOf(document);
    // the settings have it, and the node does not
    EXPECT_EQ(text.find("Factor"), text.rfind("Factor"));
    EXPECT_NE(text.find("Bias"), text.rfind("Bias"));
    const DocumentRead read = Read(text);
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_TRUE(read.Problems.empty());
    EXPECT_EQ(TextOf(*read.Document), text);
}

TEST_F(DocumentJsonTest, AGraphOfAThousandNodes)
{
    GraphDocument document{ registry, settings };
    NodeId previous = document.AddNode("doc.Number", {}).value();

    for (int32_t index = 1; index < 1000; ++index)
    {
        const NodeId mix = document.AddNode("doc.Mix", {}).value();
        ASSERT_EQ(document.Connect({ previous, "Value", mix, "Left" }), EditResult::Success);
        ASSERT_EQ(document.Connect({ { static_cast<uint32_t>(index / 2 + 1) }, "Value", mix, "Right" }), EditResult::Success);
        previous = mix;
    }

    const auto start = std::chrono::steady_clock::now();
    const std::string text = TextOf(document);
    const auto written = std::chrono::steady_clock::now();
    const DocumentRead read = Read(text);
    const auto end = std::chrono::steady_clock::now();
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_TRUE(read.Problems.empty());
    EXPECT_EQ(TextOf(*read.Document), text);
    std::cout << "written in " << std::chrono::duration<double, std::milli>{ written - start }.count() << " ms, read in "
              << std::chrono::duration<double, std::milli>{ end - written }.count() << " ms\n";
}

TEST_F(DocumentJsonTest, ADocumentWithoutSettings)
{
    GraphDocument plain{ registry };
    ASSERT_TRUE(plain.AddNode("doc.Number", {}).has_value());
    const std::string text = TextOf(plain);
    EXPECT_FALSE(text.contains("settings"));
    const DocumentRead read = graphdoc::ReadDocumentJson(text, registry, GraphSettings{});
    ASSERT_TRUE(read.Document.has_value());
    EXPECT_TRUE(read.Problems.empty());

    const DocumentRead missing = Read(text);
    ASSERT_TRUE(missing.Document.has_value());
    EXPECT_EQ(missing.Problems.size(), 1u);
    const DocumentRead unwanted = graphdoc::ReadDocumentJson(TextOf(MakeSmall()), registry, GraphSettings{});
    ASSERT_TRUE(unwanted.Document.has_value());
    EXPECT_EQ(unwanted.Problems.size(), 1u);
}

namespace
{
    std::string WithoutLeadingZeros(const std::string& text)
    {
        return text.substr(std::min(text.find_first_not_of('0'), text.size()));
    }

    // True if everything in part is also in whole. Nodes are compared by id.
    bool Includes(const json& whole, const json& part)
    {
        if (part.is_number() && whole.is_number())
        {
            return part.get<float>() == whole.get<float>();
        }

        if (part.is_string() && whole.is_string())
        {
            return WithoutLeadingZeros(part.get<std::string>()) == WithoutLeadingZeros(whole.get<std::string>());
        }

        if (part.is_object() && whole.is_object())
        {
            return std::ranges::all_of(part.items(), [&whole](const auto& item)
            {
                // an empty list of inputs is not written
                return whole.contains(item.key()) ? Includes(whole[item.key()], item.value()) : item.value().empty();
            });
        }

        if (part.is_array() && whole.is_array())
        {
            return part.size() == whole.size() && std::ranges::all_of(part, [&whole](const json& node)
            {
                return std::ranges::any_of(whole, [&node](const json& other)
                {
                    return other["id"] == node["id"] && Includes(other, node);
                });
            });
        }

        return part == whole;
    }
}

TEST_F(DocumentJsonTest, RandomDamageIsNeverSilent)
{
    constexpr std::string_view k_Letters = "0123456789.-eE\"{}[],: abcVNRz";
    const std::string text = TextOf(MakeSmall());
    std::mt19937 random{ 5u };
    const auto pick = [&random](size_t count)
    {
        return static_cast<size_t>(random()) % count;
    };
    int32_t clean = 0;
    int32_t reported = 0;
    int32_t refused = 0;

    for (int32_t round = 0; round < 20000 && !HasFailure(); ++round)
    {
        std::string damaged = text;

        for (size_t change = pick(3); change < 3; ++change)
        {
            const size_t at = pick(damaged.size());
            const size_t line = damaged.rfind('\n', at) + 1;
            const size_t length = damaged.find('\n', line) - line + 1;

            switch (pick(6))
            {
            case 0:
                damaged.erase(line, length);
                break;
            case 1:
                damaged.insert(line, damaged.substr(line, length));
                break;
            case 2:
                damaged.erase(at, 1);
                break;
            default:
                damaged[at] = k_Letters[pick(k_Letters.size())];
                break;
            }
        }

        const DocumentRead read = Read(damaged);

        if (!read.Document.has_value())
        {
            EXPECT_FALSE(read.Problems.empty());
            ++refused;
        }
        else if (!read.Problems.empty())
        {
            ++reported;
        }
        else
        {
            ++clean;
            EXPECT_TRUE(Includes(json::parse(TextOf(*read.Document)), json::parse(damaged))) << damaged;
        }
    }

    // each outcome must happen, or the test proves nothing
    EXPECT_GT(clean, 500);
    EXPECT_GT(reported, 500);
    EXPECT_GT(refused, 500);
    RecordProperty("Clean", clean);
    RecordProperty("Reported", reported);
}
