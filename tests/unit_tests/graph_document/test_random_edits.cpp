#include "DocumentJson.hpp"
#include "Executor.hpp"
#include "GraphDocument.hpp"
#include "KindRegistry.hpp"
#include "LiveGraph.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "test_document_kinds.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <optional>
#include <ostream>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Random edits of one document, while its runs are in progress. After each group of edits, every node must show what
// the same graph shows in a new session, and what a direct computation gives.
namespace
{
    using graphdoc::EditResult;
    using graphdoc::GraphDocument;
    using graphdoc::NodeId;
    using graphdoc::Wire;

    constexpr int32_t k_EditsPerSeed = 600;
    constexpr int32_t k_EditsPerCheck = 12;
    constexpr int32_t k_MostNodes = 24;
    constexpr int32_t k_MostTicks = 2000;

    // The outputs of a node, or why it has none.
    struct NodeResult
    {
        enum class Status : uint8_t
        {
            Invalid = 0,
            Incomplete,
            Failed,
            Shown,
        };

        Status Is{ Status::Invalid };
        std::vector<int32_t> Outputs;

        friend bool operator==(const NodeResult&, const NodeResult&) = default;
    };

    std::ostream& operator<<(std::ostream& stream, const NodeResult& result)
    {
        stream << "status " << static_cast<int32_t>(result.Is) << " [";

        for (const int32_t output : result.Outputs)
        {
            stream << ' ' << output;
        }

        return stream << " ]";
    }

    // cc, with one live graph.
    class Session
    {
    public:
        explicit Session(const cc::KindRegistry& registry) :
            executor{ scheduler, registry, recipes },
            live{ std::in_place, executor, recipes, nullptr }
        {
        }

        ~Session()
        {
            live.reset();
            executor.Shutdown();
            TickUntilIdle();
            scheduler.Tick();
        }

        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        void Update(const GraphDocument& document, cc::Transience transience)
        {
            const std::vector<cc::Diagnostic> refused = live->Update(document, transience);
            ASSERT_TRUE(refused.empty()) << refused.front().Message;
        }

        void Tick()
        {
            scheduler.Tick();
        }

        void TickUntilIdle()
        {
            int32_t ticks = 0;

            while (!executor.Idle() && ticks < k_MostTicks)
            {
                scheduler.Tick();
                ++ticks;
            }

            EXPECT_TRUE(executor.Idle());
        }

        bool Idle() const
        {
            return executor.Idle();
        }

        cc::Executor& Runs()
        {
            return executor;
        }

        NodeResult ResultOf(NodeId node) const
        {
            const cc::Root* const root = live->RootOf(node);

            if (root == nullptr)
            {
                return NodeResult{ .Is = NodeResult::Status::Incomplete, .Outputs = {} };
            }

            const cc::RootView view = root->View();

            if (view.Error.Code != cc::ContentErrorCode::Invalid)
            {
                return NodeResult{ .Is = NodeResult::Status::Failed, .Outputs = {} };
            }

            if (view.Stale || view.Shown != view.Target)
            {
                return NodeResult{};
            }

            NodeResult result{ .Is = NodeResult::Status::Shown, .Outputs = {} };

            for (const cc::ArtifactRef output : view.Outputs)
            {
                result.Outputs.push_back(doctest::ReadNumber(executor.Artifacts().Get(output)));
            }

            return result;
        }

    private:
        foundation::Scheduler scheduler;
        cc::RecipeTable recipes;
        cc::Executor executor;
        std::optional<graphdoc::LiveGraph> live;
    };

    std::string_view KindNameOf(const GraphDocument& document, const graphdoc::DocumentNode& node)
    {
        return document.Kinds().Ops(node.Kind).Name;
    }

    // Computes a node from the document alone, with no part of cc or LiveGraph.
    class DirectResults
    {
    public:
        explicit DirectResults(const GraphDocument& document) :
            document{ &document }
        {
        }

        const NodeResult& Of(NodeId node)
        {
            const auto known = results.find(node);

            if (known != results.end())
            {
                return known->second;
            }

            NodeResult result = compute(*document->Find(node));

            return results.emplace(node, std::move(result)).first->second;
        }

    private:
        struct Input
        {
            NodeResult::Status Is{ NodeResult::Status::Invalid };
            int32_t Value{ 0 };
        };

        // No value if the slot is open.
        std::optional<Input> inputOf(NodeId node, std::string_view slot)
        {
            for (const Wire& wire : document->Wires())
            {
                if (wire.To == node && wire.Slot == slot)
                {
                    const NodeResult& source = Of(wire.From);
                    const size_t output = wire.Output == "Low" ? 1 : 0;

                    return Input{ source.Is, source.Is == NodeResult::Status::Shown ? source.Outputs[output] : 0 };
                }
            }

            return std::nullopt;
        }

        NodeResult compute(const graphdoc::DocumentNode& node)
        {
            const std::string_view kind = KindNameOf(*document, node);
            const NodeResult incomplete{ .Is = NodeResult::Status::Incomplete, .Outputs = {} };
            const NodeResult failed{ .Is = NodeResult::Status::Failed, .Outputs = {} };

            if (kind == "doc.Number")
            {
                const doctest::NumberParams& params = *node.Params.As<doctest::NumberParams>();

                return params.Scale != params.Scale ? incomplete : shown({ doctest::NumberOf(params) });
            }

            const std::string_view firstSlot = kind == "doc.Mix" ? "Left" : kind == "doc.Extend" ? "Base" : "Source";
            const std::optional<Input> first = inputOf(node.Id, firstSlot);
            const std::string_view secondSlot = kind == "doc.Mix" ? "Right" : "Extra";
            const std::optional<Input> second = inputOf(node.Id, secondSlot);
            const bool isOpen = !first.has_value() || (kind == "doc.Mix" && !second.has_value());

            if (isOpen || first->Is == NodeResult::Status::Incomplete ||
                (second.has_value() && second->Is == NodeResult::Status::Incomplete))
            {
                return incomplete;
            }

            if (first->Is == NodeResult::Status::Failed ||
                (second.has_value() && second->Is == NodeResult::Status::Failed))
            {
                return failed;
            }

            if (kind == "doc.Scale")
            {
                return shown({ doctest::Scaled(*node.Params.As<doctest::ScaleParams>(), first->Value) });
            }

            if (kind == "doc.Mix")
            {
                return shown({ doctest::Mixed(first->Value, second->Value) });
            }

            if (kind == "doc.Extend")
            {
                return shown({ doctest::Extended(first->Value, second.has_value() ? &second->Value : nullptr) });
            }

            if (kind == "doc.Split")
            {
                return shown({ doctest::HighOf(first->Value), doctest::LowOf(first->Value) });
            }

            return doctest::IsRefused(first->Value) ? failed : shown({ first->Value });
        }

        static NodeResult shown(std::vector<int32_t> outputs)
        {
            return NodeResult{ .Is = NodeResult::Status::Shown, .Outputs = std::move(outputs) };
        }

        const GraphDocument* document{ nullptr };
        std::map<NodeId, NodeResult> results;
    };

    // Everything that an undo must bring back.
    std::string TextOf(const GraphDocument& document)
    {
        std::string text;

        for (const graphdoc::DocumentNode& node : document.Nodes())
        {
            text += std::format("{} {} at {} {}", node.Id.Value, node.Kind.Value, node.Position.X, node.Position.Y);

            if (const doctest::NumberParams* const number = node.Params.As<doctest::NumberParams>())
            {
                text += std::format(" value {} {}", number->Value, number->Scale);
            }

            if (const doctest::ScaleParams* const scale = node.Params.As<doctest::ScaleParams>())
            {
                text += std::format(" scale {} {}", scale->Factor, scale->Bias);
            }

            text += '\n';
        }

        std::vector<std::string> wires;

        for (const Wire& wire : document.Wires())
        {
            wires.push_back(std::format("{} {} -> {} {}\n", wire.From.Value, wire.Output, wire.To.Value, wire.Slot));
        }

        std::ranges::sort(wires);

        for (const std::string& wire : wires)
        {
            text += wire;
        }

        return text;
    }

    // The same graph, made by other edits in another order, with other ids.
    std::map<NodeId, NodeId> Rebuild(const GraphDocument& source, GraphDocument& copy)
    {
        std::map<NodeId, NodeId> ids;

        for (size_t index = source.Nodes().size(); index-- > 0;)
        {
            const graphdoc::DocumentNode& node = source.Nodes()[index];
            const NodeId id = copy.AddNode(KindNameOf(source, node), node.Position).value();
            EXPECT_EQ(copy.SetParams(id, node.Params), EditResult::Success);
            ids[node.Id] = id;
        }

        for (size_t index = source.Wires().size(); index-- > 0;)
        {
            const Wire& wire = source.Wires()[index];
            EXPECT_EQ(copy.Connect({ ids[wire.From], wire.Output, ids[wire.To], wire.Slot }), EditResult::Success);
        }

        return ids;
    }

    struct EditCounts
    {
        int32_t Refused{ 0 };
        int32_t Undone{ 0 };
        int32_t Redone{ 0 };
        int32_t Cancelled{ 0 };
        int32_t WhileBusy{ 0 };
        std::map<NodeResult::Status, int32_t> Compared;
    };

    class RandomEditor
    {
    public:
        RandomEditor(GraphDocument& document, uint32_t seed) :
            document{ &document },
            random{ seed },
            history{ TextOf(document) }
        {
        }

        int32_t Pick(int32_t count)
        {
            return std::uniform_int_distribution<int32_t>{ 0, count - 1 }(random);
        }

        void Edit(EditCounts& counts)
        {
            const int32_t choice = Pick(100);

            if (choice < 12)
            {
                undoOrRedo(true, counts);
            }
            else if (choice < 20 || (document->CanRedo() && choice < 45))
            {
                undoOrRedo(false, counts);
            }
            else if (choice < 30)
            {
                editInOneStep(counts);
            }
            else
            {
                const uint64_t before = document->Revision();
                editOnce(counts);

                if (document->Revision() != before)
                {
                    addHistory();
                }
            }

            EXPECT_EQ(TextOf(*document), history[current]);
        }

    private:
        void undoOrRedo(bool undo, EditCounts& counts)
        {
            const bool expected = undo ? current > 0 : current + 1 < history.size();
            const bool done = undo ? document->Undo() : document->Redo();
            EXPECT_EQ(done, expected);

            if (done)
            {
                current += undo ? size_t(-1) : size_t{ 1 };
                ++(undo ? counts.Undone : counts.Redone);
            }
        }

        void editInOneStep(EditCounts& counts)
        {
            const uint64_t before = document->Revision();
            document->BeginStep();

            for (int32_t edit = Pick(5); edit > 0; --edit)
            {
                editOnce(counts);
            }

            if (Pick(3) == 0)
            {
                document->CancelStep();
                ++counts.Cancelled;

                return;
            }

            document->EndStep();

            if (document->Revision() != before)
            {
                addHistory();
            }
        }

        void addHistory()
        {
            history.resize(current + 1);
            history.push_back(TextOf(*document));
            ++current;
        }

        NodeId anyNode()
        {
            const auto nodes = document->Nodes();

            return nodes.empty() ? NodeId{} : nodes[static_cast<size_t>(Pick(static_cast<int32_t>(nodes.size())))].Id;
        }

        void editOnce(EditCounts& counts)
        {
            constexpr std::string_view k_Kinds[]
            {
                "doc.Number", "doc.Number", "doc.Scale", "doc.Scale", "doc.Mix", "doc.Extend", "doc.Split", "doc.Check",
            };
            const int32_t choice = Pick(100);
            const int32_t nodeCount = static_cast<int32_t>(document->Nodes().size());

            if (nodeCount < 4 || (choice < 20 && nodeCount < k_MostNodes))
            {
                const std::string_view kind = k_Kinds[Pick(static_cast<int32_t>(std::size(k_Kinds)))];
                EXPECT_TRUE(document->AddNode(kind, { static_cast<float>(Pick(50)), 0.0f }).has_value());
            }
            else if (choice < 27)
            {
                EXPECT_EQ(document->RemoveNode(anyNode()), EditResult::Success);
            }
            else if (choice < 70)
            {
                connectAny(counts);
            }
            else if (choice < 76)
            {
                disconnectAny();
            }
            else if (choice < 80)
            {
                EXPECT_EQ(document->MoveNode(anyNode(), { static_cast<float>(Pick(50)), 1.0f }), EditResult::Success);
            }
            else
            {
                setAnyParams();
            }
        }

        void connectAny(EditCounts& counts)
        {
            const graphdoc::DocumentNode& from = *document->Find(anyNode());
            const graphdoc::DocumentNode& to = *document->Find(anyNode());
            const std::span<const cc::Output> outputs = document->Kinds().Ops(from.Kind).Outputs;
            const std::span<const cc::Slot> slots = document->Kinds().Ops(to.Kind).Slots;

            if (slots.empty())
            {
                return;
            }

            const Wire wire
            {
                .From = from.Id,
                .Output = outputs[static_cast<size_t>(Pick(static_cast<int32_t>(outputs.size())))].Name,
                .To = to.Id,
                .Slot = slots[static_cast<size_t>(Pick(static_cast<int32_t>(slots.size())))].Name,
            };
            const EditResult expected = document->CheckWire(wire);
            const EditResult result = document->Connect(wire);
            EXPECT_EQ(result, expected);
            EXPECT_TRUE(result == EditResult::Success || result == EditResult::WouldMakeCycle);
            counts.Refused += result == EditResult::Success ? 0 : 1;
        }

        void disconnectAny()
        {
            const std::span<const Wire> wires = document->Wires();

            if (!wires.empty())
            {
                const Wire wire = wires[static_cast<size_t>(Pick(static_cast<int32_t>(wires.size())))];
                EXPECT_EQ(document->Disconnect(wire.To, wire.Slot), EditResult::Success);
            }
        }

        void setAnyParams()
        {
            const graphdoc::DocumentNode& node = *document->Find(anyNode());

            if (node.Params.As<doctest::NumberParams>() != nullptr)
            {
                const float scale = Pick(10) == 0 ? std::numeric_limits<float>::quiet_NaN() : 1.0f;
                const doctest::NumberParams params{ .Value = Pick(60), .Scale = scale };
                EXPECT_EQ(document->SetParams(node.Id, cc::ParamsBox::Make(params)), EditResult::Success);
            }
            else if (node.Params.As<doctest::ScaleParams>() != nullptr)
            {
                const doctest::ScaleParams params{ .Factor = Pick(5), .Bias = Pick(5) };
                EXPECT_EQ(document->SetParams(node.Id, cc::ParamsBox::Make(params)), EditResult::Success);
            }
        }

        GraphDocument* document{ nullptr };
        std::mt19937 random;
        std::vector<std::string> history;
        size_t current{ 0 };
    };

    void CompareWithNewSession(const GraphDocument& document, const Session& session, const cc::KindRegistry& registry,
                               EditCounts& counts)
    {
        GraphDocument copy{ registry };
        const std::map<NodeId, NodeId> ids = Rebuild(document, copy);
        Session fresh{ registry };
        fresh.Update(copy, cc::Transience::Committed);
        fresh.TickUntilIdle();
        DirectResults direct{ document };

        for (const graphdoc::DocumentNode& node : document.Nodes())
        {
            const NodeResult result = session.ResultOf(node.Id);
            ++counts.Compared[result.Is];
            EXPECT_EQ(result, direct.Of(node.Id)) << "node " << node.Id.Value << " of\n" << TextOf(document);
            EXPECT_EQ(result, fresh.ResultOf(ids.at(node.Id))) << "node " << node.Id.Value << " in a new session";
        }
    }

    // The text does not depend on the edits that made the document, and reading it back loses nothing.
    void CompareWithItsFile(const GraphDocument& document, const cc::KindRegistry& registry)
    {
        const std::string text = graphdoc::WriteDocumentJson(document).value();
        const graphdoc::DocumentRead read = graphdoc::ReadDocumentJson(text, registry, graphdoc::GraphSettings{});
        ASSERT_TRUE(read.Document.has_value());
        EXPECT_TRUE(read.Problems.empty()) << read.Problems.front().Message;
        EXPECT_EQ(TextOf(*read.Document), TextOf(document));
        EXPECT_EQ(graphdoc::WriteDocumentJson(*read.Document).value(), text);
    }

    class RandomEditTest : public ::testing::TestWithParam<uint32_t>
    {
    };
}

TEST_P(RandomEditTest, EveryNodeShowsWhatANewSessionShows)
{
    cc::KindRegistry registry;
    doctest::RegisterDocumentKinds(registry);
    GraphDocument document{ registry };
    Session session{ registry };
    // Half of the seeds keep no result that nobody wants, so an undo runs again.
    session.Runs().SetTransientBudget(GetParam() % 2 == 0 ? cc::k_DefaultTransientBudgetBytes : 0);
    RandomEditor editor{ document, GetParam() };
    EditCounts counts;

    for (int32_t edit = 1; edit <= k_EditsPerSeed && !HasFailure(); ++edit)
    {
        counts.WhileBusy += session.Idle() ? 0 : 1;
        editor.Edit(counts);
        session.Update(document, editor.Pick(4) == 0 ? cc::Transience::Committed : cc::Transience::Transient);

        for (int32_t ticks = editor.Pick(3); ticks > 0; --ticks)
        {
            session.Tick();
        }

        if (edit % k_EditsPerCheck == 0)
        {
            session.TickUntilIdle();
            CompareWithNewSession(document, session, registry, counts);
            CompareWithItsFile(document, registry);
        }
    }

    // A test that compares only nodes with no result would prove nothing.
    EXPECT_GT(counts.Compared[NodeResult::Status::Shown], 100);
    EXPECT_GT(counts.Compared[NodeResult::Status::Incomplete], 20);
    EXPECT_GT(counts.WhileBusy, 50);
    EXPECT_GT(counts.Undone, 20);
    EXPECT_GT(counts.Redone, 20);
    EXPECT_EQ(counts.Compared[NodeResult::Status::Invalid], 0);
    RecordProperty("Shown", counts.Compared[NodeResult::Status::Shown]);
    RecordProperty("Failed", counts.Compared[NodeResult::Status::Failed]);
    RecordProperty("WhileBusy", counts.WhileBusy);
}

INSTANTIATE_TEST_SUITE_P(Seeds, RandomEditTest, ::testing::Range(1u, 17u));
