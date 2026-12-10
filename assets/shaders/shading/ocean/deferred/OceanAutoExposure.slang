implementing OceanDeferred;
__include OceanDeferredBindings;
__include OceanDeferredCommon;

// -------------------------------------------------------------------------------------------------
// 5. OceanAutoExposureCS
// Log2 luminance reduction and exponential eye adaptation.
// -------------------------------------------------------------------------------------------------

internal uint2 ExposureTileCounts(uint2 dimensions)
{
    return (dimensions + (k_ExposureTileSize - 1u).xx) / k_ExposureTileSize;
}

// stage 1: one thread per pixel, one partial sum per 16x16 tile. dispatch over the HDR image
[shader("compute")]
[numthreads(16, 16, 1)]
void OceanExposureReduceCS(
    uint3 dispatchId : SV_DispatchThreadID,
    uint3 groupId : SV_GroupID,
    uint3 groupThreadId : SV_GroupThreadID,
    uniform AutoExposurePushConstants Push)
{
    const uint threadIdx = groupThreadId.y * 16u + groupThreadId.x;
    float logLum = 0.0f;

    if (all(dispatchId.xy < Push.Dimensions))
    {
        const float3 rgb = HdrResolvedInput.Load(int3(dispatchId.xy, 0)).rgb;
        const float lum = dot(rgb, float3(0.2722287f, 0.6740818f, 0.0536895f));
        logLum = clamp(log2(max(1e-4f, lum)), Push.MinLogLum, Push.MaxLogLum);
    }

    s_SharedLogLum[threadIdx] = logLum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (threadIdx < stride)
        {
            s_SharedLogLum[threadIdx] += s_SharedLogLum[threadIdx + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint tileIndex = groupId.y * ExposureTileCounts(Push.Dimensions).x + groupId.x;

    if ((threadIdx == 0u) && (tileIndex < k_MaxExposureTiles))
    {
        ExposurePartials[tileIndex] = s_SharedLogLum[0];
    }
}

// stage 2: one group sums the tile partials and adapts. dispatch (1, 1, 1)
[shader("compute")]
[numthreads(16, 16, 1)]
void OceanAutoExposureCS(
    uint3 groupThreadId : SV_GroupThreadID,
    uniform AutoExposurePushConstants Push)
{
    const uint threadIdx = groupThreadId.y * 16u + groupThreadId.x;
    const uint2 tileCounts = ExposureTileCounts(Push.Dimensions);
    const uint tileCount = min(tileCounts.x * tileCounts.y, k_MaxExposureTiles);
    float threadSum = 0.0f;

    for (uint tile = threadIdx; tile < tileCount; tile += 256u)
    {
        threadSum += ExposurePartials[tile];
    }

    s_SharedLogLum[threadIdx] = threadSum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (threadIdx < stride)
        {
            s_SharedLogLum[threadIdx] += s_SharedLogLum[threadIdx + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (threadIdx == 0u)
    {
        const float totalPixels = float(Push.Dimensions.x * Push.Dimensions.y);
        const float avgLogLum = s_SharedLogLum[0] / max(1.0f, totalPixels);
        const float targetLum = exp2(avgLogLum);

        const float4 prevState = ExposureStateBuffer[0];
        const float prevAdaptedLum = (prevState.x > 1e-4f) ? prevState.x : targetLum;

        const float speed = max(0.01f, Push.AdaptationSpeed);
        // the history term decays to exactly 0 at a large speed, so the result is then exactly the target
        const float adaptedLum = targetLum + (prevAdaptedLum - targetLum) * exp(-Push.DeltaTime * speed);

        const float targetEv = log2(max(1e-4f, targetLum * 8.0f));
        const float adaptedEv = log2(max(1e-4f, adaptedLum * 8.0f));

        ExposureStateBuffer[0] = float4(adaptedLum, targetEv, adaptedEv, avgLogLum);

        // the adapted average luminance maps to middle gray
        CompositeExposureEv[0] = log2(k_MiddleGray / adaptedLum) + Push.CompensationEv;
    }
}
