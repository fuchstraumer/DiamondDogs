// The 8-lane types against plain scalar code. This file builds in foundation_tests (AVX2) and in
// math_double_scalar_tests (DD_MATH_WIDE_FORCE_SCALAR), so both backends meet one reference.
#include "math/MathWide.hpp"
#include <gtest/gtest.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <random>

namespace
{
    using math::FloatVector8;
    using math::IntVector8;
    using math::VectorMask8;
    using Floats = std::array<float, 8>;
    using Ints = std::array<int32_t, 8>;

    constexpr int32_t k_Trials = 2000;

    template <typename Expected>
    void ExpectLanes(FloatVector8 value, const Expected& expected, const char* what)
    {
        Floats lanes{};
        value.Store(lanes.data());

        for (size_t i = 0u; i < 8u; ++i)
        {
            const float want = expected(i);
            ASSERT_EQ(std::bit_cast<uint32_t>(lanes[i]), std::bit_cast<uint32_t>(want)) << what << " lane " << i;
        }
    }

    template <typename Expected>
    void ExpectLanes(IntVector8 value, const Expected& expected, const char* what)
    {
        Ints lanes{};
        value.Store(lanes.data());

        for (size_t i = 0u; i < 8u; ++i)
        {
            const int32_t want = expected(i);
            ASSERT_EQ(lanes[i], want) << what << " lane " << i;
        }
    }

    template <typename Expected>
    void ExpectMask(VectorMask8 mask, const Expected& expected, const char* what)
    {
        for (size_t i = 0u; i < 8u; ++i)
        {
            const bool want = expected(i);
            ASSERT_EQ(((mask.LaneBits() >> i) & 1u) != 0u, want) << what << " lane " << i;
        }
    }

    // Few distinct values, so that lanes tie often; both zeros and an infinity are in the set.
    [[nodiscard]] Floats RandomFloats(std::mt19937& engine)
    {
        constexpr std::array<float, 8> k_Special{ 0.0f, -0.0f, 1.0f, -1.0f, 2.5f, 1.0e5f, -1.0e30f, std::numeric_limits<float>::infinity() };
        Floats out{};

        for (float& value : out)
        {
            const uint32_t pick = engine();
            value = ((pick & 1u) != 0u) ? k_Special[(pick >> 1u) % 8u]
                                        : std::uniform_real_distribution<float>{ -9000.0f, 9000.0f }(engine);
        }

        return out;
    }

    [[nodiscard]] Ints RandomInts(std::mt19937& engine, int32_t low, int32_t high)
    {
        Ints out{};

        for (int32_t& value : out)
        {
            value = std::uniform_int_distribution<int32_t>{ low, high }(engine);
        }

        return out;
    }

    // Any bit pattern, with the values where wrap-around and sign handling can go wrong.
    [[nodiscard]] Ints RandomWideInts(std::mt19937& engine)
    {
        constexpr std::array<int32_t, 8> k_Special
        {
            std::numeric_limits<int32_t>::min(),
            std::numeric_limits<int32_t>::max(),
            0,
            1,
            -1,
            31,
            -32,
            0x40000000,
        };
        Ints out{};

        for (int32_t& value : out)
        {
            const uint32_t pick = engine();
            value = ((pick & 1u) != 0u) ? k_Special[(pick >> 1u) % 8u] : static_cast<int32_t>(engine());
        }

        return out;
    }

    // Halfway cases, their neighbours, and the values where a float stops having a fraction.
    [[nodiscard]] Floats RandomRoundingFloats(std::mt19937& engine)
    {
        constexpr std::array<float, 16> k_Special
        {
            0.0f, 0.5f, 1.5f, 2.5f,
            0.49999997f, 0.50000006f, 0.99999994f, 0.3f,
            8388607.5f, 8388608.0f, 8388609.0f, 4194304.5f,
            1.0e30f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::denorm_min(), 0.7f,
        };
        Floats out{};

        for (float& value : out)
        {
            const uint32_t pick = engine();
            const float uniform = std::uniform_real_distribution<float>{ 0.0f, 40.0f }(engine);
            const float magnitude = ((pick & 1u) != 0u) ? k_Special[(pick >> 2u) % 16u] : uniform;
            value = ((pick & 2u) != 0u) ? -magnitude : magnitude;
        }

        return out;
    }

    // Wide range of magnitudes, so that a different order of additions gives different bits.
    [[nodiscard]] Floats RandomSummands(std::mt19937& engine)
    {
        Floats out{};

        for (float& value : out)
        {
            const float mantissa = std::uniform_real_distribution<float>{ -1.0f, 1.0f }(engine);
            value = std::ldexp(mantissa, std::uniform_int_distribution<int32_t>{ -12, 24 }(engine));
        }

        return out;
    }

    [[nodiscard]] int32_t WrapMultiply(int32_t lhs, int32_t rhs)
    {
        return static_cast<int32_t>(static_cast<uint32_t>(lhs) * static_cast<uint32_t>(rhs));
    }

    [[nodiscard]] int32_t ShiftedLeft(int32_t value, int32_t count)
    {
        const bool inRange = (count >= 0) && (count < 32);
        return inRange ? static_cast<int32_t>(static_cast<uint32_t>(value) << count) : 0;
    }

    [[nodiscard]] int32_t ShiftedRight(int32_t value, int32_t count)
    {
        const bool inRange = (count >= 0) && (count < 32);
        const int32_t sign = (value < 0) ? -1 : 0;
        return inRange ? (value >> count) : sign;
    }

    [[nodiscard]] int32_t ShiftedRightLogical(int32_t value, int32_t count)
    {
        const bool inRange = (count >= 0) && (count < 32);
        return inRange ? static_cast<int32_t>(static_cast<uint32_t>(value) >> count) : 0;
    }

    void ExpectBits(float value, float expected, const char* what)
    {
        ASSERT_EQ(std::bit_cast<uint32_t>(value), std::bit_cast<uint32_t>(expected)) << what;
    }

    TEST(MathWide, FloatOperations)
    {
        std::mt19937 engine{ 7u };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const Floats a = RandomFloats(engine);
            const Floats b = RandomFloats(engine);
            const Floats c = RandomFloats(engine);
            const FloatVector8 va = FloatVector8::Load(a.data());
            const FloatVector8 vb = FloatVector8::Load(b.data());
            const FloatVector8 vc = FloatVector8::Load(c.data());
            const auto finite = [](float value) { return std::isnan(value) ? 0.0f : value; };
            const auto noNaN = [](FloatVector8 value) { return math::Select(value.CompareEqual(value), FloatVector8::Zero(), value); };

            ExpectLanes(noNaN(va + vb), [&](size_t i) { return finite(a[i] + b[i]); }, "add");
            ExpectLanes(noNaN(va - vb), [&](size_t i) { return finite(a[i] - b[i]); }, "subtract");
            ExpectLanes(noNaN(va * vb), [&](size_t i) { return finite(a[i] * b[i]); }, "multiply");
            ExpectLanes(noNaN(va / vb), [&](size_t i) { return finite(a[i] / b[i]); }, "divide");
            ExpectLanes(noNaN(va.MultiplyAdd(vb, vc)), [&](size_t i) { return finite(std::fma(a[i], b[i], c[i])); }, "fused");
            ExpectLanes(va.Abs().Sqrt(), [&](size_t i) { return std::sqrt(std::abs(a[i])); }, "abs, sqrt");
            ExpectLanes(va.Truncate(), [&](size_t i) { return std::trunc(a[i]); }, "truncate");
            ExpectLanes(va.Min(vb), [&](size_t i) { return std::min(a[i], b[i]); }, "min");
            ExpectLanes(va.Max(vb), [&](size_t i) { return std::max(a[i], b[i]); }, "max");
            ExpectMask(va.CompareEqual(vb), [&](size_t i) { return a[i] == b[i]; }, "==");
            ExpectMask(va.CompareLess(vb), [&](size_t i) { return a[i] < b[i]; }, "<");
            ExpectMask(va.CompareLessOrEqual(vb), [&](size_t i) { return a[i] <= b[i]; }, "<=");
            ExpectMask(va.CompareGreater(vb), [&](size_t i) { return a[i] > b[i]; }, ">");
            ExpectMask(va.CompareGreaterOrEqual(vb), [&](size_t i) { return a[i] >= b[i]; }, ">=");
            ExpectLanes(math::Select(va.CompareLess(vb), va, vc), [&](size_t i) { return (a[i] < b[i]) ? c[i] : a[i]; }, "select");
        }
    }

    TEST(MathWide, IntOperationsAndBytes)
    {
        std::mt19937 engine{ 11u };
        std::array<float, 64> table{};
        std::array<int32_t, 64> intTable{};

        for (size_t i = 0u; i < table.size(); ++i)
        {
            table[i] = static_cast<float>(i) * 1.25f;
            intTable[i] = 1000 - (static_cast<int32_t>(i) * 7);
        }

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const Ints a = RandomInts(engine, 0, 63);
            const Ints b = RandomInts(engine, 0, 63);
            const IntVector8 va = IntVector8::Load(a.data());
            const IntVector8 vb = IntVector8::Load(b.data());
            std::array<uint8_t, 8> bytes{};
            va.StoreBytes(bytes.data());

            ExpectLanes(IntVector8::LoadBytes(bytes.data()), [&](size_t i) { return a[i]; }, "bytes");
            ExpectMask(VectorMask8::LoadBytes(bytes.data()), [&](size_t i) { return a[i] != 0; }, "byte mask");
            ExpectLanes(va + vb, [&](size_t i) { return a[i] + b[i]; }, "add");
            ExpectLanes(va - vb, [&](size_t i) { return a[i] - b[i]; }, "subtract");
            ExpectMask(va.CompareEqual(vb), [&](size_t i) { return a[i] == b[i]; }, "==");
            ExpectMask(va.CompareNotEqual(vb), [&](size_t i) { return a[i] != b[i]; }, "!=");
            ExpectMask(va.CompareGreater(vb), [&](size_t i) { return a[i] > b[i]; }, ">");
            ExpectMask(~(va.CompareEqual(vb) | va.CompareGreater(vb)) & va.CompareNotEqual(vb), [&](size_t i) { return a[i] < b[i]; }, "mask");
            ExpectLanes(math::Select(va.CompareGreater(vb), va, vb), [&](size_t i) { return std::min(a[i], b[i]); }, "select");
            ExpectLanes(FloatVector8::Gather(table.data(), va), [&](size_t i) { return table[static_cast<size_t>(a[i])]; }, "gather");
            ExpectLanes(IntVector8::Gather(intTable.data(), va), [&](size_t i) { return intTable[static_cast<size_t>(a[i])]; }, "int gather");
            ExpectLanes(vb.Lookup(va), [&](size_t i) { return b[static_cast<size_t>(a[i] & 7)]; }, "lookup");
            ExpectLanes(FloatVector8::FromInt(va), [&](size_t i) { return static_cast<float>(a[i]); }, "from int");
        }
    }

    TEST(MathWide, IntArithmeticShiftsAndReductions)
    {
        std::mt19937 engine{ 13u };
        constexpr std::array<int32_t, 8> k_Counts{ 0, 1, 7, 30, 31, 32, 100, -1 };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const Ints a = RandomWideInts(engine);
            const Ints b = RandomWideInts(engine);
            const IntVector8 va = IntVector8::Load(a.data());
            const IntVector8 vb = IntVector8::Load(b.data());

            ExpectLanes(va * vb, [&](size_t i) { return WrapMultiply(a[i], b[i]); }, "multiply");
            ExpectLanes(va & vb, [&](size_t i) { return a[i] & b[i]; }, "and");
            ExpectLanes(va | vb, [&](size_t i) { return a[i] | b[i]; }, "or");
            ExpectLanes(va ^ vb, [&](size_t i) { return a[i] ^ b[i]; }, "xor");
            ExpectLanes(~va, [&](size_t i) { return ~a[i]; }, "not");
            ExpectLanes(va.Min(vb), [&](size_t i) { return std::min(a[i], b[i]); }, "min");
            ExpectLanes(va.Max(vb), [&](size_t i) { return std::max(a[i], b[i]); }, "max");
            ExpectMask(va.CompareLess(vb), [&](size_t i) { return a[i] < b[i]; }, "<");

            for (const int32_t count : k_Counts)
            {
                const auto shiftLeftExpected = [&](size_t i)
                {
                    return ShiftedLeft(a[i], count);
                };
                ExpectLanes(va.ShiftLeft(count), shiftLeftExpected, "shift left");
                const auto shiftRightExpected = [&](size_t i)
                {
                    return ShiftedRight(a[i], count);
                };
                ExpectLanes(va.ShiftRight(count), shiftRightExpected, "shift right");
                const auto shiftRightLogicalExpected = [&](size_t i)
                {
                    return ShiftedRightLogical(a[i], count);
                };
                ExpectLanes(va.ShiftRightLogical(count), shiftRightLogicalExpected, "logical");
            }

            uint32_t sum = 0u;

            for (const int32_t value : a)
            {
                sum += static_cast<uint32_t>(value);
            }

            ASSERT_EQ(va.HorizontalSum(), static_cast<int32_t>(sum));
            ASSERT_EQ(va.HorizontalMin(), std::ranges::min(a));
            ASSERT_EQ(va.HorizontalMax(), std::ranges::max(a));

            std::array<uint8_t, 10> bytes{};
            bytes.fill(0xCDu);
            va.CompareLess(vb).StoreBytes(bytes.data() + 1u);
            ASSERT_EQ(bytes.front(), 0xCDu);
            ASSERT_EQ(bytes.back(), 0xCDu);

            for (size_t i = 0u; i < 8u; ++i)
            {
                ASSERT_EQ(bytes[i + 1u], (a[i] < b[i]) ? 1u : 0u) << "mask bytes lane " << i;
            }
        }
    }

    TEST(MathWide, FloatSignAndRounding)
    {
        std::mt19937 engine{ 17u };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const Floats a = RandomRoundingFloats(engine);
            const FloatVector8 va = FloatVector8::Load(a.data());

            ExpectLanes(-va, [&](size_t i) { return -a[i]; }, "negate");
            ExpectLanes(va.Floor(), [&](size_t i) { return std::floor(a[i]); }, "floor");
            ExpectLanes(va.RoundHalfAway(), [&](size_t i) { return std::round(a[i]); }, "round");

            const FloatVector8 floored = va.Max(FloatVector8::Replicate(-1.0e9f));
            const FloatVector8 bounded = floored.Min(FloatVector8::Replicate(1.0e9f));
            ExpectLanes(bounded.ToInt(),
                        [&](size_t i) { return static_cast<int32_t>(std::clamp(a[i], -1.0e9f, 1.0e9f)); },
                        "to int");
        }

        const Floats limits
        {
            -2147483648.0f, 2147483520.0f, -0.0f, -0.99999994f, -1.5f, 1.5f, -2.5f, 8388607.5f,
        };
        const Ints expected{ std::numeric_limits<int32_t>::min(), 2147483520, 0, 0, -1, 1, -2, 8388607 };
        const FloatVector8 loaded = FloatVector8::Load(limits.data());
        ExpectLanes(loaded.ToInt(), [&](size_t i) { return expected[i]; }, "to int limits");

        const float nan = std::numeric_limits<float>::quiet_NaN();
        const Floats a{ nan, nan, 1.0f, 0.0f, 2.0f, 3.0f, -nan, 5.0f };
        const Floats b{ nan, 1.0f, nan, -0.0f, 2.0f, 4.0f, -nan, 5.0f };
        const FloatVector8 va = FloatVector8::Load(a.data());
        const FloatVector8 vb = FloatVector8::Load(b.data());
        ExpectMask(va.CompareNotEqual(vb), [&](size_t i) { return a[i] != b[i]; }, "!=");
        ExpectLanes(va.RoundHalfAway(), [&](size_t i) { return std::round(a[i]); }, "round NaN");
        ExpectLanes(-va, [&](size_t i) { return -a[i]; }, "negate NaN");
    }

    TEST(MathWide, FloatHorizontal)
    {
        std::mt19937 engine{ 19u };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const Floats a = RandomSummands(engine);
            const float sum = ((a[0] + a[4]) + (a[2] + a[6])) + ((a[1] + a[5]) + (a[3] + a[7]));
            ExpectBits(FloatVector8::Load(a.data()).HorizontalSum(), sum, "sum");

            // zeros of both signs, infinities and NaN, where the order of min and max shows
            Floats b = RandomFloats(engine);
            b[engine() % 8u] = ((trial % 4) == 0) ? std::numeric_limits<float>::quiet_NaN() : -0.0f;

            for (const Floats& values : { a, b })
            {
                const FloatVector8 v = FloatVector8::Load(values.data());
                const float lowEvensLow = std::min(values[0], values[4]);
                const float lowEvensHigh = std::min(values[2], values[6]);
                const float lowEvens = std::min(lowEvensLow, lowEvensHigh);
                const float lowOddsLow = std::min(values[1], values[5]);
                const float lowOddsHigh = std::min(values[3], values[7]);
                const float lowOdds = std::min(lowOddsLow, lowOddsHigh);
                const float highEvensLow = std::max(values[0], values[4]);
                const float highEvensHigh = std::max(values[2], values[6]);
                const float highEvens = std::max(highEvensLow, highEvensHigh);
                const float highOddsLow = std::max(values[1], values[5]);
                const float highOddsHigh = std::max(values[3], values[7]);
                const float highOdds = std::max(highOddsLow, highOddsHigh);
                ExpectBits(v.HorizontalMin(), std::min(lowEvens, lowOdds), "min");
                ExpectBits(v.HorizontalMax(), std::max(highEvens, highOdds), "max");
            }
        }
    }

    TEST(MathWide, InterleavedArrays)
    {
        std::mt19937 engine{ 23u };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            // one float of offset, so that no load or store is aligned
            alignas(32) std::array<float, 34> source{};
            const auto randomBits = [&]()
            {
                return std::bit_cast<float>(static_cast<uint32_t>(engine()));
            };
            std::ranges::generate(source, randomBits);
            const float* input = source.data() + 1u;

            const math::FloatVector8x2 two = math::LoadInterleaved2(input);
            ExpectLanes(two.First, [&](size_t i) { return input[2u * i]; }, "2: first");
            ExpectLanes(two.Second, [&](size_t i) { return input[(2u * i) + 1u]; }, "2: second");

            const math::FloatVector8x4 four = math::LoadInterleaved4(input);
            ExpectLanes(four.First, [&](size_t i) { return input[4u * i]; }, "4: first");
            ExpectLanes(four.Second, [&](size_t i) { return input[(4u * i) + 1u]; }, "4: second");
            ExpectLanes(four.Third, [&](size_t i) { return input[(4u * i) + 2u]; }, "4: third");
            ExpectLanes(four.Fourth, [&](size_t i) { return input[(4u * i) + 3u]; }, "4: fourth");

            alignas(32) std::array<float, 35> target{};
            target.fill(1234.5f);
            math::StoreInterleaved2(target.data() + 1u, two.First, two.Second);

            for (size_t i = 0u; i < target.size(); ++i)
            {
                const bool written = (i >= 1u) && (i < 17u);
                ExpectBits(target[i], written ? source[i] : 1234.5f, "2: store");
            }

            math::StoreInterleaved4(target.data() + 1u, four.First, four.Second, four.Third, four.Fourth);

            for (size_t i = 0u; i < target.size(); ++i)
            {
                const bool written = (i >= 1u) && (i < 33u);
                ExpectBits(target[i], written ? source[i] : 1234.5f, "4: store");
            }
        }
    }
}
