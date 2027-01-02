#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_REFLECT_MATH_REFLECT_HPP
#define DIAMOND_DOGS_FOUNDATION_REFLECT_MATH_REFLECT_HPP
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include <string_view>
#include <tuple>

template<>
struct foundation::reflect::Describe<math::Float2>
{
    using T = math::Float2;

    static constexpr std::string_view Name{ "math.Float2" };
    static constexpr std::string_view Doc{ "Two-component single-precision vector." };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "x", &T::x },
        Field<T, float>{ "y", &T::y },
    };
};

template<>
struct foundation::reflect::Describe<math::Float3>
{
    using T = math::Float3;

    static constexpr std::string_view Name{ "math.Float3" };
    static constexpr std::string_view Doc{ "Three-component single-precision vector." };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "x", &T::x },
        Field<T, float>{ "y", &T::y },
        Field<T, float>{ "z", &T::z },
    };
};

template<>
struct foundation::reflect::Describe<math::Float4>
{
    using T = math::Float4;

    static constexpr std::string_view Name{ "math.Float4" };
    static constexpr std::string_view Doc{ "Four-component single-precision vector." };
    static constexpr std::tuple Fields
    {
        Field<T, float>{ "x", &T::x },
        Field<T, float>{ "y", &T::y },
        Field<T, float>{ "z", &T::z },
        Field<T, float>{ "w", &T::w },
    };
};

template<>
struct foundation::reflect::Describe<math::Double2>
{
    using T = math::Double2;

    static constexpr std::string_view Name{ "math.Double2" };
    static constexpr std::string_view Doc{ "Two-component double-precision vector." };
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "x", &T::x },
        Field<T, double>{ "y", &T::y },
    };
};

template<>
struct foundation::reflect::Describe<math::Double3>
{
    using T = math::Double3;

    static constexpr std::string_view Name{ "math.Double3" };
    static constexpr std::string_view Doc{ "Three-component double-precision vector." };
    static constexpr std::tuple Fields
    {
        Field<T, double>{ "x", &T::x },
        Field<T, double>{ "y", &T::y },
        Field<T, double>{ "z", &T::z },
    };
};

#endif // !DIAMOND_DOGS_FOUNDATION_REFLECT_MATH_REFLECT_HPP
