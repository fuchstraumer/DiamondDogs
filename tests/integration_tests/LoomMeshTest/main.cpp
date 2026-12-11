#include "CommandBuffer.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceStage.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiFlags.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "utility/Delegate.hpp"
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Loom's mesh draws on a real device, headless. A task stage (MeshTaskAS) reads Visible and launches a mesh group only
// for a visible triangle; the mesh stage (MeshMS) makes the triangle from Positions; MeshPS writes a constant color.
// Two triangles split the target along its diagonal, and only the first is visible, so half the target must hold the
// color and half the clear value. A Record pass copies the target out, and every pixel must match the CPU. Three
// scenarios: DrawMeshTasks; DrawMeshTasksIndirectCount with its arguments and count in buffers; and a classic draw
// before the mesh draw, which fails validation unless the classic program binds null to the task and mesh stages.

namespace
{
    constexpr int32_t k_Size = 64;
    constexpr int32_t k_FrameSlots = 2;
    constexpr uint64_t k_TimeoutNs = 5'000'000'000ull;
    constexpr uint32_t k_PixelBytes = 4u;

    // MeshPS's color in RGBA8, and the clear value
    constexpr std::array<uint8_t, 4> k_MeshColor{ 255u, 0u, 255u, 255u };
    constexpr std::array<uint8_t, 4> k_ClearColor{ 0u, 0u, 0u, 0u };

    constexpr loom::ResourceKey<loom::Buffer> k_Positions{ "LoomMesh.Positions" };
    constexpr loom::ResourceKey<loom::Buffer> k_Visible{ "LoomMesh.Visible" };
    constexpr loom::ResourceKey<loom::Buffer> k_Arguments{ "LoomMesh.Arguments" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawCount{ "LoomMesh.DrawCount" };
    constexpr loom::ResourceKey<loom::Image> k_Target{ "LoomMesh.Target" };
    constexpr loom::SequenceKey k_Steps{ "LoomMesh.Steps" };
    constexpr loom::PassKey k_DrawPass{ "LoomMesh.Draw" };
    constexpr loom::PassKey k_ReadPass{ "LoomMesh.Read" };
    constexpr loom::PassKey k_ClassicPass{ "LoomMesh.Classic" };

    // Two triangles that split the target along the diagonal from (1, -1) to (-1, 1), three float4 each
    constexpr std::array<float, 24> k_PositionData
    {
        -1.0f, -1.0f, 0.0f, 1.0f,    1.0f, -1.0f, 0.0f, 1.0f,    -1.0f, 1.0f, 0.0f, 1.0f,
         1.0f, -1.0f, 0.0f, 1.0f,    1.0f,  1.0f, 0.0f, 1.0f,    -1.0f, 1.0f, 0.0f, 1.0f,
    };

    // the first triangle is visible, the second is culled by the task stage
    constexpr std::array<uint32_t, 2> k_Visibility{ 1u, 0u };
    constexpr uint32_t k_TaskGroups = 2u;

    // DrawMeshTasksIndirectCount: one draw of two task groups, and a count of 1
    constexpr std::array<uint32_t, 3> k_IndirectArguments{ k_TaskGroups, 1u, 1u };
    constexpr std::array<uint32_t, 1> k_IndirectCount{ 1u };

    enum class Scenario : uint8_t
    {
        Direct,
        IndirectCount,
        // a classic draw with no vertices before the mesh draw: the classic program must bind null to the task and
        // mesh stages on a device with mesh shaders (RhiSystem's ShaderProgram)
        MixedWithClassic,
    };

    [[nodiscard]] std::string_view NameOf(Scenario scenario) noexcept
    {
        switch (scenario)
        {
        case Scenario::Direct:
            return "DrawMeshTasks";
        case Scenario::IndirectCount:
            return "DrawMeshTasksIndirectCount";
        case Scenario::MixedWithClassic:
            return "classic draw, then DrawMeshTasks";
        }

        return "Invalid";
    }

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = LOOM_MESH_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // The Record pass's copy. Loom does not know the readback buffer: the test reads it after the graph is destroyed,
    // which waits for its work
    struct TargetCopy
    {
        GraphicsResource Readback;

        void Record(loom::RecordContext& context)
        {
            const GraphicsResource image = context.ImageOf(k_Target);
            rhi::CommandBuffer& commandBuffer = context.CommandBuffer();

            rhi::BufferImageCopy region{};
            region.LayerCount = 1u;
            region.Width = static_cast<uint32_t>(k_Size);
            region.Height = static_cast<uint32_t>(k_Size);
            commandBuffer.CopyImageToBuffer(rhi::ImageHandle{ image.VkHandle }, rhi::ImageLayout::TransferSource,
                                            rhi::BufferHandle{ Readback.VkHandle }, std::span{ &region, 1 });

            const rhi::GlobalBarrier copyToHost{ rhi::PipelineStage::Copy, rhi::Access::TransferWrite, rhi::PipelineStage::Host,
                                                 rhi::Access::HostRead };
            commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &copyToHost, 1 }, {}, {} });
        }
    };

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n", loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity), loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name, diagnostic.Resource.Name);
        }
    }

    void DeclareResources(loom::GraphBuilder& graph)
    {
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Positions, .ByteSize = sizeof(k_PositionData) });
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Visible, .ByteSize = sizeof(k_Visibility) });
        graph.Import(loom::BufferImportDeclaration{ .Key = k_Arguments, .ByteSize = sizeof(k_IndirectArguments) });
        graph.Import(loom::BufferImportDeclaration{ .Key = k_DrawCount, .ByteSize = sizeof(k_IndirectCount) });
        graph.Declare(loom::ImageDeclaration
        {
            .Key = k_Target,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(k_Size, k_Size, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    std::unique_ptr<loom::Graph> BuildAndRealize(HeadlessBoot& boot, Scenario scenario, TargetCopy& copy, loom::CollectingSink& sink)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        loom::GraphBuilder builder{ "LoomMesh.Graph", "LoomMesh.Shaders" };
        DeclareResources(builder);

        const auto draw = [scenario](loom::DrawBuilder& pass)
        {
            pass.MeshShaders("LoomMesh", "MeshTaskAS", "MeshMS", "MeshPS");
            pass.Bind("Positions", k_Positions);
            pass.Bind("Visible", k_Visible);
            pass.Color(0, k_Target, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);

            if (scenario == Scenario::IndirectCount)
            {
                pass.DrawMeshTasksIndirectCount(k_Arguments, 0, k_DrawCount, 0, 1);
            }
            else
            {
                pass.DrawMeshTasks(static_cast<int32_t>(k_TaskGroups), 1, 1);
            }
        };

        const auto read = [&copy](loom::RecordBuilder& pass)
        {
            pass.Uses(k_Target, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<TargetCopy, &TargetCopy::Record>(&copy));
        };

        // no vertices, so it writes nothing that the mesh draw's clear would not replace
        const auto classic = [](loom::DrawBuilder& pass)
        {
            pass.Shaders("LoomMesh", "ClassicVS", "MeshPS");
            pass.Bind("Positions", k_Positions);
            pass.Color(0, k_Target, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            pass.Draw(0, 1, 0, 0);
        };

        const auto steps = [&draw, &read, &classic, scenario](loom::SequenceBuilder& sequence)
        {
            if (scenario == Scenario::MixedWithClassic)
            {
                sequence.AddDraw(k_ClassicPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, classic);
            }

            sequence.AddDraw(k_DrawPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, draw);
            sequence.AddRecord(k_ReadPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, read);
        };

        builder.AddSequence(k_Steps, steps);

        const loom::CompileInputs inputs
        {
            .Bundle = boot.Content.Bundles().front().Bundle,
            .Supports = filter.Supports,
            .SupportsUser = filter.User,
            .ShaderLimits = loom::ShaderLimitsOf(device),
            .Limits = loom::LayoutLimitsOf(device),
            .Capabilities = filter.Capabilities,
            .ForcedPaths = {},
        };

        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, inputs, sink);

        if (!compiled.has_value())
        {
            std::cerr << "Compile failed\n";
            PrintDiagnostics(sink);
            return nullptr;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("Realize refused the graph: {}\n", loom::ToString(realized.error()));
            return nullptr;
        }

        return std::move(*realized);
    }

    // A host-visible buffer with its data, for the graph's imports. The test owns it
    template<typename T, size_t N>
    rhi::ResourceFuture<GraphicsResource> CreateFilled(ResourceContext& resources, const std::array<T, N>& values, BufferUsageBits usage)
    {
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::CPUToGPU;
        info.Usage = usage;
        info.Size = sizeof(values);
        const RhiBufferResourceData data{ std::as_bytes(std::span{ values }), 0u };
        return resources.CreateBuffer(info, std::span{ &data, 1 });
    }

    // Ticks until a submitted frame ran every pass of the graph. False on a timeout or a failed Tick
    bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources, int32_t pass_count)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted && result.Ran == pass_count)
            {
                return true;
            }

            if (result.Status == loom::TickStatus::Failed || result.Status == loom::TickStatus::TargetNotReady)
            {
                std::cerr << "Tick failed\n" << graph.ExplainLastTick();
                return false;
            }

            if (result.Status == loom::TickStatus::NoFrameSlot && !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << "the frame slot did not come free\n";
                return false;
            }

            std::this_thread::yield();
        }

        std::cerr << "timed out before a frame ran every pass\n" << graph.ExplainLastTick();
        return false;
    }

    // The first triangle covers the pixels whose centers are on its side of the diagonal: x + y < 0 in NDC. Loom's
    // viewport has a negative height (Y-up NDC), so row 0 is NDC y = +1, and the test reduces to column < row. A pixel
    // center on the diagonal belongs to whichever triangle the fill rule gives it, so the check skips it
    [[nodiscard]] std::optional<std::array<uint8_t, 4>> ExpectedPixel(int32_t column, int32_t row) noexcept
    {
        if (column == row)
        {
            return std::nullopt;
        }

        return column < row ? k_MeshColor : k_ClearColor;
    }

    int32_t CheckPixels(std::span<const std::byte> pixels, std::string_view name)
    {
        int32_t mismatches = 0;
        int32_t checked = 0;

        for (int32_t row = 0; row < k_Size; ++row)
        {
            for (int32_t column = 0; column < k_Size; ++column)
            {
                const std::optional<std::array<uint8_t, 4>> expected = ExpectedPixel(column, row);

                if (!expected.has_value())
                {
                    continue;
                }

                ++checked;
                const size_t offset = (static_cast<size_t>(row) * k_Size + column) * k_PixelBytes;
                std::array<uint8_t, 4> got{};
                std::memcpy(got.data(), pixels.data() + offset, k_PixelBytes);

                if (got == *expected)
                {
                    continue;
                }

                if (mismatches < 4)
                {
                    std::cerr << std::format("[{}] pixel ({}, {}): {} {} {} {}, expected {} {} {} {}\n", name, column, row,
                                             got[0], got[1], got[2], got[3], (*expected)[0], (*expected)[1], (*expected)[2],
                                             (*expected)[3]);
                }

                ++mismatches;
            }
        }

        std::cout << std::format("[{}] {} of {} pixels match the CPU\n", name, checked - mismatches, checked);
        return mismatches == 0 ? 0 : 1;
    }

    void DestroyAll(ResourceContext& resources, std::span<const GraphicsResource> created)
    {
        for (const GraphicsResource& resource : created)
        {
            if (resource)
            {
                rhi::OperationFuture destroyReply = resources.DestroyResource(resource);
                [[maybe_unused]] const rhi::FutureState destroyed = resources.Wait(destroyReply, k_TimeoutNs);
            }
        }
    }

    int32_t RunScenario(HeadlessBoot& boot, Scenario scenario)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const std::string_view name = NameOf(scenario);
        constexpr size_t k_ReadbackBytes = static_cast<size_t>(k_Size) * k_Size * k_PixelBytes;

        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = k_ReadbackBytes;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        if (resources.Wait(readbackReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] creating the readback failed\n", name);
            return 1;
        }

        TargetCopy copy{ .Readback = readbackReply.Get() };
        std::array<GraphicsResource, 4> imports{};
        int32_t failures = 0;

        {
            loom::CollectingSink sink;
            std::unique_ptr<loom::Graph> graph = BuildAndRealize(boot, scenario, copy, sink);

            if (!graph)
            {
                DestroyAll(resources, std::span{ &copy.Readback, 1u });
                return 1;
            }

            constexpr BufferUsageBits k_Pulled = BufferUsageBits::TaskShaderSRV | BufferUsageBits::MeshShaderSRV;
            graph->Supply(k_Positions, CreateFilled(resources, k_PositionData, k_Pulled));
            graph->Supply(k_Visible, CreateFilled(resources, k_Visibility, k_Pulled));
            graph->Supply(k_Arguments, CreateFilled(resources, k_IndirectArguments, BufferUsageBits::DrawIndirect));
            graph->Supply(k_DrawCount, CreateFilled(resources, k_IndirectCount, BufferUsageBits::DrawIndirect));

            while (!graph->Ready())
            {
                std::this_thread::yield();
            }

            failures += TickUntilAllRan(*graph, resources, scenario == Scenario::MixedWithClassic ? 3 : 2) ? 0 : 1;
            imports = { graph->BufferOf(k_Positions), graph->BufferOf(k_Visible), graph->BufferOf(k_Arguments),
                        graph->BufferOf(k_DrawCount) };

            // the graph waits for its work; the test owns the imports and the readback
            graph.reset();

            if (sink.ErrorCount() != 0)
            {
                PrintDiagnostics(sink);
                ++failures;
            }
        }

        if (failures == 0)
        {
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(copy.Readback, k_ReadbackBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete)
            {
                const std::span<const std::byte> pixels{ static_cast<const std::byte*>(mapReply.Get()), k_ReadbackBytes };
                failures += CheckPixels(pixels, name);
                [[maybe_unused]] const rhi::FutureState unmapped =
                    resources.Wait(resources.UnmapBuffer(copy.Readback, k_ReadbackBytes, 0u), k_TimeoutNs);
            }
            else
            {
                std::cerr << std::format("[{}] mapping the readback failed\n", name);
                ++failures;
            }
        }

        DestroyAll(resources, imports);
        DestroyAll(resources, std::span{ &copy.Readback, 1u });
        return failures;
    }

    std::vector<bootstrap::Need> TestNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Required));
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::DrawIndirectCount, bootstrap::NeedLevel::Required));
        return needs;
    }

}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "LoomMeshTest",
    };

    const std::vector<bootstrap::Need> needs = TestNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config))
    {
        return 1;
    }

    int32_t failures = 0;

    for (const Scenario scenario : { Scenario::Direct, Scenario::IndirectCount, Scenario::MixedWithClassic })
    {
        failures += RunScenario(boot, scenario);
    }

    if (failures != 0)
    {
        std::cerr << std::format("LoomMeshTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "LoomMeshTest: both mesh draw forms, with the task stage culling, match the CPU\n";
    return 0;
}
