module SvarogScene;
import ddColor;

// The world viewport: a ground grid and instanced placeholder primitives into the AP1 scene image. Vertices are pulled
// from Vertices. Positions are camera relative, and the depth is reverse Z.

struct SceneVertex
{
    float4 Position;
    float4 Normal;
};

struct SceneInstance
{
    // unit quaternion (x, y, z, w)
    float4 Rotation;
    // camera relative
    float4 Offset;
    float4 Extent;
    // linear Rec.709, w is 1 when selected
    float4 Color;
};

struct SceneFrame
{
    float4 ViewProjection[4];
    float4 Eye;
    // linear Rec.709
    float4 Backdrop;
};

struct SceneDraw
{
    uint FirstVertex;
    uint FirstInstance;
};

StructuredBuffer<SceneVertex> Vertices;
StructuredBuffer<SceneInstance> Instances;
StructuredBuffer<SceneFrame> Frame;

struct VertexOut
{
    float4 Position : SV_Position;
    float3 Normal : NORMAL0;
    float4 Color : COLOR0;
};

float4 ToClip(float3 relativePosition)
{
    const float4 position = float4(relativePosition, 1.0);
    const SceneFrame frame = Frame[0];
    return float4(dot(frame.ViewProjection[0], position),
                  dot(frame.ViewProjection[1], position),
                  dot(frame.ViewProjection[2], position),
                  dot(frame.ViewProjection[3], position));
}

float3 RotateByQuaternion(float3 value, float4 rotation)
{
    const float3 twice = 2.0 * cross(rotation.xyz, value);
    return value + rotation.w * twice + cross(rotation.xyz, twice);
}

[shader("vertex")]
VertexOut PrimitiveVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID, uniform SceneDraw draw)
{
    const SceneVertex vertex = Vertices[draw.FirstVertex + vertexId];
    const SceneInstance instance = Instances[draw.FirstInstance + instanceId];
    const float3 position = RotateByQuaternion(vertex.Position.xyz * instance.Extent.xyz, instance.Rotation);

    VertexOut result;
    result.Position = ToClip(position + instance.Offset.xyz);
    // non-uniform scale transforms a normal by the inverse scale
    result.Normal = RotateByQuaternion(vertex.Normal.xyz / instance.Extent.xyz, instance.Rotation);
    result.Color = instance.Color;
    return result;
}

[shader("fragment")]
float4 PrimitiveFS(VertexOut input) : SV_Target0
{
    static const float3 k_LightDirection = normalize(float3(0.45, 0.85, 0.38));
    static const float3 k_SelectionColor = float3(1.0, 0.62, 0.11);
    static const float k_Ambient = 0.34;

    const float diffuse = saturate(dot(normalize(input.Normal), k_LightDirection));
    const float light = k_Ambient + (1.0 - k_Ambient) * diffuse;
    float3 color = Rec709ToAp1(input.Color.rgb);

    if (input.Color.a > 0.5)
    {
        color = lerp(color, Rec709ToAp1(k_SelectionColor), 0.45);
    }

    return float4(color * light, 1.0);
}

// one triangle over the whole target, at the far end of reverse Z
[shader("vertex")]
VertexOut BackdropVS(uint vertexId : SV_VertexID)
{
    const float2 corner = float2((vertexId << 1) & 2, vertexId & 2);

    VertexOut result;
    result.Position = float4(corner * 2.0 - 1.0, 0.0, 1.0);
    result.Normal = float3(0.0, 1.0, 0.0);
    result.Color = Frame[0].Backdrop;
    return result;
}

[shader("fragment")]
float4 BackdropFS(VertexOut input) : SV_Target0
{
    return float4(Rec709ToAp1(input.Color.rgb), 1.0);
}

[shader("vertex")]
VertexOut GridVS(uint vertexId : SV_VertexID, uniform SceneDraw draw)
{
    const SceneVertex vertex = Vertices[draw.FirstVertex + vertexId];

    VertexOut result;
    result.Position = ToClip(vertex.Position.xyz - Frame[0].Eye.xyz);
    result.Normal = float3(0.0, 1.0, 0.0);
    result.Color = vertex.Normal;
    return result;
}

[shader("fragment")]
float4 GridFS(VertexOut input) : SV_Target0
{
    return float4(input.Color.rgb, 1.0);
}
