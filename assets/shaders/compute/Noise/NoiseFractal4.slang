// One fractal loop for every 4D octave rule, the 4D counterpart of NoiseFractal. The loop owns the frequency, the
// per-octave seed and the per-octave rotation; the rule (NoiseRules4) owns the sum, the amplitude and the warp.
module NoiseFractal4;
__exported import NoiseField;
__exported import NoiseLattice;

// A 4D rotation with four irrational plane angles, built as the product of four Givens rotations (xy, zw, xz, yw)
// from multiples of the golden angle. It is orthonormal to 1e-16, so the lattices of successive octaves do not
// line up, as with k_OctaveRotation in 3D.
static const float4x4 k_OctaveRotation4 =
{
    float4(-0.148804793, -0.059055229, 0.722198031, 0.672903870),
    float4(0.136317380, -0.064465009, -0.661592555, 0.734545523),
    float4(-0.233651364, -0.967409459, -0.048142534, -0.084901558),
    float4(0.951147594, -0.237646125, 0.195978548, -0.020856242),
};

static const float4x4 k_Identity4 =
{
    float4(1.0, 0.0, 0.0, 0.0),
    float4(0.0, 1.0, 0.0, 0.0),
    float4(0.0, 0.0, 1.0, 0.0),
    float4(0.0, 0.0, 0.0, 1.0),
};

/// A 4D basis summed over octaves by an octave rule. eval returns the rule's result, about [-1, 1].
public struct Fractal4<B : IBasis4, R : IOctaveRule4> : IField4
{
    public R rule;
    /// The frequency of the first octave.
    public float frequency;
    /// The frequency ratio of successive octaves.
    public float lacunarity;
    /// The octave count, clamped to [1, k_MaxOctaves].
    public int octaveCount;
    /// Octave i uses the seed seed + i.
    public uint seed;
    /// 1 rotates each octave by k_OctaveRotation4 relative to the one before it. 0 keeps every octave aligned.
    public int rotateOctaves;

    [Differentiable, NoDiffThis]
    public float eval(float4 p)
    {
        return rule.finish(runOctaves(p, octaveCount));
    }

    /// Runs the first stopOctave octaves (clamped to [1, k_MaxOctaves]) and returns the rule's state.
    [Differentiable, NoDiffThis]
    public OctaveState4 runOctaves(float4 p, no_diff int stopOctave)
    {
        const B basis = {};
        const int clampedCount = clamp(stopOctave, 1, k_MaxOctaves);
        const float4x4 stepRotation = rotateOctaves != 0 ? k_OctaveRotation4 : k_Identity4;

        OctaveState4 state = rule.begin();
        float4x4 rotation = stepRotation;
        float octaveFrequency = frequency;

        [MaxIters(16)]
        for (int octave = 0; octave < clampedCount; ++octave)
        {
            const float4 scaledPosition = p * octaveFrequency + state.sampleOffset;
            const float4 samplePosition = mul(scaledPosition, rotation);
            ValueGradient4 noise = basis.evalGrad(MakeLatticePoint4(samplePosition), seed + uint(octave));

            // the rules want the gradient with respect to the scaled position, before the rotation
            noise.gradient = mul(rotation, noise.gradient);

            OctaveContext context;
            context.octave = octave;
            context.frequency = octaveFrequency;
            context.lacunarity = lacunarity;
            rule.step(state, context, noise);

            octaveFrequency *= lacunarity;
            rotation = mul(rotation, stepRotation);
        }

        return state;
    }

    public float bound()
    {
        return 1.0;
    }
}
