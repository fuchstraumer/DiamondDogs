implementing ErosionPatch;

// One-shot GPU amplification pre-passes (A1-A3 fold fabric, F2 rolling plains, F3 volcanoes, LD9 zero-mean).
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

internal float AmpGaborOctave(float2 worldPosM, float2 strikeVec, float waveM, float aspect, uint seed)
{
    float sigmaAcross = 0.55f * waveM;
    float sigmaAlong = sigmaAcross * aspect;
    float stepM = max(0.75f * waveM, 4.0f * Uniforms.DxM);
    float invStep = 1.0f / stepM;
    float kNum = 6.28318530718f / waveM;
    float inv2Sa2 = 0.5f / (sigmaAlong * sigmaAlong);
    float inv2Sc2 = 0.5f / (sigmaAcross * sigmaAcross);

    // Across-strike unit vector perpendicular to strikeVec
    float2 acrossVec = float2(-strikeVec.y, strikeVec.x);

    int2 baseCell = int2(floor(worldPosM * invStep));
    int reach = clamp(int(ceil(2.2f * sigmaAlong * invStep)), 1, 5);

    float field = 0.0f;
    float weightSum = 0.0f;

    for (int dy = -reach; dy <= reach; ++dy)
    {
        for (int dx = -reach; dx <= reach; ++dx)
        {
            int2 cell = baseCell + int2(dx, dy);
            float jx = (AmpHashFloat(cell, seed ^ 0x11u) - 0.5f) * 0.9f;
            float jy = (AmpHashFloat(cell, seed ^ 0x22u) - 0.5f) * 0.9f;
            float2 centerM = (float2(cell) + float2(0.5f + jx, 0.5f + jy)) * stepM;
            float2 d = worldPosM - centerM;

            float along = dot(d, strikeVec);
            float across = dot(d, acrossVec);
            float env = exp(-(along * along * inv2Sa2 + across * across * inv2Sc2));
            float phase = AmpHashFloat(cell, seed ^ 0x33u) * 6.28318530718f;
            field += env * cos(kNum * across + phase);
            weightSum += env * env;
        }
    }

    return field / sqrt(max(weightSum, 1.0e-8f));
}

internal float AmpGaborField(float2 worldPosM, float2 strikeVec, float wavelengthKm)
{
    float waveM = max(wavelengthKm * 1000.0f, 4.0f * Uniforms.DxM);

    // Analytical 2-octave smooth domain warp in world metres
    float2 warped = worldPosM;
    if (AmpUniforms.WarpKm > 0.0f && AmpUniforms.WarpWavelengthKm > 0.0f)
    {
        float invWarp = 1.0f / (AmpUniforms.WarpWavelengthKm * 1000.0f);
        float ampM = AmpUniforms.WarpKm * 1000.0f;
        float wx = AmpGradNoise2D(worldPosM * invWarp, AmpUniforms.Seed ^ 0x51A7u)
                 + 0.4f * AmpGradNoise2D(worldPosM * invWarp * 2.1f, AmpUniforms.Seed ^ 0x9E37u);
        float wy = AmpGradNoise2D(worldPosM * invWarp + float2(17.3f, 9.1f), AmpUniforms.Seed ^ 0x7F4Au)
                 + 0.4f * AmpGradNoise2D(worldPosM * invWarp * 2.1f + float2(5.2f, 13.7f), AmpUniforms.Seed ^ 0x3C6Eu);
        warped += float2(wx, wy) * (ampM * 0.7f);
    }

    float o0 = AmpGaborOctave(warped, strikeVec, waveM, AmpUniforms.Aspect, AmpUniforms.Seed ^ 0x101u);
    float o1 = AmpGaborOctave(warped, strikeVec, 0.55f * waveM, AmpUniforms.Aspect, AmpUniforms.Seed ^ 0x202u);
    float o2 = AmpGaborOctave(warped, strikeVec, 0.30f * waveM, AmpUniforms.Aspect, AmpUniforms.Seed ^ 0x303u);

    return (o0 + 0.45f * o1 + 0.20f * o2) * (1.0f / 1.11467f);
}

// A1 + A2 + A3: oriented Gabor fold fabric, strike-aligned segment mask, and old-belt K boost.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpGaborCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);

    if (AmpIsOcean(idx))
    {
        ScalarDstRW[idx] = 0.0f;
        return;
    }

    float se = AmpStrikeEIn[idx];
    float sn = AmpStrikeNIn[idx];
    float snorm = sqrt(se * se + sn * sn);
    // Image coordinates: +x = east, +y = south (-north)
    float2 strikeVec = (snorm > 1.0e-5f) ? float2(se / snorm, -sn / snorm) : float2(1.0f, 0.0f);

    float2 worldPosM = float2(Uniforms.OriginXM + float(p.x) * Uniforms.DxM,
                              Uniforms.OriginYM + float(p.y) * Uniforms.DxM);
    float wlKm = max(AmpWavelengthKmIn[idx], 6.0f);
    float rawWave = AmpGaborField(worldPosM, strikeVec, wlKm);
    float waveClamped = clamp(rawWave, -2.0f, 2.0f) * 0.5f;

    float bandStrength = AmpBandStrengthIn[idx];
    float edot = AmpEdotIn[idx];
    float activity = smoothstep(AmpUniforms.EdotP50, max(AmpUniforms.EdotP90, AmpUniforms.EdotP50 + 1.0e-6f), edot);
    // Thick basin fill buries the folds under it.
    float foldBasinDamp = 1.0f - smoothstep(0.2f, 1.0f, AmpBasinFillIn[idx]);
    float gate = bandStrength * (0.35f + 0.65f * activity) * foldBasinDamp;

    // A2: anisotropic along-strike segment mask in world coordinates (zero-FFT)
    float segMask = 1.0f;
    if (AmpUniforms.SegmentKm > 0.0f)
    {
        float2 acrossVec = float2(-strikeVec.y, strikeVec.x);
        float alongM = max(AmpUniforms.SegmentKm * 1000.0f / 2.5f, 4000.0f);
        float acrossM = max(0.5f * wlKm * 1000.0f, 3000.0f);
        float2 anisoCoord = float2(dot(worldPosM, strikeVec) / alongM,
                                   dot(worldPosM, acrossVec) / acrossM);
        float n = AmpGradNoise2D(anisoCoord, AmpUniforms.Seed ^ 0xA2A2u);
        // About half of the belt is off: separate fold trains, not one wave along the whole strike.
        segMask = smoothstep(-0.05f, 0.25f, n);
    }

    // A1: fold uplift raw term + fractional uplift modulation (m/yr) written to scratch for exact zero-mean pass.
    float foldRaw = 0.0f;
    if (AmpUniforms.FoldURel > 0.0f)
    {
        foldRaw = AmpUniforms.FoldURel * AmpUniforms.FoldURefMYr * gate * waveClamped * segMask;
    }

    const float uContrastDelta = UpliftRateIn[idx] * AmpUniforms.UContrast * bandStrength * waveClamped * segMask * foldBasinDamp;
    ScalarDstRW[idx] = foldRaw + uContrastDelta;

    // A3: old-belt K contrast boost
    float oldBelt = 0.0f;
    if (AmpUniforms.OldBeltKBoost > 0.0f)
    {
        oldBelt = smoothstep(AmpUniforms.OldBeltExhumLo,
                             max(AmpUniforms.OldBeltExhumHi, AmpUniforms.OldBeltExhumLo + 1.0e-4f),
                             AmpExhumationIn[idx]) * (1.0f - activity);
    }
    float contrast = AmpUniforms.KContrast * (1.0f + AmpUniforms.OldBeltKBoost * oldBelt);
    KMultRW[idx] = KMultRW[idx] * exp(-contrast * bandStrength * waveClamped * segMask * foldBasinDamp);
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

// F3: evaluate host-selected stratovolcanoes and scoria cones into scratch height buffer + flank K.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpVolcanoCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);

    if (AmpIsOcean(idx) || AmpUniforms.VolcanoCount == 0u)
    {
        ScalarDstRW[idx] = 0.0f;
        return;
    }

    float2 worldPosM = float2(Uniforms.OriginXM + float(p.x) * Uniforms.DxM,
                              Uniforms.OriginYM + float(p.y) * Uniforms.DxM);
    float hAdd = 0.0f;
    float stratoFootprint = 0.0f;

    for (uint i = 0u; i < AmpUniforms.VolcanoCount; ++i)
    {
        VolcanoSiteGpu s = AmpVolcanoSitesIn[i];
        float2 d = worldPosM - float2(s.PosXM, s.PosYM);
        float dist2 = dot(d, d);
        float r2 = s.RadiusM * s.RadiusM;

        if (dist2 < r2)
        {
            float dist = sqrt(dist2);
            float t = saturate(1.0f - dist / s.RadiusM);
            float cone = t * sqrt(t);
            hAdd += s.HeightM * cone;

            if (s.IsStrato != 0u)
            {
                stratoFootprint += 4.0f * cone;
                if (s.CraterRadiusM > 0.0f && dist < s.CraterRadiusM)
                {
                    float cr = dist / s.CraterRadiusM;
                    hAdd -= s.CraterDepthM * (1.0f - cr * cr);
                }
            }
        }
    }

    ScalarDstRW[idx] = hAdd;

    if (stratoFootprint > 0.0f && AmpUniforms.VolcanoKMult != 1.0f)
    {
        float fp = saturate(stratoFootprint);
        KMultRW[idx] *= (1.0f - (1.0f - AmpUniforms.VolcanoKMult) * fp);
    }
}

// Separable vertical Gaussian blur + subtract local mean -> add zero-mean volcano relief to BedrockHRW.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionAmpBlurVBedrockCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    int2 p = int2(tid.xy);
    uint idx = AmpCellIndex(p);

    if (AmpIsOcean(idx))
    {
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
    // Clamped at 0: a negative remainder is a closed moat around the cone, which became a ring lake.
    float zeroMean = max(BedrockSrcIn[idx] - localMean, 0.0f);
    BedrockHRW[idx] = max(BedrockHRW[idx] + zeroMean, 0.5f);
}
