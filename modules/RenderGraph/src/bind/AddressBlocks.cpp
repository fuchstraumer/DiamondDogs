#include "bind/AddressBlocks.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestFormat.hpp"
#include "ShaderManifestLayout.hpp"
#include "bind/BindContext.hpp"
#include "bind/Helpers.hpp"
#include "bind/Layout.hpp"
#include "freeze/FrozenGraph.hpp"
#include "resolve/ResolvedGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace loom::bind
{

namespace
{
    namespace lsm = lodestone::manifest;

    bool SamePlacement(const lsm::PlacementPayload& lhs, const lsm::PlacementPayload& rhs);

    // A buffer device address or a descriptor handle
    bool IsStoredValue(const lsm::ResolvedResource& resource);

    bool IsStoredInUniformBuffer(const lsm::ResolvedResource& resource);

    // The byte offsets of every handle and address that the module stores in the uniform buffer at `container`. An
    // entry point sees only the values that it reads, so this looks at the whole variant.
    std::vector<uint32_t> StoredOffsets(const ResolvedPass& resolved, const lsm::PlacementPayload& container);

    // The first member that is not a stored value: plain data that nobody could write. Empty when there is none.
    std::optional<lsm::UniformMemberView> PlainMemberOf(const ResolvedPass& resolved, const lsm::ResolvedResource& block);

    // The name of a uniform buffer record, compared as ResolvedResource::MatchesQualifiedName does
    bool RecordHasName(const lsm::EnvironmentView& environment, const lsm::Binding& record, std::string_view binding_name);
}

std::vector<BlockKind> ClassifyBlocks(const ResolvedPass& resolved, std::span<const lsm::MergedResource> resources)
{
    std::vector<BlockKind> kinds;
    kinds.reserve(resources.size());

    for (const lsm::MergedResource& merged : resources)
    {
        const lsm::ResolvedResource& block = merged.Resource;

        const auto isStoredHere = [&block](const lsm::MergedResource& other)
        {
            return IsStoredInUniformBuffer(other.Resource) &&
                   SamePlacement(other.Resource.PlacementValue(), block.PlacementValue());
        };

        const bool uniform = block.Kind() == lodestone::BindingKind::UniformBuffer &&
                             block.Placement() == lodestone::PlacementKind::Bound;

        if (!uniform || std::ranges::none_of(resources, isStoredHere))
        {
            kinds.push_back(BlockKind::Ordinary);
            continue;
        }

        kinds.push_back(PlainMemberOf(resolved, block).has_value() ? BlockKind::Mixed : BlockKind::Address);
    }

    return kinds;
}

bool StoresAddresses(const PassLayout& layout, size_t position)
{
    return layout.Blocks[position] != BlockKind::Ordinary;
}

void CheckAddresses(BindContext& context, const FrozenPass& pass, const PassLayout& layout)
{
    for (size_t position = 0u; position < layout.Resources.size(); ++position)
    {
        const lsm::ResolvedResource& resource = layout.Resources[position].Resource;
        const bool pushed = IsStoredValue(resource) &&
                            resource.ValueContainer() == lodestone::StoredValueContainer::PushConstants;
        const bool mixed = layout.Blocks[position] == BlockKind::Mixed;

        if (!pushed && !mixed)
        {
            continue;
        }

        const DiagnosticCode code = mixed ? DiagnosticCode::LM313 : DiagnosticCode::LM314;
        const std::string name = BindingNameOf(resource);

        const Diagnostic diag
        {
            .Code = code,
            .Severity = DefaultSeverityOf(code),
            .Where = pass.Shader.Where,
            .Pass = pass.Key,
            .Binding = name,
        };

        context.Sink.Report(diag);
    }
}

bool IsBlockOfOtherProfile(const ResolvedPass& resolved, std::string_view binding_name)
{
    const lsm::EnvironmentView& selected = *resolved.Environment;
    const lsm::ModuleView& module = selected.Module();
    const lsm::BundleView& bundle = module.Bundle();
    const uint32_t profileCount = static_cast<uint32_t>(bundle.Profiles().size());

    for (uint32_t profile = 0u; profile < profileCount; ++profile)
    {
        if (profile == selected.ProfileIndex())
        {
            continue;
        }

        // a module that this profile did not cook has no environment
        const lsm::ManifestResult<lsm::EnvironmentView> environment = bundle.OpenEnvironment(profile, module.Index());

        if (!environment.has_value())
        {
            continue;
        }

        const auto isNamedBlock = [&environment, binding_name](const lsm::Binding& record)
        {
            return static_cast<lodestone::BindingKind>(record.Kind) == lodestone::BindingKind::UniformBuffer &&
                   RecordHasName(*environment, record, binding_name);
        };

        if (std::ranges::any_of(environment->Bindings(), isNamedBlock))
        {
            return true;
        }
    }

    return false;
}

namespace
{

    bool SamePlacement(const lsm::PlacementPayload& lhs, const lsm::PlacementPayload& rhs)
    {
        return lhs.Word0 == rhs.Word0 && lhs.Word1 == rhs.Word1;
    }

    bool IsStoredValue(const lsm::ResolvedResource& resource)
    {
        return resource.Placement() == lodestone::PlacementKind::Pointer ||
               resource.Placement() == lodestone::PlacementKind::Handle;
    }

    bool IsStoredInUniformBuffer(const lsm::ResolvedResource& resource)
    {
        return IsStoredValue(resource) && resource.ValueContainer() == lodestone::StoredValueContainer::UniformBuffer;
    }

    std::vector<uint32_t> StoredOffsets(const ResolvedPass& resolved, const lsm::PlacementPayload& container)
    {
        const lsm::EnvironmentView& environment = *resolved.Environment;
        // Resolve selected this key in this environment, so the variant exists
        const uint32_t variantIndex = *environment.FindVariant(resolved.Variant);
        const lsm::Variant& variant = environment.Variants()[variantIndex];
        std::vector<uint32_t> offsets;

        for (const uint32_t recordIndex : environment.ResourceList(variant.ResourceList))
        {
            const lsm::Binding& record = environment.BindingRecord(recordIndex);
            const auto storedIn = static_cast<lodestone::StoredValueContainer>(record.ValueContainer);

            if (storedIn == lodestone::StoredValueContainer::UniformBuffer && SamePlacement(record.Placement, container))
            {
                offsets.push_back(record.ValueOffset);
            }
        }

        return offsets;
    }

    std::optional<lsm::UniformMemberView> PlainMemberOf(const ResolvedPass& resolved, const lsm::ResolvedResource& block)
    {
        const std::vector<uint32_t> stored = StoredOffsets(resolved, block.PlacementValue());

        for (const lsm::UniformMemberView member : block.Members())
        {
            if (!std::ranges::contains(stored, member.Offset()))
            {
                return member;
            }
        }

        return std::nullopt;
    }

    bool RecordHasName(const lsm::EnvironmentView& environment, const lsm::Binding& record, std::string_view binding_name)
    {
        const std::string_view name = environment.String(record.NameString);
        const std::string_view scope = lsm::StripEntryPointScope(environment.String(record.ScopeString));

        if (scope.empty())
        {
            return name == binding_name;
        }

        return binding_name.size() == scope.size() + 1u + name.size() && binding_name.starts_with(scope) &&
               binding_name[scope.size()] == '.' && binding_name.ends_with(name);
    }

}

}
