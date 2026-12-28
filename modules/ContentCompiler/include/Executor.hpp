#pragma once
#ifndef DIAMOND_DOGS_CC_EXECUTOR_HPP
#define DIAMOND_DOGS_CC_EXECUTOR_HPP
#include "ArtifactTable.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "MemoryPressure.hpp"
#include "async/Task.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string_view>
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
    class MemoryQueue;
    class RecipeTable;
    class Root;
    class SourceTable;
    struct MemoryAmounts;
    struct NodeRow;
    struct RowFailed;
    struct RowOutputs;
    struct RowSucceeded;

    // 16 ids fit inline in SmallVector (64 B); deeper walks spill to the heap.
    using RecipeList = foundation::SmallVector<RecipeId, 16>;

    // Committed takes precedence over Transient when both target the same row. A commit lasts as long as the graph of the
    // recipe is open (IngestResult). After that, its result is like a Transient one.
    enum class Transience : uint8_t
    {
        Invalid = 0,
        Transient,
        Committed,
    };

    inline constexpr uint64_t k_DefaultTransientBudgetBytes{ 256ull * 1024ull * 1024ull };
    // The transient budget counts bytes, and a result of a few bytes keeps a recipe of some hundred bytes. So there is a
    // limit on the count too. Results of open graphs do not count.
    inline constexpr int32_t k_MaxResultsOfClosedGraphs{ 4096 };
    inline constexpr std::size_t k_MinRecipesBeforeFree{ 4096 };

    // Single-threaded demand-driven DAG executor; see ContentCompiler/README.md for state transitions.
    class Executor final : private GpuRunListener
    {
    public:
        // The executor frees the recipes that nothing uses, so no other executor can use the same table.
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, RecipeTable& recipes);
        // Both members of gpu must be non-null and outlive the executor.
        Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, RecipeTable& recipes, GpuSeam gpu);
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
        // GPU runs also need the Tick of their batch.
        void Shutdown();
        [[nodiscard]] bool Idle() const noexcept;
        // Excludes Ready rows cancelled before their coroutine started.
        [[nodiscard]] uint64_t RunsStarted() const noexcept;

        // Limits the memory of the results that nobody wants, and frees the oldest at once if they exceed it. These
        // are the Transient results and the ones that are on disk. A StoreUse::Disk result is written before it is freed.
        void SetTransientBudget(uint64_t bytes);
        [[nodiscard]] uint64_t UnusedTransientBytes() const noexcept;
        // The memory of the Committed results that are not on disk. They stay while their graph is open. Visits every row.
        [[nodiscard]] uint64_t PinnedBytes() const noexcept;

        // Frees each recipe that no open graph (IngestResult), no root, no run and no cached result needs, and forgets
        // its failure. Root::Retarget() calls it when the table has doubled since the last call. A call visits every
        // recipe. Results of closed graphs beyond the newest k_MaxResultsOfClosedGraphs are freed with their recipes.
        void FreeUnusedRecipes();

        // Limits the sum of GpuMemoryBytes() over the runs in progress; other runs wait. A run on the GPU is in progress
        // until the GPU has finished it. Without a call, the executor asks the GPU side for the memory that is available,
        // each time that a run waits and none holds GPU memory. If nobody knows, the runs take turns. Runs that already
        // started keep their memory when bytes is smaller.
        void SetGpuMemoryBudget(uint64_t bytes);
        [[nodiscard]] uint64_t GpuMemoryInUse() const noexcept;

        // Limits the sum of RamBytes() over the runs in progress. Without a call, the executor takes the RAM that is
        // available, less an eighth of the machine's RAM, each time that a run waits and none holds RAM.
        void SetRamBudget(uint64_t bytes);
        [[nodiscard]] uint64_t RamInUse() const noexcept;

        // Compares the memory of the machine and of this process with what the executor can explain. Call it about once
        // a second. While the pressure is not Normal, no new run starts and every result that nobody wants is freed.
        // The app decides what else to do: tell the user, save, exit.
        MemoryReport CheckMemory();
        MemoryReport CheckMemory(const foundation::system::SystemMemory& machine,
                                 const foundation::system::ProcessMemory& process);
        // ProcessIsLarge starts above this many unexplained bytes. The default is a quarter of the machine's RAM.
        void SetUnexplainedMemoryLimit(uint64_t bytes) noexcept;

        [[nodiscard]] const ArtifactTable& Artifacts() const noexcept;
        // Empty after the failed recipe was freed.
        [[nodiscard]] std::span<const Diagnostic> FailureDiagnostics(FailureId failure) const;

    private:
        friend class Root;

        void OnRecordedRunEnded(RecipeId recipe, bool submitted, std::span<const Diagnostic> problems) override;
        void OnGpuWorkFinished(RecipeId recipe) override;

        void retry(FailureId failure);
        void startPendingRetries();

        void addRoot(Root& root);
        void removeRoot(Root& root);

        // Iterative (non-recursive) state-machine transitions.
        void want(RecipeId recipe, Transience transience);
        void unwant(RecipeId recipe);
        void cancel(RecipeId recipe, RecipeList& unwants);
        void complete(RecipeId recipe, KindResult result, Context& context);
        void completeStopped(RecipeId recipe, Context& context);
        void returnGpuOutputs(Context& context);

        [[nodiscard]] RowOutputs addOutputs(std::span<Artifact> outputs);
        void releaseOutputs(const RowOutputs& outputs);
        // Tells each of these rows that one input edge is resolved, and starts the ones with none left.
        void resolveInputOf(std::span<const RecipeId> dependents);
        // Enters Recorded, and starts the dependents that record into the same GPU work.
        void record(NodeRow& row, std::span<Artifact> outputs);
        // Returns the failure of an input if one failed, or else makes a new failure.
        [[nodiscard]] ContentError failureOf(RecipeId recipe, ContentErrorCode code,
                                             std::span<const Diagnostic> problems);
        [[nodiscard]] const RowFailed* failedInputOf(RecipeId recipe);
        [[nodiscard]] bool startsOnRecorded(RecipeId recipe) const;
        [[nodiscard]] bool loadStored(RecipeId recipe, NodeRow& row);
        // True for a result that belongs in the store and is not there yet.
        [[nodiscard]] bool isUnsaved(RecipeId recipe, const RowSucceeded& result) const;
        void storeCommitted(RecipeId recipe, NodeRow& row);
        void startWrite(RecipeId recipe, NodeRow& row);
        foundation::Task<void> writeStored(RecipeId recipe);
        void finishWrite(RecipeId recipe, bool succeeded);

        // Raises every upstream row that has or will have a result to Committed, and starts no run.
        void commitUpstream(RecipeId recipe);
        void addWant(RecipeId recipe, NodeRow& row, Transience transience, RecipeList& starting);
        void startRow(RecipeId recipe, Transience transience, RecipeList& starting,
                      RecipeList& unwants, RecipeList& finished);

        void drainUnwants(RecipeList& unwants);
        void releaseInputs(RecipeId recipe, RecipeList& unwants);
        void failDependents(RecipeId failed, RecipeList& unwants, RecipeList& finished);

        // Gives up the result of a row if only the caller, which holds refs, still needs it. An unsaved result of a
        // StoreUse::Disk kind stays, or it would never reach the disk.
        void letGo(RecipeId recipe, std::span<const ArtifactRef> refs);

        // Intrusive LRU list (oldest first) of the Succeeded rows with Wanted == 0 that may be freed.
        void addUnusedIfFreeable(RecipeId recipe, NodeRow& row);
        void addUnused(RecipeId recipe, NodeRow& row);
        void removeUnused(NodeRow& row);
        // The transient budget, or 0 under memory pressure.
        [[nodiscard]] uint64_t unusedBudget() const noexcept;
        void freeUnusedOverBudget();
        [[nodiscard]] bool hasNewerUnsaved(const RowSucceeded& result);
        void freeOutputs(NodeRow& row);

        // Ends the commits of the graphs that were closed since the last call.
        void endCommitsOfClosedGraphs();
        void freeOldResultsOfClosedGraphs();
        void forgetUnusedFailures();
        void freeRecipesIfMany();

        // Only want() adds rows, before its walk, so that a reference to a row stays valid during a walk.
        void addMissingRows();
        [[nodiscard]] NodeRow& rowOf(RecipeId recipe);
        // Indexed by slot. Every input of recipe must have its outputs.
        [[nodiscard]] std::vector<ArtifactRef> inputRefsOf(RecipeId recipe);
        // What the kind states for this run. Every input of recipe must have its outputs.
        [[nodiscard]] MemoryAmounts memoryNeedOf(RecipeId recipe);
        // Starts the run of a row with no input left, or queues it until its memory fits.
        void spawnRun(RecipeId recipe);
        void startRun(RecipeId recipe);
        void startQueuedRuns();
        foundation::Task<void> runNode(RecipeId recipe);
        void notifyRoots(RecipeId recipe);

        foundation::Scheduler* scheduler{ nullptr };
        const KindRegistry* registry{ nullptr };
        RecipeTable* recipes{ nullptr };
        size_t recipesBeforeNextFree{ k_MinRecipesBeforeFree };
        GpuSeam gpu;
        const SourceTable* sources{ nullptr };
        foundation::WorkerThreads* workers{ nullptr };
        ArtifactStore* store{ nullptr };
        std::unique_ptr<MemoryQueue> memoryQueue;
        bool usesDefaultGpuBudget{ true };
        bool usesDefaultRamBudget{ true };
        // A run that states more can never work on this machine.
        uint64_t machineRamBytes{ 0 };
        uint64_t unexplainedLimit{ 0 };
        MemoryPressure pressure{ MemoryPressure::Normal };
        ArtifactTable artifacts;
        // Indexed by RecipeId; index 0 is unused because RecipeId 0 is invalid.
        std::vector<NodeRow> rows;
        std::vector<Root*> roots;
        // Indexed by FailureId; index 0 is unused.
        std::vector<std::vector<Diagnostic>> failures;
        // A retry waits here while a run that read a failed row has not ended.
        std::vector<FailureId> pendingRetries;
        RecipeId oldestUnused;
        RecipeId newestUnused;
        uint64_t unusedBytes{ 0 };
        uint64_t transientBudget{ k_DefaultTransientBudgetBytes };
        int32_t readyCount{ 0 };
        int32_t runningCount{ 0 };
        int32_t recordedCount{ 0 };
        int32_t writingCount{ 0 };
        uint64_t writingBytes{ 0 };
        uint64_t runsStarted{ 0 };
    };

    enum class TargetState : uint8_t
    {
        Invalid = 0,
        Waiting,
        // Every input is ready, and the run waits until its memory fits the budgets, or until a memory pressure ends.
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

    enum class TakeError : uint8_t
    {
        Invalid = 0,
        NothingShown,
        // The GPU side owns the image. Read it through GpuBatch::FactsOf() while a root shows it.
        GpuResult,
    };

    [[nodiscard]] std::string_view ToString(TakeError error) noexcept;

    struct TakenResult
    {
        // One for each output of the kind.
        std::vector<Artifact> Outputs;
        // 0 if every output was moved. If this is not 0 again and again, somebody else still uses the result.
        uint64_t CopiedBytes{ 0 };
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
        // Runs a failed target again, and every input that failed with it. A failure is remembered until then, also one
        // that had a passing cause, such as too little memory. Does nothing if the target has not failed.
        void Retry();
        // Gives the shown result to the caller, who owns it from then on. The memory is moved if nobody else needs it: no
        // other root, no run, and no write to disk that is still to come. Otherwise it is copied. The root then shows
        // nothing, and lets go of its target if that was the shown one. A later want runs the recipe again, or loads it
        // from disk. An error changes nothing.
        [[nodiscard]] std::expected<TakenResult, TakeError> Take();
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
