implementing ErosionPatch;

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

    if (IsOceanCell(oceanBase))
    {
        bed = oceanBase + CurrentSeaLevelM();
        sed = 0.0;
    }
    else if (!IsBorderCell(x, y, Uniforms.Width, Uniforms.Height))
    {
        bed += UpliftRateIn[idx] * Uniforms.UpliftScale * Uniforms.DtYr;
    }

    BedrockDstRW[idx] = bed;
    SedimentDstRW[idx] = sed;
    TotalHRW[idx] = bed + sed + ice;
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
        const StrataModel model = StrataModelIn[0];
        const float2 u = float2(
            Uniforms.OriginXM + (float(x) * Uniforms.DxM),
            Uniforms.OriginYM + (float(y) * Uniforms.DxM));
        const float z = BedrockHIn[idx];
        const StrataSample sample = EvaluateStrata(model, u, z);
        layerIdx = sample.Layer;

        const uint clampedLayer = min(layerIdx, 8u);
        const StrataLayerRecord rec = model.Layers[clampedLayer];
        kEff = kBase * max(rec.Rock.y, 1.0e-4);
        dEff = Uniforms.BaseDiffusivity * max(rec.Rock.w, 1.0e-4);
        tanTalus = tan(clamp(rec.Rock.z, 5.0, 82.0) * k_DegToRad);
        tanScree = tan(clamp(rec.Color.w > 1.0 ? rec.Color.w : 35.0, 5.0, 60.0) * k_DegToRad);

        // Dip-slope talus cap: where bedding dips toward the open downhill slope face,
        // cap the bedrock talus angle at the bedding dip (matches e0_reference.py).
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
        kEff *= (1.0 + (1.25 * frost));
        dEff *= (1.0 + (0.60 * frost));
        tanTalus *= (1.0 - (0.15 * frost));
    }

    RockPropsRW[idx] = float4(kEff, dEff, tanTalus, tanScree);
    RockLayerRW[idx] = layerIdx;
}

// Counts the steps started. One thread, one writer: Loom orders every reader of StepState after it.
[shader("compute")]
[numthreads(1, 1, 1)]
void ErosionStepAdvanceCS(uint3 tid : SV_DispatchThreadID)
{
    StepStateRW[0] = StepStateRW[0] + 1u;
}
