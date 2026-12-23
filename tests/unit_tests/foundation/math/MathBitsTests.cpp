// SpreadBits and CompactBits against a bit-by-bit loop. This file builds in foundation_tests (BMI2) and in
// math_double_scalar_tests (DD_MATH_BITS_FORCE_SCALAR), so both forms meet one reference.
#include "math/MathBits.hpp"
#include <gtest/gtest.h>
#include <cstdint>
#include <limits>
#include <random>

namespace
{
    constexpr int32_t k_Trials = 100000;

    [[nodiscard]] uint64_t ReferenceSpread(uint32_t value)
    {
        uint64_t result = 0u;

        for (uint32_t bit = 0u; bit < 32u; ++bit)
        {
            result |= static_cast<uint64_t>((value >> bit) & 1u) << (2u * bit);
        }

        return result;
    }

    [[nodiscard]] uint32_t ReferenceCompact(uint64_t value)
    {
        uint32_t result = 0u;

        for (uint32_t bit = 0u; bit < 32u; ++bit)
        {
            result |= static_cast<uint32_t>((value >> (2u * bit)) & 1u) << bit;
        }

        return result;
    }

    TEST(MathBits, SingleBitsAndLimits)
    {
        for (uint32_t bit = 0u; bit < 32u; ++bit)
        {
            ASSERT_EQ(math::SpreadBits(1u << bit), uint64_t{ 1 } << (2u * bit)) << "bit " << bit;
        }

        for (uint32_t bit = 0u; bit < 64u; ++bit)
        {
            const uint32_t expected = ((bit % 2u) == 0u) ? (1u << (bit / 2u)) : 0u;
            ASSERT_EQ(math::CompactBits(uint64_t{ 1 } << bit), expected) << "bit " << bit;
        }

        ASSERT_EQ(math::SpreadBits(0u), 0u);
        ASSERT_EQ(math::SpreadBits(std::numeric_limits<uint32_t>::max()), 0x5555555555555555ull);
        ASSERT_EQ(math::CompactBits(0u), 0u);
        constexpr uint32_t k_AllBits = std::numeric_limits<uint32_t>::max();
        ASSERT_EQ(math::CompactBits(std::numeric_limits<uint64_t>::max()), k_AllBits);
        ASSERT_EQ(math::CompactBits(0xAAAAAAAAAAAAAAAAull), 0u);
    }

    TEST(MathBits, RandomValuesAndRoundTrip)
    {
        std::mt19937_64 engine{ 29u };

        for (int32_t trial = 0; trial < k_Trials; ++trial)
        {
            const uint32_t narrow = static_cast<uint32_t>(engine());
            const uint64_t wide = engine();
            ASSERT_EQ(math::SpreadBits(narrow), ReferenceSpread(narrow));
            ASSERT_EQ(math::CompactBits(wide), ReferenceCompact(wide));
            ASSERT_EQ(math::CompactBits(math::SpreadBits(narrow)), narrow);
        }
    }
}
