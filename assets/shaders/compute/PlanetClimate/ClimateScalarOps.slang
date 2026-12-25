implementing ClimateSphere;
import SolverDoubleFloat;
import SolverReductions;
import SolverBicgScalars;
import SolverDirectInvert;
__include "ClimateBindings";

// Credits: van der Vorst (1992), BiCGStab.
// References: applications/PlanetGen/climate/REFERENCES.md

// =============================================================================
// Scalar GPU operator, MG hierarchy setup, smoother, transfer, & BiCGStab ops
// =============================================================================

internal float EvalScalarOffH(uint4 n03, uint4 n47, uint4 off_h, float row_scale, uint stencil, StructuredBuffer<float> x_in)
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

internal float EvalScalarOffF32(uint4 n03, uint4 n47, float4 o03, float4 o47, uint stencil, StructuredBuffer<float> x_in)
{
    float sum = o03.x * x_in[n03.x] + o03.y * x_in[n03.y] + o03.z * x_in[n03.z] + o03.w * x_in[n03.w];

    if (stencil > 4u)
    {
        sum += o47.x * x_in[n47.x] + o47.y * x_in[n47.y] + o47.z * x_in[n47.z] + o47.w * x_in[n47.w];
    }

    return sum;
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

    const uint stencil = SolverUniforms.StencilSize;
    const uint4 n03 = Nbr03In[idx];
    const uint4 n47 = (stencil > 4u) ? Nbr47In[idx] : uint4(0u, 0u, 0u, 0u);
    const float4 o03 = ScalarOff03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarOff47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float ax = ScalarDiagIn[idx] * ScalarVecSrcIn[idx]
        + EvalScalarOffF32(n03, n47, o03, o47, stencil, ScalarVecSrcIn);
    ScalarVecDstOut[idx] = ax;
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
    const uint4 n03 = Nbr03In[idx];
    const uint4 n47 = (stencil > 4u) ? Nbr47In[idx] : uint4(0u, 0u, 0u, 0u);
    const float4 o03 = ScalarOff03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarOff47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float ax = ScalarDiagIn[idx] * ScalarBiXIn[idx]
        + EvalScalarOffF32(n03, n47, o03, o47, stencil, ScalarBiXIn);
    ScalarBiROut[idx] = ScalarVecSrcIn[idx] - ax;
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
    const uint4 n03 = Nbr03In[idx];
    const float4 o03 = ScalarOff03In[idx];

    float2 ax = DfMulScalar(ScalarOuterXIn[idx], ScalarDiagIn[idx]);
    ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n03.x], o03.x));
    ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n03.y], o03.y));
    ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n03.z], o03.z));
    ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n03.w], o03.w));

    if (stencil > 4u)
    {
        const uint4 n47 = Nbr47In[idx];
        const float4 o47 = ScalarOff47In[idx];
        ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n47.x], o47.x));
        ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n47.y], o47.y));
        ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n47.z], o47.z));
        ax = DfAdd(ax, DfMulScalar(ScalarOuterXIn[n47.w], o47.w));
    }

    const float2 resid = DfSub(DfFromFloat(ScalarOuterBIn[idx]), ax);
    ScalarBiBOut[idx] = DfToFloat(resid);
    ScalarBiXOut[idx] = 0.0f;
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

    ScalarOuterXRW[idx] = DfAddScalar(ScalarOuterXRW[idx], ScalarBiXIn[idx]);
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
    const float4 o03 = ScalarOff03In[idx];
    const float4 o47 = (stencil > 4u) ? ScalarOff47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    const float4 a03 = abs(o03);
    const float4 a47 = abs(o47);
    const float max03 = max(max(a03.x, a03.y), max(a03.z, a03.w));
    const float max47 = max(max(a47.x, a47.y), max(a47.z, a47.w));
    const float rowMax = max(max03, max47);
    const float scale = (rowMax > 0.0f) ? rowMax : 1.0f;
    const float invScale = 1.0f / scale;

    ScalarRowScaleOut[idx] = scale;
    ScalarOffHOut[idx] = uint4(PackHalf4(o03 * invScale), PackHalf4(o47 * invScale));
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

        if (hasMask && FineActiveMaskIn[fs] == 0u)
        {
            continue;
        }

        ++activeCount;
        diagSum += 0.25f * FineScalarDiagIn[fs];

        const uint4 fn03 = FineNbr03In[fs];
        const float4 fo03 = FineScalarOff03In[fs];
        const uint4 fn47 = (stencil > 4u) ? FineNbr47In[fs] : uint4(0u, 0u, 0u, 0u);
        const float4 fo47 = (stencil > 4u) ? FineScalarOff47In[fs] : float4(0.0f, 0.0f, 0.0f, 0.0f);

        for (uint e = 0u; e < stencil; ++e)
        {
            const uint nb = (e < 4u) ? fn03[e] : fn47[e - 4u];
            const float off = 0.25f * ((e < 4u) ? fo03[e] : fo47[e - 4u]);

            if (off == 0.0f)
            {
                continue;
            }

            if (hasMask && FineActiveMaskIn[nb] == 0u)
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
        ScalarDiagOut[c] = 1.0f;
        ActiveMaskOut[c] = 0u;
        Nbr03Out[c] = uint4(c, c, c, c);
        Nbr47Out[c] = uint4(c, c, c, c);
        ScalarOff03Out[c] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        ScalarOff47Out[c] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    ActiveMaskOut[c] = 1u;

    const float offScale = SolverUniforms.CoarseOffScale;

    if (offScale < 0.999f)
    {
        float offSum = 0.0f;

        for (uint s = 0u; s < stencil; ++s)
        {
            offSum += parentOff[s];
        }

        ScalarDiagOut[c] = (diagSum + offSum) - offScale * offSum;
    }
    else
    {
        ScalarDiagOut[c] = diagSum;
    }

    Nbr03Out[c] = uint4(parentNbrs[0], parentNbrs[1], parentNbrs[2], parentNbrs[3]);
    Nbr47Out[c] = uint4(parentNbrs[4], parentNbrs[5], parentNbrs[6], parentNbrs[7]);
    ScalarOff03Out[c] = offScale * float4(parentOff[0], parentOff[1], parentOff[2], parentOff[3]);
    ScalarOff47Out[c] = offScale * float4(parentOff[4], parentOff[5], parentOff[6], parentOff[7]);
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

    const float diag = ScalarDiagIn[idx];
    const float invDiag = (abs(diag) > k_ClimateTinyEps) ? (1.0f / diag) : 0.0f;
    ScalarVecDstOut[idx] = SolverUniforms.JacobiOmega * invDiag * ScalarMgBIn[idx];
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
    const float diag = ScalarDiagIn[idx];
    const float invDiag = (abs(diag) > k_ClimateTinyEps) ? (1.0f / diag) : 0.0f;
    const float xVal = ScalarVecSrcIn[idx];
    const uint4 n03 = Nbr03In[idx];
    const uint4 n47 = (stencil > 4u) ? Nbr47In[idx] : uint4(0u, 0u, 0u, 0u);
    const float offSum = EvalScalarOffH(n03, n47, ScalarOffHIn[idx], ScalarRowScaleIn[idx], stencil, ScalarVecSrcIn);
    const float res = ScalarMgBIn[idx] - (diag * xVal + offSum);
    ScalarVecDstOut[idx] = xVal + SolverUniforms.JacobiOmega * invDiag * res;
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

        if (hasMask && FineActiveMaskIn[fs] == 0u)
        {
            continue;
        }

        const uint4 n03 = FineNbr03In[fs];
        const uint4 n47 = (stencil > 4u) ? FineNbr47In[fs] : uint4(0u, 0u, 0u, 0u);
        const float offSum = EvalScalarOffH(n03, n47, FineScalarOffHIn[fs], FineScalarRowScaleIn[fs], stencil, FineScalarMgXIn);
        const float ax = FineScalarDiagIn[fs] * FineScalarMgXIn[fs] + offSum;
        rSum += FineScalarMgBIn[fs] - ax;
    }

    ScalarMgBOut[c] = 0.25f * rSum;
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

    if (hasMask && ActiveMaskIn[idx] == 0u)
    {
        return;
    }

    ScalarVecRW[idx] += CoarseScalarMgXIn[idx >> 2u];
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
        if (hasMask && ActiveMaskIn[lane] == 0u)
        {
            SolverDirectSet48(lane, lane, 1.0f);
        }
        else
        {
            SolverDirectAdd48(lane, lane, ScalarDiagIn[lane]);

            const uint4 n03 = Nbr03In[lane];
            const float4 o03 = ScalarOff03In[lane];
            const uint4 n47 = (stencil > 4u) ? Nbr47In[lane] : uint4(0u, 0u, 0u, 0u);
            const float4 o47 = (stencil > 4u) ? ScalarOff47In[lane] : float4(0.0f, 0.0f, 0.0f, 0.0f);

            for (uint e = 0u; e < stencil; ++e)
            {
                const uint nb = (e < 4u) ? n03[e] : n47[e - 4u];
                const float off = (e < 4u) ? o03[e] : o47[e - 4u];

                if (off != 0.0f && (!hasMask || ActiveMaskIn[nb] != 0u))
                {
                    SolverDirectAdd48(lane, nb, off);
                }
            }
        }
    }

    SolverDirectInvertAndStore48(DirectInverseOut, lane);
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
        const float bVal = (hasMask && ActiveMaskIn[lane] == 0u) ? 0.0f : ScalarMgBIn[lane];
        SolverDirectSetRhs48(lane, bVal);
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_SolverDirectCells)
    {
        const float xVal = (hasMask && ActiveMaskIn[lane] == 0u)
            ? 0.0f
            : SolverDirectApplyRow48(DirectInverseIn, lane);
        ScalarVecDstOut[lane] = xVal;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarVecCopyCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarVecDstOut[tid.x] = ScalarVecSrcIn[tid.x];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarVecZeroCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        ScalarVecDstOut[tid.x] = 0.0f;
    }
}

// p = r + beta * (p - omega * v)
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdatePCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const float beta = BicgScalarsIn[k_BicgSlotBeta];
    const float omega = BicgScalarsIn[k_BicgSlotOmega];
    ScalarBiPRW[idx] = ScalarBiRIn[idx] + beta * (ScalarBiPRW[idx] - omega * ScalarBiVIn[idx]);
}

// s = r - alpha * v
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateSCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx < SolverUniforms.CellCount)
    {
        ScalarBiSOut[idx] = ScalarBiRIn[idx] - BicgScalarsIn[k_BicgSlotAlpha] * ScalarBiVIn[idx];
    }
}

// x += alpha * ph + omega * sh; r = s - omega * t
[shader("compute")]
[numthreads(256, 1, 1)]
void ScalarBicgUpdateXRCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const float alpha = BicgScalarsIn[k_BicgSlotAlpha];
    const float omega = BicgScalarsIn[k_BicgSlotOmega];
    ScalarBiXRW[idx] += alpha * ScalarBiPhIn[idx] + omega * ScalarBiShIn[idx];
    ScalarBiROut[idx] = ScalarBiSIn[idx] - omega * ScalarBiTIn[idx];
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
        prod = SolverDot1Df(ScalarDotAIn[idx], ScalarDotBIn[idx]);
    }

    const float2 groupSum = SolverWorkgroupSumDf(prod, gtid.x);

    if (gtid.x == 0u)
    {
        PartialDotOut[gid.x] = groupSum;
    }
}

// Compensated Dekker double-float dot product pass 2 (shared by scalar and block2).
[shader("compute")]
[numthreads(256, 1, 1)]
void ClimateDotFinishCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform uint slot)
{
    const float2 total = SolverFinishSumDf(PartialDotIn, partialCount, gtid.x);

    if (gtid.x == 0u)
    {
        BicgScalarsRW[slot] = DfToFloat(total);
    }
}

// 10-slot BiCGStab scalar state machine (shared by scalar and block2).
[shader("compute")]
[numthreads(1, 1, 1)]
void ClimateBicgScalarsCS(uniform uint mode)
{
    SolverUpdateBicgScalars(BicgScalarsRW, mode);
}
