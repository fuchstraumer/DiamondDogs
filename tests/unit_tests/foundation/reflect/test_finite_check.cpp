#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/FiniteCheck.hpp"
#include "reflect/MathReflect.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

namespace
{
    enum class TestMode : uint8_t
    {
        Invalid = 0,
        Normal = 1,
    };

    struct VariantA
    {
        float Weight{ 1.0f };
    };

    struct VariantB
    {
        int32_t Count{ 0 };
        math::Double3 Offset{ 0.0, 0.0, 0.0 };
    };

    struct NestedRecord
    {
        std::string Name{ "ok" };
        TestMode Mode{ TestMode::Normal };
        bool Enabled{ true };
        int32_t Index{ 7 };
        math::Float3 Color{ 0.25f, 0.5f, 0.75f };
        std::array<float, 4> Quat{ 0.0f, 0.0f, 0.0f, 1.0f };
        std::optional<double> OptionalScale{};
        std::variant<VariantA, VariantB> Payload{ VariantA{} };
        std::vector<float> Samples{};
        std::vector<int32_t> Indices{ 1, 2, 3 };
    };
} // namespace

template<>
struct foundation::reflect::Describe<TestMode>
{
    static constexpr std::string_view Name{ "test.FiniteMode" };
    static constexpr std::array Cases
    {
        EnumCase<TestMode>{ "Invalid", TestMode::Invalid },
        EnumCase<TestMode>{ "Normal", TestMode::Normal },
    };
};

template<>
struct foundation::reflect::Describe<VariantA>
{
    static constexpr std::string_view Name{ "test.FiniteVariantA" };
    static constexpr std::tuple Fields
    {
        Field<VariantA, float>{ "Weight", &VariantA::Weight },
    };
};

template<>
struct foundation::reflect::Describe<VariantB>
{
    static constexpr std::string_view Name{ "test.FiniteVariantB" };
    static constexpr std::tuple Fields
    {
        Field<VariantB, int32_t>{ "Count", &VariantB::Count },
        Field<VariantB, math::Double3>{ "Offset", &VariantB::Offset },
    };
};

template<>
struct foundation::reflect::Describe<NestedRecord>
{
    static constexpr std::string_view Name{ "test.FiniteNestedRecord" };
    static constexpr std::tuple Fields
    {
        Field<NestedRecord, std::string>{ "Name", &NestedRecord::Name },
        Field<NestedRecord, TestMode>{ "Mode", &NestedRecord::Mode },
        Field<NestedRecord, bool>{ "Enabled", &NestedRecord::Enabled },
        Field<NestedRecord, int32_t>{ "Index", &NestedRecord::Index },
        Field<NestedRecord, math::Float3>{ "Color", &NestedRecord::Color },
        Field<NestedRecord, std::array<float, 4>>{ "Quat", &NestedRecord::Quat },
        Field<NestedRecord, std::optional<double>>{ "OptionalScale", &NestedRecord::OptionalScale },
        Field<NestedRecord, std::variant<VariantA, VariantB>>{ "Payload", &NestedRecord::Payload },
        Field<NestedRecord, std::vector<float>>{ "Samples", &NestedRecord::Samples },
        Field<NestedRecord, std::vector<int32_t>>{ "Indices", &NestedRecord::Indices },
    };
};

namespace
{
    using foundation::reflect::AllFinite;

    constexpr math::Double3 k_FiniteVec{ 1.0, -2.5, 0.0 };
    constexpr math::Double3 k_NanVec{ 1.0, std::numeric_limits<double>::quiet_NaN(), 0.0 };
    constexpr math::Float3 k_InfVec{ 0.0f, 0.0f, -std::numeric_limits<float>::infinity() };
    constexpr VariantA k_FiniteVariant{ 0.5f };
    constexpr VariantA k_InfVariant{ std::numeric_limits<float>::infinity() };

    static_assert(AllFinite(k_FiniteVec));
    static_assert(!AllFinite(k_NanVec));
    static_assert(!AllFinite(k_InfVec));
    static_assert(AllFinite(k_FiniteVariant));
    static_assert(!AllFinite(k_InfVariant));
    static_assert(AllFinite(TestMode::Normal));
    static_assert(AllFinite(42));
    static_assert(AllFinite(true));
    static_assert(AllFinite(std::string_view{ "text" }));

    TEST(FiniteCheckTest, AcceptsFiniteNestedStructures)
    {
        NestedRecord record{};
        record.OptionalScale = 2.0;
        record.Samples = { 0.0f, -1.5f, 42.0f };

        EXPECT_TRUE(AllFinite(record));

        record.Payload = VariantB{ .Count = 3, .Offset = math::Double3{ 10.0, -20.0, 30.0 } };
        EXPECT_TRUE(AllFinite(record));

        const std::span<const float> sampleSpan{ record.Samples };
        EXPECT_TRUE(AllFinite(sampleSpan));
    }

    TEST(FiniteCheckTest, RejectsNonFiniteInEveryContainerKind)
    {
        const float fNan = std::numeric_limits<float>::quiet_NaN();
        const float fInf = std::numeric_limits<float>::infinity();
        const double dNegInf = -std::numeric_limits<double>::infinity();

        {
            NestedRecord record{};
            record.Color.y = fNan;
            EXPECT_FALSE(AllFinite(record));
        }

        {
            NestedRecord record{};
            record.Quat[3] = fInf;
            EXPECT_FALSE(AllFinite(record));
        }

        {
            NestedRecord record{};
            record.OptionalScale = dNegInf;
            EXPECT_FALSE(AllFinite(record));
        }

        {
            NestedRecord record{};
            record.Payload = VariantA{ .Weight = fNan };
            EXPECT_FALSE(AllFinite(record));
        }

        {
            NestedRecord record{};
            record.Payload = VariantB{ .Count = 1, .Offset = math::Double3{ 0.0, dNegInf, 0.0 } };
            EXPECT_FALSE(AllFinite(record));
        }

        {
            NestedRecord record{};
            record.Samples = { 1.0f, fInf, 3.0f };
            EXPECT_FALSE(AllFinite(record));
            EXPECT_FALSE(AllFinite(std::span<const float>{ record.Samples }));
        }
    }
} // namespace
