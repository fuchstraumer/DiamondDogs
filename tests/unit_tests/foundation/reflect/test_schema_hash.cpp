#include <gtest/gtest.h>

#include "reflect/BuildInput.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "reflect/TypeInfo.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace schemahashtest
{
    enum class Color : uint8_t
    {
        Invalid = 0,
        Red,
        Green,
    };

    // each variant below differs from Color in exactly one way
    enum class ColorRenamedCase : uint8_t
    {
        Invalid = 0,
        Crimson,
        Green,
    };

    enum class ColorOtherValue : uint8_t
    {
        Invalid = 0,
        Red,
        Green = 5,
    };

    enum class ColorWide : uint16_t
    {
        Invalid = 0,
        Red,
        Green,
    };

    enum class ColorSigned : int8_t
    {
        Invalid = 0,
        Red,
        Green,
    };

    struct Inner
    {
        float Value{ 0.0f };
    };

    struct Base
    {
        int32_t Count{ 0 };
        std::string Label;
    };

    struct RenamedField
    {
        int32_t Total{ 0 };
        std::string Label;
    };

    struct SwappedOrder
    {
        std::string Label;
        int32_t Count{ 0 };
    };

    struct RetypedField
    {
        int64_t Count{ 0 };
        std::string Label;
    };

    struct Documented
    {
        int32_t Count{ 0 };
        std::string Label;
    };

    struct Outer
    {
        Inner Nested;
        Color Tint{ Color::Invalid };
        std::vector<Inner> List;
        std::array<float, 3> Triple{};
        std::array<float, 4> Quad{};
        std::optional<Inner> Maybe;
        std::variant<Inner, Base> Either;
    };

    struct FixedThree
    {
        std::array<float, 3> Values{};
    };

    struct FixedFour
    {
        std::array<float, 4> Values{};
    };

    struct Identity
    {
        uint64_t Value{ 0 };
    };

    struct IdentityAlternative
    {
        std::variant<Inner, Identity> Choice;
    };

    // contains itself before the field that has the identity
    struct IdentityTree
    {
        std::vector<IdentityTree> Children;
        std::optional<Identity> Owner;
    };

    struct Tree
    {
        int32_t Id{ 0 };
        std::vector<Tree> Children;
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<schemahashtest::Color>
    {
        static constexpr std::string_view Name = "schemahashtest.Color";
        static constexpr std::array<EnumCase<schemahashtest::Color>, 3> Cases
        {
            EnumCase<schemahashtest::Color>{ "Invalid", schemahashtest::Color::Invalid },
            EnumCase<schemahashtest::Color>{ "Red", schemahashtest::Color::Red },
            EnumCase<schemahashtest::Color>{ "Green", schemahashtest::Color::Green },
        };
    };

    template<>
    struct Describe<schemahashtest::ColorRenamedCase>
    {
        static constexpr std::string_view Name = "schemahashtest.Color";
        static constexpr std::array<EnumCase<schemahashtest::ColorRenamedCase>, 3> Cases
        {
            EnumCase<schemahashtest::ColorRenamedCase>{ "Invalid", schemahashtest::ColorRenamedCase::Invalid },
            EnumCase<schemahashtest::ColorRenamedCase>{ "Crimson", schemahashtest::ColorRenamedCase::Crimson },
            EnumCase<schemahashtest::ColorRenamedCase>{ "Green", schemahashtest::ColorRenamedCase::Green },
        };
    };

    template<>
    struct Describe<schemahashtest::ColorOtherValue>
    {
        static constexpr std::string_view Name = "schemahashtest.Color";
        static constexpr std::array<EnumCase<schemahashtest::ColorOtherValue>, 3> Cases
        {
            EnumCase<schemahashtest::ColorOtherValue>{ "Invalid", schemahashtest::ColorOtherValue::Invalid },
            EnumCase<schemahashtest::ColorOtherValue>{ "Red", schemahashtest::ColorOtherValue::Red },
            EnumCase<schemahashtest::ColorOtherValue>{ "Green", schemahashtest::ColorOtherValue::Green },
        };
    };

    template<>
    struct Describe<schemahashtest::ColorWide>
    {
        static constexpr std::string_view Name = "schemahashtest.Color";
        static constexpr std::array<EnumCase<schemahashtest::ColorWide>, 3> Cases
        {
            EnumCase<schemahashtest::ColorWide>{ "Invalid", schemahashtest::ColorWide::Invalid },
            EnumCase<schemahashtest::ColorWide>{ "Red", schemahashtest::ColorWide::Red },
            EnumCase<schemahashtest::ColorWide>{ "Green", schemahashtest::ColorWide::Green },
        };
    };

    template<>
    struct Describe<schemahashtest::ColorSigned>
    {
        static constexpr std::string_view Name = "schemahashtest.Color";
        static constexpr std::array<EnumCase<schemahashtest::ColorSigned>, 3> Cases
        {
            EnumCase<schemahashtest::ColorSigned>{ "Invalid", schemahashtest::ColorSigned::Invalid },
            EnumCase<schemahashtest::ColorSigned>{ "Red", schemahashtest::ColorSigned::Red },
            EnumCase<schemahashtest::ColorSigned>{ "Green", schemahashtest::ColorSigned::Green },
        };
    };

    template<>
    struct Describe<schemahashtest::Inner>
    {
        using T = schemahashtest::Inner;

        static constexpr std::string_view Name = "schemahashtest.Inner";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "Value", &T::Value },
        };
    };

    template<>
    struct Describe<schemahashtest::Base>
    {
        using T = schemahashtest::Base;

        static constexpr std::string_view Name = "schemahashtest.Base";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Count", &T::Count },
            Field<T, std::string>{ "Label", &T::Label },
        };
    };

    template<>
    struct Describe<schemahashtest::RenamedField>
    {
        using T = schemahashtest::RenamedField;

        static constexpr std::string_view Name = "schemahashtest.Base";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Total", &T::Total },
            Field<T, std::string>{ "Label", &T::Label },
        };
    };

    template<>
    struct Describe<schemahashtest::SwappedOrder>
    {
        using T = schemahashtest::SwappedOrder;

        static constexpr std::string_view Name = "schemahashtest.Base";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "Label", &T::Label },
            Field<T, int32_t>{ "Count", &T::Count },
        };
    };

    template<>
    struct Describe<schemahashtest::RetypedField>
    {
        using T = schemahashtest::RetypedField;

        static constexpr std::string_view Name = "schemahashtest.Base";
        static constexpr std::tuple Fields
        {
            Field<T, int64_t>{ "Count", &T::Count },
            Field<T, std::string>{ "Label", &T::Label },
        };
    };

    // the same shape as Base, with every kind of metadata and display text set
    template<>
    struct Describe<schemahashtest::Documented>
    {
        using T = schemahashtest::Documented;

        static constexpr std::string_view Name = "schemahashtest.Base";
        static constexpr std::string_view Doc = "A documented type.";
        static constexpr std::string_view UiWidget = "Panel";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>
            {
                "Count",
                &T::Count,
                FieldMetadata
                {
                    .Unit = "items",
                    .Range = FieldRange{ 0.0, 10.0 },
                    .Doc = "How many.",
                    .ReadOnly = true,
                    .Hidden = true,
                    .Required = true,
                    .Ui = FieldUiMetadata{ .Label = "Count", .Group = "Main", .Widget = "Slider", .Step = 2.0 },
                },
            },
            Field<T, std::string>{ "Label", &T::Label, FieldMetadata{ .Doc = "A name." } },
        };
    };

    template<>
    struct Describe<schemahashtest::Outer>
    {
        using T = schemahashtest::Outer;

        static constexpr std::string_view Name = "schemahashtest.Outer";
        static constexpr std::tuple Fields
        {
            Field<T, schemahashtest::Inner>{ "Nested", &T::Nested },
            Field<T, schemahashtest::Color>{ "Tint", &T::Tint },
            Field<T, std::vector<schemahashtest::Inner>>{ "List", &T::List },
            Field<T, std::array<float, 3>>{ "Triple", &T::Triple },
            Field<T, std::array<float, 4>>{ "Quad", &T::Quad },
            Field<T, std::optional<schemahashtest::Inner>>{ "Maybe", &T::Maybe },
            Field<T, std::variant<schemahashtest::Inner, schemahashtest::Base>>{ "Either", &T::Either },
        };
    };

    template<>
    struct Describe<schemahashtest::FixedThree>
    {
        using T = schemahashtest::FixedThree;

        static constexpr std::string_view Name = "schemahashtest.Fixed";
        static constexpr std::tuple Fields
        {
            Field<T, std::array<float, 3>>{ "Values", &T::Values },
        };
    };

    template<>
    struct Describe<schemahashtest::FixedFour>
    {
        using T = schemahashtest::FixedFour;

        static constexpr std::string_view Name = "schemahashtest.Fixed";
        static constexpr std::tuple Fields
        {
            Field<T, std::array<float, 4>>{ "Values", &T::Values },
        };
    };

    template<>
    struct Describe<schemahashtest::Identity>
    {
        using T = schemahashtest::Identity;

        static constexpr std::string_view Name = "schemahashtest.Identity";
        static constexpr bool NotABuildInput = true;
        static constexpr std::tuple Fields
        {
            Field<T, uint64_t>{ "Value", &T::Value },
        };
    };

    template<>
    struct Describe<schemahashtest::IdentityAlternative>
    {
        using T = schemahashtest::IdentityAlternative;

        static constexpr std::string_view Name = "schemahashtest.IdentityAlternative";
        static constexpr std::tuple Fields
        {
            Field<T, std::variant<schemahashtest::Inner, schemahashtest::Identity>>{ "Choice", &T::Choice },
        };
    };

    template<>
    struct Describe<schemahashtest::IdentityTree>
    {
        using T = schemahashtest::IdentityTree;

        static constexpr std::string_view Name = "schemahashtest.IdentityTree";
        static constexpr std::tuple Fields
        {
            Field<T, std::vector<schemahashtest::IdentityTree>>{ "Children", &T::Children },
            Field<T, std::optional<schemahashtest::Identity>>{ "Owner", &T::Owner },
        };
    };

    template<>
    struct Describe<schemahashtest::Tree>
    {
        using T = schemahashtest::Tree;

        static constexpr std::string_view Name = "schemahashtest.Tree";
        static constexpr std::tuple Fields
        {
            Field<T, int32_t>{ "Id", &T::Id },
            Field<T, std::vector<schemahashtest::Tree>>{ "Children", &T::Children },
        };
    };
}

namespace
{
    using foundation::reflect::GetTypeInfo;
    using foundation::reflect::SchemaDigest;
    using foundation::reflect::SchemaDigestOf;
    using foundation::reflect::SchemaHash;
    using foundation::reflect::SchemaHashOf;

    constexpr std::array<uint8_t, 32> k_EmptyBlake3Vector
    {
        0xaf, 0x13, 0x49, 0xb9, 0xf5, 0xf9, 0xa1, 0xa6,
        0xa0, 0x40, 0x4d, 0xea, 0x36, 0xdc, 0xc9, 0x49,
        0x9b, 0xcb, 0x25, 0xc9, 0xad, 0xc1, 0x12, 0xb7,
        0xcc, 0x9a, 0x93, 0xca, 0xe4, 0x1f, 0x32, 0x62,
    };

    // Official BLAKE3 test vector for input length 1025: bytes[i] = i % 251.
    constexpr std::array<uint8_t, 32> k_Blake3Vector1025
    {
        0xd0, 0x02, 0x78, 0xae, 0x47, 0xeb, 0x27, 0xb3,
        0x4f, 0xae, 0xcf, 0x67, 0xb4, 0xfe, 0x26, 0x3f,
        0x82, 0xd5, 0x41, 0x29, 0x16, 0xc1, 0xff, 0xd9,
        0x7c, 0x8c, 0xb7, 0xfb, 0x81, 0x4b, 0x84, 0x44,
    };

    consteval std::array<uint8_t, 32> HashEmptyAtCompileTime() noexcept
    {
        foundation::reflect::detail::Blake3Hasher hasher;
        return hasher.Finalize();
    }

    consteval std::array<uint8_t, 32> HashSequentialAtCompileTime(size_t length) noexcept
    {
        foundation::reflect::detail::Blake3Hasher hasher;

        for (size_t i = 0u; i < length; ++i)
        {
            hasher.UpdateByte(static_cast<uint8_t>(i % 251u));
        }

        return hasher.Finalize();
    }

    static_assert(HashEmptyAtCompileTime() == k_EmptyBlake3Vector);
    static_assert(HashSequentialAtCompileTime(1025u) == k_Blake3Vector1025);

    template<typename T>
    void ExpectCompileTimeMatchesRuntime()
    {
        constexpr std::array<uint8_t, 32> compileTimeDigest = SchemaDigest<T>();
        constexpr uint64_t compileTime = SchemaHash<T>();

        EXPECT_EQ(compileTimeDigest, SchemaDigestOf(GetTypeInfo<T>()));
        EXPECT_EQ(compileTime, SchemaHashOf(GetTypeInfo<T>()));
    }
}

static_assert(foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<schemahashtest::Identity>()));
static_assert(foundation::reflect::ContainsNonBuildInput(
    foundation::reflect::GetTypeInfo<schemahashtest::IdentityAlternative>()));
static_assert(foundation::reflect::ContainsNonBuildInput(
    foundation::reflect::GetTypeInfo<schemahashtest::IdentityTree>()));
static_assert(!foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<schemahashtest::Tree>()));
static_assert(!foundation::reflect::ContainsNonBuildInput(foundation::reflect::GetTypeInfo<schemahashtest::Base>()));

TEST(SchemaHash, ConstexprBlake3MatchesOfficialVectors)
{
    foundation::reflect::detail::Blake3Hasher emptyHasher;
    EXPECT_EQ(emptyHasher.Finalize(), k_EmptyBlake3Vector);

    foundation::reflect::detail::Blake3Hasher multiChunkHasher;
    std::vector<uint8_t> data(1025u);

    for (size_t i = 0u; i < data.size(); ++i)
    {
        data[i] = static_cast<uint8_t>(i % 251u);
    }

    multiChunkHasher.Update(std::span<const uint8_t>{ data });
    EXPECT_EQ(multiChunkHasher.Finalize(), k_Blake3Vector1025);
}

TEST(SchemaHash, CompileTimeAndRuntimeHashesMatch)
{
    ExpectCompileTimeMatchesRuntime<int32_t>();
    ExpectCompileTimeMatchesRuntime<std::string>();
    ExpectCompileTimeMatchesRuntime<schemahashtest::Base>();
    ExpectCompileTimeMatchesRuntime<schemahashtest::Outer>();
    ExpectCompileTimeMatchesRuntime<schemahashtest::Color>();
    ExpectCompileTimeMatchesRuntime<std::vector<schemahashtest::Inner>>();
    ExpectCompileTimeMatchesRuntime<std::array<int32_t, 5>>();
    ExpectCompileTimeMatchesRuntime<std::optional<schemahashtest::Base>>();
    ExpectCompileTimeMatchesRuntime<std::variant<schemahashtest::Inner, schemahashtest::Base>>();
    ExpectCompileTimeMatchesRuntime<schemahashtest::Tree>();
}

TEST(SchemaHash, EqualTypesHashEqualAndKindsDiffer)
{
    EXPECT_EQ(SchemaHash<schemahashtest::Base>(), SchemaHash<schemahashtest::Base>());
    EXPECT_NE(SchemaHash<int32_t>(), SchemaHash<uint32_t>());
    EXPECT_NE(SchemaHash<int32_t>(), SchemaHash<int64_t>());
    EXPECT_NE(SchemaHash<float>(), SchemaHash<double>());
    EXPECT_NE(SchemaHash<std::vector<int32_t>>(), SchemaHash<std::optional<int32_t>>());
    EXPECT_NE(SchemaHash<std::vector<int32_t>>(), SchemaHash<std::vector<int64_t>>());
}

TEST(SchemaHash, StructChangesChangeTheHash)
{
    constexpr uint64_t base = SchemaHash<schemahashtest::Base>();

    EXPECT_NE(base, SchemaHash<schemahashtest::RenamedField>());
    EXPECT_NE(base, SchemaHash<schemahashtest::SwappedOrder>());
    EXPECT_NE(base, SchemaHash<schemahashtest::RetypedField>());
}

TEST(SchemaHash, EnumChangesChangeTheHash)
{
    constexpr uint64_t color = SchemaHash<schemahashtest::Color>();

    EXPECT_NE(color, SchemaHash<schemahashtest::ColorRenamedCase>());
    EXPECT_NE(color, SchemaHash<schemahashtest::ColorOtherValue>());
    EXPECT_NE(color, SchemaHash<schemahashtest::ColorWide>());
    EXPECT_NE(color, SchemaHash<schemahashtest::ColorSigned>());
}

TEST(SchemaHash, FixedArraySizeChangesTheHash)
{
    constexpr uint64_t three = SchemaHash<std::array<float, 3>>();
    constexpr uint64_t four = SchemaHash<std::array<float, 4>>();
    constexpr uint64_t vector = SchemaHash<std::vector<float>>();

    EXPECT_NE(SchemaHash<schemahashtest::FixedThree>(), SchemaHash<schemahashtest::FixedFour>());
    EXPECT_NE(three, four);
    EXPECT_NE(three, vector);
}

TEST(SchemaHash, DocAndMetadataDoNotChangeTheHash)
{
    EXPECT_EQ(SchemaHash<schemahashtest::Base>(), SchemaHash<schemahashtest::Documented>());
}

TEST(SchemaHash, SelfReferentialTypeTerminates)
{
    EXPECT_NE(SchemaHash<schemahashtest::Tree>(), 0u);
    EXPECT_NE(SchemaHash<schemahashtest::Tree>(), SchemaHash<schemahashtest::Base>());
}