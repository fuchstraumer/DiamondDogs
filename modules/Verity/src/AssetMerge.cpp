#include "verity/AssetMerge.hpp"
#include "AssetJson.hpp"
#include <algorithm>
#include <nlohmann/json.hpp>
#include <set>
#include <string>

namespace vy
{
namespace
{
using Json = nlohmann::json;

// A null pointer means the key is missing on that side.
bool SameValue(const Json* a, const Json* b)
{
    if (a == nullptr || b == nullptr)
    {
        return a == b;
    }
    return *a == *b;
}

std::string JoinPath(const std::string& parent, const std::string& key)
{
    return parent.empty() ? key : parent + "." + key;
}

std::string ToText(const Json* value)
{
    return value == nullptr ? std::string{} : detail::FormatCompactJson(*value);
}

bool Contains(const Json& array, const Json& item)
{
    return std::find(array.begin(), array.end(), item) != array.end();
}

// 3-way set merge. An item stays when both sides keep it, or when a side added it.
Json MergeTagSets(const Json& base, const Json& ours, const Json& theirs)
{
    std::vector<Json> items;
    auto consider = [&](const Json& item)
    {
        const bool in_base = Contains(base, item);
        const bool in_ours = Contains(ours, item);
        const bool in_theirs = Contains(theirs, item);
        if ((in_ours && in_theirs) || !in_base)
        {
            items.push_back(item);
        }
    };
    for (const Json& item : ours)
    {
        consider(item);
    }
    for (const Json& item : theirs)
    {
        consider(item);
    }
    std::sort(items.begin(), items.end());
    items.erase(std::unique(items.begin(), items.end()), items.end());
    return Json(items);
}

// Merges one node. Returns the merged value, or an empty optional-like null pointer result through out_present.
Json MergeNode(const std::string& path,
               const Json* base,
               const Json* ours,
               const Json* theirs,
               bool& out_present,
               std::vector<MergeConflict>& conflicts)
{
    out_present = true;
    if (SameValue(ours, theirs) || SameValue(theirs, base))
    {
        out_present = ours != nullptr;
        return ours != nullptr ? *ours : Json();
    }
    if (SameValue(ours, base))
    {
        out_present = theirs != nullptr;
        return theirs != nullptr ? *theirs : Json();
    }

    if (path == "tags" && ours != nullptr && theirs != nullptr && ours->is_array() && theirs->is_array()
        && base != nullptr && base->is_array())
    {
        return MergeTagSets(*base, *ours, *theirs);
    }

    if (ours != nullptr && theirs != nullptr && ours->is_object() && theirs->is_object()
        && (base == nullptr || base->is_object()))
    {
        std::set<std::string> keys;
        for (const Json* side : { base, ours, theirs })
        {
            if (side == nullptr)
            {
                continue;
            }
            for (auto it = side->begin(); it != side->end(); ++it)
            {
                keys.insert(it.key());
            }
        }
        Json merged = Json::object();
        for (const std::string& key : keys)
        {
            const auto find = [&key](const Json* object) -> const Json*
            {
                if (object == nullptr)
                {
                    return nullptr;
                }
                auto it = object->find(key);
                return it == object->end() ? nullptr : &*it;
            };
            bool present = false;
            Json child = MergeNode(JoinPath(path, key), find(base), find(ours), find(theirs), present, conflicts);
            if (present)
            {
                merged[key] = std::move(child);
            }
        }
        return merged;
    }

    MergeConflict conflict;
    conflict.FieldPath = path;
    conflict.BaseJson = ToText(base);
    conflict.OursJson = ToText(ours);
    conflict.TheirsJson = ToText(theirs);
    conflicts.push_back(std::move(conflict));
    out_present = ours != nullptr;
    return ours != nullptr ? *ours : Json();
}

MergeResult MakeError(VerityCode code, std::string path, std::string message)
{
    MergeResult result;
    result.Status = MergeStatus::Error;
    VerityDiagnostic diagnostic;
    diagnostic.Severity = DiagnosticSeverity::Error;
    diagnostic.Code = code;
    diagnostic.Path = std::move(path);
    diagnostic.Message = std::move(message);
    result.Diagnostics.push_back(std::move(diagnostic));
    return result;
}

const Json* FindKey(const Json& object, const char* key)
{
    auto it = object.find(key);
    return it == object.end() ? nullptr : &*it;
}
} // namespace

MergeResult MergeAssetJson(std::string_view base_json, std::string_view ours_json, std::string_view theirs_json)
{
    const Json base = Json::parse(base_json, nullptr, false);
    const Json ours = Json::parse(ours_json, nullptr, false);
    const Json theirs = Json::parse(theirs_json, nullptr, false);
    if (base.is_discarded() || !base.is_object())
    {
        return MakeError(VerityCode::ParseError, "base", "Base asset is not a valid JSON object.");
    }
    if (ours.is_discarded() || !ours.is_object())
    {
        return MakeError(VerityCode::ParseError, "ours", "Ours asset is not a valid JSON object.");
    }
    if (theirs.is_discarded() || !theirs.is_object())
    {
        return MakeError(VerityCode::ParseError, "theirs", "Theirs asset is not a valid JSON object.");
    }

    for (const char* key : { "id", "type" })
    {
        const Json* b = FindKey(base, key);
        const Json* o = FindKey(ours, key);
        const Json* t = FindKey(theirs, key);
        if (!SameValue(b, o) || !SameValue(b, t))
        {
            return MakeError(VerityCode::MergeIncompatible,
                             key,
                             std::string("The \"") + key + "\" field differs between the three versions.");
        }
    }

    MergeResult result;
    bool present = false;
    const Json merged = MergeNode(std::string{}, &base, &ours, &theirs, present, result.Conflicts);
    result.MergedJson = detail::FormatAssetJson(merged);
    result.Status = result.Conflicts.empty() ? MergeStatus::Clean : MergeStatus::Conflict;
    return result;
}
} // namespace vy
