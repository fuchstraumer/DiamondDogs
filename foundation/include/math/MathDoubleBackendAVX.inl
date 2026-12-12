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

DD_MATH_FORCEINLINE DoubleVector::DoubleVector() noexcept : data{ _mm256_setzero_pd() }
{}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double x_val, double y_val, double z_val, double w_val) noexcept
    : data{ _mm256_setr_pd(x_val, y_val, z_val, w_val) }
{
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double scalar) noexcept : data{ _mm256_set1_pd(scalar) }
{}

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

    auto mul_row = [&](__m256d r) noexcept -> __m256d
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

    return DoubleMatrix{
        mul_row(data[0]),
        mul_row(data[1]),
        mul_row(data[2]),
        mul_row(data[3])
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
    const __m256d mask_xyz = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, -1, 0));
    const __m256d v = _mm256_and_pd(vec.Data(), mask_xyz);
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
    const __m256d mask_xyz = _mm256_castsi256_pd(_mm256_setr_epi64x(-1, -1, -1, 0));

    __m256d acc = _mm256_mul_pd(data[0], vx);
    acc = detail::Fmadd(data[1], vy, acc);
    acc = detail::Fmadd(data[2], vz, acc);
    return DoubleVector{ _mm256_and_pd(acc, mask_xyz) };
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
    const __m256d det_a0c0b0d0 = _mm256_unpacklo_pd(r0, r2);
    const __m256d det_a3c3b3d3 = _mm256_unpackhi_pd(r1, r3);
    const __m256d det_a1c1b1d1 = _mm256_unpackhi_pd(r0, r2);
    const __m256d det_a2c2b2d2 = _mm256_unpacklo_pd(r1, r3);
    const __m256d dets = detail::Fmsub(det_a0c0b0d0, det_a3c3b3d3, _mm256_mul_pd(det_a1c1b1d1, det_a2c2b2d2));

    const __m256d det_a = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(0, 0, 0, 0));
    const __m256d det_c = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(1, 1, 1, 1));
    const __m256d det_b = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(2, 2, 2, 2));
    const __m256d det_d = _mm256_permute4x64_pd(dets, _MM_SHUFFLE(3, 3, 3, 3));

    const __m256d dc = detail::Mat2AdjMul(d, c); // D# * C
    const __m256d ab = detail::Mat2AdjMul(a, b); // A# * B

    // Adjugate pre-blocks before final 2x2 adjugate flip:
    const __m256d x_raw = _mm256_sub_pd(_mm256_mul_pd(det_d, a), detail::Mat2Mul(b, dc));
    const __m256d w_raw = _mm256_sub_pd(_mm256_mul_pd(det_a, d), detail::Mat2Mul(c, ab));
    const __m256d y_raw = _mm256_sub_pd(_mm256_mul_pd(det_c, b), detail::Mat2MulAdj(a, dc));
    const __m256d z_raw = _mm256_sub_pd(_mm256_mul_pd(det_b, c), detail::Mat2MulAdj(d, ab));

    // |M| = |A||D| + |B||C| - tr((A# * B)(D# * C))
    const __m256d dc_t = _mm256_permute4x64_pd(dc, _MM_SHUFFLE(3, 1, 2, 0));
    const double trace = DoubleVector{ ab }.Dot<4>(DoubleVector{ dc_t });
    const double det_m = (_mm_cvtsd_f64(_mm256_castpd256_pd128(det_a)) * _mm_cvtsd_f64(_mm256_castpd256_pd128(det_d)))
                       + (_mm_cvtsd_f64(_mm256_castpd256_pd128(det_b)) * _mm_cvtsd_f64(_mm256_castpd256_pd128(det_c)))
                       - trace;

    const double inv_det = 1.0 / det_m;
    const __m256d adj_scale = _mm256_setr_pd(inv_det, -inv_det, -inv_det, inv_det);

    // Apply 2x2 adjugate permutation (3, 1, 2, 0) and scale by (+, -, -, +) / |M|
    constexpr int kAdjOrder = _MM_SHUFFLE(0, 2, 1, 3);
    const __m256d r00 = _mm256_mul_pd(_mm256_permute4x64_pd(x_raw, kAdjOrder), adj_scale);
    const __m256d r01 = _mm256_mul_pd(_mm256_permute4x64_pd(z_raw, kAdjOrder), adj_scale);
    const __m256d r10 = _mm256_mul_pd(_mm256_permute4x64_pd(y_raw, kAdjOrder), adj_scale);
    const __m256d r11 = _mm256_mul_pd(_mm256_permute4x64_pd(w_raw, kAdjOrder), adj_scale);

    return DoubleMatrix{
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
    const __m256d dc_t = _mm256_permute4x64_pd(dc, _MM_SHUFFLE(3, 1, 2, 0));

    const DoubleVector dvec{ dets };
    return (dvec.x() * dvec.w()) + (dvec.z() * dvec.y()) - DoubleVector{ ab }.Dot<4>(DoubleVector{ dc_t });
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::Identity() noexcept
{
    return DoubleMatrix{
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
    DoubleVector right_raw = fwd.Cross(world_up);

    // Fallback when looking nearly parallel to world_up (e.g. straight down at poles)
    if (right_raw.LengthSq<3>() < 1e-16)
    {
        const DoubleVector fallback_up = (std::abs(fwd.y()) < 0.9)
            ? DoubleVector{ 0.0, 1.0, 0.0, 0.0 }
            : DoubleVector{ 1.0, 0.0, 0.0, 0.0 };
        right_raw = fwd.Cross(fallback_up);
    }

    const DoubleVector right = right_raw.Normalize<3>();
    const DoubleVector up = right.Cross(fwd);
    const DoubleVector back = -fwd;

    return DoubleMatrix{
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
    return DoubleMatrix{
        ToDoubleVector(storage.rows[0], 0.0),
        ToDoubleVector(storage.rows[1], 0.0),
        ToDoubleVector(storage.rows[2], 0.0),
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

DD_MATH_FORCEINLINE DoubleMatrix ToDoubleMatrix(const Double4x4& storage) noexcept
{
    return DoubleMatrix{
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
    return Double3x3{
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

DD_MATH_FORCEINLINE Double3x3 BuildViewBasisRH(const Double3& forward, const Double3& world_up) noexcept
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
    const DoubleMatrix rc_and_shift{
        ToDoubleVector(current.Rotation.rows[0], 0.0),
        ToDoubleVector(current.Rotation.rows[1], 0.0),
        ToDoubleVector(current.Rotation.rows[2], 0.0),
        shift
    };

    const DoubleMatrix to_previous = rp * rc_and_shift.Transpose();
    return previous_view_projection * to_previous;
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
