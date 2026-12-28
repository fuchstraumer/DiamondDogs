#include "Executor.hpp"
#include "ArtifactStore.hpp"
#include "ArtifactTable.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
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
#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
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
    cc::TargetState TargetStateOf(cc::NodeState state) noexcept;
    float ProgressOf(const cc::NodeRow& row) noexcept;
    uint64_t MachineRamBytes() noexcept;
    cc::Diagnostic TooMuchRam(std::string_view kind_name, uint64_t stated_bytes, uint64_t machine_bytes);
}

namespace cc
{
    using foundation::content::RecipeKey;

    Executor::Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes)
        : scheduler{ &scheduler }, registry{ &registry }, recipes{ &recipes },
          memoryQueue{ std::make_unique<MemoryQueue>() }, machineRamBytes{ MachineRamBytes() },
          unexplainedLimit{ machineRamBytes / k_UnexplainedPartOfRam }, failures(1)
    {
        assert(registry.IsFrozen() && "Freeze the registry before the executor uses it");
    }

    Executor::Executor(foundation::Scheduler& scheduler, const KindRegistry& registry, const RecipeTable& recipes,
                       GpuSeam gpu)
        : scheduler{ &scheduler }, registry{ &registry }, recipes{ &recipes }, gpu{ gpu },
          memoryQueue{ std::make_unique<MemoryQueue>() }, machineRamBytes{ MachineRamBytes() },
          unexplainedLimit{ machineRamBytes / k_UnexplainedPartOfRam }, artifacts{ *gpu.Owner }, failures(1)
    {
        assert(registry.IsFrozen() && "Freeze the registry before the executor uses it");
        assert(gpu.Batch != nullptr && gpu.Owner != nullptr && "a GPU seam needs a batch and an owner");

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

        for (NodeRow& row : rows)
        {
            for (const ArtifactRef output : row.Outputs)
            {
                artifacts.Release(output);
            }
        }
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
            const bool isOnDisk = row.Store == StoreState::Stored || row.Store == StoreState::Writing;

            if (row.State == NodeState::Succeeded && row.Strongest == Transience::Committed && !isOnDisk)
            {
                pinned += row.OutputBytes;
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

    const ArtifactTable& Executor::Artifacts() const noexcept
    {
        return artifacts;
    }

    std::span<const Diagnostic> Executor::FailureDiagnostics(FailureId failure) const
    {
        assert(failure.Value >= 1 && failure.Value < failures.size() && "the failure was not made by this executor");

        return failures[failure.Value];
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
            if (row.State == NodeState::Failed && row.Error.Failure == failure && !row.EarlyDependents.empty())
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

            if (row.State == NodeState::Failed && row.Error.Failure == failure)
            {
                targets.push_back(FailedTarget{ root, row.Strongest });
            }
        }

        // A failed row released its inputs, and its dependents failed too and released it. Only roots still want it, and
        // want() counts each of them again.
        for (NodeRow& row : rows)
        {
            if (row.State == NodeState::Failed && row.Error.Failure == failure)
            {
                row.State = NodeState::Idle;
                row.Error = ContentError{};
                row.Strongest = Transience::Invalid;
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
        // Grow rows up front so pointers/references stay stable during the walk.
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

                if (!IsUnfinished(row) && row.State != NodeState::Succeeded)
                {
                    continue;
                }

                row.Strongest = Transience::Committed;

                // A stored result stays on the list: the disk keeps it, so RAM need not.
                if (row.IsUnused && row.Store != StoreState::Stored)
                {
                    removeUnused(row);
                }

                if (row.State == NodeState::Succeeded)
                {
                    storeCommitted(input.Source, row);
                }
            }
        }
    }

    void Executor::addWant(RecipeId recipe, NodeRow& row, Transience transience, RecipeList& starting)
    {
        ++row.Wanted;
        row.Strongest = Stronger(row.Strongest, transience);

        if (row.IsUnused)
        {
            removeUnused(row);
        }

        // Enter Waiting immediately (before pop) so releaseInputs() finds it if a sibling fails mid-walk.
        if (row.Wanted == 1 && row.State == NodeState::Idle)
        {
            row.State = NodeState::Waiting;
            starting.push_back(recipe);
        }
        else if (row.Wanted == 1 && row.State == NodeState::Running)
        {
            // No-op if the run already observed the stop; completeStopped() restarts it in that case.
            row.Run->WithdrawStop();
        }
        else if (row.State == NodeState::Succeeded && transience == Transience::Committed)
        {
            // Also tries a failed write again. Only a commit does that, or each scrub step would.
            storeCommitted(recipe, row);
        }
    }

    void Executor::startRow(RecipeId recipe_id, Transience transience, RecipeList& starting,
                            RecipeList& unwants, RecipeList& finished)
    {
        NodeRow& row = rowOf(recipe_id);
        assert(row.State == NodeState::Waiting && row.Unresolved == 0 && "only a row that addWant started is set up");

        // Check disk cache before inputs; a hit skips all upstream execution.
        if (loadStored(recipe_id, row))
        {
            finished.push_back(recipe_id);
            return;
        }

        const Recipe& recipe = recipes->Get(recipe_id);

        if (failedInputOf(recipe_id) != nullptr)
        {
            fail(recipe_id, row, ContentErrorCode::InputFailed, {});
            failDependents(recipe_id, unwants, finished);
            return;
        }

        // Count per edge so multi-slot links to the same source balance releaseInputs().
        for (const RecipeInputRef& input : recipe.Inputs)
        {
            NodeRow& source = rowOf(input.Source);

            if (source.State == NodeState::Recorded && startsOnRecorded(recipe_id))
            {
                source.EarlyDependents.push_back(recipe_id);
            }
            else if (source.State != NodeState::Succeeded)
            {
                source.Dependents.push_back(recipe_id);
                ++row.Unresolved;
            }

            addWant(input.Source, source, transience, starting);
        }

        if (row.Unresolved == 0)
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
        [[maybe_unused]] const bool cancellable = row.State == NodeState::Waiting ||
                                                  row.State == NodeState::Queued || row.State == NodeState::Ready;
        assert(cancellable && row.Wanted == 0 && "only a row that nobody wants, and that does not run, is cancelled");
        assert(row.Dependents.empty() && "each dependent counts in Wanted, so a row with Wanted 0 has none");

        if (row.State == NodeState::Queued)
        {
            memoryQueue->Remove(recipe);
        }

        row.State = NodeState::Idle;
        row.Unresolved = 0;
        row.Strongest = Transience::Invalid;

        releaseInputs(recipe, unwants);
    }

    void Executor::complete(RecipeId recipe_id, KindResult result, Context& context)
    {
        const bool wasStopped = result.Status == KindStatus::Stopped && context.SawStopRequest();

        // A stopped run can start again, but not without its inputs.
        if (wasStopped && failedInputOf(recipe_id) == nullptr)
        {
            completeStopped(recipe_id, context);
            return;
        }

        const Recipe& recipe = recipes->Get(recipe_id);
        const KindOps& kind = registry->Ops(recipe.Kind);
        ContentErrorCode code = ContentErrorCode::Invalid;

        // Nobody would report the end of a recorded run without a GPU side.
        const bool isRecorded = result.Status == KindStatus::Recorded && gpu.Owner != nullptr;

        // Any other status (including Invalid) is treated as a failure.
        if (!result.Succeeded() && !isRecorded)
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
        assert(row.State == NodeState::Running && "only a Running row completes");

        if (code == ContentErrorCode::Invalid && isRecorded)
        {
            record(row, context.Outputs());
            releaseInputs(recipe_id, unwants);
        }
        else if (code == ContentErrorCode::Invalid)
        {
            succeed(recipe_id, row, context.Outputs());

            addUnusedIfFreeable(recipe_id, row);
            storeCommitted(recipe_id, row);
            releaseInputs(recipe_id, unwants);
            finished.push_back(recipe_id);
        }
        else
        {
            fail(recipe_id, row, code, context.Diagnostics());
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
        NodeRow& row = rowOf(recipe);

        // A run can fail after it recorded, for example because it left an output unset.
        if (row.State != NodeState::Recorded)
        {
            return;
        }

        --recordedCount;
        RecipeList unwants;
        RecipeList finished;

        if (submitted)
        {
            row.State = NodeState::Succeeded;
            addUnusedIfFreeable(recipe, row);
            resolveInputOf(std::exchange(row.Dependents, {}));
            finished.push_back(recipe);
        }
        else
        {
            fail(recipe, row, ContentErrorCode::KindFailed, problems);
            memoryQueue->Release(recipe);

            for (const ArtifactRef output : row.Outputs)
            {
                artifacts.Release(output);
            }

            row.Outputs.clear();
            row.OutputBytes = 0;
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

    void Executor::fail(RecipeId recipe, NodeRow& row, ContentErrorCode code, std::span<const Diagnostic> problems)
    {
        const NodeRow* const failedInput = failedInputOf(recipe);
        row.State = NodeState::Failed;

        if (failedInput != nullptr)
        {
            row.Error = ContentError
            {
                .Code = ContentErrorCode::InputFailed,
                .Origin = failedInput->Error.Origin,
                .Failure = failedInput->Error.Failure,
            };

            return;
        }

        const FailureId failure{ static_cast<uint32_t>(failures.size()) };
        failures.emplace_back(problems.begin(), problems.end());
        row.Error = ContentError{ .Code = code, .Origin = recipe, .Failure = failure };
    }

    const NodeRow* Executor::failedInputOf(RecipeId recipe)
    {
        for (const RecipeInputRef& input : recipes->Get(recipe).Inputs)
        {
            const NodeRow& source = rowOf(input.Source);

            if (source.State == NodeState::Failed)
            {
                return &source;
            }
        }

        return nullptr;
    }

    bool Executor::startsOnRecorded(RecipeId recipe) const
    {
        return registry->Ops(recipes->Get(recipe).Kind).GpuInputUsage == GpuInputUse::Recorded;
    }

    void Executor::addOutputs(NodeRow& row, std::span<Artifact> outputs)
    {
        for (Artifact& output : outputs)
        {
            row.OutputBytes += MemoryOf(output);
            row.Outputs.push_back(artifacts.Add(std::move(output)));
        }
    }

    void Executor::record(NodeRow& row, std::span<Artifact> outputs)
    {
        addOutputs(row, outputs);
        row.State = NodeState::Recorded;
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

    void Executor::succeed(RecipeId recipe, NodeRow& row, std::span<Artifact> outputs)
    {
        addOutputs(row, outputs);
        row.State = NodeState::Succeeded;
        resolveInputOf(std::exchange(row.Dependents, {}));
    }

    void Executor::resolveInputOf(std::span<const RecipeId> dependents)
    {
        for (const RecipeId dependent : dependents)
        {
            NodeRow& dependentRow = rowOf(dependent);
            assert(dependentRow.State == NodeState::Waiting && dependentRow.Unresolved > 0);

            --dependentRow.Unresolved;

            if (dependentRow.Unresolved == 0)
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

        row.Store = StoreState::Stored;
        succeed(recipe_id, row, *outputs);

        return true;
    }

    bool Executor::isUnsaved(RecipeId recipe_id, const NodeRow& row) const
    {
        const Recipe& recipe = recipes->Get(recipe_id);

        return store != nullptr && registry->Ops(recipe.Kind).StoreUsage == StoreUse::Disk &&
               (row.Store == StoreState::NotStored || row.Store == StoreState::WriteFailed);
    }

    void Executor::storeCommitted(RecipeId recipe, NodeRow& row)
    {
        if (row.Strongest == Transience::Committed && isUnsaved(recipe, row))
        {
            startWrite(recipe, row);
        }
    }

    void Executor::startWrite(RecipeId recipe, NodeRow& row)
    {
        assert(!row.IsUnused && row.State == NodeState::Succeeded && "a result on the unused list could be freed during its write");

        row.Store = StoreState::Writing;
        ++writingCount;
        writingBytes += row.OutputBytes;
        scheduler->Spawn(writeStored(recipe));
    }

    foundation::Task<void> Executor::writeStored(RecipeId recipe_id)
    {
        // A row that is Writing is never freed, and Shutdown() waits for writingCount == 0, so these pointers stay valid.
        const std::vector<ArtifactRef> refs = rowOf(recipe_id).Outputs;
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
        --writingCount;
        writingBytes -= row.OutputBytes;
        row.Store = succeeded ? StoreState::Stored : StoreState::WriteFailed;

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
        assert(row.State == NodeState::Running && "only a Running row stops");

        // Re-wanted while stopping; inputs and dependents were kept intact, so restart immediately.
        if (row.Wanted > 0)
        {
            row.State = NodeState::Waiting;
            spawnRun(recipe);
            return;
        }

        assert(row.Dependents.empty() && "each dependent counts in Wanted, so a row with Wanted 0 has none");

        row.State = NodeState::Idle;
        row.Strongest = Transience::Invalid;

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

            const bool hasNoCoroutine = row.State == NodeState::Waiting || row.State == NodeState::Queued;

            // Ready rows self-cancel on coroutine entry; Running rows are signalled only if StopsEarly.
            if (row.Wanted == 0 && hasNoCoroutine)
            {
                cancel(current, unwants);
            }
            else if (row.State == NodeState::Succeeded)
            {
                addUnusedIfFreeable(current, row);
            }
            else if (row.Wanted == 0 && row.State == NodeState::Running)
            {
                const Recipe& recipe = recipes->Get(current);

                if (registry->Ops(recipe.Kind).StopUsage == StopUse::StopsEarly)
                {
                    row.Run->RequestStop();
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
            assert(row.State == NodeState::Failed && "failDependents starts from a Failed row");

            const ContentError inherited
            {
                .Code = ContentErrorCode::InputFailed,
                .Origin = row.Error.Origin,
                .Failure = row.Error.Failure,
            };
            std::vector<RecipeId> dependents = std::exchange(row.Dependents, {});
            // releaseInputs() takes each of these off the list
            dependents.insert(dependents.end(), row.EarlyDependents.begin(), row.EarlyDependents.end());

            for (const RecipeId dependent : dependents)
            {
                NodeRow& dependentRow = rowOf(dependent);

                // Multi-slot dependents appear multiple times and are already Failed on subsequent entries.
                if (dependentRow.State == NodeState::Failed)
                {
                    continue;
                }

                // An early dependent that has a coroutine fails when that ends: see runNode() and fail().
                if (dependentRow.State == NodeState::Ready || dependentRow.State == NodeState::Running)
                {
                    continue;
                }

                if (dependentRow.State == NodeState::Queued)
                {
                    memoryQueue->Remove(dependent);
                }

                dependentRow.State = NodeState::Failed;
                dependentRow.Error = inherited;
                dependentRow.Unresolved = 0;

                releaseInputs(dependent, unwants);
                pending.push_back(dependent);
            }
        }
    }

    void Executor::addUnusedIfFreeable(RecipeId recipe, NodeRow& row)
    {
        const bool isFreeable = row.Store == StoreState::Stored ||
                                (row.Strongest == Transience::Transient && row.Store != StoreState::Writing);

        if (row.Wanted == 0 && isFreeable)
        {
            addUnused(recipe, row);
        }
    }

    void Executor::addUnused(RecipeId recipe, NodeRow& row)
    {
        assert(!row.IsUnused && row.Wanted == 0 && row.State == NodeState::Succeeded);

        row.IsUnused = true;
        row.OlderUnused = newestUnused;
        row.NewerUnused = RecipeId{};

        if (newestUnused.Value != 0)
        {
            rowOf(newestUnused).NewerUnused = recipe;
        }
        else
        {
            oldestUnused = recipe;
        }

        newestUnused = recipe;
        unusedBytes += row.OutputBytes;
    }

    void Executor::removeUnused(NodeRow& row)
    {
        assert(row.IsUnused && "the row is not on the unused list");

        if (row.OlderUnused.Value != 0)
        {
            rowOf(row.OlderUnused).NewerUnused = row.NewerUnused;
        }
        else
        {
            oldestUnused = row.NewerUnused;
        }

        if (row.NewerUnused.Value != 0)
        {
            rowOf(row.NewerUnused).OlderUnused = row.OlderUnused;
        }
        else
        {
            newestUnused = row.OlderUnused;
        }

        row.IsUnused = false;
        row.OlderUnused = RecipeId{};
        row.NewerUnused = RecipeId{};
        unusedBytes -= row.OutputBytes;
    }

    uint64_t Executor::unusedBudget() const noexcept
    {
        return pressure == MemoryPressure::Normal ? transientBudget : 0;
    }

    void Executor::freeUnusedOverBudget()
    {
        const uint64_t budget = unusedBudget();
        RecipeId next = oldestUnused;
        uint64_t keptBytes = 0;

        while (next.Value != 0 && unusedBytes - keptBytes > budget)
        {
            const RecipeId current = next;
            NodeRow& row = rowOf(current);
            next = row.NewerUnused;

            const bool unsaved = isUnsaved(current, row);
            const bool hasRoomToWrite = writingBytes == 0 ||
                                        (writingBytes + row.OutputBytes) / k_WritingBudgetFactor <= budget;

            if (unsaved && row.Store == StoreState::NotStored && hasRoomToWrite)
            {
                removeUnused(row);
                startWrite(current, row);
                continue;
            }

            // The newest result that is not on disk stays, because a commit after a scrub needs it. It is the only one
            // over the budget: a disk that is slow or full must not fill the RAM.
            if (unsaved && !hasNewerUnsaved(row))
            {
                keptBytes += row.OutputBytes;
                continue;
            }

            removeUnused(row);
            freeOutputs(row);
        }
    }

    bool Executor::hasNewerUnsaved(const NodeRow& row)
    {
        RecipeId newer = row.NewerUnused;

        while (newer.Value != 0)
        {
            const NodeRow& newerRow = rowOf(newer);

            if (isUnsaved(newer, newerRow))
            {
                return true;
            }

            newer = newerRow.NewerUnused;
        }

        return false;
    }

    void Executor::freeOutputs(NodeRow& row)
    {
        // Roots displaying these outputs hold their own ArtifactTable refs.
        for (const ArtifactRef output : row.Outputs)
        {
            artifacts.Release(output);
        }

        row.Outputs.clear();
        row.OutputBytes = 0;
        row.Store = StoreState::NotStored;
        row.Strongest = Transience::Invalid;
        row.State = NodeState::Idle;
    }

    NodeRow& Executor::rowOf(RecipeId recipe)
    {
        assert(recipe.Value >= 1 && recipe.Value <= recipes->Count() && "the recipe is not in the table");

        if (recipe.Value >= rows.size())
        {
            rows.resize(recipes->Count() + 1);
        }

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
            const NodeRow& source = rowOf(input.Source);
            assert(!source.Outputs.empty() && "a node runs only after every input has its outputs");

            inputRefs[slot] = source.Outputs[input.Output];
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
        assert(row.State == NodeState::Waiting && row.Unresolved == 0 && "only a Waiting row with no input left is spawned");

        const MemoryAmounts need = memoryNeedOf(recipe);

        // runNode() refuses a run that is too large for the machine, so it must not hold up the queue
        const bool startsAtOnce = need.IsZero() && pressure == MemoryPressure::Normal;

        if (startsAtOnce || need.RamBytes > machineRamBytes)
        {
            startRun(recipe);
            return;
        }

        row.State = NodeState::Queued;
        memoryQueue->Add(recipe, need);
        startQueuedRuns();
    }

    void Executor::startRun(RecipeId recipe)
    {
        rowOf(recipe).State = NodeState::Ready;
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
        readyRow.State = NodeState::Running;

        // A recorded input can fail between the start of this run and its first step.
        if (failedInputOf(recipe_id) != nullptr)
        {
            Context refused{ static_cast<int32_t>(kind.Outputs.size()), recipe_id, RunServices{} };
            memoryQueue->Release(recipe_id);
            complete(recipe_id, KindResult{ .Status = KindStatus::Failed }, refused);
            startPendingRetries();

            co_return;
        }

        const uint64_t statedRamBytes = memoryNeedOf(recipe_id).RamBytes;

        if (statedRamBytes > machineRamBytes)
        {
            Context refused{ static_cast<int32_t>(kind.Outputs.size()), recipe_id, RunServices{} };
            refused.Report(TooMuchRam(kind.Name, statedRamBytes, machineRamBytes));
            complete(recipe_id, KindResult{ .Status = KindStatus::Failed }, refused);

            co_return;
        }

        ++runningCount;
        ++runsStarted;

        const std::vector<ArtifactRef> inputRefs = inputRefsOf(recipe_id);
        const RunServices services{ .Gpu = gpu.Batch, .Sources = sources, .Workers = workers };
        Context context{ static_cast<int32_t>(kind.Outputs.size()), recipe_id, services };
        const Inputs inputs{ artifacts, inputRefs };

        // A recorded input that fails releases its outputs while this run can still read them.
        for (const ArtifactRef input : inputRefs)
        {
            if (input.IsValid())
            {
                artifacts.Hold(input);
            }
        }

        rowOf(recipe_id).Run = &context;
        const KindResult result = co_await kind.Run(recipe.Params.Data(), inputs, context);

        // Re-index rows[recipe_id] because rows may have reallocated while Run() was suspended.
        rowOf(recipe_id).Run = nullptr;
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
        const bool finished = row.State == NodeState::Succeeded || row.State == NodeState::Failed;

        if (finished)
        {
            onFinished(row);
        }
    }

    void Root::Retry()
    {
        if (target.Value == 0)
        {
            return;
        }

        const NodeRow& row = executor->rowOf(target);

        if (row.State == NodeState::Failed)
        {
            executor->retry(row.Error.Failure);
        }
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
            view.State = TargetStateOf(row.State);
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
        if (row.State == NodeState::Failed)
        {
            error = row.Error;
            return;
        }

        assert(row.State == NodeState::Succeeded);

        // Hold new outputs before releasing old ones in case both reference the same artifacts.
        for (const ArtifactRef output : row.Outputs)
        {
            executor->artifacts.Hold(output);
        }

        releaseShown();
        shown = target;
        shownOutputs = row.Outputs;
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
        return row.State == cc::NodeState::Waiting || row.State == cc::NodeState::Queued ||
               row.State == cc::NodeState::Ready || row.State == cc::NodeState::Running ||
               row.State == cc::NodeState::Recorded;
    }

    cc::TargetState TargetStateOf(cc::NodeState state) noexcept
    {
        switch (state)
        {
        case cc::NodeState::Waiting:
        case cc::NodeState::Ready:
            return cc::TargetState::Waiting;
        case cc::NodeState::Queued:
            return cc::TargetState::WaitingForMemory;
        case cc::NodeState::Running:
        case cc::NodeState::Recorded:
            return cc::TargetState::Running;
        case cc::NodeState::Succeeded:
            return cc::TargetState::Succeeded;
        case cc::NodeState::Failed:
            return cc::TargetState::Failed;
        default:
            return cc::TargetState::Invalid;
        }
    }

    float ProgressOf(const cc::NodeRow& row) noexcept
    {
        if (row.State == cc::NodeState::Running)
        {
            return row.Run->Progress();
        }

        const bool hasOutputs = row.State == cc::NodeState::Recorded || row.State == cc::NodeState::Succeeded;

        return hasOutputs ? 1.0f : 0.0f;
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
}
