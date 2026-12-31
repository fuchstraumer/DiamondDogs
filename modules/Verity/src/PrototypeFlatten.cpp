#include "verity/PrototypeFlatten.hpp"
#include "AssetJson.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    using Json = nlohmann::json;
    using foundation::reflect::FieldInfo;
    using foundation::reflect::TypeInfo;
    using foundation::reflect::TypeKind;

    constexpr std::string_view k_RefPrefix{ "vy.Ref<" };
    constexpr std::string_view k_LinkPrefix{ "vy.Link<" };
    constexpr std::string_view k_TypeMember{ "$type" };

    enum class ObjectMapStage : uint8_t
    {
        None = 0,
        ObjectsMap,
        ObjectEntry,
    };

    struct StripContext
    {
        const vy::Snapshot& SnapshotRef;
        std::span<const std::string> NonCookObjectFields;
        std::vector<vy::ExtractedRefEdge>& Refs;
        std::vector<vy::ExtractedBlobEdge>& Blobs;
        std::vector<vy::VerityDiagnostic>& Diagnostics;
        vy::VerityCode Code{ vy::VerityCode::Success };
    };

    void AddError(std::vector<vy::VerityDiagnostic>& diagnostics,
                  vy::VerityCode code,
                  std::string path,
                  std::string message);

    void FailStrip(StripContext& context, vy::VerityCode code, std::string path, std::string message);

    [[nodiscard]] bool StartsWith(std::string_view text, std::string_view prefix) noexcept;

    [[nodiscard]] bool IsSpecialVerityStruct(std::string_view type_name) noexcept;

    [[nodiscard]] std::string ExpectedTypeOf(std::string_view type_name);

    [[nodiscard]] std::string ChildPath(const std::string& parent, std::string_view name);

    [[nodiscard]] std::string IndexPath(const std::string& parent, int64_t index);

    [[nodiscard]] const Json* FindMember(const Json& object, const char* key);

    [[nodiscard]] bool IsAtomicTaggedObject(const Json& object) noexcept;

    [[nodiscard]] const std::string* GetVariantTypeName(const Json& object);

    void MergeJsonValues(Json& base, const Json& overlay);

    [[nodiscard]] const TypeInfo* FindVariantAlternative(const TypeInfo& variant_type,
                                                         std::string_view type_name);

    void CollectEffectiveEdges(const Json& json,
                               const TypeInfo* type,
                               const std::string& path,
                               std::vector<vy::AssetRefRecord>& out_refs,
                               std::vector<vy::BlobRef>& out_blobs,
                               std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] bool ParseRefRecord(const Json& body,
                                      bool is_link,
                                      std::string_view expected_type,
                                      const std::string& path,
                                      vy::AssetRefRecord& out_record,
                                      std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] std::optional<vy::BlobRef> ParseBlobRecord(const Json& body,
                                                             const std::string& path,
                                                             std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] bool IsNonCookObjectField(std::span<const std::string> fields,
                                            std::string_view key) noexcept;

    [[nodiscard]] bool StripJsonNode(const Json& input,
                                     const TypeInfo* type,
                                     const std::string& path,
                                     ObjectMapStage stage,
                                     Json& out_value,
                                     StripContext& context);
} // namespace

namespace vy
{
void PreviewOverlay::SetDataJson(const AssetId& asset_id, std::string data_json)
{
    auto existing = patches.find(asset_id);

    if (existing != patches.end())
    {
        existing->second = std::move(data_json);
        return;
    }

    patches.emplace(asset_id, std::move(data_json));
}

void PreviewOverlay::ClearAsset(const AssetId& asset_id)
{
    patches.erase(asset_id);
}

void PreviewOverlay::ClearAll()
{
    patches.clear();
}

const std::string* PreviewOverlay::FindDataJson(const AssetId& asset_id) const noexcept
{
    const auto found = patches.find(asset_id);
    return found != patches.end() ? &found->second : nullptr;
}

bool PreviewOverlay::Empty() const noexcept
{
    return patches.empty();
}

bool FlattenedAssetResult::Succeeded() const noexcept
{
    return Code == VerityCode::Success;
}

bool CookAssetPayload::Succeeded() const noexcept
{
    return Code == VerityCode::Success;
}

FlattenedAssetResult FlattenAsset(const Snapshot& snapshot,
                                  const AssetId& asset_id,
                                  const TypeRegistry& registry)
{
    return FlattenAsset(snapshot, asset_id, registry, nullptr);
}

FlattenedAssetResult FlattenAsset(const Snapshot& snapshot,
                                  const AssetId& asset_id,
                                  const TypeRegistry& registry,
                                  const PreviewOverlay* overlay)
{
    FlattenedAssetResult result{};
    const AssetSnapshot* rootAsset = snapshot.Find(asset_id);

    if (rootAsset == nullptr)
    {
        result.Code = VerityCode::AssetNotFound;
        AddError(result.Diagnostics,
                 VerityCode::AssetNotFound,
                 asset_id.ToUuidString(),
                 "Asset was not found in snapshot.");

        return result;
    }

    result.Type = rootAsset->Document.Header.Type;

    const RegisteredType* registered = registry.FindByName(result.Type);

    if (rootAsset->Document.Header.Prototype.has_value() &&
        rootAsset->Document.Header.Prototype->IsValid() &&
        registered != nullptr && !registered->AllowPrototype)
    {
        result.Code = VerityCode::PrototypeNotAllowed;
        AddError(result.Diagnostics,
                 VerityCode::PrototypeNotAllowed,
                 asset_id.ToUuidString(),
                 "Asset type \"" + result.Type + "\" does not allow prototypes.");

        return result;
    }

    std::vector<const AssetSnapshot*> chain;
    std::vector<AssetId> visited;
    const AssetSnapshot* current = rootAsset;

    chain.push_back(current);
    visited.push_back(asset_id);

    while (current->Document.Header.Prototype.has_value() &&
           current->Document.Header.Prototype->IsValid())
    {
        const AssetId protoId = *current->Document.Header.Prototype;

        // Use any_of instead of ranges::find to avoid MSVC STL 14.52 _Find_vectorized static_assert on 16-byte AssetId.
        const bool alreadyVisited = std::ranges::any_of(visited, [&protoId](const AssetId& id)
        {
            return id == protoId;
        });

        if (alreadyVisited)
        {
            result.Code = VerityCode::PrototypeCycle;
            AddError(result.Diagnostics,
                     VerityCode::PrototypeCycle,
                     protoId.ToUuidString(),
                     "Prototype chain contains a cycle.");

            return result;
        }

        const AssetSnapshot* protoAsset = snapshot.Find(protoId);

        if (protoAsset == nullptr)
        {
            result.Code = VerityCode::MissingRefTarget;
            AddError(result.Diagnostics,
                     VerityCode::MissingRefTarget,
                     protoId.ToUuidString(),
                     "Prototype asset was not found in snapshot.");

            return result;
        }

        if (protoAsset->Document.Header.Type != result.Type)
        {
            result.Code = VerityCode::RefTypeMismatch;
            AddError(result.Diagnostics,
                     VerityCode::RefTypeMismatch,
                     protoId.ToUuidString(),
                     "Prototype asset type \"" + protoAsset->Document.Header.Type +
                         "\" does not match child asset type \"" + result.Type + "\".");

            return result;
        }

        visited.push_back(protoId);
        chain.push_back(protoAsset);
        current = protoAsset;
    }

    Json merged = Json::object();

    for (int32_t index = static_cast<int32_t>(chain.size()) - 1; index >= 0; --index)
    {
        const AssetSnapshot* entry = chain[static_cast<size_t>(index)];
        const std::string& dataText = entry->Document.DataJson;

        if (!dataText.empty())
        {
            const Json parsed = Json::parse(dataText.begin(), dataText.end(), nullptr, false);

            if (parsed.is_discarded() || !parsed.is_object())
            {
                result.Code = VerityCode::ParseError;
                AddError(result.Diagnostics,
                         VerityCode::ParseError,
                         entry->Document.Header.Id.ToUuidString(),
                         "Asset data JSON could not be parsed as an object.");

                return result;
            }

            MergeJsonValues(merged, parsed);
        }

        if (overlay != nullptr)
        {
            const std::string* patch = overlay->FindDataJson(entry->Document.Header.Id);

            if (patch != nullptr && !patch->empty())
            {
                const Json parsedPatch = Json::parse(patch->begin(), patch->end(), nullptr, false);

                if (parsedPatch.is_discarded() || !parsedPatch.is_object())
                {
                    result.Code = VerityCode::ParseError;
                    AddError(result.Diagnostics,
                             VerityCode::ParseError,
                             entry->Document.Header.Id.ToUuidString(),
                             "Preview overlay JSON could not be parsed as an object.");

                    return result;
                }

                MergeJsonValues(merged, parsedPatch);
            }
        }
    }

    const TypeInfo* rootType = registered != nullptr ? registered->TypeInfo : nullptr;

    CollectEffectiveEdges(merged, rootType, std::string{}, result.EffectiveRefs, result.EffectiveBlobs,
                          result.Diagnostics);

    std::ranges::sort(result.EffectiveRefs, [](const AssetRefRecord& left, const AssetRefRecord& right)
    {
        return left.FieldPath < right.FieldPath;
    });

    result.FlattenedDataJson = detail::FormatCompactJson(merged);
    result.Code = VerityCode::Success;

    for (const VerityDiagnostic& diagnostic : result.Diagnostics)
    {
        if (diagnostic.Severity == DiagnosticSeverity::Error)
        {
            result.Code = diagnostic.Code;
            break;
        }
    }

    return result;
}

CookAssetPayload PrepareAssetForCook(const Snapshot& snapshot,
                                     const AssetId& asset_id,
                                     const TypeRegistry& registry)
{
    return PrepareAssetForCook(snapshot, asset_id, registry, nullptr);
}

CookAssetPayload PrepareAssetForCook(const Snapshot& snapshot,
                                     const AssetId& asset_id,
                                     const TypeRegistry& registry,
                                     const PreviewOverlay* overlay)
{
    CookAssetPayload result{};
    FlattenedAssetResult flattened = FlattenAsset(snapshot, asset_id, registry, overlay);

    if (!flattened.Succeeded())
    {
        result.Code = flattened.Code;
        result.Type = std::move(flattened.Type);
        result.Diagnostics = std::move(flattened.Diagnostics);

        return result;
    }

    result.Type = std::move(flattened.Type);

    const Json flattenedJson = Json::parse(flattened.FlattenedDataJson.begin(),
                                           flattened.FlattenedDataJson.end(),
                                           nullptr,
                                           false);

    if (flattenedJson.is_discarded() || !flattenedJson.is_object())
    {
        result.Code = VerityCode::ParseError;
        AddError(result.Diagnostics,
                 VerityCode::ParseError,
                 asset_id.ToUuidString(),
                 "Flattened data JSON could not be parsed as an object.");

        return result;
    }

    const RegisteredType* registered = registry.FindByName(result.Type);
    const TypeInfo* rootType = registered != nullptr ? registered->TypeInfo : nullptr;
    const std::span<const std::string> nonCookObjectFields =
        registered != nullptr ? std::span<const std::string>{ registered->NonCookObjectFields }
                              : std::span<const std::string>{};

    StripContext context
    {
        snapshot,
        nonCookObjectFields,
        result.Refs,
        result.Blobs,
        result.Diagnostics,
        VerityCode::Success,
    };
    Json stripped = Json::object();
    static_cast<void>(StripJsonNode(flattenedJson, rootType, std::string{}, ObjectMapStage::None, stripped,
                                    context));

    if (context.Code != VerityCode::Success)
    {
        result.Code = context.Code;

        return result;
    }

    std::ranges::sort(result.Refs, [](const ExtractedRefEdge& left, const ExtractedRefEdge& right)
    {
        return left.FieldPath < right.FieldPath;
    });

    std::ranges::sort(result.Blobs, [](const ExtractedBlobEdge& left, const ExtractedBlobEdge& right)
    {
        return left.FieldPath < right.FieldPath;
    });

    result.CookDataJson = detail::FormatCompactJson(stripped);
    result.Code = VerityCode::Success;

    return result;
}
} // namespace vy

namespace
{
    void AddError(std::vector<vy::VerityDiagnostic>& diagnostics,
                  vy::VerityCode code,
                  std::string path,
                  std::string message)
    {
        diagnostics.push_back(vy::VerityDiagnostic
                              {
                                  .Severity = vy::DiagnosticSeverity::Error,
                                  .Code = code,
                                  .Path = std::move(path),
                                  .Message = std::move(message),
                              });
    }

    void FailStrip(StripContext& context, vy::VerityCode code, std::string path, std::string message)
    {
        if (context.Code == vy::VerityCode::Success)
        {
            context.Code = code;
        }

        AddError(context.Diagnostics, code, std::move(path), std::move(message));
    }

    bool StartsWith(std::string_view text, std::string_view prefix) noexcept
    {
        return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
    }

    bool IsSpecialVerityStruct(std::string_view type_name) noexcept
    {
        return type_name == "vy.AssetId" || type_name == "vy.ObjectId" || type_name == "vy.BlobRef" ||
               StartsWith(type_name, k_RefPrefix) || StartsWith(type_name, k_LinkPrefix);
    }

    std::string ExpectedTypeOf(std::string_view type_name)
    {
        std::string_view inner;

        if (StartsWith(type_name, k_RefPrefix))
        {
            inner = type_name.substr(k_RefPrefix.size());
        }
        else if (StartsWith(type_name, k_LinkPrefix))
        {
            inner = type_name.substr(k_LinkPrefix.size());
        }

        if (inner.empty() || inner.back() != '>')
        {
            return {};
        }

        inner.remove_suffix(1);

        return inner == "void" ? std::string{} : std::string{ inner };
    }

    std::string ChildPath(const std::string& parent, std::string_view name)
    {
        return parent.empty() ? std::string{ name } : parent + "." + std::string{ name };
    }

    std::string IndexPath(const std::string& parent, int64_t index)
    {
        return parent + "[" + std::to_string(index) + "]";
    }

    const Json* FindMember(const Json& object, const char* key)
    {
        const auto found = object.find(key);

        return found != object.end() ? &found.value() : nullptr;
    }

    bool IsAtomicTaggedObject(const Json& object) noexcept
    {
        if (!object.is_object() || object.size() != 1u)
        {
            return false;
        }

        const auto only = object.begin();

        if (!only.value().is_object())
        {
            return false;
        }

        return only.key() == "ref" || only.key() == "link" || only.key() == "blob";
    }

    const std::string* GetVariantTypeName(const Json& object)
    {
        if (!object.is_object())
        {
            return nullptr;
        }

        const Json* typeMember = FindMember(object, k_TypeMember.data());

        if (typeMember == nullptr || !typeMember->is_string())
        {
            return nullptr;
        }

        return &typeMember->get_ref<const std::string&>();
    }

    void MergeJsonValues(Json& base, const Json& overlay)
    {
        if (!base.is_object() || !overlay.is_object())
        {
            base = overlay;

            return;
        }

        if (IsAtomicTaggedObject(base) || IsAtomicTaggedObject(overlay))
        {
            base = overlay;

            return;
        }

        const std::string* baseVariant = GetVariantTypeName(base);
        const std::string* overlayVariant = GetVariantTypeName(overlay);

        if ((baseVariant != nullptr || overlayVariant != nullptr) &&
            (baseVariant == nullptr || overlayVariant == nullptr || *baseVariant != *overlayVariant))
        {
            base = overlay;

            return;
        }

        for (auto member = overlay.begin(); member != overlay.end(); ++member)
        {
            auto existing = base.find(member.key());

            if (existing != base.end())
            {
                MergeJsonValues(existing.value(), member.value());
            }
            else
            {
                base[member.key()] = member.value();
            }
        }
    }

    const TypeInfo* FindVariantAlternative(const TypeInfo& variant_type, std::string_view type_name)
    {
        for (size_t index = 0; index < variant_type.Alternatives.size(); ++index)
        {
            const TypeInfo& alternative = variant_type.Alternatives[index]();

            if (alternative.Name == type_name)
            {
                return &alternative;
            }
        }

        return nullptr;
    }

    bool ParseRefRecord(const Json& body,
                        bool is_link,
                        std::string_view expected_type,
                        const std::string& path,
                        vy::AssetRefRecord& out_record,
                        std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        out_record = vy::AssetRefRecord{};
        out_record.FieldPath = path;
        out_record.IsLink = is_link;
        out_record.ExpectedType = std::string{ expected_type };

        if (const Json* id = FindMember(body, "id"))
        {
            if (!id->is_string())
            {
                AddError(diagnostics,
                         vy::VerityCode::ParseError,
                         path,
                         "A reference id must be a 36-character UUID string.");

                return false;
            }

            const std::optional<vy::AssetId> parsed = vy::ParseAssetId(id->get_ref<const std::string&>());

            if (!parsed.has_value())
            {
                AddError(diagnostics,
                         vy::VerityCode::ParseError,
                         path,
                         "A reference id must be a 36-character UUID string.");

                return false;
            }

            out_record.TargetId = *parsed;
        }

        if (const Json* hint = FindMember(body, "path"))
        {
            if (hint->is_string())
            {
                out_record.PathHint = hint->get<std::string>();
            }
        }

        if (const Json* object = FindMember(body, "object"))
        {
            if (object->is_number_unsigned())
            {
                out_record.TargetObject = vy::ObjectId{ object->get<uint64_t>() };
            }
        }

        out_record.WasPathOnly = !out_record.TargetId.IsValid() && !out_record.PathHint.empty();

        return true;
    }

    std::optional<vy::BlobRef> ParseBlobRecord(const Json& body,
                                               const std::string& path,
                                               std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        const Json* digest = FindMember(body, "digest");
        const Json* size = FindMember(body, "size");

        if (digest == nullptr && size == nullptr)
        {
            return std::nullopt;
        }

        if (digest == nullptr || !digest->is_string() || size == nullptr || !size->is_number_integer())
        {
            AddError(diagnostics,
                     vy::VerityCode::ParseError,
                     path,
                     "A blob reference must contain string \"digest\" and integer \"size\".");

            return std::nullopt;
        }

        const std::optional<vy::BlobDigest> parsed = vy::ParseBlobDigest(digest->get_ref<const std::string&>());

        if (!parsed.has_value())
        {
            AddError(diagnostics,
                     vy::VerityCode::ParseError,
                     path,
                     "A blob digest must be 64 hexadecimal characters.");

            return std::nullopt;
        }

        return vy::BlobRef{ *parsed, size->get<int64_t>() };
    }

    void CollectEffectiveEdges(const Json& json,
                               const TypeInfo* type,
                               const std::string& path,
                               std::vector<vy::AssetRefRecord>& out_refs,
                               std::vector<vy::BlobRef>& out_blobs,
                               std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        if (json.is_null())
        {
            return;
        }

        if (type != nullptr && type->Kind == TypeKind::Optional)
        {
            CollectEffectiveEdges(json, &type->Element(), path, out_refs, out_blobs, diagnostics);

            return;
        }

        if (type != nullptr && type->Kind == TypeKind::Variant)
        {
            const std::string* variantName = GetVariantTypeName(json);

            if (variantName == nullptr)
            {
                return;
            }

            const TypeInfo* alternative = FindVariantAlternative(*type, *variantName);

            if (alternative == nullptr)
            {
                return;
            }

            if (alternative->Kind == TypeKind::Struct && !IsSpecialVerityStruct(alternative->Name))
            {
                CollectEffectiveEdges(json, alternative, path, out_refs, out_blobs, diagnostics);

                return;
            }

            if (const Json* payload = FindMember(json, "value"))
            {
                CollectEffectiveEdges(*payload, alternative, ChildPath(path, "value"), out_refs, out_blobs,
                                      diagnostics);
            }

            return;
        }

        if (json.is_array())
        {
            const TypeInfo* elementType = (type != nullptr && type->Kind == TypeKind::Sequence)
                                              ? &type->Element()
                                              : nullptr;
            int64_t index = 0;

            for (const Json& element : json)
            {
                CollectEffectiveEdges(element, elementType, IndexPath(path, index), out_refs, out_blobs,
                                      diagnostics);
                ++index;
            }

            return;
        }

        if (!json.is_object())
        {
            return;
        }

        const std::string expectedType = type != nullptr ? ExpectedTypeOf(type->Name) : std::string{};

        if (json.size() == 1u)
        {
            const auto only = json.begin();
            const bool wrappedRef = only.key() == "ref" && only.value().is_object();
            const bool wrappedLink = only.key() == "link" && only.value().is_object();
            const bool pathOnly = only.key() == "path" && only.value().is_string();

            if (wrappedRef || wrappedLink || pathOnly)
            {
                const Json& body = pathOnly ? json : only.value();
                vy::AssetRefRecord record;

                if (ParseRefRecord(body, wrappedLink, expectedType, path, record, diagnostics) &&
                    (record.TargetId.IsValid() || !record.PathHint.empty()))
                {
                    out_refs.push_back(std::move(record));
                }

                return;
            }

            if (only.key() == "blob" && only.value().is_object())
            {
                const std::optional<vy::BlobRef> blob = ParseBlobRecord(only.value(), path, diagnostics);

                if (blob.has_value())
                {
                    out_blobs.push_back(*blob);
                }

                return;
            }
        }

        if (type != nullptr && type->Kind == TypeKind::Struct &&
            (StartsWith(type->Name, k_RefPrefix) || StartsWith(type->Name, k_LinkPrefix)))
        {
            const bool isLink = StartsWith(type->Name, k_LinkPrefix);
            vy::AssetRefRecord record;

            if (ParseRefRecord(json, isLink, expectedType, path, record, diagnostics) &&
                (record.TargetId.IsValid() || !record.PathHint.empty()))
            {
                out_refs.push_back(std::move(record));
            }

            return;
        }

        for (auto member = json.begin(); member != json.end(); ++member)
        {
            const TypeInfo* childType = nullptr;

            if (type != nullptr && type->Kind == TypeKind::Struct)
            {
                const FieldInfo* field = foundation::reflect::FindField(*type, member.key());
                childType = field != nullptr ? &field->Type() : nullptr;
            }

            CollectEffectiveEdges(member.value(), childType, ChildPath(path, member.key()), out_refs,
                                  out_blobs, diagnostics);
        }
    }

    bool IsNonCookObjectField(std::span<const std::string> fields, std::string_view key) noexcept
    {
        for (const std::string& field : fields)
        {
            if (field == key)
            {
                return true;
            }
        }

        return false;
    }

    // Returns true when the caller should keep out_value, or false to strip it completely.
    bool StripJsonNode(const Json& input,
                       const TypeInfo* type,
                       const std::string& path,
                       ObjectMapStage stage,
                       Json& out_value,
                       StripContext& context)
    {
        if (type != nullptr && type->Kind == TypeKind::Optional)
        {
            if (input.is_null())
            {
                out_value = Json(nullptr);

                return true;
            }

            return StripJsonNode(input, &type->Element(), path, ObjectMapStage::None, out_value, context);
        }

        if (type != nullptr && type->Kind == TypeKind::Struct)
        {
            if (type->Name == "vy.AssetId")
            {
                return false;
            }

            if (StartsWith(type->Name, k_LinkPrefix))
            {
                return false;
            }

            if (StartsWith(type->Name, k_RefPrefix))
            {
                if (input.is_null())
                {
                    return false;
                }

                if (!input.is_object())
                {
                    FailStrip(context,
                              vy::VerityCode::ParseError,
                              path,
                              "A reference field must be a JSON object or null.");

                    return false;
                }

                const Json* wrapped = FindMember(input, "ref");
                const Json& body = wrapped != nullptr ? *wrapped : input;

                if (!body.is_object())
                {
                    FailStrip(context,
                              vy::VerityCode::ParseError,
                              path,
                              "A reference body must be a JSON object.");

                    return false;
                }

                const Json* idMember = FindMember(body, "id");

                if (idMember == nullptr && FindMember(body, "path") == nullptr)
                {
                    return false;
                }

                vy::AssetRefRecord record;

                if (!ParseRefRecord(body, false, ExpectedTypeOf(type->Name), path, record,
                                    context.Diagnostics))
                {
                    if (context.Code == vy::VerityCode::Success)
                    {
                        context.Code = vy::VerityCode::ParseError;
                    }

                    return false;
                }

                if (!record.TargetId.IsValid() || context.SnapshotRef.Find(record.TargetId) == nullptr)
                {
                    FailStrip(context,
                              vy::VerityCode::MissingRefTarget,
                              path,
                              "Referenced asset is invalid or missing from snapshot.");

                    return false;
                }

                context.Refs.push_back(vy::ExtractedRefEdge
                                       {
                                           .FieldPath = std::move(record.FieldPath),
                                           .TargetId = record.TargetId,
                                           .TargetObject = record.TargetObject,
                                           .ExpectedType = std::move(record.ExpectedType),
                                       });

                return false;
            }

            if (type->Name == "vy.BlobRef")
            {
                if (input.is_null() || !input.is_object())
                {
                    return false;
                }

                const Json* wrapped = FindMember(input, "blob");
                const Json& body = wrapped != nullptr ? *wrapped : input;

                if (!body.is_object())
                {
                    FailStrip(context,
                              vy::VerityCode::ParseError,
                              path,
                              "A blob reference body must be a JSON object.");

                    return false;
                }

                const std::optional<vy::BlobRef> blob = ParseBlobRecord(body, path, context.Diagnostics);

                if (blob.has_value())
                {
                    context.Blobs.push_back(vy::ExtractedBlobEdge
                                            {
                                                .FieldPath = path,
                                                .Blob = *blob,
                                            });
                }

                return false;
            }
        }

        if (type != nullptr && type->Kind == TypeKind::Variant)
        {
            if (input.is_null())
            {
                out_value = Json(nullptr);

                return true;
            }

            const std::string* variantName = GetVariantTypeName(input);

            if (variantName == nullptr)
            {
                out_value = input;

                return true;
            }

            const TypeInfo* alternative = FindVariantAlternative(*type, *variantName);

            if (alternative == nullptr)
            {
                out_value = input;

                return true;
            }

            if (alternative->Kind == TypeKind::Struct && !IsSpecialVerityStruct(alternative->Name))
            {
                return StripJsonNode(input, alternative, path, ObjectMapStage::None, out_value, context);
            }

            Json obj = Json::object();
            obj[std::string{ k_TypeMember }] = *variantName;

            if (const Json* payload = FindMember(input, "value"))
            {
                Json strippedPayload;

                if (StripJsonNode(*payload, alternative, ChildPath(path, "value"), ObjectMapStage::None,
                                  strippedPayload, context))
                {
                    obj["value"] = std::move(strippedPayload);
                }
            }

            out_value = std::move(obj);

            return true;
        }

        if (input.is_array())
        {
            const TypeInfo* elementType = (type != nullptr && type->Kind == TypeKind::Sequence)
                                              ? &type->Element()
                                              : nullptr;
            const bool stripWholeArray =
                elementType != nullptr && elementType->Kind == TypeKind::Struct &&
                (elementType->Name == "vy.AssetId" || elementType->Name == "vy.BlobRef" ||
                 StartsWith(elementType->Name, k_RefPrefix) || StartsWith(elementType->Name, k_LinkPrefix));
            Json array = Json::array();
            int64_t index = 0;

            for (const Json& element : input)
            {
                Json strippedElement;

                if (StripJsonNode(element, elementType, IndexPath(path, index), ObjectMapStage::None,
                                  strippedElement, context))
                {
                    array.push_back(std::move(strippedElement));
                }

                ++index;
            }

            if (stripWholeArray)
            {
                return false;
            }

            out_value = std::move(array);

            return true;
        }

        if (!input.is_object())
        {
            out_value = input;

            return true;
        }

        // Structural fallback for untyped or unknown-field atomic wrappers.
        if (input.size() == 1u)
        {
            const auto only = input.begin();

            if (only.key() == "link" && only.value().is_object())
            {
                return false;
            }

            if (only.key() == "ref" && only.value().is_object())
            {
                const Json& body = only.value();

                if (FindMember(body, "id") == nullptr && FindMember(body, "path") == nullptr)
                {
                    return false;
                }

                vy::AssetRefRecord record;

                if (!ParseRefRecord(body, false, std::string_view{}, path, record, context.Diagnostics))
                {
                    if (context.Code == vy::VerityCode::Success)
                    {
                        context.Code = vy::VerityCode::ParseError;
                    }

                    return false;
                }

                if (!record.TargetId.IsValid() || context.SnapshotRef.Find(record.TargetId) == nullptr)
                {
                    FailStrip(context,
                              vy::VerityCode::MissingRefTarget,
                              path,
                              "Referenced asset is invalid or missing from snapshot.");

                    return false;
                }

                context.Refs.push_back(vy::ExtractedRefEdge
                                       {
                                           .FieldPath = std::move(record.FieldPath),
                                           .TargetId = record.TargetId,
                                           .TargetObject = record.TargetObject,
                                           .ExpectedType = std::move(record.ExpectedType),
                                       });

                return false;
            }

            if (only.key() == "blob" && only.value().is_object())
            {
                const std::optional<vy::BlobRef> blob = ParseBlobRecord(only.value(), path, context.Diagnostics);

                if (blob.has_value())
                {
                    context.Blobs.push_back(vy::ExtractedBlobEdge
                                            {
                                                .FieldPath = path,
                                                .Blob = *blob,
                                            });
                }

                return false;
            }
        }

        Json outputObject = Json::object();

        for (auto member = input.begin(); member != input.end(); ++member)
        {
            const TypeInfo* childType = nullptr;
            ObjectMapStage childStage = ObjectMapStage::None;

            if (type != nullptr && type->Kind == TypeKind::Struct)
            {
                const FieldInfo* field = foundation::reflect::FindField(*type, member.key());

                if (field != nullptr && field->Metadata.NonCook)
                {
                    continue;
                }

                childType = field != nullptr ? &field->Type() : nullptr;
            }
            else if (type == nullptr)
            {
                if (stage == ObjectMapStage::ObjectEntry &&
                    IsNonCookObjectField(context.NonCookObjectFields, member.key()))
                {
                    continue;
                }

                if (stage == ObjectMapStage::None && path.empty() && member.key() == "objects" &&
                    member.value().is_object() && !context.NonCookObjectFields.empty())
                {
                    childStage = ObjectMapStage::ObjectsMap;
                }
                else if (stage == ObjectMapStage::ObjectsMap && member.value().is_object())
                {
                    childStage = ObjectMapStage::ObjectEntry;
                }
            }

            Json strippedChild;

            if (StripJsonNode(member.value(), childType, ChildPath(path, member.key()), childStage,
                              strippedChild, context))
            {
                outputObject[member.key()] = std::move(strippedChild);
            }
        }

        out_value = std::move(outputObject);

        return true;
    }
} // namespace
