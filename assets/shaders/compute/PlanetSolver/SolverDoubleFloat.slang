module SolverDoubleFloat;

// Credits: Dekker (1971); Knuth (1969), double-float arithmetic.
// References: applications/PlanetGen/continuum/REFERENCES.md

// Dekker/Knuth double-float error-free transformations on float2(hi, lo).
// Emulates ~48-bit mantissa precision on pure IEEE-754 float32 (zero float64, WebGPU-safe).
// `precise` emits SPIR-V NoContraction so --O3 / driver compilers cannot fold TwoSum/TwoProd errors to 0.

public float2 DfFromFloat(float value)
{
    return float2(value, 0.0f);
}

public float DfToFloat(float2 value)
{
    precise const float sum = value.x + value.y;
    return sum;
}

// Error-free sum assuming |a| >= |b|.
public float2 DfQuickTwoSum(float a, float b)
{
    precise const float s = a + b;
    precise const float diff = s - a;
    precise const float e = b - diff;
    return float2(s, e);
}

// Knuth (1969) error-free sum for arbitrary float32 inputs.
public float2 DfTwoSum(float a, float b)
{
    precise const float s = a + b;
    precise const float bb = s - a;
    precise const float sMinusBb = s - bb;
    precise const float aErr = a - sMinusBb;
    precise const float bErr = b - bb;
    precise const float e = aErr + bErr;
    return float2(s, e);
}

// Dekker/FMA error-free product for arbitrary float32 inputs.
public float2 DfTwoProd(float a, float b)
{
    precise const float p = a * b;
    precise const float e = fma(a, b, -p);
    return float2(p, e);
}

// Full-accuracy double-float addition.
public float2 DfAdd(float2 a, float2 b)
{
    const float2 s = DfTwoSum(a.x, b.x);
    const float2 t = DfTwoSum(a.y, b.y);
    precise const float c = s.y + t.x;
    const float2 v = DfQuickTwoSum(s.x, c);
    precise const float w = t.y + v.y;
    return DfQuickTwoSum(v.x, w);
}

// Full-accuracy double-float subtraction.
public float2 DfSub(float2 a, float2 b)
{
    return DfAdd(a, float2(-b.x, -b.y));
}

// Adds a float32 scalar to a double-float accumulator.
public float2 DfAddScalar(float2 a, float b)
{
    const float2 s = DfTwoSum(a.x, b);
    precise const float lo = s.y + a.y;
    return DfQuickTwoSum(s.x, lo);
}

// Subtracts a float32 scalar from a double-float accumulator.
public float2 DfSubScalar(float2 a, float b)
{
    return DfAddScalar(a, -b);
}

// Double-float multiplication.
public float2 DfMul(float2 a, float2 b)
{
    const float2 p = DfTwoProd(a.x, b.x);
    precise const float c = fma(a.x, b.y, a.y * b.x);
    precise const float lo = p.y + c;
    return DfQuickTwoSum(p.x, lo);
}

// Multiplies a double-float value by a float32 scalar.
public float2 DfMulScalar(float2 a, float b)
{
    const float2 p = DfTwoProd(a.x, b);
    precise const float lo = fma(a.y, b, p.y);
    return DfQuickTwoSum(p.x, lo);
}

// Accumulates a * b into a double-float sum using exact DfTwoProd.
public float2 DfFmaScalar(float2 acc, float a, float b)
{
    return DfAdd(acc, DfTwoProd(a, b));
}
