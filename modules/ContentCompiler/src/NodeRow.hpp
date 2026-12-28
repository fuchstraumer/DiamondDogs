#pragma once
#ifndef DIAMOND_DOGS_CC_NODE_ROW_HPP
#define DIAMOND_DOGS_CC_NODE_ROW_HPP
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include <cassert>
#include <cstdint>
#include <utility>
#include <variant>
#include <vector>

namespace cc
{
    // Whether ArtifactStore has the outputs of a Succeeded row.
    enum class StoreState : uint8_t
    {
        Invalid = 0,
        NotStored,
        // The row keeps its outputs until the write ends.
        Writing,
        Stored,
        WriteFailed,
    };

    struct RowOutputs
    {
        // Owned in Executor::artifacts.
        std::vector<ArtifactRef> Refs;
        uint64_t Bytes{ 0 };
    };

    // The states of a row. Each one contains only the data that is valid in it, and says whether the row still has to
    // finish, and what a RootView shows for it.
    struct RowIdle
    {
        static constexpr bool IsUnfinished{ false };
        static constexpr TargetState Shown{ TargetState::Invalid };
    };

    struct RowWaiting
    {
        static constexpr bool IsUnfinished{ true };
        static constexpr TargetState Shown{ TargetState::Waiting };
        // Unfinished input edges (Kahn in-degree).
        int32_t Unresolved{ 0 };
    };

    // In Executor::memoryQueue with no unresolved input and no coroutine yet.
    struct RowQueued
    {
        static constexpr bool IsUnfinished{ true };
        static constexpr TargetState Shown{ TargetState::WaitingForMemory };
    };

    // Spawned on scheduler, awaiting coroutine start.
    struct RowReady
    {
        static constexpr bool IsUnfinished{ true };
        static constexpr TargetState Shown{ TargetState::Waiting };
    };

    struct RowRunning
    {
        static constexpr bool IsUnfinished{ true };
        static constexpr TargetState Shown{ TargetState::Running };

        constexpr explicit RowRunning(Context& context) noexcept : Run{ &context }
        {
        }

        // In the frame of the active coroutine, which leaves this state before it ends.
        Context* Run;
    };

    // Run() has ended and the outputs exist, but the GPU does not have the work yet, so it can still fail.
    struct RowRecorded
    {
        static constexpr bool IsUnfinished{ true };
        static constexpr TargetState Shown{ TargetState::Running };
        RowOutputs Outputs;
    };

    struct RowSucceeded
    {
        static constexpr bool IsUnfinished{ false };
        static constexpr TargetState Shown{ TargetState::Succeeded };
        RowOutputs Outputs;
        StoreState Store{ StoreState::NotStored };
        // Intrusive LRU links for Executor's list of results that nobody wants.
        bool IsUnused{ false };
        RecipeId OlderUnused;
        RecipeId NewerUnused;
    };

    struct RowFailed
    {
        static constexpr bool IsUnfinished{ false };
        static constexpr TargetState Shown{ TargetState::Failed };

        constexpr explicit RowFailed(const ContentError& error) noexcept : Error{ error }
        {
        }

        ContentError Error;
    };

    // Every legal move between two states. Another one does not compile.
    template<typename From, typename To>
    inline constexpr bool k_IsLegalMove{ false };

    // The first want.
    template<> inline constexpr bool k_IsLegalMove<RowIdle, RowWaiting>{ true };
    // The start of a run. Waiting -> Succeeded is a result from the disk.
    template<> inline constexpr bool k_IsLegalMove<RowWaiting, RowSucceeded>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowWaiting, RowQueued>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowWaiting, RowReady>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowQueued, RowReady>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowReady, RowRunning>{ true };
    // The end of a run. Running -> Waiting starts a stopped run again that somebody wants.
    template<> inline constexpr bool k_IsLegalMove<RowRunning, RowSucceeded>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRunning, RowRecorded>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRunning, RowWaiting>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRecorded, RowSucceeded>{ true };
    // A failure of the run or of an input.
    template<> inline constexpr bool k_IsLegalMove<RowWaiting, RowFailed>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowQueued, RowFailed>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRunning, RowFailed>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRecorded, RowFailed>{ true };
    // A cancel, a stop, a result that is freed, and a retry.
    template<> inline constexpr bool k_IsLegalMove<RowWaiting, RowIdle>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowQueued, RowIdle>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowReady, RowIdle>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowRunning, RowIdle>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowSucceeded, RowIdle>{ true };
    template<> inline constexpr bool k_IsLegalMove<RowFailed, RowIdle>{ true };

    // Exactly one of the states. Only Move() changes which one.
    class RowState
    {
    public:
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

        // The row must be in state S. The reference dangles after Move().
        template<typename S>
        [[nodiscard]] S& Get() noexcept
        {
            assert(Is<S>() && "the row is in another state");

            return *std::get_if<S>(&current);
        }

        template<typename S>
        [[nodiscard]] const S& Get() const noexcept
        {
            assert(Is<S>() && "the row is in another state");

            return *std::get_if<S>(&current);
        }

        // Ends the current state, which must be one of From, and destroys its data.
        template<typename... From, typename To>
        void Move(To next)
        {
            static_assert(sizeof...(From) > 0, "name the states that this move can start from");
            static_assert((k_IsLegalMove<From, To> && ...), "add the move to k_IsLegalMove if it is meant");
            assert((Is<From>() || ...) && "the row is in a state that this move does not start from");

            current = std::move(next);
        }

        template<typename Visitor>
        [[nodiscard]] auto Visit(const Visitor& visitor) const
        {
            return std::visit(visitor, current);
        }

    private:
        std::variant<RowIdle, RowWaiting, RowQueued, RowReady, RowRunning, RowRecorded, RowSucceeded, RowFailed> current;
    };

    // The members beside State apply to several states.
    struct NodeRow
    {
        RowState State;
        // Active roots plus Waiting/Queued/Ready/Running dependent edges.
        int32_t Wanted{ 0 };
        // One entry per edge of an unfinished row. EarlyDependents no longer wait for a Recorded row (GpuInputUse), and
        // still fail with it. Each one stays on the list until it releases its inputs.
        std::vector<RecipeId> Dependents;
        std::vector<RecipeId> EarlyDependents;
        // Invalid while Idle.
        Transience Strongest{ Transience::Invalid };
    };
}

#endif // !DIAMOND_DOGS_CC_NODE_ROW_HPP
