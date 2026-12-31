#include "verity/AssetFile.hpp"
#include "AssetJson.hpp"
#include "containers/DenseHashMap.hpp"
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vy
{
namespace
{
    using Json = nlohmann::json;
    using foundation::reflect::EnumCaseInfo;
    using foundation::reflect::FieldInfo;
    using foundation::reflect::TypeInfo;
    using foundation::reflect::TypeKind;

    constexpr std::string_view k_RefPrefix = "vy.Ref<";
    constexpr std::string_view k_LinkPrefix = "vy.Link<";

    void AddDiagnostic(std::vector<VerityDiagnostic>& diagnostics,
                       DiagnosticSeverity severity,
                       VerityCode code,
                       std::string path,
                       std::string message)
    {
        diagnostics.push_back(VerityDiagnostic{ severity, code, std::move(path), std::move(message) });
    }

    [[nodiscard]] bool StartsWith(std::string_view text, std::string_view prefix) noexcept
    {
        return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
    }

    [[nodiscard]] bool IsSpecialVerityStruct(std::string_view type_name) noexcept
    {
        return type_name == "vy.AssetId" || type_name == "vy.ObjectId" || type_name == "vy.BlobRef" ||
               StartsWith(type_name, k_RefPrefix) || StartsWith(type_name, k_LinkPrefix);
    }

    // "vy.Ref<ocean.Foam>" gives "ocean.Foam". "void" and any other name gives an empty text
    [[nodiscard]] std::string ExpectedTypeOf(std::string_view type_name)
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

    [[nodiscard]] std::string ChildPath(const std::string& parent, std::string_view name)
    {
        return parent.empty() ? std::string{ name } : parent + "." + std::string{ name };
    }

    [[nodiscard]] std::string IndexPath(const std::string& parent, int64_t index)
    {
        return parent + "[" + std::to_string(index) + "]";
    }

    // ---- integers ----

    [[nodiscard]] int64_t LoadSigned(const void* address, int32_t width, bool is_signed) noexcept
    {
        uint64_t raw = 0;
        std::memcpy(&raw, address, static_cast<size_t>(width));

        if (is_signed && width < 8)
        {
            const uint64_t sign_bit = uint64_t{ 1 } << (width * 8 - 1);

            if ((raw & sign_bit) != 0)
            {
                raw |= ~((sign_bit << 1) - 1);
            }
        }

        return static_cast<int64_t>(raw);
    }

    void StoreInteger(void* address, int32_t width, int64_t value) noexcept
    {
        const uint64_t raw = static_cast<uint64_t>(value);
        std::memcpy(address, &raw, static_cast<size_t>(width));
    }

    [[nodiscard]] Json IntegerToJson(const TypeInfo& type, const void* address)
    {
        const int64_t value = LoadSigned(address, type.IntegerWidthBytes, type.IntegerIsSigned);

        if (type.IntegerIsSigned)
        {
            return Json(value);
        }

        return Json(static_cast<uint64_t>(value));
    }

    // Returns false when the JSON value is not an integer or does not fit the field
    [[nodiscard]] bool JsonToInteger(const Json& json, const TypeInfo& type, int64_t& out_bits)
    {
        if (!json.is_number_integer())
        {
            return false;
        }

        const int32_t bits = type.IntegerWidthBytes * 8;

        if (type.IntegerIsSigned)
        {
            int64_t value = 0;

            if (json.is_number_unsigned())
            {
                const uint64_t unsigned_value = json.get<uint64_t>();

                if (unsigned_value > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()))
                {
                    return false;
                }

                value = static_cast<int64_t>(unsigned_value);
            }
            else
            {
                value = json.get<int64_t>();
            }

            if (bits < 64)
            {
                const int64_t limit = int64_t{ 1 } << (bits - 1);

                if (value < -limit || value >= limit)
                {
                    return false;
                }
            }

            out_bits = value;

            return true;
        }

        uint64_t value = 0;

        if (json.is_number_unsigned())
        {
            value = json.get<uint64_t>();
        }
        else
        {
            const int64_t signed_value = json.get<int64_t>();

            if (signed_value < 0)
            {
                return false;
            }

            value = static_cast<uint64_t>(signed_value);
        }

        if (bits < 64 && value >= (uint64_t{ 1 } << bits))
        {
            return false;
        }

        out_bits = static_cast<int64_t>(value);

        return true;
    }

    // ---- floats ----

    // Float32 text is the shortest text that round-trips the float. The double that it parses to prints the same.
    [[nodiscard]] double ShortestFloatAsDouble(float value)
    {
        char buffer[64];
        const std::to_chars_result converted = std::to_chars(buffer, buffer + sizeof(buffer) - 1, value);
        double parsed = 0.0;
        (void)std::from_chars(buffer, converted.ptr, parsed);

        return parsed;
    }

    // ---- field access ----

    [[nodiscard]] const void* ConstField(const TypeInfo& type, const void* owner, std::string_view name) noexcept
    {
        const FieldInfo* field = foundation::reflect::FindField(type, name);

        return field != nullptr ? foundation::reflect::FieldAddress(*field, owner) : nullptr;
    }

    [[nodiscard]] void* MutableField(const TypeInfo& type, void* owner, std::string_view name) noexcept
    {
        const FieldInfo* field = foundation::reflect::FindField(type, name);

        return field != nullptr ? field->Address(owner) : nullptr;
    }

    // ---- encode ----

    struct EncodeContext
    {
        std::vector<VerityDiagnostic>* Diagnostics{ nullptr };
        VerityCode Code{ VerityCode::Success };
        detail::TypedEncodeMode Mode{ detail::TypedEncodeMode::Standard };
    };

    void Fail(EncodeContext& context, VerityCode code, const std::string& path, std::string message)
    {
        if (context.Code == VerityCode::Success)
        {
            context.Code = code;
        }

        AddDiagnostic(*context.Diagnostics, DiagnosticSeverity::Error, code, path, std::move(message));
    }

    [[nodiscard]] bool IsCookOmittedType(const TypeInfo& type) noexcept
    {
        if (type.Kind == TypeKind::Struct)
        {
            return type.Name == "vy.AssetId" || type.Name == "vy.BlobRef" ||
                   StartsWith(type.Name, k_RefPrefix) || StartsWith(type.Name, k_LinkPrefix);
        }

        if (type.Kind == TypeKind::Sequence && type.Element != nullptr)
        {
            return IsCookOmittedType(type.Element());
        }

        if (type.Kind == TypeKind::Optional && type.Element != nullptr)
        {
            return IsCookOmittedType(type.Element());
        }

        return false;
    }

    [[nodiscard]] Json AssetIdToJson(const AssetId& id)
    {
        return id.IsValid() ? Json(id.ToUuidString()) : Json(nullptr);
    }

    [[nodiscard]] Json EncodeRefLike(const TypeInfo& type, const void* value, bool is_link)
    {
        Json body = Json::object();
        const AssetId* id = static_cast<const AssetId*>(ConstField(type, value, "Id"));
        const std::string* path = static_cast<const std::string*>(ConstField(type, value, "PathHint"));

        if (id != nullptr && id->IsValid())
        {
            body["id"] = id->ToUuidString();
        }

        if (path != nullptr && !path->empty())
        {
            body["path"] = *path;
        }

        if (!is_link)
        {
            const ObjectId* object = static_cast<const ObjectId*>(ConstField(type, value, "Object"));

            if (object != nullptr && object->IsValid())
            {
                body["object"] = object->Value;
            }
        }

        Json wrapper = Json::object();
        wrapper[is_link ? "link" : "ref"] = std::move(body);

        return wrapper;
    }

    // Returns true when out_json holds a value to emit, or false when CookStripped omitted it.
    [[nodiscard]] bool EncodeValue(const TypeInfo& type,
                                   const void* value,
                                   const std::string& path,
                                   EncodeContext& context,
                                   Json& out_json)
    {
        const bool stripCook = context.Mode == detail::TypedEncodeMode::CookStripped;

        if (stripCook && IsCookOmittedType(type))
        {
            return false;
        }

        switch (type.Kind)
        {
        case TypeKind::Bool:
            out_json = Json(*static_cast<const bool*>(value));
            return true;
        case TypeKind::Int:
            out_json = IntegerToJson(type, value);
            return true;
        case TypeKind::Float32:
        {
            const float number = *static_cast<const float*>(value);

            if (!std::isfinite(number))
            {
                Fail(context, VerityCode::NonFiniteNumber, path, "A float field is NaN or infinite.");
                out_json = Json(nullptr);
                return true;
            }

            out_json = Json(ShortestFloatAsDouble(number));
            return true;
        }
        case TypeKind::Float64:
        {
            const double number = *static_cast<const double*>(value);

            if (!std::isfinite(number))
            {
                Fail(context, VerityCode::NonFiniteNumber, path, "A double field is NaN or infinite.");
                out_json = Json(nullptr);
                return true;
            }

            out_json = Json(number);
            return true;
        }
        case TypeKind::String:
            out_json = Json(std::string{ type.ReadString(value) });
            return true;
        case TypeKind::Enum:
        {
            const int64_t number = LoadSigned(value, type.IntegerWidthBytes, type.IntegerIsSigned);
            const EnumCaseInfo* enum_case = foundation::reflect::FindEnumCase(type, number);

            if (enum_case == nullptr)
            {
                Fail(context, VerityCode::ParseError, path, "An enum field has a value that has no case name.");
                out_json = Json(nullptr);
                return true;
            }

            out_json = Json(std::string{ enum_case->Name });
            return true;
        }
        case TypeKind::Struct:
            break;
        case TypeKind::Sequence:
        {
            Json array = Json::array();
            const int64_t count = type.ElementCount(value);

            for (int64_t index = 0; index < count; ++index)
            {
                Json elementJson;

                if (EncodeValue(type.Element(),
                                type.ElementAt(value, index),
                                IndexPath(path, index),
                                context,
                                elementJson))
                {
                    array.push_back(std::move(elementJson));
                }
            }

            out_json = std::move(array);
            return true;
        }
        case TypeKind::Optional:
        {
            const void* content = type.OptionalValue(value);

            if (content == nullptr)
            {
                out_json = Json(nullptr);
                return true;
            }

            return EncodeValue(type.Element(), content, path, context, out_json);
        }
        case TypeKind::Variant:
        {
            const int32_t index = type.ActiveIndex(value);

            if (index < 0)
            {
                out_json = Json(nullptr);
                return true;
            }

            const TypeInfo& alternative = type.Alternatives[static_cast<size_t>(index)]();
            const void* content = type.ActiveValue(value);

            if (alternative.Kind == TypeKind::Struct && !IsSpecialVerityStruct(alternative.Name))
            {
                Json object = Json::object();
                static_cast<void>(EncodeValue(alternative, content, path, context, object));

                if (object.is_object())
                {
                    object["$type"] = std::string{ alternative.Name };
                }

                out_json = std::move(object);
                return true;
            }

            Json object = Json::object();
            object["$type"] = std::string{ alternative.Name };
            Json payload;

            if (EncodeValue(alternative, content, ChildPath(path, "value"), context, payload))
            {
                object["value"] = std::move(payload);
            }

            out_json = std::move(object);
            return true;
        }
        default:
            Fail(context, VerityCode::ParseError, path, "A field has a type that the asset file cannot store.");
            out_json = Json(nullptr);
            return true;
        }

        // structs: the Verity special types first
        if (type.Name == "vy.AssetId")
        {
            out_json = AssetIdToJson(*static_cast<const AssetId*>(value));
            return true;
        }

        if (type.Name == "vy.ObjectId")
        {
            out_json = Json(static_cast<const ObjectId*>(value)->Value);
            return true;
        }

        if (type.Name == "vy.BlobRef")
        {
            const BlobRef& blob = *static_cast<const BlobRef*>(value);
            Json body = Json::object();
            body["digest"] = blob.Digest.ToHex();
            body["size"] = blob.SizeBytes;
            Json wrapper = Json::object();
            wrapper["blob"] = std::move(body);
            out_json = std::move(wrapper);
            return true;
        }

        if (StartsWith(type.Name, k_RefPrefix))
        {
            out_json = EncodeRefLike(type, value, false);
            return true;
        }

        if (StartsWith(type.Name, k_LinkPrefix))
        {
            out_json = EncodeRefLike(type, value, true);
            return true;
        }

        Json object = Json::object();

        for (const FieldInfo& field : type.Fields)
        {
            if (stripCook && field.Metadata.NonCook)
            {
                continue;
            }

            Json fieldJson;

            if (EncodeValue(field.Type(),
                            foundation::reflect::FieldAddress(field, value),
                            ChildPath(path, field.Name),
                            context,
                            fieldJson))
            {
                object[std::string{ field.Name }] = std::move(fieldJson);
            }
        }

        out_json = std::move(object);
        return true;
    }

    // ---- decode ----

    struct DecodeContext
    {
        std::vector<AssetRefRecord>* Refs{ nullptr };
        std::vector<BlobRef>* Blobs{ nullptr };
        std::vector<std::string>* BlobPaths{ nullptr };
        std::vector<VerityDiagnostic>* Diagnostics{ nullptr };
        bool Failed{ false };
    };

    void Reject(DecodeContext& context, const std::string& path, std::string message)
    {
        context.Failed = true;
        AddDiagnostic(*context.Diagnostics, DiagnosticSeverity::Error, VerityCode::ParseError, path,
                      std::move(message));
    }

    [[nodiscard]] const Json* FindMember(const Json& object, const char* key)
    {
        const auto found = object.find(key);

        return found != object.end() ? &found.value() : nullptr;
    }

    [[nodiscard]] std::optional<AssetId> ParseIdMember(const Json& json)
    {
        if (!json.is_string())
        {
            return std::nullopt;
        }

        return ParseAssetId(json.get_ref<const std::string&>());
    }

    [[nodiscard]] bool DecodeAssetIdText(const Json& json,
                                         AssetId& out_id,
                                         const std::string& path,
                                         DecodeContext& context)
    {
        if (json.is_null())
        {
            out_id = AssetId{};

            return true;
        }

        const std::optional<AssetId> parsed = ParseIdMember(json);

        if (!parsed.has_value())
        {
            Reject(context, path, "An asset id must be a 36-character UUID string.");

            return false;
        }

        out_id = *parsed;

        return true;
    }

    void DecodeValue(const Json& json, const TypeInfo& type, void* out, const std::string& path, DecodeContext& context);

    void DecodeRefLike(const Json& json,
                       const TypeInfo& type,
                       void* out,
                       const std::string& path,
                       DecodeContext& context)
    {
        const bool is_link = StartsWith(type.Name, k_LinkPrefix);

        if (json.is_null())
        {
            return;
        }

        if (!json.is_object())
        {
            Reject(context, path, "A reference must be a JSON object.");

            return;
        }

        // the file form wraps the body in "ref" or "link". A hand-written form may give the body alone
        const Json* body = FindMember(json, is_link ? "link" : "ref");
        body = body != nullptr ? body : &json;

        if (!body->is_object())
        {
            Reject(context, path, "A reference body must be a JSON object.");

            return;
        }

        AssetRefRecord record;
        record.FieldPath = path;
        record.IsLink = is_link;
        record.ExpectedType = ExpectedTypeOf(type.Name);

        if (const Json* id = FindMember(*body, "id"))
        {
            if (!DecodeAssetIdText(*id, record.TargetId, ChildPath(path, "id"), context))
            {
                return;
            }
        }

        if (const Json* hint = FindMember(*body, "path"))
        {
            if (!hint->is_string())
            {
                Reject(context, ChildPath(path, "path"), "A path hint must be a string.");

                return;
            }

            record.PathHint = hint->get<std::string>();
        }

        if (const Json* object = FindMember(*body, "object"))
        {
            if (!object->is_number_unsigned())
            {
                Reject(context, ChildPath(path, "object"), "An object id must be an unsigned integer.");

                return;
            }

            record.TargetObject = ObjectId{ object->get<uint64_t>() };
        }

        if (!record.TargetId.IsValid() && record.PathHint.empty())
        {
            return;
        }

        record.WasPathOnly = !record.TargetId.IsValid();

        *static_cast<AssetId*>(MutableField(type, out, "Id")) = record.TargetId;
        *static_cast<std::string*>(MutableField(type, out, "PathHint")) = record.PathHint;

        if (!is_link)
        {
            *static_cast<ObjectId*>(MutableField(type, out, "Object")) = record.TargetObject;
        }

        context.Refs->push_back(std::move(record));
    }

    void DecodeBlobRef(const Json& json, void* out, const std::string& path, DecodeContext& context)
    {
        if (json.is_null())
        {
            return;
        }

        const Json* body = json.is_object() ? FindMember(json, "blob") : nullptr;
        const Json* digest = (body != nullptr && body->is_object()) ? FindMember(*body, "digest") : nullptr;
        const Json* size = (body != nullptr && body->is_object()) ? FindMember(*body, "size") : nullptr;

        if (digest == nullptr || !digest->is_string() || size == nullptr || !size->is_number_integer())
        {
            Reject(context, path, "A blob reference must be { \"blob\": { \"digest\": hex, \"size\": N } }.");

            return;
        }

        const std::optional<BlobDigest> parsed = ParseBlobDigest(digest->get_ref<const std::string&>());

        if (!parsed.has_value())
        {
            Reject(context, ChildPath(path, "blob.digest"), "A blob digest must be 64 hexadecimal characters.");

            return;
        }

        BlobRef& blob = *static_cast<BlobRef*>(out);
        blob.Digest = *parsed;
        blob.SizeBytes = size->get<int64_t>();
        context.Blobs->push_back(blob);

        if (context.BlobPaths != nullptr)
        {
            context.BlobPaths->push_back(path);
        }
    }

    void DecodeStruct(const Json& json,
                      const TypeInfo& type,
                      void* out,
                      const std::string& path,
                      DecodeContext& context)
    {
        if (!json.is_object())
        {
            Reject(context, path, "A struct must be a JSON object.");

            return;
        }

        for (const FieldInfo& field : type.Fields)
        {
            const auto member = json.find(std::string{ field.Name });

            // a missing field keeps the default of the C++ type
            if (member != json.end())
            {
                DecodeValue(member.value(), field.Type(), field.Address(out), ChildPath(path, field.Name), context);
            }
        }
    }

    void DecodeSequence(const Json& json,
                        const TypeInfo& type,
                        void* out,
                        const std::string& path,
                        DecodeContext& context)
    {
        if (!json.is_array())
        {
            Reject(context, path, "A list must be a JSON array.");

            return;
        }

        const int64_t count = static_cast<int64_t>(json.size());

        if (type.ResizeSequence != nullptr)
        {
            // clear first, so that every element starts from its default
            static_cast<void>(type.ResizeSequence(out, 0));
            static_cast<void>(type.ResizeSequence(out, count));
        }
        else if (type.FixedElementCount != count)
        {
            Reject(context, path, "A fixed-size list has the wrong number of elements.");

            return;
        }

        if (!type.ElementsAreWritable)
        {
            Reject(context, path, "A list of const elements cannot be decoded.");

            return;
        }

        for (int64_t index = 0; index < count; ++index)
        {
            void* element = const_cast<void*>(type.ElementAt(out, index));
            DecodeValue(json[static_cast<size_t>(index)], type.Element(), element, IndexPath(path, index), context);
        }
    }

    void DecodeVariant(const Json& json,
                       const TypeInfo& type,
                       void* out,
                       const std::string& path,
                       DecodeContext& context)
    {
        if (json.is_null())
        {
            return;
        }

        const Json* name = json.is_object() ? FindMember(json, "$type") : nullptr;

        if (name == nullptr || !name->is_string())
        {
            Reject(context, path, "A variant must be an object with a string \"$type\".");

            return;
        }

        const std::string& wanted = name->get_ref<const std::string&>();

        for (size_t index = 0; index < type.Alternatives.size(); ++index)
        {
            const TypeInfo& alternative = type.Alternatives[index]();

            if (alternative.Name == wanted)
            {
                void* content = type.EmplaceVariant(out, static_cast<int32_t>(index));

                if (alternative.Kind == TypeKind::Struct && !IsSpecialVerityStruct(alternative.Name))
                {
                    DecodeStruct(json, alternative, content, path, context);

                    return;
                }

                const Json* payload = FindMember(json, "value");

                if (payload == nullptr)
                {
                    Reject(context, path, "A non-struct variant must include a \"value\" member.");

                    return;
                }

                DecodeValue(*payload, alternative, content, ChildPath(path, "value"), context);

                return;
            }
        }

        Reject(context, path, "A variant names an alternative that does not exist: " + wanted);
    }

    void DecodeValue(const Json& json, const TypeInfo& type, void* out, const std::string& path, DecodeContext& context)
    {
        switch (type.Kind)
        {
        case TypeKind::Bool:
            if (json.is_boolean())
            {
                *static_cast<bool*>(out) = json.get<bool>();
            }
            else
            {
                Reject(context, path, "A bool must be true or false.");
            }

            return;
        case TypeKind::Int:
        {
            int64_t bits = 0;

            if (JsonToInteger(json, type, bits))
            {
                StoreInteger(out, type.IntegerWidthBytes, bits);
            }
            else
            {
                Reject(context, path, "An integer is missing, not whole, or out of range for its type.");
            }

            return;
        }
        case TypeKind::Float32:
            if (json.is_number())
            {
                const double val = json.get<double>();
                const double maxFloat = static_cast<double>(std::numeric_limits<float>::max());

                if (!std::isfinite(val) || std::abs(val) > maxFloat)
                {
                    Reject(context, path, "A float value is out of range for float32.");
                    return;
                }

                *static_cast<float*>(out) = static_cast<float>(val);
            }
            else
            {
                Reject(context, path, "A float must be a number.");
            }

            return;
        case TypeKind::Float64:
            if (json.is_number())
            {
                *static_cast<double*>(out) = json.get<double>();
            }
            else
            {
                Reject(context, path, "A double must be a number.");
            }

            return;
        case TypeKind::String:
            if (json.is_string() && type.WriteString != nullptr)
            {
                type.WriteString(out, json.get_ref<const std::string&>());
            }
            else
            {
                Reject(context, path, "A string field needs a JSON string.");
            }

            return;
        case TypeKind::Enum:
        {
            const EnumCaseInfo* enum_case =
                json.is_string()
                    ? foundation::reflect::FindEnumCase(type, std::string_view{ json.get_ref<const std::string&>() })
                    : nullptr;

            if (enum_case != nullptr)
            {
                StoreInteger(out, type.IntegerWidthBytes, enum_case->Value);
            }
            else
            {
                Reject(context, path, "An enum field needs the name of one of its cases.");
            }

            return;
        }
        case TypeKind::Struct:
            if (type.Name == "vy.AssetId")
            {
                AssetId id;

                if (DecodeAssetIdText(json, id, path, context))
                {
                    *static_cast<AssetId*>(out) = id;
                }
            }
            else if (type.Name == "vy.ObjectId")
            {
                if (json.is_number_unsigned())
                {
                    static_cast<ObjectId*>(out)->Value = json.get<uint64_t>();
                }
                else
                {
                    Reject(context, path, "An object id must be an unsigned integer.");
                }
            }
            else if (type.Name == "vy.BlobRef")
            {
                DecodeBlobRef(json, out, path, context);
            }
            else if (StartsWith(type.Name, k_RefPrefix) || StartsWith(type.Name, k_LinkPrefix))
            {
                DecodeRefLike(json, type, out, path, context);
            }
            else
            {
                DecodeStruct(json, type, out, path, context);
            }

            return;
        case TypeKind::Sequence:
            DecodeSequence(json, type, out, path, context);

            return;
        case TypeKind::Optional:
            if (json.is_null())
            {
                type.ResetOptional(out);
            }
            else
            {
                DecodeValue(json, type.Element(), type.EmplaceOptional(out), path, context);
            }

            return;
        case TypeKind::Variant:
            DecodeVariant(json, type, out, path, context);

            return;
        default:
            Reject(context, path, "A field has a type that the asset file cannot store.");

            return;
        }
    }

    // ---- raw scan of the data JSON for refs and blobs ----

    void ScanForRefs(const Json& json,
                     const std::string& path,
                     std::vector<AssetRefRecord>& refs,
                     std::vector<BlobRef>& blobs,
                     std::vector<VerityDiagnostic>& diagnostics)
    {
        if (json.is_array())
        {
            int64_t index = 0;

            for (const Json& element : json)
            {
                ScanForRefs(element, IndexPath(path, index), refs, blobs, diagnostics);
                ++index;
            }

            return;
        }

        if (!json.is_object())
        {
            return;
        }

        if (json.size() == 1)
        {
            const auto only = json.begin();
            const bool wrapped_ref = only.key() == "ref" && only.value().is_object();
            const bool wrapped_link = only.key() == "link" && only.value().is_object();
            const bool path_only = only.key() == "path" && only.value().is_string();

            if (wrapped_ref || wrapped_link || path_only)
            {
                const Json& body = path_only ? json : only.value();
                AssetRefRecord record;
                record.FieldPath = path;
                record.IsLink = wrapped_link;

                if (const Json* id = FindMember(body, "id"))
                {
                    const std::optional<AssetId> parsed = ParseIdMember(*id);

                    if (!parsed.has_value())
                    {
                        AddDiagnostic(diagnostics, DiagnosticSeverity::Error, VerityCode::ParseError, path,
                                      "A reference id must be a 36-character UUID string.");

                        return;
                    }

                    record.TargetId = *parsed;
                }

                if (const Json* hint = FindMember(body, "path"))
                {
                    record.PathHint = hint->is_string() ? hint->get<std::string>() : std::string{};
                }

                if (const Json* object = FindMember(body, "object"))
                {
                    record.TargetObject = ObjectId{ object->is_number_unsigned() ? object->get<uint64_t>() : 0u };
                }

                if (record.TargetId.IsValid() || !record.PathHint.empty())
                {
                    record.WasPathOnly = !record.TargetId.IsValid();
                    refs.push_back(std::move(record));
                }

                return;
            }

            if (only.key() == "blob" && only.value().is_object())
            {
                const Json* digest = FindMember(only.value(), "digest");
                const Json* size = FindMember(only.value(), "size");

                if (digest != nullptr && digest->is_string() && size != nullptr && size->is_number_integer())
                {
                    const std::optional<BlobDigest> parsed = ParseBlobDigest(digest->get_ref<const std::string&>());

                    if (parsed.has_value())
                    {
                        blobs.push_back(BlobRef{ *parsed, size->get<int64_t>() });
                    }
                }

                return;
            }
        }

        for (auto member = json.begin(); member != json.end(); ++member)
        {
            ScanForRefs(member.value(), ChildPath(path, member.key()), refs, blobs, diagnostics);
        }
    }

    // ---- header ----

    [[nodiscard]] Json ParseText(std::string_view text)
    {
        return Json::parse(text.begin(), text.end(), nullptr, false);
    }

    void FailRead(AssetReadResult& result, VerityCode code, std::string path, std::string message)
    {
        result.Code = code;
        AddDiagnostic(result.Diagnostics, DiagnosticSeverity::Error, code, std::move(path), std::move(message));
    }

    // Fills the header from the JSON object. Returns false after it reports a fault.
    [[nodiscard]] bool ReadHeader(const Json& root, AssetReadResult& result)
    {
        AssetHeader& header = result.Document.Header;
        const Json* version = FindMember(root, "vy");

        if (version == nullptr || !version->is_number_integer())
        {
            FailRead(result, VerityCode::InvalidHeader, "vy", "The file has no integer \"vy\" format version.");

            return false;
        }

        if (version->get<int64_t>() != 1)
        {
            FailRead(result, VerityCode::UnsupportedFormatVersion, "vy", "This build reads format version 1 only.");

            return false;
        }

        header.FormatVersion = 1;
        const Json* type = FindMember(root, "type");

        if (type == nullptr || !type->is_string() || type->get_ref<const std::string&>().empty())
        {
            FailRead(result, VerityCode::InvalidHeader, "type", "The file needs a non-empty \"type\" string.");

            return false;
        }

        header.Type = type->get<std::string>();
        const Json* schema = FindMember(root, "schema");

        if (schema == nullptr || !schema->is_number_integer() || schema->get<int64_t>() < 1
            || schema->get<int64_t>() > std::numeric_limits<int32_t>::max())
        {
            FailRead(result, VerityCode::InvalidHeader, "schema", "The file needs an integer \"schema\" of 1 or more.");

            return false;
        }

        header.SchemaVersion = static_cast<int32_t>(schema->get<int64_t>());
        const Json* id = FindMember(root, "id");
        const std::optional<AssetId> parsed_id = id != nullptr ? ParseIdMember(*id) : std::optional<AssetId>{};

        if (!parsed_id.has_value() || !parsed_id->IsValid())
        {
            FailRead(result, VerityCode::InvalidHeader, "id", "The file needs a valid 36-character UUID \"id\".");

            return false;
        }

        header.Id = *parsed_id;

        if (const Json* name = FindMember(root, "name"))
        {
            if (!name->is_string())
            {
                FailRead(result, VerityCode::InvalidHeader, "name", "\"name\" must be a string.");

                return false;
            }

            header.Name = name->get<std::string>();
        }

        if (const Json* tags = FindMember(root, "tags"))
        {
            if (!tags->is_array())
            {
                FailRead(result, VerityCode::InvalidHeader, "tags", "\"tags\" must be an array of strings.");

                return false;
            }

            for (const Json& tag : *tags)
            {
                if (!tag.is_string())
                {
                    FailRead(result, VerityCode::InvalidHeader, "tags", "\"tags\" must be an array of strings.");

                    return false;
                }

                header.Tags.push_back(tag.get<std::string>());
            }
        }

        if (const Json* prototype = FindMember(root, "prototype"))
        {
            if (!prototype->is_null())
            {
                const std::optional<AssetId> parsed = ParseIdMember(*prototype);

                if (!parsed.has_value())
                {
                    FailRead(result, VerityCode::InvalidHeader, "prototype", "\"prototype\" must be null or a UUID.");

                    return false;
                }

                header.Prototype = *parsed;
            }
        }

        if (const Json* container = FindMember(root, "in"))
        {
            const std::optional<AssetId> parsed = ParseIdMember(*container);

            if (!parsed.has_value())
            {
                FailRead(result, VerityCode::InvalidHeader, "in", "\"in\" must be a UUID.");

                return false;
            }

            header.ContainerId = *parsed;
        }

        if (const Json* sort_key = FindMember(root, "sortKey"))
        {
            if (!sort_key->is_string())
            {
                FailRead(result, VerityCode::InvalidHeader, "sortKey", "\"sortKey\" must be a string.");

                return false;
            }

            header.SortKey = sort_key->get<std::string>();
        }

        return true;
    }

    [[nodiscard]] bool ReadLinks(const Json& root, AssetReadResult& result)
    {
        const Json* links = FindMember(root, "links");

        if (links == nullptr)
        {
            return true;
        }

        if (!links->is_object())
        {
            FailRead(result, VerityCode::InvalidHeader, "links", "\"links\" must be an object.");

            return false;
        }

        for (auto entry = links->begin(); entry != links->end(); ++entry)
        {
            AssetLinkEntry link;
            link.Key = entry.key();
            const Json& body = entry.value();
            const std::string path = "links." + entry.key();

            if (!body.is_object())
            {
                FailRead(result, VerityCode::InvalidHeader, path, "A link entry must be an object.");

                return false;
            }

            // Accept both the wrapped form { "link": { "id", "path" } } and the flat form { "id", "path" }.
            const Json* wrapped = FindMember(body, "link");
            const Json& payload = wrapped != nullptr ? *wrapped : body;

            if (!payload.is_object())
            {
                FailRead(result, VerityCode::InvalidHeader, path, "A link entry body must be an object.");

                return false;
            }

            if (const Json* id = FindMember(payload, "id"))
            {
                const std::optional<AssetId> parsed = ParseIdMember(*id);

                if (!parsed.has_value())
                {
                    FailRead(result, VerityCode::InvalidHeader, path, "A link id must be a UUID string.");

                    return false;
                }

                link.Id = *parsed;
            }

            if (const Json* hint = FindMember(payload, "path"))
            {
                link.PathHint = hint->is_string() ? hint->get<std::string>() : std::string{};
            }

            AssetRefRecord record;
            record.FieldPath = path;
            record.TargetId = link.Id;
            record.PathHint = link.PathHint;
            record.IsLink = true;
            record.WasPathOnly = !link.Id.IsValid();

            if (link.Id.IsValid() || !link.PathHint.empty())
            {
                result.Refs.push_back(std::move(record));
            }

            result.Document.Links.push_back(std::move(link));
        }

        return true;
    }

    [[nodiscard]] Json LinksToJson(std::span<const AssetLinkEntry> links)
    {
        Json object = Json::object();

        for (const AssetLinkEntry& link : links)
        {
            Json body = Json::object();

            if (link.Id.IsValid())
            {
                body["id"] = link.Id.ToUuidString();
            }

            if (!link.PathHint.empty())
            {
                body["path"] = link.PathHint;
            }

            object[link.Key] = std::move(body);
        }

        return object;
    }

    [[nodiscard]] bool RunMigrations(const RegisteredType& registered, AssetReadResult& result)
    {
        int32_t version = result.Document.Header.SchemaVersion;

        while (version < registered.SchemaVersion)
        {
            const JsonMigrationStep* step = nullptr;

            for (const JsonMigrationStep& candidate : registered.Migrations)
            {
                if (candidate.FromVersion == version && candidate.Migrate != nullptr)
                {
                    step = &candidate;
                }
            }

            if (step == nullptr || step->ToVersion <= version)
            {
                FailRead(result, VerityCode::MigrationFailed, "schema",
                         "No migration step leaves schema " + std::to_string(version) + ".");

                return false;
            }

            std::string data = result.Document.DataJson;
            std::string error;

            if (!step->Migrate(data, error))
            {
                FailRead(result, VerityCode::MigrationFailed, "schema",
                         "The migration from schema " + std::to_string(version) + " failed: " + error);

                return false;
            }

            const Json migrated = ParseText(data);

            if (migrated.is_discarded() || !migrated.is_object())
            {
                FailRead(result, VerityCode::MigrationFailed, "schema",
                         "The migration from schema " + std::to_string(version) + " made invalid JSON.");

                return false;
            }

            result.Document.DataJson = detail::FormatCompactJson(migrated);
            version = step->ToVersion;
        }

        if (version != registered.SchemaVersion)
        {
            FailRead(result, VerityCode::MigrationFailed, "schema",
                     "The migration chain overshot the registered schema.");

            return false;
        }

        return true;
    }
} // namespace

AssetWriteResult WriteAssetDocument(const AssetDocument& document)
{
    AssetWriteResult result;
    const AssetHeader& header = document.Header;

    if (!header.Id.IsValid() || header.Type.empty() || header.SchemaVersion < 1)
    {
        result.Code = VerityCode::InvalidHeader;
        AddDiagnostic(result.Diagnostics, DiagnosticSeverity::Error, VerityCode::InvalidHeader, "",
                      "An asset needs a valid id, a type, and a schema of 1 or more.");

        return result;
    }

    Json data = document.DataJson.empty() ? Json::object() : ParseText(document.DataJson);

    if (data.is_discarded() || !data.is_object())
    {
        result.Code = VerityCode::ParseError;
        AddDiagnostic(result.Diagnostics, DiagnosticSeverity::Error, VerityCode::ParseError, "data",
                      "The data of an asset must be a JSON object.");

        return result;
    }

    const std::set<std::string> sorted_tags{ header.Tags.begin(), header.Tags.end() };
    Json tags = Json::array();

    for (const std::string& tag : sorted_tags)
    {
        tags.push_back(tag);
    }

    Json root = Json::object();
    root["vy"] = 1;
    root["type"] = header.Type;
    root["schema"] = header.SchemaVersion;
    root["id"] = header.Id.ToUuidString();
    root["name"] = header.Name;
    root["tags"] = std::move(tags);
    root["prototype"] = header.Prototype.has_value() ? Json(header.Prototype->ToUuidString()) : Json(nullptr);

    if (header.ContainerId.IsValid())
    {
        root["in"] = header.ContainerId.ToUuidString();
    }

    if (!header.SortKey.empty())
    {
        root["sortKey"] = header.SortKey;
    }

    root["data"] = std::move(data);

    if (!document.Links.empty())
    {
        root["links"] = LinksToJson(document.Links);
    }

    result.JsonText = detail::FormatAssetJson(root);
    result.Code = VerityCode::Success;

    return result;
}

namespace detail
{
VerityCode DecodeTypedDataFromJson(const foundation::reflect::TypeInfo& type,
                                   void* out_value,
                                   const nlohmann::json& data,
                                   std::vector<AssetRefRecord>& out_refs,
                                   std::vector<BlobRef>& out_blobs,
                                   std::vector<VerityDiagnostic>& diagnostics)
{
    DecodeContext context;
    context.Refs = &out_refs;
    context.Blobs = &out_blobs;
    context.Diagnostics = &diagnostics;
    DecodeValue(data, type, out_value, std::string{}, context);

    return context.Failed ? VerityCode::ParseError : VerityCode::Success;
}

VerityCode DecodeTypedDataFromJsonWithBlobPaths(const foundation::reflect::TypeInfo& type,
                                                void* out_value,
                                                const nlohmann::json& data,
                                                std::vector<AssetRefRecord>& out_refs,
                                                std::vector<BlobRef>& out_blobs,
                                                std::vector<std::string>& out_blob_paths,
                                                std::vector<VerityDiagnostic>& diagnostics)
{
    DecodeContext context;
    context.Refs = &out_refs;
    context.Blobs = &out_blobs;
    context.BlobPaths = &out_blob_paths;
    context.Diagnostics = &diagnostics;
    DecodeValue(data, type, out_value, std::string{}, context);

    return context.Failed ? VerityCode::ParseError : VerityCode::Success;
}

VerityCode EncodeTypedDataToJson(const foundation::reflect::TypeInfo& type,
                                 const void* value,
                                 TypedEncodeMode mode,
                                 nlohmann::json& out_json,
                                 std::vector<VerityDiagnostic>& diagnostics)
{
    EncodeContext context;
    context.Diagnostics = &diagnostics;
    context.Mode = mode;

    if (!EncodeValue(type, value, std::string{}, context, out_json))
    {
        out_json = Json::object();
    }

    return context.Code;
}
} // namespace detail

EncodeDataResult EncodeTypedDataErased(const foundation::reflect::TypeInfo& type, const void* value)
{
    EncodeDataResult result;
    Json data;
    result.Code = detail::EncodeTypedDataToJson(type,
                                                value,
                                                detail::TypedEncodeMode::Standard,
                                                data,
                                                result.Diagnostics);

    if (result.Code == VerityCode::Success)
    {
        result.DataJson = detail::FormatCompactJson(data);
    }

    return result;
}

AssetWriteResult WriteTypedAssetErased(const AssetHeader& header,
                                       const foundation::reflect::TypeInfo& type,
                                       const void* value,
                                       std::span<const AssetLinkEntry> links)
{
    EncodeDataResult encoded = EncodeTypedDataErased(type, value);

    if (!encoded.Succeeded())
    {
        AssetWriteResult failed;
        failed.Code = encoded.Code;
        failed.Diagnostics = std::move(encoded.Diagnostics);

        return failed;
    }

    AssetDocument document;
    document.Header = header;
    document.DataJson = std::move(encoded.DataJson);
    document.Links.assign(links.begin(), links.end());

    return WriteAssetDocument(document);
}

VerityCode DecodeTypedDataErased(const foundation::reflect::TypeInfo& type,
                                 void* out_value,
                                 std::string_view data_json,
                                 std::vector<AssetRefRecord>& out_refs,
                                 std::vector<BlobRef>& out_blobs,
                                 std::vector<VerityDiagnostic>& diagnostics)
{
    const Json data = ParseText(data_json);

    if (data.is_discarded())
    {
        AddDiagnostic(diagnostics, DiagnosticSeverity::Error, VerityCode::ParseError, "data",
                      "The data is not valid JSON.");

        return VerityCode::ParseError;
    }

    return detail::DecodeTypedDataFromJson(type, out_value, data, out_refs, out_blobs, diagnostics);
}

AssetReadResult ReadAssetDocument(std::string_view json_text, const TypeRegistry& registry)
{
    AssetReadResult result;
    Json root = ParseText(json_text);

    if (root.is_discarded() || !root.is_object())
    {
        FailRead(result, VerityCode::ParseError, "", "The file is not a valid JSON object.");

        return result;
    }

    if (!ReadHeader(root, result) || !ReadLinks(root, result))
    {
        return result;
    }

    AssetDocument& document = result.Document;
    const RegisteredType* registered = registry.FindByName(document.Header.Type);

    if (registered == nullptr)
    {
        FailRead(result, VerityCode::UnknownAssetType, "type",
                 "No registered asset type has the name " + document.Header.Type);

        return result;
    }

    Json data = Json::object();

    if (const auto member = root.find("data"); member != root.end())
    {
        data = std::move(*member);
    }

    if (!data.is_object())
    {
        FailRead(result, VerityCode::ParseError, "data", "The data of an asset must be a JSON object.");

        return result;
    }

    document.DataJson = detail::FormatCompactJson(data);
    document.OriginalSchemaVersion = document.Header.SchemaVersion;

    if (document.Header.SchemaVersion > registered->SchemaVersion)
    {
        document.ReadOnly = true;
        AddDiagnostic(result.Diagnostics, DiagnosticSeverity::Warning, VerityCode::NewerSchemaReadOnly, "schema",
                      "The file has schema " + std::to_string(document.Header.SchemaVersion)
                          + " and this build knows " + std::to_string(registered->SchemaVersion)
                          + ". It opens read-only.");
    }
    else if (document.Header.SchemaVersion < registered->SchemaVersion)
    {
        if (!RunMigrations(*registered, result))
        {
            return result;
        }

        document.WasMigrated = true;
        document.Header.SchemaVersion = registered->SchemaVersion;
        data = ParseText(document.DataJson);
    }

    ScanForRefs(data, std::string{}, result.Refs, result.Blobs, result.Diagnostics);

    for (const VerityDiagnostic& diagnostic : result.Diagnostics)
    {
        if (diagnostic.Severity == DiagnosticSeverity::Error)
        {
            result.Code = diagnostic.Code;

            return result;
        }
    }

    // the typed decode gives the target type of each ref, and rejects a data shape that the type cannot hold
    if (!document.ReadOnly && registered->TypeInfo != nullptr && registered->CreateValue != nullptr)
    {
        void* value = registered->CreateValue();
        std::vector<AssetRefRecord> typed_refs;
        std::vector<BlobRef> typed_blobs;
        const VerityCode decoded = detail::DecodeTypedDataFromJson(*registered->TypeInfo,
                                                                     value,
                                                                     data,
                                                                     typed_refs,
                                                                     typed_blobs,
                                                                     result.Diagnostics);
        registered->DestroyValue(value);

        if (decoded != VerityCode::Success)
        {
            result.Code = decoded;

            return result;
        }

        foundation::DenseHashMap<std::string_view, const AssetRefRecord*> typedByPath;
        typedByPath.reserve(typed_refs.size());

        for (const AssetRefRecord& typed : typed_refs)
        {
            typedByPath[typed.FieldPath] = &typed;
        }

        for (AssetRefRecord& scanned : result.Refs)
        {
            const auto found = typedByPath.find(scanned.FieldPath);

            if (found != typedByPath.end())
            {
                scanned.ExpectedType = found->second->ExpectedType;
            }
        }
    }

    result.Code = VerityCode::Success;

    return result;
}
} // namespace vy
