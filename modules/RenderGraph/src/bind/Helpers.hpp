#pragma once
#ifndef DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
#define DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
#include "PassStatements.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestLayout.hpp"
#include <string>
#include <string_view>

// Helpers.cpp: the small conversions that more than one Bind step uses.
namespace loom::bind
{

    // The name that Bind("name", key) matches, which is the constant in the generated host header: "block.field" for a
    // field of a parameter block or a binding group, and the plain name for every other binding. To compare a name, use
    // ResolvedResource::MatchesQualifiedName, which makes no string.
    [[nodiscard]] std::string BindingNameOf(const lodestone::manifest::ResolvedResource& resource);

    // What Loom reads from a binding's tags. Slang takes one string per attribute, and Lodestone splits it on spaces
    // (allowing only letters, digits and '_.:-'), so [ls_resource_tags("SameAs:CrustFlags Access:ReadOnly")] arrives
    // as two tags. A tag's name and value are split on ':'.
    struct BindingTags
    {
        std::string_view SameAsRoot;                            // empty for a root
        BindNarrowing Access{ BindNarrowing::Reflected };       // Access:ReadOnly or Access:WriteOnly
        std::string_view Unknown;                               // the first "name:value" tag Loom does not know (LM310)
        std::string_view Bad;                                   // the first repeated tag or bad value (LM311)
    };

    [[nodiscard]] BindingTags ParseBindingTags(const lodestone::manifest::ResolvedResource& resource);
    // Reads one tag into `out`, which may already hold the binding's earlier tags. A tag with no ':' is a label for
    // other readers, and Loom skips it: a tag on a group reaches every binding in the group. Public for the tests.
    void ParseTag(std::string_view tag, BindingTags& out);

    // The binding that `resource` is the same as, or empty when it is a root. A same-as binding is another typed
    // binding of the same key: an atomic buffer and a plain read-only binding of it, for example. Not a view: a view is
    // a key of its own that the graph declares. Stub for Lodestone request C27: the shader states it as the tag
    // "SameAs:<root binding name>".
    [[nodiscard]] std::string_view SameAsRootOf(const lodestone::manifest::ResolvedResource& resource);

    // Lodestone's reflected access as Order's access. A uniform buffer and a sampler reflect no access: both are
    // reads. Append, consume and rasterizer-ordered access read and write.
    [[nodiscard]] ResourceAccess ToResourceAccess(lodestone::ResourceAccess access);

    // The access that a narrowing leaves. No narrowing keeps the reflected access.
    [[nodiscard]] ResourceAccess NarrowedAccess(ResourceAccess reflected, BindNarrowing narrowing);

    // A Bind's AccessModifier wins; with none, the binding's Access tag; with neither, the reflected access.
    [[nodiscard]] BindNarrowing EffectiveNarrowing(BindNarrowing bind_narrowing,
                                                   const lodestone::manifest::ResolvedResource& resource);

    // True when a key of `kind` can fill a binding of `binding_kind`.
    [[nodiscard]] bool KeyFitsBinding(ResourceKind kind, lodestone::BindingKind binding_kind);

    // A uniform block named k_LoomFrameBindingName: Loom binds it with no Bind statement (step 7, round 2 Q3). A binding
    // of that name and another kind is an ordinary binding, so an unbound one is LM302.
    [[nodiscard]] bool IsLoomFrameBinding(const lodestone::manifest::ResolvedResource& resource);

}

#endif // !DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
