implementing OceanRender;

// Whitecap coverage, shared by the fragment stage (OceanShading.slang) and the persistent foam (OceanFoam.slang), so
// that every foam slider drives both

float FastErf(float x)
{
    static const float a1 = 0.254829592f;
    static const float a2 = -0.284496736f;
    static const float a3 = 1.421413741f;
    static const float a4 = -1.453152027f;
    static const float a5 = 1.061405429f;
    static const float p = 0.3275911f;
    float signX = sign(x);
    float absX = abs(x);
    const float t = 1.0f / (1.0f + p * absX);
    const float y = 1.0f - (((((a5 * t + a4) * t) + a3) * t + a2) * t + a1) * t * exp(-absX * absX);
    return signX * y;
}

// See Dupuy et al. 2012, Real-time Animation and Rendering of Ocean Whitecaps
// grad_x and grad_y are the footprint in world xz: ddx and ddy of the surface position in the fragment stage, one
// texel in a compute pass. CascadeUv is affine, so mapping them into each cascade gives the same filter as an implicit
// Sample. threshold_bias raises the breaking threshold (in Jacobian units): the persistent foam passes its value here
float EvaluateWhitecapCoverage(float2 surface_xz, float2 grad_x, float2 grad_y, float threshold_bias)
{
    float muA = 0.0f;
    float varA = 0.0f;
    // the horizontal Jacobian tensor of the whole surface, minus the identity: (dDx/dx, dDz/dz, dDx/dz) summed over
    // the cascades. It is linear in the cascades and in the mips, so its filtered value is the footprint's mean
    float3 tensor = float3(0.0f);

    const SeaStateSample seaStateEnergy = SeaStateEnergy(surface_xz, grad_x, grad_y);
    [unroll]
    for (int cascade = 0; cascade < OCEAN_CASCADE_COUNT; ++cascade)
    {
        const float enabled = ViewCascadeWeight(cascade);
        const float foamWeight = ViewFoamWeight(cascade);
        const float remainder = 1.0f / OCEAN_CASCADE_COUNT;

        if (enabled > 0.0f)
        {
            const float cascadeEnergy = CascadeSeaStateEnergy(cascade, seaStateEnergy, 0.0f);
            const float cascadeAmplitude = sqrt(max(cascadeEnergy, 0.0f));

            float2 warpJtRow0;
            float2 warpJtRow1;
            const float3 uvw = float3(CascadeUv(surface_xz, cascade, warpJtRow0, warpJtRow1), float(cascade));
            const float2 uvGradX = WorldToCascade(grad_x, cascade) / ViewLengthScale(cascade);
            const float2 uvGradY = WorldToCascade(grad_y, cascade) / ViewLengthScale(cascade);
            // x: k_i^2, y: dDx/dz
            const float2 moments = Whitecaps.SampleGrad(OceanSampler, uvw, uvGradX, uvGradY).xy;
            const float2 stretch = Derivatives.SampleGrad(OceanSampler, uvw, uvGradX, uvGradY).zw;

            const float3 unwarpedTensor = CascadeTensorToWorld(float3(stretch, moments.y), cascade);
            const float3 warpedTensor = WarpTensor(unwarpedTensor, warpJtRow0, warpJtRow1);

            const float unwarpedDet =
                (1.0f + unwarpedTensor.x) * (1.0f + unwarpedTensor.y) - (unwarpedTensor.z * unwarpedTensor.z);
            const float warpedDet =
                (1.0f + warpedTensor.x) * (1.0f + warpedTensor.y) - (warpedTensor.z * warpedTensor.z);
            
            const float sampledJacobian = Displacement.SampleGrad(OceanSampler, uvw, uvGradX, uvGradY).w;
            const float jacobianDeviation = sampledJacobian + (warpedDet - unwarpedDet) - 1.0f;
            const float kMean = jacobianDeviation + remainder;
            muA += remainder + foamWeight * cascadeAmplitude * jacobianDeviation;
            varA += foamWeight * foamWeight * cascadeEnergy * max(0.0f, moments.x - kMean * kMean);
            tensor += (foamWeight * cascadeAmplitude) * warpedTensor;
        }
        else
        {
            // if cascade disabled, add "rest state" value with no variance
            muA += remainder;
        }
    }

    // Crest sharpness: the smaller eigenvalue of the Jacobian tensor measures compression along the most compressed
    // axis, so crests show as lines where the determinant (Dupuy's mean) shows blobs. Both are 1 at rest, so the
    // threshold means the same for each. 0 is the determinant, 1 the eigenvalue
    const float jxx = 1.0f + tensor.x;
    const float jzz = 1.0f + tensor.y;
    const float halfDifference = 0.5f * (jxx - jzz);
    const float minorEigenvalue = 0.5f * (jxx + jzz) - sqrt(halfDifference * halfDifference + tensor.z * tensor.z);
    muA = lerp(muA, minorEigenvalue, saturate(View.WhitecapParameters.z));

    const float sigmaSq = max(1e-4f, varA);
    const float sigmaA = sqrt(sigmaSq);

    // Wave breaking threshold: [-0.2, 0.2] default range
    // Soft range in UI [0, 1]; hard clamp allows creative pushing while stopping blowout
    const float threshold = clamp(View.WhitecapParameters.x, -0.5f, 1.5f);
    const float epsilon = threshold * 0.4f - 0.2f + threshold_bias;

    // Closed-form Gaussian integral over the pixel footprint (0.70710678 = sqrt(2)/2)
    const float errfIn = 0.70710678f * (epsilon - muA) / sigmaA;
    const float rawCoverage = saturate(0.5f + (0.5f * FastErf(errfIn)));

    // FoamAmount: linear coverage multiplier (0 = none, 1 = physical Dupuy, 2+ = heavy foam)
    // Hard clamp against negative amounts; saturate clamps maximum pixel coverage to 1.0
    const float foamAmount = max(0.0f, View.WhitecapParameters.y);
    const float whitecapCoverage = saturate(rawCoverage * foamAmount);

    return whitecapCoverage;
}
