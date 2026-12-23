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

DD_MATH_FORCEINLINE void VectorMask8::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m256i ones = _mm256_srli_epi32(_mm256_castps_si256(data), 31);
    const __m128i words = _mm_packus_epi32(_mm256_castsi256_si128(ones), _mm256_extracti128_si256(ones, 1));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(ptr), _mm_packus_epi16(words, words));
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

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator*(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_mullo_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator&(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_and_si256(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator|(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_or_si256(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator^(IntVector8 rhs) const noexcept
{
    return IntVector8{ _mm256_xor_si256(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::operator~() const noexcept
{
    return IntVector8{ _mm256_xor_si256(data, _mm256_set1_epi32(-1)) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftLeft(int32_t count) const noexcept
{
    return IntVector8{ _mm256_sll_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftRight(int32_t count) const noexcept
{
    return IntVector8{ _mm256_sra_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::ShiftRightLogical(int32_t count) const noexcept
{
    return IntVector8{ _mm256_srl_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Min(IntVector8 other) const noexcept
{
    return IntVector8{ _mm256_min_epi32(data, other.data) };
}

DD_MATH_FORCEINLINE IntVector8 IntVector8::Max(IntVector8 other) const noexcept
{
    return IntVector8{ _mm256_max_epi32(data, other.data) };
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalSum() const noexcept
{
    const __m128i fours = _mm_add_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_add_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_add_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalMin() const noexcept
{
    const __m128i fours = _mm_min_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_min_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_min_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

DD_MATH_FORCEINLINE int32_t IntVector8::HorizontalMax() const noexcept
{
    const __m128i fours = _mm_max_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_max_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_max_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

DD_MATH_FORCEINLINE VectorMask8 IntVector8::CompareLess(IntVector8 other) const noexcept
{
    return VectorMask8{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(other.data, data)) };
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

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::operator-() const noexcept
{
    return FloatVector8{ _mm256_xor_ps(data, _mm256_set1_ps(-0.0f)) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::Floor() const noexcept
{
    return FloatVector8{ _mm256_floor_ps(data) };
}

DD_MATH_FORCEINLINE FloatVector8 FloatVector8::RoundHalfAway() const noexcept
{
    const __m256 signBit = _mm256_set1_ps(-0.0f);
    const __m256 whole = _mm256_round_ps(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC);
    const __m256 fraction = _mm256_andnot_ps(signBit, _mm256_sub_ps(data, whole));
    const __m256 goesAway = _mm256_cmp_ps(fraction, _mm256_set1_ps(0.5f), _CMP_GE_OQ);
    const __m256 signedOne = _mm256_or_ps(_mm256_and_ps(data, signBit), _mm256_set1_ps(1.0f));
    // a blend, because adding a zero to the other lanes would lose -0.0f
    return FloatVector8{ _mm256_blendv_ps(whole, _mm256_add_ps(whole, signedOne), goesAway) };
}

DD_MATH_FORCEINLINE IntVector8 FloatVector8::ToInt() const noexcept
{
    return IntVector8{ _mm256_cvttps_epi32(data) };
}

DD_MATH_FORCEINLINE VectorMask8 FloatVector8::CompareNotEqual(FloatVector8 other) const noexcept
{
    return VectorMask8{ _mm256_cmp_ps(data, other.data, _CMP_NEQ_UQ) };
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalSum() const noexcept
{
    const __m128 fours = _mm_add_ps(_mm256_castps256_ps128(data), _mm256_extractf128_ps(data, 1));
    const __m128 twos = _mm_add_ps(fours, _mm_movehl_ps(fours, fours));
    return _mm_cvtss_f32(_mm_add_ss(twos, _mm_movehdup_ps(twos)));
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalMin() const noexcept
{
    // the operands are reversed so that the first one wins a tie, as in Min()
    const __m128 fours = _mm_min_ps(_mm256_extractf128_ps(data, 1), _mm256_castps256_ps128(data));
    const __m128 twos = _mm_min_ps(_mm_movehl_ps(fours, fours), fours);
    return _mm_cvtss_f32(_mm_min_ss(_mm_movehdup_ps(twos), twos));
}

DD_MATH_FORCEINLINE float FloatVector8::HorizontalMax() const noexcept
{
    // the operands are reversed so that the first one wins a tie, as in Max()
    const __m128 fours = _mm_max_ps(_mm256_extractf128_ps(data, 1), _mm256_castps256_ps128(data));
    const __m128 twos = _mm_max_ps(_mm_movehl_ps(fours, fours), fours);
    return _mm_cvtss_f32(_mm_max_ss(_mm_movehdup_ps(twos), twos));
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

DD_MATH_FORCEINLINE FloatVector8x2 LoadInterleaved2(const float* ptr) noexcept
{
    const __m256 low = _mm256_loadu_ps(ptr);
    const __m256 high = _mm256_loadu_ps(ptr + 8);
    const __m256 firsts = _mm256_shuffle_ps(low, high, _MM_SHUFFLE(2, 0, 2, 0));
    const __m256 seconds = _mm256_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1));
    const __m256d first = _mm256_permute4x64_pd(_mm256_castps_pd(firsts), _MM_SHUFFLE(3, 1, 2, 0));
    const __m256d second = _mm256_permute4x64_pd(_mm256_castps_pd(seconds), _MM_SHUFFLE(3, 1, 2, 0));

    return FloatVector8x2
    {
        FloatVector8{ _mm256_castpd_ps(first) },
        FloatVector8{ _mm256_castpd_ps(second) },
    };
}

DD_MATH_FORCEINLINE FloatVector8x4 LoadInterleaved4(const float* ptr) noexcept
{
    // row i holds item i in its low half and item i + 4 in its high half
    const __m256 row0 = _mm256_loadu2_m128(ptr + 16, ptr);
    const __m256 row1 = _mm256_loadu2_m128(ptr + 20, ptr + 4);
    const __m256 row2 = _mm256_loadu2_m128(ptr + 24, ptr + 8);
    const __m256 row3 = _mm256_loadu2_m128(ptr + 28, ptr + 12);
    const __m256 ab01 = _mm256_unpacklo_ps(row0, row1);
    const __m256 cd01 = _mm256_unpackhi_ps(row0, row1);
    const __m256 ab23 = _mm256_unpacklo_ps(row2, row3);
    const __m256 cd23 = _mm256_unpackhi_ps(row2, row3);

    return FloatVector8x4
    {
        FloatVector8{ _mm256_shuffle_ps(ab01, ab23, _MM_SHUFFLE(1, 0, 1, 0)) },
        FloatVector8{ _mm256_shuffle_ps(ab01, ab23, _MM_SHUFFLE(3, 2, 3, 2)) },
        FloatVector8{ _mm256_shuffle_ps(cd01, cd23, _MM_SHUFFLE(1, 0, 1, 0)) },
        FloatVector8{ _mm256_shuffle_ps(cd01, cd23, _MM_SHUFFLE(3, 2, 3, 2)) },
    };
}

DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, FloatVector8 first, FloatVector8 second) noexcept
{
    const __m256 low = _mm256_unpacklo_ps(first.data, second.data);
    const __m256 high = _mm256_unpackhi_ps(first.data, second.data);
    _mm256_storeu_ps(ptr, _mm256_permute2f128_ps(low, high, 0x20));
    _mm256_storeu_ps(ptr + 8, _mm256_permute2f128_ps(low, high, 0x31));
}

DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           FloatVector8 first,
                                           FloatVector8 second,
                                           FloatVector8 third,
                                           FloatVector8 fourth) noexcept
{
    const __m256 ab01 = _mm256_unpacklo_ps(first.data, second.data);
    const __m256 ab23 = _mm256_unpackhi_ps(first.data, second.data);
    const __m256 cd01 = _mm256_unpacklo_ps(third.data, fourth.data);
    const __m256 cd23 = _mm256_unpackhi_ps(third.data, fourth.data);
    const __m256 row0 = _mm256_shuffle_ps(ab01, cd01, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row1 = _mm256_shuffle_ps(ab01, cd01, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 row2 = _mm256_shuffle_ps(ab23, cd23, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row3 = _mm256_shuffle_ps(ab23, cd23, _MM_SHUFFLE(3, 2, 3, 2));
    _mm256_storeu2_m128(ptr + 16, ptr, row0);
    _mm256_storeu2_m128(ptr + 20, ptr + 4, row1);
    _mm256_storeu2_m128(ptr + 24, ptr + 8, row2);
    _mm256_storeu2_m128(ptr + 28, ptr + 12, row3);
}

}
