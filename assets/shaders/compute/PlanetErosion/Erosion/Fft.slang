implementing ErosionPatch;

// Float32 complex 2D FFT on a square N x N buffer, N = 256, 512 or 1024. Row pass and column pass.
//
// The base is the OceanFft radix-4 FFT (IfftRadix4.slang): digit reversal on the global read, one float sincos
// per butterfly with double-angle and triple-angle twiddles, the adds-and-swizzles 4-point combine, a radix-2
// tail for odd log2 sizes, and lines transformed in LDS with one barrier per stage.
//
// Changes from OceanFft:
// - float32 data (OceanFft uses half4, two complex values per element), so one complex value per element.
// - Forward (e^-i) and inverse (e^+i). The inverse scales by 1/N per axis, in the last write.
// - Plain buffer input and output: no fused spectrum or resolve. The transform runs in place.
// - The size N is a uniform. A group holds 256 threads and 4 lines. A thread loops over N / 256 butterflies per
//   stage, so one group shape serves 256, 512 and 1024.
// - No wave shuffle stage. Stage 0 runs in registers, the other stages use LDS.
//
// Radix-4 stage with stride S: butterfly j of a group of 4S reads the elements base + j + k * S, multiplies
// element k by w^k with w = e^(+-2 pi i j / 4S), and runs a 4-point DFT. Stage 0 has S = 1 and w = 1.

static const uint k_FftThreads = 256u;
static const uint k_FftLines = 4u;
static const uint k_FftMaxSize = 1024u;
static const float k_FftTwoPi = 6.28318530717958647692f;

RWStructuredBuffer<float2> FftDataRW;

// 4 lines of the largest size. Every entry point of this file shares it.
internal groupshared float2 FftLds[k_FftLines * k_FftMaxSize];

internal float2 FftComplexMul(float2 left, float2 right)
{
    return float2(left.x * right.x - left.y * right.y, left.x * right.y + left.y * right.x);
}

// Returns the input position that decimation in time wants at `position`. The radix-4 digits reverse. The radix-2
// digit of an odd log2 size moves from the bottom to the top, because the radix-2 stage runs last.
internal uint FftInvDigitReverse4(uint position, uint log2Size)
{
    const uint remainder = log2Size & 1u;
    const uint radix4Bits = log2Size - remainder;
    const uint radix4Digits = position & ((1u << radix4Bits) - 1u);

    // reversebits() also flips the two bits inside each digit, so swap each bit pair back
    const uint flipped = reversebits(radix4Digits) >> (32u - radix4Bits);
    const uint reversed = ((flipped & 0x55555555u) << 1u) | ((flipped >> 1u) & 0x55555555u);

    return (reversed << remainder) | (position >> radix4Bits);
}

internal uint FftGlobalIndex(bool columns, uint size, uint line, uint element)
{
    if (columns)
    {
        return element * size + line;
    }

    return line * size + element;
}

// Splits a unit number into a line slot and an index along the line. Rows put consecutive units on one line.
// Columns put consecutive units on consecutive lines, so adjacent threads read adjacent addresses.
internal void FftSplitUnit(bool columns, uint log2Size, uint unitsPerLineLog2, uint unit, out uint slot, out uint index)
{
    if (columns)
    {
        slot = unit & (k_FftLines - 1u);
        index = unit >> 2u;
        return;
    }

    slot = unit >> unitsPerLineLog2;
    index = unit & ((1u << unitsPerLineLog2) - 1u);
}

// The 4-point DFT y_m = sum_k a_k * (sign * i)^(mk). The powers are +-1 or +-i, so this is adds and swizzles.
internal void FftCombine4(float sign, inout float2 a0, inout float2 a1, inout float2 a2, inout float2 a3)
{
    const float2 sum02 = a0 + a2;
    const float2 diff02 = a0 - a2;
    const float2 sum13 = a1 + a3;
    const float2 diff13 = a1 - a3;
    const float2 diff13TimesI = float2(-diff13.y, diff13.x) * sign;

    a0 = sum02 + sum13;
    a1 = diff02 + diff13TimesI;
    a2 = sum02 - sum13;
    a3 = diff02 - diff13TimesI;
}

// w^1, w^2 and w^3 for butterfly j of the stage with this stride. One float sincos, then the double-angle and
// triple-angle identities. The sign of the angle picks forward or inverse.
internal void FftTwiddles(float sign, uint stride, uint j, out float2 twiddle1, out float2 twiddle2, out float2 twiddle3)
{
    const float theta = (k_FftTwoPi / float(4u * stride)) * float(j);
    float sinTheta;
    float cosTheta;
    sincos(theta, sinTheta, cosTheta);
    sinTheta *= sign;

    const float cos2 = cosTheta * cosTheta - sinTheta * sinTheta;
    const float sin2 = 2.0f * sinTheta * cosTheta;
    const float cos3 = cosTheta * (cosTheta * cosTheta - 3.0f * sinTheta * sinTheta);
    const float sin3 = sinTheta * (3.0f * cosTheta * cosTheta - sinTheta * sinTheta);

    twiddle1 = float2(cosTheta, sinTheta);
    twiddle2 = float2(cos2, sin2);
    twiddle3 = float2(cos3, sin3);
}

internal void FftRunLines(bool columns, uint groupIndex, uint threadIndex, uint size, uint inverse)
{
    const uint log2Size = uint(firstbithigh(size));
    const uint remainder = log2Size & 1u;
    const uint radix4Stages = (log2Size - remainder) >> 1u;
    const uint unitsPerLineLog2 = log2Size - 2u;
    const uint unitsPerThread = size / k_FftThreads;
    const float sign = (inverse != 0u) ? 1.0f : -1.0f;
    const float outputScale = (inverse != 0u) ? (1.0f / float(size)) : 1.0f;
    const uint firstLine = groupIndex * k_FftLines;

    // stage 0 in registers: the digit reversal happens on the global read
    for (uint iteration = 0u; iteration < unitsPerThread; ++iteration)
    {
        uint slot;
        uint index;
        FftSplitUnit(columns, log2Size, unitsPerLineLog2, threadIndex + iteration * k_FftThreads, slot, index);

        const uint line = firstLine + slot;
        const uint position = index * 4u;
        float2 a0 = FftDataRW[FftGlobalIndex(columns, size, line, FftInvDigitReverse4(position, log2Size))];
        float2 a1 = FftDataRW[FftGlobalIndex(columns, size, line, FftInvDigitReverse4(position + 1u, log2Size))];
        float2 a2 = FftDataRW[FftGlobalIndex(columns, size, line, FftInvDigitReverse4(position + 2u, log2Size))];
        float2 a3 = FftDataRW[FftGlobalIndex(columns, size, line, FftInvDigitReverse4(position + 3u, log2Size))];
        FftCombine4(sign, a0, a1, a2, a3);

        const uint ldsBase = slot * size + position;
        FftLds[ldsBase] = a0;
        FftLds[ldsBase + 1u] = a1;
        FftLds[ldsBase + 2u] = a2;
        FftLds[ldsBase + 3u] = a3;
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint stage = 1u; stage < radix4Stages; ++stage)
    {
        const bool writesGlobal = (remainder == 0u) && (stage == radix4Stages - 1u);
        const uint stride = 1u << (2u * stage);

        for (uint iteration = 0u; iteration < unitsPerThread; ++iteration)
        {
            uint slot;
            uint index;
            FftSplitUnit(columns, log2Size, unitsPerLineLog2, threadIndex + iteration * k_FftThreads, slot, index);

            const uint j = index & (stride - 1u);
            const uint firstElement = ((index - j) << 2u) + j;
            const uint ldsBase = slot * size + firstElement;

            float2 a0 = FftLds[ldsBase];
            float2 a1 = FftLds[ldsBase + stride];
            float2 a2 = FftLds[ldsBase + 2u * stride];
            float2 a3 = FftLds[ldsBase + 3u * stride];

            float2 twiddle1;
            float2 twiddle2;
            float2 twiddle3;
            FftTwiddles(sign, stride, j, twiddle1, twiddle2, twiddle3);

            a1 = FftComplexMul(twiddle1, a1);
            a2 = FftComplexMul(twiddle2, a2);
            a3 = FftComplexMul(twiddle3, a3);
            FftCombine4(sign, a0, a1, a2, a3);

            if (writesGlobal)
            {
                const uint line = firstLine + slot;
                FftDataRW[FftGlobalIndex(columns, size, line, firstElement)] = a0 * outputScale;
                FftDataRW[FftGlobalIndex(columns, size, line, firstElement + stride)] = a1 * outputScale;
                FftDataRW[FftGlobalIndex(columns, size, line, firstElement + 2u * stride)] = a2 * outputScale;
                FftDataRW[FftGlobalIndex(columns, size, line, firstElement + 3u * stride)] = a3 * outputScale;
            }
            else
            {
                FftLds[ldsBase] = a0;
                FftLds[ldsBase + stride] = a1;
                FftLds[ldsBase + 2u * stride] = a2;
                FftLds[ldsBase + 3u * stride] = a3;
            }
        }

        if (!writesGlobal)
        {
            GroupMemoryBarrierWithGroupSync();
        }
    }

    if (remainder == 0u)
    {
        return;
    }

    // radix-2 tail on elements j and j + N/2: two butterflies per radix-4 unit
    const uint halfSize = size >> 1u;

    for (uint iteration = 0u; iteration < unitsPerThread * 2u; ++iteration)
    {
        uint slot;
        uint index;
        FftSplitUnit(columns, log2Size, unitsPerLineLog2 + 1u, threadIndex + iteration * k_FftThreads, slot, index);

        const uint ldsBase = slot * size + index;
        const float theta = (k_FftTwoPi / float(size)) * float(index);
        float sinTheta;
        float cosTheta;
        sincos(theta, sinTheta, cosTheta);

        const float2 twiddle = float2(cosTheta, sinTheta * sign);
        const float2 low = FftLds[ldsBase];
        const float2 high = FftComplexMul(twiddle, FftLds[ldsBase + halfSize]);

        const uint line = firstLine + slot;
        FftDataRW[FftGlobalIndex(columns, size, line, index)] = (low + high) * outputScale;
        FftDataRW[FftGlobalIndex(columns, size, line, index + halfSize)] = (low - high) * outputScale;
    }
}

// One group transforms 4 rows. Dispatch size / 4 groups. inverse is 0 for forward and 1 for inverse.
[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionFftRowsCS(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex, uniform uint size, uniform uint inverse)
{
    FftRunLines(false, groupId.x, threadIndex, size, inverse);
}

// One group transforms 4 columns. Dispatch size / 4 groups.
[shader("compute")]
[numthreads(256, 1, 1)]
void ErosionFftColumnsCS(uint3 groupId : SV_GroupID, uint threadIndex : SV_GroupIndex, uniform uint size, uniform uint inverse)
{
    FftRunLines(true, groupId.x, threadIndex, size, inverse);
}
