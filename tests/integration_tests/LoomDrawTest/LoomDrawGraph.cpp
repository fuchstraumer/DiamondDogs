#include "LoomDrawGraph.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "DeviceCapability.hpp"
#include "DeviceRequirements.hpp"
#include "DeviceStage.hpp"
#include "GraphBuilder.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PathListBuilder.hpp"
#include "PassStatements.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "ShaderBundle.hpp"
#include "ShaderProgram.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace
{
    using namespace loom_draw;

    constexpr bootstrap::Need k_Needs[]
    {
        bootstrap::Need
        {
            .Name = rhi::k_ShaderObjectFeature,
            .Kind = bootstrap::NeedKind::DeviceFeature,
            .Level = bootstrap::NeedLevel::Required,
        },
        // what loom::GatherDeviceNeeds returns for this graph: the higher path's capability, Wanted
        bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount, bootstrap::NeedLevel::Wanted),
    };
}

namespace loom_draw
{

    std::span<const bootstrap::Need> DeviceNeeds() noexcept
    {
        return k_Needs;
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    std::unique_ptr<loom::Graph> BuildAndRealize(const RealizeArguments& arguments)
    {
        return BuildAndRealize(arguments, &BuildDrawGraph);
    }

    std::unique_ptr<loom::Graph> BuildAndRealize(const RealizeArguments& arguments, void (*build)(loom::GraphBuilder&))
    {
        loom::GraphBuilder builder{ "LoomDraw.Graph", "LoomDraw.Shaders" };
        build(builder);

        const loom::CompileInputs inputs
        {
            .Bundle = arguments.Bundle,
            .Supports = arguments.Filter.Supports,
            .SupportsUser = arguments.Filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(arguments.Device),
            .Limits = loom::LayoutLimitsOf(arguments.Device),
            .Capabilities = arguments.Filter.Capabilities,
            .ForcedPaths = arguments.ForcedPaths,
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, arguments.Sink);

        if (!compiled.has_value())
        {
            std::cerr << "Compile failed\n";
            PrintDiagnostics(arguments.Sink);
            return nullptr;
        }

        std::cout << loom::ExplainPaths(*compiled);

        const loom::RealizeInputs realizeInputs
        {
            .Resources = arguments.Resources,
            .Device = arguments.Device,
            .FrameSlots = arguments.FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = arguments.Sink,
            .FrameTargets = arguments.Targets,
            .TargetSettleSeconds = arguments.TargetSettleSeconds,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

}
