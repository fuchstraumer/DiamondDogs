#include "GraphImpl.hpp"
#include "CompiledGraph.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "ResourceContextWebGpu.hpp"
#include "ResourceFuture.hpp"
#include "RhiContext.hpp"
#include "RhiContextWebGpu.hpp"
#include "compile/CompiledData.hpp"
#include <webgpu/webgpu_cpp.h>
#include <cstdint>
#include <utility>

namespace loom
{

namespace
{

    // Both FutureOfCopy overloads: the future is const exactly when the graph is
    template<typename GraphType>
    auto& FindFutureOfCopy(GraphType& graph, int32_t copy) noexcept
    {
        const int32_t rowCount = static_cast<int32_t>(graph.Rows.size());
        return copy < rowCount ? graph.Rows[copy].Future : graph.ExtraCopies[copy - rowCount];
    }

}

    GraphImpl::GraphImpl(CompiledGraph&& compiled, const RealizeInputs& inputs) :
        Compiled{ std::move(compiled) },
        Resources{ inputs.Resources },
        Sink{ inputs.Sink },
        SettleSeconds{ inputs.TargetSettleSeconds },
        FrameSlots{ inputs.FrameSlots }
    {
        const rhi::WebGpuRhiContextView view = rhi::UnwrapWebGpuRhiContext(inputs.Context);
        Device = view.Device;
        Queue = view.Queue;
    }

    // Does not block. The resource context destroys a resource when the device is done with it, and Dawn keeps the
    // pipelines, bind groups and buffers alive while a submitted command buffer uses them.
    GraphImpl::~GraphImpl()
    {
        const auto destroyOwned = [this](const rhi::ResourceFuture<GraphicsResource>& future)
        {
            const rhi::FutureState state = future.State();

            if (state != rhi::FutureState::Created && state != rhi::FutureState::Complete)
            {
                return;
            }

            [[maybe_unused]] rhi::OperationFuture destroyed = Resources.DestroyResource(future.Get());
        };

        for (const RowRuntime& row : Rows)
        {
            if (row.Owned)
            {
                destroyOwned(row.Future);
            }
        }

        // the graph makes every history copy
        for (const rhi::ResourceFuture<GraphicsResource>& copy : ExtraCopies)
        {
            destroyOwned(copy);
        }

        if (ParamsBuffer)
        {
            ParamsBuffer.Destroy();
        }
    }

    const rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(const GraphImpl& graph, int32_t copy) noexcept
    {
        return FindFutureOfCopy(graph, copy);
    }

    rhi::ResourceFuture<GraphicsResource>& FutureOfCopy(GraphImpl& graph, int32_t copy) noexcept
    {
        return FindFutureOfCopy(graph, copy);
    }

    wgpu::Buffer BufferOfRow(const GraphImpl& graph, int32_t row)
    {
        const int32_t copy = CopyOf(graph.Compiled.Data(), row, graph.FrameIndex, false);
        return rhi::UnwrapWebGpuBuffer(FutureOfCopy(graph, copy).Get());
    }

    int32_t PhaseOf(int32_t phases, int64_t frame_index) noexcept
    {
        return phases == 1 ? 0 : static_cast<int32_t>(frame_index % phases);
    }

    const wgpu::BindGroup& BindGroupOf(const PassRuntime& pass, int32_t group, int64_t frame_index) noexcept
    {
        const size_t phase = static_cast<size_t>(PhaseOf(pass.Phases, frame_index));
        return pass.BindGroups[phase * static_cast<size_t>(pass.GroupCount) + static_cast<size_t>(group)];
    }

}
