implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 11. Mantle sources: the drive and the crust they deposit
// =============================================================================
//
// Each source is a point, or a great-circle arc of sample points, with 6 float4 records:
//   0: xyz = first sample (unit vector), w = sample count
//   1: xyz = arc axis (unit, normal to the arc), w = angle between samples (rad)
//   2: x = eps = 1 - cos(radius / R), y = upwelling scale (km/My, < 0 for a downwelling), z = swirl scale (km/My),
//      w = 1 / eps
//   3: x = deposit rate at a sample (km/My), y = deposit trait, z = 1 / (2 sigma^2) on the unit sphere, w = map sign
//   4: start, ramp in, end, ramp out (My)
//   5: x = lipFlag (>0 for flat-top super-Gaussian flood basalt written to LipRW),
//      y = swellKm (signed dynamic topography amplitude in km; >0 plume swell, <0 downwelling trough),
//      zw = reserved
// continuum/README.md ("Mantle sources") has the law.

static const uint k_MantleSourceStride = 6u;
// Minimum dynamic-topography half-widths on the unit sphere (Arnould & Coltice 2020):
// 1000 km for point hotspots/LIPs, 1800 km for degree-1/2 mantle upwellings and downwellings.
static const float k_DynamicTopoHotspotMinEps = 0.01228f;
static const float k_DynamicTopoFlowMinEps = 0.03978f;

internal float MantleEnvelope(float4 timing, float timeMy)
{
    const float rampIn = saturate((timeMy - timing.x) / timing.y);
    const float rampOut = saturate((timing.z - timeMy) / timing.w);
    return rampIn * rampOut;
}

internal float3 MantleSample(float3 first, float3 axis, float angle)
{
    float sinA;
    float cosA;
    sincos(angle, sinA, cosA);
    return first * cosA + cross(axis, first) * sinA;
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MantleDriveCS(uint3 tid : SV_DispatchThreadID, uniform float timeMy, uniform float driveAlpha)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    float3 drive = lerp(DriveAIn[idx].xyz, DriveBIn[idx].xyz, driveAlpha);
    float sourceMap = 0.0f;
    float dynTopoKm = 0.0f;

    // Self-limiting collision / slab breakoff: continents do not subduct, so downwelling pull stalls
    // as local crust thickness approaches CollisionStallKm (0 = disabled). Upwellings/rifts stay untouched.
    float downwellScale = 1.0f;

    if (Uniforms.CollisionStallKm > Uniforms.T0Km)
    {
        const float tSelf = ThicknessIn[idx];
        downwellScale = saturate((Uniforms.CollisionStallKm - tSelf) / (Uniforms.CollisionStallKm - Uniforms.T0Km));
    }

    for (uint s = 0u; s < Uniforms.MantleSourceCount; ++s)
    {
        const uint base = s * k_MantleSourceStride;
        const float envelope = MantleEnvelope(MantleSourcesIn[base + 4u], timeMy);

        if (envelope <= 0.0f)
        {
            continue;
        }

        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const float4 shape = MantleSourcesIn[base + 2u];
        const float mapSign = MantleSourcesIn[base + 3u].w;
        const float swellKm = MantleSourcesIn[base + 5u].y;
        const float minSwellEps = (shape.y != 0.0f) ? k_DynamicTopoFlowMinEps : k_DynamicTopoHotspotMinEps;
        const float invSwellEps = 1.0f / max(shape.x, minSwellEps);
        const uint sampleCount = uint(first.w);

        float3 toward = float3(0.0f, 0.0f, 0.0f);
        float3 around = float3(0.0f, 0.0f, 0.0f);
        float nearest = 0.0f;
        float swellNearest = 0.0f;

        // Gradient of the regularized Green's function of the sphere Laplacian, -ln(1 - cos(gamma) + eps)
        for (uint k = 0u; k < sampleCount; ++k)
        {
            const float3 p = MantleSample(first.xyz, axis.xyz, axis.w * float(k));
            const float cosGamma = dot(r, p);
            const float oneMinusCos = max(1.0f - cosGamma, 0.0f);
            const float invDenom = 1.0f / (oneMinusCos + shape.x);
            toward += (p - cosGamma * r) * invDenom;
            around += cross(p, r) * invDenom;
            nearest = max(nearest, exp(-oneMinusCos * shape.w));

            if (swellKm != 0.0f)
            {
                swellNearest = max(swellNearest, exp(-oneMinusCos * invSwellEps));
            }
        }

        const float pullScale = (shape.y < 0.0f) ? downwellScale : 1.0f;
        drive += envelope * pullScale * (-shape.y * toward + shape.z * around);
        sourceMap += envelope * mapSign * nearest;
        dynTopoKm += envelope * swellKm * swellNearest;
    }

    DriveOut[idx] = float4(ProjectTangent(drive, r), clamp(sourceMap, -1.0f, 1.0f));
    DynamicTopoOut[idx] = clamp(dynTopoKm * Uniforms.DynamicTopoScale, -2.0f, 2.5f);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void MantleDepositCS(uint3 tid : SV_DispatchThreadID, uniform float timeMidMy, uniform float dtMy, uniform float lipStepFrac, uniform float lipTrait)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount)
    {
        return;
    }

    const float3 r = CellPosIn[idx].xyz;
    float addT = 0.0f;
    float addTrait = 0.0f;
    float addLip = 0.0f;

    for (uint s = 0u; s < Uniforms.MantleSourceCount; ++s)
    {
        const uint base = s * k_MantleSourceStride;
        const float4 deposit = MantleSourcesIn[base + 3u];

        if (deposit.x <= 0.0f)
        {
            continue;
        }

        const float4 extra = MantleSourcesIn[base + 5u];

        // Lobate flood-basalt LIPs (extra.x > 0) are routed on the host via geo::ClassifyDrainage into LipDepositIn
        if (extra.x > 0.0f)
        {
            continue;
        }

        const float envelope = MantleEnvelope(MantleSourcesIn[base + 4u], timeMidMy);

        if (envelope <= 0.0f)
        {
            continue;
        }

        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const uint sampleCount = uint(first.w);
        float footprint = 0.0f;

        for (uint k = 0u; k < sampleCount; ++k)
        {
            const float3 d = r - MantleSample(first.xyz, axis.xyz, axis.w * float(k));
            const float u = dot(d, d) * deposit.z;
            footprint += exp(-u);
        }

        const float added = envelope * dtMy * deposit.x * footprint;
        addT += added;
        addTrait += added * deposit.y;
    }

    if (lipStepFrac > 0.0f)
    {
        const float lipAdded = LipDepositIn[idx] * lipStepFrac;

        if (lipAdded > 0.0f)
        {
            const float tPrev = ThicknessRW[idx];
            const float traitPrev = (tPrev > k_TracerFloor) ? clamp(TraitRW[idx] / tPrev, -1.0f, 1.0f) : lipTrait;
            // Mafic dike swarm and lower-crustal underplate stiffen the underlying crustal column toward lipTrait
            // without softening stiffer ancient cratons.
            const float underplateBlend = saturate(lipAdded / 4.0f);
            const float underplateDelta = (lipTrait > traitPrev) ? (tPrev * underplateBlend * (lipTrait - traitPrev)) : 0.0f;

            addT += lipAdded;
            addTrait += lipAdded * lipTrait + underplateDelta;
            addLip += lipAdded;
        }
    }

    if (addT > 0.0f)
    {
        ThicknessRW[idx] = ThicknessRW[idx] + addT;
        VolcRW[idx] = VolcRW[idx] + addT;
        TraitRW[idx] = TraitRW[idx] + addTrait;
    }

    if (addLip > 0.0f)
    {
        LipRW[idx] = LipRW[idx] + addLip;
    }
}
