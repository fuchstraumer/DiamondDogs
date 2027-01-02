#pragma once
#ifndef DIAMONDDOGS_FOUNDATION_MATH_BATCH_HPP
    // so that clangd can parse this file by itself
    #include "math/Batch.hpp"
#endif

// The reference of the tests, and the fallback for a machine without a backend: one loop per operation
namespace math
{

namespace detail
{
    template <typename Register, typename LaneFunction>
    [[nodiscard]] DD_MATH_FORCEINLINE Register MakeLanes(const LaneFunction& lane_function) noexcept
    {
        Register lanes{};

        for (size_t i = 0u; i < lanes.size(); ++i)
        {
            lanes[i] = lane_function(i);
        }

        return lanes;
    }

    // Joins lane i with lane i + half until one lane is left.
    template <typename T, size_t Count, typename Join>
    [[nodiscard]] DD_MATH_FORCEINLINE T FoldHalves(std::array<T, Count> lanes, const Join& join) noexcept
    {
        for (size_t half = Count / 2u; half > 0u; half /= 2u)
        {
            for (size_t i = 0u; i < half; ++i)
            {
                lanes[i] = join(lanes[i], lanes[i + half]);
            }
        }

        return lanes[0];
    }

    // Signed overflow is undefined, so the wrapping operations go through uint32_t.
    [[nodiscard]] DD_MATH_FORCEINLINE int32_t WrapAdd(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) + static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t WrapSubtract(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) - static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE int32_t WrapMultiply(int32_t a, int32_t b) noexcept
    {
        return static_cast<int32_t>(static_cast<uint32_t>(a) * static_cast<uint32_t>(b));
    }

    [[nodiscard]] DD_MATH_FORCEINLINE float WrapAdd(float a, float b) noexcept
    {
        return a + b;
    }

    [[nodiscard]] DD_MATH_FORCEINLINE float WrapSubtract(float a, float b) noexcept
    {
        return a - b;
    }

    [[nodiscard]] DD_MATH_FORCEINLINE float WrapMultiply(float a, float b) noexcept
    {
        return a * b;
    }

    // The bits that the AVX2 backend returns for a lane that is not positive and finite.
    [[nodiscard]] inline float LogSpecial(float value) noexcept
    {
        if (std::isnan(value))
        {
            return std::bit_cast<float>(0x7FC00000u);
        }

        if (value == 0.0f)
        {
            return -std::numeric_limits<float>::infinity();
        }

        if (value < 0.0f)
        {
            return std::bit_cast<float>(0xFFC00000u);
        }

        return value;
    }

    [[nodiscard]] inline bool IsPositiveFinite(float value) noexcept
    {
        return (value > 0.0f) && std::isfinite(value);
    }
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::AllSet() noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>([](size_t) { return true; }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::LoadBytes(const uint8_t* ptr) noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>(
        [&](size_t i)
        {
            return ptr[i] != 0u;
        }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator&(BatchMask rhs) const noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>(
        [&](size_t i)
        {
            return data[i] && rhs.data[i];
        }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator|(BatchMask rhs) const noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>(
        [&](size_t i)
        {
            return data[i] || rhs.data[i];
        }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator^(BatchMask rhs) const noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>(
        [&](size_t i)
        {
            return data[i] != rhs.data[i];
        }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> BatchMask<N>::operator~() const noexcept
{
    return BatchMask{ detail::MakeLanes<typename BatchMask::Register>([&](size_t i) { return !data[i]; }) };
}

template <int32_t N>
DD_MATH_FORCEINLINE uint32_t BatchMask<N>::LaneBits() const noexcept
{
    uint32_t bits = 0u;

    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        bits |= data[i] ? (1u << i) : 0u;
    }

    return bits;
}

template <int32_t N>
DD_MATH_FORCEINLINE void BatchMask<N>::StoreBytes(uint8_t* ptr) const noexcept
{
    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        ptr[i] = data[i] ? 1u : 0u;
    }
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N>::Batch(T x, T y, T z, T w) noexcept :
    data{ x, y, z, w }
{
    static_assert(N == 4, "only for four lanes");
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Replicate(T scalar) noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t) { return scalar; }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Load(const T* ptr) noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return ptr[i]; }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Gather(const T* base, Index index) noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return base[index.Data()[i]];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::Store(T* ptr) const noexcept
{
    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        ptr[i] = data[i];
    }
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator+(Batch rhs) const noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return detail::WrapAdd(data[i], rhs.data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator-(Batch rhs) const noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return detail::WrapSubtract(data[i], rhs.data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator*(Batch rhs) const noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return detail::WrapMultiply(data[i], rhs.data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Min(Batch other) const noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return (other.data[i] < data[i]) ? other.data[i] : data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Max(Batch other) const noexcept
{
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return (data[i] < other.data[i]) ? other.data[i] : data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareEqual(Batch other) const noexcept
{
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] == other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareNotEqual(Batch other) const noexcept
{
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] != other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareLess(Batch other) const noexcept
{
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] < other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareGreater(Batch other) const noexcept
{
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] > other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareLessOrEqual(Batch other) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] <= other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE BatchMask<N> Batch<T, N>::CompareGreaterOrEqual(Batch other) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return BatchMask<N>{ detail::MakeLanes<typename BatchMask<N>::Register>(
        [&](size_t i)
        {
            return data[i] >= other.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalSum() const noexcept
{
    return detail::FoldHalves(data, [](T a, T b) { return detail::WrapAdd(a, b); });
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalMin() const noexcept
{
    return detail::FoldHalves(data, [](T a, T b) { return (b < a) ? b : a; });
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE T Batch<T, N>::HorizontalMax() const noexcept
{
    return detail::FoldHalves(data, [](T a, T b) { return (a < b) ? b : a; });
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::LoadBytes(const uint8_t* ptr) noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return static_cast<int32_t>(ptr[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::GatherBytes(const uint8_t* base, Batch index) noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return static_cast<int32_t>(base[index.data[i]]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE void Batch<T, N>::StoreBytes(uint8_t* ptr) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        ptr[i] = static_cast<uint8_t>(data[i]);
    }
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Lookup(Batch index) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return data[static_cast<size_t>(index.data[i] & (N - 1))];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator&(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return data[i] & rhs.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator|(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return data[i] | rhs.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator^(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return data[i] ^ rhs.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator~() const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return ~data[i]; }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftLeft(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    const uint32_t bits = static_cast<uint32_t>(count);
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return (bits > 31u) ? 0 : static_cast<int32_t>(static_cast<uint32_t>(data[i]) << bits);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftRight(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    // a shift by 31 leaves only the sign, which is what a larger count gives
    const uint32_t bits = std::min(static_cast<uint32_t>(count), 31u);
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return data[i] >> bits; }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::ShiftRightLogical(int32_t count) const noexcept
{
    static_assert(std::same_as<T, int32_t>, "only for a batch of int32_t");
    const uint32_t bits = static_cast<uint32_t>(count);
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return (bits > 31u) ? 0 : static_cast<int32_t>(static_cast<uint32_t>(data[i]) >> bits);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::FromInt(Index value) noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return static_cast<float>(value.Data()[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<int32_t, N> Batch<T, N>::ToInt() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch<int32_t, N>{ detail::MakeLanes<typename Batch<int32_t, N>::Register>(
        [&](size_t i)
        {
            return static_cast<int32_t>(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator/(Batch rhs) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return data[i] / rhs.data[i];
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::operator-() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return -data[i]; }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::MultiplyAdd(Batch factor, Batch addend) const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return std::fma(data[i], factor.data[i], addend.data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Sqrt() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return std::sqrt(data[i]); }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Abs() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>([&](size_t i) { return std::abs(data[i]); }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Truncate() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return std::trunc(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Floor() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return std::floor(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::RoundHalfAway() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return std::round(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Log2() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return detail::IsPositiveFinite(data[i]) ? std::log2(data[i]) : detail::LogSpecial(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Batch<T, N>::Log10() const noexcept
{
    static_assert(std::same_as<T, float>, "only for a batch of floats");
    return Batch{ detail::MakeLanes<typename Batch::Register>(
        [&](size_t i)
        {
            return detail::IsPositiveFinite(data[i]) ? std::log10(data[i]) : detail::LogSpecial(data[i]);
        }) };
}

template <typename T, int32_t N>
DD_MATH_FORCEINLINE Batch<T, N> Select(BatchMask<N> mask,
                                       Batch<T, N> when_clear,
                                       Batch<T, N> when_set) noexcept
{
    const typename Batch<T, N>::Register clear = when_clear.Data();
    const typename Batch<T, N>::Register set = when_set.Data();
    const typename BatchMask<N>::Register picks = mask.Data();
    return Batch<T, N>{ detail::MakeLanes<typename Batch<T, N>::Register>(
        [&](size_t i)
        {
            return picks[i] ? set[i] : clear[i];
        }) };
}

template <int32_t N>
inline Batch<float, N> Lerp(Batch<float, N> from, Batch<float, N> to, Batch<float, N> t) noexcept
{
    using Register = typename Batch<float, N>::Register;
    const Register a = from.Data();
    const Register b = to.Data();
    const Register part = t.Data();
    const auto lerpLane = [&](size_t i)
    {
        return std::lerp(a[i], b[i], part[i]);
    };

    return Batch<float, N>{ detail::MakeLanes<Register>(lerpLane) };
}

template <int32_t N>
DD_MATH_FORCEINLINE Interleaved2<N> LoadInterleaved2(const float* ptr) noexcept
{
    const auto every2 = [ptr](size_t first)
    {
        return Batch<float, N>{ detail::MakeLanes<typename Batch<float, N>::Register>(
            [&](size_t i)
            {
                return ptr[(2u * i) + first];
            }) };
    };

    return Interleaved2<N>{ every2(0u), every2(1u) };
}

template <int32_t N>
DD_MATH_FORCEINLINE Interleaved4<N> LoadInterleaved4(const float* ptr) noexcept
{
    const auto every4 = [ptr](size_t first)
    {
        return Batch<float, N>{ detail::MakeLanes<typename Batch<float, N>::Register>(
            [&](size_t i)
            {
                return ptr[(4u * i) + first];
            }) };
    };

    return Interleaved4<N>{ every4(0u), every4(1u), every4(2u), every4(3u) };
}

template <int32_t N>
DD_MATH_FORCEINLINE InterleavedInts4<N> LoadInterleaved4(const int32_t* ptr) noexcept
{
    const auto every4 = [ptr](size_t first)
    {
        return Batch<int32_t, N>{ detail::MakeLanes<typename Batch<int32_t, N>::Register>(
            [&](size_t i)
            {
                return ptr[(4u * i) + first];
            }) };
    };

    return InterleavedInts4<N>{ every4(0u), every4(1u), every4(2u), every4(3u) };
}

template <int32_t N>
DD_MATH_FORCEINLINE void StoreInterleaved2(float* ptr, Batch<float, N> first, Batch<float, N> second) noexcept
{
    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        ptr[(2u * i)] = first.Data()[i];
        ptr[(2u * i) + 1u] = second.Data()[i];
    }
}

template <int32_t N>
DD_MATH_FORCEINLINE void StoreInterleaved4(float* ptr,
                                           Batch<float, N> first,
                                           Batch<float, N> second,
                                           Batch<float, N> third,
                                           Batch<float, N> fourth) noexcept
{
    for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
    {
        ptr[(4u * i)] = first.Data()[i];
        ptr[(4u * i) + 1u] = second.Data()[i];
        ptr[(4u * i) + 2u] = third.Data()[i];
        ptr[(4u * i) + 3u] = fourth.Data()[i];
    }
}

}
