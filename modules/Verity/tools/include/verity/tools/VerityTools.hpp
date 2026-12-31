#pragma once
#ifndef DIAMOND_DOGS_VERITY_TOOLS_VERITY_TOOLS_HPP
#define DIAMOND_DOGS_VERITY_TOOLS_VERITY_TOOLS_HPP
#include "ToolReply.hpp"
#include "ToolResult.hpp"
#include "containers/DenseHashMap.hpp"
#include "containers/SpscRing.hpp"
#include "reflect/Describe.hpp"
#include "verity/AssetIndex.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"
#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace agent
{
class ToolRegistry;
}

namespace vy
{
class VerityHost;
}

namespace vy::tools
{
struct ProposeParams
{
    std::string ProposerName;
    std::string Description;
    std::string ProposalJson;
    bool UseRetryHelper{ false };
};

struct ProposeReply
{
    std::string Status;
    uint64_t Revision{ 0 };
    std::string StaleJson;
    std::string DiagnosticsJson;
};

struct UndoParams
{
    std::string ProposerName;
    bool Redo{ false };
};

struct UndoReply
{
    std::string Status;
    uint64_t Revision{ 0 };
    std::string StaleJson;
    std::string DiagnosticsJson;
};

struct SnapshotParams
{
    std::string AssetId;
};

struct SnapshotReply
{
    uint64_t Revision{ 0 };
    uint64_t Epoch{ 0 };
    std::string SnapshotJson;
};

struct WaitChangeParams
{
    std::string WatchJson;
};

struct WaitChangeReply
{
    uint64_t TriggeredRevision{ 0 };
    bool Stopped{ false };
};

struct QueryParams
{
    std::string Kind;
    std::string Text;
    std::string TagsCsv;
    std::string AssetId;
    bool IncludeLinks{ false };
};

struct QueryReply
{
    std::string ResultsJson;
};
} // namespace vy::tools

template<>
struct foundation::reflect::Describe<vy::tools::ProposeParams>
{
    static constexpr std::string_view Name{ "vy.tools.ProposeParams" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::ProposeParams, std::string>{ "ProposerName", &vy::tools::ProposeParams::ProposerName, { .Required = true } },
        Field<vy::tools::ProposeParams, std::string>{ "Description", &vy::tools::ProposeParams::Description },
        Field<vy::tools::ProposeParams, std::string>{ "ProposalJson", &vy::tools::ProposeParams::ProposalJson, { .Required = true } },
        Field<vy::tools::ProposeParams, bool>{ "UseRetryHelper", &vy::tools::ProposeParams::UseRetryHelper },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::ProposeReply>
{
    static constexpr std::string_view Name{ "vy.tools.ProposeReply" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::ProposeReply, std::string>{ "Status", &vy::tools::ProposeReply::Status },
        Field<vy::tools::ProposeReply, uint64_t>{ "Revision", &vy::tools::ProposeReply::Revision },
        Field<vy::tools::ProposeReply, std::string>{ "StaleJson", &vy::tools::ProposeReply::StaleJson },
        Field<vy::tools::ProposeReply, std::string>{ "DiagnosticsJson", &vy::tools::ProposeReply::DiagnosticsJson },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::UndoParams>
{
    static constexpr std::string_view Name{ "vy.tools.UndoParams" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::UndoParams, std::string>{ "ProposerName", &vy::tools::UndoParams::ProposerName, { .Required = true } },
        Field<vy::tools::UndoParams, bool>{ "Redo", &vy::tools::UndoParams::Redo },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::UndoReply>
{
    static constexpr std::string_view Name{ "vy.tools.UndoReply" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::UndoReply, std::string>{ "Status", &vy::tools::UndoReply::Status },
        Field<vy::tools::UndoReply, uint64_t>{ "Revision", &vy::tools::UndoReply::Revision },
        Field<vy::tools::UndoReply, std::string>{ "StaleJson", &vy::tools::UndoReply::StaleJson },
        Field<vy::tools::UndoReply, std::string>{ "DiagnosticsJson", &vy::tools::UndoReply::DiagnosticsJson },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::SnapshotParams>
{
    static constexpr std::string_view Name{ "vy.tools.SnapshotParams" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::SnapshotParams, std::string>{ "AssetId", &vy::tools::SnapshotParams::AssetId },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::SnapshotReply>
{
    static constexpr std::string_view Name{ "vy.tools.SnapshotReply" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::SnapshotReply, uint64_t>{ "Revision", &vy::tools::SnapshotReply::Revision },
        Field<vy::tools::SnapshotReply, uint64_t>{ "Epoch", &vy::tools::SnapshotReply::Epoch },
        Field<vy::tools::SnapshotReply, std::string>{ "SnapshotJson", &vy::tools::SnapshotReply::SnapshotJson },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::WaitChangeParams>
{
    static constexpr std::string_view Name{ "vy.tools.WaitChangeParams" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::WaitChangeParams, std::string>{ "WatchJson", &vy::tools::WaitChangeParams::WatchJson, { .Required = true } },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::WaitChangeReply>
{
    static constexpr std::string_view Name{ "vy.tools.WaitChangeReply" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::WaitChangeReply, uint64_t>{ "TriggeredRevision", &vy::tools::WaitChangeReply::TriggeredRevision },
        Field<vy::tools::WaitChangeReply, bool>{ "Stopped", &vy::tools::WaitChangeReply::Stopped },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::QueryParams>
{
    static constexpr std::string_view Name{ "vy.tools.QueryParams" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::QueryParams, std::string>{ "Kind", &vy::tools::QueryParams::Kind, { .Required = true } },
        Field<vy::tools::QueryParams, std::string>{ "Text", &vy::tools::QueryParams::Text },
        Field<vy::tools::QueryParams, std::string>{ "TagsCsv", &vy::tools::QueryParams::TagsCsv },
        Field<vy::tools::QueryParams, std::string>{ "AssetId", &vy::tools::QueryParams::AssetId },
        Field<vy::tools::QueryParams, bool>{ "IncludeLinks", &vy::tools::QueryParams::IncludeLinks },
    };
};

template<>
struct foundation::reflect::Describe<vy::tools::QueryReply>
{
    static constexpr std::string_view Name{ "vy.tools.QueryReply" };
    static constexpr std::tuple Fields
    {
        Field<vy::tools::QueryReply, std::string>{ "ResultsJson", &vy::tools::QueryReply::ResultsJson },
    };
};

namespace vy::tools
{
/** @brief POD completion pushed from Committer's WatchWakeFn to the pump thread without locks. */
struct AsyncWaitCompletion
{
    uint64_t TokenId{ 0 };
    uint64_t TriggeredRevision{ 0 };
};

/** @brief Registers and pumps the five Verity agent RPC commands (vy.propose, vy.undo, vy.snapshot,
 *  vy.wait_change, vy.query) against a live VerityHost without mutexes. */
class VerityToolSet
{
public:
    explicit VerityToolSet(VerityHost& _host);
    ~VerityToolSet();

    VerityToolSet(const VerityToolSet&) = delete;
    VerityToolSet& operator=(const VerityToolSet&) = delete;
    VerityToolSet(VerityToolSet&&) = delete;
    VerityToolSet& operator=(VerityToolSet&&) = delete;

    /** @brief Registers all five Verity tool commands on registry. Must be called before Freeze(). */
    [[nodiscard]] agent::ToolResultCode RegisterAll(agent::ToolRegistry& registry);

    /** @brief Drains async wait wake events from the lock-free ring and completes matching ReplyTokens. */
    void Pump();

private:
    struct ProposeCommand
    {
        static constexpr std::string_view Name{ "vy.propose" };
        static constexpr std::string_view Doc{ "Submits a Verity proposal against the live host." };
        using Params = ProposeParams;
        using Reply = ProposeReply;

        VerityToolSet* Owner{ nullptr };
        void Run(const Params& params, agent::ReplyToken<Reply> token);
    };

    struct UndoCommand
    {
        static constexpr std::string_view Name{ "vy.undo" };
        static constexpr std::string_view Doc{ "Undoes or redoes the most recent commit by an agent proposer." };
        using Params = UndoParams;
        using Reply = UndoReply;

        VerityToolSet* Owner{ nullptr };
        void Run(const Params& params, agent::ReplyToken<Reply> token);
    };

    struct SnapshotCommand
    {
        static constexpr std::string_view Name{ "vy.snapshot" };
        static constexpr std::string_view Doc{ "Reads a summary of all assets or full state of one asset from the snapshot." };
        using Params = SnapshotParams;
        using Reply = SnapshotReply;

        VerityToolSet* Owner{ nullptr };
        void Run(const Params& params, agent::ReplyToken<Reply> token);
    };

    struct WaitChangeCommand
    {
        static constexpr std::string_view Name{ "vy.wait_change" };
        static constexpr std::string_view Doc{ "Waits asynchronously until any watched asset or object revision changes." };
        using Params = WaitChangeParams;
        using Reply = WaitChangeReply;

        VerityToolSet* Owner{ nullptr };
        void Run(const Params& params, agent::ReplyToken<Reply> token);
    };

    struct QueryCommand
    {
        static constexpr std::string_view Name{ "vy.query" };
        static constexpr std::string_view Doc{ "Runs a read-only SQLite AssetIndex query (search, uses, needs, orphans, problems)." };
        using Params = QueryParams;
        using Reply = QueryReply;

        VerityToolSet* Owner{ nullptr };
        void Run(const Params& params, agent::ReplyToken<Reply> token);
    };

    struct PendingWait
    {
        std::vector<ReadSetEntry> WatchSet;
        agent::ReplyToken<WaitChangeReply> Token;
    };

    static void onAsyncWake(void* user_data, Revision triggered_revision) noexcept;

    void runPropose(const ProposeParams& params, agent::ReplyToken<ProposeReply> token);
    void runUndo(const UndoParams& params, agent::ReplyToken<UndoReply> token);
    void runSnapshot(const SnapshotParams& params, agent::ReplyToken<SnapshotReply> token);
    void runWaitChange(const WaitChangeParams& params, agent::ReplyToken<WaitChangeReply> token);
    void runQuery(const QueryParams& params, agent::ReplyToken<QueryReply> token);

    VerityHost& host;
    SpscRing<AsyncWaitCompletion, 256u> wakeRing;
    std::atomic<bool> wakeOverflow{ false };
    std::atomic<bool> stopObserved{ false };

    // Pump-thread-owned state.
    foundation::DenseHashMap<uint64_t, PendingWait> pendingWaits;
    uint64_t nextWaitTokenId{ 1u };
    AssetIndex readIndex;

    ProposeCommand proposeCmd{ this };
    UndoCommand undoCmd{ this };
    SnapshotCommand snapshotCmd{ this };
    WaitChangeCommand waitChangeCmd{ this };
    QueryCommand queryCmd{ this };
};
} // namespace vy::tools

#endif // !DIAMOND_DOGS_VERITY_TOOLS_VERITY_TOOLS_HPP
