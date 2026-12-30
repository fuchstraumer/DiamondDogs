#pragma once
#ifndef DIAMOND_DOGS_VERITY_UI_VERITY_PROPOSAL_SINK_HPP
#define DIAMOND_DOGS_VERITY_UI_VERITY_PROPOSAL_SINK_HPP
#include "EditProposal.hpp"
#include "utility/Delegate.hpp"
#include "verity/Proposal.hpp"
#include "verity/VerityIds.hpp"

namespace vy
{
class Committer;
}

namespace vy::ui
{
/** @brief Adapts dd::ui::EditProposalSink to a Verity Committer. Preview edits invoke the preview callback
 *  without submitting commits; Commit edits translate into vy::ProposalOp and submit through vy::Proposer. */
class VerityProposalSink final : public dd::ui::EditProposalSink
{
public:
    using PreviewCallback = Delegate<void(const dd::ui::EditProposal&)>;
    using CommitCallback = Delegate<void(const CommitResult&)>;

    VerityProposalSink(Committer& _committer,
                       AssetId _asset_id,
                       ObjectId _object_id,
                       ProposerId _proposer_id);

    /** @brief Retargets subsequent proposals to a different asset and default object. */
    void SetTarget(AssetId asset_id, ObjectId object_id) noexcept;

    /** @brief Sets the callback invoked for CommitKind::Preview edits. */
    void SetPreviewCallback(PreviewCallback callback) noexcept;

    /** @brief Sets the callback invoked after every CommitKind::Commit edit completes (or is rejected). */
    void SetCommitCallback(CommitCallback callback) noexcept;

    /** @brief Returns the CommitResult from the most recent CommitKind::Commit edit. */
    [[nodiscard]] const CommitResult& LastCommitResult() const noexcept;

    /** @brief Routes Preview edits to previewCallback and submits Commit edits through Committer. */
    void Push(dd::ui::EditProposal proposal) final;

private:
    Committer* committer{ nullptr };
    AssetId boundAssetId{};
    ObjectId boundObjectId{};
    ProposerId proposerId;
    PreviewCallback previewCallback;
    CommitCallback commitCallback;
    CommitResult lastCommitResult;
};
} // namespace vy::ui

#endif // !DIAMOND_DOGS_VERITY_UI_VERITY_PROPOSAL_SINK_HPP
