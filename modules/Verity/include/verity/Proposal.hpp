#pragma once
#ifndef DIAMOND_DOGS_VERITY_PROPOSAL_HPP
#define DIAMOND_DOGS_VERITY_PROPOSAL_HPP
#include "verity/AssetHeader.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace vy
{
/** @brief Who made a proposal. Undo stacks are kept per proposer. */
enum class ProposerKind : uint8_t
{
    Invalid = 0,
    User,
    Agent,
    Disk,
    System,
};

[[nodiscard]] std::string_view ToString(ProposerKind kind) noexcept;

struct ProposerId
{
    ProposerKind Kind{ ProposerKind::Invalid };
    std::string Name;

    /** @brief Returns true when the kind is set and the name is not empty. */
    [[nodiscard]] bool IsValid() const noexcept;

    friend bool operator==(const ProposerId&, const ProposerId&) noexcept = default;
};

struct ProposerIdHasher
{
    [[nodiscard]] size_t operator()(const ProposerId& id) const noexcept;
};

/** @brief One revision that a proposal read. Object.Value == 0 means the revision of the whole asset. */
struct ReadSetEntry
{
    AssetId Asset{};
    ObjectId Object{};
    Revision ReadRevision{};
};

// ---- The operations of a proposal. Every ValueJson and ObjectJson holds canonical compact JSON text. ----

struct OpSetField
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
    std::string ValueJson;
};

struct OpAddObject
{
    AssetId Asset{};
    ObjectId Object{};
    std::string ObjectJson;
};

struct OpRemoveObject
{
    AssetId Asset{};
    ObjectId Object{};
};

struct OpResizeSequence
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
    int32_t NewSize{ 0 };
};

struct OpEmplaceOptional
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
    std::string ValueJson;
};

struct OpResetOptional
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
};

struct OpSetVariantIndex
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
    int32_t VariantIndex{ 0 };
    std::string ValueJson;
};

struct OpCreateAsset
{
    AssetId Asset{};
    std::string Type;
    std::string LogicalPath;
    std::string Name;
    std::string InitialDataJson;
    std::vector<std::string> Tags;
    std::optional<AssetId> Prototype;
    AssetId ContainerId{};
    std::string SortKey;
    std::vector<AssetLinkEntry> Links;
};

struct OpDeleteAsset
{
    AssetId Asset{};
};

struct OpMoveAsset
{
    AssetId Asset{};
    std::string NewLogicalPath;
};

struct OpSetPrototype
{
    AssetId Asset{};
    std::optional<AssetId> Prototype;
};

struct OpResetOverride
{
    AssetId Asset{};
    std::string FieldPath;
};

using ProposalOp = std::variant<OpSetField,
                                OpAddObject,
                                OpRemoveObject,
                                OpResizeSequence,
                                OpEmplaceOptional,
                                OpResetOptional,
                                OpSetVariantIndex,
                                OpCreateAsset,
                                OpDeleteAsset,
                                OpMoveAsset,
                                OpSetPrototype,
                                OpResetOverride>;

// ---- Scalar values as canonical JSON text, for the ValueJson of an operation ----

[[nodiscard]] std::string MakeBoolJson(bool value);
[[nodiscard]] std::string MakeIntJson(int64_t value);
[[nodiscard]] std::string MakeUintJson(uint64_t value);
/** @brief Returns the shortest text that reads back as the same double. Returns nothing for NaN and infinity. A
 *  value with no fraction keeps a ".0", so that it stays a float when it is read again. */
[[nodiscard]] std::optional<std::string> MakeDoubleJson(double value);
/** @brief Returns the text as a quoted JSON string with the escapes that JSON needs. */
[[nodiscard]] std::string MakeStringJson(std::string_view text);

/** @brief One change that a committed proposal made, with the operation that undoes it. */
struct MutationRecord
{
    AssetId Asset{};
    ObjectId Object{};
    std::string FieldPath;
    std::string OldJson;
    std::string NewJson;
    ProposalOp InverseOp;
};

struct Proposal
{
    ProposerId Proposer;
    std::vector<ReadSetEntry> ReadSet;
    std::vector<ProposalOp> Ops;
    std::string Description;
};

/** @brief An object that changed after the proposal read it. */
struct StaleObject
{
    AssetId Asset{};
    ObjectId Object{};
    Revision Expected{};
    Revision Actual{};
    ProposerId LastModifiedBy;
};

// ---- The checked life cycle of a proposal ----

struct StateSubmitted
{
    int32_t RetryCount{ 0 };
};

struct StateApplied
{
    std::vector<MutationRecord> Mutations;
};

struct StateStale
{
    std::vector<StaleObject> MovedObjects;
    int32_t RetryCount{ 0 };
};

struct StateCommitted
{
    Revision CommittedRevision{};
    std::vector<MutationRecord> Mutations;
    std::vector<VerityDiagnostic> Diagnostics;
};

struct StateInvalid
{
    std::vector<VerityDiagnostic> Diagnostics;
};

struct StateRunInCommitter
{
    int32_t RetryCount{ 0 };
};

using ProposalState =
    std::variant<StateSubmitted, StateApplied, StateStale, StateCommitted, StateInvalid, StateRunInCommitter>;

// Compile-time transition table. A move that is not listed fails to compile.
template<typename From, typename To>
inline constexpr bool k_IsLegalMove{ false };

// The committer applies a proposal, or finds that it read an object that has moved.
template<> inline constexpr bool k_IsLegalMove<StateSubmitted, StateApplied>{ true };
template<> inline constexpr bool k_IsLegalMove<StateSubmitted, StateStale>{ true };
// An applied proposal passes the validators, or fails them.
template<> inline constexpr bool k_IsLegalMove<StateApplied, StateCommitted>{ true };
template<> inline constexpr bool k_IsLegalMove<StateApplied, StateInvalid>{ true };
// A stale proposal is rebuilt and submitted again, or runs inside the committer to get a final answer.
template<> inline constexpr bool k_IsLegalMove<StateStale, StateSubmitted>{ true };
template<> inline constexpr bool k_IsLegalMove<StateStale, StateRunInCommitter>{ true };
template<> inline constexpr bool k_IsLegalMove<StateRunInCommitter, StateCommitted>{ true };
template<> inline constexpr bool k_IsLegalMove<StateRunInCommitter, StateInvalid>{ true };

/** @brief Exactly one state of a proposal. Only Move() changes which one. */
class ProposalMachine
{
public:
    [[nodiscard]] constexpr const ProposalState& State() const noexcept
    {
        return current;
    }

    template<typename S>
    [[nodiscard]] bool Is() const noexcept
    {
        return std::holds_alternative<S>(current);
    }

    // Null in another state. The pointer dangles after Move().
    template<typename S>
    [[nodiscard]] S* TryGet() noexcept
    {
        return std::get_if<S>(&current);
    }

    template<typename S>
    [[nodiscard]] const S* TryGet() const noexcept
    {
        return std::get_if<S>(&current);
    }

    // The proposal must be in state S. The reference dangles after Move().
    template<typename S>
    [[nodiscard]] S& Get() noexcept
    {
        assert(Is<S>() && "the proposal is in another state");

        return *std::get_if<S>(&current);
    }

    template<typename S>
    [[nodiscard]] const S& Get() const noexcept
    {
        assert(Is<S>() && "the proposal is in another state");

        return *std::get_if<S>(&current);
    }

    // Ends the current state, which must be one of From, and destroys its data.
    template<typename... From, typename To>
    void Move(To next)
    {
        static_assert(sizeof...(From) > 0, "name the states that this move can start from");
        static_assert((k_IsLegalMove<From, To> && ...), "add the move to k_IsLegalMove if it is meant");
        assert((Is<From>() || ...) && "the proposal is in a state that this move does not start from");

        current = std::move(next);
    }

    /** @brief Returns true in StateCommitted and StateInvalid, which have no move out. */
    [[nodiscard]] bool IsFinal() const noexcept;

private:
    ProposalState current;
};

enum class CommitStatus : uint8_t
{
    Invalid = 0,
    Committed,
    Stale,
    InvalidProposal,
    QueueFull,
};

[[nodiscard]] std::string_view ToString(CommitStatus status) noexcept;

struct CommitResult
{
    CommitStatus Status{ CommitStatus::Invalid };
    Revision CommittedRevision{};
    std::vector<StaleObject> StaleObjects;
    std::vector<MutationRecord> Mutations;
    std::vector<VerityDiagnostic> Diagnostics;
    bool Durable{ true };

    [[nodiscard]] constexpr bool Succeeded() const noexcept
    {
        return Status == CommitStatus::Committed;
    }
};
} // namespace vy

#endif // !DIAMOND_DOGS_VERITY_PROPOSAL_HPP
