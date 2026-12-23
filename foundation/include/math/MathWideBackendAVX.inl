#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
    // so that clangd can parse this file by itself
    #include "math/MathWide.hpp"
#endif

namespace math
{

DD_MATH_FORCEINLINE VectorMask8::VectorMask8() noexcept : data{ _mm256_setzero_ps() } {}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::LoadBytes(const uint8_t* ptr) noexcept
{
    const __m256i lanes = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr)));
    return VectorMask8{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(lanes, _mm256_setzero_si256())) };
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator&(VectorMask8 rhs) const noexcept
{
    return VectorMask8{ _mm256_and_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator|(VectorMask8 rhs) const noexcept
{
    return VectorMask8{ _mm256_or_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMask8 VectorMask8::operator~() const noexcept
{
    return VectorMask8{ _mm256_xor_ps(data, _mm256_castsi256_ps(_mm256_set1_epi32(-1))) };
}

DD_MATH_FORCEINLINE VectorMask8& VectorMask8::operator&=(VectorMask8 rhs) noexcept
{
    data = _mm256_and_ps(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE VectorMask8& VectorMask8::operator|=(VectorMask8 rhs) noexcept
{
    data = _mm256_or_ps(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE uint32_t VectorMask8::LaneBits() const noexcept
{
    return static_cast<uint32_t>(_mm256_movemask_ps(data));
}

DD_MATH_FORCEINLINE IntVector8::IntVector8() noexcept : data{ _mm256_setzero_si256() } {}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Zero() noexcept
{
    return IntVector8{ _mm256_setzero_si256() };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Replicate(int32_t scalar) noexcept
{
    return IntVector8{ _mm256_set1_epi32(scalar) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Load(const int32_t* ptr) noexcept
{
    return IntVector8{ _mm256_loadu_si256(reinterpret_cast<const __m256i*>(ptr)) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::LoadBytes(const uint8_t* ptr) noexcept
{
    return IntVector8{ _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr))) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Gather(const int32_t* base, IntVector8 index) noexcept
{
    return IntVector8{ _mm256_i32gather_epi32(base, index.data, 4) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Lookup(IntVector8 index) const noexcept
{
    return IntVector8{ _mm256_permutevar8x32_epi32(data, index.data) };
}

DD_MATH_FORCEINLINE void IntVector8::Store(int32_t* ptr) const noexcept
{
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(ptr), data);
}

DD_MATH_FORCEINLINE void IntVector8::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m256i lowBytes = _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                              0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m256i packed = _mm256_shuffle_epi8(data, lowBytes);
    const __m128i both = _mm_unpacklo_epi32(_mm256_castsi256_si128(packed), _mm256_extracti128_si256(packed, 1));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(ptr), both);
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator+(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_add_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator-(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_sub_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareEqual(IntVector8 other) const noexcept
{
    return VectorMask8{ _mm256_castsi256_ps(_mm256_cmpeq_epi32(data, other.data)) };
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareNotEqual(IntVector8 other) const noexcept
{
    return ~CompareEqual(other);
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareGreater(IntVector8 other) const noexcept
{
    return VectorMask8{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(data, other.data)) };
}

DD_MATH_FORCEINLINE FloatVector8::FloatVector8() noexcept : data{ _mm256_setzero_ps() } {}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Zero() noexcept
{
    return FloatVector8{ _mm256_setzero_ps() };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Replicate(float scalar) noexcept
{
    return FloatVector8{ _mm256_set1_ps(scalar) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Load(const float* ptr) noexcept
{
    return FloatVector8{ _mm256_loadu_ps(ptr) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Gather(const float* base, IntVector8 index) noexcept
{
    return FloatVector8{ _mm256_i32gather_ps(base, index.data, 4) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::FromInt(IntVector8 value) noexcept
{
    return FloatVector8{ _mm256_cvtepi32_ps(value.data) };
}

DD_MATH_FORCEINLINE void FloatVector8::Store(float* ptr) const noexcept
{
    _mm256_storeu_ps(ptr, data);
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator+(FloatVector8 rhs) const noexcept
{
    return FloatVector8{ _mm256_add_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator-(FloatVector8 rhs) const noexcept
{
    return FloatVector8{ _mm256_sub_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator*(FloatVector8 rhs) const noexcept
{
    return FloatVector8{ _mm256_mul_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator/(FloatVector8 rhs) const noexcept
{
    return FloatVector8{ _mm256_div_ps(data, rhs.data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::MultiplyAdd(FloatVector8 factor, FloatVector8 addend) const noexcept
{
    return FloatVector8{ _mm256_fmadd_ps(data, factor.data, addend.data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Sqrt() const noexcept
{
    return FloatVector8{ _mm256_sqrt_ps(data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Abs() const noexcept
{
    return FloatVector8{ _mm256_andnot_ps(_mm256_set1_ps(-0.0f), data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Truncate() const noexcept
{
    return FloatVector8{ _mm256_round_ps(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Min(FloatVector8 other) const noexcept
{
    // vminps returns its second operand on a tie
    return FloatVector8{ _mm256_min_ps(other.data, data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Max(FloatVector8 other) const noexcept
{
    // vmaxps returns its second operand on a tie
    return FloatVector8{ _mm256_max_ps(other.data, data) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareEqual(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_EQ_OQ) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareLess(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_LT_OQ) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareLessOrEqual(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_LE_OQ) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareGreater(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_GT_OQ) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareGreaterOrEqual(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_GE_OQ) };
}

DD_MATH_FORCEINLINE FloatVector8 Select(VectorMask8 mask, FloatVector8 when_clear, FloatVector8 when_set) noexcept
{
    return FloatVector8{ _mm256_blendv_ps(when_clear.data, when_set.data, mask.data) };
}

DD_MATH_FORCEINLINE IntVector8 Select(VectorMask8 mask, IntVector8 when_clear, IntVector8 when_set) noexcept
{
    const __m256 mixed = _mm256_blendv_ps(_mm256_castsi256_ps(when_clear.data), _mm256_castsi256_ps(when_set.data), mask.data);
    return IntVector8{ _mm256_castps_si256(mixed) };
}

} // namespace math
