#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_CLI_REFLECTED_FLAGS_HPP
#define DIAMOND_DOGS_FOUNDATION_CLI_REFLECTED_FLAGS_HPP
#include "cli/CommandLine.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include "reflect/ValueAccess.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace foundation::cli
{

namespace detail
{
    struct ReflectedFieldBinding
    {
        const reflect::TypeInfo* RootType{ nullptr };
        void* Object{ nullptr };
        std::string FieldPath;
        reflect::TypeKind Kind{ reflect::TypeKind::Invalid };
        bool IntegerIsSigned{ false };
    };

    inline std::string FormatEnumCasesHint(const reflect::TypeInfo& type)
    {
        std::string hint;

        for (size_t index = 0u; index < type.Cases.size(); ++index)
        {
            if (index > 0u)
            {
                hint += '|';
            }

            hint += type.Cases[index].Name;
        }

        return hint;
    }

    inline std::string DefaultHintForType(const reflect::TypeInfo& type)
    {
        switch (type.Kind)
        {
        case reflect::TypeKind::Bool:
            return "true|false";
        case reflect::TypeKind::Int:
            return "int";
        case reflect::TypeKind::Float32:
            [[fallthrough]];
        case reflect::TypeKind::Float64:
            return "number";
        case reflect::TypeKind::String:
            return "text";
        case reflect::TypeKind::Enum:
            return FormatEnumCasesHint(type);
        case reflect::TypeKind::Invalid:
            [[fallthrough]];
        case reflect::TypeKind::Struct:
            [[fallthrough]];
        case reflect::TypeKind::Sequence:
            [[fallthrough]];
        case reflect::TypeKind::Optional:
            [[fallthrough]];
        case reflect::TypeKind::Variant:
            break;
        }

        return "value";
    }

    inline CliCode MapReflectValueResult(reflect::ValueResult result) noexcept
    {
        switch (result)
        {
        case reflect::ValueResult::Success:
            return CliCode::Success;
        case reflect::ValueResult::OutOfRange:
            return CliCode::OutOfRange;
        case reflect::ValueResult::UnknownEnumCase:
            [[fallthrough]];
        case reflect::ValueResult::NotFinite:
            [[fallthrough]];
        case reflect::ValueResult::WrongValueType:
            [[fallthrough]];
        case reflect::ValueResult::Invalid:
            [[fallthrough]];
        case reflect::ValueResult::MalformedPath:
            [[fallthrough]];
        case reflect::ValueResult::UnknownField:
            [[fallthrough]];
        case reflect::ValueResult::NotAStruct:
            [[fallthrough]];
        case reflect::ValueResult::NotASequence:
            [[fallthrough]];
        case reflect::ValueResult::IndexOutOfRange:
            [[fallthrough]];
        case reflect::ValueResult::NoActiveValue:
            [[fallthrough]];
        case reflect::ValueResult::ReadOnly:
            [[fallthrough]];
        case reflect::ValueResult::NotAScalar:
            return CliCode::MalformedValue;
        }

        return CliCode::MalformedValue;
    }

    inline CliResult ApplyReflectedField(const FlagEntry& entry,
                                         std::string_view flag_token,
                                         std::string_view value_text)
    {
        const auto& binding = *static_cast<const ReflectedFieldBinding*>(entry.Payload.get());
        reflect::ScalarValue scalarValue{};

        switch (binding.Kind)
        {
        case reflect::TypeKind::Bool:
            if (value_text == "true")
            {
                scalarValue = true;
            }
            else if (value_text == "false")
            {
                scalarValue = false;
            }
            else
            {
                return CliResult
                {
                    .Code = CliCode::MalformedValue,
                    .Flag = std::string{ flag_token },
                    .Detail = std::format("Value \"{}\" must be \"true\" or \"false\".", value_text),
                };
            }
            break;
        case reflect::TypeKind::Int:
            if (binding.IntegerIsSigned)
            {
                const std::expected<int64_t, std::string> parsed = ConvertStrict<int64_t>(value_text);

                if (!parsed.has_value())
                {
                    return CliResult
                    {
                        .Code = CliCode::MalformedValue,
                        .Flag = std::string{ flag_token },
                        .Detail = parsed.error(),
                    };
                }

                scalarValue = *parsed;
            }
            else
            {
                const std::expected<uint64_t, std::string> parsed = ConvertStrict<uint64_t>(value_text);

                if (!parsed.has_value())
                {
                    return CliResult
                    {
                        .Code = CliCode::MalformedValue,
                        .Flag = std::string{ flag_token },
                        .Detail = parsed.error(),
                    };
                }

                scalarValue = *parsed;
            }
            break;
        case reflect::TypeKind::Float32:
            [[fallthrough]];
        case reflect::TypeKind::Float64:
        {
            const std::expected<double, std::string> parsed = ConvertStrict<double>(value_text);

            if (!parsed.has_value())
            {
                return CliResult
                {
                    .Code = CliCode::MalformedValue,
                    .Flag = std::string{ flag_token },
                    .Detail = parsed.error(),
                };
            }

            scalarValue = *parsed;
            break;
        }
        case reflect::TypeKind::String:
            [[fallthrough]];
        case reflect::TypeKind::Enum:
            scalarValue = value_text;
            break;
        case reflect::TypeKind::Invalid:
            [[fallthrough]];
        case reflect::TypeKind::Struct:
            [[fallthrough]];
        case reflect::TypeKind::Sequence:
            [[fallthrough]];
        case reflect::TypeKind::Optional:
            [[fallthrough]];
        case reflect::TypeKind::Variant:
            return CliResult
            {
                .Code = CliCode::MalformedValue,
                .Flag = std::string{ flag_token },
                .Detail = std::format("Field \"{}\" is not a scalar value.", binding.FieldPath),
            };
        }

        const reflect::PathResult writeResult =
            reflect::SetValue(*binding.RootType, binding.Object, binding.FieldPath, scalarValue);

        if (!writeResult.Succeeded())
        {
            return CliResult
            {
                .Code = MapReflectValueResult(writeResult.Code),
                .Flag = std::string{ flag_token },
                .Detail = std::string{ reflect::ValueResultText(writeResult.Code) },
            };
        }

        return CliResult{ .Code = CliCode::Success, .Flag = {}, .Detail = {} };
    }
}

/** @brief Declares "--flag_name=value", which writes the reflected field at field_path through
 *  foundation::reflect::SetValue. Field metadata supplies doc text, range display, and enum case names.
 *  ReadOnly, Hidden, non-writable, or unresolvable fields record an error returned by Claim(). */
template<typename T>
FlagSet& DeclareField(FlagSet& flags, std::string_view flag_name, T& object, std::string_view field_path)
{
    const reflect::TypeInfo& rootInfo = reflect::GetTypeInfo<T>();
    const std::expected<reflect::ResolvedValue, reflect::PathResult> resolved =
        reflect::ResolvePath(rootInfo, &object, field_path);

    if (!resolved.has_value())
    {
        return flags.RecordDeclarationError(CliResult
        {
            .Code = CliCode::MalformedValue,
            .Flag = std::string{ flag_name },
            .Detail = std::format("Field path \"{}\" could not be resolved: {}",
                                  field_path,
                                  reflect::ValueResultText(resolved.error().Code)),
        });
    }

    const reflect::FieldMetadata* metadata = resolved->Metadata;

    if (!resolved->Writable || (metadata != nullptr && (metadata->ReadOnly || metadata->Hidden)))
    {
        return flags.RecordDeclarationError(CliResult
        {
            .Code = CliCode::MalformedValue,
            .Flag = std::string{ flag_name },
            .Detail = std::format("Field \"{}\" is not writable through the command line.", field_path),
        });
    }

    const reflect::TypeInfo& fieldType = *resolved->Type;
    const bool isSupportedScalar = fieldType.Kind == reflect::TypeKind::Bool
                                   || fieldType.Kind == reflect::TypeKind::Int
                                   || fieldType.Kind == reflect::TypeKind::Float32
                                   || fieldType.Kind == reflect::TypeKind::Float64
                                   || fieldType.Kind == reflect::TypeKind::String
                                   || fieldType.Kind == reflect::TypeKind::Enum;

    if (!isSupportedScalar)
    {
        return flags.RecordDeclarationError(CliResult
        {
            .Code = CliCode::MalformedValue,
            .Flag = std::string{ flag_name },
            .Detail = std::format("Field \"{}\" is not a supported scalar type.", field_path),
        });
    }

    std::string rangeText;

    if (metadata != nullptr && metadata->Range.has_value())
    {
        rangeText = std::format("[{}, {}]", metadata->Range->Min, metadata->Range->Max);
    }

    const std::string_view docText = (metadata != nullptr) ? metadata->Doc : std::string_view{};

    auto binding = std::make_shared<detail::ReflectedFieldBinding>(detail::ReflectedFieldBinding
    {
        .RootType = &rootInfo,
        .Object = &object,
        .FieldPath = std::string{ field_path },
        .Kind = fieldType.Kind,
        .IntegerIsSigned = fieldType.IntegerIsSigned,
    });

    return flags.AddErasedValue(flag_name,
                                detail::DefaultHintForType(fieldType),
                                std::move(rangeText),
                                docText,
                                std::move(binding),
                                &detail::ApplyReflectedField);
}

}

#endif // !DIAMOND_DOGS_FOUNDATION_CLI_REFLECTED_FLAGS_HPP
