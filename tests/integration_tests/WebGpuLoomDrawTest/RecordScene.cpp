#include "RecordScene.hpp"
#include "Declarations.hpp"
#include "FrameTarget.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "RecordContext.hpp"
#include "ResourceContextWebGpu.hpp"
#include "ResourceTypes.hpp"
#include "SequenceBuilder.hpp"
#include "TargetExtents.hpp"
#include <webgpu/webgpu_cpp.h>
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace
{

using namespace loom_record;

constexpr loom::ResourceKey<loom::Buffer> k_FirstArguments{ "LoomRecord.FirstArguments" };
constexpr loom::ResourceKey<loom::Buffer> k_CopiedArguments{ "LoomRecord.CopiedArguments" };
constexpr loom::ResourceKey<loom::Buffer> k_SecondArguments{ "LoomRecord.SecondArguments" };
constexpr loom::ResourceKey<loom::Buffer> k_Count{ "LoomRecord.Count" };
constexpr loom::ResourceKey<loom::Buffer> k_Predicate{ "LoomRecord.Predicate" };
constexpr loom::ResourceKey<loom::Image> k_Color{ "LoomRecord.Color" };
constexpr loom::ResourceKey<loom::Image> k_Depth{ "LoomRecord.Depth" };
constexpr loom::ResourceKey<loom::Image> k_Small{ "LoomRecord.Small" };

constexpr loom::SequenceKey k_Passes{ "LoomRecord.Passes" };
constexpr loom::PassKey k_CullFirst{ "LoomRecord.CullFirst" };
constexpr loom::PassKey k_CopyArguments{ "LoomRecord.CopyArguments" };
constexpr loom::PassKey k_CullSecond{ "LoomRecord.CullSecond" };
constexpr loom::PassKey k_Paint{ "LoomRecord.Paint" };
constexpr loom::PassKey k_Overpaint{ "LoomRecord.Overpaint" };
constexpr loom::PassKey k_Show{ "LoomRecord.Show" };
constexpr loom::PassKey k_Capture{ "LoomRecord.Capture" };
constexpr loom::PassKey k_Refused{ "LoomRecord.Refused" };

constexpr loom::RunPolicy k_EveryFrame = loom::RunPolicy::EveryFrame;
constexpr loom::QueueAffinity k_Graphics = loom::QueueAffinity::Graphics;
constexpr int32_t k_ArgumentBytes = 16;

using RecordDelegate = Delegate<void(loom::RecordContext&)>;

// The upper half of clip space, so a viewport of the wrong size moves the lower edge. CullCS's first vertex is 3.
constexpr std::string_view k_PaintCode = R"(
@vertex
fn PaintVS(@builtin(vertex_index) vertex : u32) -> @builtin(position) vec4f
{
    var corners = array<vec2f, 3>(vec2f(-1.0, 0.0), vec2f(7.0, 0.0), vec2f(-1.0, 8.0));
    return vec4f(corners[vertex - 3u], 0.5, 1.0);
}

@fragment
fn PaintPS(@builtin(position) position : vec4f) -> @location(0) vec4f
{
    if (position.x >= 16.0)
    {
        discard;
    }

    return vec4f(0.0, 1.0, 0.0, 1.0);
}
)";

constexpr std::string_view k_OverpaintCode = R"(
@group(0) @binding(0) var paintedDepth : texture_depth_2d;

@vertex
fn OverpaintVS(@builtin(vertex_index) vertex : u32) -> @builtin(position) vec4f
{
    var corners = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(corners[vertex - 3u], 0.25, 1.0);
}

@fragment
fn OverpaintPS(@builtin(position) position : vec4f) -> @location(0) vec4f
{
    return vec4f(textureLoad(paintedDepth, vec2u(position.xy), 0), 0.0, 0.0, 0.0);
}
)";

loom::ImageDeclaration ImageOfExtent(loom::ResourceKey<loom::Image> key, lodestone::TextureFormat format,
                                     const loom::ExtentSource& extent);
loom::BufferDeclaration ArgumentBuffer(loom::ResourceKey<loom::Buffer> key, int32_t bytes);
void AddCull(loom::SequenceBuilder& sequence, loom::PassKey pass, loom::ResourceKey<loom::Buffer> arguments);
// A Record pass that draws into k_Color and k_Small
void AddTwoTargets(loom::GraphBuilder& graph);
void RecordNothing(loom::RecordContext& context);
wgpu::ShaderModule MakeModule(const wgpu::Device& device, std::string_view code);

}

namespace loom_record
{

void RecordScene::Expect(bool condition, const char* what)
{
    if (!condition && Failure.empty())
    {
        Failure = what;
    }
}

void RecordScene::CopyArguments(loom::RecordContext& context)
{
    Expect(context.CommandEncoder() != nullptr, "a pass with no target got no command encoder");
    Expect(context.RenderPass() == nullptr, "a pass with no target got a render pass");
    Expect(context.RenderExtent().IsEmpty(), "a pass with no target got a render extent");
    Expect(!context.BufferOf(k_SecondArguments), "BufferOf returned a buffer that the pass did not declare");
    Expect(!context.ImageOf(k_Color), "ImageOf returned an image that the pass did not declare");
    Expect(context.ImageInfoOf(k_Color).Type == ResourceType::Invalid, "ImageInfoOf described an undeclared image");
    Expect(!context.TargetOf(k_RecordScreen).has_value(), "TargetOf returned a target that the pass did not declare");

    context.CommandEncoder().CopyBufferToBuffer(rhi::UnwrapWebGpuBuffer(context.BufferOf(k_FirstArguments)), 0u,
                                                rhi::UnwrapWebGpuBuffer(context.BufferOf(k_CopiedArguments)), 0u,
                                                static_cast<uint64_t>(k_ArgumentBytes));
}

void RecordScene::Paint(loom::RecordContext& context)
{
    const ResourceDescription color = context.ImageInfoOf(k_Color);
    const loom::Extent2D extent = context.RenderExtent();
    Expect(context.CommandEncoder() == nullptr, "a pass with targets got the locked command encoder");
    Expect(color.Width == extent.Width * 2 && color.Height == extent.Height * 2, "the render extent is not half the image");

    const wgpu::RenderPassEncoder& renderPass = context.RenderPass();
    renderPass.SetPipeline(PaintPipeline);
    renderPass.DrawIndirect(rhi::UnwrapWebGpuBuffer(context.BufferOf(k_CopiedArguments)), 0u);
}

void RecordScene::Overpaint(loom::RecordContext& context)
{
    wgpu::BindGroupEntry entry{};
    entry.binding = 0u;
    entry.textureView = rhi::UnwrapWebGpuTextureView(context.ImageOf(k_Depth));
    wgpu::BindGroupDescriptor groupInfo{};
    groupInfo.layout = OverpaintPipeline.GetBindGroupLayout(0u);
    groupInfo.entryCount = 1u;
    groupInfo.entries = &entry;

    const wgpu::RenderPassEncoder& renderPass = context.RenderPass();
    renderPass.SetPipeline(OverpaintPipeline);
    renderPass.SetBindGroup(0u, Device.CreateBindGroup(&groupInfo));
    renderPass.DrawIndirect(rhi::UnwrapWebGpuBuffer(context.BufferOf(k_SecondArguments)), 0u);
}

void RecordScene::Show(loom::RecordContext& context)
{
    const std::optional<loom::AcquiredTarget> screen = context.TargetOf(k_RecordScreen);
    Expect(screen.has_value(), "TargetOf returned nothing for a declared target");

    if (!screen.has_value())
    {
        return;
    }

    wgpu::TexelCopyTextureInfo source{};
    source.texture = rhi::UnwrapWebGpuTexture(context.ImageOf(k_Color));
    wgpu::TexelCopyTextureInfo destination{};
    destination.texture = screen->Texture;
    const wgpu::Extent3D extent
    {
        static_cast<uint32_t>(screen->Extent.Width),
        static_cast<uint32_t>(screen->Extent.Height),
        1u,
    };

    context.CommandEncoder().CopyTextureToTexture(&source, &destination, &extent);
}

void TargetCapture::Record(loom::RecordContext& context)
{
    const std::optional<loom::AcquiredTarget> target = context.TargetOf(Target);

    if (!Destination || !target.has_value())
    {
        return;
    }

    wgpu::TexelCopyTextureInfo source{};
    source.texture = target->Texture;
    wgpu::TexelCopyBufferInfo destination{};
    destination.buffer = Destination;
    destination.layout.bytesPerRow = RowBytes;
    destination.layout.rowsPerImage = static_cast<uint32_t>(target->Extent.Height);
    const wgpu::Extent3D extent
    {
        static_cast<uint32_t>(target->Extent.Width),
        static_cast<uint32_t>(target->Extent.Height),
        1u,
    };

    context.CommandEncoder().CopyTextureToBuffer(&source, &destination, &extent);
    Destination = nullptr;
}

void CreatePipelines(RecordScene& scene, const wgpu::Device& device)
{
    scene.Device = device;
    const wgpu::ShaderModule paint = MakeModule(device, k_PaintCode);
    const wgpu::ShaderModule overpaint = MakeModule(device, k_OverpaintCode);

    const wgpu::BlendComponent add
    {
        .operation = wgpu::BlendOperation::Add,
        .srcFactor = wgpu::BlendFactor::One,
        .dstFactor = wgpu::BlendFactor::One,
    };
    const wgpu::BlendState additive{ .color = add, .alpha = add };

    wgpu::ColorTargetState color{};
    color.format = wgpu::TextureFormat::RGBA8Unorm;
    wgpu::FragmentState fragment{};
    fragment.module = paint;
    fragment.entryPoint = "PaintPS";
    fragment.targetCount = 1u;
    fragment.targets = &color;

    wgpu::DepthStencilState depth{};
    depth.format = wgpu::TextureFormat::Depth32Float;
    depth.depthWriteEnabled = true;
    depth.depthCompare = wgpu::CompareFunction::Always;

    wgpu::RenderPipelineDescriptor info{};
    info.vertex.module = paint;
    info.vertex.entryPoint = "PaintVS";
    info.fragment = &fragment;
    info.depthStencil = &depth;
    scene.PaintPipeline = device.CreateRenderPipeline(&info);

    color.blend = &additive;
    fragment.module = overpaint;
    fragment.entryPoint = "OverpaintPS";
    depth.depthWriteEnabled = false;
    depth.depthCompare = wgpu::CompareFunction::Less;
    info.vertex.module = overpaint;
    info.vertex.entryPoint = "OverpaintVS";
    scene.OverpaintPipeline = device.CreateRenderPipeline(&info);
}

void BuildRecordGraph(loom::GraphBuilder& graph, RecordScene& scene)
{
    const loom::ExtentSource screenSized = loom::ExtentSource::OfTarget(k_RecordScreen, 1.0f);
    graph.Import(k_RecordScreen);
    graph.Declare(ArgumentBuffer(k_FirstArguments, k_ArgumentBytes));
    graph.Declare(ArgumentBuffer(k_CopiedArguments, k_ArgumentBytes));
    graph.Declare(ArgumentBuffer(k_SecondArguments, k_ArgumentBytes));
    graph.Declare(ArgumentBuffer(k_Count, 4));
    graph.Declare(ImageOfExtent(k_Color, lodestone::TextureFormat::RGBA8Unorm, screenSized));
    graph.Declare(ImageOfExtent(k_Depth, lodestone::TextureFormat::Depth32Float, screenSized));

    const auto copyArguments = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_FirstArguments, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
        pass.Uses(k_CopiedArguments, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
        pass.Record(RecordDelegate::Create<RecordScene, &RecordScene::CopyArguments>(&scene));
    };

    const auto paint = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_CopiedArguments, loom::ResourceAccess::Read, loom::BufferUse::Indirect);
        pass.Uses(k_Color, loom::ResourceAccess::Write, loom::ImageUse::ColorTarget);
        pass.Uses(k_Depth, loom::ResourceAccess::Write, loom::ImageUse::DepthTarget);
        pass.Record(RecordDelegate::Create<RecordScene, &RecordScene::Paint>(&scene));
    };

    const auto overpaint = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_SecondArguments, loom::ResourceAccess::Read, loom::BufferUse::Indirect);
        pass.Uses(k_Color, loom::ResourceAccess::ReadWrite, loom::ImageUse::ColorTarget);
        pass.Uses(k_Depth, loom::ResourceAccess::Read, loom::ImageUse::DepthTarget);
        pass.Uses(k_Depth, loom::ResourceAccess::Read, loom::ImageUse::Sampled);
        pass.Record(RecordDelegate::Create<RecordScene, &RecordScene::Overpaint>(&scene));
    };

    const auto show = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Color, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
        pass.Uses(k_RecordScreen, loom::ResourceAccess::Write, loom::ImageUse::TransferDestination);
        pass.Record(RecordDelegate::Create<RecordScene, &RecordScene::Show>(&scene));
    };

    // the transfer pass is between two dispatches, so Loom must end its shared compute pass and begin another
    const auto passes = [&copyArguments, &paint, &overpaint, &show](loom::SequenceBuilder& sequence)
    {
        AddCull(sequence, k_CullFirst, k_FirstArguments);
        sequence.AddRecord(k_CopyArguments, k_EveryFrame, k_Graphics, copyArguments);
        AddCull(sequence, k_CullSecond, k_SecondArguments);
        sequence.AddRecord(k_Paint, k_EveryFrame, k_Graphics, paint);
        sequence.AddRecord(k_Overpaint, k_EveryFrame, k_Graphics, overpaint);
        sequence.AddRecord(k_Show, k_EveryFrame, k_Graphics, show);
    };

    graph.AddSequence(k_Passes, passes);
}

void AddCapture(loom::GraphBuilder& graph, TargetCapture& capture)
{
    const auto build = [&capture](loom::RecordBuilder& pass)
    {
        pass.Uses(capture.Target, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
        pass.Record(RecordDelegate::Create<TargetCapture, &TargetCapture::Record>(&capture));
    };

    graph.AddRecord(k_Capture, k_EveryFrame, k_Graphics, build);
}

void BuildMixedSizes(loom::GraphBuilder& graph)
{
    constexpr lodestone::TextureFormat k_Format = lodestone::TextureFormat::RGBA8Unorm;
    graph.Declare(ImageOfExtent(k_Color, k_Format, loom::ExtentSource::Fixed(64, 64, 1)));
    graph.Declare(ImageOfExtent(k_Small, k_Format, loom::ExtentSource::Fixed(32, 32, 1)));
    AddTwoTargets(graph);
}

void BuildUnknownSizes(loom::GraphBuilder& graph)
{
    const loom::ImageExpectation expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1);
    graph.Import(loom::ImportDeclaration{ .Key = k_Color, .Expectation = expectation });
    graph.Import(loom::ImportDeclaration{ .Key = k_Small, .Expectation = expectation });
    AddTwoTargets(graph);
}

void BuildPredicateUse(loom::GraphBuilder& graph)
{
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Predicate, .ByteSize = 4 });

    const auto build = [](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Predicate, loom::ResourceAccess::Read, loom::BufferUse::Predicate);
        pass.Record(RecordDelegate::Create<&RecordNothing>());
    };

    graph.AddRecord(k_Refused, k_EveryFrame, k_Graphics, build);
}

std::optional<std::array<int32_t, 4u>> ExpectedRecord(int32_t x, int32_t y, int32_t size) noexcept
{
    // half the render extent, which is half the image
    const bool painted = x < size / 4 && y < size / 4;
    return painted ? std::array<int32_t, 4u>{ 128, 255, 0, 255 } : std::array<int32_t, 4u>{ 0, 0, 0, 0 };
}

}

namespace
{

loom::ImageDeclaration ImageOfExtent(loom::ResourceKey<loom::Image> key, lodestone::TextureFormat format,
                                     const loom::ExtentSource& extent)
{
    return loom::ImageDeclaration
    {
        .Key = key,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Format = format,
        .Extent = extent,
        .Mips = loom::MipSource::One(),
        .Layers = loom::LayerSource::Fixed(1),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
}

loom::BufferDeclaration ArgumentBuffer(loom::ResourceKey<loom::Buffer> key, int32_t bytes)
{
    return loom::BufferDeclaration
    {
        .Key = key,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Size = loom::SizeSource::Bytes(bytes),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
}

void AddCull(loom::SequenceBuilder& sequence, loom::PassKey pass, loom::ResourceKey<loom::Buffer> arguments)
{
    const auto cull = [arguments](loom::DispatchBuilder& dispatch)
    {
        dispatch.Shader("LoomDraw", "CullCS");
        dispatch.Bind("DrawArguments", arguments, loom::AccessModifier::WriteOnly);
        dispatch.Bind("DrawCount", k_Count, loom::AccessModifier::WriteOnly);
        dispatch.DispatchThreads(1, 1, 1);
    };

    sequence.AddDispatch(pass, k_EveryFrame, k_Graphics, cull);
}

void AddTwoTargets(loom::GraphBuilder& graph)
{
    const auto build = [](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Color, loom::ResourceAccess::Write, loom::ImageUse::ColorTarget);
        pass.Uses(k_Small, loom::ResourceAccess::Write, loom::ImageUse::ColorTarget);
        pass.Record(RecordDelegate::Create<&RecordNothing>());
    };

    graph.AddRecord(k_Refused, k_EveryFrame, k_Graphics, build);
}

void RecordNothing([[maybe_unused]] loom::RecordContext& context)
{
}

wgpu::ShaderModule MakeModule(const wgpu::Device& device, std::string_view code)
{
    wgpu::ShaderSourceWGSL source{};
    source.code = code;
    wgpu::ShaderModuleDescriptor info{};
    info.nextInChain = &source;
    return device.CreateShaderModule(&info);
}

}
