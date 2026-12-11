implementing OceanDeferred;
__include OceanDeferredBindings;
__include OceanDeferredCommon;
// -------------------------------------------------------------------------------------------------
// 2. OceanHiZDownsampleCS
// Hierarchical Reverse-Z conservative depth downsampling.
// -------------------------------------------------------------------------------------------------

// dispatch ((Push.DstDimensions.x + 7) / 8, (Push.DstDimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void OceanHiZDownsampleCS(
    uint3 id : SV_DispatchThreadID,
    uniform HiZPushConstants Push)
{
    if (id.x >= Push.DstDimensions.x || id.y >= Push.DstDimensions.y)
    {
        return;
    }

    const uint2 srcBase = id.xy * 2u;
    const uint maxX = Push.SrcDimensions.x - 1u;
    const uint maxY = Push.SrcDimensions.y - 1u;

    const float d00 = SrcDepth.Load(int3(min(srcBase.x + 0u, maxX), min(srcBase.y + 0u, maxY), 0));
    const float d10 = SrcDepth.Load(int3(min(srcBase.x + 1u, maxX), min(srcBase.y + 0u, maxY), 0));
    const float d01 = SrcDepth.Load(int3(min(srcBase.x + 0u, maxX), min(srcBase.y + 1u, maxY), 0));
    const float d11 = SrcDepth.Load(int3(min(srcBase.x + 1u, maxX), min(srcBase.y + 1u, maxY), 0));

    const float nearestDepth = max(max(d00, d10), max(d01, d11));
    DstHiZMip[id.xy] = nearestDepth;
}
