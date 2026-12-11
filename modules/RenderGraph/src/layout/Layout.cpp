#include "LoomDeviceLimits.hpp"
#include "layout/LayoutContext.hpp"
#include "layout/LaidOutGraph.hpp"
#include "layout/Layout.hpp"
#include "layout/Attachments.hpp"
#include "layout/Diagnostics.hpp"
#include "layout/Dispatch.hpp"
#include "layout/Feedback.hpp"
#include "layout/Limits.hpp"
#include "bind/BoundGraph.hpp"
#include "freeze/FrozenGraph.hpp"
#include "resolve/ResolvedGraph.hpp"
#include "size/SizedGraph.hpp"
#include "LoomDiagnostic.hpp"
#include "Records.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestLayout.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Each pass in declaration order: its limits and its feedback loops, then its pipeline description and, for a
// dispatch, its group count. The image limits run once, over the resources.
namespace loom
{

namespace
{
    // What every pipeline names: the module, the variant by its suffix, and the entry points
    PipelineDescription DescribeShaders(const FrozenPass& pass, const ResolvedPass& resolved)
    {
        const lodestone::manifest::VariantView variant = *resolved.Environment->VariantByKey(resolved.Variant);

        return PipelineDescription
        {
            .Module = pass.Shader.ModuleName,
            .Variant = std::string{ variant.Suffix() },
            .EntryPoint = pass.Shader.EntryPoint,
            .FragmentEntryPoint = pass.Shader.FragmentEntryPoint,
            .TaskEntryPoint = pass.Shader.TaskEntryPoint,
            .Mesh = pass.Shader.Mesh,
        };
    }

    // DrawMeshTasks: the group counts against the first stage's limits, the task stage's when the draw has one. An
    // indirect form's counts come from the GPU, so the device checks those
    void CheckMeshGroupLimits(layout::LayoutContext& context, const FrozenPass& pass)
    {
        if (pass.Draw.Form != DrawForm::DrawMeshTasks)
        {
            return;
        }

        struct AxisLimit
        {
            std::string_view Name;
            uint32_t Limit{ 0u };
            int64_t Groups{ 0 };
        };

        const LayoutLimits& limits = context.Limits;
        const bool task = !pass.Shader.TaskEntryPoint.empty();
        const FrozenDraw& draw = pass.Draw;
        const int64_t total = int64_t{ draw.GroupCountX } * draw.GroupCountY * draw.GroupCountZ;

        const std::array<AxisLimit, 4u> taskAxes
        {
            AxisLimit{ "MaxTaskWorkGroupCountX", limits.MaxTaskWorkGroupCountX, draw.GroupCountX },
            AxisLimit{ "MaxTaskWorkGroupCountY", limits.MaxTaskWorkGroupCountY, draw.GroupCountY },
            AxisLimit{ "MaxTaskWorkGroupCountZ", limits.MaxTaskWorkGroupCountZ, draw.GroupCountZ },
            AxisLimit{ "MaxTaskWorkGroupTotalCount", limits.MaxTaskWorkGroupTotalCount, total },
        };

        const std::array<AxisLimit, 4u> meshAxes
        {
            AxisLimit{ "MaxMeshWorkGroupCountX", limits.MaxMeshWorkGroupCountX, draw.GroupCountX },
            AxisLimit{ "MaxMeshWorkGroupCountY", limits.MaxMeshWorkGroupCountY, draw.GroupCountY },
            AxisLimit{ "MaxMeshWorkGroupCountZ", limits.MaxMeshWorkGroupCountZ, draw.GroupCountZ },
            AxisLimit{ "MaxMeshWorkGroupTotalCount", limits.MaxMeshWorkGroupTotalCount, total },
        };

        for (const AxisLimit& axis : task ? taskAxes : meshAxes)
        {
            if (std::cmp_greater(axis.Groups, axis.Limit))
            {
                layout::ReportLimit(context, pass.Key, KeyRef{}, draw.Where, axis.Name, axis.Limit, axis.Groups);
            }
        }
    }

    // The fixed-function state of a draw: its depth target and its raster state. The colors come from
    // CheckAttachments.
    void DescribeDraw(const FrozenGraph& frozen, const FrozenPass& pass, PipelineDescription& description)
    {
        description.Raster = pass.Raster;
        description.DepthCompare = pass.Depth.Compare;
        description.DepthWrites = pass.Depth.Write;

        if (pass.Depth.Image.IsValid())
        {
            description.DepthFormat = ImageFormatOf(frozen, frozen.Resources[pass.Depth.Image.Value]);
        }
    }

    // Two passes with equal descriptions share one row
    int32_t PipelineIndexOf(std::vector<PipelineDescription>& pipelines, PipelineDescription&& description)
    {
        for (size_t index = 0u; index < pipelines.size(); ++index)
        {
            if (pipelines[index] == description)
            {
                return static_cast<int32_t>(index);
            }
        }

        pipelines.push_back(std::move(description));
        return static_cast<int32_t>(pipelines.size() - 1u);
    }

}

std::optional<LaidOutGraph> Layout(const FrozenGraph& frozen,
                                   const ResolvedGraph& resolved,
                                   const BoundGraph& bound,
                                   const SizedGraph& sized,
                                   const LayoutLimits& limits,
                                   DiagnosticSink& sink)
{
    const int32_t errorsBefore = sink.ErrorCount();
    layout::LayoutContext context
    {
        .Frozen = frozen,
        .Resolved = resolved,
        .Bound = bound,
        .Sized = sized,
        .Limits = limits,
        .Sink = sink,
    };

    LaidOutGraph result;
    result.Passes.resize(frozen.Passes.size());

    for (size_t passIndex = 0u; passIndex < frozen.Passes.size(); ++passIndex)
    {
        const FrozenPass& pass = frozen.Passes[passIndex];
        const ResolvedPass& resolvedPass = resolved.Passes[passIndex];

        layout::CheckPassLimits(context, static_cast<int32_t>(passIndex));
        layout::CheckFeedback(context, static_cast<int32_t>(passIndex));

        // a Record pass has no pipeline and no group count
        if (pass.Kind == PassKind::Record)
        {
            continue;
        }

        PipelineDescription description = DescribeShaders(pass, resolvedPass);

        if (pass.Kind == PassKind::Dispatch)
        {
            result.Passes[passIndex].Dispatch = layout::LayOutDispatch(context, pass, resolvedPass);
        }
        else
        {
            DescribeDraw(frozen, pass, description);
            description.Colors = layout::CheckAttachments(context, pass, resolvedPass);

            // a mesh stage has no vertex input to check (LM603)
            if (pass.Shader.Mesh)
            {
                CheckMeshGroupLimits(context, pass);
            }
            else
            {
                layout::CheckVertexInputs(context, pass, resolvedPass);
            }
        }

        result.Passes[passIndex].Pipeline = PipelineIndexOf(result.Pipelines, std::move(description));
    }

    layout::CheckImageLimits(context);

    if (sink.ErrorCount() != errorsBefore)
    {
        return std::nullopt;
    }

    return result;
}

}
