module ContinuumSphere;
import LodestoneAttributes;

// Spherical nested-HEALPix thin-viscous-sheet continuum L0 (Gate G2).
// Velocity solve: England and McKenzie (1982) thin-viscous-sheet operator in cell-centered 3D tangent
// velocity (v . r = 0) with compact-normal Finite-Volume edge tractions, solved via accelerated
// pseudo-transient iteration (FastIceFlo; Sandip, Raess, and Morlighem, GMD 17, 899, 2024).
// Advection: unsplit 2D Finite-Volume SSP-RK2 (Heun) with per-edge MC MUSCL and
// cell-normal multi-dimensional THINC/QQ (Xie and Xiao, JCP 349, 2017).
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

    // Crust thinner than this is brittle through its whole depth and has no ductile stiffness (km).
    float RuptureKm;
};

// Precomputed spherical mesh geometry (constant for the whole run). The SameAs roots let BindByName find each
// multigrid level's copy under "<level prefix><root>".
[ls_resource_tags("SameAs:CellPos")]
StructuredBuffer<float4> CellPosIn;        // xyz = unit r_i, w = invArea (1 / A_i)
[ls_resource_tags("SameAs:CellEdges")]
StructuredBuffer<uint4> CellEdgesIn;       // 4 edge indices per cell; bit 31 = 1 if cell is cellB (inward normal)
[ls_resource_tags("SameAs:EdgeCells")]
StructuredBuffer<uint2> EdgeCellsIn;       // x = cellA, y = cellB
[ls_resource_tags("SameAs:EdgeNormalLen")]
StructuredBuffer<float4> EdgeNormalLenIn;  // xyz = unit outward normal from A to B, w = edge length L_e (km)
[ls_resource_tags("SameAs:EdgeMidDist")]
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
// The operator input. The multigrid levels bind it by name to their correction MgX.
[ls_resource_tags("SameAs:MgX")]
StructuredBuffer<float4> VelIn;

RWStructuredBuffer<float4> PtDvRW;

// Solve coefficient and scratch buffers
[ls_resource_tags("Access:WriteOnly SameAs:CellCoeff")]
RWStructuredBuffer<float4> CellCoeffOut;   // x = m, y = a, z = C, w = gpe
[ls_resource_tags("SameAs:CellCoeff")]
StructuredBuffer<float4> CellCoeffIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> CellForceOut;   // xyz = f_rhs (tangent), w = ptDtau
StructuredBuffer<float4> CellForceIn;

[ls_resource_tags("Access:WriteOnly SameAs:CellGrad")]
RWStructuredBuffer<float4> CellGradOut;    // 2x2 tangent velocity gradient (g11, g12, g21, g22) in local ONB
[ls_resource_tags("SameAs:CellGrad")]
StructuredBuffer<float4> CellGradIn;

[ls_resource_tags("Access:WriteOnly SameAs:EdgeTraction")]
RWStructuredBuffer<float4> EdgeTractionOut; // xyz = L_e * traction vector (from A to B), w = 0
[ls_resource_tags("SameAs:EdgeTraction")]
StructuredBuffer<float4> EdgeTractionIn;

// Reduction buffers for residual and RHS norms
[ls_resource_tags("Access:WriteOnly SameAs:PartialNorm")]
RWStructuredBuffer<float> PartialNormOut;
[ls_resource_tags("SameAs:PartialNorm")]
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

[ls_resource_tags("SameAs:Params")]
ConstantBuffer<SphereUniforms> Uniforms;

// ---- Multigrid-preconditioned BiCGStab (section 9) ----
// Per level, BindByName maps each name to "<level prefix><root>". The level 0 prefix is "Sphere.".
RWStructuredBuffer<float4> MgX;            // correction on this level
[ls_resource_tags("SameAs:MgX")]
StructuredBuffer<float4> MgXIn;
[ls_resource_tags("SameAs:MgB")]
StructuredBuffer<float4> MgBIn;            // right-hand side on this level
[ls_resource_tags("Access:WriteOnly SameAs:MgB")]
RWStructuredBuffer<float4> MgBOut;
[ls_resource_tags("Access:WriteOnly SameAs:MgR")]
RWStructuredBuffer<float4> MgROut;         // residual b - A x on this level
[ls_resource_tags("SameAs:MgR")]
StructuredBuffer<float4> MgRIn;

// Galerkin operators (section 10). Each level's matrix is block-sparse (CSR) with 2x2 blocks in the tangent frames of
// its row and column cells (BuildTangentBasis), packed (m00, m01, m10, m11); the diagonal block is first in each row.
// Level 0's blocks are probed from the matrix-free operator; level k + 1's are R A_k P.
[ls_resource_tags("SameAs:GalRowStart")]
StructuredBuffer<uint> GalRowStartIn;
[ls_resource_tags("SameAs:GalCols")]
StructuredBuffer<uint> GalColsIn;
[ls_resource_tags("SameAs:GalBlocks")]
RWStructuredBuffer<float4> GalBlocksRW;
[ls_resource_tags("SameAs:GalBlocks")]
StructuredBuffer<float4> GalBlocksIn;
[ls_resource_tags("SameAs:GalColour")]
StructuredBuffer<uint> GalColourIn;        // level 0: probe colour (no two cells of a colour share a matrix row)
[ls_resource_tags("Access:WriteOnly SameAs:GalProbeX")]
RWStructuredBuffer<float4> GalProbeOut;    // level 0: probe vector
[ls_resource_tags("SameAs:GalProbeY")]
StructuredBuffer<float4> GalProbeYIn;      // level 0: the operator applied to the probe vector

// Transfer tables. On a fine level: the 4 coarse cells each fine cell interpolates from (parent first) and their
// base weights 9/16, 3/16, 3/16, 1/16; the weight sum over land coarse cells. On a coarse level: for each coarse
// cell, the list of (fine cell, slot) pairs that name it (CSR).
[ls_resource_tags("SameAs:ProlongIdx")]
StructuredBuffer<uint4> ProlongIdxIn;
[ls_resource_tags("SameAs:ProlongW")]
StructuredBuffer<float4> ProlongWIn;
[ls_resource_tags("Access:WriteOnly SameAs:ProlongNorm")]
RWStructuredBuffer<float> ProlongNormOut;
[ls_resource_tags("SameAs:ProlongNorm")]
StructuredBuffer<float> ProlongNormIn;
[ls_resource_tags("SameAs:RestrictStart")]
StructuredBuffer<uint> RestrictStartIn;
[ls_resource_tags("SameAs:RestrictList")]
StructuredBuffer<uint2> RestrictListIn;

// Cross-level reads: the host binds these to the other level's keys.
StructuredBuffer<float4> FineCoeffIn;
StructuredBuffer<float4> CoarseCoeffIn;
StructuredBuffer<float4> FineRIn;
StructuredBuffer<float4> CoarseXIn;
StructuredBuffer<float4> FineProlongWIn;
StructuredBuffer<float> FineProlongNormIn;
StructuredBuffer<uint4> FineProlongIdxIn;
StructuredBuffer<float4> FineCellPosIn;
StructuredBuffer<uint> FineGalRowStartIn;
StructuredBuffer<uint> FineGalColsIn;
StructuredBuffer<float4> FineGalBlocksIn;

// BiCGStab vectors on the fine level (xyz = tangent vector, w = 0) and its scalars:
// 0 rho, 1 alpha, 2 omega, 3 (r0, r), 4 (r0, v), 5 (t, s), 6 (t, t), 7 (r, r), 8 (f, f), 9 beta.
[ls_resource_tags("SameAs:BiR")]
StructuredBuffer<float4> BiRIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiR")]
RWStructuredBuffer<float4> BiROut;
[ls_resource_tags("SameAs:BiV")]
StructuredBuffer<float4> BiVIn;
RWStructuredBuffer<float4> BiP;
[ls_resource_tags("SameAs:BiPh")]
StructuredBuffer<float4> BiPhIn;
[ls_resource_tags("SameAs:BiSh")]
StructuredBuffer<float4> BiShIn;
[ls_resource_tags("SameAs:BiS")]
StructuredBuffer<float4> BiSIn;
[ls_resource_tags("Access:WriteOnly SameAs:BiS")]
RWStructuredBuffer<float4> BiSOut;
[ls_resource_tags("SameAs:BiT")]
StructuredBuffer<float4> BiTIn;
[ls_resource_tags("SameAs:Vel")]
RWStructuredBuffer<float4> BiXRW;
RWStructuredBuffer<float> BicgScalars;
[ls_resource_tags("SameAs:BicgScalars")]
StructuredBuffer<float> BicgScalarsIn;

// Generic vector slots: the host binds these per pass.
StructuredBuffer<float4> VecSrcIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> VecDstOut;
StructuredBuffer<float4> DotAIn;
StructuredBuffer<float4> DotBIn;
StructuredBuffer<float4> OpXIn;
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> OpOut;

static const uint k_EdgeSignMask = 0x80000000u;
static const uint k_EdgeIdxMask = 0x7FFFFFFFu;
static const float k_SmallEps = 1e-9f;
static const float k_TinyEps = 1e-30f;
static const float k_ThincPhiEps = 1e-4f;
static const float k_ThincInactive = 1e30f;
static const float k_InvSqrt3 = 0.57735026919f;
static const float k_Gauss3Node = 0.77459666924f; // sqrt(3 / 5)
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

// Solves for the 2D THINC/QQ cell offset d such that the 3x3 Gauss-Legendre cell average of
// 0.5 * (1 + tanh(beta * (P(x) + d))) matches phiTarget (Xie and Xiao, JCP 349, 2017).
internal float SolveThincQQOffset(float phiTarget, float beta, float s1, float s2)
{
    const float g1 = k_Gauss3Node * s1;
    const float g2 = k_Gauss3Node * s2;
    const float gdPlus = g1 + g2;
    const float gdMinus = g1 - g2;

    const float pVals[9] =
    {
        0.0f,
        g1,
        -g1,
        g2,
        -g2,
        gdPlus,
        -gdPlus,
        gdMinus,
        -gdMinus,
    };
    const float wVals[9] =
    {
        64.0f / 324.0f,
        40.0f / 324.0f,
        40.0f / 324.0f,
        40.0f / 324.0f,
        40.0f / 324.0f,
        25.0f / 324.0f,
        25.0f / 324.0f,
        25.0f / 324.0f,
        25.0f / 324.0f,
    };

    float dLo = -6.0f;
    float dHi = 6.0f;
    float d = 0.5f * log(phiTarget / (1.0f - phiTarget)) / max(beta, 1e-4f);
    d = clamp(d, dLo, dHi);

    [unroll]
    for (uint iter = 0u; iter < 6u; ++iter)
    {
        float fVal = -phiTarget;
        float dfVal = 0.0f;

        [unroll]
        for (uint q = 0u; q < 9u; ++q)
        {
            const float th = tanh(beta * (pVals[q] + d));
            fVal += wVals[q] * 0.5f * (1.0f + th);
            dfVal += wVals[q] * 0.5f * beta * (1.0f - th * th);
        }

        if (fVal < 0.0f)
        {
            dLo = d;
        }
        else
        {
            dHi = d;
        }

        float dNext = (dfVal > 1e-7f) ? (d - fVal / dfVal) : (0.5f * (dLo + dHi));

        if (dNext <= dLo || dNext >= dHi)
        {
            dNext = 0.5f * (dLo + dHi);
        }

        d = dNext;
    }

    return d;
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
    // Membrane stiffness: depth-integrated viscosity is linear in layer thickness. Crust below the rupture
    // thickness is brittle through its whole depth: no ductile stiffness, only the LMIN floor.
    const float ductile = (tVal > Uniforms.RuptureKm) ? th : 0.0f;
    const float rawC = lc2 * ductile * traitScale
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
        // Per-edge MC slope limiter for smooth interior cells
        const float dFwd = tDn - tUp;
        const float dCentered = dot(rawGrad, dirUpToDn) * dist;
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

    if (FineCoeffIn[fine_cell].x <= 0.0f || norm <= 0.0f)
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
        const float4 child = FineCoeffIn[idx * 4u + c];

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
        norm += (CoarseCoeffIn[src[s]].x > 0.0f) ? w[s] : 0.0f;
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
        acc += ProlongWeight(entry.x, entry.y) * FineRIn[entry.x].xyz;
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
        if (CoarseCoeffIn[src[s]].x > 0.0f)
        {
            e += w[s] * CoarseXIn[src[s]].xyz;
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

// =============================================================================
// 10. Galerkin coarse operators (Opus, 2026-12-07)
// =============================================================================
// Level 0 stays matrix-free; its 2x2 blocks are probed once per step (GalProbeSetCS, the operator, GalProbeScatterCS)
// for the smoother's diagonal and for R A P. Coarse levels use the assembled blocks. The design and its tests are in
// applications/PlanetGen/continuum/README.md.

// Rows of the 2x2 block packed (m00, m01, m10, m11)
internal float2 BlockMulVec(float4 m, float2 v)
{
    return float2(m.x * v.x + m.y * v.y, m.z * v.x + m.w * v.y);
}

internal float4 BlockMul(float4 a, float4 b)
{
    return float4(a.x * b.x + a.y * b.z, a.x * b.y + a.y * b.w, a.z * b.x + a.w * b.z, a.z * b.y + a.w * b.w);
}

internal float4 BlockInverse(float4 m)
{
    const float det = m.x * m.w - m.y * m.z;
    const float inv = (abs(det) > k_TinyEps) ? 1.0f / det : 0.0f;
    return float4(m.w * inv, -m.y * inv, -m.z * inv, m.x * inv);
}

// The frame change B_a^T B_b between two cells' tangent frames
internal float4 FrameChange(float3 ra, float3 rb)
{
    float3 a1;
    float3 a2;
    float3 b1;
    float3 b2;
    BuildTangentBasis(ra, a1, a2);
    BuildTangentBasis(rb, b1, b2);
    return float4(dot(a1, b1), dot(a1, b2), dot(a2, b1), dot(a2, b2));
}

internal float2 ToFrame(float3 r, float3 v)
{
    float3 b1;
    float3 b2;
    BuildTangentBasis(r, b1, b2);
    return float2(dot(b1, v), dot(b2, v));
}

internal float3 FromFrame(float3 r, float2 c)
{
    float3 b1;
    float3 b2;
    BuildTangentBasis(r, b1, b2);
    return b1 * c.x + b2 * c.y;
}

// Probe vector: the frame axis `comp` on every land cell of colour `colour`, zero elsewhere
[shader("compute")]
[numthreads(256, 1, 1)]
void GalProbeSetCS(uint3 tid : SV_DispatchThreadID, uniform uint colour, uniform uint comp)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    float3 v = float3(0.0f, 0.0f, 0.0f);

    if (CellCoeffIn[idx].x > 0.0f && GalColourIn[idx] == colour)
    {
        const float2 axis = (comp == 0u) ? float2(1.0f, 0.0f) : float2(0.0f, 1.0f);
        v = FromFrame(CellPosIn[idx].xyz, axis);
    }

    GalProbeOut[idx] = float4(v, 0.0f);
}

// Column `comp` of block (row j, column i) for the one cell i of colour `colour` in row j
[shader("compute")]
[numthreads(256, 1, 1)]
void GalProbeScatterCS(uint3 tid : SV_DispatchThreadID, uniform uint colour, uniform uint comp)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float2 y = ToFrame(CellPosIn[idx].xyz, GalProbeYIn[idx].xyz);
    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    for (uint s = begin; s < end; ++s)
    {
        if (GalColourIn[GalColsIn[s]] != colour)
        {
            continue;
        }

        float4 block = GalBlocksRW[s];

        if (comp == 0u)
        {
            block.x = y.x;
            block.z = y.y;
        }
        else
        {
            block.y = y.x;
            block.w = y.y;
        }

        GalBlocksRW[s] = block;
    }
}

// Row I of the coarse operator: A_c[I, J] = sum over a, b of P[a, I] P[b, J] (B_I^T B_a) A[a, b] (B_b^T B_J).
// Bound on the coarse level; the Fine* slots are the level below.
[shader("compute")]
[numthreads(64, 1, 1)]
void GalRapCS(uint3 tid : SV_DispatchThreadID)
{
    const uint row = tid.x;

    if (row >= Uniforms.CellCount)
    {
        return;
    }

    const uint begin = GalRowStartIn[row];
    const uint end = GalRowStartIn[row + 1u];

    for (uint s = begin; s < end; ++s)
    {
        GalBlocksRW[s] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    if (CellCoeffIn[row].x <= 0.0f)
    {
        return;
    }

    const float3 rI = CellPosIn[row].xyz;
    const uint rBegin = RestrictStartIn[row];
    const uint rEnd = RestrictStartIn[row + 1u];

    for (uint e = rBegin; e < rEnd; ++e)
    {
        const uint2 entry = RestrictListIn[e];
        const uint a = entry.x;
        const float pa = ProlongWeight(a, entry.y);

        if (pa <= 0.0f)
        {
            continue;
        }

        const float4 left = FrameChange(rI, FineCellPosIn[a].xyz) * pa;
        const uint aBegin = FineGalRowStartIn[a];
        const uint aEnd = FineGalRowStartIn[a + 1u];

        for (uint fs = aBegin; fs < aEnd; ++fs)
        {
            const uint b = FineGalColsIn[fs];
            const float4 leftA = BlockMul(left, FineGalBlocksIn[fs]);
            const float3 rb = FineCellPosIn[b].xyz;
            const uint4 src = FineProlongIdxIn[b];

            [unroll]
            for (uint q = 0u; q < 4u; ++q)
            {
                const uint col = src[q];
                const float pb = (CellCoeffIn[col].x > 0.0f) ? ProlongWeight(b, q) : 0.0f;

                if (pb <= 0.0f)
                {
                    continue;
                }

                const float4 term = BlockMul(leftA, FrameChange(rb, CellPosIn[col].xyz)) * pb;

                for (uint t = begin; t < end; ++t)
                {
                    if (GalColsIn[t] == col)
                    {
                        GalBlocksRW[t] += term;
                        break;
                    }
                }
            }
        }
    }
}

// Level 0 smoother: x += omega B D^-1 B^T (b - A x), D the probed diagonal block. The edge tractions of x come from the
// two passes before this one.
[shader("compute")]
[numthreads(256, 1, 1)]
void GalJacobiFineCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float4 coeff = CellCoeffIn[idx];

    if (coeff.x <= 0.0f)
    {
        MgX[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float4 cellPos = CellPosIn[idx];
    const float3 x = MgX[idx].xyz;
    const float3 ax = coeff.y * x - CellDivTau(idx, cellPos.xyz, cellPos.w);
    const float2 r = ToFrame(cellPos.xyz, MgBIn[idx].xyz - ax);
    const float2 dx = BlockMulVec(BlockInverse(GalBlocksIn[GalRowStartIn[idx]]), r);
    MgX[idx] = float4(ProjectTangent(x + omega * FromFrame(cellPos.xyz, dx), cellPos.xyz), 0.0f);
}

// Coarse levels: r = b - A x with the assembled blocks
[shader("compute")]
[numthreads(256, 1, 1)]
void GalResidualCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgROut[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    float2 acc = ToFrame(r, MgBIn[idx].xyz);
    const uint begin = GalRowStartIn[idx];
    const uint end = GalRowStartIn[idx + 1u];

    for (uint s = begin; s < end; ++s)
    {
        const uint col = GalColsIn[s];
        acc -= BlockMulVec(GalBlocksIn[s], ToFrame(CellPosIn[col].xyz, MgXIn[col].xyz));
    }

    MgROut[idx] = float4(FromFrame(r, acc), 0.0f);
}

// Coarse levels: x += omega B D^-1 B^T r
[shader("compute")]
[numthreads(256, 1, 1)]
void GalUpdateCS(uint3 tid : SV_DispatchThreadID, uniform float omega)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        MgX[idx] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    const float2 dx = BlockMulVec(BlockInverse(GalBlocksIn[GalRowStartIn[idx]]), ToFrame(r, MgRIn[idx].xyz));
    MgX[idx] = float4(MgX[idx].xyz + omega * FromFrame(r, dx), 0.0f);
}

// Coarsest level (order 1, 48 cells, 96 unknowns): Gauss-Jordan elimination with partial pivoting in one workgroup.
// Rows of ocean cells are the identity.
static const uint k_GalDirectCells = 48u;
static const uint k_GalDirectN = 2u * k_GalDirectCells;
static const uint k_GalDirectCols = k_GalDirectN + 1u;
static const uint k_GalDirectThreads = 256u;
groupshared float g_Dense[k_GalDirectN * k_GalDirectCols];
groupshared uint g_Pivot;

[shader("compute")]
[numthreads(256, 1, 1)]
void GalDirectCS(uint3 gtid : SV_GroupThreadID)
{
    const uint lane = gtid.x;

    for (uint e = lane; e < k_GalDirectN * k_GalDirectCols; e += k_GalDirectThreads)
    {
        g_Dense[e] = 0.0f;
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint cell = lane; cell < k_GalDirectCells; cell += k_GalDirectThreads)
    {
        const uint r0 = 2u * cell;

        if (CellCoeffIn[cell].x <= 0.0f)
        {
            g_Dense[r0 * k_GalDirectCols + r0] = 1.0f;
            g_Dense[(r0 + 1u) * k_GalDirectCols + r0 + 1u] = 1.0f;
            continue;
        }

        const float2 b = ToFrame(CellPosIn[cell].xyz, MgBIn[cell].xyz);
        g_Dense[r0 * k_GalDirectCols + k_GalDirectN] = b.x;
        g_Dense[(r0 + 1u) * k_GalDirectCols + k_GalDirectN] = b.y;

        for (uint s = GalRowStartIn[cell]; s < GalRowStartIn[cell + 1u]; ++s)
        {
            const uint c0 = 2u * GalColsIn[s];
            const float4 m = GalBlocksIn[s];
            g_Dense[r0 * k_GalDirectCols + c0] += m.x;
            g_Dense[r0 * k_GalDirectCols + c0 + 1u] += m.y;
            g_Dense[(r0 + 1u) * k_GalDirectCols + c0] += m.z;
            g_Dense[(r0 + 1u) * k_GalDirectCols + c0 + 1u] += m.w;
        }
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint k = 0u; k < k_GalDirectN; ++k)
    {
        if (lane == 0u)
        {
            uint best = k;
            float bestAbs = abs(g_Dense[k * k_GalDirectCols + k]);

            for (uint i = k + 1u; i < k_GalDirectN; ++i)
            {
                const float v = abs(g_Dense[i * k_GalDirectCols + k]);

                if (v > bestAbs)
                {
                    bestAbs = v;
                    best = i;
                }
            }

            g_Pivot = best;
        }

        GroupMemoryBarrierWithGroupSync();
        const uint pivot = g_Pivot;

        if (pivot != k)
        {
            for (uint j = lane; j < k_GalDirectCols; j += k_GalDirectThreads)
            {
                const float t = g_Dense[k * k_GalDirectCols + j];
                g_Dense[k * k_GalDirectCols + j] = g_Dense[pivot * k_GalDirectCols + j];
                g_Dense[pivot * k_GalDirectCols + j] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
        const float diag = g_Dense[k * k_GalDirectCols + k];
        const float invDiag = (abs(diag) > k_TinyEps) ? 1.0f / diag : 0.0f;
        GroupMemoryBarrierWithGroupSync();

        for (uint j = lane; j < k_GalDirectCols; j += k_GalDirectThreads)
        {
            g_Dense[k * k_GalDirectCols + j] *= invDiag;
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint e = lane; e < k_GalDirectN * k_GalDirectCols; e += k_GalDirectThreads)
        {
            const uint i = e / k_GalDirectCols;
            const uint j = e % k_GalDirectCols;

            if (i != k && j != k)
            {
                g_Dense[e] -= g_Dense[i * k_GalDirectCols + k] * g_Dense[k * k_GalDirectCols + j];
            }
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint i = lane; i < k_GalDirectN; i += k_GalDirectThreads)
        {
            if (i != k)
            {
                g_Dense[i * k_GalDirectCols + k] = 0.0f;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint cell = lane; cell < k_GalDirectCells; cell += k_GalDirectThreads)
    {
        const float2 x = float2(g_Dense[(2u * cell) * k_GalDirectCols + k_GalDirectN],
                                g_Dense[(2u * cell + 1u) * k_GalDirectCols + k_GalDirectN]);
        const float3 v = (CellCoeffIn[cell].x > 0.0f) ? FromFrame(CellPosIn[cell].xyz, x) : float3(0.0f, 0.0f, 0.0f);
        MgX[cell] = float4(v, 0.0f);
    }
}