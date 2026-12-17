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
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "ShaderLibraryTypes.hpp"
#include "compile/CompiledData.hpp"
#include "freeze_test_helpers.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>
#include <gtest/gtest.h>

// BindArray against LoomArrayTest (tests/unit_tests/loom/shaders), with no device. ArrayCS samples Layers[4]; PaintCS
// writes Painted. Each element is an optional read: an element that is not recordable does not stop the pass and gets
// no barrier, and the backend gives its descriptor the filler's view. The filler is a normal read.

using namespace freeze_tests;

namespace
{

    constexpr std::string_view k_Module = "LoomArrayTest";
    constexpr int32_t k_Size = 8;

    constexpr std::array<loom::ResourceKey<loom::Image>, 4> k_Layers
    {
        loom::ResourceKey<loom::Image>{ "Array.Layer0" },
        loom::ResourceKey<loom::Image>{ "Array.Layer1" },
        loom::ResourceKey<loom::Image>{ "Array.Layer2" },
        loom::ResourceKey<loom::Image>{ "Array.Layer3" },
    };

    constexpr loom::ResourceKey<loom::Image> k_Filler{ "Array.Filler" };
    constexpr loom::ResourceKey<loom::Image> k_Painted{ "Array.Painted" };
    constexpr loom::ResourceKey<loom::Sampler> k_Linear{ "Array.Linear" };
    constexpr loom::ResourceKey<loom::Buffer> k_Output{ "Array.Output" };
    constexpr loom::PassKey k_Sample{ "Array.Sample" };
    constexpr loom::PassKey k_Paint{ "Array.Paint" };

    // these tests place nothing: every row has its own memory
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

    std::vector<loom::PipelineReadiness> ReadyPipelines(const loom::CompiledGraph& compiled)
    {
        return std::vector<loom::PipelineReadiness>(static_cast<size_t>(compiled.PipelineCount()),
                                                    loom::PipelineReadiness::Ready);
    }

    // What the graph's statements are. The default is a correct sample pass over four imported layers.
    struct ArrayGraph
    {
        int32_t ElementCount{ 4 };
        bool PlainBind{ false };        // Bind the array binding to one image, not BindArray: LM312
        bool PaintedIsLayer3{ false };  // Layer 3 is Painted, which PaintCS writes (declared after the sample pass)
        bool ArrayOnPainted{ false };   // BindArray on PaintCS's storage image: LM312
    };

    void DeclareResources(loom::GraphBuilder& graph)
    {
        for (const loom::ResourceKey<loom::Image> key : k_Layers)
        {
            graph.Import(loom::ImportDeclaration{ .Key = key,
                                                  .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1) });
        }

        graph.Import(loom::ImportDeclaration{ .Key = k_Filler,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1) });

        graph.Declare(loom::ImageDeclaration
        {
            .Key = k_Painted,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(k_Size, k_Size, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        graph.Declare(loom::SamplerDeclaration{ .Key = k_Linear, .CreateInfo = SamplerCreateInfo{} });
        graph.Declare(loom::BufferDeclaration
        {
            .Key = k_Output,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(int64_t{ 64 } * 16),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    std::optional<loom::CompiledGraph> CompileArrayGraph(const ArrayGraph& shape, loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Array.Graph", "Array.Library" };
        DeclareResources(graph);

        std::vector<loom::ResourceKey<loom::Image>> elements(k_Layers.begin(), k_Layers.begin() + shape.ElementCount);

        if (shape.PaintedIsLayer3)
        {
            elements[3] = k_Painted;
        }

        const auto sample = [&shape, &elements](loom::DispatchBuilder& pass)
        {
            pass.Shader(k_Module, "ArrayCS");

            if (shape.PlainBind)
            {
                pass.Bind("Layers", k_Layers[0]);
            }
            else
            {
                pass.BindArray("Layers", elements, k_Filler);
            }

            pass.Bind("Linear", k_Linear);
            pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(64, 1, 1);
        };

        const auto paint = [&shape](loom::DispatchBuilder& pass)
        {
            pass.Shader(k_Module, "PaintCS");

            if (shape.ArrayOnPainted)
            {
                pass.BindArray("Painted", k_Layers, k_Filler);
            }
            else
            {
                pass.Bind("Painted", k_Painted, loom::AccessModifier::WriteOnly);
            }

            pass.DispatchThreads(k_Size, k_Size, 1);
        };

        // the sample pass first: only an edge can put the paint pass before it
        graph.AddDispatch(k_Sample, k_EveryFrame, k_Graphics, sample);

        if (shape.PaintedIsLayer3 || shape.ArrayOnPainted)
        {
            graph.AddDispatch(k_Paint, k_EveryFrame, k_Graphics, paint);
        }

        return loom::Compile(graph, Inputs(), sink);
    }

    // The codes in the sink, for a failure message
    std::string CodesOf(const loom::CollectingSink& sink)
    {
        std::string codes;

        for (const loom::Diagnostic& diag : sink.Diagnostics())
        {
            codes += std::string{ loom::ToString(diag.Code) } + " ";
        }

        return codes;
    }

    bool HasCode(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        return std::ranges::any_of(sink.Diagnostics(), [code](const loom::Diagnostic& diag) { return diag.Code == code; });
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

    bool HasBarrierFor(const loom::FramePlan& plan, int32_t row)
    {
        return std::ranges::any_of(plan.Barriers, [row](const loom::PlannedBarrier& barrier) { return barrier.Resource == row; });
    }

    std::vector<loom::ResourceState> AllComplete(const loom::CompiledGraph& compiled)
    {
        return std::vector<loom::ResourceState>(compiled.ResourceCount(),
                                                loom::ResourceState{ .Readiness = loom::ResourceReadiness::Complete, .Epoch = 1u });
    }

    constexpr int32_t k_SamplePass = 0;
    constexpr int32_t k_PaintPass = 1;

}

// One slot for the array: the filler is its resource, and the elements follow it in ArrayElements in order.
TEST(BindArray, OneSlotHoldsTheFillerAndEachElement)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileArrayGraph(ArrayGraph{}, sink);
    ASSERT_TRUE(compiled.has_value()) << CodesOf(sink);

    const loom::CompiledData& data = compiled->Data();
    const loom::BoundPass& bound = data.BoundPasses[k_SamplePass];
    const loom::BindingSlot* array = nullptr;

    for (int32_t slot = bound.FirstSlot; slot < bound.FirstSlot + bound.SlotCount; ++slot)
    {
        if (data.Slots[slot].FirstElement >= 0)
        {
            ASSERT_EQ(array, nullptr) << "two array slots";
            array = &data.Slots[slot];
        }
    }

    ASSERT_NE(array, nullptr);
    EXPECT_EQ(array->Kind, lodestone::BindingKind::Texture);
    EXPECT_EQ(array->ArrayCount, 4u);
    EXPECT_EQ(array->Resource.Value, compiled->ResourceIndexOf(k_Filler.ToRef()));

    for (int32_t element = 0; element < 4; ++element)
    {
        EXPECT_EQ(data.ArrayElements[array->FirstElement + element].Value, compiled->ResourceIndexOf(k_Layers[element].ToRef()))
            << "element " << element;
    }
}

// Each element is an optional read in the sampled layout; the filler is a normal read.
TEST(BindArray, ElementsAreOptionalUsesAndTheFillerIsNot)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileArrayGraph(ArrayGraph{}, sink);
    ASSERT_TRUE(compiled.has_value()) << CodesOf(sink);

    const loom::CompiledData& data = compiled->Data();
    const loom::PassUse* filler = UseOf(data, k_SamplePass, compiled->ResourceIndexOf(k_Filler.ToRef()));
    ASSERT_NE(filler, nullptr);
    EXPECT_FALSE(filler->Optional);

    for (const loom::ResourceKey<loom::Image> key : k_Layers)
    {
        const loom::PassUse* use = UseOf(data, k_SamplePass, compiled->ResourceIndexOf(key.ToRef()));
        ASSERT_NE(use, nullptr) << key.Name;
        EXPECT_TRUE(use->Optional) << key.Name;
        EXPECT_EQ(use->Access, loom::ResourceAccess::Read) << key.Name;
        EXPECT_EQ(use->Layout, filler->Layout) << key.Name;
    }
}

TEST(BindArray, AnElementCountThatDiffersFromTheShaderIsLM312)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileArrayGraph(ArrayGraph{ .ElementCount = 3 }, sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM312));
}

TEST(BindArray, APlainBindOfAnArrayBindingIsLM312)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileArrayGraph(ArrayGraph{ .PlainBind = true }, sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM312));
}

TEST(BindArray, BindArrayOfABindingThatIsNotAnArrayIsLM312)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileArrayGraph(ArrayGraph{ .ArrayOnPainted = true }, sink).has_value());
    EXPECT_TRUE(HasCode(sink, loom::DiagnosticCode::LM312));
}

// An element that is not supplied yet does not stop the pass, and gets no barrier. A filler that is not stops it.
TEST(BindArray, APendingElementDoesNotStopThePassAndAPendingFillerDoes)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileArrayGraph(ArrayGraph{}, sink);
    ASSERT_TRUE(compiled.has_value()) << CodesOf(sink);

    const int32_t layer2 = compiled->ResourceIndexOf(k_Layers[2].ToRef());
    const int32_t layer3 = compiled->ResourceIndexOf(k_Layers[3].ToRef());
    const int32_t filler = compiled->ResourceIndexOf(k_Filler.ToRef());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    std::vector<loom::ResourceSync> sync(compiled->ResourceCount());

    std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    resources[layer2].Readiness = loom::ResourceReadiness::Pending;
    resources[layer3].Readiness = loom::ResourceReadiness::Failed;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);
    loom::PlanBarriers(*compiled, resources, sync, k_NoAliasing, 0, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_SamplePass }));
    EXPECT_FALSE(HasBarrierFor(plan, layer2));
    EXPECT_FALSE(HasBarrierFor(plan, layer3));
    EXPECT_TRUE(HasBarrierFor(plan, compiled->ResourceIndexOf(k_Layers[0].ToRef()))) << "a ready element moves to its layout";
    EXPECT_TRUE(HasBarrierFor(plan, filler));

    resources[filler].Readiness = loom::ResourceReadiness::Pending;
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_TRUE(plan.Runs.empty());
    EXPECT_EQ(plan.Decisions[k_SamplePass].Reason, loom::SkipReason::NotCreated);
    EXPECT_EQ(plan.Decisions[k_SamplePass].Cause, filler);
}

// An element that a pass writes is a read like any other: its writer runs first, though it is declared later.
TEST(BindArray, AWriterOfAnElementRunsBeforeTheReader)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileArrayGraph(ArrayGraph{ .PaintedIsLayer3 = true }, sink);
    ASSERT_TRUE(compiled.has_value()) << CodesOf(sink);

    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    const std::vector<loom::ResourceState> resources = AllComplete(*compiled);
    const std::vector<loom::PassControl> controls(compiled->PassCount());
    loom::DecideRuns(*compiled, resources, ReadyPipelines(*compiled), controls, {}, 0, plan);

    EXPECT_EQ(plan.Runs, (std::vector<int32_t>{ k_PaintPass, k_SamplePass }));
}
