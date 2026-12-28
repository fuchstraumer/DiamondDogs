implementing ClimateSphere;
import SolverDoubleFloat;
import SolverReductions;
import SolverBicgScalars;
import SolverDirectInvert;
__include "ClimateBindings";

// =============================================================================
// Scalar GPU operator, MG hierarchy setup, smoother, transfer, & BiCGStab ops
// =============================================================================

internal float EvalScalarOffH(uint4 n03, uint4 n47, uint4 off_h, float row_scale, uint stencil, ReadBuffer<float> x_in)
{
    const float4 o03 = UnpackHalf4(off_h.xy);
    float sum = o03.x * x_in[n03.x] + o03.y * x_in[n03.y] + o03.z * x_in[n03.z] + o03.w * x_in[n03.w];

    if (stencil > 4u)
    {
        const float4 o47 = UnpackHalf4(off_h.zw);
        sum += o47.x * x_in[n47.x] + o47.y * x_in[n47.y] + o47.z * x_in[n47.z] + o47.w * x_in[n47.w];
    }

    return row_scale * sum;
}

internal float EvalScalarOffF32(uint4 n03, uint4 n47, float4 o03, float4 o47, uint stencil, ReadBuffer<float> x_in)
{
    float sum = o03.x * x_in[n03.x] + o03.y * x_in[n03.y] + o03.z * x_in[n03.z] + o03.w * x_in[n03.w];

    if (stencil > 4u)
    {
        sum += o47.x * x_in[n47.x] + o47.y * x_in[n47.y] + o47.z * x_in[n47.z] + o47.w * x_in[n47.w];
    }

    return sum;
}

internal float EvalScalarApplyAt(uint idx)
{
    const uint stencil = SolverUniforms.StencilSize;
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o03 = ScalarLevel.Off03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarLevel.Off47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    return ScalarLevel.DiagIn[idx] * ScalarLevel.VecSrcIn[idx]
        + EvalScalarOffF32(n03, n47, o03, o47, stencil, ScalarLevel.VecSrcIn);
}

// Level-0 fine fp32 operator apply: y = A x.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    ScalarLevel.VecDstOut[idx] = EvalScalarApplyAt(idx);
}

// Fused Level-0 copy + apply + single dot: BiPh = x, y = A x, partial dot(DotAIn, y).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarApplyDot1CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prod = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        ScalarBicg.BiPhOut[idx] = ScalarLevel.VecSrcIn[idx];
        const float ax = EvalScalarApplyAt(idx);
        ScalarLevel.VecDstOut[idx] = ax;
        prod = SolverDot1Df(SolverShared.ScalarDotAIn[idx], ax);
    }

    const float2 groupSum = SolverWorkgroupSumDf(prod, gtid.x);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = groupSum;
    }
}

// Fused Level-0 copy + apply + dual dot: BiSh = x, y = A x, partial dot(y, DotAIn) and dot(y, y).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarApplyDot2CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prodA = float2(0.0f, 0.0f);
    float2 prodB = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        ScalarBicg.BiShOut[idx] = ScalarLevel.VecSrcIn[idx];
        const float ax = EvalScalarApplyAt(idx);
        ScalarLevel.VecDstOut[idx] = ax;
        prodA = SolverDot1Df(ax, SolverShared.ScalarDotAIn[idx]);
        prodB = SolverDot1Df(ax, ax);
    }

    float2 sumA;
    float2 sumB;
    SolverWorkgroupSum2Df(prodA, prodB, gtid.x, sumA, sumB);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = sumA;
        SolverShared.PartialDotOut[SolverUniforms.PartialCount + gid.x] = sumB;
    }
}

// Level-0 fine fp32 initial residual: r = b - A x.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarInitResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o03 = ScalarLevel.Off03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarLevel.Off47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float ax = ScalarLevel.DiagIn[idx] * ScalarBicg.BiXIn[idx]
        + EvalScalarOffF32(n03, n47, o03, o47, stencil, ScalarBicg.BiXIn);
    ScalarBicg.BiROut[idx] = ScalarLevel.VecSrcIn[idx] - ax;
}

// Outer Dekker double-float residual: BiB = OuterB - A * OuterX, and zeroes inner BiX (dx = 0).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarRefineResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o03 = ScalarLevel.Off03In[idx];

    float2 ax = DfMulScalar(ScalarBicg.OuterXIn[idx], ScalarLevel.DiagIn[idx]);
    ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n03.x], o03.x));
    ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n03.y], o03.y));
    ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n03.z], o03.z));
    ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n03.w], o03.w));

    if (stencil > 4u)
    {
        const float4 o47 = ScalarLevel.Off47In[idx];
        ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n47.x], o47.x));
        ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n47.y], o47.y));
        ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n47.z], o47.z));
        ax = DfAdd(ax, DfMulScalar(ScalarBicg.OuterXIn[n47.w], o47.w));
    }

    const float2 resid = DfSub(DfFromFloat(ScalarBicg.OuterBIn[idx]), ax);
    ScalarBicg.BiBOut[idx] = DfToFloat(resid);
    ScalarBicg.BiXOut[idx] = 0.0f;
}

// Outer Dekker double-float solution update: OuterX += BiX.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarRefineAccumCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    ScalarBicg.OuterXRW[idx] = DfAddScalar(ScalarBicg.OuterXRW[idx], ScalarBicg.BiXIn[idx]);
}

// Packs row-scaled fp16 off-diagonals for one scalar level.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarPackHalfCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const float4 o03 = ScalarLevel.Off03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarLevel.Off47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float4 a03 = abs(o03);
    const float4 a47 = abs(o47);
    const float max03 = max(max(a03.x, a03.y), max(a03.z, a03.w));
    const float max47 = max(max(a47.x, a47.y), max(a47.z, a47.w));
    const float rowMax = max(max03, max47);
    const float scale = (rowMax > 0.0f) ? rowMax : 1.0f;
    const float invScale = 1.0f / scale;

    ScalarLevel.RowScaleOut[idx] = scale;
    ScalarLevel.OffHOut[idx] = uint4(PackHalf4(o03 * invScale), PackHalf4(o47 * invScale));
}

// Child-averaging Galerkin coarsening (4 -> 1 nested HEALPix) with ocean-only Dirichlet masking.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarCoarsenCS(uint3 tid : SV_DispatchThreadID)
{
    const uint c = tid.x;

    if (c >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool hasMask = (SolverUniforms.Flags & k_FlagUseActiveMask) != 0u;

    uint parentNbrs[8] = { c, c, c, c, c, c, c, c };
    float parentOff[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    uint nbrUsed = 0u;
    uint activeCount = 0u;
    float diagSum = 0.0f;

    for (uint k = 0u; k < 4u; ++k)
    {
        const uint fs = c * 4u + k;

        if (hasMask && ScalarCross.FineActiveMask[fs] == 0u)
        {
            continue;
        }

        ++activeCount;
        diagSum += 0.25f * ScalarCross.FineDiag[fs];

        uint4 fn03;
        uint4 fn47;
        LoadFineNeighbors(fs, stencil, fn03, fn47);
        const float4 fo03 = ScalarCross.FineOff03[fs];
        const float4 fo47 = (stencil > 4u) ? ScalarCross.FineOff47[fs] : float4(0.0f, 0.0f, 0.0f, 0.0f);

        for (uint e = 0u; e < stencil; ++e)
        {
            const uint nb = (e < 4u) ? fn03[e] : fn47[e - 4u];
            const float off = 0.25f * ((e < 4u) ? fo03[e] : fo47[e - 4u]);

            if (off == 0.0f)
            {
                continue;
            }

            if (hasMask && ScalarCross.FineActiveMask[nb] == 0u)
            {
                continue;
            }

            const uint parent = nb >> 2u;

            if (parent == c)
            {
                diagSum += off;
                continue;
            }

            int slot = -1;

            for (uint s = 0u; s < nbrUsed; ++s)
            {
                if (parentNbrs[s] == parent)
                {
                    slot = int(s);
                    break;
                }
            }

            if (slot < 0)
            {
                if (nbrUsed < stencil)
                {
                    slot = int(nbrUsed);
                    parentNbrs[nbrUsed] = parent;
                    ++nbrUsed;
                }
                else
                {
                    diagSum += off;
                    continue;
                }
            }

            parentOff[uint(slot)] += off;
        }
    }

    if (hasMask && activeCount == 0u)
    {
        ScalarLevel.DiagOut[c] = 1.0f;
        ScalarLevel.ActiveMaskOut[c] = 0u;
        ScalarLevel.Nbr03Out[c] = uint4(c, c, c, c);
        ScalarLevel.Nbr47Out[c] = uint4(c, c, c, c);
        ScalarLevel.Off03Out[c] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        ScalarLevel.Off47Out[c] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    ScalarLevel.ActiveMaskOut[c] = 1u;

    const float offScale = SolverUniforms.CoarseOffScale;

    if (offScale < 0.999f)
    {
        float offSum = 0.0f;

        for (uint s = 0u; s < stencil; ++s)
        {
            offSum += parentOff[s];
        }

        ScalarLevel.DiagOut[c] = (diagSum + offSum) - offScale * offSum;
    }
    else
    {
        ScalarLevel.DiagOut[c] = diagSum;
    }

    ScalarLevel.Nbr03Out[c] = uint4(parentNbrs[0], parentNbrs[1], parentNbrs[2], parentNbrs[3]);
    ScalarLevel.Nbr47Out[c] = uint4(parentNbrs[4], parentNbrs[5], parentNbrs[6], parentNbrs[7]);
    ScalarLevel.Off03Out[c] = offScale * float4(parentOff[0], parentOff[1], parentOff[2], parentOff[3]);
    ScalarLevel.Off47Out[c] = offScale * float4(parentOff[4], parentOff[5], parentOff[6], parentOff[7]);
}

// First pre-smooth sweep assuming x = 0: x_next = omega * (b / diag).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarJacobiZeroCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const float diag = ScalarLevel.DiagIn[idx];
    const float invDiag = (abs(diag) > k_ClimateTinyEps) ? (1.0f / diag) : 0.0f;
    ScalarLevel.VecDstOut[idx] = SolverUniforms.JacobiOmega * invDiag * ScalarLevel.MgBIn[idx];
}

// Damped Jacobi sweep streaming row-scaled fp16 off-diagonals.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarJacobiSweepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const float diag = ScalarLevel.DiagIn[idx];
    const float invDiag = (abs(diag) > k_ClimateTinyEps) ? (1.0f / diag) : 0.0f;
    const float xVal = ScalarLevel.VecSrcIn[idx];
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float offSum = EvalScalarOffH(n03, n47, ScalarLevel.OffHIn[idx], ScalarLevel.RowScaleIn[idx], stencil, ScalarLevel.VecSrcIn);
    const float res = ScalarLevel.MgBIn[idx] - (diag * xVal + offSum);
    ScalarLevel.VecDstOut[idx] = xVal + SolverUniforms.JacobiOmega * invDiag * res;
}

// Fused fine residual + child-averaging restriction (1 thread per coarse cell).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarResRestrictCS(uint3 tid : SV_DispatchThreadID)
{
    const uint c = tid.x;

    if (c >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool hasMask = (SolverUniforms.Flags & k_FlagUseActiveMask) != 0u;
    float rSum = 0.0f;

    for (uint k = 0u; k < 4u; ++k)
    {
        const uint fs = c * 4u + k;

        if (hasMask && ScalarCross.FineActiveMask[fs] == 0u)
        {
            continue;
        }

        uint4 n03;
        uint4 n47;
        LoadFineNeighbors(fs, stencil, n03, n47);
        const float offSum = EvalScalarOffH(n03, n47, ScalarCross.FineOffH[fs], ScalarCross.FineRowScale[fs], stencil, ScalarCross.FineMgX);
        const float ax = ScalarCross.FineDiag[fs] * ScalarCross.FineMgX[fs] + offSum;
        rSum += ScalarCross.FineMgB[fs] - ax;
    }

    ScalarLevel.MgBOut[c] = 0.25f * rSum;
}

// Piecewise-constant prolongation add (respects ActiveMask when enabled).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarProlongAddCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const bool hasMask = (SolverUniforms.Flags & k_FlagUseActiveMask) != 0u;

    if (hasMask && ScalarLevel.ActiveMaskIn[idx] == 0u)
    {
        return;
    }

    ScalarLevel.VecRW[idx] += ScalarCross.CoarseMgX[idx >> 2u];
}

// Order-1 coarsest-level (48x48) Gauss-Jordan direct inversion via PlanetSolver.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarInvert48CS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    const uint stencil = SolverUniforms.StencilSize;
    const bool hasMask = (SolverUniforms.Flags & k_FlagUseActiveMask) != 0u;

    SolverDirectZero48(lane);

    if (lane < k_SolverDirectCells)
    {
        if (hasMask && ScalarLevel.ActiveMaskIn[lane] == 0u)
        {
            SolverDirectSet48(lane, lane, 1.0f);
        }
        else
        {
            SolverDirectAdd48(lane, lane, ScalarLevel.DiagIn[lane]);

            const uint4 n03 = ScalarLevel.Nbr03In[lane];
            const float4 o03 = ScalarLevel.Off03In[lane];
            const uint4 n47 = (stencil > 4u) ? ScalarLevel.Nbr47In[lane] : uint4(0u, 0u, 0u, 0u);
            const float4 o47 = (stencil > 4u) ? ScalarLevel.Off47In[lane] : float4(0.0f, 0.0f, 0.0f, 0.0f);

            for (uint e = 0u; e < stencil; ++e)
            {
                const uint nb = (e < 4u) ? n03[e] : n47[e - 4u];
                const float off = (e < 4u) ? o03[e] : o47[e - 4u];

                if (off != 0.0f && (!hasMask || ScalarLevel.ActiveMaskIn[nb] != 0u))
                {
                    SolverDirectAdd48(lane, nb, off);
                }
            }
        }
    }

    SolverDirectInvertAndStore48(SolverShared.DirectInverseOut, lane);
}

// Order-1 coarsest-level direct apply: x = A^-1 b.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarDirect48CS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    const bool hasMask = (SolverUniforms.Flags & k_FlagUseActiveMask) != 0u;

    if (lane < k_SolverDirectCells)
    {
        const float bVal = (hasMask && ScalarLevel.ActiveMaskIn[lane] == 0u) ? 0.0f : ScalarLevel.MgBIn[lane];
        SolverDirectSetRhs48(lane, bVal);
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_SolverDirectCells)
    {
        const float xVal = (hasMask && ScalarLevel.ActiveMaskIn[lane] == 0u)
            ? 0.0f
            : SolverDirectApplyRow48(SolverShared.DirectInverseIn, lane);
        ScalarLevel.VecDstOut[lane] = xVal;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarVecCopyCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarLevel.VecDstOut[tid.x] = ScalarLevel.VecSrcIn[tid.x];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarVecZeroCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarLevel.VecDstOut[tid.x] = 0.0f;
    }
}

internal float EvalScalarBicgUpdateP(uint idx)
{
    const float beta = SolverShared.BicgScalarsIn[k_BicgSlotBeta];
    const float omega = SolverShared.BicgScalarsIn[k_BicgSlotOmega];
    const float pNew = ScalarBicg.BiRIn[idx] + beta * (ScalarBicg.BiPRW[idx] - omega * ScalarBicg.BiVIn[idx]);
    ScalarBicg.BiPRW[idx] = pNew;
    return pNew;
}

internal float EvalScalarBicgUpdateS(uint idx)
{
    const float sNew = ScalarBicg.BiRIn[idx] - SolverShared.BicgScalarsIn[k_BicgSlotAlpha] * ScalarBicg.BiVIn[idx];
    ScalarBicg.BiSOut[idx] = sNew;
    return sNew;
}

internal float EvalScalarBicgUpdateXR(uint idx)
{
    const float alpha = SolverShared.BicgScalarsIn[k_BicgSlotAlpha];
    const float omega = SolverShared.BicgScalarsIn[k_BicgSlotOmega];
    ScalarBicg.BiXRW[idx] += alpha * ScalarBicg.BiPhIn[idx] + omega * ScalarBicg.BiShIn[idx];
    const float rNew = ScalarBicg.BiSIn[idx] - omega * ScalarBicg.BiTIn[idx];
    ScalarBicg.BiROut[idx] = rNew;
    return rNew;
}

// p = r + beta * (p - omega * v)
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdatePCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalScalarBicgUpdateP(tid.x);
    }
}

// Fused p update + copy to TopMgB: p = r + beta * (p - omega * v); MgB = p.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdatePToMgBCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarLevel.VecDstOut[tid.x] = EvalScalarBicgUpdateP(tid.x);
    }
}

// s = r - alpha * v
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateSCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalScalarBicgUpdateS(tid.x);
    }
}

// Fused s update + copy to TopMgB: s = r - alpha * v; MgB = s.
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateSToMgBCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarLevel.VecDstOut[tid.x] = EvalScalarBicgUpdateS(tid.x);
    }
}

// x += alpha * ph + omega * sh; r = s - omega * t
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateXRCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalScalarBicgUpdateXR(tid.x);
    }
}

// Fused XR update + dual dot: x, r update + partial dot(r, r) and dot(r0, r).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateXRDot2CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prodRR = float2(0.0f, 0.0f);
    float2 prodR0R = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        const float rNew = EvalScalarBicgUpdateXR(idx);
        prodRR = SolverDot1Df(rNew, rNew);
        prodR0R = SolverDot1Df(ScalarBicg.BiR0In[idx], rNew);
    }

    float2 sumRR;
    float2 sumR0R;
    SolverWorkgroupSum2Df(prodRR, prodR0R, gtid.x, sumRR, sumR0R);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = sumRR;
        SolverShared.PartialDotOut[SolverUniforms.PartialCount + gid.x] = sumR0R;
    }
}

// Compensated Dekker double-float dot product pass 1 (scalar).
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarDotPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prod = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        prod = SolverDot1Df(SolverShared.ScalarDotAIn[idx], SolverShared.ScalarDotBIn[idx]);
    }

    const float2 groupSum = SolverWorkgroupSumDf(prod, gtid.x);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = groupSum;
    }
}

// Compensated Dekker double-float dot product pass 2 (shared by scalar and block2).
[shader("compute")]
[numthreads(256, 1, 1)]
void ClimateDotFinishCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform uint slot)
{
    const float2 total = SolverFinishSumDf(SolverShared.PartialDotIn, partialCount, gtid.x);

    if (gtid.x == 0u)
    {
        SolverShared.BicgScalarsRW[slot] = DfToFloat(total);
    }
}

// Dual Dekker double-float dot product pass 2 (shared by scalar and block2 ApplyDot2).
[shader("compute")]
[numthreads(256, 1, 1)]
void ClimateDotFinish2CS(uint3 gtid : SV_GroupThreadID,
                         uniform uint partialCount,
                         uniform uint slotA,
                         uniform uint slotB)
{
    float2 totalA;
    float2 totalB;
    SolverFinishSum2Df(SolverShared.PartialDotIn, partialCount, gtid.x, totalA, totalB);

    if (gtid.x == 0u)
    {
        SolverShared.BicgScalarsRW[slotA] = DfToFloat(totalA);
        SolverShared.BicgScalarsRW[slotB] = DfToFloat(totalB);
    }
}

// 10-slot BiCGStab scalar state machine (shared by scalar and block2).
[shader("compute")]
[numthreads(1, 1, 1)]
void ClimateBicgScalarsCS(uniform uint mode)
{
    SolverUpdateBicgScalars(SolverShared.BicgScalarsRW, mode);
}
