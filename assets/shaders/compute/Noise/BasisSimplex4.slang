// 4D simplex noise, after Ken Perlin ("Noise hardware", SIGGRAPH 2001 course notes) as Stefan Gustavson explains it in
// "Simplex noise demystified" (2005). The code is written from the math. The corner order comes from ranking the
// components of the offset, so that no 64-entry lookup table is needed.
//
// The kernel radius is r^2 = 0.5, as in Simplex3. A radius of 0.6 would cut each kernel at the simplex boundary.
implementing NoiseBases;

// estimated with r^2 = 0.5: max |n| = 0.015929 over a numpy reference with a stand-in hash. Re-measure with
// assets/scripts/measure_noise_ranges.py before this constant is trusted.
internal static const float k_Simplex4Scale = 62.7777;
internal static const float k_Simplex4RadiusSquared = 0.5;
internal static const float k_SkewFactor4 = 0.30901699437494745;   // (sqrt(5) - 1) / 4
internal static const float k_UnskewFactor4 = 0.13819660112501053; // (5 - sqrt(5)) / 20

/// Returns the offsets of the second, third and fourth simplex corners, from the order of the components of x0. A
/// component that is larger than every other component steps in all three corners, the second largest in the last two,
/// and the third largest in the last one. The smallest component never steps.
void SimplexCornerOffsets4(float4 x0, out int4 second, out int4 third, out int4 fourth)
{
    const int xGreaterY = x0.x > x0.y ? 1 : 0;
    const int xGreaterZ = x0.x > x0.z ? 1 : 0;
    const int xGreaterW = x0.x > x0.w ? 1 : 0;
    const int yGreaterZ = x0.y > x0.z ? 1 : 0;
    const int yGreaterW = x0.y > x0.w ? 1 : 0;
    const int zGreaterW = x0.z > x0.w ? 1 : 0;

    // the rank of a component is the number of components that it is greater than
    const int4 rank = int4(xGreaterY + xGreaterZ + xGreaterW,
                           1 - xGreaterY + yGreaterZ + yGreaterW,
                           2 - xGreaterZ - yGreaterZ + zGreaterW,
                           3 - xGreaterW - yGreaterW - zGreaterW);

    second = int4(rank >= 3);
    third = int4(rank >= 2);
    fourth = int4(rank >= 1);
}

/// Adds the value and the gradient of one corner kernel: (r^2 - |x|^2)^4 * dot(g, x).
[Differentiable]
void AccumulateSimplexCorner4(inout float value, inout float4 gradient, float4 offset, no_diff float4 corner_gradient)
{
    const float falloff = k_Simplex4RadiusSquared - dot(offset, offset);

    if (falloff <= 0.0)
    {
        return;
    }

    const float falloff2 = falloff * falloff;
    const float falloff4 = falloff2 * falloff2;
    const float ramp = dot(corner_gradient, offset);

    value += falloff4 * ramp;
    gradient += falloff4 * corner_gradient - 8.0 * falloff2 * falloff * ramp * offset;
}

[ls_axis_interface_impl("IBasis4")]
public struct Simplex4 : IBasis4
{
    [Differentiable, NoDiffThis]
    public float eval(LatticePoint4 p, uint seed)
    {
        return evalGrad(p, seed).value;
    }

    [Differentiable, NoDiffThis]
    public ValueGradient4 evalGrad(LatticePoint4 p, uint seed)
    {
        // The skew factor is irrational, so unlike Simplex3 the cell sum cannot be divided out exactly. We skew
        // the fraction with the float cell sum instead. Past a cell sum of about 2^20 the skew loses its low bits.
        const int4 cell = p.cell;
        const int cellSum = cell.x + cell.y + cell.z + cell.w;
        const float skew = (float(cellSum) + p.frac.x + p.frac.y + p.frac.z + p.frac.w) * k_SkewFactor4;
        const int4 skewStep = int4(detach(floor(p.frac + skew)));
        const int4 baseCorner = cell + skewStep;

        const int stepSum = skewStep.x + skewStep.y + skewStep.z + skewStep.w;
        const float4 x0 = p.frac - float4(skewStep) + float(cellSum + stepSum) * k_UnskewFactor4;

        int4 second;
        int4 third;
        int4 fourth;
        SimplexCornerOffsets4(detach(x0), second, third, fourth);

        const float4 x1 = x0 - float4(second) + k_UnskewFactor4;
        const float4 x2 = x0 - float4(third) + 2.0 * k_UnskewFactor4;
        const float4 x3 = x0 - float4(fourth) + 3.0 * k_UnskewFactor4;
        const float4 x4 = x0 - 1.0 + 4.0 * k_UnskewFactor4;

        const float4 g0 = EdgeGradient4(baseCorner, seed);
        const float4 g1 = EdgeGradient4(baseCorner + second, seed);
        const float4 g2 = EdgeGradient4(baseCorner + third, seed);
        const float4 g3 = EdgeGradient4(baseCorner + fourth, seed);
        const float4 g4 = EdgeGradient4(baseCorner + int4(1, 1, 1, 1), seed);

        float value = 0.0;
        float4 gradient = float4(0.0);
        AccumulateSimplexCorner4(value, gradient, x0, g0);
        AccumulateSimplexCorner4(value, gradient, x1, g1);
        AccumulateSimplexCorner4(value, gradient, x2, g2);
        AccumulateSimplexCorner4(value, gradient, x3, g3);
        AccumulateSimplexCorner4(value, gradient, x4, g4);

        ValueGradient4 result;
        result.value = k_Simplex4Scale * value;
        result.gradient = k_Simplex4Scale * gradient;
        return result;
    }
}
