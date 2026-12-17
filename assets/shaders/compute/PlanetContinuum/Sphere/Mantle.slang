implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 11. Mantle sources: the drive and the crust they deposit
// =============================================================================
//
// Each source is a point, or a great-circle arc of sample points, with 6 float4 records:
//   0: xyz = first sample (unit vector), w = sample count
//   1: xyz = arc axis (unit, normal to arc or drift path), w = angle between samples (rad) OR drift rate (rad/My) when sampleCount == 1
//   2: x = eps = 1 - cos(radius / R), y = upwelling scale (km/My, < 0 for a downwelling), z = swirl scale (km/My),
//      w = 1 / eps
//   3: x = deposit rate at a sample (km/My), y = deposit trait, z = 1 / (2 sigma^2) on the unit sphere, w = map sign
//   4: start, ramp in, end, ramp out (My)
//   5: x = lipFlag (>0 for flat-top super-Gaussian flood basalt written to LipRW),
//      y = swellKm (signed dynamic topography amplitude in km; >0 plume swell, <0 downwelling trough),
//      z = pulsePeriodMy (>0 for LFO-pulsed hotspot emission),
//      w = pulsePhaseMy (phase offset in My)
// continuum/README.md ("Mantle sources") has the law.

static const uint k_MantleSourceStride = 6u;
// Minimum dynamic-topography 1/e radii on the unit sphere (Arnould & Coltice 2020):
// 1000 km for point hotspots/LIPs, 1800 km for degree-1/2 mantle upwellings and downwellings.
static const float k_DynamicTopoHotspotMinEps = 0.01228f;
static const float k_DynamicTopoFlowMinEps = 0.03978f;

internal float MantleEnvelope(float4 timing, float timeMy)
{
    const float rampIn = smoothstep(0.0f, 1.0f, (timeMy - timing.x) / max(timing.y, k_SmallEps));
    const float rampOut = smoothstep(0.0f, 1.0f, (timing.z - timeMy) / max(timing.w, k_SmallEps));
    return rampIn * rampOut;
}

internal float HotspotLfo(float periodMy, float phaseMy, float timeMy)
{
    if (periodMy <= 0.0f)
    {
        return 1.0f;
    }

    // Gated pulse: strictly 0 for ~58% of each cycle so ocean islands separate cleanly instead of extruding a ribbon.
    const float wave = 0.5f + 0.5f * cos(k_TwoPi * (timeMy - phaseMy) / periodMy);
    return smoothstep(0.62f, 0.98f, wave) * 4.0f;
}

internal float3 MantleSample(float3 first, float3 axis, float angle)
{
    float sinA;
    float cosA;
    sincos(angle, sinA, cosA);
    return first * cosA + cross(axis, first) * sinA;
}

internal float3 MantlePointPos(float4 first, float4 axis, uint k, uint sampleCount, float timeMy)
{
    const float angle = (sampleCount == 1u) ? (axis.w * timeMy) : (axis.w * float(k));
    return MantleSample(first.xyz, axis.xyz, angle);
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
            const float3 p = MantlePointPos(first, axis, k, sampleCount, timeMy);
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

    const float dynRamp = smoothstep(0.0f, 15.0f, timeMy);
    DriveOut[idx] = float4(ProjectTangent(drive, r), clamp(sourceMap, -1.0f, 1.0f));
    DynamicTopoOut[idx] = clamp(dynTopoKm * dynRamp * Uniforms.DynamicTopoScale, -2.0f, 2.5f);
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
    const float tPrev = ThicknessRW[idx];
    float addT = 0.0f;
    float addTrait = 0.0f;
    float addLip = 0.0f;
    float hotspotAddT = 0.0f;
    float bestHotspotAdd = 0.0f;
    uint bestHotspotTag = 0u;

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

        if (Uniforms.HotspotScale <= 0.0f)
        {
            continue;
        }

        const float envelope = MantleEnvelope(MantleSourcesIn[base + 4u], timeMidMy);

        if (envelope <= 0.0f)
        {
            continue;
        }

        const float lfo = HotspotLfo(extra.z, extra.w, timeMidMy);

        if (lfo <= 1e-4f)
        {
            continue;
        }

        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const uint sampleCount = uint(first.w);
        float footprint = 0.0f;

        for (uint k = 0u; k < sampleCount; ++k)
        {
            const float3 d = r - MantlePointPos(first, axis, k, sampleCount, timeMidMy);
            const float u = dot(d, d) * deposit.z;

            // Truncate Gaussian tail at u = 2.5 (~2.24 sigma) so thin ocean aprons do not bridge discrete islands.
            if (u < 2.5f)
            {
                const float kTail = 0.082085f; // exp(-2.5)
                footprint += max(exp(-u) - kTail, 0.0f) / (1.0f - kTail);
            }
        }

        const float added = envelope * lfo * Uniforms.HotspotScale * dtMy * deposit.x * footprint;

        if (added > 0.0f)
        {
            const float hsTrait = (deposit.y != 0.0f) ? deposit.y : ((tPrev < 24.0f) ? 0.85f : 0.25f);
            addT += added;
            addTrait += added * hsTrait;
            hotspotAddT += added;

            if (added > bestHotspotAdd)
            {
                bestHotspotAdd = added;
                bestHotspotTag = s + 1u;
            }
        }
    }

    HotspotDepositOut[idx] = float2(hotspotAddT, float(bestHotspotTag));

    if (lipStepFrac > 0.0f)
    {
        const float lipAdded = LipDepositIn[idx] * lipStepFrac;

        if (lipAdded > 0.0f)
        {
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
