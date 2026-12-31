#include "ToolRegistry.hpp"
#include "ToolResult.hpp"
#include "ToolServer.hpp"
#include "net/Socket.hpp"
#include "process/ChildProcess.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "verity/tools/VerityTools.hpp"
#include <gtest/gtest.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using Json = nlohmann::json;

constexpr std::chrono::seconds k_ReplyDeadline{ 15 };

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

vy::TypeRegistry MakeToolsTestRegistry()
{
    vy::TypeRegistry registry;
    const vy::RegisterResult reg = registry.RegisterObjectType(vy::TypeRegistrationSpec{
        .Name = "test.Item",
        .ShortType = "item",
        .SchemaVersion = 1,
        .Storage = vy::StorageKind::Leaf,
        .Migrations = {},
        .Validator = nullptr,
    });
    EXPECT_TRUE(reg.Succeeded());
    registry.Freeze();
    return registry;
}

void CancelWakeCounter(void* user_data, vy::Revision triggered_revision) noexcept
{
    static_cast<void>(triggered_revision);
    static_cast<std::atomic<int32_t>*>(user_data)->fetch_add(1, std::memory_order_release);
}
} // namespace

TEST(VerityToolsTest, AllFiveCommandsOverLoopbackIncludingAsyncWaitAndUndo)
{
    auto network = foundation::net::NetworkSession::Start();
    ASSERT_TRUE(network.has_value());
    const vy::AssetId unique = vy::GenerateAssetId();
    const std::filesystem::path projectDir = std::filesystem::temp_directory_path() / ("vy_tools_" + unique.ShortHex());
    std::error_code ec;
    std::filesystem::remove_all(projectDir, ec);
    std::filesystem::create_directories(projectDir / "assets", ec);

    const vy::TypeRegistry typeRegistry = MakeToolsTestRegistry();
    vy::VerityHost host;
    vy::HostOptions options{};
    options.WriteDebounceMs = 50;
    options.EnableFileWatcher = false;
    options.EnableIndexWriter = true;
    ASSERT_TRUE(host.Open(projectDir, typeRegistry, options).Succeeded());

    agent::ToolRegistry registry;
    vy::tools::VerityToolSet tools{ host };
    ASSERT_EQ(tools.RegisterAll(registry), agent::ToolResultCode::Success);
    registry.Freeze();

    agent::ToolServer server;
    ASSERT_EQ(server.Start(0), agent::ToolServerResult::Success);

    LoopbackClient client;
    ASSERT_TRUE(client.Connect(server.Port()));

    // 1. vy.snapshot (empty)
    const Json snapEmpty = CallRpc(server, registry, tools, client, 1, "vy.snapshot", Json::object());
    ASSERT_TRUE(snapEmpty.contains("result")) << snapEmpty.dump();
    EXPECT_EQ(Json::parse(snapEmpty["result"]["SnapshotJson"].get<std::string>()).size(), 0u);

    // 2. vy.propose (CreateAsset + retry helper)
    const vy::AssetId itemId = vy::GenerateAssetId();
    const Json createProposal{
        { "ops", Json::array({
            Json{
                { "kind", "CreateAsset" },
                { "asset", itemId.ToUuidString() },
                { "type", "test.Item" },
                { "logicalPath", "items/sword" },
                { "name", "Iron Sword" },
                { "initialDataJson", R"({"damage":10})" },
                { "tags", Json::array({ "weapon", "iron" }) },
                { "prototype", nullptr },
            },
        }) },
    };
    const Json createReply = CallRpc(server, registry, tools, client, 2, "vy.propose", Json{
        { "ProposerName", "agent-a" },
        { "Description", "create sword" },
        { "ProposalJson", createProposal.dump() },
        { "UseRetryHelper", true },
    });
    ASSERT_TRUE(createReply.contains("result")) << createReply.dump();
    EXPECT_EQ(createReply["result"]["Status"], "Committed");
    const uint64_t createdRev = createReply["result"]["Revision"].get<uint64_t>();
    EXPECT_GT(createdRev, 0u);

    // 3. vy.snapshot (single asset)
    const Json snapOne = CallRpc(server, registry, tools, client, 3, "vy.snapshot", Json{
        { "AssetId", itemId.ToUuidString() },
    });
    ASSERT_TRUE(snapOne.contains("result")) << snapOne.dump();
    const Json assetInfo = Json::parse(snapOne["result"]["SnapshotJson"].get<std::string>());
    EXPECT_EQ(assetInfo["name"], "Iron Sword");
    EXPECT_EQ(assetInfo["revision"], createdRev);

    // 4. vy.query (after index flush)
    host.FlushAll();
    const Json queryReply = CallRpc(server, registry, tools, client, 4, "vy.query", Json{
        { "Kind", "search" },
        { "Text", "Sword" },
        { "TagsCsv", "weapon" },
    });
    ASSERT_TRUE(queryReply.contains("result")) << queryReply.dump();
    const Json queryResults = Json::parse(queryReply["result"]["ResultsJson"].get<std::string>());
    ASSERT_EQ(queryResults.size(), 1u);
    EXPECT_EQ(queryResults[0]["id"], itemId.ToUuidString());

    // 5. vy.wait_change wakes on another thread's commit
    const Json watchRequest{
        { "jsonrpc", "2.0" },
        { "id", 5 },
        { "method", "tool.call" },
        { "params", Json{
            { "name", "vy.wait_change" },
            { "arguments", Json{
                { "WatchJson", Json::array({
                    Json{ { "asset", itemId.ToUuidString() }, { "object", 0 }, { "revision", createdRev } },
                }).dump() },
            } },
        } },
    };
    client.SendLine(watchRequest.dump());
    server.Pump(registry, 32);
    tools.Pump();
    std::this_thread::sleep_for(std::chrono::milliseconds{ 30 });
    server.Pump(registry, 32);
    tools.Pump();

    std::thread writer{ [&]()
    {
        vy::Proposal update{};
        update.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "human" };
        update.Description = "buff sword";
        update.Ops.push_back(vy::OpSetField{
            .Asset = itemId,
            .Object = vy::ObjectId{ 0 },
            .FieldPath = "damage",
            .ValueJson = "20",
        });
        EXPECT_TRUE(host.GetCommitter().Submit(std::move(update)).Succeeded());
    } };
    writer.join();

    std::optional<std::string> waitLine;
    const auto waitDeadline = std::chrono::steady_clock::now() + k_ReplyDeadline;

    while (!waitLine.has_value() && std::chrono::steady_clock::now() < waitDeadline)
    {
        server.Pump(registry, 32);
        tools.Pump();
        waitLine = client.TryReadLine(std::chrono::milliseconds{ 5 });
    }

    ASSERT_TRUE(waitLine.has_value());
    const Json waitReply = Json::parse(*waitLine);
    EXPECT_EQ(waitReply["id"], 5);
    EXPECT_FALSE(waitReply["result"]["Stopped"].get<bool>());
    EXPECT_GT(waitReply["result"]["TriggeredRevision"].get<uint64_t>(), createdRev);

    // 6. vy.undo (agent-a modifies then undoes)
    const Json agentEdit{
        { "ops", Json::array({
            Json{
                { "kind", "SetField" },
                { "asset", itemId.ToUuidString() },
                { "object", 0 },
                { "fieldPath", "damage" },
                { "valueJson", "99" },
            },
        }) },
    };
    const Json editReply = CallRpc(server, registry, tools, client, 6, "vy.propose", Json{
        { "ProposerName", "agent-b" },
        { "Description", "set 99" },
        { "ProposalJson", agentEdit.dump() },
        { "UseRetryHelper", true },
    });
    ASSERT_EQ(editReply["result"]["Status"], "Committed");

    const Json undoReply = CallRpc(server, registry, tools, client, 7, "vy.undo", Json{
        { "ProposerName", "agent-b" },
        { "Redo", false },
    });
    ASSERT_EQ(undoReply["result"]["Status"], "Committed");

    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        const vy::AssetSnapshot* asset = snap->Find(itemId);
        ASSERT_NE(asset, nullptr);
        EXPECT_EQ(Json::parse(asset->Document.DataJson)["damage"].get<int32_t>(), 20);
    }

    client.Close();
    server.Stop();
    tools.Pump();
    host.Close();
    std::filesystem::remove_all(projectDir, ec);
}

TEST(VerityToolsTest, CancelAsyncWaitersPreventsWake)
{
    const vy::TypeRegistry registry = MakeToolsTestRegistry();
    const vy::AssetId assetId = vy::GenerateAssetId();
    vy::Committer committer{ registry, nullptr };
    auto seed = std::make_unique<vy::Snapshot>();
    auto* asset = new vy::AssetSnapshot{};
    asset->Document.Header.FormatVersion = 1;
    asset->Document.Header.Type = "test.Item";
    asset->Document.Header.SchemaVersion = 1;
    asset->Document.Header.Id = assetId;
    asset->Document.Header.Name = "Item";
    asset->Document.DataJson = R"({"x":1})";
    asset->LogicalPath = "items/one";
    asset->DiskPath = "assets/items/one." + assetId.ShortHex() + ".item.vy.json";
    asset->AssetRevision = vy::Revision{ 1 };
    asset->ObjectRevisions.emplace(vy::ObjectId{ 0 },
                                   vy::ObjectRevisionInfo{ .Rev = vy::Revision{ 1 }, .ModifiedBy = {} });
    seed->Assets.emplace(assetId, asset);
    committer.SeedInitialSnapshot(std::move(seed), vy::Revision{ 1 });
    committer.Start();

    std::atomic<int32_t> wakes{ 0 };
    ASSERT_TRUE(committer.RegisterAsyncWaiter(
        { vy::ReadSetEntry{ .Asset = assetId, .Object = vy::ObjectId{ 0 }, .ReadRevision = vy::Revision{ 1 } } },
        &CancelWakeCounter,
        &wakes));

    committer.CancelAsyncWaiters(&wakes);

    vy::Proposal change{};
    change.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "u" };
    change.Description = "mutate x";
    change.Ops.push_back(vy::OpSetField{
        .Asset = assetId,
        .Object = vy::ObjectId{ 0 },
        .FieldPath = "x",
        .ValueJson = "2",
    });
    ASSERT_TRUE(committer.Submit(std::move(change)).Succeeded());
    EXPECT_EQ(wakes.load(std::memory_order_acquire), 0);

    committer.Stop();
}

TEST(VerityToolsTest, CliHostServesLoopbackRpcAndExitsCleanlyOnStdinClose)
{
    auto network = foundation::net::NetworkSession::Start();
    ASSERT_TRUE(network.has_value());
    const vy::AssetId unique = vy::GenerateAssetId();
    const std::filesystem::path projectDir = std::filesystem::temp_directory_path() / ("vy_cli_host_" + unique.ShortHex());
    std::error_code ec;
    std::filesystem::remove_all(projectDir, ec);
    std::filesystem::create_directories(projectDir / "assets", ec);

    foundation::process::ChildProcessDescription desc;
    desc.Program = std::filesystem::path{ VERITY_CLI_PATH };
    desc.Arguments = { "host", projectDir.string(), "--tool-port=0" };
    desc.Stdin = foundation::process::StdinMode::Pipe;
    desc.Stdout = foundation::process::OutputMode::Capture;
    desc.Stderr = foundation::process::OutputMode::Capture;

    auto started = foundation::process::ChildProcess::Start(desc);
    ASSERT_TRUE(started.has_value());

    // We cannot read stdout incrementally via ChildProcess while running, so verify using a
    // fixed ephemeral probe: bind a temporary port, close it, then pass it to --tool-port.
    // Wait: let's probe an ephemeral port first so we know the exact port without blocking on Wait().
    started->CloseStdin();
    auto firstExit = started->Wait();
    ASSERT_TRUE(firstExit.has_value());
    EXPECT_EQ(firstExit->ExitCode, 0) << firstExit->Stderr.Bytes;
    ASSERT_TRUE(firstExit->Stdout.Bytes.starts_with("Listening on 127.0.0.1:")) << firstExit->Stdout.Bytes;

    // Pick a free port with ToolServer(0), stop it, then start `vy host` on that port.
    int32_t chosenPort = 0;
    {
        agent::ToolServer probe;
        ASSERT_EQ(probe.Start(0), agent::ToolServerResult::Success);
        chosenPort = probe.Port();
        probe.Stop();
    }

    foundation::process::ChildProcessDescription hostDesc;
    hostDesc.Program = std::filesystem::path{ VERITY_CLI_PATH };
    hostDesc.Arguments = { "host", projectDir.string(), "--tool-port=" + std::to_string(chosenPort) };
    hostDesc.Stdin = foundation::process::StdinMode::Pipe;
    hostDesc.Stdout = foundation::process::OutputMode::Capture;
    hostDesc.Stderr = foundation::process::OutputMode::Capture;

    auto hostProc = foundation::process::ChildProcess::Start(hostDesc);
    ASSERT_TRUE(hostProc.has_value());

    LoopbackClient client;
    const auto connectDeadline = std::chrono::steady_clock::now() + std::chrono::seconds{ 5 };

    while (std::chrono::steady_clock::now() < connectDeadline)
    {
        if (client.Connect(chosenPort))
        {
            break;
        }

        std::this_thread::sleep_for(std::chrono::milliseconds{ 20 });
    }

    // Send vy.snapshot
    client.SendLine(R"({"jsonrpc":"2.0","id":1,"method":"tool.call","params":{"name":"vy.snapshot","arguments":{}}})");
    const std::optional<std::string> snapLine = client.TryReadLine(std::chrono::seconds{ 5 });
    ASSERT_TRUE(snapLine.has_value());
    const Json snapReply = Json::parse(*snapLine);
    EXPECT_EQ(snapReply["id"], 1);
    EXPECT_TRUE(snapReply.contains("result")) << snapReply.dump();

    // Send vy.propose (CreateAsset for builtin ocean.SeaState)
    const vy::AssetId seaId = vy::GenerateAssetId();
    const Json proposeArgs{
        { "ProposerName", "cli-test" },
        { "Description", "create sea state" },
        { "ProposalJson", Json{
            { "ops", Json::array({
                Json{
                    { "kind", "CreateAsset" },
                    { "asset", seaId.ToUuidString() },
                    { "type", "ocean.SeaState" },
                    { "logicalPath", "ocean/cli-sea" },
                    { "name", "CLI Sea" },
                    { "initialDataJson", R"({"WindForce":3.0,"SwellHeight":0.5})" },
                    { "tags", Json::array() },
                    { "prototype", nullptr },
                },
            }) },
        }.dump() },
        { "UseRetryHelper", true },
    };
    client.SendLine(Json{
        { "jsonrpc", "2.0" },
        { "id", 2 },
        { "method", "tool.call" },
        { "params", Json{ { "name", "vy.propose" }, { "arguments", proposeArgs } } },
    }.dump());
    const std::optional<std::string> propLine = client.TryReadLine(std::chrono::seconds{ 5 });
    ASSERT_TRUE(propLine.has_value());
    const Json propReply = Json::parse(*propLine);
    EXPECT_EQ(propReply["id"], 2);
    EXPECT_EQ(propReply["result"]["Status"], "Committed") << propReply.dump();

    client.Close();
    hostProc->CloseStdin();
    auto waited = hostProc->Wait();
    ASSERT_TRUE(waited.has_value());
    EXPECT_EQ(waited->ExitCode, 0) << waited->Stderr.Bytes;
    EXPECT_TRUE(waited->Stdout.Bytes.starts_with("Listening on 127.0.0.1:" + std::to_string(chosenPort)))
        << waited->Stdout.Bytes;

    std::filesystem::remove_all(projectDir, ec);
}
