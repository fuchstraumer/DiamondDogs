#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/ProposalApply.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

namespace vy
{
namespace
{
[[nodiscard]] VerityDiagnostic MakeErrorDiagnostic(VerityCode code, std::string message)
{
    return VerityDiagnostic
    {
        .Severity = DiagnosticSeverity::Error,
        .Code = code,
        .Path = {},
        .Message = std::move(message),
    };
}

[[nodiscard]] bool ContainsAsset(std::span<const AssetId> assets, const AssetId& target) noexcept
{
    for (const AssetId& id : assets)
    {
        if (id == target)
        {
            return true;
        }
    }

    return false;
}

[[nodiscard]] Revision ExpectedUndoRevisionForMutation(const MutationRecord& mutation,
                                                       Revision committed_revision) noexcept
{
    // Inverse of delete expects the asset to still be absent. OpRemoveObject keeps a revision
    // tombstone at committed_revision, so all other inverses (including OpAddObject) check committed_revision.
    if (std::holds_alternative<OpCreateAsset>(mutation.InverseOp))
    {
        return Revision{ 0 };
    }

    return committed_revision;
}

struct SubmitterGuard
{
    std::atomic<int32_t>& Counter;

    explicit SubmitterGuard(std::atomic<int32_t>& counter) noexcept :
        Counter{ counter }
    {
        Counter.fetch_add(1, std::memory_order_acq_rel);
    }

    ~SubmitterGuard() noexcept
    {
        Counter.fetch_sub(1, std::memory_order_release);
    }

    SubmitterGuard(const SubmitterGuard&) = delete;
    SubmitterGuard& operator=(const SubmitterGuard&) = delete;
};
} // namespace

Committer::Committer(const TypeRegistry& _registry, const BlobStore* blob_store) :
    registry{ _registry },
    blobStore{ blob_store }
{
}

Committer::~Committer()
{
    Stop();
}

void Committer::SetCommitListener(CommitListenerFn listener, void* user_data) noexcept
{
    assert(!running.load(std::memory_order_acquire) && "SetCommitListener must be called before Start()");
    commitListener = listener;
    commitListenerUserData = user_data;
}

void Committer::SeedInitialSnapshot(std::unique_ptr<Snapshot> initial_snapshot, Revision starting_revision)
{
    assert(!running.load(std::memory_order_acquire) && "SeedInitialSnapshot must be called before Start()");
    assert(initial_snapshot != nullptr);

    initial_snapshot->CommitRevision = starting_revision;
    snapshots.Publish(std::move(initial_snapshot), {});
    currentRevision.store(starting_revision.Value, std::memory_order_release);
}

void Committer::Start()
{
    bool expected = false;

    if (!running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }

    reactorThread = std::thread([this]()
    {
        runLoop();
    });
}

void Committer::Stop()
{
    bool expected = true;

    if (!running.compare_exchange_strong(expected, false, std::memory_order_acq_rel))
    {
        return;
    }

    // Wait for every in-flight submitter to finish its try_push() (or observe running == false)
    // so no message can enter the mailbox after Shutdown.
    while (activeSubmitters.load(std::memory_order_acquire) != 0)
    {
        std::this_thread::yield();
    }

    CommitterMessage shutdown{};
    shutdown.Kind = MessageKind::Shutdown;

    while (!mailbox.try_push(&shutdown))
    {
        std::this_thread::yield();
    }

    shutdown.Done.wait(0, std::memory_order_acquire);

    if (reactorThread.joinable())
    {
        reactorThread.join();
    }
}

SnapshotHandle Committer::ReadSnapshot() const noexcept
{
    return snapshots.Read();
}

Revision Committer::CurrentRevision() const noexcept
{
    return Revision{ currentRevision.load(std::memory_order_acquire) };
}

CommitResult Committer::Submit(Proposal proposal)
{
    CommitterMessage message{};
    message.Kind = MessageKind::SubmitProposal;
    message.PendingProposal = std::move(proposal);

    bool pushed = false;
    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            CommitResult result{};
            result.Status = CommitStatus::InvalidProposal;
            result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::InvalidOperation, "Committer is not running."));
            return result;
        }

        pushed = mailbox.try_push(&message);
    }

    if (!pushed)
    {
        CommitResult result{};
        result.Status = CommitStatus::QueueFull;
        result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::QueueFull, "Committer queue is full."));
        return result;
    }

    message.Done.wait(0, std::memory_order_acquire);
    return std::move(message.Result);
}

CommitResult Committer::Undo(const ProposerId& proposer)
{
    CommitterMessage message{};
    message.Kind = MessageKind::Undo;
    message.Proposer = proposer;

    bool pushed = false;
    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            CommitResult result{};
            result.Status = CommitStatus::InvalidProposal;
            result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::InvalidOperation, "Committer is not running."));
            return result;
        }

        pushed = mailbox.try_push(&message);
    }

    if (!pushed)
    {
        CommitResult result{};
        result.Status = CommitStatus::QueueFull;
        result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::QueueFull, "Committer queue is full."));
        return result;
    }

    message.Done.wait(0, std::memory_order_acquire);
    return std::move(message.Result);
}

CommitResult Committer::Redo(const ProposerId& proposer)
{
    CommitterMessage message{};
    message.Kind = MessageKind::Redo;
    message.Proposer = proposer;

    bool pushed = false;
    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            CommitResult result{};
            result.Status = CommitStatus::InvalidProposal;
            result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::InvalidOperation, "Committer is not running."));
            return result;
        }

        pushed = mailbox.try_push(&message);
    }

    if (!pushed)
    {
        CommitResult result{};
        result.Status = CommitStatus::QueueFull;
        result.Diagnostics.push_back(MakeErrorDiagnostic(VerityCode::QueueFull, "Committer queue is full."));
        return result;
    }

    message.Done.wait(0, std::memory_order_acquire);
    return std::move(message.Result);
}

Revision Committer::WaitForChange(std::span<const ReadSetEntry> watch_set)
{
    if (watch_set.empty())
    {
        return Revision{ 0 };
    }

    CommitterMessage message{};
    message.Kind = MessageKind::WaitForChange;
    message.WatchSet.assign(watch_set.begin(), watch_set.end());

    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            return Revision{ 0 };
        }

        while (!mailbox.try_push(&message))
        {
            if (!running.load(std::memory_order_acquire))
            {
                return Revision{ 0 };
            }

            std::this_thread::yield();
        }
    }

    message.Done.wait(0, std::memory_order_acquire);
    return message.TriggeredRevision;
}

bool Committer::RegisterAsyncWaiter(std::vector<ReadSetEntry> watch_set,
                                    WatchWakeFn callback,
                                    void* user_data)
{
    if (watch_set.empty() || callback == nullptr)
    {
        return false;
    }

    CommitterMessage* message = new CommitterMessage{};
    message->Kind = MessageKind::AsyncWaitForChange;
    message->WatchSet = std::move(watch_set);
    message->WakeCallback = callback;
    message->UserData = user_data;
    message->HeapAllocated = true;

    bool pushed = false;
    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            delete message;
            return false;
        }

        pushed = mailbox.try_push(message);
    }

    if (!pushed)
    {
        delete message;
        return false;
    }

    return true;
}

void Committer::CancelAsyncWaiters(void* user_data)
{
    CommitterMessage message{};
    message.Kind = MessageKind::CancelAsyncWaiters;
    message.UserData = user_data;

    {
        SubmitterGuard guard{ activeSubmitters };

        if (!running.load(std::memory_order_acquire))
        {
            return;
        }

        while (!mailbox.try_push(&message))
        {
            if (!running.load(std::memory_order_acquire))
            {
                return;
            }

            std::this_thread::yield();
        }
    }

    message.Done.wait(0, std::memory_order_acquire);
}

void Committer::runLoop()
{
    while (true)
    {
        CommitterMessage* message = mailbox.pop();

        if (message == nullptr)
        {
            continue;
        }

        if (message->Kind == MessageKind::Shutdown)
        {
            wakeAllWaitersWithZero();
            signalMessageDone(*message);
            break;
        }

        processMessage(*message);
    }
}

void Committer::processMessage(CommitterMessage& message)
{
    switch (message.Kind)
    {
    case MessageKind::SubmitProposal:
        handleSubmit(message);
        break;
    case MessageKind::Undo:
        handleUndoOrRedo(message, false);
        break;
    case MessageKind::Redo:
        handleUndoOrRedo(message, true);
        break;
    case MessageKind::WaitForChange:
        handleSyncWait(message);
        break;
    case MessageKind::AsyncWaitForChange:
        handleAsyncWait(&message);
        break;
    case MessageKind::CancelAsyncWaiters:
        handleCancelAsyncWaiters(message);
        break;
    case MessageKind::Invalid:
    case MessageKind::Shutdown:
        break;
    }
}

void Committer::handleSubmit(CommitterMessage& message)
{
    const Snapshot* current = snapshots.CurrentForCommitter();
    assert(current != nullptr);

    ProposalMachine machine;
    std::vector<StaleObject> stale = checkReadSet(*current, message.PendingProposal.ReadSet);

    if (!stale.empty())
    {
        machine.Move<StateSubmitted>(StateStale{ .MovedObjects = std::move(stale), .RetryCount = 0 });
        message.Result.Status = CommitStatus::Stale;
        message.Result.StaleObjects = std::move(machine.Get<StateStale>().MovedObjects);
        message.Result.Diagnostics.push_back(
            MakeErrorDiagnostic(VerityCode::ProposalStale, "One or more read-set entries changed before commit."));
        signalMessageDone(message);
        return;
    }

    message.Result = applyAndPublish(machine, message.PendingProposal, true, nullptr);
    signalMessageDone(message);
}

void Committer::handleUndoOrRedo(CommitterMessage& message, bool is_redo)
{
    auto iter = undoStacks.find(message.Proposer);

    if (iter == undoStacks.end())
    {
        message.Result.Status = CommitStatus::InvalidProposal;
        message.Result.Diagnostics.push_back(MakeErrorDiagnostic(
            VerityCode::UndoUnavailable,
            is_redo ? "No redo entry available for proposer." : "No undo entry available for proposer."));
        signalMessageDone(message);
        return;
    }

    std::vector<UndoEntry>& source = is_redo ? iter->second.Redo : iter->second.Undo;
    std::vector<UndoEntry>& target = is_redo ? iter->second.Undo : iter->second.Redo;

    if (source.empty())
    {
        message.Result.Status = CommitStatus::InvalidProposal;
        message.Result.Diagnostics.push_back(MakeErrorDiagnostic(
            VerityCode::UndoUnavailable,
            is_redo ? "No redo entry available for proposer." : "No undo entry available for proposer."));
        signalMessageDone(message);
        return;
    }

    const UndoEntry& entry = source.back();
    Proposal inverse{};
    inverse.Proposer = message.Proposer;
    inverse.Description = (is_redo ? "Redo: " : "Undo: ") + entry.Description;
    inverse.ReadSet.reserve(entry.Expectations.size());
    inverse.Ops.reserve(entry.Mutations.size());

    for (const UndoObjectExpectation& exp : entry.Expectations)
    {
        inverse.ReadSet.push_back(ReadSetEntry
        {
            .Asset = exp.Asset,
            .Object = exp.Object,
            .ReadRevision = exp.ExpectedRevision,
        });
    }

    for (int64_t i = static_cast<int64_t>(entry.Mutations.size()) - 1; i >= 0; --i)
    {
        inverse.Ops.push_back(entry.Mutations[static_cast<size_t>(i)].InverseOp);
    }

    const Snapshot* current = snapshots.CurrentForCommitter();
    assert(current != nullptr);

    ProposalMachine machine;
    std::vector<StaleObject> stale = checkReadSet(*current, inverse.ReadSet);

    if (!stale.empty())
    {
        machine.Move<StateSubmitted>(StateStale{ .MovedObjects = std::move(stale), .RetryCount = 0 });
        message.Result.Status = CommitStatus::Stale;
        message.Result.StaleObjects = std::move(machine.Get<StateStale>().MovedObjects);
        message.Result.Diagnostics.push_back(
            MakeErrorDiagnostic(VerityCode::UndoConflict, "Undo/redo target was modified by another commit."));
        signalMessageDone(message);
        return;
    }

    std::vector<UndoObjectExpectation> newExpectations;
    message.Result = applyAndPublish(machine, inverse, false, &newExpectations);

    if (message.Result.Succeeded())
    {
        std::vector<UndoObjectExpectation> poppedExpectations = entry.Expectations;
        std::string description = entry.Description;
        source.pop_back();
        const Revision newRev = message.Result.CommittedRevision;

        // Advance the most recent older entry in source for each touched object only when no other
        // proposer intervened between that older entry and the popped entry.
        for (const UndoObjectExpectation& popped : poppedExpectations)
        {
            Revision newExpectedRevForObj = newRev;

            for (const UndoObjectExpectation& created : newExpectations)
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

                for (UndoObjectExpectation& olderExp : source[static_cast<size_t>(idx)].Expectations)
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

        target.push_back(UndoEntry
        {
            .CommittedRevision = newRev,
            .Description = std::move(description),
            .Mutations = message.Result.Mutations,
            .Expectations = std::move(newExpectations),
        });
    }

    signalMessageDone(message);
}

void Committer::handleSyncWait(CommitterMessage& message)
{
    const Snapshot* current = snapshots.CurrentForCommitter();
    assert(current != nullptr);

    if (isWatchSetAlreadyChanged(*current, message.WatchSet))
    {
        message.TriggeredRevision = Revision{ currentRevision.load(std::memory_order_relaxed) };
        signalMessageDone(message);
        return;
    }

    syncWaiters.push_back(SyncWaiter{ .Message = &message });
}

void Committer::handleAsyncWait(CommitterMessage* message)
{
    const Snapshot* current = snapshots.CurrentForCommitter();
    assert(current != nullptr);

    if (isWatchSetAlreadyChanged(*current, message->WatchSet))
    {
        const Revision rev{ currentRevision.load(std::memory_order_relaxed) };
        WatchWakeFn callback = message->WakeCallback;
        void* userData = message->UserData;
        delete message;

        if (callback != nullptr)
        {
            callback(userData, rev);
        }

        return;
    }

    asyncWaiters.push_back(AsyncWaiter
    {
        .WatchSet = std::move(message->WatchSet),
        .Callback = message->WakeCallback,
        .UserData = message->UserData,
    });
    delete message;
}

void Committer::handleCancelAsyncWaiters(CommitterMessage& message)
{
    size_t writeIndex = 0u;

    for (size_t readIndex = 0u; readIndex < asyncWaiters.size(); ++readIndex)
    {
        if (asyncWaiters[readIndex].UserData != message.UserData)
        {
            if (writeIndex != readIndex)
            {
                asyncWaiters[writeIndex] = std::move(asyncWaiters[readIndex]);
            }

            ++writeIndex;
        }
    }

    asyncWaiters.resize(writeIndex);
    signalMessageDone(message);
}

void Committer::wakeMatchingWaiters(Revision committed_revision,
                                      std::span<const MutationRecord> mutations,
                                      std::span<const AssetId> modified_assets,
                                      std::span<const AssetId> deleted_assets)
{
    int64_t writeIndex = 0;

    for (size_t readIndex = 0; readIndex < syncWaiters.size(); ++readIndex)
    {
        SyncWaiter& waiter = syncWaiters[readIndex];

        if (waiter.Message != nullptr &&
            doesCommitMatchWatchSet(waiter.Message->WatchSet, mutations, modified_assets, deleted_assets))
        {
            waiter.Message->TriggeredRevision = committed_revision;
            signalMessageDone(*waiter.Message);
        }
        else
        {
            syncWaiters[static_cast<size_t>(writeIndex)] = waiter;
            ++writeIndex;
        }
    }

    syncWaiters.resize(static_cast<size_t>(writeIndex));

    int64_t asyncWriteIndex = 0;

    for (size_t readIndex = 0; readIndex < asyncWaiters.size(); ++readIndex)
    {
        AsyncWaiter& waiter = asyncWaiters[readIndex];

        if (doesCommitMatchWatchSet(waiter.WatchSet, mutations, modified_assets, deleted_assets))
        {
            WatchWakeFn callback = waiter.Callback;
            void* userData = waiter.UserData;

            if (callback != nullptr)
            {
                callback(userData, committed_revision);
            }
        }
        else
        {
            asyncWaiters[static_cast<size_t>(asyncWriteIndex)] = std::move(waiter);
            ++asyncWriteIndex;
        }
    }

    asyncWaiters.resize(static_cast<size_t>(asyncWriteIndex));
}

void Committer::wakeAllWaitersWithZero()
{
    for (SyncWaiter& waiter : syncWaiters)
    {
        if (waiter.Message != nullptr)
        {
            waiter.Message->TriggeredRevision = Revision{ 0 };
            signalMessageDone(*waiter.Message);
        }
    }

    syncWaiters.clear();

    for (AsyncWaiter& waiter : asyncWaiters)
    {
        if (waiter.Callback != nullptr)
        {
            waiter.Callback(waiter.UserData, Revision{ 0 });
        }
    }

    asyncWaiters.clear();
}

bool Committer::isWatchSetAlreadyChanged(const Snapshot& current,
                                         std::span<const ReadSetEntry> watch_set) const noexcept
{
    for (const ReadSetEntry& entry : watch_set)
    {
        const std::optional<ObjectRevisionInfo> info = current.RevisionOf(entry.Asset, entry.Object);
        const uint64_t actual = info.has_value() ? info->Rev.Value : 0u;

        if (actual != entry.ReadRevision.Value)
        {
            return true;
        }
    }

    return false;
}

bool Committer::doesCommitMatchWatchSet(std::span<const ReadSetEntry> watch_set,
                                        std::span<const MutationRecord> mutations,
                                        std::span<const AssetId> modified_assets,
                                        std::span<const AssetId> deleted_assets) const noexcept
{
    for (const ReadSetEntry& entry : watch_set)
    {
        if (ContainsAsset(deleted_assets, entry.Asset))
        {
            return true;
        }

        if (entry.Object.Value == 0)
        {
            if (ContainsAsset(modified_assets, entry.Asset))
            {
                return true;
            }

            for (const MutationRecord& mutation : mutations)
            {
                if (mutation.Asset == entry.Asset)
                {
                    return true;
                }
            }
        }
        else
        {
            for (const MutationRecord& mutation : mutations)
            {
                if (mutation.Asset == entry.Asset &&
                    (mutation.Object == entry.Object || mutation.Object.Value == 0))
                {
                    return true;
                }
            }
        }
    }

    return false;
}

std::vector<StaleObject> Committer::checkReadSet(const Snapshot& current,
                                                 std::span<const ReadSetEntry> read_set) const
{
    std::vector<StaleObject> stale;

    for (const ReadSetEntry& entry : read_set)
    {
        const std::optional<ObjectRevisionInfo> info = current.RevisionOf(entry.Asset, entry.Object);

        if (!info.has_value())
        {
            if (entry.ReadRevision.Value != 0)
            {
                stale.push_back(StaleObject
                {
                    .Asset = entry.Asset,
                    .Object = entry.Object,
                    .Expected = entry.ReadRevision,
                    .Actual = Revision{ 0 },
                    .LastModifiedBy = ProposerId{},
                });
            }

            continue;
        }

        if (info->Rev != entry.ReadRevision)
        {
            stale.push_back(StaleObject
            {
                .Asset = entry.Asset,
                .Object = entry.Object,
                .Expected = entry.ReadRevision,
                .Actual = info->Rev,
                .LastModifiedBy = info->ModifiedBy,
            });
        }
    }

    return stale;
}

std::vector<Committer::UndoObjectExpectation> Committer::buildUndoExpectations(
    const Snapshot& pre_snapshot,
    std::span<const MutationRecord> mutations,
    Revision committed_revision) const
{
    std::vector<UndoObjectExpectation> expectations;
    expectations.reserve(mutations.size());

    for (const MutationRecord& mutation : mutations)
    {
        const Revision expectedRev = ExpectedUndoRevisionForMutation(mutation, committed_revision);
        bool updated = false;

        for (UndoObjectExpectation& existing : expectations)
        {
            if (existing.Asset == mutation.Asset && existing.Object == mutation.Object)
            {
                existing.ExpectedRevision = expectedRev;
                updated = true;
                break;
            }
        }

        if (!updated)
        {
            const std::optional<ObjectRevisionInfo> info =
                pre_snapshot.RevisionOf(mutation.Asset, mutation.Object);
            const Revision preRev = info.has_value() ? info->Rev : Revision{ 0 };
            expectations.push_back(UndoObjectExpectation
            {
                .Asset = mutation.Asset,
                .Object = mutation.Object,
                .PreRevision = preRev,
                .ExpectedRevision = expectedRev,
            });
        }
    }

    return expectations;
}

CommitResult Committer::applyAndPublish(ProposalMachine& machine,
                                        const Proposal& proposal,
                                        bool record_undo,
                                        std::vector<UndoObjectExpectation>* out_expectations)
{
    const Snapshot* current = snapshots.CurrentForCommitter();
    assert(current != nullptr);

    const Revision nextRevision{ currentRevision.load(std::memory_order_relaxed) + 1u };
    ApplyProposalOutput output = ApplyAndValidateProposal(*current, proposal, nextRevision, registry, blobStore);

    machine.Move<StateSubmitted>(StateApplied{ .Mutations = output.Mutations });

    if (!output.Succeeded || output.NextSnapshot == nullptr)
    {
        machine.Move<StateApplied>(StateInvalid{ .Diagnostics = std::move(output.Diagnostics) });

        CommitResult result{};
        result.Status = CommitStatus::InvalidProposal;
        result.Diagnostics = std::move(machine.Get<StateInvalid>().Diagnostics);
        return result;
    }

    std::vector<UndoObjectExpectation> expectations;
    const bool pushUndo = record_undo && !output.Mutations.empty() && proposal.Proposer.IsValid();

    if (pushUndo || out_expectations != nullptr)
    {
        expectations = buildUndoExpectations(*current, output.Mutations, nextRevision);
    }

    snapshots.Publish(std::move(output.NextSnapshot), output.ReplacedAssets);
    const uint64_t publishedEpoch = snapshots.CurrentForCommitter()->Epoch;
    currentRevision.store(nextRevision.Value, std::memory_order_release);

    if (pushUndo)
    {
        ProposerUndoStack& stack = undoStacks[proposal.Proposer];
        stack.Undo.push_back(UndoEntry
        {
            .CommittedRevision = nextRevision,
            .Description = proposal.Description,
            .Mutations = output.Mutations,
            .Expectations = out_expectations != nullptr ? expectations : std::move(expectations),
        });
        stack.Redo.clear();
    }

    if (out_expectations != nullptr)
    {
        *out_expectations = std::move(expectations);
    }

    bool durable = true;
    if (commitListener != nullptr)
    {
        const CommitNotification notification
        {
            .CommittedRevision = nextRevision,
            .SnapshotEpoch = publishedEpoch,
            .Proposer = proposal.Proposer,
            .Description = proposal.Description,
            .Ops = proposal.Ops,
            .Mutations = output.Mutations,
            .ModifiedAssets = output.ModifiedAssets,
            .DeletedAssets = output.DeletedAssets,
            .OutDiagnostics = &output.Diagnostics,
            .OutDurable = &durable,
        };
        commitListener(commitListenerUserData, notification);
    }

    wakeMatchingWaiters(nextRevision, output.Mutations, output.ModifiedAssets, output.DeletedAssets);

    machine.Move<StateApplied>(StateCommitted
    {
        .CommittedRevision = nextRevision,
        .Mutations = std::move(output.Mutations),
        .Diagnostics = std::move(output.Diagnostics),
    });

    StateCommitted& committed = machine.Get<StateCommitted>();
    CommitResult result{};
    result.Status = CommitStatus::Committed;
    result.CommittedRevision = committed.CommittedRevision;
    result.Mutations = std::move(committed.Mutations);
    result.Diagnostics = std::move(committed.Diagnostics);
    result.Durable = durable;
    return result;
}

void Committer::signalMessageDone(CommitterMessage& message) noexcept
{
    message.Done.store(1, std::memory_order_release);
    message.Done.notify_one();
}
} // namespace vy
