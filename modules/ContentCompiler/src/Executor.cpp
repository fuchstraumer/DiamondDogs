#include "Executor.hpp"
#include "ArtifactStore.hpp"
#include "ArtifactTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindHealth.hpp"
#include "KindRegistry.hpp"
#include "MemoryPressure.hpp"
#include "MemoryQueue.hpp"
#include "NodeRow.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "containers/SmallVector.hpp"
#include "system/MemoryInfo.hpp"
#include "timing/MonotonicClock.hpp"
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
    // Results that wait for the disk may use this many times the transient budget (1 GiB by default).
    constexpr uint64_t k_WritingBudgetFactor = 4;
    constexpr uint64_t k_UnexplainedPartOfRam = 4;

    int32_t SlotIndexOf(std::span<const cc::Slot> slots, std::string_view name);
    bool OutputsMatch(std::span<const cc::Output> declared, std::span<const cc::Artifact> made);
    cc::Transience Stronger(cc::Transience current, cc::Transience offered);
    uint64_t MemoryOf(const cc::Artifact& artifact) noexcept;
    bool IsUnfinished(const cc::NodeRow& row) noexcept;
    bool HasFailure(const cc::NodeRow& row, cc::FailureId failure) noexcept;
    const cc::RowOutputs* OutputsOf(const cc::NodeRow& row) noexcept;
    // Strongest is Invalid while a row is Idle.
    template<typename... From>
    void MoveToIdle(cc::NodeRow& row);
    cc::TargetState TargetStateOf(const cc::NodeRow& row) noexcept;
    float ProgressOf(const cc::NodeRow& row) noexcept;
    uint64_t MachineRamBytes() noexcept;
    cc::Diagnostic TooMuchRam(std::string_view kind_name, uint64_t stated_bytes, uint64_t machine_bytes);
    cc::Diagnostic TooManyCrashes(std::string_view kind_name, const cc::ChildProcessRules& rules);
}

namespace cc
{
    using foundation::content::RecipeKey;

    Executor::Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, RecipeTable& recipes)
        : scheduler{ &scheduler }, registry{ &registry }, recipes{ &recipes },
          kindHealth(registry.Count() + 1), memoryQueue{ std::make_unique<MemoryQueue>() }, machineRamBytes{ MachineRamBytes() },
          unexplainedLimit{ machineRamBytes / k_UnexplainedPartOfRam }, failures(1)
    {
        assert(registry.IsFrozen() && "Freeze the registry before the executor uses it");
        assert(!recipes.hasExecutor && "another executor would free recipes that this one uses");

        recipes.hasExecutor = true;
    }

    Executor::Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, RecipeTable& recipes,
                       GpuSeam gpu)
        : scheduler{ &scheduler }, registry{ &registry }, recipes{ &recipes }, gpu{ gpu },
          kindHealth(registry.Count() + 1), memoryQueue{ std::make_unique<MemoryQueue>() }, machineRamBytes{ MachineRamBytes() },
          unexplainedLimit{ machineRamBytes / k_UnexplainedPartOfRam }, artifacts{ *gpu.Owner }, failures(1)
    {
        assert(registry.IsFrozen() && "Freeze the registry before the executor uses it");
        assert(gpu.Batch != nullptr && gpu.Owner != nullptr && "a GPU seam needs a batch and an owner");
        assert(!recipes.hasExecutor && "another executor would free recipes that this one uses");

        recipes.hasExecutor = true;

        gpu.Owner->ReportRunsTo(this);
    }

    Executor::~Executor()
    {
        assert(Idle() && "call Shutdown and tick the scheduler until Idle before the executor is destroyed");
        assert(roots.empty() && "destroy every Root before its executor");

        if (gpu.Owner != nullptr)
        {
            gpu.Owner->ReportRunsTo(nullptr);
        }

        for (const NodeRow& row : rows)
        {
            if (const RowOutputs* const outputs = OutputsOf(row))
            {
                releaseOutputs(*outputs);
            }
        }

        recipes->hasExecutor = false;
    }

    void Executor::UseSources(const SourceTable& table)
    {
        assert(runsStarted == 0 && "give the executor its sources before the first run");

        sources = &table;
    }

    void Executor::UseWorkers(foundation::WorkerThreads& threads)
    {
        assert(runsStarted == 0 && "give the executor its workers before the first run");

        workers = &threads;
    }

    void Executor::UseStore(ArtifactStore& artifact_store)
    {
        assert(runsStarted == 0 && "give the executor its store before the first run");

        store = &artifact_store;
    }

    void Executor::UseTools(const ToolTable& table, ScratchFolder& scratch_folder)
    {
        assert(runsStarted == 0 && "give the executor its tools before the first run");

        tools = &table;
        scratch = &scratch_folder;
    }

    void Executor::Shutdown()
    {
        // Snapshot roots so Clear() cannot invalidate iteration.
        const std::vector<Root*> current = roots;

        for (Root* root : current)
        {
            root->Clear();
        }
    }

    bool Executor::Idle() const noexcept
    {
        // A queued run is not counted: it only waits while another run holds memory.
        return readyCount == 0 && runningCount == 0 && recordedCount == 0 && writingCount == 0;
    }

    uint64_t Executor::RunsStarted() const noexcept
    {
        return runsStarted;
    }

    void Executor::SetTransientBudget(uint64_t bytes)
    {
        transientBudget = bytes;
        freeUnusedOverBudget();
    }

    uint64_t Executor::UnusedTransientBytes() const noexcept
    {
        return unusedBytes;
    }

    uint64_t Executor::PinnedBytes() const noexcept
    {
        uint64_t pinned = 0;

        for (const NodeRow& row : rows)
        {
            const RowSucceeded* const result = row.State.TryGet<RowSucceeded>();

            if (result == nullptr || row.Strongest != Transience::Committed)
            {
                continue;
            }

            if (result->Store != StoreState::Stored && result->Store != StoreState::Writing)
            {
                pinned += result->Outputs.Bytes;
            }
        }

        return pinned;
    }

    void Executor::SetGpuMemoryBudget(uint64_t bytes)
    {
        usesDefaultGpuBudget = false;
        memoryQueue->SetGpuBudget(bytes);
        startQueuedRuns();
    }

    uint64_t Executor::GpuMemoryInUse() const noexcept
    {
        return memoryQueue->Held().GpuBytes;
    }

    void Executor::SetRamBudget(uint64_t bytes)
    {
        usesDefaultRamBudget = false;
        memoryQueue->SetRamBudget(bytes);
        startQueuedRuns();
    }

    uint64_t Executor::RamInUse() const noexcept
    {
        return memoryQueue->Held().RamBytes;
    }

    MemoryReport Executor::CheckMemory()
    {
        const std::optional<foundation::system::SystemMemory> machine = foundation::system::QuerySystemMemory();
        const std::optional<foundation::system::ProcessMemory> process = foundation::system::QueryProcessMemory();

        // no answer is no reason to stop the work
        if (!machine.has_value() || !process.has_value())
        {
            return MemoryReport{ .Pressure = pressure };
        }

        return CheckMemory(*machine, *process);
    }

    MemoryReport Executor::CheckMemory(const foundation::system::SystemMemory& machine,
                                       const foundation::system::ProcessMemory& process)
    {
        MemoryReport report
        {
            .MachineRamBytes = machine.TotalRamBytes,
            .AvailableRamBytes = machine.AvailableRamBytes,
            .ProcessBytes = process.CommittedBytes,
            .ResultBytes = artifacts.HeapBytes(),
            .RunningBytes = RamInUse(),
        };
        const uint64_t explained = report.ResultBytes + report.RunningBytes;
        report.UnexplainedBytes = report.ProcessBytes > explained ? report.ProcessBytes - explained : 0;
        report.Pressure = PressureOf(report, machine.AvailableCommitBytes, unexplainedLimit, pressure);
        pressure = report.Pressure;

        freeUnusedOverBudget();
        startQueuedRuns();

        return report;
    }

    void Executor::SetUnexplainedMemoryLimit(uint64_t bytes) noexcept
    {
        unexplainedLimit = bytes;
    }

    std::vector<KindId> Executor::BrokenKinds() const
    {
        std::vector<KindId> broken;

        for (size_t kind = 1; kind < kindHealth.size(); ++kind)
        {
            if (kindHealth[kind].IsBroken())
            {
                broken.push_back(KindId{ static_cast<uint32_t>(kind) });
            }
        }

        return broken;
    }

    void Executor::ResetBrokenKind(KindId kind)
    {
        KindHealth& health = kindHealth[kind.Value];

        if (health.IsBroken())
        {
            const FailureId refusal = health.Refusal();
            health.Reset();
            retry(refusal);
        }
    }

    const ArtifactTable& Executor::Artifacts() const noexcept
    {
        return artifacts;
    }

    std::span<const Diagnostic> Executor::FailureDiagnostics(FailureId failure) const
    {
        assert(failure.Value >= 1 && failure.Value < failures.size() && "the failure was not made by this executor");

        return failures[failure.Value];
    }

    void Executor::FreeUnusedRecipes()
    {
        endCommitsOfClosedGraphs();
        freeOldResultsOfClosedGraphs();

        std::vector<RecipeId> used;

        for (const RecipeId recipe : recipes->LiveRecipes())
        {
            if (recipe.Value >= rows.size())
            {
                break;
            }

            const NodeRow& row = rows[recipe.Value];

            // A failure alone keeps no recipe: it is remembered as long as the recipe is.
            if (row.Wanted > 0 || IsUnfinished(row) || row.State.Is<RowSucceeded>())
            {
                used.push_back(recipe);
            }
        }

        for (const Root* root : roots)
        {
            for (const RecipeId recipe : { root->target, root->shown, root->error.Origin })
            {
                if (recipe.Value != 0)
                {
                    used.push_back(recipe);
                }
            }
        }

        for (const RecipeId recipe : recipes->FreeUnused(used))
        {
            if (recipe.Value < rows.size())
            {
                NodeRow& row = rows[recipe.Value];
                assert(row.Dependents.empty() && row.EarlyDependents.empty() && "a dependent keeps its inputs");

                if (row.State.Is<RowFailed>())
                {
                    MoveToIdle<RowFailed>(row);
                }
            }

            if (gpu.Owner != nullptr)
            {
                gpu.Owner->ForgetRecipe(recipe);
            }
        }

        forgetUnusedFailures();
        recipesBeforeNextFree = std::max(k_MinRecipesBeforeFree, 2 * recipes->Count());
    }

    void Executor::freeOldResultsOfClosedGraphs()
    {
        int32_t count = 0;
        RecipeId next = newestUnused;

        while (next.Value != 0)
        {
            const RecipeId current = next;
            NodeRow& row = rowOf(current);
            const RowSucceeded& result = row.State.Get<RowSucceeded>();
            next = result.OlderUnused;

            // The byte budget writes a result that is not on disk yet before it frees it.
            if (recipes->IsHeld(current) || isUnsaved(current, result))
            {
                continue;
            }

            ++count;

            if (count > k_MaxResultsOfClosedGraphs)
            {
                removeUnused(row);
                freeOutputs(row);
            }
        }
    }

    void Executor::forgetUnusedFailures()
    {
        std::vector<bool> isUsed(failures.size(), false);

        for (const NodeRow& row : rows)
        {
            if (const RowFailed* const failed = row.State.TryGet<RowFailed>())
            {
                isUsed[failed->Error.Failure.Value] = true;
            }
        }

        for (const Root* root : roots)
        {
            isUsed[root->error.Failure.Value] = true;
        }

        // The next refused row of a broken kind uses the same failure.
        for (const KindHealth& health : kindHealth)
        {
            isUsed[health.Refusal().Value] = true;
        }

        for (size_t failure = 0; failure < failures.size(); ++failure)
        {
            if (!isUsed[failure])
            {
                failures[failure] = std::vector<Diagnostic>{};
            }
        }
    }

    void Executor::freeRecipesIfMany()
    {
        if (recipes->Count() > recipesBeforeNextFree)
        {
            FreeUnusedRecipes();
        }
    }

    void Executor::retry(FailureId failure)
    {
        struct FailedTarget
        {
            Root* Viewer{ nullptr };
            Transience Strongest{ Transience::Invalid };
        };

        std::vector<FailedTarget> targets;

        for (const NodeRow& row : rows)
        {
            if (HasFailure(row, failure) && !row.EarlyDependents.empty())
            {
                pendingRetries.push_back(failure);
                return;
            }
        }

        for (Root* root : roots)
        {
            if (root->target.Value == 0)
            {
                continue;
            }

            const NodeRow& row = rowOf(root->target);

            if (HasFailure(row, failure))
            {
                targets.push_back(FailedTarget{ root, row.Strongest });
            }
        }

        // A failed row released its inputs, and its dependents failed too and released it. Only roots still want it, and
        // want() counts each of them again.
        for (NodeRow& row : rows)
        {
            if (HasFailure(row, failure))
            {
                MoveToIdle<RowFailed>(row);
                row.Wanted = 0;
            }
        }

        for (const FailedTarget& failed : targets)
        {
            failed.Viewer->error = ContentError{};
        }

        for (const FailedTarget& failed : targets)
        {
            want(failed.Viewer->target, failed.Strongest);
        }
    }

    void Executor::startPendingRetries()
    {
        const std::vector<FailureId> pending = std::exchange(pendingRetries, {});

        for (const FailureId failure : pending)
        {
            retry(failure);
        }
    }

    void Executor::addRoot(Root& root)
    {
        roots.push_back(&root);
    }

    void Executor::removeRoot(Root& root)
    {
        const auto removed = std::ranges::remove(roots, &root);
        assert(!removed.empty() && "the root was not registered");

        roots.erase(removed.begin(), removed.end());
    }

    void Executor::want(RecipeId recipe, Transience transience)
    {
        addMissingRows();
        NodeRow& target = rowOf(recipe);

        if (transience == Transience::Committed)
        {
            commitUpstream(recipe);
        }

        RecipeList starting;
        RecipeList unwants;
        RecipeList finished;

        addWant(recipe, target, transience, starting);

        while (!starting.empty())
        {
            const RecipeId current = starting.back();
            starting.pop_back();

            startRow(current, transience, starting, unwants, finished);
        }

        // Defer unwants until the walk finishes so a failing sibling cannot cancel a row still on starting.
        drainUnwants(unwants);

        for (const RecipeId done : finished)
        {
            notifyRoots(done);
        }
    }

    void Executor::commitUpstream(RecipeId recipe)
    {
        std::vector<bool> visited(rows.size(), false);
        RecipeList pending{ recipe };

        while (!pending.empty())
        {
            const RecipeId current = pending.back();
            pending.pop_back();

            for (const RecipeInputRef& input : recipes->Get(current).Inputs)
            {
                if (visited[input.Source.Value])
                {
                    continue;
                }

                // An Idle row is walked through: it was freed, and a slow result above it may still be here.
                visited[input.Source.Value] = true;
                pending.push_back(input.Source);
                NodeRow& row = rowOf(input.Source);
                const RowSucceeded* const result = row.State.TryGet<RowSucceeded>();

                if (!IsUnfinished(row) && result == nullptr)
                {
                    continue;
                }

                row.Strongest = Transience::Committed;

                if (result == nullptr)
                {
                    continue;
                }

                // A stored result stays on the list: the disk keeps it, so RAM need not.
                if (result->IsUnused && result->Store != StoreState::Stored)
                {
                    removeUnused(row);
                }

                storeCommitted(input.Source, row);

                // Its graph can be closed already.
                if (!result->IsUnused)
                {
                    addUnusedIfFreeable(input.Source, row);
                }
            }
        }
    }

    void Executor::addWant(RecipeId recipe, NodeRow& row, Transience transience, RecipeList& starting)
    {
        ++row.Wanted;
        row.Strongest = Stronger(row.Strongest, transience);
        const RowSucceeded* const result = row.State.TryGet<RowSucceeded>();

        if (result != nullptr && result->IsUnused)
        {
            removeUnused(row);
        }

        // Enter Waiting immediately (before pop) so releaseInputs() finds it if a sibling fails mid-walk.
        if (row.Wanted == 1 && row.State.Is<RowIdle>())
        {
            row.State.Move<RowIdle>(RowWaiting{});
            starting.push_back(recipe);
        }
        else if (row.Wanted == 1 && row.State.Is<RowRunning>())
        {
            // No-op if the run already observed the stop; completeStopped() restarts it in that case.
            row.State.Get<RowRunning>().Run->WithdrawStop();
        }
        else if (result != nullptr && transience == Transience::Committed)
        {
            // Also tries a failed write again. Only a commit does that, or each scrub step would.
            storeCommitted(recipe, row);
        }
    }

    void Executor::startRow(RecipeId recipe_id, Transience transience, RecipeList& starting,
                            RecipeList& unwants, RecipeList& finished)
    {
        NodeRow& row = rowOf(recipe_id);
        assert(row.State.Get<RowWaiting>().Unresolved == 0 && "only a row that addWant started is set up");

        // Check disk cache before inputs; a hit skips all upstream execution.
        if (loadStored(recipe_id, row))
        {
            finished.push_back(recipe_id);
            return;
        }

        const Recipe& recipe = recipes->Get(recipe_id);

        if (failedInputOf(recipe_id) != nullptr)
        {
            row.State.Move<RowWaiting>(RowFailed{ failureOf(recipe_id, ContentErrorCode::InputFailed, {}) });
            failDependents(recipe_id, unwants, finished);
            return;
        }

        RowWaiting& waiting = row.State.Get<RowWaiting>();

        // Count per edge so multi-slot links to the same source balance releaseInputs().
        for (const RecipeInputRef& input : recipe.Inputs)
        {
            NodeRow& source = rowOf(input.Source);

            if (source.State.Is<RowRecorded>() && startsOnRecorded(recipe_id))
            {
                source.EarlyDependents.push_back(recipe_id);
            }
            else if (!source.State.Is<RowSucceeded>())
            {
                source.Dependents.push_back(recipe_id);
                ++waiting.Unresolved;
            }

            addWant(input.Source, source, transience, starting);
        }

        if (waiting.Unresolved == 0)
        {
            spawnRun(recipe_id);
        }
    }

    void Executor::unwant(RecipeId recipe)
    {
        RecipeList unwants{ recipe };
        drainUnwants(unwants);
    }

    void Executor::cancel(RecipeId recipe, RecipeList& unwants)
    {
        NodeRow& row = rowOf(recipe);
        assert(row.Wanted == 0 && "only a row that nobody wants is cancelled");
        assert(row.Dependents.empty() && "each dependent counts in Wanted, so a row with Wanted 0 has none");

        if (row.State.Is<RowQueued>())
        {
            memoryQueue->Remove(recipe);
        }

        MoveToIdle<RowWaiting, RowQueued, RowReady>(row);
        releaseInputs(recipe, unwants);
    }

    void Executor::complete(RecipeId recipe_id, KindResult result, Context& context)
    {
        const bool wasStopped = result.Status == KindStatus::Stopped && context.SawStopRequest();
        // A worker refused the run, and the kind was reset before the run ended.
        const bool wasRefusedTooLate = context.WasRefused() && !healthOf(recipe_id).IsBroken();

        // A stopped run can start again, but not without its inputs.
        if ((wasStopped || wasRefusedTooLate) && failedInputOf(recipe_id) == nullptr)
        {
            completeStopped(recipe_id, context);
            return;
        }

        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);
        ContentErrorCode code = ContentErrorCode::Invalid;

        // Nobody would report the end of a recorded run without a GPU side.
        const bool isRecorded = result.Status == KindStatus::Recorded && gpu.Owner != nullptr;

        if (context.WasRefused())
        {
            code = ContentErrorCode::KindBroken;
        }
        // Any other status (including Invalid) is treated as a failure.
        else if (!result.Succeeded() && !isRecorded)
        {
            code = ContentErrorCode::KindFailed;
        }
        else if (!OutputsMatch(kind.Outputs, context.Outputs()))
        {
            code = ContentErrorCode::MissingOutput;
        }

        RecipeList unwants;
        RecipeList finished;
        NodeRow& row = rowOf(recipe_id);

        if (code == ContentErrorCode::Invalid && isRecorded)
        {
            record(row, context.Outputs());
            releaseInputs(recipe_id, unwants);
        }
        else if (code == ContentErrorCode::Invalid)
        {
            row.State.Move<RowRunning>(RowSucceeded{ .Outputs = addOutputs(context.Outputs()) });
            resolveInputOf(std::exchange(row.Dependents, {}));

            // The write first: a commit is saved also if its graph was closed during the run.
            storeCommitted(recipe_id, row);
            addUnusedIfFreeable(recipe_id, row);
            releaseInputs(recipe_id, unwants);
            finished.push_back(recipe_id);
        }
        else
        {
            row.State.Move<RowRunning>(RowFailed{ failureOf(recipe_id, code, context.Diagnostics()) });
            returnGpuOutputs(context);

            if (result.Status == KindStatus::Recorded)
            {
                memoryQueue->Release(recipe_id);
            }

            releaseInputs(recipe_id, unwants);
            failDependents(recipe_id, unwants, finished);
        }

        drainUnwants(unwants);

        for (const RecipeId done : finished)
        {
            notifyRoots(done);
        }
    }

    void Executor::OnRecordedRunEnded(RecipeId recipe, bool submitted, std::span<const Diagnostic> problems)
    {
        // A run can fail after it recorded, for example because it left an output unset. Its recipe can be gone then.
        if (!recipes->IsLive(recipe))
        {
            return;
        }

        NodeRow& row = rowOf(recipe);
        RowRecorded* const recorded = row.State.TryGet<RowRecorded>();

        if (recorded == nullptr)
        {
            return;
        }

        --recordedCount;
        RowOutputs outputs = std::move(recorded->Outputs);
        RecipeList unwants;
        RecipeList finished;

        if (submitted)
        {
            row.State.Move<RowRecorded>(RowSucceeded{ .Outputs = std::move(outputs) });
            addUnusedIfFreeable(recipe, row);
            resolveInputOf(std::exchange(row.Dependents, {}));
            finished.push_back(recipe);
        }
        else
        {
            row.State.Move<RowRecorded>(RowFailed{ failureOf(recipe, ContentErrorCode::KindFailed, problems) });
            memoryQueue->Release(recipe);
            releaseOutputs(outputs);
            failDependents(recipe, unwants, finished);
        }

        drainUnwants(unwants);

        for (const RecipeId done : finished)
        {
            notifyRoots(done);
        }
    }

    void Executor::OnGpuWorkFinished(RecipeId recipe)
    {
        memoryQueue->Release(recipe);
        startQueuedRuns();
    }

    ContentError Executor::failureOf(RecipeId recipe, ContentErrorCode code, std::span<const Diagnostic> problems)
    {
        const RowFailed* const failedInput = failedInputOf(recipe);

        if (failedInput != nullptr)
        {
            return ContentError
            {
                .Code = ContentErrorCode::InputFailed,
                .Origin = failedInput->Error.Origin,
                .Failure = failedInput->Error.Failure,
            };
        }

        const FailureId failure = code == ContentErrorCode::KindBroken ? healthOf(recipe).Refusal() : addFailure(problems);

        return ContentError{ .Code = code, .Origin = recipe, .Failure = failure };
    }

    FailureId Executor::addFailure(std::span<const Diagnostic> problems)
    {
        const FailureId failure{ static_cast<uint32_t>(failures.size()) };
        failures.emplace_back(problems.begin(), problems.end());

        return failure;
    }

    KindHealth& Executor::healthOf(RecipeId recipe)
    {
        return kindHealth[recipes->Get(recipe).Kind.Value];
    }

    void Executor::noteChildCrash(RecipeId recipe)
    {
        const KindOps& kind = registry->Ops(recipes->Get(recipe).Kind);
        assert(kind.ChildProcess != nullptr && "RunTool refuses a kind that states no ChildProcess");
        KindHealth& health = healthOf(recipe);

        if (health.NoteCrash(*kind.ChildProcess, foundation::MonotonicNanoseconds()))
        {
            const Diagnostic problem = TooManyCrashes(kind.Name, *kind.ChildProcess);
            health.Break(addFailure(std::span{ &problem, 1 }));
        }
    }

    const RowFailed* Executor::failedInputOf(RecipeId recipe)
    {
        for (const RecipeInputRef& input : recipes->Get(recipe).Inputs)
        {
            const RowFailed* const failed = rowOf(input.Source).State.TryGet<RowFailed>();

            if (failed != nullptr)
            {
                return failed;
            }
        }

        return nullptr;
    }

    bool Executor::startsOnRecorded(RecipeId recipe) const
    {
        return registry->Ops(recipes->Get(recipe).Kind).GpuInputUsage == GpuInputUse::Recorded;
    }

    RowOutputs Executor::addOutputs(std::span<Artifact> outputs)
    {
        RowOutputs added;

        for (Artifact& output : outputs)
        {
            added.Bytes += MemoryOf(output);
            added.Refs.push_back(artifacts.Add(std::move(output)));
        }

        return added;
    }

    void Executor::releaseOutputs(const RowOutputs& outputs)
    {
        for (const ArtifactRef output : outputs.Refs)
        {
            artifacts.Release(output);
        }
    }

    void Executor::record(NodeRow& row, std::span<Artifact> outputs)
    {
        row.State.Move<RowRunning>(RowRecorded{ .Outputs = addOutputs(outputs) });
        ++recordedCount;
        // Check: Partition the dependents into those that require waiting for a submit versus those that can proceed immediately.
        // allows us to kick off some early work potentially, instead of all piling up behind a single blocking dependency.
        const auto waitsForSubmit = [this](RecipeId dependent)
        {
            return !startsOnRecorded(dependent);
        };
        const auto early = std::ranges::stable_partition(row.Dependents, waitsForSubmit);
        row.EarlyDependents.assign(early.begin(), early.end());
        row.Dependents.erase(early.begin(), early.end());

        // a copy, because a run that starts here can change the list
        resolveInputOf(std::vector<RecipeId>{ row.EarlyDependents });
    }

    void Executor::resolveInputOf(std::span<const RecipeId> dependents)
    {
        for (const RecipeId dependent : dependents)
        {
            RowWaiting& waiting = rowOf(dependent).State.Get<RowWaiting>();
            assert(waiting.Unresolved > 0 && "each entry in the list is one unresolved edge");

            --waiting.Unresolved;

            if (waiting.Unresolved == 0)
            {
                spawnRun(dependent);
            }
        }
    }

    bool Executor::loadStored(RecipeId recipe_id, NodeRow& row)
    {
        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);

        if (store == nullptr || kind.StoreUsage != StoreUse::Disk)
        {
            return false;
        }

        StoreResult<std::vector<Artifact>> outputs = store->Load(recipe.Key,
                                                                 recipes->CanonicalBytes(recipe_id),
                                                                 static_cast<int32_t>(kind.Outputs.size()));

        if (!outputs.has_value())
        {
            return false;
        }

        row.State.Move<RowWaiting>(RowSucceeded{ .Outputs = addOutputs(*outputs), .Store = StoreState::Stored });
        resolveInputOf(std::exchange(row.Dependents, {}));

        return true;
    }

    bool Executor::isUnsaved(RecipeId recipe_id, const RowSucceeded& result) const
    {
        const Recipe& recipe = recipes->Get(recipe_id);

        return store != nullptr && registry->Ops(recipe.Kind).StoreUsage == StoreUse::Disk &&
               (result.Store == StoreState::NotStored || result.Store == StoreState::WriteFailed);
    }

    void Executor::storeCommitted(RecipeId recipe, NodeRow& row)
    {
        if (row.Strongest == Transience::Committed && isUnsaved(recipe, row.State.Get<RowSucceeded>()))
        {
            startWrite(recipe, row);
        }
    }

    void Executor::startWrite(RecipeId recipe, NodeRow& row)
    {
        RowSucceeded& result = row.State.Get<RowSucceeded>();
        assert(!result.IsUnused && "a result on the unused list could be freed during its write");

        result.Store = StoreState::Writing;
        ++writingCount;
        writingBytes += result.Outputs.Bytes;
        scheduler->Spawn(writeStored(recipe));
    }

    foundation::Task<void> Executor::writeStored(RecipeId recipe_id)
    {
        // A row that is Writing is never freed, and Shutdown() waits for writingCount == 0, so these pointers stay valid.
        const std::vector<ArtifactRef> refs = rowOf(recipe_id).State.Get<RowSucceeded>().Outputs.Refs;
        std::vector<const Artifact*> outputs;

        for (const ArtifactRef ref : refs)
        {
            outputs.push_back(&artifacts.Get(ref));
        }

        const RecipeKey key = recipes->Get(recipe_id).Key;
        const StoreEntry entry{ .Key = key, .Recipe = recipes->CanonicalBytes(recipe_id), .Outputs = outputs };
        const auto write = [target = store, &entry]
        {
            return target->Write(entry);
        };
        StoreError result = store->MakeRoomFor(entry);

        if (result == StoreError::Success)
        {
// the web build has no WorkerThreads
#ifndef __EMSCRIPTEN__
            if (workers != nullptr)
            {
                result = co_await workers->Run(write);
            }
            else
#endif
            {
                result = write();
            }
        }

        store->FinishWrite(key, result);
        finishWrite(recipe_id, result == StoreError::Success);

        // without a co_ keyword the web build would compile this as a plain function that returns nothing
        co_return;
    }

    void Executor::finishWrite(RecipeId recipe, bool succeeded)
    {
        NodeRow& row = rowOf(recipe);
        RowSucceeded& result = row.State.Get<RowSucceeded>();
        --writingCount;
        writingBytes -= result.Outputs.Bytes;
        result.Store = succeeded ? StoreState::Stored : StoreState::WriteFailed;

        if (succeeded && row.Wanted == 0)
        {
            // The next want maps the file, which costs no private memory.
            freeOutputs(row);
        }
        else
        {
            addUnusedIfFreeable(recipe, row);
        }

        // An older result can be waiting for this write to end.
        freeUnusedOverBudget();
    }

    void Executor::completeStopped(RecipeId recipe, Context& context)
    {
        returnGpuOutputs(context);

        NodeRow& row = rowOf(recipe);

        // Re-wanted while stopping; inputs and dependents were kept intact, so restart immediately.
        if (row.Wanted > 0)
        {
            row.State.Move<RowRunning>(RowWaiting{});
            spawnRun(recipe);
            return;
        }

        assert(row.Dependents.empty() && "each dependent counts in Wanted, so a row with Wanted 0 has none");

        MoveToIdle<RowRunning>(row);

        RecipeList unwants;
        releaseInputs(recipe, unwants);
        drainUnwants(unwants);
    }

    void Executor::returnGpuOutputs(Context& context)
    {
        for (const Artifact& output : context.Outputs())
        {
            if (output.Gpu.IsValid())
            {
                assert(gpu.Owner != nullptr && "a GPU artifact needs an executor with a GPU seam");
                gpu.Owner->ReleaseGpuArtifact(output.Gpu);
            }
        }
    }

    void Executor::drainUnwants(RecipeList& unwants)
    {
        while (!unwants.empty())
        {
            const RecipeId current = unwants.back();
            unwants.pop_back();

            NodeRow& row = rowOf(current);
            assert(row.Wanted > 0 && "an unwant needs a matching want");

            --row.Wanted;

            const bool hasNoCoroutine = row.State.Is<RowWaiting>() || row.State.Is<RowQueued>();

            // Ready rows self-cancel on coroutine entry; Running rows are signalled only if StopsEarly.
            if (row.Wanted == 0 && hasNoCoroutine)
            {
                cancel(current, unwants);
            }
            else if (row.State.Is<RowSucceeded>())
            {
                addUnusedIfFreeable(current, row);
            }
            else if (row.Wanted == 0 && row.State.Is<RowRunning>())
            {
                const Recipe& recipe = recipes->Get(current);

                if (registry->Ops(recipe.Kind).StopUsage == StopUse::StopsEarly)
                {
                    row.State.Get<RowRunning>().Run->RequestStop();
                }
            }
        }

        freeUnusedOverBudget();
        // A row that ended or left the queue can make room for others.
        startQueuedRuns();
    }

    void Executor::releaseInputs(RecipeId recipe_id, RecipeList& unwants)
    {
        const Recipe& recipe = recipes->Get(recipe_id);

        for (const RecipeInputRef& input : recipe.Inputs)
        {
            NodeRow& source = rowOf(input.Source);

            // Erase one entry per edge to match multi-slot links. A failed input keeps its early dependents until here.
            const auto early = std::ranges::find(source.EarlyDependents, recipe_id);

            if (early != source.EarlyDependents.end())
            {
                source.EarlyDependents.erase(early);
            }
            else if (IsUnfinished(source))
            {
                const auto found = std::ranges::find(source.Dependents, recipe_id);
                assert(found != source.Dependents.end() && "an unfinished input lists each row that waits on it");

                source.Dependents.erase(found);
            }

            unwants.push_back(input.Source);
        }
    }

    void Executor::failDependents(RecipeId failed, RecipeList& unwants, RecipeList& finished)
    {
        RecipeList pending{ failed };

        while (!pending.empty())
        {
            const RecipeId current = pending.back();
            pending.pop_back();
            finished.push_back(current);

            NodeRow& row = rowOf(current);
            const ContentError& error = row.State.Get<RowFailed>().Error;
            const ContentError inherited
            {
                .Code = ContentErrorCode::InputFailed,
                .Origin = error.Origin,
                .Failure = error.Failure,
            };
            std::vector<RecipeId> dependents = std::exchange(row.Dependents, {});
            // releaseInputs() takes each of these off the list
            dependents.insert(dependents.end(), row.EarlyDependents.begin(), row.EarlyDependents.end());

            for (const RecipeId dependent : dependents)
            {
                NodeRow& dependentRow = rowOf(dependent);

                // Multi-slot dependents appear multiple times and are already Failed on subsequent entries.
                if (dependentRow.State.Is<RowFailed>())
                {
                    continue;
                }

                // An early dependent that has a coroutine fails when that ends: see runNode() and fail().
                if (dependentRow.State.Is<RowReady>() || dependentRow.State.Is<RowRunning>())
                {
                    continue;
                }

                if (dependentRow.State.Is<RowQueued>())
                {
                    memoryQueue->Remove(dependent);
                }

                dependentRow.State.Move<RowWaiting, RowQueued>(RowFailed{ inherited });
                releaseInputs(dependent, unwants);
                pending.push_back(dependent);
            }
        }
    }

    void Executor::addUnusedIfFreeable(RecipeId recipe, NodeRow& row)
    {
        if (row.Wanted > 0)
        {
            return;
        }

        if (row.Strongest == Transience::Committed && !recipes->IsHeld(recipe))
        {
            row.Strongest = Transience::Transient;
        }

        const StoreState stored = row.State.Get<RowSucceeded>().Store;
        const bool isFreeable = stored == StoreState::Stored ||
                                (row.Strongest == Transience::Transient && stored != StoreState::Writing);

        if (isFreeable)
        {
            addUnused(recipe, row);
        }
    }

    void Executor::addUnused(RecipeId recipe, NodeRow& row)
    {
        RowSucceeded& result = row.State.Get<RowSucceeded>();
        assert(!result.IsUnused && row.Wanted == 0);

        result.IsUnused = true;
        result.OlderUnused = newestUnused;
        result.NewerUnused = RecipeId{};

        if (newestUnused.Value != 0)
        {
            rowOf(newestUnused).State.Get<RowSucceeded>().NewerUnused = recipe;
        }
        else
        {
            oldestUnused = recipe;
        }

        newestUnused = recipe;
        unusedBytes += result.Outputs.Bytes;
    }

    void Executor::removeUnused(NodeRow& row)
    {
        RowSucceeded& result = row.State.Get<RowSucceeded>();
        assert(result.IsUnused && "the row is not on the unused list");

        if (result.OlderUnused.Value != 0)
        {
            rowOf(result.OlderUnused).State.Get<RowSucceeded>().NewerUnused = result.NewerUnused;
        }
        else
        {
            oldestUnused = result.NewerUnused;
        }

        if (result.NewerUnused.Value != 0)
        {
            rowOf(result.NewerUnused).State.Get<RowSucceeded>().OlderUnused = result.OlderUnused;
        }
        else
        {
            newestUnused = result.OlderUnused;
        }

        result.IsUnused = false;
        result.OlderUnused = RecipeId{};
        result.NewerUnused = RecipeId{};
        unusedBytes -= result.Outputs.Bytes;
    }

    uint64_t Executor::unusedBudget() const noexcept
    {
        return pressure == MemoryPressure::Normal ? transientBudget : 0;
    }

    void Executor::endCommitsOfClosedGraphs()
    {
        for (const RecipeId recipe : recipes->takeReleased())
        {
            // Another graph can have opened it again.
            if (!recipes->IsLive(recipe) || recipes->IsHeld(recipe) || recipe.Value >= rows.size())
            {
                continue;
            }

            NodeRow& row = rowOf(recipe);
            const RowSucceeded* const result = row.State.TryGet<RowSucceeded>();

            // A row that is wanted or not finished comes here again when that ends.
            if (result != nullptr && !result->IsUnused)
            {
                addUnusedIfFreeable(recipe, row);
            }
        }
    }

    void Executor::letGo(RecipeId recipe, std::span<const ArtifactRef> refs)
    {
        NodeRow& row = rowOf(recipe);
        const RowSucceeded* const result = row.State.TryGet<RowSucceeded>();

        // The row can have run again since the caller got its refs.
        if (result == nullptr || row.Wanted > 0 || !std::ranges::equal(result->Outputs.Refs, refs))
        {
            return;
        }

        if (result->Store == StoreState::Writing || isUnsaved(recipe, *result))
        {
            return;
        }

        if (result->IsUnused)
        {
            removeUnused(row);
        }

        freeOutputs(row);
    }

    void Executor::freeUnusedOverBudget()
    {
        endCommitsOfClosedGraphs();

        const uint64_t budget = unusedBudget();
        RecipeId next = oldestUnused;
        uint64_t keptBytes = 0;

        while (next.Value != 0 && unusedBytes - keptBytes > budget)
        {
            const RecipeId current = next;
            NodeRow& row = rowOf(current);
            const RowSucceeded& result = row.State.Get<RowSucceeded>();
            next = result.NewerUnused;

            const bool unsaved = isUnsaved(current, result);
            const bool hasRoomToWrite = writingBytes == 0 ||
                                        (writingBytes + result.Outputs.Bytes) / k_WritingBudgetFactor <= budget;

            if (unsaved && result.Store == StoreState::NotStored && hasRoomToWrite)
            {
                removeUnused(row);
                startWrite(current, row);
                continue;
            }

            // The newest result that is not on disk stays, because a commit after a scrub needs it. It is the only one
            // over the budget: a disk that is slow or full must not fill the RAM.
            if (unsaved && !hasNewerUnsaved(result))
            {
                keptBytes += result.Outputs.Bytes;
                continue;
            }

            removeUnused(row);
            freeOutputs(row);
        }
    }

    bool Executor::hasNewerUnsaved(const RowSucceeded& result)
    {
        RecipeId newer = result.NewerUnused;

        while (newer.Value != 0)
        {
            const RowSucceeded& newerResult = rowOf(newer).State.Get<RowSucceeded>();

            if (isUnsaved(newer, newerResult))
            {
                return true;
            }

            newer = newerResult.NewerUnused;
        }

        return false;
    }

    void Executor::freeOutputs(NodeRow& row)
    {
        const RowSucceeded& result = row.State.Get<RowSucceeded>();
        assert(!result.IsUnused && "take the row off the unused list first, or its neighbors keep the links");

        // Roots displaying these outputs hold their own ArtifactTable refs.
        releaseOutputs(result.Outputs);
        MoveToIdle<RowSucceeded>(row);
    }

    void Executor::addMissingRows()
    {
        if (rows.size() <= recipes->SlotCount())
        {
            rows.resize(recipes->SlotCount() + 1);
        }
    }

    NodeRow& Executor::rowOf(RecipeId recipe)
    {
        assert(recipes->IsLive(recipe) && "the recipe was freed: keep the IngestResult while its graph is open");
        assert(recipe.Value < rows.size() && "only a recipe that was wanted, or an input of one, has a row");

        return rows[recipe.Value];
    }

    std::vector<ArtifactRef> Executor::inputRefsOf(RecipeId recipe_id)
    {
        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);
        std::vector<ArtifactRef> inputRefs(kind.Slots.size());

        for (const RecipeInputRef& input : recipe.Inputs)
        {
            const int32_t slot = SlotIndexOf(kind.Slots, input.Slot);
            const RowOutputs* const outputs = OutputsOf(rowOf(input.Source));
            assert(outputs != nullptr && "a node runs only after every input has its outputs");

            inputRefs[slot] = outputs->Refs[input.Output];
        }

        return inputRefs;
    }

    MemoryAmounts Executor::memoryNeedOf(RecipeId recipe_id)
    {
        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);
        MemoryAmounts need;

        if (kind.GpuMemoryBytes == nullptr && kind.RamBytes == nullptr)
        {
            return need;
        }

        const std::vector<ArtifactRef> inputRefs = inputRefsOf(recipe_id);
        const Inputs inputs{ artifacts, inputRefs };

        if (kind.GpuMemoryBytes != nullptr)
        {
            need.GpuBytes = kind.GpuMemoryBytes(recipe.Params.Data(), inputs);
        }

        if (kind.RamBytes != nullptr)
        {
            need.RamBytes = kind.RamBytes(recipe.Params.Data(), inputs);
        }

        return need;
    }

    void Executor::spawnRun(RecipeId recipe)
    {
        NodeRow& row = rowOf(recipe);
        assert(row.State.Get<RowWaiting>().Unresolved == 0 && "only a Waiting row with no input left is spawned");

        const MemoryAmounts need = memoryNeedOf(recipe);

        // runNode() refuses a run that is too large for the machine, so it must not hold up the queue
        const bool startsAtOnce = need.IsZero() && pressure == MemoryPressure::Normal;

        if (startsAtOnce || need.RamBytes > machineRamBytes)
        {
            startRun(recipe);
            return;
        }

        row.State.Move<RowWaiting>(RowQueued{});
        memoryQueue->Add(recipe, need);
        startQueuedRuns();
    }

    void Executor::startRun(RecipeId recipe)
    {
        rowOf(recipe).State.Move<RowWaiting, RowQueued>(RowReady{});
        ++readyCount;
        scheduler->Spawn(runNode(recipe));
    }

    void Executor::startQueuedRuns()
    {
        if (pressure != MemoryPressure::Normal)
        {
            return;
        }

        // While a run holds memory, the available memory already lacks a part of what that run stated.
        if (usesDefaultGpuBudget && gpu.Owner != nullptr && memoryQueue->HasWaiting() && memoryQueue->Held().GpuBytes == 0)
        {
            memoryQueue->SetGpuBudget(gpu.Owner->AvailableGpuBytes());
        }

        if (usesDefaultRamBudget && memoryQueue->HasWaiting() && memoryQueue->Held().RamBytes == 0)
        {
            const std::optional<foundation::system::SystemMemory> memory = foundation::system::QuerySystemMemory();
            memoryQueue->SetRamBudget(memory.has_value() ? DefaultRamBudget(*memory) : 0);
        }

        while (const std::optional<RecipeId> next = memoryQueue->TakeNext())
        {
            startRun(*next);
        }
    }

    foundation::Task<void> Executor::runNode(RecipeId recipe_id)
    {
        --readyCount;
        NodeRow& readyRow = rowOf(recipe_id);

        if (readyRow.Wanted == 0)
        {
            memoryQueue->Release(recipe_id);

            RecipeList unwants;
            cancel(recipe_id, unwants);
            drainUnwants(unwants);
            startPendingRetries();

            co_return;
        }

        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);
        // A recorded input can fail between the start of this run and its first step.
        const bool hasFailedInput = failedInputOf(recipe_id) != nullptr;
        const uint64_t statedRamBytes = hasFailedInput ? 0 : memoryNeedOf(recipe_id).RamBytes;
        const RunServices services
        {
            .Gpu = gpu.Batch,
            .Sources = sources,
            .Workers = workers,
            .Tools = tools,
            .Scratch = scratch,
            .ChildProcess = kind.ChildProcess,
            .StatedRamBytes = statedRamBytes,
            .KindIsBroken = kind.ChildProcess != nullptr ? &healthOf(recipe_id).BrokenFlag() : nullptr,
        };
        Context context{ static_cast<int32_t>(kind.Outputs.size()), recipe_id, services };
        readyRow.State.Move<RowReady>(RowRunning{ context });

        const bool isRefused = healthOf(recipe_id).IsBroken();

        if (hasFailedInput || isRefused)
        {
            if (isRefused)
            {
                context.NoteRefusal();
            }

            memoryQueue->Release(recipe_id);
            complete(recipe_id, KindResult{ .Status = KindStatus::Failed }, context);
            startPendingRetries();

            co_return;
        }

        if (statedRamBytes > machineRamBytes)
        {
            context.Report(TooMuchRam(kind.Name, statedRamBytes, machineRamBytes));
            complete(recipe_id, KindResult{ .Status = KindStatus::Failed }, context);

            co_return;
        }

        ++runningCount;
        ++runsStarted;

        const std::vector<ArtifactRef> inputRefs = inputRefsOf(recipe_id);
        const Inputs inputs{ artifacts, inputRefs };

        // A recorded input that fails releases its outputs while this run can still read them.
        for (const ArtifactRef input : inputRefs)
        {
            if (input.IsValid())
            {
                artifacts.Hold(input);
            }
        }

        const KindResult result = co_await kind.Run(recipe.Params.Data(), inputs, context);

        // The rows may have reallocated while Run() was suspended, so readyRow is no longer valid.
        --runningCount;

        for (const ArtifactRef input : inputRefs)
        {
            if (input.IsValid())
            {
                artifacts.Release(input);
            }
        }

        // Before complete(), so that a dependent it spawns can use this memory. A recorded run keeps it for the GPU.
        if (result.Status != KindStatus::Recorded)
        {
            memoryQueue->Release(recipe_id);
        }

        if (context.SawChildCrash())
        {
            noteChildCrash(recipe_id);
        }

        complete(recipe_id, result, context);
        startPendingRetries();
    }

    void Executor::notifyRoots(RecipeId recipe)
    {
        const NodeRow& row = rowOf(recipe);

        for (Root* root : roots)
        {
            if (root->target == recipe)
            {
                root->onFinished(row);
            }
        }
    }

    Root::Root(Executor& executor) : executor{ &executor }
    {
        this->executor->addRoot(*this);
    }

    Root::~Root()
    {
        Clear();
        releaseShown();
        executor->removeRoot(*this);
    }

    void Root::Retarget(RecipeId recipe, Transience transience)
    {
        const RecipeId previous = target;

        // Want the new target before unwanting the old one so shared upstream rows are not cancelled.
        executor->want(recipe, transience);
        target = recipe;
        error = ContentError{};

        if (previous.Value != 0)
        {
            executor->unwant(previous);
        }

        const NodeRow& row = executor->rowOf(recipe);
        const bool finished = row.State.Is<RowSucceeded>() || row.State.Is<RowFailed>();

        if (finished)
        {
            onFinished(row);
        }

        executor->freeRecipesIfMany();
    }

    void Root::Retry()
    {
        if (target.Value == 0)
        {
            return;
        }

        const RowFailed* const failed = executor->rowOf(target).State.TryGet<RowFailed>();

        if (failed != nullptr)
        {
            executor->retry(failed->Error.Failure);
        }
    }

    std::string_view ToString(TakeError error) noexcept
    {
        switch (error)
        {
        case TakeError::Invalid:
            return "Invalid";
        case TakeError::NothingShown:
            return "the root shows no result";
        case TakeError::GpuResult:
            return "the result is on the GPU, and the GPU side owns it";
        }

        return "Unknown";
    }

    std::expected<TakenResult, TakeError> Root::Take()
    {
        if (shownOutputs.empty())
        {
            return std::unexpected(TakeError::NothingShown);
        }

        const auto isOnGpu = [this](ArtifactRef ref)
        {
            return executor->artifacts.Get(ref).Kind != ArtifactKind::CpuBytes;
        };

        if (std::ranges::any_of(shownOutputs, isOnGpu))
        {
            return std::unexpected(TakeError::GpuResult);
        }

        if (shown == target)
        {
            Clear();
        }

        const std::vector<ArtifactRef> refs = std::exchange(shownOutputs, {});
        executor->letGo(std::exchange(shown, RecipeId{}), refs);
        TakenResult taken;

        for (const ArtifactRef ref : refs)
        {
            const bool isMoved = executor->artifacts.IsLastHolder(ref);
            taken.Outputs.push_back(executor->artifacts.Take(ref));
            taken.CopiedBytes += isMoved ? 0 : taken.Outputs.back().Bytes.size();
        }

        return taken;
    }

    void Root::Clear()
    {
        if (target.Value == 0)
        {
            return;
        }

        executor->unwant(target);
        target = RecipeId{};
    }

    RootView Root::View() const noexcept
    {
        RootView view
        {
            .Target = target,
            .Shown = shown,
            .Outputs = shownOutputs,
            .Stale = shown != target,
            .Error = error,
        };

        if (target.Value != 0)
        {
            const NodeRow& row = executor->rowOf(target);
            view.State = TargetStateOf(row);
            view.Progress = ProgressOf(row);
        }

        return view;
    }

    int32_t Root::CountUnfinished() const
    {
        if (target.Value == 0 || !IsUnfinished(executor->rowOf(target)))
        {
            return 0;
        }

        std::vector<bool> counted(executor->rows.size(), false);
        RecipeList pending{ target };
        counted[target.Value] = true;
        int32_t count = 0;

        while (!pending.empty())
        {
            const RecipeId current = pending.back();
            pending.pop_back();
            ++count;

            const Recipe& recipe = executor->recipes->Get(current);

            for (const RecipeInputRef& input : recipe.Inputs)
            {
                if (!counted[input.Source.Value] && IsUnfinished(executor->rowOf(input.Source)))
                {
                    counted[input.Source.Value] = true;
                    pending.push_back(input.Source);
                }
            }
        }

        return count;
    }

    void Root::onFinished(const NodeRow& row)
    {
        const RowFailed* const failed = row.State.TryGet<RowFailed>();

        if (failed != nullptr)
        {
            error = failed->Error;
            return;
        }

        const RowOutputs& outputs = row.State.Get<RowSucceeded>().Outputs;

        // Hold new outputs before releasing old ones in case both reference the same artifacts.
        for (const ArtifactRef output : outputs.Refs)
        {
            executor->artifacts.Hold(output);
        }

        releaseShown();
        shown = target;
        shownOutputs = outputs.Refs;
        error = ContentError{};
    }

    void Root::releaseShown()
    {
        for (const ArtifactRef output : shownOutputs)
        {
            executor->artifacts.Release(output);
        }

        shownOutputs.clear();
        shown = RecipeId{};
    }
}

namespace
{
    int32_t SlotIndexOf(std::span<const cc::Slot> slots, std::string_view name)
    {
        const auto found = std::ranges::find(slots, name, &cc::Slot::Name);
        assert(found != slots.end() && "ingestion checked every slot name");

        return static_cast<int32_t>(found - slots.begin());
    }

    bool OutputsMatch(std::span<const cc::Output> declared, std::span<const cc::Artifact> made)
    {
        assert(declared.size() == made.size() && "the context has one artifact for each output of the kind");

        for (size_t index = 0; index < declared.size(); ++index)
        {
            if (made[index].Kind != declared[index].Produces)
            {
                return false;
            }
        }

        return true;
    }

    cc::Transience Stronger(cc::Transience current, cc::Transience offered)
    {
        assert(offered != cc::Transience::Invalid && "a request needs a transience");

        const bool stronger = static_cast<uint8_t>(offered) > static_cast<uint8_t>(current);

        return stronger ? offered : current;
    }

    uint64_t MemoryOf(const cc::Artifact& artifact) noexcept
    {
        return static_cast<uint64_t>(artifact.Bytes.size()) + artifact.GpuByteSize;
    }

    bool IsUnfinished(const cc::NodeRow& row) noexcept
    {
        const auto isUnfinished = [](const auto& state)
        {
            return state.IsUnfinished;
        };

        return row.State.Visit(isUnfinished);
    }

    bool HasFailure(const cc::NodeRow& row, cc::FailureId failure) noexcept
    {
        const cc::RowFailed* const failed = row.State.TryGet<cc::RowFailed>();

        return failed != nullptr && failed->Error.Failure == failure;
    }

    const cc::RowOutputs* OutputsOf(const cc::NodeRow& row) noexcept
    {
        if (const cc::RowRecorded* const recorded = row.State.TryGet<cc::RowRecorded>())
        {
            return &recorded->Outputs;
        }

        const cc::RowSucceeded* const result = row.State.TryGet<cc::RowSucceeded>();

        return result != nullptr ? &result->Outputs : nullptr;
    }

    template<typename... From>
    void MoveToIdle(cc::NodeRow& row)
    {
        row.State.Move<From...>(cc::RowIdle{});
        row.Strongest = cc::Transience::Invalid;
    }

    cc::TargetState TargetStateOf(const cc::NodeRow& row) noexcept
    {
        const auto shown = [](const auto& state)
        {
            return state.Shown;
        };

        return row.State.Visit(shown);
    }

    float ProgressOf(const cc::NodeRow& row) noexcept
    {
        if (const cc::RowRunning* const running = row.State.TryGet<cc::RowRunning>())
        {
            return running->Run->Progress();
        }

        return OutputsOf(row) != nullptr ? 1.0f : 0.0f;
    }

    uint64_t MachineRamBytes() noexcept
    {
        const std::optional<foundation::system::SystemMemory> memory = foundation::system::QuerySystemMemory();

        return memory.has_value() ? memory->TotalRamBytes : std::numeric_limits<uint64_t>::max();
    }

    cc::Diagnostic TooMuchRam(std::string_view kind_name, uint64_t stated_bytes, uint64_t machine_bytes)
    {
        constexpr double k_BytesPerGigabyte = 1024.0 * 1024.0 * 1024.0;

        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::NotEnoughRam,
            .Message = std::format("a run of \"{}\" needs {:.1f} GB of RAM, and this machine has {:.1f} GB", kind_name,
                                   static_cast<double>(stated_bytes) / k_BytesPerGigabyte,
                                   static_cast<double>(machine_bytes) / k_BytesPerGigabyte),
        };
    }

    cc::Diagnostic TooManyCrashes(std::string_view kind_name, const cc::ChildProcessRules& rules)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = cc::DiagnosticCode::KindBroken,
            .Message = std::format("\"{}\" does not start again until it is reset: its program crashed or hung {} times "
                                   "within {} seconds", kind_name, rules.MaxCrashes, rules.CrashWindowSeconds),
        };
    }
}
