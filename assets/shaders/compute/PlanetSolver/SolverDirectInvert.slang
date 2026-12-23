module SolverDirectInvert;

// Single-workgroup (256-thread) Gauss-Jordan matrix inversion with partial pivoting and direct apply
// (x = A^-1 b) for order-1 nested HEALPix coarsest grids:
//   - Scalar:      48 cells -> N = 48 (9 KB groupshared)
//   - 2-component: 48 cells -> N = 96 (36 KB groupshared)
// Separate groupshared arrays ensure an entry point only pays for the size it references.

public static const uint k_SolverDirectCells = 48u;
public static const uint k_SolverDirectScalarN = 48u;
public static const uint k_SolverDirectBlock2N = 96u;
public static const uint k_SolverDirectThreads = 256u;
internal static const float k_SolverDirectTinyEps = 1e-30f;

groupshared float gs_DirectDense48[k_SolverDirectScalarN * k_SolverDirectScalarN];
groupshared uint gs_DirectPivot48[k_SolverDirectScalarN];
groupshared float gs_DirectRhs48[k_SolverDirectScalarN];

groupshared float gs_DirectDense96[k_SolverDirectBlock2N * k_SolverDirectBlock2N];
groupshared uint gs_DirectPivot96[k_SolverDirectBlock2N];
groupshared float gs_DirectRhs96[k_SolverDirectBlock2N];

// --- Order-1 scalar (N = 48) ---

public void SolverDirectZero48(uint lane)
{
    const uint total = k_SolverDirectScalarN * k_SolverDirectScalarN;

    for (uint e = lane; e < total; e += k_SolverDirectThreads)
    {
        gs_DirectDense48[e] = 0.0f;
    }

    GroupMemoryBarrierWithGroupSync();
}

public void SolverDirectSet48(uint row, uint col, float value)
{
    gs_DirectDense48[row * k_SolverDirectScalarN + col] = value;
}

public void SolverDirectAdd48(uint row, uint col, float value)
{
    gs_DirectDense48[row * k_SolverDirectScalarN + col] += value;
}

// Inverts the populated 48x48 groupshared matrix in place via Gauss-Jordan with partial pivoting
// and writes the row-major inverse to `inverse_out`.
public void SolverDirectInvertAndStore48(RWStructuredBuffer<float> inverse_out, uint lane)
{
    const uint n = k_SolverDirectScalarN;
    GroupMemoryBarrierWithGroupSync();

    for (uint k = 0u; k < n; ++k)
    {
        if (lane == 0u)
        {
            uint best = k;
            float bestAbs = abs(gs_DirectDense48[k * n + k]);

            for (uint i = k + 1u; i < n; ++i)
            {
                const float v = abs(gs_DirectDense48[i * n + k]);

                if (v > bestAbs)
                {
                    bestAbs = v;
                    best = i;
                }
            }

            gs_DirectPivot48[k] = best;
        }

        GroupMemoryBarrierWithGroupSync();
        const uint pivot = gs_DirectPivot48[k];

        if (pivot != k)
        {
            for (uint j = lane; j < n; j += k_SolverDirectThreads)
            {
                const float t = gs_DirectDense48[k * n + j];
                gs_DirectDense48[k * n + j] = gs_DirectDense48[pivot * n + j];
                gs_DirectDense48[pivot * n + j] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
        const float diag = gs_DirectDense48[k * n + k];
        const float invDiag = (abs(diag) > k_SolverDirectTinyEps) ? 1.0f / diag : 0.0f;
        GroupMemoryBarrierWithGroupSync();

        for (uint j = lane; j < n; j += k_SolverDirectThreads)
        {
            gs_DirectDense48[k * n + j] = (j == k) ? invDiag : gs_DirectDense48[k * n + j] * invDiag;
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint e = lane; e < n * n; e += k_SolverDirectThreads)
        {
            const uint i = e / n;
            const uint j = e % n;

            if (i != k && j != k)
            {
                gs_DirectDense48[e] -= gs_DirectDense48[i * n + k] * gs_DirectDense48[k * n + j];
            }
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint i = lane; i < n; i += k_SolverDirectThreads)
        {
            if (i != k)
            {
                gs_DirectDense48[i * n + k] = -gs_DirectDense48[i * n + k] * invDiag;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint step = 0u; step < n; ++step)
    {
        const uint l = n - 1u - step;
        const uint p = gs_DirectPivot48[l];

        if (p != l)
        {
            for (uint i = lane; i < n; i += k_SolverDirectThreads)
            {
                const float t = gs_DirectDense48[i * n + l];
                gs_DirectDense48[i * n + l] = gs_DirectDense48[i * n + p];
                gs_DirectDense48[i * n + p] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint e = lane; e < n * n; e += k_SolverDirectThreads)
    {
        inverse_out[e] = gs_DirectDense48[e];
    }
}

public void SolverDirectSetRhs48(uint idx, float value)
{
    gs_DirectRhs48[idx] = value;
}

public float SolverDirectApplyRow48(StructuredBuffer<float> inverse_in, uint row)
{
    const uint n = k_SolverDirectScalarN;
    float acc = 0.0f;

    for (uint j = 0u; j < n; ++j)
    {
        acc += inverse_in[row * n + j] * gs_DirectRhs48[j];
    }

    return acc;
}

// Applies x = A^-1 b directly for a 48-cell scalar system.
public void SolverDirectApply48(StructuredBuffer<float> inverse_in,
                                StructuredBuffer<float> b_in,
                                RWStructuredBuffer<float> x_out,
                                uint lane)
{
    if (lane < k_SolverDirectScalarN)
    {
        gs_DirectRhs48[lane] = b_in[lane];
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_SolverDirectScalarN)
    {
        x_out[lane] = SolverDirectApplyRow48(inverse_in, lane);
    }
}

// --- Order-1 2-component block (N = 96) ---

public void SolverDirectZero96(uint lane)
{
    const uint total = k_SolverDirectBlock2N * k_SolverDirectBlock2N;

    for (uint e = lane; e < total; e += k_SolverDirectThreads)
    {
        gs_DirectDense96[e] = 0.0f;
    }

    GroupMemoryBarrierWithGroupSync();
}

public void SolverDirectSet96(uint row, uint col, float value)
{
    gs_DirectDense96[row * k_SolverDirectBlock2N + col] = value;
}

public void SolverDirectAdd96(uint row, uint col, float value)
{
    gs_DirectDense96[row * k_SolverDirectBlock2N + col] += value;
}

// Inverts the populated 96x96 groupshared matrix in place via Gauss-Jordan with partial pivoting
// and writes the row-major inverse to `inverse_out`.
public void SolverDirectInvertAndStore96(RWStructuredBuffer<float> inverse_out, uint lane)
{
    const uint n = k_SolverDirectBlock2N;
    GroupMemoryBarrierWithGroupSync();

    for (uint k = 0u; k < n; ++k)
    {
        if (lane == 0u)
        {
            uint best = k;
            float bestAbs = abs(gs_DirectDense96[k * n + k]);

            for (uint i = k + 1u; i < n; ++i)
            {
                const float v = abs(gs_DirectDense96[i * n + k]);

                if (v > bestAbs)
                {
                    bestAbs = v;
                    best = i;
                }
            }

            gs_DirectPivot96[k] = best;
        }

        GroupMemoryBarrierWithGroupSync();
        const uint pivot = gs_DirectPivot96[k];

        if (pivot != k)
        {
            for (uint j = lane; j < n; j += k_SolverDirectThreads)
            {
                const float t = gs_DirectDense96[k * n + j];
                gs_DirectDense96[k * n + j] = gs_DirectDense96[pivot * n + j];
                gs_DirectDense96[pivot * n + j] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
        const float diag = gs_DirectDense96[k * n + k];
        const float invDiag = (abs(diag) > k_SolverDirectTinyEps) ? 1.0f / diag : 0.0f;
        GroupMemoryBarrierWithGroupSync();

        for (uint j = lane; j < n; j += k_SolverDirectThreads)
        {
            gs_DirectDense96[k * n + j] = (j == k) ? invDiag : gs_DirectDense96[k * n + j] * invDiag;
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint e = lane; e < n * n; e += k_SolverDirectThreads)
        {
            const uint i = e / n;
            const uint j = e % n;

            if (i != k && j != k)
            {
                gs_DirectDense96[e] -= gs_DirectDense96[i * n + k] * gs_DirectDense96[k * n + j];
            }
        }

        GroupMemoryBarrierWithGroupSync();

        for (uint i = lane; i < n; i += k_SolverDirectThreads)
        {
            if (i != k)
            {
                gs_DirectDense96[i * n + k] = -gs_DirectDense96[i * n + k] * invDiag;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint step = 0u; step < n; ++step)
    {
        const uint l = n - 1u - step;
        const uint p = gs_DirectPivot96[l];

        if (p != l)
        {
            for (uint i = lane; i < n; i += k_SolverDirectThreads)
            {
                const float t = gs_DirectDense96[i * n + l];
                gs_DirectDense96[i * n + l] = gs_DirectDense96[i * n + p];
                gs_DirectDense96[i * n + p] = t;
            }
        }

        GroupMemoryBarrierWithGroupSync();
    }

    for (uint e = lane; e < n * n; e += k_SolverDirectThreads)
    {
        inverse_out[e] = gs_DirectDense96[e];
    }
}

public void SolverDirectSetRhs96(uint idx, float value)
{
    gs_DirectRhs96[idx] = value;
}

public float SolverDirectApplyRow96(StructuredBuffer<float> inverse_in, uint row)
{
    const uint n = k_SolverDirectBlock2N;
    float acc = 0.0f;

    for (uint j = 0u; j < n; ++j)
    {
        acc += inverse_in[row * n + j] * gs_DirectRhs96[j];
    }

    return acc;
}

// Applies x = A^-1 b directly for a 48-cell 2-component block system.
public void SolverDirectApply96(StructuredBuffer<float> inverse_in,
                                StructuredBuffer<float2> b_in,
                                RWStructuredBuffer<float2> x_out,
                                uint lane)
{
    if (lane < k_SolverDirectCells)
    {
        const float2 b = b_in[lane];
        gs_DirectRhs96[2u * lane] = b.x;
        gs_DirectRhs96[2u * lane + 1u] = b.y;
    }

    GroupMemoryBarrierWithGroupSync();

    if (lane < k_SolverDirectCells)
    {
        const float x0 = SolverDirectApplyRow96(inverse_in, 2u * lane);
        const float x1 = SolverDirectApplyRow96(inverse_in, 2u * lane + 1u);
        x_out[lane] = float2(x0, x1);
    }
}
