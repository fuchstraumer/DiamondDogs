implementing ContinuumSphere;
__include Sphere.Bindings;

// =============================================================================
// Helpers
// =============================================================================

internal float3 ProjectTangent(float3 v, float3 n)
{
    return v - dot(v, n) * n;
}

// The bit of a cell in LandBits
internal bool HasLandBit(uint word, uint cell)
{
    return ((word >> (cell & 31u)) & 1u) != 0u;
}

internal bool IsLand(uint cell)
{
    return HasLandBit(LandBitsIn[cell >> 5u], cell);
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

internal bool LandSelf(uint landBits)
{
    return (landBits & 1u) != 0u;
}

internal bool LandNbr(uint landBits, uint k)
{
    return (landBits & (2u << k)) != 0u;
}

internal uint OtherCell(uint2 edgeCells, uint cellIdx)
{
    return (edgeCells.x == cellIdx) ? edgeCells.y : edgeCells.x;
}

static const float k_OceanBlendKm = 20.0f;
// OceanState.y is the trench depth on sea floor and a flag on land, below zero so that land that thins has no trench.
static const float k_ForearcFlag = -1.0f;
static const float k_ArcNoDistKm = 1.0e9f;
// Half-width of the coast range, as a share of its distance from the trench, and at least this many cells
static const float k_ScrapeWidthShare = 0.33f;
static const float k_ScrapeLeastCells = 0.6f;
// Share of its greatest height over which the coast range stops to grow
static const float k_ScrapeFade = 0.25f;

// Evaluates effective volcanic arc strength from propagated (seedStrength, marginDistKm, localPeakKm, km^2 of mud per My and
// length of trench).
// The slab geometry shapes the propagated subduction signal into a Gaussian band centered at the
// ocean-age-driven localPeakKm = slabDepthKm / tan(localDipRad) with half-width ArcBandWidthKm.
internal float EvaluateArcStrength(float4 arcState)
{
    if (arcState.y >= k_ArcNoDistKm * 0.5f || arcState.x <= 0.0f || arcState.z <= 0.0f)
    {
        return 0.0f;
    }

    const float delta = (arcState.y - arcState.z) / Uniforms.ArcBandWidthKm;
    const float band = exp(-0.5f * delta * delta);
    // 0.5x amplitude calibration keeps the scale of --arc-rate and of the marker thresholds.
    return 0.5f * arcState.x * band;
}

// Arc strength at a cell with separate volcanoes in it: as much as makes their lava.
internal float ArcStrengthAt(uint cell)
{
    const float even = EvaluateArcStrength(ArcIn[cell]);

    if (Uniforms.ArcGroups <= 0.0f)
    {
        return even;
    }

    return lerp(even, VolcanoLavaIn[cell].x / Uniforms.ArcDepositRate, Uniforms.ArcGroups);
}

internal float MaficExcess(float maficKm, float tVal)
{
    return (tVal > k_TracerFloor) ? (saturate(maficKm / tVal) - Uniforms.MeanMaficShare) : 0.0f;
}

internal float EclogiteKm(float maficKm, float tVal)
{
    return saturate(maficKm / max(tVal, k_TracerFloor)) * max(tVal - Uniforms.EclogiteDepthKm, 0.0f);
}

// How much lower a column of dense rock floats than average crust (km); light rock floats higher.
internal float RockSinkKm(float maficKm, float tVal)
{
    const float extra = (Uniforms.RockDensitySpan * MaficExcess(maficKm, tVal) * tVal) + (Uniforms.EclogiteDensitySpan * EclogiteKm(maficKm, tVal));
    return (1.0f - Uniforms.CrustBuoyancy) * extra;
}

// Crust that an arc adds, at most 0.35 km/My. It tapers to zero at 78 km of thickness.
internal float ArcGrowthKmPerMy(float arcStrength, float thickKm)
{
    return min(Uniforms.ArcDepositRate * arcStrength * saturate((78.0f - thickKm) / 42.0f), 0.35f);
}

// The lava of separate volcanoes has the taper already, and no upper limit: they are small places with much lava.
internal float ArcGrowthAt(uint cell, float thickKm)
{
    const float even = ArcGrowthKmPerMy(EvaluateArcStrength(ArcIn[cell]), thickKm);
    return (Uniforms.ArcGroups > 0.0f) ? lerp(even, VolcanoLavaIn[cell].x, Uniforms.ArcGroups) : even;
}

// Mud scraped off the sinking plate (km/My). It sticks where the plate passes the foot of crust of normal thickness, between the
// trench and the volcanoes. Its weight slides back down the plate, so it stops at the height that the friction of the plate holds up:
// friction / (crust density * gravity * sine of the dip).
internal float ScrapeGrowthAt(uint cell, float thickKm)
{
    const float4 arcState = ArcIn[cell];

    if (Uniforms.TrenchScrape <= 0.0f || arcState.y >= k_ArcNoDistKm * 0.5f || arcState.w <= 0.0f || arcState.z <= 0.0f)
    {
        return 0.0f;
    }

    const float footKm = arcState.z * (Uniforms.T0Km / Uniforms.ArcSlabDepthKm);
    const float widthKm = max(k_ScrapeWidthShare * footKm, k_ScrapeLeastCells * Uniforms.DxKm);
    const float delta = (arcState.y - footKm) / widthKm;
    const float perKm = exp(-0.5f * delta * delta) / (widthKm * sqrt(2.0f * k_Pi));
    const float sineOfDip = Uniforms.ArcSlabDepthKm / length(float2(Uniforms.ArcSlabDepthKm, arcState.z));
    const float aboveSeaKm = ((thickKm - Uniforms.T0Km) * Uniforms.CrustBuoyancy) - SeaStateIn[0].x;
    const float room = saturate((1.0f - (aboveSeaKm * sineOfDip / Uniforms.ScrapeStandKm)) / k_ScrapeFade);
    return Uniforms.TrenchScrape * arcState.w * perKm * room;
}

internal bool IsForearc(float oceanStateY)
{
    return oceanStateY < 0.0f;
}

// Unified elevation law (km) shared by Atlas, coastline mask, denudation sink, volcanic height limit, and C++ export.
// Trenches (oceanStateY on T <= 20 km) are subtracted after the 20 km Airy blend so coast-ramp trenches stay visible.
internal float UnifiedElevationKm(float tVal, float oceanElevKm, float oceanStateY, float flexOffsetKm, float dynTopoKm)
{
    const float elevPerT = Uniforms.CrustBuoyancy;
    const float airyElev = (tVal - Uniforms.T0Km) * elevPerT;
    const float seamountElev = oceanElevKm + tVal * elevPerT;
    const float trenchKm = (tVal <= k_OceanBlendKm) ? max(oceanStateY, 0.0f) : 0.0f;
    return lerp(seamountElev, airyElev, smoothstep(0.0f, k_OceanBlendKm, tVal)) - trenchKm + flexOffsetKm + dynTopoKm;
}


