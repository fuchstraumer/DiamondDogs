implementing PlanetLab;
__include Core.Bindings;
__include Core.SubgroupOps;
__include Core.Types;
__include Core.HEALPix;

static const uint LiveGroupSize = 256u;
static const uint CellsPerThread = 4u;
static const uint CellsPerGroup = LiveGroupSize * CellsPerThread;
// NearestFrontPointCS and UpliftCS run 64 threads to a group on the list
static const uint ListGroupSize = 64u;

groupshared uint GroupLive;
groupshared uint GroupContinental;
groupshared int GroupPosition[3];
groupshared uint GroupCursor;
groupshared uint GroupBase;
groupshared uint GroupSpread;

struct LiveGroup
{
    uint Plate;
    uint FirstCell;
};

LiveGroup FindLiveGroup(uint group)
{
    const uint groupsPerPlate = (Globals.StepFrame.PointCount + CellsPerGroup - 1u) / CellsPerGroup;
    LiveGroup result;
    result.Plate = DivideByUniform(group, groupsPerPlate);
    result.FirstCell = (group - result.Plate * groupsPerPlate) * CellsPerGroup;
    return result;
}

uint LoadPacked4Flags(uint plate, uint cellBase)
{
    if ((Globals.StepFrame.PointCount & 3u) == 0u)
    {
        if (cellBase >= Globals.StepFrame.PointCount)
        {
            return 0u;
        }

        const uint addrBase = PlateCellReadAddress(plate, cellBase, Globals.StepFrame.PointCount);
        return (addrBase == NoCell) ? 0u : CrustFlagsPackedIn.Load(addrBase >> 2u);
    }

    uint packed4 = 0u;
    [unroll(CellsPerThread)]
    for (uint step = 0u; step < CellsPerThread; ++step)
    {
        const uint cellIndex = cellBase + step;
        if (cellIndex >= Globals.StepFrame.PointCount)
        {
            break;
        }

        const uint addr = PlateCellReadAddress(plate, cellIndex, Globals.StepFrame.PointCount);
        if (addr == NoCell)
        {
            continue;
        }
        const uint byteVal = (CrustFlagsPackedIn.Load(addr >> 2u) >> ((addr & 3u) * 8u)) & 0x3u;
        packed4 |= byteVal << (step * 8u);
    }

    return packed4;
}

// One thread evaluates the cull and the group waits at a barrier: tried on 12-02 with every thread evaluating it
// (no barrier), and both passes got ~30 us slower, because the test (HealpixPixToVec, sincos, two loads) costs more
// on 256 threads than the wait does.
groupshared uint GroupCulled;

// True when all 16 sparse 8x8 tiles (1024 cells) in this live group are unmapped in TilePageTableIn.
// Must be called uniformly by all 256 threads in the group; uses GroupCulled as scratch.
internal bool IsLiveGroupUnmapped(in LiveGroup liveGroup, in uint lane)
{
    if (lane == 0u)
    {
        GroupCulled = 1u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < (CellsPerGroup >> TileCellShift))
    {
        const uint tileFirstCell = liveGroup.FirstCell + (lane << TileCellShift);
        if (tileFirstCell < Globals.StepFrame.PointCount)
        {
            const uint entry = TilePageEntry(liveGroup.Plate, tileFirstCell, Globals.StepFrame.PointCount);
            if (TilePageTableIn.Load(entry) != NoTile)
            {
                InterlockedMin(GroupCulled, 0u);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    return GroupCulled != 0u;
}

[shader("compute")][numthreads(256,1,1)]
void CountLiveCellsCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const LiveGroup liveGroup = FindLiveGroup(groupID.x);
    if (IsLiveGroupUnmapped(liveGroup, laneInGroup.x))
    {
        if (laneInGroup.x == 0u)
        {
            LiveGroupCounts.Store(groupID.x, 0u);
        }
        return;
    }

    if (laneInGroup.x == 0u)
    {
        GroupLive = 0u;
        GroupContinental = 0u;
        GroupPosition[0] = 0;
        GroupPosition[1] = 0;
        GroupPosition[2] = 0;
    }

    GroupMemoryBarrierWithGroupSync();

    uint live = 0u;
    uint continental = 0u;
    int3 position = int3(0, 0, 0);

    if (CRUST_FLAG_BYTES)
    {
        const uint cellBase = liveGroup.FirstCell + laneInGroup.x * CellsPerThread;
        const uint packed4 = LoadPacked4Flags(liveGroup.Plate, cellBase);
        if ((packed4 & 0x01010101u) != 0u)
        {
            [unroll(CellsPerThread)]
            for (uint step = 0u; step < CellsPerThread; ++step)
            {
                const uint stepFlags = (packed4 >> (step * 8u)) & 0x3u;
                if ((stepFlags & 0x1u) == 0u)
                {
                    continue;
                }

                live += 1u;
                continental += (stepFlags & 0x2u) != 0u ? 1u : 0u;
                const float3 latticePoint = HealpixPixToVec(uint(cellBase + step), Globals.StepFrame.HealpixOrder);
                position += int3(round(latticePoint * PositionSumScale));
            }
        }
    }
    else
    {
        // stores live mask and continental mask for cells this thread reads
        // liveMask[step][0] = live, liveMask[step][1] = continental
        uint liveMask = 0u;
        [unroll(CellsPerThread)]
        for (uint step = 0u; step < CellsPerThread; ++step)
        {
            const uint cellIndex = liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x;
            if (cellIndex >= Globals.StepFrame.PointCount)
            {
                break;
            }

            const uint cellAddress = PlateCellReadAddress(liveGroup.Plate, cellIndex, Globals.StepFrame.PointCount);
            const CrustFlagBits crustFlags = LoadCrustFlagsIn(cellAddress);
            liveMask |= (crustFlags.Bits & 0x3u) << (step * 2u);
        }

        const uint anyLiveMask = 0x55u;
        if ((liveMask & anyLiveMask) != 0u)
        {
            [unroll(CellsPerThread)]
            for (uint step = 0u; step < CellsPerThread; ++step)
            {
                const uint cellIndex = liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x;
                if (cellIndex >= Globals.StepFrame.PointCount)
                {
                    break;
                }

                const uint stepMask = (liveMask >> (step * 2u)) & 0x3u;
                if ((stepMask & 0x1u) == 0u)
                {
                    continue;
                }

                live += 1u;
                continental += (stepMask & 0x2u) != 0u ? 1u : 0u;
                const float3 latticePoint = HealpixPixToVec(uint(cellIndex), Globals.StepFrame.HealpixOrder);
                position += int3(round(latticePoint * PositionSumScale));
            }
        }
    }

    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveLive = WaveActiveSum(live);
        const uint waveContinental = WaveActiveSum(continental);
        const int3 wavePosition = WaveActiveSum(position);

        if (WaveIsFirstLane() && waveLive > 0u)
        {
            InterlockedAdd(GroupLive, waveLive);
            InterlockedAdd(GroupContinental, waveContinental);
            InterlockedAdd(GroupPosition[0], wavePosition.x);
            InterlockedAdd(GroupPosition[1], wavePosition.y);
            InterlockedAdd(GroupPosition[2], wavePosition.z);
        }
    }
    else if (live > 0u)
    {
        InterlockedAdd(GroupLive, live);
        InterlockedAdd(GroupContinental, continental);
        InterlockedAdd(GroupPosition[0], position.x);
        InterlockedAdd(GroupPosition[1], position.y);
        InterlockedAdd(GroupPosition[2], position.z);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u)
    {
        LiveGroupCounts.Store(groupID.x, GroupLive);
        if (GroupLive > 0u)
        {
            PlateStats.Add(liveGroup.Plate * PlateStatStepStride + PlateStatContinentalCount, int(GroupContinental));
            const int4 plateCounters = int4(GroupPosition[0], GroupPosition[1], GroupPosition[2], GroupLive);
            AddPlateCounters(liveGroup.Plate, plateCounters);
        }
    }
}

[shader("compute")][numthreads(32,1,1)]
void OffsetLiveCellsCS(uint3 threadID : SV_DispatchThreadID)
{
    // this runs one dispatch, the dispatch thread is the lane ID
    const uint plate = threadID.x;
    // non-active threads here just won't do any work
    const bool isActive = plate < Globals.StepFrame.PlateCount;

    const int4 plateCounters = isActive ? LoadPlateCountersIn(plate) : 0.xxxx;
    const uint count = isActive ? uint(plateCounters.w) : 0u;
    const uint waveOffset = Group32PrefixSum(plate, count);
    const uint total = Group32ReduceSum(plate, count);

    if (isActive)
    {
        LiveCell.Store(plate, waveOffset);
        PlateCapSpread.Store(plate, 0u);
        if (count == 0u)
        {
            StorePlateCapCenter(plate, float4(0.0f, 0.0f, 0.0f, PlateCapEmpty));
        }
        else
        {
            const float3 positionSum = LoadPlatePositionSumIn(plate);
            const float posLength = length(positionSum);
            if (posLength < 1.0e-3f * PositionSumScale * float(count))
            {
                StorePlateCapCenter(plate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
            }
            else
            {
                StorePlateCapCenter(plate, float4(positionSum / posLength.xxx, PlateCapValid));
            }
        }
    }

    if (plate == 0u)
    {
        LiveCell.Store(Globals.StepFrame.PlateCount, total);
        LiveDispatch.Store(0u, (total + ListGroupSize - 1u) / ListGroupSize);
        LiveDispatch.Store(1u, 1u);
        LiveDispatch.Store(2u, 1u);
        // 2048-cell groups for PassiveMarginsCS, reading arguments starting at byte offset 12
        LiveDispatch.Store(3u, (total + 2047u) / 2048u);
        LiveDispatch.Store(4u, 1u);
        LiveDispatch.Store(5u, 1u);
    }

}

[shader("compute")][numthreads(256,1,1)]
void ScatterLiveCellsCS(uint3 groupID : SV_GroupID, uint3 laneInGroup : SV_GroupThreadID)
{
    const uint groupLive = LiveGroupCounts.Load(groupID.x);
    if (groupLive == 0u)
    {
        return;
    }

    const LiveGroup liveGroup = FindLiveGroup(groupID.x);

    if (laneInGroup.x == 0u)
    {
        GroupCursor = 0u;
        GroupSpread = 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    uint live = 0u;
    uint liveMask = 0u;
    if (CRUST_FLAG_BYTES)
    {
        const uint cellBase = liveGroup.FirstCell + laneInGroup.x * CellsPerThread;
        const uint aliveBits = LoadPacked4Flags(liveGroup.Plate, cellBase) & 0x01010101u;
        live = countbits(aliveBits);
        liveMask = aliveBits;
    }
    else
    {
        [unroll(CellsPerThread)]
        for (uint step = 0u; step < CellsPerThread; ++step)
        {
            const uint cellIndex = liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x;
            if (cellIndex >= Globals.StepFrame.PointCount)
            {
                break;
            }

            const uint cellAddress = PlateCellReadAddress(liveGroup.Plate, cellIndex, Globals.StepFrame.PointCount);
            const CrustFlagBits crustFlags = LoadCrustFlagsIn(cellAddress);
            if (crustFlags.IsAlive())
            {
                live += 1u;
                liveMask |= (1u << step);
            }
        }
    }

    uint laneOffset = 0u;
    uint waveOffset = 0u;
    if (SUBGROUP_CAP >= 1u)
    {
        laneOffset = WavePrefixSum(live);
        const uint waveTotal = WaveActiveSum(live);
        // will set this for the offset *for each wave*, since `laneOffset` is the current
        // threads offset within the wave (relative to 0: waveoffset makes it relative to data)
        if (WaveIsFirstLane() && waveTotal > 0u)
        {
            InterlockedAdd(GroupCursor, waveTotal, waveOffset);
        }

        waveOffset = WaveReadLaneFirst(waveOffset);
    }
    else if (live > 0u)
    {
        InterlockedAdd(GroupCursor, live, waveOffset);
    }

    GroupMemoryBarrierWithGroupSync();

    // skip all the atomics/loads/barriers if the group is empty
    if (GroupCursor == 0u)
    {
        return;
    }

    // unfortunately need to barrier again so we can set GroupBase to finish this up
    if (laneInGroup.x == 0u)
    {
        GroupBase = LiveCell.Load(liveGroup.Plate) + uint(PlateStats.Add(liveGroup.Plate * PlateStatStepStride + PlateStatLiveCursor, int(GroupCursor)));
    }

    // last barrier!
    GroupMemoryBarrierWithGroupSync();

    // get the final index for this thread
    uint resultIdx = GroupBase + waveOffset + laneOffset;
    const float4 plateCap = LoadPlateCapCenter(liveGroup.Plate);
    float spread = 0.0f;

    if (liveMask != 0u)
    {
        const uint cellBase = liveGroup.FirstCell + laneInGroup.x * CellsPerThread;
        [unroll(CellsPerThread)]
        for (uint step = 0u; step < CellsPerThread; ++step)
        {
            const bool isAlive = CRUST_FLAG_BYTES
                ? ((liveMask & (1u << (step * 8u))) != 0u)
                : ((liveMask & (1u << step)) != 0u);
            if (isAlive)
            {
                const uint cellIndex = CRUST_FLAG_BYTES
                    ? (cellBase + step)
                    : (liveGroup.FirstCell + step * LiveGroupSize + laneInGroup.x);
                const uint flattenedIndex = PlateCellIndex(liveGroup.Plate, cellIndex, Globals.StepFrame.PointCount);
                LiveCell.Store(LiveOffsetHeaderWords + resultIdx, flattenedIndex);
                resultIdx += 1u;

                const float3 latticePoint = HealpixPixToVec(uint(cellIndex), Globals.StepFrame.HealpixOrder);
                spread = max(spread, 1.0f - dot(latticePoint, plateCap.xyz));
            }
        }
    }

    const uint spreadUint = asuint(spread);
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSpread = WaveActiveMax(spreadUint);
        if (WaveIsFirstLane())
        {
            InterlockedMax(GroupSpread, waveSpread);
        }
    }
    else if (spreadUint != 0u)
    {
        InterlockedMax(GroupSpread, spreadUint);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneInGroup.x == 0u && plateCap.w == PlateCapValid)
    {
        PlateCapSpread.Max(liveGroup.Plate, GroupSpread);
    }

}