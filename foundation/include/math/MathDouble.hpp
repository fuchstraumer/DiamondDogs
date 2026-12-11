#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
#include "math/MathStorage.hpp"
#include <cmath>

// Double-precision storage types, for positions at planet and solar-system scale. No SIMD backend: the math is per
// point and scalar. README.md ("Double precision") says when to use them.
namespace math
{

struct Double3
{
    constexpr Double3() noexcept : x(0.0), y(0.0), z(0.0) {}
    constexpr Double3(double x, double y, double z) noexcept : x(x), y(y), z(z) {}
    constexpr explicit Double3(const Float3& value) noexcept : x(value.x), y(value.y), z(value.z) {}

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return (&self.x)[index];
    }

    constexpr Double3 operator+(const Double3& rhs) const noexcept
    {
        return Double3(x + rhs.x, y + rhs.y, z + rhs.z);
    }

    constexpr Double3 operator-(const Double3& rhs) const noexcept
    {
        return Double3(x - rhs.x, y - rhs.y, z - rhs.z);
    }

    constexpr Double3 operator*(double scalar) const noexcept
    {
        return Double3(x * scalar, y * scalar, z * scalar);
    }

    constexpr Double3 operator/(double scalar) const noexcept
    {
        return Double3(x / scalar, y / scalar, z / scalar);
    }

    constexpr Double3 operator-() const noexcept
    {
        return Double3(-x, -y, -z);
    }

    constexpr Double3& operator+=(const Double3& rhs) noexcept
    {
        x += rhs.x;
        y += rhs.y;
        z += rhs.z;
        return *this;
    }

    constexpr Double3& operator-=(const Double3& rhs) noexcept
    {
        x -= rhs.x;
        y -= rhs.y;
        z -= rhs.z;
        return *this;
    }

    constexpr Double3& operator*=(double scalar) noexcept
    {
        x *= scalar;
        y *= scalar;
        z *= scalar;
        return *this;
    }

    constexpr bool operator==(const Double3& rhs) const noexcept = default;

    [[nodiscard]] constexpr double Dot(const Double3& other) const noexcept
    {
        return (x * other.x) + (y * other.y) + (z * other.z);
    }

    [[nodiscard]] constexpr Double3 Cross(const Double3& other) const noexcept
    {
        return Double3((y * other.z) - (z * other.y), (z * other.x) - (x * other.z), (x * other.y) - (y * other.x));
    }

    [[nodiscard]] constexpr double LengthSquared() const noexcept
    {
        return Dot(*this);
    }

    [[nodiscard]] double Length() const noexcept
    {
        return std::sqrt(LengthSquared());
    }

    // Returns zero for a zero vector
    [[nodiscard]] Double3 Normalized() const noexcept
    {
        const double length = Length();

        if (length == 0.0)
        {
            return Double3();
        }

        return *this / length;
    }

    // Rounds to float: use for results that are small (camera-relative offsets, unit directions)
    [[nodiscard]] constexpr Float3 ToFloat3() const noexcept
    {
        return Float3(static_cast<float>(x), static_cast<float>(y), static_cast<float>(z));
    }

    double x;
    double y;
    double z;
};

constexpr Double3 operator*(double scalar, const Double3& value) noexcept
{
    return value * scalar;
}

} // namespace math

#endif // !DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
