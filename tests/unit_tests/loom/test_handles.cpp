#include "AliasLayout.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "freeze_test_helpers.hpp"
#include "order/OrderedGraph.hpp"
#include "profile_test_helpers.hpp"
#include "runtime/AddressSlices.hpp"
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

// Descriptor handles with no GPU. A texture that the shader reads through a handle must have the edges, uses, layouts and
// barriers of a bound one, and two handles that differ must never share a place in a block. Then ReadsByHandle, for the
// handles that the shader finds in a buffer.

using namespace freeze_tests;
using namespace profile_tests;

namespace
{

    constexpr int32_t k_Extent = 64;
    constexpr int64_t k_OutBytes = int64_t{ k_Extent } * k_Extent * 16;
    constexpr int32_t k_FrameSlots = 2;
    constexpr uint32_t k_Alignment = 64u;

    constexpr loom::ResourceKey<loom::Image> k_Painted{ "Handle.Painted" };
    constexpr loom::ResourceKey<loom::Image> k_Lut{ "Handle.Lut" };
    constexpr loom::ResourceKey<loom::Image> k_Counter{ "Handle.Counter" };
    constexpr loom::ResourceKey<loom::Image> k_Scaled{ "Handle.Scaled" };
    constexpr loom::ResourceKey<loom::Sampler> k_PointSampler{ "Handle.Point" };
    constexpr loom::ResourceKey<loom::Buffer> k_OutA{ "Handle.OutA" };
    constexpr loom::ResourceKey<loom::Buffer> k_OutB{ "Handle.OutB" };
    constexpr loom::ResourceKey<loom::Buffer> k_OutC{ "Handle.OutC" };
    constexpr loom::FrameTargetKey k_WindowTarget{ "Handle.Window" };

    constexpr loom::PassKey k_Paint{ "Handle.Paint" };
    constexpr loom::PassKey k_Sample{ "Handle.Sample" };
    constexpr loom::PassKey k_Count{ "Handle.Count" };
    constexpr loom::PassKey k_CopyCount{ "Handle.CopyCount" };
    constexpr loom::PassKey k_PaintScaled{ "Handle.PaintScaled" };
    constexpr loom::PassKey k_CopyScaled{ "Handle.CopyScaled" };
    constexpr loom::PassKey k_Reader{ "Handle.Reader" };

    struct OneWord
    {
        uint32_t Value{ 0u };
    };

    loom::ImageDeclaration ImageOf(loom::ResourceKey<loom::Image> key, loom::ExtentSource extent, int32_t history_depth);
    loom::BufferDeclaration OutOf(loom::ResourceKey<loom::Buffer> key);

    void BuildPaint(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Image> target);
    void BuildCopy(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Image> source, loom::ResourceKey<loom::Buffer> out);

    // A write then a sample (Painted), an import (Lut), a history ring (Counter) and an image that follows a frame target
    // (Scaled)
    void BuildHandlePlan(loom::GraphBuilder& graph);

    // Two passes of CopyCS that read Painted into two buffers
    void BuildTwoCopies(loom::GraphBuilder& graph);

    // Paint writes Painted, and Reader finds it through a handle in a buffer
    void BuildHandleReader(loom::GraphBuilder& graph, loom::ResourceKey<loom::Image> image);

    // One dispatch of a LoomHandleTest entry point that reads Painted under `binding`
    void AddTestPass(loom::GraphBuilder& graph, loom::PassKey key, std::string_view entry_point, std::string_view binding,
                     loom::ResourceKey<loom::Buffer> out);

    int32_t HandleSlotOf(const loom::CompiledGraph& compiled, loom::PassKey pass, lodestone::BindingKind kind);

    const loom::CompiledPipeline& PipelineOf(const loom::CompiledGraph& compiled, loom::PassKey pass);

    // The place of a slot's value in the first frame slot and ring phase
    uint32_t PlaceOf(const loom::CompiledData& data, int32_t slot_index);

}

TEST(Handles, BothProfilesPlanTheSameBarriersAndLayouts)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildHandlePlan(graph);
    const std::optional<loom::CompiledGraph> bound = CompileClean(graph, k_BoundProfile);
    const std::optional<loom::CompiledGraph> handles = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(bound.has_value());
    ASSERT_TRUE(handles.has_value());

    // the profiles really differ: three in Sample, one in Count, and one in each copy
    const auto isHandle = [](const loom::BindingSlot& slot)
    {
        return slot.Form == lodestone::PlacementKind::Handle;
    };

    EXPECT_EQ(std::ranges::count_if(bound->Data().Slots, isHandle), 0);
    EXPECT_EQ(std::ranges::count_if(handles->Data().Slots, isHandle), 6);

    ExpectSameCompile(bound->Data(), handles->Data());

    loom::AliasLayout boundAliases;
    boundAliases.Placements.resize(static_cast<size_t>(bound->Data().RowCount));
    const std::vector<std::string> boundPlans = PlansOf(*bound, boundAliases, 4);
    EXPECT_EQ(boundPlans, PlansOf(*handles, boundAliases, 4));
    const std::string intoReadOnly = std::to_string(static_cast<int64_t>(rhi::ImageLayout::General)) + " -> " +
                                     std::to_string(static_cast<int64_t>(rhi::ImageLayout::ReadOnly));
    EXPECT_NE(boundPlans.front().find(intoReadOnly), std::string::npos) << "a graph with no layout change proves nothing";
}

// The descriptor table states one layout for a sampled image. An uploaded image rests in it too, and no message says
// when a layout is wrong, so the value itself is the test.
TEST(Handles, ASampledHandleHasTheLayoutOfTheTable)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildHandlePlan(graph);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();
    int32_t textures = 0;

    for (size_t slotIndex = 0u; slotIndex < data.Slots.size(); ++slotIndex)
    {
        const loom::BindingSlot& slot = data.Slots[slotIndex];

        if (slot.Form == lodestone::PlacementKind::Handle && slot.Kind == lodestone::BindingKind::Texture)
        {
            EXPECT_EQ(data.SlotLayouts[slotIndex], rhi::ImageLayout::ReadOnly);
            ++textures;
        }
    }

    EXPECT_EQ(textures, 5);
}

// The set of the table goes into the layout of a pipeline that reads it, and into no other
TEST(Handles, OnlyAShaderThatReadsTheTableNeedsIt)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildHandlePlan(graph);
    const std::optional<loom::CompiledGraph> bound = CompileClean(graph, k_BoundProfile);
    const std::optional<loom::CompiledGraph> handles = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(bound.has_value());
    ASSERT_TRUE(handles.has_value());
    EXPECT_EQ(bound->Data().DescriptorTableSet, -1);
    EXPECT_EQ(handles->Data().DescriptorTableSet, 3);
    EXPECT_FALSE(PipelineOf(*bound, k_Sample).ReadsDescriptorTable);
    EXPECT_TRUE(PipelineOf(*handles, k_Sample).ReadsDescriptorTable);
    EXPECT_TRUE(PipelineOf(*handles, k_Count).ReadsDescriptorTable);
    EXPECT_FALSE(PipelineOf(*handles, k_Paint).ReadsDescriptorTable);
}

// Tick gives Lut (an import) and Scaled (an OfTarget image) another object while an older frame runs, so each frame slot
// keeps its own copy of their handles. Painted has one object for the life of the graph.
TEST(Handles, OnlyImagesThatCanChangeGetASlicePerFrameSlot)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildHandlePlan(graph);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();
    const std::vector<int32_t> phases = PhasesOf(data);
    const loom::AddressSliceLayout layout = loom::PackAddressSlices(data, phases, k_FrameSlots, k_Alignment);

    const int32_t scaled = HandleSlotOf(*compiled, k_CopyScaled, lodestone::BindingKind::Texture);
    EXPECT_NE(layout.OffsetOf(scaled, 0), layout.OffsetOf(scaled, 1));

    const int32_t sampler = HandleSlotOf(*compiled, k_Sample, lodestone::BindingKind::Sampler);
    EXPECT_NE(layout.OffsetOf(sampler, 0), layout.OffsetOf(sampler, 1)) << "the sampler is in one block with Lut";

    loom::GraphBuilder copies{ "Handle.Graph", "Handle.Library" };
    BuildTwoCopies(copies);
    const std::optional<loom::CompiledGraph> fixed = CompileClean(copies, k_ModernProfile);
    ASSERT_TRUE(fixed.has_value());
    const loom::AddressSliceLayout fixedLayout = loom::PackAddressSlices(fixed->Data(), PhasesOf(fixed->Data()), k_FrameSlots, k_Alignment);
    const int32_t painted = HandleSlotOf(*fixed, k_CopyCount, lodestone::BindingKind::Texture);
    EXPECT_EQ(fixedLayout.OffsetOf(painted, 0), fixedLayout.OffsetOf(painted, 1));
}

// The sampled handle, the storage handle and the handle of each view of one image are different numbers. Both passes
// write the same buffer field here, so only the image field decides whether they can share a slice.
TEST(Handles, DifferentHandlesOfOneImageNeverShareAPlace)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildTwoCopies(graph);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(compiled.has_value());

    const int32_t first = HandleSlotOf(*compiled, k_CopyCount, lodestone::BindingKind::Texture);
    const int32_t second = HandleSlotOf(*compiled, k_CopyScaled, lodestone::BindingKind::Texture);
    loom::CompiledData data = compiled->Data();

    // one buffer for both, so that the address field does not keep the slices apart
    const loom::ResourceIndex out = data.Frozen.Resources.empty() ? loom::ResourceIndex{} : loom::ResourceIndex{ compiled->ResourceIndexOf(k_OutA.ToRef()) };

    for (loom::BindingSlot& slot : data.Slots)
    {
        if (slot.Form == lodestone::PlacementKind::Pointer)
        {
            slot.Resource = out;
        }
    }

    EXPECT_EQ(PlaceOf(data, first), PlaceOf(data, second)) << "equal handles share";

    data.Slots[second].Kind = lodestone::BindingKind::StorageTexture;
    EXPECT_NE(PlaceOf(data, first), PlaceOf(data, second)) << "sampled and storage";

    data.Slots[second].Kind = lodestone::BindingKind::Texture;
    data.Slots[second].View = 0;
    EXPECT_NE(PlaceOf(data, first), PlaceOf(data, second)) << "the image and a view of it";
}

// LM605: two passes of one level read one image, one of them as a storage image. Bound, both take General. The
// descriptor table has no sampled descriptor for that.
TEST(Handles, AStorageReadInTheSameLevelIsLM605)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
    graph.Declare(OutOf(k_OutA));
    graph.Declare(OutOf(k_OutB));
    AddTestPass(graph, k_Sample, "SampledCS", "held.Source", k_OutA);
    AddTestPass(graph, k_Reader, "StoredCS", "Stored", k_OutB);

    EXPECT_TRUE(CompileClean(graph, k_BoundProfile).has_value());
    EXPECT_EQ(OnlyErrorOf(graph, k_ModernProfile, "held.Source"), loom::DiagnosticCode::LM605);
}

// A view of depth and stencil together has no slot in the table
TEST(Handles, ADepthStencilImageIsLM605)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::Depth24PlusStencil8, 1) });
    graph.Declare(OutOf(k_OutA));
    AddTestPass(graph, k_Sample, "SampledCS", "held.Source", k_OutA);

    EXPECT_TRUE(CompileClean(graph, k_BoundProfile).has_value());
    EXPECT_EQ(OnlyErrorOf(graph, k_ModernProfile, "held.Source"), loom::DiagnosticCode::LM605);
}

TEST(Handles, AHandleInThePushConstantsIsLM314)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
    graph.Declare(OutOf(k_OutA));
    AddTestPass(graph, k_Sample, "PushedCS", "pushed", k_OutA);
    EXPECT_EQ(OnlyErrorOf(graph, k_ModernProfile, "pushed"), loom::DiagnosticCode::LM314);
}

TEST(Handles, AHandleBesidePlainDataIsLM313)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
    graph.Declare(OutOf(k_OutA));
    AddTestPass(graph, k_Sample, "MixedCS", "mixed.Source", k_OutA);
    EXPECT_EQ(OnlyErrorOf(graph, k_ModernProfile, "mixed"), loom::DiagnosticCode::LM313);
}

// ReadsByHandle is a sampled read: its writer runs first, and the barrier between them changes the layout
TEST(ReadsByHandle, TheWriterRunsFirstWithABarrier)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    BuildHandleReader(graph, k_Painted);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(compiled.has_value());
    const loom::CompiledData& data = compiled->Data();
    const int32_t painted = compiled->ResourceIndexOf(k_Painted.ToRef());
    const int32_t reader = compiled->PassIndexOf(k_Reader);
    EXPECT_EQ(data.Ordered.Levels[compiled->PassIndexOf(k_Paint)], 0);
    EXPECT_EQ(data.Ordered.Levels[reader], 1);

    const loom::PassUse* const use = loom::FindUse(data, reader, painted);
    ASSERT_NE(use, nullptr);
    EXPECT_EQ(use->Access, loom::ResourceAccess::Read);
    EXPECT_EQ(use->Layout, rhi::ImageLayout::ReadOnly);
    EXPECT_EQ(use->Scope.Stages, rhi::PipelineStage::ComputeShader);
    EXPECT_EQ(use->Scope.Accesses, rhi::Access::ShaderSampledRead);
    EXPECT_TRUE(use->Optional);

    loom::AliasLayout aliases;
    aliases.Placements.resize(static_cast<size_t>(data.RowCount));
    const std::string plan = PlansOf(*compiled, aliases, 2).back();
    const std::string intoReadOnly = "layout " + std::to_string(static_cast<int64_t>(rhi::ImageLayout::General)) + " -> " +
                                     std::to_string(static_cast<int64_t>(rhi::ImageLayout::ReadOnly));
    EXPECT_NE(plan.find(intoReadOnly), std::string::npos) << plan;
}

// The app has no handle of an image that does not exist, so the shader does not read it, and the pass runs
TEST(ReadsByHandle, AMissingImageDoesNotStopThePass)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
    graph.Declare(ImageOf(k_Scaled, loom::ExtentSource::Fixed(k_Extent, k_Extent, 1), 0));

    const auto read = [](loom::DispatchBuilder& pass)
    {
        constexpr std::array k_Images{ k_Painted };
        BuildPaint(pass, k_Scaled);
        pass.ReadsByHandle(k_Images);
    };

    graph.AddDispatch(k_Reader, k_EveryFrame, k_Graphics, read);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_ModernProfile);
    ASSERT_TRUE(compiled.has_value());

    std::vector<loom::ResourceState> resources(static_cast<size_t>(compiled->Data().RowCount),
                                               loom::ResourceState{ .Readiness = loom::ResourceReadiness::Complete, .Epoch = 1u });
    resources[compiled->ResourceIndexOf(k_Painted.ToRef())] = loom::ResourceState{ .Readiness = loom::ResourceReadiness::Pending, .Epoch = 1u };
    const std::vector<loom::PipelineReadiness> pipelines(static_cast<size_t>(compiled->PipelineCount()), loom::PipelineReadiness::Ready);
    std::vector<loom::PassControl> controls(static_cast<size_t>(compiled->PassCount()));
    const std::vector<loom::ResourceSync> sync(compiled->Data().CopyRows.size());
    loom::FramePlan plan;
    loom::PrepareFramePlan(*compiled, plan);
    loom::DecideRuns(*compiled, resources, pipelines, controls, sync, 0, plan);
    EXPECT_EQ(plan.Runs.size(), 1u);
}

// LM128: Tick would give the image another object after the app stored its handle
TEST(ReadsByHandle, ARingOrAnImageOfATargetIsLM128)
{
    loom::GraphBuilder ring{ "Handle.Graph", "Handle.Library" };
    BuildHandleReader(ring, k_Counter);
    EXPECT_EQ(OnlyErrorOf(ring, k_ModernProfile, ""), loom::DiagnosticCode::LM128);

    loom::GraphBuilder target{ "Handle.Graph", "Handle.Library" };
    BuildHandleReader(target, k_Scaled);
    EXPECT_EQ(OnlyErrorOf(target, k_ModernProfile, ""), loom::DiagnosticCode::LM128);
}

// LM605 also for an image that the pass reads through a handle in a buffer and as a bound storage image
TEST(ReadsByHandle, AStorageReadInTheSamePassIsLM605)
{
    loom::GraphBuilder graph{ "Handle.Graph", "Handle.Library" };
    graph.Import(loom::ImportDeclaration{ .Key = k_Painted,
                                          .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
    graph.Declare(OutOf(k_OutA));

    const auto read = [](loom::DispatchBuilder& pass)
    {
        constexpr std::array k_Images{ k_Painted };
        pass.Shader("LoomHandleTest", "StoredCS");
        pass.Bind("Stored", k_Painted, loom::AccessModifier::ReadOnly);
        pass.Bind("Out", k_OutA, loom::AccessModifier::WriteOnly);
        pass.ReadsByHandle(k_Images);
        pass.DispatchThreads(k_Extent, 1, 1);
    };

    graph.AddDispatch(k_Reader, k_EveryFrame, k_Graphics, read);
    EXPECT_EQ(OnlyErrorOf(graph, k_ModernProfile, ""), loom::DiagnosticCode::LM605);
}

namespace
{

    loom::ImageDeclaration ImageOf(loom::ResourceKey<loom::Image> key, loom::ExtentSource extent, int32_t history_depth)
    {
        return loom::ImageDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA32Float,
            .Extent = extent,
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = history_depth,
            .NoHistoryAction = history_depth > 0 ? loom::OnNoHistory::Clear : loom::OnNoHistory::Invalid,
        };
    }

    loom::BufferDeclaration OutOf(loom::ResourceKey<loom::Buffer> key)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(k_OutBytes),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    void BuildPaint(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Image> target)
    {
        pass.Shader("LoomHandles", "PaintTargetCS");
        pass.Bind("Target", target, loom::AccessModifier::WriteOnly);
        pass.StaticParams(OneWord{});
        pass.DispatchThreads(k_Extent, k_Extent, 1);
    }

    void BuildCopy(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Image> source, loom::ResourceKey<loom::Buffer> out)
    {
        pass.Shader("LoomHandles", "CopyCS");
        pass.Bind("copy.Source", source);
        pass.Bind("copy.Out", out, loom::AccessModifier::WriteOnly);
        pass.StaticParams(OneWord{ .Value = static_cast<uint32_t>(k_Extent) });
        pass.DispatchThreads(k_Extent, k_Extent, 1);
    }

    void BuildHandlePlan(loom::GraphBuilder& graph)
    {
        const loom::ExtentSource fixed = loom::ExtentSource::Fixed(k_Extent, k_Extent, 1);
        graph.Import(k_WindowTarget);
        graph.Declare(ImageOf(k_Painted, fixed, 0));
        graph.Declare(ImageOf(k_Counter, fixed, 1));
        graph.Declare(ImageOf(k_Scaled, loom::ExtentSource::OfTarget(k_WindowTarget, 1.0f), 0));
        graph.Import(loom::ImportDeclaration{ .Key = k_Lut,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
        graph.Declare(loom::SamplerDeclaration{ .Key = k_PointSampler, .CreateInfo = {} });
        graph.Declare(OutOf(k_OutA));
        graph.Declare(OutOf(k_OutB));
        graph.Declare(OutOf(k_OutC));

        const auto paint = [](loom::DispatchBuilder& pass)
        {
            BuildPaint(pass, k_Painted);
        };

        const auto sample = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "SampleCS");
            pass.Bind("sampled.Painted", k_Painted);
            pass.Bind("sampled.Lut", k_Lut);
            pass.Bind("sampled.Point", k_PointSampler);
            pass.Bind("sampled.Out", k_OutA, loom::AccessModifier::WriteOnly);
            pass.StaticParams(OneWord{ .Value = static_cast<uint32_t>(k_Extent) });
            pass.DispatchThreads(k_Extent, k_Extent, 1);
        };

        const auto count = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "CountCS");
            pass.BindPrevious("count.Previous", k_Counter);
            pass.Bind("Target", k_Counter, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_Extent, k_Extent, 1);
        };

        const auto copyCount = [](loom::DispatchBuilder& pass)
        {
            BuildCopy(pass, k_Counter, k_OutB);
        };

        const auto paintScaled = [](loom::DispatchBuilder& pass)
        {
            BuildPaint(pass, k_Scaled);
        };

        const auto copyScaled = [](loom::DispatchBuilder& pass)
        {
            BuildCopy(pass, k_Scaled, k_OutC);
        };

        graph.AddDispatch(k_Paint, k_EveryFrame, k_Graphics, paint);
        graph.AddDispatch(k_Sample, k_EveryFrame, k_Graphics, sample);
        graph.AddDispatch(k_Count, k_EveryFrame, k_Graphics, count);
        graph.AddDispatch(k_CopyCount, k_EveryFrame, k_Graphics, copyCount);
        graph.AddDispatch(k_PaintScaled, k_EveryFrame, k_Graphics, paintScaled);
        graph.AddDispatch(k_CopyScaled, k_EveryFrame, k_Graphics, copyScaled);
    }

    void BuildTwoCopies(loom::GraphBuilder& graph)
    {
        graph.Declare(ImageOf(k_Painted, loom::ExtentSource::Fixed(k_Extent, k_Extent, 1), 0));
        graph.Declare(OutOf(k_OutA));
        graph.Declare(OutOf(k_OutB));

        const auto paint = [](loom::DispatchBuilder& pass)
        {
            BuildPaint(pass, k_Painted);
        };

        const auto copyA = [](loom::DispatchBuilder& pass)
        {
            BuildCopy(pass, k_Painted, k_OutA);
        };

        const auto copyB = [](loom::DispatchBuilder& pass)
        {
            BuildCopy(pass, k_Painted, k_OutB);
        };

        graph.AddDispatch(k_Paint, k_EveryFrame, k_Graphics, paint);
        graph.AddDispatch(k_CopyCount, k_EveryFrame, k_Graphics, copyA);
        graph.AddDispatch(k_CopyScaled, k_EveryFrame, k_Graphics, copyB);
    }

    void BuildHandleReader(loom::GraphBuilder& graph, loom::ResourceKey<loom::Image> image)
    {
        const loom::ExtentSource fixed = loom::ExtentSource::Fixed(k_Extent, k_Extent, 1);
        graph.Import(k_WindowTarget);
        graph.Declare(ImageOf(k_Painted, fixed, 0));
        graph.Declare(ImageOf(k_Counter, fixed, 1));
        graph.Declare(ImageOf(k_Scaled, loom::ExtentSource::OfTarget(k_WindowTarget, 1.0f), 0));
        graph.Import(loom::ImportDeclaration{ .Key = k_Lut,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
        graph.Declare(OutOf(k_OutA));

        const auto paint = [image](loom::DispatchBuilder& pass)
        {
            BuildPaint(pass, image);
        };

        const auto read = [image](loom::DispatchBuilder& pass)
        {
            const std::array images{ image };
            BuildCopy(pass, k_Lut, k_OutA);
            pass.ReadsByHandle(images);
        };

        // the reader is declared first, so only the edge puts it second
        graph.AddDispatch(k_Reader, k_EveryFrame, k_Graphics, read);
        graph.AddDispatch(k_Paint, k_EveryFrame, k_Graphics, paint);
    }

    void AddTestPass(loom::GraphBuilder& graph, loom::PassKey key, std::string_view entry_point, std::string_view binding,
                     loom::ResourceKey<loom::Buffer> out)
    {
        const auto build = [entry_point, binding, out](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandleTest", entry_point);
            pass.Bind(binding, k_Painted, loom::AccessModifier::ReadOnly);
            pass.Bind("Out", out, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_Extent, 1, 1);
        };

        graph.AddDispatch(key, k_EveryFrame, k_Graphics, build);
    }

    int32_t HandleSlotOf(const loom::CompiledGraph& compiled, loom::PassKey pass, lodestone::BindingKind kind)
    {
        const loom::CompiledData& data = compiled.Data();
        const loom::BoundPass& bound = data.BoundPasses[compiled.PassIndexOf(pass)];

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            if (data.Slots[slotIndex].Form == lodestone::PlacementKind::Handle && data.Slots[slotIndex].Kind == kind)
            {
                return slotIndex;
            }
        }

        ADD_FAILURE() << pass.Name << " has no such handle";
        return bound.FirstSlot;
    }

    const loom::CompiledPipeline& PipelineOf(const loom::CompiledGraph& compiled, loom::PassKey pass)
    {
        const loom::CompiledData& data = compiled.Data();
        return data.Pipelines[data.LaidOut.Passes[compiled.PassIndexOf(pass)].Pipeline];
    }

    uint32_t PlaceOf(const loom::CompiledData& data, int32_t slot_index)
    {
        const loom::AddressSliceLayout layout = loom::PackAddressSlices(data, PhasesOf(data), k_FrameSlots, k_Alignment);
        return layout.OffsetOf(slot_index, 0);
    }

}
