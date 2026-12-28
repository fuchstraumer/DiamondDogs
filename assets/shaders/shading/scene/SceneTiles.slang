implementing SceneDeferred;
__include SceneDeferredBindings;

import SceneGBuffer;

// -------------------------------------------------------------------------------------------------
// 1. The GBuffer clear: a draw of zero vertices. The pass's clear loads do the work. The fragment shader exists only
// so that each colour slot has an output.
// -------------------------------------------------------------------------------------------------

[shader("vertex")]
float4 SceneGBufferClearVS() : SV_Position
{
    return float4(0.0f, 0.0f, 0.0f, 1.0f);
}

[shader("fragment")]
SceneGBufferOutput SceneGBufferClearFS(float4 position : SV_Position)
{
    SceneGBufferOutput output;
    output.BaseColorFlags = float4(0.0f);
    output.Normal = 0u;
    output.Material = float4(0.0f);
    output.Motion = float2(0.0f);
    output.ClassFlags = 0.0f;
    output.Emissive = float4(0.0f);
    return output;
}

// -------------------------------------------------------------------------------------------------
// 2. Tile classification
// -------------------------------------------------------------------------------------------------

[shader("compute")]
[numthreads(32, 1, 1)]
void SceneTileResetCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= k_SceneTileListCount)
    {
        return;
    }

    TileArgs.Store(id.x * k_TileArgsStride + 0u, 0u);
    TileArgs.Store(id.x * k_TileArgsStride + 1u, 0u);
    TileArgs.Store(id.x * k_TileArgsStride + 2u, 0u);
    TileArgs.Store(id.x * k_TileArgsStride + 3u, 0u);
}

groupshared Atomic<uint> s_ClassMask;

// One group per 8x8 tile. A class with no lighting pass yet is lit as the standard class.
// dispatch (Push.TileCounts.x, Push.TileCounts.y, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void SceneTileClassifyCS(
    uint3 groupId : SV_GroupID,
    uint3 threadId : SV_GroupThreadID,
    uint threadIndex : SV_GroupIndex,
    uniform SceneTilePushConstants Push)
{
    if (threadIndex == 0u)
    {
        s_ClassMask.store(0u);
    }

    GroupMemoryBarrierWithGroupSync();

    const uint2 pixel = groupId.xy * k_SceneTileSize + threadId.xy;

    if (all(pixel < Push.Dimensions))
    {
        const uint shadingClass = DecodeClass(GBufferClass.Load(int3(int2(pixel), 0)));
        const uint list = min(shadingClass, k_SceneTileListCount - 1u);
        s_ClassMask.or(1u << list);
    }

    GroupMemoryBarrierWithGroupSync();

    if (threadIndex != 0u)
    {
        return;
    }

    const uint mask = s_ClassMask.load();

    for (uint list = 0u; list < k_SceneTileListCount; ++list)
    {
        if ((mask & (1u << list)) == 0u)
        {
            continue;
        }

        const uint slot = TileArgs.Add(list * k_TileArgsStride, 1u);

        if (slot < k_SceneMaxTilesPerList)
        {
            TileLists[list * k_SceneMaxTilesPerList + slot] = groupId.x | (groupId.y << 16u);
        }
    }
}

// Turns each count into a 2D indirect dispatch of whole rows of k_TileGroupsPerRow groups.
[shader("compute")]
[numthreads(32, 1, 1)]
void SceneTileArgsCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= k_SceneTileListCount)
    {
        return;
    }

    const uint count = min(TileArgs.Load(id.x * k_TileArgsStride), k_SceneMaxTilesPerList);
    TileArgs.Store(id.x * k_TileArgsStride + 1u, min(count, k_TileGroupsPerRow));
    TileArgs.Store(id.x * k_TileArgsStride + 2u, (count + k_TileGroupsPerRow - 1u) / k_TileGroupsPerRow);
    TileArgs.Store(id.x * k_TileArgsStride + 3u, 1u);
}
