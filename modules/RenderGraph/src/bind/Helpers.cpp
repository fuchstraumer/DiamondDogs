#include "bind/Helpers.hpp"
#include "LoomFrame.hpp"
#include "PassStatements.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestLayout.hpp"
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace loom::bind
{

    std::string BindingNameOf(const lodestone::manifest::ResolvedResource& resource)
    {
        const std::string_view scope = lodestone::manifest::StripEntryPointScope(resource.ScopeName());

        if (scope.empty())
        {
            return std::string{ resource.Name() };
        }

        return std::format("{}.{}", scope, resource.Name());
    }

    namespace
    {
        void ReadTag(std::string_view tag, bool& seen_same_as, bool& seen_access, BindingTags& out)
        {
            constexpr std::string_view k_SameAs{ "SameAs" };
            constexpr std::string_view k_Access{ "Access" };

            const size_t colon = tag.find(':');
            const std::string_view name = tag.substr(0u, colon);
            const std::string_view value = colon == std::string_view::npos ? std::string_view{} : tag.substr(colon + 1u);

            if (name == k_SameAs)
            {
                if (seen_same_as || value.empty())
                {
                    out.Bad = out.Bad.empty() ? tag : out.Bad;
                    return;
                }

                seen_same_as = true;
                out.SameAsRoot = value;
                return;
            }

            if (name == k_Access)
            {
                const bool readOnly = value == "ReadOnly";
                const bool writeOnly = value == "WriteOnly";

                if (seen_access || (!readOnly && !writeOnly))
                {
                    out.Bad = out.Bad.empty() ? tag : out.Bad;
                    return;
                }

                seen_access = true;
                out.Access = readOnly ? BindNarrowing::ReadOnly : BindNarrowing::WriteOnly;
                return;
            }

            if (colon == std::string_view::npos)
            {
                return;
            }

            out.Unknown = out.Unknown.empty() ? tag : out.Unknown;
        }
    }

    void ParseTag(std::string_view tag, BindingTags& out)
    {
        bool seenSameAs = !out.SameAsRoot.empty();
        bool seenAccess = out.Access != BindNarrowing::Reflected;
        ReadTag(tag, seenSameAs, seenAccess, out);
    }

    BindingTags ParseBindingTags(const lodestone::manifest::ResolvedResource& resource)
    {
        BindingTags tags{};

        for (uint32_t tagIndex = 0u; tagIndex < resource.TagCount(); ++tagIndex)
        {
            ParseTag(resource.Tag(tagIndex), tags);
        }

        return tags;
    }

    std::string_view SameAsRootOf(const lodestone::manifest::ResolvedResource& resource)
    {
        return ParseBindingTags(resource).SameAsRoot;
    }

    ResourceAccess ToResourceAccess(lodestone::ResourceAccess access)
    {
        switch (access)
        {
        case lodestone::ResourceAccess::ReadOnly:
            return ResourceAccess::Read;
        case lodestone::ResourceAccess::WriteOnly:
            return ResourceAccess::Write;
        case lodestone::ResourceAccess::ReadWrite:
            [[fallthrough]];
        case lodestone::ResourceAccess::RasterizerOrdered:
            [[fallthrough]];
        case lodestone::ResourceAccess::Append:
            [[fallthrough]];
        case lodestone::ResourceAccess::Consume:
            return ResourceAccess::ReadWrite;
        case lodestone::ResourceAccess::Feedback:
            return ResourceAccess::Write;
        case lodestone::ResourceAccess::Invalid:
            // uniform buffers and samplers: the shader only reads them
            return ResourceAccess::Read;
        }

        return ResourceAccess::Read;
    }

    ResourceAccess NarrowedAccess(ResourceAccess reflected, BindNarrowing narrowing)
    {
        switch (narrowing)
        {
        case BindNarrowing::ReadOnly:
            return ResourceAccess::Read;
        case BindNarrowing::WriteOnly:
            return ResourceAccess::Write;
        case BindNarrowing::Reflected:
            [[fallthrough]];
        case BindNarrowing::Invalid:
            break;
        }

        return reflected;
    }

    BindNarrowing EffectiveNarrowing(BindNarrowing bind_narrowing, const lodestone::manifest::ResolvedResource& resource)
    {
        if (bind_narrowing != BindNarrowing::Reflected)
        {
            return bind_narrowing;
        }

        return ParseBindingTags(resource).Access;
    }

    bool KeyFitsBinding(ResourceKind kind, lodestone::BindingKind binding_kind)
    {
        switch (binding_kind)
        {
        case lodestone::BindingKind::UniformBuffer:
            [[fallthrough]];
        case lodestone::BindingKind::ParameterBlock:
            [[fallthrough]];
        case lodestone::BindingKind::StorageBuffer:
            [[fallthrough]];
        case lodestone::BindingKind::TexelBuffer:
            return kind == ResourceKind::Buffer;
        case lodestone::BindingKind::Texture:
            [[fallthrough]];
        case lodestone::BindingKind::StorageTexture:
            [[fallthrough]];
        case lodestone::BindingKind::InputRenderTarget:
            return kind == ResourceKind::Image;
        case lodestone::BindingKind::Sampler:
            return kind == ResourceKind::Sampler;
        case lodestone::BindingKind::CombinedTextureSampler:
            [[fallthrough]];
        case lodestone::BindingKind::InlineUniform:
            [[fallthrough]];
        case lodestone::BindingKind::RayTracingAccelerationStructure:
            [[fallthrough]];
        case lodestone::BindingKind::PushConstant:
            [[fallthrough]];
        case lodestone::BindingKind::Invalid:
            // no Loom key names one of these yet
            break;
        }

        return false;
    }

    bool IsLoomFrameBinding(const lodestone::manifest::ResolvedResource& resource)
    {
        return resource.Kind() == lodestone::BindingKind::UniformBuffer && resource.MatchesQualifiedName(k_LoomFrameBindingName);
    }

}
