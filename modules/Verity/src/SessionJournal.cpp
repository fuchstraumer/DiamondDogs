#include "verity/SessionJournal.hpp"
#include "AssetJson.hpp"
#include "io/AppendFile.hpp"
#include "io/TextFile.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <blake3.h>
#include <cstddef>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace vy
{
namespace
{
    using Json = nlohmann::json;

    std::string ComputeBlake3Hex(std::string_view text)
    {
        blake3_hasher hasher;
        blake3_hasher_init(&hasher);
        blake3_hasher_update(&hasher, text.data(), text.size());

        BlobDigest digest{};
        blake3_hasher_finalize(&hasher, digest.Bytes.data(), digest.Bytes.size());
        return digest.ToHex();
    }

    std::optional<ProposerKind> ParseProposerKind(std::string_view text) noexcept
    {
        if (text == "User")
        {
            return ProposerKind::User;
        }
        if (text == "Agent")
        {
            return ProposerKind::Agent;
        }
        if (text == "Disk")
        {
            return ProposerKind::Disk;
        }
        if (text == "System")
        {
            return ProposerKind::System;
        }

        return std::nullopt;
    }

    Json SerializeOptionalAssetId(const std::optional<AssetId>& id)
    {
        if (!id.has_value())
        {
            return nullptr;
        }

        return id->ToUuidString();
    }

    bool ParseOptionalAssetId(const Json& node, std::optional<AssetId>& out)
    {
        if (node.is_null())
        {
            out = std::nullopt;
            return true;
        }

        if (!node.is_string())
        {
            return false;
        }

        const std::optional<AssetId> parsed = ParseAssetId(node.get<std::string>());
        if (!parsed.has_value())
        {
            return false;
        }

        out = parsed;
        return true;
    }

    bool ReadRequiredString(const Json& obj, const char* key, std::string& out)
    {
        const auto it = obj.find(key);
        if (it == obj.end() || !it->is_string())
        {
            return false;
        }

        out = it->get<std::string>();
        return true;
    }

    bool ReadRequiredAssetId(const Json& obj, const char* key, AssetId& out)
    {
        const auto it = obj.find(key);
        if (it == obj.end() || !it->is_string())
        {
            return false;
        }

        const std::optional<AssetId> parsed = ParseAssetId(it->get<std::string>());
        if (!parsed.has_value())
        {
            return false;
        }

        out = *parsed;
        return true;
    }

    bool ReadRequiredObjectId(const Json& obj, const char* key, ObjectId& out)
    {
        const auto it = obj.find(key);
        if (it == obj.end() || !it->is_number_unsigned())
        {
            return false;
        }

        out.Value = it->get<uint64_t>();
        return true;
    }

    bool ReadRequiredInt32(const Json& obj, const char* key, int32_t& out)
    {
        const auto it = obj.find(key);
        if (it == obj.end() || !it->is_number_integer())
        {
            return false;
        }

        out = it->get<int32_t>();
        return true;
    }

    Json SerializeOp(const ProposalOp& op)
    {
        return std::visit(
            [](const auto& value) -> Json
            {
                using T = std::decay_t<decltype(value)>;

                if constexpr (std::is_same_v<T, OpSetField>)
                {
                    return Json{
                        { "kind", "SetField" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "fieldPath", value.FieldPath },
                        { "valueJson", value.ValueJson },
                    };
                }
                else if constexpr (std::is_same_v<T, OpAddObject>)
                {
                    return Json{
                        { "kind", "AddObject" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "objectJson", value.ObjectJson },
                    };
                }
                else if constexpr (std::is_same_v<T, OpRemoveObject>)
                {
                    return Json{
                        { "kind", "RemoveObject" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                    };
                }
                else if constexpr (std::is_same_v<T, OpResizeSequence>)
                {
                    return Json{
                        { "kind", "ResizeSequence" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "fieldPath", value.FieldPath },
                        { "newSize", value.NewSize },
                    };
                }
                else if constexpr (std::is_same_v<T, OpEmplaceOptional>)
                {
                    return Json{
                        { "kind", "EmplaceOptional" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "fieldPath", value.FieldPath },
                        { "valueJson", value.ValueJson },
                    };
                }
                else if constexpr (std::is_same_v<T, OpResetOptional>)
                {
                    return Json{
                        { "kind", "ResetOptional" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "fieldPath", value.FieldPath },
                    };
                }
                else if constexpr (std::is_same_v<T, OpSetVariantIndex>)
                {
                    return Json{
                        { "kind", "SetVariantIndex" },
                        { "asset", value.Asset.ToUuidString() },
                        { "object", value.Object.Value },
                        { "fieldPath", value.FieldPath },
                        { "variantIndex", value.VariantIndex },
                        { "valueJson", value.ValueJson },
                    };
                }
                else if constexpr (std::is_same_v<T, OpCreateAsset>)
                {
                    return Json{
                        { "kind", "CreateAsset" },
                        { "asset", value.Asset.ToUuidString() },
                        { "type", value.Type },
                        { "logicalPath", value.LogicalPath },
                        { "name", value.Name },
                        { "initialDataJson", value.InitialDataJson },
                        { "tags", value.Tags },
                        { "prototype", SerializeOptionalAssetId(value.Prototype) },
                    };
                }
                else if constexpr (std::is_same_v<T, OpDeleteAsset>)
                {
                    return Json{
                        { "kind", "DeleteAsset" },
                        { "asset", value.Asset.ToUuidString() },
                    };
                }
                else if constexpr (std::is_same_v<T, OpMoveAsset>)
                {
                    return Json{
                        { "kind", "MoveAsset" },
                        { "asset", value.Asset.ToUuidString() },
                        { "newLogicalPath", value.NewLogicalPath },
                    };
                }
                else if constexpr (std::is_same_v<T, OpSetPrototype>)
                {
                    return Json{
                        { "kind", "SetPrototype" },
                        { "asset", value.Asset.ToUuidString() },
                        { "prototype", SerializeOptionalAssetId(value.Prototype) },
                    };
                }
                else if constexpr (std::is_same_v<T, OpResetOverride>)
                {
                    return Json{
                        { "kind", "ResetOverride" },
                        { "asset", value.Asset.ToUuidString() },
                        { "fieldPath", value.FieldPath },
                    };
                }
            },
            op);
    }

    bool DeserializeOp(const Json& obj, ProposalOp& out)
    {
        if (!obj.is_object())
        {
            return false;
        }

        std::string kind;
        if (!ReadRequiredString(obj, "kind", kind))
        {
            return false;
        }

        if (kind == "SetField")
        {
            OpSetField op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
                !ReadRequiredString(obj, "valueJson", op.ValueJson))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "AddObject")
        {
            OpAddObject op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "objectJson", op.ObjectJson))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "RemoveObject")
        {
            OpRemoveObject op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "ResizeSequence")
        {
            OpResizeSequence op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
                !ReadRequiredInt32(obj, "newSize", op.NewSize))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "EmplaceOptional")
        {
            OpEmplaceOptional op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
                !ReadRequiredString(obj, "valueJson", op.ValueJson))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "ResetOptional")
        {
            OpResetOptional op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "SetVariantIndex")
        {
            OpSetVariantIndex op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredObjectId(obj, "object", op.Object) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath) ||
                !ReadRequiredInt32(obj, "variantIndex", op.VariantIndex) ||
                !ReadRequiredString(obj, "valueJson", op.ValueJson))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "CreateAsset")
        {
            OpCreateAsset op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredString(obj, "type", op.Type) ||
                !ReadRequiredString(obj, "logicalPath", op.LogicalPath) ||
                !ReadRequiredString(obj, "name", op.Name) ||
                !ReadRequiredString(obj, "initialDataJson", op.InitialDataJson))
            {
                return false;
            }

            const auto tagsIt = obj.find("tags");
            if (tagsIt == obj.end() || !tagsIt->is_array())
            {
                return false;
            }

            op.Tags.reserve(tagsIt->size());
            for (const Json& tag : *tagsIt)
            {
                if (!tag.is_string())
                {
                    return false;
                }
                op.Tags.push_back(tag.get<std::string>());
            }

            const auto protoIt = obj.find("prototype");
            if (protoIt == obj.end() || !ParseOptionalAssetId(*protoIt, op.Prototype))
            {
                return false;
            }

            out = std::move(op);
            return true;
        }
        if (kind == "DeleteAsset")
        {
            OpDeleteAsset op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "MoveAsset")
        {
            OpMoveAsset op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredString(obj, "newLogicalPath", op.NewLogicalPath))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }
        if (kind == "SetPrototype")
        {
            OpSetPrototype op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset))
            {
                return false;
            }

            const auto protoIt = obj.find("prototype");
            if (protoIt == obj.end() || !ParseOptionalAssetId(*protoIt, op.Prototype))
            {
                return false;
            }

            out = std::move(op);
            return true;
        }
        if (kind == "ResetOverride")
        {
            OpResetOverride op{};
            if (!ReadRequiredAssetId(obj, "asset", op.Asset) ||
                !ReadRequiredString(obj, "fieldPath", op.FieldPath))
            {
                return false;
            }
            out = std::move(op);
            return true;
        }

        return false;
    }

    bool ParseJournalLine(std::string_view line, JournalRecord& out, std::string& error_message)
    {
        const Json wrapper = Json::parse(line.begin(), line.end(), nullptr, false);
        if (wrapper.is_discarded() || !wrapper.is_object())
        {
            error_message = "Journal line is not valid JSON object.";
            return false;
        }

        const auto payloadIt = wrapper.find("payload");
        const auto hashIt = wrapper.find("blake3");
        if (payloadIt == wrapper.end() || !payloadIt->is_object() ||
            hashIt == wrapper.end() || !hashIt->is_string())
        {
            error_message = "Journal line missing payload or blake3 field.";
            return false;
        }

        const std::string canonicalPayload = detail::FormatCompactJson(*payloadIt);
        const std::string expectedHash = ComputeBlake3Hex(canonicalPayload);
        const std::string storedHash = hashIt->get<std::string>();

        if (storedHash != expectedHash)
        {
            error_message = "Journal line BLAKE3 checksum mismatch.";
            return false;
        }

        const Json& payload = *payloadIt;
        const auto revIt = payload.find("rev");
        const auto proposerIt = payload.find("proposer");
        const auto opsIt = payload.find("ops");
        if (revIt == payload.end() || !revIt->is_number_unsigned() ||
            proposerIt == payload.end() || !proposerIt->is_object() ||
            opsIt == payload.end() || !opsIt->is_array())
        {
            error_message = "Journal payload missing required rev, proposer, or ops fields.";
            return false;
        }

        std::string description;
        if (!ReadRequiredString(payload, "desc", description))
        {
            error_message = "Journal payload missing description.";
            return false;
        }

        std::string kindText;
        std::string proposerName;
        if (!ReadRequiredString(*proposerIt, "kind", kindText) ||
            !ReadRequiredString(*proposerIt, "name", proposerName))
        {
            error_message = "Journal proposer missing kind or name.";
            return false;
        }

        const std::optional<ProposerKind> kind = ParseProposerKind(kindText);
        if (!kind.has_value())
        {
            error_message = "Journal proposer has unknown kind: " + kindText;
            return false;
        }

        JournalRecord record{};
        record.CommittedRevision = Revision{ revIt->get<uint64_t>() };
        record.Proposer = ProposerId{ .Kind = *kind, .Name = std::move(proposerName) };
        record.Description = std::move(description);
        record.Ops.reserve(opsIt->size());

        for (const Json& opJson : *opsIt)
        {
            ProposalOp op{};
            if (!DeserializeOp(opJson, op))
            {
                error_message = "Journal record contains an invalid or unknown ProposalOp.";
                return false;
            }
            record.Ops.push_back(std::move(op));
        }

        const auto preAssetsIt = payload.find("preAssets");
        if (preAssetsIt != payload.end())
        {
            if (!preAssetsIt->is_array())
            {
                error_message = "Journal record preAssets field is not an array.";
                return false;
            }

            record.HasPreState = true;
            record.PreAssets.reserve(preAssetsIt->size());

            for (const Json& preJson : *preAssetsIt)
            {
                if (!preJson.is_object())
                {
                    error_message = "Journal preAssets entry is not an object.";
                    return false;
                }

                JournalPreState pre{};
                if (!ReadRequiredAssetId(preJson, "id", pre.Id) ||
                    !ReadRequiredString(preJson, "diskPath", pre.DiskPath))
                {
                    error_message = "Journal preAssets entry missing id or diskPath.";
                    return false;
                }

                const auto existedIt = preJson.find("existed");
                if (existedIt == preJson.end() || !existedIt->is_boolean())
                {
                    error_message = "Journal preAssets entry missing boolean existed field.";
                    return false;
                }

                pre.Existed = existedIt->get<bool>();

                const auto preHashIt = preJson.find("hash");
                if (pre.Existed)
                {
                    if (preHashIt == preJson.end() || !preHashIt->is_string())
                    {
                        error_message = "Journal preAssets entry with existed=true missing hash field.";
                        return false;
                    }

                    const std::optional<BlobDigest> parsedDigest = ParseBlobDigest(preHashIt->get<std::string>());
                    if (!parsedDigest.has_value())
                    {
                        error_message = "Journal preAssets entry contains an invalid BLAKE3 hash.";
                        return false;
                    }

                    pre.FileHash = *parsedDigest;
                }
                else if (preHashIt != preJson.end())
                {
                    if (!preHashIt->is_string())
                    {
                        error_message = "Journal preAssets entry hash field is not a string.";
                        return false;
                    }

                    const std::string hashText = preHashIt->get<std::string>();
                    if (!hashText.empty())
                    {
                        const std::optional<BlobDigest> parsedDigest = ParseBlobDigest(hashText);
                        if (!parsedDigest.has_value())
                        {
                            error_message = "Journal preAssets entry contains an invalid BLAKE3 hash.";
                            return false;
                        }

                        pre.FileHash = *parsedDigest;
                    }
                }

                record.PreAssets.push_back(std::move(pre));
            }
        }

        const auto postAssetsIt = payload.find("postAssets");
        const auto deletedAssetsIt = payload.find("deletedAssets");
        if (postAssetsIt != payload.end() || deletedAssetsIt != payload.end())
        {
            record.HasPostState = true;

            if (postAssetsIt != payload.end())
            {
                if (!postAssetsIt->is_array())
                {
                    error_message = "Journal record postAssets field is not an array.";
                    return false;
                }

                record.PostAssets.reserve(postAssetsIt->size());
                for (const Json& imgJson : *postAssetsIt)
                {
                    if (!imgJson.is_object())
                    {
                        error_message = "Journal postAssets entry is not an object.";
                        return false;
                    }

                    JournalAssetImage img{};
                    if (!ReadRequiredAssetId(imgJson, "id", img.Id) ||
                        !ReadRequiredString(imgJson, "logicalPath", img.LogicalPath) ||
                        !ReadRequiredString(imgJson, "diskPath", img.DiskPath) ||
                        !ReadRequiredString(imgJson, "canonicalJson", img.CanonicalJson))
                    {
                        error_message = "Journal postAssets entry missing required fields.";
                        return false;
                    }

                    record.PostAssets.push_back(std::move(img));
                }
            }

            if (deletedAssetsIt != payload.end())
            {
                if (!deletedAssetsIt->is_array())
                {
                    error_message = "Journal record deletedAssets field is not an array.";
                    return false;
                }

                record.DeletedAssets.reserve(deletedAssetsIt->size());
                for (const Json& delJson : *deletedAssetsIt)
                {
                    if (!delJson.is_string())
                    {
                        error_message = "Journal deletedAssets entry is not a string.";
                        return false;
                    }

                    const std::optional<AssetId> parsed = ParseAssetId(delJson.get<std::string>());
                    if (!parsed.has_value())
                    {
                        error_message = "Journal deletedAssets entry is not a valid AssetId.";
                        return false;
                    }

                    record.DeletedAssets.push_back(*parsed);
                }
            }
        }

        out = std::move(record);
        return true;
    }

    std::vector<std::string_view> SplitNonEmptyLines(std::string_view text)
    {
        std::vector<std::string_view> lines;
        size_t pos = 0;

        while (pos < text.size())
        {
            const size_t newline = text.find('\n', pos);
            std::string_view line = (newline == std::string_view::npos)
                ? text.substr(pos)
                : text.substr(pos, newline - pos);

            if (!line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }

            if (!line.empty())
            {
                lines.push_back(line);
            }

            if (newline == std::string_view::npos)
            {
                break;
            }

            pos = newline + 1;
        }

        return lines;
    }
} // namespace

SessionJournal::~SessionJournal() noexcept
{
    Close();
}

JournalResult SessionJournal::Open(const std::filesystem::path& journal_dir, std::string_view session_name)
{
    Close();

    std::error_code ec;
    std::filesystem::create_directories(journal_dir, ec);
    if (ec)
    {
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to create journal directory: " + ec.message(),
        };
    }

    std::string fileName{ session_name };
    if (!fileName.ends_with(".vyj"))
    {
        fileName += ".vyj";
    }

    const std::filesystem::path targetPath = journal_dir / fileName;
    const foundation::io::AppendFileResult openResult = file.Open(targetPath);

    if (openResult != foundation::io::AppendFileResult::Success)
    {
        const std::string_view reason = foundation::io::ToString(openResult);
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to open journal file (" + std::string{ reason } + "): " + targetPath.string(),
        };
    }

    return JournalResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}

void SessionJournal::Close() noexcept
{
    file.Close();
}

bool SessionJournal::IsOpen() const noexcept
{
    return file.IsOpen();
}

const std::filesystem::path& SessionJournal::FilePath() const noexcept
{
    return file.Path();
}

JournalResult SessionJournal::Append(Revision rev,
                                     const ProposerId& proposer,
                                     std::string_view description,
                                     std::span<const ProposalOp> ops)
{
    return appendRecord(rev, proposer, description, ops, false, {}, false, {}, {});
}

JournalResult SessionJournal::Append(Revision rev,
                                     const ProposerId& proposer,
                                     std::string_view description,
                                     std::span<const ProposalOp> ops,
                                     std::span<const JournalAssetImage> post_assets,
                                     std::span<const AssetId> deleted_assets)
{
    return appendRecord(rev, proposer, description, ops, false, {}, true, post_assets, deleted_assets);
}

JournalResult SessionJournal::Append(Revision rev,
                                     const ProposerId& proposer,
                                     std::string_view description,
                                     std::span<const ProposalOp> ops,
                                     std::span<const JournalPreState> pre_assets,
                                     std::span<const JournalAssetImage> post_assets,
                                     std::span<const AssetId> deleted_assets)
{
    return appendRecord(rev, proposer, description, ops, true, pre_assets, true, post_assets, deleted_assets);
}

JournalResult SessionJournal::appendRecord(Revision rev,
                                           const ProposerId& proposer,
                                           std::string_view description,
                                           std::span<const ProposalOp> ops,
                                           bool has_pre_state,
                                           std::span<const JournalPreState> pre_assets,
                                           bool has_post_state,
                                           std::span<const JournalAssetImage> post_assets,
                                           std::span<const AssetId> deleted_assets)
{
    if (!IsOpen())
    {
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Journal is not open.",
        };
    }

    Json opsJson = Json::array();
    for (const ProposalOp& op : ops)
    {
        opsJson.push_back(SerializeOp(op));
    }

    Json payload{
        { "rev", rev.Value },
        { "proposer", Json{ { "kind", std::string{ ToString(proposer.Kind) } }, { "name", proposer.Name } } },
        { "desc", std::string{ description } },
        { "ops", std::move(opsJson) },
    };

    if (has_pre_state)
    {
        Json preAssetsJson = Json::array();
        for (const JournalPreState& pre : pre_assets)
        {
            preAssetsJson.push_back(Json{
                { "id", pre.Id.ToUuidString() },
                { "diskPath", pre.DiskPath },
                { "existed", pre.Existed },
                { "hash", pre.Existed ? pre.FileHash.ToHex() : std::string{} },
            });
        }

        payload["preAssets"] = std::move(preAssetsJson);
    }

    if (has_post_state)
    {
        Json postAssetsJson = Json::array();
        for (const JournalAssetImage& img : post_assets)
        {
            postAssetsJson.push_back(Json{
                { "id", img.Id.ToUuidString() },
                { "logicalPath", img.LogicalPath },
                { "diskPath", img.DiskPath },
                { "canonicalJson", img.CanonicalJson },
            });
        }

        Json deletedAssetsJson = Json::array();
        for (const AssetId& id : deleted_assets)
        {
            deletedAssetsJson.push_back(id.ToUuidString());
        }

        payload["postAssets"] = std::move(postAssetsJson);
        payload["deletedAssets"] = std::move(deletedAssetsJson);
    }

    const std::string canonicalPayload = detail::FormatCompactJson(payload);
    const std::string hashHex = ComputeBlake3Hex(canonicalPayload);

    std::string line;
    line.reserve(canonicalPayload.size() + 96);
    line += "{\"payload\":";
    line += canonicalPayload;
    line += ",\"blake3\":\"";
    line += hashHex;
    line += "\"}\n";

    const foundation::io::AppendFileResult writeResult = file.AppendAndFlush(std::string_view{ line });

    if (writeResult != foundation::io::AppendFileResult::Success)
    {
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to write and flush journal record.",
        };
    }

    return JournalResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}

JournalResult SessionJournal::Truncate()
{
    if (!IsOpen())
    {
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Journal is not open.",
        };
    }

    const foundation::io::AppendFileResult truncateResult = file.TruncateAndFlush();

    if (truncateResult != foundation::io::AppendFileResult::Success)
    {
        return JournalResult
        {
            .Code = VerityCode::IoError,
            .Message = "Failed to truncate journal file.",
        };
    }

    return JournalResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}

JournalReplayResult SessionJournal::ReadAll(const std::filesystem::path& journal_dir)
{
    JournalReplayResult result{};
    result.Code = VerityCode::Success;

    std::error_code ec;
    if (!std::filesystem::exists(journal_dir, ec) || !std::filesystem::is_directory(journal_dir, ec))
    {
        return result;
    }

    std::vector<std::filesystem::path> files;
    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(journal_dir, ec))
    {
        if (ec)
        {
            break;
        }

        if (entry.is_regular_file(ec) && entry.path().extension() == ".vyj")
        {
            files.push_back(entry.path());
        }
    }

    std::ranges::sort(files,
                      [](const std::filesystem::path& a, const std::filesystem::path& b)
                      {
                          return a.filename().generic_string() < b.filename().generic_string();
                      });

    for (const std::filesystem::path& path : files)
    {
        const std::optional<std::string> content = foundation::io::ReadTextFile(path);
        if (!content.has_value())
        {
            result.Code = VerityCode::IoError;
            result.Diagnostics.push_back(VerityDiagnostic
            {
                .Severity = DiagnosticSeverity::Error,
                .Code = VerityCode::IoError,
                .Path = path.generic_string(),
                .Message = "Failed to read journal file.",
            });
            continue;
        }

        const std::vector<std::string_view> lines = SplitNonEmptyLines(*content);
        const int32_t lineCount = static_cast<int32_t>(lines.size());

        for (int32_t i = 0; i < lineCount; ++i)
        {
            JournalRecord record{};
            std::string errorMessage;
            if (ParseJournalLine(lines[static_cast<size_t>(i)], record, errorMessage))
            {
                result.Records.push_back(std::move(record));
                continue;
            }

            const bool isTailLine = (i == lineCount - 1);
            if (isTailLine)
            {
                result.DiscardedTailLines += 1;
                result.Diagnostics.push_back(VerityDiagnostic
                {
                    .Severity = DiagnosticSeverity::Warning,
                    .Code = VerityCode::JournalCorrupt,
                    .Path = path.generic_string() + ":" + std::to_string(i + 1),
                    .Message = "Discarded truncated or corrupt tail line: " + errorMessage,
                });
            }
            else
            {
                result.Code = VerityCode::JournalCorrupt;
                result.Diagnostics.push_back(VerityDiagnostic
                {
                    .Severity = DiagnosticSeverity::Error,
                    .Code = VerityCode::JournalCorrupt,
                    .Path = path.generic_string() + ":" + std::to_string(i + 1),
                    .Message = "Corrupt journal record: " + errorMessage,
                });
            }
        }
    }

    return result;
}

JournalResult SessionJournal::ClearDirectory(const std::filesystem::path& journal_dir)
{
    std::error_code ec;
    if (!std::filesystem::exists(journal_dir, ec))
    {
        return JournalResult
        {
            .Code = VerityCode::Success,
            .Message = {},
        };
    }

    for (const std::filesystem::directory_entry& entry : std::filesystem::directory_iterator(journal_dir, ec))
    {
        if (ec)
        {
            return JournalResult
            {
                .Code = VerityCode::IoError,
                .Message = "Failed to enumerate journal directory: " + ec.message(),
            };
        }

        if (entry.is_regular_file(ec) && entry.path().extension() == ".vyj")
        {
            std::error_code removeEc;
            std::filesystem::remove(entry.path(), removeEc);
            if (removeEc)
            {
                return JournalResult
                {
                    .Code = VerityCode::IoError,
                    .Message = "Failed to remove journal file: " + removeEc.message(),
                };
            }
        }
    }

    return JournalResult
    {
        .Code = VerityCode::Success,
        .Message = {},
    };
}
} // namespace vy
