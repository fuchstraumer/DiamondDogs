implementing ErosionPatch;

// The sediment (m) that a closed basin gets back this step, spread over its floor by the host.
internal float BasinFillM(uint idx)
{
    return (LakeEpochIn[0] == StepStateIn[0]) ? LakeFillIn[idx] : 0.0;
}

// Metres of lava that this step pours on a cell.
internal float LavaStepM(uint idx)
{
    return LavaFluxIn[idx].x * Uniforms.DtYr;
}

// Lava buries loose sediment and bakes it: as much of it as lava came turns into rock with the lava.
internal float BuriedSedimentM(float sediment_m, float lava_m)
{
    return min(sediment_m, lava_m);
}

// Brings the lava of a cell up to date with the rock that is worn off, and adds new lava.
internal void UpdateLava(uint idx, float added_m)
{
    float4 lava = LavaRW[idx];
    const float wear = WearHIn[idx];
    const float worn = min(lava.x, max(wear - lava.y, 0.0));
    lava.x += added_m - worn;
    lava.y = wear;
    lava.z += worn;
    lava.w = (added_m > 0.0) ? LavaFluxIn[idx].y : lava.w;
    LavaRW[idx] = lava;
}

// Applies tectonic uplift U * dt to BedrockH on land, pins ocean cells to their base level
// (+ optional SeaLevelOffsetM for glacial lowstand / ria coasts), and writes TotalH.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionUpliftCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    const float oceanBase = OceanBaseIn[idx];
    float bed = BedrockSrcIn[idx];
    float sed = SedimentSrcIn[idx];
    const float ice = IceHIn[idx];
    float lavaAdded = 0.0;

    // Ocean cells keep their seafloor (bed and sediment) and get no uplift.
    if (!IsOceanCell(oceanBase) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const float rise = (UpliftRateIn[idx] + AnchorUIn[idx]) * Uniforms.UpliftScale * Uniforms.DtYr;
        bed += rise;
        RockRiseRW[idx] += rise;
        // Planet basin fill arrives as sediment at the subsidence rate (an import; the ledger checks bed only here).
        sed += SedSupplyIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr;
        sed += BasinFillM(idx);
        const float lava = LavaStepM(idx);
        const float buried = BuriedSedimentM(sed, lava);
        bed += lava + buried;
        sed -= buried;
        lavaAdded = lava + buried;
    }
    else if (!IsOceanCell(oceanBase))
    {
        // The border of a fine level follows the coarse level's ground (AnchorU holds that rate; 0 on level 0).
        bed += AnchorUIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr;
    }

    if (LakeEpochIn[0] == StepStateIn[0])
    {
        LakeSedRW[idx] = 0.0;
    }

    UpdateLava(idx, lavaAdded);
    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    TotalHRW[idx] = bed + sed + ice;
}

// The contact between two layers, and their jitter along strike, stay this thin under thick layers (m).
static const float k_ContactThicknessM = 250.0;
// The least width of the change from one basement rock to the other, in band noise (its spread is 1).
static const float k_BandEdge = 0.2;
// Half the width of the crushed rock along a fault (m).
static const float k_FaultHalfWidthM = 700.0;
static const uint k_BedSalt = 0x51A7u;
// The rock layer of a cell with lava at its surface is this plus the kind of lava.
static const uint k_FirstLavaLayer = 16u;
// The rock layer of a cell with basin fill at its surface.
static const uint k_FillLayer = 32u;
// With layered basin fill at its surface: this plus the layer in the model of the fill.
static const uint k_FirstLayeredFill = 33u;
static const uint k_LavaBasalt = 2u;

internal float4 RockRecordProps(StrataLayerRecord rec)
{
    return float4(
        max(rec.Rock.y, 1.0e-4),
        max(rec.Rock.w, 1.0e-4),
        tan(clamp(rec.Rock.z, 5.0, 82.0) * k_DegToRad),
        tan(clamp(rec.Color.w > 1.0 ? rec.Color.w : (atan(Uniforms.DefaultScreeTan) / k_DegToRad), 5.0, 60.0) * k_DegToRad));
}

// (K multiplier, D multiplier, talus tangent, scree tangent) of the cover at a depth under the datum. The thin beds of a layer fade
// out where a cell spans more depth than one of them.
internal float4 StrataRockProps(StrataModel model, float depth_m, float footprint_half_m)
{
    float periodM = 0.0;

    for (uint layer = 0u; layer < model.Counts.y; ++layer)
    {
        periodM += model.Layers[layer].Rock.x;
    }

    const float inPeriod = depth_m - (periodM * floor(depth_m / periodM));
    uint at = 0u;
    float bottom = model.Layers[0].Rock.x;

    while (at + 1u < model.Counts.y && inPeriod >= bottom)
    {
        ++at;
        bottom += model.Layers[at].Rock.x;
    }

    const StrataLayerRecord rec = model.Layers[at];
    float4 props = RockRecordProps(rec);

    if (rec.Beds.x > 0.0)
    {
        const float h = AmpHashFloat(int2(int(floor(depth_m / rec.Beds.x)), int(model.Counts.x & 0xFFFFu)), k_BedSalt);
        const float resolved = saturate(rec.Beds.x / max(2.0 * footprint_half_m, 1.0));
        props.xy *= exp((h < 0.5 ? -1.0 : 1.0) * resolved * rec.Beds.y);
    }

    return props;
}

// The mean over the depth that a cell spans.
internal float4 MeanRockProps(StrataModel model, float depth_m, float footprint_half_m)
{
    float4 props = StrataRockProps(model, depth_m, footprint_half_m);

    for (int tap = -2; tap <= 2; ++tap)
    {
        if (tap != 0)
        {
            props += StrataRockProps(model, depth_m - (0.5 * float(tap) * footprint_half_m), footprint_half_m);
        }
    }

    return props * 0.2;
}

internal float StrataMeanThicknessM(StrataModel model)
{
    const uint layerCount = max(model.Counts.y, 1u);
    float sum = 0.0;

    for (uint layer = 0u; layer < model.Counts.y; ++layer)
    {
        sum += model.Layers[layer].Rock.x;
    }

    return sum / float(layerCount);
}

// Lateral thickness noise in about [-1, 1]: octaves at 6, 2.4 and 0.96 km in world space. An octave fades out below
// two cells, so a coarse level does not alias it into per-cell layer flips.
internal float StrataJitter(float2 world_m, float dx_m)
{
    float sum = 0.0;
    float waveM = 6000.0;
    float amp = 0.6;

    for (uint octave = 0u; octave < 3u; ++octave)
    {
        const float resolved = saturate((waveM / (2.0 * dx_m)) - 1.0);
        sum += amp * resolved * AmpGradNoise2D(world_m / waveM, 0x5A3Cu + octave);
        waveM *= 0.4;
        amp *= 0.6;
    }

    return sum;
}

// The rise of the rock at (x, y), or own_rise on an ocean or border cell, whose rock does not rise with the land.
internal float RockRiseBeside(uint x, uint y, float own_rise)
{
    const uint idx = CellIndex(x, y, Uniforms.Width);
    const bool isLand = !IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height);
    return isLand ? RockRiseIn[idx] : own_rise;
}

// How much of a cell's basement is the second rock, whose bands follow the folds. noise_step is the change of the noise over a cell.
internal float BandShare(StrataModel model, float noise, float noise_step)
{
    if (model.Counts.w == 0u)
    {
        return 0.0;
    }

    const float edge = max(k_BandEdge, 0.5 * noise_step);
    return saturate(0.5 + ((model.Bands.x - noise) / (2.0 * edge)));
}

// Old faults are crushed rock. A zone thinner than a cell is spread over it, with the same total.
internal float FaultFactor(StrataModel model, float fault_distance_m, float fresh)
{
    const float halfWidthM = max(k_FaultHalfWidthM, 0.75 * Uniforms.DxM);
    const float away = min(fault_distance_m / halfWidthM, 8.0);
    return 1.0 + (model.Bands.w * fresh * (k_FaultHalfWidthM / halfWidthM) * exp(-away * away));
}

// Slate, gneiss and granulite show where this much rock is gone (km), for a crust that warms by 25 to 30 degrees per km.
static const float3 k_GradeDepthKm = float3(10.0, 20.0, 28.0);
static const float k_GradeBlendKm = 1.5;
static const uint k_FamilyShale = 4u;
static const uint k_FamilyMetamorphic = 6u;

internal float GradeAtSurface(float worn_km, float bottom_grade)
{
    const float3 reached = smoothstep(k_GradeDepthKm - k_GradeBlendKm, k_GradeDepthKm + k_GradeBlendKm, float3(worn_km));
    return min(reached.x + reached.y + reached.z, bottom_grade);
}

// K changes by a share of its ratio, the other numbers by a share of their difference.
internal float4 BlendRock(float4 from, float4 to, float share)
{
    float4 mixed = lerp(from, to, saturate(share));
    mixed.x = from.x * pow(to.x / from.x, share);
    return mixed;
}

// Mud hardens most, and granite does not change.
internal float4 GradedRockProps(StrataLayerRecord rec, float grade)
{
    const float4 plain = RockRecordProps(rec);

    if ((rec.Info.x != k_FamilyShale && rec.Info.x != k_FamilyMetamorphic) || grade <= 0.0)
    {
        return plain;
    }

    const uint first = (rec.Info.x == k_FamilyMetamorphic) ? 0u : 3u;
    const uint below = min(uint(grade), 2u);
    const float4 from = (below == 0u) ? plain : Uniforms.GradedRock[first + below - 1u];
    const float4 graded = BlendRock(from, Uniforms.GradedRock[first + below], saturate(grade - float(below)));
    return BlendRock(plain, graded, Uniforms.BasementGrade);
}

// The rock of a young mountain belt, 10 joints per metre and more: K and the cliff angles were set for it, so cracks change nothing there.
static const float k_BeltJointsLog10 = 1.0;
// A fifth of the joints wears 2 to 5 times slower and stands 8 degrees steeper (Neely et al. 2019, one pair of places).
static const float k_WearPerJoints = 0.5;
static const float k_CliffDegPerDecade = 11.4;
static const float k_CliffDecades = 0.7;

internal float4 CrackedRock(float4 rock, float joints_log10)
{
    const float missing = max(k_BeltJointsLog10 - joints_log10, 0.0);
    const float steeperDeg = Uniforms.Cracks * k_CliffDegPerDecade * min(missing, k_CliffDecades);
    rock.x *= pow(10.0, -Uniforms.Cracks * k_WearPerJoints * missing);
    rock.z = tan(min((atan(rock.z) / k_DegToRad) + steeperDeg, 80.0) * k_DegToRad);
    return rock;
}

// How much of the cover that a cell shows is basin fill (x) and old lava (y). The rest is the layers of the terrane.
// bottom_m: how deep the fill and the lava under it reached at the start. gone_m: the rock that is gone since then.
internal float2 FillAndLavaShare(float2 bottom_m, float cover_m, float gone_m, float footprint_half_m)
{
    // the jitter of the contacts must not lift the view over the ground, where there is no rock
    const float at = max(gone_m, 0.0);
    const float top = max(at - footprint_half_m, 0.0);
    const float bottom = min(at + footprint_half_m, cover_m);
    const float fill = max(min(bottom_m.x, bottom) - top, 0.0);
    const float lava = max(min(bottom_m.y, bottom) - max(bottom_m.x, top), 0.0);
    return saturate(float2(fill, lava) / max(bottom - top, 1.0));
}

// Evaluates shared 3D stratigraphy s(p) via ddStrata and computes per-cell effective K, diffusivity,
// dip-slope-capped talus tangent, and scree tangent.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionStrataCS(uint3 tid : SV_DispatchThreadID)
{
    const uint x = tid.x;
    const uint y = tid.y;

    if (x >= Uniforms.Width || y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(x, y, Uniforms.Width);
    const float kBase = Uniforms.BaseK * max(KMultIn[idx], 1.0e-4);
    float kEff = kBase;
    float dEff = Uniforms.BaseDiffusivity;
    float tanTalus = Uniforms.DefaultTalusTan;
    float tanScree = Uniforms.DefaultScreeTan;
    uint layerIdx = 0u;

    if ((Uniforms.Flags & k_FlagUseStrata) != 0u)
    {
        const uint rockModels = StrataIndexIn[idx];
        const uint fillIndex = rockModels >> 16u;
        StrataModel model = StrataModelIn[rockModels & 0xFFFFu];
        // The basement comes from the rock that is gone, below, not from a height.
        const bool hasBasement = model.Counts.z != 0u;
        model.Counts.z = 0u;
        const float2 u = float2(
            Uniforms.OriginXM + (float(x) * Uniforms.DxM),
            Uniforms.OriginYM + (float(y) * Uniforms.DxM));
        // Ground slope from the total height, for the depth footprint below and the dip-slope cap.
        const uint xm = (x > 0u) ? (x - 1u) : x;
        const uint xp = (x + 1u < Uniforms.Width) ? (x + 1u) : x;
        const uint ym = (y > 0u) ? (y - 1u) : y;
        const uint yp = (y + 1u < Uniforms.Height) ? (y + 1u) : y;

        const float hL = TotalHIn[CellIndex(xm, y, Uniforms.Width)];
        const float hR = TotalHIn[CellIndex(xp, y, Uniforms.Width)];
        const float hD = TotalHIn[CellIndex(x, ym, Uniforms.Width)];
        const float hU = TotalHIn[CellIndex(x, yp, Uniforms.Width)];
        const float spanX = float(xp - xm) * Uniforms.DxM;
        const float spanY = float(yp - ym) * Uniforms.DxM;
        const float2 gradH = float2(
            (spanX > 0.0) ? ((hR - hL) / spanX) : 0.0,
            (spanY > 0.0) ? ((hU - hD) / spanY) : 0.0);
        // The layers travel with the rock: their heights are heights before the uplift. Uneven uplift tilts them.
        const float rise = RockRiseIn[idx];
        const float2 gradRise = float2(
            (spanX > 0.0) ? ((RockRiseBeside(xp, y, rise) - RockRiseBeside(xm, y, rise)) / spanX) : 0.0,
            (spanY > 0.0) ? ((RockRiseBeside(x, yp, rise) - RockRiseBeside(x, ym, rise)) / spanY) : 0.0);

        // Layers vary in thickness along strike, so the depth is jittered by world-space noise. A cell on a slope
        // spans |grad h - grad datum| * dx of depth, so the rock properties are averaged over that footprint (plus a contact
        // ramp): a layer thinner than the cell blurs out, and only benches the grid resolves stay. A single sample
        // per cell turned near-flat layers into a terrace every two or three cells along each contour.
        const float contactM = min(StrataMeanThicknessM(model), k_ContactThicknessM);
        const float depthJitterM = 0.6 * contactM * StrataJitter(u, Uniforms.DxM);
        const float4 structure = RockStructureIn[idx];
        const float2 structureStepX = RockStructureIn[CellIndex(xp, y, Uniforms.Width)].xz - RockStructureIn[CellIndex(xm, y, Uniforms.Width)].xz;
        const float2 structureStepY = RockStructureIn[CellIndex(x, yp, Uniforms.Width)].xz - RockStructureIn[CellIndex(x, ym, Uniforms.Width)].xz;
        const float2 liftSlope = float2((spanX > 0.0) ? (structureStepX.y / spanX) : 0.0, (spanY > 0.0) ? (structureStepY.y / spanY) : 0.0);
        const float bandStep = 0.5 * length(float2(structureStepX.x, structureStepY.x));
        const float4 lava = LavaIn[idx];
        const float z = BedrockHIn[idx] - lava.x - rise - structure.z + depthJitterM;
        StrataSample sample = EvaluateStrata(model, u, z);
        const float2 bedSlope = (-sample.BeddingNormal.xy / max(sample.BeddingNormal.z, 1.0e-3)) + gradRise + liftSlope;
        const float footprintHalfM = (0.15 * contactM) + (0.5 * length(gradH - bedSlope) * Uniforms.DxM);
        sample.BeddingNormal = normalize(float3(-bedSlope, 1.0));
        layerIdx = sample.Layer;

        float4 props = MeanRockProps(model, sample.Depth_m, footprintHalfM);

        if (hasBasement)
        {
            const float cover = CoverThicknessIn[idx];
            const float coverLeft = (cover > 0.0) ? (cover - (WearHIn[idx] - lava.z) + depthJitterM) : -footprintHalfM;
            const float bare = saturate(0.5 - (0.5 * coverLeft / footprintHalfM));
            const float bands = BandShare(model, structure.x, bandStep);
            const uint basement = min(model.Counts.y, 8u);

            if (Uniforms.FillRock.x > 0.0)
            {
                const float2 share = FillAndLavaShare(RockDepthIn[idx].zw, cover, WearHIn[idx] - lava.z - depthJitterM, footprintHalfM);
                float4 fillProps = Uniforms.FillRock;
                uint fillLayer = k_FillLayer;

                if (fillIndex != 0u && share.x > 0.0)
                {
                    StrataModel fillModel = StrataModelIn[fillIndex - 1u];
                    fillModel.Counts.z = 0u;
                    // basin fill is younger than the folds, so their lift does not reach it
                    const StrataSample inFill = EvaluateStrata(fillModel, u, z + structure.z);
                    const float2 fillSlope = (-inFill.BeddingNormal.xy / max(inFill.BeddingNormal.z, 1.0e-3)) + gradRise;
                    const float fillContactM = min(StrataMeanThicknessM(fillModel), k_ContactThicknessM);
                    const float fillHalfM = (0.15 * fillContactM) + (0.5 * length(gradH - fillSlope) * Uniforms.DxM);
                    fillProps = MeanRockProps(fillModel, inFill.Depth_m, fillHalfM);
                    fillLayer = k_FirstLayeredFill + inFill.Layer;
                    sample.BeddingNormal = (share.x > 0.5) ? normalize(float3(-fillSlope, 1.0)) : sample.BeddingNormal;
                }

                props = (props * (1.0 - share.x - share.y)) + (fillProps * share.x) + (Uniforms.LavaRock[k_LavaBasalt] * share.y);
                layerIdx = (share.y > 0.5) ? (k_FirstLavaLayer + k_LavaBasalt) : layerIdx;
                layerIdx = (share.x > 0.5) ? fillLayer : layerIdx;
            }

            // Whole paths: one shared formula rounds differently on the GPU, and old patches must keep their bits.
            if (Uniforms.Cracks > 0.0)
            {
                const float2 rockDepth = RockDepthIn[idx].xy;
                const float wornKm = rockDepth.x + (0.001 * max(WearHIn[idx] - lava.z, 0.0));
                const float grade = (Uniforms.BasementGrade > 0.0) ? GradeAtSurface(wornKm, rockDepth.y) : 0.0;
                const float4 mainProps = GradedRockProps(model.Layers[basement], grade);
                const float4 bandProps = GradedRockProps(model.Layers[min(basement + 1u, 8u)], grade);
                props = lerp(props, CrackedRock(lerp(mainProps, bandProps, bands), RockCracksIn[idx]), bare);
            }
            else if (Uniforms.BasementGrade > 0.0)
            {
                const float2 rockDepth = RockDepthIn[idx].xy;
                const float wornKm = rockDepth.x + (0.001 * max(WearHIn[idx] - lava.z, 0.0));
                const float grade = GradeAtSurface(wornKm, rockDepth.y);
                const float4 mainProps = GradedRockProps(model.Layers[basement], grade);
                const float4 bandProps = GradedRockProps(model.Layers[min(basement + 1u, 8u)], grade);
                props = lerp(props, lerp(mainProps, bandProps, bands), bare);
            }
            else
            {
                const float4 deepProps = lerp(RockRecordProps(model.Layers[basement]), RockRecordProps(model.Layers[min(basement + 1u, 8u)]), bands);
                props = lerp(props, deepProps, bare);
            }

            layerIdx = (bare > 0.5) ? (basement + (bands > 0.5 ? 1u : 0u)) : layerIdx;
        }

        props.x *= FaultFactor(model, min(sample.FaultDistance_m, structure.y), structure.w);
        // Lava is younger than the faults and the crushed rock under it.
        const float lavaShare = saturate(lava.x / max(footprintHalfM, 1.0));
        const uint lavaKind = min(uint(lava.w), 4u);
        kEff = lerp(kBase * props.x, Uniforms.BaseK * Uniforms.LavaRock[lavaKind].x, lavaShare);
        props = lerp(props, Uniforms.LavaRock[lavaKind], lavaShare);
        layerIdx = (lavaShare > 0.5) ? (k_FirstLavaLayer + lavaKind) : layerIdx;
        dEff = Uniforms.BaseDiffusivity * props.y;
        tanTalus = props.z;
        tanScree = props.w;

        // Dip-slope talus cap: where bedding dips toward the open downhill slope face,
        // cap the bedrock talus angle at the bedding dip (matches e0_reference.py).
        const float2 downhill = -gradH;
        const float slopeLen = length(downhill);
        const float2 bedDipDir = sample.BeddingNormal.xy;
        const float bedHoriz = length(bedDipDir);

        if (slopeLen > 1.0e-4 && bedHoriz > 1.0e-4)
        {
            const float align = dot(downhill / slopeLen, bedDipDir / bedHoriz);

            if (align > 0.25)
            {
                const float bedDipTan = bedHoriz / max(sample.BeddingNormal.z, 1.0e-3);
                const float dipWeight = saturate((align - 0.25) / 0.5);
                const float cappedTan = min(tanTalus, max(bedDipTan, tanScree * 0.5));
                tanTalus = lerp(tanTalus, cappedTan, dipWeight);
            }
        }
    }

    // Periglacial frost weathering (freeze-thaw shattering) in a band around -2 C just below the ELA.
    // Boosts K and scree detachment on ice-free alpine headwalls, sharpening cirques and aretes.
    if (!IsOceanCell(OceanBaseIn[idx]) && Uniforms.GlacialStrength > 0.0 && IceHIn[idx] < 10.0)
    {
        const float relH = max(TotalHIn[idx] - CurrentSeaLevelM(), 0.0);
        const float tempC = Uniforms.SeaLevelTempC - (Uniforms.LapseKPerM * relH);
        const float dtFrost = (tempC + 2.0) / 3.5;
        const float frost = exp(-0.5 * dtFrost * dtFrost);
        kEff *= (1.0 + (Uniforms.FrostKBoost * frost));
        dEff *= (1.0 + (Uniforms.FrostDiffBoost * frost));
        tanTalus *= (1.0 - (Uniforms.FrostTalusCut * frost));
    }

    RockPropsRW[idx] = float4(kEff, dEff, tanTalus, tanScree);
    RockLayerRW[idx] = layerIdx;
}

// Copies one state field from the frame scratch buffer back to its persistent buffer, so that the next step and the
// readback see the final state. The graph adds it when an odd number of ping-pong writes leaves a field in scratch.
[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionCopyScalarCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        ScalarDstRW[tid.x] = ScalarSrcIn[tid.x];
    }
}

// Writes zero to a frame-lifetime scalar scratch buffer (e.g. FluvialCut when fluvial is masked off but glacial runs).
[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionZeroScalarCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        ScalarDstRW[tid.x] = 0.0f;
    }
}

// Counts the steps started, and stores the sea level of the step in StepState[1] (float bits). One thread, one writer:
// Loom orders every reader of StepState after it. Every pass and the host lake solver read this one value, so they
// agree on each coast cell.
[shader("compute")]
[numthreads(1, 1, 1)]
void ErosionStepAdvanceCS(uint3 tid : SV_DispatchThreadID)
{
    const uint stepsStarted = StepStateRW[0] + 1u;
    const float stepsDone = float(stepsStarted - 1u);
    const float phase = stepsDone * Uniforms.StepDtYr / max(Uniforms.SeaPeriodYr, 1.0);
    // Only the fraction of a period goes into sin: a large argument loses digits in float.
    const float seaM = Uniforms.SeaLevelOffsetM + Uniforms.SeaSwingM * sin(6.28318530718 * frac(phase));
    StepStateRW[0] = stepsStarted;
    StepStateRW[1] = asuint(seaM);
}
