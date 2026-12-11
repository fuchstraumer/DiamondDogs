implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Boundaries.Classify;

// Advances plate Euler poles, angular rates, and plate-to-world rotation matrices on the GPU
// from Pass 6 torque sums. ClearStepCountersCS clears per-step plate/pair/tile-return counters for the next tick.
// Reference: tectonics.MovePlates + tectonics.RotationMatrix (applications/PlanetLab/planetlab/tectonics.py).
// Dispatch: 1 workgroup (thread count = 1, or >= PlateCount). Uses no wave ops, so it is wave-size agnostic.

static const uint MovePlatesGroupSize = 32u;
static const uint ClearCountersGroupSize = 64u;
static const float PullScaleInv = 1.0f / 4096.0f;
static const float BrakeWeightScaleInv = 1.0f / BrakeWeightScale;
static const float BrakeSpinScaleInv = 1.0f / BrakeSpinScale;

void LoadPlateBrakeStats(in uint plate, out int4 spinRow, out int3 diagRow, out int3 offDiagRow)
{
    const uint rowBase = plate * PlateStatVecRowStride;
    spinRow = PlateStatsVecIn.Load(rowBase + PlateStatVecRowBrakeSpin);
    diagRow = PlateStatsVecIn.Load(rowBase + PlateStatVecRowBrakeP0).xyz;
    offDiagRow = PlateStatsVecIn.Load(rowBase + PlateStatVecRowBrakeP1).xyz;
}

float3x3 RodriguesRotation(in float3 pole, in float angle)
{
    float s, c;
    sincos(angle, s, c);
    const float t = 1.0f - c;

    return float3x3(
        c + t * pole.x * pole.x, t * pole.x * pole.y - s * pole.z, t * pole.x * pole.z + s * pole.y,
        t * pole.y * pole.x + s * pole.z, c + t * pole.y * pole.y,          t * pole.y * pole.z - s * pole.x,
        t * pole.z * pole.x - s * pole.y, t * pole.z * pole.y + s * pole.x, c + t * pole.z * pole.z
    );
}

float3x3 Reorthogonalize(in float3x3 mat)
{
    const float3 r0 = normalize(mat[0]);
    const float3 r1 = normalize(mat[1] - dot(mat[1], r0) * r0);
    const float3 r2 = cross(r0, r1);
    return float3x3(r0, r1, r2);
}

// Solves symmetric positive-definite M * x = b, where M = [[m00, m01, m02], [m01, m11, m12], [m02, m12, m22]]
// aka, my head hurts
internal float3 SolveSymmetric3x3(in float3 diag, in float3 off, in float3 b)
{
    // diag = m00, m11, m22 : off = (m01, m02, m12)
    const float c00 = diag.y * diag.z - off.z * off.z;
    const float c01 = off.y * off.z - off.x * diag.z;
    const float c02 = off.x * off.z - diag.y * off.y;
    const float c11 = diag.x * diag.z - off.y * off.y;
    const float c12 = off.x * off.y - diag.x * off.z;
    const float c22 = diag.x * diag.y - off.x * off.x;

    const float determinant = diag.x * c00 + off.x * c01 + off.y * c02;
    const float invDet = 1.0f / max(determinant, 1.0e-12f);

    return float3(
        c00 * b.x + c01 * b.y + c02 * b.z,
        c01 * b.x + c11 * b.y + c12 * b.z,
        c02 * b.x + c12 * b.y + c22 * b.z
    ) * invDet;
}

internal void RunLegacyMovePlates(uint laneId, uint stride)
{
    const uint plateCount = Globals.StepFrame.PlateCount;
    const float dt = Globals.StepFrame.TimeStepMy;

    for (uint plate = laneId; plate < plateCount; plate += stride)
    {
        // 1. Read Pass 6 torque sums and plate cell counts
        const uint rowBase = plate * PlateStatVecRowStride;
        const int cellCount = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosLow).w;
        const uint continentalCount = uint(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosHigh).w);
        float3 pull = float3(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPull).xyz) * PullScaleInv;

        // Slab memory: the slabs of the last few SlabSinkTimeMy still pull. The memory decays as they sink, takes this
        // step's flux, and is kept in the plate frame; an empty slot forgets it, so a reused slot starts clean.
        const float3x4 rotBefore4 = LoadRotationRW(plate);
        const float3x3 frameBefore = float3x3(rotBefore4[0].xyz, rotBefore4[1].xyz, rotBefore4[2].xyz);
        float3 slabMemory = 0.0f.xxx;

        if (Globals.PlanetConfig.SlabSinkTimeMy > 0.0f && cellCount > 0)
        {
            const float3 flux = float3(PlateStatsVecIn.Load(rowBase + PlateStatVecRowSlabFlux).xyz) * (1.0f / SlabFluxScale);
            const float keep = exp(-dt * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.SlabSinkTimeMy);
            slabMemory = PlateSlabMemory.Load(plate).xyz * keep + flux;
            pull += mul(frameBefore, slabMemory);
        }
        else if (cellCount > 0)
        {
            // Track E4: persistent per-chain slab pull from capped EdgeChainState[ChainStateSlabLengthKm].
            // Pulls the downgoing plate toward the trench centroid even when local convergence briefly pauses.
            const int4 posLow = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosLow);
            const int4 posHigh = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosHigh);
            const float3 positionSum = float3(
                WideSumToFloat(posLow.x, posHigh.x),
                WideSumToFloat(posLow.y, posHigh.y),
                WideSumToFloat(posLow.z, posHigh.z)
            ) * (1.0f / 16384.0f);
            const float3 centroidLocal = positionSum / float(cellCount);
            const float3 centroidWorld = mul(frameBefore, centroidLocal);
            const float cellKm = Globals.PlanetConfig.PlanetRadiusKm * sqrt(4.0f * Pi / float(Globals.StepFrame.PointCount));
            const float fullLengthKm = max(Globals.PlanetConfig.SlabFullLengthKm, 1.0f);

            for (uint slot = 0u; slot < EdgeChainSlots; ++slot)
            {
                const uint stateBase = slot * ChainStateStride;
                const uint kind = EdgeChainStateIn.Load(stateBase + ChainStateKind);

                if (kind == ChainKindFree)
                {
                    continue;
                }

                const float slabLengthKm = asfloat(EdgeChainStateIn.Load(stateBase + ChainStateSlabLengthKm));

                if (slabLengthKm <= 0.0f)
                {
                    continue;
                }

                const uint polarity = EdgeChainStateIn.Load(stateBase + ChainStatePolarity);

                if (polarity != ChainPolarityLowDown && polarity != ChainPolarityHighDown)
                {
                    continue;
                }

                const uint pair = EdgeChainStateIn.Load(stateBase + ChainStatePair);
                const uint downPlate = (polarity == ChainPolarityLowDown) ? (pair & 31u) : ((pair >> 5u) & 31u);

                if (downPlate != plate)
                {
                    continue;
                }

                const uint chainCells = EdgeChainStateIn.Load(stateBase + ChainStateCells);
                const float trenchLengthKm = 0.5f * float(chainCells) * cellKm;
                const float downAgeFactor = asfloat(EdgeChainStateIn.Load(stateBase + ChainStateDownAgeFactor));
                const float lengthFactor = clamp(slabLengthKm / fullLengthKm, 0.0f, 1.0f);
                const float3 chainCenter = float3(
                    asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosX)),
                    asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosY)),
                    asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosZ)));
                const float3 axis = cross(centroidWorld, chainCenter);
                const float axisLen = length(axis);

                if (axisLen > 1.0e-6f)
                {
                    pull += (axis / axisLen) * (trenchLengthKm * downAgeFactor * lengthFactor);
                }
            }
        }

        PlateSlabMemory.Store(plate, float4(slabMemory, 0.0f));

        // 2. Torque balance: drive (slab pull + rift push) vs area-scaled basal/keel drag + 3x3 collision brake.
        const float areaCells = max(float(cellCount), 1.0f);
        const float areaFraction = areaCells / max(float(Globals.StepFrame.PointCount), 1.0f);
        const float clampedArea = max(areaFraction, max(Globals.PlanetConfig.MinDragAreaFraction, 1.0e-4f));
        const float referenceArea = max(Globals.PlanetConfig.DragReferenceAreaFraction, 1.0e-4f);
        const float areaScale = (Globals.PlanetConfig.BasalDragAreaExponent > 0.0f) ?
                                pow(clampedArea / referenceArea, Globals.PlanetConfig.BasalDragAreaExponent) :
                                1.0f;

        const float continentalShare = float(continentalCount) / areaCells;
        const float basalDrag = areaScale * (1.0f + Globals.PlanetConfig.KeelDragScale * continentalShare);

        const float4 plateRift = PlateRiftIn.Load(plate);
        const float riftAge = (Globals.StepFrame.Time - plateRift.w) * Globals.PlanetConfig.MantleVigor;
        const float riftPush = (riftAge < Globals.PlanetConfig.RiftSlowTime) ?
                                Globals.PlanetConfig.RiftSlowSpeed :
                                ((riftAge < Globals.PlanetConfig.RiftPushTime) ? Globals.PlanetConfig.RiftFastSpeed : 0.0f);

        int4 spinRow;
        int3 diagRow;
        int3 offDiagRow;
        LoadPlateBrakeStats(plate, spinRow, diagRow, offDiagRow);
        const float brakeWeight = max(float(spinRow.w) * BrakeWeightScaleInv, 0.0f);

        float3 balance = 0.0f.xxx;
        if (brakeWeight <= 0.0f)
        {
            // bit exact legacy expression when collision braking disabled
            balance = (pull * Globals.PlanetConfig.SlabPullSpeedLegacy / basalDrag + plateRift.xyz * riftPush) * (Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm);
        }
        else
        {
            const float3 brakeSpinKmMy = float3(spinRow.xyz) * BrakeSpinScaleInv;
            const float3 p0 = float3(diagRow.xyz) * BrakeWeightScaleInv;
            const float3 p1 = float3(offDiagRow.xyz) * BrakeWeightScaleInv;

            // M = (basalDrag + brakeWeight) * I - sum(c_i * p_i, p_i^T)
            const float diagBase = basalDrag + brakeWeight;
            const float3 mDiag = float3(diagBase - p0.x, diagBase.xx - p1.xz);
            const float3 mOffDiag = float3(-p0.yz, -p1.y);

            // MantleVigor applies only to slab pull and rift push, brakeSpinKmMy from PoleRatesIn already has it
            const float3 rhsKmMy = (pull * Globals.PlanetConfig.SlabPullSpeedLegacy + plateRift.xyz * (riftPush * basalDrag)) * Globals.PlanetConfig.MantleVigor + brakeSpinKmMy;
            balance = SolveSymmetric3x3(mDiag, mOffDiag, rhsKmMy) / Globals.PlanetConfig.PlanetRadiusKm;
        }

        // Diagnostics only (DiagPlateForces in Bindings.slang). Each vector is a rotation vector times the radius, in
        // km/My: the slab and rift terms of the legacy balance, and the balance that the solve found.
        const uint diagBase = plate * DiagPlateForceRows;
        DiagPlateForces.Store(diagBase + 0u, float4(pull * (Globals.PlanetConfig.SlabPullSpeedLegacy * Globals.PlanetConfig.MantleVigor / basalDrag), basalDrag));
        DiagPlateForces.Store(diagBase + 1u, float4(plateRift.xyz * (riftPush * Globals.PlanetConfig.MantleVigor), brakeWeight));
        DiagPlateForces.Store(diagBase + 2u, float4(balance * Globals.PlanetConfig.PlanetRadiusKm, float(cellCount)));
        DiagPlateForces.Store(diagBase + 3u, float4(continentalShare, riftAge, areaScale, 0.0f));

        const float4 poleRate = LoadPoleRatesRW(plate);
        float3 spin = poleRate.xyz * poleRate.w;
        // clamp jacobi relaxation <= 0.5 when collision braking is active so strongly coupled pairs don't oscillate!
        const float maxAlpha = (brakeWeight > 0.0f) ? 0.5f : 1.0f;
        spin += (balance - spin) * min(dt * Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlateDragTime, maxAlpha);

        const float rawRate = length(spin);
        const float normMantleVigor = Globals.PlanetConfig.MantleVigor / Globals.PlanetConfig.PlanetRadiusKm;
        const float lowRate = Globals.PlanetConfig.MinPlateSpeedKmPerMy * normMantleVigor;
        const float highRate = Globals.PlanetConfig.MaximumPlateSpeed * normMantleVigor;

        const float3 newPole = (rawRate > 1.0e-12f) ? spin / rawRate.xxx : poleRate.xyz;
        const float newRate = clamp(rawRate, lowRate, highRate);
        StorePoleRates(plate, float4(newPole, newRate));

        // 3. Advance plate-to-world rotation matrix: R_next = R(newPole, newRate * dt) * R
        const float3x3 deltaRot = RodriguesRotation(newPole, newRate * dt);
        const float3x3 nextRot = Reorthogonalize(mul(deltaRot, frameBefore));

        StoreRotation(plate,
                      float4(nextRot[0], 0.0f),
                      float4(nextRot[1], 0.0f),
                      float4(nextRot[2], 0.0f));
    }
}

[shader("compute")]
[numthreads(MovePlatesGroupSize, 1, 1)]
void MovePlatesCS(uint3 threadId : SV_DispatchThreadID)
{
    RunLegacyMovePlates(threadId.x, MovePlatesGroupSize);
}

[shader("compute")]
[numthreads(ClearCountersGroupSize, 1, 1)]
void ClearStepCountersCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint plateCount = Globals.StepFrame.PlateCount;
    const uint plateStatWords = plateCount * PlateStatStepStride;

    for (uint word = threadId.x; word < plateStatWords; word += ClearCountersGroupSize)
    {
        PlateStats.Store(word, 0);
    }

    const uint pairStatWords = plateCount * plateCount * PairStatStride;

    for (uint word = threadId.x; word < pairStatWords; word += ClearCountersGroupSize)
    {
        PairStats.Store(word, 0u);
    }

    if (threadId.x == 0u)
    {
        TileAllocator.Store(TileSlotReturned, 0);
    }
}
