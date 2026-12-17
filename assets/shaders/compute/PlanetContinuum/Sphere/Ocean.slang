implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 12. Oceanic Age, Subduction Trenches, and Active-Margin Volcanic Arcs
// =============================================================================
//
// Runs strictly outside the elliptic velocity solve: ocean cells (T <= EpsKm) never enter BiCGStab/MG.
// OceanAge (0..200 My) advects upwind along DriveIn, resets toward 0 My at divergent spreading centers
// (mid-ocean ridges), and cools via Parsons & Sclater (1977) thermal subsidence. Active convergent coasts
// (v_sub > 0) carve offshore trenches and seed inland volcanic arcs (Andes / Cascades).

static const float k_OceanMarginKm = 20.0f;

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
        bool hasOceanNb = false;

        [unroll]
        for (uint k = 0u; k < 4u; ++k)
        {
            const uint packed = packedEdges[k];
            const uint eIdx = UnpackEdgeIdx(packed);
            const float sgn = UnpackEdgeSign(packed);
            const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

            if (ThicknessIn[nb] <= k_OceanMarginKm)
            {
                hasOceanNb = true;
                const float3 nOut = EdgeNormalLenIn[eIdx].xyz * sgn;
                const float3 vOcean = DriveIn[nb].xyz;
                const float vSub = dot(vSelf - vOcean, nOut);
                maxVSub = max(maxVSub, vSub);
            }
        }

        // Only genuine active subduction (v_sub > 12 km/My) seeds an arc; tag the 1-cell shoreline as
        // forearc (OceanStateOut.y = 1) so volcanic deposition occurs inland rather than as a beach dike.
        const float arcSeed = saturate((maxVSub - 12.0f) / 30.0f);
        OceanStateOut[idx] = float2(0.0f, hasOceanNb ? 1.0f : 0.0f);
        ArcOut[idx] = arcSeed;
        return;
    }

    // Ocean / thin transitional cell (T <= 20 km): upwind OceanAge along DriveIn + ridge birth + offshore trench
    const float2 statePrev = OceanStateIn[idx];
    const float agePrev = statePrev.x;
    const float trenchPrev = statePrev.y;

    float ageFlux = 0.0f;
    float divDrive = 0.0f;
    float maxVSub = 0.0f;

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

        if (nbContinent)
        {
            const float3 vLand = VelIn[nb].xyz;
            const float vSub = dot(driveSelf.xyz - vLand, nOut);
            maxVSub = max(maxVSub, vSub);
        }

        const float3 vEdge = 0.5f * (driveSelf.xyz + DriveIn[nb].xyz);
        const float vn = dot(vEdge, nOut);
        divDrive += vn * edgeLen;

        // Incoming ocean neighbor brings its age; incoming continent neighbor seeds 0 My (rifted passive margin)
        const float ageNb = nbContinent ? 0.0f : OceanStateIn[nb].x;
        const float ageUp = (vn >= 0.0f) ? agePrev : ageNb;
        ageFlux += vn * edgeLen * ageUp;
    }

    divDrive *= invArea;

    // Conservative upwind update for advective age transport: d(age)/dt + div(v * age) - age * div(v) = 1
    // (using non-conservative form ageNext = agePrev - dt * invArea * (ageFlux - agePrev * divDrive * area) + dt)
    const float advectDelta = Uniforms.DtMy * (invArea * ageFlux - agePrev * divDrive);
    float ageNext = clamp(agePrev - advectDelta + Uniforms.DtMy, 0.0f, 200.0f);

    // Mid-ocean ridge birth: reset age smoothly toward 0 My over mantle upwellings or divergent spreading centers
    const float ridgeUpwell = saturate((driveSelf.w - 0.18f) / 0.35f);
    const float ridgeDiv = saturate((divDrive - 0.012f) / 0.04f);
    const float ridgeStrength = max(ridgeUpwell, ridgeDiv);

    if (ridgeStrength > 0.0f)
    {
        const float resetFactor = exp(-Uniforms.DtMy * 0.45f * ridgeStrength);
        ageNext *= resetFactor;
    }

    // Subduction trench depth on ocean side of active convergent coasts (0..3.8 km extra depth)
    const float targetTrench = 3.8f * saturate((maxVSub - 5.0f) / 35.0f);
    const float trenchBlend = 1.0f - exp(-Uniforms.DtMy / 3.5f);
    const float trenchNext = lerp(trenchPrev, targetTrench, trenchBlend);

    OceanStateOut[idx] = float2(ageNext, trenchNext);
    ArcOut[idx] = 0.0f;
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

    if (ThicknessIn[idx] <= 20.0f)
    {
        ArcOut[idx] = 0.0f;
        return;
    }

    const uint4 packedEdges = CellEdgesIn[idx];
    float sum = ArcIn[idx];
    float wSum = 1.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint eIdx = UnpackEdgeIdx(packedEdges[k]);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

        if (ThicknessIn[nb] > 20.0f)
        {
            sum += 0.85f * ArcIn[nb];
            wSum += 0.85f;
        }
    }

    ArcOut[idx] = sum / wSum;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ArcDepositCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessRW[idx];
    const float2 oState = OceanStateIn[idx];
    OceanStateRW[idx] = oState;

    if (tSelf <= k_OceanMarginKm)
    {
        // Parsons & Sclater (1977) thermal subsidence: -2.5 km at ridges to -5.6 km at 90+ My, minus trench.
        // Kept defined under thin transitional/seamount crust (T <= 20 km) so elevation blends smoothly with no step cliff.
        const float effAge = min(oState.x, 90.0f);
        const float oceanElev = -2.5f - 0.35f * sqrt(max(effAge, 0.0f)) - oState.y;
        OceanElevOut[idx] = oceanElev;
        return;
    }

    OceanElevOut[idx] = 0.0f;

    // Exclude the 1-cell forearc/shoreline (oState.y > 0.5) so volcanic arcs erupt 100-200 km inland
    // above the dehydrating slab rather than forming a raised perimeter dike along the beach.
    if (Uniforms.ArcDepositRate > 0.0f && oState.y < 0.5f)
    {
        const float arcStrength = ArcIn[idx];

        if (arcStrength > 0.01f)
        {
            // Bounded Andean/Cascade volcanic arc accretion (tapers to zero by 78 km thickness,
            // with a hard per-cell per-step rate cap of 0.35 km/My to prevent single-cell spikes)
            const float capFactor = saturate((78.0f - tSelf) / 42.0f);
            const float rawAdd = Uniforms.DtMy * Uniforms.ArcDepositRate * arcStrength * capFactor;
            const float addT = min(rawAdd, 0.35f * Uniforms.DtMy);
            ThicknessRW[idx] = tSelf + addT;
            VolcRW[idx] = VolcRW[idx] + addT;

            // Subduction-arc granitoid batholith: stiffer than soft margin sediment (-0.70), softer than craton/LIP (+0.85)
            const float arcTrait = 0.45f;
            const float traitPrev = (tSelf > k_TracerFloor) ? clamp(TraitRW[idx] / tSelf, -1.0f, 1.0f) : arcTrait;
            const float batholithBlend = saturate(addT / 12.0f);
            const float batholithDelta = (arcTrait > traitPrev) ? (tSelf * batholithBlend * (arcTrait - traitPrev)) : 0.0f;
            TraitRW[idx] = TraitRW[idx] + addT * arcTrait + batholithDelta;
        }
    }
}
