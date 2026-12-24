#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
#include "math/MathStorage.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

// Autodetects AVX2; override with DD_MATH_WIDE_FORCE_SCALAR
#if defined(__AVX2__) && !defined(DD_MATH_WIDE_FORCE_SCALAR)
    #define DD_MATH_WIDE_BACKEND_AVX2 1
#else
    #define DD_MATH_WIDE_BACKEND_AVX2 0
#endif

#if DD_MATH_WIDE_BACKEND_AVX2
    #include <immintrin.h>
#else
    #include <algorithm>
    #include <bit>
    #include <cmath>
    #include <limits>
#endif

// Eight lanes for loops over long arrays (heightfields): one lane per cell. Vector stays the type for one 3D or 4D
// value. README.md ("Wide vectors") has the rules. As with Vector, do not store these types.
namespace math
{

struct FloatVector8;
struct IntVector8;
struct FloatVector8x2;
struct FloatVector8x4;

// The forms of IntVector8 and FloatVector8 that are safe to store.
struct alignas(32) Int32x8
{
    std::array<int32_t, 8> values{};

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return self.values[index];
    }

    [[nodiscard]] constexpr bool operator==(const Int32x8& other) const noexcept = default;
};

struct alignas(32) Float32x8
{
    std::array<float, 8> values{};

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return self.values[index];
    }

    [[nodiscard]] constexpr bool operator==(const Float32x8& other) const noexcept = default;
};

struct alignas(32) VectorMask8
{
public:
    VectorMask8() noexcept;

    // A lane is set where its byte is not 0. Reads 8 bytes.
    [[nodiscard]] static VectorMask8 LoadBytes(const uint8_t* ptr) noexcept;

    [[nodiscard]] VectorMask8 operator&(VectorMask8 rhs) const noexcept;
    [[nodiscard]] VectorMask8 operator|(VectorMask8 rhs) const noexcept;
    [[nodiscard]] VectorMask8 operator~() const noexcept;
    VectorMask8& operator&=(VectorMask8 rhs) noexcept;
    VectorMask8& operator|=(VectorMask8 rhs) noexcept;

    // Bit i is lane i.
    [[nodiscard]] uint32_t LaneBits() const noexcept;
    // Writes 8 bytes: 1 where the lane is set, 0 where it is clear.
    void StoreBytes(uint8_t* ptr) const noexcept;

private:
    friend struct FloatVector8;
    friend struct IntVector8;
    friend FloatVector8 Select(VectorMask8 mask, FloatVector8 when_clear, FloatVector8 when_set) noexcept;
    friend IntVector8 Select(VectorMask8 mask, IntVector8 when_clear, IntVector8 when_set) noexcept;

#if DD_MATH_WIDE_BACKEND_AVX2
    explicit VectorMask8(__m256 mask) noexcept : data{ mask } {}
    __m256 data;
#else
    std::array<bool, 8> data;
#endif
};

struct alignas(32) IntVector8
{
public:
    IntVector8() noexcept;

    [[nodiscard]] static IntVector8 Zero() noexcept;
    [[nodiscard]] static IntVector8 Replicate(int32_t scalar) noexcept;
    // No alignment requirement. The byte forms zero-extend and truncate.
    [[nodiscard]] static IntVector8 Load(const int32_t* ptr) noexcept;
    [[nodiscard]] static IntVector8 LoadBytes(const uint8_t* ptr) noexcept;
    [[nodiscard]] static IntVector8 Load(const Int32x8& value) noexcept;
    // Lane i reads base[index lane i].
    [[nodiscard]] static IntVector8 Gather(const int32_t* base, IntVector8 index) noexcept;
    // Lane i reads the byte base[index lane i] and zero-extends it. Reads no other byte.
    [[nodiscard]] static IntVector8 GatherBytes(const uint8_t* base, IntVector8 index) noexcept;
    // Lane i is lane (index lane i) of this vector. Only the low 3 bits of an index count.
    [[nodiscard]] IntVector8 Lookup(IntVector8 index) const noexcept;
    void Store(int32_t* ptr) const noexcept;
    void StoreBytes(uint8_t* ptr) const noexcept;
    void Store(Int32x8& value) const noexcept;
    // Writes lane i to base[index lane i], in lane order: the highest lane wins when two lanes have one index.
    // Do not use it for +=, because lanes with one index do not add up.
    void Scatter(int32_t* base, IntVector8 index) const noexcept;

    [[nodiscard]] IntVector8 operator+(IntVector8 rhs) const noexcept;
    [[nodiscard]] IntVector8 operator-(IntVector8 rhs) const noexcept;
    // The low 32 bits of the product.
    [[nodiscard]] IntVector8 operator*(IntVector8 rhs) const noexcept;
    [[nodiscard]] IntVector8 operator&(IntVector8 rhs) const noexcept;
    [[nodiscard]] IntVector8 operator|(IntVector8 rhs) const noexcept;
    [[nodiscard]] IntVector8 operator^(IntVector8 rhs) const noexcept;
    [[nodiscard]] IntVector8 operator~() const noexcept;

    // A count outside 0 to 31 shifts every bit out. ShiftRight is arithmetic, so it leaves the sign.
    [[nodiscard]] IntVector8 ShiftLeft(int32_t count) const noexcept;
    [[nodiscard]] IntVector8 ShiftRight(int32_t count) const noexcept;
    [[nodiscard]] IntVector8 ShiftRightLogical(int32_t count) const noexcept;
    [[nodiscard]] IntVector8 Min(IntVector8 other) const noexcept;
    [[nodiscard]] IntVector8 Max(IntVector8 other) const noexcept;

    // The sum wraps.
    [[nodiscard]] int32_t HorizontalSum() const noexcept;
    [[nodiscard]] int32_t HorizontalMin() const noexcept;
    [[nodiscard]] int32_t HorizontalMax() const noexcept;

    [[nodiscard]] VectorMask8 CompareEqual(IntVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareNotEqual(IntVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareGreater(IntVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareLess(IntVector8 other) const noexcept;

private:
    friend struct FloatVector8;
    friend IntVector8 Select(VectorMask8 mask, IntVector8 when_clear, IntVector8 when_set) noexcept;

#if DD_MATH_WIDE_BACKEND_AVX2
    explicit IntVector8(__m256i vec) noexcept : data{ vec } {}
    __m256i data;
#else
    std::array<int32_t, 8> data;
#endif
};

struct alignas(32) FloatVector8
{
public:
    FloatVector8() noexcept;

    [[nodiscard]] static FloatVector8 Zero() noexcept;
    [[nodiscard]] static FloatVector8 Replicate(float scalar) noexcept;
    // No alignment requirement.
    [[nodiscard]] static FloatVector8 Load(const float* ptr) noexcept;
    [[nodiscard]] static FloatVector8 Load(const Float32x8& value) noexcept;
    // Lane i reads base[index lane i].
    [[nodiscard]] static FloatVector8 Gather(const float* base, IntVector8 index) noexcept;
    [[nodiscard]] static FloatVector8 FromInt(IntVector8 value) noexcept;
    void Store(float* ptr) const noexcept;
    void Store(Float32x8& value) const noexcept;
    // Writes lane i to base[index lane i], in lane order: the highest lane wins when two lanes have one index.
    // Do not use it for +=, because lanes with one index do not add up.
    void Scatter(float* base, IntVector8 index) const noexcept;

    [[nodiscard]] FloatVector8 operator+(FloatVector8 rhs) const noexcept;
    [[nodiscard]] FloatVector8 operator-(FloatVector8 rhs) const noexcept;
    [[nodiscard]] FloatVector8 operator*(FloatVector8 rhs) const noexcept;
    [[nodiscard]] FloatVector8 operator/(FloatVector8 rhs) const noexcept;
    // Flips the sign bit, of zeros too.
    [[nodiscard]] FloatVector8 operator-() const noexcept;
    // (this * factor) + addend with one rounding, as clang fuses a scalar x * y + z.
    [[nodiscard]] FloatVector8 MultiplyAdd(FloatVector8 factor, FloatVector8 addend) const noexcept;

    [[nodiscard]] FloatVector8 Sqrt() const noexcept;
    [[nodiscard]] FloatVector8 Abs() const noexcept;
    // Rounds toward zero.
    [[nodiscard]] FloatVector8 Truncate() const noexcept;
    [[nodiscard]] FloatVector8 Floor() const noexcept;
    // std::round: halfway cases go away from zero.
    [[nodiscard]] FloatVector8 RoundHalfAway() const noexcept;
    // static_cast<int32_t>, which truncates toward zero. Each lane must fit in an int32_t.
    [[nodiscard]] IntVector8 ToInt() const noexcept;
    // std::min(*this, other) and std::max(*this, other), lane by lane: *this wins a tie, signed zeros included.
    [[nodiscard]] FloatVector8 Min(FloatVector8 other) const noexcept;
    [[nodiscard]] FloatVector8 Max(FloatVector8 other) const noexcept;

    // Transcendentals. +-0 gives -inf, +inf gives +inf, and a negative value or NaN gives NaN. The AVX2 backend
    // returns the bits of Vector::Log2 and Vector::Log10 in each lane. The scalar backend calls std::log2 and
    // std::log10 for positive finite values.
    [[nodiscard]] FloatVector8 Log2() const noexcept;
    [[nodiscard]] FloatVector8 Log10() const noexcept;

    // NaN operands compare false.
    [[nodiscard]] VectorMask8 CompareEqual(FloatVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareLess(FloatVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareLessOrEqual(FloatVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareGreater(FloatVector8 other) const noexcept;
    [[nodiscard]] VectorMask8 CompareGreaterOrEqual(FloatVector8 other) const noexcept;
    // NaN operands compare true, as with !=.
    [[nodiscard]] VectorMask8 CompareNotEqual(FloatVector8 other) const noexcept;

    // Adds in this order in every backend: ((l0 + l4) + (l2 + l6)) + ((l1 + l5) + (l3 + l7)).
    [[nodiscard]] float HorizontalSum() const noexcept;
    // std::min and std::max over the lanes, paired in the order of HorizontalSum.
    [[nodiscard]] float HorizontalMin() const noexcept;
    [[nodiscard]] float HorizontalMax() const noexcept;

private:
    friend FloatVector8 Select(VectorMask8 mask, FloatVector8 when_clear, FloatVector8 when_set) noexcept;
    friend FloatVector8x2 LoadInterleaved2(const float* ptr) noexcept;
    friend FloatVector8x4 LoadInterleaved4(const float* ptr) noexcept;
    friend void StoreInterleaved2(float* ptr, FloatVector8 first, FloatVector8 second) noexcept;
    friend void StoreInterleaved4(float* ptr,
                                  FloatVector8 first,
                                  FloatVector8 second,
                                  FloatVector8 third,
                                  FloatVector8 fourth) noexcept;

#if DD_MATH_WIDE_BACKEND_AVX2
    explicit FloatVector8(__m256 vec) noexcept : data{ vec } {}
    __m256 data;
#else
    std::array<float, 8> data;
#endif
};

// Set lanes take when_set, clear lanes take when_clear.
[[nodiscard]] FloatVector8 Select(VectorMask8 mask, FloatVector8 when_clear, FloatVector8 when_set) noexcept;
[[nodiscard]] IntVector8 Select(VectorMask8 mask, IntVector8 when_clear, IntVector8 when_set) noexcept;

// std::lerp of each lane, with the bits of the MSVC library, for finite values and t in [0, 1]. The scalar
// Lerp in Math.hpp is another formula.
[[nodiscard]] FloatVector8 Lerp(FloatVector8 from, FloatVector8 to, FloatVector8 t) noexcept;

struct FloatVector8x2
{
    FloatVector8 First;
    FloatVector8 Second;
};

struct FloatVector8x4
{
    FloatVector8 First;
    FloatVector8 Second;
    FloatVector8 Third;
    FloatVector8 Fourth;
};

// Reads 16 floats a0 b0 a1 b1 ... into { a, b }. No alignment requirement, here and below.
[[nodiscard]] FloatVector8x2 LoadInterleaved2(const float* ptr) noexcept;
// Reads 32 floats a0 b0 c0 d0 a1 ... into { a, b, c, d }.
[[nodiscard]] FloatVector8x4 LoadInterleaved4(const float* ptr) noexcept;
void StoreInterleaved2(float* ptr, FloatVector8 first, FloatVector8 second) noexcept;
void StoreInterleaved4(float* ptr,
                       FloatVector8 first,
                       FloatVector8 second,
                       FloatVector8 third,
                       FloatVector8 fourth) noexcept;

}

#if DD_MATH_WIDE_BACKEND_AVX2
    #include "math/MathWideBackendAVX.inl"
#else
    #include "math/MathWideBackendScalar.inl"
#endif

#endif // !DIAMONDDOGS_FOUNDATION_MATH_WIDE_HPP
