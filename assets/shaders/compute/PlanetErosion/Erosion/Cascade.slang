implementing ErosionPatch;

// One-shot GPU exact Euclidean SDF (Felzenszwalb & Huttenlocher 2012) and C2 cubic B-spline
// upsampling for cascade level transitions (matches ErosionCascade.cpp).

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionEdtInitCS(uint3 tid : SV_DispatchThreadID, uniform uint width, uniform uint height, uniform uint targetOcean)
{
    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, width);
    const bool isOcean = ScalarSrcIn[idx] > (-1.0e30f * 0.5f);
    ScalarDstRW[idx] = (isOcean == (targetOcean != 0u)) ? 0.0f : 1.0e20f;
}

// One thread per column (isRow == 0) or per row (isRow == 1).
// Uses per-line slices of global scratch buffers CascadeEdtVRW / CascadeEdtZRW to avoid register spilling.
[shader("compute")]
[numthreads(64, 1, 1)]
void ErosionEdt1DCS(uint3 tid : SV_DispatchThreadID, uniform uint width, uniform uint height, uniform uint isRow)
{
    const uint lineCount = (isRow != 0u) ? height : width;
    const uint n = (isRow != 0u) ? width : height;
    const uint lineIdx = tid.x;

    if (lineIdx >= lineCount)
    {
        return;
    }

    const uint vBase = lineIdx * n;
    const uint zBase = lineIdx * (n + 1u);
    const uint infBits = 0x7F800000u;
    const float posInf = asfloat(infBits);
    const float negInf = -posInf;

    int k = 0;
    CascadeEdtVRW[vBase + 0u] = 0;
    CascadeEdtZRW[zBase + 0u] = negInf;
    CascadeEdtZRW[zBase + 1u] = posInf;

    for (uint q = 1u; q < n; ++q)
    {
        const uint qCell = (isRow != 0u) ? CellIndex(q, lineIdx, width) : CellIndex(lineIdx, q, width);
        const float fq = ScalarSrcIn[qCell];
        float s = 0.0f;

        while (true)
        {
            const int vk = CascadeEdtVRW[vBase + uint(k)];
            const uint vCell = (isRow != 0u) ? CellIndex(uint(vk), lineIdx, width) : CellIndex(lineIdx, uint(vk), width);
            const float fv = ScalarSrcIn[vCell];
            const float qf = float(q);
            const float vkf = float(vk);
            s = ((fq + (qf * qf)) - (fv + (vkf * vkf))) / (2.0f * (qf - vkf));

            if (s > CascadeEdtZRW[zBase + uint(k)] || k == 0)
            {
                break;
            }

            --k;
        }

        ++k;
        CascadeEdtVRW[vBase + uint(k)] = int(q);
        CascadeEdtZRW[zBase + uint(k)] = s;
        CascadeEdtZRW[zBase + uint(k + 1)] = posInf;
    }

    k = 0;

    for (uint q = 0u; q < n; ++q)
    {
        const float qf = float(q);

        while (CascadeEdtZRW[zBase + uint(k + 1)] < qf)
        {
            ++k;
        }

        const int vk = CascadeEdtVRW[vBase + uint(k)];
        const uint vCell = (isRow != 0u) ? CellIndex(uint(vk), lineIdx, width) : CellIndex(lineIdx, uint(vk), width);
        const uint qCell = (isRow != 0u) ? CellIndex(q, lineIdx, width) : CellIndex(lineIdx, q, width);
        const float diff = qf - float(vk);
        ScalarDstRW[qCell] = (diff * diff) + ScalarSrcIn[vCell];
    }
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionSdfCombineCS(uint3 tid : SV_DispatchThreadID, uniform uint width, uniform uint height)
{
    if (tid.x >= width || tid.y >= height)
    {
        return;
    }

    const uint idx = CellIndex(tid.x, tid.y, width);
    const bool isOcean = ScalarSrcIn[idx] > (-1.0e30f * 0.5f);
    ScalarDstRW[idx] = isOcean ? -sqrt(CascadeDistBIn[idx]) : sqrt(CascadeDistAIn[idx]);
}

internal float4 CubicBSplineWeights(float t)
{
    const float omt = 1.0f - t;
    const float t2 = t * t;
    const float t3 = t2 * t;
    return float4(
        (omt * omt * omt) / 6.0f,
        ((3.0f * t3) - (6.0f * t2) + 4.0f) / 6.0f,
        ((-3.0f * t3) + (3.0f * t2) + (3.0f * t) + 1.0f) / 6.0f,
        t3 / 6.0f);
}

// Interpolating cubic: passes through the samples, so ridges and valley floors keep their height. The B-spline above
// approximates, and took about a quarter of the relief in the band of 2 to 4 coarse cells at each level.
internal float4 CatmullRomWeights(float t)
{
    const float t2 = t * t;
    const float t3 = t2 * t;
    return float4(
        ((-t3) + (2.0f * t2) - t) * 0.5f,
        ((3.0f * t3) - (5.0f * t2) + 2.0f) * 0.5f,
        ((-3.0f * t3) + (4.0f * t2) + t) * 0.5f,
        (t3 - t2) * 0.5f);
}

[shader("compute")]
[numthreads(16, 8, 1)]
void ErosionUpsampleBSplineCS(uint3 tid : SV_DispatchThreadID,
                              uniform uint coarseWidth,
                              uniform uint coarseHeight,
                              uniform uint fineWidth,
                              uniform uint fineHeight,
                              uniform float x0,
                              uniform float y0,
                              uniform float invZoom,
                              uniform float clampMin,
                              uniform uint hasClampMin,
                              uniform uint interpolate)
{
    if (tid.x >= fineWidth || tid.y >= fineHeight)
    {
        return;
    }

    const float sx = x0 + ((float(tid.x) + 0.5f) * invZoom) - 0.5f;
    const float sy = y0 + ((float(tid.y) + 0.5f) * invZoom) - 0.5f;
    const int ix = int(floor(sx));
    const int iy = int(floor(sy));
    const float tx = sx - float(ix);
    const float ty = sy - float(iy);
    const float4 wx = (interpolate != 0u) ? CatmullRomWeights(tx) : CubicBSplineWeights(tx);
    const float4 wy = (interpolate != 0u) ? CatmullRomWeights(ty) : CubicBSplineWeights(ty);

    float sum = 0.0f;

    [unroll]
    for (int ky = 0; ky < 4; ++ky)
    {
        const int cy = clamp(iy + ky - 1, 0, int(coarseHeight) - 1);
        float rowSum = 0.0f;

        [unroll]
        for (int kx = 0; kx < 4; ++kx)
        {
            const int cx = clamp(ix + kx - 1, 0, int(coarseWidth) - 1);
            rowSum += wx[kx] * ScalarSrcIn[CellIndex(uint(cx), uint(cy), coarseWidth)];
        }

        sum += wy[ky] * rowSum;
    }

    if (hasClampMin != 0u)
    {
        sum = max(clampMin, sum);
    }

    ScalarDstRW[CellIndex(tid.x, tid.y, fineWidth)] = sum;
}
