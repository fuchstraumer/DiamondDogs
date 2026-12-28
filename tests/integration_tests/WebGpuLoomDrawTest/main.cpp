#include "BootResult.hpp"
#include "CanvasFrameTarget.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "CountScene.hpp"
#include "Declarations.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GpuTiming.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomDrawPasses.hpp"
#include "LoomDrawPixels.hpp"
#include "LoomGraph.hpp"
#include "LoomImportPasses.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "RecordScene.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextWebGpu.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiContextWebGpu.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "TargetExtents.hpp"
#include "TimerScene.hpp"
#include "WebGpuDeviceStage.hpp"

#include <emscripten/emscripten.h>
#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// LoomDrawTest on WebGPU, in a browser, against the same CPU model:
//  - Offscreen: LoomDrawPasses' graph into an image, on the depth path that the device has: CountPath with
//    DrawIndirectCount (only an experimental Chrome has it), else SinglePath. Then the Light pass is off, and the target holds its Clear fallback.
//  - Overlay: two indexed draws with params, the second one blended and beside an OfTarget depth image. Realize refuses
//    a frame target beside such an image with a settle time, because WebGPU wants one size for every attachment of a pass.
//  - Record: RecordScene's passes, with targets and with copies only, into the offscreen image at half render scale.
//    Realize refuses a Record pass with targets of two sizes, and one that reads a predicate.
//  - Count: CountScene's two DrawIndirectCount passes, or Realize's refusal on a device without DrawIndirectCount.
//  - Import: LoomImportPasses' graph into an imported image of unknown extent, and then into a larger one.
//  - Timers: TimerScene's passes with PassTimestamps::On, each time on its own pass, or one for the frame on
//    PowerVR. Every other scene has them Off.
//  - Canvas: the first graph, always on SinglePath, into the page's canvas, read back through a 2D canvas, so the check sees what the browser
//    shows, and through a Record pass that copies the canvas's own texture. The canvas shrinks and grows: each time the
//    images follow only after the settle time.
// The device's uncaptured-error callback prints every WebGPU error, so a clean console is part of a pass.
namespace
{

namespace host = webgpu_loom_draw_test_shaders;
using OverlayParams = host::LoomOverlay::OverlayPS::Params<host::CookProfile::Wgsl>;
using namespace loom_draw;

constexpr int32_t k_Size = 64;
constexpr loom::Extent2D k_ScreenExtent{ .Width = k_Size, .Height = k_Size };
constexpr int32_t k_LitTicks = 4;
constexpr int32_t k_FallbackTicks = 2;
constexpr int32_t k_TimedFrames = 6;
// a phone takes 0.4 s for a timed frame, and Tick does not wait: without a limit, minutes of work pile up on its GPU
constexpr int32_t k_MaxTimedFramesInFlight = 2;
constexpr int32_t k_MaxTimerTicks = 600;
constexpr int32_t k_MaxWaitTicks = 6000;
constexpr double k_DeltaSeconds = 1.0 / 60.0;
constexpr double k_CanvasSettleSeconds = 0.1;
// the settle time is six Ticks
constexpr int32_t k_MaxSettleTicks = 12;
constexpr int32_t k_SmallCssSize = 48;
constexpr int32_t k_LargeCssSize = 96;

constexpr loom::FrameTargetKey k_OverlayTarget{ "LoomOverlay.Target" };
constexpr loom::ResourceKey<loom::Image> k_OverlayDepth{ "LoomOverlay.Depth" };
constexpr loom::ResourceKey<loom::Buffer> k_OverlayIndices{ "LoomOverlay.Indices" };
constexpr loom::SequenceKey k_OverlayPasses{ "LoomOverlay.Passes" };
constexpr loom::PassKey k_OverlayBase{ "LoomOverlay.Base" };
constexpr loom::PassKey k_Overlay{ "LoomOverlay.Overlay" };

enum class TestPhase : uint8_t
{
    Invalid = 0,
    Booting = 1,
    StartOffscreen = 2,
    TickLit = 3,
    MapLit = 4,
    TickFallback = 5,
    MapFallback = 6,
    StartOverlay = 7,
    TickOverlay = 8,
    MapOverlay = 9,
    StartRecord = 10,
    TickRecord = 11,
    MapRecord = 12,
    StartCount = 13,
    TickCount = 14,
    MapCount = 15,
    StartImport = 16,
    SupplyImport = 17,
    TickImport = 18,
    MapImport = 19,
    StartTimers = 20,
    TickTimers = 21,
    StartCanvas = 22,
    TickCanvas = 23,
    MapCanvas = 24,
    CanvasShrunk = 25,
    CanvasSettles = 26,
    CanvasGrown = 27,
    Finished = 28,
};

struct ReadbackSlot
{
    wgpu::Buffer Buffer;
    bool Done{ false };
    bool Failed{ false };
};

struct AppState
{
    TestPhase Phase{ TestPhase::Booting };
    bootstrap::WebGpuDeviceStage DeviceStage;
    rhi::WebGpuRhiContextView View{};
    std::unique_ptr<ResourceContext> Resources;
    std::optional<rhi::ShaderBundle> Bundle;
    std::unique_ptr<loom::CollectingSink> Sink;
    // the graph uses its target until it is destroyed, so the targets come first
    std::unique_ptr<loom::OffscreenFrameTarget> Offscreen;
    std::unique_ptr<loom::CanvasFrameTarget> Canvas;
    // the graph's Record passes call into these
    loom_record::RecordScene Record;
    loom_timer::TimerScene Timer;
    loom_record::TargetCapture Capture{ .Target = k_Screen };
    std::unique_ptr<loom::Graph> Graph;
    GraphicsResource Screen;
    ReadbackSlot Readback{};
    size_t ImportIndex{ 0u };       // into loom_import::k_Extents
    uint64_t TimedSubmission{ 0u };     // the newest frame whose times were checked
    int32_t TimedFrames{ 0 };
    // the work-done callbacks have a share
    std::shared_ptr<int32_t> TimedFramesInFlight{ std::make_shared<int32_t>(0) };
    int32_t SubmittedTicks{ 0 };
    int32_t WaitTicks{ 0 };
};

void BuildOverlayGraph(loom::GraphBuilder& graph);
void PrintDiagnostics(const loom::CollectingSink& sink);
// Compiles and realizes. `error` gets Realize's refusal, or Invalid.
[[nodiscard]] std::unique_ptr<loom::Graph> MakeGraph(AppState& state, loom::GraphBuilder& builder,
                                                     const loom::FrameTargetBinding& binding, double settle_seconds,
                                                     std::span<const loom::ForcedPath> forced,
                                                     loom::PassTimestamps timestamps, loom::RealizeError& error);
// Starts the lit graph. False when the graph did not take `path`: `forced`, or the device's own choice.
[[nodiscard]] bool StartScene(AppState& state, loom::FrameTarget& target, double settle_seconds,
                              std::span<const loom::ForcedPath> forced, loom::PathKey path);
[[nodiscard]] bool HasDrawIndirectCount(const AppState& state);
[[nodiscard]] bool CreateScreen(AppState& state);
void DropGraph(AppState& state);
void FinishTest(AppState& state, bool passed, std::string_view summary);
// One Tick. True when it was submitted. It ends the test on a failure or a timeout.
[[nodiscard]] bool TickOnce(AppState& state, double delta_seconds);
// Copies out an rgba8 image whose rows are a multiple of 256 bytes, as WebGPU wants
void StartReadback(AppState& state, const GraphicsResource& image, loom::Extent2D extent);
[[nodiscard]] wgpu::Buffer CreateStaging(const AppState& state, uint64_t bytes);
// Maps state.Readback.Buffer, after the submit that fills it
void MapReadback(AppState& state);
// True when the pixels are here; it ends the test on a failure
[[nodiscard]] bool ReadbackIsMapped(AppState& state);
[[nodiscard]] std::vector<std::byte> TakePixels(AppState& state);
[[nodiscard]] std::optional<std::array<int32_t, 4u>> ExpectedOverlay(int32_t x, int32_t y, int32_t size) noexcept;
// True when Realize refuses the graph that `build` makes with `expected`
[[nodiscard]] bool RealizeRefuses(AppState& state, void (*build)(loom::GraphBuilder&), loom::RealizeError expected);
void SetCanvasCssSize(int32_t size);
// The captured canvas as tightly packed RGBA rows
[[nodiscard]] std::vector<std::byte> UnpackCapture(std::span<const std::byte> bytes, int32_t size, uint32_t row_bytes,
                                                   lodestone::TextureFormat format);
// What the canvas shows, through a 2D canvas. Call it in the task that ticked: the browser takes the texture after it.
[[nodiscard]] std::vector<std::byte> ReadCanvas(int32_t size);
// Compares the canvas with the lit frame at the target's extent; it ends the test on a failure
[[nodiscard]] bool CheckCanvas(AppState& state, std::string_view name);
[[nodiscard]] loom::TargetExtents ScreenExtents(const AppState& state);
void StepBooting(AppState& state);
void StepStartOffscreen(AppState& state);
void StepTickLit(AppState& state);
void StepMapLit(AppState& state);
void StepTickFallback(AppState& state);
void StepMapFallback(AppState& state);
void StepStartOverlay(AppState& state);
void StepTickOverlay(AppState& state);
void StepMapOverlay(AppState& state);
void StepStartRecord(AppState& state);
void StepTickRecord(AppState& state);
void StepMapRecord(AppState& state);
void StepStartCount(AppState& state);
void StepTickCount(AppState& state);
void StepMapCount(AppState& state);
void StepStartImport(AppState& state);
void StepSupplyImport(AppState& state);
void StepTickImport(AppState& state);
void StepMapImport(AppState& state);
void StepStartTimers(AppState& state);
void StepTickTimers(AppState& state);
void StepStartCanvas(AppState& state);
void StepTickCanvas(AppState& state);
void StepMapCanvas(AppState& state);
void StepCanvasShrunk(AppState& state);
void StepCanvasSettles(AppState& state);
void StepCanvasGrown(AppState& state);
void MainLoopTick(void* user_data);

}

int main()
{
    EM_ASM(
        window['__ddTestDone'] = false;
        window['__ddTestPassed'] = false;
        window['__ddTestSummary'] = "";
    );

    AppState state{};
    bootstrap::DeviceConfig deviceConfig{};
    deviceConfig.Validation = rhi::ValidationLayers::BaseOnly;
    deviceConfig.ApplicationName = "WebGpuLoomDrawTest";

    bootstrap::WebGpuSurfaceConfig surfaceConfig{};
    surfaceConfig.Width = static_cast<uint32_t>(k_Size);
    surfaceConfig.Height = static_cast<uint32_t>(k_Size);

    bootstrap::DeviceRequirements requirements{};
    requirements.NeutralCapabilities.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount,
                                                                      bootstrap::NeedLevel::Wanted));
    requirements.DeviceFeatures.push_back(bootstrap::Need
    {
        .Name = "timestamp-query",
        .Kind = bootstrap::NeedKind::DeviceFeature,
        .Level = bootstrap::NeedLevel::Wanted,
    });

    state.DeviceStage.Start(requirements, deviceConfig, surfaceConfig);
    emscripten_set_main_loop_arg(&MainLoopTick, &state, 0, 1);
    return 0;
}

namespace
{

void BuildOverlayGraph(loom::GraphBuilder& graph)
{
    graph.Import(k_OverlayTarget);
    graph.Declare(loom::ImageDeclaration
    {
        .Key = k_OverlayDepth,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Format = lodestone::TextureFormat::Depth32Float,
        .Extent = loom::ExtentSource::OfTarget(k_OverlayTarget, 1.0f),
        .Mips = loom::MipSource::One(),
        .Layers = loom::LayerSource::Fixed(1),
        .Cpu = loom::CpuAccess::None,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    });
    graph.Declare(loom::BufferDeclaration
    {
        .Key = k_OverlayIndices,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Size = loom::SizeSource::Bytes(12),
        .Cpu = loom::CpuAccess::Upload,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    });

    const auto quad = [](loom::DrawBuilder& pass, const OverlayParams& params)
    {
        pass.Shaders("LoomOverlay", "OverlayVS", "OverlayPS");
        pass.StaticParams(params);
        pass.IndexBuffer(k_OverlayIndices, loom::IndexType::UInt16);
        pass.DrawIndexed(6, 1, 0, 1, 0);
    };

    const auto base = [&quad](loom::DrawBuilder& pass)
    {
        quad(pass, OverlayParams{ .color = { 0.0f, 1.0f, 0.0f, 1.0f } });
        pass.Color(0, k_OverlayTarget, loom::ColorLoad::Clear(0.0f, 0.0f, 1.0f, 1.0f), loom::AttachmentStore::Store,
                   loom::BlendMode::Opaque);
    };

    const auto overlay = [&quad](loom::DrawBuilder& pass)
    {
        quad(pass, OverlayParams{ .color = { 1.0f, 0.0f, 0.0f, 0.5f } });
        pass.Color(0, k_OverlayTarget, loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::AlphaBlend);
        pass.Depth(k_OverlayDepth, loom::DepthLoad::Clear(1.0f), loom::AttachmentStore::DontCare, loom::CompareOp::Less,
                   loom::DepthWrite::Enabled);
    };

    const auto passes = [&base, &overlay](loom::SequenceBuilder& sequence)
    {
        sequence.AddDraw(k_OverlayBase, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, base);
        sequence.AddDraw(k_Overlay, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, overlay);
    };

    graph.AddSequence(k_OverlayPasses, passes);
}

void PrintDiagnostics(const loom::CollectingSink& sink)
{
    for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
    {
        // a text value is the backend's own words, for example the browser's message in LM705
        const bool hasText = diagnostic.Actual.Kind == loom::DiagnosticValueKind::Text;

        std::println(stderr,
                     "{} {}: {} (pass '{}', resource '{}'){}{}",
                     loom::ToString(diagnostic.Code),
                     loom::ToString(diagnostic.Severity),
                     loom::SummaryOf(diagnostic.Code),
                     diagnostic.Pass.Name,
                     diagnostic.Resource.Name,
                     hasText ? ": " : "",
                     hasText ? diagnostic.Actual.Text : std::string_view{});
    }
}

std::unique_ptr<loom::Graph> MakeGraph(AppState& state, loom::GraphBuilder& builder, const loom::FrameTargetBinding& binding,
                                       double settle_seconds, std::span<const loom::ForcedPath> forced,
                                       loom::PassTimestamps timestamps, loom::RealizeError& error)
{
    const rhi::RhiContext& context = state.DeviceStage.Context();
    const bootstrap::DeviceFilter filter = state.DeviceStage.Filter();
    state.Sink = std::make_unique<loom::CollectingSink>();
    error = loom::RealizeError::Invalid;

    const loom::CompileInputs compileInputs
    {
        .Bundle = *state.Bundle,
        .Supports = filter.Supports,
        .SupportsUser = filter.User,
        .ShaderLimits = loom::ShaderLimitsOf(context),
        .Limits = loom::LayoutLimitsOf(context),
        .Capabilities = filter.Capabilities,
        .ForcedPaths = forced,
    };

    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, compileInputs, *state.Sink);

    if (!compiled.has_value())
    {
        std::println(stderr, "Compile failed");
        PrintDiagnostics(*state.Sink);
        return nullptr;
    }

    const loom::RealizeInputs realizeInputs
    {
        .Resources = *state.Resources,
        .Context = context,
        .FrameSlots = 2,
        .Timestamps = timestamps,
        .Sink = *state.Sink,
        .FrameTargets = std::span{ &binding, 1u },
        .TargetSettleSeconds = settle_seconds,
    };

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

    if (!realized.has_value())
    {
        error = realized.error();
        std::println("Realize refused the graph: {}", loom::ToString(error));
        return nullptr;
    }

    return std::move(*realized);
}

bool StartScene(AppState& state, loom::FrameTarget& target, double settle_seconds, std::span<const loom::ForcedPath> forced,
                loom::PathKey path)
{
    loom::GraphBuilder builder{ "LoomDraw.Graph", "LoomDraw.Shaders" };
    BuildDrawGraph(builder);

    if (&target == state.Canvas.get())
    {
        loom_record::AddCapture(builder, state.Capture);
    }

    const loom::FrameTargetBinding binding{ .Key = k_Screen, .Target = target };
    loom::RealizeError error = loom::RealizeError::Invalid;
    state.Graph = MakeGraph(state, builder, binding, settle_seconds, forced, loom::PassTimestamps::Off, error);

    if (!state.Graph)
    {
        return false;
    }

    const loom::KeyRef chosen = state.Graph->Compiled().ChosenPath(k_DepthList);
    std::println("The depth list takes {}", chosen.Name);

    if (chosen.Hash != path.Hash)
    {
        return false;
    }

    state.Graph->Supply(k_Positions, CreatePositions(*state.Resources));
    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    return true;
}

bool HasDrawIndirectCount(const AppState& state)
{
    return bootstrap::HasCapability(state.DeviceStage.Filter(), bootstrap::DeviceCapability::DrawIndirectCount);
}

bool CreateScreen(AppState& state)
{
    ImageCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = ImageUsageBits::RenderTargetWrite | ImageUsageBits::TransferSource | ImageUsageBits::TransferDestination;
    info.Type = ImageType::Type2D;
    info.Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
    info.Width = static_cast<uint32_t>(k_Size);
    info.Height = static_cast<uint32_t>(k_Size);
    info.Depth = 1u;
    info.Name = "LoomDraw.Screen";

    ImageViewCreateInfo view{};
    view.ViewType = ImageViewType::Type2D;
    view.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
    info.ViewInfo = view;

    const rhi::ResourceFuture<GraphicsResource> reply = state.Resources->CreateImage(info);

    if (reply.State() != rhi::FutureState::Complete)
    {
        return false;
    }

    state.Screen = reply.Get();
    state.Offscreen = std::make_unique<loom::OffscreenFrameTarget>(state.Screen, lodestone::TextureFormat::RGBA8Unorm,
                                                                   loom::Extent2D{ k_Size, k_Size },
                                                                   rhi::ImageLayout::TransferSource);
    return true;
}

void DropGraph(AppState& state)
{
    state.Readback = ReadbackSlot{};

    if (!state.Graph)
    {
        return;
    }

    const GraphicsResource positions = state.Graph->BufferOf(k_Positions);
    state.Graph.reset();

    if (positions)
    {
        [[maybe_unused]] const rhi::OperationFuture destroyed = state.Resources->DestroyResource(positions);
    }
}

void FinishTest(AppState& state, bool passed, std::string_view summary)
{
    DropGraph(state);
    state.Phase = TestPhase::Finished;
    const std::string text = std::format("WebGpuLoomDrawTest: {}", summary);

    if (passed)
    {
        std::println("{}", text);
    }
    else
    {
        std::println(stderr, "{}", text);
    }

    EM_ASM(
        {
            var summaryText = UTF8ToString($1);
            document['getElementById']('status')['textContent'] = summaryText;
            window['__ddTestDone'] = true;
            window['__ddTestPassed'] = Boolean($0);
            window['__ddTestSummary'] = summaryText;
        },
        passed ? 1 : 0,
        text.c_str());

    emscripten_cancel_main_loop();
}

bool TickOnce(AppState& state, double delta_seconds)
{
    state.Resources->Tick({});
    ++state.WaitTicks;

    if (state.WaitTicks > k_MaxWaitTicks || state.Sink->ErrorCount() != 0)
    {
        PrintDiagnostics(*state.Sink);
        FinishTest(state, false, "the graph did not run");
        return false;
    }

    // whole frames only: no Tick until every pipeline exists
    if (state.SubmittedTicks == 0 && !state.Graph->Ready())
    {
        return false;
    }

    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ delta_seconds });

    if (result.Status == loom::TickStatus::Failed)
    {
        std::println(stderr, "{}", state.Graph->ExplainLastTick());
        FinishTest(state, false, "Tick failed");
        return false;
    }

    if (result.Status != loom::TickStatus::Submitted)
    {
        return false;
    }

    ++state.SubmittedTicks;
    state.WaitTicks = 0;
    return true;
}

void StartReadback(AppState& state, const GraphicsResource& image, loom::Extent2D extent)
{
    const uint32_t width = static_cast<uint32_t>(extent.Width);
    const uint32_t height = static_cast<uint32_t>(extent.Height);
    const uint32_t rowBytes = width * 4u;

    state.Readback = ReadbackSlot{ .Buffer = CreateStaging(state, uint64_t{ rowBytes } * height) };

    wgpu::TexelCopyTextureInfo source{};
    source.texture = rhi::UnwrapWebGpuTexture(image);
    wgpu::TexelCopyBufferInfo destination{};
    destination.buffer = state.Readback.Buffer;
    destination.layout.bytesPerRow = rowBytes;
    destination.layout.rowsPerImage = height;
    const wgpu::Extent3D copyExtent{ width, height, 1u };

    const wgpu::CommandEncoder encoder = state.View.Device.CreateCommandEncoder();
    encoder.CopyTextureToBuffer(&source, &destination, &copyExtent);
    const wgpu::CommandBuffer commands = encoder.Finish();
    state.View.Queue.Submit(1u, &commands);
    MapReadback(state);
}

wgpu::Buffer CreateStaging(const AppState& state, uint64_t bytes)
{
    wgpu::BufferDescriptor info{};
    info.size = bytes;
    info.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    info.label = "LoomDraw.Staging";
    return state.View.Device.CreateBuffer(&info);
}

void MapReadback(AppState& state)
{
    state.WaitTicks = 0;
    ReadbackSlot* const slot = &state.Readback;
    const auto onMapped = [slot](wgpu::MapAsyncStatus status, wgpu::StringView)
    {
        slot->Failed = status != wgpu::MapAsyncStatus::Success;
        slot->Done = true;
    };

    slot->Buffer.MapAsync(wgpu::MapMode::Read, 0u, slot->Buffer.GetSize(), wgpu::CallbackMode::AllowSpontaneous, onMapped);
}

bool ReadbackIsMapped(AppState& state)
{
    state.View.Instance.ProcessEvents();
    ++state.WaitTicks;

    if (state.Readback.Failed || state.WaitTicks > k_MaxWaitTicks)
    {
        FinishTest(state, false, "the read-back failed");
        return false;
    }

    return state.Readback.Done;
}

std::vector<std::byte> TakePixels(AppState& state)
{
    const size_t byteCount = static_cast<size_t>(state.Readback.Buffer.GetSize());
    const void* const mapped = state.Readback.Buffer.GetConstMappedRange(0u, byteCount);
    std::vector<std::byte> pixels;

    if (mapped != nullptr)
    {
        const std::byte* const first = static_cast<const std::byte*>(mapped);
        pixels.assign(first, first + byteCount);
    }

    state.Readback.Buffer.Unmap();
    state.Readback = ReadbackSlot{};
    return pixels;
}

std::optional<std::array<int32_t, 4u>> ExpectedOverlay(int32_t x, [[maybe_unused]] int32_t y, int32_t size) noexcept
{
    // half red over green on the left, and the clear color on the right
    return x < size / 2 ? std::array<int32_t, 4u>{ 128, 128, 0, 255 } : std::array<int32_t, 4u>{ 0, 0, 255, 255 };
}

bool RealizeRefuses(AppState& state, void (*build)(loom::GraphBuilder&), loom::RealizeError expected)
{
    loom::GraphBuilder builder{ "LoomRecord.Refused", "LoomDraw.Shaders" };
    build(builder);
    const loom::FrameTargetBinding binding{ .Key = k_Screen, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    const std::unique_ptr<loom::Graph> graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::Off, error);
    return graph == nullptr && error == expected;
}

std::vector<std::byte> UnpackCapture(std::span<const std::byte> bytes, int32_t size, uint32_t row_bytes,
                                     lodestone::TextureFormat format)
{
    const size_t texelsPerRow = static_cast<size_t>(size);
    const bool blueFirst = format == lodestone::TextureFormat::BGRA8Unorm;
    std::vector<std::byte> pixels(texelsPerRow * texelsPerRow * 4u);

    // a failed map gives no bytes, and black pixels then fail the compare
    if (bytes.size() < static_cast<size_t>(row_bytes) * texelsPerRow)
    {
        return pixels;
    }

    for (size_t row = 0u; row < texelsPerRow; ++row)
    {
        const std::span<const std::byte> source = bytes.subspan(row * row_bytes, texelsPerRow * 4u);
        const std::span<std::byte> destination = std::span{ pixels }.subspan(row * texelsPerRow * 4u, texelsPerRow * 4u);
        std::ranges::copy(source, destination.begin());

        for (size_t texel = 0u; blueFirst && texel < texelsPerRow; ++texel)
        {
            std::swap(destination[texel * 4u], destination[texel * 4u + 2u]);
        }
    }

    return pixels;
}

void SetCanvasCssSize(int32_t size)
{
    EM_ASM(
        {
            var style = document['getElementById']('canvas')['style'];
            style['width'] = $0 + 'px';
            style['height'] = $0 + 'px';
        },
        size);
}

std::vector<std::byte> ReadCanvas(int32_t size)
{
    std::vector<std::byte> pixels(static_cast<size_t>(size) * static_cast<size_t>(size) * 4u);

    EM_ASM(
        {
            var copy = document['createElement']('canvas');
            copy['width'] = $1;
            copy['height'] = $1;
            var context = copy['getContext']('2d');
            context['drawImage'](document['getElementById']('canvas'), 0, 0);
            HEAPU8['set'](context['getImageData'](0, 0, $1, $1)['data'], $0);
        },
        pixels.data(),
        size);

    return pixels;
}

bool CheckCanvas(AppState& state, std::string_view name)
{
    const loom::Extent2D extent = ScreenExtents(state).Target;

    if (CheckPixels(ReadCanvas(extent.Width), extent.Width, name, &ExpectedLit) == 0)
    {
        return true;
    }

    FinishTest(state, false, std::format("{} differs from the CPU", name));
    return false;
}

loom::TargetExtents ScreenExtents(const AppState& state)
{
    return state.Graph->ExtentsOf(k_Screen).value_or(loom::TargetExtents{});
}

void StepBooting(AppState& state)
{
    state.DeviceStage.Step();

    if (state.DeviceStage.HasFailed())
    {
        FinishTest(state, false, bootstrap::FormatFailure(state.DeviceStage.Failure()));
        return;
    }

    if (!state.DeviceStage.IsReady())
    {
        return;
    }

    state.View = rhi::UnwrapWebGpuRhiContext(state.DeviceStage.Context());
    state.Resources = std::make_unique<ResourceContext>();
    const ResourceContextCreateInfo resourceInfo{ .Context = &state.DeviceStage.Context() };

    if (state.Resources->Initialize(resourceInfo) != ResourceContextError::Success)
    {
        FinishTest(state, false, "ResourceContext::Initialize failed");
        return;
    }

    rhi::ShaderBundleResult<rhi::ShaderBundle> bundle = rhi::ShaderBundle::Open("/ShaderLibrary.ldmanifest", "wgsl");

    if (!bundle.has_value())
    {
        FinishTest(state, false, rhi::ToString(bundle.error()));
        return;
    }

    state.Bundle = std::move(*bundle);
    state.Phase = TestPhase::StartOffscreen;
}

void StepStartOffscreen(AppState& state)
{
    const loom::PathKey path = HasDrawIndirectCount(state) ? k_CountPath : k_SinglePath;

    if (!CreateScreen(state) || !StartScene(state, *state.Offscreen, 0.0, {}, path))
    {
        FinishTest(state, false, "the offscreen graph was refused");
        return;
    }

    state.Phase = TestPhase::TickLit;
}

void StepTickLit(AppState& state)
{
    if (TickOnce(state, k_DeltaSeconds) && state.SubmittedTicks == k_LitTicks)
    {
        StartReadback(state, state.Screen, k_ScreenExtent);
        state.Phase = TestPhase::MapLit;
    }
}

void StepMapLit(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    if (CheckPixels(TakePixels(state), k_Size, "Lit frame", &ExpectedLit) != 0)
    {
        FinishTest(state, false, "the lit frame differs from the CPU");
        return;
    }

    state.Graph->Enable(k_Light, false);
    state.Phase = TestPhase::TickFallback;
}

void StepTickFallback(AppState& state)
{
    if (TickOnce(state, k_DeltaSeconds) && state.SubmittedTicks == k_LitTicks + k_FallbackTicks)
    {
        StartReadback(state, state.Screen, k_ScreenExtent);
        state.Phase = TestPhase::MapFallback;
    }
}

void StepMapFallback(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    if (CheckPixels(TakePixels(state), k_Size, "Clear fallback", &ExpectedFallback) != 0)
    {
        FinishTest(state, false, "the Clear fallback differs from the CPU");
        return;
    }

    if (state.Graph->LatestTimings().has_value())
    {
        FinishTest(state, false, "a graph with PassTimestamps::Off has times");
        return;
    }

    if (state.Offscreen->PresentCount() != static_cast<uint32_t>(k_LitTicks + k_FallbackTicks))
    {
        FinishTest(state, false, std::format("the target was handed back {} times", state.Offscreen->PresentCount()));
        return;
    }

    DropGraph(state);
    state.Phase = TestPhase::StartOverlay;
}

void StepStartOverlay(AppState& state)
{
    const loom::FrameTargetBinding binding{ .Key = k_OverlayTarget, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    loom::GraphBuilder settles{ "LoomOverlay.Settles", "LoomDraw.Shaders" };
    BuildOverlayGraph(settles);
    state.Graph = MakeGraph(state, settles, binding, k_CanvasSettleSeconds, {}, loom::PassTimestamps::Off, error);

    if (state.Graph || error != loom::RealizeError::AttachmentSizesDiffer)
    {
        FinishTest(state, false, "Realize did not refuse attachments that can differ in size");
        return;
    }

    loom::GraphBuilder builder{ "LoomOverlay.Graph", "LoomDraw.Shaders" };
    BuildOverlayGraph(builder);
    state.Graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::Off, error);

    if (!state.Graph)
    {
        FinishTest(state, false, "the overlay graph was refused");
        return;
    }

    constexpr std::array<uint16_t, 6u> k_Indices{ 0u, 1u, 2u, 2u, 1u, 3u };
    state.Graph->Write(k_OverlayIndices, std::as_bytes(std::span{ k_Indices }));
    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickOverlay;
}

void StepTickOverlay(AppState& state)
{
    if (TickOnce(state, k_DeltaSeconds))
    {
        StartReadback(state, state.Screen, k_ScreenExtent);
        state.Phase = TestPhase::MapOverlay;
    }
}

void StepMapOverlay(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    if (CheckPixels(TakePixels(state), k_Size, "Overlay", &ExpectedOverlay) != 0)
    {
        FinishTest(state, false, "the overlay differs from the CPU");
        return;
    }

    DropGraph(state);
    state.Phase = TestPhase::StartRecord;
}

void StepStartRecord(AppState& state)
{
    if (!RealizeRefuses(state, &loom_record::BuildMixedSizes, loom::RealizeError::AttachmentSizesDiffer) ||
        !RealizeRefuses(state, &loom_record::BuildUnknownSizes, loom::RealizeError::AttachmentSizesDiffer) ||
        !RealizeRefuses(state, &loom_record::BuildPredicateUse, loom::RealizeError::ConditionalRenderingUnavailable))
    {
        FinishTest(state, false, "Realize did not refuse a Record pass that WebGPU cannot run");
        return;
    }

    loom_record::CreatePipelines(state.Record, state.View.Device);
    loom::GraphBuilder builder{ "LoomRecord.Graph", "LoomDraw.Shaders" };
    loom_record::BuildRecordGraph(builder, state.Record);
    const loom::FrameTargetBinding binding{ .Key = loom_record::k_RecordScreen, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    state.Graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::Off, error);

    if (!state.Graph || !state.Graph->SetRenderScale(loom_record::k_RecordScreen, 0.5f))
    {
        FinishTest(state, false, "the record graph was refused");
        return;
    }

    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickRecord;
}

void StepTickRecord(AppState& state)
{
    // two frames, so the second one shows that the first left nothing behind
    if (TickOnce(state, k_DeltaSeconds) && state.SubmittedTicks == 2)
    {
        StartReadback(state, state.Screen, k_ScreenExtent);
        state.Phase = TestPhase::MapRecord;
    }
}

void StepMapRecord(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    const int32_t failures = CheckPixels(TakePixels(state), k_Size, "Record", &loom_record::ExpectedRecord);

    if (!state.Record.Failure.empty() || failures != 0)
    {
        const std::string_view reason = state.Record.Failure.empty() ? "the record frame differs from the CPU" :
                                                                       std::string_view{ state.Record.Failure };
        FinishTest(state, false, reason);
        return;
    }

    DropGraph(state);
    state.Phase = TestPhase::StartCount;
}

void StepStartCount(AppState& state)
{
    loom::GraphBuilder builder{ "LoomCount.Graph", "LoomDraw.Shaders" };
    loom_count::BuildCountGraph(builder);
    const loom::FrameTargetBinding binding{ .Key = loom_count::k_CountScreen, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    state.Graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::Off, error);

    if (!HasDrawIndirectCount(state) && error == loom::RealizeError::DrawIndirectCountUnavailable)
    {
        state.Phase = TestPhase::StartImport;
        return;
    }

    if (!HasDrawIndirectCount(state) || !state.Graph)
    {
        FinishTest(state, false, "Realize's answer to DrawIndirectCount does not match the device");
        return;
    }

    loom_count::WriteCountInputs(*state.Graph);
    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickCount;
}

void StepTickCount(AppState& state)
{
    if (TickOnce(state, k_DeltaSeconds))
    {
        StartReadback(state, state.Screen, k_ScreenExtent);
        state.Phase = TestPhase::MapCount;
    }
}

void StepMapCount(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    if (CheckPixels(TakePixels(state), k_Size, "Count", &loom_count::ExpectedCount) != 0)
    {
        FinishTest(state, false, "the counted draws differ from the CPU");
        return;
    }

    DropGraph(state);
    state.Phase = TestPhase::StartImport;
}

void StepStartImport(AppState& state)
{
    loom::GraphBuilder builder{ "LoomImport.Graph", "LoomDraw.Shaders" };
    loom_import::BuildImportGraph(builder);
    const loom::FrameTargetBinding binding{ .Key = k_Screen, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    state.Graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::Off, error);

    if (!state.Graph)
    {
        FinishTest(state, false, "the import graph was refused");
        return;
    }

    state.ImportIndex = 0u;
    state.Phase = TestPhase::SupplyImport;
}

void StepSupplyImport(AppState& state)
{
    const loom::Extent2D extent = loom_import::k_Extents[state.ImportIndex];
    state.Graph->Supply(loom_import::k_Imported, loom_import::CreateImported(*state.Resources, extent), ImageUsageBits::Invalid);
    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickImport;
}

void StepTickImport(AppState& state)
{
    if (TickOnce(state, k_DeltaSeconds))
    {
        StartReadback(state, state.Graph->ImageOf(loom_import::k_Imported), loom_import::k_Extents[state.ImportIndex]);
        state.Phase = TestPhase::MapImport;
    }
}

void StepMapImport(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    if (!loom_import::ImportMatches(TakePixels(state), loom_import::k_Extents[state.ImportIndex]))
    {
        FinishTest(state, false, "the imported image differs from the CPU");
        return;
    }

    // the test owns the import, and its frame is done
    const GraphicsResource image = state.Graph->ImageOf(loom_import::k_Imported);
    ++state.ImportIndex;

    if (state.ImportIndex < loom_import::k_Extents.size())
    {
        state.Phase = TestPhase::SupplyImport;
    }
    else
    {
        DropGraph(state);
        state.Phase = TestPhase::StartTimers;
    }

    [[maybe_unused]] const rhi::OperationFuture destroyed = state.Resources->DestroyResource(image);
}

void StepStartTimers(AppState& state)
{
    loom_timer::CreatePipeline(state.Timer, state.View.Device);
    loom::GraphBuilder builder{ "LoomTimer.Graph", "LoomDraw.Shaders" };
    loom_timer::BuildTimerGraph(builder, state.Timer);
    const loom::FrameTargetBinding binding{ .Key = loom_timer::k_TimerScreen, .Target = *state.Offscreen };
    loom::RealizeError error = loom::RealizeError::Invalid;
    state.Graph = MakeGraph(state, builder, binding, 0.0, {}, loom::PassTimestamps::On, error);

    if (!state.Graph)
    {
        FinishTest(state, false, "the timer graph was refused");
        return;
    }

    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.TimedSubmission = 0u;
    state.TimedFrames = 0;
    state.Phase = TestPhase::TickTimers;
}

// The times of a frame arrive some Ticks after it
void StepTickTimers(AppState& state)
{
    if (*state.TimedFramesInFlight >= k_MaxTimedFramesInFlight || !TickOnce(state, k_DeltaSeconds))
    {
        return;
    }

    ++*state.TimedFramesInFlight;
    const std::shared_ptr<int32_t> inFlight = state.TimedFramesInFlight;

    const auto onWorkDone = [inFlight](wgpu::QueueWorkDoneStatus, wgpu::StringView)
    {
        --*inFlight;
    };

    state.View.Device.GetQueue().OnSubmittedWorkDone(wgpu::CallbackMode::AllowSpontaneous, onWorkDone);

    const std::optional<rhi::GpuTimingBlock> timings = state.Graph->LatestTimings();
    const bool hasTimestamps = state.View.Device.HasFeature(wgpu::FeatureName::TimestampQuery);

    if (state.SubmittedTicks > k_MaxTimerTicks || (timings.has_value() && !hasTimestamps))
    {
        FinishTest(state, false, "the timers do not match the device");
        return;
    }

    // On is Off on a device without timestamps
    if (!hasTimestamps && state.SubmittedTicks > k_TimedFrames)
    {
        DropGraph(state);
        state.Phase = TestPhase::StartCanvas;
        return;
    }

    if (!timings.has_value() || (state.TimedFrames > 0 && timings->Submission == state.TimedSubmission))
    {
        return;
    }

    if (timings->Submission >= static_cast<uint64_t>(state.SubmittedTicks) || timings->Submission < state.TimedSubmission)
    {
        FinishTest(state, false, "the times are of a frame that was not submitted, or went back");
        return;
    }

    const std::string failure = loom_timer::CheckTimings(*timings, state.View.Device);

    if (!failure.empty())
    {
        FinishTest(state, false, failure);
        return;
    }

    state.TimedSubmission = timings->Submission;
    ++state.TimedFrames;

    if (state.TimedFrames == k_TimedFrames)
    {
        DropGraph(state);
        state.Phase = TestPhase::StartCanvas;
    }
}

void StepStartCanvas(AppState& state)
{
    state.Canvas = std::make_unique<loom::CanvasFrameTarget>(state.View.Device, state.DeviceStage.Surface(),
                                                             state.DeviceStage.SurfaceFormat(), "#canvas");
    SetCanvasCssSize(k_LargeCssSize);
    const loom::ForcedPath single{ .List = k_DepthList, .Path = k_SinglePath };

    if (!StartScene(state, *state.Canvas, k_CanvasSettleSeconds, std::span{ &single, 1u }, k_SinglePath))
    {
        FinishTest(state, false, "the canvas graph was refused");
        return;
    }

    state.Phase = TestPhase::TickCanvas;
}

void StepTickCanvas(AppState& state)
{
    // the last Tick here also copies the canvas's texture
    if (state.SubmittedTicks == k_LitTicks - 1 && !state.Readback.Buffer)
    {
        constexpr uint32_t k_RowAlignment = 256u;
        const loom::Extent2D extent = ScreenExtents(state).Target;
        const uint32_t texelBytes = static_cast<uint32_t>(extent.Width) * 4u;
        state.Capture.RowBytes = (texelBytes + k_RowAlignment - 1u) / k_RowAlignment * k_RowAlignment;
        const uint64_t bytes = uint64_t{ state.Capture.RowBytes } * static_cast<uint64_t>(extent.Height);
        state.Readback.Buffer = CreateStaging(state, bytes);
        state.Capture.Destination = state.Readback.Buffer;
    }

    if (!TickOnce(state, k_DeltaSeconds) || state.SubmittedTicks < k_LitTicks)
    {
        return;
    }

    if (CheckCanvas(state, "Canvas"))
    {
        MapReadback(state);
        state.Phase = TestPhase::MapCanvas;
    }
}

void StepMapCanvas(AppState& state)
{
    if (!ReadbackIsMapped(state))
    {
        return;
    }

    const int32_t size = ScreenExtents(state).Target.Width;
    const std::vector<std::byte> pixels = UnpackCapture(TakePixels(state), size, state.Capture.RowBytes, state.Canvas->Format());

    if (CheckPixels(pixels, size, "Canvas capture", &ExpectedLit) != 0)
    {
        FinishTest(state, false, "the captured canvas differs from the CPU");
        return;
    }

    SetCanvasCssSize(k_SmallCssSize);
    state.Phase = TestPhase::CanvasShrunk;
}

// The first frame after the canvas shrank: the images keep their size, the scene fills a part of them, and the light pass
// samples only that part (LoomFrame's RenderToAllocation).
void StepCanvasShrunk(AppState& state)
{
    const loom::Extent2D before = ScreenExtents(state).Allocation;

    if (!TickOnce(state, k_DeltaSeconds))
    {
        return;
    }

    const loom::TargetExtents extents = ScreenExtents(state);

    if (extents.Allocation != before || extents.Target == before || extents.Render != extents.Target)
    {
        FinishTest(state, false, "the images did not wait for the settle time");
        return;
    }

    if (CheckCanvas(state, "Canvas, shrunk, before it settles"))
    {
        state.SubmittedTicks = 1;
        state.Phase = TestPhase::CanvasSettles;
    }
}

void StepCanvasSettles(AppState& state)
{
    if (!TickOnce(state, k_DeltaSeconds))
    {
        return;
    }

    const loom::TargetExtents extents = ScreenExtents(state);

    if (extents.Allocation != extents.Target)
    {
        if (state.SubmittedTicks > k_MaxSettleTicks)
        {
            FinishTest(state, false, "the images did not follow the smaller canvas");
        }

        return;
    }

    if (!CheckCanvas(state, "Canvas, shrunk, settled"))
    {
        return;
    }

    SetCanvasCssSize(k_LargeCssSize);
    state.SubmittedTicks = 1;
    state.Phase = TestPhase::CanvasGrown;
}

// The images are too small until the larger size settles; then the frame must be sharp again
void StepCanvasGrown(AppState& state)
{
    if (!TickOnce(state, k_DeltaSeconds))
    {
        return;
    }

    const loom::TargetExtents extents = ScreenExtents(state);

    if (extents.Allocation != extents.Target)
    {
        if (state.SubmittedTicks > k_MaxSettleTicks)
        {
            FinishTest(state, false, "the images did not follow the larger canvas");
        }

        return;
    }

    if (!CheckCanvas(state, "Canvas, grown, settled"))
    {
        return;
    }

    // a half render scale draws into a quarter of the images, and still fills the canvas
    if (!state.Graph->SetRenderScale(k_Screen, 0.5f) || state.Graph->SetRenderScale(k_Screen, 1.5f) ||
        ScreenExtents(state).Render != loom::ScaledExtent(extents.Target, 0.5f))
    {
        FinishTest(state, false, "SetRenderScale gave the wrong render extent");
        return;
    }

    FinishTest(state, true, "the frames of every scene match the CPU, and the images follow the canvas");
}

void MainLoopTick(void* user_data)
{
    AppState& state = *static_cast<AppState*>(user_data);

    switch (state.Phase)
    {
    case TestPhase::Booting:
        StepBooting(state);
        break;
    case TestPhase::StartOffscreen:
        StepStartOffscreen(state);
        break;
    case TestPhase::TickLit:
        StepTickLit(state);
        break;
    case TestPhase::MapLit:
        StepMapLit(state);
        break;
    case TestPhase::TickFallback:
        StepTickFallback(state);
        break;
    case TestPhase::MapFallback:
        StepMapFallback(state);
        break;
    case TestPhase::StartOverlay:
        StepStartOverlay(state);
        break;
    case TestPhase::TickOverlay:
        StepTickOverlay(state);
        break;
    case TestPhase::MapOverlay:
        StepMapOverlay(state);
        break;
    case TestPhase::StartRecord:
        StepStartRecord(state);
        break;
    case TestPhase::TickRecord:
        StepTickRecord(state);
        break;
    case TestPhase::MapRecord:
        StepMapRecord(state);
        break;
    case TestPhase::StartCount:
        StepStartCount(state);
        break;
    case TestPhase::TickCount:
        StepTickCount(state);
        break;
    case TestPhase::MapCount:
        StepMapCount(state);
        break;
    case TestPhase::StartImport:
        StepStartImport(state);
        break;
    case TestPhase::SupplyImport:
        StepSupplyImport(state);
        break;
    case TestPhase::TickImport:
        StepTickImport(state);
        break;
    case TestPhase::MapImport:
        StepMapImport(state);
        break;
    case TestPhase::StartTimers:
        StepStartTimers(state);
        break;
    case TestPhase::TickTimers:
        StepTickTimers(state);
        break;
    case TestPhase::StartCanvas:
        StepStartCanvas(state);
        break;
    case TestPhase::TickCanvas:
        StepTickCanvas(state);
        break;
    case TestPhase::MapCanvas:
        StepMapCanvas(state);
        break;
    case TestPhase::CanvasShrunk:
        StepCanvasShrunk(state);
        break;
    case TestPhase::CanvasSettles:
        StepCanvasSettles(state);
        break;
    case TestPhase::CanvasGrown:
        StepCanvasGrown(state);
        break;
    case TestPhase::Invalid:
        [[fallthrough]];
    case TestPhase::Finished:
        break;
    }
}

}
