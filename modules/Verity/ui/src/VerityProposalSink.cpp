#include "verity/ui/VerityProposalSink.hpp"
#include "EditProposal.hpp"
#include "verity/Committer.hpp"
#include "verity/Proposal.hpp"
#include "verity/Proposer.hpp"
#include "verity/Snapshot.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace vy::ui
{
namespace
{
[[nodiscard]] CommitResult MakeInvalidResult(VerityCode code, std::string path, std::string message)
{
    CommitResult result{};
    result.Status = CommitStatus::InvalidProposal;
    result.Diagnostics.push_back(VerityDiagnostic
    {
        .Severity = DiagnosticSeverity::Error,
        .Code = code,
        .Path = std::move(path),
        .Message = std::move(message),
    });
    return result;
}

[[nodiscard]] std::optional<std::string> OwnedScalarToJson(const dd::ui::OwnedScalarValue& value)
{
    return std::visit(
        [](const auto& typed) -> std::optional<std::string>
        {
            using T = std::decay_t<decltype(typed)>;

            if constexpr (std::is_same_v<T, std::monostate>)
            {
                return std::nullopt;
            }
            else if constexpr (std::is_same_v<T, bool>)
            {
                return MakeBoolJson(typed);
            }
            else if constexpr (std::is_same_v<T, int64_t>)
            {
                return MakeIntJson(typed);
            }
            else if constexpr (std::is_same_v<T, uint64_t>)
            {
                return MakeUintJson(typed);
            }
            else if constexpr (std::is_same_v<T, double>)
            {
                return MakeDoubleJson(typed);
            }
            else if constexpr (std::is_same_v<T, std::string>)
            {
                return MakeStringJson(typed);
            }
        },
        value);
}

[[nodiscard]] bool FitsInt32NonNegative(int64_t value) noexcept
{
    return value >= 0 && value <= static_cast<int64_t>(std::numeric_limits<int32_t>::max());
}

[[nodiscard]] std::optional<ProposalOp> TranslateProposalOp(const AssetId& asset_id,
                                                            ObjectId object_id,
                                                            const dd::ui::EditProposal& proposal,
                                                            CommitResult& out_error)
{
    switch (proposal.Op)
    {
    case dd::ui::ProposalOp::SetScalar:
    {
        if (std::holds_alternative<std::monostate>(proposal.Value))
        {
            out_error = MakeInvalidResult(VerityCode::InvalidOperation,
                                          proposal.Path,
                                          "Scalar proposal has no value.");
            return std::nullopt;
        }

        std::optional<std::string> valueJson = OwnedScalarToJson(proposal.Value);

        if (!valueJson.has_value())
        {
            out_error = MakeInvalidResult(VerityCode::NonFiniteNumber,
                                          proposal.Path,
                                          "Scalar value is NaN or infinite.");
            return std::nullopt;
        }

        return OpSetField
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
            .ValueJson = std::move(*valueJson),
        };
    }
    case dd::ui::ProposalOp::SetValueJson:
    {
        const std::string* json = std::get_if<std::string>(&proposal.Value);

        if (json == nullptr)
        {
            out_error = MakeInvalidResult(VerityCode::InvalidOperation, proposal.Path, "Proposal has no JSON.");
            return std::nullopt;
        }

        return OpSetField
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
            .ValueJson = *json,
        };
    }
    case dd::ui::ProposalOp::ResizeSequence:
    {
        if (!FitsInt32NonNegative(proposal.IntArgument))
        {
            out_error = MakeInvalidResult(VerityCode::InvalidOperation,
                                          proposal.Path,
                                          "Sequence size must be a non-negative 32-bit integer.");
            return std::nullopt;
        }

        return OpResizeSequence
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
            .NewSize = static_cast<int32_t>(proposal.IntArgument),
        };
    }
    case dd::ui::ProposalOp::EmplaceOptional:
    {
        std::string valueJson;

        if (!std::holds_alternative<std::monostate>(proposal.Value))
        {
            std::optional<std::string> converted = OwnedScalarToJson(proposal.Value);

            if (!converted.has_value())
            {
                out_error = MakeInvalidResult(VerityCode::NonFiniteNumber,
                                              proposal.Path,
                                              "Optional value is NaN or infinite.");
                return std::nullopt;
            }

            valueJson = std::move(*converted);
        }

        return OpEmplaceOptional
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
            .ValueJson = std::move(valueJson),
        };
    }
    case dd::ui::ProposalOp::ResetOptional:
        return OpResetOptional
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
        };
    case dd::ui::ProposalOp::SetVariantIndex:
    {
        if (!FitsInt32NonNegative(proposal.IntArgument))
        {
            out_error = MakeInvalidResult(VerityCode::InvalidOperation,
                                          proposal.Path,
                                          "Variant index must be a non-negative 32-bit integer.");
            return std::nullopt;
        }

        std::string valueJson;

        if (!std::holds_alternative<std::monostate>(proposal.Value))
        {
            std::optional<std::string> converted = OwnedScalarToJson(proposal.Value);

            if (!converted.has_value())
            {
                out_error = MakeInvalidResult(VerityCode::NonFiniteNumber,
                                              proposal.Path,
                                              "Variant value is NaN or infinite.");
                return std::nullopt;
            }

            valueJson = std::move(*converted);
        }

        return OpSetVariantIndex
        {
            .Asset = asset_id,
            .Object = object_id,
            .FieldPath = proposal.Path,
            .VariantIndex = static_cast<int32_t>(proposal.IntArgument),
            .ValueJson = std::move(valueJson),
        };
    }
    case dd::ui::ProposalOp::Invalid:
        break;
    }

    out_error = MakeInvalidResult(VerityCode::InvalidOperation,
                                  proposal.Path,
                                  "EditProposal has invalid ProposalOp.");
    return std::nullopt;
}
} // namespace

VerityProposalSink::VerityProposalSink(Committer& _committer,
                                       AssetId _asset_id,
                                       ObjectId _object_id,
                                       ProposerId _proposer_id) :
    committer{ &_committer },
    boundAssetId{ _asset_id },
    boundObjectId{ _object_id },
    proposerId{ std::move(_proposer_id) }
{
}

void VerityProposalSink::SetTarget(AssetId asset_id, ObjectId object_id) noexcept
{
    boundAssetId = asset_id;
    boundObjectId = object_id;
}

void VerityProposalSink::SetPreviewCallback(PreviewCallback callback) noexcept
{
    previewCallback = callback;
}

void VerityProposalSink::SetCommitCallback(CommitCallback callback) noexcept
{
    commitCallback = callback;
}

const CommitResult& VerityProposalSink::LastCommitResult() const noexcept
{
    return lastCommitResult;
}

void VerityProposalSink::Push(dd::ui::EditProposal proposal)
{
    if (proposal.Commit == dd::ui::CommitKind::Preview)
    {
        if (previewCallback)
        {
            previewCallback(proposal);
        }

        return;
    }

    if (proposal.Commit != dd::ui::CommitKind::Commit)
    {
        lastCommitResult = MakeInvalidResult(VerityCode::InvalidOperation,
                                             proposal.Path,
                                             "EditProposal has invalid CommitKind.");

        if (commitCallback)
        {
            commitCallback(lastCommitResult);
        }

        return;
    }

    const ObjectId effectiveObjectId = proposal.TargetId != 0u ? ObjectId{ proposal.TargetId } : boundObjectId;
    CommitResult errorResult{};
    std::optional<ProposalOp> translated =
        TranslateProposalOp(boundAssetId, effectiveObjectId, proposal, errorResult);

    if (!translated.has_value())
    {
        lastCommitResult = std::move(errorResult);

        if (commitCallback)
        {
            commitCallback(lastCommitResult);
        }

        return;
    }

    Proposer proposer{ *committer, proposerId };
    lastCommitResult = proposer.Commit([&](const Snapshot& snapshot)
    {
        const std::optional<ObjectRevisionInfo> info = snapshot.RevisionOf(boundAssetId, effectiveObjectId);
        const Revision expectedRev = info.has_value() ? info->Rev : Revision{ 0 };

        Proposal vyProposal{};
        vyProposal.Proposer = proposerId;
        vyProposal.Description = proposal.Path;
        vyProposal.ReadSet.push_back(ReadSetEntry
        {
            .Asset = boundAssetId,
            .Object = effectiveObjectId,
            .ReadRevision = expectedRev,
        });
        vyProposal.Ops.push_back(*translated);
        return vyProposal;
    });

    if (commitCallback)
    {
        commitCallback(lastCommitResult);
    }
}
} // namespace vy::ui
