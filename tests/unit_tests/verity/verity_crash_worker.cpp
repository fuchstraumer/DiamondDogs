#include "AcceptTestSchema.hpp"
#include "io/TextFile.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "world/WorldTypes.hpp"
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

template<typename T>
std::string EncodeWorldData(const T& value)
{
    const vy::EncodeDataResult encoded =
        vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
    return encoded.Succeeded() ? encoded.DataJson : std::string{};
}

int RunWorldTrustCrashWorker(const std::filesystem::path& project_dir, int32_t debounce_ms)
{
    vy::TypeRegistry registry;

    if (!vy::RegisterBuiltinAssetTypes(registry).Succeeded())
    {
        std::cerr << "failed to register world asset types\n";
        return 3;
    }

    registry.Freeze();

    vy::HostOptions options{};
    options.WriteDebounceMs = debounce_ms;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;

    vy::VerityHost host;
    const vy::HostOpenResult openRes = host.Open(project_dir, registry, options);

    if (!openRes.Succeeded())
    {
        std::cerr << "failed to open host\n";
        return 4;
    }

    const vy::ProposerId editor{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const vy::AssetId frameId = vy::GenerateAssetId();
    const vy::AssetId levelId = vy::GenerateAssetId();
    const vy::AssetId item1Id = vy::GenerateAssetId();
    const vy::AssetId item2Id = vy::GenerateAssetId();
    const vy::AssetId item3Id = vy::GenerateAssetId();

    world::Frame frame{};
    frame.OriginFromRoot = { 123.5, 0.0, -45.25 };
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = frameId, .PathHint = {}, .Object = {} };

    world::PlacedItem item1{};
    item1.Position = { 1.0, 2.0, 3.0 };
    item1.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.25f, 0.0f, 1.0f });
    item1.Payload = world::PlaceholderBoxPayload{};

    world::PlacedItem item2{};
    item2.Position = { 4.0, 5.0, 6.0 };
    item2.Payload = world::PlaceholderBoxPayload{};

    world::PlacedItem item3 = item1;

    vy::Proposal seed{};
    seed.Proposer = editor;
    seed.Description = "Seed world crash test";
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = frameId,
        .Type = std::string{ vy::k_WorldFrameTypeName },
        .LogicalPath = "levels/frame",
        .Name = "Frame",
        .InitialDataJson = EncodeWorldData(frame),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = levelId,
        .Type = std::string{ vy::k_WorldLevelTypeName },
        .LogicalPath = "levels/main",
        .Name = "Main",
        .InitialDataJson = EncodeWorldData(level),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = item1Id,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/item1",
        .Name = "Item 1",
        .InitialDataJson = EncodeWorldData(item1),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0001",
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = item2Id,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/item2",
        .Name = "Item 2",
        .InitialDataJson = EncodeWorldData(item2),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0002",
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = item3Id,
        .Type = std::string{ vy::k_WorldPlacedItemTypeName },
        .LogicalPath = "levels/item3",
        .Name = "Item 3",
        .InitialDataJson = EncodeWorldData(item3),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = levelId,
        .SortKey = "0003",
        .Links = {},
    });

    const vy::CommitResult seedResult = host.GetCommitter().Submit(std::move(seed));

    if (!seedResult.Succeeded())
    {
        std::cerr << "seed commit failed\n";
        return 5;
    }

    vy::Proposal move{};
    move.Proposer = editor;
    move.Description = "Move item2 before crash";
    move.Ops.push_back(vy::OpSetField{
        .Asset = item2Id,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "Position",
        .ValueJson = R"({"x":42.5,"y":7.25,"z":-13.75})",
    });

    const vy::CommitResult moveResult = host.GetCommitter().Submit(std::move(move));

    if (!moveResult.Succeeded())
    {
        std::cerr << "move commit failed\n";
        return 6;
    }

    std::cout << "READY "
              << frameId.ToUuidString() << ' '
              << levelId.ToUuidString() << ' '
              << item1Id.ToUuidString() << ' '
              << item2Id.ToUuidString() << ' '
              << item3Id.ToUuidString() << ' '
              << moveResult.CommittedRevision.Value << '\n';
    std::cout.flush();
    (void)foundation::io::ReplaceTextFile(project_dir / "worker_ready.flag", "ready\n");

    std::string line;
    std::getline(std::cin, line);

    host.FlushAll();
    host.Close();
    return 0;
}

int main(int argc, char** argv)
{
    if (argc == 4 && std::string_view{ argv[1] } == "--world-trust")
    {
        int32_t debounceMs = 0;

        if (!ParseInt32(argv[3], debounceMs) || debounceMs < 1)
        {
            std::cerr << "invalid debounce_ms\n";
            return 2;
        }

        return RunWorldTrustCrashWorker(std::filesystem::path{ argv[2] }, debounceMs);
    }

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
