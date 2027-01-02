#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_REFLECT_FINITE_CHECK_HPP
#define DIAMOND_DOGS_FOUNDATION_REFLECT_FINITE_CHECK_HPP
#include "reflect/Describe.hpp"
#include "reflect/ValueTraits.hpp"
#include <bit>
#include <cmath>
#include <concepts>
#include <cstdint>
#include <tuple>
#include <type_traits>
#include <variant>

namespace foundation::reflect
{
namespace detail
{
    [[nodiscard]] constexpr bool IsFiniteScalar(float value) noexcept
    {
        if consteval
        {
            const uint32_t bits = std::bit_cast<uint32_t>(value);
            return (bits & 0x7F80'0000u) != 0x7F80'0000u;
        }

        return std::isfinite(value);
    }

    [[nodiscard]] constexpr bool IsFiniteScalar(double value) noexcept
    {
        if consteval
        {
            const uint64_t bits = std::bit_cast<uint64_t>(value);
            return (bits & 0x7FF0'0000'0000'0000ull) != 0x7FF0'0000'0000'0000ull;
        }

        return std::isfinite(value);
    }
} // namespace detail

/** @brief Returns true when every floating-point value reachable through Describe<T> is finite.
 *  Non-floating-point leaves (bool, integers, enums, strings) prune at compile time to true. */
template<typename T>
[[nodiscard]] constexpr bool AllFinite(const T& value) noexcept
{
    using Plain = std::remove_cvref_t<T>;

    if constexpr (FloatingPoint<Plain>)
    {
        return detail::IsFiniteScalar(value);
    }
    else if constexpr (std::same_as<Plain, bool> || FixedInt<Plain> || StringLike<Plain> || DescribedEnum<Plain>)
    {
        return true;
    }
    else if constexpr (Sequence<Plain>)
    {
        using Element = std::remove_cvref_t<typename Plain::value_type>;

        if constexpr (std::same_as<Element, bool> || FixedInt<Element> || StringLike<Element> ||
                      DescribedEnum<Element>)
        {
            return true;
        }
        else
        {
            for (const auto& element : value)
            {
                if (!AllFinite(element))
                {
                    return false;
                }
            }

            return true;
        }
    }
    else if constexpr (IsOptional<Plain>::value)
    {
        return !value.has_value() || AllFinite(*value);
    }
    else if constexpr (IsVariant<Plain>::value)
    {
        if (value.valueless_by_exception())
        {
            return true;
        }

        const auto checkAlternative = [](const auto& alternative) noexcept -> bool
        {
            return AllFinite(alternative);
        };
        return std::visit(checkAlternative, value);
    }
    else if constexpr (DescribedStruct<Plain>)
    {
        const auto checkFields = [&value](const auto&... field) noexcept -> bool
        {
            return (AllFinite(value.*(field.Pointer)) && ...);
        };
        return std::apply(checkFields, Describe<Plain>::Fields);
    }
    else
    {
        static_assert(k_AlwaysFalse<Plain>, "Type is not supported by foundation::reflect::AllFinite.");
        return false;
    }
}
} // namespace foundation::reflect

#endif // !DIAMOND_DOGS_FOUNDATION_REFLECT_FINITE_CHECK_HPP
