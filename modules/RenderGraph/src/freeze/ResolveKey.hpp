#pragma once
#ifndef DIAMOND_DOGS_LOOM_FREEZE_RESOLVE_KEY_HPP
#define DIAMOND_DOGS_LOOM_FREEZE_RESOLVE_KEY_HPP
#include "freeze/FreezeContext.hpp"
#include <cstdint>
#include <source_location>
#include <string_view>
#include <vector>

// The one lookup that every resolve walk ends in, and its typed wrappers (LM103, LM104, LM107).
namespace loom::freeze
{

    int32_t ResolveKey(FreezeContext& context, KeyRef key, KeyClass expected_kind, std::source_location where);

    ResourceIndex ResolveResource(FreezeContext& context, KeyRef key, KeyClass expected_kind,
                                  std::source_location where);

    AnchorIndex ResolveAnchor(FreezeContext& context, KeyRef key, std::source_location where);

    // The view that `key` names (FrozenGraph::Views), or -1 for a key that is not a view. Reports nothing: the
    // ResolveResource of the same key reports a missing key.
    int32_t ViewOfKey(const FreezeContext& context, KeyRef key);

    // An image for a statement that takes the whole image (a color or depth target, a recorder's image use): a view
    // there is LM118 for now, because only a bind or a DispatchThreadsOver carries the view to the backend.
    ResourceIndex ResolveWholeImage(FreezeContext& context, KeyRef key, std::source_location where);

}

#endif // !DIAMOND_DOGS_LOOM_FREEZE_RESOLVE_KEY_HPP
