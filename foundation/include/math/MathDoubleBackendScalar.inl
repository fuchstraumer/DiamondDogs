#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
    #include "math/MathDouble.hpp"
#endif

namespace math
{

    // ============================================================================
// VectorMaskD (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE VectorMaskD::VectorMaskD() noexcept : data{ 0u, 0u, 0u, 0u } {}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator&(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ { data[0] & rhs.data[0], data[1] & rhs.data[1], data[2] & rhs.data[2], data[3] & rhs.data[3] } };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator|(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ { data[0] | rhs.data[0], data[1] | rhs.data[1], data[2] | rhs.data[2], data[3] | rhs.data[3] } };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator^(VectorMaskD rhs) const noexcept
{
    return VectorMaskD{ { data[0] ^ rhs.data[0], data[1] ^ rhs.data[1], data[2] ^ rhs.data[2], data[3] ^ rhs.data[3] } };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::operator~() const noexcept
{
    return VectorMaskD{ { ~data[0], ~data[1], ~data[2], ~data[3] } };
}

DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator&=(VectorMaskD rhs) noexcept { *this = *this & rhs; return *this; }
DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator|=(VectorMaskD rhs) noexcept { *this = *this | rhs; return *this; }
DD_MATH_FORCEINLINE VectorMaskD& VectorMaskD::operator^=(VectorMaskD rhs) noexcept { *this = *this ^ rhs; return *this; }

DD_MATH_FORCEINLINE uint32_t VectorMaskD::LaneBits() const noexcept
{
    return ((data[0] != 0u) ? 1u : 0u)
         | ((data[1] != 0u) ? 2u : 0u)
         | ((data[2] != 0u) ? 4u : 0u)
         | ((data[3] != 0u) ? 8u : 0u);
}

template <int N>
DD_MATH_FORCEINLINE bool VectorMaskD::AllTrue() const noexcept
{
    static_assert(N >= 1 && N <= 4, "VectorMaskD::AllTrue<N> supports N in [1, 4]");
    constexpr uint32_t kMask = (1u << N) - 1u;
    return (LaneBits() & kMask) == kMask;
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
    constexpr uint64_t kAll = ~uint64_t{ 0u };
    return VectorMaskD{ { kAll, kAll, kAll, kAll } };
}

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::AllClear() noexcept
{
    return VectorMaskD{};
}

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
    const auto& i = index.Data();

    for (size_t lane = 0u; lane < 4u; ++lane)
    {
        base[i[lane]] = data[lane];
    }
}

DD_MATH_FORCEINLINE void DoubleVector::ScatterFloat(float* base, IntVector4 index) const noexcept
{
    const auto& i = index.Data();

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

namespace detail
{

DD_MATH_FORCEINLINE uint64_t BoolToMask64(bool cond) noexcept
{
    return cond ? ~uint64_t{ 0u } : uint64_t{ 0u };
}

}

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
        detail::BoolToMask64(data[0] == other.data[0]),
        detail::BoolToMask64(data[1] == other.data[1]),
        detail::BoolToMask64(data[2] == other.data[2]),
        detail::BoolToMask64(data[3] == other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareNotEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] != other.data[0]),
        detail::BoolToMask64(data[1] != other.data[1]),
        detail::BoolToMask64(data[2] != other.data[2]),
        detail::BoolToMask64(data[3] != other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLess(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] < other.data[0]),
        detail::BoolToMask64(data[1] < other.data[1]),
        detail::BoolToMask64(data[2] < other.data[2]),
        detail::BoolToMask64(data[3] < other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareLessOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] <= other.data[0]),
        detail::BoolToMask64(data[1] <= other.data[1]),
        detail::BoolToMask64(data[2] <= other.data[2]),
        detail::BoolToMask64(data[3] <= other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreater(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] > other.data[0]),
        detail::BoolToMask64(data[1] > other.data[1]),
        detail::BoolToMask64(data[2] > other.data[2]),
        detail::BoolToMask64(data[3] > other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::CompareGreaterOrEqual(DoubleVector other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] >= other.data[0]),
        detail::BoolToMask64(data[1] >= other.data[1]),
        detail::BoolToMask64(data[2] >= other.data[2]),
        detail::BoolToMask64(data[3] >= other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD DoubleVector::IsNaN() const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(std::isnan(data[0])),
        detail::BoolToMask64(std::isnan(data[1])),
        detail::BoolToMask64(std::isnan(data[2])),
        detail::BoolToMask64(std::isnan(data[3]))
    } };
}

DD_MATH_FORCEINLINE DoubleVector Select(VectorMaskD mask, DoubleVector when_clear, DoubleVector when_set) noexcept
{
    const auto& m = mask.Data();
    const auto& c = when_clear.Data();
    const auto& s = when_set.Data();
    return DoubleVector{
        (m[0] != 0u) ? s[0] : c[0],
        (m[1] != 0u) ? s[1] : c[1],
        (m[2] != 0u) ? s[2] : c[2],
        (m[3] != 0u) ? s[3] : c[3]
    };
}

DD_MATH_FORCEINLINE DoubleSinCosResult SinCos(DoubleVector radians) noexcept
{
    const auto& r = radians.Data();
    return DoubleSinCosResult{
        .Sin = DoubleVector{ std::sin(r[0]), std::sin(r[1]), std::sin(r[2]), std::sin(r[3]) },
        .Cos = DoubleVector{ std::cos(r[0]), std::cos(r[1]), std::cos(r[2]), std::cos(r[3]) }
    };
}

// ============================================================================
// VectorMaskD::LoadBytes & IntVector4 (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE VectorMaskD VectorMaskD::LoadBytes(const uint8_t* ptr) noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(ptr[0] != 0u),
        detail::BoolToMask64(ptr[1] != 0u),
        detail::BoolToMask64(ptr[2] != 0u),
        detail::BoolToMask64(ptr[3] != 0u)
    } };
}

namespace detail
{

    // signed overflow is undefined, so the wrapping operations go through uint32_t
    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4Add(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4Subtract(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4Multiply(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4ShiftLeft(int32_t value, int32_t count) noexcept
    {
        const uint32_t bits = static_cast<uint32_t>(count);
        return (bits > 31u) ? 0 : static_cast<int32_t>(static_cast<uint32_t>(value) << bits);
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4ShiftRight(int32_t value, int32_t count) noexcept
    {
        const uint32_t bits = static_cast<uint32_t>(count);
        return value >> ((bits > 31u) ? 31u : bits);
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t Int4ShiftRightLogical(int32_t value, int32_t count) noexcept
    {
        const uint32_t bits = static_cast<uint32_t>(count);
        return (bits > 31u) ? 0 : static_cast<int32_t>(static_cast<uint32_t>(value) >> bits);
    }
}

DD_MATH_FORCEINLINE IntVector4::IntVector4() noexcept : data{ 0, 0, 0, 0 } {}

DD_MATH_FORCEINLINE IntVector4::IntVector4(int32_t x, int32_t y, int32_t z, int32_t w) noexcept
    : data{ x, y, z, w }
{
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Zero() noexcept
{
    return IntVector4{};
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Replicate(int32_t scalar) noexcept
{
    return IntVector4{ scalar, scalar, scalar, scalar };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Load(const int32_t* ptr) noexcept
{
    return IntVector4{ ptr[0], ptr[1], ptr[2], ptr[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::LoadBytes(const uint8_t* ptr) noexcept
{
    return IntVector4{ ptr[0], ptr[1], ptr[2], ptr[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Gather(const int32_t* base, IntVector4 index) noexcept
{
    return IntVector4{ base[index.data[0]], base[index.data[1]], base[index.data[2]], base[index.data[3]] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::GatherBytes(const uint8_t* base, IntVector4 index) noexcept
{
    return IntVector4{ base[index.data[0]], base[index.data[1]], base[index.data[2]], base[index.data[3]] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Load(const Int4& value) noexcept
{
    return IntVector4{ value.x, value.y, value.z, value.w };
}

DD_MATH_FORCEINLINE void IntVector4::Store(int32_t* ptr) const noexcept
{
    ptr[0] = data[0];
    ptr[1] = data[1];
    ptr[2] = data[2];
    ptr[3] = data[3];
}

DD_MATH_FORCEINLINE void IntVector4::Store(Int4& value) const noexcept
{
    value = Int4{ data[0], data[1], data[2], data[3] };
}

DD_MATH_FORCEINLINE void IntVector4::StoreBytes(uint8_t* ptr) const noexcept
{
    ptr[0] = static_cast<uint8_t>(data[0]);
    ptr[1] = static_cast<uint8_t>(data[1]);
    ptr[2] = static_cast<uint8_t>(data[2]);
    ptr[3] = static_cast<uint8_t>(data[3]);
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator+(IntVector4 rhs) const noexcept
{
    return IntVector4{
        detail::Int4Add(data[0], rhs.data[0]),
        detail::Int4Add(data[1], rhs.data[1]),
        detail::Int4Add(data[2], rhs.data[2]),
        detail::Int4Add(data[3], rhs.data[3])
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator-(IntVector4 rhs) const noexcept
{
    return IntVector4{
        detail::Int4Subtract(data[0], rhs.data[0]),
        detail::Int4Subtract(data[1], rhs.data[1]),
        detail::Int4Subtract(data[2], rhs.data[2]),
        detail::Int4Subtract(data[3], rhs.data[3])
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator*(IntVector4 rhs) const noexcept
{
    return IntVector4{
        detail::Int4Multiply(data[0], rhs.data[0]),
        detail::Int4Multiply(data[1], rhs.data[1]),
        detail::Int4Multiply(data[2], rhs.data[2]),
        detail::Int4Multiply(data[3], rhs.data[3])
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator&(IntVector4 rhs) const noexcept
{
    return IntVector4{ data[0] & rhs.data[0],
                       data[1] & rhs.data[1],
                       data[2] & rhs.data[2],
                       data[3] & rhs.data[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator|(IntVector4 rhs) const noexcept
{
    return IntVector4{ data[0] | rhs.data[0],
                       data[1] | rhs.data[1],
                       data[2] | rhs.data[2],
                       data[3] | rhs.data[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator^(IntVector4 rhs) const noexcept
{
    return IntVector4{ data[0] ^ rhs.data[0],
                       data[1] ^ rhs.data[1],
                       data[2] ^ rhs.data[2],
                       data[3] ^ rhs.data[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::operator~() const noexcept
{
    return IntVector4{ ~data[0], ~data[1], ~data[2], ~data[3] };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftLeft(int32_t count) const noexcept
{
    return IntVector4{
        detail::Int4ShiftLeft(data[0], count),
        detail::Int4ShiftLeft(data[1], count),
        detail::Int4ShiftLeft(data[2], count),
        detail::Int4ShiftLeft(data[3], count)
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftRight(int32_t count) const noexcept
{
    return IntVector4{
        detail::Int4ShiftRight(data[0], count),
        detail::Int4ShiftRight(data[1], count),
        detail::Int4ShiftRight(data[2], count),
        detail::Int4ShiftRight(data[3], count)
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::ShiftRightLogical(int32_t count) const noexcept
{
    return IntVector4{
        detail::Int4ShiftRightLogical(data[0], count),
        detail::Int4ShiftRightLogical(data[1], count),
        detail::Int4ShiftRightLogical(data[2], count),
        detail::Int4ShiftRightLogical(data[3], count)
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Min(IntVector4 other) const noexcept
{
    return IntVector4{
        (data[0] < other.data[0]) ? data[0] : other.data[0],
        (data[1] < other.data[1]) ? data[1] : other.data[1],
        (data[2] < other.data[2]) ? data[2] : other.data[2],
        (data[3] < other.data[3]) ? data[3] : other.data[3]
    };
}

DD_MATH_FORCEINLINE IntVector4 IntVector4::Max(IntVector4 other) const noexcept
{
    return IntVector4{
        (data[0] > other.data[0]) ? data[0] : other.data[0],
        (data[1] > other.data[1]) ? data[1] : other.data[1],
        (data[2] > other.data[2]) ? data[2] : other.data[2],
        (data[3] > other.data[3]) ? data[3] : other.data[3]
    };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareEqual(IntVector4 other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] == other.data[0]),
        detail::BoolToMask64(data[1] == other.data[1]),
        detail::BoolToMask64(data[2] == other.data[2]),
        detail::BoolToMask64(data[3] == other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareNotEqual(IntVector4 other) const noexcept
{
    return ~CompareEqual(other);
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareGreater(IntVector4 other) const noexcept
{
    return VectorMaskD{ {
        detail::BoolToMask64(data[0] > other.data[0]),
        detail::BoolToMask64(data[1] > other.data[1]),
        detail::BoolToMask64(data[2] > other.data[2]),
        detail::BoolToMask64(data[3] > other.data[3])
    } };
}

DD_MATH_FORCEINLINE VectorMaskD IntVector4::CompareLess(IntVector4 other) const noexcept
{
    return other.CompareGreater(*this);
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalSum() const noexcept
{
    const int32_t xz = detail::Int4Add(data[0], data[2]);
    const int32_t yw = detail::Int4Add(data[1], data[3]);
    return detail::Int4Add(xz, yw);
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalMin() const noexcept
{
    const IntVector4 pairs = Min(IntVector4{ data[2], data[3], data[0], data[1] });
    return (pairs.data[0] < pairs.data[1]) ? pairs.data[0] : pairs.data[1];
}

DD_MATH_FORCEINLINE int32_t IntVector4::HorizontalMax() const noexcept
{
    const IntVector4 pairs = Max(IntVector4{ data[2], data[3], data[0], data[1] });
    return (pairs.data[0] > pairs.data[1]) ? pairs.data[0] : pairs.data[1];
}

DD_MATH_FORCEINLINE IntVector4 Select(VectorMaskD mask, IntVector4 when_clear, IntVector4 when_set) noexcept
{
    const auto& m = mask.Data();
    const auto& c = when_clear.Data();
    const auto& s = when_set.Data();
    return IntVector4{
        (m[0] != 0u) ? s[0] : c[0],
        (m[1] != 0u) ? s[1] : c[1],
        (m[2] != 0u) ? s[2] : c[2],
        (m[3] != 0u) ? s[3] : c[3]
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
    const auto& v = value.Data();
    return DoubleVector{
        static_cast<double>(v[0]),
        static_cast<double>(v[1]),
        static_cast<double>(v[2]),
        static_cast<double>(v[3])
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::FromUInt(IntVector4 value) noexcept
{
    const auto& v = value.Data();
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
    const auto& i = index.Data();
    return DoubleVector{ base[i[0]], base[i[1]], base[i[2]], base[i[3]] };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector::GatherFloat(const float* base, IntVector4 index) noexcept
{
    const auto& i = index.Data();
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

// ============================================================================
// Exp, Log, Pow, ASin, ACos, ATan2 (Scalar: std:: per lane)
// ============================================================================

inline DoubleVector Exp(DoubleVector value) noexcept
{
    const auto& v = value.Data();
    return DoubleVector{ std::exp(v[0]), std::exp(v[1]), std::exp(v[2]), std::exp(v[3]) };
}

inline DoubleVector Log(DoubleVector value) noexcept
{
    const auto& v = value.Data();
    return DoubleVector{ std::log(v[0]), std::log(v[1]), std::log(v[2]), std::log(v[3]) };
}

inline DoubleVector Pow(DoubleVector base, DoubleVector exponent) noexcept
{
    const auto& b = base.Data();
    const auto& e = exponent.Data();
    return DoubleVector{ std::pow(b[0], e[0]),
                         std::pow(b[1], e[1]),
                         std::pow(b[2], e[2]),
                         std::pow(b[3], e[3]) };
}

inline DoubleVector ACos(DoubleVector value) noexcept
{
    const auto& v = value.Data();
    return DoubleVector{ std::acos(v[0]), std::acos(v[1]), std::acos(v[2]), std::acos(v[3]) };
}

inline DoubleVector ASin(DoubleVector value) noexcept
{
    const auto& v = value.Data();
    return DoubleVector{ std::asin(v[0]), std::asin(v[1]), std::asin(v[2]), std::asin(v[3]) };
}

inline DoubleVector ATan2(DoubleVector y, DoubleVector x) noexcept
{
    const auto& ys = y.Data();
    const auto& xs = x.Data();
    return DoubleVector{
        std::atan2(ys[0], xs[0]),
        std::atan2(ys[1], xs[1]),
        std::atan2(ys[2], xs[2]),
        std::atan2(ys[3], xs[3])
    };
}

inline DoubleVector Lerp(DoubleVector from, DoubleVector to, DoubleVector t) noexcept
{
    const auto& a = from.Data();
    const auto& b = to.Data();
    const auto& part = t.Data();
    return DoubleVector{ std::lerp(a[0], b[0], part[0]),
                         std::lerp(a[1], b[1], part[1]),
                         std::lerp(a[2], b[2], part[2]),
                         std::lerp(a[3], b[3], part[3]) };
}

// ============================================================================
// DoubleVector3x4 & DoubleFrustumSoA (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Replicate(const Double3& point) noexcept
{
    return DoubleVector3x4{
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
    return DoubleVector3x4{
        DoubleVector{ p0.x, p1.x, p2.x, p3.x },
        DoubleVector{ p0.y, p1.y, p2.y, p3.y },
        DoubleVector{ p0.z, p1.z, p2.z, p3.z }
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Load4Contiguous(const Double3* points) noexcept
{
    return Load4(points[0], points[1], points[2], points[3]);
}

DD_MATH_FORCEINLINE void DoubleVector3x4::StoreRelativeFloat4(
    const Double3& origin,
    Float4& out0,
    Float4& out1,
    Float4& out2,
    Float4& out3,
    DoubleVector w_lanes) const noexcept
{
    const auto& xs = x.Data();
    const auto& ys = y.Data();
    const auto& zs = z.Data();
    const auto& ws = w_lanes.Data();

    out0 = Float4{ static_cast<float>(xs[0] - origin.x), static_cast<float>(ys[0] - origin.y), static_cast<float>(zs[0] - origin.z), static_cast<float>(ws[0]) };
    out1 = Float4{ static_cast<float>(xs[1] - origin.x), static_cast<float>(ys[1] - origin.y), static_cast<float>(zs[1] - origin.z), static_cast<float>(ws[1]) };
    out2 = Float4{ static_cast<float>(xs[2] - origin.x), static_cast<float>(ys[2] - origin.y), static_cast<float>(zs[2] - origin.z), static_cast<float>(ws[2]) };
    out3 = Float4{ static_cast<float>(xs[3] - origin.x), static_cast<float>(ys[3] - origin.y), static_cast<float>(zs[3] - origin.z), static_cast<float>(ws[3]) };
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
    return DoubleVector3x4{ x * scalar, y * scalar, z * scalar };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::operator*(DoubleVector lane_scale) const noexcept
{
    return DoubleVector3x4{ x * lane_scale, y * lane_scale, z * lane_scale };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    const DoubleVector3x4& factor,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4{
        x.MultiplyAdd(factor.x, addend.x),
        y.MultiplyAdd(factor.y, addend.y),
        z.MultiplyAdd(factor.z, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::MultiplyAdd(
    DoubleVector lane_scale,
    const DoubleVector3x4& addend) const noexcept
{
    return DoubleVector3x4{
        x.MultiplyAdd(lane_scale, addend.x),
        y.MultiplyAdd(lane_scale, addend.y),
        z.MultiplyAdd(lane_scale, addend.z)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleVector3x4::Dot(const DoubleVector3x4& other) const noexcept
{
    return z.MultiplyAdd(other.z, y.MultiplyAdd(other.y, x * other.x));
}

DD_MATH_FORCEINLINE DoubleVector3x4 DoubleVector3x4::Cross(const DoubleVector3x4& other) const noexcept
{
    const DoubleVector negatedZy = -(z * other.y);
    const DoubleVector negatedXz = -(x * other.z);
    const DoubleVector negatedYx = -(y * other.x);
    return DoubleVector3x4{
        y.MultiplyAdd(other.z, negatedZy),
        z.MultiplyAdd(other.x, negatedXz),
        x.MultiplyAdd(other.y, negatedYx)
    };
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
    const DoubleVector len_sq = LengthSq();
    const VectorMaskD nonzero = len_sq.CompareGreater(DoubleVector::Zero());
    const DoubleVector inv_len = Select(nonzero, DoubleVector::Zero(), DoubleVector::Replicate(1.0) / len_sq.Sqrt());
    return DoubleVector3x4{ x * inv_len, y * inv_len, z * inv_len };
}

template <size_t PlaneCount>
DD_MATH_FORCEINLINE VectorMaskD DoubleFrustumSoA::SpheresOutside(
    const DoubleVector3x4& centers,
    DoubleVector radii) const noexcept
{
    static_assert(PlaneCount >= 1u && PlaneCount <= 6u, "PlaneCount must be in [1, 6]");
    const DoubleVector neg_radii = -radii;
    VectorMaskD outside = VectorMaskD::AllClear();

    for (size_t i = 0u; i < PlaneCount; ++i)
    {
        const DoubleVector dist = centers.z.MultiplyAdd(
            DoubleVector::Replicate(nz[i]),
            centers.y.MultiplyAdd(
                DoubleVector::Replicate(ny[i]),
                centers.x.MultiplyAdd(DoubleVector::Replicate(nx[i]), DoubleVector::Replicate(w[i]))));

        outside |= dist.CompareLess(neg_radii);
    }

    return outside;
}

// ============================================================================
// DoubleMatrix (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE DoubleMatrix::DoubleMatrix() noexcept : data{} {}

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

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::operator*(const DoubleMatrix& rhs) const noexcept
{
    DoubleMatrix out{};
    for (size_t r = 0u; r < 4u; ++r)
    {
        for (size_t c = 0u; c < 4u; ++c)
        {
            out.data[r][c] = (data[r][0] * rhs.data[0][c])
                           + (data[r][1] * rhs.data[1][c])
                           + (data[r][2] * rhs.data[2][c])
                           + (data[r][3] * rhs.data[3][c]);
        }
    }
    return out;
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::operator*(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<4>(vec),
        GetRow(1u).Dot<4>(vec),
        GetRow(2u).Dot<4>(vec),
        GetRow(3u).Dot<4>(vec)
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3(DoubleVector vec) const noexcept
{
    return DoubleVector{
        GetRow(0u).Dot<3>(vec),
        GetRow(1u).Dot<3>(vec),
        GetRow(2u).Dot<3>(vec),
        0.0
    };
}

DD_MATH_FORCEINLINE DoubleVector DoubleMatrix::Rotate3Transposed(DoubleVector vec) const noexcept
{
    const double vx = vec.x();
    const double vy = vec.y();
    const double vz = vec.z();
    return DoubleVector{
        (data[0][0] * vx) + (data[1][0] * vy) + (data[2][0] * vz),
        (data[0][1] * vx) + (data[1][1] * vy) + (data[2][1] * vz),
        (data[0][2] * vx) + (data[1][2] * vy) + (data[2][2] * vz),
        0.0
    };
}

inline DoubleMatrix DoubleMatrix::Transpose() const noexcept
{
    DoubleMatrix out{};
    for (size_t r = 0u; r < 4u; ++r)
    {
        for (size_t c = 0u; c < 4u; ++c)
        {
            out.data[r][c] = data[c][r];
        }
    }
    return out;
}

inline DoubleMatrix DoubleMatrix::Inverse() const noexcept
{
    // 2x2 sub-determinants (Laplace expansion)
    const double s0 = (data[0][0] * data[1][1]) - (data[1][0] * data[0][1]);
    const double s1 = (data[0][0] * data[1][2]) - (data[1][0] * data[0][2]);
    const double s2 = (data[0][0] * data[1][3]) - (data[1][0] * data[0][3]);
    const double s3 = (data[0][1] * data[1][2]) - (data[1][1] * data[0][2]);
    const double s4 = (data[0][1] * data[1][3]) - (data[1][1] * data[0][3]);
    const double s5 = (data[0][2] * data[1][3]) - (data[1][2] * data[0][3]);

    const double c5 = (data[2][2] * data[3][3]) - (data[3][2] * data[2][3]);
    const double c4 = (data[2][1] * data[3][3]) - (data[3][1] * data[2][3]);
    const double c3 = (data[2][1] * data[3][2]) - (data[3][1] * data[2][2]);
    const double c2 = (data[2][0] * data[3][3]) - (data[3][0] * data[2][3]);
    const double c1 = (data[2][0] * data[3][2]) - (data[3][0] * data[2][2]);
    const double c0 = (data[2][0] * data[3][1]) - (data[3][0] * data[2][1]);

    const double inv_det = 1.0 / ((s0 * c5) - (s1 * c4) + (s2 * c3) + (s3 * c2) - (s4 * c1) + (s5 * c0));

    return DoubleMatrix{
        DoubleVector{
            (( data[1][1] * c5) - (data[1][2] * c4) + (data[1][3] * c3)) * inv_det,
            ((-data[0][1] * c5) + (data[0][2] * c4) - (data[0][3] * c3)) * inv_det,
            (( data[3][1] * s5) - (data[3][2] * s4) + (data[3][3] * s3)) * inv_det,
            ((-data[2][1] * s5) + (data[2][2] * s4) - (data[2][3] * s3)) * inv_det
        },
        DoubleVector{
            ((-data[1][0] * c5) + (data[1][2] * c2) - (data[1][3] * c1)) * inv_det,
            (( data[0][0] * c5) - (data[0][2] * c2) + (data[0][3] * c1)) * inv_det,
            ((-data[3][0] * s5) + (data[3][2] * s2) - (data[3][3] * s1)) * inv_det,
            (( data[2][0] * s5) - (data[2][2] * s2) + (data[2][3] * s1)) * inv_det
        },
        DoubleVector{
            (( data[1][0] * c4) - (data[1][1] * c2) + (data[1][3] * c0)) * inv_det,
            ((-data[0][0] * c4) + (data[0][1] * c2) - (data[0][3] * c0)) * inv_det,
            (( data[3][0] * s4) - (data[3][1] * s2) + (data[3][3] * s0)) * inv_det,
            ((-data[2][0] * s4) + (data[2][1] * s2) - (data[2][3] * s0)) * inv_det
        },
        DoubleVector{
            ((-data[1][0] * c3) + (data[1][1] * c1) - (data[1][2] * c0)) * inv_det,
            (( data[0][0] * c3) - (data[0][1] * c1) + (data[0][2] * c0)) * inv_det,
            ((-data[3][0] * s3) + (data[3][1] * s1) - (data[3][2] * s0)) * inv_det,
            (( data[2][0] * s3) - (data[2][1] * s1) + (data[2][2] * s0)) * inv_det
        }
    };
}

inline double DoubleMatrix::Determinant() const noexcept
{
    const double s0 = (data[0][0] * data[1][1]) - (data[1][0] * data[0][1]);
    const double s1 = (data[0][0] * data[1][2]) - (data[1][0] * data[0][2]);
    const double s2 = (data[0][0] * data[1][3]) - (data[1][0] * data[0][3]);
    const double s3 = (data[0][1] * data[1][2]) - (data[1][1] * data[0][2]);
    const double s4 = (data[0][1] * data[1][3]) - (data[1][1] * data[0][3]);
    const double s5 = (data[0][2] * data[1][3]) - (data[1][2] * data[0][3]);

    const double c5 = (data[2][2] * data[3][3]) - (data[3][2] * data[2][3]);
    const double c4 = (data[2][1] * data[3][3]) - (data[3][1] * data[2][3]);
    const double c3 = (data[2][1] * data[3][2]) - (data[3][1] * data[2][2]);
    const double c2 = (data[2][0] * data[3][3]) - (data[3][0] * data[2][3]);
    const double c1 = (data[2][0] * data[3][2]) - (data[3][0] * data[2][2]);
    const double c0 = (data[2][0] * data[3][1]) - (data[3][0] * data[2][1]);

    return (s0 * c5) - (s1 * c4) + (s2 * c3) + (s3 * c2) - (s4 * c1) + (s5 * c0);
}

DD_MATH_FORCEINLINE DoubleMatrix DoubleMatrix::Identity() noexcept
{
    return DoubleMatrix{
        DoubleVector{ 1.0, 0.0, 0.0, 0.0 },
        DoubleVector{ 0.0, 1.0, 0.0, 0.0 },
        DoubleVector{ 0.0, 0.0, 1.0, 0.0 },
        DoubleVector{ 0.0, 0.0, 0.0, 1.0 }
    };
}

inline DoubleMatrix DoubleMatrix::ViewBasisRH(DoubleVector forward, DoubleVector world_up) noexcept
{
    const DoubleVector fwd = forward.Normalize<3>();
    DoubleVector right_raw = fwd.Cross(world_up);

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
// Conversions & Pipeline Helpers (Scalar)
// ============================================================================

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double2& storage, double z, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, z, w };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double3& storage, double w) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, w };
}

DD_MATH_FORCEINLINE DoubleVector ToDoubleVector(const Double4& storage) noexcept
{
    return DoubleVector{ storage.x, storage.y, storage.z, storage.w };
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
        ToDoubleVector(storage.rows[0]),
        ToDoubleVector(storage.rows[1]),
        ToDoubleVector(storage.rows[2]),
        ToDoubleVector(storage.rows[3])
    };
}

template <>
DD_MATH_FORCEINLINE Double2 FromDoubleVector<Double2>(DoubleVector vec) noexcept { return Double2{ vec.x(), vec.y() }; }

template <>
DD_MATH_FORCEINLINE Double3 FromDoubleVector<Double3>(DoubleVector vec) noexcept { return Double3{ vec.x(), vec.y(), vec.z() }; }

template <>
DD_MATH_FORCEINLINE Double4 FromDoubleVector<Double4>(DoubleVector vec) noexcept
{
    return Double4{ vec.x(), vec.y(), vec.z(), vec.w() };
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
    return Double4x4{
        FromDoubleVector<Double4>(mat.GetRow(0u)),
        FromDoubleVector<Double4>(mat.GetRow(1u)),
        FromDoubleVector<Double4>(mat.GetRow(2u)),
        FromDoubleVector<Double4>(mat.GetRow(3u))
    };
}

DD_MATH_FORCEINLINE Double3 Rotate(const Double3x3& rows, const Double3& value) noexcept
{
    return Double3{
        rows.rows[0].Dot(value),
        rows.rows[1].Dot(value),
        rows.rows[2].Dot(value)
    };
}

DD_MATH_FORCEINLINE Double3 RotateTransposed(const Double3x3& rows, const Double3& value) noexcept
{
    return (rows.rows[0] * value.x) + (rows.rows[1] * value.y) + (rows.rows[2] * value.z);
}

inline Double3x3 BuildViewBasisRH(const Double3& forward, const Double3& world_up) noexcept
{
    return FromDoubleMatrix<Double3x3>(
        DoubleMatrix::ViewBasisRH(ToDoubleVector(forward, 0.0), ToDoubleVector(world_up, 0.0)));
}

inline DoubleMatrix CurrentToPreviousClipSIMD(
    const DoubleViewFrame& current,
    const DoubleViewFrame& previous,
    const DoubleMatrix& previous_view_projection) noexcept
{
    const DoubleVector shift = ToDoubleVector(current.Origin, 1.0) - ToDoubleVector(previous.Origin, 0.0);
    const DoubleMatrix rp = ToDoubleMatrix(previous.Rotation);
    const DoubleMatrix rc_and_shift{
        ToDoubleVector(current.Rotation.rows[0], 0.0),
        ToDoubleVector(current.Rotation.rows[1], 0.0),
        ToDoubleVector(current.Rotation.rows[2], 0.0),
        shift
    };

    return previous_view_projection * (rp * rc_and_shift.Transpose());
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const DoubleMatrix& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.GetRow(row).ToFloat4();
    }
}

template <typename Rows>
DD_MATH_FORCEINLINE void WriteRows(Rows& rows, const Double4x4& matrix) noexcept
{
    for (size_t row = 0u; row < 4u; ++row)
    {
        rows[row] = matrix.rows[row].ToFloat4();
    }
}

}