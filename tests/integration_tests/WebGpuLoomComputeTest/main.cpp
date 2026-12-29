#include "BootResult.hpp"
#include "DeviceRequirements.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "DeviceConfig.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextWebGpu.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiContextWebGpu.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "WebGpuDeviceStage.hpp"

#include <emscripten/emscripten.h>
#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

namespace host = webgpu_loom_compute_test_shaders;
using FillParams = host::LoomHashFill::HashFillCS::Params<host::CookProfile::Wgsl>;
using FrameValuesParams = host::LoomFrameValues::FrameValuesCS::Params<host::CookProfile::Wgsl>;
using AgainParams = host::LoomHashFill::HashAgainCS::Params<host::CookProfile::Wgsl>;

constexpr uint32_t k_ElementCount = 4099u;
constexpr size_t k_Bytes = sizeof(uint32_t) * k_ElementCount;
constexpr uint32_t k_Seed = 0x9E3779B9u;
constexpr uint32_t k_Sentinel = 0xDEADBEEFu;
constexpr int32_t k_FrameSlots = 3;
constexpr int32_t k_Ticks = 3;
constexpr int32_t k_MaxWaitTicks = 6000;

constexpr loom::ResourceKey<loom::Buffer> k_Output{ "LoomCompute.Output" };
constexpr loom::ResourceKey<loom::Buffer> k_Output2{ "LoomCompute.Output2" };
constexpr loom::ResourceKey<loom::Buffer> k_Upload{ "LoomCompute.Upload" };
constexpr loom::ResourceKey<loom::Buffer> k_Gate{ "LoomCompute.Gate" };
constexpr loom::PassKey k_Fill{ "LoomCompute.Fill" };
constexpr loom::PassKey k_Again{ "LoomCompute.Again" };
constexpr loom::PassKey k_FirstValues{ "LoomCompute.FirstValues" };
constexpr loom::PassKey k_SecondValues{ "LoomCompute.SecondValues" };
constexpr loom::ParamsKey<FrameValuesParams> k_FirstParams{ "LoomCompute.FirstParams" };
constexpr loom::ParamsKey<FrameValuesParams> k_SecondParams{ "LoomCompute.SecondParams" };
constexpr loom::ParamsKey<FillParams> k_FillParams{ "LoomCompute.FillParams" };
constexpr loom::ParamsKey<AgainParams> k_AgainParams{ "LoomCompute.AgainParams" };

enum class TestPhase : uint8_t
{
    Invalid = 0,
    Booting = 1,
    StartVariant = 2,
    TickingVariant = 3,
    MappingReadback = 4,
    StartShortImport = 5,
    TickingShortImport = 6,
    StartHostWrites = 7,
    TickingHostWrites = 8,
    MappingHostWrites = 9,
    StartFrameValues = 10,
    TickingFrameValues = 11,
    MappingFrameValues = 12,
    FillingFrameSlots = 13,
    WaitingForFrameSlot = 14,
    Finished = 15,
};

// One Tick of the LoomFrame case. The deltas are sums of powers of two, so float and double agree exactly.
struct FrameStep
{
    double DeltaSeconds;
    uint32_t FirstSeed;
    uint32_t SecondSeed;
};

// The third step changes one pass, the fourth none, the fifth the other
constexpr std::array<FrameStep, 5> k_FrameSteps
{
    FrameStep{ 0.015625, 11u, 12u },
    FrameStep{ 0.03125, 21u, 22u },
    FrameStep{ 0.125, 31u, 22u },
    FrameStep{ 0.0, 31u, 22u },
    FrameStep{ 0.5, 31u, 52u },
};

// After the steps: Ticks that find every frame slot in use, and the time of each Tick from there on
constexpr int32_t k_RefusedTicks = 2;
constexpr double k_SlotDeltaSeconds = 0.0625;

// The words that LoomFrameValues.slang writes
constexpr size_t k_FrameValueWords = 5u;

// How many leading bytes the app writes before the Tick, or k_NoWrite
struct HostWriteStep
{
    int32_t Bytes;
    uint32_t Seed;
};

constexpr int32_t k_NoWrite = -1;
constexpr int32_t k_AllBytes = static_cast<int32_t>(k_Bytes);

// 402 is not a multiple of 4: WebGPU writes whole words, so Loom must send the kept bytes of the last word too
constexpr std::array<HostWriteStep, 9> k_HostWriteSteps
{
    HostWriteStep{ k_AllBytes, 1u },
    HostWriteStep{ k_NoWrite, 0u },
    HostWriteStep{ k_NoWrite, 0u },
    HostWriteStep{ 400, 2u },
    HostWriteStep{ k_NoWrite, 0u },
    HostWriteStep{ k_AllBytes, 3u },
    HostWriteStep{ 28, 4u },
    HostWriteStep{ 402, 5u },
    HostWriteStep{ k_NoWrite, 0u },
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
    std::unique_ptr<loom::Graph> Graph;
    GraphicsResource ImportedOutput;
    ReadbackSlot StagingOutput{};
    ReadbackSlot StagingOutput2{};
    int32_t VariantIndex{ 0 };
    int32_t SubmittedTicks{ 0 };
    int32_t TicksAfterReport{ 0 };
    int32_t WaitTicks{ 0 };
    int32_t HostWriteIndex{ 0 };
    bool HostWriteIssued{ false };
    int32_t FrameStepIndex{ 0 };
    // what the next read-back of LoomFrame must have
    int32_t ExpectedFrame{ 0 };
    double ExpectedTime{ 0.0 };
    double ExpectedDelta{ 0.0 };
};

[[nodiscard]] uint32_t PcgHash(uint32_t value) noexcept;
[[nodiscard]] uint32_t ExpectedOutput(uint32_t index, bool hash_twice) noexcept;
[[nodiscard]] uint32_t ExpectedOutput2(uint32_t index, bool hash_twice) noexcept;
// What the CPU expects in the host-written buffer
[[nodiscard]] std::vector<uint32_t>& HostMirror();
[[nodiscard]] uint32_t ExpectedFromMirror(uint32_t index, bool hash_twice) noexcept;
void BuildGraph(loom::GraphBuilder& graph, bool hash_twice);
void BuildUploadGraph(loom::GraphBuilder& graph);
void BuildPredicateGraph(loom::GraphBuilder& graph);
void BuildFrameValuesGraph(loom::GraphBuilder& graph);
void PrintDiagnostics(const loom::CollectingSink& sink, std::string_view variant_name);
[[nodiscard]] rhi::ResourceFuture<GraphicsResource> CreateOutput(ResourceContext& resources, uint64_t byte_count);
[[nodiscard]] std::unique_ptr<loom::Graph> BuildAndRealize(const AppState& state, loom::CollectingSink& sink,
                                                           bool hash_twice, std::string_view variant_name);
[[nodiscard]] loom::CompileInputs CompileInputsOf(const AppState& state);
[[nodiscard]] loom::RealizeInputs RealizeInputsOf(const AppState& state, loom::CollectingSink& sink);
[[nodiscard]] std::unique_ptr<loom::Graph> CompileAndRealize(const AppState& state, loom::CollectingSink& sink,
                                                             loom::GraphBuilder& builder, std::string_view variant_name);
// WebGPU cannot skip a pass on the GPU, so Realize must refuse RunIf: a pass that always runs is wrong data
[[nodiscard]] bool RefusesRunIf(const AppState& state);
void FinishTest(AppState& state, bool passed, std::string_view summary);
void CleanupCurrentRun(AppState& state);
[[nodiscard]] bool CopyToStaging(const AppState& state, const GraphicsResource& source, ReadbackSlot& slot,
                                 std::string_view label);
[[nodiscard]] bool StartReadback(AppState& state, std::string_view variant_name);
[[nodiscard]] int32_t VerifyStagingBuffer(const wgpu::Buffer& buffer, std::string_view name,
                                          std::string_view variant_name, uint32_t (*expected)(uint32_t, bool),
                                          bool hash_twice);
void StepBooting(AppState& state);
void StepStartVariant(AppState& state);
void StepTickingVariant(AppState& state);
void StepMappingReadback(AppState& state);
void StepStartShortImport(AppState& state);
void StepTickingShortImport(AppState& state);
void StepStartHostWrites(AppState& state);
void IssueHostWrite(AppState& state);
void StepTickingHostWrites(AppState& state);
void StepMappingHostWrites(AppState& state);
void StepStartFrameValues(AppState& state);
void StepTickingFrameValues(AppState& state);
[[nodiscard]] bool CheckFrameValues(const AppState& state, const wgpu::Buffer& buffer, uint32_t seed, std::string_view name);
void StepMappingFrameValues(AppState& state);
// The step whose params the graph has: the last one, once every step is done
[[nodiscard]] const FrameStep& CurrentFrameStep(const AppState& state) noexcept;
// Copies out what both passes wrote
void ReadFrameValues(AppState& state);
// Ticks in one task, where no work-done callback can run: a frame for each slot, and then only refusals
void StepFillingFrameSlots(AppState& state);
// The first Tick that gets a slot has the time of every refused one
void StepWaitingForFrameSlot(AppState& state);
// Counts every GPUQueue.writeBuffer call of the page from here on
void InstallWriteCounter();
[[nodiscard]] int32_t WriteCount();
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
    deviceConfig.ApplicationName = "WebGpuLoomComputeTest";

    const bootstrap::DeviceRequirements requirements{};

    state.DeviceStage.StartHeadless(requirements, deviceConfig);
    emscripten_set_main_loop_arg(&MainLoopTick, &state, 0, 1);
    return 0;
}

namespace
{

uint32_t PcgHash(uint32_t value) noexcept
{
    const uint32_t state = value * 747796405u + 2891336453u;
    const uint32_t word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

uint32_t ExpectedOutput(uint32_t index, bool hash_twice) noexcept
{
    const uint32_t hashed = PcgHash(index ^ k_Seed);
    return hash_twice ? PcgHash(hashed) : hashed;
}

uint32_t ExpectedOutput2(uint32_t index, bool hash_twice) noexcept
{
    return PcgHash(ExpectedOutput(index, hash_twice));
}

std::vector<uint32_t>& HostMirror()
{
    static std::vector<uint32_t> mirror(k_ElementCount, 0u);
    return mirror;
}

uint32_t ExpectedFromMirror(uint32_t index, [[maybe_unused]] bool hash_twice) noexcept
{
    const std::vector<uint32_t>& mirror = HostMirror();
    return PcgHash(mirror[index]);
}

void BuildGraph(loom::GraphBuilder& graph, bool hash_twice)
{
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(hash_twice));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = static_cast<int64_t>(k_Bytes) });
    graph.Declare(loom::BufferDeclaration
    {
        .Key = k_Output2,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
        .Cpu = loom::CpuAccess::Readback,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    });

    const auto fill = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashFillCS");
        pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
        pass.Params(k_FillParams);
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    };

    const auto again = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashAgainCS");
        pass.Bind("Hashed", k_Output);
        pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
        pass.Params(k_AgainParams);
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    };

    graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
    graph.AddDispatch(k_Again, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
}

void BuildUploadGraph(loom::GraphBuilder& graph)
{
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));

    loom::BufferDeclaration declaration
    {
        .Key = k_Upload,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
        .Cpu = loom::CpuAccess::Upload,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
    graph.Declare(declaration);

    declaration.Key = k_Output2;
    declaration.Cpu = loom::CpuAccess::Readback;
    graph.Declare(declaration);

    const auto again = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashAgainCS");
        pass.Bind("Hashed", k_Upload);
        pass.Bind("Output2", k_Output2, loom::AccessModifier::WriteOnly);
        pass.Params(k_AgainParams);
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    };

    graph.AddDispatch(k_Again, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, again);
}

void BuildPredicateGraph(loom::GraphBuilder& graph)
{
    graph.Pin("HASH_TWICE", loom::AxisValue::Boolean(false));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Gate, .ByteSize = 64 });
    graph.Import(loom::BufferImportDeclaration{ .Key = k_Output, .ByteSize = static_cast<int64_t>(k_Bytes) });

    const auto fill = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomHashFill", "HashFillCS");
        pass.Bind("Output", k_Output, loom::AccessModifier::WriteOnly);
        pass.Params(k_FillParams);
        pass.RunIf(k_Gate, 0, loom::PredicateSense::NonZero);
        pass.DispatchThreads(static_cast<int32_t>(k_ElementCount), 1, 1);
    };

    graph.AddDispatch(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
}

void BuildFrameValuesGraph(loom::GraphBuilder& graph)
{
    loom::BufferDeclaration declaration
    {
        .Key = k_Output,
        .Lifetime = loom::ResourceLifetime::Frame,
        .Size = loom::SizeSource::Bytes(static_cast<int64_t>(k_Bytes)),
        .Cpu = loom::CpuAccess::Readback,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
    graph.Declare(declaration);
    declaration.Key = k_Output2;
    graph.Declare(declaration);

    const auto addValues = [&graph](loom::PassKey key, loom::ResourceKey<loom::Buffer> output,
                                    loom::ParamsKey<FrameValuesParams> params)
    {
        const auto values = [output, params](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomFrameValues", "FrameValuesCS");
            pass.Bind("FrameValues", output, loom::AccessModifier::WriteOnly);
            pass.Params(params);
            pass.DispatchThreads(1, 1, 1);
        };

        graph.AddDispatch(key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, values);
    };

    addValues(k_FirstValues, k_Output, k_FirstParams);
    addValues(k_SecondValues, k_Output2, k_SecondParams);
}

void PrintDiagnostics(const loom::CollectingSink& sink, std::string_view variant_name)
{
    for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
    {
        // a text value is the backend's own words, for example the browser's message in LM705
        const bool hasText = diagnostic.Actual.Kind == loom::DiagnosticValueKind::Text;

        std::println(stderr,
                     "[{}] {} {}: {} (pass '{}', resource '{}'){}{}",
                     variant_name,
                     loom::ToString(diagnostic.Code),
                     loom::ToString(diagnostic.Severity),
                     loom::SummaryOf(diagnostic.Code),
                     diagnostic.Pass.Name,
                     diagnostic.Resource.Name,
                     hasText ? ": " : "",
                     hasText ? diagnostic.Actual.Text : std::string_view{});
    }
}

rhi::ResourceFuture<GraphicsResource> CreateOutput(ResourceContext& resources, uint64_t byte_count)
{
    const std::vector<uint32_t> sentinel(byte_count / sizeof(uint32_t), k_Sentinel);
    const RhiBufferResourceData initial{ std::as_bytes(std::span{ sentinel }), 0u };

    BufferCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
    info.Size = byte_count;
    info.Name = "LoomCompute.Output";
    return resources.CreateBuffer(info, std::span{ &initial, 1u });
}

std::unique_ptr<loom::Graph> BuildAndRealize(const AppState& state, loom::CollectingSink& sink,
                                             bool hash_twice, std::string_view variant_name)
{
    loom::GraphBuilder builder{ "LoomCompute.Graph", "LoomCompute.Shaders" };
    BuildGraph(builder, hash_twice);
    return CompileAndRealize(state, sink, builder, variant_name);
}

loom::CompileInputs CompileInputsOf(const AppState& state)
{
    const rhi::RhiContext& context = state.DeviceStage.Context();

    return loom::CompileInputs
    {
        .Bundle = *state.Bundle,
        .Supports = nullptr,
        .SupportsUser = nullptr,
        .ShaderLimits = loom::ShaderLimitsOf(context),
        .Limits = loom::LayoutLimitsOf(context),
    };
}

loom::RealizeInputs RealizeInputsOf(const AppState& state, loom::CollectingSink& sink)
{
    return loom::RealizeInputs
    {
        .Resources = *state.Resources,
        .Context = state.DeviceStage.Context(),
        .FrameSlots = k_FrameSlots,
        .Timestamps = loom::PassTimestamps::On,
        .Sink = sink,
        .FrameTargets = {},
        .TargetSettleSeconds = 0.0,
    };
}

std::unique_ptr<loom::Graph> CompileAndRealize(const AppState& state, loom::CollectingSink& sink,
                                               loom::GraphBuilder& builder, std::string_view variant_name)
{
    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, CompileInputsOf(state), sink);

    if (!compiled.has_value())
    {
        std::println(stderr, "[{}] Compile failed", variant_name);
        PrintDiagnostics(sink, variant_name);
        return nullptr;
    }

    loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), RealizeInputsOf(state, sink));

    if (!realized.has_value())
    {
        std::println(stderr, "[{}] Realize refused the graph: {}", variant_name, loom::ToString(realized.error()));
        return nullptr;
    }

    return std::move(*realized);
}

bool RefusesRunIf(const AppState& state)
{
    loom::CollectingSink sink;
    loom::GraphBuilder builder{ "LoomCompute.PredicateGraph", "LoomCompute.Shaders" };
    BuildPredicateGraph(builder);
    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, CompileInputsOf(state), sink);

    if (!compiled.has_value())
    {
        PrintDiagnostics(sink, "RUN_IF");
        return false;
    }

    const loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), RealizeInputsOf(state, sink));

    if (realized.has_value())
    {
        std::println(stderr, "[RUN_IF] Realize accepted a pass that WebGPU cannot predicate");
        return false;
    }

    std::println("[RUN_IF] Realize refused the graph: {}", loom::ToString(realized.error()));
    return realized.error() == loom::RealizeError::ConditionalRenderingUnavailable;
}

void FinishTest(AppState& state, bool passed, std::string_view summary)
{
    CleanupCurrentRun(state);
    state.Phase = TestPhase::Finished;

    const std::string text{ summary };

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
            var statusElement = document['getElementById']('status');

            if (statusElement)
            {
                statusElement['textContent'] = summaryText;
            }

            window['__ddTestDone'] = true;
            window['__ddTestPassed'] = Boolean($0);
            window['__ddTestSummary'] = summaryText;
        },
        passed ? 1 : 0,
        text.c_str());

    emscripten_cancel_main_loop();
}

void CleanupCurrentRun(AppState& state)
{
    state.StagingOutput = ReadbackSlot{};
    state.StagingOutput2 = ReadbackSlot{};
    state.Graph.reset();

    if (state.ImportedOutput && state.Resources)
    {
        [[maybe_unused]] const rhi::OperationFuture destroyReply = state.Resources->DestroyResource(state.ImportedOutput);
        state.Resources->Tick({});
        state.ImportedOutput = GraphicsResource{};
    }
}

bool CopyToStaging(const AppState& state, const GraphicsResource& source, ReadbackSlot& slot, std::string_view label)
{
    const wgpu::Buffer sourceBuffer = rhi::UnwrapWebGpuBuffer(source);

    if (!sourceBuffer)
    {
        std::println(stderr, "{}: the graph's WebGPU buffer is null", label);
        return false;
    }

    wgpu::BufferDescriptor stagingDesc{};
    stagingDesc.size = k_Bytes;
    stagingDesc.usage = wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::MapRead;
    stagingDesc.label = label;

    slot = ReadbackSlot{};
    slot.Buffer = state.View.Device.CreateBuffer(&stagingDesc);

    if (!slot.Buffer)
    {
        std::println(stderr, "{}: CreateBuffer for the staging buffer failed", label);
        return false;
    }

    const wgpu::CommandEncoder encoder = state.View.Device.CreateCommandEncoder();
    encoder.CopyBufferToBuffer(sourceBuffer, 0u, slot.Buffer, 0u, k_Bytes);
    const wgpu::CommandBuffer commands = encoder.Finish();
    state.View.Queue.Submit(1u, &commands);

    ReadbackSlot* const mappedSlot = &slot;
    const auto onMapped = [mappedSlot](wgpu::MapAsyncStatus status, wgpu::StringView)
    {
        mappedSlot->Failed = (status != wgpu::MapAsyncStatus::Success);
        mappedSlot->Done = true;
    };

    slot.Buffer.MapAsync(wgpu::MapMode::Read, 0u, k_Bytes, wgpu::CallbackMode::AllowSpontaneous, onMapped);
    return true;
}

bool StartReadback(AppState& state, [[maybe_unused]] std::string_view variant_name)
{
    state.ImportedOutput = state.Graph->BufferOf(k_Output);
    const GraphicsResource output2 = state.Graph->BufferOf(k_Output2);

    return CopyToStaging(state, state.ImportedOutput, state.StagingOutput, "LoomCompute.StagingOutput") &&
           CopyToStaging(state, output2, state.StagingOutput2, "LoomCompute.StagingOutput2");
}

int32_t VerifyStagingBuffer(const wgpu::Buffer& buffer, std::string_view name, std::string_view variant_name,
                              uint32_t (*expected)(uint32_t, bool), bool hash_twice)
{
    const void* const mapped = buffer.GetConstMappedRange(0u, k_Bytes);

    if (!mapped)
    {
        std::println(stderr, "[{}] {} GetConstMappedRange returned null", variant_name, name);
        return 1;
    }

    const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapped), k_ElementCount };
    int32_t mismatches = 0;

    for (int32_t index = 0; index < static_cast<int32_t>(k_ElementCount); ++index)
    {
        const uint32_t want = expected(static_cast<uint32_t>(index), hash_twice);

        if (words[static_cast<size_t>(index)] != want)
        {
            if (mismatches < 8)
            {
                std::println(stderr,
                             "[{}] {} word {}: expected 0x{:08X}, got 0x{:08X}",
                             variant_name,
                             name,
                             index,
                             want,
                             words[static_cast<size_t>(index)]);
            }

            ++mismatches;
        }
    }

    if (mismatches != 0)
    {
        std::println(stderr, "[{}] {}: {} of {} words differ from the CPU", variant_name, name, mismatches, k_ElementCount);
        return 1;
    }

    std::println("[{}] {}: {} words match the CPU", variant_name, name, k_ElementCount);
    return 0;
}

void StepBooting(AppState& state)
{
    state.DeviceStage.Step();

    if (state.DeviceStage.HasFailed())
    {
        FinishTest(state,
                   false,
                   std::format("WebGpuLoomComputeTest: device boot failed: {}",
                               bootstrap::FormatFailure(state.DeviceStage.Failure())));
        return;
    }

    if (!state.DeviceStage.IsReady())
    {
        return;
    }

    state.View = rhi::UnwrapWebGpuRhiContext(state.DeviceStage.Context());

    if (!state.View.Instance || !state.View.Device || !state.View.Queue)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: WebGPU context handles are missing");
        return;
    }

    state.Resources = std::make_unique<ResourceContext>();
    const ResourceContextCreateInfo resourceInfo
    {
        .Context = &state.DeviceStage.Context(),
    };

    if (state.Resources->Initialize(resourceInfo) != ResourceContextError::Success)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: ResourceContext::Initialize failed");
        return;
    }

    rhi::ShaderBundleResult<rhi::ShaderBundle> bundleResult = rhi::ShaderBundle::Open("/ShaderLibrary.ldmanifest", "wgsl");

    if (!bundleResult.has_value())
    {
        FinishTest(state,
                   false,
                   std::format("WebGpuLoomComputeTest: ShaderBundle::Open failed: {}",
                               rhi::ToString(bundleResult.error())));
        return;
    }

    state.Bundle = std::move(*bundleResult);

    if (!RefusesRunIf(state))
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [RUN_IF] Realize did not refuse a RunIf pass");
        return;
    }

    state.VariantIndex = 0;
    state.Phase = TestPhase::StartVariant;
}

void StepStartVariant(AppState& state)
{
    const bool hashTwice = (state.VariantIndex == 1);
    const std::string variantName = std::format("HASH_TWICE={}", hashTwice);

    state.Sink = std::make_unique<loom::CollectingSink>();
    state.Graph = BuildAndRealize(state, *state.Sink, hashTwice, variantName);

    if (!state.Graph)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] BuildAndRealize failed", variantName));
        return;
    }

    rhi::ResourceFuture<GraphicsResource> outputFuture = CreateOutput(*state.Resources, k_Bytes);
    state.Graph->Supply(k_Output, std::move(outputFuture));
    state.Graph->Set(k_FillParams, FillParams{ .seed = k_Seed, .count = k_ElementCount });
    state.Graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });

    state.SubmittedTicks = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickingVariant;
}

void StepTickingVariant(AppState& state)
{
    const bool hashTwice = (state.VariantIndex == 1);
    const std::string variantName = std::format("HASH_TWICE={}", hashTwice);

    state.Resources->Tick({});

    // whole frames only: no Tick until every row and every pipeline exists
    if (state.SubmittedTicks == 0 && !state.Graph->Ready())
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks || state.Sink->ErrorCount() != 0)
        {
            PrintDiagnostics(*state.Sink, variantName);
            FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] the graph did not become ready", variantName));
        }

        return;
    }

    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

    switch (result.Status)
    {
    case loom::TickStatus::Submitted:
        ++state.SubmittedTicks;
        state.WaitTicks = 0;
        break;
    case loom::TickStatus::NoFrameSlot:
    case loom::TickStatus::NothingToRun:
        ++state.WaitTicks;
        break;
    case loom::TickStatus::Invalid:
    case loom::TickStatus::TargetNotReady:
    case loom::TickStatus::Failed:
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] Tick failed", variantName));
        return;
    }

    if (state.WaitTicks > k_MaxWaitTicks)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] Tick timed out", variantName));
        return;
    }

    if (state.SubmittedTicks < k_Ticks)
    {
        return;
    }

    if (!StartReadback(state, variantName))
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] StartReadback failed", variantName));
        return;
    }

    state.WaitTicks = 0;
    state.Phase = TestPhase::MappingReadback;
}

void StepMappingReadback(AppState& state)
{
    state.View.Instance.ProcessEvents();

    if (!state.StagingOutput.Done || !state.StagingOutput2.Done)
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks)
        {
            FinishTest(state, false, "WebGpuLoomComputeTest: MapAsync timed out");
        }

        return;
    }

    const bool hashTwice = (state.VariantIndex == 1);
    const std::string variantName = std::format("HASH_TWICE={}", hashTwice);

    if (state.StagingOutput.Failed || state.StagingOutput2.Failed)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] MapAsync failed", variantName));
        return;
    }

    int32_t failures = 0;
    failures += VerifyStagingBuffer(state.StagingOutput.Buffer, "Output", variantName, &ExpectedOutput, hashTwice);
    failures += VerifyStagingBuffer(state.StagingOutput2.Buffer, "Output2", variantName, &ExpectedOutput2, hashTwice);

    state.StagingOutput.Buffer.Unmap();
    state.StagingOutput2.Buffer.Unmap();

    if (state.Sink->ErrorCount() != 0)
    {
        PrintDiagnostics(*state.Sink, variantName);
        ++failures;
    }

    CleanupCurrentRun(state);

    if (failures != 0)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [{}] verification failed ({} error(s))", variantName, failures));
        return;
    }

    if (state.VariantIndex == 0)
    {
        state.VariantIndex = 1;
        state.Phase = TestPhase::StartVariant;
        return;
    }

    state.Phase = TestPhase::StartHostWrites;
}

void StepStartShortImport(AppState& state)
{
    constexpr std::string_view k_Name = "SHORT_IMPORT";
    constexpr uint64_t k_ShortBytes = k_Bytes - sizeof(uint32_t);

    state.Sink = std::make_unique<loom::CollectingSink>();
    state.Graph = BuildAndRealize(state, *state.Sink, true, k_Name);

    if (!state.Graph)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [SHORT_IMPORT] BuildAndRealize failed");
        return;
    }

    rhi::ResourceFuture<GraphicsResource> shortOutputFuture = CreateOutput(*state.Resources, k_ShortBytes);
    state.Graph->Supply(k_Output, std::move(shortOutputFuture));
    state.Graph->Set(k_FillParams, FillParams{ .seed = k_Seed, .count = k_ElementCount });
    state.Graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });

    state.TicksAfterReport = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickingShortImport;
}

void StepTickingShortImport(AppState& state)
{
    constexpr std::string_view k_Name = "SHORT_IMPORT";
    constexpr uint64_t k_ShortBytes = k_Bytes - sizeof(uint32_t);

    state.Resources->Tick({});
    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

    if (result.Status == loom::TickStatus::Submitted)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [SHORT_IMPORT] Tick submitted work against the short import");
        return;
    }

    if (result.Status == loom::TickStatus::Invalid ||
        result.Status == loom::TickStatus::TargetNotReady ||
        result.Status == loom::TickStatus::Failed)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [SHORT_IMPORT] Tick returned an error status");
        return;
    }

    if (state.Sink->ErrorCount() != 0)
    {
        ++state.TicksAfterReport;
        state.WaitTicks = 0;
    }
    else
    {
        ++state.WaitTicks;
    }

    if (state.WaitTicks > k_MaxWaitTicks)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [SHORT_IMPORT] timed out waiting for LM701");
        return;
    }

    if (state.TicksAfterReport < k_Ticks)
    {
        return;
    }

    state.ImportedOutput = state.Graph->BufferOf(k_Output);
    const std::span<const loom::Diagnostic> diagnostics = state.Sink->Diagnostics();
    const bool one = diagnostics.size() == 1u && diagnostics.front().Code == loom::DiagnosticCode::LM701;

    if (!one)
    {
        PrintDiagnostics(*state.Sink, k_Name);
        FinishTest(state,
                   false,
                   std::format("WebGpuLoomComputeTest: [SHORT_IMPORT] expected 1 LM701, got {} diagnostic(s)",
                               diagnostics.size()));
        return;
    }

    const loom::Diagnostic& lm701 = diagnostics.front();
    const bool sizes = lm701.Expected.Integer == static_cast<int64_t>(k_Bytes) &&
                       lm701.Actual.Integer == static_cast<int64_t>(k_ShortBytes);

    if (!sizes)
    {
        FinishTest(state,
                   false,
                   std::format("WebGpuLoomComputeTest: [SHORT_IMPORT] LM701 sizes: expected {} and {}, got {} and {}",
                               k_Bytes,
                               k_ShortBytes,
                               lm701.Expected.Integer,
                               lm701.Actual.Integer));
        return;
    }

    std::println("[{}] LM701 reported once: promised {} bytes, supplied {}", k_Name, k_Bytes, k_ShortBytes);
    FinishTest(state,
               true,
               "WebGpuLoomComputeTest: both variants, the host writes and LoomFrame match the CPU, and LM701 caught the short import");
}

// A frame with no Write must read the last contents, and a short Write must keep the rest.
void StepStartHostWrites(AppState& state)
{
    constexpr std::string_view k_Name = "HOST_WRITES";

    state.Sink = std::make_unique<loom::CollectingSink>();
    loom::GraphBuilder builder{ "LoomCompute.UploadGraph", "LoomCompute.Shaders" };
    BuildUploadGraph(builder);
    state.Graph = CompileAndRealize(state, *state.Sink, builder, k_Name);

    if (!state.Graph)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] the graph was refused");
        return;
    }

    state.Graph->Set(k_AgainParams, AgainParams{ .count = k_ElementCount });
    HostMirror().assign(k_ElementCount, 0u);
    state.HostWriteIndex = 0;
    state.HostWriteIssued = false;
    state.TicksAfterReport = 0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickingHostWrites;
}

void IssueHostWrite(AppState& state)
{
    const HostWriteStep& step = k_HostWriteSteps[static_cast<size_t>(state.HostWriteIndex)];
    state.HostWriteIssued = true;

    if (step.Bytes == k_NoWrite)
    {
        return;
    }

    std::vector<uint32_t> words(k_ElementCount, 0u);

    for (uint32_t word = 0u; word < k_ElementCount; ++word)
    {
        words[word] = word ^ (step.Seed * k_Seed);
    }

    const std::span<const std::byte> written = std::as_bytes(std::span{ words }).first(static_cast<size_t>(step.Bytes));
    std::memcpy(HostMirror().data(), written.data(), written.size());
    state.Graph->Write(k_Upload, written);
}

void StepTickingHostWrites(AppState& state)
{
    // enough frames for the buffers and the pipeline to exist, so that only the missing Write can stop the pass
    constexpr int32_t k_TicksBeforeFirstWrite = 60;

    state.Resources->Tick({});
    const bool beforeFirstWrite = state.TicksAfterReport < k_TicksBeforeFirstWrite;

    if (!beforeFirstWrite && !state.HostWriteIssued)
    {
        IssueHostWrite(state);
    }

    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

    if (beforeFirstWrite)
    {
        ++state.TicksAfterReport;

        if (result.Status != loom::TickStatus::NothingToRun || state.Graph->Ready())
        {
            FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] the reader did not wait for the first Write");
        }

        return;
    }

    if (result.Status == loom::TickStatus::NothingToRun)
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks || state.Sink->ErrorCount() != 0)
        {
            PrintDiagnostics(*state.Sink, "HOST_WRITES");
            FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] the graph did not run");
        }

        return;
    }

    if (result.Status != loom::TickStatus::Submitted)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] Tick failed");
        return;
    }

    if (!CopyToStaging(state, state.Graph->BufferOf(k_Output2), state.StagingOutput2, "LoomCompute.StagingHostWrites"))
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] the read-back failed");
        return;
    }

    state.WaitTicks = 0;
    state.Phase = TestPhase::MappingHostWrites;
}

void StepMappingHostWrites(AppState& state)
{
    state.View.Instance.ProcessEvents();

    if (!state.StagingOutput2.Done)
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks)
        {
            FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] MapAsync timed out");
        }

        return;
    }

    if (state.StagingOutput2.Failed)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [HOST_WRITES] MapAsync failed");
        return;
    }

    const std::string name = std::format("Output2 after step {}", state.HostWriteIndex);
    int32_t failures = VerifyStagingBuffer(state.StagingOutput2.Buffer, name, "HOST_WRITES", &ExpectedFromMirror, false);
    state.StagingOutput2.Buffer.Unmap();

    if (state.Sink->ErrorCount() != 0)
    {
        PrintDiagnostics(*state.Sink, "HOST_WRITES");
        ++failures;
    }

    if (failures != 0)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [HOST_WRITES] step {} failed", state.HostWriteIndex));
        return;
    }

    ++state.HostWriteIndex;
    state.HostWriteIssued = false;
    state.Phase = TestPhase::TickingHostWrites;

    if (std::cmp_equal(state.HostWriteIndex, k_HostWriteSteps.size()))
    {
        CleanupCurrentRun(state);
        state.Phase = TestPhase::StartFrameValues;
    }
}

void StepStartFrameValues(AppState& state)
{
    state.Sink = std::make_unique<loom::CollectingSink>();
    loom::GraphBuilder builder{ "LoomCompute.FrameGraph", "LoomCompute.Shaders" };
    BuildFrameValuesGraph(builder);
    state.Graph = CompileAndRealize(state, *state.Sink, builder, "LOOM_FRAME");

    if (!state.Graph)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [LOOM_FRAME] the graph was refused");
        return;
    }

    InstallWriteCounter();
    state.FrameStepIndex = 0;
    state.ExpectedFrame = 0;
    state.ExpectedTime = 0.0;
    state.ExpectedDelta = 0.0;
    state.WaitTicks = 0;
    state.Phase = TestPhase::TickingFrameValues;
}

void StepTickingFrameValues(AppState& state)
{
    state.Resources->Tick({});

    if (!state.Graph->Ready())
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks || state.Sink->ErrorCount() != 0)
        {
            PrintDiagnostics(*state.Sink, "LOOM_FRAME");
            FinishTest(state, false, "WebGpuLoomComputeTest: [LOOM_FRAME] the graph did not become ready");
        }

        return;
    }

    const FrameStep& step = k_FrameSteps[static_cast<size_t>(state.FrameStepIndex)];
    state.Graph->Set(k_FirstParams, FrameValuesParams{ .seed = step.FirstSeed });
    state.Graph->Set(k_SecondParams, FrameValuesParams{ .seed = step.SecondSeed });
    state.ExpectedFrame = state.FrameStepIndex;
    state.ExpectedTime += step.DeltaSeconds;
    state.ExpectedDelta = step.DeltaSeconds;

    const int32_t writesBefore = WriteCount();
    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ step.DeltaSeconds });
    const int32_t writes = WriteCount() - writesBefore;

    if (result.Status != loom::TickStatus::Submitted || result.Ran != 2)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [LOOM_FRAME] Tick did not run both passes");
        return;
    }

    if (writes != 1)
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [LOOM_FRAME] expected 1 buffer write, got {}", writes));
        return;
    }

    ReadFrameValues(state);
}

bool CheckFrameValues(const AppState& state, const wgpu::Buffer& buffer, uint32_t seed, std::string_view name)
{
    const void* const mapped = buffer.GetConstMappedRange(0u, k_Bytes);

    if (!mapped)
    {
        std::println(stderr, "[LOOM_FRAME] {}: GetConstMappedRange returned null", name);
        return false;
    }

    const std::array<uint32_t, k_FrameValueWords> expected
    {
        static_cast<uint32_t>(state.ExpectedFrame),
        std::bit_cast<uint32_t>(static_cast<float>(state.ExpectedTime)),
        std::bit_cast<uint32_t>(static_cast<float>(state.ExpectedDelta)),
        0u,
        seed,
    };
    const std::span<const uint32_t> words{ static_cast<const uint32_t*>(mapped), k_FrameValueWords };

    if (std::ranges::equal(words, expected))
    {
        return true;
    }

    std::println(stderr, "[LOOM_FRAME] frame {} {}: expected {}, got {}", state.ExpectedFrame, name, expected, words);
    return false;
}

void StepMappingFrameValues(AppState& state)
{
    state.View.Instance.ProcessEvents();

    if (!state.StagingOutput.Done || !state.StagingOutput2.Done)
    {
        ++state.WaitTicks;

        if (state.WaitTicks > k_MaxWaitTicks)
        {
            FinishTest(state, false, "WebGpuLoomComputeTest: [LOOM_FRAME] MapAsync timed out");
        }

        return;
    }

    const FrameStep& step = CurrentFrameStep(state);
    const bool mapped = !state.StagingOutput.Failed && !state.StagingOutput2.Failed;

    if (!mapped || !CheckFrameValues(state, state.StagingOutput.Buffer, step.FirstSeed, "first pass") ||
        !CheckFrameValues(state, state.StagingOutput2.Buffer, step.SecondSeed, "second pass"))
    {
        FinishTest(state, false, std::format("WebGpuLoomComputeTest: [LOOM_FRAME] frame {} failed", state.ExpectedFrame));
        return;
    }

    state.StagingOutput.Buffer.Unmap();
    state.StagingOutput2.Buffer.Unmap();

    if (std::cmp_equal(state.FrameStepIndex, k_FrameSteps.size()))
    {
        std::println("[FRAME_SLOTS] {} frames in flight, {} Ticks refused in the same task, and their time kept",
                     k_FrameSlots, k_RefusedTicks);
        CleanupCurrentRun(state);
        state.Phase = TestPhase::StartShortImport;
        return;
    }

    ++state.FrameStepIndex;
    state.Phase = TestPhase::TickingFrameValues;

    if (std::cmp_equal(state.FrameStepIndex, k_FrameSteps.size()))
    {
        std::println("[LOOM_FRAME] {} frames: LoomFrame and both passes' params match, one buffer write each",
                     k_FrameSteps.size());
        state.Phase = TestPhase::FillingFrameSlots;
    }
}

const FrameStep& CurrentFrameStep(const AppState& state) noexcept
{
    const size_t stepIndex = std::min(static_cast<size_t>(state.FrameStepIndex), k_FrameSteps.size() - 1u);
    return k_FrameSteps[stepIndex];
}

void ReadFrameValues(AppState& state)
{
    if (!CopyToStaging(state, state.Graph->BufferOf(k_Output), state.StagingOutput, "LoomCompute.StagingFirst") ||
        !CopyToStaging(state, state.Graph->BufferOf(k_Output2), state.StagingOutput2, "LoomCompute.StagingSecond"))
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [LOOM_FRAME] the read-back failed");
        return;
    }

    state.WaitTicks = 0;
    state.Phase = TestPhase::MappingFrameValues;
}

void StepFillingFrameSlots(AppState& state)
{
    state.Resources->Tick({});
    state.ExpectedDelta = 0.0;

    for (int32_t tick = 0; tick < k_FrameSlots + k_RefusedTicks; ++tick)
    {
        const bool hasSlot = tick < k_FrameSlots;
        const int32_t writesBefore = WriteCount();
        const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ k_SlotDeltaSeconds });
        const loom::TickStatus expected = hasSlot ? loom::TickStatus::Submitted : loom::TickStatus::NoFrameSlot;

        if (result.Status != expected || (!hasSlot && WriteCount() != writesBefore))
        {
            FinishTest(state, false, std::format("WebGpuLoomComputeTest: [FRAME_SLOTS] Tick {} of one task {}", tick,
                                                 hasSlot ? "did not submit" : "was not refused"));
            return;
        }

        state.ExpectedTime += k_SlotDeltaSeconds;
        state.ExpectedDelta += hasSlot ? 0.0 : k_SlotDeltaSeconds;
    }

    state.ExpectedFrame += k_FrameSlots + 1;
    state.WaitTicks = 0;
    state.Phase = TestPhase::WaitingForFrameSlot;
}

void StepWaitingForFrameSlot(AppState& state)
{
    state.Resources->Tick({});
    const loom::TickResult result = state.Graph->Tick(std::chrono::duration<double>{ k_SlotDeltaSeconds });
    state.ExpectedTime += k_SlotDeltaSeconds;
    state.ExpectedDelta += k_SlotDeltaSeconds;

    if (result.Status == loom::TickStatus::Submitted)
    {
        ReadFrameValues(state);
        return;
    }

    ++state.WaitTicks;

    if (result.Status != loom::TickStatus::NoFrameSlot || state.WaitTicks > k_MaxWaitTicks)
    {
        FinishTest(state, false, "WebGpuLoomComputeTest: [FRAME_SLOTS] no frame slot came back");
    }
}

void InstallWriteCounter()
{
    EM_ASM(
        var queuePrototype = window['GPUQueue']['prototype'];
        var writeBuffer = queuePrototype['writeBuffer'];
        window['__ddWriteCount'] = 0;
        queuePrototype['writeBuffer'] = function()
        {
            window['__ddWriteCount'] += 1;
            return writeBuffer['apply'](this, arguments);
        };
    );
}

int32_t WriteCount()
{
    return EM_ASM_INT(return window['__ddWriteCount'];);
}

void MainLoopTick(void* user_data)
{
    AppState& state = *static_cast<AppState*>(user_data);

    switch (state.Phase)
    {
    case TestPhase::Booting:
        StepBooting(state);
        break;
    case TestPhase::StartVariant:
        StepStartVariant(state);
        break;
    case TestPhase::TickingVariant:
        StepTickingVariant(state);
        break;
    case TestPhase::MappingReadback:
        StepMappingReadback(state);
        break;
    case TestPhase::StartShortImport:
        StepStartShortImport(state);
        break;
    case TestPhase::TickingShortImport:
        StepTickingShortImport(state);
        break;
    case TestPhase::StartHostWrites:
        StepStartHostWrites(state);
        break;
    case TestPhase::TickingHostWrites:
        StepTickingHostWrites(state);
        break;
    case TestPhase::MappingHostWrites:
        StepMappingHostWrites(state);
        break;
    case TestPhase::StartFrameValues:
        StepStartFrameValues(state);
        break;
    case TestPhase::TickingFrameValues:
        StepTickingFrameValues(state);
        break;
    case TestPhase::MappingFrameValues:
        StepMappingFrameValues(state);
        break;
    case TestPhase::FillingFrameSlots:
        StepFillingFrameSlots(state);
        break;
    case TestPhase::WaitingForFrameSlot:
        StepWaitingForFrameSlot(state);
        break;
    case TestPhase::Invalid:
    case TestPhase::Finished:
        break;
    }
}

}
