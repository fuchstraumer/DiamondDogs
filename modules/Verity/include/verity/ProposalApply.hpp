#pragma once
#ifndef DIAMOND_DOGS_VERITY_PROPOSAL_APPLY_HPP
#define DIAMOND_DOGS_VERITY_PROPOSAL_APPLY_HPP
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <memory>
#include <vector>

namespace vy
{
class BlobStore;
class TypeRegistry;

struct ApplyProposalOutput
{
    bool Succeeded{ false };
    std::unique_ptr<Snapshot> NextSnapshot;
    std::vector<const AssetSnapshot*> ReplacedAssets;
    std::vector<MutationRecord> Mutations;
    std::vector<AssetId> ModifiedAssets;
    std::vector<AssetId> DeletedAssets;
    std::vector<VerityDiagnostic> Diagnostics;
};

/** @brief Applies all ops of proposal onto a copy-on-write clone of base and runs typed + project validators on
 *  the resulting state. Never mutates base. On failure, returns Succeeded == false with diagnostics and frees all
 *  working AssetSnapshot copies. */
[[nodiscard]] ApplyProposalOutput ApplyAndValidateProposal(const Snapshot& base,
                                                           const Proposal& proposal,
                                                           Revision next_revision,
                                                           const TypeRegistry& registry,
                                                           const BlobStore* blob_store);
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROPOSAL_APPLY_HPP
