#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    // dummy includes so intellisense/clangd works
    // when editing this .inl file ourselves
    #include "math/MathStorage.hpp"
    #include "math/MathDouble.hpp"
    #include <immintrin.h>
#endif

namespace math
{

namespace detail
{

    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Combine128(__m128d low, __m128d high) noexcept
    {
        return _mm256_insertf128_pd(_mm256_castpd128_pd256(low), high, 1);
    }

    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Fmadd(__m256d a, __m256d b, __m256d c) noexcept
    {
    #if DD_MATH_DOUBLE_HAS_FMA
        return _mm256_fmadd_pd(a, b, c);
    #else
        return _mm256_add_pd(_mm256_mul_pd(a, b), c);
    #endif
    }

    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Fmsub(__m256d a, __m256d b, __m256d c) noexcept
    {
    #if DD_MATH_DOUBLE_HAS_FMA
        return _mm256_fmsub_pd(a, b, c);
    #else
        return _mm256_sub_pd(_mm256_mul_pd(a, b), c);
    #endif
    }

    // 2x2 sub-matrix kernels packed in one __m256d as (m00, m01, m10, m11)
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Mat2Mul(__m256d a, __m256d b) noexcept
    {
        const __m256d a0022 = _mm256_permute_pd(a, 0x0);
        const __m256d a1133 = _mm256_permute_pd(a, 0xF);
        const __m256d b0101 = _mm256_permute2f128_pd(b, b, 0x00);
        const __m256d b2323 = _mm256_permute2f128_pd(b, b, 0x11);
        return Fmadd(a0022, b0101, _mm256_mul_pd(a1133, b2323));
    }

    // adj(a) * b, where adj(a) = [ a3, -a1; -a2, a0 ]
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Mat2AdjMul(__m256d a, __m256d b) noexcept
    {
        const __m256d a3300 = _mm256_permute4x64_pd(a, _MM_SHUFFLE(0, 0, 3, 3));
        const __m256d a1122 = _mm256_permute4x64_pd(a, _MM_SHUFFLE(2, 2, 1, 1));
        const __m256d b2301 = _mm256_permute2f128_pd(b, b, 0x01);
        return Fmsub(a3300, b, _mm256_mul_pd(a1122, b2301));
    }

    // a * adj(b)
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d Mat2MulAdj(__m256d a, __m256d b) noexcept
    {
        const __m256d b3030 = _mm256_permute4x64_pd(b, _MM_SHUFFLE(0, 3, 0, 3));
        const __m256d a1032 = _mm256_permute_pd(a, 0x5);
        const __m256d b2121 = _mm256_permute4x64_pd(b, _MM_SHUFFLE(1, 2, 1, 2));
        return Fmsub(a, b3030, _mm256_mul_pd(a1032, b2121));
    }

    // Simultaneous horizontal dot of 4 rows against vec (no vhaddpd)
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d HorizontalSum4(__m256d p0, __m256d p1, __m256d p2, __m256d p3) noexcept
    {
        const __m256d s01 = _mm256_add_pd(_mm256_unpacklo_pd(p0, p1), _mm256_unpackhi_pd(p0, p1));
        const __m256d s23 = _mm256_add_pd(_mm256_unpacklo_pd(p2, p3), _mm256_unpackhi_pd(p2, p3));

        const __m128d xy = _mm_add_pd(_mm256_castpd256_pd128(s01), _mm256_extractf128_pd(s01, 1));
        const __m128d zw = _mm_add_pd(_mm256_castpd256_pd128(s23), _mm256_extractf128_pd(s23, 1));
        return Combine128(xy, zw);
    }
}

// ============================================================================
// VectorMaskD (AVX2)
// ============================================================================

DD_MATH_FORCEINLINE VectorMaskD::VectorMaskD() noexcept : data{ _mm256_setzero_pd() } {}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator&(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ _mm256_and_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator|(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ _mm256_or_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator^(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ _mm256_xor_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator~() const noexcept
{
    return VectorMaskD{ _mm256_xor_pd(data, AllSet().data) };
}

DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator&=(VectorMaskD rhs) noexcept
{
    data = _mm256_and_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator|=(VectorMaskD rhs) noexcept
{
    data = _mm256_or_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator^=(VectorMaskD rhs) noexcept
{
    data = _mm256_xor_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE uint32_t VectorMaskD::LaneBits() const noexcept
{
    return static_cast<uint32_t>(_mm256_movemask_pd(data));
}

template <int N>
DD_MATH_FORCEINLINE bool VectorMaskD::AllTrue() const noexcept
{
    static_assert(N >= 1 && N <= 4, "VectorMaskD::AllTrue<N> supports N in [1, 4]");
    constexpr uint32_t k_Mask = (1u << N) - 1u;
    return (LaneBits() & k_Mask) == k_Mask;
}

template <int N>
DD_MATH_FORCEINLINE bool VectorMaskD::AnyTrue() const noexcept
{
    static_assert(N >= 1 && N <= 4, "VectorMaskD::AnyTrue<N> supports N in [1, 4]");
    constexpr uint32_t kMask = (1u << N) - 1u;
    return (LaneBits() & kMask) != 0u;
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::AllSet() noexcept
{
    return VectorMaskD{ _mm256_castsi256_pd(_mm256_set1_epi64x(-1)) };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::AllClear() noexcept
{
    return VectorMaskD{ _mm256_setzero_pd() };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::LoadBytes(const uint8_t* ptr) noexcept
{
    int32_t packed = 0;
    std::memcpy(&packed, ptr, sizeof(packed));
    const __m256i widened = _mm256_cvtepu8_epi64(_mm_cvtsi32_si128(packed));
    const __m256i isZero = _mm256_cmpeq_epi64(widened, _mm256_setzero_si256());
    return ~VectorMaskD{ _mm256_castsi256_pd(isZero) };
}

// ============================================================================
// IntVector4 (AVX2)
// ============================================================================

namespace detail
{

    [[nodiscard]] DD_MATH_FORCEINLINE __m256d WidenMask32(__m128i mask) noexcept
    {
        return _mm256_castsi256_pd(_mm256_cvtepi32_epi64(mask));
    }
}

DD_MATH_FORCEINLINE IntVector4::IntVector4() noexcept : data{ _mm_setzero_si128() } {}

DD_MATH_FORCEINLINE IntVector4::IntVector4(int32_t x, int32_t y, int32_t z, int32_t w) noexcept
    : data{ _mm_setr_epi32(x, y, z, w) }
{
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Zero() noexcept
{
    return IntVector4{ _mm_setzero_si128() };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Replicate(int32_t scalar) noexcept
{
    return IntVector4{ _mm_set1_epi32(scalar) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Load(const int32_t* ptr) noexcept
{
    return IntVector4{ _mm_loadu_si128(reinterpret_cast<const __m128i*>(ptr)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::LoadBytes(const uint8_t* ptr) noexcept
{
    int32_t packed = 0;
    std::memcpy(&packed, ptr, sizeof(packed));
    return IntVector4{ _mm_cvtepu8_epi32(_mm_cvtsi32_si128(packed)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Gather(const int32_t* base, IntVector4 index) noexcept
{
    return IntVector4{ _mm_i32gather_epi32(base, index.data, 4) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::GatherBytes(const uint8_t* base, IntVector4 index) noexcept
{
    // one-byte loads: a 4-byte gather could read past the end of the table
    __m128i bytes = _mm_cvtsi32_si128(base[_mm_cvtsi128_si32(index.data)]);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.data, 1)], 1);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.data, 2)], 2);
    bytes = _mm_insert_epi32(bytes, base[_mm_extract_epi32(index.data, 3)], 3);
    return IntVector4{ bytes };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Load(const Int4& value) noexcept
{
    return IntVector4{ _mm_loadu_si128(reinterpret_cast<const __m128i*>(&value)) };
}

DD_MATH_FORCEINLINE void IntVector4::Store(int32_t* ptr) const noexcept
{
    _mm_storeu_si128(reinterpret_cast<__m128i*>(ptr), data);
}

DD_MATH_FORCEINLINE void IntVector4::Store(Int4& value) const noexcept
{
    _mm_storeu_si128(reinterpret_cast<__m128i*>(&value), data);
}

DD_MATH_FORCEINLINE void IntVector4::StoreBytes(uint8_t* ptr) const noexcept
{
    const __m128i lowBytes = _mm_setr_epi8(0, 4, 8, 12, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1);
    const int32_t packed = _mm_cvtsi128_si32(_mm_shuffle_epi8(data, lowBytes));
    std::memcpy(ptr, &packed, sizeof(packed));
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator+(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_add_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator-(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_sub_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator*(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_mullo_epi32(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator&(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_and_si128(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator|(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_or_si128(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator^(IntVector4 rhs) const noexcept
{
    return IntVector4{ _mm_xor_si128(data, rhs.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator~() const noexcept
{
    return IntVector4{ _mm_xor_si128(data, _mm_set1_epi32(-1)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftLeft(int32_t count) const noexcept
{
    return IntVector4{ _mm_sll_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftRight(int32_t count) const noexcept
{
    return IntVector4{ _mm_sra_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftRightLogical(int32_t count) const noexcept
{
    return IntVector4{ _mm_srl_epi32(data, _mm_cvtsi32_si128(count)) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Min(IntVector4 other) const noexcept
{
    return IntVector4{ _mm_min_epi32(data, other.data) };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Max(IntVector4 other) const noexcept
{
    return IntVector4{ _mm_max_epi32(data, other.data) };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareEqual(IntVector4 other) const noexcept
{
    return VectorMaskD{ detail::WidenMask32(_mm_cmpeq_epi32(data, other.data)) };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareNotEqual(IntVector4 other) const noexcept
{
    return ~CompareEqual(other);
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareGreater(IntVector4 other) const noexcept
{
    return VectorMaskD{ detail::WidenMask32(_mm_cmpgt_epi32(data, other.data)) };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareLess(IntVector4 other) const noexcept
{
    return other.CompareGreater(*this);
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalSum() const noexcept
{
    const __m128i pairs = _mm_add_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_add_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalMin() const noexcept
{
    const __m128i pairs = _mm_min_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_min_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalMax() const noexcept
{
    const __m128i pairs = _mm_max_epi32(data, _mm_shuffle_epi32(data, _MM_SHUFFLE(1, 0, 3, 2)));
    const __m128i total = _mm_max_epi32(pairs, _mm_shuffle_epi32(pairs, _MM_SHUFFLE(2, 3, 0, 1)));
    return _mm_cvtsi128_si32(total);
}

DD_MATH_FORCEINLINE IntVector4 Select(VectorMaskD mask, IntVector4 when_clear, IntVector4 when_set) noexcept
{
    // the upper half of each 64-bit lane holds the sign bit, which is what the double Select reads
    const __m256d wide = mask.Data();
    const __m128 low = _mm_castpd_ps(_mm256_castpd256_pd128(wide));
    const __m128 high = _mm_castpd_ps(_mm256_extractf128_pd(wide, 1));
    const __m128 narrow = _mm_shuffle_ps(low, high, _MM_SHUFFLE(3, 1, 3, 1));
    const __m128 picked = _mm_blendv_ps(_mm_castsi128_ps(when_clear.Data()),
                                        _mm_castsi128_ps(when_set.Data()),
                                        narrow);
    return IntVector4{ _mm_castps_si128(picked) };
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector() noexcept : data{ _mm256_setzero_pd() }
{}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double x_val, double y_val, double z_val, double w_val) noexcept
    : data{ _mm256_setr_pd(x_val, y_val, z_val, w_val) }
{
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double scalar) noexcept : data{ _mm256_set1_pd(scalar) }
{}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const double* ptr) noexcept
{
    return DoubleVector{ _mm256_loadu_pd(ptr) };
}

DD_MATH_FORCEINLINE void DoubleVector::Store(double* ptr) const noexcept
{
    _mm256_storeu_pd(ptr, data);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const Double4& value) noexcept
{
    return DoubleVector{ _mm256_loadu_pd(&value.x) };
}

DD_MATH_FORCEINLINE void DoubleVector::Store(Double4& value) const noexcept
{
    _mm256_storeu_pd(&value.x, data);
}

DD_MATH_FORCEINLINE void DoubleVector::Scatter(double* base, IntVector4 index) const noexcept
{
    const __m128i lanes = index.Data();
    const __m128d low = _mm256_castpd256_pd128(data);
    const __m128d high = _mm256_extractf128_pd(data, 1);
    _mm_storel_pd(base + _mm_cvtsi128_si32(lanes), low);
    _mm_storeh_pd(base + _mm_extract_epi32(lanes, 1), low);
    _mm_storel_pd(base + _mm_extract_epi32(lanes, 2), high);
    _mm_storeh_pd(base + _mm_extract_epi32(lanes, 3), high);
}

DD_MATH_FORCEINLINE void DoubleVector::ScatterFloat(float* base, IntVector4 index) const noexcept
{
    const __m128i lanes = index.Data();
    const __m128 narrow = _mm256_cvtpd_ps(data);
    _mm_store_ss(base + _mm_cvtsi128_si32(lanes), narrow);
    _mm_store_ss(base + _mm_extract_epi32(lanes, 1), _mm_shuffle_ps(narrow, narrow, _MM_SHUFFLE(1, 1, 1, 1)));
    _mm_store_ss(base + _mm_extract_epi32(lanes, 2), _mm_shuffle_ps(narrow, narrow, _MM_SHUFFLE(2, 2, 2, 2)));
    _mm_store_ss(base + _mm_extract_epi32(lanes, 3), _mm_shuffle_ps(narrow, narrow, _MM_SHUFFLE(3, 3, 3, 3)));
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::LoadFloat(const float* ptr) noexcept
{
    return DoubleVector{ _mm256_cvtps_pd(_mm_loadu_ps(ptr)) };
}

DD_MATH_FORCEINLINE void DoubleVector::StoreFloat(float* ptr) const noexcept
{
    _mm_storeu_ps(ptr, _mm256_cvtpd_ps(data));
}

DD_MATH_FORCEINLINE void DoubleVector::StoreInt32(int32_t* ptr) const noexcept
{
    _mm_storeu_si128(reinterpret_cast<__m128i*>(ptr), _mm256_cvttpd_epi32(data));
}

DD_MATH_FORCEINLINE double DoubleVector::x() const noexcept
{
    return _mm_cvtsd_f64(_mm256_castpd256_pd128(data));
}

DD_MATH_FORCEINLINE double DoubleVector::y() const noexcept
{
    const __m128d lo = _mm256_castpd256_pd128(data);
    return _mm_cvtsd_f64(_mm_unpackhi_pd(lo, lo));
}

DD_MATH_FORCEINLINE double DoubleVector::z() const noexcept
{
    return _mm_cvtsd_f64(_mm256_extractf128_pd(data, 1));
}

DD_MATH_FORCEINLINE double DoubleVector::w() const noexcept
{
    const __m128d hi = _mm256_extractf128_pd(data, 1);
    return _mm_cvtsd_f64(_mm_unpackhi_pd(hi, hi));
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator+(DoubleVector rhs) const noexcept
{
    return DoubleVector{ _mm256_add_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-(DoubleVector rhs) const noexcept
{
    return DoubleVector{ _mm256_sub_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(DoubleVector rhs) const noexcept
{
    return DoubleVector{ _mm256_mul_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(DoubleVector rhs) const noexcept
{
    return DoubleVector{ _mm256_div_pd(data, rhs.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(double scalar) const noexcept
{
    return DoubleVector{ _mm256_mul_pd(data, _mm256_set1_pd(scalar)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(double scalar) const noexcept
{
    return DoubleVector{ _mm256_div_pd(data, _mm256_set1_pd(scalar)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-() const noexcept
{
    return DoubleVector{ _mm256_xor_pd(data, _mm256_set1_pd(-0.0)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::MultiplyAdd(DoubleVector factor, DoubleVector addend) const noexcept
{
    return DoubleVector{ detail::Fmadd(data, factor.data, addend.data) };
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator+=(DoubleVector rhs) noexcept
{
    data = _mm256_add_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator-=(DoubleVector rhs) noexcept
{
    data = _mm256_sub_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(DoubleVector rhs) noexcept
{
    data = _mm256_mul_pd(data, rhs.data);
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(double scalar) noexcept
{
    data = _mm256_mul_pd(data, _mm256_set1_pd(scalar));
    return *this;
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatX() const noexcept
{
    return DoubleVector{ _mm256_permute4x64_pd(data, _MM_SHUFFLE(0, 0, 0, 0)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatY() const noexcept
{
    return DoubleVector{ _mm256_permute4x64_pd(data, _MM_SHUFFLE(1, 1, 1, 1)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatZ() const noexcept
{
    return DoubleVector{ _mm256_permute4x64_pd(data, _MM_SHUFFLE(2, 2, 2, 2)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatW() const noexcept
{
    return DoubleVector{ _mm256_permute4x64_pd(data, _MM_SHUFFLE(3, 3, 3, 3)) };
}

// 3-shuffle cross product: permute((a * b.yzx) - (a.yzx * b), yzx)
DD_MATH_FORCEINLINE DoubleVector DoubleVector::Cross(DoubleVector other) const noexcept
{
    constexpr int kYzxw = _MM_SHUFFLE(3, 0, 2, 1);
    const __m256d aYzx = _mm256_permute4x64_pd(data, kYzxw);
    const __m256d bYzx = _mm256_permute4x64_pd(other.data, kYzxw);
    const __m256d t = detail::Fmsub(data, bYzx, _mm256_mul_pd(aYzx, other.data));
    return DoubleVector{ _mm256_permute4x64_pd(t, kYzxw) };
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::Dot(DoubleVector other) const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Dot<N> supports N in [2, 4]");
    const __m256d prod = _mm256_mul_pd(data, other.data);
    const __m128d lo = _mm256_castpd256_pd128(prod);

    if constexpr (N == 2)
    {
        const __m128d sum = _mm_add_sd(lo, _mm_unpackhi_pd(lo, lo));
        return _mm_cvtsd_f64(sum);
    }
    else if constexpr (N == 3)
    {
        const __m128d hi = _mm256_extractf128_pd(prod, 1);
        const __m128d sumXy = _mm_add_sd(lo, _mm_unpackhi_pd(lo, lo));
        const __m128d sumXyz = _mm_add_sd(sumXy, hi);
        return _mm_cvtsd_f64(sumXyz);
    }
    else
    {
        const __m128d hi = _mm256_extractf128_pd(prod, 1);
        const __m128d sum2 = _mm_add_pd(lo, hi);
        const __m128d sum4 = _mm_add_sd(sum2, _mm_unpackhi_pd(sum2, sum2));
        return _mm_cvtsd_f64(sum4);
    }
}

template <int N>
DD_MATH_FORCEINLINE DoubleVector DoubleVector::DotVec(DoubleVector other) const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::DotVec<N> supports N in [2, 4]");
    const __m256d prod = _mm256_mul_pd(data, other.data);
    const __m128d lo = _mm256_castpd256_pd128(prod);

    if constexpr (N == 2)
    {
        const __m128d sum = _mm_add_sd(lo, _mm_unpackhi_pd(lo, lo));
        return DoubleVector{ _mm256_broadcastsd_pd(sum) };
    }
    else if constexpr (N == 3)
    {
        const __m128d hi = _mm256_extractf128_pd(prod, 1);
        const __m128d sumXy = _mm_add_sd(lo, _mm_unpackhi_pd(lo, lo));
        const __m128d sumXyz = _mm_add_sd(sumXy, hi);
        return DoubleVector{ _mm256_broadcastsd_pd(sumXyz) };
    }
    else
    {
        const __m128d hi = _mm256_extractf128_pd(prod, 1);
        const __m128d sum2 = _mm_add_pd(lo, hi);
        const __m128d sum4 = _mm_add_sd(sum2, _mm_unpackhi_pd(sum2, sum2));
        return DoubleVector{ _mm256_broadcastsd_pd(sum4) };
    }
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::LengthSq() const noexcept
{
    return Dot<N>(*this);
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::Length() const noexcept
{
    return std::sqrt(Dot<N>(*this));
}

template <int N>
DD_MATH_FORCEINLINE DoubleVector DoubleVector::Normalize() const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Normalize<N> supports N in [2, 4]");
    const __m256d lenSq = DotVec<N>(*this).Data();
    const __m256d nonzero = _mm256_cmp_pd(lenSq, _mm256_setzero_pd(), _CMP_GT_OQ);
    const __m256d normalized = _mm256_div_pd(data, _mm256_sqrt_pd(lenSq));

    // Mask out lanes >= N as well as zero-length inputs (0 & NaN == 0)
    if constexpr (N == 2)
    {
        const __m256d laneMask = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, 0, 0));
        return DoubleVector{ _mm256_and_pd(_mm256_and_pd(nonzero, laneMask), normalized) };
    }
    else if constexpr (N == 3)
    {
        const __m256d laneMask = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, -1, 0));
        return DoubleVector{ _mm256_and_pd(_mm256_and_pd(nonzero, laneMask), normalized) };
    }
    else
    {
        return DoubleVector{ _mm256_and_pd(nonzero, normalized) };
    }
}

DD_MATH_FORCEINLINE Float4 DoubleVector::ToFloat4() const noexcept
{
    Float4 out{};
    _mm_storeu_ps(&out.x, _mm256_cvtpd_ps(data));
    return out;
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Zero() noexcept
{
    return DoubleVector{ _mm256_setzero_pd() };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Replicate(double scalar) noexcept
{
    return DoubleVector{ _mm256_set1_pd(scalar) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Sqrt() const noexcept
{
    return DoubleVector{ _mm256_sqrt_pd(data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Abs() const noexcept
{
    return DoubleVector{ _mm256_andnot_pd(_mm256_set1_pd(-0.0), data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Min(DoubleVector other) const noexcept
{
    return DoubleVector{ _mm256_min_pd(data, other.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Max(DoubleVector other) const noexcept
{
    return DoubleVector{ _mm256_max_pd(data, other.data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Clamp(DoubleVector min_val, DoubleVector max_val) const noexcept
{
    return DoubleVector{ _mm256_min_pd(_mm256_max_pd(data, min_val.data), max_val.data) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_EQ_OQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareNotEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_NEQ_UQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLess(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_LT_OQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLessOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_LE_OQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreater(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_GT_OQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreaterOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, other.data, _CMP_GE_OQ) };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::IsNaN() const noexcept
{
    return VectorMaskD{ _mm256_cmp_pd(data, data, _CMP_UNORD_Q) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromInt(IntVector4 value) noexcept
{
    return DoubleVector{ _mm256_cvtepi32_pd(value.Data()) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromUInt(IntVector4 value) noexcept
{
    // flipping the top bit gives (u - 2^31) as a signed value
    const __m128i biased = _mm_xor_si128(value.Data(), _mm_set1_epi32(INT32_MIN));
    return DoubleVector{ _mm256_add_pd(_mm256_cvtepi32_pd(biased), _mm256_set1_pd(2147483648.0)) };
}

DD_MATH_FORCEINLINE IntVector4 DoubleVector::ToInt() const noexcept
{
    return IntVector4{ _mm256_cvttpd_epi32(data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Gather(const double* base, IntVector4 index) noexcept
{
    return DoubleVector{ _mm256_i32gather_pd(base, index.Data(), 8) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::GatherFloat(const float* base, IntVector4 index) noexcept
{
    return DoubleVector{ _mm256_cvtps_pd(_mm_i32gather_ps(base, index.Data(), 4)) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Floor() const noexcept
{
    return DoubleVector{ _mm256_floor_pd(data) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Truncate() const noexcept
{
    return DoubleVector{ _mm256_round_pd(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::RoundHalfAway() const noexcept
{
    const __m256d signMask = _mm256_set1_pd(-0.0);
    const __m256d truncated = _mm256_round_pd(data, _MM_FROUND_TO_ZERO | _MM_FROUND_NO_EXC);
    // exact, so 0.49999999999999994 stays below a half
    const __m256d fraction = _mm256_andnot_pd(signMask, _mm256_sub_pd(data, truncated));
    const __m256d isHalfOrMore = _mm256_cmp_pd(fraction, _mm256_set1_pd(0.5), _CMP_GE_OQ);
    const __m256d signedOne = _mm256_or_pd(_mm256_and_pd(data, signMask), _mm256_set1_pd(1.0));
    // blend and not add-of-zero, so that -0.0 keeps its sign
    return DoubleVector{ _mm256_blendv_pd(truncated, _mm256_add_pd(truncated, signedOne), isHalfOrMore) };
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalSum() const noexcept
{
    const __m128d pairs = _mm_add_pd(_mm256_castpd256_pd128(data), _mm256_extractf128_pd(data, 1));
    return _mm_cvtsd_f64(_mm_add_sd(pairs, _mm_unpackhi_pd(pairs, pairs)));
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMin() const noexcept
{
    const __m128d pairs = _mm_min_pd(_mm256_castpd256_pd128(data), _mm256_extractf128_pd(data, 1));
    return _mm_cvtsd_f64(_mm_min_sd(pairs, _mm_unpackhi_pd(pairs, pairs)));
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMax() const noexcept
{
    const __m128d pairs = _mm_max_pd(_mm256_castpd256_pd128(data), _mm256_extractf128_pd(data, 1));
    return _mm_cvtsd_f64(_mm_max_sd(pairs, _mm_unpackhi_pd(pairs, pairs)));
}

DD_MATH_FORCEINLINE DoubleVector Select(VectorMaskD mask, DoubleVector when_clear, DoubleVector when_set) noexcept
{
    return DoubleVector{ _mm256_blendv_pd(when_clear.Data(), when_set.Data(), mask.Data()) };
}

// ============================================================================
// SinCos (AVX2 — 3-part Cody-Waite + Estrin degree-15/16 Taylor)
// Plain `inline` (not FORCEINLINE) to avoid blowing register budget in huge callers
// ============================================================================

namespace detail
{

DD_MATH_FORCEINLINE __m256d Fnmadd(__m256d a, __m256d b, __m256d c) noexcept
{
#if DD_MATH_DOUBLE_HAS_FMA
    return _mm256_fnmadd_pd(a, b, c);
#else
    return _mm256_sub_pd(c, _mm256_mul_pd(a, b));
#endif
}

}

// trying to make this as high-precision as possible: it governs the HEALPix grid in it's polar regions,
// and is used by a few systems involved with that. the more precise, the better (for once, it actually counts!)
inline DoubleSinCosResult SinCos(DoubleVector radians) noexcept
{
    // 3-part Cody-Waite split of pi/2 (33 + 33 + 53 = 121 bits; exact product for |q| < 2^20)
    const __m256d invHalfPi = _mm256_set1_pd(0.6366197723675813430755350534900574);
    const __m256d halfPi1   = _mm256_set1_pd(0x1.921fb544p+0);
    const __m256d halfPi2   = _mm256_set1_pd(0x1.0b4611a6p-34);
    const __m256d halfPi3   = _mm256_set1_pd(0x1.3198a2e037073p-69);

    const __m256d x = radians.Data();
    const __m256d q = _mm256_round_pd(_mm256_mul_pd(x, invHalfPi), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);

    // Quadrant indices (executes in parallel with Cody-Waite + polynomial)
    const __m256i qI64    = _mm256_cvtepi32_epi64(_mm256_cvtpd_epi32(q));
    const __m256i signBit = _mm256_set1_epi64x(static_cast<int64_t>(0x8000000000000000ULL));

    // Reduce x into r in [-pi/4, pi/4]
    __m256d r = detail::Fnmadd(q, halfPi1, x);
    r = detail::Fnmadd(q, halfPi2, r);
    r = detail::Fnmadd(q, halfPi3, r);

    const __m256d u  = _mm256_mul_pd(r, r); // r^2
    const __m256d u2 = _mm256_mul_pd(u, u); // r^4
    const __m256d u4 = _mm256_mul_pd(u2, u2); // r^8

    // sin(r) = r + r^3 * (s1 + s2*u + ... + s7*u^6), Estrin evaluation
    const __m256d s1 = _mm256_set1_pd(-1.0 / 6.0);
    const __m256d s2 = _mm256_set1_pd( 1.0 / 120.0);
    const __m256d s3 = _mm256_set1_pd(-1.0 / 5040.0);
    const __m256d s4 = _mm256_set1_pd( 1.0 / 362880.0);
    const __m256d s5 = _mm256_set1_pd(-1.0 / 39916800.0);
    const __m256d s6 = _mm256_set1_pd( 1.0 / 6227020800.0);
    const __m256d s7 = _mm256_set1_pd(-1.0 / 1307674368000.0);

    const __m256d sa0 = detail::Fmadd(s2, u, s1);
    const __m256d sa1 = detail::Fmadd(s4, u, s3);
    const __m256d sa2 = detail::Fmadd(s6, u, s5);
    const __m256d sb0 = detail::Fmadd(sa1, u2, sa0);
    const __m256d sb1 = detail::Fmadd(s7, u2, sa2);
    const __m256d sPoly = detail::Fmadd(sb1, u4, sb0);
    const __m256d sinR  = detail::Fmadd(_mm256_mul_pd(r, u), sPoly, r);

    // cos(r) = (1 - 0.5*u) + u^2 * (c1 + c2*u + ... + c7*u^6), Estrin evaluation
    const __m256d c1 = _mm256_set1_pd( 1.0 / 24.0);
    const __m256d c2 = _mm256_set1_pd(-1.0 / 720.0);
    const __m256d c3 = _mm256_set1_pd( 1.0 / 40320.0);
    const __m256d c4 = _mm256_set1_pd(-1.0 / 3628800.0);
    const __m256d c5 = _mm256_set1_pd( 1.0 / 479001600.0);
    const __m256d c6 = _mm256_set1_pd(-1.0 / 87178291200.0);
    const __m256d c7 = _mm256_set1_pd( 1.0 / 20922789888000.0);

    const __m256d ca0 = detail::Fmadd(c2, u, c1);
    const __m256d ca1 = detail::Fmadd(c4, u, c3);
    const __m256d ca2 = detail::Fmadd(c6, u, c5);
    const __m256d cb0 = detail::Fmadd(ca1, u2, ca0);
    const __m256d cb1 = detail::Fmadd(c7, u2, ca2);
    const __m256d cPoly = detail::Fmadd(cb1, u4, cb0);
    const __m256d cosBase = detail::Fnmadd(_mm256_set1_pd(0.5), u, _mm256_set1_pd(1.0));
    const __m256d cosR    = detail::Fmadd(u2, cPoly, cosBase);

    // Quadrant reconstruction:
    //   swap if (q & 1), negate sin if (q & 2), negate cos if ((q + 1) & 2)
    const __m256d swapMask = _mm256_castsi256_pd(_mm256_slli_epi64(qI64, 63));
    const __m256d sinSign  = _mm256_castsi256_pd(_mm256_and_si256(_mm256_slli_epi64(qI64, 62), signBit));
    const __m256i qPlus1  = _mm256_add_epi64(qI64, _mm256_set1_epi64x(1));
    const __m256d cosSign  = _mm256_castsi256_pd(_mm256_and_si256(_mm256_slli_epi64(qPlus1, 62), signBit));

    const __m256d sinMag = _mm256_blendv_pd(sinR, cosR, swapMask);
    const __m256d cosMag = _mm256_blendv_pd(cosR, sinR, swapMask);

    return DoubleSinCosResult
    {
        .Sin = DoubleVector{ _mm256_xor_pd(sinMag, sinSign) },
        .Cos = DoubleVector{ _mm256_xor_pd(cosMag, cosSign) }
    };
}

// ============================================================================
// Exp, Log, Pow, ASin, ACos, ATan2 (AVX2, FDLIBM in lanes; see MathPolynomials.hpp for the notice)
// ============================================================================

namespace detail
{

    // 2^exponent for each lane, exponent in [-1022, 1023]
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d TwoToThe(__m128i exponent) noexcept
    {
        const __m128i biased = _mm_add_epi32(exponent, _mm_set1_epi32(1023));
        return _mm256_castsi256_pd(_mm256_slli_epi64(_mm256_cvtepi32_epi64(biased), 52));
    }

    // the rational R(z) that asin and acos share
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d FdlibmAsinRatio(__m256d z) noexcept
    {
        __m256d p = _mm256_set1_pd(k_FdlibmAsinPS5);
        p = Fmadd(p, z, _mm256_set1_pd(k_FdlibmAsinPS4));
        p = Fmadd(p, z, _mm256_set1_pd(k_FdlibmAsinPS3));
        p = Fmadd(p, z, _mm256_set1_pd(k_FdlibmAsinPS2));
        p = Fmadd(p, z, _mm256_set1_pd(k_FdlibmAsinPS1));
        p = Fmadd(p, z, _mm256_set1_pd(k_FdlibmAsinPS0));
        p = _mm256_mul_pd(p, z);

        __m256d q = _mm256_set1_pd(k_FdlibmAsinQS4);
        q = Fmadd(q, z, _mm256_set1_pd(k_FdlibmAsinQS3));
        q = Fmadd(q, z, _mm256_set1_pd(k_FdlibmAsinQS2));
        q = Fmadd(q, z, _mm256_set1_pd(k_FdlibmAsinQS1));
        q = Fmadd(q, z, _mm256_set1_pd(1.0));
        return _mm256_div_pd(p, q);
    }

    // clears the low 32 bits, so that the square of the result is exact
    [[nodiscard]] DD_MATH_FORCEINLINE __m256d ClearLowWord(__m256d value) noexcept
    {
        const __m256i highWord = _mm256_set1_epi64x(static_cast<int64_t>(0xFFFFFFFF00000000ULL));
        return _mm256_and_pd(value, _mm256_castsi256_pd(highWord));
    }
}

inline DoubleVector Exp(DoubleVector value) noexcept
{
    const __m256d input = value.Data();
    // the second operand wins on a NaN, so a NaN goes through the clamp
    const __m256d atLeast = _mm256_max_pd(_mm256_set1_pd(-746.0), input);
    const __m256d clamped = _mm256_min_pd(_mm256_set1_pd(710.0), atLeast);
    const __m256d k = _mm256_round_pd(_mm256_mul_pd(clamped, _mm256_set1_pd(detail::k_FdlibmInvLn2)),
                                      _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);

    const __m256d hi = detail::Fnmadd(k, _mm256_set1_pd(detail::k_FdlibmLn2Hi), clamped);
    const __m256d lo = _mm256_mul_pd(k, _mm256_set1_pd(detail::k_FdlibmLn2Lo));
    const __m256d r = _mm256_sub_pd(hi, lo);
    const __m256d t = _mm256_mul_pd(r, r);

    __m256d p = _mm256_set1_pd(detail::k_FdlibmExpP5);
    p = detail::Fmadd(p, t, _mm256_set1_pd(detail::k_FdlibmExpP4));
    p = detail::Fmadd(p, t, _mm256_set1_pd(detail::k_FdlibmExpP3));
    p = detail::Fmadd(p, t, _mm256_set1_pd(detail::k_FdlibmExpP2));
    p = detail::Fmadd(p, t, _mm256_set1_pd(detail::k_FdlibmExpP1));

    const __m256d c = detail::Fnmadd(t, p, r);
    const __m256d correction = _mm256_div_pd(_mm256_mul_pd(r, c), _mm256_sub_pd(_mm256_set1_pd(2.0), c));
    const __m256d reduced = _mm256_sub_pd(_mm256_set1_pd(1.0),
                                          _mm256_sub_pd(_mm256_sub_pd(lo, correction), hi));

    // 2^k in two halves: k reaches 1024, and the subnormal results need k below -1022
    const __m128i exponent = _mm256_cvtpd_epi32(k);
    const __m128i first = _mm_srai_epi32(exponent, 1);
    const __m128i second = _mm_sub_epi32(exponent, first);
    const __m256d scaled = _mm256_mul_pd(reduced, detail::TwoToThe(first));
    return DoubleVector{ _mm256_mul_pd(scaled, detail::TwoToThe(second)) };
}

inline DoubleVector Log(DoubleVector value) noexcept
{
    const __m256d x = value.Data();
    const __m256d subnormal = _mm256_cmp_pd(x, _mm256_set1_pd(0x1p-1022), _CMP_LT_OQ);
    const __m256d normal = _mm256_blendv_pd(x, _mm256_mul_pd(x, _mm256_set1_pd(0x1p54)), subnormal);

    // x = 2^k * m with m in [sqrt(2)/2, sqrt(2)): the bias moves that range to one exponent
    const __m256i toSqrtHalf = _mm256_set1_epi64x(0x3FF0000000000000LL - 0x3FE6A09E00000000LL);
    const __m256i biased = _mm256_add_epi64(_mm256_castpd_si256(normal), toSqrtHalf);
    const __m256i mantissaMask = _mm256_set1_epi64x(0x000FFFFFFFFFFFFFLL);
    const __m256i sqrtHalf = _mm256_set1_epi64x(0x3FE6A09E00000000LL);
    const __m256d m = _mm256_castsi256_pd(
        _mm256_add_epi64(_mm256_and_si256(biased, mantissaMask), sqrtHalf));

    // the exponent field becomes a double by way of the 2^52 bit pattern
    const __m256i twoTo52 = _mm256_set1_epi64x(0x4330000000000000LL);
    const __m256d field = _mm256_castsi256_pd(_mm256_or_si256(_mm256_srli_epi64(biased, 52), twoTo52));
    __m256d k = _mm256_sub_pd(field, _mm256_set1_pd(0x1p52 + 1023.0));
    k = _mm256_sub_pd(k, _mm256_and_pd(subnormal, _mm256_set1_pd(54.0)));

    const __m256d f = _mm256_sub_pd(m, _mm256_set1_pd(1.0));
    const __m256d s = _mm256_div_pd(f, _mm256_add_pd(_mm256_set1_pd(2.0), f));
    const __m256d z = _mm256_mul_pd(s, s);
    const __m256d w = _mm256_mul_pd(z, z);

    __m256d even = _mm256_set1_pd(detail::k_FdlibmLogLg6);
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmLogLg4));
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmLogLg2));
    even = _mm256_mul_pd(even, w);

    __m256d odd = _mm256_set1_pd(detail::k_FdlibmLogLg7);
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmLogLg5));
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmLogLg3));
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmLogLg1));
    odd = _mm256_mul_pd(odd, z);

    const __m256d halfSquare = _mm256_mul_pd(_mm256_mul_pd(_mm256_set1_pd(0.5), f), f);
    const __m256d sum = _mm256_add_pd(halfSquare, _mm256_add_pd(odd, even));
    __m256d result = detail::Fmadd(s, sum, _mm256_mul_pd(k, _mm256_set1_pd(detail::k_FdlibmLn2Lo)));
    result = _mm256_sub_pd(result, halfSquare);
    result = _mm256_add_pd(result, f);
    result = detail::Fmadd(k, _mm256_set1_pd(detail::k_FdlibmLn2Hi), result);

    const double infinity = std::numeric_limits<double>::infinity();
    const __m256d zero = _mm256_setzero_pd();
    // +inf and NaN go through
    result = _mm256_blendv_pd(result, x, _mm256_cmp_pd(x, _mm256_set1_pd(infinity), _CMP_NLT_UQ));
    result = _mm256_blendv_pd(result,
                              _mm256_set1_pd(std::numeric_limits<double>::quiet_NaN()),
                              _mm256_cmp_pd(x, zero, _CMP_LT_OQ));
    result = _mm256_blendv_pd(result, _mm256_set1_pd(-infinity), _mm256_cmp_pd(x, zero, _CMP_EQ_OQ));
    return DoubleVector{ result };
}

inline DoubleVector Pow(DoubleVector base, DoubleVector exponent) noexcept
{
    return Exp(exponent * Log(base));
}

inline DoubleVector ASin(DoubleVector value) noexcept
{
    const __m256d x = value.Data();
    const __m256d signMask = _mm256_set1_pd(-0.0);
    const __m256d magnitude = _mm256_andnot_pd(signMask, x);
    const __m256d isSmall = _mm256_cmp_pd(magnitude, _mm256_set1_pd(0.5), _CMP_LT_OQ);

    // z is x^2 below a half, and (1 - |x|) / 2 above it
    const __m256d half = _mm256_set1_pd(0.5);
    const __m256d folded = _mm256_mul_pd(_mm256_sub_pd(_mm256_set1_pd(1.0), magnitude), half);
    const __m256d z = _mm256_blendv_pd(folded, _mm256_mul_pd(x, x), isSmall);
    const __m256d ratio = detail::FdlibmAsinRatio(z);
    const __m256d small = detail::Fmadd(x, ratio, x);

    const __m256d s = _mm256_sqrt_pd(z);
    const __m256d two = _mm256_set1_pd(2.0);
    const __m256d pio2Hi = _mm256_set1_pd(detail::k_FdlibmPio2Hi);
    const __m256d pio2Lo = _mm256_set1_pd(detail::k_FdlibmPio2Lo);

    // next to 1
    const __m256d nearSum = _mm256_mul_pd(two, detail::Fmadd(s, ratio, s));
    const __m256d nearOne = _mm256_sub_pd(pio2Hi, _mm256_sub_pd(nearSum, pio2Lo));

    // from 0.5 to 0.975: s is split into df + c to keep the low bits
    const __m256d df = detail::ClearLowWord(s);
    const __m256d c = _mm256_div_pd(detail::Fnmadd(df, df, z), _mm256_add_pd(s, df));
    const __m256d pio4Hi = _mm256_set1_pd(detail::k_FdlibmPio4Hi);
    const __m256d p = _mm256_sub_pd(_mm256_mul_pd(_mm256_mul_pd(two, s), ratio),
                                    _mm256_sub_pd(pio2Lo, _mm256_mul_pd(two, c)));
    const __m256d q = _mm256_sub_pd(pio4Hi, _mm256_mul_pd(two, df));
    const __m256d middle = _mm256_sub_pd(pio4Hi, _mm256_sub_pd(p, q));

    const __m256d isNearOne = _mm256_cmp_pd(magnitude, _mm256_set1_pd(0.975), _CMP_GE_OQ);
    const __m256d large = _mm256_or_pd(_mm256_blendv_pd(middle, nearOne, isNearOne),
                                       _mm256_and_pd(x, signMask));
    return DoubleVector{ _mm256_blendv_pd(large, small, isSmall) };
}

inline DoubleVector ACos(DoubleVector value) noexcept
{
    const __m256d x = value.Data();
    const __m256d magnitude = _mm256_andnot_pd(_mm256_set1_pd(-0.0), x);
    const __m256d isSmall = _mm256_cmp_pd(magnitude, _mm256_set1_pd(0.5), _CMP_LT_OQ);

    const __m256d half = _mm256_set1_pd(0.5);
    const __m256d folded = _mm256_mul_pd(_mm256_sub_pd(_mm256_set1_pd(1.0), magnitude), half);
    const __m256d z = _mm256_blendv_pd(folded, _mm256_mul_pd(x, x), isSmall);
    const __m256d ratio = detail::FdlibmAsinRatio(z);
    const __m256d pio2Hi = _mm256_set1_pd(detail::k_FdlibmPio2Hi);
    const __m256d pio2Lo = _mm256_set1_pd(detail::k_FdlibmPio2Lo);
    const __m256d two = _mm256_set1_pd(2.0);

    const __m256d small = _mm256_sub_pd(pio2Hi, _mm256_sub_pd(x, detail::Fnmadd(x, ratio, pio2Lo)));

    const __m256d s = _mm256_sqrt_pd(z);
    const __m256d product = _mm256_mul_pd(ratio, s);

    // x <= -0.5
    const __m256d negativeSum = _mm256_add_pd(s, _mm256_sub_pd(product, pio2Lo));
    const __m256d negative = _mm256_mul_pd(two, _mm256_sub_pd(pio2Hi, negativeSum));

    // x >= 0.5. At x = 1 the correction is 0 / 0, so it is masked to zero there
    const __m256d df = detail::ClearLowWord(s);
    const __m256d quotient = _mm256_div_pd(detail::Fnmadd(df, df, z), _mm256_add_pd(s, df));
    const __m256d c = _mm256_andnot_pd(_mm256_cmp_pd(z, _mm256_setzero_pd(), _CMP_EQ_OQ), quotient);
    const __m256d positive = _mm256_mul_pd(two, _mm256_add_pd(df, _mm256_add_pd(product, c)));

    const __m256d isNegative = _mm256_cmp_pd(x, _mm256_setzero_pd(), _CMP_LT_OQ);
    const __m256d large = _mm256_blendv_pd(positive, negative, isNegative);
    return DoubleVector{ _mm256_blendv_pd(large, small, isSmall) };
}

inline DoubleVector ATan2(DoubleVector y, DoubleVector x) noexcept
{
    const __m256d signMask = _mm256_set1_pd(-0.0);
    const __m256d one = _mm256_set1_pd(1.0);
    __m256d absX = _mm256_andnot_pd(signMask, x.Data());
    __m256d absY = _mm256_andnot_pd(signMask, y.Data());

    // two infinities give the same angle as (1, 1)
    const __m256d infinity = _mm256_set1_pd(std::numeric_limits<double>::infinity());
    const __m256d bothInfinite = _mm256_and_pd(_mm256_cmp_pd(absX, infinity, _CMP_EQ_OQ),
                                               _mm256_cmp_pd(absY, infinity, _CMP_EQ_OQ));
    absX = _mm256_blendv_pd(absX, one, bothInfinite);
    absY = _mm256_blendv_pd(absY, one, bothInfinite);

    const __m256d isSwapped = _mm256_cmp_pd(absY, absX, _CMP_GT_OQ);
    __m256d smaller = _mm256_min_pd(absX, absY);
    __m256d larger = _mm256_max_pd(absX, absY);

    // min + max must not overflow
    const __m256d isHuge = _mm256_cmp_pd(larger, _mm256_set1_pd(0x1p1020), _CMP_GT_OQ);
    const __m256d scale = _mm256_blendv_pd(one, _mm256_set1_pd(0.25), isHuge);
    smaller = _mm256_mul_pd(smaller, scale);
    larger = _mm256_mul_pd(larger, scale);

    // atan(min / max) = pi/4 + atan((min - max) / (min + max)), with one division for both forms
    const __m256d limit = _mm256_mul_pd(larger, _mm256_set1_pd(detail::k_TanPiOver8));
    const __m256d isReduced = _mm256_cmp_pd(smaller, limit, _CMP_GT_OQ);
    const __m256d numerator = _mm256_blendv_pd(smaller, _mm256_sub_pd(smaller, larger), isReduced);
    __m256d denominator = _mm256_blendv_pd(larger, _mm256_add_pd(smaller, larger), isReduced);
    // (0, 0) gives t = 0 / 1
    denominator = _mm256_blendv_pd(denominator, one, _mm256_cmp_pd(larger, _mm256_setzero_pd(), _CMP_EQ_OQ));
    const __m256d t = _mm256_div_pd(numerator, denominator);

    const __m256d z = _mm256_mul_pd(t, t);
    const __m256d w = _mm256_mul_pd(z, z);

    __m256d even = _mm256_set1_pd(detail::k_FdlibmAtanT10);
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmAtanT8));
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmAtanT6));
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmAtanT4));
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmAtanT2));
    even = detail::Fmadd(even, w, _mm256_set1_pd(detail::k_FdlibmAtanT0));
    even = _mm256_mul_pd(even, z);

    __m256d odd = _mm256_set1_pd(detail::k_FdlibmAtanT9);
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmAtanT7));
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmAtanT5));
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmAtanT3));
    odd = detail::Fmadd(odd, w, _mm256_set1_pd(detail::k_FdlibmAtanT1));
    odd = _mm256_mul_pd(odd, w);

    const __m256d polynomial = detail::Fnmadd(t, _mm256_add_pd(even, odd), t);

    // the angle is quarters * pi/4 plus or minus the polynomial
    const __m256d xSign = x.Data();
    __m256d quarters = _mm256_and_pd(isReduced, one);
    quarters = _mm256_blendv_pd(quarters, _mm256_sub_pd(_mm256_set1_pd(2.0), quarters), isSwapped);
    // blendv reads the sign bit, so x itself selects the lanes with a negative x, -0.0 included
    quarters = _mm256_blendv_pd(quarters, _mm256_sub_pd(_mm256_set1_pd(4.0), quarters), xSign);
    const __m256d flip = _mm256_and_pd(_mm256_xor_pd(isSwapped, xSign), signMask);
    const __m256d term = _mm256_xor_pd(polynomial, flip);

    const __m256d low = detail::Fmadd(quarters, _mm256_set1_pd(detail::k_FdlibmPio4Lo), term);
    __m256d angle = detail::Fmadd(quarters, _mm256_set1_pd(detail::k_FdlibmPio4Hi), low);
    angle = _mm256_or_pd(angle, _mm256_and_pd(y.Data(), signMask));

    // min and max drop a NaN, so put it back
    const __m256d isNaN = _mm256_cmp_pd(x.Data(), y.Data(), _CMP_UNORD_Q);
    return DoubleVector{ _mm256_blendv_pd(angle, _mm256_add_pd(x.Data(), y.Data()), isNaN) };
}

inline DoubleVector Lerp(DoubleVector from, DoubleVector to, DoubleVector t) noexcept
{
    const DoubleVector zero = DoubleVector::Zero();
    const DoubleVector one = DoubleVector::Replicate(1.0);

    // clang fuses these sums inside std::lerp, and cl does not
#if defined(__clang__)
    const DoubleVector along = t.MultiplyAdd(to - from, from);
    const DoubleVector mixed = t.MultiplyAdd(to, (one - t) * from);
#else
    const DoubleVector along = from + (t * (to - from));
    const DoubleVector mixed = (t * to) + ((one - t) * from);
#endif

    // the branches of the library: past the end is the end, and t = 1 gives the end exactly
    const DoubleVector rising = Select(along.CompareGreater(to), along, to);
    const DoubleVector falling = Select(to.CompareGreater(along), along, to);
    const DoubleVector monotonic = Select(to.CompareGreater(from), falling, rising);
    const DoubleVector sameSign = Select(t.CompareGreaterOrEqual(one), monotonic, to);
    const VectorMaskD signsDiffer = (zero.CompareGreaterOrEqual(from) & to.CompareGreaterOrEqual(zero)) |
                                    (from.CompareGreaterOrEqual(zero) & zero.CompareGreaterOrEqual(to));
    return Select(signsDiffer, sameSign, mixed);
}

// ============================================================================
// DoubleVector3x4 (AVX2)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Replicate(const Double3& point) noexcept
{
    return DoubleVector3x4
    {
        DoubleVector::Replicate(point.x),
        DoubleVector::Replicate(point.y),
        DoubleVector::Replicate(point.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Load4(
    const Double3& p0,
    const Double3& p1,
    const Double3& p2,
    const Double3& p3) noexcept
{
    const __m128d xy0 = _mm_loadu_pd(&p0.x);
    const __m128d xy1 = _mm_loadu_pd(&p1.x);
    const __m128d xy2 = _mm_loadu_pd(&p2.x);
    const __m128d xy3 = _mm_loadu_pd(&p3.x);

    const __m128d x01 = _mm_unpacklo_pd(xy0, xy1);
    const __m128d y01 = _mm_unpackhi_pd(xy0, xy1);
    const __m128d x23 = _mm_unpacklo_pd(xy2, xy3);
    const __m128d y23 = _mm_unpackhi_pd(xy2, xy3);

    const __m128d z01 = _mm_loadh_pd(_mm_load_sd(&p0.z), &p1.z);
    const __m128d z23 = _mm_loadh_pd(_mm_load_sd(&p2.z), &p3.z);

    return DoubleVector3x4
    {
        DoubleVector{ detail::Combine128(x01, x23) },
        DoubleVector{ detail::Combine128(y01, y23) },
        DoubleVector{ detail::Combine128(z01, z23) }
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Load4Contiguous(const Double3* points) noexcept
{
    const double* base = &points[0].x;
    const __m256d v0 = _mm256_loadu_pd(base + 0); // [x0, y0, z0, x1]
    const __m256d v1 = _mm256_loadu_pd(base + 4); // [y1, z1, x2, y2]
    const __m256d v2 = _mm256_loadu_pd(base + 8); // [z2, x3, y3, z3]

    const __m256d t0 = _mm256_permute2f128_pd(v0, v1, 0x30); // [x0, y0, x2, y2]
    const __m256d t1 = _mm256_permute2f128_pd(v0, v2, 0x21); // [z0, x1, z2, x3]
    const __m256d t2 = _mm256_permute2f128_pd(v1, v2, 0x30); // [y1, z1, y3, z3]

    return DoubleVector3x4
    {
        DoubleVector{ _mm256_shuffle_pd(t0, t1, 0xA) }, // [x0, x1, x2, x3]
        DoubleVector{ _mm256_shuffle_pd(t0, t2, 0x5) }, // [y0, y1, y2, y3]
        DoubleVector{ _mm256_shuffle_pd(t1, t2, 0xA) }  // [z0, z1, z2, z3]
    };
}

DD_MATH_FORCEINLINE void DoubleVector3x4::StoreRelativeFloat4(
    const Double3& origin,
    Float4& out0,
    Float4& out1,
    Float4& out2,
    Float4& out3,
    DoubleVector w_lanes) const noexcept
{
    // Subtract in double SoA, narrow to float BEFORE transposing (128-bit shuffles)
    const __m128 fx = _mm256_cvtpd_ps(_mm256_sub_pd(x.Data(), _mm256_set1_pd(origin.x)));
    const __m128 fy = _mm256_cvtpd_ps(_mm256_sub_pd(y.Data(), _mm256_set1_pd(origin.y)));
    const __m128 fz = _mm256_cvtpd_ps(_mm256_sub_pd(z.Data(), _mm256_set1_pd(origin.z)));
    const __m128 fw = _mm256_cvtpd_ps(w_lanes.Data());

    const __m128 t0 = _mm_unpacklo_ps(fx, fy); // [x0, y0, x1, y1]
    const __m128 t1 = _mm_unpackhi_ps(fx, fy); // [x2, y2, x3, y3]
    const __m128 t2 = _mm_unpacklo_ps(fz, fw); // [z0, w0, z1, w1]
    const __m128 t3 = _mm_unpackhi_ps(fz, fw); // [z2, w2, z3, w3]

    _mm_storeu_ps(&out0.x, _mm_movelh_ps(t0, t2));
    _mm_storeu_ps(&out1.x, _mm_movehl_ps(t2, t0));
    _mm_storeu_ps(&out2.x, _mm_movelh_ps(t1, t3));
    _mm_storeu_ps(&out3.x, _mm_movehl_ps(t3, t1));
}

DD_MATH_FORCEINLINE void DoubleVector3x4::StoreRelativeFloat4Contiguous(
    const Double3& origin,
    Float4* out_points,
    DoubleVector w_lanes) const noexcept
{
    StoreRelativeFloat4(origin, out_points[0], out_points[1], out_points[2], out_points[3], w_lanes);
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator+(const DoubleVector3x4& rhs) const noexcept
{
    return DoubleVector3x4{ x + rhs.x, y + rhs.y, z + rhs.z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator-(const DoubleVector3x4& rhs) const noexcept
{
    return DoubleVector3x4{ x - rhs.x, y - rhs.y, z - rhs.z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator-() const noexcept
{
    return DoubleVector3x4{ -x, -y, -z };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator*(double scalar) const noexcept
{
    const DoubleVector s = DoubleVector::Replicate(scalar);
    return DoubleVector3x4{ x * s, y * s, z * s };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator*(DoubleVector lane_scale) const noexcept
{
    return DoubleVector3x4{ x * lane_scale, y * lane_scale, z * lane_scale };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    const DoubleVector3x4& factor,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4
    {
        x.MultiplyAdd(factor.x, addend.x),
        y.MultiplyAdd(factor.y, addend.y),
        z.MultiplyAdd(factor.z, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    DoubleVector lane_scale,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4
    {
        x.MultiplyAdd(lane_scale, addend.x),
        y.MultiplyAdd(lane_scale, addend.y),
        z.MultiplyAdd(lane_scale, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::Dot(const DoubleVector3x4& other) const noexcept
{
    const __m256d prodX = _mm256_mul_pd(x.Data(), other.x.Data());
    const __m256d sumXy = detail::Fmadd(y.Data(), other.y.Data(), prodX);
    return DoubleVector{ detail::Fmadd(z.Data(), other.z.Data(), sumXy) };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Cross(const DoubleVector3x4& other) const noexcept
{
    const __m256d crossX = detail::Fmsub(y.Data(), other.z.Data(), _mm256_mul_pd(z.Data(), other.y.Data()));
    const __m256d crossY = detail::Fmsub(z.Data(), other.x.Data(), _mm256_mul_pd(x.Data(), other.z.Data()));
    const __m256d crossZ = detail::Fmsub(x.Data(), other.y.Data(), _mm256_mul_pd(y.Data(), other.x.Data()));
    return DoubleVector3x4{ DoubleVector{ crossX }, DoubleVector{ crossY }, DoubleVector{ crossZ } };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::LengthSq() const noexcept
{
    return Dot(*this);
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::Length() const noexcept
{
    return LengthSq().Sqrt();
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Normalize() const noexcept
{
    const DoubleVector lenSq = LengthSq();
    const VectorMaskD nonzero = lenSq.CompareGreater(DoubleVector::Zero());
    const DoubleVector invLen = Select(nonzero, DoubleVector::Zero(), DoubleVector::Replicate(1.0) / lenSq.Sqrt());
    return DoubleVector3x4{ x * invLen, y * invLen, z * invLen };
}

// ============================================================================
// Batch Frustum Culling (AVX2)
// ============================================================================

template <size_t PlaneCount>
DD_MATH_FORCEINLINE VectorMaskD DoubleFrustumSoA::SpheresOutside(
    const DoubleVector3x4& centers,
    DoubleVector radii) const noexcept
{
    static_assert(PlaneCount >= 1u && PlaneCount <= 6u, "PlaneCount must be in [1, 6]");
    const DoubleVector negRadii = -radii;
    VectorMaskD outside = VectorMaskD::AllClear();

    for (size_t i = 0u; i < PlaneCount; ++i)
    {
        // signed_dist = nx*cx + ny*cy + nz*cz + w  (3 FMAs per plane)
        __m256d dist = detail::Fmadd(centers.x.Data(), _mm256_broadcast_sd(&nx[i]), _mm256_broadcast_sd(&w[i]));
        dist = detail::Fmadd(centers.y.Data(), _mm256_broadcast_sd(&ny[i]), dist);
        dist = detail::Fmadd(centers.z.Data(), _mm256_broadcast_sd(&nz[i]), dist);

        outside |= DoubleVector{ dist }.CompareLess(negRadii);
    }

    return outside;
}

DD_MATH_FORCEINLINE DoubleMatrix::DoubleMatrix() noexcept
    : data{ _mm256_setzero_pd(), _mm256_setzero_pd(), _mm256_setzero_pd(), _mm256_setzero_pd() }
{
}

DD_MATH_FORCEINLINE DoubleMatrix::DoubleMatrix(
    DoubleVector row0,
    DoubleVector row1,
    DoubleVector row2,
    DoubleVector row3) noexcept
    : data{ row0.Data(), row1.Data(), row2.Data(), row3.Data() }
{
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::GetRow(size_t index) const noexcept
{
    assert(index < 4u);
    return DoubleVector{ data[index] };
}

DD_MATH_FORCEINLINE void DoubleMatrix::SetRow(size_t index, DoubleVector row) noexcept
{
    assert(index < 4u);
    data[index] = row.Data();
}

// 4x4 Matrix-Matrix multiply: 4 independent vertical-FMA chains
DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::operator*(const DoubleMatrix& rhs) const noexcept
{
    const __m256d b0 = rhs.data[0];
    const __m256d b1 = rhs.data[1];
    const __m256d b2 = rhs.data[2];
    const __m256d b3 = rhs.data[3];

    auto mulRow = [&](__m256d r) noexcept -> __m256d
    {
        const __m256d rx = _mm256_permute4x64_pd(r, _MM_SHUFFLE(0, 0, 0, 0));
        const __m256d ry = _mm256_permute4x64_pd(r, _MM_SHUFFLE(1, 1, 1, 1));
        const __m256d rz = _mm256_permute4x64_pd(r, _MM_SHUFFLE(2, 2, 2, 2));
        const __m256d rw = _mm256_permute4x64_pd(r, _MM_SHUFFLE(3, 3, 3, 3));

        __m256d acc = _mm256_mul_pd(rx, b0);
        acc = detail::Fmadd(ry, b1, acc);
        acc = detail::Fmadd(rz, b2, acc);
        acc = detail::Fmadd(rw, b3, acc);
        return acc;
    };

    return DoubleMatrix
    {
        mulRow(data[0]),
        mulRow(data[1]),
        mulRow(data[2]),
        mulRow(data[3])
    };
}

// Column-vector 4x4 multiply: M * v
DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::operator*(DoubleVector vec) const noexcept
{
    const __m256d v = vec.Data();
    const __m256d p0 = _mm256_mul_pd(data[0], v);
    const __m256d p1 = _mm256_mul_pd(data[1], v);
    const __m256d p2 = _mm256_mul_pd(data[2], v);
    const __m256d p3 = _mm256_mul_pd(data[3], v);
    return DoubleVector{ detail::HorizontalSum4(p0, p1, p2, p3) };
}

// Upper 3x3 multiply: R * v (ignores input w, outputs w = 0)
DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3(DoubleVector vec) const noexcept
{
    const __m256d maskXyz = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, -1, 0));
    const __m256d v = _mm256_and_pd(vec.Data(), maskXyz);
    const __m256d p0 = _mm256_mul_pd(data[0], v);
    const __m256d p1 = _mm256_mul_pd(data[1], v);
    const __m256d p2 = _mm256_mul_pd(data[2], v);
    return DoubleVector{ detail::HorizontalSum4(p0, p1, p2, _mm256_setzero_pd()) };
}

// Upper 3x3 transposed multiply: R^T * v (zero horizontal ops — ideal for batch transforms too)
DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3Transposed(DoubleVector vec) const noexcept
{
    const __m256d vx = vec.SplatX().Data();
    const __m256d vy = vec.SplatY().Data();
    const __m256d vz = vec.SplatZ().Data();
    const __m256d maskXyz = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, -1, 0));

    __m256d acc = _mm256_mul_pd(data[0], vx);
    acc = detail::Fmadd(data[1], vy, acc);
    acc = detail::Fmadd(data[2], vz, acc);
    return DoubleVector{ _mm256_and_pd(acc, maskXyz) };
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::Transpose() const noexcept
{
    const __m256d t0 = _mm256_unpacklo_pd(data[0], data[1]);
    const __m256d t1 = _mm256_unpackhi_pd(data[0], data[1]);
    const __m256d t2 = _mm256_unpacklo_pd(data[2], data[3]);
    const __m256d t3 = _mm256_unpackhi_pd(data[2], data[3]);

    return DoubleMatrix{
        _mm256_permute2f128_pd(t0, t2, 0x20),
        _mm256_permute2f128_pd(t1, t3, 0x20),
        _mm256_permute2f128_pd(t0, t2, 0x31),
        _mm256_permute2f128_pd(t1, t3, 0x31)
    };
}

// 2x2 block adjugate inverse (Schur-free: handles singular sub-blocks like reverse-Z projection)
// left regular inline: give optimizer freedom, as this has a lot of live registers!
inline DoubleMatrix DoubleMatrix::Inverse() const noexcept
{
    const __m256d r0 = data[0];
    const __m256d r1 = data[1];
    const __m256d r2 = data[2];
    const __m256d r3 = data[3];

    // Partition into four 2x2 blocks: [ A B; C D ]
    const __m256d a = _mm256_permute2f128_pd(r0, r1, 0x20);
    const __m256d b = _mm256_permute2f128_pd(r0, r1, 0x31);
    const __m256d c = _mm256_permute2f128_pd(r2, r3, 0x20);
    const __m256d d = _mm256_permute2f128_pd(r2, r3, 0x31);

    // Compute all four 2x2 determinants simultaneously: dets = (|A|, |C|, |B|, |D|)
    const __m256d detA0C0B0D0 = _mm256_unpacklo_pd(r0, r2);
    const __m256d detA3C3B3D3 = _mm256_unpackhi_pd(r1, r3);
    const __m256d detA1C1B1D1 = _mm256_unpackhi_pd(r0, r2);
    const __m256d detA2C2B2D2 = _mm256_unpacklo_pd(r1, r3);
    const __m256d dets = detail::Fmsub(detA0C0B0D0, detA3C3B3D3, _mm256_mul_pd(detA1C1B1D1, detA2C2B2D2));

    const __m256d detA = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(0, 0, 0, 0));
    const __m256d detC = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(1, 1, 1, 1));
    const __m256d detB = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(2, 2, 2, 2));
    const __m256d detD = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(3, 3, 3, 3));

    const __m256d dc = detail::Mat2AdjMul(d, c); // D# * C
    const __m256d ab = detail::Mat2AdjMul(a, b); // A# * B

    // Adjugate pre-blocks before final 2x2 adjugate flip:
    const __m256d xRaw = _mm256_sub_pd(_mm256_mul_pd(detD, a), detail::Mat2Mul(b, dc));
    const __m256d wRaw = _mm256_sub_pd(_mm256_mul_pd(detA, d), detail::Mat2Mul(c, ab));
    const __m256d yRaw = _mm256_sub_pd(_mm256_mul_pd(detC, b), detail::Mat2MulAdj(a, dc));
    const __m256d zRaw = _mm256_sub_pd(_mm256_mul_pd(detB, c), detail::Mat2MulAdj(d, ab));

    // |M| = |A||D| + |B||C| - tr((A# * B)(D# * C))
    const __m256d dcT = _mm256_permute4x64_pd(dc, _MM_SHUFFLE(3, 1, 2, 0));
    const double trace = DoubleVector{ ab }.Dot<4>(DoubleVector{ dcT });
    const double detM = (_mm_cvtsd_f64(_mm256_castpd256_pd128(detA)) * _mm_cvtsd_f64(_mm256_castpd256_pd128(detD)))
                       + (_mm_cvtsd_f64(_mm256_castpd256_pd128(detB)) * _mm_cvtsd_f64(_mm256_castpd256_pd128(detC)))
                       - trace;

    const double invDet = 1.0 / detM;
    const __m256d adjScale = _mm256_setr_pd(invDet, -invDet, -invDet, invDet);

    // Apply 2x2 adjugate permutation (3, 1, 2, 0) and scale by (+, -, -, +) / |M|
    constexpr int kAdjOrder = _MM_SHUFFLE(0, 2, 1, 3);
    const __m256d r00 = _mm256_mul_pd(_mm256_permute4x64_pd(xRaw, kAdjOrder), adjScale);
    const __m256d r01 = _mm256_mul_pd(_mm256_permute4x64_pd(zRaw, kAdjOrder), adjScale);
    const __m256d r10 = _mm256_mul_pd(_mm256_permute4x64_pd(yRaw, kAdjOrder), adjScale);
    const __m256d r11 = _mm256_mul_pd(_mm256_permute4x64_pd(wRaw, kAdjOrder), adjScale);

    return DoubleMatrix
    {
        _mm256_permute2f128_pd(r00, r01, 0x20),
        _mm256_permute2f128_pd(r00, r01, 0x31),
        _mm256_permute2f128_pd(r10, r11, 0x20),
        _mm256_permute2f128_pd(r10, r11, 0x31)
    };
}

// same as above: leave inline. give optimizer freedom for register allocation and instruction scheduling
inline double DoubleMatrix::Determinant() const noexcept
{
    const __m256d r0 = data[0];
    const __m256d r1 = data[1];
    const __m256d r2 = data[2];
    const __m256d r3 = data[3];

    const __m256d a = _mm256_permute2f128_pd(r0, r1, 0x20);
    const __m256d b = _mm256_permute2f128_pd(r0, r1, 0x31);
    const __m256d c = _mm256_permute2f128_pd(r2, r3, 0x20);
    const __m256d d = _mm256_permute2f128_pd(r2, r3, 0x31);

    const __m256d dets = detail::Fmsub(
        _mm256_unpacklo_pd(r0, r2),
        _mm256_unpackhi_pd(r1, r3),
        _mm256_mul_pd(_mm256_unpackhi_pd(r0, r2), _mm256_unpacklo_pd(r1, r3)));

    const __m256d ab = detail::Mat2AdjMul(a, b);
    const __m256d dc = detail::Mat2AdjMul(d, c);
    const __m256d dcT = _mm256_permute4x64_pd(dc, _MM_SHUFFLE(3, 1, 2, 0));

    const DoubleVector dvec{ dets };
    return (dvec.x() * dvec.w()) + (dvec.z() * dvec.y()) - DoubleVector{ ab }.Dot<4>(DoubleVector{ dcT });
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::Identity() noexcept
{
    return DoubleMatrix
    {
        _mm256_setr_pd(1.0, 0.0, 0.0, 0.0),
        _mm256_setr_pd(0.0, 1.0, 0.0, 0.0),
        _mm256_setr_pd(0.0, 0.0, 1.0, 0.0),
        _mm256_setr_pd(0.0, 0.0, 0.0, 1.0)
    };
}

// same as inverse and determinant; leave inline, don't forceinline.
inline DoubleMatrix DoubleMatrix::ViewBasisRH(DoubleVector forward, DoubleVector world_up) noexcept
{
    const DoubleVector fwd = forward.Normalize<3>();
    DoubleVector rightRaw = fwd.Cross(world_up);

    // Fallback when looking nearly parallel to world_up (e.g. straight down at poles)
    if (rightRaw.LengthSq<3>() < 1e-16)
    {
        const DoubleVector fallback_up = (std::abs(fwd.y()) < 0.9)
            ? DoubleVector{ 0.0, 1.0, 0.0, 0.0 }
            : DoubleVector{ 1.0, 0.0, 0.0, 0.0 };
        rightRaw = fwd.Cross(fallback_up);
    }

    const DoubleVector right = rightRaw.Normalize<3>();
    const DoubleVector up = right.Cross(fwd);
    const DoubleVector back = -fwd;

    return DoubleMatrix
    {
        right,
        up,
        back,
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

// ============================================================================
// Conversions & Pipeline Helpers (AVX2)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double2& storage, double z, double w) noexcept
{
    const __m128d xy = _mm_loadu_pd(&storage.x);
    const __m128d zw = _mm_set_pd(w, z);
    return DoubleVector{ detail::Combine128(xy, zw) };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double3& storage, double w) noexcept
{
    const __m128d xy = _mm_loadu_pd(&storage.x);
    const __m128d zw = _mm_set_pd(w, storage.z);
    return DoubleVector{ detail::Combine128(xy, zw) };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double4& storage) noexcept
{
    return DoubleVector{ _mm256_loadu_pd(&storage.x) };
}

DD_MATH_FORCEINLINE DoubleMatrix ToDoubleMatrix(const Double3x3& storage) noexcept
{
    return DoubleMatrix
    {
        ToDoubleVector(storage.rows[0], 0.0),
        ToDoubleVector(storage.rows[1], 0.0),
        ToDoubleVector(storage.rows[2], 0.0),
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

DD_MATH_FORCEINLINE DoubleMatrix ToDoubleMatrix(const Double4x4& storage) noexcept
{
    return DoubleMatrix
    {
        _mm256_loadu_pd(&storage.rows[0].x),
        _mm256_loadu_pd(&storage.rows[1].x),
        _mm256_loadu_pd(&storage.rows[2].x),
        _mm256_loadu_pd(&storage.rows[3].x)
    };
}

template <>
DD_MATH_FORCEINLINE Double2 FromDoubleVector<Double2>(DoubleVector vec) noexcept
{
    Double2 out{};
    _mm_storeu_pd(&out.x, _mm256_castpd256_pd128(vec.Data()));
    return out;
}

template <>
DD_MATH_FORCEINLINE Double3 FromDoubleVector<Double3>(DoubleVector vec) noexcept
{
    Double3 out{};
    _mm_storeu_pd(&out.x, _mm256_castpd256_pd128(vec.Data()));
    _mm_store_sd(&out.z, _mm256_extractf128_pd(vec.Data(), 1));
    return out;
}

template <>
DD_MATH_FORCEINLINE Double4 FromDoubleVector<Double4>(DoubleVector vec) noexcept
{
    Double4 out{};
    _mm256_storeu_pd(&out.x, vec.Data());
    return out;
}

template <>
DD_MATH_FORCEINLINE Double3x3 FromDoubleMatrix<Double3x3>(const DoubleMatrix& mat) noexcept
{
    return Double3x3
    {
        FromDoubleVector<Double3>(mat.GetRow(0u)),
        FromDoubleVector<Double3>(mat.GetRow(1u)),
        FromDoubleVector<Double3>(mat.GetRow(2u))
    };
}

template <>
DD_MATH_FORCEINLINE Double4x4 FromDoubleMatrix<Double4x4>(const DoubleMatrix& mat) noexcept
{
    Double4x4 out{};
    _mm256_storeu_pd(&out.rows[0].x, mat.RawRow(0u));
    _mm256_storeu_pd(&out.rows[1].x, mat.RawRow(1u));
    _mm256_storeu_pd(&out.rows[2].x, mat.RawRow(2u));
    _mm256_storeu_pd(&out.rows[3].x, mat.RawRow(3u));
    return out;
}

DD_MATH_FORCEINLINE Double3 Rotate(const Double3x3& rows, const Double3& value) noexcept
{
    const DoubleMatrix rot = ToDoubleMatrix(rows);
    return FromDoubleVector<Double3>(rot.Rotate3(ToDoubleVector(value, 0.0)));
}

DD_MATH_FORCEINLINE Double3 RotateTransposed(const Double3x3& rows, const Double3& value) noexcept
{
    const DoubleMatrix rot = ToDoubleMatrix(rows);
    return FromDoubleVector<Double3>(rot.Rotate3Transposed(ToDoubleVector(value, 0.0)));
}

inline Double3x3 BuildViewBasisRH(const Double3& forward, const Double3& world_up) noexcept
{
    return FromDoubleMatrix<Double3x3>(
        DoubleMatrix::ViewBasisRH(ToDoubleVector(forward, 0.0), ToDoubleVector(world_up, 0.0)));
}

DD_MATH_FORCEINLINE DoubleMatrix CurrentToPreviousClipSIMD(
    const DoubleViewFrame& current,
    const DoubleViewFrame& previous,
    const DoubleMatrix& previous_view_projection) noexcept
{
    // Rp has rows (prev.Rot[0], prev.Rot[1], prev.Rot[2], [0,0,0,1])
    // B  has rows (curr.Rot[0], curr.Rot[1], curr.Rot[2], [shift.xyz, 1])
    // Rp * B^T = [ Rp * Rc^T | Rp * (Oc - Op) ]
    //            [    0      |       1        ]
    const DoubleVector shift = ToDoubleVector(current.Origin, 1.0) - ToDoubleVector(previous.Origin, 0.0);

    const DoubleMatrix rp = ToDoubleMatrix(previous.Rotation);
    const DoubleMatrix rcAndShift
    {
        ToDoubleVector(current.Rotation.rows[0], 0.0),
        ToDoubleVector(current.Rotation.rows[1], 0.0),
        ToDoubleVector(current.Rotation.rows[2], 0.0),
        shift
    };

    const DoubleMatrix toPrevious = rp * rcAndShift.Transpose();
    return previous_view_projection * toPrevious;
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const DoubleMatrix& matrix) noexcept
{
    _mm_storeu_ps(&rows[0].x, _mm256_cvtpd_ps(matrix.RawRow(0u)));
    _mm_storeu_ps(&rows[1].x, _mm256_cvtpd_ps(matrix.RawRow(1u)));
    _mm_storeu_ps(&rows[2].x, _mm256_cvtpd_ps(matrix.RawRow(2u)));
    _mm_storeu_ps(&rows[3].x, _mm256_cvtpd_ps(matrix.RawRow(3u)));
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const Double4x4& matrix) noexcept
{
    _mm_storeu_ps(&rows[0].x, _mm256_cvtpd_ps(_mm256_loadu_pd(&matrix.rows[0].x)));
    _mm_storeu_ps(&rows[1].x, _mm256_cvtpd_ps(_mm256_loadu_pd(&matrix.rows[1].x)));
    _mm_storeu_ps(&rows[2].x, _mm256_cvtpd_ps(_mm256_loadu_pd(&matrix.rows[2].x)));
    _mm_storeu_ps(&rows[3].x, _mm256_cvtpd_ps(_mm256_loadu_pd(&matrix.rows[3].x)));
}

}
