#include "PassStatements.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestIndex.hpp"
#include "bind/AddressBlocks.hpp"
#include "bind/BindContext.hpp"
#include "bind/Slots.hpp"
#include "bind/Helpers.hpp"
#include "bind/Layout.hpp"
#include "bind/BoundGraph.hpp"
#include "Records.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "ShaderManifest.hpp"
#include "ShaderManifestLayout.hpp"
#include "freeze/FrozenGraph.hpp"
#include "resolve/ResolvedGraph.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <source_location>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// LM301: a Bind name is in no variant of the entry points. LM302: a binding of the selected variant has no Bind.
// LM303: a narrowing adds access. LM304: the key's kind does not fit the binding. LM307: a same-as binding and its root, bound
// to different keys in one pass. LM315: a Bind names a block of addresses.
namespace loom::bind
{

namespace
{
    Diagnostic MakeBindDiagnostic(DiagnosticCode code, const FrozenPass& pass, std::source_location where,
                                  std::string_view binding)
    {
        return Diagnostic
        {
            .Code = code,
            .Severity = DefaultSeverityOf(code),
            .Where = where,
            .Pass = pass.Key,
            .Binding = binding,
        };
    }

    DiagnosticValue AccessValue(std::string_view field_name, ResourceAccess access)
    {
        std::string_view text{ "Invalid" };

        switch (access)
        {
        case ResourceAccess::Read:
            text = "Read";
            break;
        case ResourceAccess::Write:
            text = "Write";
            break;
        case ResourceAccess::ReadWrite:
            text = "ReadWrite";
            break;
        case ResourceAccess::Invalid:
            break;
        }

        return DiagnosticValue{ .FieldName = field_name, .Kind = DiagnosticValueKind::Text, .Text = text };
    }

    // True when `narrowed` has an access bit that `reflected` lacks. Read is bit 0 and Write bit 1.
    bool AddsAccess(ResourceAccess narrowed, ResourceAccess reflected)
    {
        const uint8_t added = static_cast<uint8_t>(narrowed) & ~static_cast<uint8_t>(reflected);
        return added != 0u;
    }

    int32_t FindResource(const PassLayout& layout, std::string_view binding_name)
    {
        const auto hasName = [binding_name](const lodestone::manifest::MergedResource& merged)
        {
            return merged.Resource.MatchesQualifiedName(binding_name);
        };

        const auto found = std::ranges::find_if(layout.Resources, hasName);
        if (found == layout.Resources.end())
        {
            return k_NotInVariant;
        }

        return static_cast<int32_t>(found - layout.Resources.begin());
    }

    // The binding names of the pass's entry points in every variant of the environment. This runs only on the miss
    // path, so a name that some other variant has is told apart from a typo.
    std::vector<std::string> NamesInAnyVariant(const ResolvedPass& resolved)
    {
        namespace lsm = lodestone::manifest;
        const lsm::EnvironmentView& environment = *resolved.Environment;
        const uint32_t variantCount = static_cast<uint32_t>(environment.Variants().size());
        std::vector<std::string> names;

        for (uint32_t variantIndex = 0u; variantIndex < variantCount; ++variantIndex)
        {
            const lsm::VariantView variant = environment.VariantAt(variantIndex);

            for (const int32_t entryPoint : { resolved.EntryPoint, resolved.FragmentEntryPoint, resolved.TaskEntryPoint })
            {
                if (entryPoint == k_NoEntryPoint)
                {
                    continue;
                }

                for (const lsm::ResolvedResource resource : variant.EntryPoint(static_cast<uint32_t>(entryPoint)).Layout())
                {
                    names.push_back(BindingNameOf(resource));
                }
            }
        }

        std::ranges::sort(names);
        const auto repeated = std::ranges::unique(names);
        names.erase(repeated.begin(), repeated.end());
        return names;
    }

    // The name in `names` that a mistyped name probably means, as a view into `names`, or an empty view
    std::string_view NearestOf(std::string_view input, const std::vector<std::string>& names)
    {
        const std::vector<std::string_view> candidates(names.begin(), names.end());
        return lodestone::NearestName(input, candidates);
    }

    void ReportUnknownName(BindContext& context, const FrozenPass& pass, const FrozenBind& bind,
                           const std::vector<std::string>& names)
    {
        Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM301, pass, bind.Where, bind.BindingName);
        diag.Resource = context.Frozen.Resources[bind.Resource.Value].Key;
        diag.Suggestion = NearestOf(bind.BindingName, names);
        context.Sink.Report(diag);
    }

    // LM304 and LM303 for a bind whose binding is in the selected variant
    void CheckBindFits(BindContext& context, const FrozenPass& pass, const FrozenBind& bind,
                       const lodestone::manifest::ResolvedResource& resource)
    {
        const std::string name = BindingNameOf(resource);

        if (!KeyFitsBinding(bind.Kind, resource.Kind()))
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM304, pass, bind.Where, name);
            diag.Resource = context.Frozen.Resources[bind.Resource.Value].Key;
            context.Sink.Report(diag);
            return;
        }

        // an unbounded array (ArrayCount 0) is bindless, not a BindArray slot
        const bool arrayBinding = resource.ArrayCount() > 1u;
        const bool arrayFits = bind.Array ?
            resource.Kind() == lodestone::BindingKind::Texture && std::cmp_equal(bind.Elements.size(), resource.ArrayCount()) :
            !arrayBinding;

        if (!arrayFits)
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM312, pass, bind.Where, name);
            diag.Resource = context.Frozen.Resources[bind.Resource.Value].Key;
            context.Sink.Report(diag);
            return;
        }

        const ResourceAccess reflected = ToResourceAccess(resource.Access());
        const ResourceAccess narrowed = NarrowedAccess(reflected, EffectiveNarrowing(bind.Narrowing, resource));
        if (AddsAccess(narrowed, reflected))
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM303, pass, bind.Where, name);
            diag.Resource = context.Frozen.Resources[bind.Resource.Value].Key;
            diag.Expected = AccessValue("Access", reflected);
            diag.Actual = AccessValue("Access", narrowed);
            context.Sink.Report(diag);
        }
    }

}

namespace
{

    // The resource (or view) row of a key name, for a SameAs binding whose root is not bound in its pass.
    std::optional<FrozenBind> BindOfKeyName(const FrozenGraph& frozen, const FrozenBind& bind, std::string_view keyName)
    {
        const uint64_t hash = detail::HashArxSv(keyName);

        for (size_t index = 0u; index < frozen.Resources.size(); ++index)
        {
            if (frozen.Resources[index].Key.Hash != hash)
            {
                continue;
            }

            FrozenBind resolvedBind = bind;
            resolvedBind.Resource = ResourceIndex{ static_cast<int32_t>(index) };
            resolvedBind.Kind = frozen.Resources[index].Kind;
            resolvedBind.Deferred = false;
            resolvedBind.Source = BindSource::SameAsRootKey;
            return resolvedBind;
        }

        for (size_t index = 0u; index < frozen.Views.size(); ++index)
        {
            if (frozen.Views[index].Key.Hash != hash)
            {
                continue;
            }

            const ResourceIndex parent = frozen.Views[index].Parent;
            FrozenBind resolvedBind = bind;
            resolvedBind.Resource = parent;
            resolvedBind.Kind = frozen.Resources[parent.Value].Kind;
            resolvedBind.View = static_cast<int32_t>(index);
            resolvedBind.Deferred = false;
            resolvedBind.Source = BindSource::SameAsRootKey;
            return resolvedBind;
        }

        return std::nullopt;
    }

}

bool ResolveDeferredBinds(BindContext& context,
                          FrozenPass& pass,
                          const ResolvedPass& resolved,
                          const PassLayout& layout)
{
    std::vector<FrozenBind> kept;
    kept.reserve(pass.Binds.size());
    // filled on the first miss only
    std::vector<std::string> otherNames;
    bool valid = true;

    for (const FrozenBind& bind : pass.Binds)
    {
        const int32_t position = FindResource(layout, bind.BindingName);

        // the generated Bindings list names the blocks of addresses too, and Loom fills those
        if (bind.Source == BindSource::ByName && position != k_NotInVariant && StoresAddresses(layout, position))
        {
            continue;
        }

        if (!bind.Deferred)
        {
            kept.push_back(bind);
            continue;
        }

        if (position == k_NotInVariant)
        {
            if (otherNames.empty())
            {
                otherNames = NamesInAnyVariant(resolved);
            }

            // only in another variant (ep::SomeVariantsBindings): this variant does not read it
            const bool known = std::ranges::binary_search(otherNames, std::string_view{ bind.BindingName });

            if (!known && !IsBlockOfOtherProfile(resolved, bind.BindingName))
            {
                Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM301, pass, bind.Where, bind.BindingName);
                diag.Suggestion = NearestOf(bind.BindingName, otherNames);
                context.Sink.Report(diag);
                valid = false;
            }

            continue;
        }

        const std::string_view root = SameAsRootOf(layout.Resources[position].Resource);
        const auto bindsRoot = [root](const FrozenBind& other)
        {
            return !other.Deferred && !root.empty() && other.BindingName == root;
        };

        const auto rootBind = std::ranges::find_if(pass.Binds, bindsRoot);

        // the root is not bound in this pass: take the key BindByName would give the root, "<prefix><root>"
        if (rootBind == pass.Binds.end() && !root.empty())
        {
            const std::string_view prefix = std::string_view{ bind.DeferredKey }.substr(0u, bind.DeferredKey.size() - bind.BindingName.size());
            const std::string rootKey = std::string{ prefix } + std::string{ root };
            std::optional<FrozenBind> rootKeyBind = BindOfKeyName(context.Frozen, bind, rootKey);

            if (rootKeyBind)
            {
                kept.push_back(std::move(*rootKeyBind));
                continue;
            }

        }

        if (rootBind == pass.Binds.end())
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM103, pass, bind.Where, bind.BindingName);
            diag.Resource = KeyRef{ bind.DeferredKey, detail::HashArxSv(bind.DeferredKey) };
            diag.Severity = DiagnosticSeverity::Error;
            context.Sink.Report(diag);
            valid = false;
            continue;
        }

        FrozenBind resolvedBind = bind;
        resolvedBind.Resource = rootBind->Resource;
        resolvedBind.Kind = rootBind->Kind;
        resolvedBind.View = rootBind->View;
        resolvedBind.Deferred = false;
        resolvedBind.Source = BindSource::SameAsRootBind;
        kept.push_back(std::move(resolvedBind));
    }

    if (valid)
    {
        pass.Binds = std::move(kept);
    }

    return valid;
}

void CheckBindingTags(BindContext& context, const FrozenPass& pass, const PassLayout& layout)
{
    for (const lodestone::manifest::MergedResource& merged : layout.Resources)
    {
        const BindingTags tags = ParseBindingTags(merged.Resource);
        const std::string name = BindingNameOf(merged.Resource);

        if (!tags.Unknown.empty())
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM310, pass, pass.Shader.Where, name);
            diag.Actual = DiagnosticValue{ .FieldName = "Tag", .Kind = DiagnosticValueKind::Text, .Text = tags.Unknown };
            context.Sink.Report(diag);
        }

        if (!tags.Bad.empty())
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM311, pass, pass.Shader.Where, name);
            diag.Actual = DiagnosticValue{ .FieldName = "Tag", .Kind = DiagnosticValueKind::Text, .Text = tags.Bad };
            context.Sink.Report(diag);
        }

        // a SameAs root must be a real root, not another alias
        const int32_t rootPosition = tags.SameAsRoot.empty() ? k_NotInVariant : FindResource(layout, tags.SameAsRoot);
        const bool rootIsAlias = rootPosition != k_NotInVariant &&
                                 !SameAsRootOf(layout.Resources[rootPosition].Resource).empty();

        if (rootIsAlias)
        {
            Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM311, pass, pass.Shader.Where, name);
            diag.Actual = DiagnosticValue{ .FieldName = "Tag", .Kind = DiagnosticValueKind::Text, .Text = tags.SameAsRoot };
            context.Sink.Report(diag);
        }

    }

}

std::vector<int32_t> MatchBinds(BindContext& context,
                                const FrozenPass& pass,
                                const ResolvedPass& resolved,
                                const PassLayout& layout)
{
    std::vector<int32_t> matches(pass.Binds.size(), k_NotInVariant);
    // filled on the first miss only: most passes never need it
    std::vector<std::string> otherNames;

    for (size_t bindIndex = 0u; bindIndex < pass.Binds.size(); ++bindIndex)
    {
        const FrozenBind& bind = pass.Binds[bindIndex];
        const int32_t position = FindResource(layout, bind.BindingName);
        if (position != k_NotInVariant)
        {
            matches[bindIndex] = position;

            // LM313 already covers a mixed block
            if (layout.Blocks[position] == BlockKind::Address)
            {
                Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM315, pass, bind.Where, bind.BindingName);
                diag.Resource = context.Frozen.Resources[bind.Resource.Value].Key;
                context.Sink.Report(diag);
                continue;
            }

            CheckBindFits(context, pass, bind, layout.Resources[position].Resource);
            continue;
        }

        if (otherNames.empty())
        {
            otherNames = NamesInAnyVariant(resolved);
        }

        // in another variant: this variant does not read it, so the bind is skipped without a diagnostic
        if (std::ranges::binary_search(otherNames, std::string_view{ bind.BindingName }))
        {
            continue;
        }

        ReportUnknownName(context, pass, bind, otherNames);
    }

    return matches;
}

void CheckViews(BindContext& context,
                const FrozenPass& pass,
                const PassLayout& layout,
                const std::vector<int32_t>& matches)
{
    for (size_t bindIndex = 0u; bindIndex < matches.size(); ++bindIndex)
    {
        // a bind skipped for this variant names no binding here
        if (matches[bindIndex] == k_NotInVariant)
        {
            continue;
        }

        const std::string_view root = SameAsRootOf(layout.Resources[matches[bindIndex]].Resource);
        const int32_t rootPosition = root.empty() ? k_NotInVariant : FindResource(layout, root);
        const auto rootBind = std::ranges::find(matches, rootPosition);

        // a root that this pass does not read, or does not bind (already LM302), has no key to compare
        if (rootPosition == k_NotInVariant || rootBind == matches.end())
        {
            continue;
        }

        const FrozenBind& view = pass.Binds[bindIndex];
        const FrozenBind& rootBound = pass.Binds[static_cast<size_t>(rootBind - matches.begin())];

        if (view.Resource == rootBound.Resource)
        {
            continue;
        }

        Diagnostic diag = MakeBindDiagnostic(DiagnosticCode::LM307, pass, view.Where, view.BindingName);
        diag.OtherWhere = rootBound.Where;
        diag.Resource = context.Frozen.Resources[view.Resource.Value].Key;
        context.Sink.Report(diag);
    }
}

void CheckUnboundResources(BindContext& context,
                           const FrozenPass& pass,
                           const PassLayout& layout,
                           const std::vector<int32_t>& matches)
{
    // The constants uniform buffer is the graph's own: the backend writes it, so no Bind names it. A dispatch merges its
    // one instance, so the binding position in the instance's layout is the position in the merged resources.
    int32_t constantsPosition = k_NotInVariant;

    if (layout.Constants.has_value() && layout.Constants->Delivery() == lodestone::EntryPointConstantsDelivery::UniformBuffer)
    {
        constantsPosition = static_cast<int32_t>(layout.Constants->BindingPosition());
    }

    for (size_t position = 0u; position < layout.Resources.size(); ++position)
    {
        const bool bound = std::ranges::contains(matches, static_cast<int32_t>(position));
        const bool builtIn = IsLoomFrameBinding(layout.Resources[position].Resource) || StoresAddresses(layout, position);

        if (bound || builtIn || std::cmp_equal(position, constantsPosition))
        {
            continue;
        }

        const std::string name = BindingNameOf(layout.Resources[position].Resource);
        context.Sink.Report(MakeBindDiagnostic(DiagnosticCode::LM302, pass, pass.Shader.Where, name));
    }
}

}
