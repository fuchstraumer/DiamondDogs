module ContinuumFlat;
import LodestoneAttributes;

// Flat-grid thin-viscous-sheet continuum L0 (G0i port).
// Velocity solve: England and McKenzie (1982) staggered strain-rate operator solved via
// accelerated pseudo-transient iteration (FastIceFlo; Sandip, Raess, and Morlighem, GMD 17, 899, 2024).
// Advection: direction-split conservative MUSCL (MC limiter) + THINC (Xiao et al. 2005) at coast cells.
// Lower-crustal channel flow: Clark and Royden (2000) explicit conservative diffusion.

struct ContinuumUniforms
{
    uint Width;
    uint Height;
    float DxKm;
    float DtMy;

    float T0Km;
    float EpsKm;
    float SeaKm;
    float ExWKm;

    float StallKm;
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
    float PlumeRampLoKm;
    float PlumeRampWidthKm;
    uint PlumeCount;

    uint Flags;
    float TraitLog2Span;
    uint _Pad1;
    uint _Pad2;

    // Each plume: xy = (x_km, y_km), z = inv_two_sigma_sq, w = unused (passed via push constants)
    float4 Plumes[4];
};

static const uint k_FlagStaggeredAdvect = 1u;
static const uint k_FlagPhysicalGpe = 2u;
static const uint k_FlagNoStall = 4u;

// Persistent state & drive buffers
RWStructuredBuffer<float> ThicknessRW;
StructuredBuffer<float> ThicknessIn;

RWStructuredBuffer<float> VolcRW;
StructuredBuffer<float> VolcIn;

RWStructuredBuffer<float> TraitRW;
StructuredBuffer<float> TraitIn;

RWStructuredBuffer<float> EdotRW;
StructuredBuffer<float> EdotIn;

StructuredBuffer<float> DriveXIn;
StructuredBuffer<float> DriveYIn;

// Staggered face velocities and PT momentum
RWStructuredBuffer<float> VelURW;
StructuredBuffer<float> VelUIn;

RWStructuredBuffer<float> VelVRW;
StructuredBuffer<float> VelVIn;

RWStructuredBuffer<float> PtDuRW;
RWStructuredBuffer<float> PtDvRW;

// Solve coefficient and stress scratch buffers
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> CellCoeffOut;
StructuredBuffer<float4> CellCoeffIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> CellForceOut;
StructuredBuffer<float2> CellForceIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> CornerCcOut;
StructuredBuffer<float> CornerCcIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> FaceDataUOut;
StructuredBuffer<float4> FaceDataUIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float4> FaceDataVOut;
StructuredBuffer<float4> FaceDataVIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> TauNormalOut;
StructuredBuffer<float2> TauNormalIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> TauShearOut;
StructuredBuffer<float> TauShearIn;

// Reduction buffers for residual and RHS norms
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> PartialNormOut;
StructuredBuffer<float> PartialNormIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> NormResultOut;

// Post-solve cell velocity, strain smoothing, advection, and channel flow buffers
[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float2> CellVelOut;
StructuredBuffer<float2> CellVelIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> SmoothOut;
StructuredBuffer<float> SmoothIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> CourantXOut;
StructuredBuffer<float> CourantXIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> CourantYOut;
StructuredBuffer<float> CourantYIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> FluxOut;
StructuredBuffer<float> FluxIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ScaleOut;
StructuredBuffer<float> ScaleIn;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> ThicknessOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> VolcOut;

[ls_resource_tags("Access:WriteOnly")]
RWStructuredBuffer<float> TraitOut;

ConstantBuffer<ContinuumUniforms> Uniforms;

static const float k_SmallEps = 1e-9f;
static const float k_TinyEps = 1e-30f;
static const float k_ThincPhiEps = 1e-6f;
static const float k_TracerFloor = 1e-6f;
static const float k_Log2 = 0.69314718056f;

// =============================================================================
// Helpers
// =============================================================================

internal uint CellIdx(uint i, uint j, uint width)
{
    return j * width + i;
}

internal uint UIdx(uint i, uint j, uint width)
{
    return j * (width + 1u) + i;
}

internal uint VIdx(uint i, uint j, uint width)
{
    return j * width + i;
}

internal uint CornerIdx(uint i, uint j, uint width)
{
    return j * (width + 1u) + i;
}

internal uint IntXIdx(uint i, uint j, uint width)
{
    return j * (width - 1u) + i;
}

internal uint IntYIdx(uint i, uint j, uint width)
{
    return j * width + i;
}

// Prototype heuristic a(T): kept separate so keel-thickness coupling can replace it later.
internal float DriveCoupling(float th, float landMask, float aFloor)
{
    return (th + aFloor) * landMask;
}

// Prototype heuristic s(T): kept separate so thick-crust stall can change later.
internal float DriveStall(float excessKm, float stallKm)
{
    const float ratio = excessKm / stallKm;
    return 1.0f / (1.0f + ratio * ratio);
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

internal float LogCosh(float z)
{
    const float az = abs(z);
    return az + log(1.0f + exp(-2.0f * az)) - k_Log2;
}

internal float ThincFluxOut(float tLo, float tC, float tHi, float cAbs, float beta, bool highFace)
{
    const float tMin = min(tLo, tHi);
    const float tMax = max(tLo, tHi);
    const float span = tMax - tMin;
    const float phi = clamp((tC - tMin) / max(span, 1e-12f), k_ThincPhiEps, 1.0f - k_ThincPhiEps);
    const float g = (tHi >= tLo) ? 1.0f : -1.0f;

    const float a = exp(beta * (1.0f + g - 2.0f * phi) / g);
    const float b = exp(beta * (1.0f - g - 2.0f * phi) / g);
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

    return tMin * cAbs + span * 0.5f * (cAbs + (g / beta) * logDiff);
}

internal float Smoothstep01(float x)
{
    const float t = clamp(x, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

internal float ChannelThicknessCube(float thicknessKm)
{
    const float ratio = clamp((thicknessKm - Uniforms.ChannelOnsetKm) / Uniforms.ChannelHMaxKm, 0.0f, 1.0f);
    return ratio * ratio * ratio;
}

internal float ChannelReceiverWeight(float thicknessKm)
{
    const float span = Uniforms.ChannelRecvHiKm - Uniforms.ChannelRecvLoKm;
    return Smoothstep01((thicknessKm - Uniforms.ChannelRecvLoKm) / span);
}

// =============================================================================
// 1. Velocity Solve Preparation
// =============================================================================

[shader("compute")]
[numthreads(16, 16, 1)]
void PrepareSolveCellsCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, Uniforms.Width);
    const float thickness = ThicknessIn[idx];
    const float edot = EdotIn[idx];
    const float landMask = (thickness > Uniforms.EpsKm) ? 1.0f : 0.0f;
    const float th = clamp(thickness / Uniforms.T0Km, 0.0f, 1.0f);
    const float ex = max(thickness - Uniforms.T0Km, 0.0f);

    const float a = DriveCoupling(th, landMask, Uniforms.AFloor);
    const bool noStall = (Uniforms.Flags & k_FlagNoStall) != 0u;
    const float s = noStall ? 1.0f : DriveStall(ex, Uniforms.StallKm);

    const float lcSq = Uniforms.LcKm * Uniforms.LcKm;
    const float lminSq = Uniforms.LminKm * Uniforms.LminKm;
    const float traitVal = clamp(TraitIn[idx] / max(thickness, k_TracerFloor), -1.0f, 1.0f);
    const float viscScale = exp2(Uniforms.TraitLog2Span * traitVal);
    const float cRaw = lcSq * viscScale * (th * th * th)
        / (1.0f + ex / Uniforms.ExWKm)
        / (1.0f + edot / Uniforms.EdotYPerMy);
    const float viscosity = max(cRaw, lminSq) * landMask;
    const bool usePhysGpe = (Uniforms.Flags & k_FlagPhysicalGpe) != 0u;
    const float tEq = Uniforms.T0Km;
    const float gpe = usePhysGpe
        ? max(thickness * thickness - tEq * tEq, 0.0f)
        : (ex * ex);

    CellCoeffOut[idx] = float4(landMask, a, viscosity, gpe);
    CellForceOut[idx] = float2(a * DriveXIn[idx] * s, a * DriveYIn[idx] * s);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void PrepareSolveCornersCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x > width || tid.y > height)
    {
        return;
    }

    const uint cidx = CornerIdx(tid.x, tid.y, width);

    if (tid.x == 0u || tid.x == width || tid.y == 0u || tid.y == height)
    {
        CornerCcOut[cidx] = 0.0f;
        return;
    }

    const float4 c00 = CellCoeffIn[CellIdx(tid.x - 1u, tid.y - 1u, width)];
    const float4 c10 = CellCoeffIn[CellIdx(tid.x, tid.y - 1u, width)];
    const float4 c01 = CellCoeffIn[CellIdx(tid.x - 1u, tid.y, width)];
    const float4 c11 = CellCoeffIn[CellIdx(tid.x, tid.y, width)];

    const bool uact0 = (c00.x + c10.x) > 0.0f;
    const bool uact1 = (c01.x + c11.x) > 0.0f;
    const bool vact0 = (c00.x + c01.x) > 0.0f;
    const bool vact1 = (c10.x + c11.x) > 0.0f;

    const float cc = 0.25f * (c00.z + c10.z + c01.z + c11.z);
    const bool ok = uact0 && uact1 && vact0 && vact1 && (cc > 0.0f);
    CornerCcOut[cidx] = ok ? cc : 0.0f;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void PrepareSolveFacesCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;
    const float dx = Uniforms.DxKm;
    const float invDx = 1.0f / dx;
    const float invDxSq = invDx * invDx;

    if (tid.x <= width && tid.y < height)
    {
        const uint uidx = UIdx(tid.x, tid.y, width);
        float4 leftCoeff = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float4 rightCoeff = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float fxLeft = 0.0f;
        float fxRight = 0.0f;

        if (tid.x > 0u)
        {
            const uint leftIdx = CellIdx(tid.x - 1u, tid.y, width);
            leftCoeff = CellCoeffIn[leftIdx];
            fxLeft = CellForceIn[leftIdx].x;
        }

        if (tid.x < width)
        {
            const uint rightIdx = CellIdx(tid.x, tid.y, width);
            rightCoeff = CellCoeffIn[rightIdx];
            fxRight = CellForceIn[rightIdx].x;
        }

        const float mSum = leftCoeff.x + rightCoeff.x;
        const bool active = mSum > 0.0f;
        const float aU = 0.5f * (leftCoeff.y + rightCoeff.y);
        const float rU = active
            ? (0.5f * (fxLeft + fxRight) - Uniforms.KgOverA0 * 0.5f * mSum * (rightCoeff.w - leftCoeff.w) * invDx)
            : 0.0f;

        const float ccUp = CornerCcIn[CornerIdx(tid.x, tid.y, width)];
        const float ccDn = CornerCcIn[CornerIdx(tid.x, tid.y + 1u, width)];
        const float diagU = (4.0f * (leftCoeff.z + rightCoeff.z) + ccUp + ccDn) * invDxSq + aU;
        const float dtauU = active ? (Uniforms.PtCfl / max(diagU, k_TinyEps)) : 0.0f;

        FaceDataUOut[uidx] = float4(aU, rU, dtauU, active ? 1.0f : 0.0f);
        PtDuRW[uidx] = 0.0f;

        if (!active)
        {
            VelURW[uidx] = 0.0f;
        }
    }

    if (tid.x < width && tid.y <= height)
    {
        const uint vidx = VIdx(tid.x, tid.y, width);
        float4 upCoeff = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float4 dnCoeff = float4(0.0f, 0.0f, 0.0f, 0.0f);
        float fyUp = 0.0f;
        float fyDn = 0.0f;

        if (tid.y > 0u)
        {
            const uint upIdx = CellIdx(tid.x, tid.y - 1u, width);
            upCoeff = CellCoeffIn[upIdx];
            fyUp = CellForceIn[upIdx].y;
        }

        if (tid.y < height)
        {
            const uint dnIdx = CellIdx(tid.x, tid.y, width);
            dnCoeff = CellCoeffIn[dnIdx];
            fyDn = CellForceIn[dnIdx].y;
        }

        const float mSum = upCoeff.x + dnCoeff.x;
        const bool active = mSum > 0.0f;
        const float aV = 0.5f * (upCoeff.y + dnCoeff.y);
        const float rV = active
            ? (0.5f * (fyUp + fyDn) - Uniforms.KgOverA0 * 0.5f * mSum * (dnCoeff.w - upCoeff.w) * invDx)
            : 0.0f;

        const float ccLeft = CornerCcIn[CornerIdx(tid.x, tid.y, width)];
        const float ccRight = CornerCcIn[CornerIdx(tid.x + 1u, tid.y, width)];
        const float diagV = (4.0f * (upCoeff.z + dnCoeff.z) + ccLeft + ccRight) * invDxSq + aV;
        const float dtauV = active ? (Uniforms.PtCfl / max(diagV, k_TinyEps)) : 0.0f;

        FaceDataVOut[vidx] = float4(aV, rV, dtauV, active ? 1.0f : 0.0f);
        PtDvRW[vidx] = 0.0f;

        if (!active)
        {
            VelVRW[vidx] = 0.0f;
        }
    }
}

// =============================================================================
// 2. Accelerated Pseudo-Transient Velocity Solve
// =============================================================================

[shader("compute")]
[numthreads(16, 16, 1)]
void PtStressCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;
    const float invDx = 1.0f / Uniforms.DxKm;

    if (tid.x < width && tid.y < height)
    {
        const uint idx = CellIdx(tid.x, tid.y, width);
        const float viscosity = CellCoeffIn[idx].z;

        if (viscosity > 0.0f)
        {
            const float ux = (VelUIn[UIdx(tid.x + 1u, tid.y, width)] - VelUIn[UIdx(tid.x, tid.y, width)]) * invDx;
            const float vy = (VelVIn[VIdx(tid.x, tid.y + 1u, width)] - VelVIn[VIdx(tid.x, tid.y, width)]) * invDx;
            const float tauXX = 2.0f * viscosity * (2.0f * ux + vy);
            const float tauYY = 2.0f * viscosity * (ux + 2.0f * vy);
            TauNormalOut[idx] = float2(tauXX, tauYY);
        }
        else
        {
            TauNormalOut[idx] = float2(0.0f, 0.0f);
        }
    }

    if (tid.x <= width && tid.y <= height)
    {
        const uint cidx = CornerIdx(tid.x, tid.y, width);
        const float cc = CornerCcIn[cidx];

        if (cc > 0.0f)
        {
            const float uy = (VelUIn[UIdx(tid.x, tid.y, width)] - VelUIn[UIdx(tid.x, tid.y - 1u, width)]) * invDx;
            const float vx = (VelVIn[VIdx(tid.x, tid.y, width)] - VelVIn[VIdx(tid.x - 1u, tid.y, width)]) * invDx;
            TauShearOut[cidx] = cc * (uy + vx);
        }
        else
        {
            TauShearOut[cidx] = 0.0f;
        }
    }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void PtUpdateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;
    const float invDx = 1.0f / Uniforms.DxKm;
    const float damp = Uniforms.PtDamp;

    if (tid.x <= width && tid.y < height)
    {
        const uint uidx = UIdx(tid.x, tid.y, width);
        const float4 fd = FaceDataUIn[uidx];

        if (fd.w > 0.0f)
        {
            const float txxLeft = (tid.x > 0u) ? TauNormalIn[CellIdx(tid.x - 1u, tid.y, width)].x : 0.0f;
            const float txxRight = (tid.x < width) ? TauNormalIn[CellIdx(tid.x, tid.y, width)].x : 0.0f;
            const float txyUp = TauShearIn[CornerIdx(tid.x, tid.y, width)];
            const float txyDn = TauShearIn[CornerIdx(tid.x, tid.y + 1u, width)];

            const float uVal = VelURW[uidx];
            const float resU = (txxRight - txxLeft) * invDx + (txyDn - txyUp) * invDx - fd.x * uVal + fd.y;
            const float du = damp * PtDuRW[uidx] + resU;
            PtDuRW[uidx] = du;
            VelURW[uidx] = uVal + fd.z * du;
        }
    }

    if (tid.x < width && tid.y <= height)
    {
        const uint vidx = VIdx(tid.x, tid.y, width);
        const float4 fd = FaceDataVIn[vidx];

        if (fd.w > 0.0f)
        {
            const float tyyUp = (tid.y > 0u) ? TauNormalIn[CellIdx(tid.x, tid.y - 1u, width)].y : 0.0f;
            const float tyyDn = (tid.y < height) ? TauNormalIn[CellIdx(tid.x, tid.y, width)].y : 0.0f;
            const float txyLeft = TauShearIn[CornerIdx(tid.x, tid.y, width)];
            const float txyRight = TauShearIn[CornerIdx(tid.x + 1u, tid.y, width)];

            const float vVal = VelVRW[vidx];
            const float resV = (tyyDn - tyyUp) * invDx + (txyRight - txyLeft) * invDx - fd.x * vVal + fd.y;
            const float dv = damp * PtDvRW[vidx] + resV;
            PtDvRW[vidx] = dv;
            VelVRW[vidx] = vVal + fd.z * dv;
        }
    }
}

groupshared float s_ReduceSum[256];

[shader("compute")]
[numthreads(256, 1, 1)]
void PtResidualNormCS(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;
    const uint totalFaces = (width + 1u) * (height + 1u);
    const float invDx = 1.0f / Uniforms.DxKm;
    const uint flat = tid.x;

    float sumSq = 0.0f;

    if (flat < totalFaces)
    {
        const uint i = flat % (width + 1u);
        const uint j = flat / (width + 1u);

        if (j < height)
        {
            const uint uidx = UIdx(i, j, width);
            const float4 fd = FaceDataUIn[uidx];

            if (fd.w > 0.0f)
            {
                const float txxLeft = (i > 0u) ? TauNormalIn[CellIdx(i - 1u, j, width)].x : 0.0f;
                const float txxRight = (i < width) ? TauNormalIn[CellIdx(i, j, width)].x : 0.0f;
                const float txyUp = TauShearIn[CornerIdx(i, j, width)];
                const float txyDn = TauShearIn[CornerIdx(i, j + 1u, width)];
                const float uVal = VelUIn[uidx];
                const float resU = (txxRight - txxLeft) * invDx + (txyDn - txyUp) * invDx - fd.x * uVal + fd.y;
                sumSq += resU * resU;
            }
        }

        if (i < width)
        {
            const uint vidx = VIdx(i, j, width);
            const float4 fd = FaceDataVIn[vidx];

            if (fd.w > 0.0f)
            {
                const float tyyUp = (j > 0u) ? TauNormalIn[CellIdx(i, j - 1u, width)].y : 0.0f;
                const float tyyDn = (j < height) ? TauNormalIn[CellIdx(i, j, width)].y : 0.0f;
                const float txyLeft = TauShearIn[CornerIdx(i, j, width)];
                const float txyRight = TauShearIn[CornerIdx(i + 1u, j, width)];
                const float vVal = VelVIn[vidx];
                const float resV = (tyyDn - tyyUp) * invDx + (txyRight - txyLeft) * invDx - fd.x * vVal + fd.y;
                sumSq += resV * resV;
            }
        }
    }

    s_ReduceSum[groupIndex] = sumSq;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
        {
            s_ReduceSum[groupIndex] += s_ReduceSum[groupIndex + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
    {
        PartialNormOut[gid.x] = s_ReduceSum[0];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void RhsNormCS(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint groupIndex : SV_GroupIndex)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;
    const uint totalFaces = (width + 1u) * (height + 1u);
    const uint flat = tid.x;

    float sumSq = 0.0f;

    if (flat < totalFaces)
    {
        const uint i = flat % (width + 1u);
        const uint j = flat / (width + 1u);

        if (j < height)
        {
            const float4 fd = FaceDataUIn[UIdx(i, j, width)];

            if (fd.w > 0.0f)
            {
                sumSq += fd.y * fd.y;
            }
        }

        if (i < width)
        {
            const float4 fd = FaceDataVIn[VIdx(i, j, width)];

            if (fd.w > 0.0f)
            {
                sumSq += fd.y * fd.y;
            }
        }
    }

    s_ReduceSum[groupIndex] = sumSq;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
        {
            s_ReduceSum[groupIndex] += s_ReduceSum[groupIndex + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
    {
        PartialNormOut[gid.x] = s_ReduceSum[0];
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ReduceNormFinishCS(uint groupIndex : SV_GroupIndex, uniform uint partialCount)
{
    float sum = 0.0f;

    for (uint idx = groupIndex; idx < partialCount; idx += 256u)
    {
        sum += PartialNormIn[idx];
    }

    s_ReduceSum[groupIndex] = sum;
    GroupMemoryBarrierWithGroupSync();

    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (groupIndex < stride)
        {
            s_ReduceSum[groupIndex] += s_ReduceSum[groupIndex + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    if (groupIndex == 0u)
    {
        NormResultOut[0] = s_ReduceSum[0];
    }
}

// =============================================================================
// 3. Cell Velocity, Strain Magnitude, Masked Diffusion, and Face Courant
// =============================================================================

[shader("compute")]
[numthreads(16, 16, 1)]
void CellVelStrainCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float landMask = CellCoeffIn[idx].x;
    const float invDx = 1.0f / Uniforms.DxKm;

    if (landMask <= 0.0f)
    {
        CellVelOut[idx] = float2(DriveXIn[idx], DriveYIn[idx]);
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float uLeft = VelUIn[UIdx(tid.x, tid.y, width)];
    const float uRight = VelUIn[UIdx(tid.x + 1u, tid.y, width)];
    const float vUp = VelVIn[VIdx(tid.x, tid.y, width)];
    const float vDn = VelVIn[VIdx(tid.x, tid.y + 1u, width)];

    CellVelOut[idx] = float2(0.5f * (uLeft + uRight), 0.5f * (vUp + vDn));

    const float exx = (uRight - uLeft) * invDx;
    const float eyy = (vDn - vUp) * invDx;

    float exySum = 0.0f;
    float cornerCount = 0.0f;

    for (uint dy = 0u; dy <= 1u; ++dy)
    {
        for (uint dxCorner = 0u; dxCorner <= 1u; ++dxCorner)
        {
            const uint ci = tid.x + dxCorner;
            const uint cj = tid.y + dy;

            if (CornerCcIn[CornerIdx(ci, cj, width)] > 0.0f)
            {
                const float uy = (VelUIn[UIdx(ci, cj, width)] - VelUIn[UIdx(ci, cj - 1u, width)]) * invDx;
                const float vx = (VelVIn[VIdx(ci, cj, width)] - VelVIn[VIdx(ci - 1u, cj, width)]) * invDx;
                exySum += 0.5f * (uy + vx);
                cornerCount += 1.0f;
            }
        }
    }

    const float exy = exySum / max(cornerCount, 1.0f);
    SmoothOut[idx] = sqrt(exx * exx + eyy * eyy + 2.0f * exy * exy);
}

[shader("compute")]
[numthreads(16, 16, 1)]
void SmoothEdotCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);

    if (CellCoeffIn[idx].x <= 0.0f)
    {
        SmoothOut[idx] = 0.0f;
        return;
    }

    const float center = SmoothIn[idx];
    float diffSum = 0.0f;

    if (tid.x > 0u)
    {
        const uint nb = CellIdx(tid.x - 1u, tid.y, width);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            diffSum += SmoothIn[nb] - center;
        }
    }

    if (tid.x + 1u < width)
    {
        const uint nb = CellIdx(tid.x + 1u, tid.y, width);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            diffSum += SmoothIn[nb] - center;
        }
    }

    if (tid.y > 0u)
    {
        const uint nb = CellIdx(tid.x, tid.y - 1u, width);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            diffSum += SmoothIn[nb] - center;
        }
    }

    if (tid.y + 1u < height)
    {
        const uint nb = CellIdx(tid.x, tid.y + 1u, width);

        if (CellCoeffIn[nb].x > 0.0f)
        {
            diffSum += SmoothIn[nb] - center;
        }
    }

    SmoothOut[idx] = center + Uniforms.SmoothK * diffSum;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void UpdateEdotCourantCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float w = Uniforms.EdotDecayW;
    EdotRW[idx] = w * EdotRW[idx] + (1.0f - w) * SmoothIn[idx];

    const float dtOverDx = Uniforms.DtMy / Uniforms.DxKm;
    const bool useStaggered = (Uniforms.Flags & k_FlagStaggeredAdvect) != 0u;

    if (tid.x + 1u < width)
    {
        float uFace = 0.0f;

        if (useStaggered)
        {
            const uint uidx = UIdx(tid.x + 1u, tid.y, width);
            const bool active = FaceDataUIn[uidx].w > 0.0f;
            uFace = active
                ? VelUIn[uidx]
                : 0.5f * (DriveXIn[idx] + DriveXIn[CellIdx(tid.x + 1u, tid.y, width)]);
        }
        else
        {
            const float2 vel = CellVelIn[idx];
            const float2 velRight = CellVelIn[CellIdx(tid.x + 1u, tid.y, width)];
            uFace = 0.5f * (vel.x + velRight.x);
        }

        CourantXOut[IntXIdx(tid.x, tid.y, width)] = uFace * dtOverDx;
    }

    if (tid.y + 1u < height)
    {
        float vFace = 0.0f;

        if (useStaggered)
        {
            const uint vidx = VIdx(tid.x, tid.y + 1u, width);
            const bool active = FaceDataVIn[vidx].w > 0.0f;
            vFace = active
                ? VelVIn[vidx]
                : 0.5f * (DriveYIn[idx] + DriveYIn[CellIdx(tid.x, tid.y + 1u, width)]);
        }
        else
        {
            const float2 vel = CellVelIn[idx];
            const float2 velDown = CellVelIn[CellIdx(tid.x, tid.y + 1u, width)];
            vFace = 0.5f * (vel.y + velDown.y);
        }

        CourantYOut[IntYIdx(tid.x, tid.y, width)] = vFace * dtOverDx;
    }
}

// =============================================================================
// 4. Direction-Split Conservative Advection (MC + THINC at Coast Cells)
// =============================================================================

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectXFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x + 1u >= width || tid.y >= height)
    {
        return;
    }

    const uint fidx = IntXIdx(tid.x, tid.y, width);
    const float c = CourantXIn[fidx];
    const uint iL = tid.x;
    const uint iR = tid.x + 1u;

    const float tLL = ThicknessIn[CellIdx((iL > 0u) ? (iL - 1u) : 0u, tid.y, width)];
    const float tL = ThicknessIn[CellIdx(iL, tid.y, width)];
    const float tR = ThicknessIn[CellIdx(iR, tid.y, width)];
    const float tRR = ThicknessIn[CellIdx((iR + 1u < width) ? (iR + 1u) : (width - 1u), tid.y, width)];

    float fx = 0.0f;

    if (c >= 0.0f)
    {
        const float slope = LimiterMC(tL - tLL, tR - tL);
        fx = c * (tL + 0.5f * (1.0f - c) * slope);
        const bool monotone = (tR - tL) * (tL - tLL) > 0.0f;
        const float tMin = min(tLL, tR);

        if (monotone && tMin < Uniforms.ThincSeaKm)
        {
            fx = ThincFluxOut(tLL, tL, tR, c, Uniforms.ThincBeta, true);
        }
    }
    else
    {
        const float cAbs = -c;
        const float slope = LimiterMC(tR - tL, tRR - tR);
        fx = c * (tR - 0.5f * (1.0f - cAbs) * slope);
        const bool monotone = (tRR - tR) * (tR - tL) > 0.0f;
        const float tMin = min(tL, tRR);

        if (monotone && tMin < Uniforms.ThincSeaKm)
        {
            fx = -ThincFluxOut(tL, tR, tRR, cAbs, Uniforms.ThincBeta, false);
        }
    }

    FluxOut[fidx] = fx;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectXScaleCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    float outflow = 0.0f;

    if (tid.x > 0u)
    {
        outflow += max(-FluxIn[IntXIdx(tid.x - 1u, tid.y, width)], 0.0f);
    }

    if (tid.x + 1u < width)
    {
        outflow += max(FluxIn[IntXIdx(tid.x, tid.y, width)], 0.0f);
    }

    ScaleOut[idx] = min(1.0f, ThicknessIn[idx] / max(outflow, k_SmallEps));
}

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectXApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float tC = ThicknessIn[idx];
    const float vC = VolcIn[idx];
    const float trC = TraitIn[idx];
    const float rC = ScaleIn[idx];
    const float invTC = 1.0f / max(tC, k_TracerFloor);
    const float frC = vC * invTC;
    const float trFrC = trC * invTC;

    float dT = 0.0f;
    float dV = 0.0f;
    float dTr = 0.0f;

    if (tid.x > 0u)
    {
        const uint leftIdx = CellIdx(tid.x - 1u, tid.y, width);
        const float raw = FluxIn[IntXIdx(tid.x - 1u, tid.y, width)];
        const float scaled = raw * ((raw >= 0.0f) ? ScaleIn[leftIdx] : rC);
        const float invTL = 1.0f / max(ThicknessIn[leftIdx], k_TracerFloor);
        const float frUp = (scaled >= 0.0f) ? (VolcIn[leftIdx] * invTL) : frC;
        const float trUp = (scaled >= 0.0f) ? (TraitIn[leftIdx] * invTL) : trFrC;
        dT += scaled;
        dV += scaled * frUp;
        dTr += scaled * trUp;
    }

    if (tid.x + 1u < width)
    {
        const uint rightIdx = CellIdx(tid.x + 1u, tid.y, width);
        const float raw = FluxIn[IntXIdx(tid.x, tid.y, width)];
        const float scaled = raw * ((raw >= 0.0f) ? rC : ScaleIn[rightIdx]);
        const float invTR = 1.0f / max(ThicknessIn[rightIdx], k_TracerFloor);
        const float frUp = (scaled >= 0.0f) ? frC : (VolcIn[rightIdx] * invTR);
        const float trUp = (scaled >= 0.0f) ? trFrC : (TraitIn[rightIdx] * invTR);
        dT -= scaled;
        dV -= scaled * frUp;
        dTr -= scaled * trUp;
    }

    ThicknessOut[idx] = tC + dT;
    VolcOut[idx] = vC + dV;
    TraitOut[idx] = trC + dTr;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectYFluxCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y + 1u >= height)
    {
        return;
    }

    const uint fidx = IntYIdx(tid.x, tid.y, width);
    const float c = CourantYIn[fidx];
    const uint jU = tid.y;
    const uint jD = tid.y + 1u;

    const float tUU = ThicknessIn[CellIdx(tid.x, (jU > 0u) ? (jU - 1u) : 0u, width)];
    const float tU = ThicknessIn[CellIdx(tid.x, jU, width)];
    const float tD = ThicknessIn[CellIdx(tid.x, jD, width)];
    const float tDD = ThicknessIn[CellIdx(tid.x, (jD + 1u < height) ? (jD + 1u) : (height - 1u), width)];

    float fy = 0.0f;

    if (c >= 0.0f)
    {
        const float slope = LimiterMC(tU - tUU, tD - tU);
        fy = c * (tU + 0.5f * (1.0f - c) * slope);
        const bool monotone = (tD - tU) * (tU - tUU) > 0.0f;
        const float tMin = min(tUU, tD);

        if (monotone && tMin < Uniforms.ThincSeaKm)
        {
            fy = ThincFluxOut(tUU, tU, tD, c, Uniforms.ThincBeta, true);
        }
    }
    else
    {
        const float cAbs = -c;
        const float slope = LimiterMC(tD - tU, tDD - tD);
        fy = c * (tD - 0.5f * (1.0f - cAbs) * slope);
        const bool monotone = (tDD - tD) * (tD - tU) > 0.0f;
        const float tMin = min(tU, tDD);

        if (monotone && tMin < Uniforms.ThincSeaKm)
        {
            fy = -ThincFluxOut(tU, tD, tDD, cAbs, Uniforms.ThincBeta, false);
        }
    }

    FluxOut[fidx] = fy;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectYScaleCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    float outflow = 0.0f;

    if (tid.y > 0u)
    {
        outflow += max(-FluxIn[IntYIdx(tid.x, tid.y - 1u, width)], 0.0f);
    }

    if (tid.y + 1u < height)
    {
        outflow += max(FluxIn[IntYIdx(tid.x, tid.y, width)], 0.0f);
    }

    ScaleOut[idx] = min(1.0f, ThicknessIn[idx] / max(outflow, k_SmallEps));
}

[shader("compute")]
[numthreads(16, 16, 1)]
void AdvectYApplyCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float tC = ThicknessIn[idx];
    const float vC = VolcIn[idx];
    const float trC = TraitIn[idx];
    const float rC = ScaleIn[idx];
    const float invTC = 1.0f / max(tC, k_TracerFloor);
    const float frC = vC * invTC;
    const float trFrC = trC * invTC;

    float dT = 0.0f;
    float dV = 0.0f;
    float dTr = 0.0f;

    if (tid.y > 0u)
    {
        const uint upIdx = CellIdx(tid.x, tid.y - 1u, width);
        const float raw = FluxIn[IntYIdx(tid.x, tid.y - 1u, width)];
        const float scaled = raw * ((raw >= 0.0f) ? ScaleIn[upIdx] : rC);
        const float invTU = 1.0f / max(ThicknessIn[upIdx], k_TracerFloor);
        const float frUp = (scaled >= 0.0f) ? (VolcIn[upIdx] * invTU) : frC;
        const float trUp = (scaled >= 0.0f) ? (TraitIn[upIdx] * invTU) : trFrC;
        dT += scaled;
        dV += scaled * frUp;
        dTr += scaled * trUp;
    }

    if (tid.y + 1u < height)
    {
        const uint dnIdx = CellIdx(tid.x, tid.y + 1u, width);
        const float raw = FluxIn[IntYIdx(tid.x, tid.y, width)];
        const float scaled = raw * ((raw >= 0.0f) ? rC : ScaleIn[dnIdx]);
        const float invTD = 1.0f / max(ThicknessIn[dnIdx], k_TracerFloor);
        const float frUp = (scaled >= 0.0f) ? frC : (VolcIn[dnIdx] * invTD);
        const float trUp = (scaled >= 0.0f) ? trFrC : (TraitIn[dnIdx] * invTD);
        dT -= scaled;
        dV -= scaled * frUp;
        dTr -= scaled * trUp;
    }

    ThicknessOut[idx] = tC + dT;
    VolcOut[idx] = vC + dV;
    TraitOut[idx] = trC + dTr;
}

// =============================================================================
// 5. Lower-Crustal Channel Flow (Clark and Royden 2000) & Plume Deposit
// =============================================================================

internal float ChannelFaceFlux(float tLo, float tHi)
{
    const float dT = tHi - tLo;
    const float src = (dT < 0.0f) ? ChannelThicknessCube(tLo) : ChannelThicknessCube(tHi);
    const float dst = (dT < 0.0f) ? ChannelReceiverWeight(tHi) : ChannelReceiverWeight(tLo);
    return -Uniforms.ChannelKSub * src * dst * dT;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void ChannelFlowSubstepCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float tC = ThicknessIn[idx];
    const float vC = VolcIn[idx];
    const float trC = TraitIn[idx];
    const float invTC = 1.0f / max(tC, k_TracerFloor);
    const float frC = vC * invTC;
    const float trFrC = trC * invTC;

    float dT = 0.0f;
    float dV = 0.0f;
    float dTr = 0.0f;

    if (tid.x > 0u)
    {
        const uint nb = CellIdx(tid.x - 1u, tid.y, width);
        const float tNb = ThicknessIn[nb];
        const float flux = ChannelFaceFlux(tNb, tC);
        const float invNb = 1.0f / max(tNb, k_TracerFloor);
        const float frUp = (flux >= 0.0f) ? (VolcIn[nb] * invNb) : frC;
        const float trUp = (flux >= 0.0f) ? (TraitIn[nb] * invNb) : trFrC;
        dT += flux;
        dV += flux * frUp;
        dTr += flux * trUp;
    }

    if (tid.x + 1u < width)
    {
        const uint nb = CellIdx(tid.x + 1u, tid.y, width);
        const float tNb = ThicknessIn[nb];
        const float flux = ChannelFaceFlux(tC, tNb);
        const float invNb = 1.0f / max(tNb, k_TracerFloor);
        const float frUp = (flux >= 0.0f) ? frC : (VolcIn[nb] * invNb);
        const float trUp = (flux >= 0.0f) ? trFrC : (TraitIn[nb] * invNb);
        dT -= flux;
        dV -= flux * frUp;
        dTr -= flux * trUp;
    }

    if (tid.y > 0u)
    {
        const uint nb = CellIdx(tid.x, tid.y - 1u, width);
        const float tNb = ThicknessIn[nb];
        const float flux = ChannelFaceFlux(tNb, tC);
        const float invNb = 1.0f / max(tNb, k_TracerFloor);
        const float frUp = (flux >= 0.0f) ? (VolcIn[nb] * invNb) : frC;
        const float trUp = (flux >= 0.0f) ? (TraitIn[nb] * invNb) : trFrC;
        dT += flux;
        dV += flux * frUp;
        dTr += flux * trUp;
    }

    if (tid.y + 1u < height)
    {
        const uint nb = CellIdx(tid.x, tid.y + 1u, width);
        const float tNb = ThicknessIn[nb];
        const float flux = ChannelFaceFlux(tC, tNb);
        const float invNb = 1.0f / max(tNb, k_TracerFloor);
        const float frUp = (flux >= 0.0f) ? frC : (VolcIn[nb] * invNb);
        const float trUp = (flux >= 0.0f) ? trFrC : (TraitIn[nb] * invNb);
        dT -= flux;
        dV -= flux * frUp;
        dTr -= flux * trUp;
    }

    ThicknessOut[idx] = tC + dT;
    VolcOut[idx] = vC + dV;
    TraitOut[idx] = trC + dTr;
}

[shader("compute")]
[numthreads(16, 16, 1)]
void PlumeDepositCS(uint3 tid : SV_DispatchThreadID, uniform float4 plumeWeights)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    if (Uniforms.PlumeCount == 0u)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    const float tVal = ThicknessRW[idx];
    const float ramp = clamp((tVal - Uniforms.PlumeRampLoKm) / Uniforms.PlumeRampWidthKm, 0.0f, 1.0f);

    if (ramp <= 0.0f)
    {
        return;
    }

    const float xKm = (float(tid.x) + 0.5f) * Uniforms.DxKm;
    const float yKm = (float(tid.y) + 0.5f) * Uniforms.DxKm;
    const float weights[4] = { plumeWeights.x, plumeWeights.y, plumeWeights.z, plumeWeights.w };
    float add = 0.0f;

    for (uint p = 0u; p < Uniforms.PlumeCount; ++p)
    {
        const float weight = weights[p];

        if (weight > 0.0f)
        {
            const float4 pl = Uniforms.Plumes[p];
            const float dxP = xKm - pl.x;
            const float dyP = yKm - pl.y;
            const float r2 = dxP * dxP + dyP * dyP;
            add += weight * exp(-r2 * pl.z) * ramp;
        }
    }

    if (add > 0.0f)
    {
        ThicknessRW[idx] = tVal + add;
        VolcRW[idx] += add;
    }
}

[shader("compute")]
[numthreads(16, 16, 1)]
void CopyStateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint width = Uniforms.Width;
    const uint height = Uniforms.Height;

    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIdx(tid.x, tid.y, width);
    ThicknessOut[idx] = ThicknessIn[idx];
    VolcOut[idx] = VolcIn[idx];
    TraitOut[idx] = TraitIn[idx];
}
