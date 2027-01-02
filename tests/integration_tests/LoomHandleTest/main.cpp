#include "BootResult.hpp"
#include "Declarations.hpp"
#include "DeviceConfig.hpp"
#include "FramePlan.hpp"
#include "FrameTarget.hpp"
#include "GraphBuilder.hpp"
#include "HandleTestSupport.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceTypes.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "TileScenario.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

// Textures and samplers through descriptor handles on the GPU, headless, against the CPU. The same graph runs with bound
// descriptors (spirv) and with handles (spirv-modern-mutable):
//  - Paint writes Painted, a storage image, with a new seed each frame. Sample samples it through a handle in the next
//    level, and Lut, an import that the test replaces while frames run.
//  - Count adds 1 to last frame's Counter, a history ring, so the handle that it reads turns with the ring.
//  - PaintScaled and CopyScaled write and read Scaled, whose extent follows a frame target that the test resizes.
// Then RunTiles: handles that the shader reads from a buffer.

namespace
{

    using namespace handle_test;

    constexpr int32_t k_Size = 32;
    constexpr int32_t k_LargeSize = 48;
    constexpr int32_t k_LutChangeFrame = 5;
    constexpr int32_t k_ResizeFrame = 9;
    constexpr int32_t k_Frames = 14;
    // the frames that are read back. Two in a row see both frame slots, and the others run on without a wait
    constexpr std::array k_CheckedFrames{ 0, 5, 6, 9, 10, 12, 13 };

    constexpr loom::ResourceKey<loom::Image> k_Painted{ "LoomHandle.Painted" };
    constexpr loom::ResourceKey<loom::Image> k_Lut{ "LoomHandle.Lut" };
    constexpr loom::ResourceKey<loom::Image> k_Counter{ "LoomHandle.Counter" };
    constexpr loom::ResourceKey<loom::Image> k_Scaled{ "LoomHandle.Scaled" };
    constexpr loom::ResourceKey<loom::Sampler> k_Point{ "LoomHandle.Point" };
    constexpr loom::ResourceKey<loom::Buffer> k_Sampled{ "LoomHandle.Sampled" };
    constexpr loom::ResourceKey<loom::Buffer> k_CountOut{ "LoomHandle.CountOut" };
    constexpr loom::ResourceKey<loom::Buffer> k_ScaledOut{ "LoomHandle.ScaledOut" };
    constexpr loom::FrameTargetKey k_Window{ "LoomHandle.Window" };

    constexpr loom::PassKey k_PaintPass{ "LoomHandle.PaintPass" };
    constexpr loom::PassKey k_SamplePass{ "LoomHandle.SamplePass" };
    constexpr loom::PassKey k_CountPass{ "LoomHandle.CountPass" };
    constexpr loom::PassKey k_CopyCountPass{ "LoomHandle.CopyCountPass" };
    constexpr loom::PassKey k_PaintScaledPass{ "LoomHandle.PaintScaledPass" };
    constexpr loom::PassKey k_CopyScaledPass{ "LoomHandle.CopyScaledPass" };

    struct PaintParams
    {
        float Seed{ 0.0f };
    };

    struct WidthParams
    {
        uint32_t Width{ 0u };
    };

    constexpr loom::ParamsKey<PaintParams> k_PaintParams{ "LoomHandle.PaintParams" };
    constexpr loom::ParamsKey<WidthParams> k_ScaledParams{ "LoomHandle.ScaledParams" };

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_HANDLE_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_HANDLE_TEST_MANIFEST,
            .Profile = "spirv-modern-mutable",
        },
        bootstrap::BundleRequest
        {
            .FileName = "TileLibrary.ldmanifest",
            .BuildTreePath = LOOM_TILE_TEST_MANIFEST,
            .Profile = "spirv-modern-mutable",
        },
    };

    // Only an extent: no pass draws into the target, so Loom never acquires it
    class ResizedTarget final : public loom::FrameTarget
    {
    public:
        void Resize(int32_t size);

        [[nodiscard]] loom::Extent2D CurrentExtent() const override;
        [[nodiscard]] bool ResizeFinished() const override;
        [[nodiscard]] std::optional<loom::AcquiredTarget> TryAcquire(const rhi::GpuWait& last_submit) override;
        void Present() override;
        [[nodiscard]] bool Release() override;
        [[nodiscard]] rhi::ImageLayout FinalLayout() const override;
        [[nodiscard]] bool WaitForPresents(uint64_t timeout_ns) override;

    private:
        int32_t size{ k_Size };
    };

    loom::ImageDeclaration StorageImage(loom::ResourceKey<loom::Image> key, loom::ExtentSource extent, int32_t history_depth);
    loom::BufferDeclaration OutBuffer(loom::ResourceKey<loom::Buffer> key, int32_t texels);
    void BuildHandleGraph(loom::GraphBuilder& graph);

    rhi::ResourceFuture<GraphicsResource> CreateLut(ResourceContext& resources, float base);

    math::Float4 PaintedTexel(int32_t x, int32_t y, float seed) noexcept;

    // What the CPU expects of one frame
    struct FrameValues
    {
        float Seed{ 0.0f };
        float LutBase{ 0.0f };
        int32_t ScaledSize{ 0 };
        int32_t CountRuns{ 0 };
    };

    int32_t CheckFrame(ResourceContext& resources, const loom::Graph& graph, const FrameValues& values, std::string_view name);

    // One profile, k_Frames frames
    int32_t RunProfile(HeadlessBoot& boot, size_t bundle_index, std::string_view name);

    // Realize refuses the handle graph on a ResourceContext with no descriptor table, and says which passes need it
    int32_t RunTablelessContext(HeadlessBoot& boot);

    // A Lut that no shader may sample has no place in the table: LM701, and Sample never runs
    int32_t RunSlotlessImport(HeadlessBoot& boot);

    // An image that is only a render target
    rhi::ResourceFuture<GraphicsResource> CreateTargetOnlyImage(ResourceContext& resources);

}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "LoomHandleTest",
    };

    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, bootstrap::ShaderObjectNeeds(), config))
    {
        return 1;
    }

    if (!boot.Gpu.Resources().DescriptorTableEnabled())
    {
        std::cerr << "LoomHandleTest: the device has no descriptor table\n";
        return 1;
    }

    int32_t failures = RunProfile(boot, k_BoundBundle, "BOUND");
    failures += RunProfile(boot, k_HandleBundle, "HANDLES");
    failures += RunTablelessContext(boot);
    failures += RunSlotlessImport(boot);
    failures += RunTiles(boot);

    if (failures != 0)
    {
        std::cerr << std::format("LoomHandleTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomHandleTest: bound descriptors, handles in blocks and handles in a buffer match the CPU\n";
    return 0;
}

namespace
{

    void ResizedTarget::Resize(int32_t new_size)
    {
        size = new_size;
    }

    loom::Extent2D ResizedTarget::CurrentExtent() const
    {
        return loom::Extent2D{ .Width = size, .Height = size };
    }

    bool ResizedTarget::ResizeFinished() const
    {
        return true;
    }

    std::optional<loom::AcquiredTarget> ResizedTarget::TryAcquire([[maybe_unused]] const rhi::GpuWait& last_submit)
    {
        return std::nullopt;
    }

    void ResizedTarget::Present()
    {
    }

    bool ResizedTarget::Release()
    {
        return true;
    }

    rhi::ImageLayout ResizedTarget::FinalLayout() const
    {
        return rhi::ImageLayout::Undefined;
    }

    bool ResizedTarget::WaitForPresents([[maybe_unused]] uint64_t timeout_ns)
    {
        return true;
    }

    loom::ImageDeclaration StorageImage(loom::ResourceKey<loom::Image> key, loom::ExtentSource extent, int32_t history_depth)
    {
        return loom::ImageDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA32Float,
            .Extent = extent,
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = history_depth,
            .NoHistoryAction = history_depth > 0 ? loom::OnNoHistory::Clear : loom::OnNoHistory::Invalid,
        };
    }

    loom::BufferDeclaration OutBuffer(loom::ResourceKey<loom::Buffer> key, int32_t texels)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(static_cast<int64_t>(sizeof(math::Float4)) * texels),
            .Cpu = loom::CpuAccess::Readback,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    void BuildHandleGraph(loom::GraphBuilder& graph)
    {
        constexpr loom::RunPolicy k_EveryFrame = loom::RunPolicy::EveryFrame;
        constexpr loom::QueueAffinity k_Graphics = loom::QueueAffinity::Graphics;
        const loom::ExtentSource fixed = loom::ExtentSource::Fixed(k_Size, k_Size, 1);

        graph.Import(k_Window);
        graph.Declare(StorageImage(k_Painted, fixed, 0));
        graph.Declare(StorageImage(k_Counter, fixed, 1));
        graph.Declare(StorageImage(k_Scaled, loom::ExtentSource::OfTarget(k_Window, 1.0f), 0));
        graph.Import(loom::ImportDeclaration{ .Key = k_Lut,
                                              .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::RGBA32Float, 1) });
        graph.Declare(OutBuffer(k_Sampled, k_Size * k_Size));
        graph.Declare(OutBuffer(k_CountOut, k_Size * k_Size));
        graph.Declare(OutBuffer(k_ScaledOut, k_LargeSize * k_LargeSize));

        SamplerCreateInfo point{};
        point.MagFilter = ImageFilteringMode::Nearest;
        point.MinFilter = ImageFilteringMode::Nearest;
        point.MipFilter = ImageFilteringMode::Nearest;
        point.AddressU = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.AddressV = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.AddressW = SamplerCreateInfo::AddressMode::ClampToEdge;
        point.Name = k_Point.Name;
        graph.Declare(loom::SamplerDeclaration{ .Key = k_Point, .CreateInfo = point });

        const auto paint = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "PaintTargetCS");
            pass.Bind("Target", k_Painted, loom::AccessModifier::WriteOnly);
            pass.Params(k_PaintParams);
            pass.DispatchThreadsOver(k_Painted);
        };

        const auto sample = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "SampleCS");
            pass.Bind("sampled.Painted", k_Painted);
            pass.Bind("sampled.Lut", k_Lut);
            pass.Bind("sampled.Point", k_Point);
            pass.Bind("sampled.Out", k_Sampled, loom::AccessModifier::WriteOnly);
            pass.StaticParams(WidthParams{ .Width = static_cast<uint32_t>(k_Size) });
            pass.DispatchThreads(k_Size, k_Size, 1);
        };

        const auto count = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "CountCS");
            pass.BindPrevious("count.Previous", k_Counter);
            pass.Bind("Target", k_Counter, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(k_Size, k_Size, 1);
        };

        const auto copyCount = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "CopyCS");
            pass.Bind("copy.Source", k_Counter);
            pass.Bind("copy.Out", k_CountOut, loom::AccessModifier::WriteOnly);
            pass.StaticParams(WidthParams{ .Width = static_cast<uint32_t>(k_Size) });
            pass.DispatchThreads(k_Size, k_Size, 1);
        };

        const auto paintScaled = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "PaintTargetCS");
            pass.Bind("Target", k_Scaled, loom::AccessModifier::WriteOnly);
            pass.Params(k_PaintParams);
            pass.DispatchThreadsOver(k_Scaled);
        };

        const auto copyScaled = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomHandles", "CopyCS");
            pass.Bind("copy.Source", k_Scaled);
            pass.Bind("copy.Out", k_ScaledOut, loom::AccessModifier::WriteOnly);
            pass.Params(k_ScaledParams);
            pass.DispatchThreadsOver(k_Scaled);
        };

        graph.AddDispatch(k_PaintPass, k_EveryFrame, k_Graphics, paint);
        graph.AddDispatch(k_SamplePass, k_EveryFrame, k_Graphics, sample);
        graph.AddDispatch(k_CountPass, k_EveryFrame, k_Graphics, count);
        graph.AddDispatch(k_CopyCountPass, k_EveryFrame, k_Graphics, copyCount);
        graph.AddDispatch(k_PaintScaledPass, k_EveryFrame, k_Graphics, paintScaled);
        graph.AddDispatch(k_CopyScaledPass, k_EveryFrame, k_Graphics, copyScaled);
    }

    rhi::ResourceFuture<GraphicsResource> CreateLut(ResourceContext& resources, float base)
    {
        const auto texel = [base](int32_t x, int32_t y)
        {
            return math::Float4{ base + static_cast<float>(x), 2.0f * base + static_cast<float>(y), 0.0f, 1.0f };
        };

        return CreateTexture(resources, k_Size, "LoomHandle.Lut", texel);
    }

    math::Float4 PaintedTexel(int32_t x, int32_t y, float seed) noexcept
    {
        return math::Float4{ static_cast<float>(x), static_cast<float>(y), seed, static_cast<float>(x * y) };
    }

    int32_t CheckFrame(ResourceContext& resources, const loom::Graph& graph, const FrameValues& values, std::string_view name)
    {
        const auto sampled = [&values](size_t index)
        {
            const int32_t x = static_cast<int32_t>(index) % k_Size;
            const int32_t y = static_cast<int32_t>(index) / k_Size;
            const math::Float4 painted = PaintedTexel(x, y, values.Seed);
            return math::Float4{ painted.x + values.LutBase + static_cast<float>(x), painted.y + 2.0f * values.LutBase + static_cast<float>(y),
                                 painted.z, painted.w + 1.0f };
        };

        const auto counted = [&values](size_t)
        {
            const float runs = static_cast<float>(values.CountRuns);
            return math::Float4{ runs, runs, runs, runs };
        };

        const auto scaled = [&values](size_t index)
        {
            return PaintedTexel(static_cast<int32_t>(index) % values.ScaledSize, static_cast<int32_t>(index) / values.ScaledSize, values.Seed);
        };

        const size_t fixedTexels = static_cast<size_t>(k_Size) * k_Size;
        const size_t scaledTexels = static_cast<size_t>(values.ScaledSize) * values.ScaledSize;
        int32_t failures = CheckTexels(resources, graph, graph.BufferOf(k_Sampled), fixedTexels, fixedTexels,
                                       std::format("{} Sampled", name), sampled);
        failures += CheckTexels(resources, graph, graph.BufferOf(k_CountOut), fixedTexels, fixedTexels,
                                std::format("{} Counter (history ring)", name), counted);
        failures += CheckTexels(resources, graph, graph.BufferOf(k_ScaledOut), static_cast<size_t>(k_LargeSize) * k_LargeSize, scaledTexels,
                                std::format("{} Scaled (follows the target)", name), scaled);
        return failures;
    }

    int32_t RunProfile(HeadlessBoot& boot, size_t bundle_index, std::string_view name)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomHandle.Graph", "LoomHandle.Shaders" };
        BuildHandleGraph(builder);

        ResizedTarget window;
        const loom::FrameTargetBinding target{ .Key = k_Window, .Target = window };
        loom::RealizeResult realized = BuildGraph(boot, builder, bundle_index, resources, std::span{ &target, 1u }, sink);

        if (!realized.has_value())
        {
            std::cerr << std::format("{}: Realize refused the graph: {}\n", name, loom::ToString(realized.error()));
            return 1;
        }

        loom::Graph& graph = **realized;
        float lutBase = 100.0f;
        int32_t scaledSize = k_Size;
        int32_t countRuns = 0;
        int32_t checked = 0;
        int32_t failures = 0;
        graph.Supply(k_Lut, CreateLut(resources, lutBase), ImageUsageBits::ComputeShaderSRV);
        GraphicsResource firstLut = GraphicsResource::Null();

        for (int32_t frame = 0; frame < k_Frames; ++frame)
        {
            if (frame == k_LutChangeFrame)
            {
                // the frames in flight still read the first one
                firstLut = graph.ImageOf(k_Lut);
                lutBase = 1000.0f;
                graph.Supply(k_Lut, CreateLut(resources, lutBase), ImageUsageBits::ComputeShaderSRV);
            }

            if (frame == k_ResizeFrame)
            {
                window.Resize(k_LargeSize);
                // Tick asks for the new images, and swaps them in when they exist. Until then the old size is right
                scaledSize = k_LargeSize;
            }

            graph.Set(k_PaintParams, PaintParams{ .Seed = static_cast<float>(frame + 1) });
            graph.Set(k_ScaledParams, WidthParams{ .Width = static_cast<uint32_t>(scaledSize) });

            const std::optional<int32_t> submitted = SubmitFrame(graph, resources);

            if (!submitted.has_value())
            {
                ++failures;
                break;
            }

            countRuns += *submitted;

            const bool swapped = graph.ExtentsOf(k_Window)->Allocation.Width == scaledSize;

            if (std::ranges::contains(k_CheckedFrames, frame) && swapped)
            {
                const FrameValues values{ .Seed = static_cast<float>(frame + 1), .LutBase = lutBase, .ScaledSize = scaledSize, .CountRuns = countRuns };
                failures += CheckFrame(resources, graph, values, std::format("{} frame {}", name, frame));
                ++checked;
            }
        }

        if (graph.ExtentsOf(k_Window)->Allocation.Width != k_LargeSize)
        {
            std::cerr << std::format("{}: the images never followed the resize\n", name);
            ++failures;
        }

        const GraphicsResource lut = graph.ImageOf(k_Lut);
        realized->reset();
        DestroyImport(resources, firstLut);
        DestroyImport(resources, lut);

        if (sink.ErrorCount() != 0)
        {
            PrintDiagnostics(sink);
            ++failures;
        }

        if (failures == 0)
        {
            std::cout << std::format("{}: {} checked frames match the CPU\n", name, checked);
        }

        return failures;
    }

    int32_t RunTablelessContext(HeadlessBoot& boot)
    {
        ResourceContext resources;

        const ResourceContextCreateInfo contextInfo
        {
            .Context = &boot.Device.Context(),
            .DeviceAddressesEnabled = true,
            .DescriptorTableEnabled = false,
        };

        if (resources.Initialize(contextInfo) != ResourceContextError::Success)
        {
            std::cerr << "TABLELESS: the second ResourceContext was not created\n";
            return 1;
        }

        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomHandle.Graph", "LoomHandle.Shaders" };
        BuildHandleGraph(builder);
        ResizedTarget window;
        const loom::FrameTargetBinding target{ .Key = k_Window, .Target = window };
        const loom::RealizeResult realized = BuildGraph(boot, builder, k_HandleBundle, resources, std::span{ &target, 1u }, sink);

        if (realized.has_value() || realized.error() != loom::RealizeError::DescriptorTableUnavailable)
        {
            std::cerr << std::format("TABLELESS: expected DescriptorTableUnavailable, got {}\n",
                                     realized.has_value() ? "a graph" : loom::ToString(realized.error()));
            return 1;
        }

        // Sample, Count, CopyCount and CopyScaled read handles. Paint and PaintScaled do not
        const auto isTableError = [](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == loom::DiagnosticCode::LM711 && diagnostic.Pass.Hash != 0u && diagnostic.Resource.Hash != 0u;
        };

        constexpr int64_t k_HandlePasses = 4;
        const int64_t reported = std::ranges::count_if(sink.Diagnostics(), isTableError);

        if (reported != k_HandlePasses)
        {
            std::cerr << std::format("TABLELESS: expected {} LM711, got {}\n", k_HandlePasses, reported);
            PrintDiagnostics(sink);
            return 1;
        }

        std::cout << "TABLELESS: Realize refused the graph, and LM711 names each pass that reads handles\n";
        return 0;
    }

    rhi::ResourceFuture<GraphicsResource> CreateTargetOnlyImage(ResourceContext& resources)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = ImageUsageBits::RenderTargetWrite;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::RGBA32, ImageDataType::Float };
        info.Width = static_cast<uint32_t>(k_Size);
        info.Height = static_cast<uint32_t>(k_Size);
        info.Depth = 1u;
        info.Name = "LoomHandle.TargetOnly";

        ImageViewCreateInfo view{};
        view.ViewType = ImageViewType::Type2D;
        view.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
        info.ViewInfo = view;
        return resources.CreateImage(info);
    }

    int32_t RunSlotlessImport(HeadlessBoot& boot)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        loom::CollectingSink sink;
        loom::GraphBuilder builder{ "LoomHandle.Graph", "LoomHandle.Shaders" };
        BuildHandleGraph(builder);
        ResizedTarget window;
        const loom::FrameTargetBinding target{ .Key = k_Window, .Target = window };
        loom::RealizeResult realized = BuildGraph(boot, builder, k_HandleBundle, resources, std::span{ &target, 1u }, sink);

        if (!realized.has_value())
        {
            std::cerr << std::format("SLOTLESS: Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return 1;
        }

        loom::Graph& graph = **realized;
        graph.Supply(k_Lut, CreateTargetOnlyImage(resources), ImageUsageBits::Discard);
        graph.Set(k_PaintParams, PaintParams{});
        graph.Set(k_ScaledParams, WidthParams{ .Width = static_cast<uint32_t>(k_Size) });

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);
        constexpr size_t k_SampleIndex = 1u;
        bool sampleRan = false;

        while (sink.ErrorCount() == 0 && std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });
            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });
            sampleRan = sampleRan || (result.Status == loom::TickStatus::Submitted &&
                                      graph.LastPlan().Decisions[k_SampleIndex].Reason == loom::SkipReason::Ran);
            std::this_thread::yield();
        }

        const bool reported = sink.ErrorCount() == 1 && sink.Diagnostics().back().Code == loom::DiagnosticCode::LM701;
        const GraphicsResource lut = graph.ImageOf(k_Lut);
        realized->reset();
        DestroyImport(resources, lut);

        if (!reported || sampleRan)
        {
            std::cerr << std::format("SLOTLESS: expected one LM701 and no run of Sample, which {}\n", sampleRan ? "ran" : "did not run");
            PrintDiagnostics(sink);
            return 1;
        }

        std::cout << "SLOTLESS: LM701 caught an import with no place in the table\n";
        return 0;
    }

}
