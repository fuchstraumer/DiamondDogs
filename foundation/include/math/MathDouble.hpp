#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
#include "math/MathStorage.hpp"
#include <array>
#include <cmath>
#include <cstdint>

// Autodetects AVX2; override with DD_MATH_DOUBLE_FORCE_AVX2 / DD_MATH_DOUBLE_FORCE_SCALAR
#if defined(DD_MATH_DOUBLE_FORCE_AVX2) && defined(DD_MATH_DOUBLE_FORCE_SCALAR)
    #error "Define at most one of DD_MATH_DOUBLE_FORCE_AVX2 / DD_MATH_DOUBLE_FORCE_SCALAR"
#elif defined(DD_MATH_DOUBLE_FORCE_AVX2)
    #define DD_MATH_DOUBLE_BACKEND_AVX2 1
#elif defined(DD_MATH_DOUBLE_FORCE_SCALAR)
    #define DD_MATH_DOUBLE_BACKEND_AVX2 0
#elif defined(__AVX2__)
    #define DD_MATH_DOUBLE_BACKEND_AVX2 1
#else
    #define DD_MATH_DOUBLE_BACKEND_AVX2 0
#endif

#if DD_MATH_DOUBLE_BACKEND_AVX2
    #include <immintrin.h>
    #if defined(__FMA__) || (defined(_MSC_VER) && !defined(__clang__) && defined(__AVX2__))
        #define DD_MATH_DOUBLE_HAS_FMA 1
    #else
        #define DD_MATH_DOUBLE_HAS_FMA 0
    #endif
#else
    #define DD_MATH_DOUBLE_HAS_FMA 0
#endif

// todo-ship: I left too many function definitions inline here, against style rules. Find time to clean them
// up and move them into the actual `.inl` files soon.

// Double-precision storage types, for positions at planet and solar-system scale. No SIMD backend: the math is per
// point and scalar. README.md ("Double precision") says when to use them.
namespace math
{

// Forward declarations
struct VectorMaskD;
struct DoubleSinCosResult;
struct DoubleVector3x4;
struct DoubleFrustumSoA;

struct Double2
{
    constexpr Double2() noexcept : x{ 0.0 }, y{ 0.0 } {}
    constexpr Double2(double x_val, double y_val) noexcept : x{ x_val }, y{ y_val } {}
    constexpr explicit Double2(const Float2& value) noexcept : x{ value.x }, y{ value.y } {}

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return (&self.x)[index];
    }

    constexpr Double2 operator+(const Double2& rhs) const noexcept { return { x + rhs.x, y + rhs.y }; }
    constexpr Double2 operator-(const Double2& rhs) const noexcept { return { x - rhs.x, y - rhs.y }; }
    constexpr Double2 operator*(double scalar) const noexcept { return { x * scalar, y * scalar }; }
    constexpr Double2 operator/(double scalar) const noexcept { return { x / scalar, y / scalar }; }
    constexpr Double2 operator-() const noexcept { return { -x, -y }; }

    constexpr Double2& operator+=(const Double2& rhs) noexcept { x += rhs.x; y += rhs.y; return *this; }
    constexpr Double2& operator-=(const Double2& rhs) noexcept { x -= rhs.x; y -= rhs.y; return *this; }
    constexpr Double2& operator*=(double scalar) noexcept { x *= scalar; y *= scalar; return *this; }
    constexpr bool operator==(const Double2& rhs) const noexcept = default;

    [[nodiscard]] constexpr double Dot(const Double2& other) const noexcept
    {
        return (x * other.x) + (y * other.y);
    }

    [[nodiscard]] constexpr double LengthSquared() const noexcept { return Dot(*this); }
    [[nodiscard]] double Length() const noexcept { return std::sqrt(LengthSquared()); }
    [[nodiscard]] constexpr Float2 ToFloat2() const noexcept
    {
        return Float2{ static_cast<float>(x), static_cast<float>(y) };
    }

    double x;
    double y;
};

constexpr Double2 operator*(double scalar, const Double2& value) noexcept { return value * scalar; }

struct Double3
{
    constexpr Double3() noexcept : x{ 0.0 }, y{ 0.0 }, z{ 0.0 } {}
    constexpr Double3(double x_val, double y_val, double z_val) noexcept : x{ x_val }, y{ y_val }, z{ z_val } {}
    constexpr explicit Double3(const Float3& value) noexcept : x{ value.x }, y{ value.y }, z{ value.z } {}

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return (&self.x)[index];
    }

    constexpr Double3 operator+(const Double3& rhs) const noexcept { return { x + rhs.x, y + rhs.y, z + rhs.z }; }
    constexpr Double3 operator-(const Double3& rhs) const noexcept { return { x - rhs.x, y - rhs.y, z - rhs.z }; }
    constexpr Double3 operator*(double scalar) const noexcept { return { x * scalar, y * scalar, z * scalar }; }
    constexpr Double3 operator/(double scalar) const noexcept { return { x / scalar, y / scalar, z / scalar }; }
    constexpr Double3 operator-() const noexcept { return { -x, -y, -z }; }

    constexpr Double3& operator+=(const Double3& rhs) noexcept { x += rhs.x; y += rhs.y; z += rhs.z; return *this; }
    constexpr Double3& operator-=(const Double3& rhs) noexcept { x -= rhs.x; y -= rhs.y; z -= rhs.z; return *this; }
    constexpr Double3& operator*=(double scalar) noexcept { x *= scalar; y *= scalar; z *= scalar; return *this; }
    constexpr bool operator==(const Double3& rhs) const noexcept = default;

    [[nodiscard]] constexpr double Dot(const Double3& other) const noexcept
    {
        return (x * other.x) + (y * other.y) + (z * other.z);
    }

    [[nodiscard]] constexpr Double3 Cross(const Double3& other) const noexcept
    {
        return Double3{
            (y * other.z) - (z * other.y),
            (z * other.x) - (x * other.z),
            (x * other.y) - (y * other.x)
        };
    }

    [[nodiscard]] constexpr double LengthSquared() const noexcept { return Dot(*this); }
    [[nodiscard]] double Length() const noexcept { return std::sqrt(LengthSquared()); }

    [[nodiscard]] Double3 Normalized() const noexcept
    {
        const double length = Length();
        if (length == 0.0)
        {
            return Double3{};
        }
        return *this / length;
    }

    [[nodiscard]] constexpr Float3 ToFloat3() const noexcept
    {
        return Float3{ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) };
    }

    double x;
    double y;
    double z;
};

constexpr Double3 operator*(double scalar, const Double3& value) noexcept { return value * scalar; }

struct Double4
{
    constexpr Double4() noexcept : x{ 0.0 }, y{ 0.0 }, z{ 0.0 }, w{ 0.0 } {}
    constexpr Double4(double x_val, double y_val, double z_val, double w_val) noexcept
        : x{ x_val }, y{ y_val }, z{ z_val }, w{ w_val }
    {
    }
    constexpr Double4(const Double3& xyz, double w_val) noexcept : x{ xyz.x }, y{ xyz.y }, z{ xyz.z }, w{ w_val } {}
    constexpr explicit Double4(const Float4& value) noexcept : x{ value.x }, y{ value.y }, z{ value.z }, w{ value.w } {}

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return (&self.x)[index];
    }

    constexpr Double4 operator+(const Double4& rhs) const noexcept
    {
        return { x + rhs.x, y + rhs.y, z + rhs.z, w + rhs.w };
    }
    constexpr Double4 operator-(const Double4& rhs) const noexcept
    {
        return { x - rhs.x, y - rhs.y, z - rhs.z, w - rhs.w };
    }
    constexpr Double4 operator*(double scalar) const noexcept
    {
        return { x * scalar, y * scalar, z * scalar, w * scalar };
    }
    constexpr Double4 operator-() const noexcept { return { -x, -y, -z, -w }; }
    constexpr bool operator==(const Double4& rhs) const noexcept = default;

    [[nodiscard]] constexpr double Dot(const Double4& other) const noexcept
    {
        return (x * other.x) + (y * other.y) + (z * other.z) + (w * other.w);
    }

    [[nodiscard]] constexpr Double3 XYZ() const noexcept { return Double3{ x, y, z }; }
    [[nodiscard]] constexpr Float4 ToFloat4() const noexcept
    {
        return Float4{ static_cast<float>(x), static_cast<float>(y), static_cast<float>(z), static_cast<float>(w) };
    }

    double x;
    double y;
    double z;
    double w;
};

constexpr Double4 operator*(double scalar, const Double4& value) noexcept { return value * scalar; }

// Row-major 3x3 storage (rows[0..2] are the basis rows)
struct Double3x3
{
    std::array<Double3, 3> rows{};

    constexpr Double3x3() noexcept = default;
    constexpr Double3x3(const Double3& row0, const Double3& row1, const Double3& row2) noexcept
        : rows{ row0, row1, row2 }
    {
    }

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t row) noexcept
    {
        return self.rows[row];
    }

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t row, size_t col) noexcept
    {
        return self.rows[row][col];
    }

    constexpr bool operator==(const Double3x3& rhs) const noexcept = default;

    [[nodiscard]] static constexpr Double3x3 Identity() noexcept
    {
        return Double3x3{
            Double3{ 1.0, 0.0, 0.0 },
            Double3{ 0.0, 1.0, 0.0 },
            Double3{ 0.0, 0.0, 1.0 }
        };
    }
};

// Row-major 4x4 storage; column-vector convention (translation in column 3)
struct Double4x4
{
    std::array<Double4, 4> rows{};

    constexpr Double4x4() noexcept = default;
    constexpr Double4x4(const Double4& row0, const Double4& row1, const Double4& row2, const Double4& row3) noexcept
        : rows{ row0, row1, row2, row3 }
    {
    }

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t row) noexcept
    {
        return self.rows[row];
    }

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t row, size_t col) noexcept
    {
        return self.rows[row][col];
    }

    constexpr bool operator==(const Double4x4& rhs) const noexcept = default;

    [[nodiscard]] static constexpr Double4x4 Identity() noexcept
    {
        return Double4x4{
            Double4{ 1.0, 0.0, 0.0, 0.0 },
            Double4{ 0.0, 1.0, 0.0, 0.0 },
            Double4{ 0.0, 0.0, 1.0, 0.0 },
            Double4{ 0.0, 0.0, 0.0, 1.0 }
        };
    }
};

// ============================================================================
// Start SIMD types with VectorMaskD (4x 64-bit lane mask, matches VectorMask API in Math.hpp)
// ============================================================================
struct alignas(32) VectorMaskD
{
public:
    VectorMaskD() noexcept;

#if DD_MATH_DOUBLE_BACKEND_AVX2
    explicit VectorMaskD(__m256d mask) noexcept : data{ mask } {}
    [[nodiscard]] __m256d Data() const noexcept { return data; }
#else
    explicit VectorMaskD(const std::array<uint64_t, 4>& mask) noexcept : data{ mask } {}
    [[nodiscard]] const std::array<uint64_t, 4>& Data() const noexcept { return data; }
#endif

    VectorMaskD(const VectorMaskD&) noexcept = default;
    VectorMaskD(VectorMaskD&&) noexcept = default;
    VectorMaskD& operator=(const VectorMaskD&) noexcept = default;
    VectorMaskD& operator=(VectorMaskD&&) noexcept = default;

    [[nodiscard]] VectorMaskD operator&(VectorMaskD rhs) const noexcept;
    [[nodiscard]] VectorMaskD operator|(VectorMaskD rhs) const noexcept;
    [[nodiscard]] VectorMaskD operator^(VectorMaskD rhs) const noexcept;
    [[nodiscard]] VectorMaskD operator~() const noexcept;

    VectorMaskD& operator&=(VectorMaskD rhs) noexcept;
    VectorMaskD& operator|=(VectorMaskD rhs) noexcept;
    VectorMaskD& operator^=(VectorMaskD rhs) noexcept;

    template <int N = 4>
    [[nodiscard]] bool AllTrue() const noexcept;

    template <int N = 4>
    [[nodiscard]] bool AnyTrue() const noexcept;

    // 4-bit mask: bit i corresponds to lane i
    [[nodiscard]] uint32_t LaneBits() const noexcept;

    [[nodiscard]] static VectorMaskD AllSet() noexcept;
    [[nodiscard]] static VectorMaskD AllClear() noexcept;

private:
#if DD_MATH_DOUBLE_BACKEND_AVX2
    __m256d data;
#else
    std::array<uint64_t, 4> data;
#endif
};

struct alignas(32) DoubleVector
{
public:
    DoubleVector() noexcept;
    DoubleVector(double x, double y, double z, double w = 0.0) noexcept;
    explicit DoubleVector(double scalar) noexcept;

#if DD_MATH_DOUBLE_BACKEND_AVX2
    explicit DoubleVector(__m256d vec) noexcept : data{ vec } {}
    [[nodiscard]] __m256d Data() const noexcept { return data; }
#else
    explicit DoubleVector(const std::array<double, 4>& vec) noexcept : data{ vec } {}
    [[nodiscard]] const std::array<double, 4>& Data() const noexcept { return data; }
#endif

    DoubleVector(const DoubleVector&) noexcept = default;
    DoubleVector(DoubleVector&&) noexcept = default;
    DoubleVector& operator=(const DoubleVector&) noexcept = default;
    DoubleVector& operator=(DoubleVector&&) noexcept = default;

    // Four consecutive elements, with no alignment requirement. The float and int32 forms convert.
    [[nodiscard]] static DoubleVector Load(const double* ptr) noexcept;
    [[nodiscard]] static DoubleVector LoadFloat(const float* ptr) noexcept;
    void Store(double* ptr) const noexcept;
    void StoreFloat(float* ptr) const noexcept;
    // Truncates toward zero, as static_cast does. Each lane must fit in an int32_t.
    void StoreInt32(int32_t* ptr) const noexcept;

    [[nodiscard]] double x() const noexcept;
    [[nodiscard]] double y() const noexcept;
    [[nodiscard]] double z() const noexcept;
    [[nodiscard]] double w() const noexcept;

    [[nodiscard]] DoubleVector operator+(DoubleVector rhs) const noexcept;
    [[nodiscard]] DoubleVector operator-(DoubleVector rhs) const noexcept;
    [[nodiscard]] DoubleVector operator*(DoubleVector rhs) const noexcept;
    [[nodiscard]] DoubleVector operator/(DoubleVector rhs) const noexcept;
    [[nodiscard]] DoubleVector operator*(double scalar) const noexcept;
    [[nodiscard]] DoubleVector operator/(double scalar) const noexcept;
    [[nodiscard]] DoubleVector operator-() const noexcept;

    [[nodiscard]] DoubleVector MultiplyAdd(DoubleVector factor, DoubleVector addend) const noexcept;

    DoubleVector& operator+=(DoubleVector rhs) noexcept;
    DoubleVector& operator-=(DoubleVector rhs) noexcept;
    DoubleVector& operator*=(DoubleVector rhs) noexcept;
    DoubleVector& operator*=(double scalar) noexcept;

    [[nodiscard]] DoubleVector SplatX() const noexcept;
    [[nodiscard]] DoubleVector SplatY() const noexcept;
    [[nodiscard]] DoubleVector SplatZ() const noexcept;
    [[nodiscard]] DoubleVector SplatW() const noexcept;

    // 3D cross product; output w is 0.0 (assumes finite input w)
    [[nodiscard]] DoubleVector Cross(DoubleVector other) const noexcept;

    // Dot product replicated across all 4 lanes (prefer in SIMD chains)
    template <int N>
    [[nodiscard]] DoubleVector DotVec(DoubleVector other) const noexcept;

    // Scalar dot product (safe against garbage/NaN in lanes >= N)
    template <int N>
    [[nodiscard]] double Dot(DoubleVector other) const noexcept;

    template <int N>
    [[nodiscard]] double LengthSq() const noexcept;

    template <int N>
    [[nodiscard]] double Length() const noexcept;

    // Zero vector returns zero; lanes >= N are zeroed
    template <int N>
    [[nodiscard]] DoubleVector Normalize() const noexcept;

    [[nodiscard]] Float4 ToFloat4() const noexcept;

    [[nodiscard]] static DoubleVector Zero() noexcept;
    [[nodiscard]] static DoubleVector Replicate(double scalar) noexcept;

    [[nodiscard]] DoubleVector Sqrt() const noexcept;
    [[nodiscard]] DoubleVector Abs() const noexcept;
    [[nodiscard]] DoubleVector Min(DoubleVector other) const noexcept;
    [[nodiscard]] DoubleVector Max(DoubleVector other) const noexcept;
    [[nodiscard]] DoubleVector Clamp(DoubleVector min_val, DoubleVector max_val) const noexcept;

    // NaN operands compare false everywhere except CompareNotEqual
    [[nodiscard]] VectorMaskD CompareEqual(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD CompareNotEqual(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD CompareLess(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD CompareLessOrEqual(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD CompareGreater(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD CompareGreaterOrEqual(DoubleVector other) const noexcept;
    [[nodiscard]] VectorMaskD IsNaN() const noexcept;

private:
#if DD_MATH_DOUBLE_BACKEND_AVX2
    __m256d data;
#else
    std::array<double, 4> data;
#endif
};

[[nodiscard]] inline DoubleVector operator*(double scalar, DoubleVector vec) noexcept
{
    return vec * scalar;
}

// Per-lane select: set lanes take `when_set`, clear lanes take `when_clear`
[[nodiscard]] DoubleVector Select(VectorMaskD mask, DoubleVector when_clear, DoubleVector when_set) noexcept;

struct DoubleSinCosResult
{
    DoubleVector Sin;
    DoubleVector Cos;
};

// Full double-precision (~1-2 ULP) simultaneous sin/cos for |angle| < 1.6e6 rad
[[nodiscard]] DoubleSinCosResult SinCos(DoubleVector radians) noexcept;

// ============================================================================
// 4-Point SoA Vector (4x 3D double points in 3 YMM registers)
// ============================================================================

struct alignas(32) DoubleVector3x4
{
    DoubleVector x;
    DoubleVector y;
    DoubleVector z;

    DoubleVector3x4() noexcept = default;
    DoubleVector3x4(DoubleVector x_lanes, DoubleVector y_lanes, DoubleVector z_lanes) noexcept
        : x{ x_lanes }, y{ y_lanes }, z{ z_lanes }
    {
    }

    // Replicate a single Double3 across all 4 lanes
    [[nodiscard]] static DoubleVector3x4 Replicate(const Double3& point) noexcept;

    // AoS -> SoA from 4 arbitrary Double3 references (safe for scattered struct fields)
    [[nodiscard]] static DoubleVector3x4 Load4(
        const Double3& p0,
        const Double3& p1,
        const Double3& p2,
        const Double3& p3) noexcept;

    // AoS -> SoA from 4 contiguous Double3 elements (9-instruction AVX2 transpose)
    [[nodiscard]] static DoubleVector3x4 Load4Contiguous(const Double3* points) noexcept;

    // SoA -> AoS: computes (this - origin) in double, rounds to float4 with optional w lanes
    void StoreRelativeFloat4(
        const Double3& origin,
        Float4& out0,
        Float4& out1,
        Float4& out2,
        Float4& out3,
        DoubleVector w_lanes = DoubleVector::Zero()) const noexcept;

    void StoreRelativeFloat4Contiguous(
        const Double3& origin,
        Float4* out_points,
        DoubleVector w_lanes = DoubleVector::Zero()) const noexcept;

    [[nodiscard]] DoubleVector3x4 operator+(const DoubleVector3x4& rhs) const noexcept;
    [[nodiscard]] DoubleVector3x4 operator-(const DoubleVector3x4& rhs) const noexcept;
    [[nodiscard]] DoubleVector3x4 operator-() const noexcept;

    // Uniform scalar scale or per-point (lane-wise) scale
    [[nodiscard]] DoubleVector3x4 operator*(double scalar) const noexcept;
    [[nodiscard]] DoubleVector3x4 operator*(DoubleVector lane_scale) const noexcept;

    // Component-wise FMA: (this * factor) + addend
    [[nodiscard]] DoubleVector3x4 MultiplyAdd(const DoubleVector3x4& factor, const DoubleVector3x4& addend) const noexcept;
    [[nodiscard]] DoubleVector3x4 MultiplyAdd(DoubleVector lane_scale, const DoubleVector3x4& addend) const noexcept;

    // 4 parallel 3D dot products -> lane i holds dot(this[i], other[i])
    [[nodiscard]] DoubleVector Dot(const DoubleVector3x4& other) const noexcept;
    [[nodiscard]] DoubleVector LengthSq() const noexcept;
    [[nodiscard]] DoubleVector Length() const noexcept;

    // Safe normalize: zero-length lanes yield (0, 0, 0)
    [[nodiscard]] DoubleVector3x4 Normalize() const noexcept;
};

[[nodiscard]] DD_MATH_FORCEINLINE DoubleVector3x4 operator*(double scalar, const DoubleVector3x4& pts) noexcept
{
    return pts * scalar;
}

[[nodiscard]] DD_MATH_FORCEINLINE DoubleVector3x4 operator*(DoubleVector lane_scale, const DoubleVector3x4& pts) noexcept
{
    return pts * lane_scale;
}

// ============================================================================
// Batch Frustum Culling (6 inward-pointing planes stored SoA)
// Convention: dot(plane.xyz, p) + plane.w >= 0 is inside
// ============================================================================

struct alignas(32) DoubleFrustumSoA
{
    std::array<double, 6> nx{};
    std::array<double, 6> ny{};
    std::array<double, 6> nz{};
    std::array<double, 6> w{};

    [[nodiscard]] static DoubleFrustumSoA FromPlanes(const std::array<Double4, 6>& planes) noexcept
    {
        DoubleFrustumSoA out{};
        for (size_t i = 0u; i < 6u; ++i)
        {
            out.nx[i] = planes[i].x;
            out.ny[i] = planes[i].y;
            out.nz[i] = planes[i].z;
            out.w[i]  = planes[i].w;
        }
        return out;
    }

    // Lane i is set if sphere i is completely outside at least one plane.
    // Pass PlaneCount = 5 for infinite reverse-Z (skips far plane).
    template <size_t PlaneCount = 6u>
    [[nodiscard]] VectorMaskD SpheresOutside(const DoubleVector3x4& centers, DoubleVector radii) const noexcept;
};

/**
 * SIMD 4x4 double matrix.
 * Row-major storage, COLUMN-VECTOR convention (v' = M * v, translation in column 3),
 * matching the planet renderer / ViewFrame pipeline.
 */
struct alignas(32) DoubleMatrix
{
public:
    DoubleMatrix() noexcept;
    DoubleMatrix(DoubleVector row0, DoubleVector row1, DoubleVector row2, DoubleVector row3) noexcept;

#if DD_MATH_DOUBLE_BACKEND_AVX2
    DoubleMatrix(__m256d row0, __m256d row1, __m256d row2, __m256d row3) noexcept
        : data{ row0, row1, row2, row3 }
    {
    }
    [[nodiscard]] __m256d RawRow(size_t index) const noexcept { return data[index]; }
#endif

    DoubleMatrix(const DoubleMatrix&) noexcept = default;
    DoubleMatrix(DoubleMatrix&&) noexcept = default;
    DoubleMatrix& operator=(const DoubleMatrix&) noexcept = default;
    DoubleMatrix& operator=(DoubleMatrix&&) noexcept = default;

    [[nodiscard]] DoubleVector GetRow(size_t index) const noexcept;
    void SetRow(size_t index, DoubleVector row) noexcept;

    [[nodiscard]] DoubleMatrix operator*(const DoubleMatrix& rhs) const noexcept;

    // Column-vector transform: computes M * v (4x4)
    [[nodiscard]] DoubleVector operator*(DoubleVector vec) const noexcept;

    // Upper-3x3 rotation: computes R * v (w = 0)
    [[nodiscard]] DoubleVector Rotate3(DoubleVector vec) const noexcept;

    // Upper-3x3 transposed rotation: computes R^T * v (linear combination of rows; zero horizontal ops)
    [[nodiscard]] DoubleVector Rotate3Transposed(DoubleVector vec) const noexcept;

    [[nodiscard]] DoubleMatrix Transpose() const noexcept;

    // Branch-free 2x2 block adjugate inverse. Singular matrices yield Inf/NaN.
    [[nodiscard]] DoubleMatrix Inverse() const noexcept;
    [[nodiscard]] double Determinant() const noexcept;

    [[nodiscard]] static DoubleMatrix Identity() noexcept;

    // Right-handed view basis rows:
    //   row 0 = Right   (+X)
    //   row 1 = Up      (+Y)
    //   row 2 = Back    (+Z = -forward, looking down -Z)
    //   row 3 = (0, 0, 0, 1)
    // Falls back cleanly if forward is nearly parallel to world_up (e.g. looking straight at a pole).
    [[nodiscard]] static DoubleMatrix ViewBasisRH(DoubleVector forward, DoubleVector world_up) noexcept;

private:
#if DD_MATH_DOUBLE_BACKEND_AVX2
    __m256d data[4];
#else
    std::array<std::array<double, 4>, 4> data;
#endif
};

// ============================================================================
// Conversions & Planet Pipeline Helpers
// ============================================================================

[[nodiscard]] DoubleVector ToDoubleVector(const Double2& storage, double z = 0.0, double w = 0.0) noexcept;
[[nodiscard]] DoubleVector ToDoubleVector(const Double3& storage, double w = 0.0) noexcept;
[[nodiscard]] DoubleVector ToDoubleVector(const Double4& storage) noexcept;

[[nodiscard]] DoubleMatrix ToDoubleMatrix(const Double3x3& storage) noexcept;
[[nodiscard]] DoubleMatrix ToDoubleMatrix(const Double4x4& storage) noexcept;

template <typename T>
[[nodiscard]] T FromDoubleVector(DoubleVector vec) noexcept;

template <>
[[nodiscard]] Double2 FromDoubleVector<Double2>(DoubleVector vec) noexcept;
template <>
[[nodiscard]] Double3 FromDoubleVector<Double3>(DoubleVector vec) noexcept;
template <>
[[nodiscard]] Double4 FromDoubleVector<Double4>(DoubleVector vec) noexcept;

template <typename T>
[[nodiscard]] T FromDoubleMatrix(const DoubleMatrix& mat) noexcept;

template <>
[[nodiscard]] Double3x3 FromDoubleMatrix<Double3x3>(const DoubleMatrix& mat) noexcept;
template <>
[[nodiscard]] Double4x4 FromDoubleMatrix<Double4x4>(const DoubleMatrix& mat) noexcept;

// Drop-in SIMD replacements for planet transforms:
// Computes R * value (each component i = rows[i].Dot(value))
[[nodiscard]] Double3 Rotate(const Double3x3& rows, const Double3& value) noexcept;

// Computes R^T * value (value.x * rows[0] + value.y * rows[1] + value.z * rows[2])
[[nodiscard]] Double3 RotateTransposed(const Double3x3& rows, const Double3& value) noexcept;

// Builds a RH view rotation matrix (rows: Right, Up, -Forward) in storage form
[[nodiscard]] Double3x3 BuildViewBasisRH(const Double3& forward, const Double3& world_up) noexcept;

struct DoubleViewFrame
{
    Double3x3 Rotation{ Double3x3::Identity() };
    Double3 Origin{};
};

// Current view frame -> previous frame's jittered clip space, through the planet frame, in double.
// Stays entirely in SIMD registers; returns DoubleMatrix so you can pipe straight into WriteRows().
[[nodiscard]] DoubleMatrix CurrentToPreviousClipSIMD(
    const DoubleViewFrame& current,
    const DoubleViewFrame& previous,
    const DoubleMatrix& previous_view_projection) noexcept;

// Storage-typed overload matching your existing signature
[[nodiscard]] inline Double4x4 CurrentToPreviousClip(
    const DoubleViewFrame& current,
    const DoubleViewFrame& previous,
    const Double4x4& previous_view_projection) noexcept
{
    return FromDoubleMatrix<Double4x4>(
        CurrentToPreviousClipSIMD(current, previous, ToDoubleMatrix(previous_view_projection)));
}

// Fast double4 -> float4 conversion straight from SIMD registers into UBO rows
template <typename Rows>
void WriteRows(Rows& rows, const DoubleMatrix& matrix) noexcept;

template <typename Rows>
void WriteRows(Rows& rows, const Double4x4& matrix) noexcept;

} // namespace math

#if DD_MATH_DOUBLE_BACKEND_AVX2
    #include "math/MathDoubleBackendAVX.inl"
#else
    #include "math/MathDoubleBackendScalar.inl"
#endif

#endif // !DIAMONDDOGS_FOUNDATION_MATH_DOUBLE_HPP
