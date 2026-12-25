implementing ErosionPatch;

// One-shot GPU amplification pre-passes: folds that grow while the crust is squeezed, rolling plains, zero mean.
// Runs once before step 0 on Level 0 in world coordinates so fields are seamless across global tiles.

internal uint AmpCellIndex(int2 p)
{
    return CellIndex(uint(p.x), uint(p.y), Uniforms.Width);
}

internal bool AmpIsOcean(uint idx)
{
    return IsOceanCell(OceanBaseIn[idx]);
}

internal uint AmpHash2D(int2 p, uint seed)
{
    uint h = uint(p.x) * 374761393u ^ uint(p.y) * 668265263u ^ seed * 2246822519u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    return h ^ (h >> 16u);
}

internal float AmpHashFloat(int2 p, uint seed)
{
    return float(AmpHash2D(p, seed) & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

internal float2 AmpHashGrad(int2 p, uint seed)
{
    float ang = AmpHashFloat(p, seed) * 6.28318530718f;
    return float2(cos(ang), sin(ang));
}

internal float AmpGradNoise2D(float2 pos, uint seed)
{
    int2 i = int2(floor(pos));
    float2 f = pos - float2(i);
    float2 u = f * f * (3.0f - 2.0f * f);

    float n00 = dot(AmpHashGrad(i + int2(0, 0), seed), f - float2(0.0f, 0.0f));
    float n10 = dot(AmpHashGrad(i + int2(1, 0), seed), f - float2(1.0f, 0.0f));
    float n01 = dot(AmpHashGrad(i + int2(0, 1), seed), f - float2(0.0f, 1.0f));
    float n11 = dot(AmpHashGrad(i + int2(1, 1), seed), f - float2(1.0f, 1.0f));

    return lerp(lerp(n00, n10, u.x), lerp(n01, n11, u.x), u.y) * 2.0f;
}

// Growing folds: the patch tool gives the rate for each cell. Basin fill is squeezed too, so it folds like the rock.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpFoldsCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = AmpCellIndex(int2(tid.xy));

    if (AmpIsOcean(idx))
    {
        ScalarDstRW[idx] = 0.0f;
        return;
    }

    ScalarDstRW[idx] = AmpUniforms.FoldShare * AmpFoldGrowthIn[idx];
}

// F2: rolling plains rises (60 km + 140 km world-space gradient noise, positive part), added to the local zero-mean
// fold delta.
// It runs after the local zero-mean blur: that blur is a high-pass near 25 km, and it turned broad swells into pits.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpPlainsCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);
    float acc = ScalarSrcIn[idx];

    if (AmpIsOcean(idx) || AmpUniforms.PlainsURel <= 0.0f)
    {
        ScalarDstRW[idx] = acc;
        return;
    }

    // Local roughness over 20 km window using 7x7 strided samples of BedrockSrcIn
    float halfWinPx = max(3.0f, 10000.0f * Uniforms.InvDxM);
    float stridePx = halfWinPx / 3.0f;
    // Heights are summed relative to the centre cell: absolute h^2 near 4 km is 1.6e7, where float cancellation in
    // sumH2/cnt - meanH^2 is a few m^2.
    const float refH = BedrockSrcIn[idx];
    float sumH = 0.0f;
    float sumH2 = 0.0f;
    float cnt = 0.0f;

    for (int sy = -3; sy <= 3; ++sy)
    {
        int ny = clamp(p.y + int(round(float(sy) * stridePx)), 0, int(Uniforms.Height) - 1);
        for (int sx = -3; sx <= 3; ++sx)
        {
            int nx = clamp(p.x + int(round(float(sx) * stridePx)), 0, int(Uniforms.Width) - 1);
            float h = BedrockSrcIn[AmpCellIndex(int2(nx, ny))] - refH;
            sumH += h;
            sumH2 += h * h;
            cnt += 1.0f;
        }
    }

    float meanH = sumH / cnt;
    float stdH = sqrt(max(sumH2 / cnt - meanH * meanH, 0.0f));
    float bandStrength = AmpBandStrengthIn[idx];

    // Soft gate: a hard edge in U makes a step in the relief.
    float plainsGate = (1.0f - smoothstep(80.0f, 160.0f, stdH)) * (1.0f - smoothstep(0.10f, 0.25f, bandStrength));
    if (plainsGate > 0.0f)
    {
        float basinDamp = 1.0f - smoothstep(0.2f, 1.0f, AmpBasinFillIn[idx]);
        float2 worldPosM = float2(Uniforms.OriginXM + float(p.x) * Uniforms.DxM,
                                  Uniforms.OriginYM + float(p.y) * Uniforms.DxM);
        float n60 = AmpGradNoise2D(worldPosM * (1.0f / 60000.0f), AmpUniforms.Seed ^ 0xF260u);
        float n140 = AmpGradNoise2D(worldPosM * (1.0f / 140000.0f), AmpUniforms.Seed ^ 0xF140u);
        // Rises only: troughs sank plains with no uplift of their own by hundreds of metres and drowned their coasts.
        // The exact land-mean pass spreads the offset thinly over the whole patch.
        float rolling = max(0.6f * n60 + 0.4f * n140, 0.0f) * 0.4f;
        acc += AmpUniforms.PlainsURel * AmpUniforms.PlainsURefMYr * rolling * basinDamp * plainsGate;
    }

    ScalarDstRW[idx] = acc;
}

// Separable horizontal Gaussian blur of (field * land, land) for LD9 smooth zero-mean.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpBlurHCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);
    int r = int(AmpUniforms.BlurRadiusPx);
    float inv2Sig2 = 0.5f / max(AmpUniforms.BlurSigmaPx * AmpUniforms.BlurSigmaPx, 1.0f);

    float sumF = 0.0f;
    float sumM = 0.0f;

    for (int dx = -r; dx <= r; ++dx)
    {
        int nx = clamp(p.x + dx, 0, int(Uniforms.Width) - 1);
        uint nIdx = AmpCellIndex(int2(nx, p.y));
        float w = exp(-float(dx * dx) * inv2Sig2);
        float m = AmpIsOcean(nIdx) ? 0.0f : 1.0f;
        sumF += ScalarSrcIn[nIdx] * m * w;
        sumM += m * w;
    }

    ScalarDstRW[idx] = sumF;
    SedimentDstRW[idx] = sumM;
}

// Separable vertical Gaussian blur + subtract local mean -> write local zero-mean uplift delta to ScalarDstRW.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpBlurVUpliftCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);

    if (AmpIsOcean(idx) || IsBorderCell(tid.x, tid.y, Uniforms.Width, Uniforms.Height))
    {
        ScalarDstRW[idx] = 0.0f;
        return;
    }

    int r = int(AmpUniforms.BlurRadiusPx);
    float inv2Sig2 = 0.5f / max(AmpUniforms.BlurSigmaPx * AmpUniforms.BlurSigmaPx, 1.0f);

    float sumF = 0.0f;
    float sumM = 0.0f;

    for (int dy = -r; dy <= r; ++dy)
    {
        int ny = clamp(p.y + dy, 0, int(Uniforms.Height) - 1);
        uint nIdx = AmpCellIndex(int2(p.x, ny));
        float w = exp(-float(dy * dy) * inv2Sig2);
        sumF += ScalarSrcIn[nIdx] * w;
        sumM += SedimentSrcIn[nIdx] * w;
    }

    float localMean = sumF / max(sumM, 1.0e-6f);
    ScalarDstRW[idx] = BedrockSrcIn[idx] - localMean;
}

groupshared float gs_AmpWaveSum[64];
groupshared float gs_AmpWaveCnt[64];

// Reduce (sumDelta, landCount) per 16x16 tile into ScalarDstRW[2*g + 0..1] for exact land-mean U conservation.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpUpliftMeanTileCS(uint3 tid : SV_DispatchThreadID,
                                uint3 gid : SV_GroupID,
                                uint gindex : SV_GroupIndex,
                                uniform uint groupsX)
{
    const bool inside = (tid.x < Uniforms.Width) && (tid.y < Uniforms.Height);
    float val = 0.0f;
    float cnt = 0.0f;

    if (inside)
    {
        const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);

        if (!AmpIsOcean(idx) && !IsBorderCell(tid.x, tid.y, Uniforms.Width, Uniforms.Height))
        {
            val = ScalarSrcIn[idx];
            cnt = 1.0f;
        }
    }

    const float waveSum = WaveActiveSum(val);
    const float waveCnt = WaveActiveSum(cnt);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = gindex / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    if (WaveIsFirstLane())
    {
        gs_AmpWaveSum[waveIdx] = waveSum;
        gs_AmpWaveCnt[waveIdx] = waveCnt;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gindex == 0u)
    {
        float totalSum = 0.0f;
        float totalCnt = 0.0f;

        for (uint w = 0u; w < waveCount; ++w)
        {
            totalSum += gs_AmpWaveSum[w];
            totalCnt += gs_AmpWaveCnt[w];
        }

        const uint gIdx = (gid.y * groupsX) + gid.x;
        ScalarDstRW[gIdx * 2u] = totalSum;
        ScalarDstRW[(gIdx * 2u) + 1u] = totalCnt;
    }
}

// Subtract exact global land mean of the uplift delta so SumULand is conserved to float round-off.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpUpliftApplyCS(uint3 tid : SV_DispatchThreadID,
                             uint gindex : SV_GroupIndex,
                             uniform uint groupCount)
{
    float partSum = 0.0f;
    float partCnt = 0.0f;

    for (uint g = gindex; g < groupCount; g += 256u)
    {
        partSum += ScalarSrcIn[g * 2u];
        partCnt += ScalarSrcIn[(g * 2u) + 1u];
    }

    const float waveSum = WaveActiveSum(partSum);
    const float waveCnt = WaveActiveSum(partCnt);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = gindex / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    if (WaveIsFirstLane())
    {
        gs_AmpWaveSum[waveIdx] = waveSum;
        gs_AmpWaveCnt[waveIdx] = waveCnt;
    }

    GroupMemoryBarrierWithGroupSync();

    float totalSum = 0.0f;
    float totalCnt = 0.0f;

    for (uint w = 0u; w < waveCount; ++w)
    {
        totalSum += gs_AmpWaveSum[w];
        totalCnt += gs_AmpWaveCnt[w];
    }

    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);

    if (AmpIsOcean(idx) || IsBorderCell(tid.x, tid.y, Uniforms.Width, Uniforms.Height))
    {
        return;
    }

    const float meanDelta = (totalCnt > 0.0f) ? (totalSum / totalCnt) : 0.0f;
    UpliftRateRW[idx] += BedrockSrcIn[idx] - meanDelta;
}
