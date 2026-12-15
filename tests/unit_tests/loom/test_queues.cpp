#include "AliasLayout.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PlanBarriers.hpp"
#include "PlanQueues.hpp"
#include "Records.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "alias/Packing.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "freeze_test_helpers.hpp"
#include "utility/Delegate.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

// Async compute with no GPU: LM124 (graphics work on the async queue), aliasing per queue, and PlanQueues (the
// segments, their waits, the barriers per lane, LoomFrame, and the state carried to the next Tick). LoomAsyncTest
// runs the same split on a device.

using namespace freeze_tests;

namespace
{

    namespace host = loom_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;

    constexpr uint32_t k_Count = 64u;
    constexpr loom::QueueAffinity k_Async = loom::QueueAffinity::AsyncCompute;

    constexpr loom::ResourceKey<loom::Buffer> k_Shared{ "Queues.Shared" };
    constexpr loom::ResourceKey<loom::Buffer> k_Values{ "Queues.Values" };
    constexpr loom::PassKey k_Produce{ "Queues.Produce" };
    constexpr loom::PassKey k_Consume{ "Queues.Consume" };

    // Declaration order is the pass index
    constexpr int32_t k_ProducePass = 0;
    constexpr int32_t k_ConsumePass = 1;

    constexpr size_t k_GraphicsLane = static_cast<size_t>(loom::QueueLane::Graphics);
    constexpr size_t k_ComputeLane = static_cast<size_t>(loom::QueueLane::Compute);

    const loom::AliasLayout k_NoAliasing{};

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

    bool HasCode(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        const auto isCode = [code](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == code;
        };

        return std::ranges::any_of(sink.Diagnostics(), isCode);
    }

    void RecordNothing(loom::RecordContext&)
    {
    }

    loom::BufferDeclaration FrameBuffer(loom::ResourceKey<loom::Buffer> key)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(int64_t{ k_Count } * 4),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    // Produce (HashFillCS) writes Shared; Consume (ReadCS) reads it as CountersIn and writes Values. One data edge,
    // so the passes are on levels 0 and 1. Each pass's queue is a parameter.
    loom::GraphBuilder BuildProduceConsume(loom::QueueAffinity produce, loom::QueueAffinity consume)
    {
        loom::GraphBuilder graph{ "Queues.Graph", "Queues.Library" };
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(FrameBuffer(k_Shared));
        graph.Declare(FrameBuffer(k_Values));

        const auto producePass = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Shared, loom::AccessModifier::WriteOnly);
            pass.StaticParams(FillParams{ .seed = 1u, .count = k_Count });
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto consumePass = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomSizeTest", "ReadCS");
            pass.Bind("CountersIn", k_Shared);
            pass.Bind("Values", k_Values, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph.AddDispatch(k_Produce, k_EveryFrame, produce, producePass);
        graph.AddDispatch(k_Consume, k_EveryFrame, consume, consumePass);
        return graph;
    }

    // One Tick's plans, against state that the test carries from Tick to Tick
    struct QueueHarness
    {
        const loom::CompiledGraph& Compiled;
        loom::FramePlan Plan;
        std::vector<loom::ResourceState> Resources;
        std::vector<loom::PipelineReadiness> Pipelines;
        std::vector<loom::PassControl> Controls;
        std::vector<loom::ResourceSync> Sync;
        loom::QueueSyncState Queues;
        std::vector<loom::QueueLane> Lanes;
        std::vector<uint8_t> ReadsFrame;
    };

    QueueHarness MakeHarness(const loom::CompiledGraph& compiled, std::vector<loom::QueueLane> lanes)
    {
        QueueHarness harness
        {
            .Compiled = compiled,
            .Resources = std::vector<loom::ResourceState>(compiled.ResourceCount(),
                                                          loom::ResourceState{ .Readiness = loom::ResourceReadiness::Complete, .Epoch = 1u }),
            .Pipelines = std::vector<loom::PipelineReadiness>(static_cast<size_t>(compiled.PipelineCount()),
                                                              loom::PipelineReadiness::Ready),
            .Controls = std::vector<loom::PassControl>(static_cast<size_t>(compiled.PassCount())),
            .Sync = std::vector<loom::ResourceSync>(compiled.Data().CopyRows.size()),
            .Lanes = std::move(lanes),
            .ReadsFrame = std::vector<uint8_t>(static_cast<size_t>(compiled.PassCount()), uint8_t{ 0u }),
        };

        loom::PrepareFramePlan(compiled, harness.Plan);
        loom::PrepareQueueSync(compiled, harness.Queues, harness.Plan);
        return harness;
    }

    void PlanTick(QueueHarness& harness, int64_t frame_index, bool writes_frame_constants)
    {
        loom::DecideRuns(harness.Compiled, harness.Resources, harness.Pipelines, harness.Controls, harness.Sync, frame_index,
                         harness.Plan);
        loom::PlanBarriers(harness.Compiled, harness.Resources, harness.Sync, k_NoAliasing, frame_index, harness.Plan);

        const loom::QueueInputs inputs
        {
            .PassLanes = harness.Lanes,
            .ReadsFrameConstants = harness.ReadsFrame,
            .WritesFrameConstants = writes_frame_constants,
            .FrameStartWrites = {},
        };

        loom::PlanQueues(harness.Compiled, inputs, frame_index, harness.Queues, harness.Plan);
        loom::CommitRuns(harness.Compiled, harness.Plan, harness.Controls);
    }

    std::optional<loom::CompiledGraph> CompileClean(const loom::GraphBuilder& graph)
    {
        loom::CollectingSink sink;
        std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
        EXPECT_EQ(sink.ErrorCount(), 0);

        // the graph's last outputs have no reader (LM504, LM505 warnings): only errors fail
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            if (diagnostic.Severity == loom::DiagnosticSeverity::Error)
            {
                ADD_FAILURE() << "LM" << static_cast<int32_t>(diagnostic.Code) << " at line " << diagnostic.Where.line();
            }

        }

        return compiled;
    }

}

// A Draw pass cannot run on the async queue: LM124.
TEST(LoomQueues, AnAsyncDrawPassIsLM124)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };

    const auto build = [](loom::DrawBuilder&)
    {
    };

    graph.AddDraw(k_First, k_EveryFrame, k_Async, build);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM124));
}

// A Record pass on the async queue may use storage, and nothing that needs a graphics queue: a vertex buffer is LM124.
TEST(LoomQueues, AnAsyncRecordPassWithAVertexUseIsLM124)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(MakeBuffer());

    const auto build = [](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Data, loom::ResourceAccess::Read, loom::BufferUse::Vertex);
        pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
    };

    graph.AddRecord(k_First, k_EveryFrame, k_Async, build);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(OnlyDiagnostic(sink).Code, loom::DiagnosticCode::LM124);
}

TEST(LoomQueues, AnAsyncRecordPassWithStorageUsesFreezes)
{
    loom::GraphBuilder graph{ "Test", "TestShaders" };
    graph.Declare(MakeBuffer());

    const auto build = [](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Data, loom::ResourceAccess::ReadWrite, loom::BufferUse::Storage);
        pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
    };

    graph.AddRecord(k_First, k_EveryFrame, k_Async, build);

    loom::CollectingSink sink;
    EXPECT_TRUE(loom::Freeze(graph.Record(), sink).has_value());
    EXPECT_EQ(sink.ErrorCount(), 0);
}

// A row that both queues use is no alias candidate; a row of one queue is, with that queue.
TEST(LoomQueues, AliasCandidatesCarryTheirQueue)
{
    const std::optional<loom::CompiledGraph> compiled = CompileClean(BuildProduceConsume(k_Async, k_Graphics));
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const int32_t shared = compiled->ResourceIndexOf(k_Shared.ToRef());
    const int32_t values = compiled->ResourceIndexOf(k_Values.ToRef());

    const auto candidateOf = [&data](int32_t row) -> const loom::AliasCandidate*
    {
        for (const loom::AliasCandidate& candidate : data.AliasCandidates)
        {
            if (candidate.Row == row)
            {
                return &candidate;
            }

        }

        return nullptr;
    };

    EXPECT_EQ(candidateOf(shared), nullptr);
    const loom::AliasCandidate* consumed = candidateOf(values);
    ASSERT_NE(consumed, nullptr);
    EXPECT_EQ(consumed->Queue, k_Graphics);
}

// Two candidates whose levels never overlap share a heap only when one queue uses both.
TEST(LoomQueues, RowsOfTwoQueuesNeverShareAHeap)
{
    const loom::MemoryNeed need{ .Size = 1024u, .Alignment = 256u, .MemoryTypeBits = 1u };
    const std::array<loom::MemoryNeed, 2> needs{ need, need };

    const std::array<loom::AliasCandidate, 2> sameQueue
    {
        loom::AliasCandidate{ .Row = 0, .FirstLevel = 0, .LastLevel = 0, .Class = loom::AliasClass::Buffer, .Queue = k_Async },
        loom::AliasCandidate{ .Row = 1, .FirstLevel = 1, .LastLevel = 1, .Class = loom::AliasClass::Buffer, .Queue = k_Async },
    };

    const std::array<loom::AliasCandidate, 2> twoQueues
    {
        loom::AliasCandidate{ .Row = 0, .FirstLevel = 0, .LastLevel = 0, .Class = loom::AliasClass::Buffer, .Queue = k_Async },
        loom::AliasCandidate{ .Row = 1, .FirstLevel = 1, .LastLevel = 1, .Class = loom::AliasClass::Buffer, .Queue = k_Graphics },
    };

    EXPECT_EQ(loom::PackAliases(sameQueue, needs, 2).Heaps.size(), 1u);
    EXPECT_TRUE(loom::PackAliases(twoQueues, needs, 2).Heaps.empty());
}

// With every pass on the graphics lane (no compute queue), the frame is one segment that waits for nothing.
TEST(LoomQueues, OneLaneIsOneSegment)
{
    const std::optional<loom::CompiledGraph> compiled = CompileClean(BuildProduceConsume(k_Async, k_Graphics));
    ASSERT_TRUE(compiled.has_value());

    QueueHarness harness = MakeHarness(*compiled, { loom::QueueLane::Graphics, loom::QueueLane::Graphics });
    PlanTick(harness, 0, false);

    ASSERT_EQ(harness.Plan.Segments.size(), 1u);
    EXPECT_EQ(harness.Plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(harness.Plan.Segments[0].WaitValue, 0u);
    EXPECT_EQ(harness.Plan.RunSegments, (std::vector<int32_t>{ 0, 0 }));
    EXPECT_EQ(harness.Plan.FirstSegments[k_ComputeLane], -1);
}

// Compute writes, graphics reads. Frame 0: the graphics segment waits for the compute segment, and the barrier goes
// to the graphics lane only. Frame 1: the compute write waits for frame 0's graphics read (a write after a read on
// the other queue), and graphics waits for the new compute value.
TEST(LoomQueues, ACrossQueueReadWaitsForTheWriter)
{
    const std::optional<loom::CompiledGraph> compiled = CompileClean(BuildProduceConsume(k_Async, k_Graphics));
    ASSERT_TRUE(compiled.has_value());
    ASSERT_EQ(compiled->Data().Ordered.Levels[k_ConsumePass], 1);

    QueueHarness harness = MakeHarness(*compiled, { loom::QueueLane::Compute, loom::QueueLane::Graphics });
    PlanTick(harness, 0, false);

    const loom::FramePlan& plan = harness.Plan;
    ASSERT_EQ(plan.Runs, (std::vector<int32_t>{ k_ProducePass, k_ConsumePass }));
    ASSERT_EQ(plan.Segments.size(), 2u);
    // the graphics lane had no frame-start work, so its first segment takes the wait
    EXPECT_EQ(plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[0].Value, 1u);
    EXPECT_EQ(plan.Segments[0].WaitValue, 1u);
    EXPECT_EQ(plan.Segments[1].Lane, loom::QueueLane::Compute);
    EXPECT_EQ(plan.Segments[1].Value, 1u);
    EXPECT_EQ(plan.Segments[1].WaitValue, 0u);
    EXPECT_EQ(plan.RunSegments, (std::vector<int32_t>{ 1, 0 }));

    ASSERT_EQ(plan.Batches.size(), 1u);
    const int32_t barrier = plan.Batches[0].FirstBarrier;
    EXPECT_EQ(plan.BarrierSegments[barrier][k_GraphicsLane], 0);
    EXPECT_EQ(plan.BarrierSegments[barrier][k_ComputeLane], -1);

    PlanTick(harness, 1, false);

    ASSERT_EQ(plan.Segments.size(), 2u);
    EXPECT_EQ(plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[0].Value, 2u);
    EXPECT_EQ(plan.Segments[0].WaitValue, 2u);
    EXPECT_EQ(plan.Segments[1].Lane, loom::QueueLane::Compute);
    EXPECT_EQ(plan.Segments[1].Value, 2u);
    EXPECT_EQ(plan.Segments[1].WaitValue, 1u);
}

// Graphics writes, compute reads: the compute segment waits for the graphics segment that holds the write.
TEST(LoomQueues, AComputeReadWaitsForAGraphicsWrite)
{
    const std::optional<loom::CompiledGraph> compiled = CompileClean(BuildProduceConsume(k_Graphics, k_Async));
    ASSERT_TRUE(compiled.has_value());

    QueueHarness harness = MakeHarness(*compiled, { loom::QueueLane::Graphics, loom::QueueLane::Compute });
    PlanTick(harness, 0, false);

    const loom::FramePlan& plan = harness.Plan;
    ASSERT_EQ(plan.Segments.size(), 2u);
    EXPECT_EQ(plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[1].Lane, loom::QueueLane::Compute);
    EXPECT_EQ(plan.Segments[1].WaitValue, plan.Segments[0].Value);
    EXPECT_EQ(plan.RunSegments, (std::vector<int32_t>{ 0, 1 }));
    EXPECT_EQ(plan.LastSegments[k_GraphicsLane], 0);
    EXPECT_EQ(plan.LastSegments[k_ComputeLane], 1);
}

// LoomFrame is written by the graphics lane at frame start: a compute pass that reads it waits for that segment, and
// the next frame's write waits for the compute read.
TEST(LoomQueues, LoomFrameReadsOnComputeWaitForTheFrameStart)
{
    const std::optional<loom::CompiledGraph> compiled = CompileClean(BuildProduceConsume(k_Async, k_Graphics));
    ASSERT_TRUE(compiled.has_value());

    QueueHarness harness = MakeHarness(*compiled, { loom::QueueLane::Compute, loom::QueueLane::Graphics });
    harness.ReadsFrame[k_ProducePass] = 1u;
    PlanTick(harness, 0, true);

    const loom::FramePlan& plan = harness.Plan;
    // graphics 1 (frame start), compute 1 (waits for it), graphics 2 (waits for compute 1)
    ASSERT_EQ(plan.Segments.size(), 3u);
    EXPECT_EQ(plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[0].WaitValue, 0u);
    EXPECT_EQ(plan.Segments[1].Lane, loom::QueueLane::Compute);
    EXPECT_EQ(plan.Segments[1].WaitValue, plan.Segments[0].Value);
    EXPECT_EQ(plan.Segments[2].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[2].WaitValue, plan.Segments[1].Value);
    EXPECT_EQ(plan.FirstSegments[k_GraphicsLane], 0);
    EXPECT_EQ(plan.LastSegments[k_GraphicsLane], 2);

    PlanTick(harness, 1, true);

    // the frame-start write waits for frame 0's compute read of LoomFrame (compute value 1)
    EXPECT_EQ(plan.Segments[0].Lane, loom::QueueLane::Graphics);
    EXPECT_EQ(plan.Segments[0].WaitValue, 1u);
}
