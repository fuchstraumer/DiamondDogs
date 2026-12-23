implementing ErosionPatch;

// The sediment (m) that a closed basin gets back this step, spread over its floor by the host.
internal float BasinFillM(uint idx)
{
    return (LakeEpochIn[0] == StepStateIn[0]) ? LakeFillIn[idx] : 0.0;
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

    // Ocean cells keep their seafloor (bed and sediment) and get no uplift.
    if (!IsOceanCell(oceanBase) && !IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        const float rise = (UpliftRateIn[idx] + AnchorUIn[idx]) * Uniforms.UpliftScale * Uniforms.DtYr;
        bed += rise;
        RockRiseRW[idx] += rise;
        // Planet basin fill arrives as sediment at the subsidence rate (an import; the ledger checks bed only here).
        sed += SedSupplyIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr;
        sed += BasinFillM(idx);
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

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    TotalHRW[idx] = bed + sed + ice;
}

// Under this much cover the start surface shows basement in places.
static const float k_BareCoverM = 500.0;

// (K multiplier, D multiplier, talus tangent, scree tangent) of the strata at depth z. The model repeats its layer
// sequence every period of depth; on its own that cut the same pair of benches every 270 m of relief, as concentric
// rings. So each repeat gets its own contrast from a hash: some repeats make strong cliff bands, most are mild.
internal float4 StrataRockProps(StrataModel model, float2 u, float z)
{
    const StrataSample sample = EvaluateStrata(model, u, z);
    const StrataLayerRecord rec = model.Layers[min(sample.Layer, 8u)];
    float contrast = 1.0;

    if (sample.Layer < model.Counts.y)
    {
        const float periodM = max(StrataMeanThicknessM(model) * float(model.Counts.y), 1.0);
        const int cycle = int(floor(sample.Depth_m / periodM));
        const float h = AmpHashFloat(int2(cycle, 0), 0x51A7u);
        contrast = 0.15 + (0.85 * h * h);
    }

    // Weak repeats pull toward the run's default angles (--talus-deg, --scree-deg), not toward fixed literals.
    const float defaultTalusDeg = atan(Uniforms.DefaultTalusTan) / k_DegToRad;
    const float defaultScreeDeg = atan(Uniforms.DefaultScreeTan) / k_DegToRad;
    const float talusDeg = lerp(defaultTalusDeg, clamp(rec.Rock.z, 5.0, 82.0), contrast);
    const float screeDeg = lerp(defaultScreeDeg, clamp(rec.Color.w > 1.0 ? rec.Color.w : defaultScreeDeg, 5.0, 60.0), contrast);
    return float4(
        pow(max(rec.Rock.y, 1.0e-4), contrast),
        pow(max(rec.Rock.w, 1.0e-4), contrast),
        tan(talusDeg * k_DegToRad),
        tan(screeDeg * k_DegToRad));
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

// The rock under the layered cover. KMult is the strength of the rock at the surface when the first level started, so where the
// basement lay bare then, KMult is the basement's own strength already.
internal float4 BasementRockProps(StrataModel model, float cover_m)
{
    const StrataLayerRecord rec = model.Layers[min(model.Counts.y, 8u)];
    const float wasCovered = saturate(cover_m / k_BareCoverM);
    return float4(
        lerp(1.0, max(rec.Rock.y, 1.0e-4), wasCovered),
        lerp(1.0, max(rec.Rock.w, 1.0e-4), wasCovered),
        tan(clamp(rec.Rock.z, 5.0, 82.0) * k_DegToRad),
        tan(clamp(rec.Color.w > 1.0 ? rec.Color.w : (atan(Uniforms.DefaultScreeTan) / k_DegToRad), 5.0, 60.0) * k_DegToRad));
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
        StrataModel model = StrataModelIn[0];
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
        // spans |grad h| * dx of depth, so the rock properties are averaged over that footprint (plus a contact
        // ramp): a layer thinner than the cell blurs out, and only benches the grid resolves stay. A single sample
        // per cell turned near-flat layers into a terrace every two or three cells along each contour.
        const float meanThickM = StrataMeanThicknessM(model);
        const float depthJitterM = 0.6 * meanThickM * StrataJitter(u, Uniforms.DxM);
        const float footprintHalfM = (0.15 * meanThickM) + (0.5 * length(gradH - gradRise) * Uniforms.DxM);
        const float z = BedrockHIn[idx] - rise + depthJitterM;
        StrataSample sample = EvaluateStrata(model, u, z);
        const float2 bedSlope = (-sample.BeddingNormal.xy / max(sample.BeddingNormal.z, 1.0e-3)) + gradRise;
        sample.BeddingNormal = normalize(float3(-bedSlope, 1.0));
        layerIdx = sample.Layer;

        float4 props = StrataRockProps(model, u, z);

        for (int tap = -2; tap <= 2; ++tap)
        {
            if (tap != 0)
            {
                const float zTap = z + (0.5 * float(tap) * footprintHalfM);
                props += StrataRockProps(model, u, zTap);
            }
        }

        props *= 0.2;

        if (hasBasement)
        {
            const float cover = CoverThicknessIn[idx];
            const float coverLeft = (cover > 0.0) ? (cover - WearHIn[idx] + depthJitterM) : -footprintHalfM;
            const float bare = saturate(0.5 - (0.5 * coverLeft / footprintHalfM));
            props = lerp(props, BasementRockProps(model, cover), bare);
            layerIdx = (bare > 0.5) ? model.Counts.y : layerIdx;
        }

        kEff = kBase * props.x;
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
        const float tempC = Uniforms.SeaLevelTempC - (0.0065 * relH);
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
