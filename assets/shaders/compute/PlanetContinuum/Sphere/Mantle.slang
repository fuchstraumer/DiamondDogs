implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;

// =============================================================================
// 11. Mantle sources: the drive and the crust they deposit
// =============================================================================
//
// Each source is a point, or a great-circle arc of sample points, with 8 float4 records:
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
//   6: rift that pushes two stiff plates: xyz = pole times speed (km/My), w = pieces of this rift that still follow
//   7: x = damage D that the crust along the line gets as the source starts
// continuum/README.md ("Initial Continents, Trait Field, and Mantle Drive") has the law.

static const uint k_MantleSourceStride = 8u;
// Minimum dynamic-topography 1/e radii on the unit sphere of Earth (Arnould & Coltice 2020):
// 1000 km for point hotspots/LIPs, 1800 km for degree-1/2 mantle upwellings and downwellings.
static const float k_DynamicTopoHotspotMinEps = 0.01228f;
static const float k_DynamicTopoFlowMinEps = 0.03978f;
// Thinner crust than this is sea floor. An old sea floor lies this deep (Ocean.slang, ArcDepositCS).
static const float k_LavaPileKm = 12.0f;
static const float k_OldSeaFloorKm = -5.5f;
// A crack is as wide as the crust and the stiff mantle below it are deep. It is cut once, before the crust can drift off the line.
static const float k_CrackHalfWidthKm = 75.0f;
static const float k_CrackMy = 1.0f;
static const int k_PlateTurnOrder = 6;
// As k_MaxMantleSources in SphereConstants.hpp
static const uint k_MaxMantleSources = 8192u;
static const uint k_AsleepSource = 0xFFFFFFFFu;
// Thinner crust is sea floor (Ocean.slang)
static const float k_PlateCrustKm = 20.0f;

groupshared uint gs_MantleFirstSample[k_MaxMantleSources];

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

internal uint MantleHash(uint v)
{
    // PCG hash (Jarzynski and Olano 2020)
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

internal float MantleHashUnit(uint v)
{
    return float(MantleHash(v)) * (1.0f / 4294967296.0f);
}

// Squared normalized distance of d (from the eruption point p) inside one island: each pulse gets its own long axis,
// stretch, bend (crescent) and lobes, so a chain is a row of oblong and crescent islands, not round cones.
internal float IslandShapeU(float3 d, float3 p, float invTwoSigmaSq, uint seed)
{
    const float3 reference = (abs(p.z) < 0.9f) ? float3(0.0f, 0.0f, 1.0f) : float3(1.0f, 0.0f, 0.0f);
    const float3 b1 = normalize(cross(reference, p));
    const float3 b2 = cross(p, b1);
    const float angle = k_TwoPi * MantleHashUnit(seed);
    float sinA;
    float cosA;
    sincos(angle, sinA, cosA);
    const float scale = sqrt(invTwoSigmaSq);
    const float x0 = dot(d, b1) * scale;
    const float y0 = dot(d, b2) * scale;
    const float x = cosA * x0 + sinA * y0;
    const float y = -sinA * x0 + cosA * y0;
    const float stretch = 1.2f + 1.3f * MantleHashUnit(seed + 1u);
    const float bend = (MantleHashUnit(seed + 2u) - 0.5f) * 1.2f;
    const float yb = y - bend * x * x;
    const float theta = ((x * x + yb * yb) > 1e-12f) ? atan2(yb, x) : 0.0f;
    const float lobes = 1.0f
        + 0.22f * sin(3.0f * theta + k_TwoPi * MantleHashUnit(seed + 3u))
        + 0.12f * sin(5.0f * theta + k_TwoPi * MantleHashUnit(seed + 4u));
    return ((x * x) / stretch + (yb * yb) * stretch) / (lobes * lobes);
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

// A plate is stiff, so a ridge opens on its line and not over the width of the mantle flow below. The sum over the samples of
// an arc is close to an integral with an exact form: this is that integral with no width, less the one with the width.
// x: with no width. y: with the width of the source.
internal float2 AnglesOfLine(float3 r, float4 first, float4 axis, float eps)
{
    const float stepRad = axis.w;
    const float across = dot(r, axis.xyz);
    const float side = (across < 0.0f) ? -1.0f : 1.0f;
    const float narrow = max(abs(across), 1.0e-6f);
    const float wide = sqrt(across * across + 2.0f * eps);
    const float along = atan2(dot(r, cross(axis.xyz, first.xyz)), dot(r, first.xyz));
    const float toStart = -0.5f * stepRad - along;
    const float toEnd = (first.w - 0.5f) * stepRad - along;
    const float onLine = atan(toEnd / narrow) - atan(toStart / narrow);
    const float overWidth = (abs(across) / wide) * (atan(toEnd / wide) - atan(toStart / wide));
    return side * float2(onLine, overWidth);
}

internal float3 RidgeOnItsLine(float3 r, float4 first, float4 axis, float eps, float upwelling)
{
    const float2 angles = AnglesOfLine(r, first, axis, eps);
    return axis.xyz * (upwelling * (2.0f / axis.w) * (angles.x - angles.y));
}

internal float CrackAt(float3 r, float4 first, float4 axis)
{
    const float along = atan2(dot(r, cross(axis.xyz, first.xyz)), dot(r, first.xyz));
    const float onLine = clamp(along, 0.0f, (first.w - 1.0f) * axis.w);
    const float distance = length(r - MantleSample(first.xyz, axis.xyz, onLine)) * Uniforms.PlanetRadiusKm / k_CrackHalfWidthKm;
    return exp(-distance * distance);
}

// A stiff plate moves as one where the rift fills more than a quarter of the view, that is out to half the rift's length.
internal float2 SpeedOfPlates(float2 angles, float facing)
{
    return clamp(angles * (facing * 2.0f / k_Pi), -1.0f, 1.0f);
}

internal uint PlateTurnCell(uint cell)
{
    const int levels = int(Uniforms.Order) - k_PlateTurnOrder;
    return (levels >= 0) ? (cell >> uint(2 * levels)) : (cell << uint(-2 * levels));
}

internal bool IsCutting(float crackAsSet, float4 timing, float timeMy)
{
    return crackAsSet > 0.0f && timeMy >= timing.x && timeMy < timing.x + k_CrackMy;
}

// Most sources sleep at any time, and the sample points are the same for all cells. So one group lists the awake ones
// and their points, and the cells read the list. The order stays, so that the sums of the cells keep their bits.
[shader("compute")]
[numthreads(256, 1, 1)]
void MantleAwakeCS(uint3 laneId : SV_GroupThreadID, uniform float timeMy)
{
    const uint lane = laneId.x;
    const uint sourceCount = min(Uniforms.MantleSourceCount, k_MaxMantleSources);

    for (uint s = lane; s < sourceCount; s += 256u)
    {
        const uint base = s * k_MantleSourceStride;
        const float4 timing = MantleSourcesIn[base + 4u];
        const bool isAwake = MantleEnvelope(timing, timeMy) > 0.0f || IsCutting(MantleSourcesIn[base + 7u].x, timing, timeMy);
        gs_MantleFirstSample[s] = isAwake ? uint(MantleSourcesIn[base].w) : 0u;
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane == 0u)
    {
        uint awakeCount = 0u;
        uint sampleCount = 0u;

        for (uint s = 0u; s < sourceCount; ++s)
        {
            const uint samples = gs_MantleFirstSample[s];
            gs_MantleFirstSample[s] = (samples > 0u) ? sampleCount : k_AsleepSource;

            if (samples > 0u)
            {
                ++awakeCount;
                MantleAwakeOut[awakeCount] = uint2(s, sampleCount);
                sampleCount += samples;
            }
        }

        MantleAwakeOut[0] = uint2(awakeCount, 0u);
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint s = lane; s < sourceCount; s += 256u)
    {
        const uint firstSample = gs_MantleFirstSample[s];

        if (firstSample == k_AsleepSource)
        {
            continue;
        }

        const uint base = s * k_MantleSourceStride;
        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const float envelope = MantleEnvelope(MantleSourcesIn[base + 4u], timeMy);
        const uint sampleCount = uint(first.w);

        for (uint k = 0u; k < sampleCount; ++k)
        {
            MantleSamplesOut[firstSample + k] = float4(MantlePointPos(first, axis, k, sampleCount, timeMy), envelope);
        }
    }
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
    float3 ridges = float3(0.0f, 0.0f, 0.0f);
    float2 riftAngles = float2(0.0f, 0.0f);
    float3 riftMiddle = float3(0.0f, 0.0f, 0.0f);
    float3 riftPush = float3(0.0f, 0.0f, 0.0f);
    float crackStrain = 0.0f;
    const uint awakeCount = MantleAwakeIn[0].x;

    for (uint i = 1u; i <= awakeCount; ++i)
    {
        const uint s = MantleAwakeIn[i].x;
        const uint firstSample = MantleAwakeIn[i].y;
        const uint base = s * k_MantleSourceStride;
        const float4 timing = MantleSourcesIn[base + 4u];
        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const float crackAsSet = MantleSourcesIn[base + 7u].x;

        if (IsCutting(crackAsSet, timing, timeMy))
        {
            crackStrain = max(crackStrain, crackAsSet * CrackAt(r, first, axis));
        }

        const float envelope = MantleSamplesIn[firstSample].w;

        if (envelope <= 0.0f)
        {
            continue;
        }

        const float4 plates = MantleSourcesIn[base + 6u];
        const bool pushesPlates = any(plates.xyz != 0.0f);
        const float4 shape = MantleSourcesIn[base + 2u];
        const float mapSign = MantleSourcesIn[base + 3u].w;
        const float swellKm = MantleSourcesIn[base + 5u].y;
        const float minSwellEps = ((shape.y != 0.0f || pushesPlates) ? k_DynamicTopoFlowMinEps : k_DynamicTopoHotspotMinEps)
            * Uniforms.DynamicTopoEpsScale;
        const float invSwellEps = 1.0f / max(shape.x, minSwellEps);
        const uint sampleCount = uint(first.w);

        float3 pull = float3(0.0f, 0.0f, 0.0f);
        float leastOneMinusCos = 2.0f;

        // Gradient of the regularized Green's function of the sphere Laplacian, -ln(1 - cos(gamma) + eps). Its part along r
        // stays in the sum, because ProjectTangent takes it out of the drive at the end.
        for (uint k = 0u; k < sampleCount; ++k)
        {
            const float3 p = MantleSamplesIn[firstSample + k].xyz;
            const float oneMinusCos = max(1.0f - dot(r, p), 0.0f);
            pull += p / (oneMinusCos + shape.x);
            leastOneMinusCos = min(leastOneMinusCos, oneMinusCos);
        }

        const float nearest = exp(-leastOneMinusCos * shape.w);
        const float swellNearest = (swellKm != 0.0f) ? exp(-leastOneMinusCos * invSwellEps) : 0.0f;

        const float3 push = envelope * (-shape.y * pull + shape.z * cross(pull, r));
        drive += push;

        if (shape.y > 0.0f && sampleCount > 1u)
        {
            ridges += envelope * RidgeOnItsLine(r, first, axis, shape.x, shape.y);
        }

        if (pushesPlates)
        {
            riftPush += push;
            riftAngles += AnglesOfLine(r, first, axis, shape.x);
            riftMiddle += first.xyz;

            if (plates.w == 0.0f)
            {
                // 1 at the rift, 0 on the far side of the planet
                const float2 speed = SpeedOfPlates(riftAngles, 0.5f + 0.5f * dot(r, normalize(riftMiddle)));
                const float3 turn = envelope * cross(plates.xyz, r);
                drive += turn * speed.y;
                riftPush += turn * speed.y;
                ridges += turn * (speed.x - speed.y);
                riftAngles = float2(0.0f, 0.0f);
                riftMiddle = float3(0.0f, 0.0f, 0.0f);
            }
        }

        sourceMap += envelope * mapSign * nearest;
        dynTopoKm += envelope * swellKm * swellNearest;
    }

    FloorFlowOut[idx] = float4(ProjectTangent(drive + ridges, r), crackStrain);

    // A continent takes a share of the push as one plate. A rift keeps all of its push, or no continent would break.
    if (Uniforms.PlateDrift > 0.0f && ThicknessIn[idx] > k_PlateCrustKm)
    {
        const float4 plateTurn = PlateTurnIn[PlateTurnCell(idx)];
        drive = lerp(drive, cross(plateTurn.xyz, r) + riftPush, Uniforms.PlateDrift * plateTurn.w);
    }

    const float dynRamp = smoothstep(0.0f, 15.0f, timeMy);
    DriveOut[idx] = float4(ProjectTangent(drive, r), clamp(sourceMap, -1.0f, 1.0f));
    DynamicTopoOut[idx] = clamp(dynTopoKm * dynRamp * Uniforms.DynamicTopoScale, -2.0f, 2.5f);
}

// On a continent the melt rises through weak crust (old sutures, rifts) more than through cratons.
internal float HotspotCrustGate(uint idx, float tPrev)
{
    const float traitSelf = (tPrev > k_TracerFloor) ? clamp(TraitRW[idx] / tPrev, -1.0f, 1.0f) : 0.0f;
    return (tPrev > 24.0f) ? clamp(1.0f - 0.7f * traitSelf, 0.3f, 1.7f) : 1.0f;
}

// A pile stands until its weight passes the strength of the rock. The limit falls to the sea at the edge of the footprint,
// so a full pile is a cone and not a table.
internal float HotspotMagmaHead(uint idx, float tPrev, float footprint)
{
    const float freeboardKm = UnifiedElevationKm(tPrev, OceanElevIn[idx], OceanStateIn[idx].y, FlexureOffsetIn[idx], DynamicTopoIn[idx] - SeaStateIn[0].y)
        - SeaStateIn[0].x;
    const float limitKm = Uniforms.LavaStandKm * max(saturate(footprint), 1e-3f);
    return 1.0f - smoothstep(1.0f, 1.5f, freeboardKm / limitKm);
}

// New basalt that turns into eclogite at once sinks away into the mantle, and the crust grows no more.
internal float HotspotRootLoss(float tPrev)
{
    return saturate(Uniforms.EclogiteDensitySpan * 1000.0f) * smoothstep(1.0f, 1.3f, tPrev / Uniforms.EclogiteDepthKm);
}

// A volcano in the sea stands on the sea floor, so its cone is measured from there. Measured from the sea, the lava would
// fill the ground between two volcanoes up to the surface, and a chain would be a wall.
internal float VolcanoMagmaHead(uint idx, float tPrev, float cone)
{
    const bool isInSea = tPrev <= k_LavaPileKm || VolcRW[idx] > 0.5f * tPrev;

    if (!isInSea)
    {
        return HotspotMagmaHead(idx, tPrev, cone);
    }

    const float heightKm = UnifiedElevationKm(tPrev, OceanElevIn[idx], OceanStateIn[idx].y, FlexureOffsetIn[idx], DynamicTopoIn[idx] - SeaStateIn[0].y)
        - SeaStateIn[0].x;
    const float limitKm = lerp(k_OldSeaFloorKm, Uniforms.LavaStandKm, cone);
    return 1.0f - smoothstep(limitKm - 0.5f, limitKm + 0.5f, heightKm);
}

internal float HotspotTrait(float sourceTrait, float tPrev)
{
    return (sourceTrait != 0.0f) ? sourceTrait : ((tPrev < 24.0f) ? 0.85f : 0.25f);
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
    const bool hasWidePiles = Uniforms.HotspotScale > 0.0f && Uniforms.HotspotGroups < 1.0f;
    const uint pileSourceCount = hasWidePiles ? Uniforms.MantleSourceCount : 0u;

    for (uint s = 0u; s < pileSourceCount; ++s)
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

        const float lfo = HotspotLfo(extra.z, extra.w, timeMidMy);

        if (lfo <= 1e-4f)
        {
            continue;
        }

        const float4 first = MantleSourcesIn[base + 0u];
        const float4 axis = MantleSourcesIn[base + 1u];
        const uint sampleCount = uint(first.w);
        float footprint = 0.0f;
        const float pulseIndex = (extra.z > 0.0f) ? floor((timeMidMy - extra.w) / extra.z + 0.5f) : 0.0f;
        const uint pulseSeed = MantleHash(s * 7919u + uint(int(pulseIndex) + 65536));

        for (uint k = 0u; k < sampleCount; ++k)
        {
            const float3 p = MantlePointPos(first, axis, k, sampleCount, timeMidMy);
            const float3 d = r - p;

            // IslandShapeU measures in the plane at p, where the far side of the planet is as near as p itself.
            if (dot(r, p) <= 0.0f)
            {
                continue;
            }

            const float u = IslandShapeU(d, p, deposit.z, pulseSeed + k * 16u);

            // Truncate Gaussian tail at u = 2.5 (~2.24 sigma) so thin ocean aprons do not bridge discrete islands.
            if (u < 2.5f)
            {
                const float kTail = 0.082085f; // exp(-2.5)
                footprint += max(exp(-u) - kTail, 0.0f) / (1.0f - kTail);
            }
        }

        const float crustGate = HotspotCrustGate(idx, tPrev);
        // Each pulse erupts its own volume: a large pulse is 2.5 to 5 times the base rate. On crust <= 34 km (ocean,
        // growing islands; Airy puts 34 km at -0.3 km, above the sea) EruptionOceanShare of the pulses are large, so
        // islands break the surface. On continent 30 % are, scaled by EruptionLandScale: hero stratovolcanoes.
        const float eruptionRoll = MantleHashUnit(pulseSeed + 977u);
        const float eruptionBig = 2.5f + 2.5f * MantleHashUnit(pulseSeed + 978u);
        const bool thinCrust = tPrev <= 34.0f;
        const float bigShare = thinCrust ? Uniforms.EruptionOceanShare : 0.3f;
        const float bigSize = thinCrust ? eruptionBig : max(1.0f + (eruptionBig - 1.0f) * Uniforms.EruptionLandScale, 1.0f);
        const float eruption = (eruptionRoll < bigShare) ? bigSize : 1.0f;
        const float magmaHead = HotspotMagmaHead(idx, tPrev, footprint);
        const float rootLoss = HotspotRootLoss(tPrev);
        const float added = (1.0f - rootLoss) * envelope * lfo * Uniforms.HotspotScale * dtMy * deposit.x * footprint * crustGate * eruption * magmaHead * (1.0f - Uniforms.HotspotGroups);

        if (added > 0.0f)
        {
            const float hsTrait = HotspotTrait(deposit.y, tPrev);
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

    const float4 volcanoes = (Uniforms.HotspotGroups > 0.0f) ? VolcanoLavaIn[idx] : float4(0.0f, 0.0f, 0.0f, 0.0f);

    if (volcanoes.y > 0.0f)
    {
        const float added = (1.0f - HotspotRootLoss(tPrev)) * Uniforms.HotspotGroups * dtMy * volcanoes.y
            * HotspotCrustGate(idx, tPrev) * VolcanoMagmaHead(idx, tPrev, volcanoes.z);
        addT += added;
        addTrait += added * HotspotTrait(0.0f, tPrev);
        hotspotAddT += added;
        bestHotspotTag = (added > bestHotspotAdd) ? uint(volcanoes.w + 0.5f) : bestHotspotTag;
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
        CrustHeatRW[idx] = CrustHeatRW[idx] + addT;
        MaficRW[idx] = MaficRW[idx] + addT;
        TraitRW[idx] = TraitRW[idx] + addTrait;
    }

    if (addLip > 0.0f)
    {
        LipRW[idx] = LipRW[idx] + addLip;
    }
}
