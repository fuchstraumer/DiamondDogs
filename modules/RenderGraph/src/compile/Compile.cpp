#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "GraphBuilder.hpp"
#include "LoomDiagnostic.hpp"
#include "Records.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestDevice.hpp"
#include "ShaderManifestFormat.hpp"
#include "alias/Lifetimes.hpp"
#include "bind/BoundGraph.hpp"
#include "bind/Helpers.hpp"
#include "compile/ChoosePaths.hpp"
#include "compile/Handles.hpp"
#include "compile/Pipelines.hpp"
#include "compile/Uses.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "layout/LaidOutGraph.hpp"
#include "layout/Layout.hpp"
#include "order/Explain.hpp"
#include "order/OrderedGraph.hpp"
#include "resolve/ResolvedGraph.hpp"
#include "size/Size.hpp"
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

namespace loom
{

    std::optional<CompiledGraph> Compile(const GraphBuilder& builder, const CompileInputs& inputs, DiagnosticSink& sink)
    {
        const ResolveInputs resolveInputs
        {
            .Bundle = inputs.Bundle,
            .Supports = inputs.Supports,
            .SupportsUser = inputs.SupportsUser,
            .Limits = lodestone::manifest::DeviceLimits
            {
                .MaxWorkgroupMemoryBytes = inputs.ShaderLimits.MaxWorkgroupMemoryBytes,
                .MaxInvocationsPerWorkgroup = inputs.ShaderLimits.MaxInvocationsPerWorkgroup,
                .MaxWorkgroupSizeX = inputs.ShaderLimits.MaxWorkgroupSizeX,
                .MaxWorkgroupSizeY = inputs.ShaderLimits.MaxWorkgroupSizeY,
                .MaxWorkgroupSizeZ = inputs.ShaderLimits.MaxWorkgroupSizeZ,
                .MaxPushConstantBytes = inputs.ShaderLimits.MaxPushConstantBytes,
            },
        };

        // A graph with no path list compiles the builder's record as it is, with no copy
        const GraphRecord* record = &builder.Record();
        std::optional<ChosenGraph> chosen;

        if (!record->PathLists.empty())
        {
            chosen = ChoosePaths(*record, inputs.Capabilities, inputs.ForcedPaths, resolveInputs, sink);

            if (!chosen.has_value())
            {
                return std::nullopt;
            }

            record = &chosen->Record;
        }

        std::optional<FrozenGraph> frozen = Freeze(*record, sink);

        if (!frozen.has_value())
        {
            return std::nullopt;
        }

        const std::optional<ResolvedGraph> resolved = Resolve(*frozen, resolveInputs, sink);

        if (!resolved.has_value())
        {
            return std::nullopt;
        }

        std::optional<BoundGraph> bound = Bind(*frozen, *resolved, sink);

        if (!bound.has_value())
        {
            return std::nullopt;
        }

        if (chosen.has_value() && !CheckPathOutputs(*frozen, bound->Accesses, chosen->Choices, sink))
        {
            return std::nullopt;
        }

        std::optional<SizedGraph> sized = Size(*frozen, *bound, sink);

        if (!sized.has_value())
        {
            return std::nullopt;
        }

        std::optional<OrderedGraph> ordered = Order(*frozen, bound->Accesses, sink);

        if (!ordered.has_value())
        {
            return std::nullopt;
        }

        std::optional<LaidOutGraph> laidOut = Layout(*frozen, *resolved, *bound, *sized, inputs.Limits, sink);

        if (!laidOut.has_value())
        {
            return std::nullopt;
        }

        auto data = std::make_unique<CompiledData>();
        const lodestone::manifest::Profile& profile = inputs.Bundle.Profile();
        data->CodeFormat = profile.CodeFormat;
        data->HeapLowering = profile.HeapLowering;
        const bool hasTable = profile.HeapLowering != lodestone::manifest::DescriptorHeapLowering::None;
        data->DescriptorTableSet = hasTable ? static_cast<int32_t>(profile.DescriptorHeapSet) : -1;
        data->RuntimeNames = builder.Record().RuntimeNames;

        // the slot sources view into the bundle: keep only the reflected access
        data->SlotReflectedAccess.reserve(bound->Sources.size());

        for (const SlotSource& source : bound->Sources)
        {
            data->SlotReflectedAccess.push_back(bind::ToResourceAccess(source.Reflection.Access()));
        }

        data->Slots = std::move(bound->Slots);
        data->ArrayElements = std::move(bound->ArrayElements);
        data->BoundPasses = std::move(bound->Passes);
        data->Frozen = std::move(*frozen);
        data->Ordered = std::move(*ordered);
        data->Sized = std::move(*sized);
        data->LaidOut = std::move(*laidOut);

        // the pipelines read the resolved passes, which view into the bundle and into nothing that moved
        compile::CopyPipelines(*resolved, *data);
        compile::GatherFrameTargets(*data);
        compile::GatherCopies(*data);
        compile::GatherUses(*data);

        const int32_t errorsBefore = sink.ErrorCount();
        compile::CheckHandles(*data, bound->Sources, sink);

        if (sink.ErrorCount() != errorsBefore)
        {
            return std::nullopt;
        }

        compile::GatherParams(*data);
        compile::ComputeSpans(*data);
        compile::MarkUnusedRows(*data);
        data->AliasCandidates = FindAliasCandidates(*data);

        if (chosen.has_value())
        {
            data->PathChoices = std::move(chosen->Choices);
        }

        return CompiledGraph{ std::move(data) };
    }

    std::string ExplainOrder(const CompiledGraph& compiled)
    {
        const CompiledData& data = compiled.Data();
        return Explain(data.Frozen, data.Ordered);
    }

    foundation::content::JsonResult<std::string> ExplainOrderJson(const CompiledGraph& compiled,
                                                                 foundation::content::JsonStyle style)
    {
        const CompiledData& data = compiled.Data();
        return ExplainJson(data.Frozen, data.Ordered, style);
    }

}
