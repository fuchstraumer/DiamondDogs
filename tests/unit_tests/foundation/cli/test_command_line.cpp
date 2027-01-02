#include <gtest/gtest.h>

#include "cli/CommandLine.hpp"
#include "cli/ReflectedFlags.hpp"
#include "reflect/Describe.hpp"
#include "timing/FramePacer.hpp"

#include <array>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace
{
    using foundation::cli::CliCode;
    using foundation::cli::CliResult;
    using foundation::cli::CommandLine;
    using foundation::cli::ConvertStrict;
    using foundation::cli::FlagSet;
    using foundation::cli::NamedValue;
    using foundation::cli::ValueRange;

    struct ArgvBuilder
    {
        std::vector<std::string> Storage;
        std::vector<char*> Pointers;

        explicit ArgvBuilder(std::initializer_list<std::string_view> args)
        {
            Storage.reserve(args.size());
            Pointers.reserve(args.size());

            for (const std::string_view arg : args)
            {
                Storage.emplace_back(arg);
            }

            for (std::string& arg : Storage)
            {
                Pointers.push_back(arg.data());
            }
        }

        [[nodiscard]] std::span<char* const> Span() const noexcept
        {
            return Pointers;
        }
    };

    enum class TestMode : uint8_t
    {
        Invalid = 0,
        Fast,
        Slow,
    };

    std::expected<int32_t, std::string> ParseDoubleInt(std::string_view text)
    {
        const std::expected<int32_t, std::string> parsed = ConvertStrict<int32_t>(text);

        if (!parsed.has_value())
        {
            return std::unexpected(parsed.error());
        }

        if (*parsed % 2 != 0)
        {
            return std::unexpected(std::string{ "Value must be even." });
        }

        return *parsed;
    }

    struct ReflectedConfig
    {
        bool Enabled{ false };
        int32_t Count{ 5 };
        uint32_t UnsignedCount{ 1u };
        float Scale{ 1.0f };
        std::string Name{ "default" };
        TestMode Mode{ TestMode::Fast };
        int32_t ReadOnlyValue{ 7 };
        int32_t HiddenValue{ 9 };
    };
}

namespace foundation::reflect
{
    template<>
    struct Describe<TestMode>
    {
        static constexpr std::string_view Name = "clitest.TestMode";
        static constexpr std::array<EnumCase<TestMode>, 3> Cases
        {
            EnumCase<TestMode>{ "Invalid", TestMode::Invalid, "" },
            EnumCase<TestMode>{ "Fast", TestMode::Fast, "Fast mode" },
            EnumCase<TestMode>{ "Slow", TestMode::Slow, "Slow mode" },
        };
    };

    template<>
    struct Describe<ReflectedConfig>
    {
        using T = ReflectedConfig;

        static constexpr std::string_view Name = "clitest.ReflectedConfig";
        static constexpr std::tuple Fields
        {
            Field<T, bool>{ "Enabled", &T::Enabled, { .Doc = "Enable feature" } },
            Field<T, int32_t>{ "Count",
                               &T::Count,
                               { .Range = FieldRange{ 0.0, 10.0 }, .Doc = "Item count" } },
            Field<T, uint32_t>{ "UnsignedCount", &T::UnsignedCount, { .Doc = "Unsigned item count" } },
            Field<T, float>{ "Scale",
                             &T::Scale,
                             { .Range = FieldRange{ 0.5, 4.0 }, .Doc = "Scale factor" } },
            Field<T, std::string>{ "Name", &T::Name, { .Doc = "Config name" } },
            Field<T, TestMode>{ "Mode", &T::Mode, { .Doc = "Execution mode" } },
            Field<T, int32_t>{ "ReadOnlyValue", &T::ReadOnlyValue, { .ReadOnly = true } },
            Field<T, int32_t>{ "HiddenValue", &T::HiddenValue, { .Hidden = true } },
        };
    };
}

TEST(CommandLineTest, SwitchAndToggleBehaveAsSpecified)
{
    bool verbose = false;
    bool color = true;

    ArgvBuilder argv{ "app.exe", "--verbose", "--no-color" };
    CommandLine cmd{ argv.Span() };

    FlagSet flags{ "General" };
    flags.Switch("verbose", verbose, "Enable verbose output")
        .Toggle("color", color, "Enable colored output");

    const CliResult claimResult = cmd.Claim(flags);
    ASSERT_TRUE(claimResult.Succeeded()) << claimResult.Detail;
    ASSERT_TRUE(cmd.Finish().Succeeded());
    EXPECT_TRUE(verbose);
    EXPECT_FALSE(color);
}

TEST(CommandLineTest, TogglePositiveSetsTrueAndRepeatedFails)
{
    bool color = false;

    {
        ArgvBuilder argv{ "app.exe", "--color" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Toggle("color", color, "Enable color");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_TRUE(color);
    }

    {
        ArgvBuilder argv{ "app.exe", "--color", "--no-color" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Toggle("color", color, "Enable color");

        const CliResult result = cmd.Claim(flags);
        EXPECT_EQ(result.Code, CliCode::Repeated);
    }
}

TEST(CommandLineTest, SwitchAndToggleRejectValues)
{
    bool flag = false;

    {
        ArgvBuilder argv{ "app.exe", "--flag=1" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Switch("flag", flag, "A switch");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::UnexpectedValue);
    }

    {
        ArgvBuilder argv{ "app.exe", "--no-flag=1" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Toggle("flag", flag, "A toggle");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::UnexpectedValue);
    }
}

TEST(CommandLineTest, ValueFlagsParseBuiltinTypesAndOptionals)
{
    int32_t signedVal = 0;
    uint32_t unsignedVal = 0u;
    float floatVal = 0.0f;
    double doubleVal = 0.0;
    std::string stringVal;
    std::filesystem::path pathVal;
    std::optional<int32_t> optPresent;
    std::optional<int32_t> optAbsent;

    ArgvBuilder argv
    {
        "app.exe",
        "--signed=-42",
        "--unsigned=128",
        "--float=1.5",
        "--double=3.25",
        "--string=hello",
        "--path=C:/tmp/file.txt",
        "--opt-present=9",
    };

    CommandLine cmd{ argv.Span() };
    FlagSet flags{ "Values" };
    flags.Value("signed", signedVal, "n", "Signed integer")
        .Value("unsigned", unsignedVal, "u", "Unsigned integer")
        .Value("float", floatVal, "f", "Float value")
        .Value("double", doubleVal, "d", "Double value")
        .Value("string", stringVal, "s", "String value")
        .Value("path", pathVal, "p", "Path value")
        .Value("opt-present", optPresent, "n", "Optional present")
        .Value("opt-absent", optAbsent, "n", "Optional absent");

    ASSERT_TRUE(cmd.Claim(flags).Succeeded());
    ASSERT_TRUE(cmd.Finish().Succeeded());

    EXPECT_EQ(signedVal, -42);
    EXPECT_EQ(unsignedVal, 128u);
    EXPECT_FLOAT_EQ(floatVal, 1.5f);
    EXPECT_DOUBLE_EQ(doubleVal, 3.25);
    EXPECT_EQ(stringVal, "hello");
    EXPECT_EQ(pathVal, std::filesystem::path{ "C:/tmp/file.txt" });
    ASSERT_TRUE(optPresent.has_value());
    EXPECT_EQ(*optPresent, 9);
    EXPECT_FALSE(optAbsent.has_value());
}

TEST(CommandLineTest, ValueFlagMissingValueFails)
{
    int32_t count = 0;

    {
        ArgvBuilder argv{ "app.exe", "--count" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Values" };
        flags.Value("count", count, "n", "Count");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::MissingValue);
    }

    {
        ArgvBuilder argv{ "app.exe", "--count=" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Values" };
        flags.Value("count", count, "n", "Count");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::MissingValue);
    }
}

TEST(CommandLineTest, ValueRangeIsInclusiveAndNeverClamps)
{
    int32_t value = 5;
    const ValueRange<int32_t> range{ .Min = 0, .Max = 10 };

    {
        ArgvBuilder argv{ "app.exe", "--val=0" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Range" };
        flags.Value("val", value, range, "n", "Ranged value");
        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(value, 0);
    }

    {
        ArgvBuilder argv{ "app.exe", "--val=10" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Range" };
        flags.Value("val", value, range, "n", "Ranged value");
        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(value, 10);
    }

    value = 5;

    {
        ArgvBuilder argv{ "app.exe", "--val=-1" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Range" };
        flags.Value("val", value, range, "n", "Ranged value");
        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::OutOfRange);
        EXPECT_EQ(value, 5);
    }

    {
        ArgvBuilder argv{ "app.exe", "--val=11" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Range" };
        flags.Value("val", value, range, "n", "Ranged value");
        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::OutOfRange);
        EXPECT_EQ(value, 5);
    }
}

TEST(CommandLineTest, ConvertStrictEdgeCases)
{
    EXPECT_FALSE(ConvertStrict<int32_t>("").has_value());
    EXPECT_FALSE(ConvertStrict<int32_t>("12px").has_value());
    EXPECT_FALSE(ConvertStrict<int32_t>(" 12").has_value());
    EXPECT_FALSE(ConvertStrict<int32_t>("+12").has_value());
    EXPECT_FALSE(ConvertStrict<int32_t>("99999999999999999999").has_value());
    EXPECT_FALSE(ConvertStrict<uint8_t>("-1").has_value());
    EXPECT_FALSE(ConvertStrict<uint8_t>("256").has_value());

    EXPECT_FALSE(ConvertStrict<double>("").has_value());
    EXPECT_FALSE(ConvertStrict<double>("nan").has_value());
    EXPECT_FALSE(ConvertStrict<double>("NaN").has_value());
    EXPECT_FALSE(ConvertStrict<double>("inf").has_value());
    EXPECT_FALSE(ConvertStrict<double>("-inf").has_value());
    EXPECT_FALSE(ConvertStrict<double>("1.0x").has_value());
    EXPECT_FALSE(ConvertStrict<double>(" 1.0").has_value());
    EXPECT_FALSE(ConvertStrict<std::string>("").has_value());
    EXPECT_FALSE(ConvertStrict<std::filesystem::path>("").has_value());

    const std::expected<int32_t, std::string> okInt = ConvertStrict<int32_t>("-123");
    ASSERT_TRUE(okInt.has_value());
    EXPECT_EQ(*okInt, -123);

    const std::expected<double, std::string> okDouble = ConvertStrict<double>("60.5");
    ASSERT_TRUE(okDouble.has_value());
    EXPECT_DOUBLE_EQ(*okDouble, 60.5);
}

TEST(CommandLineTest, ListParsesExactCountAndRejectsEmptyOrWrongCount)
{
    std::array<int32_t, 3> dims{};
    std::optional<std::array<int32_t, 2>> optPair;

    {
        ArgvBuilder argv{ "app.exe", "--dims=1,2,3", "--pair=4,5" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "List" };
        flags.List("dims", dims, "a,b,c", "Dimensions")
            .List("pair", optPair, "x,y", "Optional pair");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(dims, (std::array<int32_t, 3>{ 1, 2, 3 }));
        ASSERT_TRUE(optPair.has_value());
        EXPECT_EQ(*optPair, (std::array<int32_t, 2>{ 4, 5 }));
    }

    const std::array<std::string_view, 4> badValues
    {
        "--dims=1,2",
        "--dims=1,2,3,4",
        "--dims=1,,3",
        "--dims=1,2,",
    };

    for (const std::string_view bad : badValues)
    {
        ArgvBuilder argv{ "app.exe", bad };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "List" };
        flags.List("dims", dims, "a,b,c", "Dimensions");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::MalformedValue) << bad;
    }
}

TEST(CommandLineTest, ChoiceSupportsRequiredAndOptionalTargets)
{
    const std::array<NamedValue<TestMode>, 2> choices
    {
        NamedValue<TestMode>{ .Name = "fast", .Value = TestMode::Fast },
        NamedValue<TestMode>{ .Name = "slow", .Value = TestMode::Slow },
    };
    const std::span<const NamedValue<TestMode>> choiceSpan{ choices };

    TestMode mode = TestMode::Invalid;
    std::optional<TestMode> optMode;

    {
        ArgvBuilder argv{ "app.exe", "--mode=fast", "--opt-mode=slow" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Choice" };
        flags.Choice("mode", mode, choiceSpan, "Mode")
            .Choice("opt-mode", optMode, choiceSpan, "Optional mode");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(mode, TestMode::Fast);
        ASSERT_TRUE(optMode.has_value());
        EXPECT_EQ(*optMode, TestMode::Slow);
    }

    {
        ArgvBuilder argv{ "app.exe", "--mode=bogus" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Choice" };
        flags.Choice("mode", mode, choiceSpan, "Mode");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::MalformedValue);
    }
}

TEST(CommandLineTest, CustomConverterPropagatesSuccessAndFailure)
{
    int32_t even = 0;
    std::optional<int32_t> optEven;

    {
        ArgvBuilder argv{ "app.exe", "--even=8", "--opt-even=12" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Custom" };
        flags.Custom("even", even, &ParseDoubleInt, "n", "Even integer")
            .Custom("opt-even", optEven, &ParseDoubleInt, "n", "Optional even integer");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(even, 8);
        ASSERT_TRUE(optEven.has_value());
        EXPECT_EQ(*optEven, 12);
    }

    {
        ArgvBuilder argv{ "app.exe", "--even=3" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Custom" };
        flags.Custom("even", even, &ParseDoubleInt, "n", "Even integer");

        const CliResult result = cmd.Claim(flags);
        EXPECT_EQ(result.Code, CliCode::MalformedValue);
        EXPECT_EQ(result.Detail, "Value must be even.");
    }
}

TEST(CommandLineTest, RequireAndHelpBehavior)
{
    int32_t requiredValue = 0;
    bool optionalSwitch = false;

    {
        ArgvBuilder argv{ "app.exe" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Req" };
        flags.Value("req", requiredValue, "n", "Required value").Require("req");

        const CliResult result = cmd.Claim(flags);
        EXPECT_EQ(result.Code, CliCode::MissingRequired);
        EXPECT_EQ(result.Flag, "req");
    }

    {
        ArgvBuilder argv{ "app.exe", "--help" };
        CommandLine cmd{ argv.Span() };

        FlagSet layerA{ "LayerA" };
        layerA.Value("req", requiredValue, "n", "Required value").Require("req");

        FlagSet layerB{ "LayerB" };
        layerB.Switch("opt", optionalSwitch, "Optional switch");

        ASSERT_TRUE(cmd.Claim(layerA).Succeeded());
        ASSERT_TRUE(cmd.Claim(layerB).Succeeded());

        const CliResult finished = cmd.Finish();
        EXPECT_EQ(finished.Code, CliCode::HelpRequested);
        EXPECT_NE(finished.Detail.find("LayerA"), std::string::npos);
        EXPECT_NE(finished.Detail.find("LayerB"), std::string::npos);
    }

    {
        ArgvBuilder argv{ "app.exe", "-h" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "LayerA" };
        flags.Value("req", requiredValue, "n", "Required value").Require("req");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        EXPECT_EQ(cmd.Finish().Code, CliCode::HelpRequested);
    }
}

TEST(CommandLineTest, MultiLayerClaimAndDuplicateDetection)
{
    bool a = false;
    bool b = false;

    {
        ArgvBuilder argv{ "app.exe", "--beta", "--alpha" };
        CommandLine cmd{ argv.Span() };

        FlagSet layerOne{ "One" };
        layerOne.Switch("alpha", a, "Alpha flag");

        FlagSet layerTwo{ "Two" };
        layerTwo.Switch("beta", b, "Beta flag");

        ASSERT_TRUE(cmd.Claim(layerTwo).Succeeded());
        ASSERT_TRUE(cmd.Claim(layerOne).Succeeded());
        ASSERT_TRUE(cmd.Finish().Succeeded());
        EXPECT_TRUE(a);
        EXPECT_TRUE(b);
    }

    {
        ArgvBuilder argv{ "app.exe" };
        CommandLine cmd{ argv.Span() };

        FlagSet layerOne{ "One" };
        layerOne.Toggle("dup", a, "First dup");

        FlagSet layerTwo{ "Two" };
        layerTwo.Switch("no-dup", b, "Collides with toggle negation");

        ASSERT_TRUE(cmd.Claim(layerOne).Succeeded());
        const CliResult result = cmd.Claim(layerTwo);
        EXPECT_EQ(result.Code, CliCode::DuplicateFlag);
        EXPECT_EQ(result.Flag, "no-dup");
    }
}

TEST(CommandLineTest, UnknownFlagSuggestsOnlyWithinDistanceTwo)
{
    bool verbose = false;

    {
        ArgvBuilder argv{ "app.exe", "--verbos" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Switch("verbose", verbose, "Verbose");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        const CliResult result = cmd.Finish();
        EXPECT_EQ(result.Code, CliCode::UnknownFlag);
        EXPECT_NE(result.Detail.find("Did you mean \"--verbose\"?"), std::string::npos);
    }

    {
        ArgvBuilder argv{ "app.exe", "--completely-different" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Switch("verbose", verbose, "Verbose");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        const CliResult result = cmd.Finish();
        EXPECT_EQ(result.Code, CliCode::UnknownFlag);
        EXPECT_EQ(result.Detail.find("Did you mean"), std::string::npos);
    }
}

TEST(CommandLineTest, PositionalsAndDoubleDash)
{
    bool verbose = false;

    {
        ArgvBuilder argv{ "app.exe", "--verbose", "input.txt" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "General" };
        flags.Switch("verbose", verbose, "Verbose");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        const CliResult result = cmd.Finish();
        EXPECT_EQ(result.Code, CliCode::UnexpectedPositional);
        EXPECT_EQ(result.Flag, "input.txt");
    }

    {
        ArgvBuilder argv{ "app.exe", "--verbose", "--", "--not-a-flag", "file.txt" };
        CommandLine cmd{ argv.Span() };
        cmd.AllowPositionals();

        FlagSet flags{ "General" };
        flags.Switch("verbose", verbose, "Verbose");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        ASSERT_TRUE(cmd.Finish().Succeeded());

        const std::span<const std::string_view> pos = cmd.Positionals();
        ASSERT_EQ(pos.size(), 2u);
        EXPECT_EQ(pos[0], "--not-a-flag");
        EXPECT_EQ(pos[1], "file.txt");
        EXPECT_EQ(cmd.ProgramPath(), "app.exe");
    }
}

TEST(CommandLineTest, EchoQuotesSpacesAndTabs)
{
    ArgvBuilder argv{ "app.exe", "--plain=1", "--space=a b", "--tab=a\tb", "" };
    CommandLine cmd{ argv.Span() };

    EXPECT_EQ(cmd.Echo(), "app.exe --plain=1 \"--space=a b\" \"--tab=a\tb\" \"\"");
}

TEST(CommandLineTest, ReflectedFlagsWriteAndEnforceMetadata)
{
    ReflectedConfig config{};

    {
        ArgvBuilder argv
        {
            "app.exe",
            "--enabled=true",
            "--count=8",
            "--unsigned=4",
            "--scale=2.5",
            "--name=custom",
            "--mode=Slow",
        };

        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Config" };
        foundation::cli::DeclareField(flags, "enabled", config, "Enabled");
        foundation::cli::DeclareField(flags, "count", config, "Count");
        foundation::cli::DeclareField(flags, "unsigned", config, "UnsignedCount");
        foundation::cli::DeclareField(flags, "scale", config, "Scale");
        foundation::cli::DeclareField(flags, "name", config, "Name");
        foundation::cli::DeclareField(flags, "mode", config, "Mode");

        ASSERT_TRUE(cmd.Claim(flags).Succeeded());
        ASSERT_TRUE(cmd.Finish().Succeeded());
        EXPECT_TRUE(config.Enabled);
        EXPECT_EQ(config.Count, 8);
        EXPECT_EQ(config.UnsignedCount, 4u);
        EXPECT_FLOAT_EQ(config.Scale, 2.5f);
        EXPECT_EQ(config.Name, "custom");
        EXPECT_EQ(config.Mode, TestMode::Slow);
    }

    {
        ArgvBuilder argv{ "app.exe", "--count=99" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Config" };
        foundation::cli::DeclareField(flags, "count", config, "Count");

        EXPECT_EQ(cmd.Claim(flags).Code, CliCode::OutOfRange);
        EXPECT_EQ(config.Count, 8);
    }

    {
        ArgvBuilder argv{ "app.exe", "--ro=1" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Config" };
        foundation::cli::DeclareField(flags, "ro", config, "ReadOnlyValue");

        EXPECT_FALSE(cmd.Claim(flags).Succeeded());
    }

    {
        ArgvBuilder argv{ "app.exe", "--hidden=1" };
        CommandLine cmd{ argv.Span() };
        FlagSet flags{ "Config" };
        foundation::cli::DeclareField(flags, "hidden", config, "HiddenValue");

        EXPECT_FALSE(cmd.Claim(flags).Succeeded());
    }
}

TEST(CommandLineTest, ConvertPacingParsesValidAndRejectsInvalid)
{
    const std::expected<foundation::PacingChoice, std::string> uncapped =
        foundation::ConvertPacing("uncapped");
    ASSERT_TRUE(uncapped.has_value());
    EXPECT_EQ(uncapped->Mode, foundation::PacingMode::Uncapped);
    EXPECT_DOUBLE_EQ(uncapped->CadenceHz, 0.0);

    const std::expected<foundation::PacingChoice, std::string> vrr = foundation::ConvertPacing("vrr");
    ASSERT_TRUE(vrr.has_value());
    EXPECT_EQ(vrr->Mode, foundation::PacingMode::VrrCeiling);
    EXPECT_DOUBLE_EQ(vrr->CadenceHz, 0.0);

    const std::expected<foundation::PacingChoice, std::string> cadence =
        foundation::ConvertPacing("cadence:60");
    ASSERT_TRUE(cadence.has_value());
    EXPECT_EQ(cadence->Mode, foundation::PacingMode::FixedCadence);
    EXPECT_DOUBLE_EQ(cadence->CadenceHz, 60.0);

    EXPECT_FALSE(foundation::ConvertPacing("cadence:0").has_value());
    EXPECT_FALSE(foundation::ConvertPacing("cadence:-5").has_value());
    EXPECT_FALSE(foundation::ConvertPacing("cadence:nan").has_value());
    EXPECT_FALSE(foundation::ConvertPacing("cadence:inf").has_value());
    EXPECT_FALSE(foundation::ConvertPacing("cadence:").has_value());
    EXPECT_FALSE(foundation::ConvertPacing("bogus").has_value());
}

TEST(CommandLineTest, FormatErrorWithoutFlag)
{
    const CliResult result
    {
        .Code = CliCode::UnknownFlag,
        .Flag = {},
        .Detail = "Something went wrong.",
    };

    EXPECT_EQ(foundation::cli::FormatError("MyApp", result), "MyApp: Something went wrong. (UnknownFlag)");
}

TEST(CommandLineTest, FormatErrorWithFlag)
{
    const CliResult result
    {
        .Code = CliCode::OutOfRange,
        .Flag = "--count=99",
        .Detail = "Value \"99\" is outside [0, 10].",
    };

    EXPECT_EQ(foundation::cli::FormatError("MyApp", result),
              "MyApp: --count=99: Value \"99\" is outside [0, 10]. (OutOfRange)");
}
