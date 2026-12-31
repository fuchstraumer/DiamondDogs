#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_REFLECT_BUILD_INPUT_HPP
#define DIAMOND_DOGS_FOUNDATION_REFLECT_BUILD_INPUT_HPP
#include "reflect/TypeInfo.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace foundation::reflect
{

namespace detail
{
    inline constexpr int32_t k_BuildInputMaxDepth = 32;

    constexpr bool ReachesNonBuildInput(const TypeInfo& type,
                                        std::array<const TypeInfo*, k_BuildInputMaxDepth>& stack,
                                        int32_t depth) noexcept
    {
        // too deep to check, so refuse it
        if (type.NotABuildInput || depth >= k_BuildInputMaxDepth)
        {
            return true;
        }

        // a type that contains itself: an outer call checks the rest of it
        for (int32_t index = 0; index < depth; ++index)
        {
            if (stack[static_cast<size_t>(index)] == &type)
            {
                return false;
            }
        }

        stack[static_cast<size_t>(depth)] = &type;

        const auto reachesOne = [&stack, depth](TypeInfoGetter getter)
        {
            return ReachesNonBuildInput(getter(), stack, depth + 1);
        };

        const bool elementReaches = type.Element != nullptr && reachesOne(type.Element);

        return elementReaches || std::ranges::any_of(type.Fields, reachesOne, &FieldInfo::Type) ||
               std::ranges::any_of(type.Alternatives, reachesOne);
    }
}

/** @brief Returns true when the type, or any type that it can contain, has `NotABuildInput = true` in its descriptor.
 *  This is used to refuse such types in recipe parameters at compile time. */
[[nodiscard]] constexpr bool ContainsNonBuildInput(const TypeInfo& type) noexcept
{
    std::array<const TypeInfo*, detail::k_BuildInputMaxDepth> stack{};

    return detail::ReachesNonBuildInput(type, stack, 0);
}

}

#endif // !DIAMOND_DOGS_FOUNDATION_REFLECT_BUILD_INPUT_HPP
