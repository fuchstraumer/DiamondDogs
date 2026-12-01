implementing PlanetLab;
__include Buffers;
__include HEALPix;

// Plate rifting: a plate splits in two along an irregular line that cuts its continent, and the halves move apart.
// Reference: tectonics.Rift and tectonics.AddPlate (PlanetLab). The GPU cannot grow its plate arrays, so the new half
// takes a free slot: a plate with no live cells. The host reserves spare slots up to the 32-plate limit, and plates
// that lose all their crust free their slots again. With no free slot, no plate rifts.
//
// Three dispatches, after ApplyMantlePlumesCS and before MovePlatesAndClearCountersCS:
//   DecideRiftCS               one wave: incubation clocks, the rift choice, the new poles, rotations and rift push.
//   SplitPlateCS               indirect: moves the cells on one side of the cut line to the free slot.
//   RefreshOwnersAfterRiftCS   indirect: points that showed a moved cell now show the new plate.

static const float RiftIncubationTimeMy = 100.0f;   // the mantle under a supercontinent warms (Phillips and Coltice 2010)
static const float RiftWaitMy = 40.0f;              // mean time from a warm mantle to the rift
static const float RiftMinimumArea = 0.04f;         // a plate below this fraction of the sphere does not rift
static const float RiftMinContinentalArea = 0.015f; // minimum continental share to split a plate
static const float RiftPlateStressArea = 0.12f;     // total plate area fraction above which intraplate stress accelerates rifting
static const float RiftWarp = 0.05f;                // how irregular the cut line is
static const float RiftSlowSpeedKmPerMy = 5.0f;     // speed of each half in the slow phase (Brune 2016)
// 0.5 * (1 - cos(1.42 * 0.4537)): the cap of a supercontinent, as a fraction of the sphere (tectonics.SupercontinentArea)
static const float SupercontinentArea = 0.10018f;
static const float RiftMaxWarmRate = 5.0f;          // upper cap on warming acceleration for oversized plates/supercontinents
// a plate rifts only with continental crust, but that crust can be a few percent of its grid: 512 tries
static const uint RiftPickAttempts = 512u;
static const uint RiftGroupSize = 32u;

static const uint RiftJobActive = 0u;
static const uint RiftJobSource = 1u;
static const uint RiftJobTarget = 2u;
static const uint RiftJobSeed = 3u;
static const uint RiftJobFirst = 4u;   // 3 words: cut plane normal (continental) or continent centroid (collapse)
static const uint RiftJobSecond = 7u;  // 3 words: unused (continental) or old-ocean centroid (collapse)
static const uint RiftJobOutcome = 10u; // telemetry outcome code (RiftOutcome*)
static const uint RiftJobMode = 11u;   // 0 = continental rift, 1 = passive-margin collapse
static const uint NoPlate = 0xffffffffu;

static const uint RiftModeContinental = 0u;
static const uint RiftModePassiveCollapse = 1u;

static const uint RiftOutcomeNone = 0u;
static const uint RiftOutcomeCompleted = 1u;
static const uint RiftOutcomeNoFreeSlot = 2u;
static const uint RiftOutcomeNotWarm = 3u;
static const uint RiftOutcomeTooSmall = 4u;
static const uint RiftOutcomePickFailed = 5u;
static const uint RiftOutcomeTrialSkipped = 6u;
static const uint RiftOutcomePassiveCollapse = 7u;

static const float PassiveMarginScale = 1024.0f;
// PassiveMarginStats: 18 low words for each plate in [0, 576), then their high words at offset + 576, so that
// each position, covariance, and coast-axis sum is a 64-bit integer (a 32-bit sum overflows above ~2.1M cells).
// Per-plate layout: [0..2]=contSum.xyz, [3]=contCount, [4..6]=oldOceanSum.xyz, [7]=oldOceanCount,
// [8..10]=coastAxisSum.xyz (unit p x q from old-ocean cell p to continental neighbor q), [11]=coastEdgeCount,
// [12..14]=contSqSum.(xx,yy,zz), [15..17]=contCrossSum.(xy,xz,yz).
static const uint PassiveMarginStride = 18u;
static const uint PassiveMarginHighBase = 576u;
static const uint PassiveMarginWords = 1152u;
static const float PassiveCollapseMinOceanFrac = 0.008f;
static const float PassiveCollapseMinTotalOceanFrac = 0.015f;
static const float PassiveCollapseMinContFrac = 0.002f;
static const int PassiveCollapseMinCoastEdges = 8;
static const float PassiveCollapseMinCoherence = 0.45f;
static const float PassiveCollapseConeCos = 0.5f; // ~60 deg cone around the old-ocean centroid
static const uint PassiveCollapseMinFreeSlots = 4u;
static const float PassiveCollapseSpeedKmPerMy = 35.0f;
static const float PassiveCollapsePushOffsetMy = 20.0f;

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
[shader("compute")]
[numthreads(32, 1, 1)]
void DecideRiftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint plate = threadId.x;
    const uint plateCount = StepParams.PlateCount;
    const uint pointCount = StepParams.PointCount;
    const float dt = StepParams.TimeStepMy;
    const float timeMy = MovePlatesConstants.Time;
    const uint timeSeed = RiftHash(asuint(timeMy) ^ 0x5bd1e995u);
    const bool isPlate = plate < plateCount;

    int cellCount = 0;
    uint continentalCount = 0u;
    float4 rift = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float incubation = 0.0f;
    uint riftMode = RiftModeContinental;

    if (isPlate)
    {
        cellCount = LoadPlateCountersIn(plate).w;
        continentalCount = PlateContinentalCount.Load(plate);
        rift = PlateRiftRW.Load(plate);
        incubation = PlateIncubation.Load(plate);
        riftMode = PlateRiftMode.Load(plate);
    }

    // the mantle warms under continental crust and intraplate tensile stress builds on oversized plates
    const float plateArea = float(cellCount) / float(pointCount);
    const float continentalShare = float(continentalCount) / float(pointCount);
    const float superRatio = continentalShare / SupercontinentArea;
    const float areaRatio = plateArea / RiftPlateStressArea;
    const float drive = max(superRatio, areaRatio);
    const float warmRate = (drive > 1.0f) ? min(drive * drive, RiftMaxWarmRate) : drive;
    incubation += dt * MantleVigor * warmRate;

    // give only larger starter plates a moderate staggered head start (<= 50 My) so no artificial t=15 My straits fire
    const bool neverRifted = all(rift.xyz == 0.0f);
    const float headStart = (neverRifted && (continentalShare >= SupercontinentArea || plateArea >= 0.055f))
        ? RiftHash01(plate * 0x27d4eb2du + 0x3c6ef372u) * (0.5f * RiftIncubationTimeMy)
        : 0.0f;
    const bool warm = incubation + headStart >= RiftIncubationTimeMy;
    const bool large = plateArea > RiftMinimumArea;
    const float effectiveWaitMy = (drive > 1.0f) ? max(RiftWaitMy / (drive * drive), 8.0f) : RiftWaitMy;
    const bool trial = RiftHash01(timeSeed ^ (plate * 0x85ebca6bu)) < dt * MantleVigor / effectiveWaitMy;
    const bool enabled = MovePlatesConstants.RiftEnabled != 0u;
    const bool hasContinent = isPlate && continentalCount >= 2u && continentalShare >= RiftMinContinentalArea;
    const bool warmAndLarge = enabled && hasContinent && warm && large;
    const bool eligible = warmAndLarge && trial;
    const bool isFree = isPlate && cellCount == 0 && continentalCount == 0u;
    // a collapse plate blocks the next collapse only while MovePlates still pushes it and it holds no continent, so a
    // stalled or welded collapse plate does not block collapses for the rest of the run
    const bool collapsePushActive = (timeMy - rift.w) * MantleVigor < RiftPushTime;
    const bool anyLiveCollapse = WaveActiveAnyTrue(isPlate && !isFree && riftMode == RiftModePassiveCollapse &&
                                                   continentalCount == 0u && collapsePushActive);

    const bool anyWarmAndLarge = WaveActiveAnyTrue(warmAndLarge);
    const bool anyColdLarge = WaveActiveAnyTrue(enabled && hasContinent && large && !warm);
    const bool anySmallContinent = WaveActiveAnyTrue(enabled && hasContinent && !large);

    // one rift for each step. Rotate the lane order with the time, so that low plate ids get no preference
    const uint rotation = timeSeed & (RiftGroupSize - 1u);
    const uint sourceKey = WaveActiveMin(eligible ? ((plate + RiftGroupSize - rotation) & (RiftGroupSize - 1u)) : NoPlate);
    const uint targetPlate = WaveActiveMin(isFree ? plate : NoPlate);
    uint sourcePlate = NoPlate;

    if (sourceKey != NoPlate && targetPlate != NoPlate)
    {
        sourcePlate = (sourceKey + rotation) & (RiftGroupSize - 1u);
    }

    // lane 0 cuts the continent across its covariance waist, checks >= 20% continental balance on both sides,
    // and places the Euler pole past one waist tip so the rift opens as a propagating V-shaped wedge.
    const uint riftSeed = RiftHash(timeSeed ^ 0x1b873593u);
    float3 cutNormal = float3(0.0f, 0.0f, 0.0f);
    float3 axis = float3(0.0f, 0.0f, 0.0f);
    float slowRate = RiftSlowSpeedKmPerMy * MantleVigor / PlanetRadiusKm;
    bool splits = false;

    if (plate == 0u && sourcePlate != NoPlate)
    {
        const uint base = sourcePlate * PassiveMarginStride;
        const int contN = PassiveMarginStatsIn.Load(base + 3u);

        if (contN >= 8)
        {
            const float invScaleN = 1.0f / (PassiveMarginScale * float(contN));
            const float3 mean = float3(
                LoadPassiveMarginSumIn(base + 0u),
                LoadPassiveMarginSumIn(base + 1u),
                LoadPassiveMarginSumIn(base + 2u)
            ) * invScaleN;
            const float meanLen = length(mean);

            if (meanLen > 1.0e-4f)
            {
                const float3 c = mean / meanLen;
                const float sxx = LoadPassiveMarginSumIn(base + 12u) * invScaleN;
                const float syy = LoadPassiveMarginSumIn(base + 13u) * invScaleN;
                const float szz = LoadPassiveMarginSumIn(base + 14u) * invScaleN;
                const float sxy = LoadPassiveMarginSumIn(base + 15u) * invScaleN;
                const float sxz = LoadPassiveMarginSumIn(base + 16u) * invScaleN;
                const float syz = LoadPassiveMarginSumIn(base + 17u) * invScaleN;

                const float m00 = sxx - mean.x * mean.x;
                const float m11 = syy - mean.y * mean.y;
                const float m22 = szz - mean.z * mean.z;
                const float m01 = sxy - mean.x * mean.y;
                const float m02 = sxz - mean.x * mean.z;
                const float m12 = syz - mean.y * mean.z;

                const float3 refAxis = (abs(c.z) < 0.9f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
                const float3 e1 = normalize(cross(refAxis, c));
                const float3 e2 = cross(c, e1);

                const float3 me1 = float3(m00 * e1.x + m01 * e1.y + m02 * e1.z,
                                          m01 * e1.x + m11 * e1.y + m12 * e1.z,
                                          m02 * e1.x + m12 * e1.y + m22 * e1.z);
                const float3 me2 = float3(m00 * e2.x + m01 * e2.y + m02 * e2.z,
                                          m01 * e2.x + m11 * e2.y + m12 * e2.z,
                                          m02 * e2.x + m12 * e2.y + m22 * e2.z);

                const float a = dot(e1, me1);
                const float b = dot(e1, me2);
                const float d = dot(e2, me2);
                const float diff = a - d;
                const float disc = sqrt(diff * diff + 4.0f * b * b);
                const float trace = a + d;

                const float theta = (disc > 1.0e-4f * max(trace, 1.0e-4f))
                    ? (0.5f * atan2(2.0f * b, diff))
                    : (RiftHash01(timeSeed ^ (sourcePlate * 0x9e3779b9u)) * 3.14159265f);

                cutNormal = normalize(cos(theta) * e1 + sin(theta) * e2);
                const float3 uWaist = normalize(cross(c, cutNormal));

                // Deterministic balance check on the plate's own grid so grazing cuts are rejected without resetting incubation.
                // Also measure the continent's waist extent along +/- uWaist so the wedge hinge sits strictly outside it.
                uint posCont = 0u;
                uint negCont = 0u;
                float maxWaistPos = 0.0f;
                float maxWaistNeg = 0.0f;
                for (uint attempt = 0u; attempt < RiftPickAttempts; ++attempt)
                {
                    const uint cell = RiftHash(timeSeed + attempt * 0x9e3779b9u + sourcePlate) % pointCount;
                    const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellIndex(sourcePlate, cell, pointCount));

                    if (!flags.IsAlive() || !flags.IsContinental())
                    {
                        continue;
                    }

                    const float3 dir = HealpixPixToVec(cell, StepParams.HealpixOrder);
                    const float waistProj = dot(dir, uWaist);
                    maxWaistPos = max(maxWaistPos, waistProj);
                    maxWaistNeg = max(maxWaistNeg, -waistProj);

                    const float3 warp = float3(RiftWaveNoise(dir, riftSeed),
                                               RiftWaveNoise(dir, riftSeed ^ 0xa511e9b3u),
                                               RiftWaveNoise(dir, riftSeed ^ 0x63d83595u));
                    const float3 warped = normalize(dir + RiftWarp * warp);

                    if (dot(warped, cutNormal) > 0.0f)
                    {
                        ++posCont;
                    }
                    else
                    {
                        ++negCont;
                    }
                }

                const uint totalSampled = posCont + negCont;
                if (totalSampled >= 8u && min(posCont, negCont) * 5u >= totalSampled)
                {
                    const float hingeSign = ((RiftHash(timeSeed ^ (sourcePlate * 0x27d4eb2du)) & 1u) != 0u) ? 1.0f : -1.0f;
                    const float tipSin = clamp((hingeSign > 0.0f) ? maxWaistPos : maxWaistNeg, 0.0f, 0.999f);
                    const float tipAngle = asin(tipSin);
                    const float phi = clamp(tipAngle + 0.35f, 0.55f, 1.35f);
                    // axisLocal x c = +sin(phi) * cutNormal for both hingeSign values, so targetPlate (dot > 0) opens away from sourcePlate.
                    const float3 axisLocal = normalize(hingeSign * cos(phi) * c + sin(phi) * uWaist);
                    const float3x3 sourceRotation = LoadRotationRW(sourcePlate);
                    axis = normalize(mul(sourceRotation, axisLocal));
                    const float maxRate = MaximumPlateSpeed * MantleVigor / PlanetRadiusKm;
                    slowRate = min((RiftSlowSpeedKmPerMy * MantleVigor / PlanetRadiusKm) / max(sin(phi), 0.45f), maxRate);
                    splits = true;
                }
            }
        }
    }

    splits = WaveReadLaneFirst(splits);

    // If no continental rift fired this step, check whether any continent-bearing plate carries a large
    // old-ocean (>= SubductionInitAgeMy) passive-margin basin and detach that basin into the free slot
    // with an initial convergent push toward the continent so a subduction trench initiates cleanly.
    uint collapseSource = NoPlate;
    float3 collapseContDir = float3(0.0f, 0.0f, 0.0f);
    float3 collapseOceanDir = float3(0.0f, 0.0f, 0.0f);
    float3 collapseAxis = float3(0.0f, 0.0f, 0.0f);
    bool collapses = false;

    const uint freeSlotCount = WaveActiveCountBits(isFree);

    if (!splits && enabled && !anyLiveCollapse && targetPlate != NoPlate &&
        freeSlotCount >= PassiveCollapseMinFreeSlots && ShapingConstants.SubductionInitAgeMy > 0.0f)
    {
        uint passiveKey = 0u;

        if (isPlate)
        {
            const uint base = plate * PassiveMarginStride;
            const int contN = PassiveMarginStatsIn.Load(base + 3u);
            const int oldN = PassiveMarginStatsIn.Load(base + 7u);
            const int coastEdges = PassiveMarginStatsIn.Load(base + 11u);
            const int totalOceanN = max(cellCount - contN, 0);
            const int minCont = max(int(PassiveCollapseMinContFrac * float(pointCount)), 16);
            const int minOld = max(int(PassiveCollapseMinOceanFrac * float(pointCount)), 32);
            const int minTotalOcean = max(int(PassiveCollapseMinTotalOceanFrac * float(pointCount)), 64);
            const int minCoastEdges = max(int(1u << StepParams.HealpixOrder) / 16, PassiveCollapseMinCoastEdges);

            if (contN >= minCont && oldN >= minOld && totalOceanN >= minTotalOcean &&
                coastEdges >= minCoastEdges)
            {
                const float3 cSum = float3(
                    LoadPassiveMarginSumIn(base + 0u),
                    LoadPassiveMarginSumIn(base + 1u),
                    LoadPassiveMarginSumIn(base + 2u)
                );
                const float3 oSum = float3(
                    LoadPassiveMarginSumIn(base + 4u),
                    LoadPassiveMarginSumIn(base + 5u),
                    LoadPassiveMarginSumIn(base + 6u)
                );
                const float3 coastSum = float3(
                    LoadPassiveMarginSumIn(base + 8u),
                    LoadPassiveMarginSumIn(base + 9u),
                    LoadPassiveMarginSumIn(base + 10u)
                );
                const float coherence = length(coastSum) / (PassiveMarginScale * float(coastEdges));

                if (length(cSum) > 1.0f && length(oSum) > 1.0f && coherence >= PassiveCollapseMinCoherence)
                {
                    passiveKey = (uint(oldN) << 5u) | (31u - plate);
                }
            }
        }

        const uint bestPassiveKey = WaveActiveMax(passiveKey);

        if (bestPassiveKey != 0u)
        {
            collapseSource = 31u - (bestPassiveKey & 31u);

            if (plate == 0u)
            {
                const uint base = collapseSource * PassiveMarginStride;
                collapseContDir = normalize(float3(
                    LoadPassiveMarginSumIn(base + 0u),
                    LoadPassiveMarginSumIn(base + 1u),
                    LoadPassiveMarginSumIn(base + 2u)
                ));
                collapseOceanDir = normalize(float3(
                    LoadPassiveMarginSumIn(base + 4u),
                    LoadPassiveMarginSumIn(base + 5u),
                    LoadPassiveMarginSumIn(base + 6u)
                ));
                const float3 coastAxisSum = float3(
                    LoadPassiveMarginSumIn(base + 8u),
                    LoadPassiveMarginSumIn(base + 9u),
                    LoadPassiveMarginSumIn(base + 10u)
                );
                const float coastAxisLen = length(coastAxisSum);
                const float3 rawTangent = collapseOceanDir - dot(collapseOceanDir, collapseContDir) * collapseContDir;

                if (coastAxisLen > 1.0e-5f && length(rawTangent) > 1.0e-5f)
                {
                    const float3x3 sourceRotation = LoadRotationRW(collapseSource);
                    collapseAxis = normalize(mul(sourceRotation, coastAxisSum / coastAxisLen));
                    collapses = true;
                }
            }

            collapses = WaveReadLaneFirst(collapses);
        }
    }

    if (isPlate)
    {
        const bool reset = splits && (plate == sourcePlate || plate == targetPlate);
        PlateIncubation.Store(plate, reset ? 0.0f : incubation);
    }

    if (plate != 0u)
    {
        return;
    }

    if (!splits && !collapses)
    {
        uint outcome = RiftOutcomeNone;

        if (enabled)
        {
            if (sourcePlate != NoPlate)
            {
                outcome = RiftOutcomePickFailed;
            }
            else if (anyWarmAndLarge && targetPlate == NoPlate)
            {
                outcome = RiftOutcomeNoFreeSlot;
            }
            else if (anyWarmAndLarge)
            {
                outcome = RiftOutcomeTrialSkipped;
            }
            else if (anyColdLarge)
            {
                outcome = RiftOutcomeNotWarm;
            }
            else if (anySmallContinent)
            {
                outcome = RiftOutcomeTooSmall;
            }
        }

        ClearRiftJob(outcome);
        return;
    }

    if (collapses)
    {
        // Keep the continental plate's motion intact; detach the old-ocean plate with an initial convergent
        // velocity toward the continent so overlap fronts and real slab pull engage on the very next step.
        const float4 sourcePoleRate = PoleRatesRW.Load(collapseSource);
        const float3 sourceSpin = sourcePoleRate.xyz * sourcePoleRate.w;
        const float3 collapseSpin = sourceSpin + collapseAxis * (PassiveCollapseSpeedKmPerMy * MantleVigor / PlanetRadiusKm);
        const float collapseRate = length(collapseSpin);
        const float maxRate = MaximumPlateSpeed * MantleVigor / PlanetRadiusKm;
        const float3 targetPole = (collapseRate > 1.0e-12f) ? (collapseSpin / collapseRate) : collapseAxis;
        PoleRatesRW.Store(targetPlate, float4(targetPole, min(collapseRate, maxRate)));
        PlateRiftRW.Store(targetPlate, float4(collapseAxis, timeMy - PassiveCollapsePushOffsetMy));
        PlateRiftMode.Store(targetPlate, RiftModePassiveCollapse);

        RotationsRW.Store(targetPlate * 3u + 0u, RotationsRW.Load(collapseSource * 3u + 0u));
        RotationsRW.Store(targetPlate * 3u + 1u, RotationsRW.Load(collapseSource * 3u + 1u));
        RotationsRW.Store(targetPlate * 3u + 2u, RotationsRW.Load(collapseSource * 3u + 2u));

        PlateCapCenters.Store(collapseSource, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
        PlateCapCenters.Store(targetPlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));

        RiftJob.Store(RiftJobActive, 1u);
        RiftJob.Store(RiftJobSource, collapseSource);
        RiftJob.Store(RiftJobTarget, targetPlate);
        RiftJob.Store(RiftJobSeed, 0u);
        StoreRiftVector(RiftJobFirst, collapseContDir);
        StoreRiftVector(RiftJobSecond, collapseOceanDir);
        RiftJob.Store(RiftJobOutcome, RiftOutcomePassiveCollapse);
        RiftJob.Store(RiftJobMode, RiftModePassiveCollapse);

        RiftDispatch.Store(0u, (pointCount + 63u) / 64u);
        RiftDispatch.Store(1u, 1u);
        RiftDispatch.Store(2u, 1u);
        return;
    }

    PoleRatesRW.Store(targetPlate, float4(axis, slowRate));
    PoleRatesRW.Store(sourcePlate, float4(-axis, slowRate));
    PlateRiftRW.Store(targetPlate, float4(axis, timeMy));
    PlateRiftRW.Store(sourcePlate, float4(-axis, timeMy));
    PlateRiftMode.Store(targetPlate, RiftModeContinental);

    // the new half starts in the frame of the old plate, so each moved cell keeps its index
    RotationsRW.Store(targetPlate * 3u + 0u, RotationsRW.Load(sourcePlate * 3u + 0u));
    RotationsRW.Store(targetPlate * 3u + 1u, RotationsRW.Load(sourcePlate * 3u + 1u));
    RotationsRW.Store(targetPlate * 3u + 2u, RotationsRW.Load(sourcePlate * 3u + 2u));

    // both caps are stale: CountLiveCellsCS scans both plates in full next step
    PlateCapCenters.Store(sourcePlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    PlateCapCenters.Store(targetPlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));

    RiftJob.Store(RiftJobActive, 1u);
    RiftJob.Store(RiftJobSource, sourcePlate);
    RiftJob.Store(RiftJobTarget, targetPlate);
    RiftJob.Store(RiftJobSeed, riftSeed);
    StoreRiftVector(RiftJobFirst, cutNormal);
    StoreRiftVector(RiftJobSecond, float3(0.0f, 0.0f, 0.0f));
    RiftJob.Store(RiftJobOutcome, RiftOutcomeCompleted);
    RiftJob.Store(RiftJobMode, RiftModeContinental);

    RiftDispatch.Store(0u, (pointCount + 63u) / 64u);
    RiftDispatch.Store(1u, 1u);
    RiftDispatch.Store(2u, 1u);
}

// one thread for each cell of the source plate
[shader("compute")]
[numthreads(64, 1, 1)]
void SplitPlateCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint cell = threadId.x;
    const uint pointCount = StepParams.PointCount;

    if (cell >= pointCount || RiftJobIn.Load(RiftJobActive) == 0u)
    {
        return;
    }

    const uint sourcePlate = RiftJobIn.Load(RiftJobSource);
    const uint sourceFlat = PlateCellIndex(sourcePlate, cell, pointCount);
    const CrustFlagBits flags = LoadCrustFlags(sourceFlat);

    if (!flags.IsAlive())
    {
        return;
    }

    const float3 direction = HealpixPixToVec(cell, StepParams.HealpixOrder);
    bool moves = false;

    if (RiftJobIn.Load(RiftJobMode) == RiftModePassiveCollapse)
    {
        if (flags.IsContinental())
        {
            return;
        }

        // Cone + half-space cut: detach only ocean within ~60 deg of the old-ocean centroid on the basin's side
        // so the collapse plate faces the continent from one coherent side instead of wrapping around it.
        const float3 contDir = LoadRiftVector(RiftJobFirst);
        const float3 oceanDir = LoadRiftVector(RiftJobSecond);
        const float3 rawTangent = oceanDir - dot(oceanDir, contDir) * contDir;
        const float tangentLen = length(rawTangent);

        if (tangentLen > 1.0e-5f)
        {
            const float3 tangent = rawTangent / tangentLen;
            moves = (dot(direction, tangent) > 0.0f) && (dot(direction, oceanDir) > PassiveCollapseConeCos);
        }
    }
    else
    {
        const uint seed = RiftJobIn.Load(RiftJobSeed);
        const float3 warp = float3(RiftWaveNoise(direction, seed),
                                   RiftWaveNoise(direction, seed ^ 0xa511e9b3u),
                                   RiftWaveNoise(direction, seed ^ 0x63d83595u));
        const float3 warped = normalize(direction + RiftWarp * warp);
        moves = dot(warped, LoadRiftVector(RiftJobFirst)) > 0.0f;
    }

    if (!moves)
    {
        return;
    }

    const uint targetFlat = PlateCellIndex(RiftJobIn.Load(RiftJobTarget), cell, pointCount);
    StoreCrustFlags(targetFlat, flags.Bits);
    StoreCrustState(targetFlat, LoadCrustState(sourceFlat));
    StoreCrustFlags(sourceFlat, 0u);
}

// one thread for each world point. Both plates have the same rotation, so a moved cell keeps its index
[shader("compute")]
[numthreads(64, 1, 1)]
void RefreshOwnersAfterRiftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint point = threadId.x;
    const uint pointCount = StepParams.PointCount;

    if (point >= pointCount || RiftJobIn.Load(RiftJobActive) == 0u)
    {
        return;
    }

    const int sourcePlate = int(RiftJobIn.Load(RiftJobSource));
    const int targetPlate = int(RiftJobIn.Load(RiftJobTarget));
    const OwnersData owners = LoadOwners(point);
    int bestPlate = owners.GetBestPlate();
    int secondPlate = owners.GetSecondPlate();
    const int bestCell = owners.GetBestCell();
    const int secondCell = owners.GetSecondCell();

    if (bestPlate == sourcePlate && bestCell >= 0 &&
        LoadCrustFlagsIn(PlateCellIndex(uint(targetPlate), uint(bestCell), pointCount)).IsAlive())
    {
        bestPlate = targetPlate;
    }

    if (secondPlate == sourcePlate && secondCell >= 0 &&
        LoadCrustFlagsIn(PlateCellIndex(uint(targetPlate), uint(secondCell), pointCount)).IsAlive())
    {
        secondPlate = targetPlate;
    }

    if (bestPlate == owners.GetBestPlate() && secondPlate == owners.GetSecondPlate())
    {
        return;
    }

    StoreOwners(point, int2(bestPlate, bestCell), int2(secondPlate, secondCell));

    if (PreviousPlate.Load(point) == sourcePlate)
    {
        PreviousPlate.Store(point, bestPlate);
    }
}
