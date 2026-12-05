implementing PlanetLab;
__include Core.Bindings;

// Subgroup-capability helpers gated by SUBGROUP_CAP:
//   SUBGROUP_CAP == 0u : pure groupshared reductions/scans/broadcasts (no wave intrinsics in SPIR-V).
//   SUBGROUP_CAP >= 1u : baseline Vulkan 1.1+ / WebGPU subgroups subset, with groupshared fallback when
//                        WaveGetLaneCount() < 32u on [numthreads(32, 1, 1)] passes.
// Slang strips unused groupshared arrays per entry point, so passes that do not call Group32* / Group64*
// pay zero LDS.

groupshared uint SharedGroup32Scratch[32];
groupshared float3 SharedGroup64Float3[64];
groupshared float SharedGroup64Float[64];
groupshared uint SharedGroup64Uint[64];

// =============================================================================
// 1. Uniform-control-flow [numthreads(32, 1, 1)] helpers
// =============================================================================

internal uint Group32ReduceSum(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveSum(value);
        }
    }

    SharedGroup32Scratch[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 16u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup32Scratch[lane] += SharedGroup32Scratch[lane + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint result = SharedGroup32Scratch[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal uint Group32PrefixSum(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WavePrefixSum(value);
        }
    }

    SharedGroup32Scratch[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint offset = 1u; offset < 32u; offset <<= 1u)
    {
        const uint addend = (lane >= offset) ? SharedGroup32Scratch[lane - offset] : 0u;
        GroupMemoryBarrierWithGroupSync();
        SharedGroup32Scratch[lane] += addend;
        GroupMemoryBarrierWithGroupSync();
    }

    const uint exclusive = (lane > 0u) ? SharedGroup32Scratch[lane - 1u] : 0u;
    GroupMemoryBarrierWithGroupSync();
    return exclusive;
}

internal uint Group32ReduceMin(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveMin(value);
        }
    }

    SharedGroup32Scratch[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 16u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup32Scratch[lane] = min(SharedGroup32Scratch[lane], SharedGroup32Scratch[lane + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint result = SharedGroup32Scratch[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal uint Group32ReduceMax(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveMax(value);
        }
    }

    SharedGroup32Scratch[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 16u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup32Scratch[lane] = max(SharedGroup32Scratch[lane], SharedGroup32Scratch[lane + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint result = SharedGroup32Scratch[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal uint Group32ReduceBitOr(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveBitOr(value);
        }
    }

    SharedGroup32Scratch[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 16u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup32Scratch[lane] |= SharedGroup32Scratch[lane + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const uint result = SharedGroup32Scratch[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal bool Group32AnyTrue(uint lane, bool value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveAnyTrue(value);
        }
    }

    return Group32ReduceBitOr(lane, value ? 1u : 0u) != 0u;
}

internal uint Group32CountBits(uint lane, bool value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveActiveCountBits(value);
        }
    }

    return Group32ReduceSum(lane, value ? 1u : 0u);
}

internal uint Group32BroadcastFirst(uint lane, uint value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        if (WaveGetLaneCount() >= 32u)
        {
            return WaveReadLaneFirst(value);
        }
    }

    if (lane == 0u)
    {
        SharedGroup32Scratch[0u] = value;
    }

    GroupMemoryBarrierWithGroupSync();
    const uint result = SharedGroup32Scratch[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal bool Group32BroadcastFirstBool(uint lane, bool value)
{
    return Group32BroadcastFirst(lane, value ? 1u : 0u) != 0u;
}

// =============================================================================
// 2. Uniform-control-flow [numthreads(64, 1, 1)] helpers
// =============================================================================

internal float3 Group64ReduceSumFloat3(uint lane, float3 value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSize = WaveGetLaneCount();
        const uint waveCount = (64u + waveSize - 1u) / waveSize;
        const uint waveIndex = lane / waveSize;
        const float3 waveSum = WaveActiveSum(value);

        if (WaveIsFirstLane())
        {
            SharedGroup64Float3[waveIndex] = waveSum;
        }

        GroupMemoryBarrierWithGroupSync();

        if (lane == 0u)
        {
            float3 sum = float3(0.0f, 0.0f, 0.0f);
            for (uint w = 0u; w < waveCount; ++w)
            {
                sum += SharedGroup64Float3[w];
            }

            SharedGroup64Float3[0u] = sum;
        }

        GroupMemoryBarrierWithGroupSync();
        const float3 result = SharedGroup64Float3[0u];
        GroupMemoryBarrierWithGroupSync();
        return result;
    }

    SharedGroup64Float3[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup64Float3[lane] += SharedGroup64Float3[lane + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const float3 result = SharedGroup64Float3[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal float Group64ReduceMinFloat(uint lane, float value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSize = WaveGetLaneCount();
        const uint waveCount = (64u + waveSize - 1u) / waveSize;
        const uint waveIndex = lane / waveSize;
        const float waveMin = WaveActiveMin(value);

        if (WaveIsFirstLane())
        {
            SharedGroup64Float[waveIndex] = waveMin;
        }

        GroupMemoryBarrierWithGroupSync();

        if (lane == 0u)
        {
            float minValue = SharedGroup64Float[0u];
            for (uint w = 1u; w < waveCount; ++w)
            {
                minValue = min(minValue, SharedGroup64Float[w]);
            }

            SharedGroup64Float[0u] = minValue;
        }

        GroupMemoryBarrierWithGroupSync();
        const float result = SharedGroup64Float[0u];
        GroupMemoryBarrierWithGroupSync();
        return result;
    }

    SharedGroup64Float[lane] = value;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup64Float[lane] = min(SharedGroup64Float[lane], SharedGroup64Float[lane + stride]);
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const float result = SharedGroup64Float[0u];
    GroupMemoryBarrierWithGroupSync();
    return result;
}

internal bool Group64AnyTrue(uint lane, bool value)
{
    if (SUBGROUP_CAP >= 1u)
    {
        const uint waveSize = WaveGetLaneCount();
        const uint waveCount = (64u + waveSize - 1u) / waveSize;
        const uint waveIndex = lane / waveSize;
        const bool waveAny = WaveActiveAnyTrue(value);

        if (WaveIsFirstLane())
        {
            SharedGroup64Uint[waveIndex] = waveAny ? 1u : 0u;
        }

        GroupMemoryBarrierWithGroupSync();

        if (lane == 0u)
        {
            uint anyValue = 0u;
            for (uint w = 0u; w < waveCount; ++w)
            {
                anyValue |= SharedGroup64Uint[w];
            }

            SharedGroup64Uint[0u] = anyValue;
        }

        GroupMemoryBarrierWithGroupSync();
        const bool result = SharedGroup64Uint[0u] != 0u;
        GroupMemoryBarrierWithGroupSync();
        return result;
    }

    SharedGroup64Uint[lane] = value ? 1u : 0u;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (lane < stride)
        {
            SharedGroup64Uint[lane] |= SharedGroup64Uint[lane + stride];
        }

        GroupMemoryBarrierWithGroupSync();
    }

    const bool result = SharedGroup64Uint[0u] != 0u;
    GroupMemoryBarrierWithGroupSync();
    return result;
}
