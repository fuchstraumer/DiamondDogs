#pragma once
#ifndef DIAMOND_DOGS_VERITY_COMMITTER_HPP
#define DIAMOND_DOGS_VERITY_COMMITTER_HPP
#include "containers/DenseHashMap.hpp"
#include "containers/mwsrQueue.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace vy
{
class BlobStore;
class TypeRegistry;

/** @brief Payload delivered to the commit listener immediately after a snapshot is published. */
struct CommitNotification
{
    Revision CommittedRevision{};
    uint64_t SnapshotEpoch{ 0 };
    ProposerId Proposer;
    std::string Description;
    std::span<const ProposalOp> Ops;
    std::span<const MutationRecord> Mutations;
    std::span<const AssetId> ModifiedAssets;
    std::span<const AssetId> DeletedAssets;
    std::vector<VerityDiagnostic>* OutDiagnostics{ nullptr };
    bool* OutDurable{ nullptr };
};

using CommitListenerFn = void (*)(void* user_data, const CommitNotification& notification);
using WatchWakeFn = void (*)(void* user_data, Revision triggered_revision);

/** @brief Returns true if any entry in watch_set has a different revision in snapshot. */
[[nodiscard]] bool IsWatchSetChanged(const Snapshot& snapshot,
                                     std::span<const ReadSetEntry> watch_set) noexcept;

/** @brief Single-writer reactor thread that serializes proposals, validates invariants,
 *  maintains per-proposer undo stacks, publishes immutable snapshots, and wakes STM waiters. */
class Committer
{
public:
    Committer(const TypeRegistry& _registry, const BlobStore* blob_store);
    ~Committer();

    Committer(const Committer&) = delete;
    Committer& operator=(const Committer&) = delete;
    Committer(Committer&&) = delete;
    Committer& operator=(Committer&&) = delete;

    /** @brief Registers a listener invoked on the committer thread right after Publish(). Call before Start(). */
    void SetCommitListener(CommitListenerFn listener, void* user_data) noexcept;

    /** @brief Installs an initial snapshot and starting revision before Start(). */
    void SeedInitialSnapshot(std::unique_ptr<Snapshot> initial_snapshot, Revision starting_revision);

    /** @brief Starts the committer reactor thread. Idempotent. */
    void Start();

    /** @brief Stops the committer reactor thread and wakes any remaining waiters with Revision 0. Idempotent. */
    void Stop();

    /** @brief Pins and returns the latest committed snapshot for lock-free reading on any thread. */
    [[nodiscard]] SnapshotHandle ReadSnapshot() const noexcept;

    /** @brief Returns the latest committed revision number. */
    [[nodiscard]] Revision CurrentRevision() const noexcept;

    /** @brief Submits a proposal for Kung-Robinson read-set check, apply, validate, and commit. */
    [[nodiscard]] CommitResult Submit(Proposal proposal);

    /** @brief Undoes the most recent committed mutation by proposer if touched objects have not moved. */
    [[nodiscard]] CommitResult Undo(const ProposerId& proposer);

    /** @brief Redoes the most recently undone mutation by proposer if touched objects have not moved. */
    [[nodiscard]] CommitResult Redo(const ProposerId& proposer);

    /** @brief Blocks the calling thread until any watched (Asset, Object) changes, or returns Revision 0 on Stop(). */
    [[nodiscard]] Revision WaitForChange(std::span<const ReadSetEntry> watch_set);

    /** @brief Registers a non-blocking waiter invoked on the committer thread when any watched object changes. */
    [[nodiscard]] bool RegisterAsyncWaiter(std::vector<ReadSetEntry> watch_set,
                                           WatchWakeFn callback,
                                           void* user_data);

    /** @brief Synchronously removes every registered async waiter matching user_data on the committer thread. */
    void CancelAsyncWaiters(void* user_data);

private:
    enum class MessageKind : uint8_t
    {
        Invalid = 0,
        Shutdown,
        SubmitProposal,
        Undo,
        Redo,
        WaitForChange,
        AsyncWaitForChange,
        CancelAsyncWaiters,
    };

    struct CommitterMessage
    {
        MessageKind Kind{ MessageKind::Shutdown };
        Proposal PendingProposal;
        ProposerId Proposer;
        void* UserData{ nullptr };
        std::vector<ReadSetEntry> WatchSet;
        WatchWakeFn WakeCallback{ nullptr };
        CommitResult Result;
        Revision TriggeredRevision{};
        std::atomic<uint8_t> Done{ 0 };
    };

    struct UndoObjectExpectation
    {
        AssetId Asset{};
        ObjectId Object{};
        Revision PreRevision{};
        Revision ExpectedRevision{};
    };

    struct UndoEntry
    {
        Revision CommittedRevision{};
        std::string Description;
        std::vector<MutationRecord> Mutations;
        std::vector<UndoObjectExpectation> Expectations;
    };

    struct ProposerUndoStack
    {
        std::vector<UndoEntry> Undo;
        std::vector<UndoEntry> Redo;
    };

    struct SyncWaiter
    {
        CommitterMessage* Message{ nullptr };
    };

    struct AsyncWaiter
    {
        std::vector<ReadSetEntry> WatchSet;
        WatchWakeFn Callback{ nullptr };
        void* UserData{ nullptr };
    };

    void runLoop();
    void processMessage(CommitterMessage& message);
    void handleSubmit(CommitterMessage& message);
    void handleUndoOrRedo(CommitterMessage& message, bool is_redo);
    void handleSyncWait(CommitterMessage& message);
    void handleAsyncWait(CommitterMessage* message);
    void handleCancelAsyncWaiters(CommitterMessage& message);
    void wakeMatchingWaiters(Revision committed_revision,
                             std::span<const MutationRecord> mutations,
                             std::span<const AssetId> modified_assets,
                             std::span<const AssetId> deleted_assets);
    void wakeAllWaitersWithZero();
    [[nodiscard]] bool doesCommitMatchWatchSet(std::span<const ReadSetEntry> watch_set,
                                               std::span<const MutationRecord> mutations,
                                               std::span<const AssetId> modified_assets,
                                               std::span<const AssetId> deleted_assets) const noexcept;
    [[nodiscard]] std::vector<StaleObject> checkReadSet(const Snapshot& current,
                                                        std::span<const ReadSetEntry> read_set) const;
    [[nodiscard]] std::vector<UndoObjectExpectation> buildUndoExpectations(
        const Snapshot& pre_snapshot,
        std::span<const MutationRecord> mutations,
        Revision committed_revision) const;
    [[nodiscard]] CommitResult applyAndPublish(ProposalMachine& machine,
                                               const Proposal& proposal,
                                               bool record_undo,
                                               std::vector<UndoObjectExpectation>* out_expectations);
    void advanceOlderExpectations(std::vector<UndoEntry>& source,
                                  std::span<const UndoObjectExpectation> popped_expectations,
                                  std::span<const UndoObjectExpectation> new_expectations,
                                  Revision new_rev);
    [[nodiscard]] CommitResult sendAndWait(CommitterMessage& message);
    void signalMessageDone(CommitterMessage& message) noexcept;

    const TypeRegistry& registry;
    const BlobStore* blobStore{ nullptr };
    SnapshotStore snapshots;
    std::atomic<uint64_t> currentRevision{ 0 };
    std::atomic<int32_t> activeSubmitters{ 0 };
    std::atomic<bool> running{ false };
    CommitListenerFn commitListener{ nullptr };
    void* commitListenerUserData{ nullptr };
    mwsrQueue<CommitterMessage*> mailbox;
    std::thread reactorThread;

    // Accessed strictly from the committer reactor thread.
    foundation::DenseHashMap<ProposerId, ProposerUndoStack, ProposerIdHasher> undoStacks;
    std::vector<SyncWaiter> syncWaiters;
    std::vector<AsyncWaiter> asyncWaiters;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_COMMITTER_HPP
