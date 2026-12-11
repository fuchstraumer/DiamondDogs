#include "AliasLayout.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "Declarations.hpp"
#include "DeviceCapability.hpp"
#include "DeviceRequirements.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "GraphDeviceNeeds.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PlanBarriers.hpp"
#include "Records.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "freeze_test_helpers.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

// RunIf (GPU-predicated passes) with no GPU: what the builder records for a pass and for a group scope, the Freeze
// rules (LM113, LM109, LM122), the read access that orders the predicate's writer first, the conditional rendering
// scope and barrier, the Size requirement (LM401), LM507, the device need and explain. LoomComputeTest runs a
// predicated pass on a device.

using namespace freeze_tests;

namespace
{

    namespace host = loom_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;

    constexpr uint32_t k_Count = 64u;
    constexpr int64_t k_PredicateBytes = 64;

    constexpr loom::ResourceKey<loom::Buffer> k_Predicate{ "Predicate.Gate" };
    constexpr loom::ResourceKey<loom::Buffer> k_Output{ "Predicate.Output" };
    constexpr loom::SequenceKey k_Steps{ "Predicate.Steps" };
    constexpr loom::PassGroupKey k_Solve{ "Predicate.Solve" };
    constexpr loom::PassKey k_WriteGate{ "Predicate.WriteGate" };
    constexpr loom::PassKey k_Work{ "Predicate.Work" };
    constexpr loom::PassKey k_Before{ "Predicate.Before" };
    constexpr loom::PassKey k_Inside{ "Predicate.Inside" };
    constexpr loom::PassKey k_After{ "Predicate.After" };

    // Declaration order is the pass index
    constexpr int32_t k_WriteGatePass = 0;
    constexpr int32_t k_WorkPass = 1;

    // these tests place nothing: every row has its own memory
    const loom::AliasLayout k_NoAliasing{};

    constexpr loom::SyncScope k_ComputeWrite{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::ShaderStorageWrite };
    constexpr loom::SyncScope k_PredicateRead{ .Stages = rhi::PipelineStage::ConditionalRendering,
                                               .Accesses = rhi::Access::ConditionalRenderingRead };

    const rhi::ShaderBundle& SpirvBundle()
    {
        static std::optional<rhi::ShaderBundle> bundle;

        if (!bundle.has_value())
        {
            rhi::ShaderBundleResult<rhi::ShaderBundle> opened = rhi::ShaderBundle::Open(LOOM_TEST_BUNDLE, "spirv");
            EXPECT_TRUE(opened.has_value()) << rhi::ToString(opened.error());
            bundle.emplace(std::move(*opened));
        }

        return *bundle;
    }

    bool SupportsEverything(void*, std::string_view)
    {
        return true;
    }

    loom::CompileInputs Inputs()
    {
        return loom::CompileInputs
        {
            .Bundle = SpirvBundle(),
            .Supports = &SupportsEverything,
            .SupportsUser = nullptr,
            .ShaderLimits = loom::ShaderDeviceLimits
            {
                .MaxWorkgroupMemoryBytes = 49152u,
                .MaxInvocationsPerWorkgroup = 1024u,
                .MaxWorkgroupSizeX = 1024u,
                .MaxWorkgroupSizeY = 1024u,
                .MaxWorkgroupSizeZ = 64u,
                .MaxPushConstantBytes = 256u,
            },
            .Limits = loom::LayoutLimits
            {
                .MaxComputeWorkGroupCountX = 65535u,
                .MaxComputeWorkGroupCountY = 65535u,
                .MaxComputeWorkGroupCountZ = 65535u,
                .MaxColorAttachments = 8u,
                .MaxBoundDescriptorSets = 4u,
                .MaxPerStageDescriptorSamplers = 16u,
                .MaxPerStageDescriptorUniformBuffers = 12u,
                .MaxPerStageDescriptorStorageBuffers = 8u,
                .MaxPerStageDescriptorSampledImages = 16u,
                .MaxPerStageDescriptorStorageImages = 4u,
                .MaxPerStageResources = 128u,
                .MaxUniformBufferRange = 16384u,
                .MaxStorageBufferRange = 134217728u,
                .MaxImageDimension1D = 4096u,
                .MaxImageDimension2D = 4096u,
                .MaxImageDimension3D = 256u,
            },
        };
    }

    // Freeze needs one shader and one dispatch statement, and checks nothing in the shader
    void PlainDispatch(loom::DispatchBuilder& pass)
    {
        pass.Shader("Predicate", "StepCS");
        pass.DispatchThreads(64, 1, 1);
    }

    void RecordNothing(loom::RecordContext&)
    {
    }

    bool HasCode(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        const auto isCode = [code](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == code;
        };

        return std::ranges::any_of(sink.Diagnostics(), isCode);
    }

    loom::BufferDeclaration GateBuffer(int64_t byte_size)
    {
        return loom::BufferDeclaration
        {
            .Key = k_Predicate,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(byte_size),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    loom::BufferDeclaration OutputBuffer(int32_t history_depth)
    {
        return loom::BufferDeclaration
        {
            .Key = k_Output,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(int64_t{ k_Count } * 4),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = history_depth,
            .NoHistoryAction = history_depth > 0 ? loom::OnNoHistory::Clear : loom::OnNoHistory::Invalid
        };
    }

    // WriteGate (HashFillCS) writes the predicate buffer; Work (HashFillCS) writes Output only when word
    // `predicate_offset / 4` of it is non-zero. Output keeps its contents when Work is skipped, so it is Persistent.
    loom::GraphBuilder BuildGateGraph(int64_t gate_bytes, int64_t predicate_offset, int32_t output_history)
    {
        loom::GraphBuilder graph{ "Predicate.Graph", "Predicate.Library" };
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(GateBuffer(gate_bytes));
        graph.Declare(OutputBuffer(output_history));

        const auto writeGate = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Predicate, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = 1u, .count = 1u });
            pass.DispatchThreads(1, 1, 1);
        };

        const auto work = [predicate_offset](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = 2u, .count = k_Count });
            pass.RunIf(k_Predicate, predicate_offset, loom::PredicateSense::NonZero);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph.AddDispatch(k_WriteGate, k_EveryFrame, k_Graphics, writeGate);
        graph.AddDispatch(k_Work, k_EveryFrame, k_Graphics, work);
        return graph;
    }

    std::vector<loom::PipelineReadiness> ReadyPipelines(const loom::CompiledGraph& compiled)
    {
        return std::vector<loom::PipelineReadiness>(static_cast<size_t>(compiled.PipelineCount()),
                                                    loom::PipelineReadiness::Ready);
    }

    std::vector<loom::ResourceState> AllComplete(const loom::CompiledGraph& compiled)
    {
        return std::vector<loom::ResourceState>(compiled.ResourceCount(),
                                                loom::ResourceState{ .Readiness = loom::ResourceReadiness::Complete, .Epoch = 1u });
    }

    const loom::PassUse* UseOf(const loom::CompiledData& data, int32_t pass, int32_t row)
    {
        const loom::CompiledPass& compiled = data.Passes[pass];

        for (int32_t useIndex = compiled.FirstUse; useIndex < compiled.FirstUse + compiled.UseCount; ++useIndex)
        {
            if (data.Uses[useIndex].Resource == row)
            {
                return &data.Uses[useIndex];
            }
        }

        return nullptr;
    }

}

// A pass's own RunIf is one predicate record with the key, the offset and the sense as written.
TEST(LoomPredicate, RunIfRecordsOnePredicate)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto build = [](loom::DispatchBuilder& pass)
    {
        PlainDispatch(pass);
        pass.RunIf(k_Predicate, 8, loom::PredicateSense::Zero);
    };

    graph.AddDispatch(k_Work, k_EveryFrame, k_Graphics, build);

    const loom::PassRecord& pass = graph.Record().Passes[0];
    ASSERT_EQ(pass.Predicates.size(), 1u);
    EXPECT_EQ(pass.Predicates[0].Buffer, k_Predicate.ToRef());
    EXPECT_EQ(pass.Predicates[0].Offset, 8);
    EXPECT_EQ(pass.Predicates[0].Sense, loom::PredicateSense::Zero);
}

// A group scope's RunIf predicates the passes that the scope adds after the call, and no others: not the pass before
// the call, and not the pass after the scope closes. Every one of them still joins the group.
TEST(LoomPredicate, GroupRunIfCoversTheLaterPassesOfTheScope)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto buildSteps = [](loom::SequenceBuilder& steps)
    {
        loom::PassGroupScope solve = steps.OpenGroup(k_Solve);
        steps.AddDispatch(k_Before, k_EveryFrame, k_Graphics, &PlainDispatch);
        solve.RunIf(k_Predicate, 4, loom::PredicateSense::NonZero);
        steps.AddDispatch(k_Inside, k_EveryFrame, k_Graphics, &PlainDispatch);
        solve.Close();
        steps.AddDispatch(k_After, k_EveryFrame, k_Graphics, &PlainDispatch);
    };

    graph.AddSequence(k_Steps, buildSteps);

    const std::vector<loom::PassRecord>& passes = graph.Record().Sequences[0].Passes;
    ASSERT_EQ(passes.size(), 3u);
    EXPECT_TRUE(passes[0].Predicates.empty());
    ASSERT_EQ(passes[1].Predicates.size(), 1u);
    EXPECT_EQ(passes[1].Predicates[0].Buffer, k_Predicate.ToRef());
    EXPECT_EQ(passes[1].Predicates[0].Offset, 4);
    EXPECT_EQ(passes[1].Predicates[0].Sense, loom::PredicateSense::NonZero);
    EXPECT_TRUE(passes[2].Predicates.empty());
    EXPECT_EQ(passes[0].Groups.size(), 1u);
    EXPECT_EQ(passes[1].Groups.size(), 1u);
    EXPECT_TRUE(passes[2].Groups.empty());
}

// Freeze copies the one predicate to the frozen pass, with the predicate's row.
TEST(LoomPredicate, FreezeResolvesThePredicate)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(GateBuffer(k_PredicateBytes));

    const auto build = [](loom::DispatchBuilder& pass)
    {
        PlainDispatch(pass);
        pass.RunIf(k_Predicate, 12, loom::PredicateSense::NonZero);
    };

    graph.AddDispatch(k_Work, k_EveryFrame, k_Graphics, build);

    loom::CollectingSink sink;
    const std::optional<loom::FrozenGraph> frozen = loom::Freeze(graph.Record(), sink);
    ASSERT_TRUE(frozen.has_value());
    EXPECT_TRUE(sink.Diagnostics().empty());

    const loom::FrozenPredicate& predicate = frozen->Passes[0].Predicate;
    ASSERT_TRUE(predicate.Buffer.IsValid());
    EXPECT_EQ(frozen->Resources[predicate.Buffer.Value].Key, k_Predicate.ToRef());
    EXPECT_EQ(predicate.Offset, 12);
    EXPECT_EQ(predicate.Sense, loom::PredicateSense::NonZero);
}

// Vulkan cannot nest conditional rendering: a pass with its own RunIf inside a predicated scope is LM113.
TEST(LoomPredicate, TwoPredicatesAreLM113)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(GateBuffer(k_PredicateBytes));

    const auto buildInside = [](loom::DispatchBuilder& pass)
    {
        PlainDispatch(pass);
        pass.RunIf(k_Predicate, 0, loom::PredicateSense::Zero);
    };

    const auto buildSteps = [&buildInside](loom::SequenceBuilder& steps)
    {
        loom::PassGroupScope solve = steps.OpenGroup(k_Solve);
        solve.RunIf(k_Predicate, 4, loom::PredicateSense::NonZero);
        steps.AddDispatch(k_Inside, k_EveryFrame, k_Graphics, buildInside);
    };

    graph.AddSequence(k_Steps, buildSteps);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    const loom::Diagnostic& diagnostic = OnlyDiagnostic(sink);
    EXPECT_EQ(diagnostic.Code, loom::DiagnosticCode::LM113);
    EXPECT_EQ(diagnostic.Pass, k_Inside.ToRef());
}

// A Record pass in a predicated scope is LM122: Loom cannot put the callback's commands under the predicate.
TEST(LoomPredicate, RecordPassInAPredicatedScopeIsLM122)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(GateBuffer(k_PredicateBytes));
    graph.Declare(MakeBuffer());

    const auto buildRecord = [](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Data, loom::ResourceAccess::ReadWrite, loom::BufferUse::Storage);
        pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
    };

    const auto buildSteps = [&buildRecord](loom::SequenceBuilder& steps)
    {
        loom::PassGroupScope solve = steps.OpenGroup(k_Solve);
        solve.RunIf(k_Predicate, 0, loom::PredicateSense::NonZero);
        steps.AddRecord(k_Inside, k_EveryFrame, k_Graphics, buildRecord);
    };

    graph.AddSequence(k_Steps, buildSteps);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    const loom::Diagnostic& diagnostic = OnlyDiagnostic(sink);
    EXPECT_EQ(diagnostic.Code, loom::DiagnosticCode::LM122);
    EXPECT_EQ(diagnostic.Pass, k_Inside.ToRef());
}

// vkCmdBeginConditionalRenderingEXT needs a 4-byte aligned offset: 6 is LM109.
TEST(LoomPredicate, UnalignedOffsetIsLM109)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(GateBuffer(k_PredicateBytes));

    const auto build = [](loom::DispatchBuilder& pass)
    {
        PlainDispatch(pass);
        pass.RunIf(k_Predicate, 6, loom::PredicateSense::NonZero);
    };

    graph.AddDispatch(k_Work, k_EveryFrame, k_Graphics, build);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM109);
}

// The predicate is a read: Order puts its writer first (a DataFlow edge, so the passes are on two levels), the use
// has the conditional rendering scope, and the batch before Work makes WriteGate's write visible to it.
TEST(LoomPredicate, ThePredicateIsAReadWithItsOwnBarrier)
{
    const loom::GraphBuilder graph = BuildGateGraph(k_PredicateBytes, 0, 0);
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    ASSERT_TRUE(compiled.has_value());
    EXPECT_EQ(sink.ErrorCount(), 0);

    const loom::CompiledData& data = compiled->Data();
    const int32_t gate = compiled->ResourceIndexOf(k_Predicate.ToRef());
    ASSERT_EQ(data.Ordered.Passes.size(), 2u);
    EXPECT_EQ(data.Ordered.Passes[0].Value, k_WriteGatePass);
    EXPECT_EQ(data.Ordered.Passes[1].Value, k_WorkPass);
    EXPECT_EQ(data.Ordered.Levels[k_WorkPass], 1);

    const loom::PassUse* use = UseOf(data, k_WorkPass, gate);
    ASSERT_NE(use, nullptr);
    EXPECT_EQ(use->Access, loom::ResourceAccess::Read);
    EXPECT_EQ(use->Scope, k_PredicateRead);

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);
    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);

    ASSERT_EQ(plan.Batches.size(), 1u);
    EXPECT_EQ(plan.Batches[0].BeforeRun, 1);
    ASSERT_EQ(plan.Batches[0].Count, 1);
    const loom::PlannedBarrier& barrier = plan.Barriers[plan.Batches[0].FirstBarrier];
    EXPECT_EQ(barrier.Resource, gate);
    EXPECT_EQ(barrier.Before, k_ComputeWrite);
    EXPECT_EQ(barrier.After, k_PredicateRead);
}

// The predicate needs 4 bytes from its offset: offset 64 in a 64-byte buffer is LM401.
TEST(LoomPredicate, APredicatePastTheEndIsLM401)
{
    const loom::GraphBuilder graph = BuildGateGraph(k_PredicateBytes, k_PredicateBytes, 0);
    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Compile(graph, Inputs(), sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM401));
}

// A predicated writer of a history ring is LM507: a skipped pass would leave this frame's copy stale while the ring
// advances.
TEST(LoomPredicate, APredicatedHistoryWriterIsLM507)
{
    const loom::GraphBuilder graph = BuildGateGraph(k_PredicateBytes, 0, 1);
    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Compile(graph, Inputs(), sink).has_value());
    ASSERT_TRUE(HasCode(sink, loom::DiagnosticCode::LM507));

    const auto isLM507 = [](const loom::Diagnostic& diagnostic)
    {
        return diagnostic.Code == loom::DiagnosticCode::LM507;
    };

    const auto found = std::ranges::find_if(sink.Diagnostics(), isLM507);
    EXPECT_EQ(found->Pass, k_Work.ToRef());
    EXPECT_EQ(found->Resource, k_Output.ToRef());
}

// A RunIf pass makes the graph require ConditionalRendering; GatherDeviceNeeds reads the builder's records.
TEST(LoomPredicate, ARunIfPassRequiresConditionalRendering)
{
    const loom::GraphBuilder graph = BuildGateGraph(k_PredicateBytes, 0, 0);
    const loom::GraphDeviceNeeds needs = loom::GatherDeviceNeeds(graph, "Predicate.ldmanifest");

    const auto isConditionalRendering = [](const bootstrap::Need& need)
    {
        return need.Neutral == bootstrap::DeviceCapability::ConditionalRendering;
    };

    const auto found = std::ranges::find_if(needs.Needs, isConditionalRendering);
    ASSERT_NE(found, needs.Needs.end());
    EXPECT_EQ(found->Level, bootstrap::NeedLevel::Required);
}

// Explain shows the predicate under the pass, because the CPU cannot know whether the pass ran.
TEST(LoomPredicate, ExplainShowsThePredicate)
{
    const loom::GraphBuilder graph = BuildGateGraph(k_PredicateBytes, 4, 0);
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    ASSERT_TRUE(compiled.has_value());

    const std::string explained = loom::ExplainOrder(*compiled);
    EXPECT_NE(explained.find("runs if Predicate.Gate[4] is non-zero"), std::string::npos) << explained;
}
