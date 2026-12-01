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

internal static const float RiftIncubationTimeMy = 100.0f;   // the mantle under a supercontinent warms (Phillips and Coltice 2010)
internal static const float RiftWaitMy = 40.0f;              // mean time from a warm mantle to the rift
internal static const float RiftMinimumArea = 0.04f;         // a plate below this fraction of the sphere does not rift
internal static const float RiftMinContinentalArea = 0.015f; // minimum continental share to split a plate
internal static const float RiftPlateStressArea = 0.12f;     // total plate area fraction above which intraplate stress accelerates rifting
internal static const float RiftWarp = 0.05f;                // how irregular the cut line is
internal static const float RiftSlowSpeedKmPerMy = 5.0f;     // speed of each half in the slow phase (Brune 2016)
// 0.5 * (1 - cos(1.42 * 0.4537)): the cap of a supercontinent, as a fraction of the sphere (tectonics.SupercontinentArea)
internal static const float SupercontinentArea = 0.10018f;
internal static const float RiftMaxWarmRate = 5.0f;          // upper cap on warming acceleration for oversized plates/supercontinents
// a plate rifts only with continental crust, but that crust can be a few percent of its grid: 512 tries
internal static const uint RiftPickAttempts = 512u;
internal static const uint RiftGroupSize = 32u;

internal static const uint RiftJobActive = 0u;
internal static const uint RiftJobSource = 1u;
internal static const uint RiftJobTarget = 2u;
internal static const uint RiftJobSeed = 3u;
internal static const uint RiftJobFirst = 4u;   // 3 words: cut plane normal (continental) or continent centroid (collapse)
internal static const uint RiftJobSecond = 7u;  // 3 words: unused (continental) or old-ocean centroid (collapse)
internal static const uint RiftJobOutcome = 10u; // telemetry outcome code (RiftOutcome*)
internal static const uint RiftJobMode = 11u;   // 0 = continental rift, 1 = passive-margin collapse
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
internal static const uint PassiveMarginStride = 18u;
internal static const uint PassiveMarginHighBase = 576u;
internal static const uint PassiveMarginWords = 1152u;
internal static const float PassiveCollapseMinOceanFrac = 0.008f;
internal static const float PassiveCollapseMinTotalOceanFrac = 0.015f;
internal static const float PassiveCollapseMinContFrac = 0.002f;
internal static const int PassiveCollapseMinCoastEdges = 8;
internal static const float PassiveCollapseMinCoherence = 0.45f;
internal static const float PassiveCollapseConeCos = 0.5f; // ~60 deg cone around the old-ocean centroid
internal static const uint PassiveCollapseMinFreeSlots = 4u;
internal static const float PassiveCollapseSpeedKmPerMy = 35.0f;
internal static const float PassiveCollapsePushOffsetMy = 20.0f;

// incubation time of each plate, in My of warm mantle
Floats PlateIncubation;
// the mode of the split that last filled each plate slot (RiftModeContinental or RiftModePassiveCollapse). At most one
// collapse plate is alive at a time, so that collapse plates do not take every free slot from the continental rifts
Words PlateRiftMode;
[ls_resource_tags("SameAs:PlateRift")]
Points PlateRiftRW;
[ls_resource_tags("Access:WriteOnly")]
Words RiftJob;
[ls_resource_tags("SameAs:RiftJob")]
WordsIn RiftJobIn;
// 3 words: the group count of SplitPlateCS and RefreshOwnersAfterRiftCS (0 when no plate rifts)
[ls_resource_tags("Access:WriteOnly")]
Words RiftDispatch;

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

internal float3x3 LoadRotationRW(uint plate)
{
    return float3x3(RotationsRW.Load(plate * 3u + 0u).xyz,
                    RotationsRW.Load(plate * 3u + 1u).xyz,
                    RotationsRW.Load(plate * 3u + 2u).xyz);
}

internal void ClearRiftJob(uint outcome)
{
    RiftJob.Store(RiftJobActive, 0u);
    RiftJob.Store(RiftJobOutcome, outcome);
    RiftJob.Store(RiftJobMode, RiftModeContinental);
    RiftDispatch.Store(0u, 0u);
    RiftDispatch.Store(1u, 1u);
    RiftDispatch.Store(2u, 1u);
}

// Clears the 1152-word PassiveMarginStats scratch buffer (low and high words) before ScanPassiveMarginsCS.
[shader("compute")]
[numthreads(64, 1, 1)]
void ClearPassiveMarginsCS(uint3 threadId : SV_DispatchThreadID)
{
    for (uint word = threadId.x; word < PassiveMarginWords; word += 64u)
    {
        PassiveMarginStats.Store(word, 0);
    }
}

internal void AddPassiveMarginSum(uint index, int value)
{
    AddWideSum(PassiveMarginStats, index, PassiveMarginStats, PassiveMarginHighBase + index, value);
}

internal float LoadPassiveMarginSumIn(uint index)
{
    return WideSumToFloat(PassiveMarginStatsIn.Load(index), PassiveMarginStatsIn.Load(PassiveMarginHighBase + index));
}

// Accumulates per-plate continental centroids/second moments, old-ocean centroids, and coast-derived collapse axis
// sums over LiveCell so DecideRiftCS can cut continents across their waist and collapse coherent old passive margins.
[shader("compute")]
[numthreads(64, 1, 1)]
void ScanPassiveMarginsCS(uint3 threadId : SV_DispatchThreadID)
{
    if (MovePlatesConstants.RiftEnabled == 0u)
    {
        return;
    }

    const uint slot = threadId.x;

    if (slot >= PlateLiveOffset.Load(StepParams.PlateCount))
    {
        return;
    }

    const uint pointCount = StepParams.PointCount;
    const uint flat = LiveCell.Load(slot);
    const uint plate = flat / pointCount;
    const uint cell = flat - plate * pointCount;
    const CrustFlagBits flags = LoadCrustFlagsIn(flat);

    if (!flags.IsAlive())
    {
        return;
    }

    const uint order = StepParams.HealpixOrder;
    const float3 localPos = HealpixPixToVec(cell, order);
    const float initAgeMy = ShapingConstants.SubductionInitAgeMy;
    int3 contPos = int3(0, 0, 0);
    int contCount = 0;
    int3 contSq = int3(0, 0, 0);
    int3 contCross = int3(0, 0, 0);
    int3 oldOceanPos = int3(0, 0, 0);
    int oldOceanCount = 0;
    int3 coastAxis = int3(0, 0, 0);
    int coastEdges = 0;

    if (flags.IsContinental())
    {
        contPos = int3(round(localPos * PassiveMarginScale));
        contSq = int3(round(float3(localPos.x * localPos.x, localPos.y * localPos.y, localPos.z * localPos.z) * PassiveMarginScale));
        contCross = int3(round(float3(localPos.x * localPos.y, localPos.x * localPos.z, localPos.y * localPos.z) * PassiveMarginScale));
        contCount = 1;
    }
    else if (initAgeMy > 0.0f)
    {
        const float ageMy = MovePlatesConstants.Time - LoadCrustStateIn(flat).GetBirth();

        if (ageMy >= initAgeMy)
        {
            oldOceanPos = int3(round(localPos * PassiveMarginScale));
            oldOceanCount = 1;

            uint baseFace;
            uint pixelX;
            uint pixelY;
            HealpixDecode(cell, order, baseFace, pixelX, pixelY);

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

                const CrustFlagBits nbFlags = LoadCrustFlagsIn(PlateCellIndex(plate, uint(nbCell), pointCount));

                if (!nbFlags.IsAlive() || !nbFlags.IsContinental())
                {
                    continue;
                }

                const float3 nbPos = HealpixPixToVec(uint(nbCell), order);
                const float3 edgeAxis = cross(localPos, nbPos);
                const float edgeLen = length(edgeAxis);

                if (edgeLen > 1.0e-7f)
                {
                    coastAxis += int3(round((edgeAxis / edgeLen) * PassiveMarginScale));
                    coastEdges += 1;
                }
            }
        }
    }

    if (WaveActiveAllEqual(plate))
    {
        const int sumContX = WaveActiveSum(contPos.x);
        const int sumContY = WaveActiveSum(contPos.y);
        const int sumContZ = WaveActiveSum(contPos.z);
        const int sumContN = WaveActiveSum(contCount);
        const int sumSqX = WaveActiveSum(contSq.x);
        const int sumSqY = WaveActiveSum(contSq.y);
        const int sumSqZ = WaveActiveSum(contSq.z);
        const int sumCrossXY = WaveActiveSum(contCross.x);
        const int sumCrossXZ = WaveActiveSum(contCross.y);
        const int sumCrossYZ = WaveActiveSum(contCross.z);
        const int sumOldX = WaveActiveSum(oldOceanPos.x);
        const int sumOldY = WaveActiveSum(oldOceanPos.y);
        const int sumOldZ = WaveActiveSum(oldOceanPos.z);
        const int sumOldN = WaveActiveSum(oldOceanCount);
        const int sumCoastX = WaveActiveSum(coastAxis.x);
        const int sumCoastY = WaveActiveSum(coastAxis.y);
        const int sumCoastZ = WaveActiveSum(coastAxis.z);
        const int sumCoastN = WaveActiveSum(coastEdges);

        if (WaveIsFirstLane())
        {
            const uint base = plate * PassiveMarginStride;

            if (sumContN > 0)
            {
                AddPassiveMarginSum(base + 0u, sumContX);
                AddPassiveMarginSum(base + 1u, sumContY);
                AddPassiveMarginSum(base + 2u, sumContZ);
                PassiveMarginStats.Add(base + 3u, sumContN);
                AddPassiveMarginSum(base + 12u, sumSqX);
                AddPassiveMarginSum(base + 13u, sumSqY);
                AddPassiveMarginSum(base + 14u, sumSqZ);
                AddPassiveMarginSum(base + 15u, sumCrossXY);
                AddPassiveMarginSum(base + 16u, sumCrossXZ);
                AddPassiveMarginSum(base + 17u, sumCrossYZ);
            }

            if (sumOldN > 0)
            {
                AddPassiveMarginSum(base + 4u, sumOldX);
                AddPassiveMarginSum(base + 5u, sumOldY);
                AddPassiveMarginSum(base + 6u, sumOldZ);
                PassiveMarginStats.Add(base + 7u, sumOldN);
            }

            if (sumCoastN > 0)
            {
                AddPassiveMarginSum(base + 8u, sumCoastX);
                AddPassiveMarginSum(base + 9u, sumCoastY);
                AddPassiveMarginSum(base + 10u, sumCoastZ);
                PassiveMarginStats.Add(base + 11u, sumCoastN);
            }
        }
    }
    else
    {
        const uint base = plate * PassiveMarginStride;

        if (contCount > 0)
        {
            AddPassiveMarginSum(base + 0u, contPos.x);
            AddPassiveMarginSum(base + 1u, contPos.y);
            AddPassiveMarginSum(base + 2u, contPos.z);
            PassiveMarginStats.Add(base + 3u, contCount);
            AddPassiveMarginSum(base + 12u, contSq.x);
            AddPassiveMarginSum(base + 13u, contSq.y);
            AddPassiveMarginSum(base + 14u, contSq.z);
            AddPassiveMarginSum(base + 15u, contCross.x);
            AddPassiveMarginSum(base + 16u, contCross.y);
            AddPassiveMarginSum(base + 17u, contCross.z);
        }

        if (oldOceanCount > 0)
        {
            AddPassiveMarginSum(base + 4u, oldOceanPos.x);
            AddPassiveMarginSum(base + 5u, oldOceanPos.y);
            AddPassiveMarginSum(base + 6u, oldOceanPos.z);
            PassiveMarginStats.Add(base + 7u, oldOceanCount);
        }

        if (coastEdges > 0)
        {
            AddPassiveMarginSum(base + 8u, coastAxis.x);
            AddPassiveMarginSum(base + 9u, coastAxis.y);
            AddPassiveMarginSum(base + 10u, coastAxis.z);
            PassiveMarginStats.Add(base + 11u, coastEdges);
        }
    }
}

// one wave: lane i is plate i. PlateCount <= 32 (the same limit as OffsetFrontPointsCS)
