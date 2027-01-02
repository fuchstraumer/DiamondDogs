#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_CLI_COMMAND_LINE_HPP
#define DIAMOND_DOGS_FOUNDATION_CLI_COMMAND_LINE_HPP
#include <array>
#include <charconv>
#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <vector>

namespace foundation::cli
{

enum class CliCode : uint8_t
{
    Invalid = 0,
    Success,
    HelpRequested,
    UnknownFlag,
    MissingValue,
    UnexpectedValue,
    MalformedValue,
    OutOfRange,
    Repeated,
    MissingRequired,
    DuplicateFlag,
    UnexpectedPositional,
};

/** @brief Stores the result of one Claim() call or the final Finish() call. */
struct CliResult
{
    CliCode Code{ CliCode::Invalid };
    std::string Flag;
    std::string Detail;

    [[nodiscard]] bool Succeeded() const noexcept
    {
        return Code == CliCode::Success;
    }
};

/** @brief Returns the enum name of a CliCode value. */
[[nodiscard]] std::string_view ToString(CliCode code) noexcept;

/** @brief Formats a CliResult as "program: detail (code)", or "program: flag: detail (code)" when Flag
 *  is non-empty, with no trailing newline. */
[[nodiscard]] std::string FormatError(std::string_view program_name, const CliResult& result);

/** @brief Converts the text after '=' to T, or returns one sentence that describes the error. */
template<typename T>
using Converter = std::expected<T, std::string> (*)(std::string_view text);

template<typename T>
concept BuiltinValue = (std::integral<T> && !std::same_as<T, bool>) || std::floating_point<T>
                       || std::same_as<T, std::string> || std::same_as<T, std::filesystem::path>;

namespace detail
{
    template<typename T>
    struct OptionalInner
    {
        using Type = T;
        static constexpr bool IsOptional = false;
    };

    template<typename T>
    struct OptionalInner<std::optional<T>>
    {
        using Type = T;
        static constexpr bool IsOptional = true;
    };
}

template<typename Out>
using FlagTargetValue = typename detail::OptionalInner<Out>::Type;

template<typename Out>
concept FlagTarget = !std::is_const_v<Out> && !std::is_reference_v<Out>;

template<typename Out>
concept BuiltinFlagTarget = FlagTarget<Out> && BuiltinValue<FlagTargetValue<Out>>;

template<typename T>
struct ValueRange
{
    T Min;
    T Max;
};

template<typename E>
struct NamedValue
{
    std::string_view Name;
    E Value;
};

/** @brief Converts the whole text to T with std::from_chars for numbers. Refuses empty text, leading
 *  whitespace, trailing characters, overflow, and non-finite floats. */
template<BuiltinValue T>
[[nodiscard]] std::expected<T, std::string> ConvertStrict(std::string_view text)
{
    if (text.empty())
    {
        return std::unexpected(std::string{ "Value must not be empty." });
    }

    if constexpr (std::same_as<T, std::string>)
    {
        return std::string{ text };
    }
    else if constexpr (std::same_as<T, std::filesystem::path>)
    {
        return std::filesystem::path{ text };
    }
    else
    {
        T parsedValue{};
        const char* begin = text.data();
        const char* end = text.data() + text.size();
        const std::from_chars_result result = std::from_chars(begin, end, parsedValue);

        if (result.ec == std::errc::result_out_of_range)
        {
            return std::unexpected(std::format("Value \"{}\" is out of range.", text));
        }

        if (result.ec != std::errc{} || result.ptr != end)
        {
            return std::unexpected(std::format("Value \"{}\" is not valid.", text));
        }

        if constexpr (std::floating_point<T>)
        {
            if (!std::isfinite(parsedValue))
            {
                return std::unexpected(std::format("Value \"{}\" must be finite.", text));
            }
        }

        return parsedValue;
    }
}

namespace detail
{
    enum class FlagKind : uint8_t
    {
        Invalid = 0,
        Switch,
        Toggle,
        Value,
    };

    struct FlagEntry;

    using ApplyFlagFn = CliResult (*)(const FlagEntry& entry,
                                      std::string_view flag_token,
                                      std::string_view value_text);

    struct FlagEntry
    {
        std::string_view Name;
        std::string_view ValueHint;
        std::string OwnedValueHint;
        std::string RangeText;
        std::string_view Doc;
        FlagKind Kind{ FlagKind::Invalid };
        bool Required{ false };
        void* Target{ nullptr };
        std::shared_ptr<const void> Payload;
        ApplyFlagFn Apply{ nullptr };
    };

    template<typename Out, typename T>
    void WriteFlagTarget(void* target, T value)
    {
        Out& outValue = *static_cast<Out*>(target);

        if constexpr (OptionalInner<Out>::IsOptional)
        {
            outValue.emplace(std::move(value));
        }
        else
        {
            outValue = std::move(value);
        }
    }

    template<typename T>
    std::string FormatRangeBound(const T& bound)
    {
        if constexpr (std::same_as<T, std::filesystem::path>)
        {
            return bound.string();
        }
        else
        {
            return std::format("{}", bound);
        }
    }

    template<BuiltinFlagTarget Out>
    CliResult ApplyBuiltinValue(const FlagEntry& entry,
                                std::string_view flag_token,
                                std::string_view value_text)
    {
        using T = FlagTargetValue<Out>;
        const std::expected<T, std::string> parsed = ConvertStrict<T>(value_text);

        if (!parsed.has_value())
        {
            return CliResult
            {
                .Code = CliCode::MalformedValue,
                .Flag = std::string{ flag_token },
                .Detail = parsed.error(),
            };
        }

        if (entry.Payload != nullptr)
        {
            const ValueRange<T>& range = *static_cast<const ValueRange<T>*>(entry.Payload.get());

            if (*parsed < range.Min || *parsed > range.Max)
            {
                return CliResult
                {
                    .Code = CliCode::OutOfRange,
                    .Flag = std::string{ flag_token },
                    .Detail = std::format("Value \"{}\" is outside {}.", value_text, entry.RangeText),
                };
            }
        }

        WriteFlagTarget<Out>(entry.Target, *parsed);

        return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
    }

    template<BuiltinValue T, size_t N>
    struct ArrayListTag
    {
    };

    template<typename Out, BuiltinValue T, size_t N>
    CliResult ApplyListValue(const FlagEntry& entry,
                             std::string_view flag_token,
                             std::string_view value_text)
    {
        std::array<T, N> values{};
        size_t start = 0U;
        size_t count = 0U;

        while (true)
        {
            const size_t comma = value_text.find(',', start);
            const std::string_view part = (comma == std::string_view::npos)
                                              ? value_text.substr(start)
                                              : value_text.substr(start, comma - start);

            if (count >= N)
            {
                return CliResult
                {
                    .Code = CliCode::MalformedValue,
                    .Flag = std::string{ flag_token },
                    .Detail = std::format("Expected {} comma-separated values.", N),
                };
            }

            const std::expected<T, std::string> parsed = ConvertStrict<T>(part);

            if (!parsed.has_value())
            {
                return CliResult
                {
                    .Code = CliCode::MalformedValue,
                    .Flag = std::string{ flag_token },
                    .Detail = parsed.error(),
                };
            }

            values[count] = *parsed;
            ++count;

            if (comma == std::string_view::npos)
            {
                break;
            }

            start = comma + 1U;
        }

        if (count != N)
        {
            return CliResult
            {
                .Code = CliCode::MalformedValue,
                .Flag = std::string{ flag_token },
                .Detail = std::format("Expected {} comma-separated values, got {}.", N, count),
            };
        }

        WriteFlagTarget<Out>(entry.Target, std::move(values));

        return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
    }

    template<typename Out, typename E>
    CliResult ApplyChoiceValue(const FlagEntry& entry,
                               std::string_view flag_token,
                               std::string_view value_text)
    {
        const auto& choices = *static_cast<const std::vector<NamedValue<E>>*>(entry.Payload.get());

        for (const NamedValue<E>& choice : choices)
        {
            if (choice.Name == value_text)
            {
                WriteFlagTarget<Out>(entry.Target, choice.Value);
                return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
            }
        }

        return CliResult
        {
            .Code = CliCode::MalformedValue,
            .Flag = std::string{ flag_token },
            .Detail = std::format("Value \"{}\" is not one of {}.", value_text, entry.OwnedValueHint),
        };
    }

    template<typename Out, typename T>
    CliResult ApplyCustomValue(const FlagEntry& entry,
                               std::string_view flag_token,
                               std::string_view value_text)
    {
        const Converter<T> convertText = *static_cast<const Converter<T>*>(entry.Payload.get());
        const std::expected<T, std::string> parsed = convertText(value_text);

        if (!parsed.has_value())
        {
            return CliResult
            {
                .Code = CliCode::MalformedValue,
                .Flag = std::string{ flag_token },
                .Detail = parsed.error(),
            };
        }

        WriteFlagTarget<Out>(entry.Target, *parsed);

        return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
    }
}

class CommandLine;

/** @brief Stores the flag declarations of one layer. Targets must outlive Claim(). Name, hint, and doc views
 *  must be string literals or outlive CommandLine. */
class FlagSet
{
public:
    explicit FlagSet(std::string_view layer_name) noexcept;

    /** @brief Declares a bare "--name" switch that writes true to out_value. */
    FlagSet& Switch(std::string_view flag_name, bool& out_value, std::string_view flag_doc);
    /** @brief Declares "--name" and "--no-name" toggles that write true and false to out_value. */
    FlagSet& Toggle(std::string_view flag_name, bool& out_value, std::string_view flag_doc);

    /** @brief Declares "--name=<value>" for a built-in value type or std::optional of one. */
    template<BuiltinFlagTarget Out>
    FlagSet& Value(std::string_view flag_name,
                   Out& out_value,
                   std::string_view value_hint,
                   std::string_view flag_doc);

    /** @brief Declares "--name=<value>" with an inclusive [Min, Max] range check. Values outside the range
     *  return OutOfRange and leave out_value unchanged. */
    template<BuiltinFlagTarget Out, BuiltinValue T>
        requires std::same_as<FlagTargetValue<Out>, T>
    FlagSet& Value(std::string_view flag_name,
                   Out& out_value,
                   ValueRange<T> value_range,
                   std::string_view value_hint,
                   std::string_view flag_doc);

    /** @brief Declares "--name=a,b,..." with exactly N comma-separated elements. */
    template<BuiltinValue T, size_t N>
    FlagSet& List(std::string_view flag_name,
                  std::array<T, N>& out_value,
                  std::string_view value_hint,
                  std::string_view flag_doc);

    /** @brief Declares an optional "--name=a,b,..." with exactly N comma-separated elements. */
    template<BuiltinValue T, size_t N>
    FlagSet& List(std::string_view flag_name,
                  std::optional<std::array<T, N>>& out_value,
                  std::string_view value_hint,
                  std::string_view flag_doc);

    /** @brief Declares "--name=word", where word matches one entry in choices. */
    template<FlagTarget Out, typename E>
        requires std::same_as<FlagTargetValue<Out>, E>
    FlagSet& Choice(std::string_view flag_name,
                    Out& out_value,
                    std::span<const NamedValue<E>> choices,
                    std::string_view flag_doc);

    /** @brief Declares "--name=<value>" converted by convert_text. */
    template<FlagTarget Out, typename T>
        requires std::same_as<FlagTargetValue<Out>, T>
    FlagSet& Custom(std::string_view flag_name,
                    Out& out_value,
                    Converter<T> convert_text,
                    std::string_view value_hint,
                    std::string_view flag_doc);

    /** @brief Marks a declared flag as required. Claim() skips this check when help is requested. */
    FlagSet& Require(std::string_view flag_name);

    /** @brief Declares a type-erased value flag whose callback performs conversion and writing. */
    FlagSet& AddErasedValue(std::string_view flag_name,
                            std::string owned_hint,
                            std::string range_text,
                            std::string_view flag_doc,
                            std::shared_ptr<const void> payload,
                            detail::ApplyFlagFn apply_fn);

    /** @brief Records a declaration error that Claim() returns without throwing. */
    FlagSet& RecordDeclarationError(CliResult error);

private:
    friend class CommandLine;

    std::string_view layerName;
    std::vector<detail::FlagEntry> entries;
    std::vector<CliResult> declarationErrors;
};

/** @brief Stores the parsed tokens of one process launch. Layers call Claim() in any order, and Finish()
 *  reports help requests, unclaimed flags, and disallowed positionals. */
class CommandLine
{
public:
    explicit CommandLine(std::span<char* const> raw_arguments);
    CommandLine(const CommandLine&) = delete;
    CommandLine& operator=(const CommandLine&) = delete;

    /** @brief Claims every token declared by flags, writes targets, and returns the first error. */
    [[nodiscard]] CliResult Claim(const FlagSet& flags);
    /** @brief Returns HelpRequested when help was asked, or refuses unclaimed flags and disallowed
     *  positionals. Call this once after the last layer. */
    [[nodiscard]] CliResult Finish();

    /** @brief Returns the formatted usage text for every claimed layer. */
    [[nodiscard]] std::string Usage() const;
    /** @brief Returns raw_arguments joined by spaces, with empty, space, or tab arguments quoted. */
    [[nodiscard]] std::string Echo() const;
    /** @brief Returns argv[0], or an empty view when raw_arguments is empty. */
    [[nodiscard]] std::string_view ProgramPath() const noexcept;
    /** @brief Returns positional tokens collected during parsing. */
    [[nodiscard]] std::span<const std::string_view> Positionals() const noexcept;
    /** @brief Allows positional tokens so that Finish() accepts them. */
    void AllowPositionals() noexcept;

private:
    struct ParsedFlag
    {
        std::string_view RawToken;
        std::string_view Name;
        std::string_view Value;
        bool HasValue{ false };
        bool Claimed{ false };
    };

    struct RegisteredName
    {
        std::string Name;
        int32_t LayerIndex{ 0 };
        int32_t EntryIndex{ 0 };
        bool IsNegated{ false };
    };

    struct LayerDoc
    {
        std::string_view Name;
        std::vector<detail::FlagEntry> Entries;
    };

    [[nodiscard]] CliResult validateAndRegister(const FlagSet& flags);
    [[nodiscard]] CliResult checkDuplicateName(std::string_view name) const;
    [[nodiscard]] std::string formatUnknownFlagDetail(std::string_view typed_name) const;

    std::vector<std::string_view> rawArguments;
    std::string_view programPath;
    std::vector<ParsedFlag> parsedFlags;
    std::vector<std::string_view> positionals;
    std::vector<RegisteredName> registeredNames;
    std::vector<LayerDoc> layers;
    bool helpRequested{ false };
    bool allowPositionals{ false };
};

template<BuiltinFlagTarget Out>
FlagSet& FlagSet::Value(std::string_view flag_name,
                        Out& out_value,
                        std::string_view value_hint,
                        std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = value_hint,
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = {},
        .Apply = &detail::ApplyBuiltinValue<Out>,
    });

    return *this;
}

template<BuiltinFlagTarget Out, BuiltinValue T>
    requires std::same_as<FlagTargetValue<Out>, T>
FlagSet& FlagSet::Value(std::string_view flag_name,
                        Out& out_value,
                        ValueRange<T> value_range,
                        std::string_view value_hint,
                        std::string_view flag_doc)
{
    const std::string rangeText = std::format("[{}, {}]",
                                              detail::FormatRangeBound(value_range.Min),
                                              detail::FormatRangeBound(value_range.Max));

    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = value_hint,
        .OwnedValueHint = {},
        .RangeText = rangeText,
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = std::make_shared<ValueRange<T>>(value_range),
        .Apply = &detail::ApplyBuiltinValue<Out>,
    });

    return *this;
}

template<BuiltinValue T, size_t N>
FlagSet& FlagSet::List(std::string_view flag_name,
                       std::array<T, N>& out_value,
                       std::string_view value_hint,
                       std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = value_hint,
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = {},
        .Apply = &detail::ApplyListValue<std::array<T, N>, T, N>,
    });

    return *this;
}

template<BuiltinValue T, size_t N>
FlagSet& FlagSet::List(std::string_view flag_name,
                       std::optional<std::array<T, N>>& out_value,
                       std::string_view value_hint,
                       std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = value_hint,
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = {},
        .Apply = &detail::ApplyListValue<std::optional<std::array<T, N>>, T, N>,
    });

    return *this;
}

template<FlagTarget Out, typename E>
    requires std::same_as<FlagTargetValue<Out>, E>
FlagSet& FlagSet::Choice(std::string_view flag_name,
                         Out& out_value,
                         std::span<const NamedValue<E>> choices,
                         std::string_view flag_doc)
{
    std::string hint;

    for (size_t index = 0U; index < choices.size(); ++index)
    {
        if (index > 0U)
        {
            hint += '|';
        }

        hint += choices[index].Name;
    }

    auto ownedChoices = std::make_shared<std::vector<NamedValue<E>>>(choices.begin(), choices.end());

    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = {},
        .OwnedValueHint = std::move(hint),
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = std::move(ownedChoices),
        .Apply = &detail::ApplyChoiceValue<Out, E>,
    });

    return *this;
}

template<FlagTarget Out, typename T>
    requires std::same_as<FlagTargetValue<Out>, T>
FlagSet& FlagSet::Custom(std::string_view flag_name,
                         Out& out_value,
                         Converter<T> convert_text,
                         std::string_view value_hint,
                         std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = value_hint,
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = &out_value,
        .Payload = std::make_shared<Converter<T>>(convert_text),
        .Apply = &detail::ApplyCustomValue<Out, T>,
    });

    return *this;
}

}

#endif // !DIAMOND_DOGS_FOUNDATION_CLI_COMMAND_LINE_HPP
