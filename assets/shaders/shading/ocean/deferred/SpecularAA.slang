implementing OceanDeferred;
__include OceanDeferredCommon;

// -------------------------------------------------------------------------------------------------
// 1. OceanSpecularAaCS
// Screen-Space Specular Normal Variance Antialiasing (Toksvig / Kaplanyan 2016).
// -------------------------------------------------------------------------------------------------

// dispatch ((Push.Dimensions.x + 7) / 8, (Push.Dimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void OceanSpecularAaCS(
    uint3 id : SV_DispatchThreadID,
    uniform SpecularAaPushConstants Push)
{
    if (id.x >= Push.Dimensions.x || id.y >= Push.Dimensions.y)
    {
        return;
    }

    const int2 coord = int2(id.xy);
    const float4 centerSample = GBufferNormalSigmaIn.Load(int3(coord, 0));

    if (Frame.UseSpecularAa == 0u)
    {
        GBufferNormalSigmaOut.Store(coord, centerSample);
        return;
    }

    const int2 xClamp = int2(max(0, coord.x - 1), min(int(Push.Dimensions.x) - 1, coord.x + 1));
    const int2 yClamp = int2(max(0, coord.y - 1), min(int(Push.Dimensions.y) - 1, coord.y + 1));

    const float4 leftSample = GBufferNormalSigmaIn.Load(int3(xClamp.x, coord.y, 0));
    const float4 rightSample = GBufferNormalSigmaIn.Load(int3(xClamp.y, coord.y, 0));
    const float4 downSample = GBufferNormalSigmaIn.Load(int3(coord.x, yClamp.x, 0));
    const float4 upSample = GBufferNormalSigmaIn.Load(int3(coord.x, yClamp.y, 0));

    const float2 dNx = 0.5f * (rightSample.xy - leftSample.xy);
    const float2 dNy = 0.5f * (upSample.xy - downSample.xy);

    const float strength = max(0.0f, Push.SpecularAaStrength);
    const float deltaSigmaX = strength * (dNx.x * dNx.x + dNy.x * dNy.x);
    const float deltaSigmaZ = strength * (dNx.y * dNx.y + dNy.y * dNy.y);

    const float2 filteredSigma = centerSample.zw + float2(deltaSigmaX, deltaSigmaZ);
    GBufferNormalSigmaOut.Store(coord, float4(centerSample.x, centerSample.y, filteredSigma.x, filteredSigma.y));
}
