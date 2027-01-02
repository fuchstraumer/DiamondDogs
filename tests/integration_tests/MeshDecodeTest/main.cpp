#include "CommandBuffer.hpp"
#include "CommandPool.hpp"
#include "Device.hpp"
#include "DeviceConfig.hpp"
#include "Fence.hpp"
#include "HeadlessBoot.hpp"
#include "LoadedBundle.hpp"
#include "ManifestDescriptors.hpp"
#include "ModuleDescriptor.hpp"
#include "Queue.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiAssert.hpp"
#include "RhiFlags.hpp"
#include "RhiHandle.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiResult.hpp"
#include "RhiSystem.hpp"
#include "RhiTypes.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.hpp"
#include "ShaderManifestIndex.hpp"
#include "ShaderProgram.hpp"
#include "SpineNeeds.hpp"
#include "VariantKey.hpp"
#include "math/MathStorage.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace
{
    constexpr uint64_t k_TimeoutNs = 10'000'000'000ull;
    constexpr std::string_view k_ModuleName{ "MeshDecodeKernels" };
    constexpr std::array<std::string_view, 1> k_EntryPoints{ "MeshDecodeCS" };
    constexpr double k_FloatTolerance = 1.0e-6;
    constexpr uint32_t k_MeshletOutUint4Count = 3u;
    constexpr uint32_t k_FlagFullLayout = 1u;
    constexpr uint32_t k_FlagIndex32Bit = 2u;

    struct TestCaseData
    {
        std::string Name;
        vy::cook::RuntimeMesh Mesh;
        std::vector<uint32_t> Params;
        std::vector<uint32_t> PositionsWords;
        std::vector<uint32_t> AttributesWords;
        std::vector<uint32_t> MeshletsWords;
        std::vector<uint32_t> MeshletVerticesWords;
        std::vector<uint32_t> MeshletTrianglesWords;
        std::vector<uint32_t> ExpectedMeshletVertices;
        bool FullLayout{ false };
        bool Index32Bit{ false };
        uint32_t VertexCount{ 0u };
        uint32_t MeshletCount{ 0u };
        uint32_t MeshletVertexCount{ 0u };
        uint32_t MeshletTriangleCount{ 0u };
    };

    struct CaseBuffers
    {
        std::array<rhi::ResourceFuture<GraphicsResource>, 6> InputReplies;
        std::array<GraphicsResource, 6> Inputs;
        std::array<GraphicsResource, 7> Outputs;
        std::array<uint64_t, 7> OutputBytes{};
        GraphicsResource Readback;
        uint64_t TotalReadbackBytes{ 0u };
    };

    [[nodiscard]] uint32_t FloatBits(float value) noexcept;
    [[nodiscard]] float BitsToFloat(uint32_t bits) noexcept;
    [[nodiscard]] std::vector<uint32_t> BytesToUintWords(std::span<const std::byte> bytes);
    [[nodiscard]] vy::cook::CookedMesh BuildSyntheticCookedMesh(bool force_full_layout);
    [[nodiscard]] std::optional<TestCaseData> BuildPackedCase(std::string_view name, bool force_full_layout);
    [[nodiscard]] std::optional<TestCaseData> BuildMeshletVertex32Case();
    [[nodiscard]] bool WaitUntilResourceIsKnown(const rhi::ResourceFuture<GraphicsResource>& future) noexcept;
    [[nodiscard]] std::optional<CaseBuffers> CreateCaseBuffers(ResourceContext& resources,
                                                               const TestCaseData& test_case);
    void DestroyCaseBuffers(ResourceContext& resources, const CaseBuffers& buffers);
    [[nodiscard]] bool RecordAndSubmit(rhi::Device& device,
                                       const rhi::ManifestProgram& program,
                                       VkDescriptorSet descriptor_set,
                                       const CaseBuffers& buffers,
                                       uint32_t dispatch_count);
    [[nodiscard]] int32_t CompareCaseOutputs(const TestCaseData& test_case,
                                             const CaseBuffers& buffers,
                                             std::span<const std::byte> readback_bytes);
    [[nodiscard]] int32_t RunCase(rhi::Device& device,
                                  ResourceContext& resources,
                                  const lodestone::ManifestIndex& index,
                                  const lodestone::VariantKey& variant,
                                  const rhi::ManifestProgram& program,
                                  const TestCaseData& test_case);
    [[nodiscard]] int32_t RunAll(rhi::RhiSystem& rhi_system,
                                 ResourceContext& resources,
                                 const rhi::ShaderLibrary& library);

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = MESH_DECODE_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };
} // namespace

int main(int argc, char* argv[])
{
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "MeshDecodeTest",
    };
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot,
                           std::span{ argv, static_cast<size_t>(argc) },
                           k_Bundles,
                           bootstrap::ShaderObjectNeeds(),
                           config))
    {
        return 1;
    }

    const std::filesystem::path& bundlePath = boot.Content.Bundles().front().Path;
    rhi::ShaderLibraryResult<std::unique_ptr<rhi::ShaderLibrary>> library =
        rhi::ShaderLibrary::Open(bundlePath, rhi::k_SpirvProfileName);

    if (!library.has_value())
    {
        std::cerr << std::format("Failed to open {}: {}\n",
                                 bundlePath.string(),
                                 rhi::ToString(library.error()));
        return 1;
    }

    int32_t failures = 0;

    {
        ResourceContext& resources = boot.Gpu.Resources();
        failures = RunAll(boot.Device.Rhi(), resources, **library);
    }

    if (failures != 0)
    {
        std::cerr << std::format("MeshDecodeTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "MeshDecodeTest: all DDMR v1 GPU decode parity checks passed\n";
    return 0;
}

namespace
{
    uint32_t FloatBits(float value) noexcept
    {
        uint32_t bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        return bits;
    }

    float BitsToFloat(uint32_t bits) noexcept
    {
        float value = 0.0f;
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }

    std::vector<uint32_t> BytesToUintWords(std::span<const std::byte> bytes)
    {
        const size_t wordCount = (bytes.size() + sizeof(uint32_t) - 1u) / sizeof(uint32_t);
        std::vector<uint32_t> words(std::max<size_t>(1u, wordCount), 0u);

        if (!bytes.empty())
        {
            std::memcpy(words.data(), bytes.data(), bytes.size());
        }

        return words;
    }

    vy::cook::CookedMesh BuildSyntheticCookedMesh(bool force_full_layout)
    {
        // Explicit normals covering z = 0 equator, both poles (0, 0, +/-1), near-equator +/-z,
        // and both tangent handedness signs.
        const std::array<math::Float3, 12> normals
        {
            math::Float3{ 0.0f, 0.0f, 1.0f },
            math::Float3{ 0.0f, 0.0f, -1.0f },
            math::Float3{ 1.0f, 0.0f, 0.0f },
            math::Float3{ -1.0f, 0.0f, 0.0f },
            math::Float3{ 0.0f, 1.0f, 0.0f },
            math::Float3{ 0.0f, -1.0f, 0.0f },
            math::Float3{ 0.8660254f, 0.5f, 0.0f },
            math::Float3{ -0.70710677f, 0.70710677f, 0.0f },
            math::Float3{ 0.6f, 0.8f, 0.0001f },
            math::Float3{ -0.6f, -0.8f, -0.0001f },
            math::Float3{ std::numbers::inv_sqrt3_v<float>, std::numbers::inv_sqrt3_v<float>, std::numbers::inv_sqrt3_v<float> },
            math::Float3{ -std::numbers::inv_sqrt3_v<float>, std::numbers::inv_sqrt3_v<float>, -std::numbers::inv_sqrt3_v<float> },
        };

        const std::array<math::Float4, 12> tangents
        {
            math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
            math::Float4{ 0.0f, 1.0f, 0.0f, -1.0f },
            math::Float4{ 0.0f, 1.0f, 0.0f, 1.0f },
            math::Float4{ 0.0f, -1.0f, 0.0f, -1.0f },
            math::Float4{ -1.0f, 0.0f, 0.0f, 1.0f },
            math::Float4{ 1.0f, 0.0f, 0.0f, -1.0f },
            math::Float4{ -0.5f, 0.8660254f, 0.0f, 1.0f },
            math::Float4{ 0.70710677f, 0.70710677f, 0.0f, -1.0f },
            math::Float4{ -0.8f, 0.6f, 0.0f, 1.0f },
            math::Float4{ 0.0f, 0.0f, 1.0f, -1.0f },
            math::Float4{ 0.70710677f, -0.70710677f, 0.0f, 1.0f },
            math::Float4{ 0.70710677f, 0.70710677f, 0.0f, -1.0f },
        };

        vy::cook::CookedMesh cooked{};
        cooked.Vertices.reserve(normals.size());

        math::Float3 minPos{ 1.0e9f, 1.0e9f, 1.0e9f };
        math::Float3 maxPos{ -1.0e9f, -1.0e9f, -1.0e9f };

        for (size_t i = 0u; i < normals.size(); ++i)
        {
            const float fi = static_cast<float>(i);
            const math::Float3 pos
            {
                (fi * 0.25f) - 1.5f,
                std::sin(fi * 0.7f) * 1.25f,
                std::cos(fi * 0.5f) * 0.75f,
            };
            minPos.x = std::min(minPos.x, pos.x);
            minPos.y = std::min(minPos.y, pos.y);
            minPos.z = std::min(minPos.z, pos.z);
            maxPos.x = std::max(maxPos.x, pos.x);
            maxPos.y = std::max(maxPos.y, pos.y);
            maxPos.z = std::max(maxPos.z, pos.z);

            // UV extent > 8.0 triggers FullVertexLayout in PackRuntimeMesh.
            const float uvScale = force_full_layout ? 10.0f : 2.5f;
            const math::Float2 uv
            {
                ((fi / 11.0f) * uvScale) - (force_full_layout ? 4.0f : 0.75f),
                (((fi * 3.0f) - (std::floor((fi * 3.0f) / 11.0f) * 11.0f)) / 11.0f) * uvScale,
            };

            vy::cook::CanonicalVertex vertex{};
            vertex.Position = pos;
            vertex.Normal = normals[i];
            vertex.Tangent = tangents[i];
            vertex.Uv0 = uv;
            cooked.Vertices.push_back(vertex);
        }

        cooked.Indices =
        {
            0u, 1u, 2u,
            2u, 1u, 3u,
            3u, 4u, 5u,
            5u, 4u, 6u,
            6u, 7u, 8u,
            8u, 7u, 9u,
            9u, 10u, 11u,
        };

        cooked.MeshletVertices =
        {
            0u, 1u, 2u, 3u, 4u, 5u,
            6u, 7u, 8u, 9u, 10u, 11u,
        };

        cooked.MeshletTriangles =
        {
            0u, 1u, 2u,
            2u, 1u, 3u,
            3u, 4u, 5u,
            0u, 1u, 2u,
            2u, 1u, 3u,
            3u, 4u, 5u,
        };

        cooked.Meshlets =
        {
            vy::cook::CookedMeshlet
            {
                .VertexOffset = 0,
                .TriangleOffset = 0,
                .VertexCount = 6,
                .TriangleCount = 3,
            },
            vy::cook::CookedMeshlet
            {
                .VertexOffset = 6,
                .TriangleOffset = 9,
                .VertexCount = 6,
                .TriangleCount = 3,
            },
        };

        cooked.Bounds = vy::cook::CanonicalBounds{ .Min = minPos, .Max = maxPos };

        vy::cook::CookedMeshPart part{};
        part.NodeName = "parity_part";
        part.MaterialSlotName = "default";
        part.MaterialSlotIndex = 0;
        part.VertexOffset = 0;
        part.VertexCount = static_cast<int32_t>(cooked.Vertices.size());
        part.Bounds = cooked.Bounds;
        part.Lods.push_back(vy::cook::CookedLod
                            {
                                .IndexOffset = 0,
                                .IndexCount = static_cast<int32_t>(cooked.Indices.size()),
                                .SimplificationError = 0.0f,
                                .MeshletOffset = 0,
                                .MeshletCount = static_cast<int32_t>(cooked.Meshlets.size()),
                            });
        cooked.Parts.push_back(part);

        return cooked;
    }

    std::optional<TestCaseData> BuildPackedCase(std::string_view name, bool force_full_layout)
    {
        const vy::cook::CookedMesh cooked = BuildSyntheticCookedMesh(force_full_layout);
        const vy::cook::RuntimeMeshPackOptions options
        {
            .DrawPath = vy::cook::MeshDrawPath::Both,
            .MaxPositionStep = vy::cook::k_DefaultMaxPositionStep,
            .StepOverride = 0.0f,
        };

        std::expected<vy::cook::RuntimeMeshPackResult, vy::cook::RuntimeMeshError> packed =
            vy::cook::PackRuntimeMesh(cooked, options);

        if (!packed.has_value())
        {
            std::cerr << std::format("[FAIL] {}: PackRuntimeMesh failed ({})\n",
                                     name,
                                     vy::cook::ToString(packed.error()));
            return std::nullopt;
        }

        std::expected<vy::cook::RuntimeMesh, vy::cook::RuntimeMeshError> readBack =
            vy::cook::ReadRuntimeMesh(packed->Bytes);

        if (!readBack.has_value())
        {
            std::cerr << std::format("[FAIL] {}: ReadRuntimeMesh failed ({})\n",
                                     name,
                                     vy::cook::ToString(readBack.error()));
            return std::nullopt;
        }

        const vy::cook::RuntimeMesh& mesh = *readBack;
        const bool isFull =
            (mesh.Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;

        if (isFull != force_full_layout)
        {
            std::cerr << std::format("[FAIL] {}: expected FullVertexLayout={}, got {}\n",
                                     name,
                                     force_full_layout,
                                     isFull);
            return std::nullopt;
        }

        const vy::cook::RuntimePartRecord& part = mesh.Parts[0];
        const bool index32 =
            (part.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

        TestCaseData data{};
        data.Name = std::string{ name };
        data.Mesh = mesh;
        data.FullLayout = isFull;
        data.Index32Bit = index32;
        data.VertexCount = part.VertexCount;
        data.MeshletCount = static_cast<uint32_t>(mesh.Meshlets.size());
        data.MeshletVertexCount = index32
                                      ? static_cast<uint32_t>(mesh.MeshletVertices32.size())
                                      : static_cast<uint32_t>(mesh.MeshletVertices16.size());
        data.MeshletTriangleCount = static_cast<uint32_t>(mesh.MeshletTriangles.size());

        const uint32_t flags =
            (data.FullLayout ? k_FlagFullLayout : 0u) | (data.Index32Bit ? k_FlagIndex32Bit : 0u);
        data.Params =
        {
            FloatBits(mesh.Header.Origin[0]),
            FloatBits(mesh.Header.Origin[1]),
            FloatBits(mesh.Header.Origin[2]),
            FloatBits(mesh.Header.Step),
            FloatBits(part.UvOrigin[0]),
            FloatBits(part.UvOrigin[1]),
            FloatBits(part.UvExtent[0]),
            FloatBits(part.UvExtent[1]),
            flags,
            data.VertexCount,
            data.MeshletCount,
            data.MeshletVertexCount,
            data.MeshletTriangleCount,
        };

        if (isFull)
        {
            data.PositionsWords = BytesToUintWords(std::as_bytes(std::span{ mesh.FullPositions }));
            data.AttributesWords = BytesToUintWords(std::as_bytes(std::span{ mesh.FullAttributes }));
        }
        else
        {
            data.PositionsWords = BytesToUintWords(std::as_bytes(std::span{ mesh.QuantizedPositions }));
            data.AttributesWords = BytesToUintWords(std::as_bytes(std::span{ mesh.QuantizedAttributes }));
        }

        data.MeshletsWords = BytesToUintWords(std::as_bytes(std::span{ mesh.Meshlets }));

        if (index32)
        {
            data.MeshletVerticesWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices32 }));
            data.ExpectedMeshletVertices = mesh.MeshletVertices32;
        }
        else
        {
            data.MeshletVerticesWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices16 }));
            data.ExpectedMeshletVertices.reserve(mesh.MeshletVertices16.size());

            for (const uint16_t v : mesh.MeshletVertices16)
            {
                data.ExpectedMeshletVertices.push_back(static_cast<uint32_t>(v));
            }
        }

        data.MeshletTrianglesWords =
            BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletTriangles }));
        return data;
    }

    std::optional<TestCaseData> BuildMeshletVertex32Case()
    {
        TestCaseData data{};
        data.Name = "MeshletVertices32";
        data.FullLayout = false;
        data.Index32Bit = true;
        data.VertexCount = 0u;
        data.MeshletCount = 1u;
        data.ExpectedMeshletVertices = { 0u, 1u, 65535u, 65536u, 100000u, 0x12345678u };
        data.MeshletVertexCount = static_cast<uint32_t>(data.ExpectedMeshletVertices.size());
        data.MeshletTriangleCount = 2u;

        vy::cook::RuntimeMeshletRecord meshlet{};
        meshlet.Center[0] = -3.5f;
        meshlet.Center[1] = 2.25f;
        meshlet.Center[2] = 0.125f;
        meshlet.Radius = 7.75f;
        meshlet.ConeAxis[0] = -127;
        meshlet.ConeAxis[1] = 0;
        meshlet.ConeAxis[2] = 64;
        meshlet.ConeCutoff = -32;
        meshlet.VertexOffset = 10u;
        meshlet.FirstTriangle = 20u;
        meshlet.VertexCount = 6u;
        meshlet.TriangleCount = 2u;
        meshlet.PartIndex = 513u;

        data.Mesh.Meshlets.push_back(meshlet);
        data.Mesh.MeshletTriangles =
        {
            vy::cook::PackMeshletTriangle(0u, 3u, 5u),
            vy::cook::PackMeshletTriangle(63u, 31u, 12u),
        };

        data.Params =
        {
            0u, 0u, 0u, 0u,
            0u, 0u, 0u, 0u,
            k_FlagIndex32Bit,
            data.VertexCount,
            data.MeshletCount,
            data.MeshletVertexCount,
            data.MeshletTriangleCount,
        };
        data.PositionsWords = { 0u, 0u };
        data.AttributesWords = { 0u, 0u, 0u };
        data.MeshletsWords = BytesToUintWords(std::as_bytes(std::span{ data.Mesh.Meshlets }));
        data.MeshletVerticesWords = data.ExpectedMeshletVertices;
        data.MeshletTrianglesWords = data.Mesh.MeshletTriangles;
        return data;
    }

    bool WaitUntilResourceIsKnown(const rhi::ResourceFuture<GraphicsResource>& future) noexcept
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (std::chrono::steady_clock::now() < deadline)
        {
            const rhi::FutureState status = future.State();

            if (status == rhi::FutureState::Created || status == rhi::FutureState::Complete)
            {
                return true;
            }

            if (status == rhi::FutureState::Failed)
            {
                return false;
            }

            std::this_thread::yield();
        }

        return false;
    }

    std::optional<CaseBuffers> CreateCaseBuffers(ResourceContext& resources,
                                                 const TestCaseData& test_case)
    {
        CaseBuffers buffers{};
        const std::array<std::span<const uint32_t>, 6> inputSpans
        {
            test_case.Params,
            test_case.PositionsWords,
            test_case.AttributesWords,
            test_case.MeshletsWords,
            test_case.MeshletVerticesWords,
            test_case.MeshletTrianglesWords,
        };

        for (size_t i = 0u; i < inputSpans.size(); ++i)
        {
            const RhiBufferResourceData upload{ std::as_bytes(inputSpans[i]), 0u };
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::GPUOnly;
            info.Usage = BufferUsageBits::ComputeShaderSRV;
            info.Size = std::max<uint64_t>(4u, inputSpans[i].size_bytes());
            buffers.InputReplies[i] = resources.CreateBuffer(info, std::span{ &upload, 1u });
        }

        const uint64_t vertCount = std::max<uint64_t>(1u, test_case.VertexCount);
        const uint64_t meshletCount = std::max<uint64_t>(1u, test_case.MeshletCount);
        const uint64_t mVertCount = std::max<uint64_t>(1u, test_case.MeshletVertexCount);
        const uint64_t mTriCount = std::max<uint64_t>(1u, test_case.MeshletTriangleCount);

        buffers.OutputBytes =
        {
            vertCount * 16u,
            vertCount * 16u,
            vertCount * 16u,
            vertCount * 8u,
            meshletCount * k_MeshletOutUint4Count * 16u,
            mVertCount * 4u,
            mTriCount * 16u,
        };

        std::array<rhi::ResourceFuture<GraphicsResource>, 7> outputReplies;
        uint64_t totalReadback = 0u;

        for (size_t i = 0u; i < buffers.OutputBytes.size(); ++i)
        {
            BufferCreateInfo info{};
            info.Domain = ResourceDomain::GPUOnly;
            info.Usage = BufferUsageBits::ComputeShaderUAV | BufferUsageBits::TransferSource;
            info.Size = buffers.OutputBytes[i];
            outputReplies[i] = resources.CreateBuffer(info, {});
            totalReadback += buffers.OutputBytes[i];
        }

        buffers.TotalReadbackBytes = totalReadback;
        BufferCreateInfo readbackInfo{};
        readbackInfo.Domain = ResourceDomain::GPUToCPU;
        readbackInfo.Usage = BufferUsageBits::TransferDestination;
        readbackInfo.Size = totalReadback;
        rhi::ResourceFuture<GraphicsResource> readbackReply = resources.CreateBuffer(readbackInfo, {});

        bool created = true;

        for (const rhi::ResourceFuture<GraphicsResource>& reply : buffers.InputReplies)
        {
            created = created && WaitUntilResourceIsKnown(reply);
        }

        for (const rhi::ResourceFuture<GraphicsResource>& reply : outputReplies)
        {
            created = created && resources.Wait(reply, k_TimeoutNs) == rhi::FutureState::Complete;
        }

        created = created && resources.Wait(readbackReply, k_TimeoutNs) == rhi::FutureState::Complete;

        if (!created)
        {
            return std::nullopt;
        }

        for (size_t i = 0u; i < buffers.Inputs.size(); ++i)
        {
            buffers.Inputs[i] = buffers.InputReplies[i].Get();
        }

        for (size_t i = 0u; i < buffers.Outputs.size(); ++i)
        {
            buffers.Outputs[i] = outputReplies[i].Get();
        }

        buffers.Readback = readbackReply.Get();
        return buffers;
    }

    void DestroyCaseBuffers(ResourceContext& resources, const CaseBuffers& buffers)
    {
        for (const GraphicsResource& resource : buffers.Inputs)
        {
            if (resource)
            {
                (void)resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            }
        }

        for (const GraphicsResource& resource : buffers.Outputs)
        {
            if (resource)
            {
                (void)resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            }
        }

        if (buffers.Readback)
        {
            (void)resources.Wait(resources.DestroyResource(buffers.Readback), k_TimeoutNs);
        }
    }

    bool RecordAndSubmit(rhi::Device& device,
                         const rhi::ManifestProgram& program,
                         VkDescriptorSet descriptor_set,
                         const CaseBuffers& buffers,
                         uint32_t dispatch_count)
    {
        rhi::CommandPool commandPool(device.Handle(),
                                     rhi::CommandPool::Type::Compute,
                                     device.GetQueueFamilyIndices().Graphics);
        RhiAssert(commandPool.AllocateCommandBuffers(1));
        rhi::CommandBuffer commandBuffer(commandPool.GetCommandBuffer(0));
        RhiAssert(commandBuffer.Begin());
        RhiAssert(commandBuffer.BindShaders(program.Program()));

        const rhi::DescriptorSetHandle descriptorSetHandle{ reinterpret_cast<uint64_t>(descriptor_set) };
        commandBuffer.BindDescriptorSets(rhi::PipelineBindPoint::Compute,
                                         program.PipelineLayout(),
                                         0,
                                         std::span{ &descriptorSetHandle, 1 });

        const uint32_t workgroupX = program.Workgroup()[0];
        const uint32_t groupCount = std::max(1u, (dispatch_count + workgroupX - 1u) / workgroupX);
        commandBuffer.Dispatch(groupCount, 1u, 1u);

        const rhi::GlobalBarrier toCopy
        {
            rhi::PipelineStage::ComputeShader,
            rhi::Access::ShaderStorageWrite,
            rhi::PipelineStage::Copy,
            rhi::Access::TransferRead,
        };
        commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &toCopy, 1 }, {}, {} });

        uint64_t dstOffset = 0u;

        for (size_t i = 0u; i < buffers.Outputs.size(); ++i)
        {
            const rhi::BufferCopy region{ 0u, dstOffset, buffers.OutputBytes[i] };
            commandBuffer.CopyBuffer(rhi::BufferHandle{ buffers.Outputs[i].VkHandle },
                                     rhi::BufferHandle{ buffers.Readback.VkHandle },
                                     std::span{ &region, 1 });
            dstOffset += buffers.OutputBytes[i];
        }

        const rhi::GlobalBarrier toHost
        {
            rhi::PipelineStage::Copy,
            rhi::Access::TransferWrite,
            rhi::PipelineStage::Host,
            rhi::Access::HostRead,
        };
        commandBuffer.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1 }, {}, {} });
        RhiAssert(commandBuffer.End());

        std::vector<rhi::SemaphoreSubmitInfo> uploadWaits;
        uploadWaits.reserve(buffers.InputReplies.size());

        for (const rhi::ResourceFuture<GraphicsResource>& reply : buffers.InputReplies)
        {
            uploadWaits.push_back(rhi::SemaphoreSubmitInfo
            {
                reply.Completion().Semaphore,
                reply.Completion().Value,
                rhi::PipelineStage::ComputeShader,
            });
        }

        const rhi::CommandBufferHandle commandBufferHandle = commandBuffer.Handle();
        rhi::Fence fence(device.Handle());
        RhiAssert(rhi::QueueSubmit(device.GetGeneralQueue(),
                                   rhi::SubmitInfo{ uploadWaits,
                                                    std::span{ &commandBufferHandle, 1 },
                                                    {} },
                                   fence.Handle()));
        return fence.Wait();
    }

    int32_t CompareCaseOutputs(const TestCaseData& test_case,
                               const CaseBuffers& buffers,
                               std::span<const std::byte> readback_bytes)
    {
        std::array<size_t, 7> offsets{};
        size_t cursor = 0u;

        for (size_t i = 0u; i < buffers.OutputBytes.size(); ++i)
        {
            offsets[i] = cursor;
            cursor += static_cast<size_t>(buffers.OutputBytes[i]);
        }

        double maxPosErr = 0.0;
        double maxNormalErr = 0.0;
        double maxTangentErr = 0.0;
        double maxHandednessErr = 0.0;
        double maxUvErr = 0.0;
        int32_t failures = 0;

        for (uint32_t v = 0u; v < test_case.VertexCount; ++v)
        {
            const vy::cook::RuntimePartRecord& part = test_case.Mesh.Parts[0];
            const math::Float3 cpuPos = vy::cook::DecodeRuntimePosition(test_case.Mesh, static_cast<int32_t>(v));
            const math::Float2 cpuUv = vy::cook::DecodeRuntimeUv(test_case.Mesh, part, static_cast<int32_t>(v));

            int16_t normalOct[2]{ 0, 0 };
            uint16_t packedTangent = 0u;

            if (test_case.FullLayout)
            {
                const vy::cook::RuntimeFullAttributes& attr = test_case.Mesh.FullAttributes[v];
                normalOct[0] = attr.NormalOct[0];
                normalOct[1] = attr.NormalOct[1];
                packedTangent = attr.Tangent;
            }
            else
            {
                const vy::cook::RuntimeQuantizedAttributes& attr = test_case.Mesh.QuantizedAttributes[v];
                normalOct[0] = attr.NormalOct[0];
                normalOct[1] = attr.NormalOct[1];
                packedTangent = attr.Tangent;
            }

            const math::Float3 cpuNormal = vy::cook::DecodeOctahedralNormal(normalOct);
            const math::Float4 cpuTangent = vy::cook::DecodeTangentFrame(packedTangent, normalOct);

            float gpuPos[4]{};
            float gpuNormal[4]{};
            float gpuTangent[4]{};
            float gpuUv[2]{};
            const size_t vIndex = static_cast<size_t>(v);
            std::memcpy(gpuPos, readback_bytes.data() + offsets[0] + (vIndex * 16u), sizeof(gpuPos));
            std::memcpy(gpuNormal, readback_bytes.data() + offsets[1] + (vIndex * 16u), sizeof(gpuNormal));
            std::memcpy(gpuTangent, readback_bytes.data() + offsets[2] + (vIndex * 16u), sizeof(gpuTangent));
            std::memcpy(gpuUv, readback_bytes.data() + offsets[3] + (vIndex * 8u), sizeof(gpuUv));

            maxPosErr = std::max({ maxPosErr,
                                   std::abs(static_cast<double>(gpuPos[0]) - static_cast<double>(cpuPos.x)),
                                   std::abs(static_cast<double>(gpuPos[1]) - static_cast<double>(cpuPos.y)),
                                   std::abs(static_cast<double>(gpuPos[2]) - static_cast<double>(cpuPos.z)) });
            maxNormalErr = std::max({ maxNormalErr,
                                      std::abs(static_cast<double>(gpuNormal[0]) - static_cast<double>(cpuNormal.x)),
                                      std::abs(static_cast<double>(gpuNormal[1]) - static_cast<double>(cpuNormal.y)),
                                      std::abs(static_cast<double>(gpuNormal[2]) - static_cast<double>(cpuNormal.z)) });
            maxTangentErr = std::max({ maxTangentErr,
                                       std::abs(static_cast<double>(gpuTangent[0]) - static_cast<double>(cpuTangent.x)),
                                       std::abs(static_cast<double>(gpuTangent[1]) - static_cast<double>(cpuTangent.y)),
                                       std::abs(static_cast<double>(gpuTangent[2]) - static_cast<double>(cpuTangent.z)) });
            maxHandednessErr = std::max(maxHandednessErr,
                                        std::abs(static_cast<double>(gpuTangent[3]) - static_cast<double>(cpuTangent.w)));
            maxUvErr = std::max({ maxUvErr,
                                  std::abs(static_cast<double>(gpuUv[0]) - static_cast<double>(cpuUv.x)),
                                  std::abs(static_cast<double>(gpuUv[1]) - static_cast<double>(cpuUv.y)) });
        }

        if (maxPosErr > k_FloatTolerance ||
            maxNormalErr > k_FloatTolerance ||
            maxTangentErr > k_FloatTolerance ||
            maxHandednessErr != 0.0 ||
            maxUvErr > k_FloatTolerance)
        {
            std::cerr << std::format(
                "[FAIL] {} vertex mismatch: pos={:.3e} norm={:.3e} tan={:.3e} hand={:.3e} uv={:.3e}\n",
                test_case.Name,
                maxPosErr,
                maxNormalErr,
                maxTangentErr,
                maxHandednessErr,
                maxUvErr);
            ++failures;
        }

        for (uint32_t m = 0u; m < test_case.MeshletCount; ++m)
        {
            const vy::cook::RuntimeMeshletRecord& cpu = test_case.Mesh.Meshlets[m];
            std::array<uint32_t, 12> gpu{};
            std::memcpy(gpu.data(),
                        readback_bytes.data() + offsets[4] + (static_cast<size_t>(m) * k_MeshletOutUint4Count * 16u),
                        sizeof(gpu));

            const uint32_t expectedCounts =
                static_cast<uint32_t>(cpu.VertexCount) |
                (static_cast<uint32_t>(cpu.TriangleCount) << 8u) |
                (static_cast<uint32_t>(cpu.PartIndex) << 16u);
            const bool match =
                BitsToFloat(gpu[0]) == cpu.Center[0] &&
                BitsToFloat(gpu[1]) == cpu.Center[1] &&
                BitsToFloat(gpu[2]) == cpu.Center[2] &&
                BitsToFloat(gpu[3]) == cpu.Radius &&
                gpu[4] == static_cast<uint32_t>(static_cast<int32_t>(cpu.ConeAxis[0])) &&
                gpu[5] == static_cast<uint32_t>(static_cast<int32_t>(cpu.ConeAxis[1])) &&
                gpu[6] == static_cast<uint32_t>(static_cast<int32_t>(cpu.ConeAxis[2])) &&
                gpu[7] == static_cast<uint32_t>(static_cast<int32_t>(cpu.ConeCutoff)) &&
                gpu[8] == cpu.VertexOffset &&
                gpu[9] == cpu.FirstTriangle &&
                gpu[10] == expectedCounts;

            if (!match)
            {
                std::cerr << std::format("[FAIL] {} meshlet {} mismatch\n", test_case.Name, m);
                ++failures;
            }
        }

        for (uint32_t i = 0u; i < test_case.MeshletVertexCount; ++i)
        {
            uint32_t gpuVert = 0u;
            std::memcpy(&gpuVert, readback_bytes.data() + offsets[5] + (static_cast<size_t>(i) * 4u), sizeof(gpuVert));

            if (gpuVert != test_case.ExpectedMeshletVertices[i])
            {
                std::cerr << std::format("[FAIL] {} meshlet vertex {} mismatch: gpu={} cpu={}\n",
                                         test_case.Name,
                                         i,
                                         gpuVert,
                                         test_case.ExpectedMeshletVertices[i]);
                ++failures;
            }
        }

        for (uint32_t t = 0u; t < test_case.MeshletTriangleCount; ++t)
        {
            std::array<uint32_t, 4> gpuTri{};
            std::memcpy(gpuTri.data(), readback_bytes.data() + offsets[6] + (static_cast<size_t>(t) * 16u), sizeof(gpuTri));

            uint32_t v0 = 0u;
            uint32_t v1 = 0u;
            uint32_t v2 = 0u;
            vy::cook::UnpackMeshletTriangle(test_case.Mesh.MeshletTriangles[t], v0, v1, v2);

            if (gpuTri[0] != v0 || gpuTri[1] != v1 || gpuTri[2] != v2)
            {
                std::cerr << std::format("[FAIL] {} meshlet tri {} mismatch: gpu=({},{},{}) cpu=({},{},{})\n",
                                         test_case.Name,
                                         t,
                                         gpuTri[0],
                                         gpuTri[1],
                                         gpuTri[2],
                                         v0,
                                         v1,
                                         v2);
                ++failures;
            }
        }

        if (failures == 0)
        {
            std::cout << std::format(
                "[pass] {}: verts={} meshlets={} mVerts={} mTris={} | maxErr pos={:.3e} norm={:.3e} tan={:.3e} uv={:.3e}\n",
                test_case.Name,
                test_case.VertexCount,
                test_case.MeshletCount,
                test_case.MeshletVertexCount,
                test_case.MeshletTriangleCount,
                maxPosErr,
                maxNormalErr,
                maxTangentErr,
                maxUvErr);
        }

        return failures;
    }

    int32_t RunCase(rhi::Device& device,
                    ResourceContext& resources,
                    const lodestone::ManifestIndex& index,
                    const lodestone::VariantKey& variant,
                    const rhi::ManifestProgram& program,
                    const TestCaseData& test_case)
    {
        std::optional<CaseBuffers> buffers = CreateCaseBuffers(resources, test_case);

        if (!buffers.has_value())
        {
            std::cerr << std::format("[FAIL] {}: ResourceContext failed to create buffers\n", test_case.Name);
            return 1;
        }

        const VkDevice vkDevice = device.Handle().As<VkDevice>();
        const VkDescriptorPoolSize poolSize{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 13u };
        const VkDescriptorPoolCreateInfo poolInfo
        {
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
            nullptr,
            0,
            1,
            1,
            &poolSize,
        };
        VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkCreateDescriptorPool(vkDevice, &poolInfo, nullptr, &descriptorPool)));

        std::span<const rhi::DescriptorSetLayoutHandle> setLayouts = program.SetLayouts();
        const VkDescriptorSetLayout setLayout = setLayouts[0].As<VkDescriptorSetLayout>();
        const VkDescriptorSetAllocateInfo setInfo
        {
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
            nullptr,
            descriptorPool,
            1,
            &setLayout,
        };
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
        RhiAssert(rhi::Result(vkAllocateDescriptorSets(vkDevice, &setInfo, &descriptorSet)));

        BoundResources bound;
        bound.emplace("Params", BoundResource{ buffers->Inputs[0] });
        bound.emplace("Positions", BoundResource{ buffers->Inputs[1] });
        bound.emplace("Attributes", BoundResource{ buffers->Inputs[2] });
        bound.emplace("Meshlets", BoundResource{ buffers->Inputs[3] });
        bound.emplace("MeshletVertices", BoundResource{ buffers->Inputs[4] });
        bound.emplace("MeshletTriangles", BoundResource{ buffers->Inputs[5] });
        bound.emplace("PositionsOut", BoundResource{ buffers->Outputs[0] });
        bound.emplace("NormalsOut", BoundResource{ buffers->Outputs[1] });
        bound.emplace("TangentsOut", BoundResource{ buffers->Outputs[2] });
        bound.emplace("UvsOut", BoundResource{ buffers->Outputs[3] });
        bound.emplace("MeshletsOut", BoundResource{ buffers->Outputs[4] });
        bound.emplace("MeshletVerticesOut", BoundResource{ buffers->Outputs[5] });
        bound.emplace("MeshletTrianglesOut", BoundResource{ buffers->Outputs[6] });

        const uint32_t dispatchCount = std::max(
            {
                test_case.VertexCount,
                test_case.MeshletCount,
                test_case.MeshletVertexCount,
                test_case.MeshletTriangleCount,
            });

        int32_t failures = 0;

        if (std::optional<std::string> error =
                WriteManifestDescriptors(vkDevice, descriptorSet, index, variant, k_EntryPoints, bound);
            error.has_value())
        {
            std::cerr << std::format("[FAIL] {}: WriteManifestDescriptors: {}\n", test_case.Name, *error);
            failures = 1;
        }
        else if (!RecordAndSubmit(device, program, descriptorSet, *buffers, dispatchCount))
        {
            std::cerr << std::format("[FAIL] {}: compute dispatch did not finish\n", test_case.Name);
            failures = 1;
        }
        else
        {
            rhi::ResourceFuture<void*> mapReply =
                resources.MapBuffer(buffers->Readback, buffers->TotalReadbackBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                std::cerr << std::format("[FAIL] {}: MapBuffer failed\n", test_case.Name);
                failures = 1;
            }
            else
            {
                const std::span<const std::byte> readbackBytes
                {
                    static_cast<const std::byte*>(mapReply.Get()),
                    static_cast<size_t>(buffers->TotalReadbackBytes),
                };
                failures = CompareCaseOutputs(test_case, *buffers, readbackBytes);

                if (resources.Wait(resources.UnmapBuffer(buffers->Readback, buffers->TotalReadbackBytes, 0u),
                                   k_TimeoutNs) != rhi::FutureState::Complete)
                {
                    std::cerr << std::format("[FAIL] {}: UnmapBuffer failed\n", test_case.Name);
                    ++failures;
                }
            }
        }

        vkDestroyDescriptorPool(vkDevice, descriptorPool, nullptr);
        DestroyCaseBuffers(resources, *buffers);
        return failures;
    }

    int32_t RunAll(rhi::RhiSystem& rhi_system,
                   ResourceContext& resources,
                   const rhi::ShaderLibrary& library)
    {
        rhi::Device& device = *rhi_system.GetDevice();
        rhi::ShaderLibraryResult<const lodestone::ManifestIndex*> index = library.ModuleIndex(k_ModuleName);

        if (!index.has_value())
        {
            std::cerr << std::format("module {} not found: {}\n",
                                     k_ModuleName,
                                     rhi::ToString(index.error()));
            return 1;
        }

        std::expected<lodestone::VariantKey, lodestone::QueryError> variant =
            (*index)->Query().SingleFor(k_EntryPoints);

        if (!variant.has_value())
        {
            std::cerr << std::format("variant query failed, code {}, axis '{}'\n",
                                     static_cast<int>(variant.error().Code),
                                     variant.error().AxisName);
            return 1;
        }

        rhi::ShaderLibraryResult<std::unique_ptr<rhi::ManifestProgram>> program =
            library.CreateProgram(device.Handle(), k_ModuleName, *variant, k_EntryPoints);

        if (!program.has_value())
        {
            std::cerr << std::format("program creation failed: {}\n", rhi::ToString(program.error()));
            return 1;
        }

        const std::optional<TestCaseData> quantizedCase = BuildPackedCase("Quantized16Bit", false);
        const std::optional<TestCaseData> fullCase = BuildPackedCase("Full16Bit", true);
        const std::optional<TestCaseData> meshlet32Case = BuildMeshletVertex32Case();

        if (!quantizedCase.has_value() || !fullCase.has_value() || !meshlet32Case.has_value())
        {
            return 1;
        }

        int32_t failures = 0;
        failures += RunCase(device, resources, **index, *variant, **program, *quantizedCase);
        failures += RunCase(device, resources, **index, *variant, **program, *fullCase);
        failures += RunCase(device, resources, **index, *variant, **program, *meshlet32Case);
        return failures;
    }
} // namespace
