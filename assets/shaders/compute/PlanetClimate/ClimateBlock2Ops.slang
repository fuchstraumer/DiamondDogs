implementing ClimateSphere;
import SolverDoubleFloat;
import SolverReductions;
import SolverBicgScalars;
import SolverDirectInvert;
__include "ClimateBindings";

// =============================================================================
// 2x2 Block GPU operator, MG hierarchy setup, smoother, transfer, & BiCGStab ops
// =============================================================================
// Supports both SharedOffDiagonal (EBM T1/T2) and separate Off00/Off11 (LFPM) via Flags bit 1.

internal float2 SolveLocalBlock2(float4 d, float2 rhs)
{
    const float det = d.x * d.w - d.y * d.z;
    const float invDet = (abs(det) > k_ClimateTinyEps) ? (1.0f / det) : 0.0f;
    return float2((d.w * rhs.x - d.y * rhs.y) * invDet,
                  (-d.z * rhs.x + d.x * rhs.y) * invDet);
}

internal float2 EvalBlockOffH(uint4 n03,
                              uint4 n47,
                              uint4 off00_h,
                              uint4 off11_h,
                              float2 row_scale,
                              uint stencil,
                              bool shared_off,
                              ReadBuffer<float2> x_in)
{
    const float4 o00_03 = UnpackHalf4(off00_h.xy);
    const float4 o11_03 = shared_off ? o00_03 : UnpackHalf4(off11_h.xy);

    const float2 x0 = x_in[n03.x];
    const float2 x1 = x_in[n03.y];
    const float2 x2 = x_in[n03.z];
    const float2 x3 = x_in[n03.w];

    float s0 = o00_03.x * x0.x + o00_03.y * x1.x + o00_03.z * x2.x + o00_03.w * x3.x;
    float s1 = o11_03.x * x0.y + o11_03.y * x1.y + o11_03.z * x2.y + o11_03.w * x3.y;

    if (stencil > 4u)
    {
        const float4 o00_47 = UnpackHalf4(off00_h.zw);
        const float4 o11_47 = shared_off ? o00_47 : UnpackHalf4(off11_h.zw);

        const float2 x4 = x_in[n47.x];
        const float2 x5 = x_in[n47.y];
        const float2 x6 = x_in[n47.z];
        const float2 x7 = x_in[n47.w];

        s0 += o00_47.x * x4.x + o00_47.y * x5.x + o00_47.z * x6.x + o00_47.w * x7.x;
        s1 += o11_47.x * x4.y + o11_47.y * x5.y + o11_47.z * x6.y + o11_47.w * x7.y;
    }

    const float scale1 = shared_off ? row_scale.x : row_scale.y;
    return float2(row_scale.x * s0, scale1 * s1);
}

internal float2 EvalBlockOffF32(uint4 n03,
                                uint4 n47,
                                float4 o00_03,
                                float4 o00_47,
                                float4 o11_03,
                                float4 o11_47,
                                uint stencil,
                                ReadBuffer<float2> x_in)
{
    const float2 x0 = x_in[n03.x];
    const float2 x1 = x_in[n03.y];
    const float2 x2 = x_in[n03.z];
    const float2 x3 = x_in[n03.w];

    float s0 = o00_03.x * x0.x + o00_03.y * x1.x + o00_03.z * x2.x + o00_03.w * x3.x;
    float s1 = o11_03.x * x0.y + o11_03.y * x1.y + o11_03.z * x2.y + o11_03.w * x3.y;

    if (stencil > 4u)
    {
        const float2 x4 = x_in[n47.x];
        const float2 x5 = x_in[n47.y];
        const float2 x6 = x_in[n47.z];
        const float2 x7 = x_in[n47.w];

        s0 += o00_47.x * x4.x + o00_47.y * x5.x + o00_47.z * x6.x + o00_47.w * x7.x;
        s1 += o11_47.x * x4.y + o11_47.y * x5.y + o11_47.z * x6.y + o11_47.w * x7.y;
    }

    return float2(s0, s1);
}

internal float2 EvalBlock2ApplyAt(uint idx)
{
    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;
    const float4 d = BlockLevel.DiagIn[idx];
    const float2 x = BlockLevel.VecSrcIn[idx];
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o00_03 = BlockLevel.Off00_03In[idx];
    const float4 o00_47 = (stencil > 4u) ? BlockLevel.Off00_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float4 o11_03 = sharedOff ? o00_03 : BlockLevel.Off11_03In[idx];
    const float4 o11_47 = sharedOff ? o00_47 : ((stencil > 4u) ? BlockLevel.Off11_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f));

    const float2 diagAx = float2(d.x * x.x + d.y * x.y, d.z * x.x + d.w * x.y);
    return diagAx + EvalBlockOffF32(n03, n47, o00_03, o00_47, o11_03, o11_47, stencil, BlockLevel.VecSrcIn);
}

// Level-0 fine fp32 2x2 block operator apply: y = A x.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2ApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    BlockLevel.VecDstOut[idx] = EvalBlock2ApplyAt(idx);
}

// Fused Level-0 2x2 block copy + apply + single dot: BiPh = x, y = A x, partial dot(DotAIn, y).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2ApplyDot1CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prod = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        BlockBicg.BiPhOut[idx] = BlockLevel.VecSrcIn[idx];
        const float2 ax = EvalBlock2ApplyAt(idx);
        BlockLevel.VecDstOut[idx] = ax;
        prod = SolverDot2Df(SolverShared.BlockDotAIn[idx], ax);
    }

    const float2 groupSum = SolverWorkgroupSumDf(prod, gtid.x);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = groupSum;
    }
}

// Fused Level-0 2x2 block copy + apply + dual dot: BiSh = x, y = A x, partial dot(y, DotAIn) and dot(y, y).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2ApplyDot2CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prodA = float2(0.0f, 0.0f);
    float2 prodB = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        BlockBicg.BiShOut[idx] = BlockLevel.VecSrcIn[idx];
        const float2 ax = EvalBlock2ApplyAt(idx);
        BlockLevel.VecDstOut[idx] = ax;
        prodA = SolverDot2Df(ax, SolverShared.BlockDotAIn[idx]);
        prodB = SolverDot2Df(ax, ax);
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

// Level-0 fine fp32 2x2 block initial residual: r = b - A x.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2InitResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;
    const float4 d = BlockLevel.DiagIn[idx];
    const float2 x = BlockBicg.BiXIn[idx];
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o00_03 = BlockLevel.Off00_03In[idx];
    const float4 o00_47 = (stencil > 4u) ? BlockLevel.Off00_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float4 o11_03 = sharedOff ? o00_03 : BlockLevel.Off11_03In[idx];
    const float4 o11_47 = sharedOff ? o00_47 : ((stencil > 4u) ? BlockLevel.Off11_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f));

    const float2 diagAx = float2(d.x * x.x + d.y * x.y, d.z * x.x + d.w * x.y);
    const float2 ax = diagAx + EvalBlockOffF32(n03, n47, o00_03, o00_47, o11_03, o11_47, stencil, BlockBicg.BiXIn);
    BlockBicg.BiROut[idx] = BlockLevel.VecSrcIn[idx] - ax;
}

// Outer Dekker double-float residual: BiB = OuterB - A * OuterX, and zeroes inner BiX (dx = 0).
// OuterX stores (x0_hi, x0_lo, x1_hi, x1_lo) per cell.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2RefineResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;
    const float4 d = BlockLevel.DiagIn[idx];
    const float4 xSelf = BlockBicg.OuterXIn[idx];
    const float2 x0Self = xSelf.xy;
    const float2 x1Self = xSelf.zw;

    float2 ax0 = DfAdd(DfMulScalar(x0Self, d.x), DfMulScalar(x1Self, d.y));
    float2 ax1 = DfAdd(DfMulScalar(x0Self, d.z), DfMulScalar(x1Self, d.w));

    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const float4 o00_03 = BlockLevel.Off00_03In[idx];
    const float4 o11_03 = sharedOff ? o00_03 : BlockLevel.Off11_03In[idx];

    [unroll]
    for (uint e = 0u; e < 4u; ++e)
    {
        const float4 xNb = BlockBicg.OuterXIn[n03[e]];
        ax0 = DfAdd(ax0, DfMulScalar(xNb.xy, o00_03[e]));
        ax1 = DfAdd(ax1, DfMulScalar(xNb.zw, o11_03[e]));
    }

    if (stencil > 4u)
    {
        const float4 o00_47 = BlockLevel.Off00_47In[idx];
        const float4 o11_47 = sharedOff ? o00_47 : BlockLevel.Off11_47In[idx];

        [unroll]
        for (uint e = 0u; e < 4u; ++e)
        {
            const float4 xNb = BlockBicg.OuterXIn[n47[e]];
            ax0 = DfAdd(ax0, DfMulScalar(xNb.xy, o00_47[e]));
            ax1 = DfAdd(ax1, DfMulScalar(xNb.zw, o11_47[e]));
        }
    }

    const float2 outerB = BlockBicg.OuterBIn[idx];
    const float2 r0 = DfSub(DfFromFloat(outerB.x), ax0);
    const float2 r1 = DfSub(DfFromFloat(outerB.y), ax1);

    BlockBicg.BiBOut[idx] = float2(DfToFloat(r0), DfToFloat(r1));
    BlockBicg.BiXOut[idx] = float2(0.0f, 0.0f);
}

// Outer Dekker double-float solution update: OuterX += BiX.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2RefineAccumCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const float4 cur = BlockBicg.OuterXRW[idx];
    const float2 dx = BlockBicg.BiXIn[idx];
    const float2 next0 = DfAddScalar(cur.xy, dx.x);
    const float2 next1 = DfAddScalar(cur.zw, dx.y);
    BlockBicg.OuterXRW[idx] = float4(next0.x, next0.y, next1.x, next1.y);
}

// Packs row-scaled fp16 off-diagonals for one 2x2 block level.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2PackHalfCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;

    const float4 o00_03 = BlockLevel.Off00_03In[idx];
    const float4 o00_47 = (stencil > 4u) ? BlockLevel.Off00_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);
    const float4 a00_03 = abs(o00_03);
    const float4 a00_47 = abs(o00_47);
    const float max00 = max(max(max(a00_03.x, a00_03.y), max(a00_03.z, a00_03.w)),
                            max(max(a00_47.x, a00_47.y), max(a00_47.z, a00_47.w)));
    const float scale0 = (max00 > 0.0f) ? max00 : 1.0f;
    const float invScale0 = 1.0f / scale0;

    BlockLevel.Off00HOut[idx] = uint4(PackHalf4(o00_03 * invScale0), PackHalf4(o00_47 * invScale0));

    float scale1 = scale0;

    if (!sharedOff)
    {
        const float4 o11_03 = BlockLevel.Off11_03In[idx];
        const float4 o11_47 = (stencil > 4u) ? BlockLevel.Off11_47In[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);
        const float4 a11_03 = abs(o11_03);
        const float4 a11_47 = abs(o11_47);
        const float max11 = max(max(max(a11_03.x, a11_03.y), max(a11_03.z, a11_03.w)),
                                max(max(a11_47.x, a11_47.y), max(a11_47.z, a11_47.w)));
        scale1 = (max11 > 0.0f) ? max11 : 1.0f;
        const float invScale1 = 1.0f / scale1;
        BlockLevel.Off11HOut[idx] = uint4(PackHalf4(o11_03 * invScale1), PackHalf4(o11_47 * invScale1));
    }

    BlockLevel.RowScaleOut[idx] = float2(scale0, scale1);
}

// Child-averaging Galerkin coarsening (4 -> 1 nested HEALPix) for 2x2 block systems.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2CoarsenCS(uint3 tid : SV_DispatchThreadID)
{
    const uint c = tid.x;

    if (c >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;

    uint parentNbrs[8] = { c, c, c, c, c, c, c, c };
    float pOff00[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    float pOff11[8] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
    uint nbrUsed = 0u;
    float4 dSum = float4(0.0f, 0.0f, 0.0f, 0.0f);

    for (uint k = 0u; k < 4u; ++k)
    {
        const uint fs = c * 4u + k;
        dSum += 0.25f * BlockCross.FineDiag[fs];

        uint4 fn03;
        uint4 fn47;
        LoadFineNeighbors(fs, stencil, fn03, fn47);
        const float4 fo00_03 = BlockCross.FineOff00Lo[fs];
        const float4 fo00_47 = (stencil > 4u) ? BlockCross.FineOff00Hi[fs] : float4(0.0f, 0.0f, 0.0f, 0.0f);
        const float4 fo11_03 = sharedOff ? fo00_03 : BlockCross.FineOff11Lo[fs];
        const float4 fo11_47 = sharedOff ? fo00_47 : ((stencil > 4u) ? BlockCross.FineOff11Hi[fs] : float4(0.0f, 0.0f, 0.0f, 0.0f));

        for (uint e = 0u; e < stencil; ++e)
        {
            const uint nb = (e < 4u) ? fn03[e] : fn47[e - 4u];
            const float o00 = 0.25f * ((e < 4u) ? fo00_03[e] : fo00_47[e - 4u]);
            const float o11 = 0.25f * ((e < 4u) ? fo11_03[e] : fo11_47[e - 4u]);

            if (o00 == 0.0f && o11 == 0.0f)
            {
                continue;
            }

            const uint parent = nb >> 2u;

            if (parent == c)
            {
                dSum.x += o00;
                dSum.w += o11;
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
                    dSum.x += o00;
                    dSum.w += o11;
                    continue;
                }
            }

            pOff00[uint(slot)] += o00;
            pOff11[uint(slot)] += o11;
        }
    }

    const float offScale = SolverUniforms.CoarseOffScale;

    if (offScale < 0.999f)
    {
        float offSum00 = 0.0f;
        float offSum11 = 0.0f;

        for (uint s = 0u; s < stencil; ++s)
        {
            offSum00 += pOff00[s];
            offSum11 += pOff11[s];
        }

        dSum.x = (dSum.x + offSum00) - offScale * offSum00;
        dSum.w = (dSum.w + offSum11) - offScale * offSum11;
    }

    BlockLevel.DiagOut[c] = dSum;
    ScalarLevel.Nbr03Out[c] = uint4(parentNbrs[0], parentNbrs[1], parentNbrs[2], parentNbrs[3]);
    ScalarLevel.Nbr47Out[c] = uint4(parentNbrs[4], parentNbrs[5], parentNbrs[6], parentNbrs[7]);
    BlockLevel.Off00_03Out[c] = offScale * float4(pOff00[0], pOff00[1], pOff00[2], pOff00[3]);
    BlockLevel.Off00_47Out[c] = offScale * float4(pOff00[4], pOff00[5], pOff00[6], pOff00[7]);

    if (!sharedOff)
    {
        BlockLevel.Off11_03Out[c] = offScale * float4(pOff11[0], pOff11[1], pOff11[2], pOff11[3]);
        BlockLevel.Off11_47Out[c] = offScale * float4(pOff11[4], pOff11[5], pOff11[6], pOff11[7]);
    }
}

// First pre-smooth sweep assuming x = 0: x_next = omega * D^-1 * b (recomputes 2x2 inverse in registers).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2JacobiZeroCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const float2 dx = SolveLocalBlock2(BlockLevel.DiagIn[idx], BlockLevel.MgBIn[idx]);
    BlockLevel.VecDstOut[idx] = SolverUniforms.JacobiOmega * dx;
}

// 2x2 Block damped Jacobi sweep streaming row-scaled fp16 off-diagonals and recomputing D^-1 in registers.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2JacobiSweepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;
    const float4 d = BlockLevel.DiagIn[idx];
    const float2 x = BlockLevel.VecSrcIn[idx];
    uint4 n03;
    uint4 n47;
    LoadLevelNeighbors(idx, stencil, n03, n47);
    const uint4 off00H = BlockLevel.Off00HIn[idx];
    const uint4 off11H = sharedOff ? off00H : BlockLevel.Off11HIn[idx];
    const float2 offSum = EvalBlockOffH(n03, n47, off00H, off11H, BlockLevel.RowScaleIn[idx], stencil, sharedOff, BlockLevel.VecSrcIn);
    const float2 ax = float2(d.x * x.x + d.y * x.y, d.z * x.x + d.w * x.y) + offSum;
    const float2 res = BlockLevel.MgBIn[idx] - ax;
    const float2 dx = SolveLocalBlock2(d, res);
    BlockLevel.VecDstOut[idx] = x + SolverUniforms.JacobiOmega * dx;
}

// Fused fine residual + child-averaging restriction (1 thread per coarse cell).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2ResRestrictCS(uint3 tid : SV_DispatchThreadID)
{
    const uint c = tid.x;

    if (c >= SolverUniforms.CellCount)
    {
        return;
    }

    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;
    float2 rSum = float2(0.0f, 0.0f);

    for (uint k = 0u; k < 4u; ++k)
    {
        const uint fs = c * 4u + k;
        const float4 d = BlockCross.FineDiag[fs];
        const float2 x = BlockCross.FineMgX[fs];
        uint4 n03;
        uint4 n47;
        LoadFineNeighbors(fs, stencil, n03, n47);
        const uint4 off00H = BlockCross.FineOff00H[fs];
        const uint4 off11H = sharedOff ? off00H : BlockCross.FineOff11H[fs];
        const float2 offSum = EvalBlockOffH(n03, n47, off00H, off11H, BlockCross.FineRowScale[fs], stencil, sharedOff, BlockCross.FineMgX);
        const float2 ax = float2(d.x * x.x + d.y * x.y, d.z * x.x + d.w * x.y) + offSum;
        rSum += BlockCross.FineMgB[fs] - ax;
    }

    BlockLevel.MgBOut[c] = 0.25f * rSum;
}

// Piecewise-constant prolongation add (2x2 block).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2ProlongAddCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx < SolverUniforms.CellCount)
    {
        BlockLevel.VecRW[idx] += BlockCross.CoarseMgX[idx >> 2u];
    }
}

// Order-1 coarsest-level (96x96) Gauss-Jordan direct inversion via PlanetSolver.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2Invert96CS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;
    const uint stencil = SolverUniforms.StencilSize;
    const bool sharedOff = (SolverUniforms.Flags & k_FlagSharedOffDiagonal) != 0u;

    SolverDirectZero96(lane);

    if (lane < k_SolverDirectCells)
    {
        const uint r0 = 2u * lane;
        const float4 d = BlockLevel.DiagIn[lane];
        SolverDirectAdd96(r0, r0, d.x);
        SolverDirectAdd96(r0, r0 + 1u, d.y);
        SolverDirectAdd96(r0 + 1u, r0, d.z);
        SolverDirectAdd96(r0 + 1u, r0 + 1u, d.w);

        const uint4 n03 = ScalarLevel.Nbr03In[lane];
        const uint4 n47 = (stencil > 4u) ? ScalarLevel.Nbr47In[lane] : uint4(0u, 0u, 0u, 0u);
        const float4 o00_03 = BlockLevel.Off00_03In[lane];
        const float4 o00_47 = (stencil > 4u) ? BlockLevel.Off00_47In[lane] : float4(0.0f, 0.0f, 0.0f, 0.0f);
        const float4 o11_03 = sharedOff ? o00_03 : BlockLevel.Off11_03In[lane];
        const float4 o11_47 = sharedOff ? o00_47 : ((stencil > 4u) ? BlockLevel.Off11_47In[lane] : float4(0.0f, 0.0f, 0.0f, 0.0f));

        for (uint e = 0u; e < stencil; ++e)
        {
            const uint nb = (e < 4u) ? n03[e] : n47[e - 4u];
            const float o00 = (e < 4u) ? o00_03[e] : o00_47[e - 4u];
            const float o11 = (e < 4u) ? o11_03[e] : o11_47[e - 4u];
            const uint c0 = 2u * nb;

            if (o00 != 0.0f)
            {
                SolverDirectAdd96(r0, c0, o00);
            }

            if (o11 != 0.0f)
            {
                SolverDirectAdd96(r0 + 1u, c0 + 1u, o11);
            }
        }
    }

    SolverDirectInvertAndStore96(SolverShared.DirectInverseOut, lane);
}

// Order-1 coarsest-level direct apply: x = A^-1 b.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2Direct96CS(uint3 gtid : SV_GroupThreadID)
{
    SolverDirectApply96(SolverShared.DirectInverseIn, BlockLevel.MgBIn, BlockLevel.VecDstOut, gtid.x);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void Block2VecCopyCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        BlockLevel.VecDstOut[tid.x] = BlockLevel.VecSrcIn[tid.x];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void Block2VecZeroCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        BlockLevel.VecDstOut[tid.x] = float2(0.0f, 0.0f);
    }
}

internal float2 EvalBlock2BicgUpdateP(uint idx)
{
    const float beta = SolverShared.BicgScalarsIn[k_BicgSlotBeta];
    const float omega = SolverShared.BicgScalarsIn[k_BicgSlotOmega];
    const float2 pNew = BlockBicg.BiRIn[idx] + beta * (BlockBicg.BiPRW[idx] - omega * BlockBicg.BiVIn[idx]);
    BlockBicg.BiPRW[idx] = pNew;
    return pNew;
}

internal float2 EvalBlock2BicgUpdateS(uint idx)
{
    const float2 sNew = BlockBicg.BiRIn[idx] - SolverShared.BicgScalarsIn[k_BicgSlotAlpha] * BlockBicg.BiVIn[idx];
    BlockBicg.BiSOut[idx] = sNew;
    return sNew;
}

internal float2 EvalBlock2BicgUpdateXR(uint idx)
{
    const float alpha = SolverShared.BicgScalarsIn[k_BicgSlotAlpha];
    const float omega = SolverShared.BicgScalarsIn[k_BicgSlotOmega];
    BlockBicg.BiXRW[idx] += alpha * BlockBicg.BiPhIn[idx] + omega * BlockBicg.BiShIn[idx];
    const float2 rNew = BlockBicg.BiSIn[idx] - omega * BlockBicg.BiTIn[idx];
    BlockBicg.BiROut[idx] = rNew;
    return rNew;
}

// p = r + beta * (p - omega * v)
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdatePCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalBlock2BicgUpdateP(tid.x);
    }
}

// Fused p update + copy to TopMgB: p = r + beta * (p - omega * v); MgB = p.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdatePToMgBCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        BlockLevel.VecDstOut[tid.x] = EvalBlock2BicgUpdateP(tid.x);
    }
}

// s = r - alpha * v
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdateSCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalBlock2BicgUpdateS(tid.x);
    }
}

// Fused s update + copy to TopMgB: s = r - alpha * v; MgB = s.
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdateSToMgBCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        BlockLevel.VecDstOut[tid.x] = EvalBlock2BicgUpdateS(tid.x);
    }
}

// x += alpha * ph + omega * sh; r = s - omega * t
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdateXRCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < SolverUniforms.CellCount)
    {
        EvalBlock2BicgUpdateXR(tid.x);
    }
}

// Fused XR update + dual dot: x, r update + partial dot(r, r) and dot(r0, r).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2BicgUpdateXRDot2CS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prodRR = float2(0.0f, 0.0f);
    float2 prodR0R = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        const float2 rNew = EvalBlock2BicgUpdateXR(idx);
        prodRR = SolverDot2Df(rNew, rNew);
        prodR0R = SolverDot2Df(BlockBicg.BiR0In[idx], rNew);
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

// Compensated Dekker double-float dot product pass 1 (2x2 block).
[shader("compute")]
[numthreads(256, 1, 1)]
void Block2DotPartialCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    float2 prod = float2(0.0f, 0.0f);

    if (idx < SolverUniforms.CellCount)
    {
        prod = SolverDot2Df(SolverShared.BlockDotAIn[idx], SolverShared.BlockDotBIn[idx]);
    }

    const float2 groupSum = SolverWorkgroupSumDf(prod, gtid.x);

    if (gtid.x == 0u)
    {
        SolverShared.PartialDotOut[gid.x] = groupSum;
    }
}
