implementing PlanetLab;
__include Core.Bindings;
__include Core.SubgroupOps;
__include Core.Types;
__include Core.HEALPix;
__include Rift.PassiveMargins;

[shader("compute")]
[numthreads(32, 1, 1)]
void DecideRiftCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint plate = threadId.x;
    const uint plateCount = Globals.StepFrame.PlateCount;
    const uint pointCount = Globals.StepFrame.PointCount;
    const float dt = Globals.StepFrame.TimeStepMy;
    const float timeMy = Globals.StepFrame.Time;
    const uint timeSeed = RiftHash(asuint(timeMy) ^ 0x5bd1e995u);
    const bool isPlate = plate < plateCount;

    int cellCount = 0;
    uint continentalCount = 0u;
    float4 rift = float4(0.0f, 0.0f, 0.0f, 0.0f);
    float incubation = 0.0f;
    uint riftMode = RiftModeContinental;

    const uint riftStateBase = PlateRiftStateBase();

    if (isPlate)
    {
        const uint statBase = plate * PlateStatStepStride;
        cellCount = PlateStats.Load(statBase + PlateStatCellCount);
        continentalCount = uint(PlateStats.Load(statBase + PlateStatContinentalCount));
        rift = PlateRift.Load(plate);
        incubation = asfloat(uint(PlateStats.Load(riftStateBase + plate)));
        riftMode = uint(PlateStats.Load(riftStateBase + plateCount + plate));
    }

    // the mantle warms under continental crust and intraplate tensile stress builds on oversized plates
    const float plateArea = float(cellCount) / float(pointCount);
    const float continentalShare = float(continentalCount) / float(pointCount);
    const float superRatio = continentalShare / Globals.PlanetConfig.SupercontinentArea;
    const float areaRatio = plateArea / Globals.PlanetConfig.RiftPlateStressArea;
    const float drive = max(superRatio, areaRatio);
    const float warmRate = (drive > 1.0f) ? min(drive * drive, Globals.PlanetConfig.RiftMaxWarmRate) : drive;
    incubation += dt * Globals.PlanetConfig.MantleVigor * warmRate;

    // give only larger starter plates a moderate staggered head start (<= 50 My) so no artificial t=15 My straits fire
    const bool neverRifted = all(rift.xyz == 0.0f);
    const float headStart = (neverRifted && (continentalShare >= Globals.PlanetConfig.SupercontinentArea || plateArea >= 0.055f))
        ? RiftHash01(plate * 0x27d4eb2du + 0x3c6ef372u) * (0.5f * Globals.PlanetConfig.RiftIncubationTimeMy)
        : 0.0f;
    const bool warm = incubation + headStart >= Globals.PlanetConfig.RiftIncubationTimeMy;
    const bool large = plateArea > Globals.PlanetConfig.RiftMinimumArea;
    const float effectiveWaitMy = (drive > 1.0f) ? max(Globals.PlanetConfig.RiftWaitMy / (drive * drive), 8.0f) : Globals.PlanetConfig.RiftWaitMy;
    const bool trial = RiftHash01(timeSeed ^ (plate * 0x85ebca6bu)) < dt * Globals.PlanetConfig.MantleVigor / effectiveWaitMy;
    const bool enabled = Globals.StepFrame.RiftEnabled != 0u;
    const bool hasContinent = isPlate && continentalCount >= 2u && continentalShare >= Globals.PlanetConfig.RiftMinContinentalArea;
    const bool warmAndLarge = enabled && hasContinent && warm && large;
    const bool eligible = warmAndLarge && trial;
    const bool isFree = isPlate && cellCount == 0 && continentalCount == 0u;
    // a collapse plate blocks the next collapse only while MovePlates still pushes it and it holds no continent, so a
    // stalled or welded collapse plate does not block collapses for the rest of the run
    const bool collapsePushActive = (timeMy - rift.w) * Globals.PlanetConfig.MantleVigor < Globals.PlanetConfig.RiftPushTime;
    const bool anyLiveCollapse = Group32AnyTrue(plate, isPlate && !isFree && riftMode == RiftModePassiveCollapse &&
                                                       continentalCount == 0u && collapsePushActive);

    const bool anyWarmAndLarge = Group32AnyTrue(plate, warmAndLarge);
    const bool anyColdLarge = Group32AnyTrue(plate, enabled && hasContinent && large && !warm);
    const bool anySmallContinent = Group32AnyTrue(plate, enabled && hasContinent && !large);

    // one rift for each step. Rotate the lane order with the time, so that low plate ids get no preference
    const uint rotation = timeSeed & (RiftGroupSize - 1u);
    const uint sourceKey = Group32ReduceMin(plate, eligible ? ((plate + RiftGroupSize - rotation) & (RiftGroupSize - 1u)) : NoPlate);
    const uint targetPlate = Group32ReduceMin(plate, isFree ? plate : NoPlate);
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
    float slowRate = Globals.PlanetConfig.RiftSlowSpeed * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm;
    bool splits = false;

    const uint marginBase = PassiveMarginStatsBase();

    if (plate == 0u && sourcePlate != NoPlate)
    {
        const uint base = sourcePlate * PassiveMarginStride;
        const int contN = PlateStats.Load(marginBase + base + 3u);

        if (contN >= 8)
        {
            const float invScaleN = 1.0f / (PassiveMarginScale * float(contN));
            const float3 mean = float3(
                LoadPassiveMarginSumFromStats(base + 0u),
                LoadPassiveMarginSumFromStats(base + 1u),
                LoadPassiveMarginSumFromStats(base + 2u)
            ) * invScaleN;
            const float meanLen = length(mean);

            if (meanLen > 1.0e-4f)
            {
                const float3 c = mean / meanLen;
                const float sxx = LoadPassiveMarginSumFromStats(base + 12u) * invScaleN;
                const float syy = LoadPassiveMarginSumFromStats(base + 13u) * invScaleN;
                const float szz = LoadPassiveMarginSumFromStats(base + 14u) * invScaleN;
                const float sxy = LoadPassiveMarginSumFromStats(base + 15u) * invScaleN;
                const float sxz = LoadPassiveMarginSumFromStats(base + 16u) * invScaleN;
                const float syz = LoadPassiveMarginSumFromStats(base + 17u) * invScaleN;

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
                for (uint attempt = 0u; attempt < Globals.PlanetConfig.RiftPickAttempts; ++attempt)
                {
                    const uint cell = RiftHash(timeSeed + attempt * 0x9e3779b9u + sourcePlate) % pointCount;
                    const CrustFlagBits flags = LoadCrustFlagsIn(PlateCellReadAddress(sourcePlate, cell, pointCount));

                    if (!flags.IsAlive() || !flags.IsContinental())
                    {
                        continue;
                    }

                    const float3 dir = HealpixPixToVec(cell, Globals.StepFrame.HealpixOrder);
                    const float waistProj = dot(dir, uWaist);
                    maxWaistPos = max(maxWaistPos, waistProj);
                    maxWaistNeg = max(maxWaistNeg, -waistProj);

                    const float3 warp = float3(RiftWaveNoise(dir, riftSeed),
                                               RiftWaveNoise(dir, riftSeed ^ 0xa511e9b3u),
                                               RiftWaveNoise(dir, riftSeed ^ 0x63d83595u));
                    const float3 warped = normalize(dir + Globals.PlanetConfig.RiftWarp * warp);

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
                    const float3x4 sourceRot4 = LoadRotationRW(sourcePlate);
                    const float3x3 sourceRotation = float3x3(sourceRot4[0].xyz, sourceRot4[1].xyz, sourceRot4[2].xyz);
                    axis = normalize(mul(sourceRotation, axisLocal));
                    const float maxRate = Globals.PlanetConfig.MaximumPlateSpeed * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm;
                    slowRate = min((Globals.PlanetConfig.RiftSlowSpeed * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm) / max(sin(phi), 0.45f), maxRate);
                    splits = true;
                }
            }
        }
    }

    splits = Group32BroadcastFirstBool(plate, splits);

    // If no continental rift fired this step, check whether any continent-bearing plate carries a large
    // old-ocean (>= SubductionInitAgeMy) passive-margin basin and detach that basin into the free slot
    // with an initial convergent push toward the continent so a subduction trench initiates cleanly.
    uint collapseSource = NoPlate;
    float3 collapseContDir = float3(0.0f, 0.0f, 0.0f);
    float3 collapseOceanDir = float3(0.0f, 0.0f, 0.0f);
    float3 collapseAxis = float3(0.0f, 0.0f, 0.0f);
    bool collapses = false;

    const uint freeSlotCount = Group32CountBits(plate, isFree);

    if (!splits && enabled && !anyLiveCollapse && targetPlate != NoPlate &&
        freeSlotCount >= Globals.PlanetConfig.PassiveCollapseMinFreeSlots && Globals.PlanetConfig.SubductionInitAgeMy > 0.0f)
    {
        uint passiveKey = 0u;

        if (isPlate)
        {
            const uint base = plate * PassiveMarginStride;
            const int contN = PlateStats.Load(marginBase + base + 3u);
            const int oldN = PlateStats.Load(marginBase + base + 7u);
            const int coastEdges = PlateStats.Load(marginBase + base + 11u);
            const int totalOceanN = max(cellCount - contN, 0);
            const int minCont = max(int(Globals.PlanetConfig.PassiveCollapseMinContFrac * float(pointCount)), 16);
            const int minOld = max(int(Globals.PlanetConfig.PassiveCollapseMinOceanFrac * float(pointCount)), 32);
            const int minTotalOcean = max(int(Globals.PlanetConfig.PassiveCollapseMinTotalOceanFrac * float(pointCount)), 64);
            const int minCoastEdges = max(int(1u << Globals.StepFrame.HealpixOrder) / 16, Globals.PlanetConfig.PassiveCollapseMinCoastEdges);

            if (contN >= minCont && oldN >= minOld && totalOceanN >= minTotalOcean &&
                coastEdges >= minCoastEdges)
            {
                const float3 cSum = float3(
                    LoadPassiveMarginSumFromStats(base + 0u),
                    LoadPassiveMarginSumFromStats(base + 1u),
                    LoadPassiveMarginSumFromStats(base + 2u)
                );
                const float3 oSum = float3(
                    LoadPassiveMarginSumFromStats(base + 4u),
                    LoadPassiveMarginSumFromStats(base + 5u),
                    LoadPassiveMarginSumFromStats(base + 6u)
                );
                const float3 coastSum = float3(
                    LoadPassiveMarginSumFromStats(base + 8u),
                    LoadPassiveMarginSumFromStats(base + 9u),
                    LoadPassiveMarginSumFromStats(base + 10u)
                );
                const float coherence = length(coastSum) / (PassiveMarginScale * float(coastEdges));

                if (length(cSum) > 1.0f && length(oSum) > 1.0f && coherence >= Globals.PlanetConfig.PassiveCollapseMinCoherence)
                {
                    passiveKey = (uint(oldN) << 5u) | (31u - plate);
                }
            }
        }

        const uint bestPassiveKey = Group32ReduceMax(plate, passiveKey);

        if (bestPassiveKey != 0u)
        {
            collapseSource = 31u - (bestPassiveKey & 31u);

            if (plate == 0u)
            {
                const uint base = collapseSource * PassiveMarginStride;
                collapseContDir = normalize(float3(
                    LoadPassiveMarginSumFromStats(base + 0u),
                    LoadPassiveMarginSumFromStats(base + 1u),
                    LoadPassiveMarginSumFromStats(base + 2u)
                ));
                collapseOceanDir = normalize(float3(
                    LoadPassiveMarginSumFromStats(base + 4u),
                    LoadPassiveMarginSumFromStats(base + 5u),
                    LoadPassiveMarginSumFromStats(base + 6u)
                ));
                const float3 coastAxisSum = float3(
                    LoadPassiveMarginSumFromStats(base + 8u),
                    LoadPassiveMarginSumFromStats(base + 9u),
                    LoadPassiveMarginSumFromStats(base + 10u)
                );
                const float coastAxisLen = length(coastAxisSum);
                const float3 rawTangent = collapseOceanDir - dot(collapseOceanDir, collapseContDir) * collapseContDir;

                if (coastAxisLen > 1.0e-5f && length(rawTangent) > 1.0e-5f)
                {
                    const float3x4 sourceRot4 = LoadRotationRW(collapseSource);
                    const float3x3 sourceRotation = float3x3(sourceRot4[0].xyz, sourceRot4[1].xyz, sourceRot4[2].xyz);
                    collapseAxis = normalize(mul(sourceRotation, coastAxisSum / coastAxisLen));
                    collapses = true;
                }
            }

            collapses = Group32BroadcastFirstBool(plate, collapses);
        }
    }

    if (isPlate)
    {
        const bool reset = splits && (plate == sourcePlate || plate == targetPlate);
        PlateStats.Store(riftStateBase + plate, int(asuint(reset ? 0.0f : incubation)));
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
        const float4 sourcePoleRate = LoadPoleRatesRW(collapseSource);
        const float3 sourceSpin = sourcePoleRate.xyz * sourcePoleRate.w;
        const float3 collapseSpin = sourceSpin + collapseAxis * (Globals.PlanetConfig.PassiveCollapseSpeedKmPerMy * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm);
        const float collapseRate = length(collapseSpin);
        const float maxRate = Globals.PlanetConfig.MaximumPlateSpeed * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm;
        const float3 targetPole = (collapseRate > 1.0e-12f) ? (collapseSpin / collapseRate) : collapseAxis;
        StorePoleRates(targetPlate, float4(targetPole, min(collapseRate, maxRate)));
        PlateRift.Store(targetPlate, float4(collapseAxis, timeMy - Globals.PlanetConfig.PassiveCollapsePushOffsetMy));
        PlateStats.Store(riftStateBase + plateCount + targetPlate, int(RiftModePassiveCollapse));

        const float3x4 collapseRot = LoadRotationRW(collapseSource);
        StoreRotation(targetPlate, collapseRot[0], collapseRot[1], collapseRot[2]);

        StorePlateCapCenter(collapseSource, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
        StorePlateCapCenter(targetPlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));

        RiftJob.Store(RiftJobActive, 1u);
        RiftJob.Store(RiftJobSource, collapseSource);
        RiftJob.Store(RiftJobTarget, targetPlate);
        RiftJob.Store(RiftJobSeed, 0u);
        StoreRiftVector(RiftJobFirst, collapseContDir);
        StoreRiftVector(RiftJobSecond, collapseOceanDir);
        RiftJob.Store(RiftJobOutcome, RiftOutcomePassiveCollapse);
        RiftJob.Store(RiftJobMode, RiftModePassiveCollapse);

        RiftJob.Store(RiftJobDispatchBase + 0u, (pointCount + 63u) / 64u);
        RiftJob.Store(RiftJobDispatchBase + 1u, 1u);
        RiftJob.Store(RiftJobDispatchBase + 2u, 1u);
        return;
    }

    StorePoleRates(targetPlate, float4(axis, slowRate));
    StorePoleRates(sourcePlate, float4(-axis, slowRate));
    PlateRift.Store(targetPlate, float4(axis, timeMy));
    PlateRift.Store(sourcePlate, float4(-axis, timeMy));
    PlateStats.Store(riftStateBase + plateCount + targetPlate, int(RiftModeContinental));

    // the new half starts in the frame of the old plate, so each moved cell keeps its index
    const float3x4 sourceRot = LoadRotationRW(sourcePlate);
    StoreRotation(targetPlate, sourceRot[0], sourceRot[1], sourceRot[2]);

    // both caps are stale: CountLiveCellsCS scans both plates in full next step
    StorePlateCapCenter(sourcePlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));
    StorePlateCapCenter(targetPlate, float4(0.0f, 0.0f, 0.0f, PlateCapNone));

    RiftJob.Store(RiftJobActive, 1u);
    RiftJob.Store(RiftJobSource, sourcePlate);
    RiftJob.Store(RiftJobTarget, targetPlate);
    RiftJob.Store(RiftJobSeed, riftSeed);
    StoreRiftVector(RiftJobFirst, cutNormal);
    StoreRiftVector(RiftJobSecond, float3(0.0f, 0.0f, 0.0f));
    RiftJob.Store(RiftJobOutcome, RiftOutcomeCompleted);
    RiftJob.Store(RiftJobMode, RiftModeContinental);

    RiftJob.Store(RiftJobDispatchBase + 0u, (pointCount + 63u) / 64u);
    RiftJob.Store(RiftJobDispatchBase + 1u, 1u);
    RiftJob.Store(RiftJobDispatchBase + 2u, 1u);
}

// one thread for each cell of the source plate
