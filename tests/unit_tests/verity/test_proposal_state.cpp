#include "verity/Proposal.hpp"
#include "verity/VerityResult.hpp"
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
using vy::StateApplied;
using vy::StateCommitted;
using vy::StateInvalid;
using vy::StateRunInCommitter;
using vy::StateStale;
using vy::StateSubmitted;
using vy::k_IsLegalMove;

// The legal moves of the life cycle.
static_assert(k_IsLegalMove<StateSubmitted, StateApplied>);
static_assert(k_IsLegalMove<StateSubmitted, StateStale>);
static_assert(k_IsLegalMove<StateApplied, StateCommitted>);
static_assert(k_IsLegalMove<StateApplied, StateInvalid>);
static_assert(k_IsLegalMove<StateStale, StateSubmitted>);
static_assert(k_IsLegalMove<StateStale, StateRunInCommitter>);
static_assert(k_IsLegalMove<StateRunInCommitter, StateCommitted>);
static_assert(k_IsLegalMove<StateRunInCommitter, StateInvalid>);

// A few of the moves that must stay illegal.
static_assert(!k_IsLegalMove<StateSubmitted, StateCommitted>);
static_assert(!k_IsLegalMove<StateSubmitted, StateInvalid>);
static_assert(!k_IsLegalMove<StateSubmitted, StateRunInCommitter>);
static_assert(!k_IsLegalMove<StateSubmitted, StateSubmitted>);
static_assert(!k_IsLegalMove<StateApplied, StateSubmitted>);
static_assert(!k_IsLegalMove<StateApplied, StateStale>);
static_assert(!k_IsLegalMove<StateStale, StateCommitted>);
static_assert(!k_IsLegalMove<StateStale, StateApplied>);
static_assert(!k_IsLegalMove<StateRunInCommitter, StateStale>);
static_assert(!k_IsLegalMove<StateRunInCommitter, StateSubmitted>);
static_assert(!k_IsLegalMove<StateCommitted, StateSubmitted>);
static_assert(!k_IsLegalMove<StateCommitted, StateInvalid>);
static_assert(!k_IsLegalMove<StateInvalid, StateCommitted>);
static_assert(!k_IsLegalMove<StateInvalid, StateSubmitted>);

static_assert(std::is_nothrow_move_constructible_v<vy::ProposerId>);
static_assert(std::is_nothrow_move_assignable_v<vy::ProposerId>);

[[nodiscard]] vy::AssetId MakeId(uint64_t low)
{
    return vy::AssetId{ 0x1000u, low };
}

[[nodiscard]] vy::StaleObject MakeStale(uint64_t low)
{
    vy::StaleObject stale;
    stale.Asset = MakeId(low);
    stale.Object = vy::ObjectId{ 3 };
    stale.Expected = vy::Revision{ 4 };
    stale.Actual = vy::Revision{ 9 };
    stale.LastModifiedBy = vy::ProposerId{ vy::ProposerKind::User, "ada" };

    return stale;
}

[[nodiscard]] std::vector<vy::MutationRecord> MakeMutations()
{
    vy::MutationRecord record;
    record.Asset = MakeId(1);
    record.Object = vy::ObjectId{ 2 };
    record.FieldPath = "params.Octaves";
    record.OldJson = "3";
    record.NewJson = "5";
    record.InverseOp = vy::OpSetField{ MakeId(1), vy::ObjectId{ 2 }, "params.Octaves", "3" };

    return { record };
}
} // namespace

TEST(ProposalState, StartsSubmittedWithNoRetries)
{
    const vy::ProposalMachine machine;

    ASSERT_TRUE(machine.Is<StateSubmitted>());
    EXPECT_EQ(machine.Get<StateSubmitted>().RetryCount, 0);
    EXPECT_FALSE(machine.IsFinal());
    EXPECT_NE(machine.TryGet<StateSubmitted>(), nullptr);
    EXPECT_EQ(machine.TryGet<StateApplied>(), nullptr);
    EXPECT_TRUE(std::holds_alternative<StateSubmitted>(machine.State()));
}

TEST(ProposalState, SubmittedToAppliedToCommitted)
{
    vy::ProposalMachine machine;

    machine.Move<StateSubmitted>(StateApplied{ MakeMutations() });
    ASSERT_TRUE(machine.Is<StateApplied>());
    EXPECT_EQ(machine.Get<StateApplied>().Mutations.size(), 1u);
    EXPECT_FALSE(machine.IsFinal());

    machine.Move<StateApplied>(StateCommitted{ vy::Revision{ 7 }, MakeMutations(), {} });
    ASSERT_TRUE(machine.Is<StateCommitted>());
    EXPECT_EQ(machine.Get<StateCommitted>().CommittedRevision, vy::Revision{ 7 });
    EXPECT_EQ(machine.Get<StateCommitted>().Mutations.size(), 1u);
    EXPECT_TRUE(machine.IsFinal());
}

TEST(ProposalState, SubmittedToAppliedToInvalid)
{
    vy::ProposalMachine machine;

    machine.Move<StateSubmitted>(StateApplied{ MakeMutations() });

    vy::VerityDiagnostic diagnostic;
    diagnostic.Severity = vy::DiagnosticSeverity::Error;
    diagnostic.Code = vy::VerityCode::FieldOutOfRange;
    diagnostic.Path = "params.Octaves";
    machine.Move<StateApplied>(StateInvalid{ { diagnostic } });

    ASSERT_TRUE(machine.Is<StateInvalid>());
    ASSERT_EQ(machine.Get<StateInvalid>().Diagnostics.size(), 1u);
    EXPECT_EQ(machine.Get<StateInvalid>().Diagnostics[0].Code, vy::VerityCode::FieldOutOfRange);
    EXPECT_TRUE(machine.IsFinal());
}

TEST(ProposalState, StaleRetriesThenRunsInCommitterAndCommits)
{
    vy::ProposalMachine machine;

    machine.Move<StateSubmitted>(StateStale{ { MakeStale(1) }, 0 });
    ASSERT_TRUE(machine.Is<StateStale>());
    ASSERT_EQ(machine.Get<StateStale>().MovedObjects.size(), 1u);
    EXPECT_EQ(machine.Get<StateStale>().MovedObjects[0].Actual, vy::Revision{ 9 });

    // Two rebuilds, each ending in another stale answer.
    machine.Move<StateStale>(StateSubmitted{ 1 });
    EXPECT_EQ(machine.Get<StateSubmitted>().RetryCount, 1);
    machine.Move<StateSubmitted>(StateStale{ { MakeStale(2) }, 1 });
    machine.Move<StateStale>(StateSubmitted{ 2 });
    machine.Move<StateSubmitted>(StateStale{ { MakeStale(3) }, 2 });

    // The last attempt runs inside the committer, where no other writer can move an object.
    machine.Move<StateStale>(StateRunInCommitter{ 2 });
    ASSERT_TRUE(machine.Is<StateRunInCommitter>());
    EXPECT_EQ(machine.Get<StateRunInCommitter>().RetryCount, 2);
    EXPECT_FALSE(machine.IsFinal());

    machine.Move<StateRunInCommitter>(StateCommitted{ vy::Revision{ 11 }, {}, {} });
    EXPECT_TRUE(machine.Is<StateCommitted>());
    EXPECT_TRUE(machine.IsFinal());
}

TEST(ProposalState, RunInCommitterCanEndInvalid)
{
    vy::ProposalMachine machine;

    machine.Move<StateSubmitted>(StateStale{ { MakeStale(1) }, 0 });
    machine.Move<StateStale>(StateRunInCommitter{ 0 });
    machine.Move<StateRunInCommitter>(StateInvalid{ {} });

    EXPECT_TRUE(machine.Is<StateInvalid>());
    EXPECT_TRUE(machine.IsFinal());
}

TEST(ProposalState, MoveFromSeveralStatesAcceptsEachOfThem)
{
    // Both Applied and RunInCommitter end in Committed. One call names both.
    vy::ProposalMachine fromApplied;
    fromApplied.Move<StateSubmitted>(StateApplied{});
    fromApplied.Move<StateApplied, StateRunInCommitter>(StateCommitted{ vy::Revision{ 1 }, {}, {} });
    EXPECT_TRUE(fromApplied.Is<StateCommitted>());

    vy::ProposalMachine fromRun;
    fromRun.Move<StateSubmitted>(StateStale{});
    fromRun.Move<StateStale>(StateRunInCommitter{});
    fromRun.Move<StateApplied, StateRunInCommitter>(StateCommitted{ vy::Revision{ 2 }, {}, {} });
    EXPECT_TRUE(fromRun.Is<StateCommitted>());
}

TEST(ProposalState, StateDataIsGoneAfterAMove)
{
    vy::ProposalMachine machine;

    machine.Move<StateSubmitted>(StateApplied{ MakeMutations() });
    machine.Move<StateApplied>(StateCommitted{ vy::Revision{ 5 }, {}, {} });

    EXPECT_EQ(machine.TryGet<StateApplied>(), nullptr);
    EXPECT_NE(machine.TryGet<StateCommitted>(), nullptr);
}

TEST(ProposalScalarJson, BoolAndIntegers)
{
    EXPECT_EQ(vy::MakeBoolJson(true), "true");
    EXPECT_EQ(vy::MakeBoolJson(false), "false");
    EXPECT_EQ(vy::MakeIntJson(0), "0");
    EXPECT_EQ(vy::MakeIntJson(-42), "-42");
    EXPECT_EQ(vy::MakeIntJson(std::numeric_limits<int64_t>::min()), "-9223372036854775808");
    EXPECT_EQ(vy::MakeUintJson(0u), "0");
    EXPECT_EQ(vy::MakeUintJson(std::numeric_limits<uint64_t>::max()), "18446744073709551615");
}

TEST(ProposalScalarJson, DoubleUsesTheShortestRoundTripText)
{
    EXPECT_EQ(vy::MakeDoubleJson(0.1), std::optional<std::string>{ "0.1" });
    EXPECT_EQ(vy::MakeDoubleJson(-2.5), std::optional<std::string>{ "-2.5" });
    EXPECT_EQ(vy::MakeDoubleJson(1.0), std::optional<std::string>{ "1.0" });
    EXPECT_EQ(vy::MakeDoubleJson(0.0), std::optional<std::string>{ "0.0" });
    EXPECT_EQ(vy::MakeDoubleJson(1e300), std::optional<std::string>{ "1e+300" });

    // The text reads back as the same value.
    for (const double value : { 1.0 / 3.0, 2.0 / 3.0, 123456.789012345, 5e-324, 1.7976931348623157e308 })
    {
        const std::optional<std::string> text = vy::MakeDoubleJson(value);

        ASSERT_TRUE(text.has_value());
        EXPECT_EQ(std::strtod(text->c_str(), nullptr), value) << *text;
    }
}

TEST(ProposalScalarJson, DoubleRejectsNanAndInfinity)
{
    EXPECT_FALSE(vy::MakeDoubleJson(std::numeric_limits<double>::quiet_NaN()).has_value());
    EXPECT_FALSE(vy::MakeDoubleJson(std::numeric_limits<double>::infinity()).has_value());
    EXPECT_FALSE(vy::MakeDoubleJson(-std::numeric_limits<double>::infinity()).has_value());
}

TEST(ProposalScalarJson, StringIsQuotedAndEscaped)
{
    EXPECT_EQ(vy::MakeStringJson("plain"), "\"plain\"");
    EXPECT_EQ(vy::MakeStringJson(""), "\"\"");
    EXPECT_EQ(vy::MakeStringJson("a\"b\\c\nd"), "\"a\\\"b\\\\c\\nd\"");
    EXPECT_EQ(vy::MakeStringJson(std::string_view{ "x\0y", 3 }), "\"x\\u0000y\"");
}

TEST(ProposalIds, ProposerIdValidityEqualityAndHash)
{
    const vy::ProposerId empty;
    const vy::ProposerId user{ vy::ProposerKind::User, "ada" };
    const vy::ProposerId sameUser{ vy::ProposerKind::User, "ada" };
    const vy::ProposerId agent{ vy::ProposerKind::Agent, "ada" };
    const vy::ProposerId unnamed{ vy::ProposerKind::System, "" };

    EXPECT_FALSE(empty.IsValid());
    EXPECT_FALSE(unnamed.IsValid());
    EXPECT_TRUE(user.IsValid());
    EXPECT_EQ(user, sameUser);
    EXPECT_NE(user, agent);

    const vy::ProposerIdHasher hasher;

    EXPECT_EQ(hasher(user), hasher(sameUser));
    EXPECT_NE(hasher(user), hasher(agent));
}

TEST(ProposalOps, EveryOperationIsAVariantAlternative)
{
    // 12 operations of the plan
    EXPECT_EQ(std::variant_size_v<vy::ProposalOp>, 12u);

    const vy::ProposalOp ops[] =
    {
        vy::OpSetField{},
        vy::OpAddObject{},
        vy::OpRemoveObject{},
        vy::OpResizeSequence{},
        vy::OpEmplaceOptional{},
        vy::OpResetOptional{},
        vy::OpSetVariantIndex{},
        vy::OpCreateAsset{},
        vy::OpDeleteAsset{},
        vy::OpMoveAsset{},
        vy::OpSetPrototype{},
        vy::OpResetOverride{},
    };

    for (size_t index = 0; index < std::size(ops); ++index)
    {
        EXPECT_EQ(ops[index].index(), index);
    }
}

TEST(ProposalOps, CommitResultSucceedsOnlyWhenCommitted)
{
    vy::CommitResult result;

    EXPECT_FALSE(result.Succeeded());

    for (const vy::CommitStatus status :
         { vy::CommitStatus::Stale, vy::CommitStatus::InvalidProposal, vy::CommitStatus::QueueFull })
    {
        result.Status = status;
        EXPECT_FALSE(result.Succeeded());
    }

    result.Status = vy::CommitStatus::Committed;
    EXPECT_TRUE(result.Succeeded());
}

TEST(ProposalToString, CoversEveryEnumValue)
{
    EXPECT_EQ(vy::ToString(vy::ProposerKind::Invalid), "Invalid");
    EXPECT_EQ(vy::ToString(vy::ProposerKind::User), "User");
    EXPECT_EQ(vy::ToString(vy::ProposerKind::Agent), "Agent");
    EXPECT_EQ(vy::ToString(vy::ProposerKind::Disk), "Disk");
    EXPECT_EQ(vy::ToString(vy::ProposerKind::System), "System");

    EXPECT_EQ(vy::ToString(vy::CommitStatus::Invalid), "Invalid");
    EXPECT_EQ(vy::ToString(vy::CommitStatus::Committed), "Committed");
    EXPECT_EQ(vy::ToString(vy::CommitStatus::Stale), "Stale");
    EXPECT_EQ(vy::ToString(vy::CommitStatus::InvalidProposal), "InvalidProposal");
    EXPECT_EQ(vy::ToString(vy::CommitStatus::QueueFull), "QueueFull");

    EXPECT_EQ(vy::ToString(vy::VerityCode::ProposalStale), "ProposalStale");
    EXPECT_EQ(vy::ToString(vy::VerityCode::ProposalInvalid), "ProposalInvalid");
    EXPECT_EQ(vy::ToString(vy::VerityCode::AssetNotFound), "AssetNotFound");
    EXPECT_EQ(vy::ToString(vy::VerityCode::AssetAlreadyExists), "AssetAlreadyExists");
    EXPECT_EQ(vy::ToString(vy::VerityCode::AssetReadOnly), "AssetReadOnly");
    EXPECT_EQ(vy::ToString(vy::VerityCode::ObjectNotFound), "ObjectNotFound");
    EXPECT_EQ(vy::ToString(vy::VerityCode::ObjectAlreadyExists), "ObjectAlreadyExists");
    EXPECT_EQ(vy::ToString(vy::VerityCode::PathNotFound), "PathNotFound");
    EXPECT_EQ(vy::ToString(vy::VerityCode::InvalidOperation), "InvalidOperation");
    EXPECT_EQ(vy::ToString(vy::VerityCode::QueueFull), "QueueFull");
    EXPECT_EQ(vy::ToString(vy::VerityCode::HostAlreadyLocked), "HostAlreadyLocked");
    EXPECT_EQ(vy::ToString(vy::VerityCode::JournalCorrupt), "JournalCorrupt");
    EXPECT_EQ(vy::ToString(vy::VerityCode::UndoUnavailable), "UndoUnavailable");
    EXPECT_EQ(vy::ToString(vy::VerityCode::UndoConflict), "UndoConflict");
    EXPECT_EQ(vy::ToString(vy::VerityCode::IoError), "IoError");
}
