#pragma once
#ifndef DIAMOND_DOGS_CC_EXECUTOR_HPP
#define DIAMOND_DOGS_CC_EXECUTOR_HPP
#include "ArtifactTable.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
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
    class GpuMemoryQueue;
    class KindRegistry;
    class RecipeTable;
    class Root;
    class SourceTable;
    struct NodeRow;

    // 16 ids fit inline in SmallVector (64 B); deeper walks spill to the heap.
    using RecipeList = foundation::SmallVector<RecipeId, 16>;

    // Committed takes precedence over Transient when both target the same row.
    enum class Transience : uint8_t
    {
        Invalid = 0,
        Transient,
        Committed,
    };

    inline constexpr uint64_t k_DefaultTransientBudgetBytes{ 256ull * 1024ull * 1024ull };

    // Single-threaded demand-driven DAG executor; see ContentCompiler/README.md for state transitions.
    class Executor
    {
    public:
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes);
        // Both members of gpu must be non-null and outlive the executor.
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes,
                 GpuSeam gpu);
        // Asserts Idle(); call Shutdown() and tick the scheduler until Idle() first.
        ~Executor();
        // NodeRows and Roots hold non-owning pointers to this executor.
        Executor(const Executor&) = delete;
        Executor& operator=(const Executor&) = delete;
        Executor(Executor&&) = delete;
        Executor& operator=(Executor&&) = delete;

        // Caller-owned services; each must outlive the executor. Call UseSources before the first run.
        void UseSources(const SourceTable& table);
        void UseWorkers(foundation::WorkerThreads& threads);
        void UseStore(ArtifactStore& artifact_store);

        // Releases all root targets; tick the scheduler until Idle() to drain running tasks and disk writes.
        void Shutdown();
        [[nodiscard]] bool Idle() const noexcept;
        // Excludes Ready rows cancelled before their coroutine started.
        [[nodiscard]] uint64_t RunsStarted() const noexcept;

        // Evicts oldest unused transient rows immediately if current usage exceeds bytes; Committed rows stay pinned.
        void SetTransientBudget(uint64_t bytes);
        [[nodiscard]] uint64_t UnusedTransientBytes() const noexcept;

        // Limits the sum of GpuMemoryBytes() over the runs in progress; other runs wait. The default of 0 lets the
        // runs that state memory take turns. Runs that already started keep their memory when bytes is smaller.
        void SetGpuMemoryBudget(uint64_t bytes);
        [[nodiscard]] uint64_t GpuMemoryInUse() const noexcept;

        [[nodiscard]] const ArtifactTable& Artifacts() const noexcept;
        [[nodiscard]] std::span<const Diagnostic> FailureDiagnostics(FailureId failure) const;

    private:
        friend class Root;

        void addRoot(Root& root);
        void removeRoot(Root& root);

        // Iterative (non-recursive) state-machine transitions.
        void want(RecipeId recipe, Transience transience);
        void unwant(RecipeId recipe);
        void cancel(RecipeId recipe, RecipeList& unwants);
        void complete(RecipeId recipe, KindResult result, Context& context);
        void completeStopped(RecipeId recipe, Context& context);
        void returnGpuOutputs(Context& context);

        void succeed(RecipeId recipe, NodeRow& row, std::span<Artifact> outputs);
        [[nodiscard]] bool loadStored(RecipeId recipe, NodeRow& row);
        void storeCommitted(RecipeId recipe, NodeRow& row);
        foundation::Task<void> writeStored(RecipeId recipe);

        // Raises every upstream row that has or will have a result to Committed, and starts no run.
        void commitUpstream(RecipeId recipe);
        void addWant(RecipeId recipe, NodeRow& row, Transience transience, RecipeList& starting);
        void startRow(RecipeId recipe, Transience transience, RecipeList& starting,
                      RecipeList& unwants, RecipeList& finished);

        void drainUnwants(RecipeList& unwants);
        void releaseInputs(RecipeId recipe, RecipeList& unwants);
        void failDependents(RecipeId failed, RecipeList& unwants, RecipeList& finished);

        // Intrusive LRU list of Succeeded transient rows with Wanted == 0 (oldest first).
        void addUnused(RecipeId recipe, NodeRow& row);
        void removeUnused(NodeRow& row);
        void freeUnusedOverBudget();

        [[nodiscard]] NodeRow& rowOf(RecipeId recipe);
        // Indexed by slot. Every input of recipe must have succeeded.
        [[nodiscard]] std::vector<ArtifactRef> inputRefsOf(RecipeId recipe);
        // Starts the run of a row with no input left, or queues it until its GPU memory fits.
        void spawnRun(RecipeId recipe);
        void startRun(RecipeId recipe);
        void startQueuedRuns();
        foundation::Task<void> runNode(RecipeId recipe);
        void notifyRoots(RecipeId recipe);

        foundation::Scheduler* scheduler{ nullptr };
        const KindRegistry* registry{ nullptr };
        const RecipeTable* recipes{ nullptr };
        GpuSeam gpu;
        const SourceTable* sources{ nullptr };
        foundation::WorkerThreads* workers{ nullptr };
        ArtifactStore* store{ nullptr };
        std::unique_ptr<GpuMemoryQueue> memoryQueue;
        ArtifactTable artifacts;
        // Indexed by RecipeId; index 0 is unused because RecipeId 0 is invalid.
        std::vector<NodeRow> rows;
        std::vector<Root*> roots;
        // Indexed by FailureId; index 0 is unused.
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
        Invalid = 0,
        Waiting,
        // Every input is ready, and the run waits until its GPU memory fits the budget.
        WaitingForMemory,
        Running,
        Succeeded,
        Failed,
    };

    // Snapshot of a Root's current target and last-known-good outputs (which may be stale).
    struct RootView
    {
        RecipeId Target;
        RecipeId Shown;
        std::span<const ArtifactRef> Outputs;
        bool Stale{ false };
        ContentError Error;
        TargetState State{ TargetState::Invalid };
        // [0, 1] progress reported by Target itself (not its inputs); resets to 0 on restart.
        float Progress{ 0.0f };
    };

    // Viewer handle that pins a target recipe and retains last-known-good outputs across retargets.
    class Root
    {
    public:
        explicit Root(Executor& executor);
        ~Root();
        // Executor tracks registered Roots by address.
        Root(const Root&) = delete;
        Root& operator=(const Root&) = delete;
        Root(Root&&) = delete;
        Root& operator=(Root&&) = delete;

        // Wants the new target before releasing the old one so shared upstream rows are not cancelled.
        void Retarget(RecipeId recipe, Transience transience);
        // Releases the target while keeping last-known-good outputs until the next success or destruction.
        void Clear();

        [[nodiscard]] RootView View() const noexcept;
        // Walks unfinished upstream rows and allocates; intended for UI display, not hot loops.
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
