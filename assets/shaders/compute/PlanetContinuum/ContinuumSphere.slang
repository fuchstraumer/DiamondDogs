module ContinuumSphere;
import LodestoneAttributes;

// Spherical nested-HEALPix thin-viscous-sheet continuum L0 (Gate G2).
// Velocity solve: England and McKenzie (1982) thin-viscous-sheet operator in cell-centered 3D tangent
// velocity (v . r = 0) with compact-normal Finite-Volume edge tractions, solved via accelerated
// pseudo-transient iteration (FastIceFlo; Sandip, Raess, and Morlighem, GMD 17, 899, 2024).
// Advection: unsplit 2D Finite-Volume SSP-RK2 (Heun) with 2D Barth-Jespersen limited MUSCL and
// coast-normal-aligned multi-dimensional THINC (Xiao et al. 2005; Xie and Xiao 2017).
// Lower-crustal channel flow: Clark and Royden (2000) explicit conservative diffusion.
// HEALPix VecToPix for GPU map rendering follows Gorski et al. (2005, ApJ 622:759).

struct SphereUniforms
{
    uint CellCount;
    uint EdgeCount;
    uint Order;
    float PlanetRadiusKm;

    float CellAreaKm2;
    float InvCellAreaKm2;
    float DxKm;
    float DtMy;

    float T0Km;
    float EpsKm;
    float ExWKm;
    float LcKm;

    float LminKm;
    float KgOverA0;
    float EdotYPerMy;
    float AFloor;

    float EdotDecayW;
    float SmoothK;
    float ThincBeta;
    float ThincSeaKm;

    float ChannelKSub;
    float ChannelOnsetKm;
    float ChannelHMaxKm;
    float ChannelRecvLoKm;

    float ChannelRecvHiKm;
    float PtCfl;
    float PtDamp;
    float TraitLog2Span;

    float PlumeRampLoKm;
    float PlumeRampWidthKm;
    uint PlumeCount;
    uint Flags;

    // Each plume: xyz = unit direction on sphere, w = inv_two_sigma_sq (km^-2)
    float4 Plumes[4];
};

// Precomputed spherical mesh geometry (constant for the whole run)
StructuredBuffer<float4> CellPosIn;        // xyz = unit r_i, w = invArea (1 / A_i)
StructuredBuffer<uint4> CellEdgesIn;       // 4 edge indices per cell; bit 31 = 1 if cell is cellB (inward normal)
StructuredBuffer<uint2> EdgeCellsIn;       // x = cellA, y = cellB
StructuredBuffer<float4> EdgeNormalLenIn;  // xyz = unit outward normal from A to B, w = edge length L_e (km)
StructuredBuffer<float4> EdgeMidDistIn;    // xyz = unit edge midpoint m_e, w = geodesic distance d_AB (km)

// Persistent state & drive buffers
RWStructuredBuffer<float> ThicknessRW;
StructuredBuffer<float> ThicknessIn;

RWStructuredBuffer<float> VolcRW;
StructuredBuffer<float> VolcIn;

RWStructuredBuffer<float> TraitRW;
StructuredBuffer<float> TraitIn;

RWStructuredBuffer<float> EdotRW;
StructuredBuffer<float> EdotIn;

StructuredBuffer<float4> DriveAIn;         // xyz = tangent drive velocity (km/My) at keyframe A
StructuredBuffer<float4> DriveBIn;         // xyz = tangent drive velocity (km/My) at keyframe B

// Cell-centered 3D tangent velocity (xyz = v_i, w = 0) and PT momentum
RWStructuredBuffer<float4> VelRW;
StructuredBuffer<float4> VelIn;

RWStructuredBuffer<float4> PtDvRW;

// Solve coefficient and scratch buffers
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> CellCoeffOut;   // x = m, y = a, z = C, w = gpe
StructuredBuffer<float4> CellCoeffIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> CellForceOut;   // xyz = f_rhs (tangent), w = ptDtau
StructuredBuffer<float4> CellForceIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> CellGradOut;    // 2x2 tangent velocity gradient (g11, g12, g21, g22) in local ONB
StructuredBuffer<float4> CellGradIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> EdgeTractionOut; // xyz = L_e * traction vector (from A to B), w = 0
StructuredBuffer<float4> EdgeTractionIn;

// Reduction buffers for residual and RHS norms
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> PartialNormOut;
StructuredBuffer<float> PartialNormIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> NormResultOut;

// Strain smoothing, advection, and channel-flow scratch buffers
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> SmoothOut;
StructuredBuffer<float> SmoothIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> AdvectGradOut;  // xyz = limited 3D tangent grad(T), w = minNb
StructuredBuffer<float4> AdvectGradIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> AdvectRangeOut; // x = minNb, y = maxNb
StructuredBuffer<float2> AdvectRangeIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> EdgeFluxOut;
StructuredBuffer<float> EdgeFluxIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ScaleOut;
StructuredBuffer<float> ScaleIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ThicknessOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> VolcOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> TraitOut;

// Stage-0 backup for SSP-RK2 Heun blend
StructuredBuffer<float> ThicknessBaseIn;
StructuredBuffer<float> VolcBaseIn;
StructuredBuffer<float> TraitBaseIn;

// GPU map sheet output (RGBA8_UNORM) for FrameCapture
[ls_resource_tags("Access:WriteOnly")]
RWTexture2D<unorm float4> SheetImageOut;

ConstantBuffer<SphereUniforms> Uniforms;

static const uint k_EdgeSignMask = 0x80000000u;
static const uint k_EdgeIdxMask = 0x7FFFFFFFu;
static const float k_SmallEps = 1e-9f;
static const float k_TinyEps = 1e-30f;
static const float k_ThincPhiEps = 1e-6f;
static const float k_TracerFloor = 1e-6f;
static const float k_Log2 = 0.69314718056f;
static const float k_Pi = 3.14159265359f;
static const float k_TwoPi = 6.28318530718f;
static const float k_InvHalfPi = 0.6366197723675814f;

// =============================================================================
// Helpers
// =============================================================================

internal float3 ProjectTangent(float3 v, float3 n)
{
    return v - dot(v, n) * n;
}

// Duff et al. (2017) branchless orthonormal basis for a unit normal n (no pole singularity).
internal void BuildTangentBasis(float3 n, out float3 b1, out float3 b2)
{
    const float s = (n.z >= 0.0f) ? 1.0f : -1.0f;
    const float a = -1.0f / (s + n.z);
    const float b = n.x * n.y * a;
    b1 = float3(1.0f + s * n.x * n.x * a, s * b, -s * n.x);
    b2 = float3(b, s + n.y * n.y * a, -n.y);
}

internal float DriveCoupling(float th, float landMask, float aFloor)
{
    return (th + aFloor) * landMask;
}

internal float LogCosh(float z)
{
    const float az = abs(z);
    return az + log(1.0f + exp(-2.0f * az)) - k_Log2;
}

// 1D THINC outflow average across a cell face (Xiao et al. 2005).
internal float ThincFaceValue(float tMin, float tMax, float tC, float cAbs, float beta, bool highFace)
{
    const float span = tMax - tMin;
    const float phi = clamp((tC - tMin) / max(span, 1e-12f), k_ThincPhiEps, 1.0f - k_ThincPhiEps);
    const float a = exp(beta * (2.0f - 2.0f * phi));
    const float b = exp(beta * (-2.0f * phi));
    const float denom = max(1.0f - b, k_TinyEps);
    const float xt = log(max((a - 1.0f) / denom, k_TinyEps)) / (2.0f * beta);

    float logDiff = 0.0f;

    if (highFace)
    {
        logDiff = LogCosh(beta * (1.0f - xt)) - LogCosh(beta * (1.0f - cAbs - xt));
    }
    else
    {
        logDiff = LogCosh(beta * (cAbs - xt)) - LogCosh(beta * (-xt));
    }

    const float frac = clamp(0.5f + 0.5f * logDiff / max(beta * cAbs, 1e-12f), 0.0f, 1.0f);
    return tMin + span * frac;
}

internal uint UnpackEdgeIdx(uint packed)
{
    return packed & k_EdgeIdxMask;
}

internal float UnpackEdgeSign(uint packed)
{
    return ((packed & k_EdgeSignMask) != 0u) ? -1.0f : 1.0f;
}

internal uint OtherCell(uint2 edgeCells, uint cellIdx)
{
    return (edgeCells.x == cellIdx) ? edgeCells.y : edgeCells.x;
}

// =============================================================================
// 1. Coefficient & RHS Force Preparation
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PrepCellsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tVal = ThicknessIn[idx];
    const float edot = EdotIn[idx];
    const float landMask = (tVal > Uniforms.EpsKm) ? 1.0f : 0.0f;
    const float th = clamp(tVal / Uniforms.T0Km, 0.0f, 1.0f);
    const float ex = max(tVal - Uniforms.T0Km, 0.0f);

    const float a = DriveCoupling(th, landMask, Uniforms.AFloor);

    const float traitVal = (tVal > k_TracerFloor) ? clamp(TraitIn[idx] / tVal, -1.0f, 1.0f) : 0.0f;
    const float traitScale = (Uniforms.TraitLog2Span > 0.0f)
        ? exp2(Uniforms.TraitLog2Span * traitVal)
        : 1.0f;

    const float lc2 = Uniforms.LcKm * Uniforms.LcKm;
    const float lmin2 = Uniforms.LminKm * Uniforms.LminKm;
    const float rawC = lc2 * (th * th * th) * traitScale
        / (1.0f + ex / Uniforms.ExWKm)
        / (1.0f + edot / Uniforms.EdotYPerMy);
    const float cVal = max(rawC, lmin2) * landMask;

    // Physical Airy GPE: KgOverA0 * max(T^2 - T0^2, 0)
    const float gpe = Uniforms.KgOverA0 * max(tVal * tVal - Uniforms.T0Km * Uniforms.T0Km, 0.0f);

    CellCoeffOut[idx] = float4(landMask, a, cVal, gpe);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PrepForceCS(uint3 tid : SV_DispatchThreadID, uniform float driveAlpha)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];
    const float m = coeff.x;

    if (m <= 0.0f)
    {
        CellForceOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float a = coeff.y;
    const float cSelf = coeff.z;
    const float gpeSelf = coeff.w;

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const uint4 packedEdges = CellEdgesIn[idx];

    const float3 drive = lerp(DriveAIn[idx].xyz, DriveBIn[idx].xyz, driveAlpha);

    float3 gradGpe = float3(0.0f, 0.0f, 0.0f);
    float viscDiag = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float4 nbCoeff = CellCoeffIn[nb];
        const float mNb = nbCoeff.x;
        const float cNb = nbCoeff.z;
        const float gpeNb = nbCoeff.w;

        const float4 nLen = EdgeNormalLenIn[eIdx];
        const float3 nOut = nLen.xyz * sgn;
        const float edgeLen = nLen.w;
        const float dist = EdgeMidDistIn[eIdx].w;

        // GPE gradient using (gpeNb - gpeSelf)/2 so constant GPE gives exact zero force
        const float gpeJump = 0.5f * (gpeNb - gpeSelf) * (0.5f * (m + mNb));
        gradGpe += (edgeLen * gpeJump) * nOut;

        if (mNb > 0.0f)
        {
            const float cEdge = 0.5f * (cSelf + cNb);
            viscDiag += 4.0f * cEdge * edgeLen / max(dist, k_SmallEps);
        }
    }

    gradGpe *= invArea;
    viscDiag *= invArea;

    const float3 fRhs = ProjectTangent(a * drive - gradGpe, r);
    // Gershgorin bound: 2x compact normal diagonal covers checkerboard + tangential shear modes
    const float diag = a + 2.0f * viscDiag;
    const float dtau = Uniforms.PtCfl / max(diag, 1e-6f);

    CellForceOut[idx] = float4(fRhs, dtau);
}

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

    const float m = CellCoeffIn[idx].x;

    if (m <= 0.0f)
    {
        CellGradOut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 r = cellPos.xyz;
    const float invArea = cellPos.w;
    const float3 vSelf = VelIn[idx].xyz;
    const uint4 packedEdges = CellEdgesIn[idx];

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
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

        if (CellCoeffIn[nb].x <= 0.0f)
        {
            continue;
        }

        const float3 dv = 0.5f * (VelIn[nb].xyz - vSelf);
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

    const float cEdge = 0.5f * (coeffA.z + coeffB.z);
    const float4 nLen = EdgeNormalLenIn[eIdx];
    const float4 midDist = EdgeMidDistIn[eIdx];
    const float3 nVec = nLen.xyz;
    const float edgeLen = nLen.w;
    const float3 mVec = midDist.xyz;
    const float dist = midDist.w;
    const float3 tVec = cross(mVec, nVec);

    // Compact 2-point normal derivative across the edge (prevents viscous checkerboarding)
    const float3 dVdn = (VelIn[cells.y].xyz - VelIn[cells.x].xyz) / max(dist, k_SmallEps);
    const float dvn_dn = dot(dVdn, nVec);
    const float dvt_dn = dot(dVdn, tVec);

    // Tangential derivative along the edge from averaged cell gradients
    const float3 dVdt = 0.5f * (EvalCellGradAlong(cells.x, tVec) + EvalCellGradAlong(cells.y, tVec));
    const float dvn_dt = dot(dVdt, nVec);
    const float dvt_dt = dot(dVdt, tVec);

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

groupshared float gs_Norm[256];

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

// =============================================================================
// 4. Post-Solve Strain Rate, Ocean Drive Fill, and Connected-Crust Edot Smoothing
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void PostSolveStrainCS(uint3 tid : SV_DispatchThreadID, uniform float driveAlpha)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float m = CellCoeffIn[idx].x;

    if (m <= 0.0f)
    {
        // D5: ocean and passive thin crust move with the mantle drive
        const float3 drive = lerp(DriveAIn[idx].xyz, DriveBIn[idx].xyz, driveAlpha);
        VelRW[idx] = float4(ProjectTangent(drive, CellPosIn[idx].xyz), 0.0f);
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float4 g = CellGradIn[idx];
    const float e11 = g.x;
    const float e22 = g.w;
    const float e12 = 0.5f * (g.y + g.z);
    SmoothOut[idx] = sqrt(e11 * e11 + e22 * e22 + 2.0f * e12 * e12);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void SmoothEdotCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float fSelf = SmoothIn[idx];
    const float invArea = CellPosIn[idx].w;
    const uint4 packedEdges = CellEdgesIn[idx];

    float lap = 0.0f;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint eIdx = UnpackEdgeIdx(packedEdges[k]);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            const float edgeLen = EdgeNormalLenIn[eIdx].w;
            const float dist = EdgeMidDistIn[eIdx].w;
            lap += (edgeLen / max(dist, k_SmallEps)) * (SmoothIn[nb] - fSelf);
        }
    }

    // Uniforms.SmoothK = L_W^2 / (2 * n_sweeps) in km^2
    SmoothOut[idx] = fSelf + Uniforms.SmoothK * invArea * lap;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void UpdateEdotCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        EdotRW[idx] = 0.0f;
        return;
    }

    const float prev = EdotRW[idx];
    const float smoothed = SmoothIn[idx];
    EdotRW[idx] = Uniforms.EdotDecayW * prev + (1.0f - Uniforms.EdotDecayW) * smoothed;
}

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
    float tMin = tSelf;
    float tMax = tSelf;

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const uint nb = OtherCell(EdgeCellsIn[eIdx], idx);
        const float tNb = ThicknessIn[nb];
        const float4 nLen = EdgeNormalLenIn[eIdx];

        gradT += (nLen.w * 0.5f * (tNb - tSelf)) * (nLen.xyz * sgn);
        tMin = min(tMin, tNb);
        tMax = max(tMax, tNb);
    }

    gradT = ProjectTangent(gradT * invArea, r);

    // Unclamped cell-centered gradient (per-edge MC limiting happens in AdvectEdgeFluxCS)
    AdvectGradOut[idx] = float4(gradT, tMin);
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

    const float vn = 0.5f * dot(VelIn[cells.x].xyz + VelIn[cells.y].xyz, nVec);
    const float absVn = abs(vn);

    if (absVn < 1e-12f)
    {
        EdgeFluxOut[eIdx] = 0.0f;
        return;
    }

    const bool flowAtoB = (vn >= 0.0f);
    const uint up = flowAtoB ? cells.x : cells.y;
    const uint dn = flowAtoB ? cells.y : cells.x;
    const float3 dirUpToDn = flowAtoB ? nVec : -nVec;

    const float tUp = ThicknessIn[up];
    const float tDn = ThicknessIn[dn];

    if (tUp <= 0.0f)
    {
        EdgeFluxOut[eIdx] = 0.0f;
        return;
    }

    const float cAbs = clamp(absVn * Uniforms.DtMy * edgeLen * Uniforms.InvCellAreaKm2, 0.0f, 0.99f);
    const float3 rawGrad = AdvectGradIn[up].xyz;
    const float2 range = AdvectRangeIn[up];
    const float tMin = range.x;
    const float tMax = range.y;

    // Per-edge MC slope limiter (avoids global Barth-Jespersen cross-axis diffusion on coasts)
    const float dFwd = tDn - tUp;
    const float dCentered = dot(rawGrad, dirUpToDn) * dist;
    const float dBwd = 2.0f * dCentered - dFwd;
    const float slope = LimiterMC(dBwd, dFwd);

    float tFace = tUp + 0.5f * (1.0f - cAbs) * slope;
    tFace = clamp(tFace, tMin, tMax);

    // Multi-dimensional THINC on coast cells (steepen perpendicular to coast normal)
    const float gradMag = length(rawGrad);
    const float span = tMax - tMin;

    if (tMin < Uniforms.ThincSeaKm && span > 1e-4f && gradMag > 1e-6f &&
        tUp > tMin + 1e-4f && tUp < tMax - 1e-4f && cAbs > 1e-6f)
    {
        const float align = dot(rawGrad / gradMag, dirUpToDn);
        const float absAlign = abs(align);

        if (absAlign > 0.25f)
        {
            const bool highFace = (align > 0.0f);
            const float tThinc = ThincFaceValue(tMin, tMax, tUp, cAbs, Uniforms.ThincBeta, highFace);
            const float blend = smoothstep(0.25f, 0.55f, absAlign);
            tFace = lerp(tFace, tThinc, blend);
        }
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
        const uint up = (rawFlux >= 0.0f) ? cells.x : cells.y;
        const float scaledFlux = rawFlux * ScaleIn[up];

        // Outgoing flux subtracts from this cell; incoming flux adds
        const float signedDelta = -sgn * scaledFlux;
        const float tUp = ThicknessIn[up];
        const float invTUp = (tUp > k_TracerFloor) ? (1.0f / tUp) : 0.0f;

        dT += signedDelta;
        dVolc += signedDelta * (VolcIn[up] * invTUp);
        dTrait += signedDelta * (TraitIn[up] * invTUp);
    }

    const float tEuler = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    const float vEuler = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    const float trEuler = TraitIn[idx] + dTrait * invArea;

    if (isStage2 != 0u)
    {
        // SSP-RK2 Heun blend with base state
        ThicknessOut[idx] = 0.5f * (ThicknessBaseIn[idx] + tEuler);
        VolcOut[idx] = 0.5f * (VolcBaseIn[idx] + vEuler);
        TraitOut[idx] = 0.5f * (TraitBaseIn[idx] + trEuler);
    }
    else
    {
        ThicknessOut[idx] = tEuler;
        VolcOut[idx] = vEuler;
        TraitOut[idx] = trEuler;
    }
}

// =============================================================================
// 6. Clark & Royden (2000) Lower-Crustal Channel Flow (Explicit Conservative)
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void ChannelFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint eIdx = tid.x;

    if (eIdx >= Uniforms.EdgeCount)
    {
        return;
    }

    const uint2 cells = EdgeCellsIn[eIdx];
    const float tA = ThicknessIn[cells.x];
    const float tB = ThicknessIn[cells.y];
    const float tHi = max(tA, tB);
    const float tLo = min(tA, tB);

    const float srcFrac = clamp((tHi - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    const float src = srcFrac * srcFrac * srcFrac;
    const float dst = smoothstep(Uniforms.ChannelRecvLoKm, Uniforms.ChannelRecvHiKm, tLo);

    const float edgeLen = EdgeNormalLenIn[eIdx].w;
    const float dist = EdgeMidDistIn[eIdx].w;

    // Uniforms.ChannelKSub = dt_sub * k_full (km^2). Flux in km^3, positive from A to B.
    const float volFlux = Uniforms.ChannelKSub * src * dst * (tA - tB) * (edgeLen / max(dist, k_SmallEps));
    EdgeFluxOut[eIdx] = volFlux;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ChannelApplyCS(uint3 tid : SV_DispatchThreadID)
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

    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        const uint packed = packedEdges[k];
        const uint eIdx = UnpackEdgeIdx(packed);
        const float sgn = UnpackEdgeSign(packed);
        const float flux = EdgeFluxIn[eIdx];

        if (flux == 0.0f)
        {
            continue;
        }

        const uint2 cells = EdgeCellsIn[eIdx];
        const uint up = (flux >= 0.0f) ? cells.x : cells.y;
        const float signedDelta = -sgn * flux;
        const float tUp = ThicknessIn[up];
        const float invTUp = (tUp > k_TracerFloor) ? (1.0f / tUp) : 0.0f;

        dT += signedDelta;
        dVolc += signedDelta * (VolcIn[up] * invTUp);
        dTrait += signedDelta * (TraitIn[up] * invTUp);
    }

    ThicknessOut[idx] = max(ThicknessIn[idx] + dT * invArea, 0.0f);
    VolcOut[idx] = max(VolcIn[idx] + dVolc * invArea, 0.0f);
    TraitOut[idx] = TraitIn[idx] + dTrait * invArea;
}

// =============================================================================
// 7. Pulsed Plume Deposit & State Copy
// =============================================================================

[shader("compute")]
[numthreads(256, 1, 1)]
void CopyStateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    ThicknessRW[idx] = ThicknessIn[idx];
    VolcRW[idx] = VolcIn[idx];
    TraitRW[idx] = TraitIn[idx];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void PlumeDepositCS(uint3 tid : SV_DispatchThreadID, uniform float4 plumeWeights)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float tVal = ThicknessRW[idx];
    const float ramp = clamp((tVal - Uniforms.PlumeRampLoKm) / Uniforms.PlumeRampWidthKm, 0.0f, 1.0f);

    if (ramp <= 0.0f || Uniforms.PlumeCount == 0u)
    {
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    const float r2 = Uniforms.PlanetRadiusKm * Uniforms.PlanetRadiusKm;
    float addT = 0.0f;

    for (uint p = 0u; p < Uniforms.PlumeCount && p < 4u; ++p)
    {
        const float weight = plumeWeights[p];

        if (weight <= 0.0f)
        {
            continue;
        }

        const float4 pl = Uniforms.Plumes[p];
        const float3 d = r - pl.xyz;
        const float chordSqKm2 = dot(d, d) * r2;
        addT += weight * exp(-chordSqKm2 * pl.w) * ramp;
    }

    if (addT > 0.0f)
    {
        ThicknessRW[idx] = tVal + addT;
        VolcRW[idx] = VolcRW[idx] + addT;
    }
}

// =============================================================================
// 8. GPU Diagnostic Sheet Renderer (Equirectangular 2x2 Sheet for FrameCapture)
// =============================================================================

internal uint SpreadBits16(uint value)
{
    value &= 0x0000FFFFu;
    value = (value | (value << 8u)) & 0x00FF00FFu;
    value = (value | (value << 4u)) & 0x0F0F0F0Fu;
    value = (value | (value << 2u)) & 0x33333333u;
    value = (value | (value << 1u)) & 0x55555555u;
    return value;
}

// Polar-safe nested HEALPix lookup (Gorski et al. 2005, ApJ 622:759).
internal uint HealpixVecToPix(float3 dir, uint order)
{
    const uint sideLength = 1u << order;
    const int sideLengthSigned = int(sideLength);
    const int maxCoord = sideLengthSigned - 1;
    const float absZ = abs(dir.z);

    float phi = atan2(dir.y, dir.x);

    if (phi < 0.0f)
    {
        phi += k_TwoPi;
    }

    const float quarterTurns = min(phi * k_InvHalfPi, 3.9999995f);

    uint baseFace = 0u;
    uint faceX = 0u;
    uint faceY = 0u;

    if (absZ <= 0.66666666667f)
    {
        const float beltAlong = float(sideLength) * (0.5f + quarterTurns);
        const float beltAcross = float(sideLength) * dir.z * 0.75f;
        const int diagDescending = int(beltAlong - beltAcross);
        const int diagAscending = int(beltAlong + beltAcross);
        const int descendingBand = diagDescending >> int(order);
        const int ascendingBand = diagAscending >> int(order);

        if (descendingBand == ascendingBand)
        {
            baseFace = uint(descendingBand | 4);
        }
        else if (descendingBand < ascendingBand)
        {
            baseFace = uint(descendingBand);
        }
        else
        {
            baseFace = uint(ascendingBand + 8);
        }

        faceX = uint(diagAscending & maxCoord);
        faceY = uint(sideLengthSigned - (diagDescending & maxCoord) - 1);
    }
    else
    {
        const int polarQuadrant = min(int(quarterTurns), 3);
        const float quadrantFraction = quarterTurns - float(polarQuadrant);
        const float oneMinusAbsZ = (dir.x * dir.x + dir.y * dir.y) / (1.0f + absZ);
        const float polarRadialPixels = float(sideLength) * sqrt(max(0.0f, 3.0f * oneMinusAbsZ));
        const int clockwiseOffset = min(int(quadrantFraction * polarRadialPixels), maxCoord);
        const int counterClockwiseOffset = min(int((1.0f - quadrantFraction) * polarRadialPixels), maxCoord);

        if (dir.z >= 0.0f)
        {
            baseFace = uint(polarQuadrant);
            faceX = uint(sideLengthSigned - counterClockwiseOffset - 1);
            faceY = uint(sideLengthSigned - clockwiseOffset - 1);
        }
        else
        {
            baseFace = uint(polarQuadrant + 8);
            faceX = uint(clockwiseOffset);
            faceY = uint(counterClockwiseOffset);
        }
    }

    return (baseFace << (2u * order)) | SpreadBits16(faceX) | (SpreadBits16(faceY) << 1u);
}

internal float3 AtlasColor(float tVal, float volcVal, float seaLevelKm)
{
    // Airy isostasy: e = (T - 36) * 0.1515 on land, -4.0 km on ocean
    const float elev = (tVal > Uniforms.EpsKm)
        ? (tVal - Uniforms.T0Km) * (1.0f - 2800.0f / 3300.0f)
        : -4.0f;
    const float h = elev - seaLevelKm;

    if (h < 0.0f)
    {
        // Ocean / flooded shelf
        if (tVal > 5.0f)
        {
            const float shelf = saturate((tVal - 5.0f) / 25.0f);
            return lerp(float3(0.08f, 0.22f, 0.42f), float3(0.28f, 0.56f, 0.72f), shelf);
        }

        return float3(0.05f, 0.14f, 0.30f);
    }

    // Hypsometric land ramp (0..5 km)
    const float s = saturate(h / 4.5f);
    float3 col;

    if (s < 0.22f)
    {
        col = lerp(float3(0.22f, 0.48f, 0.24f), float3(0.54f, 0.66f, 0.34f), s / 0.22f);
    }
    else if (s < 0.55f)
    {
        col = lerp(float3(0.54f, 0.66f, 0.34f), float3(0.68f, 0.52f, 0.34f), (s - 0.22f) / 0.33f);
    }
    else if (s < 0.85f)
    {
        col = lerp(float3(0.68f, 0.52f, 0.34f), float3(0.55f, 0.44f, 0.38f), (s - 0.55f) / 0.30f);
    }
    else
    {
        col = lerp(float3(0.55f, 0.44f, 0.38f), float3(0.95f, 0.95f, 0.97f), (s - 0.85f) / 0.15f);
    }

    // Subtle volcanic tint
    const float volcFrac = (tVal > 1.0f) ? saturate(volcVal / tVal * 2.5f) : 0.0f;
    return lerp(col, float3(0.85f, 0.22f, 0.14f), volcFrac * 0.55f);
}

internal float3 ThicknessColor(float tVal)
{
    const float s = saturate(tVal / 65.0f);
    const float3 c0 = float3(0.05f, 0.06f, 0.14f);
    const float3 c1 = float3(0.18f, 0.32f, 0.58f);
    const float3 c2 = float3(0.24f, 0.68f, 0.56f);
    const float3 c3 = float3(0.92f, 0.78f, 0.24f);
    const float3 c4 = float3(0.95f, 0.25f, 0.15f);

    if (s < 0.25f)
    {
        return lerp(c0, c1, s * 4.0f);
    }

    if (s < 0.50f)
    {
        return lerp(c1, c2, (s - 0.25f) * 4.0f);
    }

    if (s < 0.75f)
    {
        return lerp(c2, c3, (s - 0.50f) * 4.0f);
    }

    return lerp(c3, c4, (s - 0.75f) * 4.0f);
}

internal float3 TraitColor(float tVal, float traitMass, float speed)
{
    if (tVal <= Uniforms.EpsKm)
    {
        const float sp = saturate(speed / 60.0f);
        return lerp(float3(0.04f, 0.08f, 0.16f), float3(0.10f, 0.18f, 0.32f), sp);
    }

    const float tr = clamp(traitMass / max(tVal, k_TracerFloor), -1.0f, 1.0f);

    if (tr >= 0.0f)
    {
        return lerp(float3(0.62f, 0.62f, 0.60f), float3(0.92f, 0.66f, 0.18f), tr);
    }

    return lerp(float3(0.62f, 0.62f, 0.60f), float3(0.24f, 0.56f, 0.90f), -tr);
}

internal float3 EdotColor(float tVal, float edot)
{
    if (tVal <= Uniforms.EpsKm)
    {
        return float3(0.04f, 0.05f, 0.09f);
    }

    const float s = saturate(edot / 0.08f);
    const float3 c0 = float3(0.14f, 0.14f, 0.18f);
    const float3 c1 = float3(0.75f, 0.22f, 0.38f);
    const float3 c2 = float3(0.99f, 0.88f, 0.32f);

    if (s < 0.5f)
    {
        return lerp(c0, c1, s * 2.0f);
    }

    return lerp(c1, c2, (s - 0.5f) * 2.0f);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void RenderSheetCS(uint3 tid : SV_DispatchThreadID, uniform float4 sheetParams)
{
    // sheetParams: x = width, y = height, z = seaLevelKm, w = mode (0 = equirect 2x2, 1 = polar 2x2)
    const uint width = uint(sheetParams.x);
    const uint height = uint(sheetParams.y);
    const float seaLevelKm = sheetParams.z;
    const bool polarMode = (sheetParams.w > 0.5f);

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint halfW = width >> 1u;
    const uint halfH = height >> 1u;

    // 2px dark divider between the 4 panels
    if (tid.x == halfW || tid.x + 1u == halfW || tid.y == halfH || tid.y + 1u == halfH)
    {
        SheetImageOut[tid.xy] = float4(0.02f, 0.02f, 0.03f, 1.0f);
        return;
    }

    const uint qx = (tid.x >= halfW) ? 1u : 0u;
    const uint qy = (tid.y >= halfH) ? 1u : 0u;
    const uint lx = tid.x - qx * halfW;
    const uint ly = tid.y - qy * halfH;

    float3 dir = float3(0.0f, 0.0f, 1.0f);
    float lon = 0.0f;
    float lat = 0.0f;

    if (polarMode)
    {
        // Orthographic hemispheres: left = North (+Z), right = South (-Z)
        const float aspect = float(halfW) / float(halfH);
        const float px = ((float(lx) + 0.5f) / float(halfW) * 2.0f - 1.0f) * aspect;
        const float py = 1.0f - (float(ly) + 0.5f) / float(halfH) * 2.0f;
        const float r2 = px * px + py * py;

        if (r2 > 1.0f)
        {
            SheetImageOut[tid.xy] = float4(0.03f, 0.03f, 0.05f, 1.0f);
            return;
        }

        const float pz = sqrt(max(0.0f, 1.0f - r2));
        const float hemi = (qx == 0u) ? 1.0f : -1.0f;
        dir = float3(px, py * hemi, pz * hemi);
        lon = atan2(dir.y, dir.x);
        lat = asin(clamp(dir.z, -1.0f, 1.0f));
    }
    else
    {
        // Equirectangular projection: lon in [-pi, pi], lat in [pi/2, -pi/2]
        const float u = (float(lx) + 0.5f) / float(halfW);
        const float v = (float(ly) + 0.5f) / float(halfH);
        lon = (u - 0.5f) * k_TwoPi;
        lat = (0.5f - v) * k_Pi;

        float sinLat, cosLat, sinLon, cosLon;
        sincos(lat, sinLat, cosLat);
        sincos(lon, sinLon, cosLon);
        dir = float3(cosLat * cosLon, cosLat * sinLon, sinLat);
    }

    const uint pix = HealpixVecToPix(dir, Uniforms.Order);
    const float tVal = ThicknessIn[pix];
    const float volcVal = VolcIn[pix];
    const float traitMass = TraitIn[pix];
    const float edot = EdotIn[pix];
    const float speed = length(VelIn[pix].xyz);

    float3 rgb = float3(0.0f, 0.0f, 0.0f);

    if (polarMode)
    {
        rgb = (qy == 0u) ? AtlasColor(tVal, volcVal, seaLevelKm) : ThicknessColor(tVal);
    }
    else if (qx == 0u && qy == 0u)
    {
        rgb = AtlasColor(tVal, volcVal, seaLevelKm);
    }
    else if (qx == 1u && qy == 0u)
    {
        rgb = ThicknessColor(tVal);
    }
    else if (qx == 0u && qy == 1u)
    {
        rgb = TraitColor(tVal, traitMass, speed);
    }
    else
    {
        rgb = EdotColor(tVal, edot);
    }

    // Subtle 30-degree graticule
    const float lonDeg = abs(lon * (180.0f / k_Pi));
    const float latDeg = abs(lat * (180.0f / k_Pi));
    const float lonGrid = abs(frac(lonDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;
    const float latGrid = abs(frac(latDeg / 30.0f + 0.5f) - 0.5f) * 30.0f;

    if (lonGrid < 0.35f || latGrid < 0.35f)
    {
        rgb = lerp(rgb, float3(1.0f, 1.0f, 1.0f), 0.12f);
    }

    SheetImageOut[tid.xy] = float4(saturate(rgb), 1.0f);
}
