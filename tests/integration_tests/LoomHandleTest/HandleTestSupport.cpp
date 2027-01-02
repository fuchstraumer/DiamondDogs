#include "HandleTestSupport.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DestroyAndWait.hpp"
#include "Device.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "ImageDataFormats.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "ResourceContext.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include <chrono>
#include <cmath>
#include <cstring>
#include <expected>
#include <format>
#include <iostream>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace handle_test
{

namespace
{

    // Every value but the grey filler is an integer, so the tolerance hides nothing
    bool SameTexel(const math::Float4& lhs, const math::Float4& rhs) noexcept;

    // The bytes of `source`, behind the graph's last submit. Empty when a step failed.
    std::vector<std::byte> ReadBack(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source, size_t bytes);

}

loom::RealizeResult BuildGraph(HeadlessBoot& boot, const loom::GraphBuilder& builder, size_t bundle_index,
                               ResourceContext& resources, std::span<const loom::FrameTargetBinding> targets,
                               loom::CollectingSink& sink)
{
    const rhi::Device& device = *boot.Device.Rhi().GetDevice();
    const bootstrap::DeviceFilter filter = boot.Device.Filter();

    const loom::CompileInputs inputs
    {
        .Bundle = boot.Content.Bundles()[bundle_index].Bundle,
        .Supports = filter.Supports,
        .SupportsUser = filter.User,
        .ShaderLimits = loom::ShaderLimitsOf(device),
        .Limits = loom::LayoutLimitsOf(device),
    };

    std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

    if (!compiled.has_value())
    {
        std::cerr << "Compile failed\n";
        PrintDiagnostics(sink);
        return std::unexpected(loom::RealizeError::Invalid);
    }

    // no timestamps: a timed graph puts a full barrier into every batch, which would hide a missing one
    const loom::RealizeInputs realizeInputs
    {
        .Resources = resources,
        .Device = device,
        .FrameSlots = k_FrameSlots,
        .Timestamps = loom::PassTimestamps::Off,
        .Aliasing = loom::MemoryAliasing::On,
        .Sink = sink,
        .FrameTargets = targets,
        .TargetSettleSeconds = 0.0,
    };

    return loom::Graph::Realize(std::move(*compiled), realizeInputs);
}

std::optional<int32_t> SubmitFrame(loom::Graph& graph, ResourceContext& resources)
{
    int32_t submitted = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

    while (std::chrono::steady_clock::now() < deadline)
    {
        const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
        resources.Tick(std::span{ &pending, 1u });

        const loom::TickResult result = graph.Ready() ? graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 }) : loom::TickResult{};

        submitted += result.Status == loom::TickStatus::Submitted ? 1 : 0;

        if (result.Status == loom::TickStatus::Submitted && result.Skipped == 0)
        {
            return submitted;
        }

        if (result.Status == loom::TickStatus::Failed)
        {
            std::cerr << "Tick failed\n" << graph.ExplainLastTick();
            return std::nullopt;
        }

        if (result.Status == loom::TickStatus::NoFrameSlot)
        {
            [[maybe_unused]] const bool free = graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
            continue;
        }

        std::this_thread::yield();
    }

    std::cerr << "timed out before every pass ran in one frame\n" << graph.ExplainLastTick();
    return std::nullopt;
}

rhi::ResourceFuture<GraphicsResource> CreateTexture(ResourceContext& resources, int32_t size, std::string_view name,
                                                    const TexelFunction& texel)
{
    std::vector<math::Float4> texels;
    texels.reserve(static_cast<size_t>(size) * size);

    for (int32_t y = 0; y < size; ++y)
    {
        for (int32_t x = 0; x < size; ++x)
        {
            texels.push_back(texel(x, y));
        }
    }

    ImageCreateInfo info{};
    info.Domain = ResourceDomain::GPUOnly;
    info.Usage = ImageUsageBits::ComputeShaderSRV;
    info.Type = ImageType::Type2D;
    info.Format = ImageFormat{ ImageComponentFormats::RGBA32, ImageDataType::Float };
    info.Width = static_cast<uint32_t>(size);
    info.Height = static_cast<uint32_t>(size);
    info.Depth = 1u;
    info.Name = name;

    ImageViewCreateInfo view{};
    view.ViewType = ImageViewType::Type2D;
    view.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
    info.ViewInfo = view;

    RhiImageResourceData data{};
    data.Data = std::as_bytes(std::span{ texels });
    data.Width = size;
    data.Height = size;
    data.Depth = 1;
    return resources.CreateImage(info, std::span{ &data, 1u }, ImageUsageBits::ComputeShaderSRV);
}

int32_t CheckTexels(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source, size_t buffer_texels,
                    size_t count, std::string_view name, const std::function<math::Float4(size_t)>& expected)
{
    const std::vector<std::byte> bytes = ReadBack(resources, graph, source, buffer_texels * sizeof(math::Float4));

    if (bytes.size() != buffer_texels * sizeof(math::Float4))
    {
        std::cerr << std::format("{}: the readback failed\n", name);
        return 1;
    }

    int32_t mismatches = 0;

    for (size_t index = 0u; index < count; ++index)
    {
        math::Float4 value{};
        std::memcpy(&value, bytes.data() + index * sizeof(value), sizeof(value));
        const math::Float4 want = expected(index);

        if (SameTexel(value, want))
        {
            continue;
        }

        if (mismatches < 4)
        {
            std::cerr << std::format("{} texel {}: expected {} {} {} {}, got {} {} {} {}\n", name, index, want.x, want.y, want.z,
                                     want.w, value.x, value.y, value.z, value.w);
        }

        ++mismatches;
    }

    if (mismatches != 0)
    {
        std::cerr << std::format("{}: {} of {} texels differ from the CPU\n", name, mismatches, count);
        return 1;
    }

    return 0;
}

void DestroyImport(ResourceContext& resources, GraphicsResource resource)
{
    if (!resource)
    {
        return;
    }

    [[maybe_unused]] const bool destroyed = DestroyAndWait(resources, resource, k_TimeoutNs);
}

void PrintDiagnostics(const loom::CollectingSink& sink)
{
    for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
    {
        std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                 loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name,
                                 diagnostic.Resource.Name);
    }
}

namespace
{

    bool SameTexel(const math::Float4& lhs, const math::Float4& rhs) noexcept
    {
        constexpr float k_Tolerance = 1.0e-3f;
        return std::abs(lhs.x - rhs.x) <= k_Tolerance && std::abs(lhs.y - rhs.y) <= k_Tolerance &&
               std::abs(lhs.z - rhs.z) <= k_Tolerance && std::abs(lhs.w - rhs.w) <= k_Tolerance;
    }

    std::vector<std::byte> ReadBack(ResourceContext& resources, const loom::Graph& graph, GraphicsResource source, size_t bytes)
    {
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = bytes;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return {};
        }

        const GraphicsResource readback = readbackReply.Get();
        const rhi::GpuWait last = graph.LastSubmit();
        const rhi::TransferWait afterGraph{ last.Semaphore, last.Value };
        rhi::OperationFuture copyReply = resources.CopyBufferContents(source, readback, std::span{ &afterGraph, 1u });
        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, bytes, 0u);
        std::vector<std::byte> result;

        const bool copied = resources.Wait(copyReply, k_TimeoutNs) == rhi::FutureState::Complete &&
                            resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete;

        if (copied)
        {
            const std::byte* mapped = static_cast<const std::byte*>(mapReply.Get());
            result.assign(mapped, mapped + bytes);
        }

        rhi::OperationFuture unmapReply = resources.UnmapBuffer(readback, bytes, 0u);
        [[maybe_unused]] const rhi::FutureState unmapped = resources.Wait(unmapReply, k_TimeoutNs);

        if (!DestroyAndWait(resources, readback, k_TimeoutNs))
        {
            return {};
        }

        return result;
    }

}

}
