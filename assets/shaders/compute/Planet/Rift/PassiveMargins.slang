implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;

// Plate rifting: a plate splits in two along an irregular line that cuts its continent, and the halves move apart.
// Reference: tectonics.Rift and tectonics.AddPlate (PlanetLab). The GPU cannot grow its plate arrays, so the new half
// takes a free slot: a plate with no live cells. The host reserves spare slots up to the 32-plate limit, and plates
// that lose all their crust free their slots again. With no free slot, no plate rifts.
//
// Three dispatches, after ApplyMantlePlumesCS and before MovePlatesAndClearCountersCS:
//   DecideRiftCS               one wave: incubation clocks, the rift choice, the new poles, rotations and rift push.
//   SplitPlateCS               indirect: moves the cells on one side of the cut line to the free slot.
//   RefreshOwnersAfterRiftCS   indirect: points that showed a moved cell now show the new plate.

internal static const uint RiftGroupSize = 32u;

internal static const uint RiftJobActive = 0u;
internal static const uint RiftJobSource = 1u;
internal static const uint RiftJobTarget = 2u;
internal static const uint RiftJobSeed = 3u;
internal static const uint RiftJobFirst = 4u;   // 3 words: cut plane normal (continental) or continent centroid (collapse)
internal static const uint RiftJobSecond = 7u;  // 3 words: unused (continental) or old-ocean centroid (collapse)
internal static const uint RiftJobOutcome = 10u; // telemetry outcome code (RiftOutcome*)
internal static const uint RiftJobMode = 11u;   // 0 = continental rift, 1 = passive-margin collapse
internal static const uint RiftJobDispatchBase = 12u; // 3 words: indirect dispatch {groupCountX, 1, 1}
internal static const uint NoPlate = 0xffffffffu;

internal static const uint RiftModeContinental = 0u;
internal static const uint RiftModePassiveCollapse = 1u;

internal static const uint RiftOutcomeNone = 0u;
internal static const uint RiftOutcomeCompleted = 1u;
internal static const uint RiftOutcomeNoFreeSlot = 2u;
internal static const uint RiftOutcomeNotWarm = 3u;
internal static const uint RiftOutcomeTooSmall = 4u;
internal static const uint RiftOutcomePickFailed = 5u;
internal static const uint RiftOutcomeTrialSkipped = 6u;
internal static const uint RiftOutcomePassiveCollapse = 7u;

internal static const float PassiveMarginScale = 1024.0f;
// PassiveMarginStats: 18 low words for each plate in [0, 576), then their high words at offset + 576, so that
// each position, covariance, and coast-axis sum is a 64-bit integer (a 32-bit sum overflows above ~2.1M cells).
// Per-plate layout: [0..2]=contSum.xyz, [3]=contCount, [4..6]=oldOceanSum.xyz, [7]=oldOceanCount,
// [8..10]=coastAxisSum.xyz (unit p x q from old-ocean cell p to continental neighbor q), [11]=coastEdgeCount,
// [12..14]=contSqSum.(xx,yy,zz), [15..17]=contCrossSum.(xy,xz,yz).
// now made into index constants here so we don't mix them up and the name makes the correspondence to the layout explicit
internal static const uint PassiveMarginContSumX = 0u;
internal static const uint PassiveMarginContSumY = 1u;
internal static const uint PassiveMarginContSumZ = 2u;
internal static const uint PassiveMarginContCount = 3u;
internal static const uint PassiveMarginOldOceanSumX = 4u;
internal static const uint PassiveMarginOldOceanSumY = 5u;
internal static const uint PassiveMarginOldOceanSumZ = 6u;
internal static const uint PassiveMarginOldOceanCount = 7u;
internal static const uint PassiveMarginCoastAxisSumX = 8u;
internal static const uint PassiveMarginCoastAxisSumY = 9u;
internal static const uint PassiveMarginCoastAxisSumZ = 10u;
internal static const uint PassiveMarginCoastEdgeCount = 11u;
internal static const uint PassiveMarginContSqSumXX = 12u;
internal static const uint PassiveMarginContSqSumYY = 13u;
internal static const uint PassiveMarginContSqSumZZ = 14u;
internal static const uint PassiveMarginContCrossSumXY = 15u;
internal static const uint PassiveMarginContCrossSumXZ = 16u;
internal static const uint PassiveMarginContCrossSumYZ = 17u;
internal static const uint PassiveMarginStride = 18u;

internal static const uint PassiveMarginHighBase = 576u;
internal static const uint PassiveMarginWords = 1152u;

internal uint PassiveMarginStatsBase()
{
    return Globals.StepFrame.PlateCount * PlateStatStepStride;
}

internal uint PlateRiftStateBase()
{
    return PassiveMarginStatsBase() + PassiveMarginStatsWords;
}

internal uint RiftHash(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    value ^= value >> 16u;
    return value;
}

internal float RiftHash01(uint value)
{
    return float(RiftHash(value) & 0x00ffffffu) / 16777216.0f;
}

internal float3 RiftRandomUnit(uint seed)
{
    const float z = RiftHash01(seed) * 2.0f - 1.0f;
    const float angle = RiftHash01(seed ^ 0x68e31da4u) * 6.2831853f;
    const float radius = sqrt(max(1.0f - z * z, 0.0f));
    return float3(radius * cos(angle), radius * sin(angle), z);
}

// tectonics: crust.WaveNoise, a sum of 8 plane waves with random directions and frequencies in [3, 10]
internal float RiftWaveNoise(in float3 direction, uint seed)
{
    float total = 0.0f;

    for (uint wave = 0u; wave < 8u; ++wave)
    {
        const uint waveSeed = RiftHash(seed + wave * 0x9e3779b9u);
        const float frequency = lerp(3.0f, 10.0f, RiftHash01(waveSeed ^ 0x2545f491u));
        const float phase = RiftHash01(waveSeed ^ 0x165667b1u) * 6.2831853f;
        total += sin(dot(direction, RiftRandomUnit(waveSeed) * frequency) + phase);
    }

    // divide by sqrt(0.5 * waveCount), as WaveNoise does
    return total * 0.5f;
}

internal float3 LoadRiftVector(uint slot)
{
    return float3(asfloat(RiftJobIn.Load(slot)), asfloat(RiftJobIn.Load(slot + 1u)), asfloat(RiftJobIn.Load(slot + 2u)));
}

internal void StoreRiftVector(uint slot, float3 value)
{
    RiftJob.Store(slot, asuint(value.x));
    RiftJob.Store(slot + 1u, asuint(value.y));
    RiftJob.Store(slot + 2u, asuint(value.z));
}

internal void ClearRiftJob(uint outcome)
{
    RiftJob.Store(RiftJobActive, 0u);
    RiftJob.Store(RiftJobOutcome, outcome);
    RiftJob.Store(RiftJobMode, RiftModeContinental);
    RiftJob.Store(RiftJobDispatchBase + 0u, 0u);
    RiftJob.Store(RiftJobDispatchBase + 1u, 1u);
    RiftJob.Store(RiftJobDispatchBase + 2u, 1u);
}

// Clears the 1152-word PassiveMarginStats slice inside PlateStats (low and high words) before ScanPassiveMarginsCS.
[shader("compute")]
[numthreads(64, 1, 1)]
void ClearPassiveMarginsCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint marginBase = PassiveMarginStatsBase();

    for (uint word = threadId.x; word < PassiveMarginWords; word += 64u)
    {
        PlateStats.Store(marginBase + word, 0);
    }
}

internal void AddPassiveMarginSum(uint index, int value)
{
    const uint marginBase = PassiveMarginStatsBase();
    AddWideSum(PlateStats, marginBase + index, PlateStats, marginBase + PassiveMarginHighBase + index, value);
}

internal float LoadPassiveMarginSumFromStats(uint index)
{
    const uint marginBase = PassiveMarginStatsBase();
    return WideSumToFloat(PlateStats.Load(marginBase + index),
                          PlateStats.Load(marginBase + PassiveMarginHighBase + index));
}


internal struct AccumulateMarginCellInputState
{
    uint flat;
    uint plate;
    uint cell;
};

internal struct AccumulateMarginCellOutputState
{
    int3 continentPos;
    int continentCount;
    int3 continentSq;
    int3 continentCross;
    int3 oldOceanPos;
    int oldOceanCount;
    int3 coastAxis;
    int coastEdges;
};

internal static const uint PassiveMarginGroupSize = 256u;
internal static const uint PassiveMarginCellsPerThread = 8u;
// have each group process 2056 cells
internal static const uint PassiveMarginChunkCells = PassiveMarginGroupSize * PassiveMarginCellsPerThread;
groupshared uint SharedGroupPlate;
groupshared int SharedMarginSums[PassiveMarginStride]; // works for any wave size, tweak on original suggested plans w Neon

internal AccumulateMarginCellOutputState WaveSumMarginOutput(in AccumulateMarginCellOutputState accum)
{
    AccumulateMarginCellOutputState sum;
    sum.continentPos = WaveActiveSum(accum.continentPos);
    sum.continentCount = WaveActiveSum(accum.continentCount);
    sum.continentSq = WaveActiveSum(accum.continentSq);
    sum.continentCross = WaveActiveSum(accum.continentCross);
    sum.oldOceanPos = WaveActiveSum(accum.oldOceanPos);
    sum.oldOceanCount = WaveActiveSum(accum.oldOceanCount);
    sum.coastAxis = WaveActiveSum(accum.coastAxis);
    sum.coastEdges = WaveActiveSum(accum.coastEdges);
    return sum;
}

internal void FlushPassiveMarginStats(uint plate, in AccumulateMarginCellOutputState stats)
{
    const uint base = plate * PassiveMarginStride;

    if (stats.continentCount > 0)
    {
        AddPassiveMarginSum(base + PassiveMarginContSumX, stats.continentPos.x);
        AddPassiveMarginSum(base + PassiveMarginContSumY, stats.continentPos.y);
        AddPassiveMarginSum(base + PassiveMarginContSumZ, stats.continentPos.z);
        PlateStats.Add(PassiveMarginStatsBase() + base + PassiveMarginContCount, stats.continentCount);
        AddPassiveMarginSum(base + PassiveMarginContSqSumXX, stats.continentSq.x);
        AddPassiveMarginSum(base + PassiveMarginContSqSumYY, stats.continentSq.y);
        AddPassiveMarginSum(base + PassiveMarginContSqSumZZ, stats.continentSq.z);
        AddPassiveMarginSum(base + PassiveMarginContCrossSumXY, stats.continentCross.x);
        AddPassiveMarginSum(base + PassiveMarginContCrossSumXZ, stats.continentCross.y);
        AddPassiveMarginSum(base + PassiveMarginContCrossSumYZ, stats.continentCross.z);
    }

    if (stats.oldOceanCount > 0)
    {
        AddPassiveMarginSum(base + PassiveMarginOldOceanSumX, stats.oldOceanPos.x);
        AddPassiveMarginSum(base + PassiveMarginOldOceanSumY, stats.oldOceanPos.y);
        AddPassiveMarginSum(base + PassiveMarginOldOceanSumZ, stats.oldOceanPos.z);
        PlateStats.Add(PassiveMarginStatsBase() + base + PassiveMarginOldOceanCount, stats.oldOceanCount);
    }

    if (stats.coastEdges > 0)
    {
        AddPassiveMarginSum(base + PassiveMarginCoastAxisSumX, stats.coastAxis.x);
        AddPassiveMarginSum(base + PassiveMarginCoastAxisSumY, stats.coastAxis.y);
        AddPassiveMarginSum(base + PassiveMarginCoastAxisSumZ, stats.coastAxis.z);
        PlateStats.Add(PassiveMarginStatsBase() + base + PassiveMarginCoastEdgeCount, stats.coastEdges);
    }
}

internal void AccumulateSharedMarginSums(in AccumulateMarginCellOutputState accum)
{
    if (SUBGROUP_CAP >= 1u)
    {
        // do wave-level accumulation of the output state
        const AccumulateMarginCellOutputState waveSum = WaveSumMarginOutput(accum);
        if (WaveIsFirstLane())
        {
            if (waveSum.continentCount > 0)
            {
                InterlockedAdd(SharedMarginSums[PassiveMarginContSumX], waveSum.continentPos.x);
                InterlockedAdd(SharedMarginSums[PassiveMarginContSumY], waveSum.continentPos.y);
                InterlockedAdd(SharedMarginSums[PassiveMarginContSumZ], waveSum.continentPos.z);
                InterlockedAdd(SharedMarginSums[PassiveMarginContCount], waveSum.continentCount);
                InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumXX], waveSum.continentSq.x);
                InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumYY], waveSum.continentSq.y);
                InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumZZ], waveSum.continentSq.z);
                InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumXY], waveSum.continentCross.x);
                InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumXZ], waveSum.continentCross.y);
                InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumYZ], waveSum.continentCross.z);
            }

            if (waveSum.oldOceanCount > 0)
            {
                InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumX], waveSum.oldOceanPos.x);
                InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumY], waveSum.oldOceanPos.y);
                InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumZ], waveSum.oldOceanPos.z);
                InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanCount], waveSum.oldOceanCount);
            }

            if (waveSum.coastEdges > 0)
            {
                InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumX], waveSum.coastAxis.x);
                InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumY], waveSum.coastAxis.y);
                InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumZ], waveSum.coastAxis.z);
                InterlockedAdd(SharedMarginSums[PassiveMarginCoastEdgeCount], waveSum.coastEdges);
            }
        }

        return;
    }

    if (accum.continentCount > 0)
    {
        InterlockedAdd(SharedMarginSums[PassiveMarginContSumX], accum.continentPos.x);
        InterlockedAdd(SharedMarginSums[PassiveMarginContSumY], accum.continentPos.y);
        InterlockedAdd(SharedMarginSums[PassiveMarginContSumZ], accum.continentPos.z);
        InterlockedAdd(SharedMarginSums[PassiveMarginContCount], accum.continentCount);
        InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumXX], accum.continentSq.x);
        InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumYY], accum.continentSq.y);
        InterlockedAdd(SharedMarginSums[PassiveMarginContSqSumZZ], accum.continentSq.z);
        InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumXY], accum.continentCross.x);
        InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumXZ], accum.continentCross.y);
        InterlockedAdd(SharedMarginSums[PassiveMarginContCrossSumYZ], accum.continentCross.z);
    }

    if (accum.oldOceanCount > 0)
    {
        InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumX], accum.oldOceanPos.x);
        InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumY], accum.oldOceanPos.y);
        InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanSumZ], accum.oldOceanPos.z);
        InterlockedAdd(SharedMarginSums[PassiveMarginOldOceanCount], accum.oldOceanCount);
    }

    if (accum.coastEdges > 0)
    {
        InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumX], accum.coastAxis.x);
        InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumY], accum.coastAxis.y);
        InterlockedAdd(SharedMarginSums[PassiveMarginCoastAxisSumZ], accum.coastAxis.z);
        InterlockedAdd(SharedMarginSums[PassiveMarginCoastEdgeCount], accum.coastEdges);
    }
}

internal void AccumulatePassiveMarginCell(AccumulateMarginCellInputState input,
                                          inout AccumulateMarginCellOutputState output)
{
    const uint cellAddress = PlateCellReadAddress(input.plate, input.cell, Globals.StepFrame.PointCount);
    const CrustFlagBits flags = LoadCrustFlagsIn(cellAddress);
    
    if (!flags.IsAlive())
    {
        return;
    }

    
    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 localPos = HealpixPixToVec(input.cell, order);
    const float initAgeMy = Globals.PlanetConfig.SubductionInitAgeMy;

    if (flags.IsContinental())
    {
        output.continentPos += int3(round(localPos * PassiveMarginScale));
        output.continentSq += int3(round(float3(localPos.x * localPos.x, localPos.y * localPos.y, localPos.z * localPos.z) * PassiveMarginScale));
        output.continentCross += int3(round(float3(localPos.x * localPos.y, localPos.x * localPos.z, localPos.y * localPos.z) * PassiveMarginScale));
        output.continentCount += 1;
    }
    else if (initAgeMy > 0.0f)
    {
        const float ageMy = Globals.StepFrame.Time - LoadCrustStateIn(cellAddress).GetBirth();

        if (ageMy >= initAgeMy)
        {
            output.oldOceanPos += int3(round(localPos * PassiveMarginScale));
            output.oldOceanCount += 1;

            uint baseFace;
            uint pixelX;
            uint pixelY;
            HealpixDecode(input.cell, order, baseFace, pixelX, pixelY);

            [unroll]
            for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
            {
                const uint dirIndex = k_CardinalNeighborIndices[cardinal];
                const int nbCell = HealpixNeighbor(baseFace,
                                                   int(pixelX),
                                                   int(pixelY),
                                                   k_NeighborDeltaX[dirIndex],
                                                   k_NeighborDeltaY[dirIndex],
                                                   order);

                if (nbCell < 0)
                {
                    continue;
                }

                const CrustFlagBits nbFlags = LoadCrustFlagsIn(PlateCellReadAddress(input.plate, uint(nbCell), Globals.StepFrame.PointCount));

                if (!nbFlags.IsAlive() || !nbFlags.IsContinental())
                {
                    continue;
                }

                const float3 nbPos = HealpixPixToVec(uint(nbCell), order);
                const float3 edgeAxis = cross(localPos, nbPos);
                const float edgeLen = length(edgeAxis);

                if (edgeLen > 1.0e-7f)
                {
                    output.coastAxis += int3(round((edgeAxis / edgeLen) * PassiveMarginScale));
                    output.coastEdges += 1;
                }
            }
        }
    }
}

// Accumulates per-plate continental centroids/second moments, old-ocean centroids, and coast-derived collapse axis
// sums over LiveCell so DecideRiftCS can cut continents across their waist and collapse coherent old passive margins.
[shader("compute")]
[numthreads(PassiveMarginGroupSize, 1, 1)]
void ScanPassiveMarginsCS(uint3 groupID : SV_GroupID, uint3 laneID : SV_GroupThreadID)
{
    if (Globals.StepFrame.RiftEnabled == 0u)
    {
        return;
    }

    const uint totalLive = LoadPlateLiveOffset(Globals.StepFrame.PlateCount);
    const uint chunkBase = groupID.x * PassiveMarginChunkCells;

    if (chunkBase >= totalLive)
    {
        return;
    }

    if (laneID.x == 0u)
    {
        const uint firstPlate = PlateOfFlatCell(LoadLiveCell(chunkBase), Globals.StepFrame.PointCount);
        const uint lastSlot = min(chunkBase + PassiveMarginChunkCells - 1u, totalLive - 1u);
        const uint lastPlate = PlateOfFlatCell(LoadLiveCell(lastSlot), Globals.StepFrame.PointCount);
        SharedGroupPlate = (firstPlate == lastPlate) ? firstPlate : NoPlate;
    }

    if (laneID.x < PassiveMarginStride)
    {
        SharedMarginSums[laneID.x] = 0;
    }

    GroupMemoryBarrierWithGroupSync();

    const uint groupPlate = SharedGroupPlate;
    // I do wonder if Slang zero-initializes in this case? UB scary...
    AccumulateMarginCellOutputState output = {};

    if (groupPlate != NoPlate)
    {
        for (uint k = 0u; k < PassiveMarginCellsPerThread; ++k)
        {
            const uint slot = chunkBase + ((k * PassiveMarginGroupSize) + laneID.x);

            if (slot < totalLive)
            {
                AccumulateMarginCellInputState input = {};
                input.flat = LoadLiveCell(slot);
                input.plate = groupPlate;
                input.cell = input.flat - input.plate * Globals.StepFrame.PointCount;
                AccumulatePassiveMarginCell(input, output);
            }

        }

        AccumulateSharedMarginSums(output);
        GroupMemoryBarrierWithGroupSync();
        if (laneID.x < PassiveMarginStride)
        {
            const int laneSum = SharedMarginSums[laneID.x];
            if (laneSum != 0)
            {
                const uint dstOffset = groupPlate * PassiveMarginStride + laneID.x;
                if (laneID.x == PassiveMarginContCount ||
                    laneID.x == PassiveMarginOldOceanCount ||
                    laneID.x == PassiveMarginCoastEdgeCount)
                {
                    // these are the counters that won't overflow, directly add to the stats
                    PlateStats.Add(PassiveMarginStatsBase() + dstOffset, laneSum);
                }
                else
                {
                    AddPassiveMarginSum(dstOffset, laneSum);
                }
            }
        }
    }
    else
    {
        const uint pointCount = Globals.StepFrame.PointCount;

        for (uint k = 0u; k < PassiveMarginCellsPerThread; ++k)
        {
            const uint slot = chunkBase + ((k * PassiveMarginGroupSize) + laneID.x);

            if (slot >= totalLive)
            {
                continue;
            }

            AccumulateMarginCellInputState input = {};
            input.flat = LoadLiveCell(slot);
            input.plate = PlateOfFlatCell(input.flat, pointCount);
            input.cell = input.flat - input.plate * pointCount;

            AccumulateMarginCellOutputState cellOutput = {};
            AccumulatePassiveMarginCell(input, cellOutput);

            if (SUBGROUP_CAP >= 1u && WaveActiveAllEqual(input.plate))
            {
                const AccumulateMarginCellOutputState waveSum = WaveSumMarginOutput(cellOutput);

                if (WaveIsFirstLane())
                {
                    FlushPassiveMarginStats(input.plate, waveSum);
                }
            }
            else
            {
                FlushPassiveMarginStats(input.plate, cellOutput);
            }
        }
    }
}
