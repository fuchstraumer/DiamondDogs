module VideoEncodePatterns;

// VideoEncodeTest: a synthetic RGB sequence. Smooth triangle-wave gradients that move with the frame, and a moving
// solid square for hard edges. Every value is an integer byte, which rgba8 unorm stores exactly, so main.cpp computes
// the same bytes on the CPU (PatternByte, SquareContains).

[format("rgba8")]
RWTexture2D<float4> Pattern;

// 0 to 255 and back over 512 steps
internal int Triangle(int t)
{
    return min(abs((t & 511) - 256), 255);
}

[shader("compute")]
[numthreads(8, 8, 1)]
void GeneratePatternCS(uint3 threadId : SV_DispatchThreadID, uniform int frame, uniform int pattern)
{
    uint width;
    uint height;
    Pattern.GetDimensions(width, height);

    if (threadId.x >= width || threadId.y >= height)
    {
        return;
    }

    const int x = int(threadId.x);
    const int y = int(threadId.y);
    int3 rgb = int3(Triangle(x + 2 * frame + 97 * pattern), Triangle(y + 3 * frame + 41 * pattern), Triangle(((x + y) >> 1) + 5 * frame + 13 * pattern));

    const int side = 192;
    const int squareX = (frame * 8 + 300 * pattern) % (int(width) - side);
    const int squareY = (frame * 5 + 200 * pattern) % (int(height) - side);

    if (x >= squareX && x < squareX + side && y >= squareY && y < squareY + side)
    {
        rgb = int3(235, 40, 70);
    }

    Pattern[threadId.xy] = float4(float3(rgb) / 255.0, 1.0);
}
