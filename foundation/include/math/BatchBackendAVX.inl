#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
    // so that clangd can parse this file by itself
    #include "math/Batch.hpp"
#endif

namespace math
{

namespace detail
{
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d WidenMask32(__m128i mask) noexcept
    {
        return _mm256_castsi256_pd(_mm256_cvtepi32_epi64(mask));
    }

    // Takes the upper half of each 64-bit lane, which has the sign bit that a blend reads.
    [[nodiscard]] DD_MATH_FORCEINLINE __m128i NarrowMask64(__m256d mask) noexcept
    {
        const __m128 low = _mm_castpd_ps(_mm256_castpd256_pd128(mask));
        const __m128 high = _mm_castpd_ps(_mm256_extractf128_pd(mask, 1));
        return _mm_castps_si128(_mm_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1)));
    }
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::LoadBytes(const uint8_t* ptr) noexcept
{
    const __m256i lanes = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr)));
    return BatchMask<8>{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(lanes, _mm256_setzero_si256())) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::operator&(BatchMask<8> rhs) const noexcept
{
    return BatchMask<8>{ _mm256_and_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::operator|(BatchMask<8> rhs) const noexcept
{
    return BatchMask<8>{ _mm256_or_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::operator~() const noexcept
{
    return BatchMask<8>{ _mm256_xor_ps(data, _mm256_castsi256_ps(_mm256_set1_epi32(-1))) };
}

template <>
DD_MATH_FORCEINLINE uint32_t BatchMask<8>::LaneBits() const noexcept
{
    return static_cast<uint32_t>(_mm256_movemask_ps(data));
}

template <>
DD_MATH_FORCEINLINE void BatchMask<8>::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m256i ones = _mm256_srli_epi32(_mm256_castps_si256(data), 31);
    const __m128i words = _mm_packus_epi32(_mm256_castsi256_si128(ones), _mm256_extracti128_si256(ones, 1));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(ptr), _mm_packus_epi16(words, words));
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::AllSet() noexcept
{
    return BatchMask<8>{ _mm256_castsi256_ps(_mm256_set1_epi32(-1)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> BatchMask<8>::operator^(BatchMask<8> rhs) const noexcept
{
    return BatchMask<8>{ _mm256_xor_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::AllSet() noexcept
{
    return BatchMask<4>{ _mm256_castsi256_pd(_mm256_set1_epi64x(-1)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator&(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ _mm256_and_pd(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator|(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ _mm256_or_pd(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator^(BatchMask<4> rhs) const noexcept
{
    return BatchMask<4>{ _mm256_xor_pd(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::operator~() const noexcept
{
    return BatchMask<4>{ _mm256_xor_pd(data, AllSet().data) };
}

template <>
DD_MATH_FORCEINLINE uint32_t BatchMask<4>::LaneBits() const noexcept
{
    return static_cast<uint32_t>(_mm256_movemask_pd(data));
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> BatchMask<4>::LoadBytes(const uint8_t* ptr) noexcept
{
    int32_t packed = 0;
    std::memcpy(&packed, ptr, sizeof(packed));
    const __m256i widened = _mm256_cvtepu8_epi64(_mm_cvtsi32_si128(packed));
    const __m256i isZero = _mm256_cmpeq_epi64(widened, _mm256_setzero_si256());
    return ~BatchMask<4>{ _mm256_castsi256_pd(isZero) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Replicate(int32_t scalar) noexcept
{
    return Batch<int32_t, 8>{ _mm256_set1_epi32(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Load(const int32_t* ptr) noexcept
{
    return Batch<int32_t, 8>{ _mm256_loadu_si256(reinterpret_cast<const __m256i*>(ptr)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::LoadBytes(const uint8_t* ptr) noexcept
{
    return Batch<int32_t, 8>{ _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(ptr))) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Gather(const int32_t* base,
                                                                Batch<int32_t, 8> index) noexcept
{
    return Batch<int32_t, 8>{ _mm256_i32gather_epi32(base, index.Data(), 4) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Lookup(Batch<int32_t, 8> index) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_permutevar8x32_epi32(data, index.Data()) };
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 8>::Store(int32_t* ptr) const noexcept
{
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(ptr), data);
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 8>::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m256i lowBytes = _mm256_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
                                              0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m256i packed = _mm256_shuffle_epi8(data, lowBytes);
    const __m128i both =
        _mm_unpacklo_epi32(_mm256_castsi256_si128(packed), _mm256_extracti128_si256(packed, 1));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(ptr), both);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator+(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_add_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator-(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_sub_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<int32_t, 8>::CompareEqual(Batch<int32_t, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_castsi256_ps(_mm256_cmpeq_epi32(data, other.data)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<int32_t, 8>::CompareNotEqual(Batch<int32_t, 8> other) const noexcept
{
    return ~CompareEqual(other);
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<int32_t, 8>::CompareGreater(Batch<int32_t, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(data, other.data)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator*(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_mullo_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator&(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_and_si256(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator|(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_or_si256(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator^(Batch<int32_t, 8> rhs) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_xor_si256(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::operator~() const noexcept
{
    return Batch<int32_t, 8>{ _mm256_xor_si256(data, _mm256_set1_epi32(-1)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::ShiftLeft(int32_t count) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_sll_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::ShiftRight(int32_t count) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_sra_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::ShiftRightLogical(int32_t count) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_srl_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Min(Batch<int32_t, 8> other) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_min_epi32(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::Max(Batch<int32_t, 8> other) const noexcept
{
    return Batch<int32_t, 8>{ _mm256_max_epi32(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 8>::HorizontalSum() const noexcept
{
    const __m128i fours = _mm_add_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_add_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_add_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 8>::HorizontalMin() const noexcept
{
    const __m128i fours = _mm_min_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_min_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_min_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 8>::HorizontalMax() const noexcept
{
    const __m128i fours = _mm_max_epi32(_mm256_castsi256_si128(data), _mm256_extracti128_si256(data, 1));
    const __m128i twos = _mm_max_epi32(fours, _mm_unpackhi_epi64(fours, fours));
    return _mm_cvtsi128_si32(_mm_max_epi32(twos, _mm_shuffle_epi32(twos, 1)));
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<int32_t, 8>::CompareLess(Batch<int32_t, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_castsi256_ps(_mm256_cmpgt_epi32(other.data, data)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<int32_t, 8>::GatherBytes(const uint8_t* base,
                                                                     Batch<int32_t, 8> index) noexcept
{
    // one load per lane, because a 4-byte gather can read past the end of the array
    StoredBatch<int32_t, 8> at;
    index.Store(at);
    __m128i bytes = _mm_cvtsi32_si128(base[at[0]]);
    bytes = _mm_insert_epi8(bytes, base[at[1]], 1);
    bytes = _mm_insert_epi8(bytes, base[at[2]], 2);
    bytes = _mm_insert_epi8(bytes, base[at[3]], 3);
    bytes = _mm_insert_epi8(bytes, base[at[4]], 4);
    bytes = _mm_insert_epi8(bytes, base[at[5]], 5);
    bytes = _mm_insert_epi8(bytes, base[at[6]], 6);
    bytes = _mm_insert_epi8(bytes, base[at[7]], 7);
    return Batch<int32_t, 8>{ _mm256_cvtepu8_epi32(bytes) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4>::Batch(int32_t x, int32_t y, int32_t z, int32_t w) noexcept
    : data{ _mm_setr_epi32(x, y, z, w) }
{
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Replicate(int32_t scalar) noexcept
{
    return Batch<int32_t, 4>{ _mm_set1_epi32(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Load(const int32_t* ptr) noexcept
{
    return Batch<int32_t, 4>{ _mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::LoadBytes(const uint8_t* ptr) noexcept
{
    int32_t packed = 0;
    std::memcpy(&packed, ptr, sizeof(packed));
    return Batch<int32_t, 4>{ _mm_cvtepu8_epi32(_mm_cvtsi32_si128(packed)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Gather(const int32_t* base,
                                                                Batch<int32_t, 4> index) noexcept
{
    return Batch<int32_t, 4>{ _mm_i32gather_epi32(base, index.Data(), 4) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::GatherBytes(const uint8_t* base,
                                                                     Batch<int32_t, 4> index) noexcept
{
    // one-byte loads: a 4-byte gather could read past the end of the table
    __m128i bytes = _mm_cvtsi32_si128(base[_mm_cvtsi128_si32(index.Data())]);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.Data(), 1)], 1);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.Data(), 2)], 2);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.Data(), 3)], 3);
    return Batch<int32_t, 4>{ bytes };
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 4>::Store(int32_t* ptr) const noexcept
{
    _mm_storeu_si128(reinterpret_cast<__m128i*>(ptr), data);
}

template <>
DD_MATH_FORCEINLINE void Batch<int32_t, 4>::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m128i lowBytes = _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const int32_t packed = _mm_cvtsi128_si32(_mm_shuffle_epi8(data, lowBytes));
    std::memcpy(ptr, &packed, sizeof(packed));
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator+(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_add_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator-(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_sub_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator*(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_mullo_epi32(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator&(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_and_si128(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator|(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_or_si128(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator^(Batch<int32_t, 4> rhs) const noexcept
{
    return Batch<int32_t, 4>{ _mm_xor_si128(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::operator~() const noexcept
{
    return Batch<int32_t, 4>{ _mm_xor_si128(data, _mm_set1_epi32(-1)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftLeft(int32_t count) const noexcept
{
    return Batch<int32_t, 4>{ _mm_sll_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftRight(int32_t count) const noexcept
{
    return Batch<int32_t, 4>{ _mm_sra_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::ShiftRightLogical(int32_t count) const noexcept
{
    return Batch<int32_t, 4>{ _mm_srl_epi32(data, _mm_cvtsi32_si128(count)) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Min(Batch<int32_t, 4> other) const noexcept
{
    return Batch<int32_t, 4>{ _mm_min_epi32(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Max(Batch<int32_t, 4> other) const noexcept
{
    return Batch<int32_t, 4>{ _mm_max_epi32(data, other.data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareEqual(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_cmpeq_epi32(data, other.data)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareNotEqual(Batch<int32_t, 4> other) const noexcept
{
    return ~CompareEqual(other);
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareGreater(Batch<int32_t, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_cmpgt_epi32(data, other.data)) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<int32_t, 4>::CompareLess(Batch<int32_t, 4> other) const noexcept
{
    return other.CompareGreater(*this);
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalSum() const noexcept
{
    const __m128i pairs = _mm_add_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_add_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalMin() const noexcept
{
    const __m128i pairs = _mm_min_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_min_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

template <>
DD_MATH_FORCEINLINE int32_t Batch<int32_t, 4>::HorizontalMax() const noexcept
{
    const __m128i pairs = _mm_max_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_max_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<int32_t, 4>::Lookup(Batch<int32_t, 4> index) const noexcept
{
    const __m128i low = _mm_and_si128(index.data, _mm_set1_epi32(3));
    return Batch<int32_t, 4>{ _mm_castps_si128(_mm_permutevar_ps(_mm_castsi128_ps(data), low)) };
}

template <>
DD_MATH_FORCEINLINE void BatchMask<4>::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m128i ones = _mm_srli_epi32(detail::NarrowMask64(data), 31);
    Batch<int32_t, 4>{ ones }.StoreBytes(ptr);
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Replicate(float scalar) noexcept
{
    return Batch<float, 8>{ _mm256_set1_ps(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Load(const float* ptr) noexcept
{
    return Batch<float, 8>{ _mm256_loadu_ps(ptr) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Gather(const float* base,
                                                            Batch<int32_t, 8> index) noexcept
{
    return Batch<float, 8>{ _mm256_i32gather_ps(base, index.Data(), 4) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::FromInt(Batch<int32_t, 8> value) noexcept
{
    return Batch<float, 8>{ _mm256_cvtepi32_ps(value.Data()) };
}

template <>
DD_MATH_FORCEINLINE void Batch<float, 8>::Store(float* ptr) const noexcept
{
    _mm256_storeu_ps(ptr, data);
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::operator+(Batch<float, 8> rhs) const noexcept
{
    return Batch<float, 8>{ _mm256_add_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::operator-(Batch<float, 8> rhs) const noexcept
{
    return Batch<float, 8>{ _mm256_sub_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::operator*(Batch<float, 8> rhs) const noexcept
{
    return Batch<float, 8>{ _mm256_mul_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::operator/(Batch<float, 8> rhs) const noexcept
{
    return Batch<float, 8>{ _mm256_div_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::MultiplyAdd(Batch<float, 8> factor,
                                                                 Batch<float, 8> addend) const noexcept
{
    return Batch<float, 8>{ _mm256_fmadd_ps(data, factor.data, addend.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Sqrt() const noexcept
{
    return Batch<float, 8>{ _mm256_sqrt_ps(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Abs() const noexcept
{
    return Batch<float, 8>{ _mm256_andnot_ps(_mm256_set1_ps(-0.0f), data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Truncate() const noexcept
{
    return Batch<float, 8>{ _mm256_round_ps(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Min(Batch<float, 8> other) const noexcept
{
    // vminps returns its second operand on a tie
    return Batch<float, 8>{ _mm256_min_ps(other.data, data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Max(Batch<float, 8> other) const noexcept
{
    // vmaxps returns its second operand on a tie
    return Batch<float, 8>{ _mm256_max_ps(other.data, data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareEqual(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_EQ_OQ) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareLess(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_LT_OQ) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareLessOrEqual(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_LE_OQ) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareGreater(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_GT_OQ) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareGreaterOrEqual(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_GE_OQ) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::operator-() const noexcept
{
    return Batch<float, 8>{ _mm256_xor_ps(data, _mm256_set1_ps(-0.0f)) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::Floor() const noexcept
{
    return Batch<float, 8>{ _mm256_floor_ps(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Batch<float, 8>::RoundHalfAway() const noexcept
{
    const __m256 signBit = _mm256_set1_ps(-0.0f);
    const __m256 whole = _mm256_round_ps(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC);
    const __m256 fraction = _mm256_andnot_ps(signBit, _mm256_sub_ps(data, whole));
    const __m256 goesAway = _mm256_cmp_ps(fraction, _mm256_set1_ps(0.5f), _CMP_GE_OQ);
    const __m256 signedOne = _mm256_or_ps(_mm256_and_ps(data, signBit), _mm256_set1_ps(1.0f));
    // a blend, because adding a zero to the other lanes would lose -0.0f
    return Batch<float, 8>{ _mm256_blendv_ps(whole, _mm256_add_ps(whole, signedOne), goesAway) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Batch<float, 8>::ToInt() const noexcept
{
    return Batch<int32_t, 8>{ _mm256_cvttps_epi32(data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<8> Batch<float, 8>::CompareNotEqual(Batch<float, 8> other) const noexcept
{
    return BatchMask<8>{ _mm256_cmp_ps(data, other.data, _CMP_NEQ_UQ) };
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 8>::HorizontalSum() const noexcept
{
    const __m128 fours = _mm_add_ps(_mm256_castps256_ps128(data), _mm256_extractf128_ps(data, 1));
    const __m128 twos = _mm_add_ps(fours, _mm_movehl_ps(fours, fours));
    return _mm_cvtss_f32(_mm_add_ss(twos, _mm_movehdup_ps(twos)));
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 8>::HorizontalMin() const noexcept
{
    // the operands are reversed so that the first one wins a tie, as in Min()
    const __m128 fours = _mm_min_ps(_mm256_extractf128_ps(data, 1), _mm256_castps256_ps128(data));
    const __m128 twos = _mm_min_ps(_mm_movehl_ps(fours, fours), fours);
    return _mm_cvtss_f32(_mm_min_ss(_mm_movehdup_ps(twos), twos));
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 8>::HorizontalMax() const noexcept
{
    // the operands are reversed so that the first one wins a tie, as in Max()
    const __m128 fours = _mm_max_ps(_mm256_extractf128_ps(data, 1), _mm256_castps256_ps128(data));
    const __m128 twos = _mm_max_ps(_mm_movehl_ps(fours, fours), fours);
    return _mm_cvtss_f32(_mm_max_ss(_mm_movehdup_ps(twos), twos));
}

namespace detail
{
    // Log2, Log10 and these helpers are XMVectorLog2 and XMVectorLog10 from DirectXMath, Copyright (c)
    // Microsoft Corporation, MIT License. We changed: eight lanes, and a float conversion finds the leading
    // bit.
    constexpr float k_DxLog2Poly0 = 1.442693f;
    constexpr float k_DxLog2Poly1 = -0.721242f;
    constexpr float k_DxLog2Poly2 = 0.479384f;
    constexpr float k_DxLog2Poly3 = -0.350295f;
    constexpr float k_DxLog2Poly4 = 0.248590f;
    constexpr float k_DxLog2Poly5 = -0.145700f;
    constexpr float k_DxLog2Poly6 = 0.057148f;
    constexpr float k_DxLog2Poly7 = -0.010578f;
    constexpr float k_DxLog10Of2 = 3.010299956e-1f;

    // log2 of each lane that is positive and finite. ApplyLogSpecials replaces the others.
    inline __m256 Log2Finite(__m256 value) noexcept
    {
        const __m256i bits = _mm256_castps_si256(value);
        const __m256i rawExponent = _mm256_and_si256(bits, _mm256_set1_epi32(0x7F800000));
        const __m256i trailing = _mm256_and_si256(bits, _mm256_set1_epi32(0x007FFFFF));
        const __m256i isSubnormal = _mm256_cmpeq_epi32(rawExponent, _mm256_setzero_si256());
        const __m256i exponentNormal =
            _mm256_sub_epi32(_mm256_srli_epi32(rawExponent, 23), _mm256_set1_epi32(127));

        // exact, because trailing is below 2^23
        const __m256i asFloat = _mm256_castps_si256(_mm256_cvtepi32_ps(trailing));
        const __m256i leading = _mm256_sub_epi32(_mm256_srli_epi32(asFloat, 23), _mm256_set1_epi32(127));
        const __m256i shift = _mm256_sub_epi32(_mm256_set1_epi32(23), leading);
        const __m256i exponentSubnormal = _mm256_sub_epi32(_mm256_set1_epi32(-126), shift);
        const __m256i shifted = _mm256_sllv_epi32(trailing, shift);
        const __m256i trailingSubnormal = _mm256_and_si256(shifted, _mm256_set1_epi32(0x007FFFFF));

        const __m256i exponent = _mm256_blendv_epi8(exponentNormal, exponentSubnormal, isSubnormal);
        const __m256i mantissa = _mm256_blendv_epi8(trailing, trailingSubnormal, isSubnormal);
        const __m256 one = _mm256_set1_ps(1.0f);
        const __m256 mantissaOne = _mm256_or_ps(one, _mm256_castsi256_ps(mantissa));
        const __m256 y = _mm256_sub_ps(mantissaOne, one);

        __m256 result = _mm256_fmadd_ps(_mm256_set1_ps(k_DxLog2Poly7), y, _mm256_set1_ps(k_DxLog2Poly6));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly5));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly4));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly3));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly2));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly1));
        result = _mm256_fmadd_ps(result, y, _mm256_set1_ps(k_DxLog2Poly0));
        return _mm256_fmadd_ps(result, y, _mm256_cvtepi32_ps(exponent));
    }

    inline __m256 ApplyLogSpecials(__m256 value, __m256 log) noexcept
    {
        const __m256i bits = _mm256_castps_si256(value);
        const __m256i zero = _mm256_setzero_si256();
        const __m256i infinity = _mm256_set1_epi32(0x7F800000);
        const __m256i magnitude = _mm256_and_si256(bits, _mm256_set1_epi32(0x7FFFFFFF));

        const __m256i isInfinite = _mm256_cmpeq_epi32(magnitude, infinity);
        const __m256i isZero = _mm256_cmpeq_epi32(magnitude, zero);
        const __m256i isAboveZero = _mm256_cmpgt_epi32(bits, zero);
        const __m256i isAboveInfinity = _mm256_cmpgt_epi32(bits, infinity);
        const __m256i isPositive = _mm256_andnot_si256(isAboveInfinity, isAboveZero);
        const __m256i isNaN = _mm256_cmpgt_epi32(magnitude, infinity);

        const __m256i positive = _mm256_blendv_epi8(_mm256_castps_si256(log), infinity, isInfinite);
        const __m256i negativeInfinity = _mm256_set1_epi32(static_cast<int32_t>(0xFF800000u));
        const __m256i negativeNaN = _mm256_set1_epi32(static_cast<int32_t>(0xFFC00000u));
        const __m256i notPositive = _mm256_blendv_epi8(negativeNaN, negativeInfinity, isZero);
        __m256i result = _mm256_blendv_epi8(notPositive, positive, isPositive);
        result = _mm256_blendv_epi8(result, _mm256_set1_epi32(0x7FC00000), isNaN);
        return _mm256_castsi256_ps(result);
    }
}

// cl.exe builds set _XM_SVML_INTRINSICS_, and then Vector calls SVML. We call the same 4-lane functions
// there, because the 8-lane ones round some values differently.
template <>
inline Batch<float, 8> Batch<float, 8>::Log2() const noexcept
{
#if defined(_XM_SVML_INTRINSICS_)
    const __m128 low = _mm_log2_ps(_mm256_castps256_ps128(data));
    const __m128 high = _mm_log2_ps(_mm256_extractf128_ps(data, 1));
    return Batch<float, 8>{ _mm256_set_m128(high, low) };
#else
    return Batch<float, 8>{ detail::ApplyLogSpecials(data, detail::Log2Finite(data)) };
#endif
}

template <>
inline Batch<float, 8> Batch<float, 8>::Log10() const noexcept
{
#if defined(_XM_SVML_INTRINSICS_)
    const __m128 low = _mm_log10_ps(_mm256_castps256_ps128(data));
    const __m128 high = _mm_log10_ps(_mm256_extractf128_ps(data, 1));
    return Batch<float, 8>{ _mm256_set_m128(high, low) };
#else
    const __m256 log10 = _mm256_mul_ps(_mm256_set1_ps(detail::k_DxLog10Of2), detail::Log2Finite(data));
    return Batch<float, 8>{ detail::ApplyLogSpecials(data, log10) };
#endif
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4>::Batch(float x, float y, float z, float w) noexcept
    : data{ _mm_setr_ps(x, y, z, w) }
{
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Replicate(float scalar) noexcept
{
    return Batch<float, 4>{ _mm_set1_ps(scalar) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Load(const float* ptr) noexcept
{
    return Batch<float, 4>{ _mm_loadu_ps(ptr) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Gather(const float* base,
                                                            Batch<int32_t, 4> index) noexcept
{
    return Batch<float, 4>{ _mm_i32gather_ps(base, index.Data(), 4) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::FromInt(Batch<int32_t, 4> value) noexcept
{
    return Batch<float, 4>{ _mm_cvtepi32_ps(value.Data()) };
}

template <>
DD_MATH_FORCEINLINE void Batch<float, 4>::Store(float* ptr) const noexcept
{
    _mm_storeu_ps(ptr, data);
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator+(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ _mm_add_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator-(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ _mm_sub_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator*(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ _mm_mul_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator/(Batch<float, 4> rhs) const noexcept
{
    return Batch<float, 4>{ _mm_div_ps(data, rhs.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::operator-() const noexcept
{
    return Batch<float, 4>{ _mm_xor_ps(data, _mm_set1_ps(-0.0f)) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::MultiplyAdd(Batch<float, 4> factor,
                                                                 Batch<float, 4> addend) const noexcept
{
    return Batch<float, 4>{ _mm_fmadd_ps(data, factor.data, addend.data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Sqrt() const noexcept
{
    return Batch<float, 4>{ _mm_sqrt_ps(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Abs() const noexcept
{
    return Batch<float, 4>{ _mm_andnot_ps(_mm_set1_ps(-0.0f), data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Truncate() const noexcept
{
    return Batch<float, 4>{ _mm_round_ps(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Floor() const noexcept
{
    return Batch<float, 4>{ _mm_floor_ps(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::RoundHalfAway() const noexcept
{
    const __m256 wide = _mm256_zextps128_ps256(data);
    return Batch<float, 4>{ _mm256_castps256_ps128(Batch<float, 8>{ wide }.RoundHalfAway().Data()) };
}

template <>
inline Batch<float, 4> Batch<float, 4>::Log2() const noexcept
{
    const __m256 wide = _mm256_zextps128_ps256(data);
    return Batch<float, 4>{ _mm256_castps256_ps128(Batch<float, 8>{ wide }.Log2().Data()) };
}

template <>
inline Batch<float, 4> Batch<float, 4>::Log10() const noexcept
{
    const __m256 wide = _mm256_zextps128_ps256(data);
    return Batch<float, 4>{ _mm256_castps256_ps128(Batch<float, 8>{ wide }.Log10().Data()) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Batch<float, 4>::ToInt() const noexcept
{
    return Batch<int32_t, 4>{ _mm_cvttps_epi32(data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Min(Batch<float, 4> other) const noexcept
{
    // the second operand wins a tie
    return Batch<float, 4>{ _mm_min_ps(other.data, data) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Batch<float, 4>::Max(Batch<float, 4> other) const noexcept
{
    // the second operand wins a tie
    return Batch<float, 4>{ _mm_max_ps(other.data, data) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_EQ_OQ))) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareNotEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_NEQ_UQ))) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareLess(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_LT_OQ))) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareLessOrEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_LE_OQ))) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareGreater(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_GT_OQ))) };
}

template <>
DD_MATH_FORCEINLINE BatchMask<4> Batch<float, 4>::CompareGreaterOrEqual(Batch<float, 4> other) const noexcept
{
    return BatchMask<4>{ detail::WidenMask32(_mm_castps_si128(_mm_cmp_ps(data, other.data, _CMP_GE_OQ))) };
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalSum() const noexcept
{
    const __m128 twos = _mm_add_ps(data, _mm_movehl_ps(data, data));
    return _mm_cvtss_f32(_mm_add_ss(twos, _mm_movehdup_ps(twos)));
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalMin() const noexcept
{
    const __m128 twos = _mm_min_ps(_mm_movehl_ps(data, data), data);
    return _mm_cvtss_f32(_mm_min_ss(_mm_movehdup_ps(twos), twos));
}

template <>
DD_MATH_FORCEINLINE float Batch<float, 4>::HorizontalMax() const noexcept
{
    const __m128 twos = _mm_max_ps(_mm_movehl_ps(data, data), data);
    return _mm_cvtss_f32(_mm_max_ss(_mm_movehdup_ps(twos), twos));
}

template <>
DD_MATH_FORCEINLINE Batch<float, 8> Select(BatchMask<8> mask,
                                           Batch<float, 8> when_clear,
                                           Batch<float, 8> when_set) noexcept
{
    return Batch<float, 8>{ _mm256_blendv_ps(when_clear.Data(), when_set.Data(), mask.Data()) };
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 8> Select(BatchMask<8> mask,
                                             Batch<int32_t, 8> when_clear,
                                             Batch<int32_t, 8> when_set) noexcept
{
    const __m256 mixed = _mm256_blendv_ps(_mm256_castsi256_ps(when_clear.Data()),
                                          _mm256_castsi256_ps(when_set.Data()),
                                          mask.Data());
    return Batch<int32_t, 8>{ _mm256_castps_si256(mixed) };
}

template <>
DD_MATH_FORCEINLINE Interleaved2<8> LoadInterleaved2<8>(const float* ptr) noexcept
{
    const __m256 low = _mm256_loadu_ps(ptr);
    const __m256 high = _mm256_loadu_ps(ptr + 8);
    const __m256 firsts = _mm256_shuffle_ps(low, high, _MM_SHUFFLE(2, 0, 2, 0));
    const __m256 seconds = _mm256_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1));
    const __m256d first = _mm256_permute4x64_pd(_mm256_castps_pd(firsts), _MM_SHUFFLE(3, 1, 2, 0));
    const __m256d second = _mm256_permute4x64_pd(_mm256_castps_pd(seconds), _MM_SHUFFLE(3, 1, 2, 0));

    return Interleaved2<8>
    {
        Batch<float, 8>{ _mm256_castpd_ps(first) },
        Batch<float, 8>{ _mm256_castpd_ps(second) },
    };
}

template <>
DD_MATH_FORCEINLINE Interleaved4<8> LoadInterleaved4<8>(const float* ptr) noexcept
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

    return Interleaved4<8>
    {
        Batch<float, 8>{ _mm256_shuffle_ps(ab01, ab23, _MM_SHUFFLE(1, 0, 1, 0)) },
        Batch<float, 8>{ _mm256_shuffle_ps(ab01, ab23, _MM_SHUFFLE(3, 2, 3, 2)) },
        Batch<float, 8>{ _mm256_shuffle_ps(cd01, cd23, _MM_SHUFFLE(1, 0, 1, 0)) },
        Batch<float, 8>{ _mm256_shuffle_ps(cd01, cd23, _MM_SHUFFLE(3, 2, 3, 2)) },
    };
}

template <>
DD_MATH_FORCEINLINE InterleavedInts4<8> LoadInterleaved4<8>(const int32_t* ptr) noexcept
{
    // the float version only moves bits
    const Interleaved4<8> bits = LoadInterleaved4<8>(reinterpret_cast<const float*>(ptr));
    return InterleavedInts4<8>
    {
        Batch<int32_t, 8>{ _mm256_castps_si256(bits.First.Data()) },
        Batch<int32_t, 8>{ _mm256_castps_si256(bits.Second.Data()) },
        Batch<int32_t, 8>{ _mm256_castps_si256(bits.Third.Data()) },
        Batch<int32_t, 8>{ _mm256_castps_si256(bits.Fourth.Data()) },
    };
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, Batch<float, 8> first, Batch<float, 8> second) noexcept
{
    const __m256 low = _mm256_unpacklo_ps(first.Data(), second.Data());
    const __m256 high = _mm256_unpackhi_ps(first.Data(), second.Data());
    _mm256_storeu_ps(ptr, _mm256_permute2f128_ps(low, high, 0x20));
    _mm256_storeu_ps(ptr + 8, _mm256_permute2f128_ps(low, high, 0x31));
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           Batch<float, 8> first,
                                           Batch<float, 8> second,
                                           Batch<float, 8> third,
                                           Batch<float, 8> fourth) noexcept
{
    const __m256 ab01 = _mm256_unpacklo_ps(first.Data(), second.Data());
    const __m256 ab23 = _mm256_unpackhi_ps(first.Data(), second.Data());
    const __m256 cd01 = _mm256_unpacklo_ps(third.Data(), fourth.Data());
    const __m256 cd23 = _mm256_unpackhi_ps(third.Data(), fourth.Data());
    const __m256 row0 = _mm256_shuffle_ps(ab01, cd01, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row1 = _mm256_shuffle_ps(ab01, cd01, _MM_SHUFFLE(3, 2, 3, 2));
    const __m256 row2 = _mm256_shuffle_ps(ab23, cd23, _MM_SHUFFLE(1, 0, 1, 0));
    const __m256 row3 = _mm256_shuffle_ps(ab23, cd23, _MM_SHUFFLE(3, 2, 3, 2));
    _mm256_storeu2_m128(ptr + 16, ptr, row0);
    _mm256_storeu2_m128(ptr + 20, ptr + 4, row1);
    _mm256_storeu2_m128(ptr + 24, ptr + 8, row2);
    _mm256_storeu2_m128(ptr + 28, ptr + 12, row3);
}

template <>
DD_MATH_FORCEINLINE Batch<int32_t, 4> Select(BatchMask<4> mask,
                                             Batch<int32_t, 4> when_clear,
                                             Batch<int32_t, 4> when_set) noexcept
{
    // the upper half of each 64-bit lane holds the sign bit, which is what the double Select reads
    const __m256d wide = mask.Data();
    const __m128 low = _mm_castpd_ps(_mm256_castpd256_pd128(wide));
    const __m128 high = _mm_castpd_ps(_mm256_extractf128_pd(wide, 1));
    const __m128 narrow = _mm_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1));
    const __m128 picked = _mm_blendv_ps(_mm_castsi128_ps(when_clear.Data()),
                                        _mm_castsi128_ps(when_set.Data()),
                                        narrow);
    return Batch<int32_t, 4>{ _mm_castps_si128(picked) };
}

template <>
DD_MATH_FORCEINLINE Batch<float, 4> Select(BatchMask<4> mask,
                                           Batch<float, 4> when_clear,
                                           Batch<float, 4> when_set) noexcept
{
    const __m128 narrow = _mm_castsi128_ps(detail::NarrowMask64(mask.Data()));
    return Batch<float, 4>{ _mm_blendv_ps(when_clear.Data(), when_set.Data(), narrow) };
}

template <>
DD_MATH_FORCEINLINE Interleaved2<4> LoadInterleaved2<4>(const float* ptr) noexcept
{
    const __m128 low = _mm_loadu_ps(ptr);
    const __m128 high = _mm_loadu_ps(ptr + 4);
    return Interleaved2<4>
    {
        Batch<float, 4>{ _mm_shuffle_ps(low, high, _MM_SHUFFLE(2, 0, 2, 0)) },
        Batch<float, 4>{ _mm_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1)) },
    };
}

template <>
DD_MATH_FORCEINLINE Interleaved4<4> LoadInterleaved4<4>(const float* ptr) noexcept
{
    __m128 row0 = _mm_loadu_ps(ptr);
    __m128 row1 = _mm_loadu_ps(ptr + 4);
    __m128 row2 = _mm_loadu_ps(ptr + 8);
    __m128 row3 = _mm_loadu_ps(ptr + 12);
    _MM_TRANSPOSE4_PS(row0, row1, row2, row3);
    return Interleaved4<4>
    {
        Batch<float, 4>{ row0 },
        Batch<float, 4>{ row1 },
        Batch<float, 4>{ row2 },
        Batch<float, 4>{ row3 },
    };
}

template <>
DD_MATH_FORCEINLINE InterleavedInts4<4> LoadInterleaved4<4>(const int32_t* ptr) noexcept
{
    // the float version only moves bits
    const Interleaved4<4> bits = LoadInterleaved4<4>(reinterpret_cast<const float*>(ptr));
    return InterleavedInts4<4>
    {
        Batch<int32_t, 4>{ _mm_castps_si128(bits.First.Data()) },
        Batch<int32_t, 4>{ _mm_castps_si128(bits.Second.Data()) },
        Batch<int32_t, 4>{ _mm_castps_si128(bits.Third.Data()) },
        Batch<int32_t, 4>{ _mm_castps_si128(bits.Fourth.Data()) },
    };
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, Batch<float, 4> first, Batch<float, 4> second) noexcept
{
    _mm_storeu_ps(ptr, _mm_unpacklo_ps(first.Data(), second.Data()));
    _mm_storeu_ps(ptr + 4, _mm_unpackhi_ps(first.Data(), second.Data()));
}

template <>
DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           Batch<float, 4> first,
                                           Batch<float, 4> second,
                                           Batch<float, 4> third,
                                           Batch<float, 4> fourth) noexcept
{
    __m128 row0 = first.Data();
    __m128 row1 = second.Data();
    __m128 row2 = third.Data();
    __m128 row3 = fourth.Data();
    _MM_TRANSPOSE4_PS(row0, row1, row2, row3);
    _mm_storeu_ps(ptr, row0);
    _mm_storeu_ps(ptr + 4, row1);
    _mm_storeu_ps(ptr + 8, row2);
    _mm_storeu_ps(ptr + 12, row3);
}

}
