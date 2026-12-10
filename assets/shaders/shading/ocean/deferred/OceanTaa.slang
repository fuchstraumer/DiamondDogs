implementing OceanDeferred;
__include OceanDeferredBindings;
__include OceanDeferredCommon;
// -------------------------------------------------------------------------------------------------
// 4. OceanTaaResolveCS
// Temporal Antialiasing with Karis weighting and YCoCg variance clipping.
// -------------------------------------------------------------------------------------------------

// dispatch ((Push.Dimensions.x + 7) / 8, (Push.Dimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void OceanTaaResolveCS(
    uint3 id : SV_DispatchThreadID,
    uniform TaaPushConstants Push)
{
    if (id.x >= Push.Dimensions.x || id.y >= Push.Dimensions.y)
    {
        return;
    }

    const int2 coord = int2(id.xy);
    const float4 currentColor = HdrLightingInput.Load(int3(coord, 0));

    if (Frame.UseTaa == 0u)
    {
        HdrResolvedOutput[coord] = currentColor;
        NextHistoryOutput[coord] = currentColor;
        return;
    }

    const float2 uv = (float2(coord) + 0.5f) * Push.InvDimensions;
    const float4 motionFoam = GBufferMotionFoam.Load(int3(coord, 0));
    const float2 motionUv = motionFoam.xy;
    const float2 historyUv = uv - motionUv;
    const bool offscreen = any(historyUv < float2(0.0f)) || any(historyUv > float2(1.0f));

    // Gather 3x3 neighborhood moments in YCoCg space
    float3 m1 = float3(0.0f);
    float3 m2 = float3(0.0f);

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            const int2 neighborCoord = clamp(coord + int2(dx, dy), int2(0), int2(Push.Dimensions - 1u));
            const float3 cRgb = HdrLightingInput.Load(int3(neighborCoord, 0)).rgb;
            const float3 cYCoCg = RgbToYCoCg(cRgb);
            m1 += cYCoCg;
            m2 += cYCoCg * cYCoCg;
        }
    }

    const float3 mu = m1 * (1.0f / 9.0f);
    const float3 sigma = sqrt(max(float3(0.0f), m2 * (1.0f / 9.0f) - mu * mu));
    const float gamma = 1.25f;
    const float3 boxMin = mu - gamma * sigma;
    const float3 boxMax = mu + gamma * sigma;

    float3 historyRgb = HistoryColorTexture.SampleLevel(LinearClampSampler, historyUv, 0.0f).rgb;
    float3 historyYCoCg = RgbToYCoCg(historyRgb);
    historyYCoCg = clamp(historyYCoCg, boxMin, boxMax);
    historyRgb = YCoCgToRgb(historyYCoCg);

    // Karis high-contrast luminance weighting
    const float lumWeights = dot(currentColor.rgb, float3(0.2722287f, 0.6740818f, 0.0536895f));
    const float histLumWeights = dot(historyRgb, float3(0.2722287f, 0.6740818f, 0.0536895f));
    const float wCurrent = 1.0f / (1.0f + max(0.0f, lumWeights));
    const float wHistory = 1.0f / (1.0f + max(0.0f, histLumWeights));

    const float alpha = (offscreen || Frame.UseTaa == 0u) ? 1.0f : clamp(Frame.TaaBlendAlpha, 0.01f, 0.5f);
    const float3 resolvedRgb = (currentColor.rgb * wCurrent * alpha + historyRgb * wHistory * (1.0f - alpha))
        / max(1e-5f, wCurrent * alpha + wHistory * (1.0f - alpha));

    HdrResolvedOutput[coord] = float4(resolvedRgb, 1.0f);
    NextHistoryOutput[coord] = float4(resolvedRgb, 1.0f);
}
