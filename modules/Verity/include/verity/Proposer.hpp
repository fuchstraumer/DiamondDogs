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
#include <utility>

namespace vy
{
inline constexpr int32_t k_MaxProposerStaleRetries = 3;

/** @brief Helper wrapping optimistic read-build-submit retries on Stale and QueueFull results. */
class Proposer
{
public:
    Proposer(Committer& _committer, ProposerId _id);

    /** @brief Builds and submits a proposal, retrying up to k_MaxProposerStaleRetries times on Stale.
     *  Returns the final CommitResult (including Stale with StaleObjects if all attempts conflict). */
    template<typename BuilderFn>
    [[nodiscard]] CommitResult Commit(BuilderFn&& build_proposal)
    {
        CommitResult result{};

        for (int32_t attempt = 0; attempt < k_MaxProposerStaleRetries; ++attempt)
        {
            do
            {
                SnapshotHandle snap = committer->ReadSnapshot();
                Proposal proposal = build_proposal(*snap);

                if (!proposal.Proposer.IsValid())
                {
                    proposal.Proposer = id;
                }

                // Release the pinned reader slot before blocking on the committer.
                snap.Reset();
                result = committer->Submit(std::move(proposal));

                if (result.Status == CommitStatus::QueueFull)
                {
                    std::this_thread::yield();
                }
            }
            while (result.Status == CommitStatus::QueueFull);

            if (result.Status != CommitStatus::Stale)
            {
                return result;
            }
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
    Committer* committer{ nullptr };
    ProposerId id;
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROPOSER_HPP
