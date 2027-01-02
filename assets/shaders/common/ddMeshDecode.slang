module ddMeshDecode;
import LodestoneBuffers;

// DDMR v1 runtime mesh decoder. This is the only shader module that knows the DDMR wire layout.
// All reads go through uint words and bit shifts so one code path compiles for both Vulkan and WebGPU
// (WebGPU has no 16-bit integer storage buffers).

public static const uint k_DdmrFlagFullVertexLayout = 1u << 0u;
public static const uint k_DdmrPartFlagIndex32Bit = 1u << 0u;
public static const uint k_DdmrPartFlagNoTangents = 1u << 1u;

internal static const int k_OctScale = 32767;
internal static const float k_InvOctScale = 1.0f / 32767.0f;
internal static const float k_InvU16 = 1.0f / 65535.0f;
internal static const uint k_TangentAngleMask = 0x7FFFu;
internal static const uint k_TangentSignBit = 0x8000u;
internal static const float k_TangentAngleScale = 6.28318530717958647692f / 32768.0f;

public struct DecodedAttributes
{
    public int2 NormalOct;
    public uint PackedTangent;
    public float2 Uv;
};

public struct DecodedTangent
{
    public float3 Direction;
    public float Handedness;
};

public struct DecodedMeshlet
{
    public float3 Center;
    public float Radius;
    public int3 ConeAxis;
    public int ConeCutoff;
    public uint VertexOffset;
    public uint FirstTriangle;
    public uint VertexCount;
    public uint TriangleCount;
    public uint PartIndex;
};

internal uint UnpackU16(uint word, uint half_index)
{
    return (half_index == 0u) ? (word & 0xFFFFu) : (word >> 16u);
}

internal int UnpackI16(uint word, uint half_index)
{
    const uint u = UnpackU16(word, half_index);
    return (u >= 0x8000u) ? (int(u) - 65536) : int(u);
}

internal int UnpackI8(uint word, uint byte_index)
{
    const uint u = (word >> (byte_index * 8u)) & 0xFFu;
    return (u >= 0x80u) ? (int(u) - 256) : int(u);
}

internal uint UnpackU8(uint word, uint byte_index)
{
    return (word >> (byte_index * 8u)) & 0xFFu;
}

internal bool IsOctahedralUpperHemisphere(int2 oct)
{
    return (k_OctScale - abs(oct.x) - abs(oct.y)) >= 0;
}

internal void BuildDuffBasis(float3 decoded_normal, bool positive_z, out float3 out_b1, out float3 out_b2)
{
    const float sign = positive_z ? 1.0f : -1.0f;
    const float a = -1.0f / (sign + decoded_normal.z);
    const float b = (decoded_normal.x * decoded_normal.y) * a;
    out_b1 = float3(
        1.0f + ((sign * decoded_normal.x * decoded_normal.x) * a),
        sign * b,
        -sign * decoded_normal.x);
    out_b2 = float3(
        b,
        sign + ((decoded_normal.y * decoded_normal.y) * a),
        -decoded_normal.y);
}

public float3 LoadPositionQuantized(ReadBuffer<uint> positions,
                                    uint vertex_index,
                                    float3 origin,
                                    float step)
{
    const uint baseWord = vertex_index * 2u;
    const uint w0 = positions[baseWord];
    const uint w1 = positions[baseWord + 1u];
    const float3 q = float3(
        float(UnpackU16(w0, 0u)),
        float(UnpackU16(w0, 1u)),
        float(UnpackU16(w1, 0u)));
    return origin + (q * step);
}

public float3 LoadPositionFull(ReadBuffer<uint> positions, uint vertex_index)
{
    const uint baseWord = vertex_index * 3u;
    return float3(
        asfloat(positions[baseWord]),
        asfloat(positions[baseWord + 1u]),
        asfloat(positions[baseWord + 2u]));
}

public float3 LoadPosition(ReadBuffer<uint> positions,
                           uint vertex_index,
                           float3 origin,
                           float step,
                           bool full_layout)
{
    if (full_layout)
    {
        return LoadPositionFull(positions, vertex_index);
    }

    return LoadPositionQuantized(positions, vertex_index, origin, step);
}

public DecodedAttributes LoadAttributesQuantized(ReadBuffer<uint> attributes,
                                                 uint vertex_index,
                                                 float2 uv_origin,
                                                 float2 uv_extent)
{
    const uint baseWord = vertex_index * 3u;
    const uint w0 = attributes[baseWord];
    const uint w1 = attributes[baseWord + 1u];
    const uint w2 = attributes[baseWord + 2u];

    DecodedAttributes result;
    result.NormalOct = int2(UnpackI16(w0, 0u), UnpackI16(w0, 1u));
    result.PackedTangent = UnpackU16(w1, 0u);
    const float2 uvQuant = float2(float(UnpackU16(w2, 0u)), float(UnpackU16(w2, 1u)));
    result.Uv = uv_origin + ((uvQuant * k_InvU16) * uv_extent);
    return result;
}

public DecodedAttributes LoadAttributesFull(ReadBuffer<uint> attributes, uint vertex_index)
{
    const uint baseWord = vertex_index * 4u;
    const uint w0 = attributes[baseWord];
    const uint w1 = attributes[baseWord + 1u];
    const uint w2 = attributes[baseWord + 2u];
    const uint w3 = attributes[baseWord + 3u];

    DecodedAttributes result;
    result.NormalOct = int2(UnpackI16(w0, 0u), UnpackI16(w0, 1u));
    result.PackedTangent = UnpackU16(w1, 0u);
    result.Uv = float2(asfloat(w2), asfloat(w3));
    return result;
}

public DecodedAttributes LoadAttributes(ReadBuffer<uint> attributes,
                                        uint vertex_index,
                                        float2 uv_origin,
                                        float2 uv_extent,
                                        bool full_layout)
{
    if (full_layout)
    {
        return LoadAttributesFull(attributes, vertex_index);
    }

    return LoadAttributesQuantized(attributes, vertex_index, uv_origin, uv_extent);
}

public float3 DecodeNormal(int2 oct)
{
    float ox = float(oct.x) * k_InvOctScale;
    float oy = float(oct.y) * k_InvOctScale;
    const float oz = 1.0f - abs(ox) - abs(oy);

    if (!IsOctahedralUpperHemisphere(oct))
    {
        const float signX = (oct.x >= 0) ? 1.0f : -1.0f;
        const float signY = (oct.y >= 0) ? 1.0f : -1.0f;
        const float foldedX = (1.0f - abs(oy)) * signX;
        const float foldedY = (1.0f - abs(ox)) * signY;
        ox = foldedX;
        oy = foldedY;
    }

    const float3 dir = float3(ox, oy, oz);
    const float lenSq = dot(dir, dir);

    if (lenSq <= 1.0e-12f)
    {
        return float3(0.0f, 0.0f, 1.0f);
    }

    return dir * (1.0f / sqrt(lenSq));
}

public DecodedTangent DecodeTangent(uint packed_tangent, int2 normal_oct)
{
    const bool positiveZ = IsOctahedralUpperHemisphere(normal_oct);
    const float3 decodedNormal = DecodeNormal(normal_oct);
    float3 b1;
    float3 b2;
    BuildDuffBasis(decodedNormal, positiveZ, b1, b2);

    const uint angleBits = packed_tangent & k_TangentAngleMask;
    const float angle = float(angleBits) * k_TangentAngleScale;
    const float cosAngle = cos(angle);
    const float sinAngle = sin(angle);

    DecodedTangent result;
    result.Direction = (b1 * cosAngle) + (b2 * sinAngle);
    result.Handedness = ((packed_tangent & k_TangentSignBit) != 0u) ? -1.0f : 1.0f;
    return result;
}

public DecodedMeshlet LoadMeshlet(ReadBuffer<uint> meshlets, uint meshlet_index)
{
    const uint baseWord = meshlet_index * 8u;
    const uint w0 = meshlets[baseWord];
    const uint w1 = meshlets[baseWord + 1u];
    const uint w2 = meshlets[baseWord + 2u];
    const uint w3 = meshlets[baseWord + 3u];
    const uint w4 = meshlets[baseWord + 4u];
    const uint w5 = meshlets[baseWord + 5u];
    const uint w6 = meshlets[baseWord + 6u];
    const uint w7 = meshlets[baseWord + 7u];

    DecodedMeshlet result;
    result.Center = float3(asfloat(w0), asfloat(w1), asfloat(w2));
    result.Radius = asfloat(w3);
    result.ConeAxis = int3(UnpackI8(w4, 0u), UnpackI8(w4, 1u), UnpackI8(w4, 2u));
    result.ConeCutoff = UnpackI8(w4, 3u);
    result.VertexOffset = w5;
    result.FirstTriangle = w6;
    result.VertexCount = UnpackU8(w7, 0u);
    result.TriangleCount = UnpackU8(w7, 1u);
    result.PartIndex = UnpackU16(w7, 1u);
    return result;
}

public uint LoadMeshletVertex(ReadBuffer<uint> meshlet_vertices, uint index, bool index_32bit)
{
    if (index_32bit)
    {
        return meshlet_vertices[index];
    }

    return UnpackU16(meshlet_vertices[index >> 1u], index & 1u);
}

public uint3 LoadMeshletTriangle(ReadBuffer<uint> meshlet_triangles, uint triangle_index)
{
    const uint packed = meshlet_triangles[triangle_index];
    return uint3(packed & 0x3Fu, (packed >> 6u) & 0x3Fu, (packed >> 12u) & 0x3Fu);
}
