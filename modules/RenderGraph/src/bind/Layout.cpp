#include "bind/Layout.hpp"
#include "ShaderManifestFormat.hpp"
#include "ShaderLibraryTypes.hpp"
#include "bind/AddressBlocks.hpp"
#include "bind/BindContext.hpp"
#include "bind/Helpers.hpp"
#include "bind/BoundGraph.hpp"
#include "freeze/FrozenGraph.hpp"
#include "resolve/ResolvedGraph.hpp"
#include "Records.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestLayout.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

// One pass's pipeline: MergedLayoutView gives each resource once, with the mask of stages that read it. A dispatch
// merges its one compute instance, so a dispatch and a draw take the same path.
namespace loom::bind
{

namespace
{
    std::string DisagreeingBindingName(std::span<const lodestone::manifest::EntryPointInstanceView> instances,
                                       uint32_t record)
    {
        for (const lodestone::manifest::EntryPointInstanceView& instance : instances)
        {
            for (const lodestone::manifest::ResolvedResource resource : instance.Layout())
            {
                if (resource.Index() == record)
                {
                    return BindingNameOf(resource);
                }
            }
        }

        return {};
    }

}

    PassInstanceList PassInstances(const ResolvedPass& resolved)
    {
        namespace lsm = lodestone::manifest;
        PassInstanceList instances;

        // Resolve selected this key in this environment, so the variant exists
        const lsm::VariantView variant = *resolved.Environment->VariantByKey(resolved.Variant);
        instances.push_back(variant.EntryPoint(static_cast<uint32_t>(resolved.EntryPoint)));

        if (resolved.FragmentEntryPoint != k_NoEntryPoint)
        {
            instances.push_back(variant.EntryPoint(static_cast<uint32_t>(resolved.FragmentEntryPoint)));
        }

        // a mesh draw's task stage comes last, so the first instance stays the one whose workgroup the pass dispatches
        // with no task stage
        if (resolved.TaskEntryPoint != k_NoEntryPoint)
        {
            instances.push_back(variant.EntryPoint(static_cast<uint32_t>(resolved.TaskEntryPoint)));
        }

        return instances;
    }

    const lodestone::manifest::EntryPointInstanceView* FindUniformConstants(const PassInstanceList& instances)
    {
        const auto hasUniformConstants = [](const lodestone::manifest::EntryPointInstanceView& instance)
        {
            return instance.Constants().Delivery() == lodestone::EntryPointConstantsDelivery::UniformBuffer;
        };

        const auto found = std::ranges::find_if(instances, hasUniformConstants);
        return found == instances.end() ? nullptr : &*found;
    }

    std::optional<PassLayout> MergePassLayout(BindContext& context,
                                              const FrozenPass& pass,
                                              const ResolvedPass& resolved)
    {
        namespace lsm = lodestone::manifest;
        const bind::PassInstanceList instances = PassInstances(resolved);
        const lsm::ManifestResult<lsm::MergedLayoutView> merged = lsm::MergedLayoutView::Merge(instances);
        if (!merged.has_value())
        {
            // RecordIndex is the binding record that the stages disagree on
            const uint32_t record = merged.error().RecordIndex;
            const std::string bindingName = DisagreeingBindingName(instances, record);

            Diagnostic diag
            {
                .Code = DiagnosticCode::LM304,
                .Severity = DefaultSeverityOf(DiagnosticCode::LM304),
                .Where = pass.Shader.Where,
                .Pass = pass.Key,
                .Binding = bindingName,
            };

            context.Sink.Report(diag);
            return std::nullopt;
        }

        PassLayout layout;

        for (const lsm::MergedResource resource : *merged)
        {
            layout.Resources.push_back(resource);
        }

        layout.Blocks = ClassifyBlocks(resolved, layout.Resources);

        // SPIR-V delivers constants as one push constant range from offset 0 for every stage. A target that delivers
        // them in a uniform buffer gives each instance its own constants.
        const std::optional<lsm::MergedPushConstants> pushConstants = merged->PushConstants();
        if (pushConstants.has_value())
        {
            layout.Constants = pushConstants->Constants;
            return layout;
        }

        const lsm::EntryPointInstanceView* const instance = FindUniformConstants(instances);

        if (instance == nullptr)
        {
            return layout;
        }

        layout.Constants = instance->Constants();
        const lsm::ResolvedResource block = instance->Layout()[layout.Constants->BindingPosition()];

        const auto atSamePlace = [&block](const lsm::MergedResource& merged)
        {
            return merged.Resource.PlacementValue().Word0 == block.PlacementValue().Word0 &&
                   merged.Resource.PlacementValue().Word1 == block.PlacementValue().Word1;
        };

        const auto position = std::ranges::find_if(layout.Resources, atSamePlace);
        layout.ConstantsPosition = static_cast<int32_t>(position - layout.Resources.begin());
        return layout;
    }

}
