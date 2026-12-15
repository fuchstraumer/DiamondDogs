#include "PlanQueues.hpp"
#include "CompiledGraph.hpp"
#include "FramePlan.hpp"
#include "PassStatements.hpp"
#include "compile/CompiledData.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>

// The rules (the plan is in the Loom README, "Async compute"):
//  - Each lane keeps one open segment. Work goes into the open segment of its lane.
//  - A use on lane L waits for the other lane O when O wrote the entry last, or when the use writes and O read it since.
//    The wait closes O's segment that holds that access, and L starts a new segment that waits for its value. A wait
//    therefore always points at a segment that is already closed: no submit order can deadlock.
//  - A barrier goes to each lane that uses its copy in the next level. A layout change goes to one lane only (the lane
//    of the copy's first use in the level, in run order), and counts as a write there: when the other lane also uses
//    the copy in that level, the other lane waits for it.
//  - The frame-start work (LoomFrame, poison fills, clears) and the frame-end batch are on the graphics lane.
namespace loom
{

namespace
{

    constexpr uint8_t k_GraphicsBit = 1u;
    constexpr uint8_t k_ComputeBit = 2u;

    size_t LaneIndex(QueueLane lane)
    {
        return static_cast<size_t>(lane);
    }

    QueueLane OtherLane(QueueLane lane)
    {
        return lane == QueueLane::Graphics ? QueueLane::Compute : QueueLane::Graphics;
    }

    uint8_t LaneBit(QueueLane lane)
    {
        return lane == QueueLane::Graphics ? k_GraphicsBit : k_ComputeBit;
    }

    bool UsesWrite(const PassUse& use)
    {
        return use.Access == ResourceAccess::Write || use.Access == ResourceAccess::ReadWrite;
    }

    struct Planner
    {
        const CompiledData& Data;
        const QueueInputs& Inputs;
        int64_t FrameIndex{ 0 };
        QueueSyncState& State;
        FramePlan& Plan;
        int32_t FrameEntry{ -1 };       // the LoomFrame entry of State.Copies
        std::array<int32_t, k_QueueLaneCount> Open{ -1, -1 };
        std::array<bool, k_QueueLaneCount> OpenHasWork{ false, false };
        std::array<uint64_t, k_QueueLaneCount> Needed{ 0u, 0u };
    };

    int32_t EnsureOpen(Planner& planner, QueueLane lane)
    {
        const size_t index = LaneIndex(lane);

        if (planner.Open[index] >= 0)
        {
            return planner.Open[index];
        }

        const int32_t segment = static_cast<int32_t>(planner.Plan.Segments.size());
        planner.Plan.Segments.push_back(QueueSegment{ .Lane = lane, .Value = planner.State.NextValues[index], .WaitValue = 0u });
        ++planner.State.NextValues[index];
        planner.Open[index] = segment;
        planner.OpenHasWork[index] = false;

        if (planner.Plan.FirstSegments[index] < 0)
        {
            planner.Plan.FirstSegments[index] = segment;
        }

        planner.Plan.LastSegments[index] = segment;
        return segment;
    }

    // Opens the lane's segment if needed, and marks that it holds work. Returns its index.
    int32_t PlaceWork(Planner& planner, QueueLane lane)
    {
        const int32_t segment = EnsureOpen(planner, lane);
        planner.OpenHasWork[LaneIndex(lane)] = true;
        return segment;
    }

    uint64_t ValueOf(const Planner& planner, int32_t segment)
    {
        return planner.Plan.Segments[segment].Value;
    }

    // What a use on `lane` must wait for on the other lane
    void Need(Planner& planner, QueueLane lane, int32_t entry, bool writes)
    {
        const CopyQueueSync& sync = planner.State.Copies[entry];
        const QueueLane other = OtherLane(lane);
        uint64_t& needed = planner.Needed[LaneIndex(lane)];

        if (sync.WriteValue > 0u && sync.WriteLane == other)
        {
            needed = std::max(needed, sync.WriteValue);
        }

        if (writes)
        {
            needed = std::max(needed, sync.ReadValues[LaneIndex(other)]);
        }
    }

    // Closes each producer segment that a need points at, then starts each waiting lane on a new segment
    void ApplyWaits(Planner& planner)
    {
        for (const QueueLane lane : { QueueLane::Graphics, QueueLane::Compute })
        {
            const uint64_t needed = planner.Needed[LaneIndex(lane)];
            const size_t other = LaneIndex(OtherLane(lane));
            const int32_t producer = planner.Open[other];

            if (needed > 0u && producer >= 0 && ValueOf(planner, producer) <= needed)
            {
                planner.Open[other] = -1;
            }

        }

        for (const QueueLane lane : { QueueLane::Graphics, QueueLane::Compute })
        {
            const size_t index = LaneIndex(lane);
            const uint64_t needed = planner.Needed[index];

            if (needed == 0u)
            {
                continue;
            }

            if (planner.Open[index] >= 0 && planner.OpenHasWork[index])
            {
                planner.Open[index] = -1;
            }

            const int32_t segment = EnsureOpen(planner, lane);
            QueueSegment& waiting = planner.Plan.Segments[segment];
            waiting.WaitValue = std::max(waiting.WaitValue, needed);
            planner.Needed[index] = 0u;
        }
    }

    void RecordWrite(Planner& planner, int32_t entry, QueueLane lane, uint64_t value)
    {
        planner.State.Copies[entry] = CopyQueueSync{ .WriteLane = lane, .WriteValue = value, .ReadValues = { 0u, 0u } };
    }

    void RecordRead(Planner& planner, int32_t entry, QueueLane lane, uint64_t value)
    {
        uint64_t& read = planner.State.Copies[entry].ReadValues[LaneIndex(lane)];
        read = std::max(read, value);
    }

    QueueLane LaneOfRun(const Planner& planner, int32_t run)
    {
        return planner.Inputs.PassLanes[planner.Plan.Runs[run]];
    }

    bool ReadsFrameConstants(const Planner& planner, int32_t run)
    {
        return planner.FrameEntry >= 0 && planner.Inputs.ReadsFrameConstants[planner.Plan.Runs[run]] != 0u;
    }

    // A batch whose barriers all go to the graphics lane (the clears batch and the frame-end batch). Each barrier
    // counts as a write of its copy.
    void PlaceGraphicsBatch(Planner& planner, const BarrierBatch& batch)
    {
        for (int32_t barrier = batch.FirstBarrier; barrier < batch.FirstBarrier + batch.Count; ++barrier)
        {
            Need(planner, QueueLane::Graphics, planner.Plan.Barriers[barrier].Resource, true);
        }

        ApplyWaits(planner);
        const int32_t segment = PlaceWork(planner, QueueLane::Graphics);

        for (int32_t barrier = batch.FirstBarrier; barrier < batch.FirstBarrier + batch.Count; ++barrier)
        {
            planner.Plan.BarrierSegments[barrier][LaneIndex(QueueLane::Graphics)] = segment;
            RecordWrite(planner, planner.Plan.Barriers[barrier].Resource, QueueLane::Graphics, ValueOf(planner, segment));
        }

    }

    // LoomFrame's update, the poison fills and the clears: graphics work before every run
    void PlaceFrameStart(Planner& planner, const BarrierBatch* clears)
    {
        if (planner.FrameEntry >= 0)
        {
            Need(planner, QueueLane::Graphics, planner.FrameEntry, true);
        }

        for (const int32_t copy : planner.Inputs.FrameStartWrites)
        {
            Need(planner, QueueLane::Graphics, copy, true);
        }

        ApplyWaits(planner);

        // The graphics lane always opens first: the acquires and the outside waits go in its first segment. It holds
        // work only when the frame-start work exists; otherwise its first wait can still go into it.
        const int32_t segment = EnsureOpen(planner, QueueLane::Graphics);
        const uint64_t value = ValueOf(planner, segment);

        if (planner.FrameEntry >= 0 || !planner.Inputs.FrameStartWrites.empty())
        {
            planner.OpenHasWork[LaneIndex(QueueLane::Graphics)] = true;
        }

        if (planner.FrameEntry >= 0)
        {
            RecordWrite(planner, planner.FrameEntry, QueueLane::Graphics, value);
        }

        for (const int32_t copy : planner.Inputs.FrameStartWrites)
        {
            RecordWrite(planner, copy, QueueLane::Graphics, value);
        }

        if (clears != nullptr)
        {
            PlaceGraphicsBatch(planner, *clears);
        }
    }

    // LevelLanes and LevelFirstLane for the entries that the runs [first, last) use. Returns nothing; the caller
    // resets them with ResetLevelLanes.
    void MarkLevelLanes(Planner& planner, int32_t first, int32_t last)
    {
        const CompiledData& data = planner.Data;

        const auto mark = [&planner](int32_t entry, QueueLane lane)
        {
            planner.Plan.LevelLanes[entry] |= LaneBit(lane);

            if (planner.Plan.LevelFirstLane[entry] < 0)
            {
                planner.Plan.LevelFirstLane[entry] = static_cast<int8_t>(lane);
            }
        };

        for (int32_t run = first; run < last; ++run)
        {
            const CompiledPass& pass = data.Passes[planner.Plan.Runs[run]];
            const QueueLane lane = LaneOfRun(planner, run);

            for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
            {
                const PassUse& use = data.Uses[useIndex];
                mark(CopyOf(data, use.Resource, planner.FrameIndex, use.Previous), lane);
            }

            if (ReadsFrameConstants(planner, run))
            {
                mark(planner.FrameEntry, lane);
            }
        }
    }

    void ResetLevelLanes(Planner& planner, int32_t first, int32_t last)
    {
        const CompiledData& data = planner.Data;

        for (int32_t run = first; run < last; ++run)
        {
            const CompiledPass& pass = data.Passes[planner.Plan.Runs[run]];

            for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
            {
                const PassUse& use = data.Uses[useIndex];
                const int32_t copy = CopyOf(data, use.Resource, planner.FrameIndex, use.Previous);
                planner.Plan.LevelLanes[copy] = 0u;
                planner.Plan.LevelFirstLane[copy] = -1;
            }

        }

        if (planner.FrameEntry >= 0)
        {
            planner.Plan.LevelLanes[planner.FrameEntry] = 0u;
            planner.Plan.LevelFirstLane[planner.FrameEntry] = -1;
        }
    }

    // The lanes that record one barrier of a level batch
    uint8_t LanesOfBarrier(const Planner& planner, const PlannedBarrier& barrier)
    {
        const uint8_t used = planner.Plan.LevelLanes[barrier.Resource];
        const int8_t firstLane = planner.Plan.LevelFirstLane[barrier.Resource];

        if (used == 0u)
        {
            return k_GraphicsBit;
        }

        // one lane changes the layout (or takes aliased memory over): the first that uses the copy
        if (barrier.ChangesLayout() || barrier.Takeover)
        {
            return LaneBit(static_cast<QueueLane>(firstLane));
        }

        return used;
    }

    void PlaceLevel(Planner& planner, const BarrierBatch* batch, int32_t first, int32_t last)
    {
        const CompiledData& data = planner.Data;
        MarkLevelLanes(planner, first, last);
        const int32_t firstBarrier = batch != nullptr ? batch->FirstBarrier : 0;
        const int32_t lastBarrier = batch != nullptr ? batch->FirstBarrier + batch->Count : 0;

        // the needs of the batch and of the runs, against the state before the level
        for (int32_t barrier = firstBarrier; barrier < lastBarrier; ++barrier)
        {
            const PlannedBarrier& planned = planner.Plan.Barriers[barrier];
            const uint8_t lanes = LanesOfBarrier(planner, planned);
            planner.Plan.BarrierLanes[barrier] = lanes;

            for (const QueueLane lane : { QueueLane::Graphics, QueueLane::Compute })
            {
                if ((lanes & LaneBit(lane)) != 0u)
                {
                    Need(planner, lane, planned.Resource, planned.ChangesLayout());
                }

            }
        }

        for (int32_t run = first; run < last; ++run)
        {
            const CompiledPass& pass = data.Passes[planner.Plan.Runs[run]];
            const QueueLane lane = LaneOfRun(planner, run);

            for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
            {
                const PassUse& use = data.Uses[useIndex];
                Need(planner, lane, CopyOf(data, use.Resource, planner.FrameIndex, use.Previous), UsesWrite(use));
            }

            if (ReadsFrameConstants(planner, run))
            {
                Need(planner, lane, planner.FrameEntry, false);
            }
        }

        ApplyWaits(planner);

        // the batch, on each lane that records part of it
        for (int32_t barrier = firstBarrier; barrier < lastBarrier; ++barrier)
        {
            const PlannedBarrier& planned = planner.Plan.Barriers[barrier];

            for (const QueueLane lane : { QueueLane::Graphics, QueueLane::Compute })
            {
                if ((planner.Plan.BarrierLanes[barrier] & LaneBit(lane)) == 0u)
                {
                    continue;
                }

                const int32_t segment = PlaceWork(planner, lane);
                planner.Plan.BarrierSegments[barrier][LaneIndex(lane)] = segment;

                if (planned.ChangesLayout())
                {
                    RecordWrite(planner, planned.Resource, lane, ValueOf(planner, segment));
                }
            }
        }

        // a layout change that the other lane's runs in this level also need: that lane waits for it
        for (int32_t barrier = firstBarrier; barrier < lastBarrier; ++barrier)
        {
            const PlannedBarrier& planned = planner.Plan.Barriers[barrier];
            const uint8_t lanes = planner.Plan.BarrierLanes[barrier];
            const bool shared = (planner.Plan.LevelLanes[planned.Resource] & ~lanes) != 0u;

            if (!planned.ChangesLayout() || !shared)
            {
                continue;
            }

            const QueueLane changer = lanes == k_GraphicsBit ? QueueLane::Graphics : QueueLane::Compute;
            const int32_t segment = planner.Plan.BarrierSegments[barrier][LaneIndex(changer)];
            uint64_t& needed = planner.Needed[LaneIndex(OtherLane(changer))];
            needed = std::max(needed, ValueOf(planner, segment));
        }

        ApplyWaits(planner);

        for (int32_t run = first; run < last; ++run)
        {
            planner.Plan.RunSegments[run] = PlaceWork(planner, LaneOfRun(planner, run));
        }

        // the level's accesses, for the levels and Ticks after it
        for (int32_t run = first; run < last; ++run)
        {
            const CompiledPass& pass = data.Passes[planner.Plan.Runs[run]];
            const QueueLane lane = LaneOfRun(planner, run);
            const uint64_t value = ValueOf(planner, planner.Plan.RunSegments[run]);

            for (int32_t useIndex = pass.FirstUse; useIndex < pass.FirstUse + pass.UseCount; ++useIndex)
            {
                const PassUse& use = data.Uses[useIndex];
                const int32_t copy = CopyOf(data, use.Resource, planner.FrameIndex, use.Previous);

                if (UsesWrite(use))
                {
                    RecordWrite(planner, copy, lane, value);
                    continue;
                }

                RecordRead(planner, copy, lane, value);
            }

            if (ReadsFrameConstants(planner, run))
            {
                RecordRead(planner, planner.FrameEntry, lane, value);
            }
        }

        ResetLevelLanes(planner, first, last);
    }

}

    void PrepareQueueSync(const CompiledGraph& compiled, QueueSyncState& state, FramePlan& plan)
    {
        const CompiledData& data = compiled.Data();
        const size_t entries = data.CopyRows.size() + 1u;
        state.Copies.assign(entries, CopyQueueSync{});
        plan.LevelLanes.assign(entries, uint8_t{ 0u });
        plan.LevelFirstLane.assign(entries, int8_t{ -1 });
        plan.Segments.reserve(static_cast<size_t>(compiled.PassCount()) * 2u + 4u);
        plan.RunSegments.reserve(static_cast<size_t>(compiled.PassCount()));
    }

    void PlanQueues(const CompiledGraph& compiled, const QueueInputs& inputs, int64_t frame_index, QueueSyncState& state,
                    FramePlan& plan)
    {
        const CompiledData& data = compiled.Data();
        plan.Segments.clear();
        plan.RunSegments.assign(plan.Runs.size(), -1);
        plan.BarrierSegments.assign(plan.Barriers.size(), std::array<int32_t, k_QueueLaneCount>{ -1, -1 });
        plan.BarrierLanes.assign(plan.Barriers.size(), uint8_t{ 0u });
        plan.FirstSegments = { -1, -1 };
        plan.LastSegments = { -1, -1 };

        Planner planner
        {
            .Data = data,
            .Inputs = inputs,
            .FrameIndex = frame_index,
            .State = state,
            .Plan = plan,
            .FrameEntry = inputs.WritesFrameConstants ? static_cast<int32_t>(data.CopyRows.size()) : -1,
        };

        size_t batch = 0u;
        const BarrierBatch* clears = nullptr;

        if (!plan.Batches.empty() && plan.Batches.front().BeforeRun == k_BeforeClears)
        {
            clears = &plan.Batches.front();
            ++batch;
        }

        PlaceFrameStart(planner, clears);

        const int32_t runCount = static_cast<int32_t>(plan.Runs.size());
        int32_t levelStart = 0;

        while (levelStart < runCount)
        {
            const int32_t level = data.Ordered.Levels[plan.Runs[levelStart]];
            int32_t levelEnd = levelStart;

            while (levelEnd < runCount && data.Ordered.Levels[plan.Runs[levelEnd]] == level)
            {
                ++levelEnd;
            }

            const BarrierBatch* levelBatch = nullptr;

            if (batch < plan.Batches.size() && plan.Batches[batch].BeforeRun == levelStart)
            {
                levelBatch = &plan.Batches[batch];
                ++batch;
            }

            PlaceLevel(planner, levelBatch, levelStart, levelEnd);
            levelStart = levelEnd;
        }

        if (batch < plan.Batches.size() && plan.Batches[batch].BeforeRun == k_AfterRuns)
        {
            PlaceGraphicsBatch(planner, plan.Batches[batch]);
        }
    }

}
