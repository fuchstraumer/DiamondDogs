implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;

// Advances plate Euler poles, angular rates, and plate-to-world rotation matrices on the GPU
// from Pass 6 torque sums, then clears all per-plate and per-pair atomic counters for the next tick.
// Reference: tectonics.MovePlates + tectonics.RotationMatrix (applications/PlanetLab/planetlab/tectonics.py).
// Dispatch: 1 workgroup (thread count = 1, or >= PlateCount). Uses no wave ops, so it is wave-size agnostic.

struct MovePlatesParams
{
    float Time;
    // DecideRiftCS (Rift.slang) splits plates only when this is not zero
    uint RiftEnabled;
};

ConstantBuffer<MovePlatesParams> MovePlatesConstants;

static const uint MovePlatesGroupSize = 32u;
// remove constants below asap
static const float KeelDragOLD = 1.5f;
static const float SlabPullSpeedOLD = 0.010f;
// many of these should also be moved to uniforms!
static const float PlateDragTime = 10.0f;
static const float SlabFreeSpeed = 10.0f;
static const float RiftSlowSpeed = 5.0f;
static const float RiftFastSpeed = 20.0f;
static const float RiftSlowTime = 20.0f;
static const float RiftPushTime = 100.0f;
static const float PullScaleInv = 1.0f / 4096.0f;
static const float BrakeWeightScaleInv = 1.0f / BrakeWeightScale;
static const float BrakeSpinScaleInv = 1.0f / BrakeSpinScale;
static const uint PlateBrakeRowStride = 3u;
static const uint PlateBrakeSpinRowOffset = 0u;
static const uint PlateBrakeDiagRowOffset = 1u;
static const uint PlateBrakeOffDiagRowOffset = 2u;

void LoadPlateBrakeRows(in uint plate, out int4 spinRow, out int4 diagRow, out int4 offDiagRow)
{
    // *ROW* stride here, as MovePlates.slang is seeing PlateBrakesRW in 4x3 layout compared to TorqueSums.slang!
    const uint base = plate * PlateBrakeRowStride;
    spinRow = PlateBrakeRW.Load(base + PlateBrakeSpinRowOffset);
    diagRow = PlateBrakeRW.Load(base + PlateBrakeDiagRowOffset);
    offDiagRow = PlateBrakeRW.Load(base + PlateBrakeOffDiagRowOffset);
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

[shader("compute")]
[numthreads(MovePlatesGroupSize, 1, 1)]
void MovePlatesAndClearCountersCS(uint3 threadId : SV_DispatchThreadID)
{
    const uint plateCount = StepParams.PlateCount;
    const float dt = StepParams.TimeStepMy;

    for (uint plate = threadId.x; plate < plateCount; plate += MovePlatesGroupSize)
    {
        // 1. Read Pass 6 torque sums and plate cell counts
        const uint counterBase = plate * 4u;
        const uint pullBase = plate * 3u;
        const int cellCount = PlateCounters.Load(counterBase + 3u);
        const uint continentalCount = PlateContinentalCount.Load(plate);
        float3 pull = float3(
            float(PlatePull.Load(pullBase + 0u)),
            float(PlatePull.Load(pullBase + 1u)),
            float(PlatePull.Load(pullBase + 2u))
        ) * PullScaleInv;

        // Slab memory: the slabs of the last few SlabSinkTimeMy still pull. The memory decays as they sink, takes this
        // step's flux, and is kept in the plate frame; an empty slot forgets it, so a reused slot starts clean.
        const float3x3 frameBefore = float3x3(
            RotationsRW.Load(plate * 3u + 0u).xyz,
            RotationsRW.Load(plate * 3u + 1u).xyz,
            RotationsRW.Load(plate * 3u + 2u).xyz
        );
        float3 slabMemory = 0.0f.xxx;

        if (ShapingConstants.SlabSinkTimeMy > 0.0f && cellCount > 0)
        {
            const float3 flux = float3(
                float(PlateSlabFlux.Load(pullBase + 0u)),
                float(PlateSlabFlux.Load(pullBase + 1u)),
                float(PlateSlabFlux.Load(pullBase + 2u))
            ) * (1.0f / SlabFluxScale);
            const float keep = exp(-dt * MantleVigor / ShapingConstants.SlabSinkTimeMy);
            slabMemory = PlateSlabMemory.Load(plate).xyz * keep + flux;
            pull += mul(frameBefore, slabMemory);
        }

        PlateSlabMemory.Store(plate, float4(slabMemory, 0.0f));

        // 2. Torque balance: drive (slab pull + rift push) vs area-scaled basal/keel drag + 3x3 collision brake.
        const float areaCells = max(float(cellCount), 1.0f);
        const float areaFraction = areaCells / max(float(StepParams.PointCount), 1.0f);
        const float clampedArea = max(areaFraction, max(ShapingConstants.MinDragAreaFraction, 1.0e-4f));
        const float referenceArea = max(ShapingConstants.DragReferenceAreaFraction, 1.0e-4f);
        const float areaScale = (ShapingConstants.BasalDragAreaExponent > 0.0f) ?
                                pow(clampedArea / referenceArea, ShapingConstants.BasalDragAreaExponent) :
                                1.0f;

        const float continentalShare = float(continentalCount) / areaCells;
        const float basalDrag = areaScale * (1.0f + ShapingConstants.KeelDragScale * continentalShare);

        const float4 plateRift = PlateRiftIn.Load(plate);
        const float riftAge = (MovePlatesConstants.Time - plateRift.w) * MantleVigor;
        const float riftPush = (riftAge < RiftSlowTime) ?
                                RiftSlowSpeed :
                                ((riftAge < RiftPushTime) ? RiftFastSpeed : 0.0f);
        
        int4 spinRow;
        int4 diagRow;
        int4 offDiagRow;
        // right now, the old path pays for the 4x3 load but that's fine: it's the fallback path, and will be removed
        LoadPlateBrakeRows(plate, spinRow, diagRow, offDiagRow);
        const float brakeWeight = max(float(spinRow.w) * BrakeWeightScaleInv, 0.0f);
        
        float3 balance = 0.0f.xxx;
        if (brakeWeight <= 0.0f)
        {
            // bit exact legacy expression when collision braking disabled
            balance = (pull * SlabPullSpeedOLD / basalDrag + plateRift.xyz * riftPush) * (MantleVigor / PlanetRadiusKm);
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
            const float3 rhsKmMy = (pull * SlabPullSpeedOLD + plateRift.xyz * (riftPush * basalDrag)) * MantleVigor + brakeSpinKmMy;
            balance = SolveSymmetric3x3(mDiag, mOffDiag, rhsKmMy) / PlanetRadiusKm;
        }

        // Diagnostics only (DiagPlateForces in Bindings.slang). Each vector is a rotation vector times the radius, in
        // km/My: the slab and rift terms of the legacy balance, and the balance that the solve found.
        const uint diagBase = plate * DiagPlateForceRows;
        DiagPlateForces.Store(diagBase + 0u, float4(pull * (SlabPullSpeedOLD * MantleVigor / basalDrag), basalDrag));
        DiagPlateForces.Store(diagBase + 1u, float4(plateRift.xyz * (riftPush * MantleVigor), brakeWeight));
        DiagPlateForces.Store(diagBase + 2u, float4(balance * PlanetRadiusKm, float(cellCount)));
        DiagPlateForces.Store(diagBase + 3u, float4(continentalShare, riftAge, areaScale, 0.0f));

        const float4 poleRate = PoleRatesRW.Load(plate);
        float3 spin = poleRate.xyz * poleRate.w;
        // clamp jacobi relaxation <= 0.5 when collision braking is active so strongly coupled pairs don't oscillate!
        const float maxAlpha = (brakeWeight > 0.0f) ? 0.5f : 1.0f;
        spin += (balance - spin) * min(dt * MantleVigor / PlateDragTime, maxAlpha);

        const float rawRate = length(spin);
        const float normMantleVigor = MantleVigor / PlanetRadiusKm;
        const float lowRate = ShapingConstants.MinPlateSpeedKmPerMy * normMantleVigor;
        const float highRate = MaximumPlateSpeed * normMantleVigor;

        const float3 newPole = (rawRate > 1.0e-12f) ? spin / rawRate.xxx : poleRate.xyz;
        const float newRate = clamp(rawRate, lowRate, highRate);
        PoleRatesRW.Store(plate, float4(newPole, newRate));

        // 3. Advance plate-to-world rotation matrix: R_next = R(newPole, newRate * dt) * R
        const uint rotBase = plate * 3u;
        const float3x3 currentRot = float3x3(
            RotationsRW.Load(rotBase + 0u).xyz,
            RotationsRW.Load(rotBase + 1u).xyz,
            RotationsRW.Load(rotBase + 2u).xyz
        );
        const float3x3 deltaRot = RodriguesRotation(newPole, newRate * dt);
        const float3x3 nextRot = Reorthogonalize(mul(deltaRot, currentRot));

        RotationsRW.Store(rotBase + 0u, float4(nextRot[0], 0.0f));
        RotationsRW.Store(rotBase + 1u, float4(nextRot[1], 0.0f));
        RotationsRW.Store(rotBase + 2u, float4(nextRot[2], 0.0f));

        // 4. Clear per-plate atomic counters for the next tick
        PlateLiveCursor.Store(plate, 0u);
        PlateFrontPointCount.Store(plate, 0u);
        PlateFrontPointCursor.Store(plate, 0u);
        PlateContinentalCount.Store(plate, 0u);
        PlateCounters.Store(counterBase + 0u, 0);
        PlateCounters.Store(counterBase + 1u, 0);
        PlateCounters.Store(counterBase + 2u, 0);
        PlateCounters.Store(counterBase + 3u, 0);
        PlatePositionHigh.Store(counterBase + 0u, 0);
        PlatePositionHigh.Store(counterBase + 1u, 0);
        PlatePositionHigh.Store(counterBase + 2u, 0);
        PlatePull.Store(pullBase + 0u, 0);
        PlatePull.Store(pullBase + 1u, 0);
        PlatePull.Store(pullBase + 2u, 0);
        PlateSlabFlux.Store(pullBase + 0u, 0);
        PlateSlabFlux.Store(pullBase + 1u, 0);
        PlateSlabFlux.Store(pullBase + 2u, 0);

        const uint brakeRowBase = plate * PlateBrakeRowStride;
        for (uint slot = 0u; slot < PlateBrakeRowStride; ++slot)
        {
            // zero all rows of the PlateBrakeRW buffer for the current plate (int4x3 block)
            PlateBrakeRW.Store(brakeRowBase + slot, 0.xxxx);
        }
    }

    // 5. Clear P * P ocean-overlap and continental-collision pair counters for the next tick
    const uint pairCount = plateCount * plateCount;
    for (uint pair = threadId.x; pair < pairCount; pair += MovePlatesGroupSize)
    {
        PairVotes.Store(pair, 0u);
        LowVotes.Store(pair, 0u);
        CollisionPairCount.Store(pair, 0u);
        CollisionPairSpeedSum.Store(pair, 0u);
        CollisionPairDeepCount.Store(pair, 0u);
    }

    if (threadId.x == 0u)
    {
        TileAllocator.Store(TileSlotReturned, 0);
    }
}
