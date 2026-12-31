#pragma once
#ifndef DIAMOND_DOGS_TESTS_VERITY_ACCEPT_TEST_SCHEMA_HPP
#define DIAMOND_DOGS_TESTS_VERITY_ACCEPT_TEST_SCHEMA_HPP
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <algorithm>
#include <cstdint>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace accepttest
{
struct Item
{
    int32_t Value{ 0 };
    std::string Label;
};

inline constexpr std::string_view k_ItemTypeName = "accepttest.Item";
inline constexpr std::string_view k_ItemShortType = "ait";
inline constexpr std::string_view k_DocTypeName = "accepttest.Doc";
inline constexpr std::string_view k_DocShortType = "adc";
inline constexpr int32_t k_MinItemValue = 0;
inline constexpr int32_t k_MaxItemValue = 10000;
} // namespace accepttest

namespace foundation::reflect
{
template<>
struct Describe<accepttest::Item>
{
    using T = accepttest::Item;

    static constexpr std::string_view Name = "accepttest.Item";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Value", &T::Value },
        Field<T, std::string>{ "Label", &T::Label },
    };
};
} // namespace foundation::reflect

namespace accepttest
{
/** @brief Validates that accepttest::Item::Value stays within [k_MinItemValue, k_MaxItemValue]. */
inline void ValidateItem(const void* value, std::vector<vy::VerityDiagnostic>& diagnostics)
{
    const auto* item = static_cast<const Item*>(value);

    if (item == nullptr)
    {
        return;
    }

    if (item->Value < k_MinItemValue || item->Value > k_MaxItemValue)
    {
        vy::VerityDiagnostic diag;
        diag.Severity = vy::DiagnosticSeverity::Error;
        diag.Code = vy::VerityCode::FieldOutOfRange;
        diag.Path = "Value";
        diag.Message = "Value out of range [0, 10000].";
        diagnostics.push_back(std::move(diag));
    }
}

/** @brief Registers accepttest.Item (reflected + validated) and accepttest.Doc (dynamic object map). */
inline bool RegisterAcceptTestTypes(vy::TypeRegistry& registry)
{
    const vy::RegisterResult itemRes =
        registry.Register<Item, foundation::reflect::SchemaHash<Item>()>(
            vy::TypeRegistrationSpec
            {
                .Name = std::string{ k_ItemTypeName },
                .ShortType = std::string{ k_ItemShortType },
                .SchemaVersion = 1,
                .Storage = vy::StorageKind::Leaf,
                .Migrations = {},
                .Validator = &ValidateItem,
            });

    if (!itemRes.Succeeded())
    {
        return false;
    }

    const vy::RegisterResult docRes = registry.RegisterObjectType(
        vy::TypeRegistrationSpec
        {
            .Name = std::string{ k_DocTypeName },
            .ShortType = std::string{ k_DocShortType },
            .SchemaVersion = 1,
            .Storage = vy::StorageKind::Leaf,
            .Migrations = {},
            .Validator = nullptr,
        });

    if (!docRes.Succeeded())
    {
        return false;
    }

    registry.Freeze();
    return true;
}

/** @brief Deterministic SplitMix64 PRNG for seeded acceptance tests. */
class SplitMix64
{
public:
    explicit SplitMix64(uint64_t seed) noexcept :
        state{ seed }
    {
    }

    [[nodiscard]] uint64_t NextU64() noexcept
    {
        uint64_t z = (state += 0x9e3779b97f4a7c15ull);
        z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
        return z ^ (z >> 31u);
    }

    [[nodiscard]] int32_t NextInt(int32_t min_inclusive, int32_t max_inclusive) noexcept
    {
        const uint64_t span = static_cast<uint64_t>(max_inclusive - min_inclusive) + 1u;
        return min_inclusive + static_cast<int32_t>(NextU64() % span);
    }

    [[nodiscard]] vy::AssetId NextAssetId() noexcept
    {
        vy::AssetId id{};
        uint64_t hi = NextU64();
        uint64_t lo = NextU64();

        // Set UUID v4 version and RFC 4122 variant bits so IDs are valid UUIDs.
        hi = (hi & 0xffffffffffff0fffull) | 0x0000000000004000ull;
        lo = (lo & 0x3fffffffffffffffull) | 0x8000000000000000ull;

        id.High = hi;
        id.Low = lo;
        return id;
    }

private:
    uint64_t state{ 0 };
};

inline std::string MakeItemDataJson(int32_t value, std::string_view label)
{
    nlohmann::ordered_json json;
    json["Label"] = std::string{ label };
    json["Value"] = value;
    return json.dump();
}

inline std::string MakeDocDataJson(int32_t score, std::string_view note)
{
    nlohmann::ordered_json json;
    json["items"] = nlohmann::ordered_json::array({ 1, 2 });
    json["note"] = std::string{ note };
    json["objects"] = nlohmann::ordered_json::object();
    json["score"] = score;
    return json.dump();
}

inline std::string ComputeAcceptDiskPath(std::string_view logical_path,
                                         std::string_view name,
                                         const vy::AssetId& id,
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

    const std::string slug = vy::SanitizeSlug(slugSource);
    const std::string fileName = vy::MakeAssetFileName(slug.empty() ? "asset" : slug, id, short_type);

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

inline std::string ShortTypeForName(std::string_view type_name)
{
    if (type_name == k_DocTypeName)
    {
        return std::string{ k_DocShortType };
    }

    return std::string{ k_ItemShortType };
}

inline std::string CompactCanonicalData(const nlohmann::json& data)
{
    return data.dump();
}

inline std::string CanonicalDocumentText(const vy::AssetHeader& header,
                                         const nlohmann::json& data,
                                         const std::vector<vy::AssetLinkEntry>& links)
{
    vy::AssetDocument doc;
    doc.Header = header;
    doc.DataJson = CompactCanonicalData(data);
    doc.Links = links;
    const vy::AssetWriteResult written = vy::WriteAssetDocument(doc);
    return written.Succeeded() ? written.JsonText : std::string{};
}

struct OracleAsset
{
    vy::AssetHeader Header;
    nlohmann::json Data;
    std::vector<vy::AssetLinkEntry> Links;
    std::string LogicalPath;
    std::string DiskPath;
    std::string CanonicalJson;
    vy::BlobDigest ContentHash{};
    vy::Revision AssetRevision{};
    vy::ProposerId LastModifiedBy;
    std::map<uint64_t, vy::ObjectRevisionInfo> ObjectRevisions;

    void RefreshCanonical()
    {
        CanonicalJson = CanonicalDocumentText(Header, Data, Links);
        ContentHash = vy::HashCanonicalJson(CanonicalJson);
    }
};

struct OracleUndoExpectation
{
    vy::AssetId Asset{};
    vy::ObjectId Object{};
    vy::Revision PreRevision{};
    vy::Revision ExpectedRevision{};
};

struct OracleUndoEntry
{
    vy::Revision CommittedRevision{};
    std::vector<vy::ProposalOp> InverseOps;
    std::vector<OracleUndoExpectation> Expectations;
};

struct OracleUndoStack
{
    std::vector<OracleUndoEntry> Undo;
    std::vector<OracleUndoEntry> Redo;
};

/** @brief Direct single-threaded reference oracle mirroring committed Verity state and per-proposer undo stacks. */
class DirectOracle
{
public:
    std::map<vy::AssetId, OracleAsset> Assets;
    std::map<std::string, OracleUndoStack> UndoStacks;
    vy::Revision CurrentRevision{};
    uint64_t NextObjectId{ 100 };

    [[nodiscard]] static std::string ProposerKey(const vy::ProposerId& id)
    {
        return std::to_string(static_cast<uint8_t>(id.Kind)) + ":" + id.Name;
    }

    [[nodiscard]] std::vector<vy::AssetId> SortedAssetIds() const
    {
        std::vector<vy::AssetId> ids;
        ids.reserve(Assets.size());

        for (const auto& [id, _] : Assets)
        {
            ids.push_back(id);
        }

        return ids;
    }

    [[nodiscard]] std::vector<vy::AssetId> SortedIdsOfType(std::string_view type_name) const
    {
        std::vector<vy::AssetId> ids;

        for (const auto& [id, asset] : Assets)
        {
            if (asset.Header.Type == type_name)
            {
                ids.push_back(id);
            }
        }

        return ids;
    }

    [[nodiscard]] std::vector<uint64_t> SortedObjectIds(const vy::AssetId& asset_id) const
    {
        std::vector<uint64_t> result;
        const auto it = Assets.find(asset_id);

        if (it == Assets.end() || !it->second.Data.contains("objects") ||
            !it->second.Data["objects"].is_object())
        {
            return result;
        }

        for (auto objIt = it->second.Data["objects"].begin(); objIt != it->second.Data["objects"].end();
             ++objIt)
        {
            uint64_t parsed = 0;

            tryParseKey(objIt.key(), parsed);

            if (parsed != 0)
            {
                result.push_back(parsed);
            }
        }

        std::sort(result.begin(), result.end());
        return result;
    }

    [[nodiscard]] bool ApplyProposal(const vy::Proposal& proposal, bool record_undo)
    {
        const vy::Revision nextRev{ CurrentRevision.Value + 1u };
        std::map<vy::AssetId, OracleAsset> working = Assets;
        std::vector<vy::ProposalOp> inverseOps;
        inverseOps.reserve(proposal.Ops.size());

        // Check read-set against current oracle revisions.
        if (!checkReadSet(proposal.ReadSet))
        {
            return false;
        }

        for (const vy::ProposalOp& op : proposal.Ops)
        {
            vy::ProposalOp inverse{};

            if (!applySingleOp(working, op, nextRev, proposal.Proposer, inverse))
            {
                return false;
            }

            inverseOps.push_back(std::move(inverse));
        }

        // Validate touched assets and refresh canonical JSON.
        for (auto& [id, asset] : working)
        {
            if (asset.AssetRevision.Value != nextRev.Value)
            {
                continue;
            }

            if (asset.Header.Type == k_ItemTypeName)
            {
                if (!asset.Data.is_object() || !asset.Data.contains("Value") ||
                    !asset.Data["Value"].is_number_integer())
                {
                    return false;
                }

                const int32_t value = asset.Data["Value"].get<int32_t>();

                if (value < k_MinItemValue || value > k_MaxItemValue)
                {
                    return false;
                }
            }

            asset.RefreshCanonical();

            if (asset.CanonicalJson.empty())
            {
                return false;
            }
        }

        std::vector<OracleUndoExpectation> undoExpectations;

        if (record_undo)
        {
            undoExpectations = buildUndoExpectations(Assets, inverseOps, nextRev);
        }

        Assets = std::move(working);
        CurrentRevision = nextRev;

        if (record_undo)
        {
            OracleUndoStack& stack = UndoStacks[ProposerKey(proposal.Proposer)];
            std::reverse(inverseOps.begin(), inverseOps.end());
            stack.Undo.push_back(
                OracleUndoEntry{ nextRev, std::move(inverseOps), std::move(undoExpectations) });
            stack.Redo.clear();
        }

        return true;
    }

    [[nodiscard]] bool Undo(const vy::ProposerId& proposer)
    {
        auto stackIt = UndoStacks.find(ProposerKey(proposer));

        if (stackIt == UndoStacks.end() || stackIt->second.Undo.empty())
        {
            return false;
        }

        return applyUndoOrRedo(proposer, stackIt->second.Undo, stackIt->second.Redo);
    }

    [[nodiscard]] bool Redo(const vy::ProposerId& proposer)
    {
        auto stackIt = UndoStacks.find(ProposerKey(proposer));

        if (stackIt == UndoStacks.end() || stackIt->second.Redo.empty())
        {
            return false;
        }

        return applyUndoOrRedo(proposer, stackIt->second.Redo, stackIt->second.Undo);
    }

private:
    [[nodiscard]] bool applyUndoOrRedo(const vy::ProposerId& proposer,
                                       std::vector<OracleUndoEntry>& source,
                                       std::vector<OracleUndoEntry>& target)
    {
        const OracleUndoEntry& entry = source.back();

        if (!checkExpectations(entry.Expectations))
        {
            return false;
        }

        const vy::Revision nextRev{ CurrentRevision.Value + 1u };
        std::map<vy::AssetId, OracleAsset> working = Assets;
        std::vector<vy::ProposalOp> reverseOps;
        reverseOps.reserve(entry.InverseOps.size());

        for (const vy::ProposalOp& op : entry.InverseOps)
        {
            vy::ProposalOp reverseOp{};

            if (!applySingleOp(working, op, nextRev, proposer, reverseOp))
            {
                return false;
            }

            reverseOps.push_back(std::move(reverseOp));
        }

        for (auto& [id, asset] : working)
        {
            if (asset.AssetRevision.Value == nextRev.Value)
            {
                asset.RefreshCanonical();

                if (asset.CanonicalJson.empty())
                {
                    return false;
                }
            }
        }

        std::vector<OracleUndoExpectation> newExpectations =
            buildUndoExpectations(Assets, reverseOps, nextRev);
        std::vector<OracleUndoExpectation> poppedExpectations = entry.Expectations;

        Assets = std::move(working);
        CurrentRevision = nextRev;
        source.pop_back();
        advanceOlderExpectations(source, poppedExpectations, newExpectations, nextRev);
        std::reverse(reverseOps.begin(), reverseOps.end());
        target.push_back(OracleUndoEntry{ nextRev, std::move(reverseOps), std::move(newExpectations) });
        return true;
    }

    [[nodiscard]] bool checkExpectations(const std::vector<OracleUndoExpectation>& expectations) const noexcept
    {
        std::vector<vy::ReadSetEntry> readSet;
        readSet.reserve(expectations.size());

        for (const OracleUndoExpectation& exp : expectations)
        {
            readSet.push_back(vy::ReadSetEntry
            {
                .Asset = exp.Asset,
                .Object = exp.Object,
                .ReadRevision = exp.ExpectedRevision,
            });
        }

        return checkReadSet(readSet);
    }

    [[nodiscard]] bool checkReadSet(const std::vector<vy::ReadSetEntry>& read_set) const noexcept
    {
        for (const vy::ReadSetEntry& entry : read_set)
        {
            const auto assetIt = Assets.find(entry.Asset);

            if (assetIt == Assets.end())
            {
                if (entry.ReadRevision.Value != 0)
                {
                    return false;
                }

                continue;
            }

            if (entry.Object.IsValid())
            {
                const auto objRevIt = assetIt->second.ObjectRevisions.find(entry.Object.Value);
                const uint64_t actual =
                    objRevIt != assetIt->second.ObjectRevisions.end() ? objRevIt->second.Rev.Value : 0u;

                if (actual != entry.ReadRevision.Value)
                {
                    return false;
                }
            }
            else if (assetIt->second.AssetRevision.Value != entry.ReadRevision.Value)
            {
                return false;
            }
        }

        return true;
    }

    [[nodiscard]] static vy::Revision revisionOf(const std::map<vy::AssetId, OracleAsset>& assets,
                                                 const vy::AssetId& asset,
                                                 vy::ObjectId object) noexcept
    {
        const auto assetIt = assets.find(asset);

        if (assetIt == assets.end())
        {
            return vy::Revision{ 0 };
        }

        if (object.IsValid())
        {
            const auto objRevIt = assetIt->second.ObjectRevisions.find(object.Value);
            return objRevIt != assetIt->second.ObjectRevisions.end() ? objRevIt->second.Rev : vy::Revision{ 0 };
        }

        return assetIt->second.AssetRevision;
    }

    static void upsertUndoExpectation(std::vector<OracleUndoExpectation>& expectations,
                                      const std::map<vy::AssetId, OracleAsset>& pre_assets,
                                      const vy::AssetId& asset,
                                      vy::ObjectId object,
                                      vy::Revision expected_revision)
    {
        for (OracleUndoExpectation& existing : expectations)
        {
            if (existing.Asset == asset && existing.Object == object)
            {
                existing.ExpectedRevision = expected_revision;
                return;
            }
        }

        expectations.push_back(OracleUndoExpectation
        {
            .Asset = asset,
            .Object = object,
            .PreRevision = revisionOf(pre_assets, asset, object),
            .ExpectedRevision = expected_revision,
        });
    }

    static std::vector<OracleUndoExpectation> buildUndoExpectations(
        const std::map<vy::AssetId, OracleAsset>& pre_assets,
        const std::vector<vy::ProposalOp>& inverse_ops,
        vy::Revision committed_rev)
    {
        // Mirrors Committer::buildUndoExpectations / ExpectedUndoRevisionForMutation:
        // OpCreateAsset (inverse of delete) expects the asset to remain absent (rev 0).
        // All other inverses expect the asset/object to remain at committed_rev.
        std::vector<OracleUndoExpectation> expectations;
        expectations.reserve(inverse_ops.size());

        for (const vy::ProposalOp& op : inverse_ops)
        {
            if (const auto* create = std::get_if<vy::OpCreateAsset>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, create->Asset, vy::ObjectId{ 0 }, vy::Revision{ 0 });
            }
            else if (const auto* del = std::get_if<vy::OpDeleteAsset>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, del->Asset, vy::ObjectId{ 0 }, committed_rev);
            }
            else if (const auto* move = std::get_if<vy::OpMoveAsset>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, move->Asset, vy::ObjectId{ 0 }, committed_rev);
            }
            else if (const auto* setField = std::get_if<vy::OpSetField>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, setField->Asset, setField->Object, committed_rev);
            }
            else if (const auto* addObj = std::get_if<vy::OpAddObject>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, addObj->Asset, addObj->Object, committed_rev);
            }
            else if (const auto* remObj = std::get_if<vy::OpRemoveObject>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, remObj->Asset, remObj->Object, committed_rev);
            }
            else if (const auto* resize = std::get_if<vy::OpResizeSequence>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, resize->Asset, resize->Object, committed_rev);
            }
            else if (const auto* emplace = std::get_if<vy::OpEmplaceOptional>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, emplace->Asset, emplace->Object, committed_rev);
            }
            else if (const auto* reset = std::get_if<vy::OpResetOptional>(&op))
            {
                upsertUndoExpectation(expectations, pre_assets, reset->Asset, reset->Object, committed_rev);
            }
        }

        return expectations;
    }

    static void advanceOlderExpectations(std::vector<OracleUndoEntry>& source,
                                         const std::vector<OracleUndoExpectation>& popped_expectations,
                                         const std::vector<OracleUndoExpectation>& new_expectations,
                                         vy::Revision new_rev)
    {
        for (const OracleUndoExpectation& popped : popped_expectations)
        {
            vy::Revision newExpectedRevForObj = new_rev;

            for (const OracleUndoExpectation& created : new_expectations)
            {
                if (created.Asset == popped.Asset && created.Object == popped.Object)
                {
                    newExpectedRevForObj = created.ExpectedRevision;
                    break;
                }
            }

            for (int64_t idx = static_cast<int64_t>(source.size()) - 1; idx >= 0; --idx)
            {
                bool foundInEntry = false;

                for (OracleUndoExpectation& olderExp : source[static_cast<size_t>(idx)].Expectations)
                {
                    if (olderExp.Asset == popped.Asset && olderExp.Object == popped.Object)
                    {
                        if (olderExp.ExpectedRevision == popped.PreRevision)
                        {
                            olderExp.ExpectedRevision = newExpectedRevForObj;
                        }

                        foundInEntry = true;
                        break;
                    }
                }

                if (foundInEntry)
                {
                    break;
                }
            }
        }
    }
    static void tryParseKey(std::string_view key, uint64_t& out_value) noexcept
    {
        uint64_t value = 0;

        for (char ch : key)
        {
            if (ch < '0' || ch > '9')
            {
                out_value = 0;
                return;
            }

            value = value * 10u + static_cast<uint64_t>(ch - '0');
        }

        out_value = value;
    }

    static bool applySingleOp(std::map<vy::AssetId, OracleAsset>& working,
                              const vy::ProposalOp& op,
                              vy::Revision next_rev,
                              const vy::ProposerId& proposer,
                              vy::ProposalOp& out_inverse)
    {
        if (const auto* create = std::get_if<vy::OpCreateAsset>(&op))
        {
            if (working.find(create->Asset) != working.end())
            {
                return false;
            }

            nlohmann::json parsed = nlohmann::json::parse(create->InitialDataJson, nullptr, false);

            if (parsed.is_discarded() || !parsed.is_object())
            {
                return false;
            }

            OracleAsset asset;
            asset.Header.FormatVersion = 1;
            asset.Header.Type = create->Type;
            asset.Header.SchemaVersion = 1;
            asset.Header.Id = create->Asset;
            asset.Header.Name = create->Name;
            asset.Header.Tags = create->Tags;
            asset.Header.Prototype = create->Prototype;
            asset.Data = std::move(parsed);
            asset.LogicalPath = create->LogicalPath;
            asset.DiskPath = ComputeAcceptDiskPath(
                create->LogicalPath,
                create->Name,
                create->Asset,
                ShortTypeForName(create->Type));
            asset.AssetRevision = next_rev;
            asset.LastModifiedBy = proposer;
            asset.RefreshCanonical();
            working[create->Asset] = std::move(asset);
            out_inverse = vy::OpDeleteAsset{ create->Asset };
            return true;
        }

        if (const auto* del = std::get_if<vy::OpDeleteAsset>(&op))
        {
            const auto it = working.find(del->Asset);

            if (it == working.end())
            {
                return false;
            }

            vy::OpCreateAsset inv;
            inv.Asset = it->second.Header.Id;
            inv.Type = it->second.Header.Type;
            inv.LogicalPath = it->second.LogicalPath;
            inv.Name = it->second.Header.Name;
            inv.InitialDataJson = CompactCanonicalData(it->second.Data);
            inv.Tags = it->second.Header.Tags;
            inv.Prototype = it->second.Header.Prototype;
            working.erase(it);
            out_inverse = std::move(inv);
            return true;
        }

        if (const auto* move = std::get_if<vy::OpMoveAsset>(&op))
        {
            const auto it = working.find(move->Asset);

            if (it == working.end() || move->NewLogicalPath.empty())
            {
                return false;
            }

            const std::string oldPath = it->second.LogicalPath;
            it->second.LogicalPath = move->NewLogicalPath;
            it->second.DiskPath = ComputeAcceptDiskPath(
                move->NewLogicalPath,
                it->second.Header.Name,
                it->second.Header.Id,
                ShortTypeForName(it->second.Header.Type));
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            out_inverse = vy::OpMoveAsset{ move->Asset, oldPath };
            return true;
        }

        if (const auto* setField = std::get_if<vy::OpSetField>(&op))
        {
            const auto it = working.find(setField->Asset);

            if (it == working.end())
            {
                return false;
            }

            nlohmann::json parsed = nlohmann::json::parse(setField->ValueJson, nullptr, false);

            if (parsed.is_discarded())
            {
                return false;
            }

            nlohmann::json* targetParent = &it->second.Data;

            if (setField->Object.IsValid())
            {
                if (!it->second.Data.contains("objects") || !it->second.Data["objects"].is_object())
                {
                    return false;
                }

                const std::string objKey = std::to_string(setField->Object.Value);

                if (!it->second.Data["objects"].contains(objKey))
                {
                    return false;
                }

                targetParent = &it->second.Data["objects"][objKey];
            }

            const std::string oldJson = targetParent->contains(setField->FieldPath)
                                            ? (*targetParent)[setField->FieldPath].dump()
                                            : std::string{};
            (*targetParent)[setField->FieldPath] = std::move(parsed);
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;

            if (setField->Object.IsValid())
            {
                it->second.ObjectRevisions[setField->Object.Value] =
                    vy::ObjectRevisionInfo{ next_rev, proposer };
            }

            out_inverse = vy::OpSetField{
                setField->Asset,
                setField->Object,
                setField->FieldPath,
                oldJson.empty() ? std::string{ "null" } : oldJson,
            };
            return true;
        }

        if (const auto* addObj = std::get_if<vy::OpAddObject>(&op))
        {
            const auto it = working.find(addObj->Asset);

            if (it == working.end() || !addObj->Object.IsValid())
            {
                return false;
            }

            nlohmann::json parsed = nlohmann::json::parse(addObj->ObjectJson, nullptr, false);

            if (parsed.is_discarded())
            {
                return false;
            }

            if (!it->second.Data.contains("objects"))
            {
                it->second.Data["objects"] = nlohmann::json::object();
            }

            const std::string objKey = std::to_string(addObj->Object.Value);

            if (it->second.Data["objects"].contains(objKey))
            {
                return false;
            }

            it->second.Data["objects"][objKey] = std::move(parsed);
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            it->second.ObjectRevisions[addObj->Object.Value] =
                vy::ObjectRevisionInfo{ next_rev, proposer };
            out_inverse = vy::OpRemoveObject{ addObj->Asset, addObj->Object };
            return true;
        }

        if (const auto* remObj = std::get_if<vy::OpRemoveObject>(&op))
        {
            const auto it = working.find(remObj->Asset);

            if (it == working.end() || !remObj->Object.IsValid())
            {
                return false;
            }

            if (!it->second.Data.contains("objects") || !it->second.Data["objects"].is_object())
            {
                return false;
            }

            const std::string objKey = std::to_string(remObj->Object.Value);

            if (!it->second.Data["objects"].contains(objKey))
            {
                return false;
            }

            const std::string oldJson = it->second.Data["objects"][objKey].dump();
            it->second.Data["objects"].erase(objKey);
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            it->second.ObjectRevisions[remObj->Object.Value] =
                vy::ObjectRevisionInfo{ next_rev, proposer };
            out_inverse = vy::OpAddObject{ remObj->Asset, remObj->Object, oldJson };
            return true;
        }

        if (const auto* resize = std::get_if<vy::OpResizeSequence>(&op))
        {
            const auto it = working.find(resize->Asset);

            if (it == working.end() || resize->NewSize < 0)
            {
                return false;
            }

            if (!it->second.Data.contains(resize->FieldPath) ||
                !it->second.Data[resize->FieldPath].is_array())
            {
                return false;
            }

            nlohmann::json& arr = it->second.Data[resize->FieldPath];
            const std::string oldJson = arr.dump();
            const size_t targetSize = static_cast<size_t>(resize->NewSize);

            while (arr.size() < targetSize)
            {
                arr.push_back(nullptr);
            }

            while (arr.size() > targetSize)
            {
                arr.erase(arr.end() - 1);
            }

            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            out_inverse = vy::OpSetField{ resize->Asset, resize->Object, resize->FieldPath, oldJson };
            return true;
        }

        if (const auto* emplace = std::get_if<vy::OpEmplaceOptional>(&op))
        {
            const auto it = working.find(emplace->Asset);

            if (it == working.end())
            {
                return false;
            }

            nlohmann::json parsed = nlohmann::json::parse(emplace->ValueJson, nullptr, false);

            if (parsed.is_discarded())
            {
                return false;
            }

            const bool wasAbsent = !it->second.Data.contains(emplace->FieldPath);
            const bool wasNull = !wasAbsent && it->second.Data[emplace->FieldPath].is_null();
            const std::string oldJson = (wasAbsent || wasNull)
                                            ? std::string{ "null" }
                                            : it->second.Data[emplace->FieldPath].dump();
            it->second.Data[emplace->FieldPath] = std::move(parsed);
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;

            if (wasAbsent)
            {
                out_inverse = vy::OpResetOverride{ emplace->Asset, emplace->FieldPath };
            }
            else if (wasNull)
            {
                out_inverse = vy::OpResetOptional{ emplace->Asset, emplace->Object, emplace->FieldPath };
            }
            else
            {
                out_inverse = vy::OpSetField{ emplace->Asset, emplace->Object, emplace->FieldPath, oldJson };
            }

            return true;
        }

        if (const auto* reset = std::get_if<vy::OpResetOptional>(&op))
        {
            const auto it = working.find(reset->Asset);

            if (it == working.end() || !it->second.Data.contains(reset->FieldPath))
            {
                return false;
            }

            const std::string oldJson = it->second.Data[reset->FieldPath].dump();
            it->second.Data[reset->FieldPath] = nullptr;
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            out_inverse = vy::OpEmplaceOptional{ reset->Asset, reset->Object, reset->FieldPath, oldJson };
            return true;
        }

        if (const auto* resetOverride = std::get_if<vy::OpResetOverride>(&op))
        {
            const auto it = working.find(resetOverride->Asset);

            if (it == working.end() || !it->second.Data.contains(resetOverride->FieldPath))
            {
                return false;
            }

            const std::string oldJson = it->second.Data[resetOverride->FieldPath].dump();
            it->second.Data.erase(resetOverride->FieldPath);
            it->second.AssetRevision = next_rev;
            it->second.LastModifiedBy = proposer;
            out_inverse = vy::OpSetField{
                resetOverride->Asset,
                vy::ObjectId{ 0 },
                resetOverride->FieldPath,
                oldJson,
            };
            return true;
        }

        return false;
    }
};

enum class SeededActionKind : uint8_t
{
    Invalid = 0,
    Proposal,
    Undo,
    Redo,
};

struct SeededAction
{
    SeededActionKind Kind{ SeededActionKind::Invalid };
    vy::ProposerId Proposer;
    vy::Proposal Proposal;
    bool ExpectStale{ false };
    bool ExpectInvalid{ false };
};

/** @brief Generates the next deterministic proposal, undo, or redo action from the PRNG and oracle state. */
inline SeededAction GenerateSeededAction(SplitMix64& rng,
                                         DirectOracle& oracle,
                                         const std::vector<vy::ProposerId>& proposers,
                                         int32_t step_index)
{
    SeededAction action;
    const int32_t proposerIdx = rng.NextInt(0, static_cast<int32_t>(proposers.size()) - 1);
    action.Proposer = proposers[static_cast<size_t>(proposerIdx)];

    const std::vector<vy::AssetId> itemIds = oracle.SortedIdsOfType(k_ItemTypeName);
    const std::vector<vy::AssetId> docIds = oracle.SortedIdsOfType(k_DocTypeName);
    const std::vector<vy::AssetId> allIds = oracle.SortedAssetIds();

    // Seed initial assets early so the pool stays lively.
    if (itemIds.size() < 2u)
    {
        action.Kind = SeededActionKind::Proposal;
        action.Proposal.Proposer = action.Proposer;
        action.Proposal.Description = "seed item " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpCreateAsset
        {
            .Asset = rng.NextAssetId(),
            .Type = std::string{ k_ItemTypeName },
            .LogicalPath = "items/item_" + std::to_string(step_index),
            .Name = "Item " + std::to_string(step_index),
            .InitialDataJson = MakeItemDataJson(rng.NextInt(0, 500), "init"),
            .Tags = { "item", (step_index % 2 == 0) ? "even" : "odd" },
            .Prototype = std::nullopt,
        });
        return action;
    }

    if (docIds.size() < 2u)
    {
        action.Kind = SeededActionKind::Proposal;
        action.Proposal.Proposer = action.Proposer;
        action.Proposal.Description = "seed doc " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpCreateAsset
        {
            .Asset = rng.NextAssetId(),
            .Type = std::string{ k_DocTypeName },
            .LogicalPath = "docs/doc_" + std::to_string(step_index),
            .Name = "Doc " + std::to_string(step_index),
            .InitialDataJson = MakeDocDataJson(rng.NextInt(0, 100), "initial"),
            .Tags = { "doc" },
            .Prototype = std::nullopt,
        });
        return action;
    }

    const int32_t roll = rng.NextInt(0, 99);
    action.Kind = SeededActionKind::Proposal;
    action.Proposal.Proposer = action.Proposer;

    if (roll < 10)
    {
        // Create Item or Doc.
        const bool makeItem = (rng.NextInt(0, 1) == 0);
        const vy::AssetId id = rng.NextAssetId();
        action.Proposal.Description = "create " + std::to_string(step_index);

        if (makeItem)
        {
            action.Proposal.Ops.push_back(vy::OpCreateAsset
            {
                .Asset = id,
                .Type = std::string{ k_ItemTypeName },
                .LogicalPath = "items/item_" + std::to_string(step_index),
                .Name = "Item " + std::to_string(step_index),
                .InitialDataJson = MakeItemDataJson(rng.NextInt(0, 5000), "lbl"),
                .Tags = { "item", (step_index % 2 == 0) ? "even" : "odd" },
                .Prototype = std::nullopt,
            });
        }
        else
        {
            action.Proposal.Ops.push_back(vy::OpCreateAsset
            {
                .Asset = id,
                .Type = std::string{ k_DocTypeName },
                .LogicalPath = "docs/doc_" + std::to_string(step_index),
                .Name = "Doc " + std::to_string(step_index),
                .InitialDataJson = MakeDocDataJson(rng.NextInt(0, 200), "note"),
                .Tags = { "doc" },
                .Prototype = std::nullopt,
            });
        }
    }
    else if (roll < 28)
    {
        // Valid OpSetField on Item.
        const vy::AssetId target =
            itemIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(itemIds.size()) - 1))];
        const int32_t nextVal = rng.NextInt(k_MinItemValue, k_MaxItemValue);
        action.Proposal.Description = "set item value " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpSetField
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(nextVal),
        });
    }
    else if (roll < 34)
    {
        // Deliberate invalid-range OpSetField on Item (must be refused).
        const vy::AssetId target =
            itemIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(itemIds.size()) - 1))];
        action.ExpectInvalid = true;
        action.Proposal.Description = "invalid value " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpSetField
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(k_MaxItemValue + rng.NextInt(1, 500)),
        });
    }
    else if (roll < 40)
    {
        // Deliberate stale-readset OpSetField on Item (must return Stale).
        const vy::AssetId target =
            itemIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(itemIds.size()) - 1))];
        const uint64_t actualRev = oracle.Assets[target].AssetRevision.Value;
        action.ExpectStale = true;
        action.Proposal.Description = "stale readset " + std::to_string(step_index);
        action.Proposal.ReadSet.push_back(vy::ReadSetEntry
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .ReadRevision = vy::Revision{ actualRev > 0 ? actualRev - 1u : 999999u },
        });
        action.Proposal.Ops.push_back(vy::OpSetField
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "Value",
            .ValueJson = vy::MakeIntJson(rng.NextInt(0, 500)),
        });
    }
    else if (roll < 52)
    {
        // OpAddObject on Doc.
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        const vy::ObjectId newObj{ oracle.NextObjectId++ };
        nlohmann::ordered_json objJson;
        objJson["weight"] = rng.NextInt(1, 100);
        action.Proposal.Description = "add object " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpAddObject
        {
            .Asset = target,
            .Object = newObj,
            .ObjectJson = objJson.dump(),
        });
    }
    else if (roll < 62)
    {
        // OpSetField on an existing object in Doc (or score if no objects exist).
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        const std::vector<uint64_t> objs = oracle.SortedObjectIds(target);

        if (!objs.empty())
        {
            const uint64_t objId =
                objs[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(objs.size()) - 1))];
            action.Proposal.Description = "edit object " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpSetField
            {
                .Asset = target,
                .Object = vy::ObjectId{ objId },
                .FieldPath = "weight",
                .ValueJson = vy::MakeIntJson(rng.NextInt(1, 999)),
            });
        }
        else
        {
            action.Proposal.Description = "set doc score " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpSetField
            {
                .Asset = target,
                .Object = vy::ObjectId{ 0 },
                .FieldPath = "score",
                .ValueJson = vy::MakeIntJson(rng.NextInt(0, 999)),
            });
        }
    }
    else if (roll < 70)
    {
        // OpRemoveObject on Doc (or score fallback).
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        const std::vector<uint64_t> objs = oracle.SortedObjectIds(target);

        if (!objs.empty())
        {
            const uint64_t objId =
                objs[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(objs.size()) - 1))];
            action.Proposal.Description = "remove object " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpRemoveObject
            {
                .Asset = target,
                .Object = vy::ObjectId{ objId },
            });
        }
        else
        {
            action.Proposal.Description = "set doc score " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpSetField
            {
                .Asset = target,
                .Object = vy::ObjectId{ 0 },
                .FieldPath = "score",
                .ValueJson = vy::MakeIntJson(rng.NextInt(0, 500)),
            });
        }
    }
    else if (roll < 77)
    {
        // OpResizeSequence on Doc.
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        action.Proposal.Description = "resize sequence " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpResizeSequence
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "items",
            .NewSize = rng.NextInt(0, 6),
        });
    }
    else if (roll < 83)
    {
        // OpEmplaceOptional on Doc.
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        action.Proposal.Description = "emplace opt " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpEmplaceOptional
        {
            .Asset = target,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "optNote",
            .ValueJson = vy::MakeStringJson("note_" + std::to_string(step_index)),
        });
    }
    else if (roll < 88)
    {
        // OpResetOptional on Doc (if present).
        const vy::AssetId target =
            docIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(docIds.size()) - 1))];
        const auto docIt = oracle.Assets.find(target);

        if (docIt != oracle.Assets.end() && docIt->second.Data.contains("optNote"))
        {
            action.Proposal.Description = "reset opt " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpResetOptional
            {
                .Asset = target,
                .Object = vy::ObjectId{ 0 },
                .FieldPath = "optNote",
            });
        }
        else
        {
            action.Proposal.Description = "emplace opt fallback " + std::to_string(step_index);
            action.Proposal.Ops.push_back(vy::OpEmplaceOptional
            {
                .Asset = target,
                .Object = vy::ObjectId{ 0 },
                .FieldPath = "optNote",
                .ValueJson = vy::MakeStringJson("fallback_" + std::to_string(step_index)),
            });
        }
    }
    else if (roll < 93)
    {
        // OpMoveAsset.
        const vy::AssetId target =
            allIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(allIds.size()) - 1))];
        action.Proposal.Description = "move " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpMoveAsset
        {
            .Asset = target,
            .NewLogicalPath = "moved/asset_" + std::to_string(step_index),
        });
    }
    else if (roll < 96 && allIds.size() > 4u)
    {
        // OpDeleteAsset.
        const vy::AssetId target =
            allIds[static_cast<size_t>(rng.NextInt(0, static_cast<int32_t>(allIds.size()) - 1))];
        action.Proposal.Description = "delete " + std::to_string(step_index);
        action.Proposal.Ops.push_back(vy::OpDeleteAsset{ .Asset = target });
    }
    else if (roll < 98)
    {
        action.Kind = SeededActionKind::Undo;
    }
    else
    {
        action.Kind = SeededActionKind::Redo;
    }

    return action;
}
} // namespace accepttest

#endif // !DIAMOND_DOGS_TESTS_VERITY_ACCEPT_TEST_SCHEMA_HPP
