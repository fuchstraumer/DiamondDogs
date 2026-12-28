implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 5. Unsplit 2D Finite-Volume Advection (SSP-RK2 + Limited MUSCL + Multi-D THINC)
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void AdvectGradCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tSelf = ThicknessIn[idx];
    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float3 gradT = float3(0.0f, 0.0f, 0.0f);
    float3 edgeMidPos[4];
    float tMin = tSelf;
    float tMax = tSelf;
    const float invDx = Uniforms.PlanetRadiusKm / max(Uniforms.DxKm, k_SmallEps);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float tNb = ThicknessIn[nb];
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 mVec = EdgeMidDistIn[eIdx].xyz;

        gradT += (nLen.w * 0.5f * (tNb - tSelf)) * (nLen.xyz * sgn);
        edgeMidPos[k] = ProjectTangent(mVec - r, r) * invDx;
        tMin = min(tMin, tNb);
        tMax = max(tMax, tNb);
    }

    gradT = ProjectTangent(gradT * invArea, r);

    // Solve for one cell-level 2D THINC/QQ offset d on coast cells (shared by all 4 edges).
    float thincD = k_ThincInactive;
    const float gradMag = length(gradT);
    const float span = tMax - tMin;

    if (tMin < Uniforms.ThincSeaKm && span > 1e-4f && gradMag > 1e-6f)
    {
        const float phi = (tSelf - tMin) / span;

        if (phi > k_ThincPhiEps && phi < 1.0f - k_ThincPhiEps)
        {
            const float3 nCoast = gradT / gradMag;
            // Edges 0/2 (W/E) and 1/3 (N/S) are opposite pairs on every HEALPix quad.
            const float3 e1 = 0.5f * (edgeMidPos[2] - edgeMidPos[0]);
            const float3 e2 = 0.5f * (edgeMidPos[1] - edgeMidPos[3]);
            const float s1 = dot(nCoast, e1);
            const float s2 = dot(nCoast, e2);
            thincD = SolveThincQQOffset(phi, Uniforms.ThincBeta, s1, s2);
        }
    }

    // xyz = unclamped cell-centered gradient, w = THINC/QQ offset d (or k_ThincInactive)
    AdvectGradOut[idx] = float4(gradT, thincD);
    AdvectRangeOut[idx] = float2(tMin, tMax);
}

internal float LimiterMC(float a, float b)
{
    if (a * b <= 0.0f)
    {
        return 0.0f;
    }

    const float absA = abs(a);
    const float absB = abs(b);
    const float mag = min(min(2.0f * absA, 2.0f * absB), 0.5f * abs(a + b));
    return (a > 0.0f) ? mag : -mag;
}

internal float LimiterSuperbee(float a, float b)
{
    if (a * b <= 0.0f)
    {
        return 0.0f;
    }

    const float absA = abs(a);
    const float absB = abs(b);
    const float mag = max(min(2.0f * absA, absB), min(absA, 2.0f * absB));
    return (a > 0.0f) ? mag : -mag;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AdvectEdgeFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint eIdx = tid.x;

    if (eIdx >= Uniforms.EdgeCount)
    {
        return;
    }

    const uint2 cells = EdgeCellsIn[eIdx];
    const float4 nLen = EdgeNormalLenIn[eIdx];
    const float3 nVec = nLen.xyz;
    const float edgeLen = nLen.w;
    const float dist = EdgeMidDistIn[eIdx].w;

    const float tA = ThicknessIn[cells.x];
    const float tB = ThicknessIn[cells.y];
    const bool landA = (tA > Uniforms.EpsKm);
    const bool landB = (tB > Uniforms.EpsKm);
    // An empty ocean cell has no crust to block an advancing coast; use the land velocity on land-ocean edges.
    const float3 vFace = (landA != landB)
        ? (landA ? VelIn[cells.x].xyz : VelIn[cells.y].xyz)
        : (0.5f * (VelIn[cells.x].xyz + VelIn[cells.y].xyz));
    const float vn = dot(vFace, nVec);
    const float absVn = abs(vn);

    if (absVn < 1e-12f)
    {
        EdgeFluxOut[eIdx] = 0.0f;
        return;
    }

    const bool flowAtoB = (vn >= 0.0f);
    const uint up = flowAtoB ? cells.x : cells.y;
    const uint dn = flowAtoB ? cells.y : cells.x;

    const float tUp = ThicknessIn[up];
    const float tDn = ThicknessIn[dn];

    if (tUp <= 0.0f)
    {
        EdgeFluxOut[eIdx] = 0.0f;
        return;
    }

    const float cAbs = clamp(absVn * Uniforms.DtMy * edgeLen * Uniforms.InvCellAreaKm2, 0.0f, 0.99f);
    const float4 gradAndD = AdvectGradIn[up];
    const float3 rawGrad = gradAndD.xyz;
    const float thincD = gradAndD.w;
    const float2 range = AdvectRangeIn[up];
    const float tMin = range.x;
    const float tMax = range.y;

    float tFace = tUp;

    if (thincD < 1e20f)
    {
        // Cell-normal 2D THINC/QQ (Xie and Xiao, JCP 349, 2017): 2-point Gauss quadrature along the edge
        // using the upwind cell's single planar tanh interface (no per-edge switching).
        const float3 nCoast = rawGrad / max(length(rawGrad), 1e-12f);
        const float3 rUp = CellPosIn[up].xyz;
        const float3 mVec = EdgeMidDistIn[eIdx].xyz;
        const float3 tVec = cross(mVec, nVec);
        const float invDx = 1.0f / max(Uniforms.DxKm, k_SmallEps);
        const float3 pMid = ProjectTangent(mVec - rUp, rUp) * (Uniforms.PlanetRadiusKm * invDx);
        const float pCenter = dot(nCoast, pMid);
        const float pHalf = (0.5f * k_InvSqrt3 * edgeLen * invDx) * dot(nCoast, tVec);
        const float phiA = 0.5f * (1.0f + tanh(Uniforms.ThincBeta * (pCenter + pHalf + thincD)));
        const float phiB = 0.5f * (1.0f + tanh(Uniforms.ThincBeta * (pCenter - pHalf + thincD)));
        const float phiFace = 0.5f * (phiA + phiB);
        tFace = tMin + (tMax - tMin) * phiFace;
    }
    else
    {
        // Per-edge MC slope limiter along the cell-center chord (matches dFwd = tDn - tUp on skewed polar quads)
        const float dFwd = tDn - tUp;
        const float3 rUp = CellPosIn[up].xyz;
        const float3 rDn = CellPosIn[dn].xyz;
        const float3 chord = ProjectTangent(rDn - rUp, rUp);
        const float3 chordDir = chord / max(length(chord), k_SmallEps);
        const float dCentered = dot(rawGrad, chordDir) * dist;
        const float dBwd = 2.0f * dCentered - dFwd;
        const float slope = LimiterMC(dBwd, dFwd);
        tFace = clamp(tUp + 0.5f * (1.0f - cAbs) * slope, tMin, tMax);
    }

    // Signed volume flux (km^3): positive from cellA to cellB
    const float volFlux = vn * Uniforms.DtMy * edgeLen * max(tFace, 0.0f);
    EdgeFluxOut[eIdx] = volFlux;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AdvectPositivityCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float availVol = max(ThicknessIn[idx], 0.0f) * Uniforms.CellAreaKm2;
    const uint4 packedEdges = CellEdgesIn[idx];

    float outVol = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        // sgn * flux > 0 means volume leaves this cell across edge k
        outVol += max(sgn * EdgeFluxIn[eIdx], 0.0f);
    }

    ScaleOut[idx] = (outVol > availVol && outVol > k_TinyEps) ? (availVol / outVol) : 1.0f;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void AdvectApplyCS(uint3 tid : SV_DispatchThreadID, uniform uint isStage2)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float invArea = CellPosIn[idx].w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float dT = 0.0f;
    float dVolc = 0.0f;
    float dTrait = 0.0f;
    float dDamage = 0.0f;
    float dHeat = 0.0f;
    float dMafic = 0.0f;
    float dLip = 0.0f;
    float dBasinFill = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const float rawFlux = EdgeFluxIn[eIdx];

        if (rawFlux == 0.0f)
        {
            continue;
        }

        const uint2 cells = EdgeCellsIn[eIdx];
        const bool flowAtoB = (rawFlux >= 0.0f);
        const uint up = flowAtoB ? cells.x : cells.y;
        const uint dn = flowAtoB ? cells.y : cells.x;
        const float scaledFlux = rawFlux * ScaleIn[up];

        // Outgoing flux subtracts from this cell; incoming flux adds
        const float signedDelta = -sgn * scaledFlux;
        const float tUp = ThicknessIn[up];
        const float invTUp = (tUp > k_TracerFloor) ? (1.0f / tUp) : 0.0f;

        dT += signedDelta;
        dVolc += signedDelta * (VolcIn[up] * invTUp);
        dTrait += signedDelta * (TraitIn[up] * invTUp);
        dDamage += signedDelta * (DamageIn[up] * invTUp);
        dHeat += signedDelta * (CrustHeatIn[up] * invTUp);
        dBasinFill += signedDelta * (BasinFillIn[up] * invTUp);

        const float qUp = LipIn[up] * invTUp;
        const float maficUp = MaficIn[up] * invTUp;
        float qFace = qUp;
        float maficFace = maficUp;

        if (qUp > 0.0f || maficUp > 0.0f)
        {
            const float tDn = ThicknessIn[dn];
            const float qDn = (tDn > k_TracerFloor) ? (LipIn[dn] / tDn) : qUp;
            const uint4 upEdges = CellEdgesIn[up];
            uint oppSlot = 0u;

            [unroll]
            for (uint m = 0u; m < 4u; ++m)
            {
                if (UnpackEdgeIdx(upEdges[m]) == eIdx)
                {
                    oppSlot = m ^ 2u;
                }
            }

            const uint oppEdge = UnpackEdgeIdx(upEdges[oppSlot]);
            const uint upPrev = OtherCell(EdgeCellsIn[oppEdge], up);
            const float tPrev = ThicknessIn[upPrev];
            const float qPrev = (tPrev > k_TracerFloor) ? (LipIn[upPrev] / tPrev) : qUp;
            const float cAbs = clamp(abs(scaledFlux) * invArea * invTUp, 0.0f, 1.0f);
            const float slope = LimiterSuperbee(qUp - qPrev, qDn - qUp);
            qFace = (qUp > 0.0f) ? clamp(qUp + 0.5f * (1.0f - cAbs) * slope, 0.0f, 1.0f) : qUp;

            const float maficDn = (tDn > k_TracerFloor) ? (MaficIn[dn] / tDn) : maficUp;
            const float maficPrev = (tPrev > k_TracerFloor) ? (MaficIn[upPrev] / tPrev) : maficUp;
            const float maficSlope = LimiterSuperbee(maficUp - maficPrev, maficDn - maficUp);
            maficFace = clamp(maficUp + 0.5f * (1.0f - cAbs) * maficSlope, 0.0f, 1.0f);
        }

        dLip += signedDelta * qFace;
        dMafic += signedDelta * maficFace;
    }

    const float tEuler = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    const float vEuler = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    const float trEuler = TraitIn[idx] + dTrait * invArea;
    const float dmgEuler = max(DamageIn[idx] + dDamage * invArea, 0.0f);
    const float heatEuler = max(CrustHeatIn[idx] + dHeat * invArea, 0.0f);
    const float maficEuler = max(MaficIn[idx] + dMafic * invArea, 0.0f);
    const float lipEuler = max(LipIn[idx] + dLip * invArea, 0.0f);
    const float fillEuler = max(BasinFillIn[idx] + dBasinFill * invArea, 0.0f);

    if (isStage2 != 0u)
    {
        // SSP-RK2 Heun blend with base state
        ThicknessOut[idx] = 0.5f * (ThicknessBaseIn[idx] + tEuler);
        VolcOut[idx] = 0.5f * (VolcBaseIn[idx] + vEuler);
        TraitOut[idx] = 0.5f * (TraitBaseIn[idx] + trEuler);
        DamageOut[idx] = 0.5f * (DamageBaseIn[idx] + dmgEuler);
        CrustHeatOut[idx] = 0.5f * (CrustHeatBaseIn[idx] + heatEuler);
        MaficOut[idx] = 0.5f * (MaficBaseIn[idx] + maficEuler);
        LipOut[idx] = 0.5f * (LipBaseIn[idx] + lipEuler);
        BasinFillOut[idx] = 0.5f * (BasinFillBaseIn[idx] + fillEuler);
    }
    else
    {
        ThicknessOut[idx] = tEuler;
        VolcOut[idx] = vEuler;
        TraitOut[idx] = trEuler;
        DamageOut[idx] = dmgEuler;
        CrustHeatOut[idx] = heatEuler;
        MaficOut[idx] = maficEuler;
        LipOut[idx] = lipEuler;
        BasinFillOut[idx] = fillEuler;
    }
}

