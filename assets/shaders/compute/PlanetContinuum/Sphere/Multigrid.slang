implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 9. Multigrid-preconditioned BiCGStab (Opus, 2026-12-06)
// =============================================================================
// The operator is the one the PT solve uses: PtCellGradCS and PtEdgeTractionCS give the edge tractions of the
// operator input, and A x = a x - div(tau(x)) on land cells. Each multigrid level runs the same kernels on its own
// buffers (the level prefix picks them). The design and its tests are in
// applications/PlanetGen/scripts/continuum/mg_sphere_proto.py.

internal float3 CellDivTau(uint idx, float3 r, float invArea)
{
    const uint4 packedEdges = CellEdgesIn[idx];
    float3 divTau = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        divTau += UnpackEdgeSign(packed) * EdgeTractionIn[UnpackEdgeIdx(packed)].xyz;
    }

    return ProjectTangent(divTau * invArea, r);
}

// P[fine cell, coarse cell in slot]: the base weight over the land coarse cells' weight sum; zero off land. The caller
// checks that the coarse cell is land.
internal float ProlongWeight(uint fine_cell, uint slot)
{
    const float norm = FineProlongNormIn[fine_cell];

    if (FineCellCoeffIn[fine_cell].x <= 0.0f || norm <= 0.0f)
    {
        return 0.0f;
    }

    return FineProlongWIn[fine_cell][slot] / norm;
}

internal float SafeDivide(float num, float den)
{
    const float mag = max(abs(den), k_TinyEps);
    return num / ((den < 0.0f) ? -mag : mag);
}

// Coarse coefficients from the 4 children (nested HEALPix: children of J are 4J..4J+3). A coarse cell is land when any
// child is land, so no island or sliver is invisible to the coarse grid; its drag and viscosity are the means over its
// land children.
[shader("compute")]
[numthreads(256, 1, 1)]
void MgCoarsenCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    float landCount = 0.0f;
    float aSum = 0.0f;
    float cSum = 0.0f;

    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        const float4 child = FineCellCoeffIn[idx * 4u + c];

        if (child.x > 0.0f)
        {
            landCount += 1.0f;
            aSum += child.y;
            cSum += child.z;
        }
    }

    const float m = (landCount >= 1.0f) ? 1.0f : 0.0f;
    const float inv = m / max(landCount, 1.0f);
    CellCoeffOut[idx] = float4(m, aSum * inv, cSum * inv, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgProlongNormCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const uint4 src = ProlongIdxIn[idx];
    const float4 w = ProlongWIn[idx];
    float norm = 0.0f;

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        norm += (CoarseCellCoeffIn[src[s]].x > 0.0f) ? w[s] : 0.0f;
    }

    ProlongNormOut[idx] = norm;
}

// b_coarse = the transpose of the prolongation applied to the fine residual. GalRapCS uses the same weights, so the
// coarse operator is R A P with R = P^T.
[shader("compute")]
[numthreads(256, 1, 1)]
void MgRestrictCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgBOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const uint begin = RestrictStartIn[idx];
    const uint end = RestrictStartIn[idx + 1u];
    float3 acc = float3(0.0f, 0.0f, 0.0f);

    for (uint e = begin; e < end; ++e)
    {
        const uint2 entry = RestrictListIn[e];
        acc += ProlongWeight(entry.x, entry.y) * FineMgRIn[entry.x].xyz;
    }

    MgBOut[idx] = float4(ProjectTangent(acc, CellPosIn[idx].xyz), 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgProlongAddCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float norm = ProlongNormIn[idx];

    if (CellCoeffIn[idx].x <= 0.0f || norm <= 0.0f)
    {
        return;
    }

    const uint4 src = ProlongIdxIn[idx];
    const float4 w = ProlongWIn[idx];
    float3 e = float3(0.0f, 0.0f, 0.0f);

    [unroll]
    for (uint s = 0u; s < 4u; ++s)
    {
        if (CoarseCellCoeffIn[src[s]].x > 0.0f)
        {
            e += w[s] * CoarseMgXIn[src[s]].xyz;
        }
    }

    const float3 r = CellPosIn[idx].xyz;
    MgX[idx] = float4(ProjectTangent(MgX[idx].xyz + e / norm, r), 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgZeroCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        MgX[tid.x] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MgResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        MgROut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 ax = coeff.y * MgXIn[idx].xyz - CellDivTau(idx, cellPos.xyz, cellPos.w);
    MgROut[idx] = float4(ProjectTangent(MgBIn[idx].xyz - ax, cellPos.xyz), 0.0f);
}

// y = A x for the BiCGStab products. The edge tractions of x come from the two passes before this one.
[shader("compute")]
[numthreads(256, 1, 1)]
void ApplyOpCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        OpOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 ax = coeff.y * OpXIn[idx].xyz - CellDivTau(idx, cellPos.xyz, cellPos.w);
    OpOut[idx] = float4(ProjectTangent(ax, cellPos.xyz), 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void VecCopyCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        VecDstOut[tid.x] = VecSrcIn[tid.x];
    }
}

// p = r + beta (p - omega v)
[shader("compute")]
[numthreads(256, 1, 1)]
void BicgUpdatePCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float beta = BicgScalarsIn[9];
    const float omega = BicgScalarsIn[2];
    BiP[idx] = float4(BiRIn[idx].xyz + beta * (BiP[idx].xyz - omega * BiVIn[idx].xyz), 0.0f);
}

// s = r - alpha v
[shader("compute")]
[numthreads(256, 1, 1)]
void BicgUpdateSCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx < Uniforms.CellCount)
    {
        BiSOut[idx] = float4(BiRIn[idx].xyz - BicgScalarsIn[1] * BiVIn[idx].xyz, 0.0f);
    }
}

// x += alpha ph + omega sh; r = s - omega t
[shader("compute")]
[numthreads(256, 1, 1)]
void BicgUpdateXRCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float alpha = BicgScalarsIn[1];
    const float omega = BicgScalarsIn[2];

    if (CellCoeffIn[idx].x > 0.0f)
    {
        BiXRW[idx] = float4(BiXRW[idx].xyz + alpha * BiPhIn[idx].xyz + omega * BiShIn[idx].xyz, 0.0f);
    }

    BiROut[idx] = float4(BiSIn[idx].xyz - omega * BiTIn[idx].xyz, 0.0f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void DotPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float acc = 0.0f;

    if (idx < Uniforms.CellCount && CellCoeffIn[idx].x > 0.0f)
    {
        acc = dot(DotAIn[idx].xyz, DotBIn[idx].xyz);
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
void DotFinishCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform uint slot)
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
        BicgScalars[slot] = gs_Norm[0];
    }
}

// mode 0: start (rho = alpha = omega = 1, beta = 0). 1: beta = (rho_new / rho) (alpha / omega), rho = rho_new.
// 2: alpha = rho / (r0, v). 3: omega = (t, s) / (t, t).
[shader("compute")]
[numthreads(1, 1, 1)]
void BicgScalarsCS(uniform uint mode)
{
    switch (mode)
    {
    case 0u:
        BicgScalars[0] = 1.0f;
        BicgScalars[1] = 1.0f;
        BicgScalars[2] = 1.0f;
        BicgScalars[9] = 0.0f;
        break;
    case 1u:
        BicgScalars[9] = SafeDivide(BicgScalars[3], BicgScalars[0]) * SafeDivide(BicgScalars[1], BicgScalars[2]);
        BicgScalars[0] = BicgScalars[3];
        break;
    case 2u:
        BicgScalars[1] = SafeDivide(BicgScalars[0], BicgScalars[4]);
        break;
    default:
        BicgScalars[2] = SafeDivide(BicgScalars[5], BicgScalars[6]);
        break;
    }
}

