module LoomOverlay;

// A quad over the left half of the target, for the draw state that LoomDraw does not use: an index buffer with
// a vertex offset, alpha blending, and params in a fragment shader.

// The draw's vertex offset is 1, so the corners are vertices 1 to 4
[shader("vertex")]
float4 OverlayVS(uint vertexId : SV_VertexID) : SV_Position
{
    const uint corner = vertexId - 1u;
    return float4((corner & 1u) != 0u ? 0.0f : -1.0f, (corner & 2u) != 0u ? 1.0f : -1.0f, 0.5f, 1.0f);
}

[shader("fragment")]
float4 OverlayPS(uniform float4 color) : SV_Target0
{
    return color;
}
