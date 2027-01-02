#include "profile_test_helpers.hpp"
#include "Compile.hpp"
#include "DecideRuns.hpp"
#include "FramePlan.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomDiagnostic.hpp"
#include "PassStatements.hpp"
#include "PlanBarriers.hpp"
#include "PlanQueues.hpp"
#include "ShaderBundle.hpp"
#include "freeze/FrozenGraph.hpp"
#include "order/OrderedGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <format>
#include <numeric>
#include <utility>
#include <gtest/gtest.h>

namespace profile_tests
{

namespace
{

    const rhi::ShaderBundle& BundleOf(std::string_view profile);
    bool SupportsEverything(void*, std::string_view);
    loom::CompileInputs InputsFor(std::string_view profile);
    std::string CodesOf(const loom::CollectingSink& sink);
    std::string TextOf(const loom::FramePlan& plan);

}

std::optional<loom::CompiledGraph> CompileClean(const loom::GraphBuilder& graph, std::string_view profile)
{
    loom::CollectingSink sink;
    std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, InputsFor(profile), sink);
    EXPECT_EQ(sink.ErrorCount(), 0) << profile << "\n" << CodesOf(sink);

    for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
    {
        EXPECT_NE(diagnostic.Code, loom::DiagnosticCode::LM310) << "the label on `hash` must give no warning";
    }

    return compiled;
}

void ExpectSameCompile(const loom::CompiledData& bound, const loom::CompiledData& addresses)
{
    EXPECT_EQ(bound.Ordered.Levels, addresses.Ordered.Levels);
    ASSERT_EQ(bound.Ordered.Edges.size(), addresses.Ordered.Edges.size());

    for (size_t index = 0u; index < bound.Ordered.Edges.size(); ++index)
    {
        const loom::OrderEdge& lhs = bound.Ordered.Edges[index];
        const loom::OrderEdge& rhs = addresses.Ordered.Edges[index];
        EXPECT_EQ(lhs.From.Value, rhs.From.Value) << "edge " << index;
        EXPECT_EQ(lhs.To.Value, rhs.To.Value) << "edge " << index;
        EXPECT_EQ(lhs.Reason, rhs.Reason) << "edge " << index;
        EXPECT_EQ(lhs.Resource.Value, rhs.Resource.Value) << "edge " << index;
    }

    ASSERT_EQ(bound.Passes.size(), addresses.Passes.size());

    for (size_t pass = 0u; pass < bound.Passes.size(); ++pass)
    {
        ASSERT_EQ(bound.Passes[pass].UseCount, addresses.Passes[pass].UseCount) << "pass " << pass;

        // slot order follows the placement, which the profiles do not share, so each use is found by its row
        for (int32_t use = 0; use < bound.Passes[pass].UseCount; ++use)
        {
            const loom::PassUse& lhs = bound.Uses[bound.Passes[pass].FirstUse + use];
            int32_t matches = 0;

            for (int32_t other = 0; other < addresses.Passes[pass].UseCount; ++other)
            {
                const loom::PassUse& rhs = addresses.Uses[addresses.Passes[pass].FirstUse + other];
                const bool same = lhs.Resource == rhs.Resource && lhs.Access == rhs.Access && lhs.Scope == rhs.Scope &&
                                  lhs.Layout == rhs.Layout && lhs.Initializes == rhs.Initializes &&
                                  lhs.Previous == rhs.Previous && lhs.FrameStart == rhs.FrameStart;
                matches += same ? 1 : 0;
            }

            EXPECT_EQ(matches, 1) << "pass " << pass << ", row " << lhs.Resource;
        }
    }
}

std::vector<std::string> PlansOf(const loom::CompiledGraph& compiled, const loom::AliasLayout& aliases, int32_t frames)
{
    const loom::CompiledData& data = compiled.Data();
    const loom::ResourceState complete{ .Readiness = loom::ResourceReadiness::Complete, .Epoch = 1u };
    const std::vector<loom::ResourceState> resources(static_cast<size_t>(data.RowCount), complete);
    const std::vector<loom::PipelineReadiness> pipelines(static_cast<size_t>(compiled.PipelineCount()),
                                                         loom::PipelineReadiness::Ready);
    std::vector<loom::PassControl> controls(static_cast<size_t>(compiled.PassCount()));
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());
    std::vector<loom::QueueLane> lanes;
    bool async = false;

    for (const loom::FrozenPass& pass : data.Frozen.Passes)
    {
        const bool compute = pass.Affinity == loom::QueueAffinity::AsyncCompute;
        lanes.push_back(compute ? loom::QueueLane::Compute : loom::QueueLane::Graphics);
        async = async || compute;
    }

    const std::vector<uint8_t> readsFrame(lanes.size(), uint8_t{ 0u });
    const loom::QueueInputs queueInputs{ .PassLanes = lanes, .ReadsFrameConstants = readsFrame };
    loom::FramePlan plan;
    loom::QueueSyncState queues;
    loom::PrepareFramePlan(compiled, plan);

    if (async)
    {
        loom::PrepareQueueSync(compiled, queues, plan);
    }

    std::vector<std::string> plans;

    for (int64_t frame = 0; frame < frames; ++frame)
    {
        loom::DecideRuns(compiled, resources, pipelines, controls, sync, frame, plan);
        loom::PlanBarriers(compiled, resources, sync, aliases, frame, plan);

        if (async)
        {
            loom::PlanQueues(compiled, queueInputs, frame, queues, plan);
        }

        loom::CommitRuns(compiled, plan, controls);
        plans.push_back(TextOf(plan));
    }

    return plans;
}

std::vector<int32_t> PhasesOf(const loom::CompiledData& data)
{
    std::vector<int32_t> phases;

    for (const loom::BoundPass& bound : data.BoundPasses)
    {
        int32_t phase = 1;

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            const loom::ResourceIndex resource = data.Slots[slotIndex].Resource;
            phase = resource.IsValid() ? std::lcm(phase, data.CopyCounts[resource.Value]) : phase;
        }

        phases.push_back(phase);
    }

    return phases;
}

loom::DiagnosticCode OnlyErrorOf(const loom::GraphBuilder& graph, std::string_view profile, std::string_view binding)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Compile(graph, InputsFor(profile), sink).has_value());

    if (sink.Diagnostics().size() != 1u)
    {
        ADD_FAILURE() << profile << ": expected one diagnostic\n" << CodesOf(sink);
        return loom::DiagnosticCode::Invalid;
    }

    const loom::Diagnostic& diagnostic = sink.Diagnostics().front();
    EXPECT_EQ(diagnostic.Binding, binding);
    EXPECT_NE(diagnostic.Pass.Hash, 0u);
    return diagnostic.Code;
}

namespace
{

    const rhi::ShaderBundle& BundleOf(std::string_view profile)
    {
        static std::optional<rhi::ShaderBundle> bound;
        static std::optional<rhi::ShaderBundle> addresses;
        std::optional<rhi::ShaderBundle>& slot = profile == k_BoundProfile ? bound : addresses;

        if (!slot.has_value())
        {
            rhi::ShaderBundleResult<rhi::ShaderBundle> opened = rhi::ShaderBundle::Open(LOOM_TEST_BUNDLE, profile);
            EXPECT_TRUE(opened.has_value()) << rhi::ToString(opened.error());
            slot.emplace(std::move(*opened));
        }

        return *slot;
    }

    bool SupportsEverything(void*, std::string_view)
    {
        return true;
    }

    loom::CompileInputs InputsFor(std::string_view profile)
    {
        return loom::CompileInputs
        {
            .Bundle = BundleOf(profile),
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

    std::string CodesOf(const loom::CollectingSink& sink)
    {
        std::string text;

        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            text += loom::FormatText(diagnostic);
        }

        return text;
    }

    std::string TextOf(const loom::FramePlan& plan)
    {
        std::string text;

        for (const loom::BarrierBatch& batch : plan.Batches)
        {
            // the order of the barriers in one batch has no meaning, and it follows the slot order: sort them
            std::vector<std::string> lines;

            for (int32_t index = batch.FirstBarrier; index < batch.FirstBarrier + batch.Count; ++index)
            {
                const loom::PlannedBarrier& barrier = plan.Barriers[index];
                std::string line = std::format("  barrier copy {} {:x}/{:x} -> {:x}/{:x} takeover {} layout {} -> {}", barrier.Resource,
                                               static_cast<uint64_t>(barrier.Before.Stages),
                                               static_cast<uint64_t>(barrier.Before.Accesses),
                                               static_cast<uint64_t>(barrier.After.Stages),
                                               static_cast<uint64_t>(barrier.After.Accesses), barrier.Takeover,
                                               static_cast<int64_t>(barrier.OldLayout), static_cast<int64_t>(barrier.NewLayout));

                if (!plan.BarrierSegments.empty())
                {
                    line += std::format(" segments {} {}", plan.BarrierSegments[index][0], plan.BarrierSegments[index][1]);
                }

                lines.push_back(std::move(line));
            }

            std::ranges::sort(lines);
            text += std::format("batch before run {}\n", batch.BeforeRun);

            for (const std::string& line : lines)
            {
                text += line + "\n";
            }
        }

        for (size_t run = 0u; run < plan.Runs.size(); ++run)
        {
            text += std::format("run {}", plan.Runs[run]);
            text += plan.RunSegments.empty() ? "\n" : std::format(" segment {}\n", plan.RunSegments[run]);
        }

        for (const loom::QueueSegment& segment : plan.Segments)
        {
            text += std::format("segment lane {} signals {} waits {}\n", static_cast<int32_t>(segment.Lane), segment.Value,
                                segment.WaitValue);
        }

        return text;
    }

}

}
