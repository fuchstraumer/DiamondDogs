// Every count of Batch against plain scalar code: one register, two registers, and more. This file builds in
// foundation_tests (AVX2, or WASM) and in math_double_scalar_tests, so every backend meets one reference.
#include "math/Batch.hpp"
#include "math/BatchDouble.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>
#include <span>
#include <vector>

namespace
{
    using math::Batch;
    using math::BatchMask;

    constexpr int32_t k_Trials = 500;

    template <typename T>
    [[nodiscard]] uint64_t BitsOf(T value)
    {
        if constexpr (sizeof(T) == 8u)
        {
            return std::bit_cast<uint64_t>(value);
        }
        else
        {
            return std::bit_cast<uint32_t>(value);
        }
    }

    // Any NaN is as good as another, because the backends choose different ones.
    template <typename T>
    void ExpectSame(T actual, T expected, const char* what, size_t lane)
    {
        const bool bothNaN = (actual != actual) && (expected != expected);
        ASSERT_TRUE(bothNaN || BitsOf(actual) == BitsOf(expected))
            << what << " lane " << lane << ": " << actual << " and not " << expected;
    }

    template <typename T, int32_t N, typename Expected>
    void ExpectLanes(Batch<T, N> value, const Expected& expected, const char* what)
    {
        std::array<T, static_cast<size_t>(N)> lanes{};
        value.Store(lanes.data());

        for (size_t i = 0u; i < lanes.size(); ++i)
        {
            ASSERT_NO_FATAL_FAILURE(ExpectSame<T>(lanes[i], static_cast<T>(expected(i)), what, i));
        }
    }

    template <int32_t N, typename Expected>
    void ExpectMask(BatchMask<N> mask, const Expected& expected, const char* what)
    {
        uint32_t bits = 0u;
        std::array<uint8_t, static_cast<size_t>(N) + 2u> bytes{};
        bytes.fill(0xCDu);
        mask.StoreBytes(bytes.data() + 1u);
        ASSERT_EQ(bytes.front(), 0xCDu) << what;
        ASSERT_EQ(bytes.back(), 0xCDu) << what;

        for (size_t i = 0u; i < static_cast<size_t>(N); ++i)
        {
            const bool want = expected(i);
            bits |= want ? (1u << i) : 0u;
            ASSERT_EQ(bytes[i + 1u], want ? 1u : 0u) << what << " byte " << i;
        }

        ASSERT_EQ(mask.LaneBits(), bits) << what;
        ASSERT_EQ(mask.AnyTrue(), bits != 0u) << what;
        ASSERT_EQ((~mask).AllTrue(), bits == 0u) << what;
        ASSERT_EQ(mask.template AllTrue<3>(), (bits & 7u) == 7u) << what;
        ASSERT_EQ(BatchMask<N>::LoadBytes(bytes.data() + 1u).LaneBits(), bits) << what;
    }

    // Ties, signed zeros, halves, infinities, NaN and subnormals among ordinary values
    template <typename T>
    [[nodiscard]] T RandomReal(std::mt19937& engine)
    {
        using Limits = std::numeric_limits<T>;
        constexpr std::array<T, 12> k_Special
        {
            T(0), -T(0), T(1), T(0.5), T(1.5), T(-2.5),
            Limits::infinity(), -Limits::infinity(), Limits::quiet_NaN(), Limits::denorm_min(), T(1.0e30), T(-0.49999997),
        };
        const uint32_t pick = engine();
        return ((pick & 1u) != 0u) ? k_Special[(pick >> 1u) % k_Special.size()]
                                   : std::uniform_real_distribution<T>{ T(-9000), T(9000) }(engine);
    }

    template <typename T>
    [[nodiscard]] T ExpectedMultiplyAdd(T a, T b, T c)
    {
        if constexpr (math::k_FusesMultiplyAdd)
        {
            return std::fma(a, b, c);
        }
        else
        {
            return (a * b) + c;
        }
    }

    // The order that Batch.hpp gives: lane i joins lane i + half, down to one lane.
    template <typename T, size_t Count, typename Join>
    [[nodiscard]] T Fold(std::array<T, Count> lanes, const Join& join)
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

    // What float and double batches have in common
    template <typename T, int32_t N>
    void CheckReals()
    {
        using Reals = Batch<T, N>;
        using Lanes = std::array<T, static_cast<size_t>(N)>;
        std::mt19937 engine{ 41u + static_cast<uint32_t>(N) };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            Lanes a{};
            Lanes b{};
            Lanes c{};
            Lanes tame{};

            for (size_t i = 0u; i < a.size(); ++i)
            {
                a[i] = RandomReal<T>(engine);
                b[i] = ((engine() % 4u) == 0u) ? a[i] : RandomReal<T>(engine);
                c[i] = RandomReal<T>(engine);
                tame[i] = std::uniform_real_distribution<T>{ T(-1.0e6), T(1.0e6) }(engine);
            }

            const Reals va = Reals::Load(a.data());
            const Reals vb = Reals::Load(b.data());
            const Reals vc = Reals::Load(c.data());
            const Reals vt = Reals::Load(tame.data());
            ExpectLanes(va + vb, [&](size_t i) { return a[i] + b[i]; }, "add");
            ExpectLanes(va - vb, [&](size_t i) { return a[i] - b[i]; }, "subtract");
            ExpectLanes(va * vb, [&](size_t i) { return a[i] * b[i]; }, "multiply");
            ExpectLanes(va / vb, [&](size_t i) { return a[i] / b[i]; }, "divide");
            ExpectLanes(-va, [&](size_t i) { return -a[i]; }, "negate");
            ExpectLanes(vt.MultiplyAdd(vt, vb), [&](size_t i) { return ExpectedMultiplyAdd(tame[i], tame[i], b[i]); }, "multiply add");
            ExpectLanes(va.Abs().Sqrt(), [&](size_t i) { return std::sqrt(std::abs(a[i])); }, "abs, sqrt");
            ExpectLanes(va.Truncate(), [&](size_t i) { return std::trunc(a[i]); }, "truncate");
            ExpectLanes(va.Floor(), [&](size_t i) { return std::floor(a[i]); }, "floor");
            ExpectLanes(va.RoundHalfAway(), [&](size_t i) { return std::round(a[i]); }, "round");
            ExpectLanes(va.Min(vb), [&](size_t i) { return std::min(a[i], b[i]); }, "min");
            ExpectLanes(va.Max(vb), [&](size_t i) { return std::max(a[i], b[i]); }, "max");
            ExpectMask(va.CompareEqual(vb), [&](size_t i) { return a[i] == b[i]; }, "==");
            ExpectMask(va.CompareNotEqual(vb), [&](size_t i) { return a[i] != b[i]; }, "!=");
            ExpectMask(va.CompareLess(vb), [&](size_t i) { return a[i] < b[i]; }, "<");
            ExpectMask(va.CompareLessOrEqual(vb), [&](size_t i) { return a[i] <= b[i]; }, "<=");
            ExpectMask(va.CompareGreater(vb), [&](size_t i) { return a[i] > b[i]; }, ">");
            ExpectMask(va.CompareGreaterOrEqual(vb), [&](size_t i) { return a[i] >= b[i]; }, ">=");
            ExpectLanes(Select(va.CompareLess(vb), vb, vc), [&](size_t i) { return (a[i] < b[i]) ? c[i] : b[i]; }, "select");
            ExpectLanes(vt.ToInt(), [&](size_t i) { return static_cast<int32_t>(tame[i]); }, "to int");
            ExpectLanes(Reals::FromInt(vt.ToInt()), [&](size_t i) { return static_cast<T>(static_cast<int32_t>(tame[i])); }, "from int");
            ExpectLanes(Reals::Ramp(tame[0]), [&](size_t i) { return tame[0] + static_cast<T>(i); }, "ramp");
            ASSERT_NO_FATAL_FAILURE(ExpectSame<T>(vt.HorizontalSum(), Fold(tame, [](T x, T y) { return x + y; }), "sum", 0u));
            ASSERT_EQ(vt.HorizontalMin(), std::ranges::min(tame));
            ASSERT_EQ(vt.HorizontalMax(), std::ranges::max(tame));
        }
    }

    template <int32_t N>
    void CheckInts()
    {
        using Ints = Batch<int32_t, N>;
        using Lanes = std::array<int32_t, static_cast<size_t>(N)>;
        std::mt19937 engine{ 43u + static_cast<uint32_t>(N) };
        const auto wrap = [](uint32_t value) { return static_cast<int32_t>(value); };
        const auto bits = [](int32_t value) { return static_cast<uint32_t>(value); };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            Lanes a{};
            Lanes b{};

            for (size_t i = 0u; i < a.size(); ++i)
            {
                a[i] = ((engine() % 8u) == 0u) ? std::numeric_limits<int32_t>::min() : wrap(engine());
                b[i] = ((engine() % 4u) == 0u) ? a[i] : wrap(engine());
            }

            const Ints va = Ints::Load(a.data());
            const Ints vb = Ints::Load(b.data());
            ExpectLanes(va + vb, [&](size_t i) { return wrap(bits(a[i]) + bits(b[i])); }, "add");
            ExpectLanes(va - vb, [&](size_t i) { return wrap(bits(a[i]) - bits(b[i])); }, "subtract");
            ExpectLanes(va * vb, [&](size_t i) { return wrap(bits(a[i]) * bits(b[i])); }, "multiply");
            ExpectLanes(va & vb, [&](size_t i) { return a[i] & b[i]; }, "and");
            ExpectLanes(va | vb, [&](size_t i) { return a[i] | b[i]; }, "or");
            ExpectLanes(va ^ vb, [&](size_t i) { return a[i] ^ b[i]; }, "xor");
            ExpectLanes(~va, [&](size_t i) { return ~a[i]; }, "not");
            ExpectLanes(va.Min(vb), [&](size_t i) { return std::min(a[i], b[i]); }, "min");
            ExpectLanes(va.Max(vb), [&](size_t i) { return std::max(a[i], b[i]); }, "max");
            ExpectLanes(vb.Lookup(va), [&](size_t i) { return b[bits(a[i]) % static_cast<uint32_t>(N)]; }, "lookup");
            ExpectLanes(Ints::Ramp(a[0]), [&](size_t i) { return wrap(bits(a[0]) + static_cast<uint32_t>(i)); }, "ramp");
            ExpectMask(va.CompareEqual(vb), [&](size_t i) { return a[i] == b[i]; }, "==");
            ExpectMask(va.CompareNotEqual(vb), [&](size_t i) { return a[i] != b[i]; }, "!=");
            ExpectMask(va.CompareLess(vb), [&](size_t i) { return a[i] < b[i]; }, "<");
            ExpectMask(va.CompareGreater(vb), [&](size_t i) { return a[i] > b[i]; }, ">");
            ExpectMask(va.CompareLess(vb) ^ va.CompareNotEqual(vb), [&](size_t i) { return a[i] > b[i]; }, "mask xor");
            ExpectLanes(Select(va.CompareGreater(vb), va, vb), [&](size_t i) { return std::min(a[i], b[i]); }, "select");

            for (const int32_t count : { 0, 1, 13, 31, 32, 33, 64, -1 })
            {
                const bool inRange = (count >= 0) && (count < 32);
                ExpectLanes(va.ShiftLeft(count), [&](size_t i) { return inRange ? wrap(bits(a[i]) << count) : 0; }, "left");
                ExpectLanes(va.ShiftRight(count), [&](size_t i) { return a[i] >> (inRange ? count : 31); }, "right");
                ExpectLanes(va.ShiftRightLogical(count), [&](size_t i) { return inRange ? wrap(bits(a[i]) >> count) : 0; }, "logical");
            }

            uint32_t sum = 0u;

            for (const int32_t value : a)
            {
                sum += bits(value);
            }

            ASSERT_EQ(va.HorizontalSum(), wrap(sum));
            ASSERT_EQ(va.HorizontalMin(), std::ranges::min(a));
            ASSERT_EQ(va.HorizontalMax(), std::ranges::max(a));

            std::array<uint8_t, static_cast<size_t>(N) + 2u> bytes{};
            bytes.fill(0xCDu);
            va.StoreBytes(bytes.data() + 1u);
            ASSERT_EQ(bytes.front(), 0xCDu);
            ASSERT_EQ(bytes.back(), 0xCDu);
            ExpectLanes(Ints::LoadBytes(bytes.data() + 1u), [&](size_t i) { return a[i] & 0xFF; }, "bytes");

            std::array<int32_t, (4u * static_cast<size_t>(N)) + 1u> source{};
            std::ranges::generate(source, [&]() { return wrap(engine()); });
            const int32_t* input = source.data() + 1u;
            const math::InterleavedInts4<N> four = math::LoadInterleaved4<N>(input);
            ExpectLanes(four.First, [&](size_t i) { return input[4u * i]; }, "4 ints: first");
            ExpectLanes(four.Second, [&](size_t i) { return input[(4u * i) + 1u]; }, "4 ints: second");
            ExpectLanes(four.Third, [&](size_t i) { return input[(4u * i) + 2u]; }, "4 ints: third");
            ExpectLanes(four.Fourth, [&](size_t i) { return input[(4u * i) + 3u]; }, "4 ints: fourth");
        }
    }

    // Loads and stores that use an index, for a batch of any type
    template <typename T, int32_t N>
    void CheckIndexed()
    {
        using Values = Batch<T, N>;
        using Ints = Batch<int32_t, N>;
        std::mt19937 engine{ 47u };
        std::array<T, 64> table{};
        std::array<uint8_t, 64> bytes{};

        for (size_t i = 0u; i < table.size(); ++i)
        {
            table[i] = static_cast<T>(1000 - (static_cast<int32_t>(i) * 7));
            bytes[i] = static_cast<uint8_t>(255u - (i * 3u));
        }

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            std::array<int32_t, static_cast<size_t>(N)> index{};
            std::ranges::generate(index, [&]() { return static_cast<int32_t>(engine() % 24u) - 12; });
            const Ints at = Ints::Load(index.data());
            const T* middle = table.data() + 32;
            const Values gathered = Values::Gather(middle, at);
            ExpectLanes(gathered, [&](size_t i) { return middle[index[i]]; }, "gather");
            ExpectLanes(Ints::GatherBytes(bytes.data() + 32, at), [&](size_t i) { return int32_t{ bytes[static_cast<size_t>(32 + index[i])] }; }, "gather bytes");

            // few places, so that lanes share one: the highest lane wins
            std::array<T, 24> target{};
            std::array<T, 24> expected{};
            Values::Ramp(T(1)).Scatter(target.data() + 12, at);

            for (size_t i = 0u; i < index.size(); ++i)
            {
                expected[static_cast<size_t>(12 + index[i])] = static_cast<T>(i + 1u);
            }

            ASSERT_EQ(target, expected);

            typename Values::Stored stored{};
            gathered.Store(stored);
            ExpectLanes(Values::Load(stored), [&](size_t i) { return middle[index[i]]; }, "stored type");
        }
    }

    template <int32_t N>
    void CheckFloatOnly()
    {
        using Floats = Batch<float, N>;
        constexpr size_t k_Count = static_cast<size_t>(N);
        std::mt19937 engine{ 53u };
        std::vector<float> source((4u * k_Count) + 1u);

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            std::ranges::generate(source, [&]() { return std::uniform_real_distribution<float>{ 0.0f, 9.0f }(engine); });
            const float* input = source.data() + 1u;
            const math::Interleaved2<N> two = math::LoadInterleaved2<N>(input);
            ExpectLanes(two.First, [&](size_t i) { return input[2u * i]; }, "2: first");
            ExpectLanes(two.Second, [&](size_t i) { return input[(2u * i) + 1u]; }, "2: second");
            const math::Interleaved4<N> four = math::LoadInterleaved4<N>(input);
            ExpectLanes(four.First, [&](size_t i) { return input[4u * i]; }, "4: first");
            ExpectLanes(four.Second, [&](size_t i) { return input[(4u * i) + 1u]; }, "4: second");
            ExpectLanes(four.Third, [&](size_t i) { return input[(4u * i) + 2u]; }, "4: third");
            ExpectLanes(four.Fourth, [&](size_t i) { return input[(4u * i) + 3u]; }, "4: fourth");

            std::vector<float> target(source.size() + 1u, -1.0f);
            math::StoreInterleaved4(target.data() + 1u, four.First, four.Second, four.Third, four.Fourth);
            ASSERT_TRUE(std::ranges::equal(std::span{ target }.subspan(1u, 4u * k_Count), std::span{ source }.subspan(1u)));
            ASSERT_EQ(target.front(), -1.0f);
            ASSERT_EQ(target.back(), -1.0f);
            std::ranges::fill(target, -1.0f);
            math::StoreInterleaved2(target.data() + 1u, two.First, two.Second);
            ASSERT_TRUE(std::ranges::equal(std::span{ target }.subspan(1u, 2u * k_Count), std::span{ source }.subspan(1u, 2u * k_Count)));
            ASSERT_EQ(target[(2u * k_Count) + 1u], -1.0f);

            const Floats value = Floats::Load(input);
            std::array<float, k_Count> log2{};
            std::array<float, k_Count> log10{};
            value.Log2().Store(log2.data());
            value.Log10().Store(log10.data());
            const Floats part = Floats::Load(input + k_Count) * Floats::Replicate(1.0f / 9.0f);
            std::array<float, k_Count> parts{};
            part.Store(parts.data());

            for (size_t i = 0u; i < k_Count; ++i)
            {
                ASSERT_NEAR(log2[i], std::log2(static_cast<double>(input[i])), 1.0e-5) << input[i];
                ASSERT_NEAR(log10[i], std::log10(static_cast<double>(input[i])), 8.0e-6) << input[i];
            }

            ExpectLanes(Lerp(value, -value, part), [&](size_t i) { return std::lerp(input[i], -input[i], parts[i]); }, "lerp");
        }
    }

    TEST(Batch, Floats)
    {
        CheckReals<float, 4>();
        CheckReals<float, 8>();
        CheckReals<float, 16>();
        CheckFloatOnly<4>();
        CheckFloatOnly<8>();
        CheckFloatOnly<16>();
    }

    TEST(Batch, Ints)
    {
        CheckInts<4>();
        CheckInts<8>();
        CheckInts<16>();
    }

    TEST(Batch, Doubles)
    {
        CheckReals<double, 4>();
        CheckIndexed<double, 4>();

        // the functions are those of DoubleVector, which has its own tests
        const math::Batch<double, 4> value{ 0.1, 0.5, 0.9, 1.0 };
        const math::Batch<double, 4> round = math::SinCos(math::ASin(value)).Sin;
        std::array<double, 4> lanes{};
        round.Store(lanes.data());
        EXPECT_NEAR(lanes[1], 0.5, 1.0e-15);
        EXPECT_EQ(value.ToVector().z(), 0.9);
    }

    TEST(Batch, Indexed)
    {
        CheckIndexed<float, 4>();
        CheckIndexed<float, 8>();
        CheckIndexed<float, 16>();
        CheckIndexed<int32_t, 4>();
        CheckIndexed<int32_t, 8>();
        CheckIndexed<int32_t, 16>();
    }
}
