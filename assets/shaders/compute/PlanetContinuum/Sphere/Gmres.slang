implementing ContinuumSphere;
__include Sphere.Bindings;
__include Sphere.Common;
__include Sphere.Multigrid;
__include Sphere.Galerkin;

// Restarted GMRES (Saad and Schultz 1986) in the flexible form (Saad 1993): each direction keeps its V-cycle result, so
// the new velocity needs no further V-cycle. The vectors hold two numbers per cell, in the frame of the cell.
// The loop state is on the GPU. A step after the last one that counts changes nothing, so the host can send steps
// before it knows how many a solve needs.

internal static const uint k_GmresSize = 16u;       // the host's k_GmresSize
internal static const uint k_GmresSumVectors = 5u;  // the host's k_GmresSumVectors: 16 products and one length, in float4

// GmresScalars
internal static const uint k_GmresStep = 0u;        // directions in use
internal static const uint k_GmresDone = 1u;
internal static const uint k_GmresEstimate = 2u;    // length of the residual, by the recurrence
internal static const uint k_GmresResidualSq = 3u;  // true residual at the start
internal static const uint k_GmresForceSq = 4u;
internal static const uint k_GmresTarget = 5u;
internal static const uint k_GmresInvLength = 6u;   // of the direction to come
internal static const uint k_GmresRounding = 7u;    // the residual that rounding alone makes
internal static const uint k_GmresPower = 8u;       // powers: of all pushes, the drag, the forces in the sheet, its strain, the mantle's push
internal static const uint k_GmresFirst = 16u;      // products of the first orthogonalization
internal static const uint k_GmresSecond = 36u;     // of the second
internal static const uint k_GmresRhs = 56u;
internal static const uint k_GmresCos = 73u;
internal static const uint k_GmresSin = 89u;
internal static const uint k_GmresY = 105u;
internal static const uint k_GmresTriangle = 121u;  // 16 x 16, column after column
internal static const uint k_GmresLengthSlot = 16u; // in the second products: the squared length
internal static const float k_HalfUlp = 5.96e-8f;   // the relative rounding of a 32-bit float

groupshared float4 gs_GmresSums[64][k_GmresSumVectors];

struct GmresSums
{
    float4 Part[k_GmresSumVectors];
};

internal bool GmresIdle()
{
    return GmresScalarsIn[k_GmresDone] > 0.0f || GmresScalarsIn[k_GmresStep] >= float(k_GmresSize);
}

internal GmresSums GmresZeroSums()
{
    GmresSums sums;

    [unroll]
    for (uint p = 0u; p < k_GmresSumVectors; ++p)
    {
        sums.Part[p] = float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    return sums;
}

// The sums over a workgroup of 256 threads, on thread 0
internal GmresSums GmresWorkgroupSum(GmresSums value, uint gtid)
{
    const uint waveSize = WaveGetLaneCount();
    const uint waveCount = (256u + waveSize - 1u) / waveSize;

    [unroll]
    for (uint p = 0u; p < k_GmresSumVectors; ++p)
    {
        const float4 waveSum = WaveActiveSum(value.Part[p]);

        if (WaveGetLaneIndex() == 0u)
        {
            gs_GmresSums[gtid / waveSize][p] = waveSum;
        }
    }

    GroupMemoryBarrierWithGroupSync();
    GmresSums total = GmresZeroSums();

    if (gtid == 0u)
    {
        for (uint w = 0u; w < waveCount; ++w)
        {
            [unroll]
            for (uint q = 0u; q < k_GmresSumVectors; ++q)
            {
                total.Part[q] += gs_GmresSums[w][q];
            }
        }
    }

    return total;
}

internal void GmresWritePartials(GmresSums sums, uint gtid, uint gid)
{
    const GmresSums total = GmresWorkgroupSum(sums, gtid);

    if (gtid == 0u)
    {
        [unroll]
        for (uint p = 0u; p < k_GmresSumVectors; ++p)
        {
            GmresPartialsOut[(gid * k_GmresSumVectors) + p] = total.Part[p];
        }
    }
}

internal GmresSums GmresSumPartials(uint partial_count, uint gtid)
{
    GmresSums sums = GmresZeroSums();

    for (uint group = gtid; group < partial_count; group += 256u)
    {
        [unroll]
        for (uint p = 0u; p < k_GmresSumVectors; ++p)
        {
            sums.Part[p] += GmresPartialsIn[(group * k_GmresSumVectors) + p];
        }
    }

    return GmresWorkgroupSum(sums, gtid);
}

// W = b - A x, and the partial sums of (b, b), (W, W) and the square of the part of W that rounding can make: x is known
// to half an ulp, and the diagonal of A turns that into force. Also the power of each force: what the forces in the sheet
// take from the flow must be what its strain turns into heat (CornerPowerCS).
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresStartCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    GmresSums sums = GmresZeroSums();

    if (idx < Uniforms.CellCount && CellCoeffIn[idx].x > 0.0f)
    {
        const float3 force = CellForceIn[idx].xyz;
        const float3 applied = OperatorAt(idx);
        const float2 w = ToFrame(CellPosIn[idx].xyz, force - applied);
        GmresWOut[idx] = w;
        const float4 diagonal = abs(GalBlocksIn[GalRowStartIn[idx]]);
        const float rounding = k_HalfUlp * max(diagonal.x, diagonal.w) * length(OpXIn[idx].xyz);
        sums.Part[0] = float4(SolverDot3(force, force), SolverDot2(w, w), rounding * rounding, 0.0f);
        const float3 velocity = OpXIn[idx].xyz;
        const float drag = CellCoeffIn[idx].y * SolverDot3(velocity, velocity);
        sums.Part[1] = float4(SolverDot3(force, velocity), drag, SolverDot3(applied, velocity) - drag, CornerPowerOf(idx));
        sums.Part[2].x = CellCoeffIn[idx].y * SolverDot3(DriveIn[idx].xyz, velocity);
    }

    GmresWritePartials(sums, gtid.x, gid.x);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void GmresStartFinishCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform float tolerance)
{
    const GmresSums sums = GmresSumPartials(partialCount, gtid.x);
    const float4 total = sums.Part[0];

    if (gtid.x == 0u)
    {
        const float residual = sqrt(total.y);
        const float force = sqrt(total.x);
        GmresScalars[k_GmresStep] = 0.0f;
        GmresScalars[k_GmresDone] = (residual > tolerance * force) ? 0.0f : 1.0f;
        GmresScalars[k_GmresEstimate] = residual;
        GmresScalars[k_GmresResidualSq] = total.y;
        GmresScalars[k_GmresForceSq] = total.x;
        GmresScalars[k_GmresTarget] = tolerance * force;
        GmresScalars[k_GmresInvLength] = 1.0f / max(residual, k_TinyEps);
        GmresScalars[k_GmresRounding] = sqrt(total.z);
        GmresScalars[k_GmresRhs] = residual;

        [unroll]
        for (uint p = 0u; p < 4u; ++p)
        {
            GmresScalars[k_GmresPower + p] = sums.Part[1][p];
        }

        GmresScalars[k_GmresPower + 4u] = sums.Part[2].x;
    }
}

// The new direction: W without its part along the others (the second products), at length 1. It is the V-cycle's input.
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresNextVectorCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount || GmresIdle())
    {
        return;
    }

    float2 v = float2(0.0f, 0.0f);

    if (CellCoeffIn[idx].x > 0.0f)
    {
        const uint step = uint(GmresScalarsIn[k_GmresStep]);
        v = GmresWIn[idx];

        for (uint i = 0u; i < step; ++i)
        {
            v -= GmresScalarsIn[k_GmresSecond + i] * GmresV[(i * Uniforms.CellCount) + idx];
        }

        v *= GmresScalarsIn[k_GmresInvLength];
        GmresV[(step * Uniforms.CellCount) + idx] = v;
    }

    VecDstOut[idx] = v;
}

// The operator reads velocities in space.
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresToSpaceCS(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < Uniforms.CellCount)
    {
        GmresStep3Out[tid.x] = float4(FromFrame(CellPosIn[tid.x].xyz, MgXIn[tid.x]), 0.0f);
    }
}

// Z = the V-cycle's result, W = A Z, and the products of W with every direction
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresApplyCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    GmresSums sums = GmresZeroSums();

    if (GmresIdle())
    {
        return;
    }

    if (idx < Uniforms.CellCount && CellCoeffIn[idx].x > 0.0f)
    {
        const uint step = uint(GmresScalarsIn[k_GmresStep]);
        const float3 r = CellPosIn[idx].xyz;
        const float2 w = ToFrame(r, OperatorAt(idx));
        GmresZOut[(step * Uniforms.CellCount) + idx] = MgXIn[idx];
        GmresWOut[idx] = w;

        [unroll]
        for (uint i = 0u; i < k_GmresSize; ++i)
        {
            if (i <= step)
            {
                sums.Part[i / 4u][i % 4u] = SolverDot2(GmresVIn[(i * Uniforms.CellCount) + idx], w);
            }
        }
    }

    GmresWritePartials(sums, gtid.x, gid.x);
}

// W without its part along every direction, and the same products again: once is not enough in 32-bit. Last, its length.
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresOrthoCS(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint idx = tid.x;
    GmresSums sums = GmresZeroSums();

    if (GmresIdle())
    {
        return;
    }

    if (idx < Uniforms.CellCount && CellCoeffIn[idx].x > 0.0f)
    {
        const uint step = uint(GmresScalarsIn[k_GmresStep]);
        float2 v[k_GmresSize];
        float2 w = GmresW[idx];

        [unroll]
        for (uint i = 0u; i < k_GmresSize; ++i)
        {
            v[i] = float2(0.0f, 0.0f);

            if (i <= step)
            {
                v[i] = GmresVIn[(i * Uniforms.CellCount) + idx];
                w -= GmresScalarsIn[k_GmresFirst + i] * v[i];
            }
        }

        [unroll]
        for (uint k = 0u; k < k_GmresSize; ++k)
        {
            sums.Part[k / 4u][k % 4u] = SolverDot2(v[k], w);
        }

        sums.Part[k_GmresLengthSlot / 4u].x = SolverDot2(w, w);
        GmresW[idx] = w;
    }

    GmresWritePartials(sums, gtid.x, gid.x);
}

[shader("compute")]
[numthreads(256, 1, 1)]
void GmresSumCS(uint3 gtid : SV_GroupThreadID, uniform uint partialCount, uniform uint slot)
{
    if (GmresScalars[k_GmresDone] > 0.0f || GmresScalars[k_GmresStep] >= float(k_GmresSize))
    {
        return;
    }

    const GmresSums total = GmresSumPartials(partialCount, gtid.x);

    if (gtid.x == 0u)
    {
        for (uint s = 0u; s < k_GmresSumVectors * 4u; ++s)
        {
            GmresScalars[slot + s] = total.Part[s / 4u][s % 4u];
        }
    }
}

// The new column of the small least squares problem, turned into a triangle by one more Givens rotation. The last entry
// of the right side is the length of the residual.
[shader("compute")]
[numthreads(1, 1, 1)]
void GmresTurnCS()
{
    if (GmresScalars[k_GmresDone] > 0.0f || GmresScalars[k_GmresStep] >= float(k_GmresSize))
    {
        return;
    }

    const uint step = uint(GmresScalars[k_GmresStep]);
    const uint column = k_GmresTriangle + (step * k_GmresSize);
    float lengthSq = GmresScalars[k_GmresSecond + k_GmresLengthSlot];

    for (uint i = 0u; i <= step; ++i)
    {
        const float again = GmresScalars[k_GmresSecond + i];
        lengthSq -= again * again;
        GmresScalars[column + i] = GmresScalars[k_GmresFirst + i] + again;
    }

    for (uint k = 0u; k < step; ++k)
    {
        const float c = GmresScalars[k_GmresCos + k];
        const float s = GmresScalars[k_GmresSin + k];
        const float upper = GmresScalars[column + k];
        const float lower = GmresScalars[column + k + 1u];
        GmresScalars[column + k] = (c * upper) + (s * lower);
        GmresScalars[column + k + 1u] = (c * lower) - (s * upper);
    }

    const float nextLength = sqrt(max(lengthSq, 0.0f));
    const float corner = GmresScalars[column + step];
    const float diagonal = sqrt((corner * corner) + (nextLength * nextLength));

    // A V-cycle that gives nothing new, or not a number: stop here. The host then checks the true residual.
    if (!(diagonal > k_TinyEps))
    {
        GmresScalars[k_GmresDone] = 1.0f;
        return;
    }

    const float cosine = corner / diagonal;
    const float sine = nextLength / diagonal;
    const float rhs = GmresScalars[k_GmresRhs + step];
    const float estimate = abs(sine * rhs);
    GmresScalars[column + step] = diagonal;
    GmresScalars[k_GmresCos + step] = cosine;
    GmresScalars[k_GmresSin + step] = sine;
    GmresScalars[k_GmresRhs + step] = cosine * rhs;
    GmresScalars[k_GmresRhs + step + 1u] = -sine * rhs;
    GmresScalars[k_GmresEstimate] = estimate;
    GmresScalars[k_GmresInvLength] = 1.0f / max(nextLength, k_TinyEps);
    GmresScalars[k_GmresStep] = float(step + 1u);

    // Below this length, W is rounding only and has no direction.
    const bool spent = nextLength <= 1e-6f * diagonal;
    GmresScalars[k_GmresDone] = (spent || !(estimate > GmresScalars[k_GmresTarget])) ? 1.0f : 0.0f;
}

[shader("compute")]
[numthreads(1, 1, 1)]
void GmresSolveCS()
{
    const uint steps = uint(GmresScalars[k_GmresStep]);

    for (uint back = 0u; back < steps; ++back)
    {
        const uint row = steps - 1u - back;
        float value = GmresScalars[k_GmresRhs + row];

        for (uint col = row + 1u; col < steps; ++col)
        {
            value -= GmresScalars[k_GmresTriangle + (col * k_GmresSize) + row] * GmresScalars[k_GmresY + col];
        }

        GmresScalars[k_GmresY + row] = value / GmresScalars[k_GmresTriangle + (row * k_GmresSize) + row];
    }
}

// x += Z y
[shader("compute")]
[numthreads(256, 1, 1)]
void GmresUpdateCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;

    if (idx >= Uniforms.CellCount || CellCoeffIn[idx].x <= 0.0f)
    {
        return;
    }

    const uint steps = uint(GmresScalarsIn[k_GmresStep]);
    float2 change = float2(0.0f, 0.0f);

    for (uint i = 0u; i < steps; ++i)
    {
        change += GmresScalarsIn[k_GmresY + i] * GmresZIn[(i * Uniforms.CellCount) + idx];
    }

    VelRW[idx] = float4(VelRW[idx].xyz + FromFrame(CellPosIn[idx].xyz, change), 0.0f);
}
