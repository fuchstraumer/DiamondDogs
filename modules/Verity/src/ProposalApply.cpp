#include "verity/ProposalApply.hpp"
#include "AssetJson.hpp"
#include "containers/DenseHashMap.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetValidator.hpp"
#include "verity/BlobStore.hpp"
#include "verity/TypeRegistry.hpp"
#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace vy
{
namespace
{
using Json = nlohmann::json;

struct PathSegment
{
    bool IsIndex{ false };
    std::string Key;
    int64_t Index{ 0 };
};

void AddError(std::vector<VerityDiagnostic>& diagnostics,
              VerityCode code,
              std::string path,
              std::string message)
{
    VerityDiagnostic diag;
    diag.Severity = DiagnosticSeverity::Error;
    diag.Code = code;
    diag.Path = std::move(path);
    diag.Message = std::move(message);
    diagnostics.push_back(std::move(diag));
}

bool HasErrors(const std::vector<VerityDiagnostic>& diagnostics) noexcept
{
    for (const VerityDiagnostic& diag : diagnostics)
    {
        if (diag.Severity == DiagnosticSeverity::Error)
        {
            return true;
        }
    }

    return false;
}

bool ParsePath(std::string_view path, std::vector<PathSegment>& out_segments, std::string& out_error)
{
    out_segments.clear();

    if (path.empty())
    {
        out_error = "Field path is empty.";
        return false;
    }

    size_t pos = 0;

    while (pos < path.size())
    {
        if (path[pos] == '.')
        {
            if (out_segments.empty())
            {
                out_error = "Field path starts with '.'.";
                return false;
            }

            ++pos;

            if (pos >= path.size() || path[pos] == '.' || path[pos] == '[')
            {
                out_error = "Field path has an empty segment.";
                return false;
            }
        }

        if (path[pos] == '[')
        {
            const size_t closePos = path.find(']', pos + 1);

            if (closePos == std::string_view::npos)
            {
                out_error = "Field path has an unclosed '['.";
                return false;
            }

            const std::string_view indexText = path.substr(pos + 1, closePos - pos - 1);

            if (indexText.empty())
            {
                out_error = "Field path has an empty array index.";
                return false;
            }

            int64_t indexValue = -1;
            const auto parseRes =
                std::from_chars(indexText.data(), indexText.data() + indexText.size(), indexValue);

            if (parseRes.ec != std::errc{} || parseRes.ptr != indexText.data() + indexText.size() ||
                indexValue < 0)
            {
                out_error = "Field path has an invalid array index \"" + std::string{ indexText } + "\".";
                return false;
            }

            PathSegment seg;
            seg.IsIndex = true;
            seg.Index = indexValue;
            out_segments.push_back(std::move(seg));
            pos = closePos + 1;
            continue;
        }

        size_t end = pos;

        while (end < path.size() && path[end] != '.' && path[end] != '[')
        {
            if (path[end] == ']')
            {
                out_error = "Field path has an unmatched ']'.";
                return false;
            }

            ++end;
        }

        if (end == pos)
        {
            out_error = "Field path has an empty key segment.";
            return false;
        }

        PathSegment seg;
        seg.IsIndex = false;
        seg.Key = std::string{ path.substr(pos, end - pos) };
        out_segments.push_back(std::move(seg));
        pos = end;
    }

    return !out_segments.empty();
}

Json* ResolveRootJson(Json& data, ObjectId object_id, bool& out_found)
{
    if (!object_id.IsValid())
    {
        out_found = true;
        return &data;
    }

    out_found = false;

    if (!data.is_object())
    {
        return nullptr;
    }

    const auto objectsIt = data.find("objects");

    if (objectsIt == data.end() || !objectsIt->is_object())
    {
        return nullptr;
    }

    const auto objIt = objectsIt->find(std::to_string(object_id.Value));

    if (objIt == objectsIt->end())
    {
        return nullptr;
    }

    out_found = true;
    return &(*objIt);
}

Json* ResolveParentJson(Json& root,
                        std::span<const PathSegment> segments,
                        bool create_missing_objects,
                        std::string& out_error)
{
    if (segments.empty())
    {
        out_error = "Path has no segments.";
        return nullptr;
    }

    Json* current = &root;

    for (size_t i = 0; i + 1 < segments.size(); ++i)
    {
        const PathSegment& seg = segments[i];

        if (seg.IsIndex)
        {
            if (!current->is_array())
            {
                out_error = "Expected JSON array while traversing path.";
                return nullptr;
            }

            if (seg.Index < 0 || static_cast<size_t>(seg.Index) >= current->size())
            {
                out_error = "Array index " + std::to_string(seg.Index) + " is out of bounds.";
                return nullptr;
            }

            current = &((*current)[static_cast<size_t>(seg.Index)]);
        }
        else
        {
            if (!current->is_object())
            {
                out_error = "Expected JSON object while traversing key \"" + seg.Key + "\".";
                return nullptr;
            }

            const auto it = current->find(seg.Key);

            if (it == current->end())
            {
                if (!create_missing_objects)
                {
                    out_error = "Key \"" + seg.Key + "\" not found.";
                    return nullptr;
                }

                (*current)[seg.Key] = Json::object();
                current = &((*current)[seg.Key]);
            }
            else
            {
                current = &(*it);
            }
        }
    }

    return current;
}

Json* NavigateJson(Json& root, std::span<const PathSegment> segments, std::string& out_error)
{
    Json* parent = ResolveParentJson(root, segments, false, out_error);

    if (parent == nullptr)
    {
        return nullptr;
    }

    const PathSegment& last = segments.back();

    if (last.IsIndex)
    {
        if (!parent->is_array())
        {
            out_error = "Expected JSON array at final path segment.";
            return nullptr;
        }

        if (last.Index < 0 || static_cast<size_t>(last.Index) >= parent->size())
        {
            out_error = "Array index " + std::to_string(last.Index) + " is out of bounds.";
            return nullptr;
        }

        return &((*parent)[static_cast<size_t>(last.Index)]);
    }

    if (!parent->is_object())
    {
        out_error = "Expected JSON object at final path segment \"" + last.Key + "\".";
        return nullptr;
    }

    const auto it = parent->find(last.Key);

    if (it == parent->end())
    {
        out_error = "Key \"" + last.Key + "\" not found.";
        return nullptr;
    }

    return &(*it);
}

bool ParseJsonText(std::string_view text, Json& out_value)
{
    out_value = Json::parse(text.begin(), text.end(), nullptr, false);
    return !out_value.is_discarded();
}

std::string ComputeDiskPath(std::string_view logical_path,
                            std::string_view name,
                            const AssetId& id,
                            std::string_view short_type)
{
    const size_t slashPos = logical_path.rfind('/');
    const std::string_view dir =
        slashPos == std::string_view::npos ? std::string_view{} : logical_path.substr(0, slashPos);
    const std::string_view basePart =
        slashPos == std::string_view::npos ? logical_path : logical_path.substr(slashPos + 1);

    std::string slugSource;

    if (!name.empty())
    {
        slugSource = std::string{ name };
    }
    else if (!basePart.empty())
    {
        const size_t dotPos = basePart.find('.');
        slugSource = std::string{ dotPos == std::string_view::npos ? basePart : basePart.substr(0, dotPos) };
    }
    else
    {
        slugSource = "asset";
    }

    const std::string slug = SanitizeSlug(slugSource);
    const std::string fileName = MakeAssetFileName(slug.empty() ? "asset" : slug, id, short_type);

    if (dir.empty())
    {
        return fileName;
    }

    std::string result;
    result.reserve(dir.size() + 1 + fileName.size());
    result.append(dir);
    result.push_back('/');
    result.append(fileName);
    return result;
}

bool TryParseObjectKey(std::string_view key, uint64_t& out_value) noexcept
{
    if (key.empty())
    {
        return false;
    }

    uint64_t value = 0;
    const auto res = std::from_chars(key.data(), key.data() + key.size(), value);

    if (res.ec != std::errc{} || res.ptr != key.data() + key.size() || value == 0)
    {
        return false;
    }

    out_value = value;
    return true;
}

void TouchRevision(AssetSnapshot& asset,
                   ObjectId object_id,
                   Revision next_revision,
                   const ProposerId& proposer)
{
    asset.AssetRevision = next_revision;
    asset.LastModifiedBy = proposer;

    if (object_id.IsValid())
    {
        asset.ObjectRevisions[object_id] = ObjectRevisionInfo{ next_revision, proposer };
    }
}

struct ApplyContext
{
    const Snapshot& Base;
    const Proposal& Prop;
    Revision NextRevision{};
    const TypeRegistry& Registry;
    ApplyProposalOutput Output;
    std::unique_ptr<Snapshot> NextSnapshot;
    std::vector<std::unique_ptr<AssetSnapshot>> WorkingOwned;
    foundation::DenseHashMap<AssetId, AssetSnapshot*, AssetIdHasher> WorkingById;
    foundation::DenseHashMap<AssetId, Json, AssetIdHasher> WorkingJson;
    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> ReplacedSet;
    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> ModifiedSet;
    foundation::DenseHashMap<AssetId, uint8_t, AssetIdHasher> DeletedSet;

    ApplyContext(const Snapshot& base,
                 const Proposal& prop,
                 Revision next_rev,
                 const TypeRegistry& registry)
        : Base(base)
        , Prop(prop)
        , NextRevision(next_rev)
        , Registry(registry)
        , NextSnapshot(std::make_unique<Snapshot>())
    {
        NextSnapshot->CommitRevision = next_rev;
        NextSnapshot->Assets = base.Assets;
    }

    void RecordReplacedFromBase(const AssetId& id)
    {
        if (ReplacedSet.find(id) != ReplacedSet.end())
        {
            return;
        }

        const AssetSnapshot* baseAsset = Base.Find(id);

        if (baseAsset != nullptr)
        {
            ReplacedSet[id] = 1;
            Output.ReplacedAssets.push_back(baseAsset);
        }
    }

    AssetSnapshot* EnsureMutable(const AssetId& id, std::string_view context_path)
    {
        const auto existingIt = NextSnapshot->Assets.find(id);

        if (existingIt == NextSnapshot->Assets.end() || existingIt->second == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::AssetNotFound,
                     std::string{ context_path },
                     "Asset " + id.ToUuidString() + " was not found.");
            return nullptr;
        }

        if (existingIt->second->Document.ReadOnly)
        {
            AddError(Output.Diagnostics,
                     VerityCode::AssetReadOnly,
                     std::string{ context_path },
                     "Asset " + id.ToUuidString() + " is read-only and cannot be modified.");
            return nullptr;
        }

        const auto workingIt = WorkingById.find(id);

        if (workingIt != WorkingById.end())
        {
            return workingIt->second;
        }

        RecordReplacedFromBase(id);

        auto clone = std::make_unique<AssetSnapshot>(*existingIt->second);
        AssetSnapshot* clonePtr = clone.get();

        Json parsedData;

        if (clonePtr->Document.DataJson.empty())
        {
            parsedData = Json::object();
        }
        else if (!ParseJsonText(clonePtr->Document.DataJson, parsedData) || !parsedData.is_object())
        {
            AddError(Output.Diagnostics,
                     VerityCode::ParseError,
                     clonePtr->DiskPath,
                     "Asset data JSON could not be parsed as an object.");
            return nullptr;
        }

        WorkingOwned.push_back(std::move(clone));
        WorkingById[id] = clonePtr;
        WorkingJson[id] = std::move(parsedData);
        ModifiedSet[id] = 1;
        NextSnapshot->Assets[id] = clonePtr;
        return clonePtr;
    }

    bool ApplySetHeaderField(AssetSnapshot& asset, const OpSetField& op)
    {
        Json parsed;

        if (!ParseJsonText(op.ValueJson, parsed))
        {
            AddError(Output.Diagnostics,
                     VerityCode::ParseError,
                     op.FieldPath,
                     "ValueJson is not valid JSON.");
            return false;
        }

        if (op.FieldPath == "$name")
        {
            if (!parsed.is_string())
            {
                AddError(Output.Diagnostics,
                         VerityCode::InvalidOperation,
                         op.FieldPath,
                         "$name value must be a JSON string.");
                return false;
            }

            const std::string oldJson = MakeStringJson(asset.Document.Header.Name);
            const std::string newName = parsed.get<std::string>();
            const std::string newJson = MakeStringJson(newName);
            asset.Document.Header.Name = newName;
            TouchRevision(asset, ObjectId{ 0 }, NextRevision, Prop.Proposer);

            MutationRecord rec;
            rec.Asset = op.Asset;
            rec.Object = ObjectId{ 0 };
            rec.FieldPath = op.FieldPath;
            rec.OldJson = oldJson;
            rec.NewJson = newJson;
            rec.InverseOp = OpSetField{ op.Asset, ObjectId{ 0 }, op.FieldPath, oldJson };
            Output.Mutations.push_back(std::move(rec));
            return true;
        }

        if (op.FieldPath == "$tags")
        {
            if (!parsed.is_array())
            {
                AddError(Output.Diagnostics,
                         VerityCode::InvalidOperation,
                         op.FieldPath,
                         "$tags value must be a JSON array of strings.");
                return false;
            }

            std::vector<std::string> newTags;
            newTags.reserve(parsed.size());

            for (const Json& elem : parsed)
            {
                if (!elem.is_string())
                {
                    AddError(Output.Diagnostics,
                             VerityCode::InvalidOperation,
                             op.FieldPath,
                             "$tags entries must be JSON strings.");
                    return false;
                }

                newTags.push_back(elem.get<std::string>());
            }

            const std::string oldJson = detail::FormatCompactJson(Json(asset.Document.Header.Tags));
            const std::string newJson = detail::FormatCompactJson(Json(newTags));
            asset.Document.Header.Tags = std::move(newTags);
            TouchRevision(asset, ObjectId{ 0 }, NextRevision, Prop.Proposer);

            MutationRecord rec;
            rec.Asset = op.Asset;
            rec.Object = ObjectId{ 0 };
            rec.FieldPath = op.FieldPath;
            rec.OldJson = oldJson;
            rec.NewJson = newJson;
            rec.InverseOp = OpSetField{ op.Asset, ObjectId{ 0 }, op.FieldPath, oldJson };
            Output.Mutations.push_back(std::move(rec));
            return true;
        }

        if (op.FieldPath == "$sortKey")
        {
            if (!parsed.is_string())
            {
                AddError(Output.Diagnostics,
                         VerityCode::InvalidOperation,
                         op.FieldPath,
                         "$sortKey value must be a JSON string.");
                return false;
            }

            const std::string oldJson = MakeStringJson(asset.Document.Header.SortKey);
            const std::string newSortKey = parsed.get<std::string>();
            const std::string newJson = MakeStringJson(newSortKey);
            asset.Document.Header.SortKey = newSortKey;
            TouchRevision(asset, ObjectId{ 0 }, NextRevision, Prop.Proposer);

            MutationRecord rec;
            rec.Asset = op.Asset;
            rec.Object = ObjectId{ 0 };
            rec.FieldPath = op.FieldPath;
            rec.OldJson = oldJson;
            rec.NewJson = newJson;
            rec.InverseOp = OpSetField{ op.Asset, ObjectId{ 0 }, op.FieldPath, oldJson };
            Output.Mutations.push_back(std::move(rec));
            return true;
        }

        AddError(Output.Diagnostics,
                 VerityCode::PathNotFound,
                 op.FieldPath,
                 "Unknown header field \"" + op.FieldPath + "\".");
        return false;
    }

    bool ApplyOp(const OpSetField& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        if (!op.Object.IsValid() &&
            (op.FieldPath == "$name" || op.FieldPath == "$tags" || op.FieldPath == "$sortKey"))
        {
            return ApplySetHeaderField(*asset, op);
        }

        Json parsed;

        if (!ParseJsonText(op.ValueJson, parsed))
        {
            AddError(Output.Diagnostics,
                     VerityCode::ParseError,
                     op.FieldPath,
                     "ValueJson is not valid JSON.");
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        bool rootFound = false;
        Json* root = ResolveRootJson(data, op.Object, rootFound);

        if (!rootFound || root == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     op.FieldPath,
                     "Object " + std::to_string(op.Object.Value) + " not found.");
            return false;
        }

        std::string navError;
        Json* parent = ResolveParentJson(*root, segments, true, navError);

        if (parent == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        const PathSegment& last = segments.back();
        bool existed = false;
        std::string oldJson;
        const std::string newJson = detail::FormatCompactJson(parsed);

        if (last.IsIndex)
        {
            if (!parent->is_array())
            {
                AddError(Output.Diagnostics,
                         VerityCode::PathNotFound,
                         op.FieldPath,
                         "Target parent is not a JSON array.");
                return false;
            }

            if (last.Index < 0 || static_cast<size_t>(last.Index) >= parent->size())
            {
                AddError(Output.Diagnostics,
                         VerityCode::PathNotFound,
                         op.FieldPath,
                         "Array index " + std::to_string(last.Index) + " is out of bounds.");
                return false;
            }

            existed = true;
            oldJson = detail::FormatCompactJson((*parent)[static_cast<size_t>(last.Index)]);
            (*parent)[static_cast<size_t>(last.Index)] = std::move(parsed);
        }
        else
        {
            if (!parent->is_object())
            {
                AddError(Output.Diagnostics,
                         VerityCode::PathNotFound,
                         op.FieldPath,
                         "Target parent is not a JSON object.");
                return false;
            }

            const auto it = parent->find(last.Key);

            if (it != parent->end())
            {
                existed = true;
                oldJson = detail::FormatCompactJson(*it);
                *it = std::move(parsed);
            }
            else
            {
                (*parent)[last.Key] = std::move(parsed);
            }
        }

        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.NewJson = newJson;

        if (existed)
        {
            rec.InverseOp = OpSetField{ op.Asset, op.Object, op.FieldPath, oldJson };
        }
        else if (!op.Object.IsValid())
        {
            rec.InverseOp = OpResetOverride{ op.Asset, op.FieldPath };
        }
        else
        {
            rec.InverseOp = OpResetOverride{
                op.Asset,
                "objects." + std::to_string(op.Object.Value) + "." + op.FieldPath,
            };
        }

        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpAddObject& op)
    {
        if (!op.Object.IsValid())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.Asset.ToUuidString(),
                     "OpAddObject requires a valid non-zero ObjectId.");
            return false;
        }

        AssetSnapshot* asset = EnsureMutable(op.Asset, op.Asset.ToUuidString());

        if (asset == nullptr)
        {
            return false;
        }

        Json parsed;

        if (!ParseJsonText(op.ObjectJson, parsed))
        {
            AddError(Output.Diagnostics,
                     VerityCode::ParseError,
                     asset->DiskPath,
                     "ObjectJson is not valid JSON.");
            return false;
        }

        Json& data = WorkingJson[op.Asset];

        if (!data.is_object())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     asset->DiskPath,
                     "Asset data is not a JSON object.");
            return false;
        }

        auto objectsIt = data.find("objects");

        if (objectsIt == data.end())
        {
            data["objects"] = Json::object();
            objectsIt = data.find("objects");
        }
        else if (!objectsIt->is_object())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     asset->DiskPath,
                     "Asset data[\"objects\"] is not a JSON object.");
            return false;
        }

        const std::string key = std::to_string(op.Object.Value);

        if (objectsIt->find(key) != objectsIt->end())
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectAlreadyExists,
                     asset->DiskPath,
                     "Object " + key + " already exists.");
            return false;
        }

        const std::string newJson = detail::FormatCompactJson(parsed);
        (*objectsIt)[key] = std::move(parsed);
        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = "objects." + key;
        rec.NewJson = newJson;
        rec.InverseOp = OpRemoveObject{ op.Asset, op.Object };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpRemoveObject& op)
    {
        if (!op.Object.IsValid())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.Asset.ToUuidString(),
                     "OpRemoveObject requires a valid non-zero ObjectId.");
            return false;
        }

        AssetSnapshot* asset = EnsureMutable(op.Asset, op.Asset.ToUuidString());

        if (asset == nullptr)
        {
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        const auto objectsIt = data.find("objects");

        if (objectsIt == data.end() || !objectsIt->is_object())
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     asset->DiskPath,
                     "Object " + std::to_string(op.Object.Value) + " was not found.");
            return false;
        }

        const std::string key = std::to_string(op.Object.Value);
        const auto objIt = objectsIt->find(key);

        if (objIt == objectsIt->end())
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     asset->DiskPath,
                     "Object " + key + " was not found.");
            return false;
        }

        const std::string oldJson = detail::FormatCompactJson(*objIt);
        objectsIt->erase(objIt);

        // Keep ObjectRevisions[Object] as a tombstone so concurrent readers detect Stale.
        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = "objects." + key;
        rec.OldJson = oldJson;
        rec.InverseOp = OpAddObject{ op.Asset, op.Object, oldJson };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpResizeSequence& op)
    {
        if (op.NewSize < 0)
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.FieldPath,
                     "OpResizeSequence NewSize cannot be negative.");
            return false;
        }

        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        bool rootFound = false;
        Json* root = ResolveRootJson(data, op.Object, rootFound);

        if (!rootFound || root == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     op.FieldPath,
                     "Object " + std::to_string(op.Object.Value) + " not found.");
            return false;
        }

        std::string navError;
        Json* target = NavigateJson(*root, segments, navError);

        if (target == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        if (!target->is_array())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.FieldPath,
                     "OpResizeSequence target is not a JSON array.");
            return false;
        }

        const std::string oldJson = detail::FormatCompactJson(*target);
        const size_t targetSize = static_cast<size_t>(op.NewSize);

        while (target->size() < targetSize)
        {
            target->push_back(Json(nullptr));
        }

        while (target->size() > targetSize)
        {
            target->erase(target->end() - 1);
        }

        const std::string newJson = detail::FormatCompactJson(*target);
        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.NewJson = newJson;
        rec.InverseOp = OpSetField{ op.Asset, op.Object, op.FieldPath, oldJson };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpEmplaceOptional& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        Json parsed;

        if (!ParseJsonText(op.ValueJson, parsed))
        {
            AddError(Output.Diagnostics,
                     VerityCode::ParseError,
                     op.FieldPath,
                     "ValueJson is not valid JSON.");
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        bool rootFound = false;
        Json* root = ResolveRootJson(data, op.Object, rootFound);

        if (!rootFound || root == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     op.FieldPath,
                     "Object " + std::to_string(op.Object.Value) + " not found.");
            return false;
        }

        std::string navError;
        Json* parent = ResolveParentJson(*root, segments, true, navError);

        if (parent == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        const PathSegment& last = segments.back();
        bool wasNullOrAbsent = false;
        std::string oldJson;
        const std::string newJson = detail::FormatCompactJson(parsed);

        if (last.IsIndex)
        {
            if (!parent->is_array() || last.Index < 0 || static_cast<size_t>(last.Index) >= parent->size())
            {
                AddError(Output.Diagnostics,
                         VerityCode::PathNotFound,
                         op.FieldPath,
                         "Array index is invalid or out of bounds.");
                return false;
            }

            Json& elem = (*parent)[static_cast<size_t>(last.Index)];
            wasNullOrAbsent = elem.is_null();
            oldJson = detail::FormatCompactJson(elem);
            elem = std::move(parsed);
        }
        else
        {
            if (!parent->is_object())
            {
                AddError(Output.Diagnostics,
                         VerityCode::PathNotFound,
                         op.FieldPath,
                         "Target parent is not a JSON object.");
                return false;
            }

            const auto it = parent->find(last.Key);

            if (it == parent->end())
            {
                wasNullOrAbsent = true;
                (*parent)[last.Key] = std::move(parsed);
            }
            else
            {
                wasNullOrAbsent = it->is_null();
                oldJson = detail::FormatCompactJson(*it);
                *it = std::move(parsed);
            }
        }

        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.NewJson = newJson;

        if (wasNullOrAbsent)
        {
            rec.InverseOp = OpResetOptional{ op.Asset, op.Object, op.FieldPath };
        }
        else
        {
            rec.InverseOp = OpSetField{ op.Asset, op.Object, op.FieldPath, oldJson };
        }

        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpResetOptional& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        bool rootFound = false;
        Json* root = ResolveRootJson(data, op.Object, rootFound);

        if (!rootFound || root == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     op.FieldPath,
                     "Object " + std::to_string(op.Object.Value) + " not found.");
            return false;
        }

        std::string navError;
        Json* target = NavigateJson(*root, segments, navError);

        if (target == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        const std::string oldJson = detail::FormatCompactJson(*target);
        *target = Json(nullptr);
        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.NewJson = "null";
        rec.InverseOp = OpEmplaceOptional{ op.Asset, op.Object, op.FieldPath, oldJson };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpSetVariantIndex& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        bool rootFound = false;
        Json* root = ResolveRootJson(data, op.Object, rootFound);

        if (!rootFound || root == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::ObjectNotFound,
                     op.FieldPath,
                     "Object " + std::to_string(op.Object.Value) + " not found.");
            return false;
        }

        std::string navError;
        Json* target = NavigateJson(*root, segments, navError);

        if (target == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        const std::string oldJson = detail::FormatCompactJson(*target);

        if (!op.ValueJson.empty())
        {
            Json parsed;

            if (!ParseJsonText(op.ValueJson, parsed))
            {
                AddError(Output.Diagnostics,
                         VerityCode::ParseError,
                         op.FieldPath,
                         "ValueJson is not valid JSON.");
                return false;
            }

            if (target->is_object() && target->contains("$type"))
            {
                if (parsed.is_object() && parsed.contains("$type"))
                {
                    *target = std::move(parsed);
                }
                else if (parsed.is_object())
                {
                    parsed["$type"] = (*target)["$type"];
                    *target = std::move(parsed);
                }
                else
                {
                    Json updated = Json::object();
                    updated["$type"] = (*target)["$type"];
                    updated["value"] = std::move(parsed);
                    *target = std::move(updated);
                }
            }
            else if (target->is_object() && target->contains("index") &&
                     !(parsed.is_object() && parsed.contains("index")))
            {
                (*target)["index"] = op.VariantIndex;
                (*target)["value"] = std::move(parsed);
            }
            else
            {
                *target = std::move(parsed);
            }
        }
        else if (target->is_object() && target->contains("$type"))
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.FieldPath,
                     "OpSetVariantIndex on a \"$type\" variant requires ValueJson.");
            return false;
        }
        else if (target->is_object() && target->contains("index"))
        {
            (*target)["index"] = op.VariantIndex;
        }
        else
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.FieldPath,
                     "OpSetVariantIndex requires ValueJson or a variant object with an \"index\" field.");
            return false;
        }

        const std::string newJson = detail::FormatCompactJson(*target);
        TouchRevision(*asset, op.Object, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = op.Object;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.NewJson = newJson;
        rec.InverseOp = OpSetField{ op.Asset, op.Object, op.FieldPath, oldJson };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpCreateAsset& op)
    {
        if (!op.Asset.IsValid())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.LogicalPath,
                     "OpCreateAsset requires a valid AssetId.");
            return false;
        }

        if (NextSnapshot->Assets.find(op.Asset) != NextSnapshot->Assets.end())
        {
            AddError(Output.Diagnostics,
                     VerityCode::AssetAlreadyExists,
                     op.LogicalPath,
                     "Asset " + op.Asset.ToUuidString() + " already exists.");
            return false;
        }

        const RegisteredType* registered = Registry.FindByName(op.Type);

        if (registered == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::UnknownAssetType,
                     op.LogicalPath,
                     "Unknown asset type \"" + op.Type + "\".");
            return false;
        }

        Json data = Json::object();

        if (!op.InitialDataJson.empty())
        {
            if (!ParseJsonText(op.InitialDataJson, data) || !data.is_object())
            {
                AddError(Output.Diagnostics,
                         VerityCode::ParseError,
                         op.LogicalPath,
                         "InitialDataJson must be a valid JSON object.");
                return false;
            }
        }

        auto created = std::make_unique<AssetSnapshot>();
        created->Document.Header.FormatVersion = 1;
        created->Document.Header.Type = op.Type;
        created->Document.Header.SchemaVersion = registered->SchemaVersion;
        created->Document.Header.Id = op.Asset;
        created->Document.Header.Name = op.Name;
        created->Document.Header.Tags = op.Tags;
        created->Document.Header.Prototype = op.Prototype;
        created->Document.Header.ContainerId = op.ContainerId;
        created->Document.Header.SortKey = op.SortKey;
        created->Document.Links = op.Links;
        created->Document.DataJson = detail::FormatCompactJson(data);
        created->LogicalPath = op.LogicalPath;
        created->DiskPath = ComputeDiskPath(op.LogicalPath, op.Name, op.Asset, registered->ShortType);
        created->AssetRevision = NextRevision;
        created->LastModifiedBy = Prop.Proposer;

        const auto objectsIt = data.find("objects");

        if (objectsIt != data.end() && objectsIt->is_object())
        {
            for (auto it = objectsIt->begin(); it != objectsIt->end(); ++it)
            {
                uint64_t objectNum = 0;

                if (TryParseObjectKey(it.key(), objectNum))
                {
                    created->ObjectRevisions[ObjectId{ objectNum }] =
                        ObjectRevisionInfo{ NextRevision, Prop.Proposer };
                }
            }
        }

        const std::string newJson = created->Document.DataJson;
        AssetSnapshot* createdPtr = created.get();
        WorkingOwned.push_back(std::move(created));
        WorkingById[op.Asset] = createdPtr;
        WorkingJson[op.Asset] = std::move(data);
        NextSnapshot->Assets[op.Asset] = createdPtr;
        ModifiedSet[op.Asset] = 1;
        DeletedSet.erase(op.Asset);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = ObjectId{ 0 };
        rec.NewJson = newJson;
        rec.InverseOp = OpDeleteAsset{ op.Asset };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpDeleteAsset& op)
    {
        const auto existingIt = NextSnapshot->Assets.find(op.Asset);

        if (existingIt == NextSnapshot->Assets.end() || existingIt->second == nullptr)
        {
            AddError(Output.Diagnostics,
                     VerityCode::AssetNotFound,
                     op.Asset.ToUuidString(),
                     "Asset " + op.Asset.ToUuidString() + " was not found.");
            return false;
        }

        const AssetSnapshot* current = existingIt->second;

        if (current->Document.ReadOnly)
        {
            AddError(Output.Diagnostics,
                     VerityCode::AssetReadOnly,
                     current->DiskPath,
                     "Asset " + op.Asset.ToUuidString() + " is read-only and cannot be deleted.");
            return false;
        }

        std::string currentDataJson = current->Document.DataJson;
        const auto jsonIt = WorkingJson.find(op.Asset);

        if (jsonIt != WorkingJson.end())
        {
            currentDataJson = detail::FormatCompactJson(jsonIt->second);
        }

        OpCreateAsset inverseCreate;
        inverseCreate.Asset = current->Document.Header.Id;
        inverseCreate.Type = current->Document.Header.Type;
        inverseCreate.LogicalPath = current->LogicalPath;
        inverseCreate.Name = current->Document.Header.Name;
        inverseCreate.InitialDataJson = currentDataJson;
        inverseCreate.Tags = current->Document.Header.Tags;
        inverseCreate.Prototype = current->Document.Header.Prototype;
        inverseCreate.ContainerId = current->Document.Header.ContainerId;
        inverseCreate.SortKey = current->Document.Header.SortKey;
        inverseCreate.Links = current->Document.Links;

        RecordReplacedFromBase(op.Asset);

        NextSnapshot->Assets.erase(op.Asset);
        WorkingById.erase(op.Asset);
        WorkingJson.erase(op.Asset);
        ModifiedSet.erase(op.Asset);
        DeletedSet[op.Asset] = 1;

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = ObjectId{ 0 };
        rec.OldJson = currentDataJson;
        rec.InverseOp = std::move(inverseCreate);
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpMoveAsset& op)
    {
        if (op.NewLogicalPath.empty())
        {
            AddError(Output.Diagnostics,
                     VerityCode::InvalidOperation,
                     op.Asset.ToUuidString(),
                     "OpMoveAsset requires a non-empty NewLogicalPath.");
            return false;
        }

        AssetSnapshot* asset = EnsureMutable(op.Asset, op.NewLogicalPath);

        if (asset == nullptr)
        {
            return false;
        }

        const std::string oldLogicalPath = asset->LogicalPath;
        const RegisteredType* registered = Registry.FindByName(asset->Document.Header.Type);
        const std::string_view shortType =
            registered != nullptr ? std::string_view{ registered->ShortType } : std::string_view{ "asset" };

        asset->LogicalPath = op.NewLogicalPath;
        asset->DiskPath = ComputeDiskPath(op.NewLogicalPath, asset->Document.Header.Name, op.Asset, shortType);
        TouchRevision(*asset, ObjectId{ 0 }, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = ObjectId{ 0 };
        rec.FieldPath = "$logicalPath";
        rec.OldJson = MakeStringJson(oldLogicalPath);
        rec.NewJson = MakeStringJson(op.NewLogicalPath);
        rec.InverseOp = OpMoveAsset{ op.Asset, oldLogicalPath };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpSetPrototype& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.Asset.ToUuidString());

        if (asset == nullptr)
        {
            return false;
        }

        const std::optional<AssetId> oldPrototype = asset->Document.Header.Prototype;
        asset->Document.Header.Prototype = op.Prototype;
        TouchRevision(*asset, ObjectId{ 0 }, NextRevision, Prop.Proposer);

        const std::string oldJson =
            oldPrototype.has_value() ? MakeStringJson(oldPrototype->ToUuidString()) : std::string{ "null" };
        const std::string newJson =
            op.Prototype.has_value() ? MakeStringJson(op.Prototype->ToUuidString()) : std::string{ "null" };

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = ObjectId{ 0 };
        rec.FieldPath = "$prototype";
        rec.OldJson = oldJson;
        rec.NewJson = newJson;
        rec.InverseOp = OpSetPrototype{ op.Asset, oldPrototype };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    bool ApplyOp(const OpResetOverride& op)
    {
        AssetSnapshot* asset = EnsureMutable(op.Asset, op.FieldPath);

        if (asset == nullptr)
        {
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(op.FieldPath, segments, parseError))
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(parseError));
            return false;
        }

        Json& data = WorkingJson[op.Asset];
        std::string navError;
        Json* parent = ResolveParentJson(data, segments, false, navError);

        if (parent == nullptr)
        {
            AddError(Output.Diagnostics, VerityCode::PathNotFound, op.FieldPath, std::move(navError));
            return false;
        }

        const PathSegment& last = segments.back();

        if (last.IsIndex || !parent->is_object())
        {
            AddError(Output.Diagnostics,
                     VerityCode::PathNotFound,
                     op.FieldPath,
                     "OpResetOverride target must be a key in a JSON object.");
            return false;
        }

        const auto it = parent->find(last.Key);

        if (it == parent->end())
        {
            AddError(Output.Diagnostics,
                     VerityCode::PathNotFound,
                     op.FieldPath,
                     "Key \"" + last.Key + "\" not found.");
            return false;
        }

        const std::string oldJson = detail::FormatCompactJson(*it);
        parent->erase(it);

        ObjectId touchedObject{ 0 };

        if (segments.size() >= 2 && !segments[0].IsIndex && segments[0].Key == "objects" && !segments[1].IsIndex)
        {
            uint64_t objectNum = 0;

            if (TryParseObjectKey(segments[1].Key, objectNum))
            {
                touchedObject = ObjectId{ objectNum };
            }
        }

        TouchRevision(*asset, touchedObject, NextRevision, Prop.Proposer);

        MutationRecord rec;
        rec.Asset = op.Asset;
        rec.Object = touchedObject;
        rec.FieldPath = op.FieldPath;
        rec.OldJson = oldJson;
        rec.InverseOp = OpSetField{ op.Asset, ObjectId{ 0 }, op.FieldPath, oldJson };
        Output.Mutations.push_back(std::move(rec));
        return true;
    }

    void CanonicalizeAndValidateAsset(AssetSnapshot& asset)
    {
        const auto jsonIt = WorkingJson.find(asset.Document.Header.Id);

        if (jsonIt != WorkingJson.end())
        {
            asset.Document.DataJson = detail::FormatCompactJson(jsonIt->second);
        }

        AssetWriteResult writeResult = WriteAssetDocument(asset.Document);

        if (!writeResult.Succeeded())
        {
            for (VerityDiagnostic& diag : writeResult.Diagnostics)
            {
                Output.Diagnostics.push_back(std::move(diag));
            }

            if (!HasErrors(writeResult.Diagnostics))
            {
                AddError(Output.Diagnostics,
                         writeResult.Code,
                         asset.DiskPath,
                         "Failed to canonicalize asset document.");
            }

            return;
        }

        AssetReadResult readResult = ReadAssetDocument(writeResult.JsonText, Registry);

        if (!readResult.Succeeded())
        {
            for (VerityDiagnostic& diag : readResult.Diagnostics)
            {
                Output.Diagnostics.push_back(std::move(diag));
            }

            if (!HasErrors(readResult.Diagnostics))
            {
                AddError(Output.Diagnostics,
                         readResult.Code,
                         asset.DiskPath,
                         "Failed to re-read canonicalized asset document.");
            }

            return;
        }

        asset.CanonicalJson = std::move(writeResult.JsonText);
        asset.ContentHash = HashCanonicalJson(asset.CanonicalJson);
        asset.Document.DataJson = std::move(readResult.Document.DataJson);
        asset.Refs = std::move(readResult.Refs);
        asset.Blobs = std::move(readResult.Blobs);

        const RegisteredType* registered = Registry.FindByName(asset.Document.Header.Type);

        if (registered != nullptr && registered->TypeInfo != nullptr && registered->CreateValue != nullptr &&
            registered->DestroyValue != nullptr)
        {
            void* tempValue = registered->CreateValue();
            std::vector<AssetRefRecord> decodeRefs;
            std::vector<BlobRef> decodeBlobs;
            const VerityCode decodeCode = DecodeTypedDataErased(*registered->TypeInfo,
                                                                tempValue,
                                                                asset.Document.DataJson,
                                                                decodeRefs,
                                                                decodeBlobs,
                                                                Output.Diagnostics);

            if (decodeCode == VerityCode::Success)
            {
                ValidateRegisteredValue(*registered, tempValue, Output.Diagnostics);
            }

            registered->DestroyValue(tempValue);
        }
    }

    bool PatchRepairedRef(AssetSnapshot& asset, const AssetRefRecord& ref)
    {
        if (ref.IsLink && ref.FieldPath.starts_with("links."))
        {
            const std::string_view key = std::string_view{ ref.FieldPath }.substr(6);

            for (AssetLinkEntry& link : asset.Document.Links)
            {
                if (link.Key == key)
                {
                    link.Id = ref.TargetId;
                    return true;
                }
            }

            return false;
        }

        const auto jsonIt = WorkingJson.find(asset.Document.Header.Id);

        if (jsonIt == WorkingJson.end())
        {
            return false;
        }

        std::vector<PathSegment> segments;
        std::string parseError;

        if (!ParsePath(ref.FieldPath, segments, parseError))
        {
            return false;
        }

        std::string navError;
        Json* target = NavigateJson(jsonIt->second, segments, navError);

        if (target == nullptr || !target->is_object())
        {
            return false;
        }

        if (target->contains("ref") && (*target)["ref"].is_object())
        {
            (*target)["ref"]["id"] = ref.TargetId.ToUuidString();
        }
        else if (target->contains("link") && (*target)["link"].is_object())
        {
            (*target)["link"]["id"] = ref.TargetId.ToUuidString();
        }
        else
        {
            (*target)["id"] = ref.TargetId.ToUuidString();
        }

        return true;
    }

    ApplyProposalOutput FinalizeFailure()
    {
        Output.Succeeded = false;
        Output.NextSnapshot.reset();
        Output.ReplacedAssets.clear();
        Output.ModifiedAssets.clear();
        Output.DeletedAssets.clear();
        Output.Mutations.clear();
        return std::move(Output);
    }

    ApplyProposalOutput FinalizeSuccess()
    {
        // Only release working AssetSnapshot pointers that remain live in NextSnapshot->Assets.
        // Any created-then-deleted asset stays owned by WorkingOwned and is freed on return.
        for (std::unique_ptr<AssetSnapshot>& owned : WorkingOwned)
        {
            const AssetId& id = owned->Document.Header.Id;
            const auto liveIt = NextSnapshot->Assets.find(id);

            if (liveIt != NextSnapshot->Assets.end() && liveIt->second == owned.get())
            {
                (void)owned.release();
            }
        }

        Output.ModifiedAssets.reserve(ModifiedSet.size());

        for (const auto& [id, _] : ModifiedSet)
        {
            Output.ModifiedAssets.push_back(id);
        }

        std::sort(Output.ModifiedAssets.begin(), Output.ModifiedAssets.end());

        Output.DeletedAssets.reserve(DeletedSet.size());

        for (const auto& [id, _] : DeletedSet)
        {
            Output.DeletedAssets.push_back(id);
        }

        std::sort(Output.DeletedAssets.begin(), Output.DeletedAssets.end());

        Output.NextSnapshot = std::move(NextSnapshot);
        Output.Succeeded = true;
        return std::move(Output);
    }
};
} // namespace

ApplyProposalOutput ApplyAndValidateProposal(const Snapshot& base,
                                             const Proposal& proposal,
                                             Revision next_revision,
                                             const TypeRegistry& registry,
                                             const BlobStore* blob_store)
{
    ApplyContext ctx{ base, proposal, next_revision, registry };

    for (const ProposalOp& op : proposal.Ops)
    {
        const bool ok = std::visit([&ctx](const auto& concrete) { return ctx.ApplyOp(concrete); }, op);

        if (!ok)
        {
            return ctx.FinalizeFailure();
        }
    }

    // Step 1: canonicalize, refresh Refs/Blobs/ContentHash, and run typed validators on modified/created assets.
    for (const auto& [id, _] : ctx.ModifiedSet)
    {
        const auto workingIt = ctx.WorkingById.find(id);

        if (workingIt != ctx.WorkingById.end() && workingIt->second != nullptr)
        {
            ctx.CanonicalizeAndValidateAsset(*workingIt->second);
        }
    }

    if (HasErrors(ctx.Output.Diagnostics))
    {
        return ctx.FinalizeFailure();
    }

    // Step 2: run whole-project validation on the full resulting snapshot.
    const std::vector<const AssetSnapshot*> sortedAssets = ctx.NextSnapshot->ListSortedById();
    std::vector<ProjectAssetEntry> entries;
    entries.reserve(sortedAssets.size());

    for (const AssetSnapshot* asset : sortedAssets)
    {
        ProjectAssetEntry entry;
        entry.LogicalPath = asset->LogicalPath;
        entry.DiskPath = asset->DiskPath;
        entry.Document = asset->Document;
        entry.Refs = asset->Refs;
        entry.Blobs = asset->Blobs;
        entries.push_back(std::move(entry));
    }

    ValidationResult projectValidation = ValidateProject(entries, registry, blob_store);

    for (VerityDiagnostic& diag : projectValidation.Diagnostics)
    {
        ctx.Output.Diagnostics.push_back(std::move(diag));
    }

    // Step 3: patch resolved path-only refs back into modified assets and re-canonicalize.
    for (const ProjectAssetEntry& entry : entries)
    {
        const AssetId& id = entry.Document.Header.Id;

        if (ctx.ModifiedSet.find(id) == ctx.ModifiedSet.end())
        {
            continue;
        }

        const auto workingIt = ctx.WorkingById.find(id);

        if (workingIt == ctx.WorkingById.end() || workingIt->second == nullptr)
        {
            continue;
        }

        bool patched = false;

        for (const AssetRefRecord& ref : entry.Refs)
        {
            if (ref.WasPathOnly && ref.TargetId.IsValid())
            {
                if (ctx.PatchRepairedRef(*workingIt->second, ref))
                {
                    patched = true;
                }
            }
        }

        if (patched)
        {
            AssetSnapshot& asset = *workingIt->second;
            const auto jsonIt = ctx.WorkingJson.find(id);

            if (jsonIt != ctx.WorkingJson.end())
            {
                asset.Document.DataJson = detail::FormatCompactJson(jsonIt->second);
            }

            AssetWriteResult writeResult = WriteAssetDocument(asset.Document);

            if (writeResult.Succeeded())
            {
                AssetReadResult readResult = ReadAssetDocument(writeResult.JsonText, registry);

                if (readResult.Succeeded())
                {
                    asset.CanonicalJson = std::move(writeResult.JsonText);
                    asset.ContentHash = HashCanonicalJson(asset.CanonicalJson);
                    asset.Document.DataJson = std::move(readResult.Document.DataJson);
                    asset.Refs = std::move(readResult.Refs);
                    asset.Blobs = std::move(readResult.Blobs);
                }
            }
        }
    }

    if (HasErrors(ctx.Output.Diagnostics))
    {
        return ctx.FinalizeFailure();
    }

    return ctx.FinalizeSuccess();
}
} // namespace vy
