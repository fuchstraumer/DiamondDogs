#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "Iteration.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "ParamsStore.hpp"
#include "PassBuilders.hpp"
#include "Records.hpp"
#include "SequenceBuilder.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "freeze_test_helpers.hpp"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

// Pass groups, AddIterated families and resource rings, with no GPU: what the builder records, what Freeze makes of it
// (trigger sets, LM109, LM121), and what Trigger sets. LoomIterateTest runs the same shapes on a device.

using namespace freeze_tests;

namespace
{

    constexpr loom::SequenceKey k_Step{ "Iterate.Step" };
    constexpr loom::SequenceKey k_Other{ "Iterate.Other" };
    constexpr loom::PassGroupKey k_Simulation{ "Iterate.Simulation" };
    constexpr loom::PassGroupKey k_Telemetry{ "Iterate.Telemetry" };
    constexpr loom::PassKey k_Seed{ "Iterate.Seed" };
    constexpr loom::PassKey k_Jump{ "Iterate.Jump" };
    constexpr loom::PassKey k_Tail{ "Iterate.Tail" };
    constexpr loom::PassKey k_Count{ "Iterate.Count" };
    constexpr loom::PassKey k_Draw{ "Iterate.Draw" };
    constexpr loom::ResourceKey<loom::Buffer> k_Nodes{ "Iterate.Nodes" };

    constexpr loom::RunPolicy k_OnTrigger = loom::RunPolicy::OnTrigger;

    loom::BufferDeclaration NodesDeclaration(int32_t history_depth)
    {
        return loom::BufferDeclaration
        {
            .Key = k_Nodes,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(256),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = history_depth,
            .NoHistoryAction = history_depth > 0 ? loom::OnNoHistory::Clear : loom::OnNoHistory::Invalid
        };
    }

    // Every pass in these tests is the same dispatch: Freeze needs one shader and one dispatch statement, and checks
    // nothing in the shader.
    void PlainDispatch(loom::DispatchBuilder& pass)
    {
        pass.Shader("Iterate", "StepCS");
        pass.DispatchThreads(64, 1, 1);
    }

    // A compiled graph that holds only the frozen tables: enough for Trigger, which reads no other stage.
    loom::CompiledGraph CompiledFrom(loom::FrozenGraph&& frozen)
    {
        std::unique_ptr<loom::CompiledData> data = std::make_unique<loom::CompiledData>();

        for (const loom::FrozenPass& pass : frozen.Passes)
        {
            data->PassHashes.push_back(pass.Key.Hash);
        }

        data->Frozen = std::move(frozen);
        return loom::CompiledGraph{ std::move(data) };
    }

    bool HasCode(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        const auto isCode = [code](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == code;
        };

        return std::ranges::any_of(sink.Diagnostics(), isCode);
    }

    std::vector<std::string_view> TriggeredNames(const loom::CompiledGraph& compiled,
                                                 std::span<const loom::PassControl> controls)
    {
        std::vector<std::string_view> names;
        const std::vector<loom::KeyRef> keys = compiled.PassKeys();

        for (size_t index = 0; index < controls.size(); ++index)
        {
            if (controls[index].Triggered)
            {
                names.push_back(keys[index].Name);
            }
        }

        return names;
    }

}

// The builder side of AddIterated: one pass per index, keyed "<family>.<index>", each told its index and the count.
TEST(LoomIteration, AddIteratedRecordsOnePassPerIndex)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    std::vector<loom::Iteration> seen;

    const auto buildJump = [&seen](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
    {
        seen.push_back(iteration);
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddIterated(k_Jump, 3u, k_EveryFrame, k_Graphics, buildJump);
    };

    graph.AddSequence(k_Step, buildStep);

    const loom::SequenceRecord& sequence = graph.Record().Sequences[0];
    ASSERT_EQ(sequence.Passes.size(), 3u);
    ASSERT_EQ(seen.size(), 3u);

    for (uint32_t index = 0u; index < 3u; ++index)
    {
        const loom::PassRecord& pass = sequence.Passes[index];
        EXPECT_EQ(pass.Key.Name, std::format("Iterate.Jump.{}", index));
        EXPECT_EQ(pass.Family, k_Jump.ToRef());
        EXPECT_EQ(pass.FamilyIndex, static_cast<int32_t>(index));
        EXPECT_EQ(seen[index].Index, index);
        EXPECT_EQ(seen[index].Count, 3u);
        EXPECT_EQ(seen[index].Family, seen[0].Family);
    }

    ASSERT_EQ(sequence.Families.size(), 1u);
    EXPECT_EQ(sequence.Families[0].Count, 3);
}

// Read and Write take turns; Last is the last member written; a second family starts where the first one ended.
TEST(LoomIteration, PingPongTakesTurnsAndChainsFamilies)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    const loom::PingPong<loom::Buffer> nodes = graph.DeclarePingPong(NodesDeclaration(0));
    std::vector<std::pair<std::string_view, std::string_view>> firstFamily;
    std::vector<std::pair<std::string_view, std::string_view>> secondFamily;

    ASSERT_EQ(nodes.Count(), 2u);
    EXPECT_EQ(nodes.Initial().Name, "Iterate.Nodes.0");
    EXPECT_EQ(nodes.Last().Name, "Iterate.Nodes.0");

    const auto buildFirst = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
    {
        firstFamily.emplace_back(nodes.Read(iteration).Name, nodes.Write(iteration).Name);
        PlainDispatch(pass);
    };

    const auto buildSecond = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
    {
        secondFamily.emplace_back(nodes.Read(iteration).Name, nodes.Write(iteration).Name);
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddIterated(k_Jump, 3u, k_EveryFrame, k_Graphics, buildFirst);
        step.AddIterated(k_Tail, 2u, k_EveryFrame, k_Graphics, buildSecond);
    };

    graph.AddSequence(k_Step, buildStep);

    ASSERT_EQ(firstFamily.size(), 3u);
    EXPECT_EQ(firstFamily[0].first, "Iterate.Nodes.0");
    EXPECT_EQ(firstFamily[0].second, "Iterate.Nodes.1");
    EXPECT_EQ(firstFamily[1].first, "Iterate.Nodes.1");
    EXPECT_EQ(firstFamily[1].second, "Iterate.Nodes.0");
    EXPECT_EQ(firstFamily[2].first, "Iterate.Nodes.0");
    EXPECT_EQ(firstFamily[2].second, "Iterate.Nodes.1");

    // Three steps end on member 1, so the second family starts there
    ASSERT_EQ(secondFamily.size(), 2u);
    EXPECT_EQ(secondFamily[0].first, "Iterate.Nodes.1");
    EXPECT_EQ(secondFamily[0].second, "Iterate.Nodes.0");
    EXPECT_EQ(secondFamily[1].first, "Iterate.Nodes.0");
    EXPECT_EQ(secondFamily[1].second, "Iterate.Nodes.1");
    EXPECT_EQ(nodes.Last().Name, "Iterate.Nodes.1");

    // Both members are ordinary declarations
    ASSERT_EQ(graph.Record().Buffers.size(), 2u);
    EXPECT_EQ(graph.Record().Buffers[0].Value.Key.Name, "Iterate.Nodes.0");
    EXPECT_EQ(graph.Record().Buffers[1].Value.Key.Name, "Iterate.Nodes.1");
}

TEST(LoomIteration, RingOfThreeTakesTurns)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    const loom::ResourceRing<loom::Buffer> ring = graph.DeclareRing(NodesDeclaration(0), 3u);
    std::vector<std::string_view> written;

    const auto buildJump = [&](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
    {
        written.push_back(ring.Write(iteration).Name);
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddIterated(k_Jump, 4u, k_EveryFrame, k_Graphics, buildJump);
    };

    graph.AddSequence(k_Step, buildStep);

    const std::vector<std::string_view> expected{ "Iterate.Nodes.1", "Iterate.Nodes.2", "Iterate.Nodes.0",
                                                  "Iterate.Nodes.1" };
    EXPECT_EQ(written, expected);
    EXPECT_EQ(ring.Last().Name, "Iterate.Nodes.1");
}

// A pass joins every group open when it is added; Close ends a group early; nested scopes of one group are one
// membership.
TEST(LoomIteration, OpenGroupScopesMembership)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddDispatch(k_Seed, k_OnTrigger, k_Graphics, PlainDispatch);
        loom::PassGroupScope simulation = step.OpenGroup(k_Simulation);
        step.AddDispatch(k_Jump, k_OnTrigger, k_Graphics, PlainDispatch);

        {
            const loom::PassGroupScope telemetry = step.OpenGroup(k_Telemetry);
            const loom::PassGroupScope again = step.OpenGroup(k_Simulation);
            step.AddDispatch(k_Count, k_OnTrigger, k_Graphics, PlainDispatch);
        }

        step.AddDispatch(k_Tail, k_OnTrigger, k_Graphics, PlainDispatch);
        simulation.Close();
        step.AddDispatch(k_Draw, k_OnTrigger, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);

    const std::vector<loom::PassRecord>& passes = graph.Record().Sequences[0].Passes;
    ASSERT_EQ(passes.size(), 5u);
    EXPECT_TRUE(passes[0].Groups.empty());
    EXPECT_EQ(passes[1].Groups, std::vector<loom::KeyRef>{ k_Simulation.ToRef() });
    const std::vector<loom::KeyRef> both{ k_Simulation.ToRef(), k_Telemetry.ToRef() };
    EXPECT_EQ(passes[2].Groups, both);
    EXPECT_EQ(passes[3].Groups, std::vector<loom::KeyRef>{ k_Simulation.ToRef() });
    EXPECT_TRUE(passes[4].Groups.empty());
}

// A pass added during a pause joins no group; the group scopes stay open, and nested pauses end in order.
TEST(LoomIteration, PauseGroupsKeepsPassesOutOfOpenGroups)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        const loom::PassGroupScope simulation = step.OpenGroup(k_Simulation);
        step.AddDispatch(k_Seed, k_OnTrigger, k_Graphics, PlainDispatch);
        loom::GroupPause pause = step.PauseGroups();

        {
            const loom::GroupPause inner = step.PauseGroups();
            step.AddDispatch(k_Count, k_OnTrigger, k_Graphics, PlainDispatch);
        }

        step.AddDispatch(k_Draw, k_OnTrigger, k_Graphics, PlainDispatch);
        pause.Resume();
        pause.Resume();
        step.AddDispatch(k_Tail, k_OnTrigger, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);

    const std::vector<loom::PassRecord>& passes = graph.Record().Sequences[0].Passes;
    ASSERT_EQ(passes.size(), 4u);
    EXPECT_EQ(passes[0].Groups, std::vector<loom::KeyRef>{ k_Simulation.ToRef() });
    EXPECT_TRUE(passes[1].Groups.empty());
    EXPECT_TRUE(passes[2].Groups.empty());
    EXPECT_EQ(passes[3].Groups, std::vector<loom::KeyRef>{ k_Simulation.ToRef() });
}

// Freeze makes one trigger set per family, sequence and group, each with its OnTrigger passes only. A group can span
// sequences.
TEST(LoomIteration, FreezeMakesTriggerSets)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration&)
    {
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        const loom::PassGroupScope simulation = step.OpenGroup(k_Simulation);
        step.AddDispatch(k_Seed, k_OnTrigger, k_Graphics, PlainDispatch);
        step.AddIterated(k_Jump, 3u, k_OnTrigger, k_Graphics, buildJump);
        step.AddDispatch(k_Draw, k_EveryFrame, k_Graphics, PlainDispatch);
    };

    const auto buildOther = [&](loom::SequenceBuilder& other)
    {
        const loom::PassGroupScope simulation = other.OpenGroup(k_Simulation);
        other.AddDispatch(k_Tail, k_OnTrigger, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);
    graph.AddSequence(k_Other, buildOther);

    loom::CollectingSink sink;
    std::optional<loom::FrozenGraph> frozen = loom::Freeze(graph.Record(), sink);
    ASSERT_TRUE(frozen.has_value());
    EXPECT_EQ(sink.Diagnostics().size(), 0u);

    const loom::CompiledGraph compiled = CompiledFrom(std::move(*frozen));
    const std::optional<std::span<const int32_t>> family = compiled.TriggerSetOf(k_Jump.ToRef());
    const std::optional<std::span<const int32_t>> step = compiled.TriggerSetOf(k_Step.ToRef());
    const std::optional<std::span<const int32_t>> group = compiled.TriggerSetOf(k_Simulation.ToRef());
    ASSERT_TRUE(family.has_value());
    ASSERT_TRUE(step.has_value());
    ASSERT_TRUE(group.has_value());

    // Pass order: Seed 0, Jump.0-2 1-3, Draw 4 (EveryFrame), Tail 5
    EXPECT_EQ(std::vector<int32_t>(family->begin(), family->end()), (std::vector<int32_t>{ 1, 2, 3 }));
    EXPECT_EQ(std::vector<int32_t>(step->begin(), step->end()), (std::vector<int32_t>{ 0, 1, 2, 3 }));
    EXPECT_EQ(std::vector<int32_t>(group->begin(), group->end()), (std::vector<int32_t>{ 0, 1, 2, 3, 5 }));
    EXPECT_FALSE(compiled.TriggerSetOf(k_Telemetry.ToRef()).has_value());
    EXPECT_EQ(compiled.PassKeys().size(), 6u);
}

// Trigger by pass, family, sequence and group sets the flags; an unknown key sets nothing, returns false, and reports
// LM706 once however often it is triggered.
TEST(LoomIteration, TriggerKeyFiresSetsAndReportsUnknownKeysOnce)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration&)
    {
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddDispatch(k_Seed, k_OnTrigger, k_Graphics, PlainDispatch);
        step.AddIterated(k_Jump, 2u, k_OnTrigger, k_Graphics, buildJump);
        const loom::PassGroupScope telemetry = step.OpenGroup(k_Telemetry);
        step.AddDispatch(k_Count, k_OnTrigger, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);

    loom::CollectingSink freezeSink;
    std::optional<loom::FrozenGraph> frozen = loom::Freeze(graph.Record(), freezeSink);
    ASSERT_TRUE(frozen.has_value());
    const loom::CompiledGraph compiled = CompiledFrom(std::move(*frozen));

    loom::CollectingSink sink;
    std::vector<uint64_t> reported;
    std::vector<loom::PassControl> controls(static_cast<size_t>(compiled.PassCount()));
    const std::source_location here = std::source_location::current();

    EXPECT_TRUE(loom::TriggerKey(compiled, k_Jump.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls), (std::vector<std::string_view>{ "Iterate.Jump.0", "Iterate.Jump.1" }));

    controls.assign(controls.size(), loom::PassControl{});
    EXPECT_TRUE(loom::TriggerKey(compiled, k_Telemetry.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls), (std::vector<std::string_view>{ "Iterate.Count" }));

    controls.assign(controls.size(), loom::PassControl{});
    EXPECT_TRUE(loom::TriggerKey(compiled, k_Step.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls).size(), 4u);

    controls.assign(controls.size(), loom::PassControl{});
    EXPECT_TRUE(loom::TriggerKey(compiled, k_Seed.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls), (std::vector<std::string_view>{ "Iterate.Seed" }));
    EXPECT_EQ(sink.Diagnostics().size(), 0u);

    controls.assign(controls.size(), loom::PassControl{});
    EXPECT_FALSE(loom::TriggerKey(compiled, k_Tail.ToRef(), controls, here, sink, reported));
    EXPECT_FALSE(loom::TriggerKey(compiled, k_Tail.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(TriggeredNames(compiled, controls).empty());

    const loom::Diagnostic& diag = OnlyDiagnostic(sink);
    EXPECT_EQ(diag.Code, loom::DiagnosticCode::LM706);
    EXPECT_EQ(diag.Severity, loom::DiagnosticSeverity::Warning);
    EXPECT_EQ(diag.Pass, k_Tail.ToRef());
    EXPECT_EQ(diag.Where.line(), here.line());
}

// CancelTrigger by family, group, sequence and pass clears the flags of those passes only. It returns true only when it
// cleared one, and it shares the once-per-key report of Trigger.
TEST(LoomIteration, CancelTriggerKeyClearsOnlyTheNamedPasses)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration&)
    {
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddDispatch(k_Seed, k_OnTrigger, k_Graphics, PlainDispatch);
        step.AddIterated(k_Jump, 2u, k_OnTrigger, k_Graphics, buildJump);
        const loom::PassGroupScope telemetry = step.OpenGroup(k_Telemetry);
        step.AddDispatch(k_Count, k_OnTrigger, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);

    loom::CollectingSink freezeSink;
    std::optional<loom::FrozenGraph> frozen = loom::Freeze(graph.Record(), freezeSink);
    ASSERT_TRUE(frozen.has_value());
    const loom::CompiledGraph compiled = CompiledFrom(std::move(*frozen));

    loom::CollectingSink sink;
    std::vector<uint64_t> reported;
    std::vector<loom::PassControl> controls(static_cast<size_t>(compiled.PassCount()));
    const std::source_location here = std::source_location::current();

    EXPECT_FALSE(loom::CancelTriggerKey(compiled, k_Step.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(loom::TriggerKey(compiled, k_Step.ToRef(), controls, here, sink, reported));

    EXPECT_TRUE(loom::CancelTriggerKey(compiled, k_Jump.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls), (std::vector<std::string_view>{ "Iterate.Seed", "Iterate.Count" }));
    EXPECT_FALSE(loom::CancelTriggerKey(compiled, k_Jump.ToRef(), controls, here, sink, reported));

    EXPECT_TRUE(loom::CancelTriggerKey(compiled, k_Telemetry.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(TriggeredNames(compiled, controls), (std::vector<std::string_view>{ "Iterate.Seed" }));

    // one triggered pass of four is enough for true
    EXPECT_TRUE(loom::CancelTriggerKey(compiled, k_Step.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(TriggeredNames(compiled, controls).empty());

    EXPECT_TRUE(loom::TriggerKey(compiled, k_Seed.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(loom::CancelTriggerKey(compiled, k_Seed.ToRef(), controls, here, sink, reported));
    EXPECT_FALSE(loom::CancelTriggerKey(compiled, k_Seed.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(TriggeredNames(compiled, controls).empty());
    EXPECT_EQ(sink.Diagnostics().size(), 0u);

    EXPECT_FALSE(loom::CancelTriggerKey(compiled, k_Tail.ToRef(), controls, here, sink, reported));
    EXPECT_FALSE(loom::TriggerKey(compiled, k_Tail.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM706);
}

// A group with no OnTrigger pass is legal (a batch graph runs the same passes EveryFrame). Only a Trigger of it, which
// fires nothing, reports LM707, once.
TEST(LoomIteration, TriggerOfGroupWithNoOnTriggerPassWarnsOnce)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        const loom::PassGroupScope telemetry = step.OpenGroup(k_Telemetry);
        step.AddDispatch(k_Count, k_EveryFrame, k_Graphics, PlainDispatch);
    };

    graph.AddSequence(k_Step, buildStep);

    loom::CollectingSink freezeSink;
    std::optional<loom::FrozenGraph> frozen = loom::Freeze(graph.Record(), freezeSink);
    ASSERT_TRUE(frozen.has_value());
    EXPECT_EQ(freezeSink.Diagnostics().size(), 0u);

    const loom::CompiledGraph compiled = CompiledFrom(std::move(*frozen));
    loom::CollectingSink sink;
    std::vector<uint64_t> reported;
    std::vector<loom::PassControl> controls(static_cast<size_t>(compiled.PassCount()));
    const std::source_location here = std::source_location::current();

    EXPECT_FALSE(loom::TriggerKey(compiled, k_Telemetry.ToRef(), controls, here, sink, reported));
    EXPECT_FALSE(loom::TriggerKey(compiled, k_Telemetry.ToRef(), controls, here, sink, reported));
    EXPECT_TRUE(TriggeredNames(compiled, controls).empty());

    const loom::Diagnostic& diag = OnlyDiagnostic(sink);
    EXPECT_EQ(diag.Code, loom::DiagnosticCode::LM707);
    EXPECT_EQ(diag.Severity, loom::DiagnosticSeverity::Warning);
    EXPECT_EQ(diag.Pass, k_Telemetry.ToRef());
}

TEST(LoomIteration, FamilyOfZeroPassesIsOutOfRange)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration&)
    {
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddDispatch(k_Seed, k_EveryFrame, k_Graphics, PlainDispatch);
        step.AddIterated(k_Jump, 0u, k_EveryFrame, k_Graphics, buildJump);
    };

    graph.AddSequence(k_Step, buildStep);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM109);
}

TEST(LoomIteration, RingOfOneIsOutOfRange)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    const loom::ResourceRing<loom::Buffer> ring = graph.DeclareRing(NodesDeclaration(0), 1u);
    EXPECT_EQ(ring.Count(), 2u);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM109);
}

TEST(LoomIteration, RingMemberWithHistoryIsAnError)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    const loom::PingPong<loom::Buffer> nodes = graph.DeclarePingPong(NodesDeclaration(1));

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    ASSERT_EQ(sink.Diagnostics().size(), 2u);
    EXPECT_EQ(sink.Diagnostics()[0].Code, loom::DiagnosticCode::LM121);
    EXPECT_EQ(sink.Diagnostics()[0].Resource, nodes.Member(0).ToRef());
    EXPECT_EQ(sink.Diagnostics()[1].Resource, nodes.Member(1).ToRef());
}

// LM306 also fires, since the member has no history; LM121 says why there can be none.
TEST(LoomIteration, BindPreviousOfRingMemberIsAnError)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    const loom::PingPong<loom::Buffer> nodes = graph.DeclarePingPong(NodesDeclaration(0));

    const auto readPrevious = [&nodes](loom::DispatchBuilder& pass)
    {
        PlainDispatch(pass);
        pass.BindPrevious("Nodes", nodes.Last());
    };

    graph.AddDispatch(k_Seed, k_EveryFrame, k_Graphics, readPrevious);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM121));
}

// StaticParams records the value under a key that only the pass has; the params store holds it from Prepare on, so
// no Set is needed and LM703 cannot fire.
TEST(LoomIteration, StaticParamsAreSetAtPrepare)
{
    struct JumpParams
    {
        uint32_t JumpStep;
        uint32_t Level;
    };

    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration& iteration)
    {
        PlainDispatch(pass);
        pass.StaticParams(JumpParams{ .JumpStep = 8u >> iteration.Index, .Level = iteration.Index });
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddIterated(k_Jump, 2u, k_EveryFrame, k_Graphics, buildJump);
    };

    graph.AddSequence(k_Step, buildStep);

    const std::vector<loom::PassRecord>& passes = graph.Record().Sequences[0].Passes;
    ASSERT_EQ(passes[1].Params.size(), 1u);
    const loom::ParamsRecord& record = passes[1].Params[0];
    EXPECT_EQ(record.ByteSize, sizeof(JumpParams));
    EXPECT_EQ(record.Params.Hash, passes[1].Key.Hash ^ loom::k_StaticParamsSalt);
    ASSERT_EQ(record.StaticBytes.size(), sizeof(JumpParams));

    // The compiled table as Uses.cpp writes it, one entry per pass
    std::unique_ptr<loom::CompiledData> data = std::make_unique<loom::CompiledData>();

    for (const loom::PassRecord& pass : passes)
    {
        const loom::ParamsRecord& params = pass.Params[0];
        data->Params.push_back(loom::CompiledParams
        {
            .Key = params.Params,
            .ByteSize = params.ByteSize,
            .Alignment = params.Alignment,
            .StaticBytes = params.StaticBytes,
        });
    }

    const loom::CompiledGraph compiled{ std::move(data) };
    loom::ParamsStore store;
    store.Prepare(compiled);

    ASSERT_TRUE(store.IsSet(1));
    JumpParams stored{};
    std::memcpy(&stored, store.Bytes(1).data(), sizeof(stored));
    EXPECT_EQ(stored.JumpStep, 4u);
    EXPECT_EQ(stored.Level, 1u);
}

// A family is a pass key: a pass of the same name is LM107.
TEST(LoomIteration, FamilyKeyClashesWithPassKey)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildJump = [](loom::DispatchBuilder& pass, const loom::Iteration&)
    {
        PlainDispatch(pass);
    };

    const auto buildStep = [&](loom::SequenceBuilder& step)
    {
        step.AddDispatch(k_Jump, k_EveryFrame, k_Graphics, PlainDispatch);
        step.AddIterated(k_Jump, 2u, k_EveryFrame, k_Graphics, buildJump);
    };

    graph.AddSequence(k_Step, buildStep);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM107);
}
