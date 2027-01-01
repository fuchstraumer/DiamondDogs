implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 12. Oceanic Age, Subduction Trenches, and Active-Margin Volcanic Arcs
// =============================================================================
//
// Runs strictly outside the elliptic velocity solve: ocean cells (T <= EpsKm) never enter it.
// OceanAge (0..200 My) advects upwind along FloorFlowIn, and new floor fills the room where plates part
// (mid-ocean ridges). The floor cools via Parsons & Sclater (1977) thermal subsidence. Active convergent coasts
// (v_sub > 0) carve offshore trenches and seed inland volcanic arcs (Andes / Cascades).

static const float k_OceanMarginKm = 20.0f;
static const float k_SubductionMinSpeedKmPerMy = 12.0f;
static const float k_DeepestTrenchKm = 3.8f;

groupshared float4 gs_ArcReduce[64];

// A plate sinks only at a coast. Worn land can be as thin as a margin and still stand dry, where the sea is low.
internal bool IsSeaFloor(uint cell)
{
    const float thickKm = ThicknessIn[cell];
    const float bedKm = UnifiedElevationKm(thickKm, OceanElevIn[cell], 0.0f, FlexureOffsetIn[cell], DynamicTopoIn[cell] - SeaStateIn[0].y);
    return thickKm <= k_OceanMarginKm && bedKm < SeaStateIn[0].x;
}

// No plate hangs under this coast, so none sinks until SlabStepCS finds push enough to break the sea floor.
internal bool IsQuietCoast(uint landCell)
{
    return Uniforms.QuietCoastKmPerMy > 0.0f && SlabIn[landCell].w == 0.0f;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void OceanStepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessIn[idx];
    const bool isContinent = tSelf > k_OceanMarginKm;
    const float4 cellPos = CellPosIn[idx];
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];
    const float4 driveSelf = DriveIn[idx];
    const float3 vSelf = (tSelf > Uniforms.EpsKm) ? VelIn[idx].xyz : driveSelf.xyz;

    if (isContinent)
    {
        // Active-margin volcanic arc seeding at the continental slope (T > 20 km bordering thin shelf/ocean),
        // where rigid continental velocity contrasts sharply with incoming oceanic mantle drive.
        float maxVSub = 0.0f;
        float subAgeMy = 70.0f;
        float minOceanDist = k_ArcNoDistKm;
        bool hasOceanNb = false;
        const bool isQuiet = IsQuietCoast(idx);
        float mudSquares = 0.0f;

        [unroll]
        for (uint k = 0u; k < 4u; ++k)
        {
            const uint packed = packedEdges[k];
            const uint eIdx = UnpackEdgeIdx(packed);
            const float sgn = UnpackEdgeSign(packed);
            const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

            if (IsSeaFloor(nb))
            {
                hasOceanNb = true;
                minOceanDist = min(minOceanDist, EdgeMidDistIn[eIdx].w);
                const float3 nOut = EdgeNormalLenIn[eIdx].xyz * sgn;
                const float3 vOcean = DriveIn[nb].xyz;
                const float vSub = dot(vSelf - vOcean, nOut);
                const float mudTaken = SeaMudTaken(isQuiet ? 0.0f : SeaMudIn[nb], vSub);
                mudSquares += mudTaken * mudTaken;

                if (!isQuiet && vSub > maxVSub)
                {
                    maxVSub = vSub;
                    subAgeMy = OceanStateIn[nb].x;
                }
            }
        }

        // Only genuine active subduction (v_sub > 12 km/My) seeds an arc; tag the shoreline as
        // forearc (OceanStateOut.y = k_ForearcFlag, .x = maxVSub) so volcanic deposition occurs inland and
        // the forearc crust sink can erode active margins in proportion to (v_sub - 12).
        const float arcSeed = saturate((maxVSub - k_SubductionMinSpeedKmPerMy) / 30.0f);
        const float initDist = hasOceanNb ? (0.5f * minOceanDist) : k_ArcNoDistKm;
        float localPeakKm = 0.0f;

        if (hasOceanNb)
        {
            // Design choice for arc-distance variety (not an empirical Earth law; Jarrard 1986 and Cruciani et al.
            // 2005 find no global dip-vs-age correlation on Earth). Anchored at ArcSlabDipDeg at 70 My: young slabs
            // dip shallowly (~16-22 deg, broad inland arcs) and old slabs dip steeply (~55-60 deg, tight coastal arcs).
            const float tAge = saturate(subAgeMy / 160.0f);
            const float localDipDeg = clamp(Uniforms.ArcSlabDipDeg + (tAge - 0.4375f) * 44.0f, 15.0f, 70.0f);
            const float localDipRad = localDipDeg * (k_Pi / 180.0f);
            localPeakKm = Uniforms.ArcSlabDepthKm / tan(localDipRad);
        }

        OceanStateOut[idx] = float2(maxVSub, hasOceanNb ? k_ForearcFlag : 0.0f);
        // a slanted coast has two sides, and each sees a part of the speed
        ArcOut[idx] = float4(arcSeed, initDist, localPeakKm, sqrt(mudSquares));
        return;
    }

    // Ocean / thin transitional cell (T <= 20 km): upwind OceanAge along FloorFlowIn + new floor + offshore trench
    const float2 statePrev = OceanStateIn[idx];
    // Land that thinned to sea floor in this step starts as new floor.
    const float agePrev = IsForearc(statePrev.y) ? 0.0f : statePrev.x;
    const float trenchPrev = max(statePrev.y, 0.0f);

    float ageFlux = 0.0f;
    float opening = 0.0f;
    const float3 flowSelf = FloorFlowIn[idx].xyz;
    float maxVSub = 0.0f;
    float thinnestKm = ThicknessIn[idx];

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;

        const bool nbContinent = ThicknessIn[nb] > k_OceanMarginKm;
        thinnestKm = min(thinnestKm, ThicknessIn[nb]);

        if (nbContinent)
        {
            const float3 vLand = VelIn[nb].xyz;
            const float vSub = dot(driveSelf.xyz - vLand, nOut);
            maxVSub = max(maxVSub, IsQuietCoast(nb) ? 0.0f : vSub);
        }

        const float3 vEdge = 0.5f * (flowSelf + FloorFlowIn[nb].xyz);
        const float vn = dot(vEdge, nOut);
        opening += vn * edgeLen;

        // Incoming ocean neighbor brings its age; incoming continent neighbor seeds 0 My (rifted passive margin)
        const float ageNb = nbContinent ? 0.0f : OceanStateIn[nb].x;
        const float ageUp = (vn >= 0.0f) ? agePrev : ageNb;
        ageFlux += vn * edgeLen * ageUp;
    }

    opening *= invArea;

    // Conservative upwind update for advective age transport: d(age)/dt + div(v * age) - age * div(v) = 1
    // (using non-conservative form ageNext = agePrev - dt * invArea * (ageFlux - agePrev * opening * area) + dt)
    const float advectDelta = Uniforms.DtMy * (invArea * ageFlux - agePrev * opening);
    // The room that opens in a cell fills with floor of age 0, so the mean age falls by that share
    const float aged = clamp(agePrev - advectDelta + Uniforms.DtMy, 0.0f, 200.0f);
    const float ageNext = aged / (1.0f + Uniforms.DtMy * max(opening, 0.0f));

    // Subduction trench depth on ocean side of active convergent coasts (0..3.8 km extra depth)
    const float targetTrench = IsSeaFloor(idx) ? k_DeepestTrenchKm * saturate((maxVSub - 5.0f) / 35.0f) : 0.0f;
    const float trenchBlend = 1.0f - exp(-Uniforms.DtMy / 3.5f);
    // A plate bends down if it is sea floor: a thin place in a shelf has no such plate beside it. The limit holds at once,
    // because a coast that moves runs over its old trench.
    const float plate = 1.0f - smoothstep(0.0f, k_OceanBlendKm, thinnestKm);
    const float trenchNext = min(lerp(trenchPrev, targetTrench, trenchBlend), k_DeepestTrenchKm * plate);

    OceanStateOut[idx] = float2(ageNext, trenchNext);
    ArcOut[idx] = float4(0.0f, k_ArcNoDistKm, 0.0f, 0.0f);
}

// The weight of a sinking plate pulls its trench toward the open sea, and the mantle that the plate has to push aside brakes
// it. The pull fades when the tip lands: each km of plate that lies on the boundary carries a km that hangs.
[shader("compute")]
[numthreads(256, 1, 1)]
void SlabStepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const bool isContinent = ThicknessIn[idx] > k_OceanMarginKm;
    const float4 cellPos = CellPosIn[idx];
    const float3 vSelf = VelIn[idx].xyz;
    const uint4 packedEdges = CellEdgesIn[idx];
    float3 trench = float3(0.0f, 0.0f, 0.0f);
    float maxVSub = 0.0f;
    float trenchLen = 0.0f;
    float ageSum = 0.0f;
    float passedOn = 0.0f;
    float marginCount = 0.0f;
    bool isMargin = false;
    const float leastPush = k_SubductionMinSpeedKmPerMy + (IsQuietCoast(idx) ? Uniforms.QuietCoastKmPerMy : 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float slabNb = SlabIn[nb].w;

        if (slabNb > 0.0f)
        {
            passedOn += slabNb;
            marginCount += 1.0f;
        }

        if (isContinent && IsSeaFloor(nb))
        {
            isMargin = true;
            const float4 nLen = EdgeNormalLenIn[eIdx];
            const float3 nOut = nLen.xyz * UnpackEdgeSign(packed);
            const float vSub = dot(vSelf - DriveIn[nb].xyz, nOut);

            if (vSub > leastPush)
            {
                maxVSub = max(maxVSub, vSub);
                trench += nLen.w * nOut;
                trenchLen += nLen.w;
                ageSum += nLen.w * OceanStateIn[nb].x;
            }
        }
    }

    const float slabPrev = abs(SlabIn[idx].w);

    if (!isMargin)
    {
        // A margin that moves into this cell finds its plate here.
        const float around = passedOn / max(marginCount, 1.0f);
        SlabNextOut[idx] = float4(0.0f, 0.0f, 0.0f, -max(slabPrev - Uniforms.SlabLossKm, around));
        return;
    }

    if (trenchLen <= 0.0f)
    {
        SlabNextOut[idx] = float4(0.0f, 0.0f, 0.0f, max(slabPrev - Uniforms.SlabLossKm, 0.0f));
        return;
    }

    const float slab = min(slabPrev + (Uniforms.DtMy * maxVSub), 2.0f * Uniforms.SlabLandKm);
    const float hanging = min(slab, (2.0f * Uniforms.SlabLandKm) - slab);
    const float3 face = (hanging * cellPos.w) * ProjectTangent(trench, cellPos.xyz);
    // the same end of cooling as in the depth of the sea floor
    const float age = clamp(ageSum / trenchLen, 0.0f, 90.0f);
    const float3 pull = (Uniforms.SlabPull * Uniforms.SlabSpeedKmPerMy * sqrt(age)) * face;
    float3 b1;
    float3 b2;
    BuildTangentBasis(cellPos.xyz, b1, b2);
    SlabNextOut[idx] = float4(dot(pull, b1), dot(pull, b2), 2.0f * length(face), slab);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void SlabCommitCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        SlabOut[tid.x] = SlabNextIn[tid.x];
    }
}

// Mud that a trench takes, per length (km^2 per My). Beside a quiet coast it stays on the floor.
internal float SeaMudTaken(float mudKm, float sinkingKmPerMy)
{
    return (sinkingKmPerMy > k_SubductionMinSpeedKmPerMy) ? mudKm * sinkingKmPerMy : 0.0f;
}

// The mud of the rivers rides on the sea floor until a trench takes it. New floor has none, and floor that sinks in the open
// sea takes its mud down.
[shader("compute")]
[numthreads(256, 1, 1)]
void SeaMudStepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    // in a closed sea the mud lies still (DenudeDepositCS)
    if (ThicknessIn[idx] > k_OceanMarginKm || SeaMudSourceIn[idx] < 0.0f)
    {
        SeaMudNextOut[idx] = 0.0f;
        return;
    }

    const float mudPrev = SeaMudIn[idx];
    const uint4 packedEdges = CellEdgesIn[idx];
    const float3 flowSelf = FloorFlowIn[idx].xyz;
    float mudFlux = 0.0f;
    float opening = 0.0f;
    bool isAtCoast = false;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * UnpackEdgeSign(packed);

        if (ThicknessIn[nb] > k_OceanMarginKm)
        {
            isAtCoast = true;
            mudFlux += nLen.w * SeaMudTaken(IsQuietCoast(nb) ? 0.0f : mudPrev, dot(DriveIn[idx].xyz - VelIn[nb].xyz, nOut));
        }
        else
        {
            const float vn = dot(0.5f * (flowSelf + FloorFlowIn[nb].xyz), nOut);
            opening += vn * nLen.w;
            mudFlux += vn * nLen.w * ((vn >= 0.0f) ? mudPrev : SeaMudIn[nb]);
        }
    }

    const float invArea = CellPosIn[idx].w;
    const float sunk = isAtCoast ? 0.0f : mudPrev * max(-opening * invArea, 0.0f);
    SeaMudNextOut[idx] = max(mudPrev + (Uniforms.DtMy * (SeaMudSourceIn[idx] - (mudFlux * invArea) - sunk)), 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void SeaMudCommitCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        SeaMudOut[tid.x] = SeaMudNextIn[tid.x];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ForearcDilateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float2 selfState = OceanStateIn[idx];

    if (ThicknessIn[idx] <= k_OceanMarginKm || IsForearc(selfState.y))
    {
        OceanStateOut[idx] = selfState;
        return;
    }

    const uint4 nbrs = CellNbrsIn[idx];
    float maxVSub = selfState.x;
    float flag = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint nb = nbrs[k];

        if (ThicknessIn[nb] > k_OceanMarginKm)
        {
            const float2 nbState = OceanStateIn[nb];

            if (IsForearc(nbState.y))
            {
                flag = k_ForearcFlag;
                maxVSub = max(maxVSub, nbState.x);
            }
        }
    }

    OceanStateOut[idx] = float2(maxVSub, flag);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ArcPropagateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (ThicknessIn[idx] <= k_OceanMarginKm)
    {
        ArcOut[idx] = float4(0.0f, k_ArcNoDistKm, 0.0f, 0.0f);
        return;
    }

    const float4 selfArc = ArcIn[idx];
    const uint4 packedEdges = CellEdgesIn[idx];
    float minDist = selfArc.y;
    float candDists[4];
    float candStrengths[4];
    float candPeaks[4];
    float candMuds[4];

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint eIdx = UnpackEdgeIdx(packedEdges[k]);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        float cDist = k_ArcNoDistKm;
        float cStr = 0.0f;
        float cPeak = 0.0f;
        float cMud = 0.0f;

        if (ThicknessIn[nb] > k_OceanMarginKm)
        {
            const float4 nbArc = ArcIn[nb];

            if (nbArc.y < k_ArcNoDistKm * 0.5f)
            {
                cDist = nbArc.y + EdgeMidDistIn[eIdx].w;
                cStr = nbArc.x;
                cPeak = nbArc.z;
                cMud = nbArc.w;
            }
        }

        candDists[k] = cDist;
        candStrengths[k] = cStr;
        candPeaks[k] = cPeak;
        candMuds[k] = cMud;
        minDist = min(minDist, cDist);
    }

    if (minDist >= k_ArcNoDistKm * 0.5f)
    {
        ArcOut[idx] = float4(0.0f, k_ArcNoDistKm, 0.0f, 0.0f);
        return;
    }

    const float blendScale = max(0.35f * Uniforms.DxKm, 1.0f);
    const float cutoff = minDist + 0.75f * Uniforms.DxKm;
    float strSum = 0.0f;
    float peakSum = 0.0f;
    float mudSum = 0.0f;
    float wSum = 0.0f;

    if (selfArc.y <= cutoff)
    {
        const float w = exp(-max(selfArc.y - minDist, 0.0f) / blendScale);
        strSum += w * selfArc.x;
        peakSum += w * selfArc.z;
        mudSum += w * selfArc.w;
        wSum += w;
    }

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (candDists[k] <= cutoff)
        {
            const float w = exp(-max(candDists[k] - minDist, 0.0f) / blendScale);
            strSum += w * candStrengths[k];
            peakSum += w * candPeaks[k];
            mudSum += w * candMuds[k];
            wSum += w;
        }
    }

    const float outStrength = (wSum > k_TinyEps) ? (strSum / wSum) : 0.0f;
    const float outPeak = (wSum > k_TinyEps) ? (peakSum / wSum) : 0.0f;
    const float outMud = (wSum > k_TinyEps) ? (mudSum / wSum) : 0.0f;
    ArcOut[idx] = float4(outStrength, minDist, outPeak, outMud);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ArcDepositCS(uint3 tid : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID)
{
    const uint idx = tid.x;
    float localArcAdd = 0.0f;
    float localForearcW = 0.0f;

    if (idx < Uniforms.CellCount)
    {
        const float tSelf = ThicknessRW[idx];
        const float2 oState = OceanStateIn[idx];
        OceanStateRW[idx] = oState;

        if (tSelf <= k_OceanMarginKm)
        {
            // Parsons & Sclater (1977) thermal subsidence: -2.5 km at ridges to -5.6 km at 90+ My.
            // Trench depth (oState.y) stays in OceanState and is subtracted after the 20 km Airy blend in UnifiedElevationKm.
            const float effAge = min(oState.x, 90.0f);
            const float oceanElev = -2.5f - 0.35f * sqrt(max(effAge, 0.0f));
            OceanElevOut[idx] = oceanElev;
        }
        else
        {
            OceanElevOut[idx] = 0.0f;

            if (IsForearc(oState.y))
            {
                localForearcW = max(oState.x - k_SubductionMinSpeedKmPerMy, 0.0f);
            }
            else if (Uniforms.ArcDepositRate > 0.0f)
            {
                const float arcStrength = ArcStrengthAt(idx);

                if (arcStrength > 0.01f)
                {
                    // Bounded Andean/Cascade volcanic arc accretion (tapers to zero by 78 km thickness,
                    // with a hard per-cell per-step rate cap of 0.35 km/My to prevent single-cell spikes)
                    const float addT = Uniforms.DtMy * ArcGrowthAt(idx, tSelf);
                    localArcAdd = addT;
                    ThicknessRW[idx] = tSelf + addT;
                    VolcRW[idx] = VolcRW[idx] + addT;
                    CrustHeatRW[idx] = CrustHeatRW[idx] + addT;
                    // arcs build average crust
                    MaficRW[idx] = MaficRW[idx] + addT * Uniforms.MeanMaficShare;

                    // Subduction-arc granitoid batholith: stiffer than soft margin sediment (-0.70), softer than craton/LIP (+0.85)
                    const float arcTrait = 0.45f;
                    const float traitPrev = (tSelf > k_TracerFloor) ? clamp(TraitRW[idx] / tSelf, -1.0f, 1.0f) : arcTrait;
                    const float batholithBlend = saturate(addT / 12.0f);
                    const float batholithDelta = (arcTrait > traitPrev) ? (tSelf * batholithBlend * (arcTrait - traitPrev)) : 0.0f;
                    TraitRW[idx] = TraitRW[idx] + addT * arcTrait + batholithDelta;
                }
            }
        }
    }

    // What comes back up does not pay for the arcs (ForearcSinkCS).
    if (idx < Uniforms.CellCount)
    {
        localArcAdd += Uniforms.DtMy * ScrapeGrowthAt(idx, ThicknessRW[idx]);
    }

    const float2 wSum = WaveActiveSum(float2(localArcAdd, localForearcW));
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = float4(wSum, 0.0f, 0.0f);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float2 total = float2(0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_ArcReduce[w].xy;
        }

        ArcPartialOut[groupId.x] = float4(total, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ArcBudgetFinishCS(uint3 laneId : SV_GroupThreadID, uniform uint partialCount)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint i = laneId.x; i < partialCount; i += 256u)
    {
        acc += ArcPartialIn[i].xy;
    }

    const float2 wSum = WaveActiveSum(acc);
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = float4(wSum, 0.0f, 0.0f);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float2 total = float2(0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_ArcReduce[w].xy;
        }

        const float4 prev = ArcBudgetRW[0];
        ArcBudgetRW[0] = float4(total.x, total.y, prev.z, prev.w);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ForearcSinkCS(uint3 tid : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID)
{
    const uint idx = tid.x;
    float localRemoved = 0.0f;
    float localLavaLost = 0.0f;

    if (idx < Uniforms.CellCount && Uniforms.ArcReturnRatio > 0.0f)
    {
        const float tSelf = ThicknessRW[idx];
        const float2 oState = OceanStateIn[idx];

        if (tSelf > k_OceanMarginKm && IsForearc(oState.y) && oState.x > k_SubductionMinSpeedKmPerMy)
        {
            const float w = oState.x - k_SubductionMinSpeedKmPerMy;
            const float4 budget = ArcBudgetIn[0];
            // Worn rock that sank at the trenches in the last step feeds the arcs first. The forearcs give the rest.
            const float totalArcT = max(budget.x - ArcBudgetIn[3].y, 0.0f);
            const float totalForearcW = budget.y;

            // Arc-balanced return plus Clift & Vannucchi (2009) basal subduction erosion along active trenches
            float rawRemove = Uniforms.ArcReturnRatio * Uniforms.DtMy * 0.18f * saturate(w / 25.0f);

            if (totalArcT > 0.0f && totalForearcW > 1e-6f)
            {
                rawRemove += (Uniforms.ArcReturnRatio * totalArcT) * (w / totalForearcW);
            }

            const float removeT = min(rawRemove, 0.5f * tSelf);
            const float tNew = tSelf - removeT;
            localRemoved = removeT;
            ThicknessRW[idx] = tNew;
            TraitRW[idx] = TraitRW[idx] * (tNew / tSelf);
            MaficRW[idx] = MaficRW[idx] * (tNew / tSelf);
        }

        const float tNow = ThicknessRW[idx];
        const float fallen = Uniforms.RootFallShare * EclogiteKm(MaficRW[idx], tNow);

        if (fallen > 0.0f)
        {
            const float left = (tNow - fallen) / tNow;
            localRemoved += fallen;
            ThicknessRW[idx] = tNow - fallen;
            MaficRW[idx] = min(MaficRW[idx], tNow) - fallen;
            const float lavaLost = min(VolcRW[idx], fallen);
            localLavaLost = lavaLost;
            VolcRW[idx] = VolcRW[idx] - lavaLost;
            TraitRW[idx] = TraitRW[idx] * left;
            DamageRW[idx] = DamageRW[idx] * left;
            CrustHeatRW[idx] = CrustHeatRW[idx] * left;
        }

        const float tLeft = ThicknessRW[idx];
        const float scraped = Uniforms.DtMy * ScrapeGrowthAt(idx, tLeft);

        if (scraped > 0.0f && tLeft > k_OceanMarginKm)
        {
            localRemoved -= scraped;
            ThicknessRW[idx] = tLeft + scraped;
            // like the mud of DenudeDepositCS: as stiff as the rock that it sticks to, and never more basaltic than average
            TraitRW[idx] = TraitRW[idx] * ((tLeft + scraped) / tLeft);
            MaficRW[idx] = MaficRW[idx] + (scraped * min(MaficRW[idx] / tLeft, Uniforms.MeanMaficShare));
        }
    }

    const float2 wSum = WaveActiveSum(float2(localRemoved, localLavaLost));
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = float4(wSum, 0.0f, 0.0f);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float2 total = float2(0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_ArcReduce[w].xy;
        }

        ArcPartialOut[groupId.x] = float4(total, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ForearcSinkFinishCS(uint3 laneId : SV_GroupThreadID, uniform uint partialCount)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint i = laneId.x; i < partialCount; i += 256u)
    {
        acc += ArcPartialIn[i].xy;
    }

    const float2 wSum = WaveActiveSum(acc);
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = float4(wSum, 0.0f, 0.0f);
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float2 stepSum = float2(0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            stepSum += gs_ArcReduce[w].xy;
        }

        const float4 prev = ArcBudgetRW[0];
        const float hi = prev.z;
        const float lo = prev.w;
        const float y = stepSum.x - lo;
        const float t = hi + y;
        ArcBudgetRW[0] = float4(prev.x, prev.y, t, (t - hi) - y);

        // Lava that sank with a root counts as erupted, like lava that wore away.
        const float4 prevVolc = ArcBudgetRW[3];
        const float yv = stepSum.y - prevVolc.w;
        const float tv = prevVolc.z + yv;
        ArcBudgetRW[3] = float4(prevVolc.x, prevVolc.y, tv, (tv - prevVolc.z) - yv);
    }
}

// Land denudation sink. Removes the crust that WearStepCS found: steep ground wears, a flat plateau does not.
// It sums two rooms for the removed volume. Margin room: crust thicker than k_OceanMarginKm, next to oceanic crust,
// whose top is below DenudeShelfKm under the sea. Basin room: cells of a closed inland depression (the capture-time
// solve writes a fill target per cell to BasinTargetIn, in the same height measure as DenudeHeight), up to that target,
// so a basin fills partway from its floor and stays a basin. Basin cells aggrade and are not denuded. Filling by room,
// never past the target, keeps both from piling up on one flat level. Partials: x = removed, y = margin room,
// z = basin room (all thickness, km).
internal float DenudeHeight(uint idx, float t_km)
{
    return UnifiedElevationKm(t_km, OceanElevIn[idx], OceanStateIn[idx].y, FlexureOffsetIn[idx], DynamicTopoIn[idx] - SeaStateIn[0].y)
        - SeaStateIn[0].x;
}

internal bool HasOceanNeighbour(uint idx)
{
    // Precomputed on read-only ThicknessIn by OceanStepCS (OceanStateScratch.y == k_ForearcFlag on continental margin cells).
    return IsForearc(OceanStateIn[idx].y);
}

internal float DenudeMarginRoom(uint idx, float t_km)
{
    if (t_km <= k_OceanMarginKm)
    {
        return 0.0f;
    }

    const float room = max(-Uniforms.DenudeShelfKm - DenudeHeight(idx, t_km), 0.0f) * Uniforms.InvCrustBuoyancy;
    return (room > 0.0f && HasOceanNeighbour(idx)) ? room : 0.0f;
}

// Where the sea is so low that crust of k_OceanMarginKm stands above the mud, the mud goes to the thinner crust at the foot
// of the coast. Reads ThicknessIn of the neighbours, so only WearStepCS may call it.
internal float DenudeFootRoom(uint idx, float t_km)
{
    if (t_km > k_OceanMarginKm || t_km <= Uniforms.EpsKm)
    {
        return 0.0f;
    }

    // the height without a trench, as for the crust beside it
    const float edgeHeight = UnifiedElevationKm(k_OceanMarginKm, 0.0f, 0.0f, FlexureOffsetIn[idx], DynamicTopoIn[idx] - SeaStateIn[0].y)
        - SeaStateIn[0].x;

    if (edgeHeight <= -Uniforms.DenudeShelfKm)
    {
        return 0.0f;
    }

    const uint4 nbrs = CellNbrsIn[idx];
    bool isFoot = false;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint nb = nbrs[k];
        const float tNb = ThicknessIn[nb];
        // crust far thinner than a margin can be the shore of a very low sea; bare sea floor sheds no mud
        const bool isDryCrust = tNb > Uniforms.EpsKm && DenudeHeight(nb, tNb) > 0.0f;
        isFoot = isFoot || tNb > k_OceanMarginKm || isDryCrust;
    }

    const float room = max(-Uniforms.DenudeShelfKm - DenudeHeight(idx, t_km), 0.0f) * Uniforms.InvCrustBuoyancy;
    return isFoot ? room : 0.0f;
}

static const float k_NoBasinTarget = -1.0e8f;

internal float DenudeBasinRoom(uint idx, float t_km)
{
    if (Uniforms.DenudeBasinShare <= 0.0f || t_km <= k_OceanMarginKm)
    {
        return 0.0f;
    }

    return max(BasinTargetIn[idx] - DenudeHeight(idx, t_km), 0.0f) * Uniforms.InvCrustBuoyancy;
}

// Retreat of cliffs by rock family (Markers.Common, k_FamilyStiffness has the names), hard rock = 1. Medians of hard, medium
// and weak rock: 2.9, 10 and 23 cm a year (Premaillon et al. 2018).
static const float k_WaveRetreatByFamily[10] = { 1.0f, 3.4f, 1.0f, 3.4f, 7.9f, 3.4f, 1.0f, 7.9f, 7.9f, 7.9f };
// The mean of our coasts, so that WaveRock moves the wear to weak rock and does not add to it.
static const float k_WaveRetreatMean = 2.0f;

internal float WaveRetreatOfRock(uint idx)
{
    float shares = 0.0f;
    float retreat = 0.0f;

    for (uint f = 0u; f < k_MarkerFamilyCount; ++f)
    {
        const float share = RockFamilyIn[idx * k_MarkerFamilyCount + f];
        shares += share;
        retreat += share * k_WaveRetreatByFamily[f];
    }

    // a cell without markers counts as mean rock
    const float ofMean = (shares > 0.0f) ? retreat / (shares * k_WaveRetreatMean) : 1.0f;
    return lerp(1.0f, ofMean, Uniforms.WaveRock);
}

// Wear follows the steepness of the ground, not its height (README, "Surface Processes, Denudation, and Sea
// Level"). The step is measured to the four neighbours, and the sea counts as height 0. Nothing wears below
// DenudeFloorKm above the sea, but for the waves.
[shader("compute")]
[numthreads(256, 1, 1)]
void WearStepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessIn[idx];
    const float height = DenudeHeight(idx, tSelf);
    const float freeboard = height - Uniforms.DenudeFloorKm;
    // Every cell of a basin keeps its crust, so the sink and the deposit pass see the same room.
    const bool inBasin = Uniforms.DenudeBasinShare > 0.0f && BasinTargetIn[idx] > k_NoBasinTarget;
    // --wear=0 turns off rivers and waves too, because DenudeSinkCS does not run
    const bool canWear = Uniforms.WearFrac > 0.0f && !inBasin;
    float wear = 0.0f;

    if (freeboard > 0.0f && canWear)
    {
        const uint4 nbrs = CellNbrsIn[idx];
        float sumSquares = 0.0f;

        [unroll]
        for (uint k = 0u; k < 4u; ++k)
        {
            const float step = max(DenudeHeight(nbrs[k], ThicknessIn[nbrs[k]]), 0.0f) - height;
            sumSquares += step * step;
        }

        // Rain drives the slopes too; the rivers have it already.
        // Rivers also wear flat ground that stands high above them. The two do not add: both are the relief of the cell.
        const float rate = max(Uniforms.WearFrac * RainIn[idx >> Uniforms.RainShift] * sqrt(0.25f * sumSquares), RiverWearIn[idx] * Uniforms.DtMy);
        wear = min(rate, min(freeboard * Uniforms.InvCrustBuoyancy, 0.5f * tSelf));
    }

    // Waves cut deeper than the rest: to the depth where margin deposits end, so the two never work on one cell.
    if (WaveWearIn[idx] > 0.0f && canWear)
    {
        const float overBase = max(height + Uniforms.DenudeShelfKm, 0.0f);
        wear = max(wear, min(WaveWearIn[idx] * WaveRetreatOfRock(idx) * Uniforms.DtMy, min(overBase * Uniforms.InvCrustBuoyancy, 0.5f * tSelf)));
    }

    // Below zero: room for mud at the foot of the coast, until DenudeDepositCS writes what it laid there.
    const float footRoom = canWear ? DenudeFootRoom(idx, tSelf) : 0.0f;
    WearStepOut[idx] = (footRoom > 0.0f) ? -footRoom : wear;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void DenudeSinkCS(uint3 tid : SV_DispatchThreadID, uint3 groupId : SV_GroupID, uint3 laneId : SV_GroupThreadID)
{
    const uint idx = tid.x;
    float4 local = float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (idx < Uniforms.CellCount)
    {
        const float tSelf = ThicknessRW[idx];
        const float freeboard = DenudeHeight(idx, tSelf) - Uniforms.DenudeFloorKm;
        // Every cell of a basin keeps its crust (only its room counts), so the deposit pass sees the same room.
        const bool inBasin = Uniforms.DenudeBasinShare > 0.0f && BasinTargetIn[idx] > k_NoBasinTarget;

        if (inBasin)
        {
            local.z = DenudeBasinRoom(idx, tSelf);
        }
        else if (freeboard > 0.0f || WearStepIn[idx] > 0.0f)
        {
            const float removeT = WearStepIn[idx];
            const float tNew = tSelf - removeT;
            // Bare sea floor that stands dry has no crust.
            const float kept = (tSelf > 0.0f) ? tNew / tSelf : 0.0f;
            local.x = removeT;
            ThicknessRW[idx] = tNew;
            TraitRW[idx] = TraitRW[idx] * kept;
            MaficRW[idx] = MaficRW[idx] * kept;
            // Infill sits on top, so denudation strips it first; any remainder strips LIP cover, then volcanic crust.
            const float fillPrev = BasinFillRW[idx];
            const float fillStripped = min(fillPrev, removeT);
            BasinFillRW[idx] = fillPrev - fillStripped;
            const float remAfterFill = removeT - fillStripped;

            if (remAfterFill > 0.0f)
            {
                const float lipPrev = LipRW[idx];
                const float lipStripped = min(lipPrev, remAfterFill);
                LipRW[idx] = lipPrev - lipStripped;
                const float volcOrig = VolcRW[idx];
                const float volcAfterLip = max(volcOrig - lipStripped, 0.0f);
                const float remAfterLip = remAfterFill - lipStripped;
                const float baseT = max(tSelf - fillPrev - lipPrev, 1e-4f);
                const float volcFrac = saturate(volcAfterLip / baseT);
                const float volcNew = max(volcAfterLip - remAfterLip * volcFrac, 0.0f);
                VolcRW[idx] = volcNew;
                local.w = volcOrig - volcNew;
            }
        }
        else
        {
            local.y = MudShareIn[idx] * (DenudeMarginRoom(idx, tSelf) + max(-WearStepIn[idx], 0.0f));
        }
    }

    const float4 wSum = WaveActiveSum(local);
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = wSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float4 total = float4(0.0f, 0.0f, 0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_ArcReduce[w];
        }

        ArcPartialOut[groupId.x] = total;
    }
}

// ArcBudget[1] = (step placed on margins, step margin room, Kahan hi/lo of the cumulative volume that leaves the
// crust). ArcBudget[2] = (step placed in basins, step basin room, Kahan hi/lo of the cumulative basin infill).
// Margin room counts times MudShareIn. Placed = min(share * removed, room) for each; the rest leaves, so the ledger closes. ArcBudget[3] = (step of worn volcanic
// crust, step that leaves, Kahan hi/lo of the cumulative worn volcanic crust).
[shader("compute")]
[numthreads(256, 1, 1)]
void DenudeSinkFinishCS(uint3 laneId : SV_GroupThreadID, uniform uint partialCount)
{
    float4 acc = float4(0.0f, 0.0f, 0.0f, 0.0f);

    for (uint i = laneId.x; i < partialCount; i += 256u)
    {
        acc += ArcPartialIn[i];
    }

    const float4 wSum = WaveActiveSum(acc);
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = laneId.x / waveSize;

    if (WaveIsFirstLane())
    {
        gs_ArcReduce[waveIdx] = wSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (laneId.x == 0u)
    {
        const uint waveCount = (256u + waveSize - 1u) / waveSize;
        float4 step = float4(0.0f, 0.0f, 0.0f, 0.0f);

        for (uint w = 0u; w < waveCount; ++w)
        {
            step += gs_ArcReduce[w];
        }

        const bool hasMargin = step.y > 1e-9f;
        const bool hasBasin = step.z > 1e-6f;
        // The shares are of an earlier step, so they stretch to the mud of this one, until the fullest cell has no room left.
        const float largestShare = SeaStateIn[0].z;
        const float mostPlaced = (largestShare > 0.0f) ? step.y / largestShare : step.y;
        const float placed = hasMargin ? min(Uniforms.DenudeMarginShare * step.x, mostPlaced) : 0.0f;
        const float placedBasin = hasBasin ? min(Uniforms.DenudeBasinShare * step.x, step.z) : 0.0f;
        const float stepLost = step.x - placed - placedBasin;

        const float4 prev = ArcBudgetRW[1];
        const float y = stepLost - prev.w;
        const float t = prev.z + y;
        ArcBudgetRW[1] = float4(placed, hasMargin ? step.y : 0.0f, t, (t - prev.z) - y);

        const float4 prevBasin = ArcBudgetRW[2];
        const float yb = placedBasin - prevBasin.w;
        const float tb = prevBasin.z + yb;
        ArcBudgetRW[2] = float4(placedBasin, hasBasin ? step.z : 0.0f, tb, (tb - prevBasin.z) - yb);

        const float4 prevVolc = ArcBudgetRW[3];
        const float yv = step.w - prevVolc.w;
        const float tv = prevVolc.z + yv;
        ArcBudgetRW[3] = float4(step.w, stepLost, tv, (tv - prevVolc.z) - yv);
    }
}

// Puts this step's placed volumes back in proportion to each cell's room (never past it): margins, then basins.
[shader("compute")]
[numthreads(256, 1, 1)]
void DenudeDepositCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 budget = ArcBudgetIn[1];
    const float4 basinBudget = ArcBudgetIn[2];
    const float tSelf = ThicknessRW[idx];
    float addT = 0.0f;
    bool basinCell = false;
    const float basinRoom = DenudeBasinRoom(idx, tSelf);

    if (Uniforms.DenudeBasinShare > 0.0f && BasinTargetIn[idx] > k_NoBasinTarget)
    {
        addT = (basinBudget.y > 0.0f) ? basinRoom * (basinBudget.x / basinBudget.y) : 0.0f;
        basinCell = true;
    }
    else if (budget.y > 0.0f && DenudeHeight(idx, tSelf) - Uniforms.DenudeFloorKm <= 0.0f)
    {
        addT = (DenudeMarginRoom(idx, tSelf) + max(-WearStepRW[idx], 0.0f)) * MudShareIn[idx] * (budget.x / budget.y);
    }

    if (WearStepRW[idx] < 0.0f)
    {
        WearStepRW[idx] = 0.0f;
    }

    if (addT > 0.0f)
    {
        const float tNew = tSelf + addT;
        ThicknessRW[idx] = tNew;
        TraitRW[idx] = (tSelf > 0.0f) ? TraitRW[idx] * (tNew / tSelf) : 0.0f;
        const float maficShare = (tSelf > 0.0f) ? MaficRW[idx] / tSelf : 0.0f;
        // Sediment comes from the land around, so it is like the rock under it, but never more basaltic than average.
        MaficRW[idx] = min(MaficRW[idx] + (addT * min(maficShare, Uniforms.MeanMaficShare)), tNew);

        if (basinCell)
        {
            BasinFillRW[idx] = BasinFillRW[idx] + addT;
        }
        else
        {
            WearStepRW[idx] = -addT;
        }
    }
}
