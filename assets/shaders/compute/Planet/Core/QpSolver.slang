implementing PlanetLab;
__include Core.Bindings;
__include Core.Types;
__include Core.HEALPix;
__include Boundaries.Classify;

// Track M1a global convex QP plate velocity solver (Projected Gauss-Seidel over ~407 km order-4 HEALPix segments).
//
// Formulation (equatorial velocity u_i = omega_i * R in km/My, so v_i(p) = u_i x p):
//   minimize   sum_i (1/2 u_i^T D_i u_i - tau_i . u_i)
//   subject to:
//     - Continental suture (kind=1): j_s . (u_A - u_B) <= 0,        0 <= lambda_s <= F_max(T, stabilityAge) * L_s
//     - Trench anchor      (kind=2): j_s . u_top <= v_rollback,     0 <= lambda_s <= F_anchor(slab) * L_s
//     - Ridge & transform          : unconstrained (no row; prevents spherical gridlock)
//
// Each active segment is keyed by (kind, plateA, plateB, order-4 HEALPix cell) into a 1024-slot open-addressed
// fixed-point hash table, compacted and bitonic-sorted by key inside one 256-thread workgroup so PGS order and
// warm-starting are 100% deterministic across thread schedules and SUBGROUP_CAP variants.

internal static const uint QpSegmentOrder = 4u;
internal static const uint QpRowKindSuture = 1u;
internal static const uint QpRowKindTrench = 2u;
internal static const uint QpNoSlot = 0xFFFFFFFFu;
internal static const uint QpNoPlate = 32u;

internal static const float QpDragScale = 64.0f;
internal static const float QpDragScaleInv = 1.0f / QpDragScale;
internal static const float QpMantleTauScale = 8.0f;
internal static const float QpMantleTauScaleInv = 1.0f / QpMantleTauScale;
internal static const float QpJacScale = 16384.0f;
internal static const float QpJacScaleInv = 1.0f / QpJacScale;
internal static const float QpSlabScale = 4096.0f;
internal static const float QpSlabScaleInv = 1.0f / QpSlabScale;

// Hager & O'Connell (1981) degree-8 poloidal SH Green's function for slab-graveyard downwelling traction.
// Radial response G_l = (r_s / R)^l / (l * (l + 1)) with r_s / R = 0.80 (~1270 km mid-mantle depth),
// normalized so peak tangential velocity max_theta [K_8(cos theta) * sin theta] = 1.0 at theta = 21.5 deg.
internal static const float SlabGraveyardDecayMy = 150.0f;
internal static const float SlabGraveyardBreakoffMy = 10.0f;
internal static const float SlabGraveyardMergeCos = 0.9659258f; // cos(15 deg)
internal static const float SlabGraveyardFlowKmPerMyPerMkm2 = 3.0f;

internal float EvaluateHagerOConnellK8(float mu)
{
    float k = 5.43518392f;
    k = k * mu + 3.59681288f;
    k = k * mu - 5.21138222f;
    k = k * mu - 2.53621421f;
    k = k * mu + 1.84717442f;
    k = k * mu + 0.82007753f;
    k = k * mu + 0.17149140f;
    k = k * mu + 0.29148123f;
    return k;
}

internal static const uint QpAccJx = 0u;
internal static const uint QpAccJy = 1u;
internal static const uint QpAccJz = 2u;
internal static const uint QpAccCells = 3u;
internal static const uint QpAccThickA = 4u;      // sutures: meters of plate A; trenches: slabFactor * 4096
internal static const uint QpAccThickB = 5u;      // sutures: meters of plate B
internal static const uint QpAccStabAgeA = 6u;    // sutures: tenths of My of plate A
internal static const uint QpAccStabAgeB = 7u;    // sutures: tenths of My of plate B
internal static const uint QpAccOverlaps = 8u;
// Row geometry moments: sum of p (x QpPosScale) and sum of p p^T (x QpMomentScale, xx xy xz yy yz zz).
// The solver takes the boundary length from the spread of the cells along the row tangent, so the width of an
// overlap band does not change the row capacity.
internal static const uint QpAccPosX = 9u;
internal static const uint QpAccMomentXX = 12u;

internal static const float QpPosScale = 16384.0f;
internal static const float QpPosScaleInv = 1.0f / QpPosScale;
internal static const float QpMomentScale = 262144.0f;
internal static const float QpMomentScaleInv = 1.0f / QpMomentScale;

internal static const uint QpSolveGroupSize = 256u;
internal static const uint QpPgsIterations = 24u;

groupshared uint gs_QpCount;
groupshared uint gs_QpKeys[QpMaxSolvedRows];
// Steps 1-2: hash slot index; Steps 4-5: asuint(lambdaMax) (reused to keep total groupshared under 26 KB for 1024 rows)
groupshared uint gs_QpSlotOrMax[QpMaxSolvedRows];

groupshared float3 gs_PlateU[32];
groupshared float3 gs_PlateDinvDiag[32];
groupshared float3 gs_PlateDinvOff[32];
groupshared float3 gs_PlateUnconSlab[32];
groupshared float3 gs_PlateRiftKmMy[32];
groupshared float4 gs_PlateMeta[32];       // x=basalDrag, y=contShare, z=riftAge, w=areaScale
groupshared int gs_PlateCells[32];
groupshared float gs_PlateImpulseSum[32];

groupshared float3 gs_RowJ[QpMaxSolvedRows];
groupshared float gs_RowLambda[QpMaxSolvedRows];
// trench rows: allowed overriding advance (km/My); suture rows: lower tensile bound lambdaMin (<= 0)
groupshared float gs_RowTarget[QpMaxSolvedRows];
groupshared uint gs_PrevCount;
groupshared float4 gs_Graveyard[QpGraveyardMaxSources];
groupshared uint gs_GraveyardCount;

internal uint PackQpRowKey(uint kind, uint plateA, uint plateB, uint coarseCell)
{
    return ((kind & 3u) << 22u) | ((plateA & 31u) << 17u) | ((plateB & 31u) << 12u) | (coarseCell & 0xFFFu);
}

internal uint UnpackQpRowKind(uint key)
{
    return (key >> 22u) & 3u;
}

internal uint UnpackQpRowPlateA(uint key)
{
    return (key >> 17u) & 31u;
}

internal uint UnpackQpRowPlateB(uint key)
{
    return (key >> 12u) & 31u;
}

internal uint QpHashKey(uint key)
{
    key ^= key >> 16u;
    key *= 0x7feb352du;
    key ^= key >> 15u;
    key *= 0x846ca68bu;
    key ^= key >> 16u;
    return key;
}

internal uint FindOrInsertQpSlot(uint key)
{
    uint slot = QpHashKey(key) & (QpTableSize - 1u);

    for (uint probe = 0u; probe < QpTableSize; ++probe)
    {
        const int existing = QpWorkspace.CompareExchange(slot, 0, int(key));

        if (existing == 0 || existing == int(key))
        {
            return slot;
        }

        slot = (slot + 1u) & (QpTableSize - 1u);
    }

    return QpNoSlot;
}

internal void WaveAddPlateDrag(uint plate, int w, int3 m0, int3 m1, int3 mantleTau)
{
    if (SUBGROUP_CAP >= 1u)
    {
        while (true)
        {
            const uint leader = WaveReadLaneFirst(plate);
            const bool match = (leader == plate);
            const int sumW = WaveActiveSum(match ? w : 0);
            const int3 sumM0 = WaveActiveSum(match ? m0 : 0.xxx);
            const int3 sumM1 = WaveActiveSum(match ? m1 : 0.xxx);
            const int3 sumTau = WaveActiveSum(match ? mantleTau : 0.xxx);

            if (match && WavePrefixCountBits(match) == 0u)
            {
                const uint base = QpPlateDragBase + plate * QpPlateDragStride;
                QpWorkspace.Add(base + 0u, sumW);
                QpWorkspace.Add(base + 1u, sumM0.x);
                QpWorkspace.Add(base + 2u, sumM0.y);
                QpWorkspace.Add(base + 3u, sumM0.z);
                QpWorkspace.Add(base + 4u, sumM1.x);
                QpWorkspace.Add(base + 5u, sumM1.y);
                QpWorkspace.Add(base + 6u, sumM1.z);
                QpWorkspace.Add(base + 7u, sumTau.x);
                QpWorkspace.Add(base + 8u, sumTau.y);
                QpWorkspace.Add(base + 9u, sumTau.z);
            }

            if (match)
            {
                break;
            }
        }

        return;
    }

    const uint base = QpPlateDragBase + plate * QpPlateDragStride;
    QpWorkspace.Add(base + 0u, w);
    QpWorkspace.Add(base + 1u, m0.x);
    QpWorkspace.Add(base + 2u, m0.y);
    QpWorkspace.Add(base + 3u, m0.z);
    QpWorkspace.Add(base + 4u, m1.x);
    QpWorkspace.Add(base + 5u, m1.y);
    QpWorkspace.Add(base + 6u, m1.z);
    QpWorkspace.Add(base + 7u, mantleTau.x);
    QpWorkspace.Add(base + 8u, mantleTau.y);
    QpWorkspace.Add(base + 9u, mantleTau.z);
}

internal void AddQpRowGeometry(uint base, float3 worldPos, float3 jac)
{
    const int3 intJ = int3(round(jac * QpJacScale));
    QpWorkspace.Add(base + QpAccJx, intJ.x);
    QpWorkspace.Add(base + QpAccJy, intJ.y);
    QpWorkspace.Add(base + QpAccJz, intJ.z);
    QpWorkspace.Add(base + QpAccCells, 1);

    const int3 intP = int3(round(worldPos * QpPosScale));
    QpWorkspace.Add(base + QpAccPosX + 0u, intP.x);
    QpWorkspace.Add(base + QpAccPosX + 1u, intP.y);
    QpWorkspace.Add(base + QpAccPosX + 2u, intP.z);

    const float3 diag = worldPos * worldPos;
    const float3 off = float3(worldPos.x * worldPos.y, worldPos.x * worldPos.z, worldPos.y * worldPos.z);
    QpWorkspace.Add(base + QpAccMomentXX + 0u, int(round(diag.x * QpMomentScale)));
    QpWorkspace.Add(base + QpAccMomentXX + 1u, int(round(off.x * QpMomentScale)));
    QpWorkspace.Add(base + QpAccMomentXX + 2u, int(round(off.y * QpMomentScale)));
    QpWorkspace.Add(base + QpAccMomentXX + 3u, int(round(diag.y * QpMomentScale)));
    QpWorkspace.Add(base + QpAccMomentXX + 4u, int(round(off.z * QpMomentScale)));
    QpWorkspace.Add(base + QpAccMomentXX + 5u, int(round(diag.z * QpMomentScale)));
}

// Boundary length (km) of one row: the cells spread along the row tangent t. For n cells on a line with spacing c,
// the variance along t is c^2 (n^2 - 1) / 12, so sqrt(12 var + c^2) = n c, whatever the width of the band.
internal float QpRowLengthKm(uint accBase, uint cells, float3 tangent, float cellKm, float radiusKm)
{
    const float invCells = 1.0f / float(cells);
    const float3 meanP = float3(
        float(QpWorkspaceIn.Load(accBase + QpAccPosX + 0u)),
        float(QpWorkspaceIn.Load(accBase + QpAccPosX + 1u)),
        float(QpWorkspaceIn.Load(accBase + QpAccPosX + 2u))) * (QpPosScaleInv * invCells);
    const float momentScale = QpMomentScaleInv * invCells;
    const float mxx = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 0u)) * momentScale;
    const float mxy = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 1u)) * momentScale;
    const float mxz = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 2u)) * momentScale;
    const float myy = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 3u)) * momentScale;
    const float myz = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 4u)) * momentScale;
    const float mzz = float(QpWorkspaceIn.Load(accBase + QpAccMomentXX + 5u)) * momentScale;
    const float3 mt = MulSymmetric3x3(float3(mxx, myy, mzz), float3(mxy, mxz, myz), tangent);
    const float meanT = dot(meanP, tangent);
    const float variance = max(dot(tangent, mt) - meanT * meanT, 0.0f);
    const float cellRad = cellKm / radiusKm;
    return sqrt(12.0f * variance + cellRad * cellRad) * radiusKm;
}

internal void InvertSymmetric3x3(in float3 diag, in float3 off, out float3 invDiag, out float3 invOff)
{
    const float c00 = diag.y * diag.z - off.z * off.z;
    const float c01 = off.y * off.z - off.x * diag.z;
    const float c02 = off.x * off.z - diag.y * off.y;
    const float c11 = diag.x * diag.z - off.y * off.y;
    const float c12 = off.x * off.y - diag.x * off.z;
    const float c22 = diag.x * diag.y - off.x * off.x;

    const float det = diag.x * c00 + off.x * c01 + off.y * c02;
    const float invDet = 1.0f / max(det, 1.0e-12f);

    invDiag = float3(c00, c11, c22) * invDet;
    invOff = float3(c01, c02, c12) * invDet;
}

internal float3 MulSymmetric3x3(in float3 diag, in float3 off, in float3 v)
{
    return float3(
        diag.x * v.x + off.x * v.y + off.y * v.z,
        off.x * v.x + diag.y * v.y + off.z * v.z,
        off.y * v.x + off.z * v.y + diag.z * v.z
    );
}

internal float LookupWarmLambda(uint key, uint prevCount)
{
    uint lo = 0u;
    uint hi = prevCount;

    while (lo < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        const uint midKey = QpWarmState.Load(4u + mid * 2u + 0u);

        if (midKey == key)
        {
            return asfloat(QpWarmState.Load(4u + mid * 2u + 1u));
        }

        if (midKey < key)
        {
            lo = mid + 1u;
        }
        else
        {
            hi = mid;
        }
    }

    return 0.0f;
}

// True when the last solve held the suture row of (lowPlate, highPlate) at worldPoint's segment at its compression
// limit: the suture yields there, so the weaker side shortens. A suture below its limit is locked and does not blunt.
internal bool IsSutureYielding(uint lowPlate, uint highPlate, uint worldPoint)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const uint coarseShift = (order > QpSegmentOrder) ? (2u * (order - QpSegmentOrder)) : 0u;
    const uint key = PackQpRowKey(QpRowKindSuture, lowPlate, highPlate, (worldPoint >> coarseShift) & 0xFFFu);
    uint lo = 0u;
    uint hi = min(QpWarmState.Load(0u), QpMaxSolvedRows);

    while (lo < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        const uint midKey = QpWarmState.Load(4u + mid * 2u + 0u);

        if (midKey == key)
        {
            const float lambda = asfloat(QpWarmState.Load(4u + mid * 2u + 1u));
            const float lambdaMax = asfloat(QpWarmState.Load(QpWarmDiagBase + mid * QpWarmDiagStride));
            return lambdaMax > 0.0f && lambda >= 0.999f * lambdaMax;
        }

        if (midKey < key)
        {
            lo = mid + 1u;
        }
        else
        {
            hi = mid;
        }
    }

    return false;
}

// True when the last solve held the suture row of (lowPlate, highPlate) at worldPoint's segment in compression
// (lambda > 0). Used by ClassifyGap to prevent 1-cell suture pockets from spawning fresh oceanic crust.
internal bool IsSutureCompressive(uint lowPlate, uint highPlate, uint worldPoint)
{
    const uint order = Globals.StepFrame.HealpixOrder;
    const uint coarseShift = (order > QpSegmentOrder) ? (2u * (order - QpSegmentOrder)) : 0u;
    const uint key = PackQpRowKey(QpRowKindSuture, lowPlate, highPlate, (worldPoint >> coarseShift) & 0xFFFu);
    uint lo = 0u;
    uint hi = min(QpWarmState.Load(0u), QpMaxSolvedRows);

    while (lo < hi)
    {
        const uint mid = (lo + hi) >> 1u;
        const uint midKey = QpWarmState.Load(4u + mid * 2u + 0u);

        if (midKey == key)
        {
            const float lambda = asfloat(QpWarmState.Load(4u + mid * 2u + 1u));
            return lambda > 0.0f;
        }

        if (midKey < key)
        {
            lo = mid + 1u;
        }
        else
        {
            hi = mid;
        }
    }

    return false;
}
[shader("compute")]
[numthreads(256, 1, 1)]
void QpClearCS(uint3 threadId : SV_DispatchThreadID)
{
    for (uint word = threadId.x; word < QpWorkspaceWords; word += 256u)
    {
        QpWorkspace.Store(word, 0);
    }

    for (uint word = threadId.x; word < SutureBankWords; word += 256u)
    {
        SutureVolumeBank.Store(word, 0u);
    }

    // Update persistent slab-graveyard point sources deterministically on lane 0 from EdgeChainStateIn.
    if (threadId.x == 0u && Globals.PlanetConfig.QpSolverEnabled != 0u)
    {
        const float dt = Globals.StepFrame.TimeStepMy;
        const float decay = exp(-dt / SlabGraveyardDecayMy);
        const float sinkTimeMy = (Globals.PlanetConfig.SlabSinkTimeMy > 0.0f) ? Globals.PlanetConfig.SlabSinkTimeMy : 50.0f;
        const float cellKm = Globals.PlanetConfig.PlanetRadiusKm * sqrt(4.0f * Pi / float(Globals.StepFrame.PointCount));

        float4 sources[QpGraveyardMaxSources];

        for (uint i = 0u; i < QpGraveyardMaxSources; ++i)
        {
            const uint gBase = QpGraveyardBase + i * QpGraveyardStride;
            float4 s = float4(
                asfloat(QpWarmState.Load(gBase + 0u)),
                asfloat(QpWarmState.Load(gBase + 1u)),
                asfloat(QpWarmState.Load(gBase + 2u)),
                asfloat(QpWarmState.Load(gBase + 3u)) * decay);

            if (s.w < 0.01f)
            {
                s = 0.0f.xxxx;
            }

            sources[i] = s;
        }

        for (uint slot = 0u; slot < EdgeChainSlots; ++slot)
        {
            const uint stateBase = slot * ChainStateStride;
            const uint kind = EdgeChainStateIn.Load(stateBase + ChainStateKind);

            if (kind == ChainKindFree)
            {
                continue;
            }

            const float slabLengthKm = asfloat(EdgeChainStateIn.Load(stateBase + ChainStateSlabLengthKm));
            const uint chainCells = EdgeChainStateIn.Load(stateBase + ChainStateCells);

            if (slabLengthKm <= 10.0f || chainCells == 0u)
            {
                continue;
            }

            const float3 center = float3(
                asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosX)),
                asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosY)),
                asfloat(EdgeChainStateIn.Load(stateBase + ChainStatePosZ)));
            const float centerLen = length(center);

            if (centerLen < 1.0e-4f)
            {
                continue;
            }

            const float3 unitCenter = center / centerLen;
            const float trenchLengthKm = 0.5f * float(chainCells) * cellKm;
            const float downAgeFactor = asfloat(EdgeChainStateIn.Load(stateBase + ChainStateDownAgeFactor));
            // Active slabs feed the lower mantle over sinkTimeMy; plugged/detached slabs drop over breakoff time.
            const float sinkRate = (downAgeFactor < 0.1f) ? (1.0f / SlabGraveyardBreakoffMy) : (1.0f / sinkTimeMy);
            const float dMassMkm2 = (slabLengthKm * trenchLengthKm * 1.0e-6f) * min(dt * sinkRate, 1.0f);

            if (dMassMkm2 <= 0.0f)
            {
                continue;
            }

            int mergeIdx = -1;
            float bestDot = SlabGraveyardMergeCos;
            int emptyIdx = -1;
            int weakestIdx = 0;
            float weakestMass = 1.0e30f;

            for (uint i = 0u; i < QpGraveyardMaxSources; ++i)
            {
                const float mass = sources[i].w;

                if (mass <= 0.0f)
                {
                    if (emptyIdx < 0)
                    {
                        emptyIdx = int(i);
                    }

                    continue;
                }

                const float d = dot(sources[i].xyz, unitCenter);

                if (d > bestDot)
                {
                    bestDot = d;
                    mergeIdx = int(i);
                }

                if (mass < weakestMass)
                {
                    weakestMass = mass;
                    weakestIdx = int(i);
                }
            }

            if (mergeIdx >= 0)
            {
                const float4 cur = sources[mergeIdx];
                const float newMass = cur.w + dMassMkm2;
                const float3 blended = cur.xyz * cur.w + unitCenter * dMassMkm2;
                const float bLen = length(blended);
                sources[mergeIdx] = float4((bLen > 1.0e-5f) ? (blended / bLen) : unitCenter, newMass);
            }
            else if (emptyIdx >= 0)
            {
                sources[emptyIdx] = float4(unitCenter, dMassMkm2);
            }
            else if (dMassMkm2 > weakestMass)
            {
                sources[weakestIdx] = float4(unitCenter, dMassMkm2);
            }
        }

        for (uint i = 0u; i < QpGraveyardMaxSources; ++i)
        {
            const uint gBase = QpGraveyardBase + i * QpGraveyardStride;
            QpWarmState.Store(gBase + 0u, asuint(sources[i].x));
            QpWarmState.Store(gBase + 1u, asuint(sources[i].y));
            QpWarmState.Store(gBase + 2u, asuint(sources[i].z));
            QpWarmState.Store(gBase + 3u, asuint(sources[i].w));
        }
    }
}

// Accumulates per-plate 3x3 basal drag tensors and per-segment (~407 km order-4 HEALPix) QP contact rows.
// Emits:
//   - Continental sutures (kind=1) wherever two plates' continental crusts touch or overlap (independent of speed
//     so locked sutures stay present without chatter; one-sided compression lets rifts open freely).
//   - Trenches (kind=2) wherever FrontData indicates subduction (frontType 1 or 2), constraining only the overriding
//     plate against the mantle frame.
[shader("compute")]
[numthreads(64, 1, 1)]
void QpAccumulateCS(uint3 threadId : SV_DispatchThreadID, uint3 groupThreadId : SV_GroupThreadID)
{
    if (Globals.PlanetConfig.QpSolverEnabled == 0u)
    {
        return;
    }

    // Load active slab-graveyard sources once per workgroup in deterministic slot order (uniform across all 64 lanes).
    {
        const uint gLane = groupThreadId.x;
        const uint gBase = QpGraveyardBase + gLane * QpGraveyardStride;
        gs_Graveyard[gLane] = float4(
            asfloat(QpWarmState.Load(gBase + 0u)),
            asfloat(QpWarmState.Load(gBase + 1u)),
            asfloat(QpWarmState.Load(gBase + 2u)),
            asfloat(QpWarmState.Load(gBase + 3u)));
        GroupMemoryBarrierWithGroupSync();

        if (gLane == 0u)
        {
            uint count = 0u;

            for (uint i = 0u; i < QpGraveyardMaxSources; ++i)
            {
                if (gs_Graveyard[i].w > 0.0f)
                {
                    gs_Graveyard[count] = gs_Graveyard[i];
                    count += 1u;
                }
            }

            gs_GraveyardCount = count;
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint point = threadId.x;
    const uint pointCount = Globals.StepFrame.PointCount;

    if (point >= pointCount)
    {
        return;
    }

    const OwnersData owners = LoadOwnersIn(point);
    const int bestPlate = owners.GetBestPlate();
    const uint plateCount = Globals.StepFrame.PlateCount;

    if (bestPlate < 0 || uint(bestPlate) >= plateCount)
    {
        return;
    }

    const uint order = Globals.StepFrame.HealpixOrder;
    const float3 worldPos = HealpixPixToVec(point, order);
    const uint bestFlat = PlateCellReadAddress(uint(bestPlate), uint(owners.GetBestCell()), pointCount);
    const CrustFlagBits bestFlags = LoadCrustFlagsIn(bestFlat);
    const bool bestCont = bestFlags.IsAlive() && bestFlags.IsContinental();

    // 1. Per-plate area-integral basal drag tensor D_i and Hager-O'Connell slab-graveyard mantle traction torque.
    const float dragWeight = 1.0f + (bestCont ? Globals.PlanetConfig.KeelDragScale : 0.0f);
    const float dragScaled = dragWeight * QpDragScale;
    const int intW = int(round(dragScaled));
    const int3 intM0 = int3(round(float3(worldPos.x * worldPos.x, worldPos.x * worldPos.y, worldPos.x * worldPos.z) * dragScaled));
    const int3 intM1 = int3(round(float3(worldPos.y * worldPos.y, worldPos.y * worldPos.z, worldPos.z * worldPos.z) * dragScaled));

    float3 vMantle = 0.0f.xxx;
    const uint graveyardCount = gs_GraveyardCount;
    const float flowScale = SlabGraveyardFlowKmPerMyPerMkm2 * Globals.PlanetConfig.MantleVigor;

    for (uint g = 0u; g < graveyardCount; ++g)
    {
        const float4 src = gs_Graveyard[g];
        const float mu = dot(worldPos, src.xyz);
        const float3 tangentToSrc = src.xyz - mu * worldPos;
        vMantle += tangentToSrc * (src.w * flowScale * EvaluateHagerOConnellK8(mu));
    }

    const int3 intMantleTau = int3(round(cross(worldPos, vMantle) * (dragWeight * QpMantleTauScale)));
    WaveAddPlateDrag(uint(bestPlate), intW, intM0, intM1, intMantleTau);

    const uint coarseShift = (order > QpSegmentOrder) ? (2u * (order - QpSegmentOrder)) : 0u;
    const uint coarseCell = (point >> coarseShift) & 0xFFFu;
    const float timeMy = Globals.StepFrame.Time;

    // 2. Continental suture rows (purely from continental contact, zero boundary labels)
    bool emittedSuture = false;

    if (bestCont)
    {
        const int secondPlate = owners.GetSecondPlate();
        int partnerPlate = -1;
        uint partnerFlat = NoCell;
        bool isOverlap = false;
        float3 towardPartner = float3(0.0f, 0.0f, 0.0f);

        if (secondPlate >= 0 && secondPlate != bestPlate && uint(secondPlate) < plateCount)
        {
            const uint secondFlat = PlateCellReadAddress(uint(secondPlate), uint(owners.GetSecondCell()), pointCount);
            const CrustFlagBits secondFlags = LoadCrustFlagsIn(secondFlat);

            if (secondFlags.IsAlive() && secondFlags.IsContinental())
            {
                partnerPlate = secondPlate;
                partnerFlat = secondFlat;
                isOverlap = true;
                EstimateBoundaryNormalTowardPlate(worldPos, point, uint(secondPlate), towardPartner);
            }
        }

        if (partnerPlate < 0)
        {
            uint baseFace;
            int faceX;
            int faceY;
            HealpixDecode(point, order, baseFace, faceX, faceY);

            [unroll]
            for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
            {
                const uint dirIndex = k_CardinalNeighborIndices[cardinal];
                const int nbPoint = HealpixNeighbor(baseFace, faceX, faceY,
                                                    k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex], order);

                if (nbPoint < 0)
                {
                    continue;
                }

                const OwnersData nbOwners = LoadOwnersIn(uint(nbPoint));
                const int nbPlate = nbOwners.GetBestPlate();

                if (nbPlate < 0 || nbPlate == bestPlate || uint(nbPlate) >= plateCount)
                {
                    continue;
                }

                // Emit non-overlap borders once from the lower plate id to avoid double-counting.
                if (bestPlate > nbPlate)
                {
                    continue;
                }

                const uint nbFlat = PlateCellReadAddress(uint(nbPlate), uint(nbOwners.GetBestCell()), pointCount);
                const CrustFlagBits nbFlags = LoadCrustFlagsIn(nbFlat);

                if (nbFlags.IsAlive() && nbFlags.IsContinental())
                {
                    partnerPlate = nbPlate;
                    partnerFlat = nbFlat;
                    const float3 rawOffset = HealpixPixToVec(uint(nbPoint), order) - worldPos;
                    const float3 tangent = rawOffset - dot(rawOffset, worldPos) * worldPos;
                    const float len = length(tangent);

                    if (len > 1.0e-6f)
                    {
                        towardPartner = tangent / len;
                    }

                    break;
                }
            }
        }

        if (partnerPlate >= 0)
        {
            const uint lowPlate = uint(min(bestPlate, partnerPlate));
            const uint highPlate = uint(max(bestPlate, partnerPlate));
            float3 normalLowToHigh = (uint(bestPlate) == lowPlate) ? towardPartner : -towardPartner;

            if (length(normalLowToHigh) < 1.0e-5f)
            {
                // Buried overlap with no exposed partner neighbor: estimate normal toward lowPlate -> highPlate via opposite side.
                float3 towardLow;

                if (EstimateBoundaryNormalTowardPlate(worldPos, point, lowPlate, towardLow))
                {
                    normalLowToHigh = -towardLow;
                }
            }

            const float nLen = length(normalLowToHigh);

            if (nLen > 1.0e-5f)
            {
                normalLowToHigh /= nLen;
                const float3 jac = cross(worldPos, normalLowToHigh);
                const uint key = PackQpRowKey(QpRowKindSuture, lowPlate, highPlate, coarseCell);
                const uint slot = FindOrInsertQpSlot(key);

                if (slot != QpNoSlot)
                {
                    const CrustStateData stateBest = LoadCrustStateIn(bestFlat);
                    const CrustStateData statePartner = LoadCrustStateIn(partnerFlat);
                    const CrustStateData stateLow = (uint(bestPlate) == lowPlate) ? stateBest : statePartner;
                    const CrustStateData stateHigh = (uint(bestPlate) == lowPlate) ? statePartner : stateBest;

                    const uint base = QpRowAccumBase + slot * QpRowAccumStride;
                    AddQpRowGeometry(base, worldPos, jac);
                    QpWorkspace.Add(base + QpAccThickA, int(round(max(stateLow.GetThickness(), 0.0f) * 1000.0f)));
                    QpWorkspace.Add(base + QpAccThickB, int(round(max(stateHigh.GetThickness(), 0.0f) * 1000.0f)));
                    QpWorkspace.Add(base + QpAccStabAgeA, int(round(max(timeMy - stateLow.GetOrogenyTime(), 0.0f) * 10.0f)));
                    QpWorkspace.Add(base + QpAccStabAgeB, int(round(max(timeMy - stateHigh.GetOrogenyTime(), 0.0f) * 10.0f)));

                    if (isOverlap)
                    {
                        QpWorkspace.Add(base + QpAccOverlaps, 1);
                    }

                    emittedSuture = true;
                }
            }
        }
    }

    // 3. Trench anchor rows (one-sided constraint on the overriding plate against the mantle frame).
    // The row exists where a slab exists: the persistent chain slab (it grows with consumed length and decays over
    // the sink time). It does not depend on the closing speed of the last step. A gate on that speed turns the row
    // off when the row works, and on again when it does not: a period-2 cycle. The one-sided bound already makes a
    // row inactive when the overriding plate moves away from the trench.
    if (!emittedSuture && Globals.PlanetConfig.TrenchAnchorStrength > 0.0f)
    {
        const uint chainWord = uint(EdgeChainSlotIn.Load(point));
        const uint chainPolarity = ChainWordPolarity(chainWord);
        float slabFactor = ChainWordSlabFactor(chainWord);
        const bool hasSlab = (ChainWordSlot(chainWord) != 0u) && (slabFactor > 0.01f) &&
            (chainPolarity == ChainPolarityLowDown || chainPolarity == ChainPolarityHighDown);
        int underPlate = -1;

        // A continent that touches ocean of another plate overrides it, slab or not: crust type is state, so this
        // row cannot flicker. With no slab yet the allowed advance is zero (subduction has not started), so a new
        // contact cannot plow.
        if (!hasSlab && bestCont)
        {
            uint baseFace;
            int faceX;
            int faceY;
            HealpixDecode(point, order, baseFace, faceX, faceY);

            [unroll]
            for (uint cardinal = 0u; cardinal < 4u; ++cardinal)
            {
                const uint dirIndex = k_CardinalNeighborIndices[cardinal];
                const int nbPoint = HealpixNeighbor(baseFace, faceX, faceY,
                                                    k_NeighborDeltaX[dirIndex], k_NeighborDeltaY[dirIndex], order);

                if (nbPoint < 0)
                {
                    continue;
                }

                const OwnersData nbOwners = LoadOwnersIn(uint(nbPoint));
                const int nbPlate = nbOwners.GetBestPlate();

                if (nbPlate < 0 || nbPlate == bestPlate || uint(nbPlate) >= plateCount)
                {
                    continue;
                }

                const uint nbFlat = PlateCellReadAddress(uint(nbPlate), uint(nbOwners.GetBestCell()), pointCount);
                const CrustFlagBits nbFlags = LoadCrustFlagsIn(nbFlat);

                if (nbFlags.IsAlive() && !nbFlags.IsContinental())
                {
                    underPlate = nbPlate;
                    slabFactor = 0.0f;
                    break;
                }
            }
        }

        if (hasSlab)
        {
            const uint lowP = ChainWordLowPlate(chainWord);
            const uint highP = ChainWordHighPlate(chainWord);
            const uint downP = (chainPolarity == ChainPolarityLowDown) ? lowP : highP;
            const uint topP = (chainPolarity == ChainPolarityLowDown) ? highP : lowP;

            if (uint(bestPlate) == topP && downP != topP && downP < plateCount)
            {
                underPlate = int(downP);
            }
        }

        float3 normal;

        if (underPlate >= 0 && EstimateBoundaryNormalTowardPlate(worldPos, point, uint(underPlate), normal))
        {
            const uint key = PackQpRowKey(QpRowKindTrench, uint(bestPlate), uint(underPlate), coarseCell);
            const uint slot = FindOrInsertQpSlot(key);

            if (slot != QpNoSlot)
            {
                const uint base = QpRowAccumBase + slot * QpRowAccumStride;
                AddQpRowGeometry(base, worldPos, cross(worldPos, normal));
                QpWorkspace.Add(base + QpAccThickA, int(round(slabFactor * QpSlabScale)));
            }
        }
    }
}

// Single-workgroup global convex QP PGS solver + plate rotation integrator.
// Falls back cleanly to legacy decoupled behavior when QpSolverEnabled == 0.
[shader("compute")]
[numthreads(QpSolveGroupSize, 1, 1)]
void QpMovePlatesCS(uint3 laneInGroup : SV_GroupThreadID)
{
    const uint lane = laneInGroup.x;

    if (Globals.PlanetConfig.QpSolverEnabled == 0u)
    {
        RunLegacyMovePlates(lane, QpSolveGroupSize);
        return;
    }

    const uint plateCount = Globals.StepFrame.PlateCount;
    const float dt = Globals.StepFrame.TimeStepMy;
    const float radiusKm = Globals.PlanetConfig.PlanetRadiusKm;
    const float mantleVigor = Globals.PlanetConfig.MantleVigor;
    const float cellKm = radiusKm * sqrt(4.0f * Pi / float(Globals.StepFrame.PointCount));

    // Step 1: Load previous warm-start table and compact active QP rows from QpWorkspaceIn.
    if (lane == 0u)
    {
        gs_QpCount = 0u;
        gs_PrevCount = min(QpWarmState.Load(0u), QpMaxSolvedRows);
    }

    GroupMemoryBarrierWithGroupSync();

    const uint prevCount = gs_PrevCount;

    for (uint slot = lane; slot < QpTableSize; slot += QpSolveGroupSize)
    {
        const uint key = uint(QpWorkspaceIn.Load(slot));

        if (key != 0u)
        {
            uint dst;
            InterlockedAdd(gs_QpCount, 1u, dst);

            if (dst < QpMaxSolvedRows)
            {
                gs_QpKeys[dst] = key;
                gs_QpSlotOrMax[dst] = slot;
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    const uint rowCount = min(gs_QpCount, QpMaxSolvedRows);

    // Pad unused slots up to QpMaxSolvedRows (1024) with 0xFFFFFFFF for bitonic sort.
    for (uint i = rowCount + lane; i < QpMaxSolvedRows; i += QpSolveGroupSize)
    {
        gs_QpKeys[i] = 0xFFFFFFFFu;
        gs_QpSlotOrMax[i] = QpNoSlot;
    }

    GroupMemoryBarrierWithGroupSync();

    // Step 2: Parallel bitonic sort over 1024 entries -> 100% deterministic row order.
    const uint halfRows = QpMaxSolvedRows >> 1u;

    for (uint size = 2u; size <= QpMaxSolvedRows; size <<= 1u)
    {
        for (uint stride = size >> 1u; stride > 0u; stride >>= 1u)
        {
            for (uint pair = lane; pair < halfRows; pair += QpSolveGroupSize)
            {
                const uint blockIdx = pair / stride;
                const uint offsetInBlock = pair & (stride - 1u);
                const uint idxA = blockIdx * (stride << 1u) + offsetInBlock;
                const uint idxB = idxA + stride;
                const bool ascending = ((idxA & size) == 0u);

                const uint keyA = gs_QpKeys[idxA];
                const uint keyB = gs_QpKeys[idxB];
                const bool swap = ascending ? (keyA > keyB) : (keyA < keyB);

                if (swap)
                {
                    const uint slotA = gs_QpSlotOrMax[idxA];
                    const uint slotB = gs_QpSlotOrMax[idxB];
                    gs_QpKeys[idxA] = keyB;
                    gs_QpKeys[idxB] = keyA;
                    gs_QpSlotOrMax[idxA] = slotB;
                    gs_QpSlotOrMax[idxB] = slotA;
                }
            }

            GroupMemoryBarrierWithGroupSync();
        }
    }

    // Step 3: Per-plate driving torque tau_i and true symmetric 3x3 basal drag tensor D_i (one thread per plate).
    if (lane < plateCount)
    {
        const uint plate = lane;
        const uint rowBase = plate * PlateStatVecRowStride;
        const int cellCount = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosLow).w;
        const uint continentalCount = uint(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosHigh).w);
        float3 pull = float3(PlateStatsVecIn.Load(rowBase + PlateStatVecRowPull).xyz) * PullScaleInv;

        const float3x4 rotBefore4 = LoadRotationRW(plate);
        const float3x3 frameBefore = float3x3(rotBefore4[0].xyz, rotBefore4[1].xyz, rotBefore4[2].xyz);

        if (cellCount > 0)
        {
            // Persistent per-chain slab pull from capped EdgeChainState[ChainStateSlabLengthKm] (Track E4).
            const int4 posLow = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosLow);
            const int4 posHigh = PlateStatsVecIn.Load(rowBase + PlateStatVecRowPosHigh);
            const float3 positionSum = float3(
                WideSumToFloat(posLow.x, posHigh.x),
                WideSumToFloat(posLow.y, posHigh.y),
                WideSumToFloat(posLow.z, posHigh.z)
            ) * (1.0f / 16384.0f);
            const float3 centroidLocal = positionSum / float(cellCount);
            const float3 centroidWorld = mul(frameBefore, centroidLocal);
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

        const float areaCells = max(float(cellCount), 1.0f);
        const float areaFraction = areaCells / max(float(Globals.StepFrame.PointCount), 1.0f);
        const float clampedArea = max(areaFraction, max(Globals.PlanetConfig.MinDragAreaFraction, 1.0e-4f));
        const float referenceArea = max(Globals.PlanetConfig.DragReferenceAreaFraction, 1.0e-4f);
        const float areaScale = (Globals.PlanetConfig.BasalDragAreaExponent > 0.0f)
            ? pow(clampedArea / referenceArea, Globals.PlanetConfig.BasalDragAreaExponent)
            : 1.0f;
        const float continentalShare = float(continentalCount) / areaCells;
        const float basalDrag = areaScale * (1.0f + Globals.PlanetConfig.KeelDragScale * continentalShare);

        const float4 plateRift = PlateRiftIn.Load(plate);
        const float riftAge = (Globals.StepFrame.Time - plateRift.w) * mantleVigor;
        const float riftPush = (riftAge < Globals.PlanetConfig.RiftSlowTime)
            ? Globals.PlanetConfig.RiftSlowSpeed
            : ((riftAge < Globals.PlanetConfig.RiftPushTime) ? Globals.PlanetConfig.RiftFastSpeed : 0.0f);

        gs_PlateCells[plate] = cellCount;
        gs_PlateMeta[plate] = float4(basalDrag, continentalShare, riftAge, areaScale);
        gs_PlateRiftKmMy[plate] = plateRift.xyz * (riftPush * mantleVigor);
        gs_PlateImpulseSum[plate] = 0.0f;

        if (cellCount <= 0)
        {
            PlateSlabMemory.Store(plate, 0.0f.xxxx);
            gs_PlateUnconSlab[plate] = 0.0f.xxx;
            gs_PlateU[plate] = 0.0f.xxx;
            gs_PlateDinvDiag[plate] = 0.0f.xxx;
            gs_PlateDinvOff[plate] = 0.0f.xxx;
        }
        else
        {
            // Area-integral basal drag tensor D_i = areaScale * <w * (I - p p^T)> + reg * basalDrag * I
            // and basal mantle traction torque tau_mantle = areaScale * <w * (p x v_mantle)>.
            const uint dragBase = QpPlateDragBase + plate * QpPlateDragStride;
            const float sumW = float(QpWorkspaceIn.Load(dragBase + 0u)) * QpDragScaleInv;
            float3 dDiag = basalDrag.xxx;
            float3 dOff = 0.0f.xxx;
            float3 mantleTau = 0.0f.xxx;

            if (sumW > 1.0e-3f)
            {
                const float3 mDiag = float3(
                    float(QpWorkspaceIn.Load(dragBase + 1u)),
                    float(QpWorkspaceIn.Load(dragBase + 4u)),
                    float(QpWorkspaceIn.Load(dragBase + 6u))) * QpDragScaleInv;
                const float3 mOff = float3(
                    float(QpWorkspaceIn.Load(dragBase + 2u)),
                    float(QpWorkspaceIn.Load(dragBase + 3u)),
                    float(QpWorkspaceIn.Load(dragBase + 5u))) * QpDragScaleInv;
                const float3 sumMantleTau = float3(
                    float(QpWorkspaceIn.Load(dragBase + 7u)),
                    float(QpWorkspaceIn.Load(dragBase + 8u)),
                    float(QpWorkspaceIn.Load(dragBase + 9u))) * QpMantleTauScaleInv;
                const float scale = basalDrag / sumW;
                const float reg = 0.05f * basalDrag;
                dDiag = (sumW.xxx - mDiag) * scale + reg.xxx;
                dOff = -mOff * scale;
                mantleTau = sumMantleTau * scale;
            }

            // Smooth ONLY the driving torque tau_i BEFORE the QP solve (using PlateSlabMemory) so 1-step boundary
            // fluctuations do not flick poles by 30-80 deg while QP contact locks remain instantaneous and exact.
            const float3 rawTau = (pull * Globals.PlanetConfig.SlabPullSpeedLegacy +
                                   plateRift.xyz * (riftPush * basalDrag)) * mantleVigor + mantleTau;
            const float4 prevTauMem = PlateSlabMemory.Load(plate);
            const float tauAlpha = clamp(dt * mantleVigor / max(Globals.PlanetConfig.PlateDragTime, dt), 0.0f, 1.0f);
            const float3 smoothTau = (prevTauMem.w > 0.5f)
                ? lerp(prevTauMem.xyz, rawTau, tauAlpha)
                : rawTau;
            PlateSlabMemory.Store(plate, float4(smoothTau, 1.0f));
            gs_PlateUnconSlab[plate] = smoothTau / max(basalDrag, 1.0e-4f);

            float3 invDiag;
            float3 invOff;
            InvertSymmetric3x3(dDiag, dOff, invDiag, invOff);
            gs_PlateDinvDiag[plate] = invDiag;
            gs_PlateDinvOff[plate] = invOff;

            float3 u0 = MulSymmetric3x3(invDiag, invOff, smoothTau);

            // Clamp unconstrained driving speed BEFORE the QP solve so contact locks remain exact (no post-solve clamp).
            const float maxSpeed = Globals.PlanetConfig.MaximumPlateSpeed * mantleVigor;
            const float u0Len = length(u0);

            if (u0Len > maxSpeed && u0Len > 1.0e-6f)
            {
                u0 *= (maxSpeed / u0Len);
            }

            gs_PlateU[plate] = u0;
        }
    }

    // Step 4: Unpack sorted QP rows in parallel and look up warm-start lambdas.
    const float slabUnitPerKm = Globals.PlanetConfig.SlabPullSpeedLegacy * mantleVigor;
    const float cratonT = max(Globals.PlanetConfig.CratonThicknessKm, 1.0f);
    const float plateauT = max(Globals.PlanetConfig.PlateauTargetKm, cratonT + 10.0f);
    const float cratonT2 = cratonT * cratonT;
    const float plateauGpeSpan = max(plateauT * plateauT - cratonT2, 1.0f);

    for (uint r = lane; r < rowCount; r += QpSolveGroupSize)
    {
        const uint key = gs_QpKeys[r];
        const uint slot = gs_QpSlotOrMax[r];
        const uint kind = UnpackQpRowKind(key);
        const uint plateA = UnpackQpRowPlateA(key);
        const uint plateB = UnpackQpRowPlateB(key);
        const uint accBase = QpRowAccumBase + slot * QpRowAccumStride;

        const float3 sumJ = float3(
            float(QpWorkspaceIn.Load(accBase + QpAccJx)),
            float(QpWorkspaceIn.Load(accBase + QpAccJy)),
            float(QpWorkspaceIn.Load(accBase + QpAccJz))) * QpJacScaleInv;
        const int cellsInt = QpWorkspaceIn.Load(accBase + QpAccCells);
        const float jLen = length(sumJ);

        if (cellsInt <= 0 || jLen < 1.0e-4f || plateA >= plateCount)
        {
            gs_RowJ[r] = 0.0f.xxx;
            gs_QpSlotOrMax[r] = asuint(0.0f);
            gs_RowLambda[r] = 0.0f;

            const uint emptyBase = QpWarmDiagBase + r * QpWarmDiagStride;
            QpWarmState.Store(emptyBase + 0u, 0u);
            QpWarmState.Store(emptyBase + 1u, 0u);
            QpWarmState.Store(emptyBase + 2u, 0u);
            continue;
        }

        const float3 unitJ = sumJ / jLen;
        const float segmentLenKm = QpRowLengthKm(accBase, uint(cellsInt), unitJ, cellKm, radiusKm);

        if (kind == QpRowKindSuture && plateB < plateCount)
        {
            const float invCells = 1.0f / float(cellsInt);
            const float meanTA = float(QpWorkspaceIn.Load(accBase + QpAccThickA)) * 0.001f * invCells;
            const float meanTB = float(QpWorkspaceIn.Load(accBase + QpAccThickB)) * 0.001f * invCells;
            const float meanStabA = float(QpWorkspaceIn.Load(accBase + QpAccStabAgeA)) * 0.1f * invCells;
            const float meanStabB = float(QpWorkspaceIn.Load(accBase + QpAccStabAgeB)) * 0.1f * invCells;

            // Molnar & Lyon-Caen (1988) GPE resistance: compressive yield F(T) starts low at normal craton thickness
            // (lithospheric yield ~ 0.15 * minStr * F_slab) and rises with (T^2 - T_0^2) toward SutureYieldRatio * F_slab
            // at PlateauTargetKm (~68 km), so belts grow taller then wider. Tensile bound stays welded so sutures do not crack.
            const float strA = ContinentalStrength(meanStabA, meanTA);
            const float strB = ContinentalStrength(meanStabB, meanTB);
            const float minStr = min(strA, strB);
            const float maxT = max(meanTA, meanTB);
            const float gpeNorm = max(maxT * maxT - cratonT2, 0.0f) / plateauGpeSpan;
            const float fCompressPerKm = slabUnitPerKm * (0.15f * minStr + Globals.PlanetConfig.SutureYieldRatio * gpeNorm);
            const float fTensilePerKm = max(fCompressPerKm, Globals.PlanetConfig.SutureYieldRatio * slabUnitPerKm);
            const float lambdaMax = max(fCompressPerKm * segmentLenKm, 0.0f);
            const float lambdaMin = -max(fTensilePerKm * segmentLenKm, 0.0f);

            gs_RowJ[r] = unitJ;
            gs_QpSlotOrMax[r] = asuint(lambdaMax);
            gs_RowTarget[r] = lambdaMin;
            gs_RowLambda[r] = clamp(LookupWarmLambda(key, prevCount), lambdaMin, lambdaMax);
        }
        else if (kind == QpRowKindTrench)
        {
            const float meanSlabFactor = clamp(float(QpWorkspaceIn.Load(accBase + QpAccThickA)) * QpSlabScaleInv / float(cellsInt), 0.0f, 1.0f);
            // Mature slab (slabFactor ~ 1) firmly caps overriding advance at v_rollback; nascent slab scales smoothly.
            // The anchor strength does not depend on the slab; the allowed advance does: rollback scales with the
            // slab, and is zero before a slab exists.
            const float lambdaMax = max(Globals.PlanetConfig.TrenchAnchorStrength * slabUnitPerKm * segmentLenKm, 0.0f);
            gs_RowTarget[r] = Globals.PlanetConfig.TrenchRollbackKmPerMy * mantleVigor * meanSlabFactor;

            gs_RowJ[r] = unitJ;
            gs_QpSlotOrMax[r] = asuint(lambdaMax);
            gs_RowLambda[r] = clamp(LookupWarmLambda(key, prevCount), 0.0f, lambdaMax);
        }
        else
        {
            gs_RowJ[r] = 0.0f.xxx;
            gs_QpSlotOrMax[r] = asuint(0.0f);
            gs_RowLambda[r] = 0.0f;
        }

        const uint diagBase = QpWarmDiagBase + r * QpWarmDiagStride;
        QpWarmState.Store(diagBase + 0u, gs_QpSlotOrMax[r]);
        QpWarmState.Store(diagBase + 1u, asuint(segmentLenKm));
        QpWarmState.Store(diagBase + 2u, uint(cellsInt));
    }

    GroupMemoryBarrierWithGroupSync();

    // Step 5: Symmetric Projected Gauss-Seidel (serial on lane 0 over sorted rows in groupshared memory).

    if (lane == 0u)
    {
        // Apply warm-started impulses before sweeping.
        for (uint r = 0u; r < rowCount; ++r)
        {
            const float lam = gs_RowLambda[r];
            const float lamMax = asfloat(gs_QpSlotOrMax[r]);

            if (lam == 0.0f || lamMax <= 0.0f)
            {
                continue;
            }

            const uint key = gs_QpKeys[r];
            const uint kind = UnpackQpRowKind(key);
            const uint pA = UnpackQpRowPlateA(key);
            const float3 j = gs_RowJ[r];
            gs_PlateU[pA] -= lam * MulSymmetric3x3(gs_PlateDinvDiag[pA], gs_PlateDinvOff[pA], j);

            if (kind == QpRowKindSuture)
            {
                const uint pB = UnpackQpRowPlateB(key);
                gs_PlateU[pB] += lam * MulSymmetric3x3(gs_PlateDinvDiag[pB], gs_PlateDinvOff[pB], j);
            }
        }

        // Alternating forward/backward PGS sweeps (unconditionally convergent on strictly convex SPD QP).
        for (uint iter = 0u; iter < QpPgsIterations; ++iter)
        {
            const bool reverse = (iter & 1u) != 0u;

            for (uint stepIdx = 0u; stepIdx < rowCount; ++stepIdx)
            {
                const uint r = reverse ? (rowCount - 1u - stepIdx) : stepIdx;
                const float lamMax = asfloat(gs_QpSlotOrMax[r]);

                if (lamMax <= 0.0f)
                {
                    continue;
                }

                const uint key = gs_QpKeys[r];
                const uint kind = UnpackQpRowKind(key);
                const uint pA = UnpackQpRowPlateA(key);
                const float3 j = gs_RowJ[r];
                const float3 dinvJA = MulSymmetric3x3(gs_PlateDinvDiag[pA], gs_PlateDinvOff[pA], j);

                if (kind == QpRowKindSuture)
                {
                    const uint pB = UnpackQpRowPlateB(key);
                    const float3 dinvJB = MulSymmetric3x3(gs_PlateDinvDiag[pB], gs_PlateDinvOff[pB], j);
                    const float compliance = dot(j, dinvJA) + dot(j, dinvJB);

                    if (compliance <= 1.0e-12f)
                    {
                        continue;
                    }

                    const float violation = dot(j, gs_PlateU[pA] - gs_PlateU[pB]);
                    const float oldLam = gs_RowLambda[r];
                    const float lamMin = gs_RowTarget[r];
                    const float newLam = clamp(oldLam + violation / compliance, lamMin, lamMax);
                    const float dLam = newLam - oldLam;

                    if (dLam != 0.0f)
                    {
                        gs_RowLambda[r] = newLam;
                        gs_PlateU[pA] -= dLam * dinvJA;
                        gs_PlateU[pB] += dLam * dinvJB;
                    }
                }
                else
                {
                    const float compliance = dot(j, dinvJA);

                    if (compliance <= 1.0e-12f)
                    {
                        continue;
                    }

                    const float violation = dot(j, gs_PlateU[pA]) - gs_RowTarget[r];
                    const float oldLam = gs_RowLambda[r];
                    const float newLam = clamp(oldLam + violation / compliance, 0.0f, lamMax);
                    const float dLam = newLam - oldLam;

                    if (dLam != 0.0f)
                    {
                        gs_RowLambda[r] = newLam;
                        gs_PlateU[pA] -= dLam * dinvJA;
                    }
                }
            }
        }

        // Sum converged contact impulse magnitudes per plate for DiagPlateForces.
        for (uint r = 0u; r < rowCount; ++r)
        {
            const float lam = gs_RowLambda[r];

            if (lam != 0.0f && asfloat(gs_QpSlotOrMax[r]) > 0.0f)
            {
                const uint key = gs_QpKeys[r];
                const uint pA = UnpackQpRowPlateA(key);
                gs_PlateImpulseSum[pA] += abs(lam);

                if (UnpackQpRowKind(key) == QpRowKindSuture)
                {
                    gs_PlateImpulseSum[UnpackQpRowPlateB(key)] += abs(lam);
                }
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    // Step 6: Save converged warm-start table for next step.
    if (lane == 0u)
    {
        QpWarmState.Store(0u, rowCount);
    }

    for (uint r = lane; r < rowCount; r += QpSolveGroupSize)
    {
        QpWarmState.Store(4u + r * 2u + 0u, gs_QpKeys[r]);
        QpWarmState.Store(4u + r * 2u + 1u, asuint(gs_RowLambda[r]));
    }

    // Step 7: Commit solved plate velocities (no inertia lag, no post-solve speed clamp) and integrate rotations.
    if (lane < plateCount)
    {
        const uint plate = lane;
        const float3 uSolved = gs_PlateU[plate];
        const float3 spin = uSolved / radiusKm;
        const float rawRate = length(spin);
        const float4 oldPole = LoadPoleRatesRW(plate);
        const float3 newPole = (rawRate > 1.0e-12f) ? (spin / rawRate.xxx) : oldPole.xyz;

        // Diagnostics (matches DiagPlateForces CSV layout): row 1 .w stores total QP contact impulse on this plate.
        const uint diagBase = plate * DiagPlateForceRows;
        const float4 meta = gs_PlateMeta[plate];
        DiagPlateForces.Store(diagBase + 0u, float4(gs_PlateUnconSlab[plate], meta.x));
        DiagPlateForces.Store(diagBase + 1u, float4(gs_PlateRiftKmMy[plate], gs_PlateImpulseSum[plate]));
        DiagPlateForces.Store(diagBase + 2u, float4(uSolved, float(gs_PlateCells[plate])));
        DiagPlateForces.Store(diagBase + 3u, float4(meta.y, meta.z, meta.w, float(rowCount)));

        StorePoleRates(plate, float4(newPole, rawRate));

        const float3x4 rotBefore4 = LoadRotationRW(plate);
        const float3x3 frameBefore = float3x3(rotBefore4[0].xyz, rotBefore4[1].xyz, rotBefore4[2].xyz);
        const float3x3 deltaRot = RodriguesRotation(newPole, rawRate * dt);
        const float3x3 nextRot = Reorthogonalize(mul(deltaRot, frameBefore));

        StoreRotation(plate,
                      float4(nextRot[0], 0.0f),
                      float4(nextRot[1], 0.0f),
                      float4(nextRot[2], 0.0f));
    }
}
