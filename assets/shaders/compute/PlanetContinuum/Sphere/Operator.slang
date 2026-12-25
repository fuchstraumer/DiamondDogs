implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// Credits: England and McKenzie (1982), thin viscous sheet; Jasak (1996), non-orthogonal correction.
// References: applications/PlanetGen/continuum/REFERENCES.md

// =============================================================================
// 2. Accelerated Pseudo-Transient Solve (England & McKenzie 1982, 3D Tangent)
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PtCellGradCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const uint land = CellLandIn[idx];

    if (!LandSelf(land))
    {
        CellGradOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const float3 vSelf = VelIn[idx].xyz;
    const uint4 packedEdges = CellEdgesIn[idx];
    const uint4 nbrs = CellNbrsIn[idx];

    float3 b1, b2;
    BuildTangentBasis(r, b1, b2);

    // 2x2 tangent velocity gradient: g_ab = e_a . (grad_s v . e_b)
    float g11 = 0.0f;
    float g12 = 0.0f;
    float g21 = 0.0f;
    float g22 = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (!LandNbr(land, k))
        {
            continue;
        }

        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const float3 dv = 0.5f * (VelIn[nbrs[k]].xyz - vSelf);
        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;

        const float dv1 = dot(dv, b1);
        const float dv2 = dot(dv, b2);
        const float n1 = dot(nOut, b1) * edgeLen;
        const float n2 = dot(nOut, b2) * edgeLen;

        g11 += dv1 * n1;
        g12 += dv1 * n2;
        g21 += dv2 * n1;
        g22 += dv2 * n2;
    }

    CellGradOut[idx] = float4(g11, g12, g21, g22) * invArea;
}

internal float3 EvalCellGradAlong(uint cellIdx, float3 dir)
{
    const float3 r = CellPosIn[cellIdx].xyz;
    float3 b1, b2;
    BuildTangentBasis(r, b1, b2);
    const float4 g = CellGradIn[cellIdx];
    const float d1 = dot(dir, b1);
    const float d2 = dot(dir, b2);
    return b1 * (g.x * d1 + g.y * d2) + b2 * (g.z * d1 + g.w * d2);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PtEdgeTractionCS(uint3 tid : SV_DispatchThreadID)
{
    const uint eIdx = tid.x;

    if (eIdx >= Uniforms.EdgeCount)
    {
        return;
    }

    const uint2 cells = EdgeCellsIn[eIdx];
    const float4 coeffA = CellCoeffIn[cells.x];
    const float4 coeffB = CellCoeffIn[cells.y];

    // Stress-free coastline: zero traction on land-ocean or ocean-ocean edges
    if (coeffA.x <= 0.0f || coeffB.x <= 0.0f)
    {
        EdgeTractionOut[eIdx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float cEdge = HarmonicEdgeCoeff(coeffA.z, coeffB.z);
    const float4 nLen = EdgeNormalLenIn[eIdx];
    const float4 midDist = EdgeMidDistIn[eIdx];
    const float3 nVec = nLen.xyz;
    const float edgeLen = nLen.w;
    const float3 mVec = midDist.xyz;
    const float dist = midDist.w;
    const float3 tVec = cross(mVec, nVec);

    // Tangential derivative along the edge from averaged cell gradients
    const float3 dVdt = 0.5f * (EvalCellGradAlong(cells.x, tVec) + EvalCellGradAlong(cells.y, tVec));
    const float dvn_dt = dot(dVdt, nVec);
    const float dvt_dt = dot(dVdt, tVec);

    // Compact 2-point chord derivative with FVM non-orthogonal correction (Jasak 1996):
    // dV/ds_chord = c_n * (dV/dn) + c_t * (dV/dt)  =>  dV/dn = (dV/ds_chord - c_t * dV/dt) / c_n.
    // On polar HEALPix quads the chord tilts up to 40 deg from nVec; without this correction,
    // pure rigid-body rotation produces fake normal stress that flips sign across polar face seams.
    const float3 rA = CellPosIn[cells.x].xyz;
    const float3 rB = CellPosIn[cells.y].xyz;
    const float3 chordTang = ProjectTangent(rB - rA, mVec);
    const float3 eAB = chordTang / max(length(chordTang), k_SmallEps);
    const float cN = max(dot(eAB, nVec), 0.5f);
    const float cT = dot(eAB, tVec);

    const float3 dVChord = (VelIn[cells.y].xyz - VelIn[cells.x].xyz) / max(dist, k_SmallEps);
    const float3 dVdn = (dVChord - cT * dVdt) / cN;
    const float dvn_dn = dot(dVdn, nVec);
    const float dvt_dn = dot(dVdn, tVec);

    // England & McKenzie (1982): tau = 2*C*(eps + tr(eps)*I)
    const float tauNN = 2.0f * cEdge * (2.0f * dvn_dn + dvt_dt);
    const float tauNT = cEdge * (dvt_dn + dvn_dt);

    const float3 traction = edgeLen * (tauNN * nVec + tauNT * tVec);
    EdgeTractionOut[eIdx] = float4(traction, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PtUpdateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        VelRW[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        PtDvRW[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float a = coeff.y;
    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float3 divTau = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        divTau += sgn * EdgeTractionIn[eIdx].xyz;
    }

    divTau = ProjectTangent(divTau * invArea, r);

    const float4 forceDtau = CellForceIn[idx];
    const float3 vCurr = VelRW[idx].xyz;
    const float3 resid = ProjectTangent(divTau - a * vCurr + forceDtau.xyz, r);

    const float3 dvPrev = PtDvRW[idx].xyz;
    const float3 dvNext = ProjectTangent(Uniforms.PtDamp * dvPrev + forceDtau.w * resid, r);
    const float3 vNext = ProjectTangent(vCurr + dvNext, r);

    PtDvRW[idx] = float4(dvNext, 0.0f);
    VelRW[idx] = float4(vNext, 0.0f);
}

// =============================================================================
// 3. Residual & RHS Norm Reductions
// =============================================================================


[shader("compute")]
[numthreads(256, 1, 1)]
void RhsNormCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float acc = 0.0f;

    if (idx < Uniforms.CellCount && CellCoeffIn[idx].x > 0.0f)
    {
        const float3 f = CellForceIn[idx].xyz;
        acc = dot(f, f);
    }

    gs_Norm[gtid.x] = acc;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
        {
            gs_Norm[gtid.x] += gs_Norm[gtid.x + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        PartialNormOut[gid.x] = gs_Norm[0];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PtResidualNormCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float acc = 0.0f;

    if (idx < Uniforms.CellCount)
    {
        const float4 coeff = CellCoeffIn[idx];

        if (coeff.x > 0.0f)
        {
            const float4 cellPos = CellPosIn[idx];
            const float3 r = cellPos.xyz;
            const float invArea = cellPos.w;
            const uint4 packedEdges = CellEdgesIn[idx];

            float3 divTau = float3(0.0f, 0.0f, 0.0f);

            [unroll]
            for (uint k = 0u; k < 4u; ++k)
            {
                const uint packed = packedEdges[k];
                const uint eIdx = UnpackEdgeIdx(packed);
                const float sgn = UnpackEdgeSign(packed);
                divTau += sgn * EdgeTractionIn[eIdx].xyz;
            }

            divTau = ProjectTangent(divTau * invArea, r);
            const float3 resid = ProjectTangent(divTau - coeff.y * VelIn[idx].xyz + CellForceIn[idx].xyz, r);
            acc = dot(resid, resid);
        }
    }

    gs_Norm[gtid.x] = acc;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
        {
            gs_Norm[gtid.x] += gs_Norm[gtid.x + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        PartialNormOut[gid.x] = gs_Norm[0];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ReduceNormFinishCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount)
{
    float acc = 0.0f;

    for (uint idx = gtid.x; idx < partialCount; idx += 256u)
    {
        acc += PartialNormIn[idx];
    }

    gs_Norm[gtid.x] = acc;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
        {
            gs_Norm[gtid.x] += gs_Norm[gtid.x + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        NormResultOut[0] = gs_Norm[0];
    }
}

