#include "ToolRegistry.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
#include "io/TextFile.hpp"
#include "math/MathDouble.hpp"
#include "math/MathStorage.hpp"
#include "net/Socket.hpp"
#include "process/ChildProcess.hpp"
#include "reflect/TypeInfo.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/AssetMerge.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityRefs.hpp"
#include "verity/tools/VerityTools.hpp"
#include "verity/ui/WorldEditSession.hpp"
#include "world/WorldSave.hpp"
#include "world/WorldTypes.hpp"
#include "world/runtime/WorldLowering.hpp"
#include "world/runtime/WorldRuntimeEcs.hpp"
#include <gtest/gtest.h>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using Json = nlohmann::json;

constexpr std::chrono::seconds k_ReplyDeadline{ 15 };

struct ScopedTempProject
{
    std::filesystem::path Root;

    explicit ScopedTempProject(std::string_view label)
    {
        Root = std::filesystem::temp_directory_path() /
               ("dd_world_trust_" + std::string{ label } + "_" + vy::GenerateAssetId().ShortHex());
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
        std::filesystem::create_directories(Root / "assets", ec);
        std::filesystem::create_directories(Root / "blobs", ec);
        std::filesystem::create_directories(Root / ".vy", ec);
    }

    ~ScopedTempProject()
    {
        std::error_code ec;
        std::filesystem::remove_all(Root, ec);
    }
};

class LoopbackClient
{
public:
    [[nodiscard]] bool Connect(int32_t port)
    {
        auto connected = foundation::net::ConnectLoopback(port);

        if (!connected.has_value())
        {
            return false;
        }

        socket = std::move(*connected);
        return true;
    }

    void Close()
    {
        socket.Close();
    }

    void SendLine(std::string_view line)
    {
        std::string payload{ line };

        if (payload.empty() || payload.back() != '\n')
        {
            payload.push_back('\n');
        }

        size_t sentTotal = 0u;

        while (sentTotal < payload.size())
        {
            const std::string_view rem = std::string_view{ payload }.substr(sentTotal);
            const foundation::net::SocketIo io = socket.Send(std::as_bytes(std::span{ rem }));
            ASSERT_NE(io.Kind, foundation::net::SocketIoKind::Closed);

            if (io.Kind == foundation::net::SocketIoKind::WouldBlock)
            {
                std::array<foundation::net::PollEntry, 1u> entries{
                    foundation::net::PollEntry{ .Socket = &socket, .WantWrite = true },
                };
                foundation::net::Poll(entries, 10);
                continue;
            }

            sentTotal += static_cast<size_t>(io.Bytes);
        }
    }

    [[nodiscard]] std::optional<std::string> TryReadLine(std::chrono::milliseconds wait)
    {
        const auto deadline = std::chrono::steady_clock::now() + wait;

        while (true)
        {
            const size_t newline = received.find('\n');

            if (newline != std::string::npos)
            {
                std::string line = received.substr(0u, newline);
                received.erase(0u, newline + 1u);
                return line;
            }

            const auto now = std::chrono::steady_clock::now();

            if (now >= deadline)
            {
                return std::nullopt;
            }

            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now);
            std::array<foundation::net::PollEntry, 1u> entries{
                foundation::net::PollEntry{ .Socket = &socket, .WantRead = true },
            };
            foundation::net::Poll(entries, static_cast<int32_t>(left.count()) + 1);

            if (!entries[0].Readable && !entries[0].Failed)
            {
                continue;
            }

            std::array<std::byte, 65536u> chunk{};
            const foundation::net::SocketIo io = socket.Receive(chunk);

            if (io.Kind == foundation::net::SocketIoKind::Closed)
            {
                return std::nullopt;
            }

            if (io.Kind == foundation::net::SocketIoKind::Transferred)
            {
                received.append(reinterpret_cast<const char*>(chunk.data()), static_cast<size_t>(io.Bytes));
            }
        }
    }

private:
    foundation::net::TcpSocket socket;
    std::string received;
};

Json CallRpc(agent::ToolServer& server,
             agent::ToolRegistry& registry,
             vy::tools::VerityToolSet& tools,
             LoopbackClient& client,
             int64_t id,
             std::string_view tool_name,
             Json arguments)
{
    const Json request{
        { "jsonrpc", "2.0" },
        { "id", id },
        { "method", "tool.call" },
        { "params", Json{
            { "name", std::string{ tool_name } },
            { "arguments", std::move(arguments) },
        } },
    };
    client.SendLine(request.dump());

    const auto deadline = std::chrono::steady_clock::now() + k_ReplyDeadline;

    while (std::chrono::steady_clock::now() < deadline)
    {
        server.Pump(registry, 32);
        tools.Pump();
        const std::optional<std::string> line = client.TryReadLine(std::chrono::milliseconds{ 5 });

        if (line.has_value())
        {
            return Json::parse(*line);
        }
    }

    return Json{};
}

template<typename T>
std::string EncodeData(const T& value)
{
    const vy::EncodeDataResult encoded =
        vy::EncodeTypedDataErased(foundation::reflect::GetTypeInfo<T>(), &value);
    EXPECT_TRUE(encoded.Succeeded());
    return encoded.DataJson;
}

std::string MakeDouble3Json(const math::Double3& value)
{
    const Json object
    {
        { "x", value.x == 0.0 ? 0.0 : value.x },
        { "y", value.y == 0.0 ? 0.0 : value.y },
        { "z", value.z == 0.0 ? 0.0 : value.z },
    };
    return object.dump();
}

struct SeededWorld
{
    vy::AssetId FrameId{};
    vy::AssetId LevelId{};
};

SeededWorld SeedFrameAndLevel(vy::VerityHost& host,
                              const vy::ProposerId& proposer,
                              const math::Double3& origin_from_root)
{
    SeededWorld seeded{};
    seeded.FrameId = vy::GenerateAssetId();
    seeded.LevelId = vy::GenerateAssetId();

    world::Frame frame{};
    frame.OriginFromRoot = origin_from_root;
    world::Level level{};
    level.Frame = vy::Ref<world::Frame>{ .Id = seeded.FrameId, .PathHint = {}, .Object = {} };

    vy::Proposal seed{};
    seed.Proposer = proposer;
    seed.Description = "Seed frame and level";
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = seeded.FrameId,
        .Type = std::string{ vy::k_WorldFrameTypeName },
        .LogicalPath = "levels/frame",
        .Name = "Frame",
        .InitialDataJson = EncodeData(frame),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });
    seed.Ops.push_back(vy::OpCreateAsset{
        .Asset = seeded.LevelId,
        .Type = std::string{ vy::k_WorldLevelTypeName },
        .LogicalPath = "levels/main",
        .Name = "Main",
        .InitialDataJson = EncodeData(level),
        .Tags = {},
        .Prototype = std::nullopt,
        .ContainerId = {},
        .SortKey = {},
        .Links = {},
    });

    EXPECT_TRUE(host.GetCommitter().Submit(std::move(seed)).Succeeded());
    return seeded;
}

class WorldTrustTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        const vy::RegisterResult reg = vy::RegisterBuiltinAssetTypes(registry);
        ASSERT_TRUE(reg.Succeeded()) << reg.Message;
        registry.Freeze();
    }

    vy::TypeRegistry registry;
};
} // namespace

TEST_F(WorldTrustTest, EndToEndLiveTrustPreviewParityRpcUndoEcsAndSaveRoundTrip)
{
    auto network = foundation::net::NetworkSession::Start();
    ASSERT_TRUE(network.has_value());

    ScopedTempProject temp{ "e2e" };
    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;
    options.WriteDebounceMs = 50;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::ProposerId editorId{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const SeededWorld seeded = SeedFrameAndLevel(host, editorId, math::Double3{ 0.0, 0.0, 0.0 });
    vy::ui::WorldEditSession session{ host, editorId };

    // Spawn 3 items: #1 and #3 are identical clones.
    world::PlacedItem cloneItem{};
    cloneItem.Position = math::Double3{ 2.0, 1.0, -3.0 };
    cloneItem.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.0f, 0.0f, 1.0f });
    cloneItem.Payload = world::PlaceholderBoxPayload{};

    world::PlacedItem middleItem{};
    middleItem.Position = math::Double3{ 0.0, 0.5, 0.0 };
    middleItem.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.0f, 0.0f, 1.0f });
    middleItem.Payload = world::PlaceholderBoxPayload{};

    const vy::ui::SpawnItemResult item1 = session.SpawnItem(seeded.LevelId, "Clone A", cloneItem, "0001");
    const vy::ui::SpawnItemResult item2 = session.SpawnItem(seeded.LevelId, "Agent Target", middleItem, "0002");
    const vy::ui::SpawnItemResult item3 = session.SpawnItem(seeded.LevelId, "Clone B", cloneItem, "0003");
    ASSERT_TRUE(item1.Succeeded());
    ASSERT_TRUE(item2.Succeeded());
    ASSERT_TRUE(item3.Succeeded());

    // Live drag preview writes zero commits, and preview lowering == committed cook lowering.
    const vy::Revision revBeforeDrag = host.GetCommitter().CurrentRevision();
    const math::Double3 dragPos{ 11.25, 3.5, -7.75 };
    const std::array<float, 4> dragRot = world::CanonicalizeQuaternion({ 0.0f, 0.70710678f, 0.0f, 0.70710678f });

    session.UpdateTransformPreview(item1.ItemId, math::Double3{ 5.0, 1.0, -3.0 }, dragRot);
    session.UpdateTransformPreview(item1.ItemId, dragPos, dragRot);
    EXPECT_EQ(host.GetCommitter().CurrentRevision(), revBeforeDrag);

    world::runtime::LoweredLevelResult previewLowered{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        previewLowered = world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, &session.Overlay(), registry);
    }
    ASSERT_TRUE(previewLowered.Succeeded());

    // Commit drag as 1 atomic commit (Editor undo #3).
    ASSERT_TRUE(session.CommitTransformDrag(item1.ItemId, dragPos, dragRot).Succeeded());
    EXPECT_EQ(host.GetCommitter().CurrentRevision().Value, revBeforeDrag.Value + 1u);

    world::runtime::LoweredLevelResult cookedLowered{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        cookedLowered = world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
    }
    ASSERT_TRUE(cookedLowered.Succeeded());
    EXPECT_EQ(previewLowered.Tables, cookedLowered.Tables);

    // Start real loopback ToolServer + VerityToolSet on port 0.
    agent::ToolRegistry toolRegistry;
    vy::tools::VerityToolSet tools{ host };
    ASSERT_EQ(tools.RegisterAll(toolRegistry), agent::ToolResultCode::Success);
    toolRegistry.Freeze();

    agent::ToolServer server;
    ASSERT_EQ(server.Start(0), agent::ToolServerResult::Success);

    LoopbackClient client;
    ASSERT_TRUE(client.Connect(server.Port()));

    // Agent reads vy.snapshot and submits 3 moves on item #2 via vy.propose.
    const Json snapReply = CallRpc(server, toolRegistry, tools, client, 1, "vy.snapshot", Json{
        { "AssetId", item2.ItemId.ToUuidString() },
    });
    ASSERT_TRUE(snapReply.contains("result")) << snapReply.dump();

    const std::array<math::Double3, 3> agentMoves
    {
        math::Double3{ 1.0, 0.5, 0.0 },
        math::Double3{ 2.0, 0.5, 1.0 },
        math::Double3{ 3.0, 1.5, 2.0 },
    };

    for (int32_t i = 0; i < 3; ++i)
    {
        const Json moveProposal{
            { "ops", Json::array({
                Json{
                    { "kind", "SetField" },
                    { "asset", item2.ItemId.ToUuidString() },
                    { "object", 0 },
                    { "fieldPath", "Position" },
                    { "valueJson", MakeDouble3Json(agentMoves[static_cast<size_t>(i)]) },
                },
            }) },
        };
        const Json reply = CallRpc(server, toolRegistry, tools, client, 2 + i, "vy.propose", Json{
            { "ProposerName", "agent-world" },
            { "Description", "agent move" },
            { "ProposalJson", moveProposal.dump() },
            { "UseRetryHelper", true },
        });
        ASSERT_TRUE(reply.contains("result")) << reply.dump();
        EXPECT_EQ(reply["result"]["Status"], "Committed");
    }

    // Editor makes 2 more commits on item #3 so both Editor and Agent have 3 distinct undoable commits.
    const math::Double3 editorPos2{ 4.0, 1.0, -3.0 };
    const math::Double3 editorPos3{ 6.0, 2.0, -3.0 };
    ASSERT_TRUE(session.CommitTransformDrag(item3.ItemId, editorPos2, cloneItem.Rotation).Succeeded());
    ASSERT_TRUE(session.CommitTransformDrag(item3.ItemId, editorPos3, cloneItem.Rotation).Succeeded());

    // 3 Agent undos restore item #2 to middleItem.Position without touching Editor's commits.
    for (int32_t i = 0; i < 3; ++i)
    {
        const Json undoReply = CallRpc(server, toolRegistry, tools, client, 10 + i, "vy.undo", Json{
            { "ProposerName", "agent-world" },
            { "Redo", false },
        });
        ASSERT_TRUE(undoReply.contains("result")) << undoReply.dump();
        EXPECT_EQ(undoReply["result"]["Status"], "Committed");
    }

    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const world::runtime::LoweredLevelResult afterAgentUndo =
            world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
        ASSERT_TRUE(afterAgentUndo.Succeeded());
        ASSERT_EQ(afterAgentUndo.Tables.PlaceholderBoxes.size(), 3u);
        EXPECT_EQ(afterAgentUndo.Tables.PlaceholderBoxes[0].FrameLocalPosition, dragPos);
        EXPECT_EQ(afterAgentUndo.Tables.PlaceholderBoxes[1].FrameLocalPosition, middleItem.Position);
        EXPECT_EQ(afterAgentUndo.Tables.PlaceholderBoxes[2].FrameLocalPosition, editorPos3);
    }

    // 3 Editor undos restore both item #3 and item #1 (including atomic Position + Rotation).
    for (int32_t i = 0; i < 3; ++i)
    {
        ASSERT_TRUE(session.Undo().Succeeded());
    }

    world::runtime::LoweredLevelResult afterAllUndo{};
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        afterAllUndo = world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
    }
    ASSERT_TRUE(afterAllUndo.Succeeded());
    ASSERT_EQ(afterAllUndo.Tables.PlaceholderBoxes.size(), 3u);

    // Items #1 and #3 are back to identical clones with exact original transforms.
    EXPECT_EQ(afterAllUndo.Tables.PlaceholderBoxes[0], afterAllUndo.Tables.PlaceholderBoxes[2]);
    EXPECT_EQ(afterAllUndo.Tables.PlaceholderBoxes[0].FrameLocalPosition, cloneItem.Position);
    EXPECT_EQ(afterAllUndo.Tables.PlaceholderBoxes[0].Rotation, cloneItem.Rotation);
    EXPECT_EQ(afterAllUndo.Tables.PlaceholderBoxes[1].FrameLocalPosition, middleItem.Position);
    EXPECT_EQ(afterAllUndo.Tables.PlaceholderBoxes[2].FrameLocalPosition, cloneItem.Position);

    // Side-table way-back distinguishes identical clones by AssetId.
    EXPECT_EQ(afterAllUndo.SideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, 0), item1.ItemId);
    EXPECT_EQ(afterAllUndo.SideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, 1), item2.ItemId);
    EXPECT_EQ(afterAllUndo.SideTable.LookupAsset(world::runtime::LoweredTableKind::PlaceholderBox, 2), item3.ItemId);

    // Disposable ECS destroy-and-rebuild + planted fault detection.
    world::runtime::WorldRuntimeEcs ecsA;
    ecsA.RebuildFromTables(afterAllUndo.Tables, afterAllUndo.SideTable);
    const uint64_t hashA = ecsA.ComputeRuntimeHash();

    const std::optional<uint32_t> entity1 = ecsA.FindEntityForAsset(item1.ItemId);
    const std::optional<uint32_t> entity3 = ecsA.FindEntityForAsset(item3.ItemId);
    ASSERT_TRUE(entity1.has_value());
    ASSERT_TRUE(entity3.has_value());
    EXPECT_NE(*entity1, *entity3);
    EXPECT_EQ(ecsA.FindAssetForEntity(*entity1), item1.ItemId);
    EXPECT_EQ(ecsA.FindAssetForEntity(*entity3), item3.ItemId);

    world::runtime::WorldRuntimeEcs ecsB;
    ecsB.RebuildFromTables(afterAllUndo.Tables, afterAllUndo.SideTable);
    EXPECT_EQ(ecsB.ComputeRuntimeHash(), hashA);

    ASSERT_TRUE(ecsB.DebugMutateFirstBoxPositionForTest(math::Double3{ 999.0, 0.0, 0.0 }));
    EXPECT_NE(ecsB.ComputeRuntimeHash(), hashA);

    // Save & Load round-trip referencing AssetId + schema-hash mismatch refusal.
    const std::filesystem::path savePath = temp.Root / "world_save.json";
    world::WorldSaveState saveState{};
    saveState.LevelId = seeded.LevelId;
    saveState.Pose.Position = math::Double3{ 10.5, 2.25, -4.75 };
    saveState.Pose.YawDeg = 45.0f;
    saveState.Pose.PitchDeg = -12.5f;
    saveState.TimeOfDayHours = 16.0f;
    ASSERT_EQ(world::SaveWorldState(savePath, saveState), world::WorldSaveError::Success);

    const auto loaded = world::LoadWorldState(savePath);
    ASSERT_TRUE(loaded.has_value()) << world::ToString(loaded.error());
    EXPECT_EQ(*loaded, saveState);

    const std::optional<std::string> rawSave = foundation::io::ReadTextFile(savePath);
    ASSERT_TRUE(rawSave.has_value());
    Json saveJson = Json::parse(*rawSave, nullptr, false);
    ASSERT_FALSE(saveJson.is_discarded());
    saveJson["schemaHash"] = "0000000000000000";
    ASSERT_TRUE(foundation::io::ReplaceTextFile(savePath, saveJson.dump(4) + "\n"));
    const auto rejected = world::LoadWorldState(savePath);
    ASSERT_FALSE(rejected.has_value());
    EXPECT_EQ(rejected.error(), world::WorldSaveError::SchemaHashMismatch);

    client.Close();
    server.Stop();
    tools.Pump();
    host.Close();
}

TEST_F(WorldTrustTest, RealChildProcessHardKillReplaysWorldJournalWithZeroLoss)
{
    ScopedTempProject temp{ "crash" };

    foundation::process::ChildProcessDescription desc;
    desc.Program = std::filesystem::path{ VERITY_CRASH_WORKER_PATH };
    desc.Arguments =
    {
        "--world-trust",
        temp.Root.string(),
        "60000",
    };
    desc.Stdin = foundation::process::StdinMode::Pipe;
    desc.Stdout = foundation::process::OutputMode::Capture;
    desc.Stderr = foundation::process::OutputMode::Capture;

    auto started = foundation::process::ChildProcess::Start(desc);
    ASSERT_TRUE(started.has_value());

    const std::filesystem::path readyFlag = temp.Root / "worker_ready.flag";
    bool ready = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 10 };

    while (!ready && std::chrono::steady_clock::now() < deadline)
    {
        std::error_code ec;
        if (std::filesystem::exists(readyFlag, ec))
        {
            ready = true;
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{ 10 });
    }

    ASSERT_TRUE(ready);

    // Hard kill before the 60-second debounce flush runs.
    started->Terminate();
    const auto waited = started->Wait();
    ASSERT_TRUE(waited.has_value());
    const std::string& stdoutAccum = waited->Stdout.Bytes;

    std::string tag;
    std::string frameStr;
    std::string levelStr;
    std::string item1Str;
    std::string item2Str;
    std::string item3Str;
    uint64_t expectedRev = 0u;
    std::istringstream iss{ stdoutAccum };
    iss >> tag >> frameStr >> levelStr >> item1Str >> item2Str >> item3Str >> expectedRev;
    ASSERT_EQ(tag, "READY");

    const std::optional<vy::AssetId> levelId = vy::ParseAssetId(levelStr);
    const std::optional<vy::AssetId> item2Id = vy::ParseAssetId(item2Str);
    ASSERT_TRUE(levelId.has_value());
    ASSERT_TRUE(item2Id.has_value());

    // Reopen host and verify journal replay recovers all 5 assets and the move commit.
    vy::VerityHost reopened;
    vy::HostOptions options{};
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;
    options.WriteDebounceMs = 50;
    ASSERT_TRUE(reopened.Open(temp.Root, registry, options).Succeeded());

    EXPECT_EQ(reopened.GetCommitter().CurrentRevision().Value, expectedRev);

    {
        const vy::SnapshotHandle snap = reopened.ReadSnapshot();
        EXPECT_EQ(snap->AssetCount(), 5);
        const world::runtime::LoweredLevelResult lowered =
            world::runtime::LowerLevelFromSnapshot(*snap, *levelId, nullptr, registry);
        ASSERT_TRUE(lowered.Succeeded());
        ASSERT_EQ(lowered.Tables.PlaceholderBoxes.size(), 3u);
        EXPECT_DOUBLE_EQ(lowered.Tables.PlaceholderBoxes[1].FrameLocalPosition.x, 42.5);
        EXPECT_DOUBLE_EQ(lowered.Tables.PlaceholderBoxes[1].FrameLocalPosition.y, 7.25);
        EXPECT_DOUBLE_EQ(lowered.Tables.PlaceholderBoxes[1].FrameLocalPosition.z, -13.75);
    }

    reopened.FlushAll();
    reopened.Close();

    // Verify zero torn .vy.json files on disk.
    for (const auto& entry : std::filesystem::recursive_directory_iterator(temp.Root / "assets"))
    {
        if (!entry.is_regular_file() || entry.path().extension() != ".json")
        {
            continue;
        }

        const std::optional<std::string> text = foundation::io::ReadTextFile(entry.path());
        ASSERT_TRUE(text.has_value());
        const vy::AssetReadResult parsed = vy::ReadAssetDocument(*text, registry);
        EXPECT_TRUE(parsed.Succeeded()) << entry.path().string();
    }
}

TEST_F(WorldTrustTest, GitBranchSwitchUnderIndexLockIngestsAtomically)
{
    ScopedTempProject temp{ "git_lock" };
    const std::filesystem::path gitDir = temp.Root / ".git";
    const std::filesystem::path lockPath = gitDir / "index.lock";
    std::filesystem::create_directories(gitDir);

    vy::VerityHost host;
    vy::HostOptions options{};
    options.EnableFileWatcher = true;
    options.EnableIndexWriter = true;
    options.WriteDebounceMs = 50;
    options.WatcherQuietWindowMs = 100;
    ASSERT_TRUE(host.Open(temp.Root, registry, options).Succeeded());

    const vy::ProposerId editorId{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const SeededWorld seeded = SeedFrameAndLevel(host, editorId, math::Double3{ 0.0, 0.0, 0.0 });
    vy::ui::WorldEditSession session{ host, editorId };

    world::PlacedItem item{};
    item.Position = math::Double3{ 1.0, 0.0, 0.0 };
    const vy::ui::SpawnItemResult spawned = session.SpawnItem(seeded.LevelId, "Switch Box", item, "0001");
    ASSERT_TRUE(spawned.Succeeded());
    host.FlushAll();

    std::string diskPath;
    vy::AssetDocument docCopy;
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* asset = snap->Find(spawned.ItemId);
        ASSERT_NE(asset, nullptr);
        diskPath = asset->DiskPath;
        docCopy = asset->Document;
    }

    const vy::Revision revBeforeLock = host.GetCommitter().CurrentRevision();

    // Hold .git/index.lock while modifying the .vy.json file on disk.
    ASSERT_TRUE(foundation::io::ReplaceTextFile(lockPath, "locked"));

    world::PlacedItem switched = item;
    switched.Position = math::Double3{ 25.0, 3.0, -9.0 };
    docCopy.DataJson = EncodeData(switched);
    const vy::AssetWriteResult written = vy::WriteAssetDocument(docCopy);
    ASSERT_TRUE(written.Succeeded());
    ASSERT_TRUE(foundation::io::ReplaceTextFile(temp.Root / "assets" / diskPath, written.JsonText));

    // Must not ingest while .git/index.lock is present.
    std::this_thread::sleep_for(std::chrono::milliseconds{ 160 });
    EXPECT_EQ(host.GetCommitter().CurrentRevision(), revBeforeLock);

    // Release .git/index.lock and wait past the quiet window.
    std::error_code ec;
    std::filesystem::remove(lockPath, ec);

    bool ingested = false;

    for (int32_t i = 0; i < 60; ++i)
    {
        if (host.GetCommitter().CurrentRevision().Value > revBeforeLock.Value)
        {
            ingested = true;
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{ 25 });
    }

    ASSERT_TRUE(ingested);

    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const world::runtime::LoweredLevelResult lowered =
            world::runtime::LowerLevelFromSnapshot(*snap, seeded.LevelId, nullptr, registry);
        ASSERT_TRUE(lowered.Succeeded());
        ASSERT_EQ(lowered.Tables.PlaceholderBoxes.size(), 1u);
        EXPECT_EQ(lowered.Tables.PlaceholderBoxes[0].FrameLocalPosition, switched.Position);
    }

    host.Close();
}

TEST_F(WorldTrustTest, FarFrameRerunProducesByteIdenticalItemFilesAndAccurateCameraRelative)
{
    ScopedTempProject nearTemp{ "near_origin" };
    ScopedTempProject farTemp{ "far_origin" };

    const vy::ProposerId editorId{ .Kind = vy::ProposerKind::User, .Name = "editor" };
    const vy::AssetId frameId = vy::GenerateAssetId();
    const vy::AssetId levelId = vy::GenerateAssetId();
    const vy::AssetId itemId = vy::GenerateAssetId();

    auto runScenario = [&](const std::filesystem::path& root,
                           const math::Double3& origin,
                           math::Float3& out_cam_rel,
                           std::string& out_item_bytes)
    {
        vy::VerityHost host;
        vy::HostOptions options{};
        options.EnableFileWatcher = false;
        options.EnableIndexWriter = true;
        options.WriteDebounceMs = 50;
        ASSERT_TRUE(host.Open(root, registry, options).Succeeded());

        world::Frame frame{};
        frame.OriginFromRoot = origin;
        world::Level level{};
        level.Frame = vy::Ref<world::Frame>{ .Id = frameId, .PathHint = {}, .Object = {} };

        world::PlacedItem item{};
        item.Position = math::Double3{ 12.5, -3.75, 8.125 };
        item.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.25f, 0.0f, 1.0f });
        item.Payload = world::PlaceholderBoxPayload{};

        vy::Proposal seed{};
        seed.Proposer = editorId;
        seed.Description = "Seed fixed-ID world";
        seed.Ops.push_back(vy::OpCreateAsset{
            .Asset = frameId,
            .Type = std::string{ vy::k_WorldFrameTypeName },
            .LogicalPath = "levels/frame",
            .Name = "Frame",
            .InitialDataJson = EncodeData(frame),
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
            .InitialDataJson = EncodeData(level),
            .Tags = {},
            .Prototype = std::nullopt,
            .ContainerId = {},
            .SortKey = {},
            .Links = {},
        });
        seed.Ops.push_back(vy::OpCreateAsset{
            .Asset = itemId,
            .Type = std::string{ vy::k_WorldPlacedItemTypeName },
            .LogicalPath = "levels/marker",
            .Name = "Marker",
            .InitialDataJson = EncodeData(item),
            .Tags = {},
            .Prototype = std::nullopt,
            .ContainerId = levelId,
            .SortKey = "0001",
            .Links = {},
        });
        ASSERT_TRUE(host.GetCommitter().Submit(std::move(seed)).Succeeded());
        host.FlushAll();

        std::string diskPath;
        {
            const vy::SnapshotHandle snap = host.ReadSnapshot();
            const vy::AssetSnapshot* asset = snap->Find(itemId);
            ASSERT_NE(asset, nullptr);
            diskPath = asset->DiskPath;

            const world::runtime::LoweredLevelResult lowered =
                world::runtime::LowerLevelFromSnapshot(*snap, levelId, nullptr, registry);
            ASSERT_TRUE(lowered.Succeeded());
            ASSERT_EQ(lowered.Tables.PlaceholderBoxes.size(), 1u);
            EXPECT_EQ(lowered.Tables.FrameOriginFromRoot, origin);

            const math::Double3 camLocal{ 1.0, 2.0, 3.0 };
            out_cam_rel = world::runtime::CameraRelativePosition(
                lowered.Tables.PlaceholderBoxes[0].FrameLocalPosition,
                camLocal);
        }

        const std::optional<std::string> text = foundation::io::ReadTextFile(root / "assets" / diskPath);
        ASSERT_TRUE(text.has_value());
        out_item_bytes = *text;

        host.Close();
    };

    math::Float3 nearCamRel{};
    math::Float3 farCamRel{};
    std::string nearItemBytes;
    std::string farItemBytes;

    runScenario(nearTemp.Root, math::Double3{ 0.0, 0.0, 0.0 }, nearCamRel, nearItemBytes);
    runScenario(farTemp.Root, math::Double3{ 6371000.0, 0.0, 0.0 }, farCamRel, farItemBytes);

    EXPECT_EQ(nearItemBytes, farItemBytes);

    for (size_t i = 0u; i < 3u; ++i)
    {
        EXPECT_LT(std::fabs(farCamRel[i] - nearCamRel[i]), 1.0e-3f);
    }
}

TEST_F(WorldTrustTest, RotationThreeWayMergeConflictsAtomically)
{
    vy::AssetHeader header;
    header.Id = vy::GenerateAssetId();
    header.Type = std::string{ vy::k_WorldPlacedItemTypeName };
    header.SchemaVersion = 1;
    header.Name = "Crate";

    world::PlacedItem baseItem{};
    baseItem.Rotation = { 0.0f, 0.0f, 0.0f, 1.0f };

    world::PlacedItem oursItem = baseItem;
    oursItem.Rotation = world::CanonicalizeQuaternion({ 0.0f, 0.70710678f, 0.0f, 0.70710678f });

    world::PlacedItem theirsItem = baseItem;
    theirsItem.Rotation = world::CanonicalizeQuaternion({ 0.70710678f, 0.0f, 0.0f, 0.70710678f });

    const vy::AssetWriteResult baseText = vy::WriteTypedAsset(header, baseItem, {});
    const vy::AssetWriteResult oursText = vy::WriteTypedAsset(header, oursItem, {});
    const vy::AssetWriteResult theirsText = vy::WriteTypedAsset(header, theirsItem, {});
    ASSERT_TRUE(baseText.Succeeded());
    ASSERT_TRUE(oursText.Succeeded());
    ASSERT_TRUE(theirsText.Succeeded());

    const vy::MergeResult merged = vy::MergeAssetJson(baseText.JsonText, oursText.JsonText, theirsText.JsonText);
    ASSERT_EQ(merged.Status, vy::MergeStatus::Conflict);
    ASSERT_EQ(merged.Conflicts.size(), 1u);
    EXPECT_EQ(merged.Conflicts[0].FieldPath, "data.Rotation");
}
