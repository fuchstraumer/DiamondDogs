#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceStage.hpp"
#include "Fence.hpp"
#include "FramePlan.hpp"
#include "GpuPyramid.hpp"
#include "GpuPyramidLoom.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "RecordContext.hpp"
#include "SequenceBuilder.hpp"
#include "utility/Delegate.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "RhiAssert.hpp"
#include "RhiSystem.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.hpp"
#include "BootResult.hpp"
#include "DeviceConfig.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "ModuleDescriptor.hpp"
#include "SpineNeeds.hpp"
#include <filesystem>
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Runs pyramid::MipGenerator (NvproPyramid, the Slang transcription of NVIDIA's nvpro_pyramid) headless on rgba32f
// and rgba16f 2D array textures of random data, and checks every level of every layer against the CPU:
//  - power-of-two sizes, where the fast pipeline fills up to six levels per dispatch and the general pipeline the
//    1x1 tail;
//  - odd and non-square sizes, where only the general pipeline runs, with its 3-tap kernel;
//  - the average, min and max reductions, and the fp16 groupshared cache.
// Each level is compared with the reduction of the level above it, as the GPU wrote it. Min and max must match
// exactly. An average may differ by float rounding: the GPU sums in another order, and the bilinear fetch and the
// shuffles keep values that the reference reads back from memory.

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    // float32 rounding, reordered sums, and the hardware filter of the bilinear fetch
    constexpr double k_AverageTolerance = 1.0e-5;
    // the fp16 cache rounds the levels it holds once more, and an rgba16f texture rounds every level it stores
    constexpr double k_HalfTolerance = 2.0e-3;
    constexpr uint32_t k_Channels = 4u;

    // rgba32f checks the arithmetic tightly. rgba16f is what the ocean uses: the level bindings declare no format,
    // and a declared rgba32f would make every rgba16f view undefined (validation reports it)
    enum class TexelFormat : uint8_t
    {
        Rgba32f,
        Rgba16f,
    };

    struct TestCase
    {
        uint32_t Width;
        uint32_t Height;
        uint32_t Layers;
        pyramid::Reduction Reduce;
        bool SharedF16;
        TexelFormat Format;
    };

    [[nodiscard]] float HalfToFloat(uint16_t value) noexcept
    {
        const uint32_t sign = (value & 0x8000u) << 16u;
        const uint32_t exponent = (value >> 10u) & 0x1Fu;
        const uint32_t mantissa = value & 0x3FFu;

        if (exponent == 0u)
        {
            const float magnitude = std::ldexp(static_cast<float>(mantissa), -24);
            return sign != 0u ? -magnitude : magnitude;
        }

        if (exponent == 31u)
        {
            return std::bit_cast<float>(sign | 0x7F800000u | (mantissa << 13u));
        }

        return std::bit_cast<float>(sign | ((exponent + 112u) << 23u) | (mantissa << 13u));
    }

    // round to nearest even. The test values are finite and well inside the half range, but some are denormal halves
    [[nodiscard]] uint16_t FloatToHalf(float value) noexcept
    {
        const uint32_t bits = std::bit_cast<uint32_t>(value);
        const uint16_t sign = static_cast<uint16_t>((bits >> 16u) & 0x8000u);
        const float magnitude = std::fabs(value);

        if (magnitude < 6.103515625e-05f)
        {
            // denormal: round to the nearest multiple of 2^-24
            return static_cast<uint16_t>(sign | static_cast<uint16_t>(std::nearbyint(magnitude * 16777216.0f)));
        }

        const uint32_t magnitudeBits = bits & 0x7FFFFFFFu;
        const uint32_t rounded = magnitudeBits + 0x0FFFu + ((magnitudeBits >> 13u) & 1u);
        return static_cast<uint16_t>(sign | ((rounded - (112u << 23u)) >> 13u));
    }

    [[nodiscard]] std::string_view ReductionName(pyramid::Reduction reduction) noexcept
    {
        switch (reduction)
        {
        case pyramid::Reduction::Average: return "average";
        case pyramid::Reduction::Min: return "min";
        default: return "max";
        }
    }

    // records, submits on the general queue, and waits
    [[nodiscard]] bool Submit(rhi::Device& device, const std::function<void(rhi::CommandBuffer&)>& record)
    {
        rhi::CommandPool commandPool(device.Handle(), rhi::CommandPool::Type::Compute, device.GetQueueFamilyIndices().Graphics);
        RhiAssert(commandPool.AllocateCommandBuffers(1));
        rhi::CommandBuffer commandBuffer(commandPool.GetCommandBuffer(0));
        RhiAssert(commandBuffer.Begin());
        record(commandBuffer);
        RhiAssert(commandBuffer.End());
        const rhi::CommandBufferHandle handle = commandBuffer.Handle();
        rhi::Fence fence(device.Handle());
        RhiAssert(rhi::QueueSubmit(device.GetGeneralQueue(), rhi::SubmitInfo{ {}, std::span{ &handle, 1 }, {} }, fence.Handle()));
        return fence.Wait();
    }

    [[nodiscard]] GraphicsResource WaitForResource(const ResourceContext& resources, const rhi::ResourceFuture<GraphicsResource>& future)
    {
        if (resources.Wait(future, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return GraphicsResource::Null();
        }

        return future.Get();
    }

    [[nodiscard]] uint32_t LevelSize(uint32_t size, uint32_t level) noexcept
    {
        return std::max(size >> level, 1u);
    }

    // nvpro_pyramid.glsl, kernelSizeFromInputSize_: 1 tap for a 1-texel edge, 3 taps for an odd one, 2 otherwise
    [[nodiscard]] uint32_t KernelTaps(uint32_t input_size) noexcept
    {
        return input_size == 1u ? 1u : (2u | (input_size & 1u));
    }

    // the weights of each tap along one axis. Three taps use the general pipeline's energy-conserving weights for
    // output texel `coord` of `output_size`
    [[nodiscard]] std::array<double, 3> TapWeights(uint32_t taps, uint32_t coord, uint32_t output_size) noexcept
    {
        if (taps == 1u)
        {
            return { 1.0, 0.0, 0.0 };
        }

        if (taps == 2u)
        {
            return { 0.5, 0.5, 0.0 };
        }

        const double n = output_size;
        const double w0 = (n - coord) / (2.0 * n + 1.0);
        const double w1 = n / (2.0 * n + 1.0);
        return { w0, w1, 1.0 - w0 - w1 };
    }

    // one level from the level above it, every layer and channel, in double
    [[nodiscard]] std::vector<double> ReduceLevel(std::span<const float> above, uint32_t above_width, uint32_t above_height, uint32_t layers, pyramid::Reduction reduction)
    {
        const uint32_t width = std::max(above_width / 2u, 1u);
        const uint32_t height = std::max(above_height / 2u, 1u);
        const uint32_t tapsX = KernelTaps(above_width);
        const uint32_t tapsY = KernelTaps(above_height);
        std::vector<double> level(uint64_t{ width } * height * layers * k_Channels);

        for (uint32_t layer = 0u; layer < layers; ++layer)
        {
            for (uint32_t y = 0u; y < height; ++y)
            {
                for (uint32_t x = 0u; x < width; ++x)
                {
                    const std::array<double, 3> weightsX = TapWeights(tapsX, x, width);
                    const std::array<double, 3> weightsY = TapWeights(tapsY, y, height);

                    for (uint32_t channel = 0u; channel < k_Channels; ++channel)
                    {
                        double value = reduction == pyramid::Reduction::Average ? 0.0 : std::nan("");

                        for (uint32_t ty = 0u; ty < tapsY; ++ty)
                        {
                            for (uint32_t tx = 0u; tx < tapsX; ++tx)
                            {
                                const uint64_t texel = (uint64_t{ layer } * above_height + (2u * y + ty)) * above_width + (2u * x + tx);
                                const double sample = above[texel * k_Channels + channel];

                                if (reduction == pyramid::Reduction::Average)
                                {
                                    value += weightsX[tx] * weightsY[ty] * sample;
                                }
                                else if (std::isnan(value))
                                {
                                    value = sample;
                                }
                                else
                                {
                                    value = reduction == pyramid::Reduction::Min ? std::min(value, sample) : std::max(value, sample);
                                }
                            }
                        }

                        level[((uint64_t{ layer } * height + y) * width + x) * k_Channels + channel] = value;
                    }
                }
            }
        }

        return level;
    }

    struct LevelError
    {
        double RelativeRms{ 0.0 };
        uint64_t Mismatches{ 0u };
        bool Finite{ true };
    };

    [[nodiscard]] LevelError Compare(std::span<const float> gpu, std::span<const double> reference)
    {
        LevelError error{};
        double errorSquared = 0.0;
        double referenceSquared = 0.0;

        for (size_t i = 0; i < gpu.size(); ++i)
        {
            if (!std::isfinite(gpu[i]))
            {
                error.Finite = false;
            }

            const double difference = double{ gpu[i] } - reference[i];
            errorSquared += difference * difference;
            referenceSquared += reference[i] * reference[i];
            // min and max pick one of the GPU's own values, so a float32 equality is the test
            error.Mismatches += gpu[i] != static_cast<float>(reference[i]) ? 1u : 0u;
        }

        error.RelativeRms = referenceSquared > 0.0 ? std::sqrt(errorSquared / referenceSquared) : std::sqrt(errorSquared);
        return error;
    }

    // The facts that both runs of a case share: its name, the level offsets in the readback, and level 0
    struct CaseData
    {
        std::string Name;
        uint32_t MipLevels{ 0u };
        bool Half{ false };
        uint64_t ChannelBytes{ 0u };
        // offsets of each level in the readback (and of level 0 in the upload)
        std::vector<uint64_t> LevelOffsets;
        uint64_t ReadbackBytes{ 0u };
        std::vector<float> LevelZero;
        std::vector<uint16_t> LevelZeroHalves;
    };

    [[nodiscard]] CaseData MakeCaseData(const TestCase& test, std::string_view prefix)
    {
        CaseData data{};
        data.MipLevels = static_cast<uint32_t>(std::bit_width(std::max(test.Width, test.Height)));
        data.Half = test.Format == TexelFormat::Rgba16f;
        data.ChannelBytes = data.Half ? sizeof(uint16_t) : sizeof(float);
        data.Name = std::format("{}{}x{}x{} {} {}{}", prefix, test.Width, test.Height, test.Layers, data.Half ? "rgba16f" : "rgba32f",
            ReductionName(test.Reduce), test.SharedF16 ? " shared fp16" : "");

        for (uint32_t level = 0u; level < data.MipLevels; ++level)
        {
            data.LevelOffsets.push_back(data.ReadbackBytes);
            data.ReadbackBytes += uint64_t{ LevelSize(test.Width, level) } * LevelSize(test.Height, level) * test.Layers * k_Channels * data.ChannelBytes;
        }

        // random level 0, from a fixed seed. Negative values too, so that min and max are not the same test. For
        // rgba16f the values are rounded to halves first, so that the upload is exact
        data.LevelZero.resize(uint64_t{ test.Width } * test.Height * test.Layers * k_Channels);
        std::mt19937 random(test.Width * 7919u + test.Height * 104729u + test.Layers);
        std::uniform_real_distribution<float> distribution(-2.0f, 2.0f);
        std::ranges::generate(data.LevelZero, [&]() { return distribution(random); });

        if (data.Half)
        {
            for (float& value : data.LevelZero)
            {
                data.LevelZeroHalves.push_back(FloatToHalf(value));
                value = HalfToFloat(data.LevelZeroHalves.back());
            }
        }

        return data;
    }

    // The upload of level 0, the readback of every level, and the image. Null resources when a create failed
    struct CaseResources
    {
        GraphicsResource Upload;
        GraphicsResource Readback;
        rhi::ResourceFuture<GraphicsResource> ImageFuture;
    };

    [[nodiscard]] CaseResources CreateCaseResources(ResourceContext& resources, const TestCase& test, const CaseData& data)
    {
        CaseResources created{};

        BufferCreateInfo uploadInfo{};
        uploadInfo.Domain = ResourceDomain::CPUToGPU;
        uploadInfo.Usage = BufferUsageBits::TransferSource;
        uploadInfo.Size = data.LevelZero.size() * data.ChannelBytes;
        const RhiBufferResourceData uploadData{ data.Half ? std::as_bytes(std::span{ data.LevelZeroHalves }) : std::as_bytes(std::span{ data.LevelZero }), 0u };
        created.Upload = WaitForResource(resources, resources.CreateBuffer(uploadInfo, std::span{ &uploadData, 1 }));

        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = data.ReadbackBytes;
        created.Readback = WaitForResource(resources, resources.CreateBuffer(readbackInfo, {}));

        ImageCreateInfo imageInfo{};
        imageInfo.Domain = ResourceDomain::GPUOnly;
        imageInfo.Usage = ImageUsageBits::ComputeShaderUAV | ImageUsageBits::SampledImage | ImageUsageBits::ComputeShaderSRV |
            ImageUsageBits::TransferSource | ImageUsageBits::TransferDestination;
        imageInfo.Type = ImageType::Type2D;
        imageInfo.Format = data.Half ? CommonFormats::RGBA16_Float : CommonFormats::RGBA32_Float;
        imageInfo.Width = test.Width;
        imageInfo.Height = test.Height;
        imageInfo.Depth = 1u;
        imageInfo.MipLevels = data.MipLevels;
        imageInfo.ArrayLayers = test.Layers;
        imageInfo.ViewInfo = ImageViewCreateInfo{};
        imageInfo.ViewInfo->ViewType = ImageViewType::Type2DArray;
        imageInfo.ViewInfo->Range.LevelCount = data.MipLevels;
        imageInfo.ViewInfo->Range.LayerCount = test.Layers;
        created.ImageFuture = resources.CreateImage(imageInfo);
        (void)resources.Wait(created.ImageFuture, k_TimeoutNs);
        return created;
    }

    // Every level as floats, from the mapped readback; empty when the map failed. The offsets count bytes
    [[nodiscard]] std::vector<float> ReadLevels(ResourceContext& resources, GraphicsResource readback, const CaseData& data)
    {
        std::vector<float> levels(data.ReadbackBytes / data.ChannelBytes);
        rhi::ResourceFuture<void*> map = resources.MapBuffer(readback, data.ReadbackBytes, 0u);

        if (resources.Wait(map, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return {};
        }

        if (data.Half)
        {
            std::vector<uint16_t> halves(levels.size());
            std::memcpy(halves.data(), map.Get(), data.ReadbackBytes);
            std::ranges::transform(halves, levels.begin(), HalfToFloat);
        }
        else
        {
            std::memcpy(levels.data(), map.Get(), data.ReadbackBytes);
        }

        (void)resources.Wait(resources.UnmapBuffer(readback, data.ReadbackBytes, 0u), k_TimeoutNs);
        return levels;
    }

    // Level 0 against the upload, then each level against the CPU reduction of the level above it, as the GPU wrote
    // it. Returns the failures
    [[nodiscard]] int32_t CheckLevels(const TestCase& test, const CaseData& data, std::span<const float> levels, std::string_view schedule)
    {
        int32_t failures = 0;

        // the upload must have arrived unchanged, or nothing below means anything
        const std::span<const float> gpuLevelZero = levels.first(data.LevelZero.size());

        if (!std::ranges::equal(gpuLevelZero, data.LevelZero))
        {
            std::cerr << std::format("[{}] level 0 does not match the upload\n", data.Name);
            ++failures;
        }

        const double tolerance = test.SharedF16 || data.Half ? k_HalfTolerance : k_AverageTolerance;
        LevelError worst{};
        uint32_t worstLevel = 0u;
        bool passed = true;

        for (uint32_t level = 1u; level < data.MipLevels; ++level)
        {
            const uint32_t aboveWidth = LevelSize(test.Width, level - 1u);
            const uint32_t aboveHeight = LevelSize(test.Height, level - 1u);
            const uint64_t aboveCount = uint64_t{ aboveWidth } * aboveHeight * test.Layers * k_Channels;
            const uint64_t count = uint64_t{ LevelSize(test.Width, level) } * LevelSize(test.Height, level) * test.Layers * k_Channels;
            const std::span<const float> above = levels.subspan(data.LevelOffsets[level - 1u] / data.ChannelBytes, aboveCount);
            const std::span<const float> gpu = levels.subspan(data.LevelOffsets[level] / data.ChannelBytes, count);
            const std::vector<double> reference = ReduceLevel(above, aboveWidth, aboveHeight, test.Layers, test.Reduce);
            const LevelError error = Compare(gpu, reference);

            // min and max are exact, unless the fp16 cache rounded a level they read
            const bool exact = test.Reduce != pyramid::Reduction::Average && !test.SharedF16;
            const bool levelPassed = error.Finite && (exact ? error.Mismatches == 0u : error.RelativeRms < tolerance);

            if (!levelPassed || error.RelativeRms >= worst.RelativeRms)
            {
                worst = error;
                worstLevel = level;
            }

            passed = passed && levelPassed;
        }

        (passed ? std::cout : std::cerr) << std::format("[{}] {} levels {}: worst level {}, relative RMS error {:.2e}, {} mismatches{}\n",
            data.Name, data.MipLevels, schedule, worstLevel, worst.RelativeRms, worst.Mismatches, worst.Finite ? "" : ", non-finite values");
        return failures + (passed ? 0 : 1);
    }

    // Copies every level of every layer to the readback, then makes the copies visible to the host
    void RecordLevelCopies(rhi::CommandBuffer& command_buffer, rhi::ImageHandle image, rhi::ImageLayout layout, rhi::BufferHandle readback,
                           const TestCase& test, const CaseData& data)
    {
        for (uint32_t level = 0u; level < data.MipLevels; ++level)
        {
            rhi::BufferImageCopy levelRegion{};
            levelRegion.BufferOffset = data.LevelOffsets[level];
            levelRegion.MipLevel = level;
            levelRegion.LayerCount = test.Layers;
            levelRegion.Width = LevelSize(test.Width, level);
            levelRegion.Height = LevelSize(test.Height, level);
            command_buffer.CopyImageToBuffer(image, layout, readback, std::span{ &levelRegion, 1 });
        }

        const rhi::GlobalBarrier copyToHost{ rhi::PipelineStage::Copy, rhi::Access::TransferWrite, rhi::PipelineStage::Host, rhi::Access::HostRead };
        command_buffer.Barrier(rhi::DependencyInfo{ std::span{ &copyToHost, 1 }, {}, {} });
    }

    void DestroyCaseResources(ResourceContext& resources, std::initializer_list<GraphicsResource> created)
    {
        for (const GraphicsResource& resource : created)
        {
            if (resource)
            {
                (void)resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            }
        }
    }

    [[nodiscard]] int32_t RunCase(rhi::Device& device, ResourceContext& resources, const pyramid::MipGenerator& generator, const TestCase& test)
    {
        const CaseData data = MakeCaseData(test, "");
        CaseResources created = CreateCaseResources(resources, test, data);
        const GraphicsResource upload = created.Upload;
        const GraphicsResource readback = created.Readback;
        const GraphicsResource image = created.ImageFuture.State() == rhi::FutureState::Complete ? created.ImageFuture.Get() : GraphicsResource::Null();

        if (!upload || !readback || !image)
        {
            std::cerr << std::format("[{}] creating the buffers or the image failed\n", data.Name);
            DestroyCaseResources(resources, { upload, readback, image });
            return 1;
        }

        int32_t failures = 0;

        {
            std::expected<std::unique_ptr<pyramid::MipTarget>, std::string> target = generator.CreateTarget(pyramid::MipTargetCreateInfo{
                reinterpret_cast<VkImage>(image.VkHandle), data.Half ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT,
                test.Width, test.Height, data.MipLevels, test.Layers });

            if (!target.has_value())
            {
                std::cerr << std::format("[{}] CreateTarget: {}\n", data.Name, target.error());
                DestroyCaseResources(resources, { upload, readback, image });
                return 1;
            }

            const rhi::ImageHandle imageHandle{ image.VkHandle };
            const rhi::ImageSubresourceRange allLevels{ rhi::ImageAspect::Color, 0u, data.MipLevels, 0u, test.Layers };
            const std::array<const pyramid::MipTarget*, 1> targets{ target->get() };

            const auto record = [&](rhi::CommandBuffer& command_buffer)
            {
                const rhi::ImageBarrier toCopy{ imageHandle, rhi::PipelineStage::None, rhi::Access::None, rhi::PipelineStage::Copy, rhi::Access::TransferWrite,
                    rhi::ImageLayout::Undefined, rhi::ImageLayout::General, allLevels };
                command_buffer.Barrier(rhi::DependencyInfo{ {}, {}, std::span{ &toCopy, 1 } });

                rhi::BufferImageCopy region{};
                region.LayerCount = test.Layers;
                region.Width = test.Width;
                region.Height = test.Height;
                command_buffer.CopyBufferToImage(rhi::BufferHandle{ upload.VkHandle }, imageHandle, rhi::ImageLayout::General, std::span{ &region, 1 });

                const rhi::GlobalBarrier copyToPyramid{ rhi::PipelineStage::Copy, rhi::Access::TransferWrite, pyramid::MipGenerator::k_ReadStages, pyramid::MipGenerator::k_ReadAccess };
                command_buffer.Barrier(rhi::DependencyInfo{ std::span{ &copyToPyramid, 1 }, {}, {} });
                generator.Record(command_buffer, targets);

                const rhi::GlobalBarrier pyramidToCopy{ pyramid::MipGenerator::k_WriteStages, pyramid::MipGenerator::k_WriteAccess, rhi::PipelineStage::Copy, rhi::Access::TransferRead };
                command_buffer.Barrier(rhi::DependencyInfo{ std::span{ &pyramidToCopy, 1 }, {}, {} });
                RecordLevelCopies(command_buffer, imageHandle, rhi::ImageLayout::General, rhi::BufferHandle{ readback.VkHandle }, test, data);
            };

            if (!Submit(device, record))
            {
                std::cerr << std::format("[{}] the dispatches did not finish\n", data.Name);
                DestroyCaseResources(resources, { upload, readback, image });
                return 1;
            }

            const std::vector<float> levels = ReadLevels(resources, readback, data);

            if (levels.empty())
            {
                std::cerr << std::format("[{}] mapping the readback failed\n", data.Name);
                DestroyCaseResources(resources, { upload, readback, image });
                return 1;
            }

            const std::string schedule = std::format("in {} dispatches ({} fast)", (*target)->DispatchCount(), (*target)->FastDispatchCount());
            failures += CheckLevels(test, data, levels, schedule);
        }

        DestroyCaseResources(resources, { upload, readback, image });
        return failures;
    }

    // The Loom case: a graph copies level 0 in, the chain fills the rest as one Record pass (pyramid::AddMipChain),
    // and a last pass copies every level out. Loom records the barriers between the three passes from their uses, so
    // this proves that the chain's declared use and its own first barrier are enough
    constexpr loom::ResourceKey<loom::Image> k_LoomImage{ "GpuPyramid.Image" };
    constexpr loom::SequenceKey k_LoomSequence{ "GpuPyramid.Sequence" };
    constexpr loom::PassKey k_PaintPass{ "GpuPyramid.Paint" };
    constexpr loom::PassKey k_ChainPass{ "GpuPyramid.Chain" };
    constexpr loom::PassKey k_ReadPass{ "GpuPyramid.Read" };
    constexpr int32_t k_LoomPassCount = 3;
    constexpr int32_t k_FrameSlots = 2;

    // The two copy passes. Loom knows neither buffer: the test writes the upload before the graph runs, and reads the
    // readback after the graph is destroyed, which waits for its work
    struct LoomCopies
    {
        const TestCase* Test{ nullptr };
        const CaseData* Data{ nullptr };
        GraphicsResource Upload;
        GraphicsResource Readback;

        void Paint(loom::RecordContext& context)
        {
            const GraphicsResource image = context.ImageOf(k_LoomImage);
            rhi::BufferImageCopy region{};
            region.LayerCount = Test->Layers;
            region.Width = Test->Width;
            region.Height = Test->Height;
            context.CommandBuffer().CopyBufferToImage(rhi::BufferHandle{ Upload.VkHandle }, rhi::ImageHandle{ image.VkHandle },
                                                      rhi::ImageLayout::TransferDestination, std::span{ &region, 1 });
        }

        void Read(loom::RecordContext& context)
        {
            const GraphicsResource image = context.ImageOf(k_LoomImage);
            RecordLevelCopies(context.CommandBuffer(), rhi::ImageHandle{ image.VkHandle }, rhi::ImageLayout::TransferSource,
                              rhi::BufferHandle{ Readback.VkHandle }, *Test, *Data);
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

    [[nodiscard]] std::unique_ptr<loom::Graph> BuildLoomGraph(HeadlessBoot& boot, const TestCase& test, LoomCopies& copies,
                                                              pyramid::LoomMipChain& chain, loom::CollectingSink& sink)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        loom::GraphBuilder builder{ "GpuPyramid.Graph", "GpuPyramid.Shaders" };
        const lodestone::TextureFormat format = test.Format == TexelFormat::Rgba16f ? lodestone::TextureFormat::RGBA16Float :
                                                                                      lodestone::TextureFormat::RGBA32Float;
        const loom::ImageExpectation expectation = loom::ImageExpectation::AnyExtent(format, static_cast<int32_t>(test.Layers));
        builder.Import(loom::ImportDeclaration{ .Key = k_LoomImage, .Expectation = expectation });

        const auto paint = [&copies](loom::RecordBuilder& pass)
        {
            pass.Uses(k_LoomImage, loom::ResourceAccess::Write, loom::ImageUse::TransferDestination);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<LoomCopies, &LoomCopies::Paint>(&copies));
        };

        const auto read = [&copies](loom::RecordBuilder& pass)
        {
            pass.Uses(k_LoomImage, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<LoomCopies, &LoomCopies::Read>(&copies));
        };

        const auto sequence = [&paint, &read, &chain](loom::SequenceBuilder& passes)
        {
            passes.AddRecord(k_PaintPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, paint);
            pyramid::AddMipChain(passes, k_ChainPass, loom::RunPolicy::EveryFrame, chain);
            passes.AddRecord(k_ReadPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, read);
        };

        builder.AddSequence(k_LoomSequence, sequence);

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

    // Ticks until a submitted frame ran all three passes. False on a timeout or a failed Tick
    [[nodiscard]] bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const ConsumerTimelineValue pending{ graph.Timeline(), graph.PendingValue() };
            resources.Tick(std::span{ &pending, 1u });

            const loom::TickResult result = graph.Tick(std::chrono::duration<double>{ 1.0 / 60.0 });

            if (result.Status == loom::TickStatus::Submitted && result.Ran == k_LoomPassCount)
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

    [[nodiscard]] int32_t RunLoomCase(HeadlessBoot& boot, const pyramid::MipGenerator& generator, const TestCase& test)
    {
        ResourceContext& resources = boot.Gpu.Resources();
        const CaseData data = MakeCaseData(test, "Loom ");
        CaseResources created = CreateCaseResources(resources, test, data);

        if (!created.Upload || !created.Readback || created.ImageFuture.State() != rhi::FutureState::Complete)
        {
            std::cerr << std::format("[{}] creating the buffers or the image failed\n", data.Name);
            DestroyCaseResources(resources, { created.Upload, created.Readback });
            return 1;
        }

        int32_t failures = 0;
        GraphicsResource image = GraphicsResource::Null();
        LoomCopies copies{ .Test = &test, .Data = &data, .Upload = created.Upload, .Readback = created.Readback };
        std::string chainError;
        uint32_t chainTargets = 0u;

        // The chain outlives the graph, and its views go before the image
        {
            pyramid::LoomMipChain chain{ generator, k_LoomImage };
            loom::CollectingSink sink;
            std::unique_ptr<loom::Graph> graph = BuildLoomGraph(boot, test, copies, chain, sink);

            if (!graph)
            {
                DestroyCaseResources(resources, { created.Upload, created.Readback, created.ImageFuture.Get() });
                return 1;
            }

            // a new image has no contents: Discard gives the graph's first barrier an Undefined layout
            graph->Supply(k_LoomImage, std::move(created.ImageFuture), ImageUsageBits::Discard);

            while (!graph->Ready())
            {
                std::this_thread::yield();
            }

            failures += TickUntilAllRan(*graph, resources) ? 0 : 1;
            image = graph->ImageOf(k_LoomImage);

            // the graph waits for its work; the test owns the image and both buffers
            graph.reset();

            if (sink.ErrorCount() != 0)
            {
                PrintDiagnostics(sink);
                ++failures;
            }

            chainError = chain.Error();
            chainTargets = chain.TargetCount();
        }

        if (!chainError.empty())
        {
            std::cerr << std::format("[{}] the chain recorded nothing: {}\n", data.Name, chainError);
            ++failures;
        }

        if (failures == 0)
        {
            const std::vector<float> levels = ReadLevels(resources, created.Readback, data);

            if (levels.empty())
            {
                std::cerr << std::format("[{}] mapping the readback failed\n", data.Name);
                ++failures;
            }
            else
            {
                failures += CheckLevels(test, data, levels, std::format("through Loom, {} target(s)", chainTargets));
            }
        }

        DestroyCaseResources(resources, { created.Upload, created.Readback, image });
        return failures;
    }
}

namespace
{
    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = GPU_PYRAMID_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };
}

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "GpuPyramidTest",
    };
    const std::span<const bootstrap::Need> appNeeds = bootstrap::ShaderObjectNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, appNeeds, config))
    {
        return 1;
    }

    // the content stage found the bundle, so the library opens that same file
    const std::filesystem::path& bundlePath = boot.Content.Bundles().front().Path;
    rhi::ShaderLibraryResult<std::unique_ptr<rhi::ShaderLibrary>> library = rhi::ShaderLibrary::Open(bundlePath, rhi::k_SpirvProfileName);

    if (!library.has_value())
    {
        std::cerr << std::format("Failed to open {}: {}\n", bundlePath.string(), rhi::ToString(library.error()));
        return 1;
    }

    // power-of-two sizes take the fast pipeline (six levels, then the rest), odd and non-square ones the general
    // pipeline only. 1024 takes six levels and then four; 128 ends with a general dispatch for its 2x2 level
    using enum TexelFormat;
    const std::array k_Cases
    {
        TestCase{ 256u, 256u, 4u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 1024u, 1024u, 1u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 128u, 128u, 2u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 512u, 128u, 1u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 127u, 127u, 1u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 255u, 97u, 3u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 200u, 3u, 1u, pyramid::Reduction::Average, false, Rgba32f },
        TestCase{ 256u, 256u, 2u, pyramid::Reduction::Average, true, Rgba32f },
        TestCase{ 255u, 97u, 1u, pyramid::Reduction::Average, true, Rgba32f },
        TestCase{ 256u, 256u, 2u, pyramid::Reduction::Max, false, Rgba32f },
        TestCase{ 255u, 97u, 2u, pyramid::Reduction::Max, false, Rgba32f },
        TestCase{ 512u, 512u, 1u, pyramid::Reduction::Min, false, Rgba32f },
        TestCase{ 127u, 33u, 1u, pyramid::Reduction::Min, false, Rgba32f },
        // the ocean's textures: 4 cascades of rgba16f
        TestCase{ 256u, 256u, 4u, pyramid::Reduction::Average, false, Rgba16f },
        TestCase{ 255u, 97u, 2u, pyramid::Reduction::Average, false, Rgba16f },
        TestCase{ 256u, 256u, 1u, pyramid::Reduction::Max, false, Rgba16f },
    };

    int32_t failures = 0;

    {
        ResourceContext& resources = boot.Gpu.Resources();

        rhi::Device& device = *boot.Device.Rhi().GetDevice();

        for (const TestCase& test : k_Cases)
        {
            std::expected<std::unique_ptr<pyramid::MipGenerator>, std::string> generator =
                pyramid::MipGenerator::Create(device, **library, pyramid::MipGeneratorCreateInfo{ test.Reduce, test.SharedF16 });

            if (!generator.has_value())
            {
                std::cerr << std::format("MipGenerator::Create ({}): {}\n", ReductionName(test.Reduce), generator.error());
                ++failures;
                continue;
            }

            if (!(*generator)->HasFastPipeline())
            {
                std::cout << "This device can't run the fast pipeline (full subgroups of 32 with shuffles): general pipeline only\n";
            }

            failures += RunCase(device, resources, **generator, test);
        }

        // the same chain as one Loom Record pass: the ocean's shape, then an odd size that the min/max check is exact on
        const std::array k_LoomCases
        {
            TestCase{ 256u, 256u, 4u, pyramid::Reduction::Average, false, Rgba16f },
            TestCase{ 255u, 97u, 2u, pyramid::Reduction::Max, false, Rgba32f },
        };

        for (const TestCase& test : k_LoomCases)
        {
            std::expected<std::unique_ptr<pyramid::MipGenerator>, std::string> generator =
                pyramid::MipGenerator::Create(device, **library, pyramid::MipGeneratorCreateInfo{ test.Reduce, test.SharedF16 });

            if (!generator.has_value())
            {
                std::cerr << std::format("MipGenerator::Create ({}): {}\n", ReductionName(test.Reduce), generator.error());
                ++failures;
                continue;
            }

            failures += RunLoomCase(boot, **generator, test);
        }
    }

    if (failures != 0)
    {
        std::cerr << std::format("GpuPyramidTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "GpuPyramidTest: every level matches the CPU reference\n";
    return 0;
}
