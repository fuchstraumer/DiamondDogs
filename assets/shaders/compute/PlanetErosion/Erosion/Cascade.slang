implementing ErosionPatch;

// Credits: Felzenszwalb and Huttenlocher (2012), exact distance transform.
// References: applications/PlanetGen/erosion/REFERENCES.md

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
    ScalarDstRW[idx] = (isOcean == (targetOcean != 0u)) ? 0.0f : asfloat(0x7F800000u);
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

    // A cell with no target is +inf and stays out of the lower envelope (a finite 1e20 stand-in gave a noisy s).
    // q^2 - v^2 is formed as an exact integer product (q - v)(q + v).
    int k = -1;

    for (uint q = 0u; q < n; ++q)
    {
        const uint qCell = (isRow != 0u) ? CellIndex(q, lineIdx, width) : CellIndex(lineIdx, q, width);
        const float fq = ScalarSrcIn[qCell];

        if (isinf(fq))
        {
            continue;
        }

        float s = negInf;

        while (k >= 0)
        {
            const int vk = CascadeEdtVRW[vBase + uint(k)];
            const uint vCell = (isRow != 0u) ? CellIndex(uint(vk), lineIdx, width) : CellIndex(lineIdx, uint(vk), width);
            const float fv = ScalarSrcIn[vCell];
            const int dq = int(q) - vk;
            s = ((fq - fv) + float(dq * (int(q) + vk))) / float(2 * dq);

            if (s <= CascadeEdtZRW[zBase + uint(k)])
            {
                --k;
            }
            else
            {
                break;
            }
        }

        if (k < 0)
        {
            s = negInf;
        }

        ++k;
        CascadeEdtVRW[vBase + uint(k)] = int(q);
        CascadeEdtZRW[zBase + uint(k)] = s;
        CascadeEdtZRW[zBase + uint(k + 1)] = posInf;
    }

    if (k < 0)
    {
        for (uint q = 0u; q < n; ++q)
        {
            const uint qCell = (isRow != 0u) ? CellIndex(q, lineIdx, width) : CellIndex(lineIdx, q, width);
            ScalarDstRW[qCell] = posInf;
        }

        return;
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
    // The coast lies half a cell past the last cell centre of each side (as ComputeSignedDistanceField). A patch with
    // no cell of the other side gives +inf; the cap keeps the upsample (negative Catmull-Rom weights) finite.
    const float distCells = min(sqrt(isOcean ? CascadeDistBIn[idx] : CascadeDistAIn[idx]), 1.0e6f) - 0.5f;
    ScalarDstRW[idx] = isOcean ? -distCells : distCells;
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

// The bend of the ground grows from the border to its full size over this many coarse cells.
static const float k_BendFadeCoarseCells = 4.0f;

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
                              uniform uint interpolate,
                              uniform float2 originM,
                              uniform float fineDxM,
                              uniform float coarsestBendM,
                              uniform float finestBendM,
                              uniform float bendStrength)
{
    if (tid.x >= fineWidth || tid.y >= fineHeight)
    {
        return;
    }

    float sx = x0 + ((float(tid.x) + 0.5f) * invZoom) - 0.5f;
    float sy = y0 + ((float(tid.y) + 0.5f) * invZoom) - 0.5f;

    if (bendStrength > 0.0f)
    {
        // The border stays, because the rivers of the coarse level come in there.
        const float fromBorder = float(min(min(tid.x, tid.y), min(fineWidth - 1u - tid.x, fineHeight - 1u - tid.y)));
        const float inside = smoothstep(0.0f, 1.0f, fromBorder * invZoom / k_BendFadeCoarseCells);
        const float2 placeM = originM + ((float2(tid.xy) + 0.5f) * fineDxM);
        const float2 bend = bendStrength * inside * StrataBend(placeM, coarsestBendM, finestBendM) * (invZoom / fineDxM);
        sx += bend.x;
        sy += bend.y;
    }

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
