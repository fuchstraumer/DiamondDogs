#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
    // so that clangd can parse this file by itself
    #include "math/MathWide.hpp"
#endif

namespace math
{

DD_MATH_FORCEINLINE VectorMask8::VectorMask8() noexcept : data{} {}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::LoadBytes(const uint8_t* ptr) noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = ptr[i] != 0u;
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator&(VectorMask8 rhs) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] && rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator|(VectorMask8 rhs) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] || rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator~() const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = !data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8& VectorMask8::operator&=(VectorMask8 rhs) noexcept
{
    *this = *this & rhs;
    return *this;
}

DD_MATH_FORCEINLINE VectorMask8& VectorMask8::operator|=(VectorMask8 rhs) noexcept
{
    *this = *this | rhs;
    return *this;
}

DD_MATH_FORCEINLINE uint32_t VectorMask8::LaneBits() const noexcept
{
    uint32_t bits = 0u;

    for (size_t i = 0u; i < 8u; ++i)
    {
        bits |= data[i] ? (1u << i) : 0u;
    }

    return bits;
}

DD_MATH_FORCEINLINE IntVector8::IntVector8() noexcept : data{} {}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Zero() noexcept
{
    return IntVector8{};
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Replicate(int32_t scalar) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = scalar;
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Load(const int32_t* ptr) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = ptr[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::LoadBytes(const uint8_t* ptr) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = static_cast<int32_t>(ptr[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Gather(const int32_t* base, IntVector8 index) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = base[index.data[i]];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Lookup(IntVector8 index) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[static_cast<size_t>(index.data[i] & 7)];
    }

    return result;
}

DD_MATH_FORCEINLINE void IntVector8::Store(int32_t* ptr) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[i] = data[i];
    }
}

DD_MATH_FORCEINLINE void IntVector8::StoreBytes(uint8_t* ptr) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[i] = static_cast<uint8_t>(data[i]);
    }
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator+(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] + rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator-(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] - rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareEqual(IntVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] == other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareNotEqual(IntVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] != other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareGreater(IntVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] > other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8::FloatVector8() noexcept : data{} {}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Zero() noexcept
{
    return FloatVector8{};
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Replicate(float scalar) noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = scalar;
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Load(const float* ptr) noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = ptr[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Gather(const float* base, IntVector8 index) noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = base[index.data[i]];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::FromInt(IntVector8 value) noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = static_cast<float>(value.data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE void FloatVector8::Store(float* ptr) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[i] = data[i];
    }
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator+(FloatVector8 rhs) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] + rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator-(FloatVector8 rhs) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] - rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator*(FloatVector8 rhs) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] * rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator/(FloatVector8 rhs) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] / rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::MultiplyAdd(FloatVector8 factor, FloatVector8 addend) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::fma(data[i], factor.data[i], addend.data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Sqrt() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::sqrt(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Abs() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::abs(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Truncate() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::trunc(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Min(FloatVector8 other) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = (other.data[i] < data[i]) ? other.data[i] : data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Max(FloatVector8 other) const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = (data[i] < other.data[i]) ? other.data[i] : data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareEqual(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] == other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareLess(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] < other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareLessOrEqual(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] <= other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareGreater(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] > other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareGreaterOrEqual(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] >= other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 Select(VectorMask8 mask, FloatVector8 when_clear, FloatVector8 when_set) noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = mask.data[i] ? when_set.data[i] : when_clear.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 Select(VectorMask8 mask, IntVector8 when_clear, IntVector8 when_set) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = mask.data[i] ? when_set.data[i] : when_clear.data[i];
    }

    return result;
}

} // namespace math
