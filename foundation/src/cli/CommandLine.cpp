#include "cli/CommandLine.hpp"
#include "utility/NearestNames.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <limits>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    constexpr int32_t k_MaxSuggestionDistance = 2;

    [[nodiscard]] std::string FormatSyntax(const foundation::cli::detail::FlagEntry& entry);
    [[nodiscard]] std::string_view EffectiveValueHint(const foundation::cli::detail::FlagEntry& entry) noexcept;
}

namespace foundation::cli
{

std::string_view ToString(CliCode code) noexcept
{
    switch (code)
    {
    case CliCode::Invalid:
        return "Invalid";
    case CliCode::Success:
        return "Success";
    case CliCode::HelpRequested:
        return "HelpRequested";
    case CliCode::UnknownFlag:
        return "UnknownFlag";
    case CliCode::MissingValue:
        return "MissingValue";
    case CliCode::UnexpectedValue:
        return "UnexpectedValue";
    case CliCode::MalformedValue:
        return "MalformedValue";
    case CliCode::OutOfRange:
        return "OutOfRange";
    case CliCode::Repeated:
        return "Repeated";
    case CliCode::MissingRequired:
        return "MissingRequired";
    case CliCode::DuplicateFlag:
        return "DuplicateFlag";
    case CliCode::UnexpectedPositional:
        return "UnexpectedPositional";
    }

    return "Invalid";
}

std::string FormatError(std::string_view program_name, const CliResult& result)
{
    if (result.Flag.empty())
    {
        return std::format("{}: {} ({})", program_name, result.Detail, ToString(result.Code));
    }

    return std::format("{}: {}: {} ({})", program_name, result.Flag, result.Detail, ToString(result.Code));
}

FlagSet::FlagSet(std::string_view layer_name) noexcept :
    layerName{ layer_name }
{
}

FlagSet& FlagSet::Switch(std::string_view flag_name, bool& out_value, std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = {},
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Switch,
        .Required = false,
        .Target = &out_value,
        .Payload = {},
        .Apply = nullptr,
    });

    return *this;
}

FlagSet& FlagSet::Toggle(std::string_view flag_name, bool& out_value, std::string_view flag_doc)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = {},
        .OwnedValueHint = {},
        .RangeText = {},
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Toggle,
        .Required = false,
        .Target = &out_value,
        .Payload = {},
        .Apply = nullptr,
    });

    return *this;
}

FlagSet& FlagSet::Require(std::string_view flag_name)
{
    const auto iter = std::ranges::find(entries, flag_name, &detail::FlagEntry::Name);

    if (iter != entries.end())
    {
        iter->Required = true;
    }

    return *this;
}

FlagSet& FlagSet::AddErasedValue(std::string_view flag_name,
                                 std::string owned_hint,
                                 std::string range_text,
                                 std::string_view flag_doc,
                                 std::shared_ptr<const void> payload,
                                 detail::ApplyFlagFn apply_fn)
{
    entries.push_back(detail::FlagEntry
    {
        .Name = flag_name,
        .ValueHint = {},
        .OwnedValueHint = std::move(owned_hint),
        .RangeText = std::move(range_text),
        .Doc = flag_doc,
        .Kind = detail::FlagKind::Value,
        .Required = false,
        .Target = nullptr,
        .Payload = std::move(payload),
        .Apply = apply_fn,
    });

    return *this;
}

FlagSet& FlagSet::RecordDeclarationError(CliResult error)
{
    declarationErrors.push_back(std::move(error));
    return *this;
}

CommandLine::CommandLine(std::span<char* const> raw_arguments)
{
    rawArguments.reserve(raw_arguments.size());

    for (char* const arg : raw_arguments)
    {
        rawArguments.emplace_back(arg != nullptr ? arg : "");
    }

    if (!rawArguments.empty())
    {
        programPath = rawArguments.front();
    }

    bool afterDoubleDash = false;

    for (size_t index = 1u; index < rawArguments.size(); ++index)
    {
        const std::string_view token = rawArguments[index];

        if (afterDoubleDash)
        {
            positionals.push_back(token);
            continue;
        }

        if (token == "--")
        {
            afterDoubleDash = true;
            continue;
        }

        if (token == "-h" || token == "--help")
        {
            helpRequested = true;
            continue;
        }

        if (token.starts_with("--"))
        {
            const size_t equals = token.find('=', 2u);

            if (equals == std::string_view::npos)
            {
                parsedFlags.push_back(ParsedFlag
                {
                    .RawToken = token,
                    .Name = token.substr(2u),
                    .Value = {},
                    .HasValue = false,
                    .Claimed = false,
                });
            }
            else
            {
                parsedFlags.push_back(ParsedFlag
                {
                    .RawToken = token,
                    .Name = token.substr(2u, equals - 2u),
                    .Value = token.substr(equals + 1u),
                    .HasValue = true,
                    .Claimed = false,
                });
            }

            continue;
        }

        positionals.push_back(token);
    }
}

CliResult CommandLine::Claim(const FlagSet& flags)
{
    if (!flags.declarationErrors.empty())
    {
        return flags.declarationErrors.front();
    }

    const CliResult registerResult = validateAndRegister(flags);

    if (!registerResult.Succeeded())
    {
        return registerResult;
    }

    if (helpRequested)
    {
        return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
    }

    std::vector<bool> seen(flags.entries.size(), false);

    for (ParsedFlag& token : parsedFlags)
    {
        if (token.Claimed)
        {
            continue;
        }

        int32_t matchedIndex = -1;
        bool isNegated = false;

        for (const auto& [entryIndex, entry] : std::views::enumerate(flags.entries))
        {
            if (token.Name == entry.Name)
            {
                matchedIndex = static_cast<int32_t>(entryIndex);
                isNegated = false;
                break;
            }

            if (entry.Kind == detail::FlagKind::Toggle
                && token.Name.starts_with("no-")
                && token.Name.substr(3u) == entry.Name)
            {
                matchedIndex = static_cast<int32_t>(entryIndex);
                isNegated = true;
                break;
            }
        }

        if (matchedIndex < 0)
        {
            continue;
        }

        const detail::FlagEntry& entry = flags.entries[static_cast<size_t>(matchedIndex)];

        if (seen[static_cast<size_t>(matchedIndex)])
        {
            return CliResult
            {
                .Code = CliCode::Repeated,
                .Flag = std::string{ token.RawToken },
                .Detail = std::format("Flag \"--{}\" was given more than once.", entry.Name),
            };
        }

        if (entry.Kind == detail::FlagKind::Switch || entry.Kind == detail::FlagKind::Toggle)
        {
            if (token.HasValue)
            {
                return CliResult
                {
                    .Code = CliCode::UnexpectedValue,
                    .Flag = std::string{ token.RawToken },
                    .Detail = std::format("Flag \"--{}\" does not accept a value.", token.Name),
                };
            }

            *static_cast<bool*>(entry.Target) = !isNegated;
            seen[static_cast<size_t>(matchedIndex)] = true;
            token.Claimed = true;
            continue;
        }

        if (!token.HasValue || token.Value.empty())
        {
            return CliResult
            {
                .Code = CliCode::MissingValue,
                .Flag = std::string{ token.RawToken },
                .Detail = std::format("Flag \"--{}\" requires a value.", entry.Name),
            };
        }

        const CliResult applyResult = entry.Apply(entry, token.RawToken, token.Value);

        if (!applyResult.Succeeded())
        {
            return applyResult;
        }

        seen[static_cast<size_t>(matchedIndex)] = true;
        token.Claimed = true;
    }

    for (const auto& [entryIndex, entry] : std::views::enumerate(flags.entries))
    {
        if (entry.Required && !seen[static_cast<size_t>(entryIndex)])
        {
            return CliResult
            {
                .Code = CliCode::MissingRequired,
                .Flag = std::string{ entry.Name },
                .Detail = std::format("Required flag \"--{}\" is missing.", entry.Name),
            };
        }
    }

    return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
}

CliResult CommandLine::Finish()
{
    if (helpRequested)
    {
        return CliResult
        {
            .Code = CliCode::HelpRequested,
            .Flag = {},
            .Detail = Usage(),
        };
    }

    for (const ParsedFlag& token : parsedFlags)
    {
        if (!token.Claimed)
        {
            return CliResult
            {
                .Code = CliCode::UnknownFlag,
                .Flag = std::string{ token.RawToken },
                .Detail = formatUnknownFlagDetail(token.Name),
            };
        }
    }

    if (!positionals.empty() && !allowPositionals)
    {
        const std::string_view firstPositional = positionals.front();

        return CliResult
        {
            .Code = CliCode::UnexpectedPositional,
            .Flag = std::string{ firstPositional },
            .Detail = std::format("Unexpected positional argument \"{}\".", firstPositional),
        };
    }

    return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
}

std::string CommandLine::Usage() const
{
    std::string output;
    size_t maxSyntaxWidth = 0u;

    for (const LayerDoc& layer : layers)
    {
        for (const detail::FlagEntry& entry : layer.Entries)
        {
            const std::string syntax = FormatSyntax(entry);
            maxSyntaxWidth = std::max(maxSyntaxWidth, syntax.size());
        }
    }

    for (const LayerDoc& layer : layers)
    {
        if (!output.empty())
        {
            output += '\n';
        }

        output += std::format("{}:\n", layer.Name);

        for (const detail::FlagEntry& entry : layer.Entries)
        {
            const std::string syntax = FormatSyntax(entry);
            const size_t padding = maxSyntaxWidth > syntax.size() ? maxSyntaxWidth - syntax.size() : 0u;

            output += std::format("  {}{}", syntax, std::string(padding + 2u, ' '));

            if (entry.Required)
            {
                output += "(required) ";
            }

            if (!entry.RangeText.empty())
            {
                output += std::format("{} ", entry.RangeText);
            }

            output += entry.Doc;
            output += '\n';
        }
    }

    return output;
}

std::string CommandLine::Echo() const
{
    std::string output;

    for (const auto& [index, arg] : std::views::enumerate(rawArguments))
    {
        if (index > 0)
        {
            output += ' ';
        }

        const bool needsQuotes = arg.empty()
                                 || arg.find(' ') != std::string_view::npos
                                 || arg.find('\t') != std::string_view::npos;

        if (needsQuotes)
        {
            output += '"';
            output += arg;
            output += '"';
        }
        else
        {
            output += arg;
        }
    }

    return output;
}

std::string_view CommandLine::ProgramPath() const noexcept
{
    return programPath;
}

std::span<const std::string_view> CommandLine::Positionals() const noexcept
{
    return positionals;
}

void CommandLine::AllowPositionals() noexcept
{
    allowPositionals = true;
}

CliResult CommandLine::validateAndRegister(const FlagSet& flags)
{
    std::vector<RegisteredName> pending;
    pending.reserve(flags.entries.size() * 2u);

    const int32_t layerIndex = static_cast<int32_t>(layers.size());

    for (const auto& [entryIndex, entry] : std::views::enumerate(flags.entries))
    {
        const CliResult existingCheck = checkDuplicateName(entry.Name);

        if (!existingCheck.Succeeded())
        {
            return existingCheck;
        }

        const auto pendingDuplicate = std::ranges::find(pending, entry.Name, &RegisteredName::Name);

        if (pendingDuplicate != pending.end())
        {
            return CliResult
            {
                .Code = CliCode::DuplicateFlag,
                .Flag = std::string{ entry.Name },
                .Detail = std::format("Flag \"--{}\" is declared more than once.", entry.Name),
            };
        }

        pending.push_back(RegisteredName
        {
            .Name = std::string{ entry.Name },
            .LayerIndex = layerIndex,
            .EntryIndex = static_cast<int32_t>(entryIndex),
            .IsNegated = false,
        });

        if (entry.Kind == detail::FlagKind::Toggle)
        {
            const std::string negatedName = std::format("no-{}", entry.Name);
            const CliResult negatedCheck = checkDuplicateName(negatedName);

            if (!negatedCheck.Succeeded())
            {
                return negatedCheck;
            }

            const auto pendingNegated = std::ranges::find(pending, negatedName, &RegisteredName::Name);

            if (pendingNegated != pending.end())
            {
                return CliResult
                {
                    .Code = CliCode::DuplicateFlag,
                    .Flag = negatedName,
                    .Detail = std::format("Flag \"--{}\" is declared more than once.", negatedName),
                };
            }

            pending.push_back(RegisteredName
            {
                .Name = negatedName,
                .LayerIndex = layerIndex,
                .EntryIndex = static_cast<int32_t>(entryIndex),
                .IsNegated = true,
            });
        }
    }

    registeredNames.append_range(pending);

    layers.push_back(LayerDoc
    {
        .Name = flags.layerName,
        .Entries = flags.entries,
    });

    return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
}

CliResult CommandLine::checkDuplicateName(std::string_view name) const
{
    const auto iter = std::ranges::find(registeredNames, name, &RegisteredName::Name);

    if (iter != registeredNames.end())
    {
        return CliResult
        {
            .Code = CliCode::DuplicateFlag,
            .Flag = std::string{ name },
            .Detail = std::format("Flag \"--{}\" is declared more than once.", name),
        };
    }

    return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
}

std::string CommandLine::formatUnknownFlagDetail(std::string_view typed_name) const
{
    int32_t bestDistance = std::numeric_limits<int32_t>::max();
    std::string_view bestName;

    for (const RegisteredName& registered : registeredNames)
    {
        const int32_t distance = EditDistance(typed_name, registered.Name);

        if (distance < bestDistance)
        {
            bestDistance = distance;
            bestName = registered.Name;
        }
    }

    if (bestDistance <= k_MaxSuggestionDistance && !bestName.empty())
    {
        return std::format("Unknown flag \"--{}\". Did you mean \"--{}\"?", typed_name, bestName);
    }

    return std::format("Unknown flag \"--{}\".", typed_name);
}

}

namespace
{
    std::string_view EffectiveValueHint(const foundation::cli::detail::FlagEntry& entry) noexcept
    {
        if (!entry.OwnedValueHint.empty())
        {
            return entry.OwnedValueHint;
        }

        return entry.ValueHint;
    }

    std::string FormatSyntax(const foundation::cli::detail::FlagEntry& entry)
    {
        switch (entry.Kind)
        {
        case foundation::cli::detail::FlagKind::Switch:
            return std::format("--{}", entry.Name);
        case foundation::cli::detail::FlagKind::Toggle:
            return std::format("--[no-]{}", entry.Name);
        case foundation::cli::detail::FlagKind::Value:
            return std::format("--{}={}", entry.Name, EffectiveValueHint(entry));
        case foundation::cli::detail::FlagKind::Invalid:
            break;
        }

        return std::format("--{}", entry.Name);
    }
}
