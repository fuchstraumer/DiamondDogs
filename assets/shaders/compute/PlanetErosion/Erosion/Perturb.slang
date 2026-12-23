implementing ErosionPatch;

// One-shot GPU initial relief perturbation (matches ApplyInitialPerturbation in ErosionCascade.cpp).
// Separable Gaussian-blurred white noise across 1..N octaves, unit-variance per octave,
// peak-normalized across the sum, and optionally scaled by coarse slope on fine cascade levels.

internal float PerturbHashFloat(int x, int y, uint seed)
{
    uint h = (uint(x) * 0x9E3779B1u) ^ (uint(y) * 0x85EBCA77u) ^ seed;
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return (float(h >> 8u) * (2.0f / 16777216.0f)) - 1.0f;
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionPerturbNoiseHCS(uint3 tid : SV_DispatchThreadID, uniform int radius, uniform uint seed, uniform float invTwoSigma2)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const int w = int(Uniforms.Width);
    const int x = int(tid.x);
    const int y = int(tid.y);

    float acc = 0.0f;
    float kSum = 0.0f;

    for (int k = -radius; k <= radius; ++k)
    {
        const float weight = exp(-float(k * k) * invTwoSigma2);
        const int sx = clamp(x + k, 0, w - 1);
        acc += weight * PerturbHashFloat(sx, y, seed);
        kSum += weight;
    }

    ScalarDstRW[CellIndex(tid.x, tid.y, Uniforms.Width)] = acc / max(kSum, 1.0e-12f);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionPerturbNoiseVCS(uint3 tid : SV_DispatchThreadID, uniform int radius, uniform float invTwoSigma2)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const int h = int(Uniforms.Height);
    const int y = int(tid.y);

    float acc = 0.0f;
    float kSum = 0.0f;

    for (int k = -radius; k <= radius; ++k)
    {
        const float weight = exp(-float(k * k) * invTwoSigma2);
        const int sy = clamp(y + k, 0, h - 1);
        acc += weight * ScalarSrcIn[CellIndex(tid.x, uint(sy), Uniforms.Width)];
        kSum += weight;
    }

    ScalarDstRW[CellIndex(tid.x, tid.y, Uniforms.Width)] = acc / max(kSum, 1.0e-12f);
}

// Up to 64 waves per 256-thread group (safe for wave sizes down to 4 lanes).
groupshared float gs_PerturbWaveSums[64];

internal float PerturbGroupSum(float value, uint tid)
{
    const float waveSum = WaveActiveSum(value);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = tid / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    if (WaveIsFirstLane())
    {
        gs_PerturbWaveSums[waveIdx] = waveSum;
    }

    GroupMemoryBarrierWithGroupSync();

    if (tid == 0u)
    {
        float total = 0.0f;

        for (uint w = 0u; w < waveCount; ++w)
        {
            total += gs_PerturbWaveSums[w];
        }

        gs_PerturbWaveSums[0] = total;
    }

    return gs_PerturbWaveSums[0];
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionPerturbSumSquaresCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    float v = 0.0f;

    if (tid.x < Uniforms.CellCount)
    {
        const float s = ScalarSrcIn[tid.x];
        v = s * s;
    }

    const float total = PerturbGroupSum(v, gtid.x);

    if (gtid.x == 0u)
    {
        ScalarDstRW[gid.x] = total;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionPerturbFinalizeSumCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform uint cellCount)
{
    float acc = 0.0f;

    for (uint i = gtid.x; i < partialCount; i += 256u)
    {
        acc += ScalarSrcIn[i];
    }

    const float total = PerturbGroupSum(acc, gtid.x);

    if (gtid.x == 0u)
    {
        const float meanSq = max(total / max(float(cellCount), 1.0f), 1.0e-24f);
        PerturbStatsRW[0] = 1.0f / sqrt(meanSq);
        PerturbMaxBitsRW[0] = 0u;
    }
}

[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionPerturbAccumCS(uint3 tid : SV_DispatchThreadID, uniform float weight, uniform uint clearFirst, uniform uint updateMax)
{
    uint localMaxBits = 0u;

    if (tid.x < Uniforms.CellCount)
    {
        const float invStd = PerturbStatsIn[0];
        const float contrib = ScalarSrcIn[tid.x] * invStd * weight;
        const float prev = (clearFirst != 0u) ? 0.0f : PerturbAccumRW[tid.x];
        const float next = prev + contrib;
        PerturbAccumRW[tid.x] = next;
        // IEEE-754 non-negative float bits preserve numeric order under uint max.
        localMaxBits = asuint(abs(next));
    }

    if (updateMax != 0u)
    {
        const uint waveMaxBits = WaveActiveMax(localMaxBits);

        if (WaveIsFirstLane())
        {
            InterlockedMax(PerturbMaxBitsRW[0], waveMaxBits);
        }
    }
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionPerturbApplyCS(uint3 tid : SV_DispatchThreadID,
                           uniform float perturbM,
                           uniform float minLand,
                           uniform float invTwoDx,
                           uniform uint applySlopeScale)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);
    const float baseH = BedrockSrcIn[idx];

    if (tid.x == 0u || tid.y == 0u || tid.x + 1u >= Uniforms.Width || tid.y + 1u >= Uniforms.Height)
    {
        BedrockDstRW[idx] = baseH;
        return;
    }

    if (OceanBaseIn[idx] <= (-1.0e30f * 0.5f) && baseH >= minLand)
    {
        float relief = 1.0f;

        if (applySlopeScale != 0u)
        {
            const float sx = (BedrockSrcIn[idx + 1u] - BedrockSrcIn[idx - 1u]) * invTwoDx;
            const float sy = (BedrockSrcIn[idx + Uniforms.Width] - BedrockSrcIn[idx - Uniforms.Width]) * invTwoDx;
            relief = clamp(0.3f + (5.0f * sqrt((sx * sx) + (sy * sy))), 0.3f, 2.5f);
        }

        const float maxAbs = max(asfloat(PerturbMaxBitsIn[0]), 1.0e-12f);
        const float delta = (PerturbAccumIn[idx] / maxAbs) * perturbM * relief;
        BedrockDstRW[idx] = max(minLand, baseH + delta);
    }
    else
    {
        BedrockDstRW[idx] = baseH;
    }
}
