#include "DescriptorHandles.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "ResourceContext.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestFormat.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include <cstddef>
#include <cstdint>

namespace loom
{

namespace
{

    bool ReadsTable(const CompiledData& data, size_t pass_index);

    // The first resource that the pass reads through a handle in a block. Empty when its handles are all in buffers.
    KeyRef FirstHandledResource(const CompiledData& data, size_t pass_index);

}

RealizeError CheckDescriptorTable(const CompiledData& data, const RealizeInputs& inputs)
{
    const bool served = data.HeapLowering == lodestone::manifest::DescriptorHeapLowering::MutableDescriptor;
    RealizeError error = RealizeError::Invalid;

    for (size_t pass = 0u; pass < data.Passes.size(); ++pass)
    {
        if (!ReadsTable(data, pass))
        {
            continue;
        }

        if (!served)
        {
            return RealizeError::PlacementNotBound;
        }

        if (inputs.Resources.DescriptorTableEnabled())
        {
            continue;
        }

        const Diagnostic diag
        {
            .Code = DiagnosticCode::LM711,
            .Severity = DefaultSeverityOf(DiagnosticCode::LM711),
            .Where = data.Frozen.Passes[pass].Where,
            .Pass = data.Frozen.Passes[pass].Key,
            .Resource = FirstHandledResource(data, pass),
        };

        inputs.Sink.Report(diag);
        error = RealizeError::DescriptorTableUnavailable;
    }

    return error;
}

namespace
{

    bool ReadsTable(const CompiledData& data, size_t pass_index)
    {
        const int32_t pipeline = data.LaidOut.Passes[pass_index].Pipeline;
        return pipeline != k_NoPipeline && data.Pipelines[pipeline].ReadsDescriptorTable;
    }

    KeyRef FirstHandledResource(const CompiledData& data, size_t pass_index)
    {
        const BoundPass& bound = data.BoundPasses[pass_index];

        for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
        {
            const BindingSlot& slot = data.Slots[slotIndex];

            if (slot.Form == lodestone::PlacementKind::Handle)
            {
                return KeyOfRow(data, slot.Resource.Value);
            }
        }

        return KeyRef{};
    }

}

}
