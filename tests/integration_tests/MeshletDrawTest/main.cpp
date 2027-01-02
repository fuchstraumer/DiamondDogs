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
#include "PassStatements.hpp"
#include "RecordContext.hpp"
#include "ResourceContext.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "utility/Delegate.hpp"
#include "verity/cook/AssetCookRules.hpp"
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
#include <format>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_DepthSize = 128;

    constexpr uint32_t k_BinCount = 12u;
    constexpr uint32_t k_MaxDispatchX = 1024u;
    constexpr uint32_t k_MaxVisibleMeshletsLimit = 262144u;
    constexpr uint32_t k_DefaultTriangleBudget = 4'000'000u;
    constexpr uint32_t k_CounterWordCount = 32u;
    constexpr uint32_t k_DispatchArgWordCount = 9u;
    constexpr uint32_t k_DrawArgWordCount = k_BinCount * 5u;

    constexpr uint32_t k_MaterialTwoSidedBit = 1u << 8u;

    constexpr uint32_t k_ViewFlagDisableFrustumCull = 1u << 0u;
    constexpr uint32_t k_ViewFlagDisableConeCull = 1u << 1u;
    constexpr uint32_t k_ViewFlagOrthoView = 1u << 2u;
    constexpr uint32_t k_ViewFlagDisableMirroredSwap = 1u << 3u;
    constexpr uint32_t k_ViewFlagForceLod = 1u << 4u;

    constexpr uint32_t k_PartFlagIndex32Bit = 1u << 0u;
    constexpr uint32_t k_PartFlagFullVertexLayout = 1u << 1u;

    constexpr uint32_t k_CounterChunkCount = 0u;
    constexpr uint32_t k_CounterVisibleMeshletCount = 1u;
    constexpr uint32_t k_CounterTotalTriangles = 2u;
    constexpr uint32_t k_CounterDroppedCount = 3u;
    constexpr uint32_t k_CounterBinTrianglesBase = 4u;
    constexpr uint32_t k_CounterBinFirstIndexBase = 16u;

    constexpr bootstrap::BundleRequest k_Bundles[]
    {
        bootstrap::BundleRequest
        {
            .FileName = "ShaderLibrary.ldmanifest",
            .BuildTreePath = MESHLET_DRAW_TEST_MANIFEST,
            .Profile = rhi::k_SpirvProfileName,
        },
    };

    // Must match assets/shaders/compute/MeshDraw/MeshDrawCommon.slang.
    struct MeshPartRecord
    {
        uint32_t MeshletBase{ 0u };
        uint32_t PositionBaseVertex{ 0u };
        uint32_t AttributeBaseVertex{ 0u };
        uint32_t MeshletVertexBase{ 0u };
        uint32_t MeshletTriBase{ 0u };
        uint32_t FirstLod{ 0u };
        uint32_t LodCount{ 0u };
        uint32_t Flags{ 0u };
        float Origin[3]{ 0.0f, 0.0f, 0.0f };
        float Step{ 0.0f };
        float UvOrigin[2]{ 0.0f, 0.0f };
        float UvExtent[2]{ 0.0f, 0.0f };
        uint32_t VertexOffset{ 0u };
        uint32_t IndexBase{ 0u };
        uint32_t Pad0{ 0u };
        uint32_t Pad1{ 0u };
    };
    static_assert(sizeof(MeshPartRecord) == 80u);

    struct MeshLodRecord
    {
        uint32_t FirstIndex{ 0u };
        uint32_t IndexCount{ 0u };
        uint32_t FirstMeshlet{ 0u };
        uint32_t MeshletCount{ 0u };
        float SimplificationError{ 0.0f };
        uint32_t Reserved{ 0u };
    };
    static_assert(sizeof(MeshLodRecord) == 24u);

    struct InstanceRecord
    {
        float Row0[4]{ 1.0f, 0.0f, 0.0f, 0.0f };
        float Row1[4]{ 0.0f, 1.0f, 0.0f, 0.0f };
        float Row2[4]{ 0.0f, 0.0f, 1.0f, 0.0f };
        float LocalSphere[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
        uint32_t FirstPart{ 0u };
        uint32_t PartCount{ 0u };
        uint32_t FirstMaterial{ 0u };
        uint32_t InstanceId{ 0u };
    };
    static_assert(sizeof(InstanceRecord) == 80u);

    struct ChunkRecord
    {
        uint32_t InstanceIndex{ 0u };
        uint32_t PartIndex{ 0u };
        uint32_t FirstMeshlet{ 0u };
        uint32_t Count{ 0u };
    };
    static_assert(sizeof(ChunkRecord) == 16u);

    struct VisibleMeshletRecord
    {
        uint32_t InstanceIndex{ 0u };
        uint32_t MeshletIndex{ 0u };
        uint32_t BinAndPart{ 0u };
        uint32_t FirstTriangleInBin{ 0u };
    };
    static_assert(sizeof(VisibleMeshletRecord) == 16u);

    struct MeshDrawViewParams
    {
        float ViewProj[16]{};
        float FrustumPlanes[6][4]{};
        float CameraOrLightDir[4]{ 0.0f, 0.0f, -1.0f, 0.0f };
        float LodErrorScale{ 512.0f };
        float MaxLodErrorPixels{ 1.0f };
        uint32_t InstanceCount{ 0u };
        uint32_t MaxChunks{ 0u };
        uint32_t MaxVisibleMeshlets{ k_MaxVisibleMeshletsLimit };
        uint32_t TriangleBudget{ k_DefaultTriangleBudget };
        uint32_t Flags{ 0u };
        uint32_t ForcedLod{ 0u };
        uint32_t Pad0{ 0u };
        uint32_t Pad1{ 0u };
        uint32_t Pad2{ 0u };
        uint32_t Pad3{ 0u };
    };
    static_assert(sizeof(MeshDrawViewParams) == 224u);

    struct IndexedDrawParams
    {
        uint32_t InstanceIndex{ 0u };
        uint32_t PartIndex{ 0u };
        uint32_t Pad0{ 0u };
        uint32_t Pad1{ 0u };
    };
    static_assert(sizeof(IndexedDrawParams) == 16u);

    struct CanonicalTriangle
    {
        uint32_t MeshId{ 0u };
        uint32_t InstanceId{ 0u };
        uint32_t SourceTriangle{ 0u };
        auto operator<=>(const CanonicalTriangle&) const noexcept = default;
    };

    struct CpuReferenceResult
    {
        uint32_t ChunkCount{ 0u };
        uint32_t VisibleMeshletCount{ 0u };
        uint32_t DroppedCount{ 0u };
        std::array<uint32_t, k_BinCount> BinTriangles{};
        std::array<std::vector<CanonicalTriangle>, k_BinCount> TrianglesPerBin;
    };

    struct PackedMeshMeta
    {
        uint32_t MeshId{ 0u };
        uint32_t FirstPart{ 0u };
        uint32_t PartCount{ 0u };
        float LocalSphere[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
    };

    struct SceneData
    {
        std::vector<uint32_t> MeshletsWords;
        std::vector<uint32_t> PositionsWords;
        std::vector<uint32_t> MeshletVerticesWords;
        std::vector<uint32_t> MeshletTrianglesWords;
        std::vector<uint16_t> StaticIndices16;
        std::vector<MeshPartRecord> Parts;
        std::vector<MeshLodRecord> Lods;
        std::vector<InstanceRecord> Instances;
        std::vector<uint32_t> MaterialTable;
        std::vector<uint32_t> PartMeshIds;
        std::vector<PackedMeshMeta> Meshes;
        std::vector<vy::cook::RuntimeMeshletRecord> CpuMeshlets;
        std::vector<uint16_t> CpuMeshletVertices16;
        std::vector<uint32_t> CpuMeshletVertices32;
        std::vector<uint32_t> CpuMeshletTriangles;
    };

    struct GpuSceneBuffers
    {
        rhi::ResourceFuture<GraphicsResource> ViewParams;
        rhi::ResourceFuture<GraphicsResource> Parts;
        rhi::ResourceFuture<GraphicsResource> Lods;
        rhi::ResourceFuture<GraphicsResource> Instances;
        rhi::ResourceFuture<GraphicsResource> MaterialTable;
        rhi::ResourceFuture<GraphicsResource> MeshletsHeap;
        rhi::ResourceFuture<GraphicsResource> PositionsHeap;
        rhi::ResourceFuture<GraphicsResource> MeshletVerticesHeap;
        rhi::ResourceFuture<GraphicsResource> MeshletTrianglesHeap;
        rhi::ResourceFuture<GraphicsResource> StaticIndices16;
        rhi::ResourceFuture<GraphicsResource> IndexedParams;
    };

    struct MeshletRunOutput
    {
        bool Ok{ false };
        uint32_t ValidationOrSinkErrors{ 0u };
        std::array<uint32_t, k_CounterWordCount> Counters{};
        std::array<uint32_t, k_DispatchArgWordCount> DispatchArgs{};
        std::array<uint32_t, k_DrawArgWordCount> DrawArgs{};
        std::vector<VisibleMeshletRecord> VisibleMeshlets;
        std::vector<uint32_t> Indices;
        std::vector<float> DepthPixels;
        std::optional<rhi::GpuTimingBlock> Timings;
    };

    struct IndexedRunOutput
    {
        bool Ok{ false };
        uint32_t ValidationOrSinkErrors{ 0u };
        std::vector<float> DepthPixels;
        std::optional<rhi::GpuTimingBlock> Timings;
    };

    struct MeshShaderRunOutput
    {
        bool Ok{ false };
        uint32_t ValidationOrSinkErrors{ 0u };
        std::optional<rhi::GpuTimingBlock> Timings;
    };

    struct CopyRequest
    {
        GraphicsResource Readback;
        uint64_t CountersBytes{ 0u };
        uint64_t DispatchArgsBytes{ 0u };
        uint64_t DrawArgsBytes{ 0u };
        uint64_t VisibleBytes{ 0u };
        uint64_t IndicesBytes{ 0u };
        uint64_t DepthBytes{ 0u };
        bool CopyComputeOutputs{ false };
        bool CopyDepth{ false };
        loom::ResourceKey<loom::Buffer> CountersKey{ "MeshDraw.Counters" };
        loom::ResourceKey<loom::Buffer> DispatchArgsKey{ "MeshDraw.DispatchArgs" };
        loom::ResourceKey<loom::Buffer> DrawArgsKey{ "MeshDraw.DrawArgs" };
        loom::ResourceKey<loom::Buffer> VisibleKey{ "MeshDraw.VisibleMeshlets" };
        loom::ResourceKey<loom::Buffer> IndicesKey{ "MeshDraw.Indices" };
        loom::ResourceKey<loom::Image> DepthKey{ "MeshDraw.Depth" };

        void Record(loom::RecordContext& context);
    };

    constexpr loom::ResourceKey<loom::Buffer> k_ViewParamsKey{ "MeshDraw.ViewParams" };
    constexpr loom::ResourceKey<loom::Buffer> k_PartsKey{ "MeshDraw.Parts" };
    constexpr loom::ResourceKey<loom::Buffer> k_LodsKey{ "MeshDraw.Lods" };
    constexpr loom::ResourceKey<loom::Buffer> k_InstancesKey{ "MeshDraw.Instances" };
    constexpr loom::ResourceKey<loom::Buffer> k_MaterialTableKey{ "MeshDraw.MaterialTable" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletsHeapKey{ "MeshDraw.MeshletsHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_PositionsHeapKey{ "MeshDraw.PositionsHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletVerticesHeapKey{ "MeshDraw.MeshletVerticesHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletTrianglesHeapKey{ "MeshDraw.MeshletTrianglesHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_StaticIndices16Key{ "MeshDraw.StaticIndices16" };
    constexpr loom::ResourceKey<loom::Buffer> k_IndexedParamsKey{ "MeshDraw.IndexedParams" };

    constexpr loom::ResourceKey<loom::Buffer> k_CountersKey{ "MeshDraw.Counters" };
    constexpr loom::ResourceKey<loom::Buffer> k_ChunksKey{ "MeshDraw.Chunks" };
    constexpr loom::ResourceKey<loom::Buffer> k_VisibleMeshletsKey{ "MeshDraw.VisibleMeshlets" };
    constexpr loom::ResourceKey<loom::Buffer> k_DispatchArgsKey{ "MeshDraw.DispatchArgs" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawArgsKey{ "MeshDraw.DrawArgs" };
    constexpr loom::ResourceKey<loom::Buffer> k_IndicesKey{ "MeshDraw.Indices" };
    constexpr loom::ResourceKey<loom::Image> k_DepthKey{ "MeshDraw.Depth" };

    constexpr loom::SequenceKey k_StepsKey{ "MeshDraw.Steps" };

    // Forward declarations of anonymous-namespace helpers.
    [[nodiscard]] std::vector<uint32_t> BytesToUintWords(std::span<const std::byte> bytes);
    [[nodiscard]] uint32_t PackMaterialEntry(vy::cook::MaterialClass mat_class, bool two_sided) noexcept;
    [[nodiscard]] uint32_t ComputeBin(uint32_t material_entry) noexcept;
    [[nodiscard]] bool IsTwoSided(uint32_t material_entry) noexcept;
    [[nodiscard]] float Determinant3x3(const InstanceRecord& inst) noexcept;
    [[nodiscard]] math::Float3 TransformPointCpu(const InstanceRecord& inst, const float p[3]) noexcept;
    [[nodiscard]] math::Float3 TransformVectorCpu(const InstanceRecord& inst, math::Float3 v) noexcept;
    [[nodiscard]] math::Float3 AxisScalesCpu(const InstanceRecord& inst) noexcept;
    [[nodiscard]] float MaxAxisScaleCpu(math::Float3 scales) noexcept;
    [[nodiscard]] bool IsNonUniformScaleCpu(math::Float3 scales) noexcept;
    [[nodiscard]] bool IsSphereInsideFrustumCpu(const MeshDrawViewParams& params,
                                                math::Float3 center,
                                                float radius) noexcept;
    [[nodiscard]] InstanceRecord MakeInstance(uint32_t mesh_id,
                                              const PackedMeshMeta& mesh,
                                              math::Float3 translation,
                                              math::Float3 scale,
                                              uint32_t first_material,
                                              uint32_t instance_id) noexcept;
    void FillCameraViewParams(MeshDrawViewParams& params,
                              math::Float3 camera_pos,
                              math::Float3 target_pos,
                              float fov_y_radians,
                              float aspect,
                              float near_plane,
                              int32_t screen_height);
    [[nodiscard]] vy::cook::CookedMesh BuildGeneratedSphereCooked(int32_t rings, int32_t segments);
    [[nodiscard]] vy::cook::CookedMesh BuildSingleTriangleCooked();
    [[nodiscard]] std::optional<PackedMeshMeta> AppendCookedMeshToScene(SceneData& scene,
                                                                        const vy::cook::CookedMesh& cooked,
                                                                        uint32_t mesh_id);
    [[nodiscard]] CpuReferenceResult RunCpuReference(const SceneData& scene,
                                                     const MeshDrawViewParams& params);
    [[nodiscard]] std::array<std::vector<CanonicalTriangle>, k_BinCount> ExtractGpuSortedTriangles(
        const SceneData& scene,
        const MeshletRunOutput& gpu);
    [[nodiscard]] int32_t CompareTriangleSets(
        const std::array<std::vector<CanonicalTriangle>, k_BinCount>& cpu,
        const std::array<std::vector<CanonicalTriangle>, k_BinCount>& gpu,
        std::string_view label);
    [[nodiscard]] int32_t CountDepthMismatches(std::span<const float> a, std::span<const float> b) noexcept;
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> UploadBuffer(ResourceContext& resources,
                                                                     std::span<const std::byte> bytes,
                                                                     BufferUsageBits usage,
                                                                     std::string_view name);
    void DestroyBuffer(ResourceContext& resources, GraphicsResource& resource);
    void DestroySceneBuffers(ResourceContext& resources, GpuSceneBuffers& gpu);
    [[nodiscard]] std::optional<GpuSceneBuffers> UploadScene(ResourceContext& resources,
                                                             const SceneData& scene,
                                                             const MeshDrawViewParams& params,
                                                             std::span<const IndexedDrawParams> indexed_params);
    [[nodiscard]] bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources, int32_t pass_count);
    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] MeshletRunOutput RunMeshletsGraph(HeadlessBoot& boot,
                                                    const SceneData& scene,
                                                    const MeshDrawViewParams& params,
                                                    uint32_t max_chunks,
                                                    uint32_t max_visible,
                                                    uint32_t max_indices,
                                                    bool copy_compute_outputs,
                                                    bool copy_depth,
                                                    bool enable_timestamps);
    [[nodiscard]] IndexedRunOutput RunIndexedGraph(HeadlessBoot& boot,
                                                   const SceneData& scene,
                                                   const MeshDrawViewParams& params,
                                                   std::span<const IndexedDrawParams> draw_list,
                                                   bool enable_timestamps);
    [[nodiscard]] MeshShaderRunOutput RunMeshShaderGraph(HeadlessBoot& boot,
                                                         const SceneData& scene,
                                                         const MeshDrawViewParams& params,
                                                         uint32_t max_chunks,
                                                         uint32_t max_visible,
                                                         bool enable_timestamps);
    [[nodiscard]] std::vector<IndexedDrawParams> BuildIndexedDrawList(const SceneData& scene,
                                                                      const MeshDrawViewParams& params);
    [[nodiscard]] int32_t RunChecks(HeadlessBoot& boot);
    [[nodiscard]] int32_t RunMeasurements(HeadlessBoot& boot, bool supports_mesh_shader);
    void PrintTimings(std::string_view label, const std::optional<rhi::GpuTimingBlock>& timings);
    [[nodiscard]] std::vector<bootstrap::Need> TestNeeds();
} // namespace

int main(int argc, char* argv[])
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "MeshletDrawTest",
    };

    const std::vector<bootstrap::Need> needs = TestNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ argv, static_cast<size_t>(argc) }, k_Bundles, needs, config))
    {
        return 1;
    }

    const std::span<const bootstrap::DeviceCapability> caps = boot.Device.Filter().Capabilities;
    const bool supportsMeshShader =
        std::ranges::find(caps, bootstrap::DeviceCapability::MeshShader) != caps.end();

    int32_t failures = 0;
    failures += RunChecks(boot);
    failures += RunMeasurements(boot, supportsMeshShader);

    if (failures != 0)
    {
        std::cerr << std::format("MeshletDrawTest: {} failure(s)\n", failures);
        return 1;
    }

    std::cout << "MeshletDrawTest: all checks passed\n";
    return 0;
}

namespace
{
    void CopyRequest::Record(loom::RecordContext& context)
    {
        rhi::CommandBuffer& cmd = context.CommandBuffer();
        uint64_t dstOffset = 0u;

        if (CopyComputeOutputs)
        {
            const std::array<std::pair<loom::ResourceKey<loom::Buffer>, uint64_t>, 5> items
            {
                std::pair{ CountersKey, CountersBytes },
                std::pair{ DispatchArgsKey, DispatchArgsBytes },
                std::pair{ DrawArgsKey, DrawArgsBytes },
                std::pair{ VisibleKey, VisibleBytes },
                std::pair{ IndicesKey, IndicesBytes },
            };

            for (const auto& [key, byteCount] : items)
            {
                const GraphicsResource src = context.BufferOf(key);
                const rhi::BufferCopy region{ 0u, dstOffset, byteCount };
                cmd.CopyBuffer(rhi::BufferHandle{ src.VkHandle },
                               rhi::BufferHandle{ Readback.VkHandle },
                               std::span{ &region, 1u });
                dstOffset += byteCount;
            }
        }

        if (CopyDepth)
        {
            const GraphicsResource img = context.ImageOf(DepthKey);
            rhi::BufferImageCopy region{};
            region.BufferOffset = dstOffset;
            region.Aspect = rhi::ImageAspect::Depth;
            region.LayerCount = 1u;
            region.Width = static_cast<uint32_t>(k_DepthSize);
            region.Height = static_cast<uint32_t>(k_DepthSize);
            cmd.CopyImageToBuffer(rhi::ImageHandle{ img.VkHandle },
                                  rhi::ImageLayout::TransferSource,
                                  rhi::BufferHandle{ Readback.VkHandle },
                                  std::span{ &region, 1u });
        }

        const rhi::GlobalBarrier toHost
        {
            rhi::PipelineStage::Copy,
            rhi::Access::TransferWrite,
            rhi::PipelineStage::Host,
            rhi::Access::HostRead,
        };
        cmd.Barrier(rhi::DependencyInfo{ std::span{ &toHost, 1u }, {}, {} });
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

    uint32_t PackMaterialEntry(vy::cook::MaterialClass mat_class, bool two_sided) noexcept
    {
        return static_cast<uint32_t>(mat_class) | (two_sided ? k_MaterialTwoSidedBit : 0u);
    }

    uint32_t ComputeBin(uint32_t material_entry) noexcept
    {
        const uint32_t matClass = material_entry & 0xFFu;
        const uint32_t clamped = (matClass >= 1u && matClass <= 6u) ? (matClass - 1u) : 0u;
        const uint32_t twoSided = ((material_entry & k_MaterialTwoSidedBit) != 0u) ? 1u : 0u;
        return (clamped * 2u) + twoSided;
    }

    bool IsTwoSided(uint32_t material_entry) noexcept
    {
        return (material_entry & k_MaterialTwoSidedBit) != 0u;
    }

    float Determinant3x3(const InstanceRecord& inst) noexcept
    {
        const math::Vector r0{ inst.Row0[0], inst.Row0[1], inst.Row0[2], 0.0f };
        const math::Vector r1{ inst.Row1[0], inst.Row1[1], inst.Row1[2], 0.0f };
        const math::Vector r2{ inst.Row2[0], inst.Row2[1], inst.Row2[2], 0.0f };
        return r0.Dot<3>(r1.Cross(r2));
    }

    math::Float3 TransformPointCpu(const InstanceRecord& inst, const float p[3]) noexcept
    {
        const math::Vector r0{ inst.Row0[0], inst.Row0[1], inst.Row0[2], 0.0f };
        const math::Vector r1{ inst.Row1[0], inst.Row1[1], inst.Row1[2], 0.0f };
        const math::Vector r2{ inst.Row2[0], inst.Row2[1], inst.Row2[2], 0.0f };
        const math::Vector t{ inst.Row0[3], inst.Row1[3], inst.Row2[3], 0.0f };
        const math::Vector out = (r0 * p[0]) + (r1 * p[1]) + (r2 * p[2]) + t;
        return math::Float3{ out.x(), out.y(), out.z() };
    }

    math::Float3 TransformVectorCpu(const InstanceRecord& inst, math::Float3 v) noexcept
    {
        const math::Vector r0{ inst.Row0[0], inst.Row0[1], inst.Row0[2], 0.0f };
        const math::Vector r1{ inst.Row1[0], inst.Row1[1], inst.Row1[2], 0.0f };
        const math::Vector r2{ inst.Row2[0], inst.Row2[1], inst.Row2[2], 0.0f };
        const math::Vector out = (r0 * v.x) + (r1 * v.y) + (r2 * v.z);
        return math::Float3{ out.x(), out.y(), out.z() };
    }

    math::Float3 AxisScalesCpu(const InstanceRecord& inst) noexcept
    {
        const math::Vector r0{ inst.Row0[0], inst.Row0[1], inst.Row0[2], 0.0f };
        const math::Vector r1{ inst.Row1[0], inst.Row1[1], inst.Row1[2], 0.0f };
        const math::Vector r2{ inst.Row2[0], inst.Row2[1], inst.Row2[2], 0.0f };
        return math::Float3{ r0.Length<3>(), r1.Length<3>(), r2.Length<3>() };
    }

    float MaxAxisScaleCpu(math::Float3 scales) noexcept
    {
        return std::max({ scales.x, scales.y, scales.z });
    }

    bool IsNonUniformScaleCpu(math::Float3 scales) noexcept
    {
        const float maxS = MaxAxisScaleCpu(scales);
        const float minS = std::min({ scales.x, scales.y, scales.z });
        return (maxS - minS) > (1.0e-4f * maxS);
    }

    bool IsSphereInsideFrustumCpu(const MeshDrawViewParams& params,
                                  math::Float3 center,
                                  float radius) noexcept
    {
        if ((params.Flags & k_ViewFlagDisableFrustumCull) != 0u)
        {
            return true;
        }

        for (int32_t i = 0; i < 6; ++i)
        {
            const float* plane = params.FrustumPlanes[i];
            const float dist =
                ((plane[0] * center.x) + (plane[1] * center.y) + (plane[2] * center.z)) + plane[3];

            if (dist < -radius)
            {
                return false;
            }
        }

        return true;
    }

    InstanceRecord MakeInstance(uint32_t mesh_id,
                                const PackedMeshMeta& mesh,
                                math::Float3 translation,
                                math::Float3 scale,
                                uint32_t first_material,
                                uint32_t instance_id) noexcept
    {
        (void)mesh_id;
        InstanceRecord inst{};
        inst.Row0[0] = scale.x;
        inst.Row0[3] = translation.x;
        inst.Row1[1] = scale.y;
        inst.Row1[3] = translation.y;
        inst.Row2[2] = scale.z;
        inst.Row2[3] = translation.z;
        inst.LocalSphere[0] = mesh.LocalSphere[0];
        inst.LocalSphere[1] = mesh.LocalSphere[1];
        inst.LocalSphere[2] = mesh.LocalSphere[2];
        inst.LocalSphere[3] = mesh.LocalSphere[3];
        inst.FirstPart = mesh.FirstPart;
        inst.PartCount = mesh.PartCount;
        inst.FirstMaterial = first_material;
        inst.InstanceId = instance_id;
        return inst;
    }

    void FillCameraViewParams(MeshDrawViewParams& params,
                              math::Float3 camera_pos,
                              math::Float3 target_pos,
                              float fov_y_radians,
                              float aspect,
                              float near_plane,
                              int32_t screen_height)
    {
        // Camera-relative: camera sits at origin; target is shifted by -camera_pos.
        const math::Vector eye{ 0.0f, 0.0f, 0.0f, 1.0f };
        const math::Vector target
        {
            target_pos.x - camera_pos.x,
            target_pos.y - camera_pos.y,
            target_pos.z - camera_pos.z,
            1.0f,
        };
        const math::Vector up{ 0.0f, 1.0f, 0.0f, 0.0f };
        const math::Matrix view = math::Matrix::LookAt(eye, target, up);
        const float focal = 1.0f / std::tan(fov_y_radians * 0.5f);
        const math::Matrix proj
        {
            math::Vector{ focal / aspect, 0.0f, 0.0f, 0.0f },
            math::Vector{ 0.0f, focal, 0.0f, 0.0f },
            math::Vector{ 0.0f, 0.0f, 0.0f, -1.0f },
            math::Vector{ 0.0f, 0.0f, near_plane, 0.0f },
        };
        const math::Matrix viewProj = view * proj;

        for (size_t r = 0u; r < 4u; ++r)
        {
            for (size_t c = 0u; c < 4u; ++c)
            {
                params.ViewProj[(r * 4u) + c] = viewProj[r, c];
            }
        }

        // Extract inward-facing frustum planes from row-major clip matrix (row-vector convention).
        auto planeFromCol = [&viewProj](size_t col, float sign, float out_plane[4])
        {
            const float px = viewProj[0, 3] + (sign * viewProj[0, col]);
            const float py = viewProj[1, 3] + (sign * viewProj[1, col]);
            const float pz = viewProj[2, 3] + (sign * viewProj[2, col]);
            const float pw = viewProj[3, 3] + (sign * viewProj[3, col]);
            const float len = std::sqrt((px * px) + (py * py) + (pz * pz));
            const float inv = (len > 1.0e-8f) ? (1.0f / len) : 1.0f;
            out_plane[0] = px * inv;
            out_plane[1] = py * inv;
            out_plane[2] = pz * inv;
            out_plane[3] = pw * inv;
        };

        planeFromCol(0u, 1.0f, params.FrustumPlanes[0]);  // left
        planeFromCol(0u, -1.0f, params.FrustumPlanes[1]); // right
        planeFromCol(1u, 1.0f, params.FrustumPlanes[2]);  // bottom
        planeFromCol(1u, -1.0f, params.FrustumPlanes[3]); // top

        // Reverse-Z infinite: near plane is z <= w (col2 <= col3), far plane is z >= 0 (col2 >= 0).
        const float nx = viewProj[0, 3] - viewProj[0, 2];
        const float ny = viewProj[1, 3] - viewProj[1, 2];
        const float nz = viewProj[2, 3] - viewProj[2, 2];
        const float nw = viewProj[3, 3] - viewProj[3, 2];
        const float nLen = std::sqrt((nx * nx) + (ny * ny) + (nz * nz));
        const float nInv = (nLen > 1.0e-8f) ? (1.0f / nLen) : 1.0f;
        params.FrustumPlanes[4][0] = nx * nInv;
        params.FrustumPlanes[4][1] = ny * nInv;
        params.FrustumPlanes[4][2] = nz * nInv;
        params.FrustumPlanes[4][3] = nw * nInv;

        const float fx = viewProj[0, 2];
        const float fy = viewProj[1, 2];
        const float fz = viewProj[2, 2];
        const float fw = viewProj[3, 2];
        const float fLen = std::sqrt((fx * fx) + (fy * fy) + (fz * fz));
        const float fInv = (fLen > 1.0e-8f) ? (1.0f / fLen) : 1.0f;
        params.FrustumPlanes[5][0] = fx * fInv;
        params.FrustumPlanes[5][1] = fy * fInv;
        params.FrustumPlanes[5][2] = fz * fInv;
        params.FrustumPlanes[5][3] = fw * fInv;

        params.LodErrorScale = static_cast<float>(screen_height) / (2.0f * std::tan(fov_y_radians * 0.5f));
    }

    vy::cook::CookedMesh BuildGeneratedSphereCooked(int32_t rings, int32_t segments)
    {
        vy::cook::CookedMesh cooked{};
        math::Float3 minPos{ 1.0e9f, 1.0e9f, 1.0e9f };
        math::Float3 maxPos{ -1.0e9f, -1.0e9f, -1.0e9f };

        auto appendSphereLod = [&](int32_t r_count, int32_t s_count, float error, vy::cook::CookedMeshPart& part)
        {
            const uint32_t baseVertex = static_cast<uint32_t>(cooked.Vertices.size());
            const int32_t firstIndex = static_cast<int32_t>(cooked.Indices.size());
            const int32_t firstMeshlet = static_cast<int32_t>(cooked.Meshlets.size());

            for (int32_t r = 0; r <= r_count; ++r)
            {
                const float v = static_cast<float>(r) / static_cast<float>(r_count);
                const float phi = v * std::numbers::pi_v<float>;
                const float sinPhi = std::sin(phi);
                const float cosPhi = std::cos(phi);

                for (int32_t s = 0; s <= s_count; ++s)
                {
                    const float u = static_cast<float>(s) / static_cast<float>(s_count);
                    const float theta = u * (2.0f * std::numbers::pi_v<float>);
                    const math::Float3 n
                    {
                        sinPhi * std::cos(theta),
                        cosPhi,
                        sinPhi * std::sin(theta),
                    };
                    minPos.x = std::min(minPos.x, n.x);
                    minPos.y = std::min(minPos.y, n.y);
                    minPos.z = std::min(minPos.z, n.z);
                    maxPos.x = std::max(maxPos.x, n.x);
                    maxPos.y = std::max(maxPos.y, n.y);
                    maxPos.z = std::max(maxPos.z, n.z);

                    vy::cook::CanonicalVertex vert{};
                    vert.Position = n;
                    vert.Normal = n;
                    vert.Tangent = math::Float4{ -std::sin(theta), 0.0f, std::cos(theta), 1.0f };
                    vert.Uv0 = math::Float2{ u, v };
                    cooked.Vertices.push_back(vert);
                }
            }

            std::vector<uint32_t> lodIndices;
            const int32_t stride = s_count + 1;

            for (int32_t r = 0; r < r_count; ++r)
            {
                for (int32_t s = 0; s < s_count; ++s)
                {
                    const uint32_t a = baseVertex + static_cast<uint32_t>((r * stride) + s);
                    const uint32_t b = baseVertex + static_cast<uint32_t>(((r + 1) * stride) + s);
                    const uint32_t c = baseVertex + static_cast<uint32_t>(((r + 1) * stride) + (s + 1));
                    const uint32_t d = baseVertex + static_cast<uint32_t>((r * stride) + (s + 1));
                    lodIndices.push_back(a);
                    lodIndices.push_back(c);
                    lodIndices.push_back(b);
                    lodIndices.push_back(a);
                    lodIndices.push_back(d);
                    lodIndices.push_back(c);
                }
            }

            cooked.Indices.insert(cooked.Indices.end(), lodIndices.begin(), lodIndices.end());

            // Build valid <=64-vertex, <=124-triangle meshlets directly from lodIndices.
            const uint32_t triTotal = static_cast<uint32_t>(lodIndices.size()) / 3u;
            uint32_t triCursor = 0u;

            while (triCursor < triTotal)
            {
                std::vector<uint32_t> localVerts;
                std::vector<uint8_t> localTris;
                localVerts.reserve(64u);
                localTris.reserve(124u * 3u);

                while (triCursor < triTotal && (localTris.size() / 3u) < 124u)
                {
                    const uint32_t triVerts[3]
                    {
                        lodIndices[(triCursor * 3u) + 0u],
                        lodIndices[(triCursor * 3u) + 1u],
                        lodIndices[(triCursor * 3u) + 2u],
                    };
                    std::array<uint8_t, 3> mapped{};
                    size_t added = 0u;

                    for (int32_t k = 0; k < 3; ++k)
                    {
                        auto it = std::ranges::find(localVerts, triVerts[k]);

                        if (it == localVerts.end())
                        {
                            ++added;
                        }
                    }

                    if (localVerts.size() + added > 64u)
                    {
                        break;
                    }

                    for (int32_t k = 0; k < 3; ++k)
                    {
                        auto it = std::ranges::find(localVerts, triVerts[k]);

                        if (it == localVerts.end())
                        {
                            mapped[k] = static_cast<uint8_t>(localVerts.size());
                            localVerts.push_back(triVerts[k]);
                        }
                        else
                        {
                            mapped[k] = static_cast<uint8_t>(std::distance(localVerts.begin(), it));
                        }
                    }

                    localTris.push_back(mapped[0]);
                    localTris.push_back(mapped[1]);
                    localTris.push_back(mapped[2]);
                    ++triCursor;
                }

                const int32_t vOffset = static_cast<int32_t>(cooked.MeshletVertices.size());
                const int32_t tOffset = static_cast<int32_t>(cooked.MeshletTriangles.size());
                cooked.MeshletVertices.insert(cooked.MeshletVertices.end(), localVerts.begin(), localVerts.end());
                cooked.MeshletTriangles.insert(cooked.MeshletTriangles.end(), localTris.begin(), localTris.end());

                cooked.Meshlets.push_back(vy::cook::CookedMeshlet
                {
                    .VertexOffset = static_cast<uint32_t>(vOffset),
                    .TriangleOffset = static_cast<uint32_t>(tOffset),
                    .VertexCount = static_cast<uint32_t>(localVerts.size()),
                    .TriangleCount = static_cast<uint32_t>(localTris.size()) / 3u,
                });
            }

            part.Lods.push_back(vy::cook::CookedLod
            {
                .IndexOffset = firstIndex,
                .IndexCount = static_cast<int32_t>(lodIndices.size()),
                .SimplificationError = error,
                .MeshletOffset = firstMeshlet,
                .MeshletCount = static_cast<int32_t>(cooked.Meshlets.size()) - firstMeshlet,
            });
        };

        vy::cook::CookedMeshPart part{};
        part.NodeName = "generated_sphere";
        part.MaterialSlotName = "mat0";
        part.MaterialSlotIndex = 0;
        part.VertexOffset = 0;

        appendSphereLod(rings, segments, 0.0f, part);
        appendSphereLod(std::max(4, rings / 2), std::max(6, segments / 2), 0.05f, part);

        part.VertexCount = static_cast<int32_t>(cooked.Vertices.size());
        part.Bounds = vy::cook::CanonicalBounds{ .Min = minPos, .Max = maxPos };
        cooked.Bounds = part.Bounds;
        cooked.Parts.push_back(part);
        return cooked;
    }

    vy::cook::CookedMesh BuildSingleTriangleCooked()
    {
        vy::cook::CookedMesh cooked{};
        cooked.Vertices =
        {
            vy::cook::CanonicalVertex
            {
                .Position = math::Float3{ -0.5f, -0.5f, 0.0f },
                .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                .Uv0 = math::Float2{ 0.0f, 0.0f },
            },
            vy::cook::CanonicalVertex
            {
                .Position = math::Float3{ 0.5f, -0.5f, 0.0f },
                .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                .Uv0 = math::Float2{ 1.0f, 0.0f },
            },
            vy::cook::CanonicalVertex
            {
                .Position = math::Float3{ 0.0f, 0.5f, 0.0f },
                .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                .Uv0 = math::Float2{ 0.5f, 1.0f },
            },
        };
        cooked.Indices = { 0u, 1u, 2u };
        cooked.MeshletVertices = { 0u, 1u, 2u };
        cooked.MeshletTriangles = { 0u, 1u, 2u };
        cooked.Meshlets =
        {
            vy::cook::CookedMeshlet
            {
                .VertexOffset = 0,
                .TriangleOffset = 0,
                .VertexCount = 3,
                .TriangleCount = 1,
            },
        };
        cooked.Bounds = vy::cook::CanonicalBounds
        {
            .Min = math::Float3{ -0.5f, -0.5f, 0.0f },
            .Max = math::Float3{ 0.5f, 0.5f, 0.0f },
        };

        vy::cook::CookedMeshPart part{};
        part.NodeName = "single_tri";
        part.MaterialSlotName = "mat0";
        part.MaterialSlotIndex = 0;
        part.VertexOffset = 0;
        part.VertexCount = 3;
        part.Bounds = cooked.Bounds;
        part.Lods.push_back(vy::cook::CookedLod
        {
            .IndexOffset = 0,
            .IndexCount = 3,
            .SimplificationError = 0.0f,
            .MeshletOffset = 0,
            .MeshletCount = 1,
        });
        cooked.Parts.push_back(part);
        return cooked;
    }

    std::optional<PackedMeshMeta> AppendCookedMeshToScene(SceneData& scene,
                                                          const vy::cook::CookedMesh& cooked,
                                                          uint32_t mesh_id)
    {
        const vy::cook::RuntimeMeshPackOptions packOptions
        {
            .DrawPath = vy::cook::MeshDrawPath::Both,
            .MaxPositionStep = vy::cook::k_DefaultMaxPositionStep,
            .StepOverride = 0.0f,
        };
        const std::expected<vy::cook::RuntimeMeshPackResult, vy::cook::RuntimeMeshError> packed =
            vy::cook::PackRuntimeMesh(cooked, packOptions);

        if (!packed.has_value())
        {
            std::cerr << std::format("PackRuntimeMesh failed: {}\n", vy::cook::ToString(packed.error()));
            return std::nullopt;
        }

        const std::expected<vy::cook::RuntimeMesh, vy::cook::RuntimeMeshError> readBack =
            vy::cook::ReadRuntimeMesh(packed->Bytes);

        if (!readBack.has_value())
        {
            std::cerr << std::format("ReadRuntimeMesh failed: {}\n", vy::cook::ToString(readBack.error()));
            return std::nullopt;
        }

        const vy::cook::RuntimeMesh& mesh = *readBack;
        const bool isFull =
            (mesh.Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;

        // Align word offsets so ddMeshDecode index multiplication lands cleanly.
        while ((scene.PositionsWords.size() % 6u) != 0u)
        {
            scene.PositionsWords.push_back(0u);
        }

        const uint32_t posWordOffset = static_cast<uint32_t>(scene.PositionsWords.size());
        const uint32_t posBaseVertex = isFull ? (posWordOffset / 3u) : (posWordOffset / 2u);
        const std::vector<uint32_t> posWords =
            isFull ? BytesToUintWords(std::as_bytes(std::span{ mesh.FullPositions }))
                   : BytesToUintWords(std::as_bytes(std::span{ mesh.QuantizedPositions }));
        scene.PositionsWords.insert(scene.PositionsWords.end(), posWords.begin(), posWords.end());

        const uint32_t meshletBase = static_cast<uint32_t>(scene.CpuMeshlets.size());
        const std::vector<uint32_t> meshletWords =
            BytesToUintWords(std::as_bytes(std::span{ mesh.Meshlets }));
        scene.MeshletsWords.insert(scene.MeshletsWords.end(), meshletWords.begin(), meshletWords.end());
        scene.CpuMeshlets.insert(scene.CpuMeshlets.end(), mesh.Meshlets.begin(), mesh.Meshlets.end());

        const uint32_t mvWordOffset = static_cast<uint32_t>(scene.MeshletVerticesWords.size());
        const uint32_t mvBase16 = mvWordOffset * 2u;
        const uint32_t mvBase32 = mvWordOffset;

        const bool any32 = !mesh.MeshletVertices32.empty();

        if (any32)
        {
            const std::vector<uint32_t> mvWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices32 }));
            scene.MeshletVerticesWords.insert(scene.MeshletVerticesWords.end(), mvWords.begin(), mvWords.end());
            scene.CpuMeshletVertices32.insert(scene.CpuMeshletVertices32.end(),
                                              mesh.MeshletVertices32.begin(),
                                              mesh.MeshletVertices32.end());
        }
        else
        {
            const std::vector<uint32_t> mvWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices16 }));
            scene.MeshletVerticesWords.insert(scene.MeshletVerticesWords.end(), mvWords.begin(), mvWords.end());
            scene.CpuMeshletVertices16.insert(scene.CpuMeshletVertices16.end(),
                                              mesh.MeshletVertices16.begin(),
                                              mesh.MeshletVertices16.end());

            if ((mesh.MeshletVertices16.size() % 2u) != 0u)
            {
                scene.CpuMeshletVertices16.push_back(0u);
            }
        }

        const uint32_t triBase = static_cast<uint32_t>(scene.CpuMeshletTriangles.size());
        scene.MeshletTrianglesWords.insert(scene.MeshletTrianglesWords.end(),
                                           mesh.MeshletTriangles.begin(),
                                           mesh.MeshletTriangles.end());
        scene.CpuMeshletTriangles.insert(scene.CpuMeshletTriangles.end(),
                                         mesh.MeshletTriangles.begin(),
                                         mesh.MeshletTriangles.end());

        const uint32_t staticIndexBase = static_cast<uint32_t>(scene.StaticIndices16.size());
        scene.StaticIndices16.insert(scene.StaticIndices16.end(),
                                     mesh.Indices16.begin(),
                                     mesh.Indices16.end());

        const uint32_t firstPart = static_cast<uint32_t>(scene.Parts.size());

        for (const vy::cook::RuntimePartRecord& rPart : mesh.Parts)
        {
            const bool index32 =
                (rPart.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

            MeshPartRecord part{};
            part.MeshletBase = meshletBase;
            part.PositionBaseVertex = posBaseVertex;
            part.AttributeBaseVertex = 0u;
            part.MeshletVertexBase = index32 ? mvBase32 : mvBase16;
            part.MeshletTriBase = triBase;
            part.FirstLod = static_cast<uint32_t>(scene.Lods.size());
            part.LodCount = rPart.LodCount;
            part.Flags = (index32 ? k_PartFlagIndex32Bit : 0u) | (isFull ? k_PartFlagFullVertexLayout : 0u);
            std::memcpy(part.Origin, mesh.Header.Origin, sizeof(part.Origin));
            part.Step = mesh.Header.Step;
            std::memcpy(part.UvOrigin, rPart.UvOrigin, sizeof(part.UvOrigin));
            std::memcpy(part.UvExtent, rPart.UvExtent, sizeof(part.UvExtent));
            part.VertexOffset = rPart.VertexOffset;
            part.IndexBase = staticIndexBase;
            scene.Parts.push_back(part);
            scene.PartMeshIds.push_back(mesh_id);

            for (uint32_t l = 0u; l < rPart.LodCount; ++l)
            {
                const vy::cook::RuntimeLodRecord& rLod = mesh.Lods[rPart.FirstLod + l];
                scene.Lods.push_back(MeshLodRecord
                {
                    .FirstIndex = rLod.FirstIndex,
                    .IndexCount = rLod.IndexCount,
                    .FirstMeshlet = rLod.FirstMeshlet,
                    .MeshletCount = rLod.MeshletCount,
                    .SimplificationError = rLod.SimplificationError,
                    .Reserved = 0u,
                });
            }
        }

        const float cx = (mesh.Header.BoundsMin[0] + mesh.Header.BoundsMax[0]) * 0.5f;
        const float cy = (mesh.Header.BoundsMin[1] + mesh.Header.BoundsMax[1]) * 0.5f;
        const float cz = (mesh.Header.BoundsMin[2] + mesh.Header.BoundsMax[2]) * 0.5f;
        const float hx = (mesh.Header.BoundsMax[0] - mesh.Header.BoundsMin[0]) * 0.5f;
        const float hy = (mesh.Header.BoundsMax[1] - mesh.Header.BoundsMin[1]) * 0.5f;
        const float hz = (mesh.Header.BoundsMax[2] - mesh.Header.BoundsMin[2]) * 0.5f;
        const float radius = std::sqrt((hx * hx) + (hy * hy) + (hz * hz));

        PackedMeshMeta meta{};
        meta.MeshId = mesh_id;
        meta.FirstPart = firstPart;
        meta.PartCount = static_cast<uint32_t>(mesh.Parts.size());
        meta.LocalSphere[0] = cx;
        meta.LocalSphere[1] = cy;
        meta.LocalSphere[2] = cz;
        meta.LocalSphere[3] = radius;
        scene.Meshes.push_back(meta);
        return meta;
    }

    CpuReferenceResult RunCpuReference(const SceneData& scene, const MeshDrawViewParams& params)
    {
        CpuReferenceResult result{};
        std::vector<ChunkRecord> chunks;

        // Pass 1: Instances.
        for (uint32_t instIdx = 0u; instIdx < params.InstanceCount; ++instIdx)
        {
            const InstanceRecord& inst = scene.Instances[instIdx];
            const math::Float3 scales = AxisScalesCpu(inst);
            const float maxScale = MaxAxisScaleCpu(scales);
            const math::Float3 worldCenter = TransformPointCpu(inst, inst.LocalSphere);
            const float worldRadius = inst.LocalSphere[3] * maxScale;

            if (!IsSphereInsideFrustumCpu(params, worldCenter, worldRadius))
            {
                continue;
            }

            const float dist = std::max(std::sqrt((worldCenter.x * worldCenter.x) +
                                                  (worldCenter.y * worldCenter.y) +
                                                  (worldCenter.z * worldCenter.z)) - worldRadius,
                                        0.001f);

            for (uint32_t lp = 0u; lp < inst.PartCount; ++lp)
            {
                const uint32_t partIdx = inst.FirstPart + lp;
                const MeshPartRecord& part = scene.Parts[partIdx];

                if (part.LodCount == 0u)
                {
                    continue;
                }

                uint32_t chosenLod = 0u;

                if ((params.Flags & k_ViewFlagForceLod) != 0u)
                {
                    chosenLod = std::min(params.ForcedLod, part.LodCount - 1u);
                }
                else
                {
                    for (uint32_t l = 0u; l < part.LodCount; ++l)
                    {
                        const MeshLodRecord& lod = scene.Lods[part.FirstLod + l];
                        const float projectedError =
                            ((lod.SimplificationError * maxScale) * params.LodErrorScale) / dist;

                        if (projectedError <= params.MaxLodErrorPixels)
                        {
                            chosenLod = l;
                        }
                    }
                }

                const MeshLodRecord& lod = scene.Lods[part.FirstLod + chosenLod];
                uint32_t offset = 0u;

                while (offset < lod.MeshletCount)
                {
                    const uint32_t count = std::min(lod.MeshletCount - offset, 64u);
                    ++result.ChunkCount;

                    if (chunks.size() < params.MaxChunks)
                    {
                        chunks.push_back(ChunkRecord
                        {
                            .InstanceIndex = instIdx,
                            .PartIndex = partIdx,
                            .FirstMeshlet = part.MeshletBase + lod.FirstMeshlet + offset,
                            .Count = count,
                        });
                    }

                    offset += count;
                }
            }
        }

        // Pass 2: Meshlets.
        uint32_t totalTris = 0u;
        const uint32_t maxVisible = std::min(params.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);

        for (const ChunkRecord& chunk : chunks)
        {
            const InstanceRecord& inst = scene.Instances[chunk.InstanceIndex];
            const MeshPartRecord& part = scene.Parts[chunk.PartIndex];
            const uint32_t matEntry = scene.MaterialTable[inst.FirstMaterial + (chunk.PartIndex - inst.FirstPart)];
            const bool twoSided = IsTwoSided(matEntry);
            const uint32_t bin = ComputeBin(matEntry);
            const math::Float3 scales = AxisScalesCpu(inst);
            const float maxScale = MaxAxisScaleCpu(scales);
            const bool nonUniform = IsNonUniformScaleCpu(scales);
            const bool mirrored = Determinant3x3(inst) < 0.0f;

            for (uint32_t i = 0u; i < chunk.Count; ++i)
            {
                const uint32_t meshletIdx = chunk.FirstMeshlet + i;
                const vy::cook::RuntimeMeshletRecord& m = scene.CpuMeshlets[meshletIdx];
                const math::Float3 worldCenter = TransformPointCpu(inst, m.Center);
                const float worldRadius = m.Radius * maxScale;

                if (!IsSphereInsideFrustumCpu(params, worldCenter, worldRadius))
                {
                    continue;
                }

                const bool skipCone = ((params.Flags & k_ViewFlagDisableConeCull) != 0u) ||
                                      twoSided ||
                                      nonUniform ||
                                      mirrored ||
                                      (m.ConeCutoff >= 127);

                if (!skipCone)
                {
                    const math::Float3 localAxis
                    {
                        static_cast<float>(m.ConeAxis[0]) / 127.0f,
                        static_cast<float>(m.ConeAxis[1]) / 127.0f,
                        static_cast<float>(m.ConeAxis[2]) / 127.0f,
                    };
                    const float axisLenSq = (localAxis.x * localAxis.x) +
                                            (localAxis.y * localAxis.y) +
                                            (localAxis.z * localAxis.z);

                    if (axisLenSq > 1.0e-6f)
                    {
                        const math::Float3 transformedAxis = TransformVectorCpu(inst, localAxis);
                        const float tLen = std::sqrt((transformedAxis.x * transformedAxis.x) +
                                                     (transformedAxis.y * transformedAxis.y) +
                                                     (transformedAxis.z * transformedAxis.z));
                        const math::Float3 worldAxis
                        {
                            transformedAxis.x / tLen,
                            transformedAxis.y / tLen,
                            transformedAxis.z / tLen,
                        };
                        const float cutoff = static_cast<float>(m.ConeCutoff) / 127.0f;

                        if ((params.Flags & k_ViewFlagOrthoView) != 0u)
                        {
                            const float d = (worldAxis.x * params.CameraOrLightDir[0]) +
                                            (worldAxis.y * params.CameraOrLightDir[1]) +
                                            (worldAxis.z * params.CameraOrLightDir[2]);

                            if (d >= cutoff)
                            {
                                continue;
                            }
                        }
                        else
                        {
                            const float viewDist = std::sqrt((worldCenter.x * worldCenter.x) +
                                                             (worldCenter.y * worldCenter.y) +
                                                             (worldCenter.z * worldCenter.z));
                            const float d = (worldCenter.x * worldAxis.x) +
                                            (worldCenter.y * worldAxis.y) +
                                            (worldCenter.z * worldAxis.z);

                            if (d >= ((cutoff * viewDist) + worldRadius))
                            {
                                continue;
                            }
                        }
                    }
                }

                const uint32_t triCount = m.TriangleCount;

                if (triCount == 0u)
                {
                    continue;
                }

                if ((triCount > params.TriangleBudget) || (totalTris > (params.TriangleBudget - triCount)))
                {
                    ++result.DroppedCount;
                    continue;
                }

                totalTris += triCount;

                if (result.VisibleMeshletCount >= maxVisible)
                {
                    ++result.DroppedCount;
                    continue;
                }

                ++result.VisibleMeshletCount;
                result.BinTriangles[bin] += triCount;
                const uint32_t meshId = scene.PartMeshIds[chunk.PartIndex];
                const uint32_t sourceBase = m.FirstTriangle;

                for (uint32_t t = 0u; t < triCount; ++t)
                {
                    result.TrianglesPerBin[bin].push_back(CanonicalTriangle
                    {
                        .MeshId = meshId,
                        .InstanceId = inst.InstanceId,
                        .SourceTriangle = sourceBase + t,
                    });
                }

                (void)part;
            }
        }

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            std::ranges::sort(result.TrianglesPerBin[b]);
        }

        return result;
    }

    std::array<std::vector<CanonicalTriangle>, k_BinCount> ExtractGpuSortedTriangles(
        const SceneData& scene,
        const MeshletRunOutput& gpu)
    {
        std::array<std::vector<CanonicalTriangle>, k_BinCount> result;
        const uint32_t visibleCount = std::min(gpu.Counters[k_CounterVisibleMeshletCount],
                                               static_cast<uint32_t>(gpu.VisibleMeshlets.size()));

        for (uint32_t s = 0u; s < visibleCount; ++s)
        {
            const VisibleMeshletRecord& rec = gpu.VisibleMeshlets[s];
            const uint32_t bin = rec.BinAndPart >> 16u;
            const uint32_t partIdx = rec.BinAndPart & 0xFFFFu;
            const InstanceRecord& inst = scene.Instances[rec.InstanceIndex];
            const vy::cook::RuntimeMeshletRecord& m = scene.CpuMeshlets[rec.MeshletIndex];
            const uint32_t meshId = scene.PartMeshIds[partIdx];

            for (uint32_t t = 0u; t < m.TriangleCount; ++t)
            {
                result[bin].push_back(CanonicalTriangle
                {
                    .MeshId = meshId,
                    .InstanceId = inst.InstanceId,
                    .SourceTriangle = m.FirstTriangle + t,
                });
            }
        }

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            std::ranges::sort(result[b]);
        }

        return result;
    }

    int32_t CompareTriangleSets(const std::array<std::vector<CanonicalTriangle>, k_BinCount>& cpu,
                                const std::array<std::vector<CanonicalTriangle>, k_BinCount>& gpu,
                                std::string_view label)
    {
        int32_t failures = 0;

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            if (cpu[b] != gpu[b])
            {
                std::cerr << std::format("[FAIL] {}: bin {} mismatch (cpu={} tris, gpu={} tris)\n",
                                         label,
                                         b,
                                         cpu[b].size(),
                                         gpu[b].size());
                ++failures;
            }
        }

        return failures;
    }

    int32_t CountDepthMismatches(std::span<const float> a, std::span<const float> b) noexcept
    {
        int32_t mismatches = 0;
        const size_t count = std::min(a.size(), b.size());

        for (size_t i = 0u; i < count; ++i)
        {
            if (std::memcmp(&a[i], &b[i], sizeof(float)) != 0)
            {
                ++mismatches;
            }
        }

        return mismatches;
    }

    rhi::ResourceFuture<GraphicsResource> UploadBuffer(ResourceContext& resources,
                                                       std::span<const std::byte> bytes,
                                                       BufferUsageBits usage,
                                                       std::string_view name)
    {
        std::vector<std::byte> padded(std::max<size_t>(16u, bytes.size()), std::byte{ 0 });

        if (!bytes.empty())
        {
            std::memcpy(padded.data(), bytes.data(), bytes.size());
        }

        const RhiBufferResourceData initial{ std::span<const std::byte>{ padded }, 0u };
        BufferCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        info.Usage = usage;
        info.Size = padded.size();
        info.Name = name;
        rhi::ResourceFuture<GraphicsResource> future = resources.CreateBuffer(info, std::span{ &initial, 1u });
        (void)resources.Wait(future, k_TimeoutNs);
        return future;
    }

    void DestroyBuffer(ResourceContext& resources, GraphicsResource& resource)
    {
        if (resource)
        {
            [[maybe_unused]] const rhi::FutureState state =
                resources.Wait(resources.DestroyResource(resource), k_TimeoutNs);
            resource = GraphicsResource{};
        }
    }

    void DestroySceneBuffers(ResourceContext& resources, GpuSceneBuffers& gpu)
    {
        auto destroyIfReady = [&resources](rhi::ResourceFuture<GraphicsResource>& future)
        {
            if (future.State() == rhi::FutureState::Created || future.State() == rhi::FutureState::Complete)
            {
                GraphicsResource res = future.Get();
                DestroyBuffer(resources, res);
            }
        };

        destroyIfReady(gpu.ViewParams);
        destroyIfReady(gpu.Parts);
        destroyIfReady(gpu.Lods);
        destroyIfReady(gpu.Instances);
        destroyIfReady(gpu.MaterialTable);
        destroyIfReady(gpu.MeshletsHeap);
        destroyIfReady(gpu.PositionsHeap);
        destroyIfReady(gpu.MeshletVerticesHeap);
        destroyIfReady(gpu.MeshletTrianglesHeap);
        destroyIfReady(gpu.StaticIndices16);
        destroyIfReady(gpu.IndexedParams);
    }

    std::optional<GpuSceneBuffers> UploadScene(ResourceContext& resources,
                                               const SceneData& scene,
                                               const MeshDrawViewParams& params,
                                               std::span<const IndexedDrawParams> indexed_params)
    {
        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV | BufferUsageBits::MeshShaderSRV;

        GpuSceneBuffers gpu{};
        gpu.ViewParams = UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams");
        gpu.Parts = UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts");
        gpu.Lods = UploadBuffer(resources, std::as_bytes(std::span{ scene.Lods }), k_Srv, "Lods");
        gpu.Instances = UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances");
        gpu.MaterialTable = UploadBuffer(resources, std::as_bytes(std::span{ scene.MaterialTable }), k_Srv, "Materials");
        gpu.MeshletsHeap = UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletsWords }), k_Srv, "Meshlets");
        gpu.PositionsHeap = UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions");
        gpu.MeshletVerticesHeap = UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletVerticesWords }), k_Srv, "MeshletVerts");
        gpu.MeshletTrianglesHeap = UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletTrianglesWords }), k_Srv, "MeshletTris");
        gpu.StaticIndices16 = UploadBuffer(resources,
                                           std::as_bytes(std::span{ scene.StaticIndices16 }),
                                           BufferUsageBits::IndexInput,
                                           "StaticIndices16");
        gpu.IndexedParams = UploadBuffer(resources,
                                         std::as_bytes(indexed_params),
                                         k_Srv,
                                         "IndexedParams");

        const bool ok =
            (resources.Wait(gpu.ViewParams, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.Parts, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.Lods, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.Instances, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.MaterialTable, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.MeshletsHeap, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.PositionsHeap, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.MeshletVerticesHeap, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.MeshletTrianglesHeap, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.StaticIndices16, k_TimeoutNs) == rhi::FutureState::Complete) &&
            (resources.Wait(gpu.IndexedParams, k_TimeoutNs) == rhi::FutureState::Complete);

        if (!ok)
        {
            return std::nullopt;
        }

        return gpu;
    }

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

            if (result.Status == loom::TickStatus::NoFrameSlot &&
                !graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs)))
            {
                std::cerr << "WaitForFrameSlot timed out\n";
                return false;
            }

            std::this_thread::yield();
        }

        std::cerr << "TickUntilAllRan timed out\n" << graph.ExplainLastTick();
        return false;
    }

    void PrintDiagnostics(const loom::CollectingSink& sink)
    {
        for (const loom::Diagnostic& diagnostic : sink.Diagnostics())
        {
            std::cerr << std::format("{} {}: {} (pass '{}', resource '{}')\n",
                                     loom::ToString(diagnostic.Code),
                                     loom::ToString(diagnostic.Severity),
                                     loom::SummaryOf(diagnostic.Code),
                                     diagnostic.Pass.Name,
                                     diagnostic.Resource.Name);
        }
    }

    MeshletRunOutput RunMeshletsGraph(HeadlessBoot& boot,
                                      const SceneData& scene,
                                      const MeshDrawViewParams& params,
                                      uint32_t max_chunks,
                                      uint32_t max_visible,
                                      uint32_t max_indices,
                                      bool copy_compute_outputs,
                                      bool copy_depth,
                                      bool enable_timestamps)
    {
        MeshletRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t countersBytes = k_CounterWordCount * sizeof(uint32_t);
        const uint64_t chunksBytes = std::max<uint64_t>(16u, static_cast<uint64_t>(max_chunks) * sizeof(ChunkRecord));
        const uint64_t visibleBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_visible) * sizeof(VisibleMeshletRecord));
        const uint64_t dispatchArgsBytes = k_DispatchArgWordCount * sizeof(uint32_t);
        const uint64_t drawArgsBytes = k_DrawArgWordCount * sizeof(uint32_t);
        const uint64_t indicesBytes = std::max<uint64_t>(4u, static_cast<uint64_t>(max_indices) * sizeof(uint32_t));
        const uint64_t depthBytes = static_cast<uint64_t>(k_DepthSize) * k_DepthSize * sizeof(float);

        const uint64_t readbackTotal = (copy_compute_outputs ? (countersBytes + dispatchArgsBytes + drawArgsBytes + visibleBytes + indicesBytes) : 0u) +
                                       (copy_depth ? depthBytes : 0u);

        GraphicsResource readback{};

        if (readbackTotal > 0u)
        {
            BufferCreateInfo rbInfo{};
            rbInfo.Domain = ResourceDomain::GPUToCPU;
            rbInfo.Usage = BufferUsageBits::TransferDestination;
            rbInfo.Size = readbackTotal;
            rbInfo.Name = "MeshletsReadback";
            auto rbReply = resources.CreateBuffer(rbInfo, {});

            if (resources.Wait(rbReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                out.ValidationOrSinkErrors = 1u;
                return out;
            }

            readback = rbReply.Get();
        }

        CopyRequest copy
        {
            .Readback = readback,
            .CountersBytes = countersBytes,
            .DispatchArgsBytes = dispatchArgsBytes,
            .DrawArgsBytes = drawArgsBytes,
            .VisibleBytes = visibleBytes,
            .IndicesBytes = indicesBytes,
            .DepthBytes = depthBytes,
            .CopyComputeOutputs = copy_compute_outputs,
            .CopyDepth = copy_depth,
            .CountersKey = k_CountersKey,
            .DispatchArgsKey = k_DispatchArgsKey,
            .DrawArgsKey = k_DrawArgsKey,
            .VisibleKey = k_VisibleMeshletsKey,
            .IndicesKey = k_IndicesKey,
            .DepthKey = k_DepthKey,
        };

        loom::GraphBuilder builder{ "MeshletDraw.Graph", "MeshletDraw.Shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_ViewParamsKey, .ByteSize = sizeof(MeshDrawViewParams) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PartsKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Parts) * static_cast<int64_t>(sizeof(MeshPartRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_LodsKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Lods) * static_cast<int64_t>(sizeof(MeshLodRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_InstancesKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Instances) * static_cast<int64_t>(sizeof(InstanceRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MaterialTableKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MaterialTable) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletsHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletsWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PositionsHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.PositionsWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletVerticesHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletVerticesWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletTrianglesHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletTrianglesWords) * static_cast<int64_t>(sizeof(uint32_t))) });

        auto declareBuf = [&builder](loom::ResourceKey<loom::Buffer> key, uint64_t bytes)
        {
            builder.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(static_cast<int64_t>(bytes)),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        declareBuf(k_CountersKey, countersBytes);
        declareBuf(k_ChunksKey, chunksBytes);
        declareBuf(k_VisibleMeshletsKey, visibleBytes);
        declareBuf(k_DispatchArgsKey, dispatchArgsBytes);
        declareBuf(k_DrawArgsKey, drawArgsBytes);
        declareBuf(k_IndicesKey, indicesBytes);

        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_DepthKey,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::Depth32Float,
            .Extent = loom::ExtentSource::Fixed(k_DepthSize, k_DepthSize, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const int32_t instanceGroups =
            std::max(1, (static_cast<int32_t>(scene.Instances.size()) + 63) / 64);
        const int32_t instGroupsX = std::min(instanceGroups, static_cast<int32_t>(k_MaxDispatchX));
        const int32_t instGroupsY = (instanceGroups + static_cast<int32_t>(k_MaxDispatchX) - 1) / static_cast<int32_t>(k_MaxDispatchX);

        constexpr loom::PassKey k_ClearPass{ "MeshDraw.Clear" };
        constexpr loom::PassKey k_Pass1{ "MeshDraw.Pass1Instances" };
        constexpr loom::PassKey k_PrepArgs{ "MeshDraw.PrepPass2Args" };
        constexpr loom::PassKey k_Pass2{ "MeshDraw.Pass2Meshlets" };
        constexpr loom::PassKey k_Pass3{ "MeshDraw.Pass3Arguments" };
        constexpr loom::PassKey k_Pass4{ "MeshDraw.Pass4Indices" };
        constexpr loom::PassKey k_ReadPass{ "MeshDraw.Readback" };

        const int32_t totalPasses = 6 + static_cast<int32_t>(k_BinCount) + ((readbackTotal > 0u) ? 1 : 0);

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            seq.AddDispatch(k_ClearPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "ClearCountersCS");
                pass.Bind("Counters", k_CountersKey, loom::AccessModifier::WriteOnly);
                pass.Bind("DispatchArgs", k_DispatchArgsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(32, 1, 1);
            });

            seq.AddDispatch(k_Pass1, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [instGroupsX, instGroupsY](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "CullInstancesCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Parts", k_PartsKey);
                pass.Bind("Lods", k_LodsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("Chunks", k_ChunksKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(instGroupsX * 64, instGroupsY, 1);
            });

            seq.AddDispatch(k_PrepArgs, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "PrepMeshletArgsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("DispatchArgs", k_DispatchArgsKey);
                pass.DispatchThreads(1, 1, 1);
            });

            seq.AddDispatch(k_Pass2, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "CullMeshletsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("MaterialTable", k_MaterialTableKey);
                pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("Chunks", k_ChunksKey);
                pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(k_DispatchArgsKey, 0);
            });

            seq.AddDispatch(k_Pass3, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "BuildDrawArgsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("DispatchArgs", k_DispatchArgsKey);
                pass.Bind("DrawArgs", k_DrawArgsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            seq.AddDispatch(k_Pass4, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "WriteIndicesCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Parts", k_PartsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                pass.Bind("MeshletTrianglesHeap", k_MeshletTrianglesHeapKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey);
                pass.Bind("Indices", k_IndicesKey, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(k_DispatchArgsKey, 12);
            });

            static constexpr std::array<loom::PassKey, k_BinCount> k_BinPassKeys
            {
                loom::PassKey{ "MeshDraw.Bin0" }, loom::PassKey{ "MeshDraw.Bin1" },
                loom::PassKey{ "MeshDraw.Bin2" }, loom::PassKey{ "MeshDraw.Bin3" },
                loom::PassKey{ "MeshDraw.Bin4" }, loom::PassKey{ "MeshDraw.Bin5" },
                loom::PassKey{ "MeshDraw.Bin6" }, loom::PassKey{ "MeshDraw.Bin7" },
                loom::PassKey{ "MeshDraw.Bin8" }, loom::PassKey{ "MeshDraw.Bin9" },
                loom::PassKey{ "MeshDraw.Bin10" }, loom::PassKey{ "MeshDraw.Bin11" },
            };

            for (uint32_t bin = 0u; bin < k_BinCount; ++bin)
            {
                const bool twoSided = (bin & 1u) != 0u;
                const bool firstBin = (bin == 0u);
                const loom::PassKey binKey = k_BinPassKeys[bin];
                seq.AddDraw(binKey, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [bin, twoSided, firstBin](loom::DrawBuilder& pass)
                {
                    pass.Shaders("MeshDrawRaster", "MeshletDepthVS", "");
                    pass.Bind("ViewParams", k_ViewParamsKey);
                    pass.Bind("Parts", k_PartsKey);
                    pass.Bind("Instances", k_InstancesKey);
                    pass.Bind("PositionsHeap", k_PositionsHeapKey);
                    pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                    pass.Bind("MeshletVerticesHeap", k_MeshletVerticesHeapKey);
                    pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey);
                    pass.Raster(loom::RasterState
                    {
                        .Cull = twoSided ? loom::CullMode::None : loom::CullMode::Back,
                        .Front = loom::FrontFace::CounterClockwise,
                    });
                    pass.Depth(k_DepthKey,
                               firstBin ? loom::DepthLoad::Clear(0.0f) : loom::DepthLoad::Keep(),
                               loom::AttachmentStore::Store,
                               loom::CompareOp::GreaterOrEqual,
                               loom::DepthWrite::Enabled);
                    pass.IndexBuffer(k_IndicesKey, loom::IndexType::UInt32);
                    pass.DrawIndirect(k_DrawArgsKey, static_cast<int64_t>(bin * 20u));
                });
            }

            if (readbackTotal > 0u)
            {
                seq.AddRecord(k_ReadPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [&copy, copy_compute_outputs, copy_depth](loom::RecordBuilder& pass)
                {
                    if (copy_compute_outputs)
                    {
                        pass.Uses(k_CountersKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_DispatchArgsKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_DrawArgsKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_VisibleMeshletsKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_IndicesKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                    }

                    if (copy_depth)
                    {
                        pass.Uses(k_DepthKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
                    }

                    pass.Record(Delegate<void(loom::RecordContext&)>::Create<CopyRequest, &CopyRequest::Record>(&copy));
                });
            }
        };

        builder.AddSequence(k_StepsKey, steps);

        loom::CollectingSink sink;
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
            PrintDiagnostics(sink);
            DestroyBuffer(resources, readback);
            out.ValidationOrSinkErrors = static_cast<uint32_t>(std::max<int32_t>(1, sink.ErrorCount()));
            return out;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = enable_timestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            std::cerr << std::format("Realize failed: {}\n", loom::ToString(realized.error()));
            DestroyBuffer(resources, readback);
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV | BufferUsageBits::MeshShaderSRV;
        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        graph->Supply(k_ViewParamsKey, UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams"));
        graph->Supply(k_PartsKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts"));
        graph->Supply(k_LodsKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Lods }), k_Srv, "Lods"));
        graph->Supply(k_InstancesKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances"));
        graph->Supply(k_MaterialTableKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MaterialTable }), k_Srv, "Materials"));
        graph->Supply(k_MeshletsHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletsWords }), k_Srv, "Meshlets"));
        graph->Supply(k_PositionsHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions"));
        graph->Supply(k_MeshletVerticesHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletVerticesWords }), k_Srv, "MeshletVerts"));
        graph->Supply(k_MeshletTrianglesHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletTrianglesWords }), k_Srv, "MeshletTris"));

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        const bool ran = TickUntilAllRan(*graph, resources, totalPasses);

        if (enable_timestamps && ran)
        {
            for (int32_t f = 0; f < 4; ++f)
            {
                (void)graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
                (void)TickUntilAllRan(*graph, resources, totalPasses);
                out.Timings = graph->LatestTimings();

                if (out.Timings.has_value())
                {
                    break;
                }
            }
        }

        std::array<GraphicsResource, 9> ownedImports
        {
            graph->BufferOf(k_ViewParamsKey),
            graph->BufferOf(k_PartsKey),
            graph->BufferOf(k_LodsKey),
            graph->BufferOf(k_InstancesKey),
            graph->BufferOf(k_MaterialTableKey),
            graph->BufferOf(k_MeshletsHeapKey),
            graph->BufferOf(k_PositionsHeapKey),
            graph->BufferOf(k_MeshletVerticesHeapKey),
            graph->BufferOf(k_MeshletTrianglesHeapKey),
        };
        graph.reset();

        for (GraphicsResource& res : ownedImports)
        {
            DestroyBuffer(resources, res);
        }
        out.ValidationOrSinkErrors = static_cast<uint32_t>(sink.ErrorCount());

        if (!ran || out.ValidationOrSinkErrors != 0u)
        {
            PrintDiagnostics(sink);
            DestroyBuffer(resources, readback);
            return out;
        }

        if (readbackTotal > 0u)
        {
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, readbackTotal, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                DestroyBuffer(resources, readback);
                out.ValidationOrSinkErrors = 1u;
                return out;
            }

            const std::byte* base = static_cast<const std::byte*>(mapReply.Get());
            size_t cursor = 0u;

            if (copy_compute_outputs)
            {
                std::memcpy(out.Counters.data(), base + cursor, countersBytes);
                cursor += static_cast<size_t>(countersBytes);
                std::memcpy(out.DispatchArgs.data(), base + cursor, dispatchArgsBytes);
                cursor += static_cast<size_t>(dispatchArgsBytes);
                std::memcpy(out.DrawArgs.data(), base + cursor, drawArgsBytes);
                cursor += static_cast<size_t>(drawArgsBytes);

                out.VisibleMeshlets.resize(max_visible);
                std::memcpy(out.VisibleMeshlets.data(), base + cursor, visibleBytes);
                cursor += static_cast<size_t>(visibleBytes);

                out.Indices.resize(max_indices);
                std::memcpy(out.Indices.data(), base + cursor, indicesBytes);
                cursor += static_cast<size_t>(indicesBytes);
            }

            if (copy_depth)
            {
                out.DepthPixels.resize(static_cast<size_t>(k_DepthSize) * k_DepthSize);
                std::memcpy(out.DepthPixels.data(), base + cursor, depthBytes);
            }

            [[maybe_unused]] const rhi::FutureState unmapped =
                resources.Wait(resources.UnmapBuffer(readback, readbackTotal, 0u), k_TimeoutNs);
        }

        DestroyBuffer(resources, readback);
        out.Ok = true;
        return out;
    }

    IndexedRunOutput RunIndexedGraph(HeadlessBoot& boot,
                                     const SceneData& scene,
                                     const MeshDrawViewParams& params,
                                     std::span<const IndexedDrawParams> draw_list,
                                     bool enable_timestamps)
    {
        IndexedRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t depthBytes = static_cast<uint64_t>(k_DepthSize) * k_DepthSize * sizeof(float);
        BufferCreateInfo rbInfo{};
        rbInfo.Domain = ResourceDomain::GPUToCPU;
        rbInfo.Usage = BufferUsageBits::TransferDestination;
        rbInfo.Size = depthBytes;
        rbInfo.Name = "IndexedReadback";
        auto rbReply = resources.CreateBuffer(rbInfo, {});

        if (resources.Wait(rbReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        GraphicsResource readback = rbReply.Get();

        CopyRequest copy
        {
            .Readback = readback,
            .DepthBytes = depthBytes,
            .CopyComputeOutputs = false,
            .CopyDepth = true,
            .DepthKey = k_DepthKey,
        };

        loom::GraphBuilder builder{ "IndexedDraw.Graph", "IndexedDraw.Shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_ViewParamsKey, .ByteSize = sizeof(MeshDrawViewParams) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PartsKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Parts) * static_cast<int64_t>(sizeof(MeshPartRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_InstancesKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Instances) * static_cast<int64_t>(sizeof(InstanceRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PositionsHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.PositionsWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_StaticIndices16Key, .ByteSize = std::max<int64_t>(16, std::ssize(scene.StaticIndices16) * static_cast<int64_t>(sizeof(uint16_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_IndexedParamsKey, .ByteSize = std::max<int64_t>(16, std::ssize(draw_list) * static_cast<int64_t>(sizeof(IndexedDrawParams))) });

        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_DepthKey,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::Depth32Float,
            .Extent = loom::ExtentSource::Fixed(k_DepthSize, k_DepthSize, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        // Group consecutive draws sharing (part, lod, cull) into one instanced DrawIndexed pass.
        struct DrawGroup
        {
            uint32_t PartIndex{ 0u };
            uint32_t LodIndex{ 0u };
            uint32_t FirstInstance{ 0u };
            uint32_t InstanceCount{ 0u };
            loom::CullMode Cull{ loom::CullMode::Back };
        };

        std::vector<DrawGroup> groups;

        for (uint32_t i = 0u; i < static_cast<uint32_t>(draw_list.size()); ++i)
        {
            const IndexedDrawParams& d = draw_list[i];
            const InstanceRecord& inst = scene.Instances[d.InstanceIndex];
            const MeshPartRecord& part = scene.Parts[d.PartIndex];
            const uint32_t matEntry = scene.MaterialTable[inst.FirstMaterial + (d.PartIndex - inst.FirstPart)];
            const bool twoSided = IsTwoSided(matEntry);
            const bool mirrored = Determinant3x3(inst) < 0.0f;
            const loom::CullMode cull = twoSided ? loom::CullMode::None
                                                 : (mirrored ? loom::CullMode::Front : loom::CullMode::Back);

            const uint32_t chosenLod = ((params.Flags & k_ViewFlagForceLod) != 0u)
                                           ? std::min(params.ForcedLod, part.LodCount - 1u)
                                           : 0u;

            if (!groups.empty() &&
                groups.back().PartIndex == d.PartIndex &&
                groups.back().LodIndex == chosenLod &&
                groups.back().Cull == cull)
            {
                ++groups.back().InstanceCount;
            }
            else
            {
                groups.push_back(DrawGroup
                {
                    .PartIndex = d.PartIndex,
                    .LodIndex = chosenLod,
                    .FirstInstance = i,
                    .InstanceCount = 1u,
                    .Cull = cull,
                });
            }
        }

        std::vector<std::string> groupNames;
        groupNames.reserve(groups.size());

        for (size_t i = 0u; i < groups.size(); ++i)
        {
            groupNames.push_back(std::format("Indexed.G{}", i));
        }

        const int32_t totalPasses = static_cast<int32_t>(groups.size()) + 1;

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            for (size_t i = 0u; i < groups.size(); ++i)
            {
                const DrawGroup& g = groups[i];
                const MeshPartRecord& part = scene.Parts[g.PartIndex];
                const MeshLodRecord& lod = scene.Lods[part.FirstLod + g.LodIndex];
                const bool first = (i == 0u);
                const loom::PassKey key = loom::PassKey::FromName(builder, groupNames[i]);

                seq.AddDraw(key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [g, part, lod, first](loom::DrawBuilder& pass)
                {
                    pass.Shaders("MeshDrawRaster", "IndexedDepthVS", "");
                    pass.Bind("ViewParams", k_ViewParamsKey);
                    pass.Bind("Parts", k_PartsKey);
                    pass.Bind("Instances", k_InstancesKey);
                    pass.Bind("PositionsHeap", k_PositionsHeapKey);
                    pass.Bind("IndexedParams", k_IndexedParamsKey);
                    pass.Raster(loom::RasterState
                    {
                        .Cull = g.Cull,
                        .Front = loom::FrontFace::CounterClockwise,
                    });
                    pass.Depth(k_DepthKey,
                               first ? loom::DepthLoad::Clear(0.0f) : loom::DepthLoad::Keep(),
                               loom::AttachmentStore::Store,
                               loom::CompareOp::GreaterOrEqual,
                               loom::DepthWrite::Enabled);
                    pass.IndexBuffer(k_StaticIndices16Key, loom::IndexType::UInt16);
                    pass.DrawIndexed(static_cast<int32_t>(lod.IndexCount),
                                     static_cast<int32_t>(g.InstanceCount),
                                     static_cast<int32_t>(part.IndexBase + lod.FirstIndex),
                                     0,
                                     static_cast<int32_t>(g.FirstInstance));
                });
            }

            seq.AddRecord(loom::PassKey{ "Indexed.Readback" },
                          loom::RunPolicy::EveryFrame,
                          loom::QueueAffinity::Graphics,
                          [&copy](loom::RecordBuilder& pass)
                          {
                              pass.Uses(k_DepthKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
                              pass.Record(Delegate<void(loom::RecordContext&)>::Create<CopyRequest, &CopyRequest::Record>(&copy));
                          });
        };

        builder.AddSequence(k_StepsKey, steps);

        loom::CollectingSink sink;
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
            PrintDiagnostics(sink);
            DestroyBuffer(resources, readback);
            out.ValidationOrSinkErrors = static_cast<uint32_t>(std::max<int32_t>(1, sink.ErrorCount()));
            return out;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = enable_timestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            DestroyBuffer(resources, readback);
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV | BufferUsageBits::MeshShaderSRV;
        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        graph->Supply(k_ViewParamsKey, UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams"));
        graph->Supply(k_PartsKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts"));
        graph->Supply(k_InstancesKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances"));
        graph->Supply(k_PositionsHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions"));
        graph->Supply(k_StaticIndices16Key, UploadBuffer(resources, std::as_bytes(std::span{ scene.StaticIndices16 }), BufferUsageBits::IndexInput, "StaticIndices16"));
        graph->Supply(k_IndexedParamsKey, UploadBuffer(resources, std::as_bytes(draw_list), k_Srv, "IndexedParams"));

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        const bool ran = TickUntilAllRan(*graph, resources, totalPasses);

        if (enable_timestamps && ran)
        {
            for (int32_t f = 0; f < 4; ++f)
            {
                (void)graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
                (void)TickUntilAllRan(*graph, resources, totalPasses);
                out.Timings = graph->LatestTimings();

                if (out.Timings.has_value())
                {
                    break;
                }
            }
        }

        std::array<GraphicsResource, 6> ownedImports
        {
            graph->BufferOf(k_ViewParamsKey),
            graph->BufferOf(k_PartsKey),
            graph->BufferOf(k_InstancesKey),
            graph->BufferOf(k_PositionsHeapKey),
            graph->BufferOf(k_StaticIndices16Key),
            graph->BufferOf(k_IndexedParamsKey),
        };
        graph.reset();

        for (GraphicsResource& res : ownedImports)
        {
            DestroyBuffer(resources, res);
        }
        out.ValidationOrSinkErrors = static_cast<uint32_t>(sink.ErrorCount());

        if (!ran || out.ValidationOrSinkErrors != 0u)
        {
            PrintDiagnostics(sink);
            DestroyBuffer(resources, readback);
            return out;
        }

        rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, depthBytes, 0u);

        if (resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete)
        {
            out.DepthPixels.resize(static_cast<size_t>(k_DepthSize) * k_DepthSize);
            std::memcpy(out.DepthPixels.data(), mapReply.Get(), depthBytes);
            [[maybe_unused]] const rhi::FutureState unmapped =
                resources.Wait(resources.UnmapBuffer(readback, depthBytes, 0u), k_TimeoutNs);
            out.Ok = true;
        }

        DestroyBuffer(resources, readback);
        return out;
    }

    MeshShaderRunOutput RunMeshShaderGraph(HeadlessBoot& boot,
                                           const SceneData& scene,
                                           const MeshDrawViewParams& params,
                                           uint32_t max_chunks,
                                           uint32_t max_visible,
                                           bool enable_timestamps)
    {
        MeshShaderRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t countersBytes = k_CounterWordCount * sizeof(uint32_t);
        const uint64_t chunksBytes = std::max<uint64_t>(16u, static_cast<uint64_t>(max_chunks) * sizeof(ChunkRecord));
        const uint64_t visibleBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_visible) * sizeof(VisibleMeshletRecord));
        const uint64_t dispatchArgsBytes = k_DispatchArgWordCount * sizeof(uint32_t);
        const uint64_t drawArgsBytes = k_DrawArgWordCount * sizeof(uint32_t);

        loom::GraphBuilder builder{ "MeshShaderDraw.Graph", "MeshShaderDraw.Shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_ViewParamsKey, .ByteSize = sizeof(MeshDrawViewParams) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PartsKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Parts) * static_cast<int64_t>(sizeof(MeshPartRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_LodsKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Lods) * static_cast<int64_t>(sizeof(MeshLodRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_InstancesKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.Instances) * static_cast<int64_t>(sizeof(InstanceRecord))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MaterialTableKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MaterialTable) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletsHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletsWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_PositionsHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.PositionsWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletVerticesHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletVerticesWords) * static_cast<int64_t>(sizeof(uint32_t))) });
        builder.Import(loom::BufferImportDeclaration{ .Key = k_MeshletTrianglesHeapKey, .ByteSize = std::max<int64_t>(16, std::ssize(scene.MeshletTrianglesWords) * static_cast<int64_t>(sizeof(uint32_t))) });

        auto declareBuf = [&builder](loom::ResourceKey<loom::Buffer> key, uint64_t bytes)
        {
            builder.Declare(loom::BufferDeclaration
            {
                .Key = key,
                .Lifetime = loom::ResourceLifetime::Frame,
                .Size = loom::SizeSource::Bytes(static_cast<int64_t>(bytes)),
                .Cpu = loom::CpuAccess::None,
                .HistoryDepth = 0,
                .NoHistoryAction = loom::OnNoHistory::Invalid,
            });
        };

        declareBuf(k_CountersKey, countersBytes);
        declareBuf(k_ChunksKey, chunksBytes);
        declareBuf(k_VisibleMeshletsKey, visibleBytes);
        declareBuf(k_DispatchArgsKey, dispatchArgsBytes);
        declareBuf(k_DrawArgsKey, drawArgsBytes);

        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_DepthKey,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::Depth32Float,
            .Extent = loom::ExtentSource::Fixed(k_DepthSize, k_DepthSize, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const int32_t instanceGroups =
            std::max(1, (static_cast<int32_t>(scene.Instances.size()) + 63) / 64);
        const int32_t instGroupsX = std::min(instanceGroups, static_cast<int32_t>(k_MaxDispatchX));
        const int32_t instGroupsY = (instanceGroups + static_cast<int32_t>(k_MaxDispatchX) - 1) / static_cast<int32_t>(k_MaxDispatchX);

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            seq.AddDispatch(loom::PassKey{ "MS.Clear" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "ClearCountersCS");
                pass.Bind("Counters", k_CountersKey, loom::AccessModifier::WriteOnly);
                pass.Bind("DispatchArgs", k_DispatchArgsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(32, 1, 1);
            });

            seq.AddDispatch(loom::PassKey{ "MS.Pass1" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [instGroupsX, instGroupsY](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "CullInstancesCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Parts", k_PartsKey);
                pass.Bind("Lods", k_LodsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("Chunks", k_ChunksKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(instGroupsX * 64, instGroupsY, 1);
            });

            seq.AddDispatch(loom::PassKey{ "MS.PrepArgs" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "PrepMeshletArgsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("DispatchArgs", k_DispatchArgsKey);
                pass.DispatchThreads(1, 1, 1);
            });

            seq.AddDispatch(loom::PassKey{ "MS.Pass2" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "CullMeshletsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("MaterialTable", k_MaterialTableKey);
                pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("Chunks", k_ChunksKey);
                pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchIndirect(k_DispatchArgsKey, 0);
            });

            seq.AddDispatch(loom::PassKey{ "MS.Pass3" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DispatchBuilder& pass)
            {
                pass.Shader("MeshDrawKernels", "BuildDrawArgsCS");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Bind("DispatchArgs", k_DispatchArgsKey);
                pass.Bind("DrawArgs", k_DrawArgsKey, loom::AccessModifier::WriteOnly);
                pass.DispatchThreads(1, 1, 1);
            });

            seq.AddDraw(loom::PassKey{ "MS.Draw" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, [](loom::DrawBuilder& pass)
            {
                pass.MeshShaders("MeshDrawRaster", "", "MeshletDrawMS", "");
                pass.Bind("ViewParams", k_ViewParamsKey);
                pass.Bind("Parts", k_PartsKey);
                pass.Bind("Instances", k_InstancesKey);
                pass.Bind("PositionsHeap", k_PositionsHeapKey);
                pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                pass.Bind("MeshletVerticesHeap", k_MeshletVerticesHeapKey);
                pass.Bind("MeshletTrianglesHeap", k_MeshletTrianglesHeapKey);
                pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey);
                pass.Bind("Counters", k_CountersKey);
                pass.Raster(loom::RasterState
                {
                    .Cull = loom::CullMode::Back,
                    .Front = loom::FrontFace::CounterClockwise,
                });
                pass.Depth(k_DepthKey,
                           loom::DepthLoad::Clear(0.0f),
                           loom::AttachmentStore::Store,
                           loom::CompareOp::GreaterOrEqual,
                           loom::DepthWrite::Enabled);
                pass.DrawMeshTasksIndirect(k_DispatchArgsKey, 24);
            });
        };

        builder.AddSequence(k_StepsKey, steps);

        loom::CollectingSink sink;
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
            PrintDiagnostics(sink);
            out.ValidationOrSinkErrors = static_cast<uint32_t>(std::max<int32_t>(1, sink.ErrorCount()));
            return out;
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = resources,
            .Device = device,
            .FrameSlots = k_FrameSlots,
            .Timestamps = enable_timestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
            .Aliasing = loom::MemoryAliasing::On,
            .Sink = sink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV | BufferUsageBits::MeshShaderSRV;
        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        graph->Supply(k_ViewParamsKey, UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams"));
        graph->Supply(k_PartsKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts"));
        graph->Supply(k_LodsKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Lods }), k_Srv, "Lods"));
        graph->Supply(k_InstancesKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances"));
        graph->Supply(k_MaterialTableKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MaterialTable }), k_Srv, "Materials"));
        graph->Supply(k_MeshletsHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletsWords }), k_Srv, "Meshlets"));
        graph->Supply(k_PositionsHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions"));
        graph->Supply(k_MeshletVerticesHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletVerticesWords }), k_Srv, "MeshletVerts"));
        graph->Supply(k_MeshletTrianglesHeapKey, UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletTrianglesWords }), k_Srv, "MeshletTris"));

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        const bool ran = TickUntilAllRan(*graph, resources, 6);

        if (enable_timestamps && ran)
        {
            for (int32_t f = 0; f < 4; ++f)
            {
                (void)graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
                (void)TickUntilAllRan(*graph, resources, 6);
                out.Timings = graph->LatestTimings();

                if (out.Timings.has_value())
                {
                    break;
                }
            }
        }

        std::array<GraphicsResource, 9> ownedImports
        {
            graph->BufferOf(k_ViewParamsKey),
            graph->BufferOf(k_PartsKey),
            graph->BufferOf(k_LodsKey),
            graph->BufferOf(k_InstancesKey),
            graph->BufferOf(k_MaterialTableKey),
            graph->BufferOf(k_MeshletsHeapKey),
            graph->BufferOf(k_PositionsHeapKey),
            graph->BufferOf(k_MeshletVerticesHeapKey),
            graph->BufferOf(k_MeshletTrianglesHeapKey),
        };
        graph.reset();

        for (GraphicsResource& res : ownedImports)
        {
            DestroyBuffer(resources, res);
        }
        out.ValidationOrSinkErrors = static_cast<uint32_t>(sink.ErrorCount());
        out.Ok = ran && (out.ValidationOrSinkErrors == 0u);
        return out;
    }

    std::vector<IndexedDrawParams> BuildIndexedDrawList(const SceneData& scene,
                                                        const MeshDrawViewParams& params)
    {
        std::vector<IndexedDrawParams> list;

        for (uint32_t i = 0u; i < params.InstanceCount; ++i)
        {
            const InstanceRecord& inst = scene.Instances[i];

            for (uint32_t lp = 0u; lp < inst.PartCount; ++lp)
            {
                list.push_back(IndexedDrawParams
                {
                    .InstanceIndex = i,
                    .PartIndex = inst.FirstPart + lp,
                });
            }
        }

        return list;
    }

    int32_t RunChecks(HeadlessBoot& boot)
    {
        int32_t failures = 0;
        ResourceContext& resources = boot.Gpu.Resources();

        // Build base multi-class scene with mixed scales (including mirrored and non-uniform).
        SceneData scene{};
        const std::optional<PackedMeshMeta> sphere =
            AppendCookedMeshToScene(scene, BuildGeneratedSphereCooked(12, 16), 0u);

        if (!sphere.has_value())
        {
            return 1;
        }

        const std::array<vy::cook::MaterialClass, 6> classes
        {
            vy::cook::MaterialClass::StandardOpaque,
            vy::cook::MaterialClass::StandardMask,
            vy::cook::MaterialClass::FoliageOpaque,
            vy::cook::MaterialClass::FoliageMask,
            vy::cook::MaterialClass::UnlitOpaque,
            vy::cook::MaterialClass::UnlitMask,
        };

        for (uint32_t i = 0u; i < 12u; ++i)
        {
            const uint32_t matEntry = PackMaterialEntry(classes[i % 6u], (i % 2u) == 1u);
            scene.MaterialTable.push_back(matEntry);
            const float x = (static_cast<float>(i % 4u) - 1.5f) * 2.5f;
            const float y = (static_cast<float>(i / 4u) - 1.0f) * 2.5f;
            const float z = -6.0f - (static_cast<float>(i % 3u) * 1.5f);

            math::Float3 scale{ 1.0f, 1.0f, 1.0f };

            if (i == 2u)
            {
                scale = math::Float3{ -1.0f, 1.0f, 1.0f }; // mirrored
            }
            else if (i == 5u)
            {
                scale = math::Float3{ 1.3f, 0.7f, 1.0f }; // non-uniform
            }

            scene.Instances.push_back(MakeInstance(0u,
                                                   *sphere,
                                                   math::Float3{ x, y, z },
                                                   scale,
                                                   i,
                                                   i));
        }

        // Check 1: CPU vs GPU sorted triangles per bin with culling on.
        {
            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -8.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_DepthSize);
            params.InstanceCount = static_cast<uint32_t>(scene.Instances.size());
            params.MaxChunks = 1024u;
            params.MaxVisibleMeshlets = 4096u;
            params.TriangleBudget = k_DefaultTriangleBudget;

            const CpuReferenceResult cpu = RunCpuReference(scene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, true, true, false);

            if (!gpuOut.Ok)
            {
                std::cerr << "[FAIL] Check 1: GPU run failed\n";
                ++failures;
            }
            else
            {
                const int32_t triErr = CompareTriangleSets(cpu.TrianglesPerBin, ExtractGpuSortedTriangles(scene, gpuOut), "Check 1");
                const bool droppedZero = (gpuOut.Counters[k_CounterDroppedCount] == 0u) && (cpu.DroppedCount == 0u);
                std::cout << std::format("[Check 1] CPU vs GPU sorted triangles: {} visible meshlets, dropped={}, {}\n",
                                         gpuOut.Counters[k_CounterVisibleMeshletCount],
                                         gpuOut.Counters[k_CounterDroppedCount],
                                         (triErr == 0 && droppedZero) ? "PASS" : "FAIL");
                failures += triErr + (droppedZero ? 0 : 1);
            }
        }

        // Check 2: All culling off, triangles match static index buffer at same LOD (LOD 0).
        {
            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -8.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_DepthSize);
            params.InstanceCount = static_cast<uint32_t>(scene.Instances.size());
            params.MaxChunks = 1024u;
            params.MaxVisibleMeshlets = 4096u;
            params.TriangleBudget = k_DefaultTriangleBudget;
            params.Flags = k_ViewFlagDisableFrustumCull | k_ViewFlagDisableConeCull | k_ViewFlagForceLod;
            params.ForcedLod = 0u;

            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, true, false, false);

            uint64_t expectedStaticTris = 0u;

            for (const InstanceRecord& inst : scene.Instances)
            {
                const MeshPartRecord& part = scene.Parts[inst.FirstPart];
                const MeshLodRecord& lod = scene.Lods[part.FirstLod];
                expectedStaticTris += lod.IndexCount / 3u;
            }

            uint64_t gotTris = 0u;

            for (uint32_t b = 0u; b < k_BinCount; ++b)
            {
                gotTris += gpuOut.Counters[k_CounterBinTrianglesBase + b];
            }

            const bool ok = gpuOut.Ok && (gotTris == expectedStaticTris) && (gpuOut.Counters[k_CounterDroppedCount] == 0u);
            std::cout << std::format("[Check 2] Culling off vs static LOD0: got={} tris, expected={} tris, {}\n",
                                     gotTris,
                                     expectedStaticTris,
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 3 & 4b: Pixel-for-pixel depth parity Indexed vs Meshlets (and mirrored swap fault).
        {
            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -8.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_DepthSize);
            params.InstanceCount = static_cast<uint32_t>(scene.Instances.size());
            params.MaxChunks = 1024u;
            params.MaxVisibleMeshlets = 4096u;
            params.TriangleBudget = k_DefaultTriangleBudget;
            params.Flags = k_ViewFlagForceLod; // culling ON (frustum + cone)
            params.ForcedLod = 0u;

            const std::vector<IndexedDrawParams> drawList = BuildIndexedDrawList(scene, params);
            const IndexedRunOutput idxOut = RunIndexedGraph(boot, scene, params, drawList, false);
            const MeshletRunOutput meshOut = RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, false, true, false);

            const int32_t mismatches = CountDepthMismatches(idxOut.DepthPixels, meshOut.DepthPixels);
            const bool ok = idxOut.Ok && meshOut.Ok && (mismatches == 0);
            std::cout << std::format("[Check 3] Depth parity Indexed vs Meshlets (culling ON): {} mismatched pixels, {}\n",
                                     mismatches,
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;

            // Check 4b: Planted fault - disable mirrored swap on scene containing mirrored instance.
            MeshDrawViewParams faultParams = params;
            faultParams.Flags |= k_ViewFlagDisableMirroredSwap;
            const MeshletRunOutput faultOut = RunMeshletsGraph(boot, scene, faultParams, faultParams.MaxChunks, faultParams.MaxVisibleMeshlets, 100000u, false, true, false);

            const int32_t faultMismatches = CountDepthMismatches(idxOut.DepthPixels, faultOut.DepthPixels);
            const bool faultCaught = faultOut.Ok && (faultMismatches > 0);
            std::cout << std::format("[Check 4b] Planted fault (DisableMirroredSwap): {} mismatched pixels, {}\n",
                                     faultMismatches,
                                     faultCaught ? "PASS (fault caught)" : "FAIL");
            failures += faultCaught ? 0 : 1;
        }

        // Check 4a: Planted fault - 1,000-triangle budget reports Dropped > 0 with 0 validation errors.
        {
            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -8.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_DepthSize);
            params.InstanceCount = static_cast<uint32_t>(scene.Instances.size());
            params.MaxChunks = 1024u;
            params.MaxVisibleMeshlets = 4096u;
            params.TriangleBudget = 1000u;

            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 3000u, true, false, false);

            const bool ok = gpuOut.Ok && (gpuOut.Counters[k_CounterDroppedCount] > 0u) && (gpuOut.ValidationOrSinkErrors == 0u);
            std::cout << std::format("[Check 4a] Planted fault (1000-tri budget): dropped={}, errors={}, {}\n",
                                     gpuOut.Counters[k_CounterDroppedCount],
                                     gpuOut.ValidationOrSinkErrors,
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 5a: 1-meshlet scene.
        {
            SceneData oneScene{};
            const std::optional<PackedMeshMeta> tri = AppendCookedMeshToScene(oneScene, BuildSingleTriangleCooked(), 0u);

            if (!tri.has_value())
            {
                return 1;
            }

            oneScene.MaterialTable.push_back(PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));
            oneScene.Instances.push_back(MakeInstance(0u, *tri, math::Float3{ 0.0f, 0.0f, -3.0f }, math::Float3{ 1.0f, 1.0f, 1.0f }, 0u, 0u));

            MeshDrawViewParams params{};
            FillCameraViewParams(params, math::Float3{ 0.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, -3.0f }, 1.0f, 1.0f, 0.1f, k_DepthSize);
            params.InstanceCount = 1u;
            params.MaxChunks = 16u;
            params.MaxVisibleMeshlets = 16u;
            params.TriangleBudget = k_DefaultTriangleBudget;

            const CpuReferenceResult cpu = RunCpuReference(oneScene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot, oneScene, params, params.MaxChunks, params.MaxVisibleMeshlets, 32u, true, false, false);

            const bool ok = gpuOut.Ok &&
                            (gpuOut.Counters[k_CounterVisibleMeshletCount] == 1u) &&
                            (gpuOut.Counters[k_CounterDroppedCount] == 0u) &&
                            (CompareTriangleSets(cpu.TrianglesPerBin, ExtractGpuSortedTriangles(oneScene, gpuOut), "Check 5a") == 0);
            std::cout << std::format("[Check 5a] 1-meshlet scene: visible={}, dropped={}, {}\n",
                                     gpuOut.Counters[k_CounterVisibleMeshletCount],
                                     gpuOut.Counters[k_CounterDroppedCount],
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 5b: > 65,535 visible meshlets (2D dispatch, 10M triangle budget).
        {
            constexpr uint32_t k_ManyInstances = 66048u; // 66,048 visible meshlets -> Y = 65 groups
            SceneData bigScene{};
            const std::optional<PackedMeshMeta> tri = AppendCookedMeshToScene(bigScene, BuildSingleTriangleCooked(), 0u);

            if (!tri.has_value())
            {
                return 1;
            }

            bigScene.MaterialTable.reserve(k_ManyInstances);
            bigScene.Instances.reserve(k_ManyInstances);

            for (uint32_t i = 0u; i < k_ManyInstances; ++i)
            {
                bigScene.MaterialTable.push_back(PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, true));
                const float x = (static_cast<float>(i % 256u) - 128.0f) * 0.02f;
                const float y = (static_cast<float>(i / 256u) - 128.0f) * 0.02f;
                bigScene.Instances.push_back(MakeInstance(0u, *tri, math::Float3{ x, y, -10.0f }, math::Float3{ 1.0f, 1.0f, 1.0f }, i, i));
            }

            MeshDrawViewParams params{};
            FillCameraViewParams(params, math::Float3{ 0.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, -10.0f }, 1.2f, 1.0f, 0.1f, k_DepthSize);
            params.InstanceCount = k_ManyInstances;
            params.MaxChunks = k_ManyInstances;
            params.MaxVisibleMeshlets = k_MaxVisibleMeshletsLimit;
            params.TriangleBudget = 10'000'000u;
            params.Flags = k_ViewFlagDisableFrustumCull | k_ViewFlagDisableConeCull;

            const CpuReferenceResult cpu = RunCpuReference(bigScene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot, bigScene, params, params.MaxChunks, params.MaxVisibleMeshlets, k_ManyInstances * 3u, true, false, false);

            const bool ok = gpuOut.Ok &&
                            (gpuOut.Counters[k_CounterVisibleMeshletCount] == k_ManyInstances) &&
                            (gpuOut.Counters[k_CounterDroppedCount] == 0u) &&
                            (gpuOut.DispatchArgs[4] > 1u) &&
                            (cpu.VisibleMeshletCount == k_ManyInstances);
            std::cout << std::format("[Check 5b] >65535 visible meshlets: visible={}, dispatchY={}, dropped={}, {}\n",
                                     gpuOut.Counters[k_CounterVisibleMeshletCount],
                                     gpuOut.DispatchArgs[4],
                                     gpuOut.Counters[k_CounterDroppedCount],
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        return failures;
    }

    void PrintTimings(std::string_view label, const std::optional<rhi::GpuTimingBlock>& timings)
    {
        if (!timings.has_value())
        {
            std::cout << std::format("  {}: total=n/a (no timestamp block collected)\n", label);
            return;
        }

        double totalMs = static_cast<double>(timings->TopLevelNanoseconds) * 1.0e-6;
        std::cout << std::format("  {}: topLevel={:.4f} ms ({} scopes)\n",
                                 label,
                                 totalMs,
                                 timings->Timings.size());
    }

    int32_t RunMeasurements(HeadlessBoot& boot, bool supports_mesh_shader)
    {
        ResourceContext& resources = boot.Gpu.Resources();
#ifdef NDEBUG
        constexpr std::string_view k_Config = "Release/RelWithDebInfo";
#else
        constexpr std::string_view k_Config = "Debug";
#endif
        std::cout << std::format("\n=== Measurements (build={}, generated meshes - NO winner picked) ===\n", k_Config);
        std::cout << "Note: GPU times use Loom PassTimestamps::On (widens barriers per Loom README).\n";
        std::cout << "Note: VS invocations/triangle = n/a (Loom public API does not expose pipeline-statistics scopes).\n";

        SceneData baseMeshScene{};
        const std::optional<PackedMeshMeta> sphere =
            AppendCookedMeshToScene(baseMeshScene, BuildGeneratedSphereCooked(16, 32), 0u);

        if (!sphere.has_value())
        {
            return 1;
        }

        const uint32_t trisPerInstance = baseMeshScene.Lods[0].IndexCount / 3u;

        struct BenchConfig
        {
            std::string_view Name;
            uint32_t TargetTris;
            float CameraDist;
        };

        const std::array<BenchConfig, 4> configs
        {
            BenchConfig{ "1M-near", 1'000'000u, 15.0f },
            BenchConfig{ "1M-far", 1'000'000u, 120.0f },
            BenchConfig{ "10M-near", 10'000'000u, 25.0f },
            BenchConfig{ "10M-far", 10'000'000u, 180.0f },
        };

        for (const BenchConfig& cfg : configs)
        {
            const uint32_t instanceCount = std::max(1u, cfg.TargetTris / trisPerInstance);
            SceneData scene = baseMeshScene;
            scene.MaterialTable.assign(instanceCount, PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));
            scene.Instances.reserve(instanceCount);
            const uint32_t gridSide = static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(instanceCount))));

            for (uint32_t i = 0u; i < instanceCount; ++i)
            {
                const float x = (static_cast<float>(i % gridSide) - (static_cast<float>(gridSide) * 0.5f)) * 2.5f;
                const float y = (static_cast<float>(i / gridSide) - (static_cast<float>(gridSide) * 0.5f)) * 2.5f;
                scene.Instances.push_back(MakeInstance(0u, *sphere, math::Float3{ x, y, -cfg.CameraDist }, math::Float3{ 1.0f, 1.0f, 1.0f }, i, i));
            }

            MeshDrawViewParams params{};
            FillCameraViewParams(params, math::Float3{ 0.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, -cfg.CameraDist }, 1.0f, 1.0f, 0.1f, k_DepthSize);
            params.InstanceCount = instanceCount;
            params.MaxChunks = instanceCount * 2u;
            params.MaxVisibleMeshlets = k_MaxVisibleMeshletsLimit;
            params.TriangleBudget = 12'000'000u;

            const std::vector<IndexedDrawParams> drawList = BuildIndexedDrawList(scene, params);
            std::cout << std::format("\n[Bench {}] instances={} sourceTris={}\n",
                                     cfg.Name,
                                     instanceCount,
                                     static_cast<uint64_t>(instanceCount) * trisPerInstance);

            const IndexedRunOutput idxOut = RunIndexedGraph(boot, scene, params, drawList, true);
            PrintTimings("Indexed", idxOut.Timings);

            const MeshletRunOutput meshOut = RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 12'000'000u * 3u, false, false, true);
            PrintTimings("Meshlets", meshOut.Timings);

            if (supports_mesh_shader)
            {
                const MeshShaderRunOutput msOut = RunMeshShaderGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, true);
                PrintTimings("MeshShaders", msOut.Timings);
            }
            else
            {
                std::cout << "  MeshShaders: n/a (device does not support MeshShader)\n";
            }
        }

        return 0;
    }

    std::vector<bootstrap::Need> TestNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Wanted));
        return needs;
    }
} // namespace
