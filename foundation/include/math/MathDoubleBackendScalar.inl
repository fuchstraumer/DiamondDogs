#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    #include "math/MathDouble.hpp"
#endif

namespace math
{

// ============================================================================
// DoubleVector (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector::DoubleVector() noexcept : data{ 0.0, 0.0, 0.0, 0.0 } {}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double x_val, double y_val, double z_val, double w_val) noexcept
    : data{ x_val, y_val, z_val, w_val }
{
}

DD_MATH_FORCEINLINE DoubleVector::DoubleVector(double scalar) noexcept : data{ scalar, scalar, scalar, scalar } {}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const double* ptr) noexcept
{
    return DoubleVector{ ptr[0], ptr[1], ptr[2], ptr[3] };
}

DD_MATH_FORCEINLINE void DoubleVector::Store(double* ptr) const noexcept
{
    ptr[0] = data[0];
    ptr[1] = data[1];
    ptr[2] = data[2];
    ptr[3] = data[3];
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Load(const Double4& value) noexcept
{
    return DoubleVector{ value.x, value.y, value.z, value.w };
}

DD_MATH_FORCEINLINE void DoubleVector::Store(Double4& value) const noexcept
{
    value = Double4{ data[0], data[1], data[2], data[3] };
}

DD_MATH_FORCEINLINE void DoubleVector::Scatter(double* base, IntVector4 index) const noexcept
{
    const auto i = index.Data();

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        base[i[lane]] = data[lane];
    }
}

DD_MATH_FORCEINLINE void DoubleVector::ScatterFloat(float* base, IntVector4 index) const noexcept
{
    const auto i = index.Data();

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        base[i[lane]] = static_cast<float>(data[lane]);
    }
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::LoadFloat(const float* ptr) noexcept
{
    return DoubleVector
    {
        static_cast<double>(ptr[0]),
        static_cast<double>(ptr[1]),
        static_cast<double>(ptr[2]),
        static_cast<double>(ptr[3]),
    };
}

DD_MATH_FORCEINLINE void DoubleVector::StoreFloat(float* ptr) const noexcept
{
    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        ptr[lane] = static_cast<float>(data[lane]);
    }
}

DD_MATH_FORCEINLINE void DoubleVector::StoreInt32(int32_t* ptr) const noexcept
{
    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        ptr[lane] = static_cast<int32_t>(data[lane]);
    }
}

DD_MATH_FORCEINLINE double DoubleVector::x() const noexcept
{
    return data[0];
}

DD_MATH_FORCEINLINE double DoubleVector::y() const noexcept
{
    return data[1];
}

DD_MATH_FORCEINLINE double DoubleVector::z() const noexcept
{
    return data[2];
}

DD_MATH_FORCEINLINE double DoubleVector::w() const noexcept
{
    return data[3];
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator+(DoubleVector rhs) const noexcept
{
    return { data[0] + rhs.data[0], data[1] + rhs.data[1], data[2] + rhs.data[2], data[3] + rhs.data[3] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-(DoubleVector rhs) const noexcept
{
    return { data[0] - rhs.data[0], data[1] - rhs.data[1], data[2] - rhs.data[2], data[3] - rhs.data[3] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(DoubleVector rhs) const noexcept
{
    return { data[0] * rhs.data[0], data[1] * rhs.data[1], data[2] * rhs.data[2], data[3] * rhs.data[3] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(DoubleVector rhs) const noexcept
{
    return { data[0] / rhs.data[0], data[1] / rhs.data[1], data[2] / rhs.data[2], data[3] / rhs.data[3] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator*(double scalar) const noexcept
{
    return { data[0] * scalar, data[1] * scalar, data[2] * scalar, data[3] * scalar };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator/(double scalar) const noexcept
{
    return { data[0] / scalar, data[1] / scalar, data[2] / scalar, data[3] / scalar };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::operator-() const noexcept
{
    return { -data[0], -data[1], -data[2], -data[3] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::MultiplyAdd(DoubleVector factor, DoubleVector addend) const noexcept
{
    return {
        std::fma(data[0], factor.data[0], addend.data[0]),
        std::fma(data[1], factor.data[1], addend.data[1]),
        std::fma(data[2], factor.data[2], addend.data[2]),
        std::fma(data[3], factor.data[3], addend.data[3])
    };
}

DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator+=(DoubleVector rhs) noexcept { *this = *this + rhs; return *this; }
DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator-=(DoubleVector rhs) noexcept { *this = *this - rhs; return *this; }
DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(DoubleVector rhs) noexcept { *this = *this * rhs; return *this; }
DD_MATH_FORCEINLINE DoubleVector& DoubleVector::operator*=(double scalar) noexcept { *this = *this * scalar; return *this; }

DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatX() const noexcept { return DoubleVector{ data[0] }; }
DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatY() const noexcept { return DoubleVector{ data[1] }; }
DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatZ() const noexcept { return DoubleVector{ data[2] }; }
DD_MATH_FORCEINLINE DoubleVector DoubleVector::SplatW() const noexcept { return DoubleVector{ data[3] }; }

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Cross(DoubleVector other) const noexcept
{
    return DoubleVector{
        (data[1] * other.data[2]) - (data[2] * other.data[1]),
        (data[2] * other.data[0]) - (data[0] * other.data[2]),
        (data[0] * other.data[1]) - (data[1] * other.data[0]),
        0.0
    };
}

template <int N>
DD_MATH_FORCEINLINE double DoubleVector::Dot(DoubleVector other) const noexcept
{
    static_assert(N >= 2 && N <= 4, "DoubleVector::Dot<N> supports N in [2, 4]");
    double sum = (data[0] * other.data[0]) + (data[1] * other.data[1]);
    if constexpr (N >= 3)
    {
        sum += data[2] * other.data[2];
    }
    if constexpr (N == 4)
    {
        sum += data[3] * other.data[3];
    }
    return sum;
}

template <int N>
DD_MATH_FORCEINLINE DoubleVector DoubleVector::DotVec(DoubleVector other) const noexcept
{
    return DoubleVector{ Dot<N>(other) };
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
    const double len_sq = Dot<N>(*this);
    if (!(len_sq > 0.0))
    {
        return Zero();
    }

    const double inv_len = 1.0 / std::sqrt(len_sq);
    return DoubleVector{
        data[0] * inv_len,
        data[1] * inv_len,
        (N >= 3) ? (data[2] * inv_len) : 0.0,
        (N == 4) ? (data[3] * inv_len) : 0.0
    };
}

DD_MATH_FORCEINLINE Float4 DoubleVector::ToFloat4() const noexcept
{
    return Float4{
        static_cast<float>(data[0]),
        static_cast<float>(data[1]),
        static_cast<float>(data[2]),
        static_cast<float>(data[3])
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Zero() noexcept { return DoubleVector{}; }
DD_MATH_FORCEINLINE DoubleVector DoubleVector::Replicate(double scalar) noexcept { return DoubleVector{ scalar }; }

// ============================================================================
// DoubleVector Lane-wise Ops & Comparisons (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Sqrt() const noexcept
{
    return DoubleVector{ std::sqrt(data[0]), std::sqrt(data[1]), std::sqrt(data[2]), std::sqrt(data[3]) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Abs() const noexcept
{
    return DoubleVector{ std::abs(data[0]), std::abs(data[1]), std::abs(data[2]), std::abs(data[3]) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Min(DoubleVector other) const noexcept
{
    return DoubleVector{
        (data[0] < other.data[0]) ? data[0] : other.data[0],
        (data[1] < other.data[1]) ? data[1] : other.data[1],
        (data[2] < other.data[2]) ? data[2] : other.data[2],
        (data[3] < other.data[3]) ? data[3] : other.data[3]
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Max(DoubleVector other) const noexcept
{
    return DoubleVector{
        (data[0] > other.data[0]) ? data[0] : other.data[0],
        (data[1] > other.data[1]) ? data[1] : other.data[1],
        (data[2] > other.data[2]) ? data[2] : other.data[2],
        (data[3] > other.data[3]) ? data[3] : other.data[3]
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Clamp(DoubleVector min_val, DoubleVector max_val) const noexcept
{
    return Max(min_val).Min(max_val);
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] == other.data[0],
        data[1] == other.data[1],
        data[2] == other.data[2],
        data[3] == other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareNotEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] != other.data[0],
        data[1] != other.data[1],
        data[2] != other.data[2],
        data[3] != other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLess(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] < other.data[0],
        data[1] < other.data[1],
        data[2] < other.data[2],
        data[3] < other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLessOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] <= other.data[0],
        data[1] <= other.data[1],
        data[2] <= other.data[2],
        data[3] <= other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreater(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] > other.data[0],
        data[1] > other.data[1],
        data[2] > other.data[2],
        data[3] > other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreaterOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        data[0] >= other.data[0],
        data[1] >= other.data[1],
        data[2] >= other.data[2],
        data[3] >= other.data[3]
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::IsNaN() const noexcept
{
    return VectorMaskD{ {
        std::isnan(data[0]),
        std::isnan(data[1]),
        std::isnan(data[2]),
        std::isnan(data[3])
    } };
}

DD_MATH_FORCEINLINE DoubleVector Select(VectorMaskD mask, DoubleVector when_clear, DoubleVector when_set) noexcept
{
    const auto m = mask.Data();
    const auto c = when_clear.Data();
    const auto s = when_set.Data();
    return DoubleVector{
        m[0] ? s[0] : c[0],
        m[1] ? s[1] : c[1],
        m[2] ? s[2] : c[2],
        m[3] ? s[3] : c[3]
    };
}

// ============================================================================
// DoubleVector conversions, rounding & horizontal ops (Scalar)
// ============================================================================

namespace detail
{

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4FromDouble(double value) noexcept
    {
        // NaN and out-of-range give INT32_MIN, as cvttpd does
        const bool fits = (value > -2147483649.0) && (value < 2147483648.0);
        return fits ? static_cast<int32_t>(value) : INT32_MIN;
    }
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromInt(IntVector4 value) noexcept
{
    const auto v = value.Data();
    return DoubleVector{
        static_cast<double>(v[0]),
        static_cast<double>(v[1]),
        static_cast<double>(v[2]),
        static_cast<double>(v[3])
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromUInt(IntVector4 value) noexcept
{
    const auto v = value.Data();
    return DoubleVector{
        static_cast<double>(static_cast<uint32_t>(v[0])),
        static_cast<double>(static_cast<uint32_t>(v[1])),
        static_cast<double>(static_cast<uint32_t>(v[2])),
        static_cast<double>(static_cast<uint32_t>(v[3]))
    };
}

DD_MATH_FORCEINLINE IntVector4 DoubleVector::ToInt() const noexcept
{
    return IntVector4{
        detail::Int4FromDouble(data[0]),
        detail::Int4FromDouble(data[1]),
        detail::Int4FromDouble(data[2]),
        detail::Int4FromDouble(data[3])
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Gather(const double* base, IntVector4 index) noexcept
{
    const auto i = index.Data();
    return DoubleVector{ base[i[0]], base[i[1]], base[i[2]], base[i[3]] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::GatherFloat(const float* base, IntVector4 index) noexcept
{
    const auto i = index.Data();
    return DoubleVector{
        static_cast<double>(base[i[0]]),
        static_cast<double>(base[i[1]]),
        static_cast<double>(base[i[2]]),
        static_cast<double>(base[i[3]])
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Floor() const noexcept
{
    return DoubleVector{ std::floor(data[0]), std::floor(data[1]), std::floor(data[2]), std::floor(data[3]) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::Truncate() const noexcept
{
    return DoubleVector{ std::trunc(data[0]), std::trunc(data[1]), std::trunc(data[2]), std::trunc(data[3]) };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::RoundHalfAway() const noexcept
{
    return DoubleVector{ std::round(data[0]), std::round(data[1]), std::round(data[2]), std::round(data[3]) };
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalSum() const noexcept
{
    return (data[0] + data[2]) + (data[1] + data[3]);
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMin() const noexcept
{
    const double xz = (data[0] < data[2]) ? data[0] : data[2];
    const double yw = (data[1] < data[3]) ? data[1] : data[3];
    return (xz < yw) ? xz : yw;
}

DD_MATH_FORCEINLINE double DoubleVector::HorizontalMax() const noexcept
{
    const double xz = (data[0] > data[2]) ? data[0] : data[2];
    const double yw = (data[1] > data[3]) ? data[1] : data[3];
    return (xz > yw) ? xz : yw;
}

inline DoubleVector Lerp(DoubleVector from, DoubleVector to, DoubleVector t) noexcept
{
    const auto a = from.Data();
    const auto b = to.Data();
    const auto part = t.Data();
    return DoubleVector{ std::lerp(a[0], b[0], part[0]),
                         std::lerp(a[1], b[1], part[1]),
                         std::lerp(a[2], b[2], part[2]),
                         std::lerp(a[3], b[3], part[3]) };
}

}
