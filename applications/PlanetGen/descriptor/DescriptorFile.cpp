#include "DescriptorFile.hpp"
#include "PlanetDescriptor.hpp"
#include "PlanetDescriptor.reflect.hpp"
#include "Units.hpp"
#include "content/JsonDecode.hpp"
#include "content/JsonWriter.hpp"
#include "reflect/Describe.hpp"
#include "reflect/TypeInfo.hpp"
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace planet
{
namespace
{
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::SpinKind>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::TectonicRegime>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::LengthUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::MassUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::DurationUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::AngleUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::TemperatureUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::HeatFluxUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::PressureUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::DensityUnit>());
    static_assert(foundation::reflect::EnumCasesCoverEnumerators<planet::MolarMassUnit>());

    using foundation::reflect::Describe;
    using foundation::reflect::FieldInfo;
    using foundation::reflect::FieldMetadata;
    using foundation::reflect::TypeInfo;
    using foundation::reflect::TypeKind;
    using nlohmann::json;

    constexpr std::string_view k_ValueMember{ "value" };
    constexpr std::string_view k_UnitsMember{ "units" };
    constexpr std::string_view k_DataMember{ "data" };
    constexpr std::string_view k_DataPrefix{ "data." };

    template<typename T>
    struct IsQuantity : std::false_type
    {
    };

    template<typename Unit>
    struct IsQuantity<Quantity<Unit>> : std::true_type
    {
    };

    [[nodiscard]] std::optional<std::string> ReadText(const std::filesystem::path& file_path);
    [[nodiscard]] DescriptorResult MakeNotReadable(const std::filesystem::path& file_path);
    [[nodiscard]] std::string JoinPath(std::string_view prefix, std::string_view name);
    [[nodiscard]] std::string JoinCaseNames(const TypeInfo& enum_type);
    [[nodiscard]] DescriptorIssue MakeIssue(DescriptorIssueKind kind,
                                            std::string field,
                                            std::string message);
    [[nodiscard]] std::string MissingUnitsMessage(const TypeInfo& unit_type);
    [[nodiscard]] bool IsQuantityType(const TypeInfo& type) noexcept;

    // Lists the absent fields, and reports what the decoder accepts in silence or explains too briefly.
    void CheckStructShape(const TypeInfo& type,
                          const json& data,
                          std::string_view path,
                          DescriptorResult& result);
    void CheckFieldShape(const FieldInfo& field,
                         const json& data,
                         std::string path,
                         DescriptorResult& result);
    void CheckQuantityShape(const TypeInfo& type,
                            const json& data,
                            const std::string& path,
                            DescriptorResult& result);

    [[nodiscard]] bool IsAlreadyReported(const DescriptorResult& result, std::string_view field) noexcept;

    template<typename Unit>
    void CheckQuantityRange(const Quantity<Unit>& quantity,
                            const FieldMetadata& metadata,
                            std::string path,
                            std::vector<DescriptorIssue>& issues);

    void CheckNumberRange(double value,
                          const FieldMetadata& metadata,
                          std::string path,
                          std::vector<DescriptorIssue>& issues);

    template<typename T>
    void CheckRanges(const T& object, std::string_view path, std::vector<DescriptorIssue>& issues);

    [[nodiscard]] std::string PutQuantitiesOnOneLine(std::string_view pretty_json);
}

std::string_view ToString(DescriptorIssueKind kind) noexcept
{
    switch (kind)
    {
    case DescriptorIssueKind::FileNotReadable:
        return "FileNotReadable";
    case DescriptorIssueKind::BadDocument:
        return "BadDocument";
    case DescriptorIssueKind::NotAQuantity:
        return "NotAQuantity";
    case DescriptorIssueKind::MissingValue:
        return "MissingValue";
    case DescriptorIssueKind::MissingUnits:
        return "MissingUnits";
    case DescriptorIssueKind::UnknownUnits:
        return "UnknownUnits";
    case DescriptorIssueKind::UnknownCase:
        return "UnknownCase";
    case DescriptorIssueKind::OutOfRange:
        return "OutOfRange";
    case DescriptorIssueKind::Contradiction:
        return "Contradiction";
    default:
        return "Invalid";
    }
}

bool DescriptorResult::Succeeded() const noexcept
{
    return Issues.empty();
}

bool DescriptorResult::FileNames(std::string_view group, std::string_view name) const
{
    // a group that the file leaves out is listed without its fields
    return !std::ranges::contains(EarthFields, group)
           && !std::ranges::contains(EarthFields, JoinPath(group, name));
}

DescriptorResult ParsePlanetDescriptor(std::string_view json_text)
{
    DescriptorResult result{};
    const TypeInfo& type = foundation::reflect::GetTypeInfo<PlanetDescriptor>();
    const json root = json::parse(json_text, nullptr, false);

    if (root.is_object())
    {
        const json::const_iterator data = root.find(k_DataMember);

        if (data != root.end())
        {
            CheckStructShape(type, *data, {}, result);
        }
    }

    const foundation::content::DecodeResult decoded =
        foundation::content::DecodeDocumentErased(type,
                                                  k_PlanetDescriptorVersion,
                                                  &result.Descriptor,
                                                  json_text,
                                                  {},
                                                  foundation::content::k_StrictDecodeOptions);

    for (const foundation::content::DecodeIssue& error : decoded.Errors)
    {
        std::string_view field = error.Path;

        if (field.starts_with(k_DataPrefix))
        {
            field.remove_prefix(k_DataPrefix.size());
        }

        // the shape check has a better message for units, and the range check for limits
        if (IsAlreadyReported(result, field))
        {
            continue;
        }

        result.Issues.push_back(
            MakeIssue(DescriptorIssueKind::BadDocument, std::string{ field }, error.Message));
    }

    // a value that did not decode still has the value of Earth, so a range check now could mislead
    if (result.Succeeded())
    {
        result.Issues = FindDescriptorIssues(result.Descriptor);
    }

    return result;
}

DescriptorResult LoadPlanetDescriptor(const std::filesystem::path& file_path)
{
    const std::optional<std::string> text = ReadText(file_path);

    return text.has_value() ? ParsePlanetDescriptor(*text) : MakeNotReadable(file_path);
}

std::optional<DescriptorResult> LoadRecordedPlanet(const std::filesystem::path& file_path)
{
    const std::optional<std::string> text = ReadText(file_path);

    if (!text.has_value())
    {
        return MakeNotReadable(file_path);
    }

    const json root = json::parse(*text, nullptr, false);

    if (!root.is_object())
    {
        DescriptorResult result{};
        std::string message = std::format("'{}' is not a JSON object", file_path.string());
        result.Issues.push_back(MakeIssue(DescriptorIssueKind::BadDocument, {}, std::move(message)));

        return result;
    }

    const json::const_iterator record = root.find(k_PlanetRecordMember);

    if (record == root.end())
    {
        return std::nullopt;
    }

    return ParsePlanetDescriptor(record->dump());
}

std::vector<DescriptorIssue> FindDescriptorIssues(const PlanetDescriptor& descriptor)
{
    std::vector<DescriptorIssue> issues;
    CheckRanges(descriptor, {}, issues);

    const double crustDensity = InBaseUnit(descriptor.Crust.CrustDensity);
    const double mantleDensity = InBaseUnit(descriptor.Crust.MantleDensity);

    if (crustDensity >= mantleDensity)
    {
        std::string message =
            std::format("the crust ({:.0f} kg/m3) must be lighter than the mantle ({:.0f} kg/m3)",
                        crustDensity,
                        mantleDensity);
        issues.push_back(
            MakeIssue(DescriptorIssueKind::Contradiction, "Crust.CrustDensity", std::move(message)));
    }

    const WaterAndAir& water = descriptor.Water;
    const double greenhousePa = InBaseUnit(water.CarbonDioxide) + InBaseUnit(water.Methane);
    const double pressurePa = InBaseUnit(water.SurfacePressure);

    if (greenhousePa > pressurePa)
    {
        std::string message =
            std::format("carbon dioxide and methane ({:.0f} Pa) exceed the whole air ({:.0f} Pa)",
                        greenhousePa,
                        pressurePa);
        issues.push_back(
            MakeIssue(DescriptorIssueKind::Contradiction, "Water.CarbonDioxide", std::move(message)));
    }

    return issues;
}

std::string WritePlanetDescriptor(const PlanetDescriptor& descriptor)
{
    const foundation::content::JsonResult<std::string> encoded =
        foundation::content::EncodeDocumentErased(foundation::reflect::GetTypeInfo<PlanetDescriptor>(),
                                                  k_PlanetDescriptorVersion,
                                                  &descriptor,
                                                  foundation::content::JsonStyle::Pretty);
    // the only failure is an unclosed container, which the encoder cannot produce
    assert(encoded.has_value());

    return PutQuantitiesOnOneLine(*encoded);
}

namespace
{
    std::optional<std::string> ReadText(const std::filesystem::path& file_path)
    {
        std::ifstream file{ file_path, std::ios::binary };

        if (!file)
        {
            return std::nullopt;
        }

        return std::string{ std::istreambuf_iterator<char>{ file }, std::istreambuf_iterator<char>{} };
    }

    DescriptorResult MakeNotReadable(const std::filesystem::path& file_path)
    {
        DescriptorResult result{};
        std::string message = std::format("cannot read '{}'", file_path.string());
        result.Issues.push_back(MakeIssue(DescriptorIssueKind::FileNotReadable, {}, std::move(message)));

        return result;
    }

    std::string JoinPath(std::string_view prefix, std::string_view name)
    {
        return prefix.empty() ? std::string{ name } : std::format("{}.{}", prefix, name);
    }

    std::string JoinCaseNames(const TypeInfo& enum_type)
    {
        std::string names;

        for (const foundation::reflect::EnumCaseInfo& enumCase : enum_type.Cases)
        {
            names += names.empty() ? "" : ", ";
            names += enumCase.Name;
        }

        return names;
    }

    DescriptorIssue MakeIssue(DescriptorIssueKind kind, std::string field, std::string message)
    {
        return DescriptorIssue{ .Kind = kind, .Field = std::move(field), .Message = std::move(message) };
    }

    std::string MissingUnitsMessage(const TypeInfo& unit_type)
    {
        return std::format("the units are missing. For {}, use one of: {}",
                           unit_type.Doc,
                           JoinCaseNames(unit_type));
    }

    bool IsQuantityType(const TypeInfo& type) noexcept
    {
        return type.Name == Describe<Length>::Name;
    }

    void CheckStructShape(const TypeInfo& type,
                          const json& data,
                          std::string_view path,
                          DescriptorResult& result)
    {
        // the decoder reports a group that is not an object
        if (!data.is_object())
        {
            return;
        }

        for (const FieldInfo& field : type.Fields)
        {
            std::string fieldPath = JoinPath(path, field.Name);
            const json::const_iterator member = data.find(field.Name);

            if (member == data.end())
            {
                result.EarthFields.push_back(std::move(fieldPath));
                continue;
            }

            CheckFieldShape(field, *member, std::move(fieldPath), result);
        }
    }

    void CheckFieldShape(const FieldInfo& field,
                         const json& data,
                         std::string path,
                         DescriptorResult& result)
    {
        const TypeInfo& type = field.Type();

        if (IsQuantityType(type))
        {
            CheckQuantityShape(type, data, path, result);
        }
        else if (type.Kind == TypeKind::Struct)
        {
            CheckStructShape(type, data, path, result);
        }
        else if (type.Kind == TypeKind::Enum && data.is_string())
        {
            const std::string found = data.get<std::string>();

            if (foundation::reflect::FindEnumCase(type, found) == nullptr)
            {
                std::string message =
                    std::format("'{}' is unknown. Use one of: {}", found, JoinCaseNames(type));
                result.Issues.push_back(
                    MakeIssue(DescriptorIssueKind::UnknownCase, std::move(path), std::move(message)));
            }
        }
        else if (data.is_number() && field.Metadata.Range.has_value())
        {
            CheckNumberRange(data.get<double>(), field.Metadata, std::move(path), result.Issues);
        }
    }

    void CheckQuantityShape(const TypeInfo& type,
                            const json& data,
                            const std::string& path,
                            DescriptorResult& result)
    {
        const FieldInfo* unitsField = foundation::reflect::FindField(type, k_UnitsMember);
        const TypeInfo& unitType = unitsField->Type();

        if (!data.is_object())
        {
            constexpr std::string_view k_Example = "write {} as {{ \"value\": 1, \"units\": \"{}\" }}";
            std::string message = std::format(k_Example, unitType.Doc, unitType.Cases.front().Name);
            result.Issues.push_back(MakeIssue(DescriptorIssueKind::NotAQuantity, path, std::move(message)));
            return;
        }

        if (!data.contains(k_ValueMember))
        {
            result.Issues.push_back(
                MakeIssue(DescriptorIssueKind::MissingValue, path, "the value is missing"));
        }

        const json::const_iterator units = data.find(k_UnitsMember);

        if (units == data.end())
        {
            result.Issues.push_back(
                MakeIssue(DescriptorIssueKind::MissingUnits, path, MissingUnitsMessage(unitType)));
            return;
        }

        const std::string found = units->is_string() ? units->get<std::string>() : units->dump();
        const bool isKnown =
            units->is_string() && foundation::reflect::FindEnumCase(unitType, found) != nullptr;

        if (!isKnown)
        {
            std::string message = std::format("'{}' is not a unit for {}. Use one of: {}",
                                              found,
                                              unitType.Doc,
                                              JoinCaseNames(unitType));
            result.Issues.push_back(MakeIssue(DescriptorIssueKind::UnknownUnits, path, std::move(message)));
        }
    }

    bool IsAlreadyReported(const DescriptorResult& result, std::string_view field) noexcept
    {
        const auto isSameField = [field](const DescriptorIssue& issue)
        {
            const bool isUnits = field.size() == issue.Field.size() + 1 + k_UnitsMember.size()
                                 && field.starts_with(issue.Field)
                                 && field.ends_with(k_UnitsMember);
            const bool isWhole = field == issue.Field;

            return issue.Kind != DescriptorIssueKind::BadDocument && (isWhole || isUnits);
        };

        return std::ranges::any_of(result.Issues, isSameField);
    }

    template<typename Unit>
    void CheckQuantityRange(const Quantity<Unit>& quantity,
                            const FieldMetadata& metadata,
                            std::string path,
                            std::vector<DescriptorIssue>& issues)
    {
        const TypeInfo& unitType = foundation::reflect::GetTypeInfo<Unit>();
        const foundation::reflect::EnumCaseInfo* unit =
            foundation::reflect::FindEnumCase(unitType, static_cast<int64_t>(quantity.Units));

        if (unit == nullptr)
        {
            issues.push_back(
                MakeIssue(DescriptorIssueKind::MissingUnits, std::move(path), MissingUnitsMessage(unitType)));
            return;
        }

        const double value = InBaseUnit(quantity);
        const foundation::reflect::FieldRange limits = metadata.Range.value();

        if (std::isfinite(value) && value >= limits.Min && value <= limits.Max)
        {
            return;
        }

        // the message uses the units of the file, not the base unit
        const UnitScale scale = ScaleOf(quantity.Units);
        const double lowest = limits.Min * scale.Divide / scale.Multiply;
        const double highest = limits.Max * scale.Divide / scale.Multiply;

        std::string message = std::format("{:g} {} is outside the limits, {:g} to {:g} {}",
                                          quantity.Value,
                                          unit->Name,
                                          lowest,
                                          highest,
                                          unit->Name);
        issues.push_back(MakeIssue(DescriptorIssueKind::OutOfRange, std::move(path), std::move(message)));
    }

    void CheckNumberRange(double value,
                          const FieldMetadata& metadata,
                          std::string path,
                          std::vector<DescriptorIssue>& issues)
    {
        const foundation::reflect::FieldRange limits = metadata.Range.value();

        if (std::isfinite(value) && value >= limits.Min && value <= limits.Max)
        {
            return;
        }

        std::string message =
            std::format("{:g} is outside the limits, {:g} to {:g}", value, limits.Min, limits.Max);
        issues.push_back(MakeIssue(DescriptorIssueKind::OutOfRange, std::move(path), std::move(message)));
    }

    template<typename T>
    void CheckRanges(const T& object, std::string_view path, std::vector<DescriptorIssue>& issues)
    {
        const auto checkField = [&]<typename Member>(const foundation::reflect::Field<T, Member>& field)
        {
            const Member& member = object.*field.Pointer;
            std::string fieldPath = JoinPath(path, field.Name);

            if constexpr (IsQuantity<Member>::value)
            {
                CheckQuantityRange(member, field.Metadata, std::move(fieldPath), issues);
            }
            else if constexpr (foundation::reflect::DescribedStruct<Member>)
            {
                CheckRanges(member, fieldPath, issues);
            }
            else if constexpr (std::is_same_v<Member, std::optional<double>>)
            {
                if (member.has_value() && field.Metadata.Range.has_value())
                {
                    CheckNumberRange(*member, field.Metadata, std::move(fieldPath), issues);
                }
            }
            else if constexpr (std::is_arithmetic_v<Member>)
            {
                if (field.Metadata.Range.has_value())
                {
                    const double value = static_cast<double>(member);
                    CheckNumberRange(value, field.Metadata, std::move(fieldPath), issues);
                }
            }
        };
        const auto checkAll = [&checkField](const auto&... fields)
        {
            (checkField(fields), ...);
        };

        std::apply(checkAll, Describe<T>::Fields);
    }

    std::string PutQuantitiesOnOneLine(std::string_view pretty_json)
    {
        std::string text;
        text.reserve(pretty_json.size());
        size_t position = 0u;

        while (position < pretty_json.size())
        {
            const size_t open = pretty_json.find('{', position);

            if (open == std::string_view::npos)
            {
                break;
            }

            text += pretty_json.substr(position, open - position);
            const size_t first = pretty_json.find_first_not_of(" \r\n", open + 1u);
            const size_t close = pretty_json.find('}', open);
            const bool isQuantity = pretty_json.substr(first).starts_with("\"value\"");

            if (!isQuantity)
            {
                text += '{';
                position = open + 1u;
                continue;
            }

            const std::string_view body = pretty_json.substr(open, close - open + 1u);
            bool pendingSpace = false;

            // neither a number nor the name of a unit contains a space
            for (const char character : body)
            {
                if (character == ' ' || character == '\n' || character == '\r')
                {
                    pendingSpace = true;
                    continue;
                }

                if (pendingSpace)
                {
                    text += ' ';
                    pendingSpace = false;
                }

                text += character;
            }

            position = close + 1u;
        }

        text += pretty_json.substr(position);

        return text;
    }
}
}
