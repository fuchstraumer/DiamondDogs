// The value nodes of the noise editor (mode A): each kernel reads one texel of each input, and writes one float. The
// math is the one of the fused graphs (NodesValue.slang): each input field is a Const with the value of the texel.
// modules/NoiseGraph wraps each kernel as a cc kind.
module NoiseValueNodes;
import LodestoneAttributes;
import NoiseNodes;

/// The largest control point count of a Curve or Terrace node here. 16 would not fit the 128 bytes of push constants.
static const int k_MaxNodePoints = 12;

[format("r32f")]
RWTexture2D<float> Output;
[format("r32f")]
RWTexture2D<float> Source;
[format("r32f")]
RWTexture2D<float> Left;
[format("r32f")]
RWTexture2D<float> Right;
[format("r32f")]
RWTexture2D<float> Base;
[format("r32f")]
RWTexture2D<float> ExponentField;
[format("r32f")]
RWTexture2D<float> Inside;
[format("r32f")]
RWTexture2D<float> Outside;
[format("r32f")]
RWTexture2D<float> Control;

/// Returns false for a texel outside of Output. A dispatch covers whole 8 x 8 groups.
bool IsInOutput(uint2 texel)
{
    uint width;
    uint height;
    Output.GetDimensions(width, height);
    return texel.x < width && texel.y < height;
}

Const Texel(float value)
{
    Const field;
    field.value = value;
    return field;
}

/// The nodes here do not read the position: their inputs are evaluated already.
float ValueOf<F : IField3>(F field)
{
    return field.eval(float3(0.0));
}

struct ControlPoints
{
    float2 points[k_MaxNodePoints];
    int count;

    float2[k_MaxControlPoints] forNode()
    {
        float2 all[k_MaxControlPoints];

        for (int index = 0; index < k_MaxControlPoints; ++index)
        {
            all[index] = points[min(index, k_MaxNodePoints - 1)];
        }

        return all;
    }
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ScaleBiasNodeCS(uint3 id : SV_DispatchThreadID, uniform float scale, uniform float bias)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    ScaleBias<Const> node;
    node.source = Texel(Source[id.xy]);
    node.scale = scale;
    node.bias = bias;
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void AbsNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Abs<Const> node;
    node.source = Texel(Source[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void InvertNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Invert<Const> node;
    node.source = Texel(Source[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ClampNodeCS(uint3 id : SV_DispatchThreadID, uniform float lower, uniform float upper)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Clamp<Const> node;
    node.source = Texel(Source[id.xy]);
    node.lower = lower;
    node.upper = upper;
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ExponentNodeCS(uint3 id : SV_DispatchThreadID, uniform float exponent)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Exponent<Const> node;
    node.source = Texel(Source[id.xy]);
    node.exponent = exponent;
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void AddNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Add<Const, Const> node;
    node.left = Texel(Left[id.xy]);
    node.right = Texel(Right[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void MultiplyNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Multiply<Const, Const> node;
    node.left = Texel(Left[id.xy]);
    node.right = Texel(Right[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void MinNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Min<Const, Const> node;
    node.left = Texel(Left[id.xy]);
    node.right = Texel(Right[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void MaxNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Max<Const, Const> node;
    node.left = Texel(Left[id.xy]);
    node.right = Texel(Right[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void PowerNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Power<Const, Const> node;
    node.base = Texel(Base[id.xy]);
    node.exponent = Texel(ExponentField[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void BlendNodeCS(uint3 id : SV_DispatchThreadID)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Blend<Const, Const, Const> node;
    node.left = Texel(Left[id.xy]);
    node.right = Texel(Right[id.xy]);
    node.control = Texel(Control[id.xy]);
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void SelectNodeCS(uint3 id : SV_DispatchThreadID, uniform float lower, uniform float upper, uniform float falloff)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Select<Const, Const, Const> node;
    node.first = Texel(Inside[id.xy]);
    node.second = Texel(Outside[id.xy]);
    node.control = Texel(Control[id.xy]);
    node.lower = lower;
    node.upper = upper;
    node.falloff = falloff;
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void CurveNodeCS(uint3 id : SV_DispatchThreadID, uniform ControlPoints curve)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Curve<Const> node;
    node.source = Texel(Source[id.xy]);
    node.points = curve.forNode();
    node.pointCount = curve.count;
    Output[id.xy] = ValueOf(node);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void TerraceNodeCS(uint3 id : SV_DispatchThreadID, uniform ControlPoints terrace, uniform int invert)
{
    if (!IsInOutput(id.xy))
    {
        return;
    }

    Terrace<Const> node;
    node.source = Texel(Source[id.xy]);
    node.levels = terrace.forNode();
    node.levelCount = terrace.count;
    node.invert = invert;
    Output[id.xy] = ValueOf(node);
}
