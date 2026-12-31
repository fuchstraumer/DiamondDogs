#pragma once
#ifndef DIAMOND_DOGS_VERITY_REF_JSON_HPP
#define DIAMOND_DOGS_VERITY_REF_JSON_HPP
#include "verity/AssetFile.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Private to the verity module. Do not include from a public header.
namespace vy::detail
{
inline void AddDiagnostic(std::vector<VerityDiagnostic>& diagnostics,
                          DiagnosticSeverity severity,
                          VerityCode code,
                          std::string path,
                          std::string message)
{
    diagnostics.push_back(VerityDiagnostic
    {
        .Severity = severity,
        .Code = code,
        .Path = std::move(path),
        .Message = std::move(message),
    });
}

[[nodiscard]] inline std::string ChildPath(const std::string& parent, std::string_view name)
{
    return parent.empty() ? std::string{ name } : parent + "." + std::string{ name };
}

[[nodiscard]] inline std::string IndexPath(const std::string& parent, int64_t index)
{
    return parent + "[" + std::to_string(index) + "]";
}

[[nodiscard]] inline const nlohmann::json* FindMember(const nlohmann::json& object, const char* key)
{
    const auto found = object.find(key);
    return found != object.end() ? &found.value() : nullptr;
}

[[nodiscard]] inline bool ParseRefRecord(const nlohmann::json& body,
                                         bool is_link,
                                         const std::string& path,
                                         AssetRefRecord& out_record,
                                         std::vector<VerityDiagnostic>& diagnostics)
{
    out_record = AssetRefRecord{};
    out_record.FieldPath = path;
    out_record.IsLink = is_link;

    if (const nlohmann::json* id = FindMember(body, "id"))
    {
        if (!id->is_string())
        {
            AddDiagnostic(diagnostics,
                          DiagnosticSeverity::Error,
                          VerityCode::ParseError,
                          path,
                          "A reference id must be a 36-character UUID string.");
            return false;
        }

        const std::optional<AssetId> parsed = ParseAssetId(id->get_ref<const std::string&>());

        if (!parsed.has_value())
        {
            AddDiagnostic(diagnostics,
                          DiagnosticSeverity::Error,
                          VerityCode::ParseError,
                          path,
                          "A reference id must be a 36-character UUID string.");
            return false;
        }

        out_record.TargetId = *parsed;
    }

    if (const nlohmann::json* hint = FindMember(body, "path"))
    {
        if (hint->is_string())
        {
            out_record.PathHint = hint->get_ref<const std::string&>();
        }
    }

    if (const nlohmann::json* object = FindMember(body, "object"))
    {
        if (object->is_number_unsigned())
        {
            out_record.TargetObject = ObjectId{ object->get<uint64_t>() };
        }
    }

    out_record.WasPathOnly = !out_record.TargetId.IsValid() && !out_record.PathHint.empty();
    return true;
}

[[nodiscard]] inline std::optional<BlobRef> ParseBlobRecord(const nlohmann::json& body,
                                                            const std::string& path,
                                                            std::vector<VerityDiagnostic>& diagnostics)
{
    const nlohmann::json* digest = FindMember(body, "digest");
    const nlohmann::json* size = FindMember(body, "size");

    if (digest == nullptr && size == nullptr)
    {
        return std::nullopt;
    }

    if (digest == nullptr || !digest->is_string() || size == nullptr || !size->is_number_integer())
    {
        AddDiagnostic(diagnostics,
                      DiagnosticSeverity::Error,
                      VerityCode::ParseError,
                      path,
                      "A blob reference must contain string \"digest\" and integer \"size\".");
        return std::nullopt;
    }

    const std::optional<BlobDigest> parsed = ParseBlobDigest(digest->get_ref<const std::string&>());

    if (!parsed.has_value())
    {
        AddDiagnostic(diagnostics,
                      DiagnosticSeverity::Error,
                      VerityCode::ParseError,
                      path,
                      "A blob digest must be 64 hexadecimal characters.");
        return std::nullopt;
    }

    return BlobRef{ *parsed, size->get<int64_t>() };
}
} // namespace vy::detail

#endif // !DIAMOND_DOGS_VERITY_REF_JSON_HPP
