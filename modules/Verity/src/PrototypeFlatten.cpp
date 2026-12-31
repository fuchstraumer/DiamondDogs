#include "verity/PrototypeFlatten.hpp"
#include "AssetJson.hpp"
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

    constexpr std::string_view k_TypeMember{ "$type" };

    enum class ObjectMapStage : uint8_t
    {
        Invalid = 0,
        Root = 1,
        ObjectsMap = 2,
        ObjectEntry = 3,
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

    struct ErasedValueGuard
    {
        const vy::RegisteredType* Type{ nullptr };
        void* Value{ nullptr };

        ErasedValueGuard() = default;
        ErasedValueGuard(const ErasedValueGuard&) = delete;
        ErasedValueGuard& operator=(const ErasedValueGuard&) = delete;

        ~ErasedValueGuard()
        {
            if (Type != nullptr && Value != nullptr && Type->DestroyValue != nullptr)
            {
                Type->DestroyValue(Value);
            }
        }
    };

    void AddError(std::vector<vy::VerityDiagnostic>& diagnostics,
                  vy::VerityCode code,
                  std::string path,
                  std::string message);

    void FailStrip(StripContext& context, vy::VerityCode code, std::string path, std::string message);

    [[nodiscard]] bool IsTypedRegistration(const vy::RegisteredType* registered) noexcept;

    [[nodiscard]] std::string ChildPath(const std::string& parent, std::string_view name);

    [[nodiscard]] std::string IndexPath(const std::string& parent, int64_t index);

    [[nodiscard]] const Json* FindMember(const Json& object, const char* key);

    [[nodiscard]] bool IsAtomicTaggedObject(const Json& object) noexcept;

    [[nodiscard]] const std::string* GetVariantTypeName(const Json& object);

    void MergeJsonValues(Json& base, const Json& overlay);

    [[nodiscard]] vy::VerityCode MergePrototypeChainJson(const vy::Snapshot& snapshot,
                                                         const vy::AssetId& asset_id,
                                                         const vy::TypeRegistry& registry,
                                                         const vy::PreviewOverlay* overlay,
                                                         std::string& out_type,
                                                         const vy::RegisteredType*& out_registered,
                                                         Json& out_merged,
                                                         std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] bool ParseRefRecord(const Json& body,
                                      bool is_link,
                                      const std::string& path,
                                      vy::AssetRefRecord& out_record,
                                      std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] std::optional<vy::BlobRef> ParseBlobRecord(const Json& body,
                                                             const std::string& path,
                                                             std::vector<vy::VerityDiagnostic>& diagnostics);

    void CollectUntypedEffectiveEdges(const Json& json,
                                      const std::string& path,
                                      std::vector<vy::AssetRefRecord>& out_refs,
                                      std::vector<vy::BlobRef>& out_blobs,
                                      std::vector<vy::VerityDiagnostic>& diagnostics);

    [[nodiscard]] bool IsNonCookObjectField(std::span<const std::string> fields,
                                            std::string_view key) noexcept;

    [[nodiscard]] bool StripUntypedJsonNode(const Json& input,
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
    const RegisteredType* registered = nullptr;
    Json merged = Json::object();

    const VerityCode mergeCode = MergePrototypeChainJson(snapshot,
                                                         asset_id,
                                                         registry,
                                                         overlay,
                                                         result.Type,
                                                         registered,
                                                         merged,
                                                         result.Diagnostics);

    if (mergeCode != VerityCode::Success)
    {
        result.Code = mergeCode;
        return result;
    }

    if (IsTypedRegistration(registered))
    {
        ErasedValueGuard guard;
        guard.Type = registered;
        guard.Value = registered->CreateValue();

        const VerityCode decodeCode = detail::DecodeTypedDataFromJson(*registered->TypeInfo,
                                                                      guard.Value,
                                                                      merged,
                                                                      result.EffectiveRefs,
                                                                      result.EffectiveBlobs,
                                                                      result.Diagnostics);

        if (decodeCode != VerityCode::Success)
        {
            result.Code = decodeCode;
            return result;
        }

        Json encodedJson;
        const VerityCode encodeCode = detail::EncodeTypedDataToJson(*registered->TypeInfo,
                                                                    guard.Value,
                                                                    detail::TypedEncodeMode::Standard,
                                                                    encodedJson,
                                                                    result.Diagnostics);

        if (encodeCode != VerityCode::Success)
        {
            result.Code = encodeCode;
            return result;
        }

        std::ranges::sort(result.EffectiveRefs, [](const AssetRefRecord& left, const AssetRefRecord& right)
        {
            return left.FieldPath < right.FieldPath;
        });

        result.FlattenedDataJson = detail::FormatCompactJson(encodedJson);
        result.Code = VerityCode::Success;
        return result;
    }

    CollectUntypedEffectiveEdges(merged,
                                 std::string{},
                                 result.EffectiveRefs,
                                 result.EffectiveBlobs,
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
    const RegisteredType* registered = nullptr;
    Json merged = Json::object();

    const VerityCode mergeCode = MergePrototypeChainJson(snapshot,
                                                         asset_id,
                                                         registry,
                                                         overlay,
                                                         result.Type,
                                                         registered,
                                                         merged,
                                                         result.Diagnostics);

    if (mergeCode != VerityCode::Success)
    {
        result.Code = mergeCode;
        return result;
    }

    if (IsTypedRegistration(registered))
    {
        ErasedValueGuard guard;
        guard.Type = registered;
        guard.Value = registered->CreateValue();

        std::vector<AssetRefRecord> effectiveRefs;
        std::vector<BlobRef> effectiveBlobs;
        std::vector<std::string> blobPaths;

        const VerityCode decodeCode = detail::DecodeTypedDataFromJsonWithBlobPaths(*registered->TypeInfo,
                                                                                   guard.Value,
                                                                                   merged,
                                                                                   effectiveRefs,
                                                                                   effectiveBlobs,
                                                                                   blobPaths,
                                                                                   result.Diagnostics);

        if (decodeCode != VerityCode::Success)
        {
            result.Code = decodeCode;
            return result;
        }

        for (AssetRefRecord& record : effectiveRefs)
        {
            if (record.IsLink)
            {
                continue;
            }

            if (!record.TargetId.IsValid() || snapshot.Find(record.TargetId) == nullptr)
            {
                result.Code = VerityCode::MissingRefTarget;
                AddError(result.Diagnostics,
                         VerityCode::MissingRefTarget,
                         record.FieldPath,
                         "Referenced asset is invalid or missing from snapshot.");
                return result;
            }

            result.Refs.push_back(ExtractedRefEdge
            {
                .FieldPath = std::move(record.FieldPath),
                .TargetId = record.TargetId,
                .TargetObject = record.TargetObject,
                .ExpectedType = std::move(record.ExpectedType),
            });
        }

        for (size_t index = 0; index < effectiveBlobs.size(); ++index)
        {
            result.Blobs.push_back(ExtractedBlobEdge
            {
                .FieldPath = index < blobPaths.size() ? std::move(blobPaths[index]) : std::string{},
                .Blob = effectiveBlobs[index],
            });
        }

        Json strippedJson;
        const VerityCode encodeCode = detail::EncodeTypedDataToJson(*registered->TypeInfo,
                                                                    guard.Value,
                                                                    detail::TypedEncodeMode::CookStripped,
                                                                    strippedJson,
                                                                    result.Diagnostics);

        if (encodeCode != VerityCode::Success)
        {
            result.Code = encodeCode;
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

        result.CookDataJson = detail::FormatCompactJson(strippedJson);
        result.Code = VerityCode::Success;
        return result;
    }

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
    static_cast<void>(StripUntypedJsonNode(merged,
                                           std::string{},
                                           ObjectMapStage::Root,
                                           stripped,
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

    bool IsTypedRegistration(const vy::RegisteredType* registered) noexcept
    {
        return registered != nullptr && registered->TypeInfo != nullptr &&
               registered->CreateValue != nullptr && registered->DestroyValue != nullptr;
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

    vy::VerityCode MergePrototypeChainJson(const vy::Snapshot& snapshot,
                                           const vy::AssetId& asset_id,
                                           const vy::TypeRegistry& registry,
                                           const vy::PreviewOverlay* overlay,
                                           std::string& out_type,
                                           const vy::RegisteredType*& out_registered,
                                           Json& out_merged,
                                           std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        const vy::AssetSnapshot* rootAsset = snapshot.Find(asset_id);

        if (rootAsset == nullptr)
        {
            AddError(diagnostics,
                     vy::VerityCode::AssetNotFound,
                     asset_id.ToUuidString(),
                     "Asset was not found in snapshot.");
            return vy::VerityCode::AssetNotFound;
        }

        out_type = rootAsset->Document.Header.Type;
        out_registered = registry.FindByName(out_type);

        if (rootAsset->Document.Header.Prototype.has_value() &&
            rootAsset->Document.Header.Prototype->IsValid() &&
            out_registered != nullptr && !out_registered->AllowPrototype)
        {
            AddError(diagnostics,
                     vy::VerityCode::PrototypeNotAllowed,
                     asset_id.ToUuidString(),
                     "Asset type \"" + out_type + "\" does not allow prototypes.");
            return vy::VerityCode::PrototypeNotAllowed;
        }

        std::vector<const vy::AssetSnapshot*> chain;
        std::vector<vy::AssetId> visited;
        const vy::AssetSnapshot* current = rootAsset;

        chain.push_back(current);
        visited.push_back(asset_id);

        while (current->Document.Header.Prototype.has_value() &&
               current->Document.Header.Prototype->IsValid())
        {
            const vy::AssetId protoId = *current->Document.Header.Prototype;

            // Use any_of instead of ranges::find to avoid MSVC STL _Find_vectorized static_assert on 16-byte AssetId.
            const bool alreadyVisited = std::ranges::any_of(visited, [&protoId](const vy::AssetId& id)
            {
                return id == protoId;
            });

            if (alreadyVisited)
            {
                AddError(diagnostics,
                         vy::VerityCode::PrototypeCycle,
                         protoId.ToUuidString(),
                         "Prototype chain contains a cycle.");
                return vy::VerityCode::PrototypeCycle;
            }

            const vy::AssetSnapshot* protoAsset = snapshot.Find(protoId);

            if (protoAsset == nullptr)
            {
                AddError(diagnostics,
                         vy::VerityCode::MissingRefTarget,
                         protoId.ToUuidString(),
                         "Prototype asset was not found in snapshot.");
                return vy::VerityCode::MissingRefTarget;
            }

            if (protoAsset->Document.Header.Type != out_type)
            {
                AddError(diagnostics,
                         vy::VerityCode::RefTypeMismatch,
                         protoId.ToUuidString(),
                         "Prototype asset type \"" + protoAsset->Document.Header.Type +
                             "\" does not match child asset type \"" + out_type + "\".");
                return vy::VerityCode::RefTypeMismatch;
            }

            visited.push_back(protoId);
            chain.push_back(protoAsset);
            current = protoAsset;
        }

        out_merged = Json::object();

        for (int32_t index = static_cast<int32_t>(chain.size()) - 1; index >= 0; --index)
        {
            const vy::AssetSnapshot* entry = chain[static_cast<size_t>(index)];
            const std::string& dataText = entry->Document.DataJson;

            if (!dataText.empty())
            {
                const Json parsed = Json::parse(dataText.begin(), dataText.end(), nullptr, false);

                if (parsed.is_discarded() || !parsed.is_object())
                {
                    AddError(diagnostics,
                             vy::VerityCode::ParseError,
                             entry->Document.Header.Id.ToUuidString(),
                             "Asset data JSON could not be parsed as an object.");
                    return vy::VerityCode::ParseError;
                }

                MergeJsonValues(out_merged, parsed);
            }

            if (overlay != nullptr)
            {
                const std::string* patch = overlay->FindDataJson(entry->Document.Header.Id);

                if (patch != nullptr && !patch->empty())
                {
                    const Json parsedPatch = Json::parse(patch->begin(), patch->end(), nullptr, false);

                    if (parsedPatch.is_discarded() || !parsedPatch.is_object())
                    {
                        AddError(diagnostics,
                                 vy::VerityCode::ParseError,
                                 entry->Document.Header.Id.ToUuidString(),
                                 "Preview overlay JSON could not be parsed as an object.");
                        return vy::VerityCode::ParseError;
                    }

                    MergeJsonValues(out_merged, parsedPatch);
                }
            }
        }

        return vy::VerityCode::Success;
    }

    bool ParseRefRecord(const Json& body,
                        bool is_link,
                        const std::string& path,
                        vy::AssetRefRecord& out_record,
                        std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        out_record = vy::AssetRefRecord{};
        out_record.FieldPath = path;
        out_record.IsLink = is_link;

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

    void CollectUntypedEffectiveEdges(const Json& json,
                                      const std::string& path,
                                      std::vector<vy::AssetRefRecord>& out_refs,
                                      std::vector<vy::BlobRef>& out_blobs,
                                      std::vector<vy::VerityDiagnostic>& diagnostics)
    {
        if (json.is_null())
        {
            return;
        }

        if (json.is_array())
        {
            int64_t index = 0;

            for (const Json& element : json)
            {
                CollectUntypedEffectiveEdges(element, IndexPath(path, index), out_refs, out_blobs, diagnostics);
                ++index;
            }

            return;
        }

        if (!json.is_object())
        {
            return;
        }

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

                if (ParseRefRecord(body, wrappedLink, path, record, diagnostics) &&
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

        for (auto member = json.begin(); member != json.end(); ++member)
        {
            CollectUntypedEffectiveEdges(member.value(), ChildPath(path, member.key()), out_refs, out_blobs,
                                         diagnostics);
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
    bool StripUntypedJsonNode(const Json& input,
                              const std::string& path,
                              ObjectMapStage stage,
                              Json& out_value,
                              StripContext& context)
    {
        if (input.is_array())
        {
            Json array = Json::array();
            int64_t index = 0;

            for (const Json& element : input)
            {
                Json strippedElement;

                if (StripUntypedJsonNode(element, IndexPath(path, index), ObjectMapStage::Root,
                                         strippedElement, context))
                {
                    array.push_back(std::move(strippedElement));
                }

                ++index;
            }

            out_value = std::move(array);
            return true;
        }

        if (!input.is_object())
        {
            out_value = input;
            return true;
        }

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

                if (!ParseRefRecord(body, false, path, record, context.Diagnostics))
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
            ObjectMapStage childStage = ObjectMapStage::Root;

            if (stage == ObjectMapStage::ObjectEntry &&
                IsNonCookObjectField(context.NonCookObjectFields, member.key()))
            {
                continue;
            }

            if (stage == ObjectMapStage::Root && path.empty() && member.key() == "objects" &&
                member.value().is_object() && !context.NonCookObjectFields.empty())
            {
                childStage = ObjectMapStage::ObjectsMap;
            }
            else if (stage == ObjectMapStage::ObjectsMap && member.value().is_object())
            {
                childStage = ObjectMapStage::ObjectEntry;
            }

            Json strippedChild;

            if (StripUntypedJsonNode(member.value(), ChildPath(path, member.key()), childStage,
                                     strippedChild, context))
            {
                outputObject[member.key()] = std::move(strippedChild);
            }
        }

        out_value = std::move(outputObject);
        return true;
    }
} // namespace
