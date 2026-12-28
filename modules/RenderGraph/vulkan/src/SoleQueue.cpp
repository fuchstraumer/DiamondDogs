#include "SoleQueue.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "GraphImpl.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiTypes.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace loom
{

namespace
{

    constexpr rhi::PipelineStage k_VertexInputStages = rhi::PipelineStage::VertexAttributeInput | rhi::PipelineStage::IndexInput;

    // Work that no compute queue can do. A Record pass's storage use names the graphics shader stages too, so a shader
    // stage does not prove it.
    bool NeedsGraphicsQueue(const CompiledData& data, const CompiledPass& pass);

}

std::optional<uint32_t> ComputeFamilyOf(const rhi::Device& device, rhi::QueueHandle queue)
{
    for (uint32_t index = 0u; index < device.GetComputeQueueCount(); ++index)
    {
        if (device.GetComputeQueue(index) == queue)
        {
            return device.GetQueueFamilyIndices().Compute;
        }
    }

    for (uint32_t index = 0u; index < device.GetGraphicsQueueCount(); ++index)
    {
        if (device.GetGraphicsQueue(index) == queue)
        {
            return device.GetQueueFamilyIndices().Graphics;
        }
    }

    return std::nullopt;
}

RealizeError CheckSoleQueue(const CompiledData& data, const RealizeInputs& inputs)
{
    const rhi::QueueHandle queue = inputs.SoleQueue;

    if (!queue.IsValid())
    {
        return RealizeError::Invalid;
    }

    const bool general = queue == inputs.Device.GetGeneralQueue();

    if (general || inputs.AsyncComputeQueue.IsValid() || !ComputeFamilyOf(inputs.Device, queue).has_value())
    {
        return RealizeError::SoleQueueUnusable;
    }

    RealizeError error = RealizeError::Invalid;

    for (size_t pass = 0u; pass < data.Passes.size(); ++pass)
    {
        if (!NeedsGraphicsQueue(data, data.Passes[pass]))
        {
            continue;
        }

        const Diagnostic diag
        {
            .Code = DiagnosticCode::LM710,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM710),
            .Where = data.Frozen.Passes[pass].Where,
            .Pass = data.Frozen.Passes[pass].Key,
        };

        inputs.Sink.Report(diag);
        error = RealizeError::SoleQueueGraphicsWork;
    }

    for (const FrozenFrameTarget& target : data.Frozen.FrameTargets)
    {
        const Diagnostic diag
        {
            .Code = DiagnosticCode::LM710,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM710),
            .Where = target.Where,
            .Resource = target.Key,
        };

        inputs.Sink.Report(diag);
        error = RealizeError::SoleQueueGraphicsWork;
    }

    return error;
}

void PrepareSoleQueue(GraphImpl& graph, const RealizeInputs& inputs)
{
    if (!inputs.SoleQueue.IsValid())
    {
        return;
    }

    graph.Queue = inputs.SoleQueue;
    graph.QueueFamily = *ComputeFamilyOf(graph.Device, inputs.SoleQueue);
    graph.ComputeOnly = true;
}

namespace
{

    bool NeedsGraphicsQueue(const CompiledData& data, const CompiledPass& pass)
    {
        if (pass.Kind == PassKind::Draw || pass.AttachmentCount > 0)
        {
            return true;
        }

        const auto graphicsUse = [&data](const PassUse& use)
        {
            const bool vertexInput = (use.Scope.Stages & k_VertexInputStages) != rhi::PipelineStage::None;
            return vertexInput || IsFrameTargetRow(data, use.Resource);
        };

        const std::span<const PassUse> uses{ data.Uses };
        return std::ranges::any_of(uses.subspan(pass.FirstUse, pass.UseCount), graphicsUse);
    }

}

}
