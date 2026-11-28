#pragma once
#ifndef DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
#define DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
#include "PassStatements.hpp"
#include "Records.hpp"
#include "ShaderLibraryTypes.hpp"
#include "ShaderManifestLayout.hpp"
#include <string_view>

// Helpers.cpp: the small conversions that more than one Bind step uses.
namespace loom::bind
{

    // The name that Bind("name", key) matches. Stub for Lodestone request C26: a shim in an entry point parameter
    // reflects as the shim's inner field ("data") in the scope "entryPointParams_<parameter>", so Loom takes the
    // parameter name from the scope.
    [[nodiscard]] std::string_view BindingNameOf(const lodestone::manifest::ResolvedResource& resource);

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

    // True when a key of `kind` can fill a binding of `binding_kind`.
    [[nodiscard]] bool KeyFitsBinding(ResourceKind kind, lodestone::BindingKind binding_kind);

    // A uniform block named k_LoomFrameBindingName: Loom binds it with no Bind statement (step 7, round 2 Q3). A binding
    // of that name and another kind is an ordinary binding, so an unbound one is LM302.
    [[nodiscard]] bool IsLoomFrameBinding(const lodestone::manifest::ResolvedResource& resource);

}

#endif // !DIAMOND_DOGS_LOOM_BIND_HELPERS_HPP
