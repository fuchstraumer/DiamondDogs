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

DD_MATH_FORCEINLINE void VectorMask8::StoreBytes(uint8_t* ptr) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[i] = data[i] ? 1u : 0u;
    }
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

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator*(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        const uint32_t product = static_cast<uint32_t>(data[i]) * static_cast<uint32_t>(rhs.data[i]);
        result.data[i] = static_cast<int32_t>(product);
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator&(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] & rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator|(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] | rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator^(IntVector8 rhs) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] ^ rhs.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator~() const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = ~data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftLeft(int32_t count) const noexcept
{
    const uint32_t shift = static_cast<uint32_t>(count);
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = (shift < 32u) ? static_cast<int32_t>(static_cast<uint32_t>(data[i]) << shift) : 0;
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftRight(int32_t count) const noexcept
{
    // a shift by 31 leaves only the sign, which is what a larger count gives
    const uint32_t shift = std::min(static_cast<uint32_t>(count), 31u);
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] >> shift;
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftRightLogical(int32_t count) const noexcept
{
    const uint32_t shift = static_cast<uint32_t>(count);
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = (shift < 32u) ? static_cast<int32_t>(static_cast<uint32_t>(data[i]) >> shift) : 0;
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Min(IntVector8 other) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::min(data[i], other.data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Max(IntVector8 other) const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::max(data[i], other.data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalSum() const noexcept
{
    uint32_t sum = 0u;

    for (size_t i = 0u; i < 8u; ++i)
    {
        sum += static_cast<uint32_t>(data[i]);
    }

    return static_cast<int32_t>(sum);
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalMin() const noexcept
{
    return std::ranges::min(data);
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalMax() const noexcept
{
    return std::ranges::max(data);
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareLess(IntVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] < other.data[i];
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

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator-() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = -data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Floor() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::floor(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::RoundHalfAway() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = std::round(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE IntVector8 FloatVector8::ToInt() const noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = static_cast<int32_t>(data[i]);
    }

    return result;
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareNotEqual(FloatVector8 other) const noexcept
{
    VectorMask8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = data[i] != other.data[i];
    }

    return result;
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalSum() const noexcept
{
    const float evens = (data[0] + data[4]) + (data[2] + data[6]);
    const float odds = (data[1] + data[5]) + (data[3] + data[7]);
    return evens + odds;
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalMin() const noexcept
{
    const float evens = std::min(std::min(data[0], data[4]), std::min(data[2], data[6]));
    const float odds = std::min(std::min(data[1], data[5]), std::min(data[3], data[7]));
    return std::min(evens, odds);
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalMax() const noexcept
{
    const float evens = std::max(std::max(data[0], data[4]), std::max(data[2], data[6]));
    const float odds = std::max(std::max(data[1], data[5]), std::max(data[3], data[7]));
    return std::max(evens, odds);
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Load(const Int32x8& value) noexcept
{
    return Load(value.values.data());
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::GatherBytes(const uint8_t* base, IntVector8 index) noexcept
{
    IntVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = base[index.data[i]];
    }

    return result;
}

DD_MATH_FORCEINLINE void IntVector8::Store(Int32x8& value) const noexcept
{
    value.values = data;
}

DD_MATH_FORCEINLINE void IntVector8::Scatter(int32_t* base, IntVector8 index) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        base[index.data[i]] = data[i];
    }
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Load(const Float32x8& value) noexcept
{
    return Load(value.values.data());
}

DD_MATH_FORCEINLINE void FloatVector8::Store(Float32x8& value) const noexcept
{
    value.values = data;
}

DD_MATH_FORCEINLINE void FloatVector8::Scatter(float* base, IntVector8 index) const noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        base[index.data[i]] = data[i];
    }
}

namespace detail
{
    // The bits that the AVX2 backend returns for a lane that is not positive and finite.
    inline float LogSpecial(float value) noexcept
    {
        if (std::isnan(value))
        {
            return std::bit_cast<float>(0x7FC00000u);
        }

        if (value == 0.0f)
        {
            return -std::numeric_limits<float>::infinity();
        }

        if (value < 0.0f)
        {
            return std::bit_cast<float>(0xFFC00000u);
        }

        return value;
    }

    inline bool IsPositiveFinite(float value) noexcept
    {
        return (value > 0.0f) && std::isfinite(value);
    }
}

inline FloatVector8 FloatVector8::Log2() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = detail::IsPositiveFinite(data[i]) ? std::log2(data[i]) : detail::LogSpecial(data[i]);
    }

    return result;
}

inline FloatVector8 FloatVector8::Log10() const noexcept
{
    FloatVector8 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.data[i] = detail::IsPositiveFinite(data[i]) ? std::log10(data[i]) : detail::LogSpecial(data[i]);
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

DD_MATH_FORCEINLINE FloatVector8x2 LoadInterleaved2(const float* ptr) noexcept
{
    FloatVector8x2 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.First.data[i] = ptr[(2u * i)];
        result.Second.data[i] = ptr[(2u * i) + 1u];
    }

    return result;
}

DD_MATH_FORCEINLINE FloatVector8x4 LoadInterleaved4(const float* ptr) noexcept
{
    FloatVector8x4 result;

    for (size_t i = 0u; i < 8u; ++i)
    {
        result.First.data[i] = ptr[(4u * i)];
        result.Second.data[i] = ptr[(4u * i) + 1u];
        result.Third.data[i] = ptr[(4u * i) + 2u];
        result.Fourth.data[i] = ptr[(4u * i) + 3u];
    }

    return result;
}

DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, FloatVector8 first, FloatVector8 second) noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[(2u * i)] = first.data[i];
        ptr[(2u * i) + 1u] = second.data[i];
    }
}

DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           FloatVector8 first,
                                           FloatVector8 second,
                                           FloatVector8 third,
                                           FloatVector8 fourth) noexcept
{
    for (size_t i = 0u; i < 8u; ++i)
    {
        ptr[(4u * i)] = first.data[i];
        ptr[(4u * i) + 1u] = second.data[i];
        ptr[(4u * i) + 2u] = third.data[i];
        ptr[(4u * i) + 3u] = fourth.data[i];
    }
}

inline FloatVector8 Lerp(FloatVector8 from, FloatVector8 to, FloatVector8 t) noexcept
{
    Float32x8 a;
    Float32x8 b;
    Float32x8 part;
    from.Store(a);
    to.Store(b);
    t.Store(part);

    for (size_t i = 0u; i < 8u; ++i)
    {
        a[i] = std::lerp(a[i], b[i], part[i]);
    }

    return FloatVector8::Load(a);
}

}
