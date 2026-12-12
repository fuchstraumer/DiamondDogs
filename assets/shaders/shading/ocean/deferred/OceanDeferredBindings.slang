implementing OceanDeferred;

public struct OceanViewParameters
{
    // must match OceanRenderCommon.slang member for member
    public row_major float4x4 ViewProjection;
    public row_major float4x4 InvViewProjection;
    public row_major float4x4 PrevViewProjection;
    public float4 CameraPositionTime;
    public float2 ViewportDims;
    public float2 InvViewportDims;
    public float4 LengthScales[2];
    public float4 CascadeWeights[2];
    public float4 FoamWeights[2];
    public float4 SunDirectionSeabedDepth;
    public float4 LodParameters;
    public float4 WhitecapParameters;
    public float4 PersistentFoamParameters;
    public float4 FoamDrift;
    public float4 FoamResidualParameters;
    public float4 ShadingParameters;
    public float4 FoamTextureParameters;
    public float4 FoamTextureTint;
    public float4 FrustumPlanes[6];
};

public struct FrameConstants
{
    public float4 SkyShCoeffs[9];
    public float3 SunRadianceAp1;
    public float FoamRoughnessScale;
    public float3 WaterScatterColorAp1;
    public float SssStrength;
    public float3 SeabedTintAp1;
    public float SeabedRoughnessScale;
    public uint UseCdlod;
    public uint UseSkyTexture;
    public float SkyIntensityScale;
    public float LeadrSlopeVarianceScale;
    public float2 JitterOffsetNdc;
    public float2 PrevJitterOffsetNdc;
    public uint UseBrunetonAtmosphere;
    public uint UseDeferredPath;
    public uint UseSpecularAa;
    public uint UseTaa;
    public float SpecularAaStrength;
    public float SsrIntensity;
    public float TaaBlendAlpha;
    public float AutoExposureSpeed;
    public float3 WaterLeavingReflectanceAp1;
    public float BodyReflectanceScale;
    public uint UseCrestModulation;
    public float CrestModulationStrength;
    // the slope variance of the ripples the cascades do not simulate (UnresolvedSlopeVariance in SeaState.hpp)
    public float UnresolvedSlopeVariance;
    public float SeaStateMaskInvSize;
    public float CdlodMinQuadSize;
    public float CdlodQuadSizePerMeter;
    public float CdLodMaxHorizDisplacement;
    public float PlanetRadius;
    public float MorphStartPerScale;
    public float InvMorphRangePerScale;
    public float2 SeaStateMaskOffset;
    public float SeaStateMaskSlickStrength;
    public float SeaStateMaskCatpawStrength;
    public float SunGlintStrength;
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

public ConstantBuffer<OceanViewParameters> View;
public ConstantBuffer<FrameConstants> Frame;
public ConstantBuffer<HillaireAtmosphereParameters> DeferredAtmosphereParams;

// G-Buffer resources
[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferNormalSigmaIn;

[format("rgba16f")]
[ls_extent_2d("1920", "1080")]
public RWTexture2D<float4> GBufferNormalSigmaOut;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferNormalSigmaFiltered;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferFoamSss;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> GBufferMotionFoam;

// The shared scene depth after the water draw, the opaque depth from before it (SceneDeferred's copy), and the lit
// opaque colour (SceneDeferred's SceneColor). Water is where the scene depth is nearer than the opaque depth.
[ls_extent_2d("1920", "1080")]
public Texture2D<float> SceneDepthTexture;

[ls_extent_2d("1920", "1080")]
public Texture2D<float> OpaqueDepthTexture;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> OpaqueColorTexture;

// Environment and reflection resources
[ls_extent_2d("8192", "4096")]
public Texture2D<float4> SkyDomeTexture;
public SamplerState SkyDomeSampler;

[ls_extent_2d("1920", "1080")]
public Texture2D<float4> HistoryColorTexture;
public SamplerState LinearClampSampler;
public SamplerState PointClampSampler;

// Hillaire (2020) atmosphere LUTs and GPU-integrated sky SH + sun radiance
[ls_extent_2d("200", "100")]
public Texture2D<float4> DeferredSkyViewLut;

[ls_extent_3d("32", "32", "32")]
public Texture3D<float4> DeferredAerialPerspectiveLut;

[ls_element_count("1")]
public StructuredBuffer<HillaireLightingData> DeferredAtmosphereLighting;
public SamplerState AtmosphereLinearSampler;

// The lit scene colour: the opaque colour with the water over it
[format("rgba16f")]
[ls_extent_2d("1920", "1080")]
public RWTexture2D<float4> HdrLightingOutput;
