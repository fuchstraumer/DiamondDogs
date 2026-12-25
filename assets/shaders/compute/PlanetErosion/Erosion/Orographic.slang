implementing ErosionPatch;

// Credits: Smith and Barstad (2004), linear orographic precipitation.
// References: applications/PlanetGen/erosion/REFERENCES.md

// Smith & Barstad (2004) linear theory of orographic precipitation using the shared 2D complex FFT (Erosion/Fft.slang).
// Runs in a dedicated PassGroup (Erosion.OrographicGroup) at step 0 and every OrographicPeriod steps.
static const float k_OroTwoPi = 6.28318530717958647692f;
// Moisture sensitivity coefficient C_w (kg / m^3).
static const float k_OroCw = 0.005f;
// Seconds per year divided by ~10x storm intermittency so typical orogenic ridges produce ~O(1) normalized precip anomaly.
static const float k_OroNormScale = 3155.76f;

internal float SampleOroGroundH(int sx, int sy)
{
    const uint cx = uint(clamp(sx, 0, int(Uniforms.Width) - 1));
    const uint cy = uint(clamp(sy, 0, int(Uniforms.Height) - 1));
    const uint idx = CellIndex(cx, cy, Uniforms.Width);
    return max(0.0, (BedrockHIn[idx] + SedimentHIn[idx]) - Uniforms.SeaLevelOffsetM);
}

internal float OroCosineTaper(int coord, int offset, int src_size, int fft_size)
{
    if (coord >= offset && coord < (offset + src_size))
    {
        return 1.0;
    }

    if (coord < offset)
    {
        const float t = (offset > 0) ? (float(coord) / float(offset)) : 1.0;
        return 0.5 - (0.5 * cos(3.14159265358979f * saturate(t)));
    }

    const int tail = fft_size - (offset + src_size);
    const float t = (tail > 0) ? (float((fft_size - 1) - coord) / float(tail)) : 1.0;
    return 0.5 - (0.5 * cos(3.14159265358979f * saturate(t)));
}

// Pass 1: Pack ground height above sea level centered in the padded N x N complex FFT buffer with edge-clamped
// cosine taper to 0 across the pad margin to prevent periodic wrap-around ringing.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOrographicPackCS(uint3 tid : SV_DispatchThreadID, uniform uint FftSize, uniform float PadRefH)
{
    if (tid.x >= FftSize || tid.y >= FftSize)
    {
        return;
    }

    const int n = int(FftSize);
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);
    float val = 0.0;

    if (w <= n && h <= n)
    {
        const int offX = (n - w) / 2;
        const int offY = (n - h) / 2;
        const int sx = int(tid.x) - offX;
        const int sy = int(tid.y) - offY;
        const float taperX = OroCosineTaper(int(tid.x), offX, w, n);
        const float taperY = OroCosineTaper(int(tid.y), offY, h, n);
        val = (SampleOroGroundH(sx, sy) - PadRefH) * taperX * taperY;
    }
    else
    {
        const float u = (float(tid.x) + 0.5) / float(n);
        const float v = (float(tid.y) + 0.5) / float(n);
        const int sx = int(floor(u * float(w)));
        const int sy = int(floor(v * float(h)));
        val = SampleOroGroundH(sx, sy) - PadRefH;
    }

    FftDataRW[(tid.y * FftSize) + tid.x] = float2(val, 0.0);
}

internal float2 OroComplexDiv(float2 num, float2 den)
{
    const float denomMag2 = max((den.x * den.x) + (den.y * den.y), 1.0e-18);
    return float2((num.x * den.x) + (num.y * den.y), (num.y * den.x) - (num.x * den.y)) / denomMag2;
}

// Pass 3: Multiply the forward terrain spectrum by the Smith & Barstad (2004) complex transfer function in place.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOrographicTransferCS(uint3 tid : SV_DispatchThreadID,
                                 uniform uint FftSize,
                                 uniform float DxEffXM,
                                 uniform float DxEffYM,
                                 uniform float WindMsX,
                                 uniform float WindMsY,
                                 uniform float TauS,
                                 uniform float Nm,
                                 uniform float HwM,
                                 uniform float ParentM)
{
    if (tid.x >= FftSize || tid.y >= FftSize)
    {
        return;
    }

    const int n = int(FftSize);
    const int halfN = n / 2;
    const int ix = (int(tid.x) <= halfN) ? int(tid.x) : (int(tid.x) - n);
    const int iy = (int(tid.y) <= halfN) ? int(tid.y) : (int(tid.y) - n);
    // A patch larger than the FFT is resampled to N x N, so the spacing differs per axis on a non-square patch.
    const float kx = float(ix) * (k_OroTwoPi / max(float(n) * DxEffXM, 1.0));
    const float ky = float(iy) * (k_OroTwoPi / max(float(n) * DxEffYM, 1.0));
    const float k2 = (kx * kx) + (ky * ky);
    const float sigma = (WindMsX * kx) + (WindMsY * ky);
    const uint outIdx = (tid.y * FftSize) + tid.x;

    if (k2 <= 1.0e-16 || abs(sigma) <= 1.0e-8)
    {
        FftDataRW[outIdx] = float2(0.0, 0.0);
        return;
    }

    const float nm2 = Nm * Nm;
    const float sig2 = sigma * sigma;
    float mRe = 0.0;
    float mIm = 0.0;

    if (nm2 > sig2)
    {
        const float sgn = (sigma >= 0.0) ? 1.0 : -1.0;
        mRe = sgn * sqrt((nm2 - sig2) * k2) / abs(sigma);
    }
    else
    {
        mIm = sqrt((sig2 - nm2) * k2) / abs(sigma);
    }

    // D = (1 - i * m * Hw) * (1 + i * sigma * tau_c) * (1 + i * sigma * tau_f), with tau_c = tau_f = TauS.
    const float2 tWave = float2(1.0 + (mIm * HwM), -mRe * HwM);
    const float2 tDelay = float2(1.0, sigma * TauS);
    const float2 denom = FftComplexMul(FftComplexMul(tWave, tDelay), tDelay);

    // Numerator = C_w * i * sigma * H_hat.
    // The base rain of a fine level comes from the level above, which already rained on the mountains that it resolves. So
    // only the ground that a blur of one parent cell removes makes rain here (ParentM = 0 on the first level: all of it).
    const float ownShare = (ParentM > 0.0) ? (1.0 - exp(-0.5 * k2 * ParentM * ParentM)) : 1.0;
    const float2 hHat = FftDataRW[outIdx] * ownShare;
    const float2 num = FftComplexMul(float2(0.0, k_OroCw * sigma), hHat);
    FftDataRW[outIdx] = OroComplexDiv(num, denom);
}

// Pass 5: Read the inverse FFT real part at the unpadded cell coordinate, combine with PrecipBase, and write raw
// clamped precipitation to ScalarDstRW before land-mean normalization.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOrographicApplyCS(uint3 tid : SV_DispatchThreadID,
                              uniform uint FftSize,
                              uniform float Strength,
                              uniform float MinPrecip)
{
    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const int n = int(FftSize);
    const int w = int(Uniforms.Width);
    const int h = int(Uniforms.Height);
    uint fx = 0u;
    uint fy = 0u;

    if (w <= n && h <= n)
    {
        const int offX = (n - w) / 2;
        const int offY = (n - h) / 2;
        fx = uint(int(tid.x) + offX);
        fy = uint(int(tid.y) + offY);
    }
    else
    {
        const float u = (float(tid.x) + 0.5) / float(w);
        const float v = (float(tid.y) + 0.5) / float(h);
        fx = uint(clamp(int(floor(u * float(n))), 0, n - 1));
        fy = uint(clamp(int(floor(v * float(n))), 0, n - 1));
    }

    const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);
    const float pOroNorm = FftDataRW[(fy * FftSize) + fx].x * k_OroNormScale;
    ScalarDstRW[idx] = clamp(PrecipBaseIn[idx] + (Strength * pOroNorm), MinPrecip, 3.5);
}

groupshared float gs_OroWaveRaw[64];
groupshared float gs_OroWaveBase[64];

// Pass 6: Reduce excess precipitation above MinPrecip over interior land cells per 16x16 tile so land mean is
// preserved without lower-tail clipping bias.
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOrographicNormTileCS(uint3 tid : SV_DispatchThreadID,
                                 uint3 gid : SV_GroupID,
                                 uint gindex : SV_GroupIndex,
                                 uniform uint groupsX,
                                 uniform float MinPrecip)
{
    const bool inside = (tid.x < Uniforms.Width) && (tid.y < Uniforms.Height);
    float rawEx = 0.0f;
    float baseEx = 0.0f;

    if (inside)
    {
        const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);

        if (!IsOceanCell(OceanBaseIn[idx]) && !IsBorderCell(tid.x, tid.y, Uniforms.Width, Uniforms.Height))
        {
            rawEx = max(ScalarSrcIn[idx] - MinPrecip, 0.0f);
            baseEx = max(PrecipBaseIn[idx] - MinPrecip, 0.0f);
        }
    }

    const float waveRaw = WaveActiveSum(rawEx);
    const float waveBase = WaveActiveSum(baseEx);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = gindex / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    if (WaveIsFirstLane())
    {
        gs_OroWaveRaw[waveIdx] = waveRaw;
        gs_OroWaveBase[waveIdx] = waveBase;
    }

    GroupMemoryBarrierWithGroupSync();

    if (gindex == 0u)
    {
        float totalRaw = 0.0f;
        float totalBase = 0.0f;

        for (uint w = 0u; w < waveCount; ++w)
        {
            totalRaw += gs_OroWaveRaw[w];
            totalBase += gs_OroWaveBase[w];
        }

        const uint gIdx = (gid.y * groupsX) + gid.x;
        ScalarDstRW[gIdx * 2u] = totalRaw;
        ScalarDstRW[(gIdx * 2u) + 1u] = totalBase;
    }
}

// Pass 7: Rescale excess precipitation above MinPrecip on interior land cells so mean(PrecipRW) == mean(PrecipBase).
[shader("compute")]
[numthreads(16, 16, 1)]
void ErosionOrographicNormApplyCS(uint3 tid : SV_DispatchThreadID,
                                  uint gindex : SV_GroupIndex,
                                  uniform uint groupCount,
                                  uniform float MinPrecip)
{
    float partRaw = 0.0f;
    float partBase = 0.0f;

    for (uint g = gindex; g < groupCount; g += 256u)
    {
        partRaw += ScalarSrcIn[g * 2u];
        partBase += ScalarSrcIn[(g * 2u) + 1u];
    }

    const float waveRaw = WaveActiveSum(partRaw);
    const float waveBase = WaveActiveSum(partBase);
    const uint laneCount = max(WaveGetLaneCount(), 1u);
    const uint waveIdx = gindex / laneCount;
    const uint waveCount = (256u + laneCount - 1u) / laneCount;

    if (WaveIsFirstLane())
    {
        gs_OroWaveRaw[waveIdx] = waveRaw;
        gs_OroWaveBase[waveIdx] = waveBase;
    }

    GroupMemoryBarrierWithGroupSync();

    float totalRaw = 0.0f;
    float totalBase = 0.0f;

    for (uint w = 0u; w < waveCount; ++w)
    {
        totalRaw += gs_OroWaveRaw[w];
        totalBase += gs_OroWaveBase[w];
    }

    if (tid.x >= Uniforms.Width || tid.y >= Uniforms.Height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, Uniforms.Width);

    if (IsOceanCell(OceanBaseIn[idx]) || IsBorderCell(tid.x, tid.y, Uniforms.Width, Uniforms.Height))
    {
        PrecipRW[idx] = PrecipBaseIn[idx];
        return;
    }

    const float scale = (totalRaw > 1.0e-6f) ? (totalBase / totalRaw) : 1.0f;
    const float rawEx = max(BedrockSrcIn[idx] - MinPrecip, 0.0f);
    PrecipRW[idx] = clamp(MinPrecip + (rawEx * scale), MinPrecip, 3.5f);
}
