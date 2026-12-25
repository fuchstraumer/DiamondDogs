module SolverReductions;
import LodestoneBuffers;
import SolverDoubleFloat;

// Deterministic two-pass workgroup reduction helpers for 256-thread dispatches.
// Standard float reductions reduce within each wave first and then across waves.
// Dekker-compensated float2 reductions use a fixed-order groupshared tree so the low limb is preserved.

public static const uint k_SolverReduceThreads = 256u;
internal static const uint k_SolverMaxWaveCount = 64u;

groupshared float gs_SolverReduceFloat[k_SolverMaxWaveCount];
groupshared float2 gs_SolverReduceDf[k_SolverMaxWaveCount];

public float SolverDot1(float a, float b)
{
    return a * b;
}

public float SolverDot2(float2 a, float2 b)
{
    return dot(a, b);
}

public float SolverDot3(float3 a, float3 b)
{
    return dot(a, b);
}

public float2 SolverDot1Df(float a, float b)
{
    return DfTwoProd(a, b);
}

public float2 SolverDot2Df(float2 a, float2 b)
{
    return DfAdd(DfTwoProd(a.x, b.x), DfTwoProd(a.y, b.y));
}

public float2 SolverDot3Df(float3 a, float3 b)
{
    const float2 xy = DfAdd(DfTwoProd(a.x, b.x), DfTwoProd(a.y, b.y));
    return DfAdd(xy, DfTwoProd(a.z, b.z));
}

// Reduces `value` across a 256-thread workgroup using wave-first reduction.
// Returns the workgroup total on thread 0; other threads return 0.
public float SolverWorkgroupSumFloat(float value, uint gtid)
{
    const float waveSum = WaveActiveSum(value);
    const uint waveLane = WaveGetLaneIndex();
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = gtid / waveSize;
    const uint waveCount = (k_SolverReduceThreads + waveSize - 1u) / waveSize;

    if (waveLane == 0u)
    {
        gs_SolverReduceFloat[waveIdx] = waveSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid == 0u)
    {
        float total = 0.0f;

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_SolverReduceFloat[w];
        }

        return total;
    }

    return 0.0f;
}

// Reduces a Dekker double-float `value` across a 256-thread workgroup using wave shuffles first,
// then combines per-wave totals with one workgroup barrier (8 barriers -> 1).
// Returns the compensated workgroup total on thread 0; other threads return (0, 0).
public float2 SolverWorkgroupSumDf(float2 value, uint gtid)
{
    const uint waveLane = WaveGetLaneIndex();
    const uint waveSize = WaveGetLaneCount();
    const uint waveIdx = gtid / waveSize;
    const uint waveCount = (k_SolverReduceThreads + waveSize - 1u) / waveSize;

    float2 acc = value;

    for (uint offset = waveSize >> 1u; offset > 0u; offset >>= 1u)
    {
        const uint srcLane = min(waveLane + offset, waveSize - 1u);
        const float2 peer = WaveReadLaneAt(acc, srcLane);

        if (waveLane < offset)
        {
            acc = DfAdd(acc, peer);
        }
    }

    if (waveLane == 0u)
    {
        gs_SolverReduceDf[waveIdx] = acc;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid == 0u)
    {
        float2 total = gs_SolverReduceDf[0];

        for (uint w = 1u; w < waveCount; ++w)
        {
            total = DfAdd(total, gs_SolverReduceDf[w]);
        }

        return total;
    }

    return float2(0.0f, 0.0f);
}

// Pass-2 reduction finish over float partials. Returns the total on thread 0.
public float SolverFinishSumFloat(ReadBuffer<float> partial_in, uint partial_count, uint gtid)
{
    float acc = 0.0f;

    for (uint idx = gtid; idx < partial_count; idx += k_SolverReduceThreads)
    {
        acc += partial_in[idx];
    }

    return SolverWorkgroupSumFloat(acc, gtid);
}

// Pass-2 reduction finish over Dekker float2 partials. Returns the compensated total on thread 0.
public float2 SolverFinishSumDf(ReadBuffer<float2> partial_in, uint partial_count, uint gtid)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint idx = gtid; idx < partial_count; idx += k_SolverReduceThreads)
    {
        acc = DfAdd(acc, partial_in[idx]);
    }

    return SolverWorkgroupSumDf(acc, gtid);
}

// Pass-2 compensated reduction finish over float partials. Returns the compensated total on thread 0.
public float2 SolverFinishSumFloatToDf(StructuredBuffer<float> partial_in, uint partial_count, uint gtid)
{
    float2 acc = float2(0.0f, 0.0f);

    for (uint idx = gtid; idx < partial_count; idx += k_SolverReduceThreads)
    {
        acc = DfAddScalar(acc, partial_in[idx]);
    }

    return SolverWorkgroupSumDf(acc, gtid);
}
