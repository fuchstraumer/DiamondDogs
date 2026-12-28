implementing OceanDeferred;
__include OceanDeferredBindings;
__include OceanDeferredCommon;

import HillaireAtmosphere;
import ddColor;
import ddEon;

internal float GlintHash01(int2 cell, uint level, uint timeBucket)
{
    uint h = asuint(cell.x) * 0x9E3779B1u ^ asuint(cell.y) * 0x85EBCA77u ^ (level * 0xC2B2AE3Du) ^ (timeBucket * 0x27D4EB2Fu);
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    h *= 0x846CA68Bu;
    h ^= h >> 16u;
    return float(h & 0x00FFFFFFu) * (1.0f / 16777216.0f);
}

internal float SampleGlintScale(
    float2 worldXZ,
    float cellSize,
    uint level,
    float timePhase,
    float hitProb,
    float facetCount)
{
    const float2 gridPos = worldXZ / max(cellSize, 1e-4f);
    const int2 cell = int2(floor(gridPos));
    const uint t0 = uint(floor(timePhase));
    const float tFrac = frac(timePhase);
    const float tSmooth = tFrac * tFrac * (3.0f - 2.0f * tFrac);

    const float u0 = GlintHash01(cell, level, t0);
    const float u1 = GlintHash01(cell, level, t0 + 1u);

    // Energy-conserving stochastic binomial approximation around expected hit count mu = N * p:
    // for small mu, rare bright pinpricks; for large mu (far horizon), converges smoothly to 1.0.
    const float mu = max(facetCount * hitProb, 1e-5f);
    const float sigma = sqrt(mu * max(1.0f - hitProb, 0.0f));

    // Box-Muller-free lightweight heavy-tail sparkle draw for small mu, Gaussian for large mu
    static const float kMaxGlintGain = 12.0f;
    const float pSmall = max(hitProb, 1.0f / kMaxGlintGain);
    const float z0 = (u0 < pSmall) ? (1.0f / pSmall) : 0.0f;
    const float z1 = (u1 < pSmall) ? (1.0f / pSmall) : 0.0f;
    const float smallN = lerp(z0, z1, tSmooth);

    const float g0 = max(0.0f, 1.0f + (sigma / mu) * ((u0 - 0.5f) * 3.4641016f));
    const float g1 = max(0.0f, 1.0f + (sigma / mu) * ((u1 - 0.5f) * 3.4641016f));
    const float largeN = lerp(g0, g1, tSmooth);

    const float regimeBlend = smoothstep(0.5f, 4.0f, mu);
    return min(lerp(smallN, largeN, regimeBlend), 12.0f);
}

internal float EvaluateOceanSunGlintModulator(
    float2 worldXZ,
    float viewDistMeters,
    float ndotv,
    float baseSpec,
    float timeSeconds,
    uint renderHeight)
{
    const float pixSize = viewDistMeters * (1.2f / max(float(renderHeight), 1.0f)) / max(sqrt(max(ndotv, 0.01f)), 0.25f);
    const float facetSize = 0.08f;
    const float facetCount = max(1.0f, (pixSize / facetSize) * (pixSize / facetSize));

    // Sun disk solid angle (~0.53 deg) times base BRDF gives per-facet alignment probability
    const float sunSolidAngle = 6.8e-5f;
    const float hitProb = clamp(baseSpec * sunSolidAngle * 18.0f, 1e-4f, 0.5f);

    const float logScale = log2(max(pixSize, facetSize));
    const float l0f = floor(logScale);
    const float lFrac = logScale - l0f;
    const uint l0 = uint(max(0.0f, l0f + 16.0f));
    const float cell0 = exp2(l0f);
    const float cell1 = cell0 * 2.0f;

    // Gentle shimmer rate (~3 Hz) so glints twinkle like passing capillary facets
    const float timePhase = timeSeconds * 3.0f;
    const float s0 = SampleGlintScale(worldXZ, cell0, l0, timePhase, hitProb, facetCount);
    const float s1 = SampleGlintScale(worldXZ, cell1, l0 + 1u, timePhase, hitProb, facetCount * 4.0f);
    return lerp(s0, s1, lFrac);
}

// -------------------------------------------------------------------------------------------------
// 3. OceanDeferredLightingCS
// Deferred shading with dual-depth refraction, wave-crest SSR, EON foam, and aerial perspective.
// -------------------------------------------------------------------------------------------------

// dispatch ((Push.Dimensions.x + 7) / 8, (Push.Dimensions.y + 7) / 8, 1)
[shader("compute")]
[numthreads(8, 8, 1)]
void OceanDeferredLightingCS(
    uint3 id : SV_DispatchThreadID,
    uniform DeferredLightingPushConstants Push)
{
    if (id.x >= Push.Dimensions.x || id.y >= Push.Dimensions.y)
    {
        return;
    }

    const int2 coord = int2(id.xy);
    const float oceanDepth = SceneDepthTexture.Load(int3(coord, 0));
    const float opaqueDepth = OpaqueDepthTexture.Load(int3(coord, 0));

    // Reverse-Z: the water drew here only if the scene depth is nearer than the opaque depth.
    if (oceanDepth <= opaqueDepth)
    {
        if (GetSurfaceDebugMode() != SURF_DEBUG_OFF)
        {
            HdrLightingOutput.Store(coord, float4(0.05f, 0.05f, 0.08f, 1.0f));
            return;
        }

        if (GetSsrDebugMode() != SSR_DEBUG_OFF)
        {
            HdrLightingOutput.Store(coord, float4(1.0f, 0.0f, 1.0f, 1.0f));
            return;
        }

        if ((Frame.UseBrunetonAtmosphere != 0u) && (GetAtmosphereDebugMode() != ATMOS_DEBUG_OFF))
        {
            HdrLightingOutput.Store(coord, float4(1.0f, 0.0f, 1.0f, 1.0f));
            return;
        }

        HdrLightingOutput.Store(coord, OpaqueColorTexture.Load(int3(coord, 0)));
        return;
    }

    const float2 uv = (float2(coord) + 0.5f) * Push.InvDimensions;
    const float2 ndc = float2(uv.x * 2.0f - 1.0f, 1.0f - uv.y * 2.0f);
    const float4 oceanClip = float4(ndc.x, ndc.y, oceanDepth, 1.0f);
    const float3 oceanWorldPos = ClipToWorld(oceanClip, Push.InvViewProjection);

    const float4 gNormalSigma = GBufferNormalSigmaFiltered.Load(int3(coord, 0));
    const float2 normalXz = gNormalSigma.xy;
    const float normalY = sqrt(max(0.0f, 1.0f - dot(normalXz, normalXz)));
    float3 normal = normalize(float3(normalXz.x, normalY, normalXz.y));
    const float2 sigmaSq = gNormalSigma.zw;

    const float4 gFoamSss = GBufferFoamSss.Load(int3(coord, 0));
    const float whitecaps = gFoamSss.x;
    const float underwaterFoam = gFoamSss.y;
    const float foamRoughness = gFoamSss.z;
    const float2 relXz = oceanWorldPos.xz - View.CameraPositionTime.xz;
    const float curvatureDrop = 0.5f * dot(relXz, relXz) / Frame.PlanetRadius;
    const float displacementY = oceanWorldPos.y + curvatureDrop;

    const float4 gMotionFoam = GBufferMotionFoam.Load(int3(coord, 0));
    const float2 foamNormalXy = gMotionFoam.zw;

    const float3 toCameraVec = View.CameraPositionTime.xyz - oceanWorldPos;
    const float viewDistMeters = length(toCameraVec);
    const float3 toCamera = toCameraVec / max(1e-5f, viewDistMeters);
    normal = RegularizeGrazingNormal(toCamera, normal, sigmaSq);
    const float3 toSun = View.SunDirectionSeabedDepth.xyz;

    // The LEADR variances are along world x and z, so the specular's frame must be too: world x made orthogonal to
    // the normal. A frame from cross(up, N) turns with the normal's tilt direction, and its switch for near-flat
    // normals was a hard edge: with anisotropic variance, both drew flat, sharp-edged patches in the sun glint
    const float3 tangentX = normalize(float3(1.0f, 0.0f, 0.0f) - normal * normal.x);
    const float3 tangentY = cross(normal, tangentX);

    // Dual-depth seabed reconstruction and refracted sampling
    float3 seabedWorldPos;
    if (opaqueDepth > 0.0f)
    {
        const float4 seabedClip = float4(ndc.x, ndc.y, opaqueDepth, 1.0f);
        seabedWorldPos = ClipToWorld(seabedClip, Push.InvViewProjection);
    }
    else
    {
        seabedWorldPos = float3(oceanWorldPos.x, -View.SunDirectionSeabedDepth.w, oceanWorldPos.z);
    }

    const float waterPathLength = max(0.1f, length(oceanWorldPos - seabedWorldPos));
    const float2 refractOffset = normalXz * (0.02f * saturate(waterPathLength * 0.1f));
    const float2 refractedUv = clamp(uv + refractOffset, float2(0.001f), float2(0.999f));
    // Only opaque geometry shows through the water: where the refracted ray finds none (the cleared depth), the water
    // is deep, and the colour is black, not the sky behind it
    const float refractedOpaqueDepth = OpaqueDepthTexture.SampleLevel(PointClampSampler, refractedUv, 0.0f);
    const float3 refractedSeabedColor = (refractedOpaqueDepth > 0.0f)
        ? OpaqueColorTexture.SampleLevel(LinearClampSampler, refractedUv, 0.0f).rgb
        : float3(0.0f);

    const float depth = max(0.1f, View.SunDirectionSeabedDepth.w);
    const float3 waterExtinction = float3(0.22f, 0.045f, 0.015f);
    const float viewPathLength = depth / max(0.01f, toCamera.y);
    const float3 viewAttenuation = exp(-waterExtinction * viewPathLength);
    const float viewTransmission = Ap1Luminance(viewAttenuation);
    float waterOpacity = saturate(1.0f - viewTransmission);
    waterOpacity = saturate(lerp(waterOpacity, 1.0f, smoothstep(1500.0f, 3000.0f, viewDistMeters)));

    const float3 activeSunRadianceAp1 = (Frame.UseBrunetonAtmosphere != 0u)
        ? DeferredAtmosphereLighting[0].SunRadianceAp1.xyz
        : Frame.SunRadianceAp1;
    const float4 activeSkyShCoeffs[9] = (Frame.UseBrunetonAtmosphere != 0u)
        ? DeferredAtmosphereLighting[0].SkyShCoeffs
        : Frame.SkyShCoeffs;
    const float3 skyDownwelling = EvaluateShIrradiance(float3(0.0f, 1.0f, 0.0f), activeSkyShCoeffs) * Frame.SkyIntensityScale;

    // Sky reflection evaluation
    // Rough microfacets scatter the reflection cone upward toward the darker zenith and toward hemispherical sky
    // radiance, while calm slicks (low sigmaSq) stay mirror-tight on the brighter lower sky / horizon.
    float3 reflectDir = reflect(-toCamera, normal);
    reflectDir.y = max(0.01f, reflectDir.y);
    reflectDir = normalize(reflectDir);

    const float roughSigma = sqrt(max(0.0f, sigmaSq.x + sigmaSq.y));

    float3 skyRadiance = float3(0.0f);
    if (Frame.UseBrunetonAtmosphere != 0u)
    {
        // Average the sky view over the facets of the rough surface: five taps in slope space, at the mean slope and at
        // one standard deviation of the slope to each side along x and z. Rough water then picks up the brighter low
        // sky, and a slick (small sigma) keeps the mirror direction. Near nadir, the old lerp toward zenith could not
        // tell rough water from a slick, because the reflection already pointed at zenith
        const float2 meanSlope = float2(-normal.x, -normal.z) / max(normal.y, 0.05f);
        const float2 slopeSigma = sqrt(max(sigmaSq, float2(0.0f)));
        static const float2 k_SkyTapOffsets[5] = { float2(0, 0), float2(1, 0), float2(-1, 0), float2(0, 1), float2(0, -1) };
        static const float k_SkyTapWeights[5] = { 0.4f, 0.15f, 0.15f, 0.15f, 0.15f };
        float3 specularSky = float3(0.0f);
        [unroll]
        for (int tap = 0; tap < 5; ++tap)
        {
            const float2 tapSlope = meanSlope + k_SkyTapOffsets[tap] * slopeSigma;
            const float3 tapNormal = normalize(float3(-tapSlope.x, 1.0f, -tapSlope.y));
            float3 tapDir = reflect(-toCamera, tapNormal);
            tapDir.y = max(0.01f, tapDir.y);
            specularSky += k_SkyTapWeights[tap] * SampleHillaireSkyView(
                DeferredSkyViewLut,
                SkyDomeSampler,
                normalize(tapDir));
        }
        specularSky *= Frame.SkyIntensityScale;
        const float3 diffuseSky = skyDownwelling * DEFERRED_INV_PI;
        skyRadiance = lerp(specularSky, diffuseSky, saturate(roughSigma * 1.1f) * 0.45f);
    }
    else if (Frame.UseSkyTexture != 0u)
    {
        const float phi = atan2(reflectDir.z, reflectDir.x);
        const float theta = acos(clamp(reflectDir.y, -1.0f, 1.0f));
        const float2 skyUv = float2(phi * (0.5f / 3.14159265f) + 0.5f, theta * (1.0f / 3.14159265f));
        const float roughnessBias = 0.5f * log2(max(1.0f, (sigmaSq.x + sigmaSq.y) * 128.0f));
        skyRadiance = SkyDomeTexture.SampleLevel(SkyDomeSampler, skyUv, roughnessBias).rgb * Frame.SkyIntensityScale;
    }
    else
    {
        // irradiance / pi is the cosine-weighted mean radiance around the reflection direction
        skyRadiance = EvaluateShIrradiance(reflectDir, Frame.SkyShCoeffs) * (DEFERRED_INV_PI * Frame.SkyIntensityScale);
    }

    // Screen-space wave crest reflections (SSR). A fixed 12 step linear march of about 22 m along the reflection
    // ray. It reads the full resolution depth only and never touches the Hi-Z mips. A step hits when the ray is behind
    // the depth surface by less than a thickness in metres of view depth. The thickness limit is the step length,
    // with a floor, because a ray that crosses the surface between two steps can be that far behind it. The hit
    // weight fades by thickness, by ray distance, by screen distance from the shaded pixel and by screen edge, so no
    // binary boundary remains. SsrIntensity is the maximum weight.
    float3 reflectionColor = skyRadiance;
    float ssrDebugHit = 0.0f;
    float ssrDebugWeight = 0.0f;
    int ssrDebugStep = -1;
    float ssrDebugThickness = 0.0f;
    float ssrDebugDistance = 0.0f;
    if (Frame.SsrIntensity > 0.0f && reflectDir.y < 0.25f)
    {
        float hitWeight = 0.0f;
        float3 hitColor = float3(0.0f);
        float rayDist = 0.2f;
        int hitStep = -1;
        float hitThicknessMeters = 0.0f;

        [unroll]
        for (int step = 0; step < SSR_STEP_COUNT; ++step)
        {
            const float stepLength = 0.3f * pow(1.3f, float(step));
            rayDist += stepLength;
            const float3 marchPos = oceanWorldPos + reflectDir * rayDist;
            const float4 marchClip = mul(View.ViewProjection, float4(marchPos, 1.0f));

            if (marchClip.w <= 0.01f)
            {
                continue;
            }

            const float2 marchNdc = marchClip.xy / marchClip.w;
            const float2 marchUv = float2(marchNdc.x * 0.5f + 0.5f, 0.5f - marchNdc.y * 0.5f);
            const float marchDepth = marchClip.z / marchClip.w;

            if (!all(marchUv >= 0.0f) || !all(marchUv <= 1.0f))
            {
                continue;
            }

            // a ray that stays inside the shaded pixel reads the pixel's own depth, which is a false hit
            const float pixelDistance = length((marchUv - uv) * float2(Push.Dimensions));
            const float pixelGate = smoothstep(SSR_PIXEL_GATE_START, SSR_PIXEL_GATE_END, pixelDistance);

            if (pixelGate <= 0.0f)
            {
                continue;
            }

            const float sceneDepth = SceneDepthTexture.SampleLevel(PointClampSampler, marchUv, 0.0f);

            if (sceneDepth <= marchDepth)
            {
                continue;
            }

            const float3 sceneWorldPos = ClipToWorld(float4(marchNdc, sceneDepth, 1.0f), Push.InvViewProjection);
            const float sceneViewDepth = mul(View.ViewProjection, float4(sceneWorldPos, 1.0f)).w;
            const float thicknessMeters = marchClip.w - sceneViewDepth;
            const float thicknessLimit = max(SSR_MIN_THICKNESS_METERS, stepLength);

            if (thicknessMeters <= 0.0f || thicknessMeters >= thicknessLimit)
            {
                continue;
            }

            const float thicknessFade = 1.0f - smoothstep(0.5f * thicknessLimit, thicknessLimit, thicknessMeters);
            const float distanceFade = 1.0f - smoothstep(SSR_DISTANCE_FADE_START_METERS, SSR_DISTANCE_FADE_END_METERS, rayDist);
            const float edgeFade = saturate(1.0f - max(abs(marchUv.x * 2.0f - 1.0f), abs(marchUv.y * 2.0f - 1.0f)));
            const float3 sampledColor = HistoryColorTexture.SampleLevel(LinearClampSampler, marchUv, 0.0f).rgb;

            hitStep = step;
            hitThicknessMeters = thicknessMeters;

            if (!any(isnan(sampledColor)) && !any(isinf(sampledColor)))
            {
                hitColor = max(float3(0.0f), sampledColor);
                hitWeight = edgeFade * thicknessFade * distanceFade * pixelGate * Frame.SsrIntensity;
            }

            break;
        }

        reflectionColor = lerp(skyRadiance, hitColor, hitWeight);

        ssrDebugHit = hitStep >= 0 ? 1.0f : 0.0f;
        ssrDebugWeight = hitWeight;
        ssrDebugStep = hitStep;
        ssrDebugThickness = hitThicknessMeters;
        ssrDebugDistance = hitStep >= 0 ? rayDist : 0.0f;
    }

    const uint ssrDebugMode = GetSsrDebugMode();
    if (ssrDebugMode != SSR_DEBUG_OFF)
    {
        const float ssrScalar = EncodeSsrDebugScalar(ssrDebugMode, ssrDebugHit, ssrDebugWeight, ssrDebugStep, ssrDebugThickness, ssrDebugDistance);
        HdrLightingOutput.Store(coord, float4(ssrScalar, ssrScalar, ssrScalar, 1.0f));
        return;
    }

    // Ross-Bruneton-LEADR specular BRDF and Bruneton Fresnel
    const float effectiveFresnel = EvaluateBrunetonFresnel(toCamera, normal, sigmaSq);
    const float specularGain = max(0.0f, View.ShadingParameters.y);
    const float specularSun = EvaluateOceanSpecular(
        toSun,
        toCamera,
        normal,
        tangentX,
        tangentY,
        sigmaSq
    ) * specularGain;
    const float glintStrength = max(0.0f, Frame.SunGlintStrength);
    float glintMod = 1.0f;
    if (glintStrength > 0.0f && specularSun > 1e-4f)
    {
        const float rawGlint = EvaluateOceanSunGlintModulator(
            oceanWorldPos.xz,
            viewDistMeters,
            toCamera.y,
            specularSun,
            View.CameraPositionTime.w,
            Push.Dimensions.y);
        glintMod = max(0.0f, lerp(1.0f, rawGlint, glintStrength));
    }
    const float3 sunSpecularRadiance = activeSunRadianceAp1 * (specularSun * glintMod);

    // Submerged bubbles slightly perturb surface coherence without killing dielectric reflection;
    // whitecaps are already masked once by lerp(waterRadiance, foamRadiance, whitecaps)
    const float specularMask = 1.0f - 0.35f * underwaterFoam;

    // Directional crest SSS and water body scattering
    // Two-tone Beer-Lambert translucency: bright emerald/jade on thin backlit crest lips (Barre-Brisebois 2011
    // normal-distorted forward scatter), shifting to deeper cyan-cobalt on the thicker lower flank. Both terms
    // attenuate with grazingThickness and off-axis sun azimuth so mid/high-altitude and off-corridor waves stay sapphire.
    const float dSunCam = saturate(dot(-toSun, toCamera));
    const float sunCorridor = dSunCam * dSunCam;
    const float offAxisFade = smoothstep(0.05f, 0.65f, dSunCam);
    const float3 scatterDir = normalize(-toSun + normal * 0.45f);
    const float vDotScatter = saturate(dot(toCamera, scatterDir));
    const float vDotScatter2 = vDotScatter * vDotScatter;
    const float forwardScatter = vDotScatter2 * vDotScatter2 * offAxisFade;
    const float steepness = saturate(1.0f - normal.y);
    const float crestHeight = smoothstep(-0.35f, 2.0f, displacementY + steepness * 1.2f);
    const float flankHeight = smoothstep(-1.2f, 1.5f, displacementY);
    const float grazingThickness = saturate(1.15f - 0.85f * toCamera.y);
    const float wrapBacklit = saturate(dot(normal, -toSun) * 0.5f + 0.5f);
    const float thinWeight = forwardScatter * crestHeight * grazingThickness;
    const float broadBounce = 0.25f * wrapBacklit * flankHeight * grazingThickness * (0.08f + 0.92f * sunCorridor);
    const float3 deepScatterColor = Frame.WaterScatterColorAp1 * float3(0.15f, 0.42f, 1.05f);
    const float3 crestSss = activeSunRadianceAp1 * Frame.SssStrength
        * (Frame.WaterScatterColorAp1 * thinWeight + deepScatterColor * broadBounce);
    // body radiance = water-leaving reflectance (sr^-1) x downwelling irradiance: the sun on a horizontal surface plus
    // the sky. The reflectance is that of clear open ocean
    const float3 downwellingIrradiance = saturate(toSun.y) * activeSunRadianceAp1 + skyDownwelling;
    const float3 bodyScatter = Frame.WaterLeavingReflectanceAp1 * (Frame.BodyReflectanceScale * downwellingIrradiance);

    // Reflectance (sr^-1) of a shallow subsurface bubble cloud (~0.18-0.30 albedo / pi, tinted by shallow water absorption)
    const float3 bubbleAbsorption = exp(-waterExtinction * 1.5f); // ~1.5m round-trip in shallow bubbly layer
    const float3 bubbleReflectance = (float3(0.24f) * DEFERRED_INV_PI) * bubbleAbsorption;
    const float3 underwaterBubbleScatter = bubbleReflectance * downwellingIrradiance;

    const float3 waterSubsurface = lerp(bodyScatter, underwaterBubbleScatter, underwaterFoam) + crestSss;

    const float3 underwaterRadiance = (opaqueDepth > 0.0f)
        ? lerp(refractedSeabedColor, waterSubsurface, waterOpacity)
        : (waterSubsurface * waterOpacity);

    const float3 waterRadiance = lerp(underwaterRadiance, reflectionColor, effectiveFresnel)
        + sunSpecularRadiance * specularMask;

    // Portsmouth et al. (2024) EON rough diffuse foam
    float3 foamRadiance = float3(0.0f);
    if (whitecaps > 1.0e-4f)
    {
        const float3 foamAlbedo = gFoamSss.w * View.FoamTextureTint.xyz;
        const float3 foamNormal = normalize(
            normal + (0.35f * View.FoamTextureParameters.y) * (tangentX * foamNormalXy.x + tangentY * foamNormalXy.y));
        // Soften direct-sun normal toward macro wave normal so multi-scattering bubbles don't self-shadow like plaster
        const float3 foamDirectNormal = normalize(lerp(normal, foamNormal, 0.45f));

        const float3 foamDirect = EvaluateEonDirect(foamAlbedo, foamRoughness, foamDirectNormal, toCamera, toSun) * activeSunRadianceAp1;
        const float3 skyIrradiance = EvaluateShIrradiance(foamNormal, activeSkyShCoeffs) * Frame.SkyIntensityScale;
        const float3 foamIbl = EvaluateEonIbl(foamAlbedo, foamRoughness, foamNormal, toCamera, skyIrradiance);

        // Wrap + backlit multi-scatter translucency so sunset crests stay luminous instead of going gray/brown
        const float foamBacklit = saturate(dot(-toSun, toCamera));
        const float foamWrap = saturate(dot(normal, toSun) * 0.5f + 0.5f);
        const float3 foamTranslucency =
            foamAlbedo * activeSunRadianceAp1 * (0.22f * DEFERRED_INV_PI * foamWrap * (0.35f + 0.65f * foamBacklit * foamBacklit));

        foamRadiance = foamDirect + foamIbl + foamTranslucency;
    }

    float3 finalColor = lerp(waterRadiance, foamRadiance, whitecaps);

    const uint surfDebugMode = GetSurfaceDebugMode();
    if (surfDebugMode != SURF_DEBUG_OFF)
    {
        float3 debugColor = float3(0.0f);
        if (surfDebugMode == SURF_DEBUG_NORMAL)
        {
            debugColor = float3(normal.x * 0.5f + 0.5f, saturate(normal.y), normal.z * 0.5f + 0.5f);
        }
        else if (surfDebugMode == SURF_DEBUG_SLOPE
              || surfDebugMode == SURF_DEBUG_STRETCH
              || surfDebugMode == SURF_DEBUG_JACOBIAN
              || surfDebugMode == SURF_DEBUG_MIP_LEVEL
              || surfDebugMode == SURF_DEBUG_CASCADE_WEIGHTS
              || surfDebugMode == SURF_DEBUG_SLOPE_DIRECTION
              || surfDebugMode == SURF_DEBUG_COMPRESSION
              || surfDebugMode == SURF_DEBUG_FINE_ENERGY
              || surfDebugMode == SURF_DEBUG_WIREFRAME)
        {
            debugColor = gFoamSss.xyz;
        }
        else if (surfDebugMode == SURF_DEBUG_LEAN_SIGMA)
        {
            debugColor = float3(saturate(sigmaSq.x * 10.0f), saturate(sigmaSq.y * 10.0f), 0.0f);
        }
        else if (surfDebugMode == SURF_DEBUG_REFLECT_DIR)
        {
            const float3 rawReflect = reflect(-toCamera, normal);
            if (rawReflect.y <= 0.0f)
            {
                debugColor = float3(1.0f, 0.0f, 0.0f);
            }
            else
            {
                const float elev = saturate(sqrt(max(0.0f, rawReflect.y)));
                debugColor = float3(
                    (rawReflect.x * 0.5f + 0.5f) * 0.40f,
                    0.25f + 0.75f * elev,
                    (rawReflect.z * 0.5f + 0.5f) * 0.80f);
            }
        }
        else if (surfDebugMode == SURF_DEBUG_FOAM_TERMS)
        {
            debugColor = float3(saturate(whitecaps), saturate(1.0f - specularMask), 0.0f);
        }
        else if (surfDebugMode == SURF_DEBUG_SPECULAR_SPLIT)
        {
            const float3 reflRgb = reflectionColor * effectiveFresnel;
            const float reflLum = Ap1Luminance(reflRgb);
            const float3 specRgb = sunSpecularRadiance * specularMask;
            const float specLum = Ap1Luminance(specRgb);
            const float3 sssRgb = waterSubsurface * waterOpacity * (1.0f - effectiveFresnel);
            const float sssLum = Ap1Luminance(sssRgb);
            debugColor = float3(saturate(reflLum * 0.5f), saturate(specLum * 0.5f), saturate(sssLum * 4.0f));
        }

        HdrLightingOutput.Store(coord, float4(debugColor, 1.0f));
        return;
    }

    // Hillaire (2020) Aerial Perspective
    if (Frame.UseBrunetonAtmosphere != 0u)
    {
        const float4 ap = SampleHillaireAerialPerspective(
            DeferredAerialPerspectiveLut,
            AtmosphereLinearSampler,
            DeferredAtmosphereParams,
            uv,
            viewDistMeters);
        finalColor = finalColor * ap.a + ap.rgb * Frame.SkyIntensityScale;

        const float3 horizonDir = normalize(float3(-toCamera.x, max(0.001f, -toCamera.y), -toCamera.z));
        const float3 horizonSky = SampleHillaireSkyView(
            DeferredSkyViewLut,
            SkyDomeSampler,
            horizonDir) * Frame.SkyIntensityScale;

        const float apMaxDistMeters = max(1000.0f, DeferredAtmosphereParams.PlanetAndRange.z * 1000.0f);
        const float extraDistKm = max(0.0f, (viewDistMeters - apMaxDistMeters) * 0.001f);
        const float farTransmittance = exp(-extraDistKm / 90.0f);
        finalColor = lerp(horizonSky, finalColor, farTransmittance);

        const uint debugMode = GetAtmosphereDebugMode();
        if (debugMode != ATMOS_DEBUG_OFF)
        {
            float debugScalar = 0.0f;
            if (debugMode == ATMOS_DEBUG_INSCATTER)
            {
                debugScalar = Ap1Luminance(ap.rgb);
            }
            else if (debugMode == ATMOS_DEBUG_TRANSMITTANCE)
            {
                debugScalar = ap.a;
            }
            HdrLightingOutput.Store(coord, float4(debugScalar, debugScalar, debugScalar, 1.0f));
            return;
        }
    }
    else
    {
        const float haze = smoothstep(10000.0f, 60000.0f, viewDistMeters);
        finalColor = lerp(finalColor, skyRadiance, haze * 0.8f);
    }

    HdrLightingOutput.Store(coord, float4(finalColor, 1.0f));
}
