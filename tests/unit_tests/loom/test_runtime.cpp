#include "AliasLayout.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "LoomDeviceLimits.hpp"
#include "PlanBarriers.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HostRows.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "ParamsStore.hpp"
#include "PassBuilders.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "ShaderLibraryTypes.hpp"
#include "alias/Packing.hpp"
#include "compile/CompiledData.hpp"
#include "freeze_test_helpers.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

// The core runtime with no GPU (spec step 5): Compile's tables, DecideRuns, PlanBarriers and the params store, on the
// two passes of LoomComputeTest. HashFillCS writes Output (level 0); HashAgainCS reads it and writes Output2 (level 1).
// The readiness values are written by hand, as the backend would poll them.

using namespace freeze_tests;

namespace
{
    // Every pipeline made: the tests that are not about pipeline readiness
    std::vector<loom::PipelineReadiness> ReadyPipelines(const loom::CompiledGraph& compiled)
    {
        return std::vector<loom::PipelineReadiness>(static_cast<size_t>(compiled.PipelineCount()),
                                                    loom::PipelineReadiness::Ready);
    }

    // these tests place nothing: every row has its own memory
    const loom::AliasLayout k_NoAliasing{};

    namespace host = loom_test_shaders;
    using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Spirv>;
    using AgainParams = host::LoomHashFill::HashAgainCS::Params<host::CookProfile::Spirv>;

    constexpr uint32_t k_Count = 4099u;
    constexpr int64_t k_Bytes = int64_t{ k_Count } * 4;

    constexpr loom::ResourceKey<loom::Buffer> k_Output{ "Runtime.Output" };
    constexpr loom::ResourceKey<loom::Buffer> k_Output2{ "Runtime.Output2" };
    constexpr loom::PassKey k_Fill{ "Runtime.Fill" };
    constexpr loom::PassKey k_Again{ "Runtime.Again" };
    constexpr loom::ParamsKey<FillParams> k_FillParams{ "Runtime.FillParams" };
    constexpr loom::ParamsKey<AgainParams> k_AgainParams{ "Runtime.AgainParams" };

    // Declaration order is the pass index: Fill is 0, Again is 1. Output is row 0 (imported), Output2 row 1.
    constexpr int32_t k_FillPass = 0;
    constexpr int32_t k_AgainPass = 1;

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

    void BuildHashGraph(loom::GraphBuilder& graph, loom::RunPolicy fill_policy, loom::RunPolicy again_policy)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = k_Bytes });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output2,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_Output);
            pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph.AddDispatch(k_Fill, fill_policy, k_Graphics, fill);
        graph.AddDispatch(k_Again, again_policy, k_Graphics, again);
    }

    std::optional<loom::CompiledGraph> CompileHashGraphWith(loom::RunPolicy fill_policy,
                                                            loom::RunPolicy again_policy,
                                                            loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
        BuildHashGraph(graph, fill_policy, again_policy);
        return loom::Compile(graph, Inputs(), sink);
    }

    std::optional<loom::CompiledGraph> CompileHashGraph(loom::RunPolicy fill_policy, loom::CollectingSink& sink)
    {
        return CompileHashGraphWith(fill_policy, k_EveryFrame, sink);
    }

    // One Tick's decisions and the commit after its submit. Returns the passes that ran.
    std::vector<int32_t> DecideAndCommit(const loom::CompiledGraph& compiled,
                                         std::span<const loom::ResourceState> resources,
                                         std::span<loom::PassControl> controls,
                                         loom::FramePlan& plan)
    {
        loom::DecideRuns(compiled, resources, ReadyPipelines(compiled), controls, {}, 0, plan);
        loom::CommitRuns(compiled, plan, controls);
        return plan.Runs;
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

    // Step 6: images, samplers and history rings, on LoomImageTest's shaders. Paint writes Painted (storage); Sample
    // samples it and the imported Lut; Accumulate reads last frame's Counter and writes this frame's.
    using PaintParams = host::LoomImages::PaintCS::Params<host::CookProfile::Spirv>;
    using SampleParams = host::LoomImages::SampleCS::Params<host::CookProfile::Spirv>;
    using AccumulateParams = host::LoomImages::AccumulateCS::Params<host::CookProfile::Spirv>;

    constexpr loom::ResourceKey<loom::Image> k_Painted{ "Images.Painted" };
    constexpr loom::ResourceKey<loom::Image> k_Lut{ "Images.Lut" };
    constexpr loom::ResourceKey<loom::Sampler> k_Point{ "Images.Point" };
    constexpr loom::ResourceKey<loom::Buffer> k_Sampled{ "Images.Sampled" };
    constexpr loom::ResourceKey<loom::Buffer> k_Counter{ "Images.Counter" };
    constexpr loom::PassKey k_Paint{ "Images.Paint" };
    constexpr loom::PassKey k_Sample{ "Images.Sample" };
    constexpr loom::PassKey k_Accumulate{ "Images.Accumulate" };
    constexpr loom::ParamsKey<PaintParams> k_PaintParams{ "Images.PaintParams" };
    constexpr loom::ParamsKey<SampleParams> k_SampleParams{ "Images.SampleParams" };
    constexpr loom::ParamsKey<AccumulateParams> k_AccumulateParams{ "Images.AccumulateParams" };

    // Declaration order is the pass index
    constexpr int32_t k_PaintPass = 0;
    constexpr int32_t k_SamplePass = 1;
    constexpr int32_t k_AccumulatePass = 2;

    std::optional<loom::CompiledGraph> CompileImageGraph(loom::OnNoHistory counter_no_history, loom::CollectingSink& sink)
    {
        constexpr int32_t k_Size = 32;
        loom::GraphBuilder graph{ "Images.Graph", "Images.Library" };

        graph.Declare(loom::ImageDeclaration
        {
            .Key = k_Painted,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA32Float,
            .Extent = loom::ExtentSource::Fixed(k_Size, k_Size, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        graph.Import(loom::ImportDeclaration{ .Key = k_Lut,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
        graph.Declare(loom::SamplerDeclaration{ .Key = k_Point, .CreateInfo = SamplerCreateInfo{} });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Sampled,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(int64_t{ k_Size } * k_Size * 16),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Counter,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(int64_t{ 1024 } * 4),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 1,
            .NoHistoryAction = counter_no_history,
        });

        const auto paint = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomImages", "PaintCS");
            pass.Bind("Painted", k_Painted, loom::AccessModifier::WriteOnly);
            pass.Params(k_PaintParams);
            pass.DispatchThreads(k_Size, k_Size, 1);
        };

        const auto sample = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomImages", "SampleCS");
            pass.Bind("PaintedRead", k_Painted);
            pass.Bind("Lut", k_Lut);
            pass.Bind("PointSampler", k_Point);
            pass.Bind("Sampled", k_Sampled, loom::AccessModifier::WriteOnly);
            pass.Params(k_SampleParams);
            pass.DispatchThreadsOver(k_Lut);
        };

        const auto accumulate = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomImages", "AccumulateCS");
            pass.BindPrevious("PrevCount", k_Counter);
            pass.Bind("NextCount", k_Counter, loom::AccessModifier::WriteOnly);
            pass.Params(k_AccumulateParams);
            pass.DispatchThreads(1024, 1, 1);
        };

        graph.AddDispatch(k_Paint, k_EveryFrame, k_Graphics, paint);
        graph.AddDispatch(k_Sample, k_EveryFrame, k_Graphics, sample);
        graph.AddDispatch(k_Accumulate, k_EveryFrame, k_Graphics, accumulate);
        return loom::Compile(graph, Inputs(), sink);
    }

    // The use of `row` by `pass` that reads last frame's copy (previous) or this frame's.
    const loom::PassUse* UseOfCopy(const loom::CompiledData& data, int32_t pass, int32_t row, bool previous)
    {
        const loom::CompiledPass& compiled = data.Passes[pass];

        for (int32_t useIndex = compiled.FirstUse; useIndex < compiled.FirstUse + compiled.UseCount; ++useIndex)
        {
            const loom::PassUse& use = data.Uses[useIndex];

            if (use.Resource == row && use.Previous == previous)
            {
                return &use;
            }
        }

        return nullptr;
    }

    const loom::PlannedBarrier* BarrierOf(const loom::FramePlan& plan, const loom::BarrierBatch& batch, int32_t copy)
    {
        for (int32_t index = batch.FirstBarrier; index < batch.FirstBarrier + batch.Count; ++index)
        {
            if (plan.Barriers[index].Resource == copy)
            {
                return &plan.Barriers[index];
            }
        }

        return nullptr;
    }

    constexpr loom::SyncScope k_ComputeWrite{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::ShaderStorageWrite };
    constexpr loom::SyncScope k_ComputeRead{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::ShaderStorageRead };

    // One Tick's core work: decide, then plan the barriers.
    void PlanTick(const loom::CompiledGraph& compiled,
                  std::span<const loom::ResourceState> resources,
                  std::span<const loom::PassControl> controls,
                  std::span<loom::ResourceSync> sync,
                  loom::FramePlan& plan)
    {
        loom::DecideRuns(compiled, resources, ReadyPipelines(compiled), controls, {}, 0, plan);
        loom::PlanBarriers(compiled, resources, sync, k_NoAliasing, 0, plan);
    }

}

TEST(Runtime, CompileCopiesThePipelinesAndTheUses)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);

    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";
    const loom::CompiledData& data = compiled->Data();

    EXPECT_EQ(data.CodeFormat, lodestone::ShaderCodeFormat::Spirv);
    EXPECT_EQ(data.Ordered.Levels, (std::vector<int32_t>{ 0, 1 }));
    ASSERT_EQ(data.Pipelines.size(), 2u);

    for (const loom::CompiledPipeline& pipeline : data.Pipelines)
    {
        ASSERT_EQ(pipeline.Stages.size(), 1u);
        EXPECT_FALSE(pipeline.Stages[0].ShaderCode.empty());
        EXPECT_EQ(pipeline.Workgroup.X, 64u);
    }

    EXPECT_EQ(data.Pipelines[0].Stages[0].EntryPoint, "HashFillCS");
    EXPECT_EQ(data.Pipelines[0].PushConstantBytes, static_cast<uint32_t>(sizeof(FillParams)));
    EXPECT_EQ(data.Pipelines[1].PushConstantBytes, static_cast<uint32_t>(sizeof(AgainParams)));

    ASSERT_EQ(data.Params.size(), 2u);
    EXPECT_EQ(data.Passes[k_FillPass].Params, 0);
    EXPECT_EQ(data.Passes[k_AgainPass].Params, 1);

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());
    const loom::PassUse* fillWrite = UseOf(data, k_FillPass, output);
    const loom::PassUse* againRead = UseOf(data, k_AgainPass, output);
    const loom::PassUse* againWrite = UseOf(data, k_AgainPass, output2);

    ASSERT_NE(fillWrite, nullptr);
    ASSERT_NE(againRead, nullptr);
    ASSERT_NE(againWrite, nullptr);
    EXPECT_TRUE(fillWrite->Initializes);
    EXPECT_EQ(fillWrite->Scope, k_ComputeWrite);
    EXPECT_FALSE(againRead->Initializes);
    EXPECT_EQ(againRead->Scope, k_ComputeRead);
    EXPECT_EQ(data.Spans[output].FirstLevel, 0);
    EXPECT_EQ(data.Spans[output].LastLevel, 1);
    EXPECT_EQ(data.Spans[output2].FirstLevel, 1);
}

// The shader tags Output2 Access:WriteOnly. A plain Bind (no AccessModifier) takes the tag: Order sees one write that
// initializes the Frame buffer, not a read-write (a read before any write would be LM503).
TEST(Runtime, AnAccessTagNarrowsAPlainBind)
{
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = k_Bytes });
    graph.Declare(loom::BufferDeclaration
    {
        .Key = k_Output2,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Size = loom::SizeSource::Bytes(k_Bytes),
        .Cpu = loom::CpuAccess::Readback,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid
    });

    const auto again = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashAgainCS");
        pass.Bind("Hashed", k_Output);
        pass.Bind("Output2", k_Output2);
        pass.Params(k_AgainParams);
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    graph.AddDispatch(k_Again, k_EveryFrame, k_Graphics, again);

    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";
    EXPECT_EQ(sink.ErrorCount(), 0);

    const int32_t againPass = compiled->PassIndexOf(k_Again);
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());
    const loom::PassUse* againWrite = UseOf(compiled->Data(), againPass, output2);

    ASSERT_NE(againWrite, nullptr);
    EXPECT_TRUE(againWrite->Initializes);
    EXPECT_EQ(againWrite->Scope, k_ComputeWrite) << "a write only, from the tag";
}

// The public ExplainOrder and ExplainOrderJson read a CompiledGraph, as a client with only Graph::Compiled() can
TEST(Runtime, ACompiledGraphExplainsItsOrder)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";

    const std::string text = loom::ExplainOrder(*compiled);
    const size_t fillLine = text.find("Runtime.Fill");
    const size_t againLine = text.find("Runtime.Again");
    ASSERT_NE(fillLine, std::string::npos);
    ASSERT_NE(againLine, std::string::npos);
    EXPECT_LT(fillLine, againLine) << "passes in run order";

    const foundation::content::JsonResult<std::string> json =
        loom::ExplainOrderJson(*compiled, foundation::content::JsonStyle::Compact);
    ASSERT_TRUE(json.has_value());

    const std::string& jsonText = *json;
    EXPECT_NE(jsonText.find("\"position\":0,\"pass\":\"Runtime.Fill\""), std::string::npos);
    EXPECT_NE(jsonText.find("\"position\":1,\"pass\":\"Runtime.Again\""), std::string::npos);
    EXPECT_NE(jsonText.find("\"node\":\"Runtime.Fill\",\"kind\":\"pass\",\"reason\":\"DataFlow\""),
              std::string::npos) << "the data-flow edge from Fill into Again";
}

// BindByName: the sequence prefix makes "Output" the key Runtime.Output, with the reflected access. An explicit Bind
// of the same binding wins, in either order: Again's write-only Output2 (a reflected read-write would be LM503, a read
// before any write). That Bind narrows the access, so it is not LM119. Fill's plain Bind of Output names the key
// BindByName finds, so it is LM119 (a note). A name that no variant has is LM301.
TEST(Runtime, BindByNameFindsKeysByTheSequencePrefix)
{
    constexpr loom::SequenceKey k_Tick{ "Runtime.Tick" };
    constexpr std::array<std::string_view, 1> k_FillNames{ "Output" };
    constexpr std::array<std::string_view, 1> k_AgainNames{ "Output2" };

    const auto buildGraph = [&](loom::GraphBuilder& graph, std::string_view again_extra)
    {
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = k_Bytes });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output2,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fill = [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.BindByName(k_FillNames);
            pass.Bind("Output", k_Output);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto again = [&](loom::DispatchBuilder& pass)
        {
            const std::array<std::string_view, 1> extra{ again_extra };
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.BindByName(k_AgainNames);
            pass.Bind("Hashed", k_Output);
            pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
            pass.BindByName(again_extra.empty() ? std::span<const std::string_view>{} : std::span{ extra });
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto tick = [&](loom::SequenceBuilder& sequence)
        {
            sequence.SetBindPrefix("Runtime.");
            sequence.AddDispatch(loom::PassKey{ "Runtime.NamedFill" }, k_EveryFrame, k_Graphics, fill);
            sequence.AddDispatch(loom::PassKey{ "Runtime.NamedAgain" }, k_EveryFrame, k_Graphics, again);
        };

        graph.AddSequence(k_Tick, tick);
    };

    loom::CollectingSink sink;
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    buildGraph(graph, std::string_view{});
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    const int32_t lastCode = sink.Diagnostics().empty() ? 0 : static_cast<int32_t>(sink.Diagnostics().back().Code);

    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics, the last LM" << lastCode;
    EXPECT_EQ(sink.ErrorCount(), 0);
    ASSERT_EQ(sink.NoteCount(), 1) << "only the plain Bind of Output; the WriteOnly Bind of Output2 narrows";
    EXPECT_EQ(sink.Diagnostics()[0].Code, loom::DiagnosticCode::LM119);
    EXPECT_EQ(sink.Diagnostics()[0].Pass, loom::PassKey{ "Runtime.NamedFill" }.ToRef()) << "LM119 names its pass";

    const loom::CompiledData& data = compiled->Data();
    const int32_t namedFill = compiled->PassIndexOf(loom::PassKey{ "Runtime.NamedFill" });
    const int32_t namedAgain = compiled->PassIndexOf(loom::PassKey{ "Runtime.NamedAgain" });
    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());
    ASSERT_GE(namedFill, 0);
    ASSERT_GE(namedAgain, 0);
    EXPECT_NE(UseOf(data, namedFill, output), nullptr) << "Output: found by name";
    EXPECT_NE(UseOf(data, namedAgain, output), nullptr) << "Hashed: the explicit Bind";
    EXPECT_NE(UseOf(data, namedAgain, output2), nullptr) << "Output2: the explicit Bind won";

    // explain names where each key came from
    const foundation::content::JsonResult<std::string> json =
        loom::ExplainOrderJson(*compiled, foundation::content::JsonStyle::Compact);
    ASSERT_TRUE(json.has_value());
    EXPECT_NE(json->find("\"binding\":\"Hashed\",\"key\":\"Runtime.Output\",\"source\":\"Bind\""), std::string::npos);
    EXPECT_NE(json->find("\"binding\":\"Output2\",\"key\":\"Runtime.Output2\",\"source\":\"Bind\""), std::string::npos);
    EXPECT_NE(json->find("\"binding\":\"Output\",\"key\":\"Runtime.Output\",\"source\":\"Bind\""), std::string::npos)
        << "Fill's explicit Bind of Output wins over its BindByName";

    loom::CollectingSink badSink;
    loom::GraphBuilder badGraph{ "Runtime.Graph", "Runtime.Library" };
    buildGraph(badGraph, "NoSuchKey");
    EXPECT_FALSE(loom::Compile(badGraph, Inputs(), badSink).has_value());
    const auto isUnknownName = [](const loom::Diagnostic& diag)
    {
        return diag.Code == loom::DiagnosticCode::LM301;
    };

    const bool reportsUnknownName = std::ranges::any_of(badSink.Diagnostics(), isUnknownName);
    EXPECT_TRUE(reportsUnknownName);
}

TEST(Runtime, EveryPassRunsWhenEveryRowIsReady)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Ran);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::Ran);
}

// A pending row stops every pass that uses it, and names the row. A Created row is enough to record against.
TEST(Runtime, APendingRowSkipsItsPasses)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::PassControl> controls(compiled->PassCount());

    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    resources[output].Readiness = loom::ResourceReadiness::Created;
    resources[output2].Readiness = loom::ResourceReadiness::Pending;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_FillPass }));
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::NotCreated);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Cause, output2);
}

TEST(Runtime, AFailedRowStopsItsPasses)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::PassControl> controls(compiled->PassCount());

    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    resources[output].Readiness = loom::ResourceReadiness::Failed;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_TRUE(plan.Runs.empty());
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Failed);
    EXPECT_EQ(plan.Decisions[k_FillPass].Cause, output);
}

// A pipeline that is still compiling stops its pass this Tick and names the pipeline. Fill initializes Output, so
// Again, its reader, skips too (Q3g), as for a row that does not exist yet. Explain names the pipeline.
TEST(Runtime, APendingPipelineSkipsItsPassAndItsReaders)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const int32_t fillPipeline = data.LaidOut.Passes[k_FillPass].Pipeline;
    ASSERT_NE(fillPipeline, data.LaidOut.Passes[k_AgainPass].Pipeline);

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());

    std::vector<loom::PipelineReadiness> pipelines = ReadyPipelines(*compiled);
    pipelines[fillPipeline] = loom::PipelineReadiness::Pending;
    loom::DecideRuns(*compiled, resources, pipelines, controls, {}, 0, plan);

    EXPECT_TRUE(plan.Runs.empty());
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::PipelinePending);
    EXPECT_EQ(plan.Decisions[k_FillPass].Cause, fillPipeline);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::Propagated);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Cause, k_FillPass);
    EXPECT_NE(loom::ExplainLastTick(*compiled, plan).find("is still being made"), std::string::npos);

    // once it is made, both run
    pipelines[fillPipeline] = loom::PipelineReadiness::Ready;
    loom::DecideRuns(*compiled, resources, pipelines, controls, {}, 0, plan);
    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
}

// A failed pipeline stops its pass with its own reason; a pass with another pipeline is not affected by it directly.
TEST(Runtime, AFailedPipelineStopsItsPass)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const int32_t againPipeline = data.LaidOut.Passes[k_AgainPass].Pipeline;
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());

    std::vector<loom::PipelineReadiness> pipelines = ReadyPipelines(*compiled);
    pipelines[againPipeline] = loom::PipelineReadiness::Failed;
    loom::DecideRuns(*compiled, resources, pipelines, controls, {}, 0, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_FillPass }));
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::PipelineFailed);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Cause, againPipeline);
    EXPECT_NE(loom::ExplainLastTick(*compiled, plan).find("failed"), std::string::npos);
}

// Q3g: Fill writes Output and never reads it, so it initializes it. A disabled Fill skips Again, its reader.
TEST(Runtime, ASkippedInitializingWriterSkipsItsReaders)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    controls[k_FillPass].Enabled = false;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_TRUE(plan.Runs.empty());
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Disabled);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::Propagated);
    EXPECT_EQ(plan.Decisions[k_AgainPass].Cause, k_FillPass);
}

// A Once pass that ran left its contents behind: after CommitRuns it skips by policy, and its reader still runs.
TEST(Runtime, AOncePassRunsOnceAndKeepsItsReaders)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(loom::RunPolicy::Once, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);
    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    loom::CommitRuns(*compiled, plan, controls);

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);
    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Policy);
}

// Frame 1: one batch, at the level boundary: Output from Fill's write to Again's read. Frame 2 adds the frame-start
// batch: Fill's new write of Output waits for frame 1's write and read. Again's write of Output2 waits for frame 1's
// write in the level 1 batch, beside the read after write of Output.
TEST(Runtime, BarriersGoAtLevelBoundariesAndAtFrameStart)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount());

    PlanTick(*compiled, resources, controls, sync, plan);

    ASSERT_EQ(plan.Batches.size(), 1u);
    EXPECT_EQ(plan.Batches[0].BeforeRun, 1);
    ASSERT_EQ(plan.Batches[0].Count, 1);
    const loom::PlannedBarrier& raw = plan.Barriers[plan.Batches[0].FirstBarrier];
    EXPECT_EQ(raw.Resource, output);
    EXPECT_EQ(raw.Before, k_ComputeWrite);
    EXPECT_EQ(raw.After, k_ComputeRead);

    PlanTick(*compiled, resources, controls, sync, plan);

    ASSERT_EQ(plan.Batches.size(), 2u);
    EXPECT_EQ(plan.Batches[0].BeforeRun, 0);
    ASSERT_EQ(plan.Batches[0].Count, 1);
    const loom::PlannedBarrier& frameStart = plan.Barriers[plan.Batches[0].FirstBarrier];
    EXPECT_EQ(frameStart.Resource, output);
    EXPECT_EQ(frameStart.Before.Stages, rhi::PipelineStage::ComputeShader);
    EXPECT_EQ(frameStart.Before.Accesses, rhi::Access::ShaderStorageWrite);
    EXPECT_EQ(frameStart.After, k_ComputeWrite);

    EXPECT_EQ(plan.Batches[1].BeforeRun, 1);
    ASSERT_EQ(plan.Batches[1].Count, 2);
    std::vector<int32_t> rows;

    for (int32_t index = plan.Batches[1].FirstBarrier; index < plan.Batches[1].FirstBarrier + plan.Batches[1].Count; ++index)
    {
        rows.push_back(plan.Barriers[index].Resource);
    }

    std::ranges::sort(rows);
    EXPECT_EQ(rows, (std::vector<int32_t>{ std::min(output, output2), std::max(output, output2) }));
}

// Fill, then two readers of its output in one parallel scope: one batch before the first reader, and no barrier between
// the two. A trigger of the group runs all three.
TEST(Runtime, AParallelScopeHasNoBarrierBetweenItsPasses)
{
    constexpr loom::ResourceKey<loom::Buffer> k_Output3{ "Runtime.Output3" };
    constexpr loom::PassKey k_AgainToo{ "Runtime.AgainToo" };
    constexpr loom::PassGroupKey k_Group{ "Runtime.ParallelGroup" };
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = k_Bytes });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output2, .ByteSize = k_Bytes });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output3, .ByteSize = k_Bytes });

    const auto fill = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashFillCS");
        pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
        pass.Params(k_FillParams);
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    const auto addReader = [](loom::SequenceBuilder& sequence, loom::PassKey key, loom::ResourceKey<loom::Buffer> output)
    {
        const auto again = [output](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_Output);
            pass.Bind("Output2", output, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        sequence.AddDispatch(key, loom::RunPolicy::OnTrigger, k_Graphics, again);
    };

    const auto build = [&](loom::SequenceBuilder& sequence)
    {
        const loom::PassGroupScope group = sequence.OpenGroup(k_Group);
        sequence.AddDispatch(k_Fill, loom::RunPolicy::OnTrigger, k_Graphics, fill);
        const loom::ParallelScope parallel = sequence.OpenParallel();
        addReader(sequence, k_Again, k_Output2);
        addReader(sequence, k_AgainToo, k_Output3);
    };

    graph.AddSequence(loom::SequenceKey{ "Runtime.Parallel" }, build);
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount());

    for (loom::PassControl& control : controls)
    {
        control.Triggered = true;
    }

    PlanTick(*compiled, resources, controls, sync, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ 0, 1, 2 }));
    ASSERT_EQ(plan.Batches.size(), 1u);
    EXPECT_EQ(plan.Batches[0].BeforeRun, 1);
    ASSERT_EQ(plan.Batches[0].Count, 1);
    EXPECT_EQ(plan.Barriers[plan.Batches[0].FirstBarrier].Resource, compiled->ResourceIndexOf(k_Output.ToRef()));
}

// A re-supplied row is a new object: nothing on it waits for the work on the old one, so frame 2 has no frame-start
// barrier for Output.
TEST(Runtime, ANewEpochStartsWithNoPendingWork)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount());

    PlanTick(*compiled, resources, controls, sync, plan);
    resources[output].Epoch = 2u;
    PlanTick(*compiled, resources, controls, sync, plan);

    ASSERT_EQ(plan.Batches.size(), 1u);
    EXPECT_EQ(plan.Batches[0].BeforeRun, 1);
}

// A write after reads alone: Output's only pending work is a read (its write is already visible), so Fill's new write
// needs an execution dependency from the read's stage, with no access to make visible.
TEST(Runtime, AWriteAfterReadsWaitsForTheReads)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount(), loom::ResourceSync{ .Epoch = 1u });
    sync[output].ReadsSinceWrite = k_ComputeRead;

    PlanTick(*compiled, resources, controls, sync, plan);

    ASSERT_FALSE(plan.Batches.empty());
    EXPECT_EQ(plan.Batches[0].BeforeRun, 0);
    ASSERT_EQ(plan.Batches[0].Count, 1);
    const loom::PlannedBarrier& war = plan.Barriers[plan.Batches[0].FirstBarrier];
    EXPECT_EQ(war.Resource, output);
    EXPECT_EQ(war.Before, (loom::SyncScope{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::None }));
    EXPECT_EQ(war.After, k_ComputeWrite);
}

TEST(Runtime, ParamsOfAnotherSizeAreLM704)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::ParamsStore store;
    store.Prepare(*compiled);
    const uint64_t wrong = 0u;
    loom::CollectingSink setSink;
    const int32_t changed = store.Set(k_FillParams.ToRef(), std::as_bytes(std::span{ &wrong, 1u }), alignof(uint64_t),
                                      std::source_location::current(), setSink);

    EXPECT_EQ(changed, loom::k_ParamsUnchanged);

    ASSERT_EQ(setSink.Diagnostics().size(), 1u);
    EXPECT_EQ(setSink.Diagnostics().front().Code, loom::DiagnosticCode::LM704);
    EXPECT_FALSE(store.IsSet(0));
}

// LM703 names each running pass whose params key was never set. A key that is set holds the bytes given.
TEST(Runtime, UnsetParamsAreLM703)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    loom::ParamsStore store;
    store.Prepare(*compiled);
    const FillParams fill{ .seed = 7u, .count = k_Count };
    loom::CollectingSink setSink;
    [[maybe_unused]] const int32_t changed = store.Set(k_FillParams.ToRef(), std::as_bytes(std::span{ &fill, 1u }),
                                                       alignof(FillParams), std::source_location::current(), setSink);

    loom::CollectingSink tickSink;
    EXPECT_FALSE(store.CheckRuns(*compiled, plan, tickSink));
    ASSERT_EQ(tickSink.Diagnostics().size(), 1u);
    const loom::Diagnostic& diagnostic = tickSink.Diagnostics().front();
    EXPECT_EQ(diagnostic.Code, loom::DiagnosticCode::LM703);
    EXPECT_EQ(diagnostic.Pass.Hash, k_Again.Hash);

    ASSERT_TRUE(store.IsSet(0));
    const std::span<const std::byte> bytes = store.Bytes(0);
    ASSERT_EQ(bytes.size(), sizeof(FillParams));
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), std::as_bytes(std::span{ &fill, 1u }).begin()));
}

// Step 6 run policies. WhenInputsChange runs on its first Tick, then only after a change: new params bytes (rule b)
// or a new object in a row it reads (rule a). A Tick with no change skips it by policy, and its skip does not
// propagate.
TEST(Runtime, WhenInputsChangeRunsFirstThenOnlyOnAChange)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraphWith(loom::RunPolicy::Once,
                                                                             loom::RunPolicy::WhenInputsChange, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());

    EXPECT_EQ(DecideAndCommit(*compiled, resources, controls, plan), (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    EXPECT_TRUE(DecideAndCommit(*compiled, resources, controls, plan).empty());
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::Policy);

    loom::MarkParamsChanged(*compiled, compiled->Data().Passes[k_AgainPass].Params, controls);
    EXPECT_EQ(DecideAndCommit(*compiled, resources, controls, plan), (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_TRUE(DecideAndCommit(*compiled, resources, controls, plan).empty());

    loom::MarkRowChanged(*compiled, output, controls);
    EXPECT_EQ(DecideAndCommit(*compiled, resources, controls, plan), (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_TRUE(DecideAndCommit(*compiled, resources, controls, plan).empty());
}

// Rule c: a WhenInputsChange pass runs in the Tick where a pass that writes its input runs. The OnTrigger writer
// skips by policy until it is triggered, and that skip does not stop its reader's first run.
TEST(Runtime, WhenInputsChangeFollowsAWriterThatRan)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraphWith(loom::RunPolicy::OnTrigger,
                                                                             loom::RunPolicy::WhenInputsChange, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());

    EXPECT_EQ(DecideAndCommit(*compiled, resources, controls, plan), (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Policy);
    EXPECT_TRUE(DecideAndCommit(*compiled, resources, controls, plan).empty());

    controls[k_FillPass].Triggered = true;
    EXPECT_EQ(DecideAndCommit(*compiled, resources, controls, plan), (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    EXPECT_TRUE(DecideAndCommit(*compiled, resources, controls, plan).empty());
}

// A change that a WhenInputsChange pass could not act on (its other row was pending) is kept, and it runs on the
// first Tick that allows it.
TEST(Runtime, WhenInputsChangeKeepsAChangeItCouldNotRunFor)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraphWith(loom::RunPolicy::OnTrigger,
                                                                             loom::RunPolicy::WhenInputsChange, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> ready = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());

    EXPECT_EQ(DecideAndCommit(*compiled, ready, controls, plan), (std::vector<int32_t>{ k_AgainPass }));

    std::vector<loom::ResourceState> pending = AllComplete(*compiled);
    pending[output2].Readiness = loom::ResourceReadiness::Pending;
    controls[k_FillPass].Triggered = true;
    EXPECT_EQ(DecideAndCommit(*compiled, pending, controls, plan), (std::vector<int32_t>{ k_FillPass }));
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::NotCreated);

    EXPECT_EQ(DecideAndCommit(*compiled, ready, controls, plan), (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_TRUE(DecideAndCommit(*compiled, ready, controls, plan).empty());
}

// OnTrigger: no run until triggered; a trigger that cannot run yet waits; several triggers before a run are one run.
TEST(Runtime, OnTriggerRunsOncePerTriggeredSubmit)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraphWith(k_EveryFrame, loom::RunPolicy::OnTrigger,
                                                                             sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> ready = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    const int32_t output2 = compiled->ResourceIndexOf(k_Output2.ToRef());

    EXPECT_EQ(DecideAndCommit(*compiled, ready, controls, plan), (std::vector<int32_t>{ k_FillPass }));
    EXPECT_EQ(plan.Decisions[k_AgainPass].Reason, loom::SkipReason::Policy);

    std::vector<loom::ResourceState> pending = AllComplete(*compiled);
    pending[output2].Readiness = loom::ResourceReadiness::Pending;
    controls[k_AgainPass].Triggered = true;
    controls[k_AgainPass].Triggered = true;
    EXPECT_EQ(DecideAndCommit(*compiled, pending, controls, plan), (std::vector<int32_t>{ k_FillPass }));
    EXPECT_TRUE(controls[k_AgainPass].Triggered);

    EXPECT_EQ(DecideAndCommit(*compiled, ready, controls, plan), (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    EXPECT_EQ(DecideAndCommit(*compiled, ready, controls, plan), (std::vector<int32_t>{ k_FillPass }));
}

// The content compiler's case: a triggered pass meets a failed row, and a good object is supplied to that row later for
// a reader. The trigger waits behind the failure, so without a cancel the pass writes over the good object.
TEST(Runtime, CancelTriggerStopsAPassThatWaitsBehindAFailedRow)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraphWith(loom::RunPolicy::OnTrigger, k_EveryFrame,
                                                                             sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> supplied = AllComplete(*compiled);
    std::vector<loom::ResourceState> failed = AllComplete(*compiled);
    failed[compiled->ResourceIndexOf(k_Output.ToRef())].Readiness = loom::ResourceReadiness::Failed;

    std::vector<uint64_t> reported;
    std::vector<loom::PassControl> controls(compiled->PassCount());
    const std::source_location here = std::source_location::current();
    ASSERT_TRUE(loom::TriggerKey(*compiled, k_Fill.ToRef(), controls, here, sink, reported));

    EXPECT_TRUE(DecideAndCommit(*compiled, failed, controls, plan).empty());
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Failed);

    std::vector<loom::PassControl> notCancelled = controls;
    EXPECT_EQ(DecideAndCommit(*compiled, supplied, notCancelled, plan),
              (std::vector<int32_t>{ k_FillPass, k_AgainPass }));

    EXPECT_TRUE(loom::CancelTriggerKey(*compiled, k_Fill.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(DecideAndCommit(*compiled, supplied, controls, plan), (std::vector<int32_t>{ k_AgainPass }));
    EXPECT_EQ(plan.Decisions[k_FillPass].Reason, loom::SkipReason::Policy);

    // a cancel does not stop later triggers, and a pass that ran has nothing left to cancel
    ASSERT_TRUE(loom::TriggerKey(*compiled, k_Fill.ToRef(), controls, here, sink, reported));
    EXPECT_EQ(DecideAndCommit(*compiled, supplied, controls, plan), (std::vector<int32_t>{ k_FillPass, k_AgainPass }));
    EXPECT_FALSE(loom::CancelTriggerKey(*compiled, k_Fill.ToRef(), controls, here, sink, reported));
}

// Set reports a change only for new bytes; the first Set always counts.
TEST(Runtime, ParamsSetReportsOnlyNewBytes)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::ParamsStore store;
    store.Prepare(*compiled);
    loom::CollectingSink setSink;
    const FillParams first{ .seed = 7u, .count = k_Count };
    const FillParams second{ .seed = 8u, .count = k_Count };

    const auto set = [&](const FillParams& value)
    {
        return store.Set(k_FillParams.ToRef(), std::as_bytes(std::span{ &value, 1u }), alignof(FillParams),
                         std::source_location::current(), setSink);
    };

    EXPECT_EQ(set(first), 0);
    EXPECT_EQ(set(first), loom::k_ParamsUnchanged);
    EXPECT_EQ(set(second), 0);
    EXPECT_TRUE(setSink.Diagnostics().empty());
}

// ExplainLastTick names each pass with its decision, and the cause where there is one.
TEST(Runtime, ExplainLastTickNamesEachDecision)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileHashGraph(k_EveryFrame, sink);
    ASSERT_TRUE(compiled.has_value());

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    resources[compiled->ResourceIndexOf(k_Output2.ToRef())].Readiness = loom::ResourceReadiness::Pending;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    const std::string text = loom::ExplainLastTick(*compiled, plan);
    EXPECT_EQ(text, "Runtime.Fill: ran\nRuntime.Again: skipped, 'Runtime.Output2' does not exist yet\n");
}

// Step 6 images. A storage write is General, a sampled read ShaderReadOnly, and each descriptor names its use's layout.
// A sampler has no layout.
TEST(Runtime, ImageUsesCarryTheirLayouts)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileImageGraph(loom::OnNoHistory::Clear, sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";
    const loom::CompiledData& data = compiled->Data();

    const int32_t painted = compiled->ResourceIndexOf(k_Painted.ToRef());
    const int32_t point = compiled->ResourceIndexOf(k_Point.ToRef());
    const loom::PassUse* write = UseOf(data, k_PaintPass, painted);
    const loom::PassUse* read = UseOf(data, k_SamplePass, painted);
    const loom::PassUse* sampler = UseOf(data, k_SamplePass, point);

    ASSERT_NE(write, nullptr);
    ASSERT_NE(read, nullptr);
    ASSERT_NE(sampler, nullptr);
    EXPECT_EQ(write->Layout, rhi::ImageLayout::General);
    EXPECT_EQ(write->Scope.Accesses, rhi::Access::ShaderStorageWrite);
    EXPECT_EQ(read->Layout, rhi::ImageLayout::ShaderReadOnly);
    EXPECT_EQ(read->Scope.Accesses, rhi::Access::ShaderSampledRead);
    EXPECT_EQ(sampler->Layout, rhi::ImageLayout::Undefined);

    int32_t storageSlots = 0;
    int32_t sampledSlots = 0;

    for (size_t slotIndex = 0u; slotIndex < data.Slots.size(); ++slotIndex)
    {
        if (data.Slots[slotIndex].Resource.Value != painted)
        {
            continue;
        }

        const bool storage = data.Slots[slotIndex].Kind == lodestone::BindingKind::StorageTexture;
        EXPECT_EQ(data.SlotLayouts[slotIndex], storage ? rhi::ImageLayout::General : rhi::ImageLayout::ShaderReadOnly);
        storageSlots += storage ? 1 : 0;
        sampledSlots += storage ? 0 : 1;
    }

    EXPECT_EQ(storageSlots, 1);
    EXPECT_EQ(sampledSlots, 1);
}

// Frame 0: Painted changes from Undefined to General at frame start, then to ShaderReadOnly before Sample, waiting for
// Paint's write. The imported Lut starts in the layout of its handoff usage, so Sample's read needs no barrier. Frame 1:
// back to General, waiting for frame 0's read.
TEST(Runtime, ImageLayoutsChangeAtTheBatches)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileImageGraph(loom::OnNoHistory::Clear, sink);
    ASSERT_TRUE(compiled.has_value());

    const int32_t painted = compiled->ResourceIndexOf(k_Painted.ToRef());
    const int32_t lut = compiled->ResourceIndexOf(k_Lut.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    resources[lut].InitialLayout = rhi::ImageLayout::ShaderReadOnly;
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->Data().CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);

    ASSERT_GE(plan.Batches.size(), 3u);     // the clears, frame start, before Sample
    const loom::BarrierBatch& frameStart = plan.Batches[1];
    const loom::BarrierBatch& beforeSample = plan.Batches[2];
    ASSERT_EQ(plan.Runs[static_cast<size_t>(beforeSample.BeforeRun)], k_SamplePass);

    const loom::PlannedBarrier* toGeneral = BarrierOf(plan, frameStart, painted);
    ASSERT_NE(toGeneral, nullptr);
    EXPECT_EQ(toGeneral->OldLayout, rhi::ImageLayout::Undefined);
    EXPECT_EQ(toGeneral->NewLayout, rhi::ImageLayout::General);

    const loom::PlannedBarrier* toRead = BarrierOf(plan, beforeSample, painted);
    ASSERT_NE(toRead, nullptr);
    EXPECT_EQ(toRead->OldLayout, rhi::ImageLayout::General);
    EXPECT_EQ(toRead->NewLayout, rhi::ImageLayout::ShaderReadOnly);
    EXPECT_EQ(toRead->Before, (loom::SyncScope{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::ShaderStorageWrite }));
    EXPECT_EQ(toRead->After, (loom::SyncScope{ .Stages = rhi::PipelineStage::ComputeShader, .Accesses = rhi::Access::ShaderSampledRead }));

    for (const loom::PlannedBarrier& barrier : plan.Barriers)
    {
        EXPECT_NE(barrier.Resource, lut);
    }

    loom::CommitRuns(*compiled, plan, controls);
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 1, plan);
    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 1, plan);

    ASSERT_FALSE(plan.Batches.empty());
    const loom::PlannedBarrier* again = BarrierOf(plan, plan.Batches.front(), painted);
    ASSERT_NE(again, nullptr);
    EXPECT_EQ(again->OldLayout, rhi::ImageLayout::ShaderReadOnly);
    EXPECT_EQ(again->NewLayout, rhi::ImageLayout::General);
    EXPECT_NE(again->Before.Stages & rhi::PipelineStage::ComputeShader, rhi::PipelineStage::None);
}

// A history ring of depth 1 has two copies: the row, and one after the rows. Frame f writes copy f % 2 and reads the
// other through BindPrevious. The BindPrevious use and the write are two uses, and the previous one only reads.
TEST(Runtime, HistoryRingsAlternateTheirCopies)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileImageGraph(loom::OnNoHistory::Clear, sink);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();

    const int32_t counter = compiled->ResourceIndexOf(k_Counter.ToRef());
    const int32_t rowCount = compiled->ResourceCount();
    ASSERT_EQ(data.CopyCounts[counter], 2);
    ASSERT_EQ(data.CopyRows.size(), static_cast<size_t>(rowCount) + 1u);
    EXPECT_EQ(data.ExtraCopyBase[counter], rowCount);
    EXPECT_EQ(data.CopyRows[static_cast<size_t>(rowCount)], counter);

    EXPECT_EQ(loom::CopyOf(data, counter, 0, false), counter);
    EXPECT_EQ(loom::CopyOf(data, counter, 0, true), rowCount);
    EXPECT_EQ(loom::CopyOf(data, counter, 1, false), rowCount);
    EXPECT_EQ(loom::CopyOf(data, counter, 1, true), counter);
    EXPECT_EQ(loom::CopyOf(data, counter, 2, false), counter);

    const loom::PassUse* previous = UseOfCopy(data, k_AccumulatePass, counter, true);
    const loom::PassUse* current = UseOfCopy(data, k_AccumulatePass, counter, false);
    ASSERT_NE(previous, nullptr);
    ASSERT_NE(current, nullptr);
    EXPECT_EQ(previous->Access, loom::ResourceAccess::Read);
    EXPECT_FALSE(previous->Initializes);
    EXPECT_EQ(current->Access, loom::ResourceAccess::Write);
}

// OnNoHistory::Clear: frame 0's previous copy holds nothing, so the plan clears it in a batch before every run, and the
// read then waits for the clear. Frame 1's previous copy is frame 0's write: no clear.
TEST(Runtime, AnEmptyHistoryCopyIsClearedFirst)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileImageGraph(loom::OnNoHistory::Clear, sink);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();

    const int32_t counter = compiled->ResourceIndexOf(k_Counter.ToRef());
    const int32_t previousCopy = loom::CopyOf(data, counter, 0, true);
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    EXPECT_EQ(plan.Decisions[k_AccumulatePass].Reason, loom::SkipReason::Ran);
    EXPECT_EQ(plan.Clears, (std::vector<int32_t>{ previousCopy }));

    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);
    ASSERT_FALSE(plan.Batches.empty());
    EXPECT_EQ(plan.Batches.front().BeforeRun, loom::k_BeforeClears);
    const loom::PlannedBarrier* toClear = BarrierOf(plan, plan.Batches.front(), previousCopy);
    ASSERT_NE(toClear, nullptr);
    EXPECT_EQ(toClear->After, (loom::SyncScope{ .Stages = rhi::PipelineStage::AllTransfer, .Accesses = rhi::Access::TransferWrite }));
    EXPECT_TRUE(sync[previousCopy].HasContents);
    EXPECT_TRUE(sync[counter].HasContents);

    // the read of the cleared copy waits for the clear, at frame start
    const loom::PlannedBarrier* toRead = BarrierOf(plan, plan.Batches[1], previousCopy);
    ASSERT_NE(toRead, nullptr);
    EXPECT_EQ(toRead->Before.Accesses, rhi::Access::TransferWrite);

    loom::CommitRuns(*compiled, plan, controls);
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 1, plan);
    EXPECT_TRUE(plan.Clears.empty());
}

namespace
{

    // Again reads Output with BindFrameStart before Fill writes it. Output is a Persistent declared buffer whose only
    // writer is EveryFrame, so frame 0 has nothing to read: the NoHistoryAction says what happens.
    std::optional<loom::CompiledGraph> CompileFrameStartGraph(loom::OnNoHistory action, loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = action
        });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output2,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fill = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
            pass.Params(k_FillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.BindFrameStart("Hashed", k_Output);
            pass.Bind("Output2", k_Output2);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph.AddDispatch(k_Fill, k_EveryFrame, k_Graphics, fill);
        graph.AddDispatch(k_Again, k_EveryFrame, k_Graphics, again);
        return loom::Compile(graph, Inputs(), sink);
    }

}

// OnNoHistory::Clear on a BindFrameStart read: frame 0 clears the buffer before every run; frame 1 reads frame 0's
// write, with no clear. With no action the same graph is LM506.
TEST(Runtime, AnEmptyFrameStartReadIsClearedFirst)
{
    loom::CollectingSink invalidSink;
    EXPECT_FALSE(CompileFrameStartGraph(loom::OnNoHistory::Invalid, invalidSink).has_value());
    const auto isLM506 = [](const loom::Diagnostic& diag)
    {
        return diag.Code == loom::DiagnosticCode::LM506;
    };

    EXPECT_TRUE(std::ranges::any_of(invalidSink.Diagnostics(), isLM506));

    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileFrameStartGraph(loom::OnNoHistory::Clear, sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";
    const loom::CompiledData& data = compiled->Data();

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t againPass = compiled->PassIndexOf(k_Again);
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    EXPECT_EQ(plan.Decisions[againPass].Reason, loom::SkipReason::Ran);
    EXPECT_EQ(plan.Clears, (std::vector<int32_t>{ output }));

    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);
    ASSERT_FALSE(plan.Batches.empty());
    EXPECT_EQ(plan.Batches.front().BeforeRun, loom::k_BeforeClears);

    loom::CommitRuns(*compiled, plan, controls);
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 1, plan);
    EXPECT_TRUE(plan.Clears.empty());
}

// OnNoHistory::Skip on a BindFrameStart read: frame 0 skips the reader with NoHistory; frame 1 runs it.
TEST(Runtime, AnEmptyFrameStartReadSkipsWithNoHistory)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileFrameStartGraph(loom::OnNoHistory::Skip, sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";
    const loom::CompiledData& data = compiled->Data();

    const int32_t output = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t againPass = compiled->PassIndexOf(k_Again);
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    EXPECT_EQ(plan.Decisions[againPass].Reason, loom::SkipReason::NoHistory);
    EXPECT_EQ(plan.Decisions[againPass].Cause, output);
    EXPECT_TRUE(plan.Clears.empty());

    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);
    loom::CommitRuns(*compiled, plan, controls);
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 1, plan);
    EXPECT_EQ(plan.Decisions[againPass].Reason, loom::SkipReason::Ran);
}

// OnNoHistory::Skip: a BindPrevious read of an empty copy skips the pass with NoHistory, and names the row. Once the
// copy has contents, the pass runs.
TEST(Runtime, AnEmptyHistoryCopySkipsWithNoHistory)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileImageGraph(loom::OnNoHistory::Skip, sink);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();

    const int32_t counter = compiled->ResourceIndexOf(k_Counter.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    EXPECT_EQ(plan.Decisions[k_AccumulatePass].Reason, loom::SkipReason::NoHistory);
    EXPECT_EQ(plan.Decisions[k_AccumulatePass].Cause, counter);
    EXPECT_TRUE(plan.Clears.empty());

    sync[loom::CopyOf(data, counter, 0, true)].HasContents = true;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    EXPECT_EQ(plan.Decisions[k_AccumulatePass].Reason, loom::SkipReason::Ran);
}

// Aliasing: the candidates (alias/Lifetimes.cpp), the packing (alias/Packing.cpp), and the takeover barrier
// (PlanBarriers). The needs are written by hand, so no device is used.
namespace
{

    constexpr loom::ResourceKey<loom::Buffer> k_ScratchA{ "Alias.ScratchA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ScratchB{ "Alias.ScratchB" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultA{ "Alias.ResultA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultB{ "Alias.ResultB" };
    constexpr loom::SequenceKey k_AliasSteps{ "Alias.Steps" };
    constexpr loom::ParamsKey<FillParams> k_FillAParams{ "Alias.FillA" };
    constexpr loom::ParamsKey<FillParams> k_FillBParams{ "Alias.FillB" };
    constexpr loom::ParamsKey<AgainParams> k_AgainAParams{ "Alias.AgainA" };
    constexpr loom::ParamsKey<AgainParams> k_AgainBParams{ "Alias.AgainB" };
    constexpr loom::PassKey k_FillA{ "Alias.FillA" };
    constexpr loom::PassKey k_AgainA{ "Alias.AgainA" };
    constexpr loom::PassKey k_FillB{ "Alias.FillB" };
    constexpr loom::PassKey k_AgainB{ "Alias.AgainB" };

    // A 4-byte-aligned need that every candidate of a test shares, so only the sizes and the levels decide
    constexpr uint32_t k_DeviceLocal = 0x2u;

    loom::BufferDeclaration AliasBuffer(loom::ResourceKey<loom::Buffer> key, loom::CpuAccess cpu)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = cpu,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    void AddFill(loom::SequenceBuilder& sequence, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> scratch,
                 loom::ParamsKey<FillParams> params)
    {
        const auto fill = [scratch, params](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", scratch, loom::AccessModifier::WriteOnly);
            pass.Params(params);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        sequence.AddDispatch(pass_key, k_EveryFrame, k_Graphics, fill);
    }

    void AddAgain(loom::SequenceBuilder& sequence, loom::PassKey pass_key, loom::ResourceKey<loom::Buffer> scratch,
                  loom::ResourceKey<loom::Buffer> result, loom::ParamsKey<AgainParams> params)
    {
        const auto again = [scratch, result, params](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", scratch);
            pass.Bind("Output2", result, loom::AccessModifier::WriteOnly);
            pass.Params(params);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        sequence.AddDispatch(pass_key, k_EveryFrame, k_Graphics, again);
    }

    // Four levels: ScratchA lives in 0-1 and ScratchB in 2-3, so they may share memory. The results are read back,
    // so they are not candidates.
    std::optional<loom::CompiledGraph> CompileAliasGraph(loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Alias.Graph", "Alias.Library" };
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(AliasBuffer(k_ScratchA, loom::CpuAccess::None));
        graph.Declare(AliasBuffer(k_ScratchB, loom::CpuAccess::None));
        graph.Declare(AliasBuffer(k_ResultA, loom::CpuAccess::Readback));
        graph.Declare(AliasBuffer(k_ResultB, loom::CpuAccess::Readback));

        const auto steps = [](loom::SequenceBuilder& sequence)
        {
            AddFill(sequence, k_FillA, k_ScratchA, k_FillAParams);
            AddAgain(sequence, k_AgainA, k_ScratchA, k_ResultA, k_AgainAParams);
            AddFill(sequence, k_FillB, k_ScratchB, k_FillBParams);
            AddAgain(sequence, k_AgainB, k_ScratchB, k_ResultB, k_AgainBParams);
        };

        graph.AddSequence(k_AliasSteps, steps);
        return loom::Compile(graph, Inputs(), sink);
    }

    std::vector<loom::MemoryNeed> SameNeeds(size_t count, uint64_t size)
    {
        return std::vector<loom::MemoryNeed>(count, loom::MemoryNeed{ .Size = size, .Alignment = 256u, .MemoryTypeBits = k_DeviceLocal });
    }

    loom::AliasCandidate Candidate(int32_t row, int32_t first_level, int32_t last_level, loom::AliasClass alias_class)
    {
        return loom::AliasCandidate{ .Row = row, .FirstLevel = first_level, .LastLevel = last_level, .Class = alias_class };
    }

}

TEST(Alias, CandidatesAreFrameRowsWithNoCpuAccess)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileAliasGraph(sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";

    const std::vector<loom::AliasCandidate>& candidates = compiled->Data().AliasCandidates;
    ASSERT_EQ(candidates.size(), 2u);
    EXPECT_EQ(candidates[0].Row, compiled->ResourceIndexOf(k_ScratchA.ToRef()));
    EXPECT_EQ(candidates[0].FirstLevel, 0);
    EXPECT_EQ(candidates[0].LastLevel, 1);
    EXPECT_EQ(candidates[1].Row, compiled->ResourceIndexOf(k_ScratchB.ToRef()));
    EXPECT_EQ(candidates[1].FirstLevel, 2);
    EXPECT_EQ(candidates[1].LastLevel, 3);
    EXPECT_EQ(candidates[0].Class, loom::AliasClass::Buffer);
}

// Disjoint levels: both rows at offset 0 of one heap, which is half of what they take alone
TEST(Alias, DisjointLevelsShareOffsetZero)
{
    const std::vector<loom::AliasCandidate> candidates{ Candidate(0, 0, 1, loom::AliasClass::Buffer),
                                                        Candidate(1, 2, 3, loom::AliasClass::Buffer) };
    const loom::AliasLayout layout = loom::PackAliases(candidates, SameNeeds(2u, 16400u), 3);

    ASSERT_EQ(layout.Heaps.size(), 1u);
    EXPECT_EQ(layout.Heaps[0].Size, 16400u);
    EXPECT_EQ(layout.HeapBytes, 16400u);
    EXPECT_EQ(layout.UnaliasedBytes, 32800u);
    ASSERT_TRUE(layout.IsPlaced(0));
    ASSERT_TRUE(layout.IsPlaced(1));
    EXPECT_FALSE(layout.IsPlaced(2));
    EXPECT_EQ(layout.Placements[0].Offset, 0u);
    EXPECT_EQ(layout.Placements[1].Offset, 0u);
    EXPECT_EQ(std::vector<int32_t>(layout.OverlapsOf(0).begin(), layout.OverlapsOf(0).end()), (std::vector<int32_t>{ 1 }));
    EXPECT_EQ(std::vector<int32_t>(layout.OverlapsOf(1).begin(), layout.OverlapsOf(1).end()), (std::vector<int32_t>{ 0 }));
}

// Rows that share a level cannot share bytes: packing them saves nothing, so no heap is made
TEST(Alias, OverlappingLevelsGetNoHeap)
{
    const std::vector<loom::AliasCandidate> candidates{ Candidate(0, 0, 2, loom::AliasClass::Buffer),
                                                        Candidate(1, 2, 3, loom::AliasClass::Buffer) };
    const loom::AliasLayout layout = loom::PackAliases(candidates, SameNeeds(2u, 4096u), 2);

    EXPECT_TRUE(layout.Heaps.empty());
    EXPECT_FALSE(layout.IsPlaced(0));
    EXPECT_FALSE(layout.IsPlaced(1));
}

// Largest first: C (300 bytes, level 1) at 0; A (100, level 0) at 0 beside it in time; B (50, level 0, 256 aligned)
// shares level 0 with A, so it goes to the first aligned offset past A: 256. The heap is 306 bytes, not 450.
TEST(Alias, PackingRespectsLevelsAndAlignment)
{
    const std::vector<loom::AliasCandidate> candidates{ Candidate(0, 0, 0, loom::AliasClass::Buffer),
                                                        Candidate(1, 0, 0, loom::AliasClass::Buffer),
                                                        Candidate(2, 1, 1, loom::AliasClass::Buffer) };
    const std::vector<loom::MemoryNeed> needs{ loom::MemoryNeed{ .Size = 100u, .Alignment = 4u, .MemoryTypeBits = k_DeviceLocal },
                                               loom::MemoryNeed{ .Size = 50u, .Alignment = 256u, .MemoryTypeBits = k_DeviceLocal },
                                               loom::MemoryNeed{ .Size = 300u, .Alignment = 4u, .MemoryTypeBits = k_DeviceLocal } };
    const loom::AliasLayout layout = loom::PackAliases(candidates, needs, 3);

    ASSERT_EQ(layout.Heaps.size(), 1u);
    EXPECT_EQ(layout.Heaps[0].Size, 306u);
    EXPECT_EQ(layout.Placements[2].Offset, 0u);
    EXPECT_EQ(layout.Placements[0].Offset, 0u);
    EXPECT_EQ(layout.Placements[1].Offset, 256u);
    // A and B share no byte; each shares bytes with C
    EXPECT_EQ(std::vector<int32_t>(layout.OverlapsOf(0).begin(), layout.OverlapsOf(0).end()), (std::vector<int32_t>{ 2 }));
    EXPECT_EQ(std::vector<int32_t>(layout.OverlapsOf(1).begin(), layout.OverlapsOf(1).end()), (std::vector<int32_t>{ 2 }));
    EXPECT_EQ(std::vector<int32_t>(layout.OverlapsOf(2).begin(), layout.OverlapsOf(2).end()), (std::vector<int32_t>{ 0, 1 }));
}

// A buffer and an image never share a heap, and neither do two memory type masks
TEST(Alias, ClassesAndMemoryTypesDoNotMix)
{
    const std::vector<loom::AliasCandidate> candidates{ Candidate(0, 0, 0, loom::AliasClass::Buffer),
                                                        Candidate(1, 1, 1, loom::AliasClass::Image),
                                                        Candidate(2, 2, 2, loom::AliasClass::Buffer) };
    const std::vector<loom::MemoryNeed> needs{ loom::MemoryNeed{ .Size = 1024u, .Alignment = 4u, .MemoryTypeBits = 0x2u },
                                               loom::MemoryNeed{ .Size = 1024u, .Alignment = 4u, .MemoryTypeBits = 0x2u },
                                               loom::MemoryNeed{ .Size = 1024u, .Alignment = 4u, .MemoryTypeBits = 0x6u } };
    const loom::AliasLayout layout = loom::PackAliases(candidates, needs, 3);

    EXPECT_TRUE(layout.Heaps.empty());
}

// A need of size 0 means the backend could not ask the device: that row keeps its own memory
TEST(Alias, UnknownNeedIsNotPlaced)
{
    const std::vector<loom::AliasCandidate> candidates{ Candidate(0, 0, 0, loom::AliasClass::Buffer),
                                                        Candidate(1, 1, 1, loom::AliasClass::Buffer),
                                                        Candidate(2, 2, 2, loom::AliasClass::Buffer) };
    std::vector<loom::MemoryNeed> needs = SameNeeds(3u, 512u);
    needs[1].Size = 0u;
    const loom::AliasLayout layout = loom::PackAliases(candidates, needs, 3);

    ASSERT_EQ(layout.Heaps.size(), 1u);
    EXPECT_TRUE(layout.IsPlaced(0));
    EXPECT_FALSE(layout.IsPlaced(1));
    EXPECT_TRUE(layout.IsPlaced(2));
}

// ScratchB's first use takes the memory over from ScratchA: the barrier before level 2 waits for ScratchA's read in
// AgainA. Next frame, ScratchA's first use waits for ScratchB's read in AgainB.
TEST(Alias, FirstUseWaitsForTheRowsThatShareItsBytes)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileAliasGraph(sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";

    const loom::CompiledData& data = compiled->Data();
    const int32_t scratchA = compiled->ResourceIndexOf(k_ScratchA.ToRef());
    const int32_t scratchB = compiled->ResourceIndexOf(k_ScratchB.ToRef());
    const loom::AliasLayout layout = loom::PackAliases(data.AliasCandidates, SameNeeds(2u, static_cast<uint64_t>(k_Bytes)), data.RowCount);
    ASSERT_TRUE(layout.IsPlaced(scratchA));
    ASSERT_TRUE(layout.IsPlaced(scratchB));

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(data.CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    loom::PlanBarriers(*compiled, resources, sync, layout, 0, plan);
    ASSERT_EQ(plan.Runs.size(), 4u);

    const auto batchBefore = [&plan](int32_t run_index) -> const loom::BarrierBatch*
    {
        const auto matches = [run_index](const loom::BarrierBatch& batch)
        {
            return batch.BeforeRun == run_index;
        };

        const auto found = std::ranges::find_if(plan.Batches, matches);
        return found == plan.Batches.end() ? nullptr : &*found;
    };

    const loom::BarrierBatch* beforeFillB = batchBefore(2);
    ASSERT_NE(beforeFillB, nullptr);
    const loom::PlannedBarrier* takeover = BarrierOf(plan, *beforeFillB, scratchB);
    ASSERT_NE(takeover, nullptr);
    EXPECT_NE(takeover->Before.Stages & rhi::PipelineStage::ComputeShader, rhi::PipelineStage::None);
    EXPECT_EQ(takeover->After.Accesses & rhi::Access::ShaderStorageWrite, rhi::Access::ShaderStorageWrite);

    // frame 1: ScratchA at level 0 waits for frame 0's last accesses of ScratchB
    loom::CommitRuns(*compiled, plan, controls);
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 1, plan);
    loom::PlanBarriers(*compiled, resources, sync, layout, 1, plan);

    const loom::BarrierBatch* frameStart = batchBefore(0);
    ASSERT_NE(frameStart, nullptr);
    const loom::PlannedBarrier* back = BarrierOf(plan, *frameStart, scratchA);
    ASSERT_NE(back, nullptr);
    EXPECT_NE(back->Before.Stages & rhi::PipelineStage::ComputeShader, rhi::PipelineStage::None);
}

// With no aliasing, ScratchB's first write owes nothing on frame 0: the takeover barrier is aliasing's alone
TEST(Alias, NoTakeoverWithoutAliasing)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileAliasGraph(sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";

    const int32_t scratchB = compiled->ResourceIndexOf(k_ScratchB.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->Data().CopyRows.size());

    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, sync, 0, plan);
    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);

    // FillB is run 2; ScratchB's read-after-write barrier before AgainB (run 3) is the normal one
    for (const loom::BarrierBatch& batch : plan.Batches)
    {
        if (batch.BeforeRun == 2)
        {
            EXPECT_EQ(BarrierOf(plan, batch, scratchB), nullptr);
        }
    }
}

// The takeover barrier is marked, so the backend knows where to put a poison fill. With poison on, even a takeover
// that owes nothing (frame 0, no row touched the bytes yet) gets a barrier: the fill needs one before and after it.
TEST(Alias, PoisonMarksEveryTakeover)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileAliasGraph(sink);
    ASSERT_TRUE(compiled.has_value()) << sink.Diagnostics().size() << " diagnostics";

    const loom::CompiledData& data = compiled->Data();
    const int32_t scratchA = compiled->ResourceIndexOf(k_ScratchA.ToRef());
    loom::AliasLayout layout = loom::PackAliases(data.AliasCandidates, SameNeeds(2u, static_cast<uint64_t>(k_Bytes)), data.RowCount);
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    std::vector<loom::PassControl> controls(compiled->PassCount());

    // without poison, ScratchA's first write on frame 0 owes nothing
    std::vector<loom::ResourceSync> plain(data.CopyRows.size());
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, plain, 0, plan);
    loom::PlanBarriers(*compiled, resources, plain, layout, 0, plan);

    const auto takeoverOf = [&plan](int32_t row)
    {
        const auto matches = [row](const loom::PlannedBarrier& barrier)
        {
            return barrier.Resource == row && barrier.Takeover;
        };

        return std::ranges::any_of(plan.Barriers, matches);
    };

    EXPECT_FALSE(takeoverOf(scratchA));

    layout.Poison = true;
    std::vector<loom::ResourceSync> poisoned(data.CopyRows.size());
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, poisoned, 0, plan);
    loom::PlanBarriers(*compiled, resources, poisoned, layout, 0, plan);

    EXPECT_TRUE(takeoverOf(scratchA));
    EXPECT_TRUE(takeoverOf(compiled->ResourceIndexOf(k_ScratchB.ToRef())));
}

// CC-R5: keys from names known only at run time (an authored graph). The names come from std::strings that die
// before Compile returns, so a view into them would dangle.
namespace
{
    // The hash graph of BuildHashGraph, with every key made from a runtime name
    std::optional<loom::CompiledGraph> CompileRuntimeNamedGraph(loom::CollectingSink& sink)
    {
        std::optional<loom::GraphBuilder> graph{ std::in_place, "Runtime.Graph", "Runtime.Library" };
        std::vector<std::string> names{ "Runtime.Output", "Runtime.Output2", "Runtime.Fill", "Runtime.Again",
                                        "Runtime.FillParams", "Runtime.AgainParams" };

        const auto output = loom::ResourceKey<loom::Buffer>::FromName(*graph, names[0]);
        const auto output2 = loom::ResourceKey<loom::Buffer>::FromName(*graph, names[1]);
        const auto fill = loom::PassKey::FromName(*graph, names[2]);
        const auto again = loom::PassKey::FromName(*graph, names[3]);
        const auto fillParams = loom::ParamsKey<FillParams>::FromName(*graph, names[4]);
        const auto againParams = loom::ParamsKey<AgainParams>::FromName(*graph, names[5]);

        // overwrite and free the source text: only the graph's copies may remain
        for (std::string& name : names)
        {
            std::ranges::fill(name, '#');
        }

        names.clear();
        names.shrink_to_fit();

        graph->Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph->Import(loom::BufferImportDeclaration{ .Key = output, .ByteSize = k_Bytes });
        graph->Declare(loom::BufferDeclaration
        {
            .Key = output2,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });

        const auto fillBody = [&output, &fillParams](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashFillCS");
            pass.Bind("Output", output, loom::AccessModifier::WriteOnly);
            pass.Params(fillParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto againBody = [&output, &output2, &againParams](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", output);
            pass.Bind("Output2", output2, loom::AccessModifier::WriteOnly);
            pass.Params(againParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph->AddDispatch(fill, k_EveryFrame, k_Graphics, fillBody);
        graph->AddDispatch(again, k_EveryFrame, k_Graphics, againBody);

        std::optional<loom::CompiledGraph> compiled = loom::Compile(*graph, Inputs(), sink);
        graph.reset();
        return compiled;
    }
}

TEST(RuntimeKeys, TheRuntimeHashIsTheLiteralHash)
{
    static_assert(loom::detail::HashArxSv("Runtime.Output") == k_Output.Hash);

    const std::string name{ "Runtime.Output" };
    EXPECT_EQ(loom::detail::HashArxSv(name), k_Output.Hash);

    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    const loom::ResourceKey<loom::Buffer> key = loom::ResourceKey<loom::Buffer>::FromName(graph, name);
    EXPECT_EQ(key, k_Output);
    EXPECT_EQ(key.Name, "Runtime.Output");
    EXPECT_NE(key.Name.data(), name.data());

    const loom::PassKey pass = loom::PassKey::FromName(graph, "Runtime.Fill");
    EXPECT_EQ(pass, k_Fill);
}

TEST(RuntimeKeys, ANameThatIsNotModuleDotNameIsLM125)
{
    for (const std::string_view name : { "", "NoDot", ".Lead", "Trail." })
    {
        loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
        BuildHashGraph(graph, k_EveryFrame, k_EveryFrame);
        const loom::ResourceKey<loom::Image> bad = loom::ResourceKey<loom::Image>::FromName(graph, name);
        EXPECT_EQ(bad.Name, name);

        loom::CollectingSink sink;
        EXPECT_FALSE(loom::Compile(graph, Inputs(), sink).has_value()) << name;
        ASSERT_EQ(sink.Diagnostics().size(), 1u) << name;
        EXPECT_EQ(sink.Diagnostics()[0].Code, loom::DiagnosticCode::LM125);
        EXPECT_EQ(sink.Diagnostics()[0].Resource.Name, name);
    }
}

// A declared resource that no pass uses gets no object (an object with no usage is invalid): Compile marks it.
// A CpuAccess copy, a used row and an import are not marked.
TEST(RuntimeKeys, ADeclaredRowThatNoPassUsesIsMarkedUnused)
{
    constexpr loom::ResourceKey<loom::Buffer> k_Unused{ "Runtime.Unused" };
    constexpr loom::ResourceKey<loom::Buffer> k_UnusedReadback{ "Runtime.UnusedReadback" };
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    BuildHashGraph(graph, k_EveryFrame, k_EveryFrame);

    const auto declare = [&graph](loom::ResourceKey<loom::Buffer> key, loom::CpuAccess cpu)
    {
        graph.Declare(loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = cpu,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        });
    };

    declare(k_Unused, loom::CpuAccess::None);
    declare(k_UnusedReadback, loom::CpuAccess::Readback);

    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = loom::Compile(graph, Inputs(), sink);
    ASSERT_TRUE(compiled.has_value()) << sink.ErrorCount();
    const std::vector<uint8_t>& unused = compiled->Data().UnusedRows;
    EXPECT_EQ(unused[compiled->ResourceIndexOf(k_Unused.ToRef())], 1u);
    EXPECT_EQ(unused[compiled->ResourceIndexOf(k_UnusedReadback.ToRef())], 0u);
    EXPECT_EQ(unused[compiled->ResourceIndexOf(k_Output.ToRef())], 0u);
    EXPECT_EQ(unused[compiled->ResourceIndexOf(k_Output2.ToRef())], 0u);
}

TEST(RuntimeKeys, ANameIsKeptOnce)
{
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    const auto first = loom::ResourceKey<loom::Image>::FromName(graph, "Runtime.Shared");
    const auto second = loom::PassKey::FromName(graph, std::string{ "Runtime.Shared" });
    EXPECT_EQ(first.Name.data(), second.Name.data());
    EXPECT_EQ(graph.Record().RuntimeNames->Names.size(), 1u);
}

TEST(RuntimeKeys, TheCompiledGraphKeepsTheNamesAfterTheBuilderIsGone)
{
    loom::CollectingSink sink;
    std::optional<loom::CompiledGraph> compiled = CompileRuntimeNamedGraph(sink);
    ASSERT_TRUE(compiled.has_value()) << sink.ErrorCount();

    const loom::CompiledData& data = compiled->Data();
    ASSERT_NE(data.RuntimeNames, nullptr);
    EXPECT_EQ(data.RuntimeNames.use_count(), 1);

    // the literal keys find the rows and passes that the runtime keys made
    const int32_t outputRow = compiled->ResourceIndexOf(k_Output.ToRef());
    const int32_t output2Row = compiled->ResourceIndexOf(k_Output2.ToRef());
    ASSERT_GE(outputRow, 0);
    ASSERT_GE(output2Row, 0);
    EXPECT_EQ(compiled->PassIndexOf(k_Fill), k_FillPass);
    EXPECT_EQ(compiled->PassIndexOf(k_Again), k_AgainPass);

    // the views point into the graph's copies, which outlived the builder and the overwritten source strings
    EXPECT_EQ(loom::KeyOfRow(data, outputRow).Name, "Runtime.Output");
    EXPECT_EQ(loom::KeyOfRow(data, output2Row).Name, "Runtime.Output2");
}

// Host-written rows (HostRows.hpp): a CpuAccess::Upload buffer that Again reads. Upload is row 0, Output2 row 1.
namespace
{
    constexpr loom::ResourceKey<loom::Buffer> k_Upload{ "Runtime.Upload" };
    constexpr loom::ResourceKey<loom::Buffer> k_NotAnUpload{ "Runtime.NotAnUpload" };
    constexpr int32_t k_UploadRow = 0;
    constexpr int32_t k_HostSlots = 2;

    loom::BufferDeclaration UploadDeclaration(int64_t bytes)
    {
        return loom::BufferDeclaration
        {
            .Key = k_Upload,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    std::optional<loom::CompiledGraph> CompileUploadGraph(const loom::BufferDeclaration& upload, loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
        graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
        graph.Declare(upload);

        loom::BufferDeclaration output = UploadDeclaration(k_Bytes);
        output.Key = k_Output2;
        output.Cpu = loom::CpuAccess::Readback;
        graph.Declare(output);

        const auto again = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHashFill", "HashAgainCS");
            pass.Bind("Hashed", k_Upload);
            pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
            pass.Params(k_AgainParams);
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        graph.AddDispatch(k_Again, k_EveryFrame, k_Graphics, again);
        return loom::Compile(graph, Inputs(), sink);
    }

    std::vector<std::byte> Filled(size_t bytes, uint8_t value)
    {
        return std::vector<std::byte>(bytes, std::byte{ value });
    }

    int32_t WriteUpload(loom::HostRows& host, std::span<const std::byte> bytes, loom::CollectingSink& sink)
    {
        return host.Write(k_Upload.ToRef(), bytes, std::source_location::current(), sink);
    }

    bool HasErrorCode(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        const auto sameCode = [code](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == code;
        };

        return std::ranges::any_of(sink.Diagnostics(), sameCode);
    }
}

// Only the Upload buffer is a host row, and it has no contents until the first Write, even one with no bytes.
TEST(HostRows, AnUploadBufferWaitsForItsFirstWrite)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileUploadGraph(UploadDeclaration(k_Bytes), sink);
    ASSERT_TRUE(compiled.has_value());

    loom::HostRows host;
    host.Prepare(*compiled, k_HostSlots);
    ASSERT_EQ(host.Count(), 1);
    EXPECT_EQ(host.IndexOf(k_UploadRow), 0);
    EXPECT_EQ(host.IndexOf(1), -1);
    EXPECT_EQ(host.RowOf(0), k_UploadRow);
    EXPECT_FALSE(host.IsWritten(0));
    EXPECT_TRUE(host.PendingBytes(0, 0).empty());

    EXPECT_EQ(WriteUpload(host, {}, sink), k_UploadRow);
    EXPECT_TRUE(host.IsWritten(0));

    // the first write sends the whole row
    EXPECT_EQ(host.PendingBytes(0, 0).size(), static_cast<size_t>(k_Bytes));
    EXPECT_TRUE(sink.Diagnostics().empty());
}

// Each slot gets the writes that it has not seen, however many frames pass before its turn.
TEST(HostRows, EachSlotGetsEveryWriteItHasNotSeen)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileUploadGraph(UploadDeclaration(k_Bytes), sink);
    ASSERT_TRUE(compiled.has_value());

    loom::HostRows host;
    host.Prepare(*compiled, k_HostSlots);
    EXPECT_EQ(WriteUpload(host, Filled(k_Bytes, 1u), sink), k_UploadRow);
    host.MarkFlushed(0, 0);
    EXPECT_TRUE(host.PendingBytes(0, 0).empty());
    EXPECT_EQ(host.PendingBytes(0, 1).size(), static_cast<size_t>(k_Bytes));
    host.MarkFlushed(0, 1);

    // two writes before the slot's turn: the longer one sets the size, and the newest bytes win
    EXPECT_EQ(WriteUpload(host, Filled(16u, 2u), sink), k_UploadRow);
    EXPECT_EQ(WriteUpload(host, Filled(6u, 3u), sink), k_UploadRow);

    for (int32_t slot = 0; slot < k_HostSlots; ++slot)
    {
        const std::span<const std::byte> pending = host.PendingBytes(0, slot);
        ASSERT_EQ(pending.size(), 16u) << "slot " << slot;
        EXPECT_EQ(pending[5], std::byte{ 3u });
        EXPECT_EQ(pending[6], std::byte{ 2u });
    }
}

// The same bytes are no change, so a WhenInputsChange reader does not run for them. A short write ends on a word.
TEST(HostRows, TheSameBytesAreNoChange)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileUploadGraph(UploadDeclaration(k_Bytes), sink);
    ASSERT_TRUE(compiled.has_value());

    loom::HostRows host;
    host.Prepare(*compiled, 1);
    EXPECT_EQ(WriteUpload(host, Filled(64u, 1u), sink), k_UploadRow);
    host.MarkFlushed(0, 0);
    EXPECT_EQ(WriteUpload(host, Filled(64u, 1u), sink), -1);
    EXPECT_TRUE(host.PendingBytes(0, 0).empty());
    EXPECT_EQ(WriteUpload(host, Filled(5u, 2u), sink), k_UploadRow);
    EXPECT_EQ(host.PendingBytes(0, 0).size(), 8u);
}

// LM708: a key that is not an Upload buffer, and too many bytes. Each key is reported once, and nothing is written.
TEST(HostRows, ABadWriteIsLM708Once)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileUploadGraph(UploadDeclaration(k_Bytes), sink);
    ASSERT_TRUE(compiled.has_value());

    loom::HostRows host;
    host.Prepare(*compiled, 1);
    const std::vector<std::byte> tooLong = Filled(k_Bytes + 1, 1u);

    for (int32_t repeat = 0; repeat < 2; ++repeat)
    {
        EXPECT_EQ(WriteUpload(host, tooLong, sink), -1);
        EXPECT_EQ(host.Write(k_NotAnUpload.ToRef(), Filled(4u, 1u), std::source_location::current(), sink), -1);
    }

    ASSERT_EQ(sink.Diagnostics().size(), 2u);
    EXPECT_EQ(sink.Diagnostics()[0].Code, loom::DiagnosticCode::LM708);
    EXPECT_EQ(sink.Diagnostics()[0].Resource.Hash, k_Upload.Hash);
    EXPECT_EQ(sink.Diagnostics()[0].Expected.Integer, k_Bytes);
    EXPECT_EQ(sink.Diagnostics()[0].Actual.Integer, k_Bytes + 1);
    EXPECT_EQ(sink.Diagnostics()[1].Resource.Hash, k_NotAnUpload.Hash);
    EXPECT_FALSE(host.IsWritten(0));
}

// Each frame slot has its own object, so a GPU write would reach one of them: LM508.
TEST(HostRows, APassThatWritesAnUploadBufferIsLM508)
{
    loom::GraphBuilder graph{ "Runtime.Graph", "Runtime.Library" };
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
    graph.Declare(UploadDeclaration(k_Bytes));

    const auto fill = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashFillCS");
        pass.Bind("Output", k_Upload, loom::AccessModifier::WriteOnly);
        pass.Params(k_FillParams);
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    graph.AddDispatch(k_Fill, k_EveryFrame, k_Graphics, fill);

    loom::CollectingSink sink;
    EXPECT_FALSE(loom::Compile(graph, Inputs(), sink).has_value());
    EXPECT_TRUE(HasErrorCode(sink, loom::DiagnosticCode::LM508));
}

// An Upload buffer keeps its contents, so history and a no-history action have no meaning: LM126.
TEST(HostRows, AnUploadBufferWithHistoryIsLM126)
{
    loom::BufferDeclaration withHistory = UploadDeclaration(k_Bytes);
    withHistory.HistoryDepth = 1;
    withHistory.NoHistoryAction = loom::OnNoHistory::Clear;

    loom::BufferDeclaration withAction = UploadDeclaration(k_Bytes);
    withAction.NoHistoryAction = loom::OnNoHistory::Clear;

    for (const loom::BufferDeclaration& declaration : { withHistory, withAction })
    {
        loom::CollectingSink sink;
        EXPECT_FALSE(CompileUploadGraph(declaration, sink).has_value());
        EXPECT_TRUE(HasErrorCode(sink, loom::DiagnosticCode::LM126));
    }
}
