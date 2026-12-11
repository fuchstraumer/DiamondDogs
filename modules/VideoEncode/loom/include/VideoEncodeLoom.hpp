#pragma once
#ifndef DIAMOND_DOGS_VIDEO_ENCODE_LOOM_HPP
#define DIAMOND_DOGS_VIDEO_ENCODE_LOOM_HPP
#include "Declarations.hpp"
#include "LoomKeys.hpp"
#include "VideoEncodeError.hpp"
#include <cstdint>
#include <span>
#include <string_view>

class ResourceContext;

namespace loom
{
    class GraphBuilder;
    class Graph;
}

namespace video
{
    class Encoder;
    struct SourceSlot;

    /** @brief The Slang module that holds the conversion. A consumer cooks VIDEO_ENCODE_SHADER_MODULE into its bundle. */
    inline constexpr std::string_view k_ConversionModule{ "Nv12Conversion" };
    inline constexpr std::string_view k_ConversionEntryPoint{ "ConvertToNv12CS" };

    /** @brief The params of ConvertToNv12CS, in the order of its uniform parameters. The layout is a GPU record, so it
     *  must match the shader's: VideoEncodeTest checks it against the cook's host header. */
    struct Nv12ConversionParams
    {
        int32_t SourceX;
        int32_t SourceY;
        int32_t DestinationX;
        int32_t DestinationY;
        int32_t Width;
        int32_t Height;
        int32_t SourceIsLinear;
    };

    enum class SourceEncoding : uint8_t
    {
        Invalid = 0,
        /** @brief The source holds sRGB-encoded values, as an UNORM target that a display pass wrote. */
        Encoded,
        /** @brief The source holds linear values, as an _SRGB format reads: the conversion applies the sRGB encode. */
        Linear,
    };

    /** @brief One source region and its place in the coded picture. Offsets and sizes are in luma texels and must be
     *  even, because each thread converts a 2x2 block. */
    struct ConversionRegion
    {
        loom::ResourceKey<loom::Image> Source;
        loom::PassKey Pass;
        loom::ParamsKey<Nv12ConversionParams> Params;
        /** @brief The anchor after this region's pass, which orders the next region's pass after it. The last region's
         *  anchor is not used. */
        loom::AnchorKey Written;
        int32_t SourceX;
        int32_t SourceY;
        int32_t DestinationX;
        int32_t DestinationY;
        int32_t Width;
        int32_t Height;
        SourceEncoding Encoding;
    };

    struct Nv12ConversionDeclaration
    {
        /** @brief The import that each frame's source slot is supplied to. */
        loom::ResourceKey<loom::Image> Nv12;
        loom::ResourceKey<loom::Image> Luma;
        loom::ResourceKey<loom::Image> Chroma;
        loom::RunPolicy Policy;
        /** @brief One pass per region, in this order. More than one region makes a stacked frame. */
        std::span<const ConversionRegion> Regions;
    };

    /** @brief Imports the NV12 image (exactly `coded_width` x `coded_height`, Encoder::Info), declares its two plane
     *  views, and adds one conversion pass per region, ordered by the regions' anchors. Fails with InvalidConfig for no
     *  region, an odd offset or size, or a region outside the coded picture; then it declares nothing. */
    [[nodiscard]] EncodeError DeclareNv12Conversion(loom::GraphBuilder& graph, const Nv12ConversionDeclaration& declaration,
                                                    int32_t coded_width, int32_t coded_height);

    /** @brief Sets the params of every region's pass. Call it once after Realize; the values persist. */
    void SetNv12ConversionParams(loom::Graph& graph, const Nv12ConversionDeclaration& declaration);

    /** @brief Supplies the encoder's next source image to the `nv12` import, with the wait for the encoder's last read
     *  of it, and returns the slot to pass to Encoder::Submit after a Tick that ran the conversion. The image is
     *  supplied as Discard: the conversion writes every texel that the stream shows. */
    [[nodiscard]] SourceSlot SupplyNextSource(loom::Graph& graph, ResourceContext& resources, const Encoder& encoder,
                                              loom::ResourceKey<loom::Image> nv12);
}

#endif // !DIAMOND_DOGS_VIDEO_ENCODE_LOOM_HPP
