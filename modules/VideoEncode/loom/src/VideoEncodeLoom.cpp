#include "VideoEncodeLoom.hpp"
#include "Encoder.hpp"
#include "GraphBuilder.hpp"
#include "LoomFormats.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "RhiResourceFlags.hpp"
#include <cstdint>
#include <span>

namespace video
{
    namespace
    {
        // ConvertToNv12CS converts one 2x2 block per thread
        constexpr int32_t k_BlockSize = 2;

        [[nodiscard]] bool RegionIsValid(const ConversionRegion& region, int32_t coded_width, int32_t coded_height) noexcept;
        void AddConversionPass(loom::GraphBuilder& graph, const Nv12ConversionDeclaration& declaration, int32_t region_index);
    }

    EncodeError DeclareNv12Conversion(loom::GraphBuilder& graph, const Nv12ConversionDeclaration& declaration, int32_t coded_width,
                                      int32_t coded_height)
    {
        if (declaration.Regions.empty())
        {
            return EncodeError::InvalidConfig;
        }

        for (const ConversionRegion& region : declaration.Regions)
        {
            if (!RegionIsValid(region, coded_width, coded_height))
            {
                return EncodeError::InvalidConfig;
            }

        }

        constexpr lodestone::TextureFormat k_Format = lodestone::TextureFormat::G8B8R8TwoPlane420Unorm;
        const loom::ImageExpectation nv12 = loom::ImageExpectation::Exact(k_Format, coded_width, coded_height, 1, 1, 1);
        graph.Import(loom::ImportDeclaration{ .Key = declaration.Nv12, .Expectation = nv12 });
        graph.Declare(loom::ImageViewDeclaration::OfPlane(declaration.Luma, declaration.Nv12, 0));
        graph.Declare(loom::ImageViewDeclaration::OfPlane(declaration.Chroma, declaration.Nv12, 1));

        // the passes all write the one NV12 row, so each one after the first waits for the anchor of the one before it
        const int32_t regionCount = static_cast<int32_t>(declaration.Regions.size());

        for (int32_t regionIndex = 0; regionIndex + 1 < regionCount; ++regionIndex)
        {
            graph.DeclareAnchor(declaration.Regions[regionIndex].Written);
        }

        for (int32_t regionIndex = 0; regionIndex < regionCount; ++regionIndex)
        {
            AddConversionPass(graph, declaration, regionIndex);
        }

        return EncodeError::Success;
    }

    void SetNv12ConversionParams(loom::Graph& graph, const Nv12ConversionDeclaration& declaration)
    {
        for (const ConversionRegion& region : declaration.Regions)
        {
            const Nv12ConversionParams params
            {
                .SourceX = region.SourceX,
                .SourceY = region.SourceY,
                .DestinationX = region.DestinationX,
                .DestinationY = region.DestinationY,
                .Width = region.Width,
                .Height = region.Height,
                .SourceIsLinear = region.Encoding == SourceEncoding::Linear ? 1 : 0,
            };

            graph.Set(region.Params, params);
        }

    }

    SourceSlot SupplyNextSource(loom::Graph& graph, ResourceContext& resources, const Encoder& encoder, loom::ResourceKey<loom::Image> nv12)
    {
        const SourceSlot slot = encoder.NextSource();
        graph.Supply(nv12, resources.ReferenceResource(slot.Image), ImageUsageBits::Discard, slot.LastRead);
        return slot;
    }

    namespace
    {
        bool RegionIsValid(const ConversionRegion& region, int32_t coded_width, int32_t coded_height) noexcept
        {
            const bool even = region.SourceX % k_BlockSize == 0 && region.SourceY % k_BlockSize == 0 &&
                              region.DestinationX % k_BlockSize == 0 && region.DestinationY % k_BlockSize == 0 &&
                              region.Width % k_BlockSize == 0 && region.Height % k_BlockSize == 0;
            const bool inside = region.SourceX >= 0 && region.SourceY >= 0 && region.DestinationX >= 0 && region.DestinationY >= 0 &&
                                region.Width > 0 && region.Height > 0 && region.DestinationX + region.Width <= coded_width &&
                                region.DestinationY + region.Height <= coded_height;

            return even && inside && region.Encoding != SourceEncoding::Invalid;
        }

        void AddConversionPass(loom::GraphBuilder& graph, const Nv12ConversionDeclaration& declaration, int32_t region_index)
        {
            const std::span<const ConversionRegion> regions = declaration.Regions;
            const ConversionRegion& region = regions[region_index];
            const bool hasEarlier = region_index > 0;
            const bool hasLater = region_index + 1 < static_cast<int32_t>(regions.size());

            const auto buildPass = [&](loom::DispatchBuilder& pass)
            {
                pass.Shader(k_ConversionModule, k_ConversionEntryPoint);
                pass.Bind("Source", region.Source);
                pass.Bind("Luma", declaration.Luma, loom::AccessModifier::WriteOnly);
                pass.Bind("Chroma", declaration.Chroma, loom::AccessModifier::WriteOnly);
                pass.Params(region.Params);
                pass.DispatchThreads(region.Width / k_BlockSize, region.Height / k_BlockSize, 1);

                if (hasEarlier)
                {
                    const ConversionRegion& earlier = regions[region_index - 1];
                    pass.After(earlier.Written);
                }

                if (hasLater)
                {
                    pass.Before(region.Written);
                }

            };

            graph.AddDispatch(region.Pass, declaration.Policy, loom::QueueAffinity::Graphics, buildPass);
        }
    }
}
