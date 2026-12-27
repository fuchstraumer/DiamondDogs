#pragma once
#ifndef DIAMOND_DOGS_CC_EXECUTOR_HPP
#define DIAMOND_DOGS_CC_EXECUTOR_HPP
#include "ArtifactTable.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace foundation
{
    class Scheduler;
    class WorkerThreads;
    template<typename T, std::size_t N>
    class SmallVector;
}

namespace cc
{
    class ArtifactStore;
    class KindRegistry;
    class RecipeTable;
    class Root;
    class SourceTable;
    struct NodeRow;

    // The executor's walk lists. 16 ids are 64 bytes, SmallVector's limit for its fast inline copy; a longer list
    // moves to the heap.
    using RecipeList = foundation::SmallVector<RecipeId, 16>;

    // Committed is stronger than Transient: a row that both want keeps Committed (E6).
    enum class Transience : uint8_t
    {
        Invalid = 0,
        Transient,
        Committed,
    };

    // The memory that transient results nobody wants may keep before the oldest are freed.
    inline constexpr uint64_t k_DefaultTransientBudgetBytes{ 256ull * 1024ull * 1024ull };

    // Runs recipes on one scheduler, on its owner thread. One row per recipe: the row is the in-flight entry, the
    // memory cache and the failure memo. The module README, section "Executor", explains the counters.
    class Executor
    {
    public:
        // CPU kinds only: a run gets no GPU batch, and a GPU artifact asserts.
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes);
        // GPU kinds too. Both members of gpu must be set and must outlive the executor (the module README, section
        // "GPU kinds").
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes,
                 GpuSeam gpu);
        // Asserts Idle(): call Shutdown and tick the scheduler until Idle() first.
        ~Executor();
        // rows and roots hold the address of the executor
        Executor(const Executor&) = delete;
        Executor& operator=(const Executor&) = delete;
        Executor(Executor&&) = delete;
        Executor& operator=(Executor&&) = delete;

        // Gives cc.Source its files. The table must outlive the executor. Call it before the first run.
        void UseSources(const SourceTable& table);
        // Gives the kinds threads for blocking work. They must belong to the executor's scheduler and outlive the
        // executor. Call it before the first run.
        void UseWorkers(foundation::WorkerThreads& threads);
        // Gives the kinds that are StoreUse::Disk a place for their results. The store must outlive the executor. Call it
        // before the first run. Results are written on the workers when the executor has them, else inside Tick.
        void UseStore(ArtifactStore& artifact_store);

        // Releases the request of every root. A running node finishes, or stops if its kind is StopUse::StopsEarly.
        // Tick the scheduler until Idle().
        void Shutdown();
        // True when no node is Ready or Running, and no result is being written to the store.
        [[nodiscard]] bool Idle() const noexcept;
        // The runs that started since the executor was made. A Ready row that is cancelled before its run starts
        // does not count. A test or a tool reads how many nodes an edit ran again.
        [[nodiscard]] uint64_t RunsStarted() const noexcept;

        // Transient results that nothing wants stay cached up to this many bytes. Above it, the ones that nothing
        // has wanted for the longest time are freed, and a freed recipe runs again when it is wanted. Committed
        // results are never freed. Frees at once when the new budget is smaller than what is kept.
        void SetTransientBudget(uint64_t bytes);
        // The bytes of the transient results that nothing wants now.
        [[nodiscard]] uint64_t UnusedTransientBytes() const noexcept;

        [[nodiscard]] const ArtifactTable& Artifacts() const noexcept;
        [[nodiscard]] std::span<const Diagnostic> FailureDiagnostics(FailureId failure) const;

    private:
        friend class Root;

        void addRoot(Root& root);
        void removeRoot(Root& root);

        // The four parts that decide correctness. Each walk is iterative, never recursive.
        // Adds one to the row's Wanted; on 0 to 1 it starts an Idle row and its unfinished inputs.
        void want(RecipeId recipe, Transience transience);
        // Takes one from the row's Wanted; at 0 it cancels a Waiting row and releases its inputs.
        void unwant(RecipeId recipe);
        // Returns a Waiting or Ready row with Wanted 0 to Idle. Its inputs go on unwants for the caller to drain.
        void cancel(RecipeId recipe, RecipeList& unwants);
        // Stores the result of a run, tells the dependents, releases the inputs, and tells the roots.
        void complete(RecipeId recipe, KindResult result, Context& context);
        // Ends a run that stopped: the row is Idle, or it runs again when something wants it by now.
        void completeStopped(RecipeId recipe, Context& context);
        // The outputs of a run that made no result never reach the table, so their GPU objects go back here.
        void returnGpuOutputs(Context& context);

        // Stores the outputs of a row and tells its dependents.
        void succeed(RecipeId recipe, NodeRow& row, std::span<Artifact> outputs);
        // Makes a Waiting row Succeeded from the store, so that it wants none of its inputs. Returns false when the kind
        // is not stored or the store does not have the result.
        [[nodiscard]] bool loadStored(RecipeId recipe, NodeRow& row);
        // Starts the write of a Succeeded row that is Committed, when its kind is stored and the store lacks it.
        void storeCommitted(RecipeId recipe, NodeRow& row);
        foundation::Task<void> writeStored(RecipeId recipe);

        // The steps of want. addWant adds one to the row's Wanted, and on 0 to 1 it makes an Idle row Waiting and
        // puts it on starting. startRow wants each input of a row from starting, or fails it on a Failed input.
        void addWant(RecipeId recipe, NodeRow& row, Transience transience, RecipeList& starting);
        void startRow(RecipeId recipe, Transience transience, RecipeList& starting,
                      RecipeList& unwants, RecipeList& finished);

        // Shared by the four parts.
        // Takes one from the Wanted of each row on the list, and cancels each Waiting row that reaches 0. Iterative:
        // a cancel adds its inputs to the list. The list is empty when it returns.
        void drainUnwants(RecipeList& unwants);
        // The row no longer needs its inputs: it leaves the Dependents of each input that has not finished, and each
        // input goes on unwants. Call it once for each row that leaves Waiting, Ready or Running.
        void releaseInputs(RecipeId recipe, RecipeList& unwants);
        // The row is Failed already, with its Error set. Every row that waits on it, through Dependents, fails with
        // InputFailed and the same Origin and Failure, and releases its inputs. Each failed row, this one included,
        // goes on finished.
        void failDependents(RecipeId failed, RecipeList& unwants, RecipeList& finished);

        // The unused list: Succeeded transient rows with Wanted 0, linked through the rows, oldest first.
        void addUnused(RecipeId recipe, NodeRow& row);
        void removeUnused(NodeRow& row);
        // Frees rows from the oldest end until the list is within the budget. A freed row is Idle again.
        void freeUnusedOverBudget();

        [[nodiscard]] NodeRow& rowOf(RecipeId recipe);
        void spawnRun(RecipeId recipe);
        foundation::Task<void> runNode(RecipeId recipe);
        void notifyRoots(RecipeId recipe);

        foundation::Scheduler* scheduler{ nullptr };
        const KindRegistry* registry{ nullptr };
        const RecipeTable* recipes{ nullptr };
        GpuSeam gpu;
        const SourceTable* sources{ nullptr };
        foundation::WorkerThreads* workers{ nullptr };
        ArtifactStore* store{ nullptr };
        ArtifactTable artifacts;
        // indexed by RecipeId; index 0 is unused, because id 0 is invalid
        std::vector<NodeRow> rows;
        std::vector<Root*> roots;
        // the diagnostics of each failure, indexed by FailureId; index 0 is unused
        std::vector<std::vector<Diagnostic>> failures;
        RecipeId oldestUnused;
        RecipeId newestUnused;
        uint64_t unusedBytes{ 0 };
        uint64_t transientBudget{ k_DefaultTransientBudgetBytes };
        int32_t readyCount{ 0 };
        int32_t runningCount{ 0 };
        int32_t writingCount{ 0 };
        uint64_t runsStarted{ 0 };
    };

    enum class TargetState : uint8_t
    {
        // the root has no target
        Invalid = 0,
        // for its inputs, or for its turn to start
        Waiting,
        Running,
        Succeeded,
        Failed,
    };

    // What a root shows. Outputs are the last good outputs, which can be older than Error.
    struct RootView
    {
        RecipeId Target;
        // the recipe that Outputs came from, or 0 before the first success
        RecipeId Shown;
        std::span<const ArtifactRef> Outputs;
        // true when Shown is not Target: the target is still running or it failed
        bool Stale{ false };
        // Code is Invalid when the target has not failed
        ContentError Error;
        TargetState State{ TargetState::Invalid };
        // From 0 to 1: what the run of the target last reported, and not that of its inputs. A run that starts again
        // starts at 0.
        float Progress{ 0.0f };
    };

    // One viewer slot: the viewport, or a pinned or inspected node (rule 8). It holds its last good outputs, so a
    // retarget keeps showing them until the new target succeeds.
    class Root
    {
    public:
        explicit Root(Executor& executor);
        ~Root();
        // the executor holds the address of each root
        Root(const Root&) = delete;
        Root& operator=(const Root&) = delete;
        Root(Root&&) = delete;
        Root& operator=(Root&&) = delete;

        // Wants the new target, then releases the old one, so rows that both share are not cancelled in between.
        void Retarget(RecipeId recipe, Transience transience);
        // Releases the target. The last good outputs stay until the next success or the destructor.
        void Clear();

        [[nodiscard]] RootView View() const noexcept;
        // Returns the rows that must still finish before the target does, the target included. Walks those rows and
        // allocates, so call it for display and not in a loop.
        [[nodiscard]] int32_t CountUnfinished() const;

    private:
        friend class Executor;

        void onFinished(const NodeRow& row);
        void releaseShown();

        Executor* executor{ nullptr };
        RecipeId target;
        RecipeId shown;
        std::vector<ArtifactRef> shownOutputs;
        ContentError error;
    };
}

#endif // !DIAMOND_DOGS_CC_EXECUTOR_HPP
