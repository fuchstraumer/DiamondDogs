#include <gtest/gtest.h>

#include "utility/TaggedBool.hpp"

#include <type_traits>

namespace
{
    struct AlphaTag
    {
    };

    struct BetaTag
    {
    };

    using AlphaFlag = TaggedBool<AlphaTag>;
    using BetaFlag = TaggedBool<BetaTag>;

    static_assert(!std::is_same_v<AlphaFlag, BetaFlag>);
    static_assert(std::is_constructible_v<AlphaFlag, bool>);
    static_assert(!std::is_convertible_v<bool, AlphaFlag>);
    static_assert(!std::is_constructible_v<AlphaFlag, int>);
    static_assert(!std::is_constructible_v<AlphaFlag, double>);
    static_assert(!std::is_constructible_v<AlphaFlag, void*>);
    static_assert(std::is_constructible_v<bool, AlphaFlag>);
    static_assert(!std::is_convertible_v<AlphaFlag, bool>);
    static_assert(!std::is_convertible_v<AlphaFlag, BetaFlag>);
    static_assert(std::is_constructible_v<BetaFlag, AlphaFlag>);

    static_assert(static_cast<bool>(AlphaFlag{ true }));
    static_assert(!static_cast<bool>(AlphaFlag{ false }));
    static_assert(!AlphaFlag{ false } == AlphaFlag{ true });
    static_assert(!AlphaFlag{ true } == AlphaFlag{ false });
    static_assert(AlphaFlag{ true } == AlphaFlag{ true });
    static_assert(AlphaFlag{ true } != AlphaFlag{ false });
}

TEST(TaggedBoolTest, ExplicitConstructionAndBooleanConversion)
{
    const AlphaFlag enabled{ true };
    const AlphaFlag disabled{ false };

    EXPECT_TRUE(static_cast<bool>(enabled));
    EXPECT_FALSE(static_cast<bool>(disabled));
}

TEST(TaggedBoolTest, NegationAndEquality)
{
    const AlphaFlag enabled{ true };
    const AlphaFlag disabled{ false };

    EXPECT_EQ(!enabled, disabled);
    EXPECT_EQ(!disabled, enabled);
    EXPECT_EQ(enabled, AlphaFlag{ true });
    EXPECT_NE(enabled, disabled);
}

TEST(TaggedBoolTest, ExplicitCrossTagConversionPreservesValue)
{
    const AlphaFlag alphaTrue{ true };
    const AlphaFlag alphaFalse{ false };
    const BetaFlag betaTrue{ alphaTrue };
    const BetaFlag betaFalse{ alphaFalse };

    EXPECT_TRUE(static_cast<bool>(betaTrue));
    EXPECT_FALSE(static_cast<bool>(betaFalse));
}
