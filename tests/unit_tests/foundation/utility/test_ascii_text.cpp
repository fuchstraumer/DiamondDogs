#include <gtest/gtest.h>

#include "utility/AsciiText.hpp"

TEST(AsciiTextTest, EqualStringsMatch)
{
    EXPECT_TRUE(foundation::EqualsIgnoreCase("rgba8", "rgba8"));
    EXPECT_TRUE(foundation::EqualsIgnoreCase("bc6h_123", "bc6h_123"));
}

TEST(AsciiTextTest, DifferentCaseMatches)
{
    EXPECT_TRUE(foundation::EqualsIgnoreCase("RGBA8", "rgba8"));
    EXPECT_TRUE(foundation::EqualsIgnoreCase("AbCdEfZ", "aBcDeFz"));
    EXPECT_TRUE(foundation::EqualsIgnoreCase("a2R10g10B10", "A2r10G10b10"));
}

TEST(AsciiTextTest, DifferentCharactersOrLengthDoNotMatch)
{
    EXPECT_FALSE(foundation::EqualsIgnoreCase("rgba8", "rgba16"));
    EXPECT_FALSE(foundation::EqualsIgnoreCase("rgb", "rgba"));
    EXPECT_FALSE(foundation::EqualsIgnoreCase("rgba", "rgb"));
    EXPECT_FALSE(foundation::EqualsIgnoreCase("alpha", "alphe"));
}

TEST(AsciiTextTest, EmptyText)
{
    EXPECT_TRUE(foundation::EqualsIgnoreCase("", ""));
    EXPECT_FALSE(foundation::EqualsIgnoreCase("", "a"));
    EXPECT_FALSE(foundation::EqualsIgnoreCase("a", ""));
}

TEST(AsciiTextTest, NonAsciiBytesCompareLiterally)
{
    const char upper[]
    {
        static_cast<char>(0xC0),
        '\0',
    };
    const char lower[]
    {
        static_cast<char>(0xE0),
        '\0',
    };

    EXPECT_TRUE(foundation::EqualsIgnoreCase(upper, upper));
    EXPECT_FALSE(foundation::EqualsIgnoreCase(upper, lower));
}

TEST(AsciiTextTest, TrimWhitespaceHandlesEmptyAndWhitespaceOnly)
{
    EXPECT_EQ(foundation::TrimWhitespace(""), "");
    EXPECT_EQ(foundation::TrimWhitespace("   \t\r\n  "), "");
}

TEST(AsciiTextTest, TrimWhitespaceStripsEndsAndPreservesInterior)
{
    EXPECT_EQ(foundation::TrimWhitespace(" \t\r\nhello \t world\r\n "), "hello \t world");
    EXPECT_EQ(foundation::TrimWhitespace("plain"), "plain");
    EXPECT_EQ(foundation::TrimWhitespace("\nline one\nline two\r\n"), "line one\nline two");
}
