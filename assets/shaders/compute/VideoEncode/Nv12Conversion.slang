module Nv12Conversion;
import ddColor;

// RGB to NV12 for the video encoder (modules/VideoEncode): BT.709 Y'CbCr, 8-bit limited range, chroma from a 2x2 box
// filter, so each chroma sample sits at the centre of its four luma samples. One thread converts one 2x2 block of one
// source region into the planes at the region's destination. The values are not re-encoded: an sRGB-encoded source
// stays sRGB-encoded, and the stream's VUI states the transfer.

Texture2D<float4> Source;

[format("r8")]
RWTexture2D<float> Luma;

[format("rg8")]
RWTexture2D<float2> Chroma;

// a code value as unorm: an integer code divided by 255 converts back to the same byte
internal float CodeToUnorm(float code)
{
    return clamp(round(code), 0.0, 255.0) / 255.0;
}

internal float3 EncodedRgbAt(int2 texel, int sourceIsLinear)
{
    const float3 rgb = saturate(Source.Load(int3(texel, 0)).rgb);

    if (sourceIsLinear != 0)
    {
        return SrgbEncode(rgb);
    }

    return rgb;
}

[shader("compute")]
[numthreads(8, 8, 1)]
void ConvertToNv12CS(uint3 threadId : SV_DispatchThreadID,
                     uniform int sourceX,
                     uniform int sourceY,
                     uniform int destinationX,
                     uniform int destinationY,
                     uniform int width,
                     uniform int height,
                     uniform int sourceIsLinear)
{
    const int2 block = int2(threadId.xy);

    if (block.x * 2 >= width || block.y * 2 >= height)
    {
        return;
    }

    const int2 sourceOrigin = int2(sourceX, sourceY) + block * 2;
    const int2 lumaOrigin = int2(destinationX, destinationY) + block * 2;
    float3 ycbcrSum = float3(0.0, 0.0, 0.0);

    for (int offsetY = 0; offsetY < 2; ++offsetY)
    {
        for (int offsetX = 0; offsetX < 2; ++offsetX)
        {
            const int2 offset = int2(offsetX, offsetY);
            const float3 ycbcr = Bt709RgbToYCbCr(EncodedRgbAt(sourceOrigin + offset, sourceIsLinear));
            Luma[uint2(lumaOrigin + offset)] = CodeToUnorm(YCbCrToLimitedRange8(ycbcr).x);
            ycbcrSum += ycbcr;
        }
    }

    // the chroma plane's first component is Cb and its second Cr (VK_FORMAT_G8_B8R8_2PLANE_420_UNORM)
    const float3 codes = YCbCrToLimitedRange8(ycbcrSum * 0.25);
    Chroma[uint2(lumaOrigin / 2)] = float2(CodeToUnorm(codes.y), CodeToUnorm(codes.z));
}
