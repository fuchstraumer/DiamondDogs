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
    class ScratchFolder;
    class SourceTable;
    class ToolTable;
    class KindHealth;
    struct MemoryAmounts;
    struct NodeRow;
    struct RowFailed;
    struct RowOutputs;
    struct RowSucceeded;

    // 16 ids fit inline in SmallVector (64 B); deeper walks spill to the heap.
    using RecipeList = foundation::SmallVector<RecipeId, 16>;

    // Committed takes precedence over Transient when both target the same row. Commits remain pinned while the
    // recipe's graph is open (IngestResult); once closed, results degrade to Transient eviction rules.
    enum class Transience : uint8_t
    {
        Invalid = 0,
        Transient,
        Committed,
    };

    inline constexpr uint64_t k_DefaultTransientBudgetBytes{ 256ull * 1024ull * 1024ull };
    // Caps unwanted cached results from closed graphs so tiny outputs cannot pin unbounded recipe metadata.
    inline constexpr int32_t k_MaxResultsOfClosedGraphs{ 4096 };
    inline constexpr std::size_t k_MinRecipesBeforeFree{ 4096 };

    // Single-threaded demand-driven DAG executor; see ContentCompiler/README.md for state transitions.
    class Executor final : private GpuRunListener
    {
    public:
        // Executor reclaims unused recipes, so only one Executor may bind to a RecipeTable.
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
        // For cc.Tool and for the kinds that start outside programs. These kinds also need UseWorkers().
        void UseTools(const ToolTable& table, ScratchFolder& scratch_folder);

        // Releases all root targets; tick the scheduler until Idle() to drain running tasks and disk writes.
        // GPU runs also need the Tick of their batch.
        void Shutdown();
        [[nodiscard]] bool Idle() const noexcept;
        // Excludes Ready rows cancelled before their coroutine started.
        [[nodiscard]] uint64_t RunsStarted() const noexcept;

        // Sets the byte budget for unwanted freeable results (Transient and disk-backed); evicts LRU immediately if
        // exceeded. Unsaved StoreUse::Disk results are written to disk before eviction.
        void SetTransientBudget(uint64_t bytes);
        [[nodiscard]] uint64_t UnusedTransientBytes() const noexcept;
        // Total bytes of Committed results not yet on disk (pinned while their graphs stay open). Scans all rows.
        [[nodiscard]] uint64_t PinnedBytes() const noexcept;

        // Reclaims recipes unreferenced by any RecipeHold, Root, active run, or cached output, and forgets their
        // failure memos. Root::Retarget() triggers this automatically when the table doubles past k_MinRecipesBeforeFree.
        void FreeUnusedRecipes();

        // Caps total declared GpuMemoryBytes() across in-flight runs (recorded GPU runs hold budget until GPU
        // completion). Defaults to available device-local VRAM minus reserve, or serializes runs if unavailable.
        void SetGpuMemoryBudget(uint64_t bytes);
        [[nodiscard]] uint64_t GpuMemoryInUse() const noexcept;

        // Caps total declared RamBytes() across in-flight runs. Defaults to available system RAM minus 1/8 of total RAM.
        void SetRamBudget(uint64_t bytes);
        [[nodiscard]] uint64_t RamInUse() const noexcept;

        // Audits OS and process memory against explained allocations; call roughly once per second. Under pressure,
        // new runs pause and unwanted freeable results are evicted. Caller decides whether to warn, save, or exit.
        MemoryReport CheckMemory();
        MemoryReport CheckMemory(const foundation::system::SystemMemory& machine,
                                 const foundation::system::ProcessMemory& process);
        // Unexplained process bytes threshold for ProcessIsLarge (defaults to 1/4 of machine RAM).
        void SetUnexplainedMemoryLimit(uint64_t bytes) noexcept;

        // The kinds whose outside programs crashed too often (ChildProcessRules). Results that exist stay usable.
        [[nodiscard]] std::vector<KindId> BrokenKinds() const;
        // Forgets the crashes of the kind, and starts every row that was refused. Root::Retry() alone is refused again.
        void ResetBrokenKind(KindId kind);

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
        [[nodiscard]] FailureId addFailure(std::span<const Diagnostic> problems);
        [[nodiscard]] KindHealth& healthOf(RecipeId recipe);
        // Counts one crash of an outside program, which can break the kind.
        void noteChildCrash(RecipeId recipe);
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
        const ToolTable* tools{ nullptr };
        ScratchFolder* scratch{ nullptr };
        // Indexed by KindId; index 0 is unused. Never resized: workers read the flags.
        std::vector<KindHealth> kindHealth;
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
        // Clears the failure memo on the target and all inputs sharing its FailureId, then restarts them.
        // No-op if the target has not failed.
        void Retry();
        // Transfers ownership of shown CPU outputs to the caller, moving buffers when unshared and copying otherwise.
        // Clears the shown result (and target if equal). Leaves state unchanged on error.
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
