#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
    // so that clangd can parse this file by itself
    #include "math/Batch.hpp"
#endif

// The batches that are larger than a register: each operation runs on the two halves
namespace math
{

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::AllSet() noexcept
{
    return BatchMask{ Register{ BatchMask<N / 2>::AllSet(), BatchMask<N / 2>::AllSet() } };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::LoadBytes(const uint8_t* ptr) noexcept
{
    return BatchMask{ Register{ BatchMask<N / 2>::LoadBytes(ptr),
                                BatchMask<N / 2>::LoadBytes(ptr + (N / 2)) } };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator&(BatchMask rhs) const noexcept
{
    return BatchMask{ Register{ data.Low & rhs.data.Low, data.High & rhs.data.High } };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator|(BatchMask rhs) const noexcept
{
    return BatchMask{ Register{ data.Low | rhs.data.Low, data.High | rhs.data.High } };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator^(BatchMask rhs) const noexcept
{
    return BatchMask{ Register{ data.Low ^ rhs.data.Low, data.High ^ rhs.data.High } };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator~() const noexcept
{
    return BatchMask{ Register{ ~data.Low, ~data.High } };
}

template <int32_t N>
DD_MATH_FORCEINLINE uint32_t BatchMask<N>::LaneBits() const noexcept
{
    return data.Low.LaneBits() | (data.High.LaneBits() << (N / 2));
}

template <int32_t N>
DD_MATH_FORCEINLINE void BatchMask<N>::StoreBytes(uint8_t* ptr) const noexcept
{
    data.Low.StoreBytes(ptr);
    data.High.StoreBytes(ptr + (N / 2));
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N>::Batch(T, T, T, T) noexcept :
    data{}
{
    static_assert(N == 4, "only for four lanes");
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Replicate(T scalar) noexcept
{
    return Batch{ Register{ Batch<T, N / 2>::Replicate(scalar), Batch<T, N / 2>::Replicate(scalar) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Load(const T* ptr) noexcept
{
    return Batch{ Register{ Batch<T, N / 2>::Load(ptr), Batch<T, N / 2>::Load(ptr + (N / 2)) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Gather(const T* base, Index index) noexcept
{
    return Batch{ Register{ Batch<T, N / 2>::Gather(base, index.Data().Low),
                            Batch<T, N / 2>::Gather(base, index.Data().High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::Store(T* ptr) const noexcept
{
    data.Low.Store(ptr);
    data.High.Store(ptr + (N / 2));
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator+(Batch rhs) const noexcept
{
    return Batch{ Register{ data.Low + rhs.data.Low, data.High + rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator-(Batch rhs) const noexcept
{
    return Batch{ Register{ data.Low - rhs.data.Low, data.High - rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator*(Batch rhs) const noexcept
{
    return Batch{ Register{ data.Low * rhs.data.Low, data.High * rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Min(Batch other) const noexcept
{
    return Batch{ Register{ data.Low.Min(other.data.Low), data.High.Min(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Max(Batch other) const noexcept
{
    return Batch{ Register{ data.Low.Max(other.data.Low), data.High.Max(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareEqual(Batch other) const noexcept
{
    return Mask{ typename Mask::Register{ data.Low.CompareEqual(other.data.Low),
                                          data.High.CompareEqual(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareNotEqual(Batch other) const noexcept
{
    return Mask{ typename Mask::Register{ data.Low.CompareNotEqual(other.data.Low),
                                          data.High.CompareNotEqual(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareLess(Batch other) const noexcept
{
    return Mask{ typename Mask::Register{ data.Low.CompareLess(other.data.Low),
                                          data.High.CompareLess(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareGreater(Batch other) const noexcept
{
    return Mask{ typename Mask::Register{ data.Low.CompareGreater(other.data.Low),
                                          data.High.CompareGreater(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareLessOrEqual(Batch other) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Mask{ typename Mask::Register{ data.Low.CompareLessOrEqual(other.data.Low),
                                          data.High.CompareLessOrEqual(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareGreaterOrEqual(Batch other) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Mask{ typename Mask::Register{ data.Low.CompareGreaterOrEqual(other.data.Low),
                                          data.High.CompareGreaterOrEqual(other.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalSum() const noexcept
{
    return (data.Low + data.High).HorizontalSum();
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalMin() const noexcept
{
    return data.Low.Min(data.High).HorizontalMin();
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalMax() const noexcept
{
    return data.Low.Max(data.High).HorizontalMax();
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::LoadBytes(const uint8_t* ptr) noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ Batch<T, N / 2>::LoadBytes(ptr), Batch<T, N / 2>::LoadBytes(ptr + (N / 2)) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::GatherBytes(const uint8_t* base, Batch index) noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ Batch<T, N / 2>::GatherBytes(base, index.data.Low),
                            Batch<T, N / 2>::GatherBytes(base, index.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::StoreBytes(uint8_t* ptr) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    data.Low.StoreBytes(ptr);
    data.High.StoreBytes(ptr + (N / 2));
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Lookup(Batch index) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    StoredBatch<int32_t, N> lanes;
    StoredBatch<int32_t, N> at;
    Store(lanes.values.data());
    index.Store(at.values.data());

    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        at[i] = lanes[static_cast<size_t>(at[i] & (N - 1))];
    }

    return Load(at.values.data());
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator&(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low & rhs.data.Low, data.High & rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator|(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low | rhs.data.Low, data.High | rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator^(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low ^ rhs.data.Low, data.High ^ rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator~() const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ ~data.Low, ~data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftLeft(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low.ShiftLeft(count), data.High.ShiftLeft(count) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftRight(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low.ShiftRight(count), data.High.ShiftRight(count) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftRightLogical(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ Register{ data.Low.ShiftRightLogical(count), data.High.ShiftRightLogical(count) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::FromInt(Index value) noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ Batch<T, N / 2>::FromInt(value.Data().Low),
                            Batch<T, N / 2>::FromInt(value.Data().High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<int32_t, N> Batch<T, N>::ToInt() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Index{ typename Index::Register{ data.Low.ToInt(), data.High.ToInt() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator/(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low / rhs.data.Low, data.High / rhs.data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator-() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ -data.Low, -data.High } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::MultiplyAdd(Batch factor, Batch addend) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.MultiplyAdd(factor.data.Low, addend.data.Low),
                            data.High.MultiplyAdd(factor.data.High, addend.data.High) } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Sqrt() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Sqrt(), data.High.Sqrt() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Abs() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Abs(), data.High.Abs() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Truncate() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Truncate(), data.High.Truncate() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Floor() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Floor(), data.High.Floor() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::RoundHalfAway() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.RoundHalfAway(), data.High.RoundHalfAway() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Log2() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Log2(), data.High.Log2() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Log10() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ Register{ data.Low.Log10(), data.High.Log10() } };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Select(BatchMask<N> mask,
                                       Batch<T, N> when_clear,
                                       Batch<T, N> when_set) noexcept
{
    const typename Batch<T, N>::Register clear = when_clear.Data();
    const typename Batch<T, N>::Register set = when_set.Data();
    return Batch<T, N>{ typename Batch<T, N>::Register{ Select(mask.Data().Low, clear.Low, set.Low),
                                                         Select(mask.Data().High, clear.High, set.High) } };
}

namespace detail
{
    template <int32_t N, typename T>
    [[nodiscard]] DD_MATH_FORCEINLINE Batch<T, N> JoinHalves(Batch<T, N / 2> low, Batch<T, N / 2> high) noexcept
    {
        return Batch<T, N>{ typename Batch<T, N>::Register{ low, high } };
    }
}

template <int32_t N>
DD_MATH_FORCEINLINE Interleaved2<N> LoadInterleaved2(const float* ptr) noexcept
{
    const Interleaved2<N / 2> low = LoadInterleaved2<N / 2>(ptr);
    const Interleaved2<N / 2> high = LoadInterleaved2<N / 2>(ptr + N);
    return Interleaved2<N>
    {
        detail::JoinHalves<N>(low.First, high.First),
        detail::JoinHalves<N>(low.Second, high.Second),
    };
}

template <int32_t N>
DD_MATH_FORCEINLINE Interleaved4<N> LoadInterleaved4(const float* ptr) noexcept
{
    const Interleaved4<N / 2> low = LoadInterleaved4<N / 2>(ptr);
    const Interleaved4<N / 2> high = LoadInterleaved4<N / 2>(ptr + (2 * N));
    return Interleaved4<N>
    {
        detail::JoinHalves<N>(low.First, high.First),
        detail::JoinHalves<N>(low.Second, high.Second),
        detail::JoinHalves<N>(low.Third, high.Third),
        detail::JoinHalves<N>(low.Fourth, high.Fourth),
    };
}

template <int32_t N>
DD_MATH_FORCEINLINE InterleavedInts4<N> LoadInterleaved4(const int32_t* ptr) noexcept
{
    const InterleavedInts4<N / 2> low = LoadInterleaved4<N / 2>(ptr);
    const InterleavedInts4<N / 2> high = LoadInterleaved4<N / 2>(ptr + (2 * N));
    return InterleavedInts4<N>
    {
        detail::JoinHalves<N>(low.First, high.First),
        detail::JoinHalves<N>(low.Second, high.Second),
        detail::JoinHalves<N>(low.Third, high.Third),
        detail::JoinHalves<N>(low.Fourth, high.Fourth),
    };
}

template <int32_t N>
DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, Batch<float, N> first, Batch<float, N> second) noexcept
{
    StoreInterleaved2(ptr, first.Data().Low, second.Data().Low);
    StoreInterleaved2(ptr + N, first.Data().High, second.Data().High);
}

template <int32_t N>
DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           Batch<float, N> first,
                                           Batch<float, N> second,
                                           Batch<float, N> third,
                                           Batch<float, N> fourth) noexcept
{
    StoreInterleaved4(ptr, first.Data().Low, second.Data().Low, third.Data().Low, fourth.Data().Low);
    StoreInterleaved4(ptr + (2 * N),
                      first.Data().High,
                      second.Data().High,
                      third.Data().High,
                      fourth.Data().High);
}

}
