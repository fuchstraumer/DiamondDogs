#include "TimerScene.hpp"
#include "Declarations.hpp"
#include "GpuTiming.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "RecordContext.hpp"
#include "ResourceContextWebGpu.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include <webgpu/webgpu_cpp.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <print>
#include <string>
#include <string_view>

namespace
{

using namespace loom_timer;
namespace host = webgpu_loom_draw_test_shaders;
using BurnParams = host::LoomTimer::BurnCS::Params<host::CookProfile::Wgsl>;
using BurnPixelParams = host::LoomTimer::BurnPS::Params<host::CookProfile::Wgsl>;
using RecordDelegate = Delegate<void(loom::RecordContext&)>;

constexpr loom::ResourceKey<loom::Buffer> k_Burned{ "LoomTimer.Burned" };
constexpr loom::ResourceKey<loom::Buffer> k_Copied{ "LoomTimer.Copied" };
constexpr loom::ResourceKey<loom::Image> k_Drawn{ "LoomTimer.Drawn" };
constexpr loom::SequenceKey k_Passes{ "LoomTimer.Passes" };
constexpr loom::PassKey k_Heavy{ "LoomTimer.Heavy" };
constexpr loom::PassKey k_Light{ "LoomTimer.Light" };
constexpr loom::PassKey k_Copy{ "LoomTimer.Copy" };
constexpr loom::PassKey k_Draw{ "LoomTimer.Draw" };
constexpr loom::PassKey k_Paint{ "LoomTimer.Paint" };

constexpr loom::RunPolicy k_EveryFrame = loom::RunPolicy::EveryFrame;
constexpr loom::QueueAffinity k_Graphics = loom::QueueAffinity::Graphics;

constexpr int32_t k_Threads = 1 << 20;
constexpr uint64_t k_BurnedBytes = uint64_t{ k_Threads } * 4u;
constexpr uint32_t k_HeavyIterations = 8000u;
constexpr uint32_t k_LightIterations = 1000u;
constexpr uint32_t k_PixelIterations = 250000u;
constexpr int32_t k_CopyCount = 400;

// Chrome rounds a timestamp to 65.536 us, so a heavy pass must take several times that
constexpr double k_HeavyNanoseconds = 400'000.0;
// the light dispatch: more than one step of the rounding, and far less than the heavy one before it
constexpr double k_LightNanoseconds = 70'000.0;
constexpr double k_LightShare = 0.4;
// a timestamp that nothing wrote is 0, so a time from it is years long
constexpr double k_MaxNanoseconds = 10.0e9;
// the least that the five passes take together
constexpr double k_FrameNanoseconds = 4.0 * k_HeavyNanoseconds + k_LightNanoseconds;

struct ExpectedPass
{
    loom::PassKey Pass;
    bool Heavy;
};

// in run order
constexpr std::array<ExpectedPass, 5u> k_Expected
{
    ExpectedPass{ k_Heavy, true },
    ExpectedPass{ k_Light, false },
    ExpectedPass{ k_Copy, true },
    ExpectedPass{ k_Draw, true },
    ExpectedPass{ k_Paint, true },
};

constexpr std::string_view k_PaintCode = R"(
@group(0) @binding(0) var drawn : texture_2d<f32>;

@vertex
fn PaintVS(@builtin(vertex_index) vertex : u32) -> @builtin(position) vec4f
{
    var corners = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(corners[vertex], 0.5, 1.0);
}

@fragment
fn PaintPS(@builtin(position) position : vec4f) -> @location(0) vec4f
{
    var value = u32(textureLoad(drawn, vec2u(position.xy), 0).r * 255.0) + u32(position.x) + u32(position.y) * 64u;

    for (var index = 0u; index < 250000u; index++)
    {
        value = value * 1664525u + 1013904223u;
        value ^= value >> 15u;
    }

    return vec4f(0.0, f32(value & 255u) / 255.0, 0.0, 1.0);
}
)";

loom::BufferDeclaration BurnedBuffer(loom::ResourceKey<loom::Buffer> key);
void AddBurn(loom::SequenceBuilder& sequence, loom::PassKey pass, uint32_t iterations);
std::string CheckFrameTime(const rhi::GpuTimingBlock& block);
std::string CheckPassTimes(const rhi::GpuTimingBlock& block);

}

namespace loom_timer
{

void TimerScene::Copy(loom::RecordContext& context)
{
    const wgpu::Buffer source = rhi::UnwrapWebGpuBuffer(context.BufferOf(k_Burned));
    const wgpu::Buffer destination = rhi::UnwrapWebGpuBuffer(context.BufferOf(k_Copied));

    for (int32_t copy = 0; copy < k_CopyCount; ++copy)
    {
        context.CommandEncoder().CopyBufferToBuffer(source, 0u, destination, 0u, k_BurnedBytes);
    }
}

void TimerScene::Paint(loom::RecordContext& context)
{
    wgpu::BindGroupEntry entry{};
    entry.binding = 0u;
    entry.textureView = rhi::UnwrapWebGpuTextureView(context.ImageOf(k_Drawn));
    wgpu::BindGroupDescriptor groupInfo{};
    groupInfo.layout = PaintPipeline.GetBindGroupLayout(0u);
    groupInfo.entryCount = 1u;
    groupInfo.entries = &entry;

    context.RenderPass().SetPipeline(PaintPipeline);
    context.RenderPass().SetBindGroup(0u, Device.CreateBindGroup(&groupInfo));
    context.RenderPass().Draw(3u, 1u, 0u, 0u);
}

void CreatePipeline(TimerScene& scene, const wgpu::Device& device)
{
    scene.Device = device;
    wgpu::ShaderSourceWGSL source{};
    source.code = k_PaintCode;
    wgpu::ShaderModuleDescriptor moduleInfo{};
    moduleInfo.nextInChain = &source;
    const wgpu::ShaderModule shaders = device.CreateShaderModule(&moduleInfo);

    wgpu::ColorTargetState color{};
    color.format = wgpu::TextureFormat::RGBA8Unorm;
    wgpu::FragmentState fragment{};
    fragment.module = shaders;
    fragment.entryPoint = "PaintPS";
    fragment.targetCount = 1u;
    fragment.targets = &color;

    wgpu::RenderPipelineDescriptor info{};
    info.vertex.module = shaders;
    info.vertex.entryPoint = "PaintVS";
    info.fragment = &fragment;
    scene.PaintPipeline = device.CreateRenderPipeline(&info);
}

void BuildTimerGraph(loom::GraphBuilder& graph, TimerScene& scene)
{
    graph.Import(k_TimerScreen);
    graph.Declare(BurnedBuffer(k_Burned));
    graph.Declare(BurnedBuffer(k_Copied));
    graph.Declare(loom::ImageDeclaration
    {
        .Key = k_Drawn,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Format = lodestone::TextureFormat::RGBA8Unorm,
        .Extent = loom::ExtentSource::OfTarget(k_TimerScreen, 1.0f),
        .Mips = loom::MipSource::One(),
        .Layers = loom::LayerSource::Fixed(1),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    });

    const auto copy = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Burned, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
        pass.Uses(k_Copied, loom::ResourceAccess::Write, loom::BufferUse::TransferDestination);
        pass.Record(RecordDelegate::Create<TimerScene, &TimerScene::Copy>(&scene));
    };

    const auto draw = [](loom::DrawBuilder& pass)
    {
        pass.Shaders("LoomTimer", "BurnVS", "BurnPS");
        pass.StaticParams(BurnPixelParams{ .iterations = k_PixelIterations });
        pass.Color(0, k_Drawn, loom::ColorLoad::DontCare(), loom::AttachmentStore::Store, loom::BlendMode::Opaque);
        pass.Draw(3, 1, 0, 0);
    };

    const auto paint = [&scene](loom::RecordBuilder& pass)
    {
        pass.Uses(k_Drawn, loom::ResourceAccess::Read, loom::ImageUse::Sampled);
        pass.Uses(k_TimerScreen, loom::ResourceAccess::Write, loom::ImageUse::ColorTarget);
        pass.Record(RecordDelegate::Create<TimerScene, &TimerScene::Paint>(&scene));
    };

    const auto passes = [&copy, &draw, &paint](loom::SequenceBuilder& sequence)
    {
        AddBurn(sequence, k_Heavy, k_HeavyIterations);
        AddBurn(sequence, k_Light, k_LightIterations);
        sequence.AddRecord(k_Copy, k_EveryFrame, k_Graphics, copy);
        sequence.AddDraw(k_Draw, k_EveryFrame, k_Graphics, draw);
        sequence.AddRecord(k_Paint, k_EveryFrame, k_Graphics, paint);
    };

    graph.AddSequence(k_Passes, passes);
}

std::string CheckTimings(const rhi::GpuTimingBlock& block, const wgpu::Device& device)
{
    wgpu::AdapterInfo info{};

    if (device.GetAdapterInfo(&info) != wgpu::Status::Success)
    {
        return "the device has no adapter info";
    }

    return std::string_view{ info.vendor } == "img-tec" ? CheckFrameTime(block) : CheckPassTimes(block);
}

}

namespace
{

loom::BufferDeclaration BurnedBuffer(loom::ResourceKey<loom::Buffer> key)
{
    return loom::BufferDeclaration
    {
        .Key = key,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_BurnedBytes)),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
}

void AddBurn(loom::SequenceBuilder& sequence, loom::PassKey pass, uint32_t iterations)
{
    const auto burn = [iterations](loom::DispatchBuilder& dispatch)
    {
        dispatch.Shader("LoomTimer", "BurnCS");
        dispatch.StaticParams(BurnParams{ .iterations = iterations });
        dispatch.Bind("Burned", k_Burned, loom::AccessModifier::WriteOnly);
        dispatch.DispatchThreads(k_Threads, 1, 1);
    };

    sequence.AddDispatch(pass, k_EveryFrame, k_Graphics, burn);
}

std::string CheckFrameTime(const rhi::GpuTimingBlock& block)
{
    std::println("Timer of the whole frame: {:.0f} us", block.TopLevelNanoseconds * 1.0e-3);

    if (!block.Timings.empty() || block.DroppedScopes != 0u)
    {
        return std::format("{} passes have times and {} were dropped, on a GPU that times whole frames", block.Timings.size(), block.DroppedScopes);
    }

    const bool isPlausible = block.TopLevelNanoseconds >= k_FrameNanoseconds && block.TopLevelNanoseconds <= k_MaxNanoseconds;
    return isPlausible ? std::string{} : std::format("the frame took {:.0f} ns, which is too little or too much", block.TopLevelNanoseconds);
}

std::string CheckPassTimes(const rhi::GpuTimingBlock& block)
{
    if (block.Timings.size() != k_Expected.size() || block.DroppedScopes != 0u)
    {
        return std::format("{} passes have times and {} were dropped", block.Timings.size(), block.DroppedScopes);
    }

    const double heavyNanoseconds = block.Timings.front().Nanoseconds;
    double total = 0.0;

    for (size_t index = 0u; index < k_Expected.size(); ++index)
    {
        const rhi::GpuTiming& timing = block.Timings[index];
        const ExpectedPass& expected = k_Expected[index];
        std::println("Timer {}: {:.0f} us", expected.Pass.Name, timing.Nanoseconds * 1.0e-3);
        total += timing.Nanoseconds;

        if (timing.Hash != rhi::HashGpuTimerName(expected.Pass.Name) || timing.Depth != 0u)
        {
            return std::format("time {} is not of {}", index, expected.Pass.Name);
        }

        const double least = expected.Heavy ? k_HeavyNanoseconds : k_LightNanoseconds;

        if (timing.Nanoseconds < least || timing.Nanoseconds > k_MaxNanoseconds)
        {
            return std::format("{} took {:.0f} ns, which is too little or too much", expected.Pass.Name, timing.Nanoseconds);
        }

        if (!expected.Heavy && timing.Nanoseconds > heavyNanoseconds * k_LightShare)
        {
            return std::format("{} took {:.0f} ns, too close to the heavy dispatch", expected.Pass.Name, timing.Nanoseconds);
        }
    }

    return std::abs(total - block.TopLevelNanoseconds) < 1.0 ? std::string{} : "the total is not the sum of the passes";
}

}
