#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
    // so that clangd can parse this file by itself
    #include "math/Batch.hpp"
#endif

namespace math
{

namespace detail
{
    [[nodiscard]] DD_MATH_FORCEINLINE v128_t LoadFourBytes(const uint8_t* ptr) noexcept
    {
        return wasm_u32x4_extend_low_u16x8(wasm_u16x8_extend_low_u8x16(wasm_v128_load32_zero(ptr)));
    }

    // Truncates each 32-bit lane to its low byte.
    DD_MATH_FORCEINLINE void StoreFourBytes(uint8_t* ptr, v128_t words) noexcept
    {
        const v128_t bytes =
            wasm_i8x16_shuffle(words, words, 0, 4, 8, 12, 0, 4, 8, 12, 0, 4, 8, 12, 0, 4, 8, 12);
        wasm_v128_store32_lane(ptr, bytes, 0);
    }

    // WASM has no gather: one load per lane.
    template <typename T>
    [[nodiscard]] DD_MATH_FORCEINLINE v128_t GatherWords(const T* base, v128_t index) noexcept
    {
        v128_t lanes = wasm_v128_load32_zero(base + wasm_i32x4_extract_lane(index, 0));
        lanes = wasm_v128_load32_lane(base + wasm_i32x4_extract_lane(index, 1), lanes, 1);
        lanes = wasm_v128_load32_lane(base + wasm_i32x4_extract_lane(index, 2), lanes, 2);
        return wasm_v128_load32_lane(base + wasm_i32x4_extract_lane(index, 3), lanes, 3);
    }

    [[nodiscard]] DD_MATH_FORCEINLINE std::array<v128_t, 4> Transpose4(v128_t row0,
                                                                       v128_t row1,
                                                                       v128_t row2,
                                                                       v128_t row3) noexcept
    {
        const v128_t ab01 = wasm_i32x4_shuffle(row0, row1, 0, 4, 1, 5);
        const v128_t cd01 = wasm_i32x4_shuffle(row0, row1, 2, 6, 3, 7);
        const v128_t ab23 = wasm_i32x4_shuffle(row2, row3, 0, 4, 1, 5);
        const v128_t cd23 = wasm_i32x4_shuffle(row2, row3, 2, 6, 3, 7);
        return std::array<v128_t, 4>
        {
            wasm_i32x4_shuffle(ab01, ab23, 0, 1, 4, 5),
            wasm_i32x4_shuffle(ab01, ab23, 2, 3, 6, 7),
            wasm_i32x4_shuffle(cd01, cd23, 0, 1, 4, 5),
            wasm_i32x4_shuffle(cd01, cd23, 2, 3, 6, 7),
        };
    }
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::AllSet() noexcept
{
    return BatchMask<4>{ wasm_i32x4_const_splat(-1) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::LoadBytes(const uint8_t* ptr) noexcept
{
    return BatchMask<4>{ wasm_i32x4_ne(detail::LoadFourBytes(ptr), wasm_i32x4_const_splat(0)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator&(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ wasm_v128_and(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator|(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ wasm_v128_or(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator^(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ wasm_v128_xor(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator~() const noexcept
{
    return BatchMask<4>{ wasm_v128_not(data) };
}

template <>
DD_MATH_FORCEINLINE uint32_t BatchMask<4>::LaneBits() const noexcept
{
    return wasm_i32x4_bitmask(data);
}

template <>
DD_MATH_FORCEINLINE void BatchMask<4>::StoreBytes(uint8_t* ptr) const noexcept
{
    detail::StoreFourBytes(ptr, wasm_u32x4_shr(data, 31));
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4>::Batch(int32_t x, int32_t y, int32_t z, int32_t w) noexcept :
    data{ wasm_i32x4_make(x, y, z, w) }
{
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Replicate(int32_t scalar) noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_splat(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Load(const int32_t* ptr) noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_load(ptr) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Gather(const int32_t* base,
                                                                Batch<int32_t, 4> index) noexcept
{
    return Batch<int32_t, 4>{ detail::GatherWords(base, index.Data()) };
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 4>::Store(int32_t* ptr) const noexcept
{
    wasm_v128_store(ptr, data);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator+(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_add(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator-(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_sub(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator*(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_mul(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4>::Batch(float x, float y, float z, float w) noexcept :
    data{ wasm_f32x4_make(x, y, z, w) }
{
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Replicate(float scalar) noexcept
{
    return Batch<float, 4>{ wasm_f32x4_splat(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Load(const float* ptr) noexcept
{
    return Batch<float, 4>{ wasm_v128_load(ptr) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Gather(const float* base,
                                                            Batch<int32_t, 4> index) noexcept
{
    return Batch<float, 4>{ detail::GatherWords(base, index.Data()) };
}

template <>
DD_MATH_FORCEINLINE void Batch<float, 4>::Store(float* ptr) const noexcept
{
    wasm_v128_store(ptr, data);
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator+(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_add(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator-(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_sub(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator*(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_mul(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Min(Batch<int32_t, 4> other) const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_min(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Min(Batch<float, 4> other) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_pmin(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Max(Batch<int32_t, 4> other) const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_max(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Max(Batch<float, 4> other) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_pmax(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareEqual(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_i32x4_eq(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareNotEqual(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_i32x4_ne(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareLess(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_i32x4_lt(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareGreater(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_i32x4_gt(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_eq(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareNotEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_ne(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareLess(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_lt(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareGreater(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_gt(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareLessOrEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_le(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareGreaterOrEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ wasm_f32x4_ge(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalSum() const noexcept
{
    const v128_t twos = wasm_i32x4_add(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_i32x4_extract_lane(wasm_i32x4_add(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalMin() const noexcept
{
    const v128_t twos = wasm_i32x4_min(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_i32x4_extract_lane(wasm_i32x4_min(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalMax() const noexcept
{
    const v128_t twos = wasm_i32x4_max(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_i32x4_extract_lane(wasm_i32x4_max(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalSum() const noexcept
{
    const v128_t twos = wasm_f32x4_add(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_f32x4_extract_lane(wasm_f32x4_add(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalMin() const noexcept
{
    const v128_t twos = wasm_f32x4_pmin(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_f32x4_extract_lane(wasm_f32x4_pmin(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalMax() const noexcept
{
    const v128_t twos = wasm_f32x4_pmax(data, wasm_i32x4_shuffle(data, data, 2, 3, 2, 3));
    return wasm_f32x4_extract_lane(wasm_f32x4_pmax(twos, wasm_i32x4_shuffle(twos, twos, 1, 1, 1, 1)), 0);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::LoadBytes(const uint8_t* ptr) noexcept
{
    return Batch<int32_t, 4>{ detail::LoadFourBytes(ptr) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::GatherBytes(const uint8_t* base,
                                                                     Batch<int32_t, 4> index) noexcept
{
    const v128_t at = index.data;
    return Batch<int32_t, 4>{ wasm_i32x4_make(base[wasm_i32x4_extract_lane(at, 0)],
                                              base[wasm_i32x4_extract_lane(at, 1)],
                                              base[wasm_i32x4_extract_lane(at, 2)],
                                              base[wasm_i32x4_extract_lane(at, 3)]) };
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 4>::StoreBytes(uint8_t* ptr) const noexcept
{
    detail::StoreFourBytes(ptr, data);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Lookup(Batch<int32_t, 4> index) const noexcept
{
    // the bytes of lane k are 4k to 4k + 3
    const v128_t low = wasm_v128_and(index.data, wasm_i32x4_const_splat(3));
    const v128_t bytes = wasm_i32x4_add(wasm_i32x4_mul(low, wasm_i32x4_const_splat(0x04040404)),
                                        wasm_i32x4_const_splat(0x03020100));
    return Batch<int32_t, 4>{ wasm_i8x16_swizzle(data, bytes) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator&(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_and(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator|(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_or(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator^(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_xor(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator~() const noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_not(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftLeft(int32_t count) const noexcept
{
    // WASM takes the count modulo 32
    const uint32_t bits = static_cast<uint32_t>(count);
    return Batch<int32_t, 4>{ (bits > 31u) ? wasm_i32x4_const_splat(0) : wasm_i32x4_shl(data, bits) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftRight(int32_t count) const noexcept
{
    const uint32_t bits = std::min(static_cast<uint32_t>(count), 31u);
    return Batch<int32_t, 4>{ wasm_i32x4_shr(data, bits) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftRightLogical(int32_t count) const noexcept
{
    // WASM takes the count modulo 32
    const uint32_t bits = static_cast<uint32_t>(count);
    return Batch<int32_t, 4>{ (bits > 31u) ? wasm_i32x4_const_splat(0) : wasm_u32x4_shr(data, bits) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::FromInt(Batch<int32_t, 4> value) noexcept
{
    return Batch<float, 4>{ wasm_f32x4_convert_i32x4(value.Data()) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<float, 4>::ToInt() const noexcept
{
    return Batch<int32_t, 4>{ wasm_i32x4_trunc_sat_f32x4(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator/(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_div(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator-() const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_neg(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::MultiplyAdd(Batch<float, 4> factor,
                                                                 Batch<float, 4> addend) const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_add(wasm_f32x4_mul(data, factor.data), addend.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Sqrt() const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_sqrt(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Abs() const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_abs(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Truncate() const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_trunc(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Floor() const noexcept
{
    return Batch<float, 4>{ wasm_f32x4_floor(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::RoundHalfAway() const noexcept
{
    const v128_t signBit = wasm_f32x4_const_splat(-0.0f);
    const v128_t whole = wasm_f32x4_trunc(data);
    const v128_t goesAway =
        wasm_f32x4_ge(wasm_f32x4_abs(wasm_f32x4_sub(data, whole)), wasm_f32x4_const_splat(0.5f));
    const v128_t signedOne = wasm_v128_or(wasm_v128_and(data, signBit), wasm_f32x4_const_splat(1.0f));
    // a select, because adding a zero to the other lanes would lose -0.0f
    return Batch<float, 4>{ wasm_v128_bitselect(wasm_f32x4_add(whole, signedOne), whole, goesAway) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Select(BatchMask<4> mask,
                                           Batch<float, 4> when_clear,
                                           Batch<float, 4> when_set) noexcept
{
    return Batch<float, 4>{ wasm_v128_bitselect(when_set.Data(), when_clear.Data(), mask.Data()) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Select(BatchMask<4> mask,
                                             Batch<int32_t, 4> when_clear,
                                             Batch<int32_t, 4> when_set) noexcept
{
    return Batch<int32_t, 4>{ wasm_v128_bitselect(when_set.Data(), when_clear.Data(), mask.Data()) };
}

namespace detail
{
    // The polynomial of XMVectorLog2 from DirectXMath, Copyright (c) Microsoft Corporation, MIT License. We
    // changed: a subnormal is scaled by 2^23 first, and each step rounds twice.
    inline constexpr std::array<float, 8> k_Log2Polynomial
    {
        -0.010578f,
        0.057148f,
        -0.145700f,
        0.248590f,
        -0.350295f,
        0.479384f,
        -0.721242f,
        1.442693f,
    };

    // log2 of each lane that is positive and finite. ApplyLogSpecials replaces the others.
    [[nodiscard]] inline Batch<float, 4> Log2Finite(Batch<float, 4> value) noexcept
    {
        using Floats = Batch<float, 4>;
        using Ints = Batch<int32_t, 4>;
        const Floats one = Floats::Replicate(1.0f);
        const BatchMask<4> isNormal = value.CompareGreaterOrEqual(Floats::Replicate(1.17549435e-38f));
        const Floats scaled = Select(isNormal, value * Floats::Replicate(8388608.0f), value);
        const Ints bias = Select(isNormal, Ints::Replicate(127 + 23), Ints::Replicate(127));
        const Ints bits{ scaled.Data() };
        const Floats exponent = Floats::FromInt((bits.ShiftRightLogical(23) & Ints::Replicate(0xFF)) - bias);
        const Ints mantissa = (bits & Ints::Replicate(0x007FFFFF)) | Ints{ one.Data() };
        const Floats y = Floats{ mantissa.Data() } - one;
        Floats result = Floats::Replicate(k_Log2Polynomial[0]);

        for (size_t i = 1u; i < k_Log2Polynomial.size(); ++i)
        {
            result = result.MultiplyAdd(y, Floats::Replicate(k_Log2Polynomial[i]));
        }

        return result.MultiplyAdd(y, exponent);
    }

    [[nodiscard]] inline Batch<float, 4> ApplyLogSpecials(Batch<float, 4> value, Batch<float, 4> log) noexcept
    {
        using Floats = Batch<float, 4>;
        const Floats zero = Floats::Zero();
        const Floats infinity{ wasm_i32x4_const_splat(0x7F800000) };
        const Floats positiveNaN{ wasm_i32x4_const_splat(0x7FC00000) };
        const Floats result = Select(value.CompareEqual(infinity), log, infinity);
        const Floats belowZero = Select(value.CompareLess(zero), result, -positiveNaN);
        const Floats atZero = Select(value.CompareEqual(zero), belowZero, -infinity);
        return Select(value.CompareNotEqual(value), atZero, positiveNaN);
    }
}

template <>
inline Batch<float, 4> Batch<float, 4>::Log2() const noexcept
{
    return detail::ApplyLogSpecials(*this, detail::Log2Finite(*this));
}

template <>
inline Batch<float, 4> Batch<float, 4>::Log10() const noexcept
{
    constexpr float k_Log10Of2 = 3.010299956e-1f;
    return detail::ApplyLogSpecials(*this, detail::Log2Finite(*this) * Replicate(k_Log10Of2));
}

template <>
DD_MATH_FORCEINLINE Interleaved2<4> LoadInterleaved2<4>(const float* ptr) noexcept
{
    const v128_t low = wasm_v128_load(ptr);
    const v128_t high = wasm_v128_load(ptr + 4);
    return Interleaved2<4>
    {
        Batch<float, 4>{ wasm_i32x4_shuffle(low, high, 0, 2, 4, 6) },
        Batch<float, 4>{ wasm_i32x4_shuffle(low, high, 1, 3, 5, 7) },
    };
}

template <>
DD_MATH_FORCEINLINE Interleaved4<4> LoadInterleaved4<4>(const float* ptr) noexcept
{
    const std::array<v128_t, 4> columns = detail::Transpose4(wasm_v128_load(ptr),
                                                             wasm_v128_load(ptr + 4),
                                                             wasm_v128_load(ptr + 8),
                                                             wasm_v128_load(ptr + 12));
    return Interleaved4<4>
    {
        Batch<float, 4>{ columns[0] },
        Batch<float, 4>{ columns[1] },
        Batch<float, 4>{ columns[2] },
        Batch<float, 4>{ columns[3] },
    };
}

template <>
DD_MATH_FORCEINLINE InterleavedInts4<4> LoadInterleaved4<4>(const int32_t* ptr) noexcept
{
    const std::array<v128_t, 4> columns = detail::Transpose4(wasm_v128_load(ptr),
                                                             wasm_v128_load(ptr + 4),
                                                             wasm_v128_load(ptr + 8),
                                                             wasm_v128_load(ptr + 12));
    return InterleavedInts4<4>
    {
        Batch<int32_t, 4>{ columns[0] },
        Batch<int32_t, 4>{ columns[1] },
        Batch<int32_t, 4>{ columns[2] },
        Batch<int32_t, 4>{ columns[3] },
    };
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, Batch<float, 4> first, Batch<float, 4> second) noexcept
{
    wasm_v128_store(ptr, wasm_i32x4_shuffle(first.Data(), second.Data(), 0, 4, 1, 5));
    wasm_v128_store(ptr + 4, wasm_i32x4_shuffle(first.Data(), second.Data(), 2, 6, 3, 7));
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           Batch<float, 4> first,
                                           Batch<float, 4> second,
                                           Batch<float, 4> third,
                                           Batch<float, 4> fourth) noexcept
{
    const std::array<v128_t, 4> rows =
        detail::Transpose4(first.Data(), second.Data(), third.Data(), fourth.Data());

    for (size_t i = 0u; i < rows.size(); ++i)
    {
        wasm_v128_store(ptr + (4u * i), rows[i]);
    }
}

}
