#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
#define DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
#include "math/MathStorage.hpp"
#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>

// Autodetects AVX2 and WASM SIMD128; override with DD_MATH_BATCH_FORCE_SCALAR. MathDouble.hpp follows this
// choice.
#if defined(DD_MATH_BATCH_FORCE_SCALAR)
    #define DD_MATH_BATCH_BACKEND_AVX2 0
    #define DD_MATH_BATCH_BACKEND_WASM 0
#elif defined(__AVX2__)
    #define DD_MATH_BATCH_BACKEND_AVX2 1
    #define DD_MATH_BATCH_BACKEND_WASM 0
#elif defined(__wasm_simd128__)
    #define DD_MATH_BATCH_BACKEND_AVX2 0
    #define DD_MATH_BATCH_BACKEND_WASM 1
#else
    #define DD_MATH_BATCH_BACKEND_AVX2 0
    #define DD_MATH_BATCH_BACKEND_WASM 0
#endif

#if DD_MATH_BATCH_BACKEND_AVX2
    #include <cstring>
    #include <immintrin.h>
#elif DD_MATH_BATCH_BACKEND_WASM
    #include <algorithm>
    #include <wasm_simd128.h>
#else
    #include <algorithm>
    #include <bit>
    #include <cmath>
    #include <limits>
#endif

// N items of T stored lane by lane for loops over contiguous arrays. The backend chooses the register
// count. Use Vector for a single 3D or 4D value; do not store Batch values in structs or containers.
namespace math
{

template <typename T, int32_t N>
struct Batch;
template <int32_t N>
struct BatchMask;

// Default lane counts per loop. Loops that use doubles use k_DoubleLanes for all types.
#if DD_MATH_BATCH_BACKEND_WASM
inline constexpr int32_t k_FloatLanes = 4;
#else
inline constexpr int32_t k_FloatLanes = 8;
#endif
inline constexpr int32_t k_DoubleLanes = 4;

// WASM has no fused multiply-add with a fixed result, so MultiplyAdd rounds twice there.
inline constexpr bool k_FusesMultiplyAdd = (DD_MATH_BATCH_BACKEND_WASM == 0);

// Storage form of a Batch that is safe to keep in memory.
template <typename T, int32_t N>
struct alignas(sizeof(T) * static_cast<size_t>(N)) StoredBatch
{
    std::array<T, static_cast<size_t>(N)> values{};

    template <class Self>
    constexpr auto&& operator[](this Self&& self, size_t index) noexcept
    {
        return self.values[index];
    }

    [[nodiscard]] constexpr bool operator==(const StoredBatch& other) const noexcept = default;
};

namespace detail
{
    template <typename T, int32_t N>
    struct BatchHalves
    {
        Batch<T, N / 2> Low;
        Batch<T, N / 2> High;
    };

    template <int32_t N>
    struct BatchMaskHalves
    {
        BatchMask<N / 2> Low;
        BatchMask<N / 2> High;
    };

#if DD_MATH_BATCH_BACKEND_AVX2 || DD_MATH_BATCH_BACKEND_WASM
    // A count that no register below has is two halves.
    template <typename T, int32_t N>
    struct BatchRegister
    {
        using Type = BatchHalves<T, N>;
    };

    template <int32_t N>
    struct BatchMaskRegister
    {
        using Type = BatchMaskHalves<N>;
    };
#else
    template <typename T, int32_t N>
    struct BatchRegister
    {
        using Type = std::array<T, static_cast<size_t>(N)>;
    };

    template <int32_t N>
    struct BatchMaskRegister
    {
        using Type = std::array<bool, static_cast<size_t>(N)>;
    };
#endif

#if DD_MATH_BATCH_BACKEND_AVX2
    template <>
    struct BatchRegister<float, 8>
    {
        using Type = __m256;
    };

    template <>
    struct BatchRegister<int32_t, 8>
    {
        using Type = __m256i;
    };

    template <>
    struct BatchRegister<float, 4>
    {
        using Type = __m128;
    };

    template <>
    struct BatchRegister<int32_t, 4>
    {
        using Type = __m128i;
    };

    template <>
    struct BatchMaskRegister<8>
    {
        using Type = __m256;
    };

    // 64 bits per lane because 4-lane masks typically pair with doubles.
    template <>
    struct BatchMaskRegister<4>
    {
        using Type = __m256d;
    };
#elif DD_MATH_BATCH_BACKEND_WASM
    template <>
    struct BatchRegister<float, 4>
    {
        using Type = v128_t;
    };

    template <>
    struct BatchRegister<int32_t, 4>
    {
        using Type = v128_t;
    };

    // 32 bits per lane
    template <>
    struct BatchMaskRegister<4>
    {
        using Type = v128_t;
    };
#endif

    template <typename T, int32_t N>
    struct StoredBatchType
    {
        using Type = StoredBatch<T, N>;
    };

    template <>
    struct StoredBatchType<float, 4>
    {
        using Type = Float4;
    };

    template <>
    struct StoredBatchType<int32_t, 4>
    {
        using Type = Int4;
    };

    template <int32_t N>
    concept BatchCount = (N >= 4) && ((N & (N - 1)) == 0);
}

// One mask for all the types of a loop with this count.
template <int32_t N>
struct BatchMask
{
    static_assert(detail::BatchCount<N>, "a batch has 4, 8, 16, ... lanes");

public:
    using Register = typename detail::BatchMaskRegister<N>::Type;

    BatchMask() noexcept : data{} {}
    explicit BatchMask(Register mask) noexcept : data{ mask } {}
    [[nodiscard]] Register Data() const noexcept { return data; }

    [[nodiscard]] static BatchMask AllSet() noexcept;
    [[nodiscard]] static BatchMask AllClear() noexcept;
    // A lane is set where its byte is not 0. Reads N bytes.
    [[nodiscard]] static BatchMask LoadBytes(const uint8_t* ptr) noexcept;

    [[nodiscard]] BatchMask operator&(BatchMask rhs) const noexcept;
    [[nodiscard]] BatchMask operator|(BatchMask rhs) const noexcept;
    [[nodiscard]] BatchMask operator^(BatchMask rhs) const noexcept;
    [[nodiscard]] BatchMask operator~() const noexcept;
    BatchMask& operator&=(BatchMask rhs) noexcept;
    BatchMask& operator|=(BatchMask rhs) noexcept;
    BatchMask& operator^=(BatchMask rhs) noexcept;

    // Tests the first Count lanes.
    template <int32_t Count = N>
    [[nodiscard]] bool AllTrue() const noexcept;
    template <int32_t Count = N>
    [[nodiscard]] bool AnyTrue() const noexcept;

    // Bit i is lane i.
    [[nodiscard]] uint32_t LaneBits() const noexcept;
    // Writes N bytes: 1 where the lane is set, 0 where it is clear.
    void StoreBytes(uint8_t* ptr) const noexcept;

private:
    Register data;
};

// T is float or int32_t here. BatchDouble.hpp has Batch<double, 4>.
template <typename T, int32_t N>
struct Batch
{
    static_assert(std::same_as<T, float> || std::same_as<T, int32_t>,
                  "include math/BatchDouble.hpp for doubles");
    static_assert(detail::BatchCount<N>, "a batch has 4, 8, 16, ... lanes");

public:
    static constexpr int32_t k_Lanes = N;
    using Register = typename detail::BatchRegister<T, N>::Type;
    using Mask = BatchMask<N>;
    using Index = Batch<int32_t, N>;
    using Stored = typename detail::StoredBatchType<T, N>::Type;

    Batch() noexcept : data{} {}
    explicit Batch(Register lanes) noexcept : data{ lanes } {}
    // Only for four lanes.
    Batch(T x, T y, T z, T w) noexcept;
    [[nodiscard]] Register Data() const noexcept { return data; }

    [[nodiscard]] static Batch Zero() noexcept;
    [[nodiscard]] static Batch Replicate(T scalar) noexcept;
    // Lane i is first + i.
    [[nodiscard]] static Batch Ramp(T first) noexcept;
    // No alignment requirement.
    [[nodiscard]] static Batch Load(const T* ptr) noexcept;
    [[nodiscard]] static Batch Load(const Stored& value) noexcept;
    // Lane i reads base[index lane i].
    [[nodiscard]] static Batch Gather(const T* base, Index index) noexcept;
    void Store(T* ptr) const noexcept;
    void Store(Stored& value) const noexcept;
    // Writes lane i to base[index lane i], in lane order: the highest lane wins when two lanes have one
    // index. Do not use it for +=, because lanes with one index do not add up.
    void Scatter(T* base, Index index) const noexcept;

    // Integer sums and products wrap.
    [[nodiscard]] Batch operator+(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator-(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator*(Batch rhs) const noexcept;
    // std::min(*this, other) and std::max(*this, other), lane by lane: *this wins a tie, signed zeros
    // included.
    [[nodiscard]] Batch Min(Batch other) const noexcept;
    [[nodiscard]] Batch Max(Batch other) const noexcept;

    // NaN operands compare false, except in CompareNotEqual.
    [[nodiscard]] Mask CompareEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareNotEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareLess(Batch other) const noexcept;
    [[nodiscard]] Mask CompareGreater(Batch other) const noexcept;
    // Only for float.
    [[nodiscard]] Mask CompareLessOrEqual(Batch other) const noexcept;
    [[nodiscard]] Mask CompareGreaterOrEqual(Batch other) const noexcept;

    // Lane i of the lower half pairs with lane i of the upper half, down to one lane, in every backend. For 8
    // lanes the sum is ((l0 + l4) + (l2 + l6)) + ((l1 + l5) + (l3 + l7)). The bits of a float sum depend on
    // N.
    [[nodiscard]] T HorizontalSum() const noexcept;
    [[nodiscard]] T HorizontalMin() const noexcept;
    [[nodiscard]] T HorizontalMax() const noexcept;

    // From here to ShiftRightLogical: only for int32_t.
    // The byte forms zero-extend and truncate N bytes. GatherBytes reads no other byte.
    [[nodiscard]] static Batch LoadBytes(const uint8_t* ptr) noexcept;
    [[nodiscard]] static Batch GatherBytes(const uint8_t* base, Batch index) noexcept;
    void StoreBytes(uint8_t* ptr) const noexcept;
    // Lane i is lane (index lane i) of this batch. Only the low bits of an index count.
    [[nodiscard]] Batch Lookup(Batch index) const noexcept;
    [[nodiscard]] Batch operator&(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator|(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator^(Batch rhs) const noexcept;
    [[nodiscard]] Batch operator~() const noexcept;
    // A count outside 0 to 31 shifts every bit out. ShiftRight is arithmetic, so it leaves the sign.
    [[nodiscard]] Batch ShiftLeft(int32_t count) const noexcept;
    [[nodiscard]] Batch ShiftRight(int32_t count) const noexcept;
    [[nodiscard]] Batch ShiftRightLogical(int32_t count) const noexcept;

    // From here on: only for float.
    [[nodiscard]] static Batch FromInt(Index value) noexcept;
    // static_cast<int32_t>, which truncates toward zero. Each lane must fit in an int32_t.
    [[nodiscard]] Index ToInt() const noexcept;
    [[nodiscard]] Batch operator/(Batch rhs) const noexcept;
    // Flips the sign bit, of zeros too.
    [[nodiscard]] Batch operator-() const noexcept;
    // (this * factor) + addend with one rounding, as clang fuses a scalar x * y + z. See k_FusesMultiplyAdd.
    [[nodiscard]] Batch MultiplyAdd(Batch factor, Batch addend) const noexcept;
    [[nodiscard]] Batch Sqrt() const noexcept;
    [[nodiscard]] Batch Abs() const noexcept;
    // Rounds toward zero.
    [[nodiscard]] Batch Truncate() const noexcept;
    [[nodiscard]] Batch Floor() const noexcept;
    // std::round: halfway cases go away from zero.
    [[nodiscard]] Batch RoundHalfAway() const noexcept;
    // +-0 returns -inf, +inf returns +inf, and negative values or NaN return NaN. AVX2 matches
    // Vector::Log2 and Vector::Log10 bit-for-bit; scalar calls std::log2 and std::log10.
    [[nodiscard]] Batch Log2() const noexcept;
    [[nodiscard]] Batch Log10() const noexcept;

private:
    Register data;
};

// Set lanes take when_set, clear lanes take when_clear.
template <typename T, int32_t N>
[[nodiscard]] Batch<T, N> Select(BatchMask<N> mask, Batch<T, N> when_clear, Batch<T, N> when_set) noexcept;

// std::lerp of each lane, with the bits of the MSVC library on the desktop, for finite values and t in [0,
// 1]. The scalar Lerp in Math.hpp is another formula.
template <int32_t N>
[[nodiscard]] Batch<float, N> Lerp(Batch<float, N> from, Batch<float, N> to, Batch<float, N> t) noexcept;

template <int32_t N>
struct Interleaved2
{
    Batch<float, N> First;
    Batch<float, N> Second;
};

template <int32_t N>
struct Interleaved4
{
    Batch<float, N> First;
    Batch<float, N> Second;
    Batch<float, N> Third;
    Batch<float, N> Fourth;
};

template <int32_t N>
struct InterleavedInts4
{
    Batch<int32_t, N> First;
    Batch<int32_t, N> Second;
    Batch<int32_t, N> Third;
    Batch<int32_t, N> Fourth;
};

// Reads 2N floats a0 b0 a1 b1 ... into { a, b }. No alignment requirement, here and below.
template <int32_t N>
[[nodiscard]] Interleaved2<N> LoadInterleaved2(const float* ptr) noexcept;
// Reads 4N floats a0 b0 c0 d0 a1 ... into { a, b, c, d }.
template <int32_t N>
[[nodiscard]] Interleaved4<N> LoadInterleaved4(const float* ptr) noexcept;
template <int32_t N>
[[nodiscard]] InterleavedInts4<N> LoadInterleaved4(const int32_t* ptr) noexcept;
template <int32_t N>
void StoreInterleaved2(float* ptr, Batch<float, N> first, Batch<float, N> second) noexcept;
template <int32_t N>
void StoreInterleaved4(float* ptr,
                       Batch<float, N> first,
                       Batch<float, N> second,
                       Batch<float, N> third,
                       Batch<float, N> fourth) noexcept;

}

#if DD_MATH_BATCH_BACKEND_AVX2
    #include "math/BatchBackendAVX.inl"
    #include "math/BatchHalves.inl"
#elif DD_MATH_BATCH_BACKEND_WASM
    #include "math/BatchBackendWASM.inl"
    #include "math/BatchHalves.inl"
#else
    #include "math/BatchBackendScalar.inl"
#endif
#include "math/Batch.inl"

#endif // !DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
