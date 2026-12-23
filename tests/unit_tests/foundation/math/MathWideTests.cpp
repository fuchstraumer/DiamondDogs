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
}
