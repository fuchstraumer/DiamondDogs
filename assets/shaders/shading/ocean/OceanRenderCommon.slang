implementing OceanRender;
import LodestoneAttributes;
import LodestoneShims;

public static const uint OCEAN_CASCADE_COUNT = 5u;

// Per frame. std140: every member is a whole float4
public struct OceanViewParameters
{
    // row_major: the host writes each row of a column-vector matrix in turn. Applied per member, so no compiler
    // flag can change it. Multiply as mul(M, v)
    public row_major float4x4 ViewProjection;
    public row_major float4x4 InvViewProjection;
    public row_major float4x4 PrevViewProjection;
    // xyz: camera position in world space, w: simulation time in seconds
    public float4 CameraPositionTime;
    public float2 ViewportDims;
    public float2 InvViewportDims;
    // the patch size of each cascade in meters, as the simulation was created with. Each per-cascade array holds
    // eight cascades in two float4s, read through the helpers below
    public float4 LengthScales[2];
    // per-cascade weights on displacement and slopes: 1 is the simulation as computed, 0 turns a cascade off (A/B)
    public float4 CascadeWeights[2];
    // per-cascade weights on the foam: 1 is Dupuy's coverage as computed, 0 leaves the cascade at rest. They scale the
    // cascade's deviation from rest, so a small patch can be kept from stamping its tiling onto the foam
    public float4 FoamWeights[2];
    // xyz: unit vector towards the sun, w: seabed depth in meters (positive down)
    public float4 SunDirectionSeabedDepth;
    // x: the cascade fade distance in patch lengths. Cascade c fades out between x * LengthScales[c] and twice that,
    // so waves far smaller than a pixel stop shimmering. y: texels along an edge of mip 0 of the textures.
    // z: 1 rotates and offsets each cascade's lattice (tiling A/B, see CascadeUv), 0 samples them all aligned. w: surface debug mode (0 is off)
    public float4 LodParameters;
    // x: WhitecapThreshold (breaking trigger [0, 1] -> [-0.2, 0.2]), y: FoamAmount (coverage scale),
    // z: CrestSharpness (0: Dupuy's determinant, 1: the tensor's smaller eigenvalue), w unused
    public float4 WhitecapParameters;
    // the persistent foam (OceanFoam.slang). x: 1 lets it raise the breaking threshold, 0 leaves the whitecaps as
    // they were (A/B). y: the threshold raise at foam 1, in Jacobian units. z, w: texel size of clipmap levels 0 and
    // 1 in meters
    public float4 PersistentFoamParameters;
    // xy: the foam's drift-frame offset in world meters (world = frame + xy). zw: the world xz the clipmap windows
    // are centered on (the orbit target)
    public float4 FoamDrift;
    // the residual foam, drawn on its own where the stored foam outlasts the breaking (OceanFoam.slang).
    // x: amount, y: dissolve softness, z: the foam texture's tile size in meters, w unused
    public float4 FoamResidualParameters;
    // lookdev of the placeholder shading. x: underwater foam strength (tints the water under the foam and removes
    // its specular), y: sun specular scale (0 turns the sun's highlight off), zw unused
    public float4 ShadingParameters;
    // the foam material (FoamSurface, FoamNormal). x: albedo gain on the texture's luminance, y: normal strength,
    // z: cascade 0 dominant propagation angle (rad, energy-weighted wind/swell), w: cascade 1 wind direction (rad)
    public float4 FoamTextureParameters;
    // rgb: the material's albedo tint (its mean linear color over its mean luminance, printed by the packer), w unused
    public float4 FoamTextureTint;
    // frustum planes, each as a float4 (normal.xyz, distance) in world space
    public float4 FrustumPlanes[6];
};

// Per draw, as push constants. The surface is square tiles of Size meters, each a grid of Resolution x Resolution
// quads, in rings around a center tile: ring 0 is the center tile, ring r the 8r tiles around ring r - 1. One draw
// covers one ring, one instance per tile. The seabed draws a single tile (Ring 0)
public struct OceanGridParameters
{
    // world-space x and z of the center tile's first corner
    public float2 Origin;
    // world-space width of one tile, in meters
    public float Size;
    // quads along a tile edge, in this ring
    public uint Resolution;
    public uint Ring;
    // quads along a tile edge in ring Ring + 1. When it is coarser, this ring's outer edge vertices snap onto its
    // vertices, so the rings meet without cracks
    public uint OuterResolution;
};

// The tile of ring `ring` that instance `instance` draws, in tiles from the center tile
internal int2 RingTile(uint ring, uint instance)
{
    if (ring == 0u)
    {
        return int2(0, 0);
    }

    // walk the ring's four sides, 2 * ring tiles each, counter-clockwise from the (-ring, -ring) corner
    const int r = int(ring);
    const int side = int(instance) / (2 * r);
    const int t = int(instance) % (2 * r);
    switch (side)
    {
    case 0:
        return int2(-r + t, -r);
    case 1:
        return int2(r, -r + t);
    case 2:
        return int2(r - t, r);
    default:
        return int2(-r, r - t);
    }
}

internal float ViewLengthScale(uint cascade)
{
    return View.LengthScales[cascade >> 2u][cascade & 3u];
}

internal float ViewCascadeWeight(uint cascade)
{
    return View.CascadeWeights[cascade >> 2u][cascade & 3u];
}

internal float ViewFoamWeight(uint cascade)
{
    return View.FoamWeights[cascade >> 2u][cascade & 3u];
}

internal static const uint SURF_DEBUG_OFF = 0u;
internal static const uint SURF_DEBUG_NORMAL = 1u;
internal static const uint SURF_DEBUG_SLOPE = 2u;
internal static const uint SURF_DEBUG_STRETCH = 3u;
internal static const uint SURF_DEBUG_JACOBIAN = 4u;
internal static const uint SURF_DEBUG_LEAN_SIGMA = 5u;
internal static const uint SURF_DEBUG_MIP_LEVEL = 6u;
internal static const uint SURF_DEBUG_CASCADE_WEIGHTS = 7u;
internal static const uint SURF_DEBUG_REFLECT_DIR = 8u;
internal static const uint SURF_DEBUG_FOAM_TERMS = 9u;
internal static const uint SURF_DEBUG_SPECULAR_SPLIT = 10u;
internal static const uint SURF_DEBUG_SLOPE_DIRECTION = 11u;
internal static const uint SURF_DEBUG_COMPRESSION = 12u;
internal static const uint SURF_DEBUG_FINE_ENERGY = 13u;
internal static const uint SURF_DEBUG_WIREFRAME = 14u;

internal uint GetSurfaceDebugMode()
{
    return uint(View.LodParameters.w + 0.5f);
}

// the angle of cascade `cascade`'s lattice in radians: the golden angle per cascade, so no two lattices line up. 0 when off
internal float CascadeAngle(uint cascade)
{
    return View.LodParameters.z > 0.5f ? float(cascade) * 2.39996323f : 0.0f;
}

// the fixed uv offset of cascade `cascade`, so the lattices don't share an origin either. 0 when off
internal float2 CascadeOffset(uint cascade)
{
    return View.LodParameters.z > 0.5f ? frac(float(cascade) * float2(0.7548777f, 0.5698403f)) : float2(0.0f);
}

// R_c * v, with R_c the rotation by CascadeAngle (the identity when off)
internal float2 WorldToCascade(float2 v, uint cascade)
{
    float sine;
    float cosine;
    sincos(CascadeAngle(cascade), sine, cosine);
    return float2(cosine * v.x - sine * v.y, sine * v.x + cosine * v.y);
}

// R_c^T * v: a vector sampled in the cascade's rotated frame (a displacement or a gradient), back in the world frame
internal float2 CascadeToWorld(float2 v, uint cascade)
{
    float sine;
    float cosine;
    sincos(CascadeAngle(cascade), sine, cosine);
    return float2(cosine * v.x + sine * v.y, -sine * v.x + cosine * v.y);
}

// (dDx/dx, dDz/dz) of the cascade's frame, in the world frame. R^T A R would need the off-diagonal term, which is not
// stored, so this takes the diagonal of it as if the off-diagonal were zero
internal float2 CascadeStretchToWorld(float2 stretch, uint cascade)
{
    float sine;
    float cosine;
    sincos(CascadeAngle(cascade), sine, cosine);
    const float cosineSq = cosine * cosine;
    const float sineSq = sine * sine;
    return float2(cosineSq * stretch.x + sineSq * stretch.y, sineSq * stretch.x + cosineSq * stretch.y);
}

// a symmetric tensor (xx, zz, xz) sampled in the cascade's rotated frame, in the world frame: R^T M R. Unlike
// CascadeStretchToWorld, the off-diagonal term is known here, so this is exact
internal float3 CascadeTensorToWorld(float3 tensor, uint cascade)
{
    float sine;
    float cosine;
    sincos(CascadeAngle(cascade), sine, cosine);
    const float cosineSq = cosine * cosine;
    const float sineSq = sine * sine;
    const float cross = cosine * sine;
    return float3(cosineSq * tensor.x + 2.0f * cross * tensor.z + sineSq * tensor.y,
                  sineSq * tensor.x - 2.0f * cross * tensor.z + cosineSq * tensor.y,
                  cross * (tensor.y - tensor.x) + (cosineSq - sineSq) * tensor.z);
}

// A cascade's weight at a 3D distance from the camera: the A/B weight, faded out once its waves are far
// below a pixel
internal float CascadeDistanceWeight(uint cascade, float distance)
{
    const float fadeStart = View.LodParameters.x * ViewLengthScale(cascade);
    return ViewCascadeWeight(cascade) * (1.0f - smoothstep(fadeStart, 2.0f * fadeStart, distance));
}

// Smoothly limits away-facing wave back-slopes (nv < 0) to the Smith visible-normal masking bound so back-slopes
// reflect the ambient mid-sky (reflect(-V, N).y >= 0.55 * V.y) instead of clamping onto the 0-degree horizon band.
internal float3 RegularizeGrazingNormal(float3 V, float3 N, float2 sigmaSq)
{
    const float2 vHorizXz = V.xz;
    const float vHorizLen = length(vHorizXz);
    if (vHorizLen < 1e-4f)
    {
        return N;
    }

    const float2 vDirXz = vHorizXz / vHorizLen;
    const float nv = dot(N.xz, vDirXz);
    const float2 nPerpXz = N.xz - nv * vDirXz;

    const float sigmaV = sqrt(max(0.0f, 0.5f * (sigmaSq.x + sigmaSq.y)));
    const float effectiveVy = max(0.05f, V.y + 0.20f * sigmaV);
    const float nvMin = -0.18f * (effectiveVy / vHorizLen) * N.y;
    const float diff = nv - nvMin;
    const float smoothness = 0.08f * N.y;
    const float nvMasked = nvMin + 0.5f * (diff + sqrt(diff * diff + smoothness * smoothness));

    const float2 maskedXz = nPerpXz + nvMasked * vDirXz;
    return normalize(float3(maskedXz.x, max(0.25f, N.y), maskedXz.y));
}

// The mip of cascade `cascade` whose texels are `spacing` meters wide: the level that holds no wave finer than a grid
// with that spacing can carry
internal float CascadeLod(uint cascade, float spacing)
{
    const float texelSize = ViewLengthScale(cascade) / View.LodParameters.y;
    return max(0.0f, log2(max(spacing, 1e-6f) / texelSize));
}

public ConstantBuffer<OceanViewParameters> View;
// written by OceanResolveCS: (x, y, z) displacement in meters, w the Jacobian of the horizontal displacement
// todo-ship: can this be half4? could reduce bandwidth costs considerably
public Texture2DArray<float4> Displacement;
// written by OceanResolveCS: (dHeight/dx, dHeight/dz, dDx/dx, dDz/dz)
public Texture2DArray<float4> Derivatives;
// linear, repeat: each cascade tiles with its own patch size
public SamplerState OceanSampler;
// written by OceanResolveCS for the whitecap coverage. x: k_i^2 (the mean of k_i is in Displacement.w), y: dDx/dz,
// the Jacobian tensor's off-diagonal. z, w: (dHeight/dx)^2, (dHeight/dz)^2, the second moments of the slopes in
// Derivatives.xy. [IFFT_SIZE, IFFT_SIZE, CASCADE_COUNT]
[format("rgba16f")]
public Texture2DArray<float4> Whitecaps;
// last step's foam. Loom binds the copy that the previous frame wrote
[format("rg16f")]
public Texture2DArray<float2> FoamClipmapPrevious;
// this step's foam
[format("rg16f")]
public RWTexture2DArray<float2> FoamClipmapStorage;
[format("rg16f")][ls_resource_tags("SameAs:FoamClipmapStorage")]
public Texture2DArray<float2> FoamClipmap;
// the foam material, packed by assets/scripts/foam_texture_pack.py. r: opacity mask, histogram-equalized (uniform, so
// the dissolve keeps area), g: height, b: roughness, a: albedo luminance (linear)
public Texture2D<float4> FoamSurface;
// rg: tangent-space normal xy (OpenGL convention), unorm: * 2 - 1 gives [-1, 1]
public Texture2D<float2> FoamNormal;

public struct OceanPatchVertex
{
    public float2 GridUv;
};

public struct OceanCdlodPatch
{
    public float2 WorldOriginXz;
    public float PatchScale;
    public uint LodAndEdgeMask;
};

public extern struct PatchVerticesBuffer : IReadBuffer<OceanPatchVertex>;
public extern struct SelectedPatchesBuffer : IReadBuffer<OceanCdlodPatch>;

public PatchVerticesBuffer PatchVertices;
public SelectedPatchesBuffer SelectedPatches;

public struct FrameConstants
{
    public float4 SkyShCoeffs[9];
    //
    public float3 SunRadianceAp1;
    public float FoamRoughnessScale;
    //
    public float3 WaterScatterColorAp1;
    public float SssStrength;
    //
    public float3 SeabedTintAp1;
    public float SeabedRoughnessScale;
    //
    public uint UseCdlod;
    public uint UseSkyTexture;
    public float SkyIntensityScale;
    public float LeadrSlopeVarianceScale;
    //
    public float2 JitterOffsetNdc;
    public float2 PrevJitterOffsetNdc;
    //
    public uint UseBrunetonAtmosphere;
    public uint UseDeferredPath;
    public uint UseSpecularAa;
    public uint UseTaa;
    //
    public float SpecularAaStrength;
    public float SsrIntensity;
    public float TaaBlendAlpha;
    public float AutoExposureSpeed;
    //
    public float3 WaterLeavingReflectanceAp1;
    public float BodyReflectanceScale;
    // the crest/trough modulation of the fine cascades: on or off (for A/B), and its strength M
    public uint UseCrestModulation;
    public float CrestModulationStrength;
    // the slope variance of the ripples the cascades do not simulate (UnresolvedSlopeVariance in SeaState.hpp)
    public float UnresolvedSlopeVariance;
    // 1 / the sea-state mask's tile size in meters; 0 turns the mask off
    public float SeaStateMaskInvSize;
    //
    public float CdlodMinQuadSize;
    public float CdlodQuadSizePerMeter;
    public float CdLodMaxHorizDisplacement;
    public float PlanetRadius;
    //
    // the CDLOD morph of a patch of size S runs from S * MorphStartPerScale to S * (MorphStartPerScale + 1 /
    // InvMorphRangePerScale). The quadtree derives both from LodDistanceScale and MorphStartRatio
    public float MorphStartPerScale;
    public float InvMorphRangePerScale;
    // the mask's drift along the wind, in meters, wrapped to its tile
    public float2 SeaStateMaskOffset;
    public float SeaStateMaskSlickStrength;
    public float SeaStateMaskCatpawStrength;
    public float SunGlintStrength;
    // the energy scale at the core of a slick, and at the core of a cat's-paw patch (1 is the authored sea state)
    public float SeaStateMaskMinEnergy;
    public float SeaStateMaskMaxEnergy;

    public float4 SeaStateMaskWorldToUV;

    public property float3 FoamAlbedoTint
    {
        get
        {
            return View.FoamTextureTint.xyz;
        }
    }
};

public ConstantBuffer<FrameConstants> Frame;

[ls_extent_2d("8192", "4096")]
public Texture2D<float4> SkyDomeTexture;
public SamplerState SkyDomeSampler;
[ls_extent_2d("2048", "2048")]
public Texture2D<float4> SeabedAlbedoTexture;
[ls_extent_2d("2048", "2048")]
public Texture2D<float4> SeabedOrdTexture;
[ls_extent_2d("2048", "2048")]
public Texture2D<float2> SeabedNormalTexture;
public SamplerState SeabedSampler;

// the wind-sea coverage over a world-space tile: R is the slick coverage, G the cat's-paw coverage, both in 0..1
// (SeaStateMask.slang writes it; a weather simulation may instead). SeaStateEnergyFromRG turns it into an energy scale.
// It scales the cascades from OCEAN_SEA_STATE_FIRST_CASCADE on: the swell and the long waves do not feel the local wind
[format("rg16f")]
public Texture2D<float2> SeaStateMask;
internal static const uint OCEAN_SEA_STATE_FIRST_CASCADE = 2u;

internal float2 WorldToSeaStateUV(float2 xz)
{
    return float2(
        dot(Frame.SeaStateMaskWorldToUV.xy, xz),
        dot(Frame.SeaStateMaskWorldToUV.zw, xz)
    );
}

internal float SeaStateEnergyFromRG(float2 rg,
                                    float slick_strength,
                                    float catpaw_strength,
                                    float time_seconds,
                                    float2 surface_xz)
{
    const float slick = saturate(rg.x) * slick_strength;
    const float catpaw = saturate(rg.y) * catpaw_strength;
    // let catpaws breathe and modulare without rerunning the CS
    const float lfo = 0.75f + (0.25f * sin((time_seconds * 0.25f) + dot(surface_xz, float2(0.0017f, 0.0011f))));
    const float catpawLfo = catpaw * lfo;

    // peaks at 1.0 right along slick boundary - 0 in glass core, 0 in open water
    const float roilRing = 4.0f * slick * (1.0f - slick);
    const float roilBoost = 0.22f * roilRing * (1.0f - catpawLfo);

    // coverage in, energy out: open water = 1.0, roiling border + catspaw > 1.0 (up to MaxEnergy in a catspaw core),
    // slick core drops to MinEnergy
    const float baseline = 1.0f + roilBoost + (max(Frame.SeaStateMaskMaxEnergy - 1.0f, 0.0f) * catpawLfo);
    return lerp(baseline, Frame.SeaStateMaskMinEnergy, slick);
}

internal float SeaStateEnergy(float2 surface_xz)
{
    if (Frame.SeaStateMaskInvSize <= 0.0f)
    {
        return 1.0f;
    }

    const float2 uv = WorldToSeaStateUV(surface_xz - Frame.SeaStateMaskOffset);
    const float2 rg = SeaStateMask.SampleLevel(OceanSampler, uv, 0.0f);
    return SeaStateEnergyFromRG(rg, Frame.SeaStateMaskSlickStrength, Frame.SeaStateMaskCatpawStrength, View.CameraPositionTime.w, surface_xz);
}

internal float SeaStateEnergy(float2 surface_xz, float2 ddx_xz, float2 ddy_xz)
{
    if (Frame.SeaStateMaskInvSize <= 0.0f)
    {
        return 1.0f;
    }

    const float2 uv = WorldToSeaStateUV(surface_xz - Frame.SeaStateMaskOffset);
    const float2 ddxUv = WorldToSeaStateUV(ddx_xz);
    const float2 ddyUv = WorldToSeaStateUV(ddy_xz);
    const float2 rg = SeaStateMask.SampleGrad(OceanSampler, uv, ddxUv, ddyUv);
    return SeaStateEnergyFromRG(rg, Frame.SeaStateMaskSlickStrength, Frame.SeaStateMaskCatpawStrength, View.CameraPositionTime.w, surface_xz);
}

// Frequency-dependent energy scale of one cascade: surfactant slicks and wind lulls damp waves roughly as k^2,
// collapsing short gravity-capillary ripples (cascades 3-4) toward mirror-smooth while longer waves (cascade 2)
// and swell (0-1) roll through intact. At 3D distance/altitude, macro cascades gently pick up the mask for breakup.
internal float CascadeSeaStateEnergy(uint cascade, float energy, float view_distance)
{
    const float farBlend = smoothstep(1000.0f, 6000.0f, view_distance);
    const float gustEnergy = 1.0f + max(0.0f, energy - 1.0f) * (1.0f + 0.15f * farBlend);
    const float calmBand = smoothstep(0.42f, 0.96f, energy);

    if (cascade >= OCEAN_SEA_STATE_FIRST_CASCADE)
    {
        float calmFloor = 0.60f;

        if (cascade == 3u)
        {
            calmFloor = 0.22f;
        }
        else if (cascade >= 4u)
        {
            calmFloor = 0.04f;
        }

        const float calmEnergy = lerp(calmFloor, 1.0f, calmBand);
        return (energy < 1.0f) ? calmEnergy : gustEnergy;
    }

    const float macroEnergy = (energy < 1.0f) ? lerp(0.55f, 1.0f, calmBand) : gustEnergy;

    if (cascade == 1u)
    {
        const float strength = 0.45f * smoothstep(1200.0f, 4500.0f, view_distance);
        return lerp(1.0f, macroEnergy, strength);
    }

    const float strength = 0.25f * smoothstep(2500.0f, 8000.0f, view_distance);
    return lerp(1.0f, macroEnergy, strength);
}

// Capillary ripple (< 10 cm) energy scale: deepest slick collapse so calm ribbons go genuinely glassy
internal float CapillarySeaStateEnergy(float energy, float view_distance)
{
    const float farBlend = smoothstep(1000.0f, 6000.0f, view_distance);
    const float gustEnergy = 1.0f + max(0.0f, energy - 1.0f) * (1.0f + 0.15f * farBlend);
    const float calmBand = smoothstep(0.42f, 0.96f, energy);
    const float calmEnergy = lerp(0.015f, 1.0f, calmBand * calmBand);
    return (energy < 1.0f) ? calmEnergy : gustEnergy;
}

internal float4 WorldToClip(float3 world_position)
{
    return mul(View.ViewProjection, float4(world_position, 1.0f));
}

internal float4 PrevWorldToClip(float3 world_position)
{
    return mul(View.PrevViewProjection, float4(world_position, 1.0f));
}

// the drop of a sphere of PlanetRadius below its tangent plane, at a horizontal offset from the tangent point
internal float PlanetCurvatureDropAtOffset(float2 offset_xz)
{
    return 0.5f * dot(offset_xz, offset_xz) / Frame.PlanetRadius;
}

// rebuilds the displaced world position from the varyings, so that the vertex stage does not have to carry it
internal float3 SurfaceWorldPosition(float2 surface_xz, float3 displacement)
{
    const float curvatureDrop = PlanetCurvatureDropAtOffset(surface_xz - View.CameraPositionTime.xz);
    return float3(surface_xz.x, -curvatureDrop, surface_xz.y) + displacement;
}

// Propagation-aligned cross-wave phase shift for the macro cascades (0: 900 m, 1: 675 m).
// Shifts the sample position forward/backward along the dominant travel direction u as a smooth function of the
// cross-wave coordinate (x . v, v perp u). Because the shift is along u and varies only along v, the Jacobian is
// triangular with det(J) = 1: wavelength and phase speed along the travel direction are 100% preserved, while
// straight crest lines gently curve and neighboring tiles shift out of phase.
internal float2 MacroPropagationWarp(float2 world_xz, uint cascade, out float2 warp_jt_row0, out float2 warp_jt_row1)
{
    const float tile = ViewLengthScale(cascade);
    const float invTile = 1.0f / max(tile, 1e-4f);
    const float angle = (cascade == 0u) ? View.FoamTextureParameters.z : View.FoamTextureParameters.w;

    float s, c;
    sincos(angle, s, c);
    const float2 travelDir = float2(c, s);
    const float2 crossDir = float2(-s, c);
    const float crossCoord = dot(world_xz, crossDir);

    // Two incommensurate cross-wave wavelengths per cascade (~5 L and ~3 L); peak shear slope 0.17 (cascade 0)
    // and 0.18 (cascade 1), about 10 deg, where both cosines peak together
    const float k0Tile = (cascade == 0u) ? 1.185f : 1.282f;
    const float k1Tile = (cascade == 0u) ? 2.027f : 2.167f;
    const float phaseOffset0 = (cascade == 0u) ? 0.0f : 1.91f;
    const float phaseOffset1 = (cascade == 0u) ? 1.37f : 3.43f;

    float s0, c0, s1, c1;
    sincos(crossCoord * (k0Tile * invTile) + phaseOffset0, s0, c0);
    sincos(crossCoord * (k1Tile * invTile) + phaseOffset1, s1, c1);

    const float shift = tile * (0.080f * s0 + 0.035f * s1);
    // J_p = I + f'(cross) * (travelDir * crossDir^T), so J_p^T = I + f'(cross) * (crossDir * travelDir^T)
    const float shearSlope = 0.080f * k0Tile * c0 + 0.035f * k1Tile * c1;
    warp_jt_row0 = float2(1.0f, 0.0f) + (crossDir.x * shearSlope) * travelDir;
    warp_jt_row1 = float2(0.0f, 1.0f) + (crossDir.y * shearSlope) * travelDir;
    return travelDir * shift;
}

// Per-cascade divergence-free LFO UV warp for the wind-sea cascades (2..4: 175 m, 28.5 m, 4.68 m).
// Each cascade gets two incommensurate orthogonal sine shears scaled to its own tile size (~5.1 L and ~3.2 L,
// amplitudes 0.14 L and 0.07 L) so mid-altitude lattices break up with 0 extra fetches. Each shear alone has det 1;
// the two together give det(J_p) = 1 + g0 g1 sin^2(1.87), within 1 +/- 0.022. Peak shear slope 0.17 + 0.14 = 0.31
// (about 17 deg) where both cosines peak together.
internal float2 WindSeaLfoWarp(float2 world_xz, uint cascade, out float2 warp_jt_row0, out float2 warp_jt_row1)
{
    const float tile = ViewLengthScale(cascade);
    const float invTile = 1.0f / max(tile, 1e-4f);
    const float c = float(cascade - OCEAN_SEA_STATE_FIRST_CASCADE);

    // Golden-angle per cascade so cascades 2, 3 and 4 warp along different axes
    const float a0 = 0.61f + c * 2.39996323f;
    const float a1 = a0 + 1.87f;

    float s0, c0, s1, c1;
    sincos(a0, s0, c0);
    sincos(a1, s1, c1);

    // kHat is along (c, s); orthogonal displacement dir is (-s, c) so div(warp) == 0
    const float2 k0Hat = float2(c0, s0);
    const float2 k1Hat = float2(c1, s1);
    const float2 dir0 = float2(-s0, c0);
    const float2 dir1 = float2(-s1, c1);

    const float k0Tile = 1.23f; // wavelength ~5.1 * tile
    const float k1Tile = 1.96f; // wavelength ~3.2 * tile

    float sp0, cp0, sp1, cp1;
    sincos(dot(world_xz, k0Hat) * (k0Tile * invTile) + c * 1.73f, sp0, cp0);
    sincos(dot(world_xz, k1Hat) * (k1Tile * invTile) + c * 3.11f, sp1, cp1);

    // J_p = I + sum_i (amp_i * k_i * cos(phase_i)) * (dir_i * kHat_i^T)
    const float g0 = 0.14f * k0Tile * cp0;
    const float g1 = 0.07f * k1Tile * cp1;
    warp_jt_row0 = float2(1.0f, 0.0f) + (k0Hat.x * g0) * dir0 + (k1Hat.x * g1) * dir1;
    warp_jt_row1 = float2(0.0f, 1.0f) + (k0Hat.y * g0) * dir0 + (k1Hat.y * g1) * dir1;
    return dir0 * (0.14f * tile * sp0) + dir1 * (0.07f * tile * sp1);
}

internal float2 CascadeUv(float2 world_xz, uint cascade, out float2 warp_jt_row0, out float2 warp_jt_row1)
{
    const float2 warp = (cascade < OCEAN_SEA_STATE_FIRST_CASCADE)
        ? MacroPropagationWarp(world_xz, cascade, warp_jt_row0, warp_jt_row1)
        : WindSeaLfoWarp(world_xz, cascade, warp_jt_row0, warp_jt_row1);
    return WorldToCascade(world_xz + warp, cascade) / ViewLengthScale(cascade) + CascadeOffset(cascade);
}

// The horizontal displacement's Jacobian tensor (xx, zz, xz) after the warp. The map x + D(p(x)) has the Jacobian
// I + T J_p, which is not symmetric; its symmetric part keeps the trace and the determinant to first order in the shear
internal float3 WarpTensor(float3 tensor, float2 warp_jt_row0, float2 warp_jt_row1)
{
    // J_p's rows are the columns of J_p^T
    const float2 jpRow0 = float2(warp_jt_row0.x, warp_jt_row1.x);
    const float2 jpRow1 = float2(warp_jt_row0.y, warp_jt_row1.y);
    const float a00 = tensor.x * jpRow0.x + tensor.z * jpRow1.x;
    const float a01 = tensor.x * jpRow0.y + tensor.z * jpRow1.y;
    const float a10 = tensor.z * jpRow0.x + tensor.y * jpRow1.x;
    const float a11 = tensor.z * jpRow0.y + tensor.y * jpRow1.y;
    return float3(a00, a11, 0.5f * (a01 + a10));
}

// A diagonal slope variance after the warp: the covariance becomes J_p^T S J_p. Only the diagonal is stored, so the
// off-diagonal term is dropped, as CascadeStretchToWorld does
internal float2 WarpVarianceDiagonal(float2 variance, float2 warp_jt_row0, float2 warp_jt_row1)
{
    return float2(dot(warp_jt_row0 * warp_jt_row0, variance), dot(warp_jt_row1 * warp_jt_row1, variance));
}

internal float2 CascadeUv(float2 world_xz, uint cascade)
{
    float2 unusedRow0;
    float2 unusedRow1;
    return CascadeUv(world_xz, cascade, unusedRow0, unusedRow1);
}

// Six vertices per quad, two triangles, no vertex or index buffer. Returns the quad corner in [0, 1]^2
internal float2 GridCorner(uint vertex_id, uint resolution, out uint2 quad)
{
    const uint quadIndex = vertex_id / 6u;
    quad = uint2(quadIndex % resolution, quadIndex / resolution);
    const float2 corners[6] = { float2(0, 0), float2(0, 1), float2(1, 0), float2(1, 0), float2(0, 1), float2(1, 1) };
    return corners[vertex_id % 6u];
}
