#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
    // so that clangd can parse this file by itself
    #include "math/Batch.hpp"
#endif

// What every backend shares
namespace math
{

namespace detail
{
    template <typename T, int32_t N>
    inline constexpr StoredBatch<T, N> k_LaneNumbers = []() constexpr
    {
        StoredBatch<T, N> numbers{};

        for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
        {
            numbers[i] = static_cast<T>(i);
        }

        return numbers;
    }();
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N>& BatchMask<N>::operator&=(BatchMask rhs) noexcept
{
    *this = *this & rhs;
    return *this;
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N>& BatchMask<N>::operator|=(BatchMask rhs) noexcept
{
    *this = *this | rhs;
    return *this;
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N>& BatchMask<N>::operator^=(BatchMask rhs) noexcept
{
    *this = *this ^ rhs;
    return *this;
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::AllClear() noexcept
{
    return BatchMask{};
}

template <int32_t N>
template <int32_t Count>
DD_MATH_FORCEINLINE bool BatchMask<N>::AllTrue() const noexcept
{
    static_assert(Count >= 1 && Count <= N, "Count must be in [1, N]");
    constexpr uint32_t k_Bits = ~uint32_t{ 0u } >> (32 - Count);
    return (LaneBits() & k_Bits) == k_Bits;
}

template <int32_t N>
template <int32_t Count>
DD_MATH_FORCEINLINE bool BatchMask<N>::AnyTrue() const noexcept
{
    static_assert(Count >= 1 && Count <= N, "Count must be in [1, N]");
    constexpr uint32_t k_Bits = ~uint32_t{ 0u } >> (32 - Count);
    return (LaneBits() & k_Bits) != 0u;
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Zero() noexcept
{
    return Batch{};
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Ramp(T first) noexcept
{
    return Replicate(first) + Load(detail::k_LaneNumbers<T, N>.values.data());
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Load(const Stored& value) noexcept
{
    return Load(&value[0u]);
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::Store(Stored& value) const noexcept
{
    Store(&value[0u]);
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::Scatter(T* base, Index index) const noexcept
{
    StoredBatch<int32_t, N> at;
    StoredBatch<T, N> lanes;
    index.Store(at.values.data());
    Store(lanes.values.data());

    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        base[at[i]] = lanes[i];
    }
}

#if DD_MATH_BATCH_BACKEND_AVX2 || DD_MATH_BATCH_BACKEND_WASM
template <int32_t N>
inline Batch<float, N> Lerp(Batch<float, N> from, Batch<float, N> to, Batch<float, N> t) noexcept
{
    const Batch<float, N> zero = Batch<float, N>::Zero();
    const Batch<float, N> one = Batch<float, N>::Replicate(1.0f);

    // std::lerp calls std::fma for the first sum. clang fuses the second one where the machine can, and cl does not.
#if DD_MATH_BATCH_BACKEND_AVX2
    const Batch<float, N> along = t.MultiplyAdd(to - from, from);
#else
    const Batch<float, N> along = from + (t * (to - from));
#endif

#if defined(__clang__) && DD_MATH_BATCH_BACKEND_AVX2
    const Batch<float, N> mixed = t.MultiplyAdd(to, (one - t) * from);
#else
    const Batch<float, N> mixed = (t * to) + ((one - t) * from);
#endif

    // the branches of the library: past the end is the end, and t = 1 gives the end exactly
    const Batch<float, N> rising = Select(along.CompareGreater(to), along, to);
    const Batch<float, N> falling = Select(to.CompareGreater(along), along, to);
    const Batch<float, N> monotonic = Select(to.CompareGreater(from), falling, rising);
    const Batch<float, N> sameSign = Select(t.CompareGreaterOrEqual(one), monotonic, to);
    const BatchMask<N> signsDiffer = (zero.CompareGreaterOrEqual(from) & to.CompareGreaterOrEqual(zero)) |
                                     (from.CompareGreaterOrEqual(zero) & zero.CompareGreaterOrEqual(to));
    return Select(signsDiffer, sameSign, mixed);
}
#endif

}
