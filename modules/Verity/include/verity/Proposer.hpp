#pragma once
#ifndef DIAMOND_DOGS_VERITY_PROPOSER_HPP
#define DIAMOND_DOGS_VERITY_PROPOSER_HPP
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include <cstdint>
#include <span>
#include <thread>
#include <type_traits>
#include <utility>

namespace vy
{
inline constexpr int32_t k_MaxProposerStaleRetries = 3;

/** @brief Helper wrapping optimistic read-build-submit retries and RunInCommitter fallback. */
class Proposer
{
public:
    Proposer(Committer& _committer, ProposerId _id);

    /** @brief Builds and submits a proposal, retrying up to k_MaxProposerStaleRetries times on Stale
     *  before escalating to RunInCommitter so writers cannot starve. */
    template<typename BuilderFn>
    [[nodiscard]] CommitResult Commit(BuilderFn&& build_proposal)
    {
        for (int32_t attempt = 0; attempt < k_MaxProposerStaleRetries; ++attempt)
        {
            SnapshotHandle snap = committer->ReadSnapshot();
            Proposal proposal = build_proposal(*snap);

            if (!proposal.Proposer.IsValid())
            {
                proposal.Proposer = id;
            }

            // Release the pinned reader slot before blocking on the committer.
            snap.Reset();

            CommitResult result = committer->Submit(std::move(proposal));

            while (result.Status == CommitStatus::QueueFull)
            {
                std::this_thread::yield();
                SnapshotHandle retrySnap = committer->ReadSnapshot();
                Proposal retryProposal = build_proposal(*retrySnap);

                if (!retryProposal.Proposer.IsValid())
                {
                    retryProposal.Proposer = id;
                }

                retrySnap.Reset();
                result = committer->Submit(std::move(retryProposal));
            }

            if (result.Status != CommitStatus::Stale)
            {
                return result;
            }
        }

        using DecayedBuilder = std::remove_reference_t<BuilderFn>;
        DecayedBuilder* builderPtr = &build_proposal;
        CommitResult result = committer->SubmitRunInCommitter(
            id,
            &invokeBuilder<DecayedBuilder>,
            builderPtr,
            k_MaxProposerStaleRetries);

        while (result.Status == CommitStatus::QueueFull)
        {
            std::this_thread::yield();
            result = committer->SubmitRunInCommitter(
                id,
                &invokeBuilder<DecayedBuilder>,
                builderPtr,
                k_MaxProposerStaleRetries);
        }

        return result;
    }

    /** @brief Undoes the most recent commit made by this proposer. */
    [[nodiscard]] CommitResult Undo();

    /** @brief Redoes the most recently undone commit made by this proposer. */
    [[nodiscard]] CommitResult Redo();

    /** @brief Blocks until any watched (Asset, Object) changes, or returns Revision 0 on shutdown. */
    [[nodiscard]] Revision WaitForChange(std::span<const ReadSetEntry> watch_set);

    /** @brief Pins and returns the current committed snapshot. */
    [[nodiscard]] SnapshotHandle ReadSnapshot() const noexcept;

    /** @brief Returns the proposer identity. */
    [[nodiscard]] const ProposerId& Id() const noexcept;

private:
    template<typename BuilderFn>
    static Proposal invokeBuilder(void* user_data, const Snapshot& latest)
    {
        return (*static_cast<BuilderFn*>(user_data))(latest);
    }

    Committer* committer{ nullptr };
    ProposerId id;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROPOSER_HPP
