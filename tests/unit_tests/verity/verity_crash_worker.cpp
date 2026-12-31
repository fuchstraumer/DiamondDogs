#include "AcceptTestSchema.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <variant>
#include <vector>

namespace
{
bool ParseInt32(std::string_view text, int32_t& out_value) noexcept
{
    if (text.empty())
    {
        return false;
    }

    int32_t parsed = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), parsed);

    if (res.ec != std::errc{} || res.ptr != text.data() + text.size())
    {
        return false;
    }

    out_value = parsed;
    return true;
}

bool ParseUint64(std::string_view text, uint64_t& out_value) noexcept
{
    if (text.empty())
    {
        return false;
    }

    uint64_t parsed = 0;
    const auto res = std::from_chars(text.data(), text.data() + text.size(), parsed);

    if (res.ec != std::errc{} || res.ptr != text.data() + text.size())
    {
        return false;
    }

    out_value = parsed;
    return true;
}

void SeedOracleFromSnapshot(const vy::Snapshot& snap, accepttest::DirectOracle& oracle)
{
    oracle.Assets.clear();
    oracle.CurrentRevision = snap.CommitRevision;

    const std::vector<const vy::AssetSnapshot*> assets = snap.ListSortedById();

    for (const vy::AssetSnapshot* asset : assets)
    {
        accepttest::OracleAsset entry;
        entry.Header = asset->Document.Header;
        entry.Data = nlohmann::json::parse(asset->Document.DataJson, nullptr, false);

        if (entry.Data.is_discarded())
        {
            entry.Data = nlohmann::json::object();
        }

        entry.Links = asset->Document.Links;
        entry.LogicalPath = asset->LogicalPath;
        entry.DiskPath = asset->DiskPath;
        entry.CanonicalJson = asset->CanonicalJson;
        entry.ContentHash = asset->ContentHash;
        entry.AssetRevision = asset->AssetRevision;
        entry.LastModifiedBy = asset->LastModifiedBy;

        if (entry.Data.contains("objects") && entry.Data["objects"].is_object())
        {
            for (auto it = entry.Data["objects"].begin(); it != entry.Data["objects"].end(); ++it)
            {
                uint64_t objNum = 0;

                if (ParseUint64(it.key(), objNum) && objNum != 0)
                {
                    if (const auto rev = asset->FindObjectRevision(vy::ObjectId{ objNum }))
                    {
                        entry.ObjectRevisions[objNum] = *rev;
                    }

                    if (objNum >= oracle.NextObjectId)
                    {
                        oracle.NextObjectId = objNum + 1u;
                    }
                }
            }
        }

        oracle.Assets[entry.Header.Id] = std::move(entry);
    }
}

std::string DescribeActionTarget(const vy::Snapshot& snap,
                                 const accepttest::SeededAction& action,
                                 std::string& out_kind)
{
    if (action.Kind != accepttest::SeededActionKind::Proposal || action.Proposal.Ops.empty())
    {
        out_kind = (action.Kind == accepttest::SeededActionKind::Undo) ? "UNDO" : "REDO";
        return "none none";
    }

    const vy::ProposalOp& first = action.Proposal.Ops.front();

    if (const auto* del = std::get_if<vy::OpDeleteAsset>(&first))
    {
        out_kind = "DEL";
        return del->Asset.ToUuidString() + " deleted";
    }

    vy::AssetId assetId{};

    if (const auto* create = std::get_if<vy::OpCreateAsset>(&first))
    {
        out_kind = "CREATE";
        assetId = create->Asset;
    }
    else if (const auto* move = std::get_if<vy::OpMoveAsset>(&first))
    {
        out_kind = "MOVE";
        assetId = move->Asset;
    }
    else if (const auto* setField = std::get_if<vy::OpSetField>(&first))
    {
        out_kind = "SET";
        assetId = setField->Asset;
    }
    else if (const auto* addObj = std::get_if<vy::OpAddObject>(&first))
    {
        out_kind = "ADDOBJ";
        assetId = addObj->Asset;
    }
    else if (const auto* remObj = std::get_if<vy::OpRemoveObject>(&first))
    {
        out_kind = "REMOBJ";
        assetId = remObj->Asset;
    }
    else if (const auto* resize = std::get_if<vy::OpResizeSequence>(&first))
    {
        out_kind = "RESIZE";
        assetId = resize->Asset;
    }
    else if (const auto* emplace = std::get_if<vy::OpEmplaceOptional>(&first))
    {
        out_kind = "EMPLACE";
        assetId = emplace->Asset;
    }
    else if (const auto* reset = std::get_if<vy::OpResetOptional>(&first))
    {
        out_kind = "RESET";
        assetId = reset->Asset;
    }
    else
    {
        out_kind = "OTHER";
        return "none none";
    }

    const vy::AssetSnapshot* found = snap.Find(assetId);

    if (found == nullptr)
    {
        return assetId.ToUuidString() + " missing";
    }

    return assetId.ToUuidString() + " " + found->ContentHash.ToHex();
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 5)
    {
        std::cerr << "usage: verity_crash_worker <project_dir> <seed> <count> <debounce_ms>\n";
        return 2;
    }

    const std::filesystem::path projectDir{ argv[1] };
    uint64_t seed = 0;
    int32_t count = 0;
    int32_t debounceMs = 0;

    if (!ParseUint64(argv[2], seed) || !ParseInt32(argv[3], count) || !ParseInt32(argv[4], debounceMs) ||
        count < 0 || debounceMs < 1)
    {
        std::cerr << "invalid arguments\n";
        return 2;
    }

    vy::TypeRegistry registry;

    if (!accepttest::RegisterAcceptTestTypes(registry))
    {
        std::cerr << "failed to register accept test types\n";
        return 3;
    }

    vy::HostOptions options;
    options.WriteDebounceMs = debounceMs;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    vy::VerityHost host;
    const vy::HostOpenResult openRes = host.Open(projectDir, registry, options);

    if (!openRes.Succeeded())
    {
        std::cerr << "failed to open host\n";
        return 4;
    }

    accepttest::DirectOracle oracle;
    {
        vy::SnapshotHandle initialSnap = host.ReadSnapshot();
        SeedOracleFromSnapshot(*initialSnap, oracle);
        initialSnap.Reset();
    }

    const std::vector<vy::ProposerId> proposers
    {
        vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "editor" },
        vy::ProposerId{ .Kind = vy::ProposerKind::Agent, .Name = "agent" },
    };

    accepttest::SplitMix64 rng{ seed };

    std::cout << "BASE " << oracle.CurrentRevision.Value << " " << oracle.Assets.size() << '\n';
    std::cout.flush();

    for (int32_t opIndex = 0; opIndex < count; ++opIndex)
    {
        accepttest::SeededAction action =
            accepttest::GenerateSeededAction(rng, oracle, proposers, opIndex);
        vy::CommitResult result;

        switch (action.Kind)
        {
        case accepttest::SeededActionKind::Proposal:
            result = host.GetCommitter().Submit(action.Proposal);
            break;
        case accepttest::SeededActionKind::Undo:
            result = host.GetCommitter().Undo(action.Proposer);
            break;
        case accepttest::SeededActionKind::Redo:
            result = host.GetCommitter().Redo(action.Proposer);
            break;
        default:
            break;
        }

        if (result.Succeeded())
        {
            if (action.Kind == accepttest::SeededActionKind::Proposal)
            {
                const bool ok = oracle.ApplyProposal(action.Proposal, true);

                if (!ok)
                {
                    std::cerr << "oracle desync on proposal " << opIndex << '\n';
                    return 5;
                }
            }
            else if (action.Kind == accepttest::SeededActionKind::Undo)
            {
                (void)oracle.Undo(action.Proposer);
            }
            else if (action.Kind == accepttest::SeededActionKind::Redo)
            {
                (void)oracle.Redo(action.Proposer);
            }

            vy::SnapshotHandle snap = host.ReadSnapshot();
            std::string actionKind;
            const std::string targetInfo = DescribeActionTarget(*snap, action, actionKind);
            const int32_t assetCount = snap->AssetCount();
            snap.Reset();

            // Printed strictly after Committer::Submit returned Committed (and SessionJournal::Append flushed).
            std::cout << "COMMIT " << opIndex << " " << result.CommittedRevision.Value << " " << assetCount
                      << " " << actionKind << " " << targetInfo << '\n';
            std::cout.flush();
        }
        else
        {
            std::cout << "SKIP " << opIndex << " " << static_cast<int32_t>(result.Status) << '\n';
            std::cout.flush();
        }
    }

    std::cout << "DONE\n";
    std::cout.flush();

    // Wait until parent closes stdin or kills the process so parent can choose when to terminate.
    std::string line;
    std::getline(std::cin, line);

    host.FlushAll();
    host.Close();
    return 0;
}
