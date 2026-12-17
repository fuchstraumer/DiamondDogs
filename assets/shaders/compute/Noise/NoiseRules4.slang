// The octave rules of Fractal4<B, R>: the 4D ports of Fbm, Billow, RidgedMulti, Swiss and Jordan from NoiseRules. Each
// rule does the same arithmetic as its 3D version, on float4 offsets and gradients, so the sources named in NoiseRules
// apply here too. Every rule returns about [-1, 1] from finish.
module NoiseRules4;
import LodestoneAttributes;
import NoiseRules;
__exported import NoiseField;

[Differentiable]
OctaveState4 MakeOctaveState4()
{
    OctaveState4 state;
    state.sum = 0.0;
    state.amplitude = 1.0;
    state.envelope = 1.0;
    state.range = 0.0;
    state.weight = 1.0;
    state.sampleOffset = float4(0.0);
    state.warpSum = float4(0.0);
    state.dampSum = float4(0.0);
    return state;
}

/// Fractional Brownian motion: sum of amplitude * n, with the amplitude scaled by gain each octave.
[ls_axis_interface_impl("IOctaveRule4")]
public struct Fbm4 : IOctaveRule4
{
    public float gain;

    [Differentiable, NoDiffThis]
    public OctaveState4 begin()
    {
        return MakeOctaveState4();
    }

    [Differentiable, NoDiffThis]
    public void step(inout OctaveState4 state, no_diff OctaveContext context, ValueGradient4 noise)
    {
        state.sum += state.amplitude * noise.value;
        state.range += state.amplitude;
        state.amplitude *= gain;
    }

    [Differentiable, NoDiffThis]
    public float finish(OctaveState4 state)
    {
        return state.sum / state.range;
    }
}

/// Billow: FBM of 2|n| - 1, moved back to [-1, 1].
[ls_axis_interface_impl("IOctaveRule4")]
public struct Billow4 : IOctaveRule4
{
    public float gain;

    [Differentiable, NoDiffThis]
    public OctaveState4 begin()
    {
        return MakeOctaveState4();
    }

    [Differentiable, NoDiffThis]
    public void step(inout OctaveState4 state, no_diff OctaveContext context, ValueGradient4 noise)
    {
        state.sum += state.amplitude * (2.0 * abs(noise.value) - 1.0);
        state.range += state.amplitude;
        state.amplitude *= gain;
    }

    [Differentiable, NoDiffThis]
    public float finish(OctaveState4 state)
    {
        return state.sum / state.range;
    }
}

/// Musgrave's ridged multifractal. The signal is (offset - |n|)^2, weighted by the octave before it, with the spectral
/// weight lacunarity^(-H * i).
[ls_axis_interface_impl("IOctaveRule4")]
public struct RidgedMulti4 : IOctaveRule4
{
    /// Musgrave's default is 1.0.
    public float offset;
    /// The feedback gain. Musgrave's default is 2.0.
    public float gain;
    /// The spectral exponent H. Musgrave's default is 1.0.
    public float spectralExponent;

    [Differentiable, NoDiffThis]
    public OctaveState4 begin()
    {
        return MakeOctaveState4();
    }

    [Differentiable, NoDiffThis]
    public void step(inout OctaveState4 state, no_diff OctaveContext context, ValueGradient4 noise)
    {
        const float ridge = offset - abs(noise.value);
        const float signal = ridge * ridge * state.weight;
        const float largestRidge = max(abs(offset), abs(offset - 1.0));

        state.sum += signal * state.envelope;
        state.range += largestRidge * largestRidge * state.envelope;
        state.weight = saturate(signal * gain);
        state.envelope *= pow(context.lacunarity, -spectralExponent);
    }

    [Differentiable, NoDiffThis]
    public float finish(OctaveState4 state)
    {
        return 2.0 * state.sum / state.range - 1.0;
    }
}

/// Swiss turbulence (de Carpentier). The fields have the meanings that they have in Swiss.
[ls_axis_interface_impl("IOctaveRule4")]
public struct Swiss4 : IOctaveRule4
{
    public float gain;
    public float warpStrength;
    public int compoundingWarp;
    public int warpFalloff;
    public int smoothClamp;

    [Differentiable, NoDiffThis]
    public OctaveState4 begin()
    {
        return MakeOctaveState4();
    }

    [Differentiable, NoDiffThis]
    public void step(inout OctaveState4 state, no_diff OctaveContext context, ValueGradient4 noise)
    {
        const float warpScale = warpFalloff != 0 ? pow(context.lacunarity, -float(context.octave)) : 1.0;

        state.sum += state.amplitude * (1.0 - abs(noise.value));
        state.range += state.envelope;
        state.warpSum += state.amplitude * warpScale * noise.gradient * -noise.value;

        if (compoundingWarp != 0)
        {
            state.sampleOffset = state.sampleOffset * context.lacunarity + warpStrength * state.warpSum;
        }
        else
        {
            const float nextRelativeFrequency = pow(context.lacunarity, float(context.octave + 1));
            state.sampleOffset = warpStrength * state.warpSum * nextRelativeFrequency;
        }

        // the sum is never negative here, so only the upper clamp matters
        const float clampedSum = smoothClamp != 0 ? SmoothMin(state.sum, 1.0, k_SwissClampSmoothing) : saturate(state.sum);
        state.amplitude *= gain * clampedSum;
        state.envelope *= gain;
    }

    [Differentiable, NoDiffThis]
    public float finish(OctaveState4 state)
    {
        return 2.0 * state.sum / state.range - 1.0;
    }
}

/// Jordan turbulence (de Carpentier). The fields have the meanings that they have in Jordan.
[ls_axis_interface_impl("IOctaveRule4")]
public struct Jordan4 : IOctaveRule4
{
    public float gain1;
    public float gain;
    public float warp0;
    public float warp;
    public float damp0;
    public float damp;
    public float dampScale;

    [Differentiable, NoDiffThis]
    public OctaveState4 begin()
    {
        return MakeOctaveState4();
    }

    [Differentiable, NoDiffThis]
    public void step(inout OctaveState4 state, no_diff OctaveContext context, ValueGradient4 noise)
    {
        const float squared = noise.value * noise.value;
        const float4 squaredGradient = noise.value * noise.gradient;

        if (context.octave == 0)
        {
            state.sum = squared;
            state.range = 1.0;
            state.warpSum = warp0 * squaredGradient;
            state.dampSum = damp0 * squaredGradient;
            state.envelope = gain1;
            state.amplitude = gain1 * gain;
            state.weight = gain1 * gain;
        }
        else
        {
            state.sum += state.amplitude * squared;
            state.range += state.weight;
            state.warpSum += warp * squaredGradient;
            state.dampSum += damp * squaredGradient;
            state.envelope *= gain;
            state.amplitude = state.envelope * (1.0 - dampScale / (1.0 + dot(state.dampSum, state.dampSum)));
            state.weight = state.envelope;
        }

        state.sampleOffset = state.warpSum;
    }

    [Differentiable, NoDiffThis]
    public float finish(OctaveState4 state)
    {
        return 2.0 * state.sum / state.range - 1.0;
    }
}
