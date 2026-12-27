#include "LoomImportPasses.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "TargetExtents.hpp"
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <iostream>
#include <span>

namespace
{
    using namespace loom_import;

    constexpr loom::PassKey k_Fill{ "LoomImport.Fill" };
    constexpr loom::PassKey k_Read{ "LoomImport.Read" };

    void RecordNothing(loom::RecordContext& context);
    // The center of texel `index` of `count`, as a unorm byte
    int32_t UvByte(int32_t index, int32_t count) noexcept;
}

namespace loom_import
{

    void BuildImportGraph(loom::GraphBuilder& graph)
    {
        const loom::ImageExpectation expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA8Unorm, 1);
        graph.Import(loom::ImportDeclaration{ .Key = k_Imported, .Expectation = expectation });

        const auto fill = [](loom::DrawBuilder& pass)
        {
            pass.Shaders("LoomDraw", "FullscreenVS", "UvPS");
            pass.Color(0, k_Imported, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Draw(3, 1, 0, 0);
        };

        const auto read = [](loom::RecordBuilder& pass)
        {
            pass.Uses(k_Imported, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<&RecordNothing>());
        };

        graph.AddDraw(k_Fill, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, fill);
        graph.AddRecord(k_Read, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, read);
    }

    rhi::ResourceFuture<GraphicsResource> CreateImported(ResourceContext& resources, loom::Extent2D extent)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::RenderTargetWrite | ImageUsageBits::TransferSource;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::RGBA8, ImageDataType::UNorm };
        info.Width = static_cast<uint32_t>(extent.Width);
        info.Height = static_cast<uint32_t>(extent.Height);
        info.Depth = 1u;
        info.Name = "LoomImport.Image";

        ImageViewCreateInfo view{};
        view.ViewType = ImageViewType::Type2D;
        view.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
        info.ViewInfo = view;
        return resources.CreateImage(info);
    }

    bool ImportMatches(std::span<const std::byte> bytes, loom::Extent2D extent)
    {
        constexpr size_t k_TexelBytes = 4u;
        const size_t texels = static_cast<size_t>(extent.Width) * static_cast<size_t>(extent.Height);

        if (bytes.size() < texels * k_TexelBytes)
        {
            std::cerr << "Import: the readback failed\n";
            return false;
        }

        for (int32_t y = 0; y < extent.Height; ++y)
        {
            for (int32_t x = 0; x < extent.Width; ++x)
            {
                const std::array<int32_t, k_TexelBytes> want{ UvByte(x, extent.Width), UvByte(y, extent.Height), 64, 255 };
                const size_t texel = static_cast<size_t>(y) * static_cast<size_t>(extent.Width) + static_cast<size_t>(x);

                for (size_t channel = 0u; channel < k_TexelBytes; ++channel)
                {
                    const int32_t got = std::to_integer<int32_t>(bytes[texel * k_TexelBytes + channel]);

                    if (std::abs(got - want[channel]) > 1)
                    {
                        std::cerr << std::format("Import {}x{}: pixel ({}, {}) channel {} is {}, want {}\n", extent.Width,
                                                 extent.Height, x, y, channel, got, want[channel]);
                        return false;
                    }
                }
            }
        }

        std::cout << std::format("Import {}x{}: {} pixels match the CPU\n", extent.Width, extent.Height, texels);
        return true;
    }

}

namespace
{
    void RecordNothing([[maybe_unused]] loom::RecordContext& context)
    {
    }

    int32_t UvByte(int32_t index, int32_t count) noexcept
    {
        const float uv = (static_cast<float>(index) + 0.5f) / static_cast<float>(count);
        return static_cast<int32_t>(std::lround(uv * 255.0f));
    }
}
