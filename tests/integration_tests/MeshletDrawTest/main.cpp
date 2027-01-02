#include "CommandBuffer.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "Device.hpp"
#include "DeviceCapability.hpp"
#include "DeviceConfig.hpp"
#include "DeviceRequirements.hpp"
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
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiFlags.hpp"
#include "RhiResourceFlags.hpp"
#include "RhiSystem.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "SpineNeeds.hpp"
#include "containers/DenseHashMap.hpp"
#include "core/RhiTypes.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "profiling/GpuTiming.hpp"
#include "utility/Delegate.hpp"
#include "verity/cook/AssetCookRules.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <numbers>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
    constexpr uint64_t k_TimeoutNs = 30'000'000'000ull;
    constexpr int32_t k_FrameSlots = 2;
    constexpr int32_t k_CheckDepthSize = 128;
    constexpr int32_t k_SmokeSize = 256;
    constexpr int32_t k_BenchWidth = 2560;
    constexpr int32_t k_BenchHeight = 1440;
    constexpr int32_t k_BenchWarmupFrames = 16;
    constexpr int32_t k_BenchMeasureFrames = 64;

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

    constexpr uint32_t k_CounterVisibleMeshletCount = 1u;
    constexpr uint32_t k_CounterDroppedCount = 3u;
    constexpr uint32_t k_CounterBinTrianglesBase = 4u;

    constexpr uint32_t k_PartIndexMask = 0x0FFFFFFFu;
    constexpr uint32_t k_BinShift = 28u;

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

    struct IndexedDrawEntry
    {
        IndexedDrawParams Params{};
        uint32_t LodIndex{ 0u };
        loom::CullMode Cull{ loom::CullMode::Back };
    };

    struct IndexedDrawList
    {
        std::vector<IndexedDrawEntry> Entries;
        uint64_t TotalTriangles{ 0u };
    };

    struct DrawGroup
    {
        uint32_t PartIndex{ 0u };
        uint32_t LodIndex{ 0u };
        uint32_t FirstInstance{ 0u };
        uint32_t InstanceCount{ 0u };
        loom::CullMode Cull{ loom::CullMode::Back };
    };

    struct CanonicalTriangle
    {
        uint32_t MeshId{ 0u };
        uint32_t InstanceId{ 0u };
        uint32_t PartIndex{ 0u };
        uint32_t V0{ 0u };
        uint32_t V1{ 0u };
        uint32_t V2{ 0u };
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

    struct SceneStreamBases
    {
        uint32_t PosBaseVertex{ 0u };
        uint32_t AttrBaseVertex{ 0u };
        uint32_t MeshletBase{ 0u };
        uint32_t MvBase16{ 0u };
        uint32_t MvBase32{ 0u };
        uint32_t TriBase{ 0u };
        uint32_t StaticIndexBase16{ 0u };
        uint32_t StaticIndexBase32{ 0u };
    };

    struct SceneData
    {
        std::vector<uint32_t> MeshletsWords;
        std::vector<uint32_t> PositionsWords;
        std::vector<uint32_t> AttributesWords;
        std::vector<uint32_t> MeshletVerticesWords;
        std::vector<uint32_t> MeshletTrianglesWords;
        std::vector<uint16_t> StaticIndices16;
        std::vector<uint32_t> StaticIndices32;
        std::vector<MeshPartRecord> Parts;
        std::vector<MeshLodRecord> Lods;
        std::vector<InstanceRecord> Instances;
        std::vector<uint32_t> MaterialTable;
        std::vector<uint32_t> PartMeshIds;
        std::vector<PackedMeshMeta> Meshes;
        std::vector<vy::cook::RuntimeMeshletRecord> CpuMeshlets;
        std::vector<uint32_t> CpuMeshletTriangles;
    };

    struct ScopeMedian
    {
        std::string Name;
        double MedianMs{ 0.0 };
    };

    struct TimingSummary
    {
        int32_t SampleCount{ 0 };
        double TopLevelMedianMs{ 0.0 };
        std::vector<ScopeMedian> Scopes;
    };

    enum class ComputeReadbackMode : uint8_t
    {
        Invalid = 0,
        None,
        CountersOnly,
        Full,
    };

    struct RunOptions
    {
        int32_t DepthWidth{ k_CheckDepthSize };
        int32_t DepthHeight{ k_CheckDepthSize };
        ComputeReadbackMode ComputeReadback{ ComputeReadbackMode::None };
        bool CopyDepth{ false };
        bool EnableTimestamps{ false };
        int32_t WarmupFrames{ 0 };
        int32_t MeasureFrames{ 1 };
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
        std::optional<TimingSummary> Timings;
    };

    struct IndexedRunOutput
    {
        bool Ok{ false };
        uint32_t ValidationOrSinkErrors{ 0u };
        std::vector<float> DepthPixels;
        std::optional<TimingSummary> Timings;
    };

    struct MeshShaderRunOutput
    {
        bool Ok{ false };
        uint32_t ValidationOrSinkErrors{ 0u };
        std::array<uint32_t, k_CounterWordCount> Counters{};
        std::optional<TimingSummary> Timings;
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
        int32_t DepthWidth{ k_CheckDepthSize };
        int32_t DepthHeight{ k_CheckDepthSize };
        ComputeReadbackMode ComputeReadback{ ComputeReadbackMode::None };
        bool CopyDepth{ false };
        loom::ResourceKey<loom::Buffer> CountersKey{ "MeshDraw.Counters" };
        loom::ResourceKey<loom::Buffer> DispatchArgsKey{ "MeshDraw.DispatchArgs" };
        loom::ResourceKey<loom::Buffer> DrawArgsKey{ "MeshDraw.DrawArgs" };
        loom::ResourceKey<loom::Buffer> VisibleKey{ "MeshDraw.VisibleMeshlets" };
        loom::ResourceKey<loom::Buffer> IndicesKey{ "MeshDraw.Indices" };
        loom::ResourceKey<loom::Image> DepthKey{ "MeshDraw.Depth" };

        void Record(loom::RecordContext& context) const;
    };

    constexpr loom::ResourceKey<loom::Buffer> k_ViewParamsKey{ "MeshDraw.ViewParams" };
    constexpr loom::ResourceKey<loom::Buffer> k_PartsKey{ "MeshDraw.Parts" };
    constexpr loom::ResourceKey<loom::Buffer> k_LodsKey{ "MeshDraw.Lods" };
    constexpr loom::ResourceKey<loom::Buffer> k_InstancesKey{ "MeshDraw.Instances" };
    constexpr loom::ResourceKey<loom::Buffer> k_MaterialTableKey{ "MeshDraw.MaterialTable" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletsHeapKey{ "MeshDraw.MeshletsHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_PositionsHeapKey{ "MeshDraw.PositionsHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_AttributesHeapKey{ "MeshDraw.AttributesHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletVerticesHeapKey{ "MeshDraw.MeshletVerticesHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_MeshletTrianglesHeapKey{ "MeshDraw.MeshletTrianglesHeap" };
    constexpr loom::ResourceKey<loom::Buffer> k_StaticIndices16Key{ "MeshDraw.StaticIndices16" };
    constexpr loom::ResourceKey<loom::Buffer> k_StaticIndices32Key{ "MeshDraw.StaticIndices32" };
    constexpr loom::ResourceKey<loom::Buffer> k_IndexedParamsKey{ "MeshDraw.IndexedParams" };

    constexpr loom::ResourceKey<loom::Buffer> k_CountersKey{ "MeshDraw.Counters" };
    constexpr loom::ResourceKey<loom::Buffer> k_ChunksKey{ "MeshDraw.Chunks" };
    constexpr loom::ResourceKey<loom::Buffer> k_VisibleMeshletsKey{ "MeshDraw.VisibleMeshlets" };
    constexpr loom::ResourceKey<loom::Buffer> k_DispatchArgsKey{ "MeshDraw.DispatchArgs" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawArgsKey{ "MeshDraw.DrawArgs" };
    constexpr loom::ResourceKey<loom::Buffer> k_IndicesKey{ "MeshDraw.Indices" };
    constexpr loom::ResourceKey<loom::Image> k_DepthKey{ "MeshDraw.Depth" };
    constexpr loom::ResourceKey<loom::Image> k_SmokeLambertKey{ "MeshDraw.SmokeLambert" };
    constexpr loom::ResourceKey<loom::Image> k_SmokeNormalKey{ "MeshDraw.SmokeNormal" };
    constexpr loom::ResourceKey<loom::Image> k_SmokeDebugKey{ "MeshDraw.SmokeDebug" };

    constexpr loom::SequenceKey k_StepsKey{ "MeshDraw.Steps" };

    // Forward declarations of anonymous-namespace helpers.
    [[nodiscard]] int64_t ClampedBufferBytes(size_t count, size_t elem_size) noexcept;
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
    [[nodiscard]] uint32_t SelectPartLodCpu(const SceneData& scene,
                                            const MeshPartRecord& part,
                                            float max_scale,
                                            float dist,
                                            const MeshDrawViewParams& params) noexcept;
    [[nodiscard]] uint32_t LoadMeshletVertexCpu(std::span<const uint32_t> words,
                                                uint32_t index,
                                                bool index32_bit) noexcept;
    [[nodiscard]] CanonicalTriangle MakeCanonicalTriangle(uint32_t mesh_id,
                                                          uint32_t instance_id,
                                                          uint32_t part_index,
                                                          uint32_t a,
                                                          uint32_t b,
                                                          uint32_t c) noexcept;
    [[nodiscard]] InstanceRecord MakeInstance(const PackedMeshMeta& mesh,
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
    void BuildMeshletsFromIndices(vy::cook::CookedMesh& cooked, std::span<const uint32_t> lod_indices);
    void AppendSphereLod(vy::cook::CookedMesh& cooked,
                         vy::cook::CookedMeshPart& part,
                         int32_t r_count,
                         int32_t s_count,
                         float error,
                         math::Float3& min_pos,
                         math::Float3& max_pos);
    [[nodiscard]] vy::cook::CookedMesh BuildGeneratedSphereCooked(int32_t rings, int32_t segments);
    [[nodiscard]] vy::cook::CookedMesh BuildSingleTriangleCooked();
    [[nodiscard]] vy::cook::CookedMesh BuildMixed16And32BitTwoPartCooked();
    [[nodiscard]] SceneStreamBases AppendSceneStreams(SceneData& scene,
                                                      const vy::cook::RuntimeMesh& mesh,
                                                      bool is_full);
    [[nodiscard]] std::optional<PackedMeshMeta> AppendCookedMeshToScene(SceneData& scene,
                                                                        const vy::cook::CookedMesh& cooked,
                                                                        uint32_t mesh_id);
    void RunCpuPass1Instances(const SceneData& scene,
                              const MeshDrawViewParams& params,
                              std::vector<ChunkRecord>& out_chunks,
                              CpuReferenceResult& out_result);
    [[nodiscard]] bool IsMeshletConeCulledCpu(const InstanceRecord& inst,
                                              const vy::cook::RuntimeMeshletRecord& meshlet,
                                              math::Float3 world_center,
                                              float world_radius,
                                              const MeshDrawViewParams& params) noexcept;
    [[nodiscard]] CpuReferenceResult RunCpuReference(const SceneData& scene,
                                                     const MeshDrawViewParams& params);
    [[nodiscard]] std::array<std::vector<CanonicalTriangle>, k_BinCount> BuildStaticLod0Triangles(
        const SceneData& scene,
        const MeshDrawViewParams& params);
    [[nodiscard]] bool DecodeGpuIndexTriangles(
        const SceneData& scene,
        const MeshletRunOutput& gpu,
        std::array<std::vector<CanonicalTriangle>, k_BinCount>& out_tris,
        std::string_view label);
    [[nodiscard]] int32_t CompareTriangleSets(
        const std::array<std::vector<CanonicalTriangle>, k_BinCount>& cpu,
        const std::array<std::vector<CanonicalTriangle>, k_BinCount>& gpu,
        std::string_view label);
    [[nodiscard]] int32_t CountDepthMismatches(std::span<const float> a, std::span<const float> b) noexcept;
    [[nodiscard]] rhi::ResourceFuture<GraphicsResource> UploadBuffer(ResourceContext& resources,
                                                                     std::span<const std::byte> bytes,
                                                                     BufferUsageBits usage,
                                                                     std::string_view name);
    [[nodiscard]] std::optional<GraphicsResource> CreateReadbackBuffer(ResourceContext& resources,
                                                                       uint64_t bytes,
                                                                       std::string_view name);
    void DestroyBuffer(ResourceContext& resources, GraphicsResource& resource);
    [[nodiscard]] bool TickUntilAllRan(loom::Graph& graph, ResourceContext& resources, int32_t pass_count);
    void PrintDiagnostics(const loom::CollectingSink& sink);
    [[nodiscard]] double ComputeMedian(std::vector<double>& values) noexcept;
    [[nodiscard]] std::optional<TimingSummary> CollectTimings(loom::Graph& graph,
                                                              ResourceContext& resources,
                                                              int32_t pass_count,
                                                              int32_t warmup_frames,
                                                              int32_t measure_frames,
                                                              std::span<const std::string> pass_names);
    void ImportMeshDrawSceneBuffers(loom::GraphBuilder& builder, const SceneData& scene);
    void DeclareFrameBuffer(loom::GraphBuilder& builder,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t bytes);
    void DeclareDepthImage(loom::GraphBuilder& builder, int32_t width, int32_t height);
    void SupplyMeshDrawSceneBuffers(loom::Graph& graph,
                                    ResourceContext& resources,
                                    const SceneData& scene,
                                    const MeshDrawViewParams& params);
    void DestroyMeshDrawSceneBuffers(loom::Graph& graph, ResourceContext& resources);
    void AddMeshDrawComputePasses(loom::SequenceBuilder& seq,
                                  int32_t inst_groups_x,
                                  int32_t inst_groups_y,
                                  std::span<const loom::PassKey, 5> pass_keys);
    [[nodiscard]] std::vector<DrawGroup> BuildDrawGroups(const IndexedDrawList& draw_list,
                                                         std::vector<IndexedDrawParams>& out_flat_params);
    [[nodiscard]] MeshletRunOutput RunMeshletsGraph(HeadlessBoot& boot,
                                                    const SceneData& scene,
                                                    const MeshDrawViewParams& params,
                                                    uint32_t max_chunks,
                                                    uint32_t max_visible,
                                                    uint32_t max_indices,
                                                    const RunOptions& options);
    [[nodiscard]] IndexedRunOutput RunIndexedGraph(HeadlessBoot& boot,
                                                   const SceneData& scene,
                                                   const MeshDrawViewParams& params,
                                                   const IndexedDrawList& draw_list,
                                                   const RunOptions& options);
    [[nodiscard]] MeshShaderRunOutput RunMeshShaderGraph(HeadlessBoot& boot,
                                                         const SceneData& scene,
                                                         const MeshDrawViewParams& params,
                                                         uint32_t max_chunks,
                                                         uint32_t max_visible,
                                                         const RunOptions& options);
    [[nodiscard]] IndexedDrawList BuildIndexedDrawList(const SceneData& scene,
                                                       const MeshDrawViewParams& params);
    [[nodiscard]] uint64_t SumBinTriangles(const std::array<uint32_t, k_CounterWordCount>& counters) noexcept;
    [[nodiscard]] int32_t RunChecks1To4(HeadlessBoot& boot, const SceneData& scene);
    [[nodiscard]] int32_t RunChecks5And6(HeadlessBoot& boot);
    [[nodiscard]] int32_t RunChecks(HeadlessBoot& boot);
    [[nodiscard]] int32_t RunBenchRow(HeadlessBoot& boot,
                                      const SceneData& scene,
                                      const MeshDrawViewParams& params,
                                      std::string_view cfg_name,
                                      std::string_view mode_label,
                                      uint32_t tris_per_instance,
                                      bool supports_mesh_shader);
    [[nodiscard]] int32_t RunMeasurements(HeadlessBoot& boot, bool supports_mesh_shader);
    [[nodiscard]] int32_t RunSmokeDump(HeadlessBoot& boot,
                                       const std::filesystem::path& dump_dir,
                                       bool supports_mesh_shader);
    void PrintTimings(std::string_view label,
                      const std::optional<TimingSummary>& timings,
                      uint64_t triangles_drawn,
                      std::optional<uint32_t> visible_meshlets,
                      std::optional<uint32_t> dropped);
    [[nodiscard]] std::vector<bootstrap::Need> TestNeeds();
} // namespace

int main(int argc, char* argv[])
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;

    std::filesystem::path smokeDumpDir;
    bool smokeOnly = false;
    std::vector<char*> bootArgs;
    bootArgs.reserve(static_cast<size_t>(argc));

    for (int i = 0; i < argc; ++i)
    {
        const std::string_view arg{ argv[i] };

        if (arg.starts_with("--dump-smoke="))
        {
            smokeDumpDir = std::filesystem::path{ arg.substr(std::string_view{ "--dump-smoke=" }.size()) };
            continue;
        }

        if (arg == "--smoke-only")
        {
            smokeOnly = true;
            continue;
        }

        bootArgs.push_back(argv[i]);
    }

    const bootstrap::DeviceConfig config
    {
        .ApiVersion = rhi::ApiVersion::Latest,
        .Validation = rhi::ValidationLayers::Full,
        .ApplicationName = "MeshletDrawTest",
    };

    const std::vector<bootstrap::Need> needs = TestNeeds();
    HeadlessBoot boot;

    if (!StartHeadlessBoot(boot, std::span{ bootArgs }, k_Bundles, needs, config))
    {
        return 1;
    }

    const std::span<const bootstrap::DeviceCapability> caps = boot.Device.Filter().Capabilities;
    const bool supportsMeshShader =
        std::ranges::find(caps, bootstrap::DeviceCapability::MeshShader) != caps.end();

    int32_t failures = 0;

    if (!smokeOnly)
    {
        failures += RunChecks(boot);
        failures += RunMeasurements(boot, supportsMeshShader);
    }

    if (!smokeDumpDir.empty())
    {
        failures += RunSmokeDump(boot, smokeDumpDir, supportsMeshShader);
    }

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
    int64_t ClampedBufferBytes(size_t count, size_t elem_size) noexcept
    {
        return std::max<int64_t>(16, static_cast<int64_t>(count * elem_size));
    }

    void CopyRequest::Record(loom::RecordContext& context) const
    {
        rhi::CommandBuffer& cmd = context.CommandBuffer();
        uint64_t dstOffset = 0u;

        if (ComputeReadback == ComputeReadbackMode::CountersOnly)
        {
            const GraphicsResource src = context.BufferOf(CountersKey);
            const rhi::BufferCopy region{ 0u, dstOffset, CountersBytes };
            cmd.CopyBuffer(rhi::BufferHandle{ src.VkHandle },
                           rhi::BufferHandle{ Readback.VkHandle },
                           std::span{ &region, 1u });
            dstOffset += CountersBytes;
        }
        else if (ComputeReadback == ComputeReadbackMode::Full)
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
            region.Width = static_cast<uint32_t>(DepthWidth);
            region.Height = static_cast<uint32_t>(DepthHeight);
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

        for (const float (&plane)[4] : params.FrustumPlanes)
        {
            const float dist =
                ((plane[0] * center.x) + (plane[1] * center.y) + (plane[2] * center.z)) + plane[3];

            if (dist < -radius)
            {
                return false;
            }
        }

        return true;
    }

    uint32_t SelectPartLodCpu(const SceneData& scene,
                              const MeshPartRecord& part,
                              float max_scale,
                              float dist,
                              const MeshDrawViewParams& params) noexcept
    {
        if ((params.Flags & k_ViewFlagForceLod) != 0u)
        {
            return std::min(params.ForcedLod, part.LodCount - 1u);
        }

        const bool isOrtho = (params.Flags & k_ViewFlagOrthoView) != 0u;
        uint32_t chosenLod = 0u;

        for (uint32_t l = 0u; l < part.LodCount; ++l)
        {
            const MeshLodRecord& lod = scene.Lods[part.FirstLod + l];
            const float scaledError = (lod.SimplificationError * max_scale) * params.LodErrorScale;
            const float projectedError = isOrtho ? scaledError : (scaledError / dist);

            if (projectedError <= params.MaxLodErrorPixels)
            {
                chosenLod = l;
            }
        }

        return chosenLod;
    }

    uint32_t LoadMeshletVertexCpu(std::span<const uint32_t> words,
                                  uint32_t index,
                                  bool index32_bit) noexcept
    {
        if (index32_bit)
        {
            return words[index];
        }

        const uint32_t word = words[index >> 1u];
        return ((index & 1u) != 0u) ? (word >> 16u) : (word & 0xFFFFu);
    }

    CanonicalTriangle MakeCanonicalTriangle(uint32_t mesh_id,
                                            uint32_t instance_id,
                                            uint32_t part_index,
                                            uint32_t a,
                                            uint32_t b,
                                            uint32_t c) noexcept
    {
        if (a <= b && a <= c)
        {
            return CanonicalTriangle{ mesh_id, instance_id, part_index, a, b, c };
        }

        if (b <= a && b <= c)
        {
            return CanonicalTriangle{ mesh_id, instance_id, part_index, b, c, a };
        }

        return CanonicalTriangle{ mesh_id, instance_id, part_index, c, a, b };
    }

    InstanceRecord MakeInstance(const PackedMeshMeta& mesh,
                                math::Float3 translation,
                                math::Float3 scale,
                                uint32_t first_material,
                                uint32_t instance_id) noexcept
    {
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

        const auto planeFromCol = [&viewProj](size_t col, float sign, float out_plane[4])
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

        planeFromCol(0u, 1.0f, params.FrustumPlanes[0]);
        planeFromCol(0u, -1.0f, params.FrustumPlanes[1]);
        planeFromCol(1u, 1.0f, params.FrustumPlanes[2]);
        planeFromCol(1u, -1.0f, params.FrustumPlanes[3]);

        // Reverse-Z infinite: near plane is z <= w, far plane is z >= 0.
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

    void BuildMeshletsFromIndices(vy::cook::CookedMesh& cooked, std::span<const uint32_t> lod_indices)
    {
        const size_t triTotal = lod_indices.size() / 3u;
        size_t triCursor = 0u;

        while (triCursor < triTotal)
        {
            std::vector<uint32_t> localVerts;
            std::vector<uint8_t> localTris;
            localVerts.reserve(64u);
            localTris.reserve(124u * 3u);

            while (triCursor < triTotal && (localTris.size() / 3u) < 124u)
            {
                const std::array<uint32_t, 3> triVerts
                {
                    lod_indices[(triCursor * 3u) + 0u],
                    lod_indices[(triCursor * 3u) + 1u],
                    lod_indices[(triCursor * 3u) + 2u],
                };
                size_t added = 0u;

                for (const uint32_t vert : triVerts)
                {
                    if (std::ranges::find(localVerts, vert) == localVerts.end())
                    {
                        ++added;
                    }
                }

                if ((localVerts.size() + added) > 64u)
                {
                    break;
                }

                for (const uint32_t vert : triVerts)
                {
                    auto it = std::ranges::find(localVerts, vert);

                    if (it == localVerts.end())
                    {
                        localTris.push_back(static_cast<uint8_t>(localVerts.size()));
                        localVerts.push_back(vert);
                    }
                    else
                    {
                        localTris.push_back(static_cast<uint8_t>(std::distance(localVerts.begin(), it)));
                    }
                }

                ++triCursor;
            }

            const uint32_t vOffset = static_cast<uint32_t>(cooked.MeshletVertices.size());
            const uint32_t tOffset = static_cast<uint32_t>(cooked.MeshletTriangles.size());
            cooked.MeshletVertices.insert(cooked.MeshletVertices.end(),
                                          localVerts.begin(),
                                          localVerts.end());
            cooked.MeshletTriangles.insert(cooked.MeshletTriangles.end(),
                                           localTris.begin(),
                                           localTris.end());

            cooked.Meshlets.push_back(vy::cook::CookedMeshlet
            {
                .VertexOffset = vOffset,
                .TriangleOffset = tOffset,
                .VertexCount = static_cast<uint32_t>(localVerts.size()),
                .TriangleCount = static_cast<uint32_t>(localTris.size()) / 3u,
            });
        }
    }

    void AppendSphereLod(vy::cook::CookedMesh& cooked,
                         vy::cook::CookedMeshPart& part,
                         int32_t r_count,
                         int32_t s_count,
                         float error,
                         math::Float3& min_pos,
                         math::Float3& max_pos)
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
                min_pos.x = std::min(min_pos.x, n.x);
                min_pos.y = std::min(min_pos.y, n.y);
                min_pos.z = std::min(min_pos.z, n.z);
                max_pos.x = std::max(max_pos.x, n.x);
                max_pos.y = std::max(max_pos.y, n.y);
                max_pos.z = std::max(max_pos.z, n.z);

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
        BuildMeshletsFromIndices(cooked, lodIndices);

        part.Lods.push_back(vy::cook::CookedLod
        {
            .IndexOffset = firstIndex,
            .IndexCount = static_cast<int32_t>(lodIndices.size()),
            .SimplificationError = error,
            .MeshletOffset = firstMeshlet,
            .MeshletCount = static_cast<int32_t>(cooked.Meshlets.size()) - firstMeshlet,
        });
    }

    vy::cook::CookedMesh BuildGeneratedSphereCooked(int32_t rings, int32_t segments)
    {
        vy::cook::CookedMesh cooked{};
        math::Float3 minPos{ 1.0e9f, 1.0e9f, 1.0e9f };
        math::Float3 maxPos{ -1.0e9f, -1.0e9f, -1.0e9f };

        vy::cook::CookedMeshPart part{};
        part.NodeName = "generated_sphere";
        part.MaterialSlotName = "mat0";
        part.MaterialSlotIndex = 0;
        part.VertexOffset = 0;

        AppendSphereLod(cooked, part, rings, segments, 0.0f, minPos, maxPos);
        AppendSphereLod(cooked, part, std::max(4, rings / 2), std::max(6, segments / 2), 0.05f, minPos, maxPos);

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

    vy::cook::CookedMesh BuildMixed16And32BitTwoPartCooked()
    {
        constexpr int32_t k_SmallVerts = 4;
        constexpr int32_t k_LargeVerts = 70000;

        vy::cook::CookedMesh cooked{};
        cooked.Vertices.resize(static_cast<size_t>(k_SmallVerts) + static_cast<size_t>(k_LargeVerts));

        const std::array<math::Float3, 4> smallPos
        {
            math::Float3{ -1.4f, -0.7f, 0.0f },
            math::Float3{ -0.2f, -0.7f, 0.0f },
            math::Float3{ -0.2f, 0.7f, 0.0f },
            math::Float3{ -1.4f, 0.7f, 0.0f },
        };

        for (int32_t i = 0; i < k_SmallVerts; ++i)
        {
            cooked.Vertices[static_cast<size_t>(i)] = vy::cook::CanonicalVertex
            {
                .Position = smallPos[static_cast<size_t>(i)],
                .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                .Uv0 = math::Float2{ 0.0f, 0.0f },
            };
        }

        for (int32_t i = 0; i < k_LargeVerts; ++i)
        {
            const size_t dst = static_cast<size_t>(k_SmallVerts) + static_cast<size_t>(i);
            cooked.Vertices[dst] = vy::cook::CanonicalVertex
            {
                .Position = math::Float3{ 0.2f, 0.0f, 0.0f },
                .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                .Uv0 = math::Float2{ 0.5f, 0.5f },
            };
        }

        const size_t totalVerts = static_cast<size_t>(k_SmallVerts) + static_cast<size_t>(k_LargeVerts);
        const size_t p1V0 = totalVerts - 3u;
        const size_t p1V1 = totalVerts - 2u;
        const size_t p1V2 = totalVerts - 1u;
        cooked.Vertices[p1V0].Position = math::Float3{ 0.2f, -0.7f, 0.0f };
        cooked.Vertices[p1V1].Position = math::Float3{ 1.4f, -0.7f, 0.0f };
        cooked.Vertices[p1V2].Position = math::Float3{ 0.8f, 0.7f, 0.0f };

        cooked.Indices =
        {
            0u, 1u, 2u, 0u, 2u, 3u,
            static_cast<uint32_t>(p1V0), static_cast<uint32_t>(p1V1), static_cast<uint32_t>(p1V2),
        };
        cooked.MeshletVertices =
        {
            0u, 1u, 2u, 3u,
            static_cast<uint32_t>(p1V0), static_cast<uint32_t>(p1V1), static_cast<uint32_t>(p1V2),
        };
        cooked.MeshletTriangles = { 0u, 1u, 2u, 0u, 2u, 3u, 0u, 1u, 2u };
        cooked.Bounds = vy::cook::ComputeCanonicalBounds(cooked.Vertices);
        cooked.Meshlets =
        {
            vy::cook::CookedMeshlet
            {
                .VertexOffset = 0u,
                .TriangleOffset = 0u,
                .VertexCount = 4u,
                .TriangleCount = 2u,
                .SphereCenter = cooked.Bounds.SphereCenter,
                .SphereRadius = cooked.Bounds.SphereRadius,
                .ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f },
                .ConeCutoff = 1.0f,
            },
            vy::cook::CookedMeshlet
            {
                .VertexOffset = 4u,
                .TriangleOffset = 6u,
                .VertexCount = 3u,
                .TriangleCount = 1u,
                .SphereCenter = cooked.Bounds.SphereCenter,
                .SphereRadius = cooked.Bounds.SphereRadius,
                .ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f },
                .ConeCutoff = 1.0f,
            },
        };

        vy::cook::CookedMeshPart part0{};
        part0.NodeName = "mixed_part16";
        part0.MaterialSlotName = "mat0";
        part0.MaterialSlotIndex = 0;
        part0.VertexOffset = 0;
        part0.VertexCount = k_SmallVerts;
        part0.Bounds = cooked.Bounds;
        part0.Lods.push_back(vy::cook::CookedLod
        {
            .IndexOffset = 0,
            .IndexCount = 6,
            .SimplificationError = 0.0f,
            .MeshletOffset = 0,
            .MeshletCount = 1,
        });

        vy::cook::CookedMeshPart part1{};
        part1.NodeName = "mixed_part32";
        part1.MaterialSlotName = "mat1";
        part1.MaterialSlotIndex = 1;
        part1.VertexOffset = k_SmallVerts;
        part1.VertexCount = k_LargeVerts;
        part1.Bounds = cooked.Bounds;
        part1.Lods.push_back(vy::cook::CookedLod
        {
            .IndexOffset = 6,
            .IndexCount = 3,
            .SimplificationError = 0.0f,
            .MeshletOffset = 1,
            .MeshletCount = 1,
        });

        cooked.Parts.push_back(std::move(part0));
        cooked.Parts.push_back(std::move(part1));
        return cooked;
    }

    SceneStreamBases AppendSceneStreams(SceneData& scene,
                                        const vy::cook::RuntimeMesh& mesh,
                                        bool is_full)
    {
        SceneStreamBases bases{};

        // Align word offsets so ddMeshDecode index multiplication lands cleanly.
        while ((scene.PositionsWords.size() % 6u) != 0u)
        {
            scene.PositionsWords.push_back(0u);
        }

        const uint32_t posWordOffset = static_cast<uint32_t>(scene.PositionsWords.size());
        bases.PosBaseVertex = is_full ? (posWordOffset / 3u) : (posWordOffset / 2u);
        const std::vector<uint32_t> posWords =
            is_full ? BytesToUintWords(std::as_bytes(std::span{ mesh.FullPositions }))
                    : BytesToUintWords(std::as_bytes(std::span{ mesh.QuantizedPositions }));
        scene.PositionsWords.insert(scene.PositionsWords.end(), posWords.begin(), posWords.end());

        while ((scene.AttributesWords.size() % 12u) != 0u)
        {
            scene.AttributesWords.push_back(0u);
        }

        const uint32_t attrWordOffset = static_cast<uint32_t>(scene.AttributesWords.size());
        bases.AttrBaseVertex = is_full ? (attrWordOffset / 4u) : (attrWordOffset / 3u);
        const std::vector<uint32_t> attrWords =
            is_full ? BytesToUintWords(std::as_bytes(std::span{ mesh.FullAttributes }))
                    : BytesToUintWords(std::as_bytes(std::span{ mesh.QuantizedAttributes }));
        scene.AttributesWords.insert(scene.AttributesWords.end(), attrWords.begin(), attrWords.end());

        bases.MeshletBase = static_cast<uint32_t>(scene.CpuMeshlets.size());
        const std::vector<uint32_t> meshletWords =
            BytesToUintWords(std::as_bytes(std::span{ mesh.Meshlets }));
        scene.MeshletsWords.insert(scene.MeshletsWords.end(), meshletWords.begin(), meshletWords.end());
        scene.CpuMeshlets.insert(scene.CpuMeshlets.end(), mesh.Meshlets.begin(), mesh.Meshlets.end());

        if (!mesh.MeshletVertices16.empty())
        {
            bases.MvBase16 = static_cast<uint32_t>(scene.MeshletVerticesWords.size()) * 2u;
            const std::vector<uint32_t> mvWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices16 }));
            scene.MeshletVerticesWords.insert(scene.MeshletVerticesWords.end(),
                                              mvWords.begin(),
                                              mvWords.end());
        }

        if (!mesh.MeshletVertices32.empty())
        {
            bases.MvBase32 = static_cast<uint32_t>(scene.MeshletVerticesWords.size());
            const std::vector<uint32_t> mvWords =
                BytesToUintWords(std::as_bytes(std::span{ mesh.MeshletVertices32 }));
            scene.MeshletVerticesWords.insert(scene.MeshletVerticesWords.end(),
                                              mvWords.begin(),
                                              mvWords.end());
        }

        bases.TriBase = static_cast<uint32_t>(scene.CpuMeshletTriangles.size());
        scene.MeshletTrianglesWords.insert(scene.MeshletTrianglesWords.end(),
                                           mesh.MeshletTriangles.begin(),
                                           mesh.MeshletTriangles.end());
        scene.CpuMeshletTriangles.insert(scene.CpuMeshletTriangles.end(),
                                         mesh.MeshletTriangles.begin(),
                                         mesh.MeshletTriangles.end());

        bases.StaticIndexBase16 = static_cast<uint32_t>(scene.StaticIndices16.size());
        scene.StaticIndices16.insert(scene.StaticIndices16.end(),
                                     mesh.Indices16.begin(),
                                     mesh.Indices16.end());

        bases.StaticIndexBase32 = static_cast<uint32_t>(scene.StaticIndices32.size());
        scene.StaticIndices32.insert(scene.StaticIndices32.end(),
                                     mesh.Indices32.begin(),
                                     mesh.Indices32.end());
        return bases;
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
        const SceneStreamBases bases = AppendSceneStreams(scene, mesh, isFull);
        const uint32_t firstPart = static_cast<uint32_t>(scene.Parts.size());

        for (const vy::cook::RuntimePartRecord& rPart : mesh.Parts)
        {
            const bool index32 =
                (rPart.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

            MeshPartRecord part{};
            part.MeshletBase = bases.MeshletBase;
            part.PositionBaseVertex = bases.PosBaseVertex;
            part.AttributeBaseVertex = bases.AttrBaseVertex;
            part.MeshletVertexBase = index32 ? bases.MvBase32 : bases.MvBase16;
            part.MeshletTriBase = bases.TriBase;
            part.FirstLod = static_cast<uint32_t>(scene.Lods.size());
            part.LodCount = rPart.LodCount;
            part.Flags =
                (index32 ? k_PartFlagIndex32Bit : 0u) | (isFull ? k_PartFlagFullVertexLayout : 0u);
            std::memcpy(part.Origin, mesh.Header.Origin, sizeof(part.Origin));
            part.Step = mesh.Header.Step;
            std::memcpy(part.UvOrigin, rPart.UvOrigin, sizeof(part.UvOrigin));
            std::memcpy(part.UvExtent, rPart.UvExtent, sizeof(part.UvExtent));
            part.VertexOffset = rPart.VertexOffset;
            part.IndexBase = index32 ? bases.StaticIndexBase32 : bases.StaticIndexBase16;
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

    void RunCpuPass1Instances(const SceneData& scene,
                              const MeshDrawViewParams& params,
                              std::vector<ChunkRecord>& out_chunks,
                              CpuReferenceResult& out_result)
    {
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
                                                  (worldCenter.z * worldCenter.z)) -
                                            worldRadius,
                                        0.001f);

            for (uint32_t lp = 0u; lp < inst.PartCount; ++lp)
            {
                const uint32_t partIdx = inst.FirstPart + lp;
                const MeshPartRecord& part = scene.Parts[partIdx];

                if (part.LodCount == 0u)
                {
                    continue;
                }

                const uint32_t chosenLod = SelectPartLodCpu(scene, part, maxScale, dist, params);
                const MeshLodRecord& lod = scene.Lods[part.FirstLod + chosenLod];
                uint32_t offset = 0u;

                while (offset < lod.MeshletCount)
                {
                    const uint32_t count = std::min(lod.MeshletCount - offset, 64u);
                    ++out_result.ChunkCount;

                    if (out_chunks.size() < params.MaxChunks)
                    {
                        out_chunks.push_back(ChunkRecord
                        {
                            .InstanceIndex = instIdx,
                            .PartIndex = partIdx,
                            .FirstMeshlet = part.MeshletBase + lod.FirstMeshlet + offset,
                            .Count = count,
                        });
                    }
                    else
                    {
                        out_result.DroppedCount += count;
                    }

                    offset += count;
                }
            }
        }
    }

    bool IsMeshletConeCulledCpu(const InstanceRecord& inst,
                                const vy::cook::RuntimeMeshletRecord& meshlet,
                                math::Float3 world_center,
                                float world_radius,
                                const MeshDrawViewParams& params) noexcept
    {
        const math::Float3 localAxis
        {
            static_cast<float>(meshlet.ConeAxis[0]) / 127.0f,
            static_cast<float>(meshlet.ConeAxis[1]) / 127.0f,
            static_cast<float>(meshlet.ConeAxis[2]) / 127.0f,
        };
        const float axisLenSq =
            (localAxis.x * localAxis.x) + (localAxis.y * localAxis.y) + (localAxis.z * localAxis.z);

        if (axisLenSq <= 1.0e-6f)
        {
            return false;
        }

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
        const float cutoff = static_cast<float>(meshlet.ConeCutoff) / 127.0f;

        if ((params.Flags & k_ViewFlagOrthoView) != 0u)
        {
            const float d = (worldAxis.x * params.CameraOrLightDir[0]) +
                            (worldAxis.y * params.CameraOrLightDir[1]) +
                            (worldAxis.z * params.CameraOrLightDir[2]);
            return d >= cutoff;
        }

        const float viewDist = std::sqrt((world_center.x * world_center.x) +
                                         (world_center.y * world_center.y) +
                                         (world_center.z * world_center.z));
        const float d = (world_center.x * worldAxis.x) +
                        (world_center.y * worldAxis.y) +
                        (world_center.z * worldAxis.z);
        return d >= ((cutoff * viewDist) + world_radius);
    }

    CpuReferenceResult RunCpuReference(const SceneData& scene, const MeshDrawViewParams& params)
    {
        CpuReferenceResult result{};
        std::vector<ChunkRecord> chunks;
        RunCpuPass1Instances(scene, params, chunks, result);

        uint32_t totalTris = 0u;
        const uint32_t maxVisible = std::min(params.MaxVisibleMeshlets, k_MaxVisibleMeshletsLimit);

        for (const ChunkRecord& chunk : chunks)
        {
            const InstanceRecord& inst = scene.Instances[chunk.InstanceIndex];
            const MeshPartRecord& part = scene.Parts[chunk.PartIndex];
            const uint32_t matEntry =
                scene.MaterialTable[inst.FirstMaterial + (chunk.PartIndex - inst.FirstPart)];
            const bool twoSided = IsTwoSided(matEntry);
            const uint32_t bin = ComputeBin(matEntry);
            const math::Float3 scales = AxisScalesCpu(inst);
            const float maxScale = MaxAxisScaleCpu(scales);
            const bool nonUniform = IsNonUniformScaleCpu(scales);
            const bool mirrored = Determinant3x3(inst) < 0.0f;
            const bool swapMirrored =
                mirrored && ((params.Flags & k_ViewFlagDisableMirroredSwap) == 0u);
            const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;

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
                                      twoSided || nonUniform || mirrored || (m.ConeCutoff >= 127);

                if (!skipCone && IsMeshletConeCulledCpu(inst, m, worldCenter, worldRadius, params))
                {
                    continue;
                }

                const uint32_t triCount = m.TriangleCount;

                if (triCount == 0u)
                {
                    continue;
                }

                if ((triCount > params.TriangleBudget) ||
                    (totalTris > (params.TriangleBudget - triCount)))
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

                for (uint32_t t = 0u; t < triCount; ++t)
                {
                    uint32_t l0 = 0u;
                    uint32_t l1 = 0u;
                    uint32_t l2 = 0u;
                    vy::cook::UnpackMeshletTriangle(
                        scene.CpuMeshletTriangles[part.MeshletTriBase + m.FirstTriangle + t],
                        l0,
                        l1,
                        l2);

                    if (swapMirrored)
                    {
                        std::swap(l1, l2);
                    }

                    const uint32_t v0 = LoadMeshletVertexCpu(
                        scene.MeshletVerticesWords, part.MeshletVertexBase + m.VertexOffset + l0, index32Bit);
                    const uint32_t v1 = LoadMeshletVertexCpu(
                        scene.MeshletVerticesWords, part.MeshletVertexBase + m.VertexOffset + l1, index32Bit);
                    const uint32_t v2 = LoadMeshletVertexCpu(
                        scene.MeshletVerticesWords, part.MeshletVertexBase + m.VertexOffset + l2, index32Bit);

                    result.TrianglesPerBin[bin].push_back(
                        MakeCanonicalTriangle(meshId, inst.InstanceId, chunk.PartIndex, v0, v1, v2));
                }
            }
        }

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            std::ranges::sort(result.TrianglesPerBin[b]);
        }

        return result;
    }

    std::array<std::vector<CanonicalTriangle>, k_BinCount> BuildStaticLod0Triangles(
        const SceneData& scene,
        const MeshDrawViewParams& params)
    {
        std::array<std::vector<CanonicalTriangle>, k_BinCount> result;

        for (uint32_t instIdx = 0u; instIdx < params.InstanceCount; ++instIdx)
        {
            const InstanceRecord& inst = scene.Instances[instIdx];
            const bool mirrored = Determinant3x3(inst) < 0.0f;
            const bool swapMirrored =
                mirrored && ((params.Flags & k_ViewFlagDisableMirroredSwap) == 0u);

            for (uint32_t lp = 0u; lp < inst.PartCount; ++lp)
            {
                const uint32_t partIdx = inst.FirstPart + lp;
                const MeshPartRecord& part = scene.Parts[partIdx];
                const MeshLodRecord& lod = scene.Lods[part.FirstLod];
                const uint32_t matEntry = scene.MaterialTable[inst.FirstMaterial + lp];
                const uint32_t bin = ComputeBin(matEntry);
                const uint32_t meshId = scene.PartMeshIds[partIdx];
                const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;

                for (uint32_t i = 0u; i < lod.IndexCount; i += 3u)
                {
                    uint32_t v0 = 0u;
                    uint32_t v1 = 0u;
                    uint32_t v2 = 0u;

                    if (index32Bit)
                    {
                        v0 = scene.StaticIndices32[part.IndexBase + lod.FirstIndex + i + 0u];
                        v1 = scene.StaticIndices32[part.IndexBase + lod.FirstIndex + i + 1u];
                        v2 = scene.StaticIndices32[part.IndexBase + lod.FirstIndex + i + 2u];
                    }
                    else
                    {
                        v0 = scene.StaticIndices16[part.IndexBase + lod.FirstIndex + i + 0u];
                        v1 = scene.StaticIndices16[part.IndexBase + lod.FirstIndex + i + 1u];
                        v2 = scene.StaticIndices16[part.IndexBase + lod.FirstIndex + i + 2u];
                    }

                    if (swapMirrored)
                    {
                        std::swap(v1, v2);
                    }

                    result[bin].push_back(
                        MakeCanonicalTriangle(meshId, inst.InstanceId, partIdx, v0, v1, v2));
                }
            }
        }

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            std::ranges::sort(result[b]);
        }

        return result;
    }

    bool DecodeGpuIndexTriangles(const SceneData& scene,
                                 const MeshletRunOutput& gpu,
                                 std::array<std::vector<CanonicalTriangle>, k_BinCount>& out_tris,
                                 std::string_view label)
    {
        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            out_tris[b].clear();
        }

        const uint32_t visibleCount = std::min(gpu.Counters[k_CounterVisibleMeshletCount],
                                               static_cast<uint32_t>(gpu.VisibleMeshlets.size()));

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            const uint32_t argBase = b * 5u;
            const uint32_t indexCount = gpu.DrawArgs[argBase + 0u];
            const uint32_t firstIndex = gpu.DrawArgs[argBase + 2u];

            if ((indexCount % 3u) != 0u)
            {
                std::cerr << std::format("[FAIL] {}: bin {} indexCount {} not divisible by 3\n",
                                         label,
                                         b,
                                         indexCount);
                return false;
            }

            if ((static_cast<uint64_t>(firstIndex) + static_cast<uint64_t>(indexCount)) >
                gpu.Indices.size())
            {
                std::cerr << std::format("[FAIL] {}: bin {} indices [{}, {}) exceed buffer size {}\n",
                                         label,
                                         b,
                                         firstIndex,
                                         firstIndex + indexCount,
                                         gpu.Indices.size());
                return false;
            }

            out_tris[b].reserve(indexCount / 3u);

            for (uint32_t i = 0u; i < indexCount; i += 3u)
            {
                const uint32_t w0 = gpu.Indices[firstIndex + i + 0u];
                const uint32_t w1 = gpu.Indices[firstIndex + i + 1u];
                const uint32_t w2 = gpu.Indices[firstIndex + i + 2u];
                const uint32_t slot0 = w0 >> 6u;
                const uint32_t slot1 = w1 >> 6u;
                const uint32_t slot2 = w2 >> 6u;

                if (slot0 != slot1 || slot0 != slot2 || slot0 >= visibleCount)
                {
                    std::cerr << std::format(
                        "[FAIL] {}: bin {} tri {} invalid visible slots ({}, {}, {}) / {}\n",
                        label,
                        b,
                        i / 3u,
                        slot0,
                        slot1,
                        slot2,
                        visibleCount);
                    return false;
                }

                const VisibleMeshletRecord& rec = gpu.VisibleMeshlets[slot0];
                const uint32_t recBin = rec.BinAndPart >> k_BinShift;
                const uint32_t partIdx = rec.BinAndPart & k_PartIndexMask;

                if (recBin != b || partIdx >= scene.Parts.size() ||
                    rec.InstanceIndex >= scene.Instances.size() ||
                    rec.MeshletIndex >= scene.CpuMeshlets.size())
                {
                    std::cerr << std::format(
                        "[FAIL] {}: bin {} slot {} corrupt record (bin={}, part={}, inst={}, ml={})\n",
                        label,
                        b,
                        slot0,
                        recBin,
                        partIdx,
                        rec.InstanceIndex,
                        rec.MeshletIndex);
                    return false;
                }

                const MeshPartRecord& part = scene.Parts[partIdx];
                const InstanceRecord& inst = scene.Instances[rec.InstanceIndex];
                const vy::cook::RuntimeMeshletRecord& ml = scene.CpuMeshlets[rec.MeshletIndex];
                const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;
                const uint32_t l0 = w0 & 63u;
                const uint32_t l1 = w1 & 63u;
                const uint32_t l2 = w2 & 63u;

                if (l0 >= ml.VertexCount || l1 >= ml.VertexCount || l2 >= ml.VertexCount)
                {
                    std::cerr << std::format(
                        "[FAIL] {}: bin {} slot {} local verts ({}, {}, {}) >= {}\n",
                        label,
                        b,
                        slot0,
                        l0,
                        l1,
                        l2,
                        ml.VertexCount);
                    return false;
                }

                const uint32_t v0 = LoadMeshletVertexCpu(
                    scene.MeshletVerticesWords, part.MeshletVertexBase + ml.VertexOffset + l0, index32Bit);
                const uint32_t v1 = LoadMeshletVertexCpu(
                    scene.MeshletVerticesWords, part.MeshletVertexBase + ml.VertexOffset + l1, index32Bit);
                const uint32_t v2 = LoadMeshletVertexCpu(
                    scene.MeshletVerticesWords, part.MeshletVertexBase + ml.VertexOffset + l2, index32Bit);
                const uint32_t meshId = scene.PartMeshIds[partIdx];

                out_tris[b].push_back(
                    MakeCanonicalTriangle(meshId, inst.InstanceId, partIdx, v0, v1, v2));
            }

            std::ranges::sort(out_tris[b]);
        }

        return true;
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
            if (std::bit_cast<uint32_t>(a[i]) != std::bit_cast<uint32_t>(b[i]))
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
        rhi::ResourceFuture<GraphicsResource> future =
            resources.CreateBuffer(info, std::span{ &initial, 1u });
        (void)resources.Wait(future, k_TimeoutNs);
        return future;
    }

    std::optional<GraphicsResource> CreateReadbackBuffer(ResourceContext& resources,
                                                         uint64_t bytes,
                                                         std::string_view name)
    {
        if (bytes == 0u)
        {
            return GraphicsResource{};
        }

        BufferCreateInfo rbInfo{};
        rbInfo.Domain = ResourceDomain::GPUToCPU;
        rbInfo.Usage = BufferUsageBits::TransferDestination;
        rbInfo.Size = bytes;
        rbInfo.Name = name;
        auto rbReply = resources.CreateBuffer(rbInfo, {});

        if (resources.Wait(rbReply, k_TimeoutNs) != rhi::FutureState::Complete)
        {
            return std::nullopt;
        }

        return rbReply.Get();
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

            if (result.Status == loom::TickStatus::Failed ||
                result.Status == loom::TickStatus::TargetNotReady)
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

    double ComputeMedian(std::vector<double>& values) noexcept
    {
        if (values.empty())
        {
            return 0.0;
        }

        std::ranges::sort(values);
        const size_t mid = values.size() / 2u;

        if ((values.size() % 2u) == 1u)
        {
            return values[mid];
        }

        return (values[mid - 1u] + values[mid]) * 0.5;
    }

    std::optional<TimingSummary> CollectTimings(loom::Graph& graph,
                                                ResourceContext& resources,
                                                int32_t pass_count,
                                                int32_t warmup_frames,
                                                int32_t measure_frames,
                                                std::span<const std::string> pass_names)
    {
        for (int32_t w = 0; w < warmup_frames; ++w)
        {
            (void)graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));

            if (!TickUntilAllRan(graph, resources, pass_count))
            {
                return std::nullopt;
            }
        }

        foundation::DenseHashMap<uint64_t, std::string> hashToName;

        for (const std::string& name : pass_names)
        {
            hashToName.insert_or_assign(rhi::HashGpuTimerName(name), name);
        }

        std::vector<double> topSamples;
        topSamples.reserve(static_cast<size_t>(measure_frames));
        std::vector<uint64_t> scopeOrder;
        foundation::DenseHashMap<uint64_t, std::vector<double>> scopeSamples;

        uint64_t lastSubmission = 0u;
        bool haveSubmission = false;
        const int32_t maxTicks = measure_frames + 32;

        for (int32_t tick = 0;
             tick < maxTicks && static_cast<int32_t>(topSamples.size()) < measure_frames;
             ++tick)
        {
            (void)graph.WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));

            if (!TickUntilAllRan(graph, resources, pass_count))
            {
                return std::nullopt;
            }

            const std::optional<rhi::GpuTimingBlock> block = graph.LatestTimings();

            if (!block.has_value() || (haveSubmission && block->Submission == lastSubmission))
            {
                continue;
            }

            haveSubmission = true;
            lastSubmission = block->Submission;
            topSamples.push_back(block->TopLevelNanoseconds * 1.0e-6);

            for (const rhi::GpuTiming& scope : block->Timings)
            {
                auto it = scopeSamples.find(scope.Hash);

                if (it == scopeSamples.end())
                {
                    scopeOrder.push_back(scope.Hash);
                    std::vector<double> samples;
                    samples.reserve(static_cast<size_t>(measure_frames));
                    samples.push_back(scope.Nanoseconds * 1.0e-6);
                    scopeSamples.insert_or_assign(scope.Hash, std::move(samples));
                }
                else
                {
                    it->second.push_back(scope.Nanoseconds * 1.0e-6);
                }
            }
        }

        if (topSamples.empty())
        {
            return std::nullopt;
        }

        TimingSummary summary{};
        summary.SampleCount = static_cast<int32_t>(topSamples.size());
        summary.TopLevelMedianMs = ComputeMedian(topSamples);
        summary.Scopes.reserve(scopeOrder.size());

        for (const uint64_t hash : scopeOrder)
        {
            auto nameIt = hashToName.find(hash);
            const std::string name = (nameIt != hashToName.end())
                                         ? nameIt->second
                                         : std::format("0x{:016x}", hash);
            auto samplesIt = scopeSamples.find(hash);
            summary.Scopes.push_back(ScopeMedian
            {
                .Name = name,
                .MedianMs = ComputeMedian(samplesIt->second),
            });
        }

        return summary;
    }

    void ImportMeshDrawSceneBuffers(loom::GraphBuilder& builder, const SceneData& scene)
    {
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_ViewParamsKey,
            .ByteSize = static_cast<int64_t>(sizeof(MeshDrawViewParams)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PartsKey,
            .ByteSize = ClampedBufferBytes(scene.Parts.size(), sizeof(MeshPartRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_LodsKey,
            .ByteSize = ClampedBufferBytes(scene.Lods.size(), sizeof(MeshLodRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_InstancesKey,
            .ByteSize = ClampedBufferBytes(scene.Instances.size(), sizeof(InstanceRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_MaterialTableKey,
            .ByteSize = ClampedBufferBytes(scene.MaterialTable.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_MeshletsHeapKey,
            .ByteSize = ClampedBufferBytes(scene.MeshletsWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PositionsHeapKey,
            .ByteSize = ClampedBufferBytes(scene.PositionsWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_MeshletVerticesHeapKey,
            .ByteSize = ClampedBufferBytes(scene.MeshletVerticesWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_MeshletTrianglesHeapKey,
            .ByteSize = ClampedBufferBytes(scene.MeshletTrianglesWords.size(), sizeof(uint32_t)),
        });
    }

    void DeclareFrameBuffer(loom::GraphBuilder& builder,
                            loom::ResourceKey<loom::Buffer> key,
                            uint64_t bytes)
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
    }

    void DeclareDepthImage(loom::GraphBuilder& builder, int32_t width, int32_t height)
    {
        builder.Declare(loom::ImageDeclaration
        {
            .Key = k_DepthKey,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::Depth32Float,
            .Extent = loom::ExtentSource::Fixed(width, height, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    void SupplyMeshDrawSceneBuffers(loom::Graph& graph,
                                    ResourceContext& resources,
                                    const SceneData& scene,
                                    const MeshDrawViewParams& params)
    {
        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV |
            BufferUsageBits::MeshShaderSRV | BufferUsageBits::FragmentShaderSRV;
        graph.Supply(k_ViewParamsKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams"));
        graph.Supply(k_PartsKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts"));
        graph.Supply(k_LodsKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ scene.Lods }), k_Srv, "Lods"));
        graph.Supply(k_InstancesKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances"));
        graph.Supply(
            k_MaterialTableKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.MaterialTable }), k_Srv, "Materials"));
        graph.Supply(
            k_MeshletsHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.MeshletsWords }), k_Srv, "Meshlets"));
        graph.Supply(
            k_PositionsHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions"));
        graph.Supply(
            k_MeshletVerticesHeapKey,
            UploadBuffer(
                resources, std::as_bytes(std::span{ scene.MeshletVerticesWords }), k_Srv, "MeshletVerts"));
        graph.Supply(
            k_MeshletTrianglesHeapKey,
            UploadBuffer(
                resources, std::as_bytes(std::span{ scene.MeshletTrianglesWords }), k_Srv, "MeshletTris"));
    }

    void DestroyMeshDrawSceneBuffers(loom::Graph& graph, ResourceContext& resources)
    {
        std::array<GraphicsResource, 9> ownedImports
        {
            graph.BufferOf(k_ViewParamsKey),
            graph.BufferOf(k_PartsKey),
            graph.BufferOf(k_LodsKey),
            graph.BufferOf(k_InstancesKey),
            graph.BufferOf(k_MaterialTableKey),
            graph.BufferOf(k_MeshletsHeapKey),
            graph.BufferOf(k_PositionsHeapKey),
            graph.BufferOf(k_MeshletVerticesHeapKey),
            graph.BufferOf(k_MeshletTrianglesHeapKey),
        };

        for (GraphicsResource& res : ownedImports)
        {
            DestroyBuffer(resources, res);
        }
    }

    void AddMeshDrawComputePasses(loom::SequenceBuilder& seq,
                                  int32_t inst_groups_x,
                                  int32_t inst_groups_y,
                                  std::span<const loom::PassKey, 5> pass_keys)
    {
        const auto buildClear = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("MeshDrawKernels", "ClearCountersCS");
            pass.Bind("Counters", k_CountersKey, loom::AccessModifier::WriteOnly);
            pass.Bind("DispatchArgs", k_DispatchArgsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(32, 1, 1);
        };
        seq.AddDispatch(pass_keys[0], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildClear);

        const auto buildPass1 = [inst_groups_x, inst_groups_y](loom::DispatchBuilder& pass)
        {
            pass.Shader("MeshDrawKernels", "CullInstancesCS");
            pass.Bind("ViewParams", k_ViewParamsKey);
            pass.Bind("Parts", k_PartsKey);
            pass.Bind("Lods", k_LodsKey);
            pass.Bind("Instances", k_InstancesKey);
            pass.Bind("Counters", k_CountersKey);
            pass.Bind("Chunks", k_ChunksKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(inst_groups_x * 64, inst_groups_y, 1);
        };
        seq.AddDispatch(pass_keys[1], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPass1);

        const auto buildPrep = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("MeshDrawKernels", "PrepMeshletArgsCS");
            pass.Bind("ViewParams", k_ViewParamsKey);
            pass.Bind("Counters", k_CountersKey);
            pass.Bind("DispatchArgs", k_DispatchArgsKey);
            pass.DispatchThreads(1, 1, 1);
        };
        seq.AddDispatch(pass_keys[2], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPrep);

        const auto buildPass2 = [](loom::DispatchBuilder& pass)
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
        };
        seq.AddDispatch(pass_keys[3], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPass2);

        const auto buildPass3 = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("MeshDrawKernels", "BuildDrawArgsCS");
            pass.Bind("ViewParams", k_ViewParamsKey);
            pass.Bind("Counters", k_CountersKey);
            pass.Bind("DispatchArgs", k_DispatchArgsKey);
            pass.Bind("DrawArgs", k_DrawArgsKey, loom::AccessModifier::WriteOnly);
            pass.DispatchThreads(1, 1, 1);
        };
        seq.AddDispatch(pass_keys[4], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPass3);
    }

    std::vector<DrawGroup> BuildDrawGroups(const IndexedDrawList& draw_list,
                                           std::vector<IndexedDrawParams>& out_flat_params)
    {
        out_flat_params.clear();
        out_flat_params.reserve(draw_list.Entries.size());
        std::vector<DrawGroup> groups;

        for (uint32_t i = 0u; i < static_cast<uint32_t>(draw_list.Entries.size()); ++i)
        {
            const IndexedDrawEntry& entry = draw_list.Entries[i];
            out_flat_params.push_back(entry.Params);

            if (!groups.empty() &&
                groups.back().PartIndex == entry.Params.PartIndex &&
                groups.back().LodIndex == entry.LodIndex &&
                groups.back().Cull == entry.Cull)
            {
                ++groups.back().InstanceCount;
            }
            else
            {
                groups.push_back(DrawGroup
                {
                    .PartIndex = entry.Params.PartIndex,
                    .LodIndex = entry.LodIndex,
                    .FirstInstance = i,
                    .InstanceCount = 1u,
                    .Cull = entry.Cull,
                });
            }
        }

        return groups;
    }

    MeshletRunOutput RunMeshletsGraph(HeadlessBoot& boot,
                                      const SceneData& scene,
                                      const MeshDrawViewParams& params,
                                      uint32_t max_chunks,
                                      uint32_t max_visible,
                                      uint32_t max_indices,
                                      const RunOptions& options)
    {
        MeshletRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t countersBytes = k_CounterWordCount * sizeof(uint32_t);
        const uint64_t chunksBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_chunks) * sizeof(ChunkRecord));
        const uint64_t visibleBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_visible) * sizeof(VisibleMeshletRecord));
        const uint64_t dispatchArgsBytes = k_DispatchArgWordCount * sizeof(uint32_t);
        const uint64_t drawArgsBytes = k_DrawArgWordCount * sizeof(uint32_t);
        const uint64_t indicesBytes =
            std::max<uint64_t>(4u, static_cast<uint64_t>(max_indices) * sizeof(uint32_t));
        const uint64_t depthBytes = static_cast<uint64_t>(options.DepthWidth) *
                                    static_cast<uint64_t>(options.DepthHeight) * sizeof(float);

        uint64_t readbackTotal = options.CopyDepth ? depthBytes : 0u;

        if (options.ComputeReadback == ComputeReadbackMode::CountersOnly)
        {
            readbackTotal += countersBytes;
        }
        else if (options.ComputeReadback == ComputeReadbackMode::Full)
        {
            readbackTotal +=
                countersBytes + dispatchArgsBytes + drawArgsBytes + visibleBytes + indicesBytes;
        }

        const std::optional<GraphicsResource> readbackOpt =
            CreateReadbackBuffer(resources, readbackTotal, "MeshletsReadback");

        if (!readbackOpt.has_value())
        {
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        GraphicsResource readback = *readbackOpt;
        CopyRequest copy
        {
            .Readback = readback,
            .CountersBytes = countersBytes,
            .DispatchArgsBytes = dispatchArgsBytes,
            .DrawArgsBytes = drawArgsBytes,
            .VisibleBytes = visibleBytes,
            .IndicesBytes = indicesBytes,
            .DepthBytes = depthBytes,
            .DepthWidth = options.DepthWidth,
            .DepthHeight = options.DepthHeight,
            .ComputeReadback = options.ComputeReadback,
            .CopyDepth = options.CopyDepth,
            .CountersKey = k_CountersKey,
            .DispatchArgsKey = k_DispatchArgsKey,
            .DrawArgsKey = k_DrawArgsKey,
            .VisibleKey = k_VisibleMeshletsKey,
            .IndicesKey = k_IndicesKey,
            .DepthKey = k_DepthKey,
        };

        loom::GraphBuilder builder{ "MeshletDraw.Graph", "MeshletDraw.Shaders" };
        ImportMeshDrawSceneBuffers(builder, scene);
        DeclareFrameBuffer(builder, k_CountersKey, countersBytes);
        DeclareFrameBuffer(builder, k_ChunksKey, chunksBytes);
        DeclareFrameBuffer(builder, k_VisibleMeshletsKey, visibleBytes);
        DeclareFrameBuffer(builder, k_DispatchArgsKey, dispatchArgsBytes);
        DeclareFrameBuffer(builder, k_DrawArgsKey, drawArgsBytes);
        DeclareFrameBuffer(builder, k_IndicesKey, indicesBytes);
        DeclareDepthImage(builder, options.DepthWidth, options.DepthHeight);

        const int32_t instanceGroups =
            std::max(1, (static_cast<int32_t>(scene.Instances.size()) + 63) / 64);
        const int32_t instGroupsX = std::min(instanceGroups, static_cast<int32_t>(k_MaxDispatchX));
        const int32_t instGroupsY =
            (instanceGroups + static_cast<int32_t>(k_MaxDispatchX) - 1) /
            static_cast<int32_t>(k_MaxDispatchX);

        static constexpr std::array<loom::PassKey, 5> k_ComputeKeys
        {
            loom::PassKey{ "MeshDraw.Clear" },
            loom::PassKey{ "MeshDraw.Pass1Instances" },
            loom::PassKey{ "MeshDraw.PrepPass2Args" },
            loom::PassKey{ "MeshDraw.Pass2Meshlets" },
            loom::PassKey{ "MeshDraw.Pass3Arguments" },
        };
        constexpr loom::PassKey k_Pass4{ "MeshDraw.Pass4Indices" };
        constexpr loom::PassKey k_ReadPass{ "MeshDraw.Readback" };
        static constexpr std::array<loom::PassKey, k_BinCount> k_BinPassKeys
        {
            loom::PassKey{ "MeshDraw.Bin0" },  loom::PassKey{ "MeshDraw.Bin1" },
            loom::PassKey{ "MeshDraw.Bin2" },  loom::PassKey{ "MeshDraw.Bin3" },
            loom::PassKey{ "MeshDraw.Bin4" },  loom::PassKey{ "MeshDraw.Bin5" },
            loom::PassKey{ "MeshDraw.Bin6" },  loom::PassKey{ "MeshDraw.Bin7" },
            loom::PassKey{ "MeshDraw.Bin8" },  loom::PassKey{ "MeshDraw.Bin9" },
            loom::PassKey{ "MeshDraw.Bin10" }, loom::PassKey{ "MeshDraw.Bin11" },
        };

        std::vector<std::string> passNames;

        for (const loom::PassKey& key : k_ComputeKeys)
        {
            passNames.emplace_back(key.Name);
        }

        passNames.emplace_back(k_Pass4.Name);

        for (const loom::PassKey& binKey : k_BinPassKeys)
        {
            passNames.emplace_back(binKey.Name);
        }

        if (readbackTotal > 0u)
        {
            passNames.emplace_back(k_ReadPass.Name);
        }

        const int32_t totalPasses = static_cast<int32_t>(passNames.size());

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            AddMeshDrawComputePasses(seq, instGroupsX, instGroupsY, k_ComputeKeys);

            const auto buildPass4 = [](loom::DispatchBuilder& pass)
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
            };
            seq.AddDispatch(k_Pass4, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPass4);

            for (uint32_t bin = 0u; bin < k_BinCount; ++bin)
            {
                const bool twoSided = (bin & 1u) != 0u;
                const bool firstBin = (bin == 0u);
                const int64_t argOffset = static_cast<int64_t>(bin) * 20;
                const auto buildBin = [argOffset, twoSided, firstBin](loom::DrawBuilder& pass)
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
                    pass.DrawIndirect(k_DrawArgsKey, argOffset);
                };
                seq.AddDraw(
                    k_BinPassKeys[bin], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildBin);
            }

            if (readbackTotal > 0u)
            {
                const auto buildRead = [&copy, &options](loom::RecordBuilder& pass)
                {
                    if (options.ComputeReadback == ComputeReadbackMode::CountersOnly)
                    {
                        pass.Uses(k_CountersKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                    }
                    else if (options.ComputeReadback == ComputeReadbackMode::Full)
                    {
                        pass.Uses(k_CountersKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_DispatchArgsKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_DrawArgsKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                        pass.Uses(k_VisibleMeshletsKey,
                                  loom::ResourceAccess::Read,
                                  loom::BufferUse::TransferSource);
                        pass.Uses(k_IndicesKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                    }

                    if (options.CopyDepth)
                    {
                        pass.Uses(k_DepthKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
                    }

                    pass.Record(
                        Delegate<void(loom::RecordContext&)>::Create<CopyRequest, &CopyRequest::Record>(&copy));
                };
                seq.AddRecord(k_ReadPass, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildRead);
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
            .Timestamps = options.EnableTimestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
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

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        SupplyMeshDrawSceneBuffers(*graph, resources, scene, params);

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        bool ran = false;

        if (options.EnableTimestamps)
        {
            out.Timings = CollectTimings(*graph,
                                         resources,
                                         totalPasses,
                                         options.WarmupFrames,
                                         options.MeasureFrames,
                                         passNames);
            ran = out.Timings.has_value();
        }
        else
        {
            ran = TickUntilAllRan(*graph, resources, totalPasses);
        }

        DestroyMeshDrawSceneBuffers(*graph, resources);
        graph.reset();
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

            if (options.ComputeReadback == ComputeReadbackMode::CountersOnly)
            {
                std::memcpy(out.Counters.data(), base + cursor, countersBytes);
                cursor += static_cast<size_t>(countersBytes);
            }
            else if (options.ComputeReadback == ComputeReadbackMode::Full)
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

            if (options.CopyDepth)
            {
                out.DepthPixels.resize(static_cast<size_t>(options.DepthWidth) *
                                       static_cast<size_t>(options.DepthHeight));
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
                                     const IndexedDrawList& draw_list,
                                     const RunOptions& options)
    {
        IndexedRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t depthBytes = static_cast<uint64_t>(options.DepthWidth) *
                                    static_cast<uint64_t>(options.DepthHeight) * sizeof(float);
        const std::optional<GraphicsResource> readbackOpt =
            CreateReadbackBuffer(resources, options.CopyDepth ? depthBytes : 0u, "IndexedReadback");

        if (!readbackOpt.has_value())
        {
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        GraphicsResource readback = *readbackOpt;
        CopyRequest copy
        {
            .Readback = readback,
            .DepthBytes = depthBytes,
            .DepthWidth = options.DepthWidth,
            .DepthHeight = options.DepthHeight,
            .ComputeReadback = ComputeReadbackMode::None,
            .CopyDepth = options.CopyDepth,
            .DepthKey = k_DepthKey,
        };

        std::vector<IndexedDrawParams> flatParams;
        const std::vector<DrawGroup> groups = BuildDrawGroups(draw_list, flatParams);

        loom::GraphBuilder builder{ "IndexedDraw.Graph", "IndexedDraw.Shaders" };
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_ViewParamsKey,
            .ByteSize = static_cast<int64_t>(sizeof(MeshDrawViewParams)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PartsKey,
            .ByteSize = ClampedBufferBytes(scene.Parts.size(), sizeof(MeshPartRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_InstancesKey,
            .ByteSize = ClampedBufferBytes(scene.Instances.size(), sizeof(InstanceRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PositionsHeapKey,
            .ByteSize = ClampedBufferBytes(scene.PositionsWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_StaticIndices16Key,
            .ByteSize = ClampedBufferBytes(scene.StaticIndices16.size(), sizeof(uint16_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_StaticIndices32Key,
            .ByteSize = ClampedBufferBytes(scene.StaticIndices32.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_IndexedParamsKey,
            .ByteSize = ClampedBufferBytes(flatParams.size(), sizeof(IndexedDrawParams)),
        });
        DeclareDepthImage(builder, options.DepthWidth, options.DepthHeight);

        std::vector<std::string> passNames;
        passNames.reserve(groups.size() + (options.CopyDepth ? 1u : 0u));

        for (size_t i = 0u; i < groups.size(); ++i)
        {
            passNames.push_back(std::format("Indexed.G{}", i));
        }

        if (options.CopyDepth)
        {
            passNames.emplace_back("Indexed.Readback");
        }

        const int32_t totalPasses = static_cast<int32_t>(passNames.size());

        if (totalPasses == 0)
        {
            DestroyBuffer(resources, readback);
            out.Ok = true;
            return out;
        }

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            for (size_t i = 0u; i < groups.size(); ++i)
            {
                const DrawGroup& g = groups[i];
                const MeshPartRecord& part = scene.Parts[g.PartIndex];
                const MeshLodRecord& lod = scene.Lods[part.FirstLod + g.LodIndex];
                const bool first = (i == 0u);
                const bool index32Bit = (part.Flags & k_PartFlagIndex32Bit) != 0u;
                const loom::PassKey key = loom::PassKey::FromName(builder, passNames[i]);

                const auto buildDraw = [g, part, lod, first, index32Bit](loom::DrawBuilder& pass)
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

                    if (index32Bit)
                    {
                        pass.IndexBuffer(k_StaticIndices32Key, loom::IndexType::UInt32);
                    }
                    else
                    {
                        pass.IndexBuffer(k_StaticIndices16Key, loom::IndexType::UInt16);
                    }

                    pass.DrawIndexed(static_cast<int32_t>(lod.IndexCount),
                                     static_cast<int32_t>(g.InstanceCount),
                                     static_cast<int32_t>(part.IndexBase + lod.FirstIndex),
                                     0,
                                     static_cast<int32_t>(g.FirstInstance));
                };
                seq.AddDraw(key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildDraw);
            }

            if (options.CopyDepth)
            {
                const auto buildRead = [&copy](loom::RecordBuilder& pass)
                {
                    pass.Uses(k_DepthKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
                    pass.Record(
                        Delegate<void(loom::RecordContext&)>::Create<CopyRequest, &CopyRequest::Record>(&copy));
                };
                seq.AddRecord(loom::PassKey{ "Indexed.Readback" },
                              loom::RunPolicy::EveryFrame,
                              loom::QueueAffinity::Graphics,
                              buildRead);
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
            .Timestamps = options.EnableTimestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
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
            BufferUsageBits::ComputeShaderSRV | BufferUsageBits::VertexShaderSRV |
            BufferUsageBits::MeshShaderSRV;
        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        graph->Supply(k_ViewParamsKey,
                      UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "ViewParams"));
        graph->Supply(k_PartsKey,
                      UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "Parts"));
        graph->Supply(k_InstancesKey,
                      UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "Instances"));
        graph->Supply(
            k_PositionsHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "Positions"));
        graph->Supply(k_StaticIndices16Key,
                      UploadBuffer(resources,
                                   std::as_bytes(std::span{ scene.StaticIndices16 }),
                                   BufferUsageBits::IndexInput,
                                   "StaticIndices16"));
        graph->Supply(k_StaticIndices32Key,
                      UploadBuffer(resources,
                                   std::as_bytes(std::span{ scene.StaticIndices32 }),
                                   BufferUsageBits::IndexInput,
                                   "StaticIndices32"));
        graph->Supply(k_IndexedParamsKey,
                      UploadBuffer(resources, std::as_bytes(std::span{ flatParams }), k_Srv, "IndexedParams"));

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        bool ran = false;

        if (options.EnableTimestamps)
        {
            out.Timings = CollectTimings(*graph,
                                         resources,
                                         totalPasses,
                                         options.WarmupFrames,
                                         options.MeasureFrames,
                                         passNames);
            ran = out.Timings.has_value();
        }
        else
        {
            ran = TickUntilAllRan(*graph, resources, totalPasses);
        }

        std::array<GraphicsResource, 7> ownedImports
        {
            graph->BufferOf(k_ViewParamsKey),
            graph->BufferOf(k_PartsKey),
            graph->BufferOf(k_InstancesKey),
            graph->BufferOf(k_PositionsHeapKey),
            graph->BufferOf(k_StaticIndices16Key),
            graph->BufferOf(k_StaticIndices32Key),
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

        if (options.CopyDepth)
        {
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, depthBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete)
            {
                DestroyBuffer(resources, readback);
                out.ValidationOrSinkErrors = 1u;
                return out;
            }

            out.DepthPixels.resize(static_cast<size_t>(options.DepthWidth) *
                                   static_cast<size_t>(options.DepthHeight));
            std::memcpy(out.DepthPixels.data(), mapReply.Get(), depthBytes);
            [[maybe_unused]] const rhi::FutureState unmapped =
                resources.Wait(resources.UnmapBuffer(readback, depthBytes, 0u), k_TimeoutNs);
        }

        DestroyBuffer(resources, readback);
        out.Ok = true;
        return out;
    }

    MeshShaderRunOutput RunMeshShaderGraph(HeadlessBoot& boot,
                                           const SceneData& scene,
                                           const MeshDrawViewParams& params,
                                           uint32_t max_chunks,
                                           uint32_t max_visible,
                                           const RunOptions& options)
    {
        MeshShaderRunOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t countersBytes = k_CounterWordCount * sizeof(uint32_t);
        const uint64_t chunksBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_chunks) * sizeof(ChunkRecord));
        const uint64_t visibleBytes =
            std::max<uint64_t>(16u, static_cast<uint64_t>(max_visible) * sizeof(VisibleMeshletRecord));
        const uint64_t dispatchArgsBytes = k_DispatchArgWordCount * sizeof(uint32_t);
        const uint64_t drawArgsBytes = k_DrawArgWordCount * sizeof(uint32_t);

        const bool readCounters = (options.ComputeReadback == ComputeReadbackMode::CountersOnly);
        const std::optional<GraphicsResource> readbackOpt =
            CreateReadbackBuffer(resources, readCounters ? countersBytes : 0u, "MeshShaderCountersReadback");

        if (!readbackOpt.has_value())
        {
            out.ValidationOrSinkErrors = 1u;
            return out;
        }

        GraphicsResource readback = *readbackOpt;
        CopyRequest copy
        {
            .Readback = readback,
            .CountersBytes = countersBytes,
            .ComputeReadback = readCounters ? ComputeReadbackMode::CountersOnly : ComputeReadbackMode::None,
            .CopyDepth = false,
            .CountersKey = k_CountersKey,
        };

        loom::GraphBuilder builder{ "MeshShaderDraw.Graph", "MeshShaderDraw.Shaders" };
        ImportMeshDrawSceneBuffers(builder, scene);
        DeclareFrameBuffer(builder, k_CountersKey, countersBytes);
        DeclareFrameBuffer(builder, k_ChunksKey, chunksBytes);
        DeclareFrameBuffer(builder, k_VisibleMeshletsKey, visibleBytes);
        DeclareFrameBuffer(builder, k_DispatchArgsKey, dispatchArgsBytes);
        DeclareFrameBuffer(builder, k_DrawArgsKey, drawArgsBytes);
        DeclareDepthImage(builder, options.DepthWidth, options.DepthHeight);

        const int32_t instanceGroups =
            std::max(1, (static_cast<int32_t>(scene.Instances.size()) + 63) / 64);
        const int32_t instGroupsX = std::min(instanceGroups, static_cast<int32_t>(k_MaxDispatchX));
        const int32_t instGroupsY =
            (instanceGroups + static_cast<int32_t>(k_MaxDispatchX) - 1) /
            static_cast<int32_t>(k_MaxDispatchX);

        static constexpr std::array<loom::PassKey, 5> k_ComputeKeys
        {
            loom::PassKey{ "MS.Clear" },
            loom::PassKey{ "MS.Pass1" },
            loom::PassKey{ "MS.PrepArgs" },
            loom::PassKey{ "MS.Pass2" },
            loom::PassKey{ "MS.Pass3" },
        };

        std::vector<std::string> passNames;

        for (const loom::PassKey& key : k_ComputeKeys)
        {
            passNames.emplace_back(key.Name);
        }

        passNames.emplace_back("MS.Draw");

        if (readCounters)
        {
            passNames.emplace_back("MS.Readback");
        }

        const int32_t totalPasses = static_cast<int32_t>(passNames.size());

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            AddMeshDrawComputePasses(seq, instGroupsX, instGroupsY, k_ComputeKeys);

            const auto buildDraw = [](loom::DrawBuilder& pass)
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
            };
            seq.AddDraw(
                loom::PassKey{ "MS.Draw" }, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildDraw);

            if (readCounters)
            {
                const auto buildRead = [&copy](loom::RecordBuilder& pass)
                {
                    pass.Uses(k_CountersKey, loom::ResourceAccess::Read, loom::BufferUse::TransferSource);
                    pass.Record(
                        Delegate<void(loom::RecordContext&)>::Create<CopyRequest, &CopyRequest::Record>(&copy));
                };
                seq.AddRecord(loom::PassKey{ "MS.Readback" },
                              loom::RunPolicy::EveryFrame,
                              loom::QueueAffinity::Graphics,
                              buildRead);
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
            .Timestamps = options.EnableTimestamps ? loom::PassTimestamps::On : loom::PassTimestamps::Off,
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

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        SupplyMeshDrawSceneBuffers(*graph, resources, scene, params);

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        bool ran = false;

        if (options.EnableTimestamps)
        {
            out.Timings = CollectTimings(*graph,
                                         resources,
                                         totalPasses,
                                         options.WarmupFrames,
                                         options.MeasureFrames,
                                         passNames);
            ran = out.Timings.has_value();
        }
        else
        {
            ran = TickUntilAllRan(*graph, resources, totalPasses);
        }

        DestroyMeshDrawSceneBuffers(*graph, resources);
        graph.reset();
        out.ValidationOrSinkErrors = static_cast<uint32_t>(sink.ErrorCount());

        if (ran && out.ValidationOrSinkErrors == 0u && readCounters)
        {
            rhi::ResourceFuture<void*> mapReply = resources.MapBuffer(readback, countersBytes, 0u);

            if (resources.Wait(mapReply, k_TimeoutNs) == rhi::FutureState::Complete)
            {
                std::memcpy(out.Counters.data(), mapReply.Get(), countersBytes);
                [[maybe_unused]] const rhi::FutureState unmapped =
                    resources.Wait(resources.UnmapBuffer(readback, countersBytes, 0u), k_TimeoutNs);
            }
            else
            {
                out.ValidationOrSinkErrors = 1u;
            }
        }

        DestroyBuffer(resources, readback);
        out.Ok = ran && (out.ValidationOrSinkErrors == 0u);
        return out;
    }

    IndexedDrawList BuildIndexedDrawList(const SceneData& scene, const MeshDrawViewParams& params)
    {
        IndexedDrawList list{};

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
                                                  (worldCenter.z * worldCenter.z)) -
                                            worldRadius,
                                        0.001f);
            const bool mirrored = Determinant3x3(inst) < 0.0f;

            for (uint32_t lp = 0u; lp < inst.PartCount; ++lp)
            {
                const uint32_t partIdx = inst.FirstPart + lp;
                const MeshPartRecord& part = scene.Parts[partIdx];

                if (part.LodCount == 0u)
                {
                    continue;
                }

                const uint32_t chosenLod = SelectPartLodCpu(scene, part, maxScale, dist, params);
                const MeshLodRecord& lod = scene.Lods[part.FirstLod + chosenLod];
                const uint32_t matEntry = scene.MaterialTable[inst.FirstMaterial + lp];
                const bool twoSided = IsTwoSided(matEntry);
                const loom::CullMode cull =
                    twoSided ? loom::CullMode::None
                             : (mirrored ? loom::CullMode::Front : loom::CullMode::Back);

                list.Entries.push_back(IndexedDrawEntry
                {
                    .Params = IndexedDrawParams{ .InstanceIndex = instIdx, .PartIndex = partIdx },
                    .LodIndex = chosenLod,
                    .Cull = cull,
                });
                list.TotalTriangles += lod.IndexCount / 3u;
            }
        }

        // Sort so consecutive entries sharing (part, lod, cull) batch into one instanced DrawIndexed pass.
        std::ranges::sort(list.Entries, [](const IndexedDrawEntry& a, const IndexedDrawEntry& b)
        {
            if (a.Params.PartIndex != b.Params.PartIndex)
            {
                return a.Params.PartIndex < b.Params.PartIndex;
            }

            if (a.LodIndex != b.LodIndex)
            {
                return a.LodIndex < b.LodIndex;
            }

            if (a.Cull != b.Cull)
            {
                return static_cast<uint8_t>(a.Cull) < static_cast<uint8_t>(b.Cull);
            }

            return a.Params.InstanceIndex < b.Params.InstanceIndex;
        });

        return list;
    }

    uint64_t SumBinTriangles(const std::array<uint32_t, k_CounterWordCount>& counters) noexcept
    {
        uint64_t total = 0u;

        for (uint32_t b = 0u; b < k_BinCount; ++b)
        {
            total += counters[k_CounterBinTrianglesBase + b];
        }

        return total;
    }

    int32_t RunChecks1To4(HeadlessBoot& boot, const SceneData& scene)
    {
        int32_t failures = 0;

        MeshDrawViewParams baseParams{};
        FillCameraViewParams(baseParams,
                             math::Float3{ 0.0f, 0.0f, 0.0f },
                             math::Float3{ 0.0f, 0.0f, -8.0f },
                             1.0f,
                             1.0f,
                             0.1f,
                             k_CheckDepthSize);
        baseParams.InstanceCount = static_cast<uint32_t>(scene.Instances.size());
        baseParams.MaxChunks = 1024u;
        baseParams.MaxVisibleMeshlets = 4096u;
        baseParams.TriangleBudget = k_DefaultTriangleBudget;

        // Check 1: CPU vs GPU decoded Indices triangle sets per bin with culling on.
        {
            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::Full, .CopyDepth = true };
            const CpuReferenceResult cpu = RunCpuReference(scene, baseParams);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(
                boot, scene, baseParams, baseParams.MaxChunks, baseParams.MaxVisibleMeshlets, 100000u, opts);

            std::array<std::vector<CanonicalTriangle>, k_BinCount> gpuTris;
            const bool decoded = gpuOut.Ok && DecodeGpuIndexTriangles(scene, gpuOut, gpuTris, "Check 1");
            const int32_t triErr =
                decoded ? CompareTriangleSets(cpu.TrianglesPerBin, gpuTris, "Check 1") : 1;
            const bool ok = decoded && (triErr == 0) &&
                            (gpuOut.Counters[k_CounterDroppedCount] == 0u) && (cpu.DroppedCount == 0u);
            std::cout << std::format(
                "[Check 1] CPU vs GPU decoded Indices: {} visible meshlets, dropped={}, {}\n",
                gpuOut.Counters[k_CounterVisibleMeshletCount],
                gpuOut.Counters[k_CounterDroppedCount],
                ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 2: All culling off, decoded Indices match static LOD 0 index buffer triangles.
        {
            MeshDrawViewParams params = baseParams;
            params.Flags = k_ViewFlagDisableFrustumCull | k_ViewFlagDisableConeCull | k_ViewFlagForceLod;
            params.ForcedLod = 0u;

            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::Full };
            const MeshletRunOutput gpuOut = RunMeshletsGraph(
                boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, opts);

            std::array<std::vector<CanonicalTriangle>, k_BinCount> gpuTris;
            const bool decoded = gpuOut.Ok && DecodeGpuIndexTriangles(scene, gpuOut, gpuTris, "Check 2");
            const auto staticTris = BuildStaticLod0Triangles(scene, params);
            const int32_t triErr = decoded ? CompareTriangleSets(staticTris, gpuTris, "Check 2") : 1;
            const bool ok = decoded && (triErr == 0) && (gpuOut.Counters[k_CounterDroppedCount] == 0u);
            std::cout << std::format("[Check 2] Culling off decoded Indices vs static LOD0: {} tris, {}\n",
                                     SumBinTriangles(gpuOut.Counters),
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 3 & 4b: Depth parity Indexed vs Meshlets (and mirrored swap fault).
        {
            MeshDrawViewParams params = baseParams;
            params.Flags = k_ViewFlagForceLod;
            params.ForcedLod = 0u;

            const RunOptions depthOpts{ .CopyDepth = true };
            const IndexedDrawList drawList = BuildIndexedDrawList(scene, params);
            const IndexedRunOutput idxOut = RunIndexedGraph(boot, scene, params, drawList, depthOpts);
            const MeshletRunOutput meshOut = RunMeshletsGraph(
                boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, depthOpts);

            const int32_t mismatches = CountDepthMismatches(idxOut.DepthPixels, meshOut.DepthPixels);
            const bool ok = idxOut.Ok && meshOut.Ok && (mismatches == 0);
            std::cout << std::format(
                "[Check 3] Depth parity Indexed vs Meshlets (culling ON): {} mismatched pixels, {}\n",
                mismatches,
                ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;

            MeshDrawViewParams faultParams = params;
            faultParams.Flags |= k_ViewFlagDisableMirroredSwap;
            const MeshletRunOutput faultOut = RunMeshletsGraph(
                boot, scene, faultParams, faultParams.MaxChunks, faultParams.MaxVisibleMeshlets, 100000u, depthOpts);
            const int32_t faultMismatches = CountDepthMismatches(idxOut.DepthPixels, faultOut.DepthPixels);
            const bool faultCaught = faultOut.Ok && (faultMismatches > 0);
            std::cout << std::format(
                "[Check 4b] Planted fault (DisableMirroredSwap): {} mismatched pixels, {}\n",
                faultMismatches,
                faultCaught ? "PASS (fault caught)" : "FAIL");
            failures += faultCaught ? 0 : 1;
        }

        // Check 4a: Planted fault - 1,000-triangle budget reports Dropped > 0 with 0 errors.
        {
            MeshDrawViewParams params = baseParams;
            params.TriangleBudget = 1000u;

            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::Full };
            const MeshletRunOutput gpuOut =
                RunMeshletsGraph(boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 3000u, opts);
            const bool ok = gpuOut.Ok && (gpuOut.Counters[k_CounterDroppedCount] > 0u) &&
                            (gpuOut.ValidationOrSinkErrors == 0u);
            std::cout << std::format("[Check 4a] Planted fault (1000-tri budget): dropped={}, errors={}, {}\n",
                                     gpuOut.Counters[k_CounterDroppedCount],
                                     gpuOut.ValidationOrSinkErrors,
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 4c (F9): Planted fault - MaxChunks = 1 reports Dropped > 0 in both GPU and CPU.
        {
            MeshDrawViewParams params = baseParams;
            params.MaxChunks = 1u;

            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::CountersOnly };
            const CpuReferenceResult cpu = RunCpuReference(scene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(
                boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, 100000u, opts);
            const bool ok = gpuOut.Ok && (gpuOut.Counters[k_CounterDroppedCount] > 0u) &&
                            (cpu.DroppedCount > 0u) && (gpuOut.ValidationOrSinkErrors == 0u);
            std::cout << std::format(
                "[Check 4c] Planted fault (MaxChunks=1): gpuDropped={}, cpuDropped={}, errors={}, {}\n",
                gpuOut.Counters[k_CounterDroppedCount],
                cpu.DroppedCount,
                gpuOut.ValidationOrSinkErrors,
                ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        return failures;
    }

    int32_t RunChecks5And6(HeadlessBoot& boot)
    {
        int32_t failures = 0;

        // Check 5a: 1-meshlet scene.
        {
            SceneData oneScene{};
            const std::optional<PackedMeshMeta> tri =
                AppendCookedMeshToScene(oneScene, BuildSingleTriangleCooked(), 0u);

            if (!tri.has_value())
            {
                return 1;
            }

            oneScene.MaterialTable.push_back(PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));
            oneScene.Instances.push_back(
                MakeInstance(*tri, math::Float3{ 0.0f, 0.0f, -3.0f }, math::Float3{ 1.0f, 1.0f, 1.0f }, 0u, 0u));

            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -3.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_CheckDepthSize);
            params.InstanceCount = 1u;
            params.MaxChunks = 16u;
            params.MaxVisibleMeshlets = 16u;
            params.TriangleBudget = k_DefaultTriangleBudget;

            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::Full };
            const CpuReferenceResult cpu = RunCpuReference(oneScene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(
                boot, oneScene, params, params.MaxChunks, params.MaxVisibleMeshlets, 32u, opts);

            std::array<std::vector<CanonicalTriangle>, k_BinCount> gpuTris;
            const bool decoded = gpuOut.Ok && DecodeGpuIndexTriangles(oneScene, gpuOut, gpuTris, "Check 5a");
            const bool ok = decoded &&
                            (gpuOut.Counters[k_CounterVisibleMeshletCount] == 1u) &&
                            (gpuOut.Counters[k_CounterDroppedCount] == 0u) &&
                            (CompareTriangleSets(cpu.TrianglesPerBin, gpuTris, "Check 5a") == 0);
            std::cout << std::format("[Check 5a] 1-meshlet scene: visible={}, dropped={}, {}\n",
                                     gpuOut.Counters[k_CounterVisibleMeshletCount],
                                     gpuOut.Counters[k_CounterDroppedCount],
                                     ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 5b: > 65,535 visible meshlets (2D dispatch + exact decoded Indices match).
        {
            constexpr uint32_t k_ManyInstances = 66048u;
            SceneData bigScene{};
            const std::optional<PackedMeshMeta> tri =
                AppendCookedMeshToScene(bigScene, BuildSingleTriangleCooked(), 0u);

            if (!tri.has_value())
            {
                return 1;
            }

            bigScene.MaterialTable.reserve(k_ManyInstances);
            bigScene.Instances.reserve(k_ManyInstances);

            for (uint32_t i = 0u; i < k_ManyInstances; ++i)
            {
                bigScene.MaterialTable.push_back(
                    PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, true));
                const uint32_t col = i % 256u;
                const uint32_t row = i / 256u;
                const float x = (static_cast<float>(col) - 128.0f) * 0.02f;
                const float y = (static_cast<float>(row) - 128.0f) * 0.02f;
                bigScene.Instances.push_back(MakeInstance(
                    *tri, math::Float3{ x, y, -10.0f }, math::Float3{ 1.0f, 1.0f, 1.0f }, i, i));
            }

            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -10.0f },
                                 1.2f,
                                 1.0f,
                                 0.1f,
                                 k_CheckDepthSize);
            params.InstanceCount = k_ManyInstances;
            params.MaxChunks = k_ManyInstances;
            params.MaxVisibleMeshlets = k_MaxVisibleMeshletsLimit;
            params.TriangleBudget = 10'000'000u;
            params.Flags = k_ViewFlagDisableFrustumCull | k_ViewFlagDisableConeCull;

            const RunOptions opts{ .ComputeReadback = ComputeReadbackMode::Full };
            const CpuReferenceResult cpu = RunCpuReference(bigScene, params);
            const MeshletRunOutput gpuOut = RunMeshletsGraph(boot,
                                                             bigScene,
                                                             params,
                                                             params.MaxChunks,
                                                             params.MaxVisibleMeshlets,
                                                             k_ManyInstances * 3u,
                                                             opts);

            std::array<std::vector<CanonicalTriangle>, k_BinCount> gpuTris;
            const bool decoded = gpuOut.Ok && DecodeGpuIndexTriangles(bigScene, gpuOut, gpuTris, "Check 5b");
            const bool ok = decoded &&
                            (gpuOut.Counters[k_CounterVisibleMeshletCount] == k_ManyInstances) &&
                            (gpuOut.Counters[k_CounterDroppedCount] == 0u) &&
                            (gpuOut.DispatchArgs[4] > 1u) &&
                            (cpu.VisibleMeshletCount == k_ManyInstances) &&
                            (CompareTriangleSets(cpu.TrianglesPerBin, gpuTris, "Check 5b") == 0);
            std::cout << std::format(
                "[Check 5b] >65535 visible meshlets: visible={}, dispatchY={}, dropped={}, {}\n",
                gpuOut.Counters[k_CounterVisibleMeshletCount],
                gpuOut.DispatchArgs[4],
                gpuOut.Counters[k_CounterDroppedCount],
                ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        // Check 6 (Test Gap #2): Two-part mesh mixing 16-bit and >65,536-vertex 32-bit parts.
        {
            SceneData mixedScene{};
            const std::optional<PackedMeshMeta> mixed =
                AppendCookedMeshToScene(mixedScene, BuildMixed16And32BitTwoPartCooked(), 0u);

            if (!mixed.has_value())
            {
                return 1;
            }

            mixedScene.MaterialTable.push_back(
                PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, true));
            mixedScene.MaterialTable.push_back(
                PackMaterialEntry(vy::cook::MaterialClass::UnlitOpaque, true));
            mixedScene.Instances.push_back(MakeInstance(
                *mixed, math::Float3{ 0.0f, 0.0f, -4.0f }, math::Float3{ 1.0f, 1.0f, 1.0f }, 0u, 0u));

            MeshDrawViewParams params{};
            FillCameraViewParams(params,
                                 math::Float3{ 0.0f, 0.0f, 0.0f },
                                 math::Float3{ 0.0f, 0.0f, -4.0f },
                                 1.0f,
                                 1.0f,
                                 0.1f,
                                 k_CheckDepthSize);
            params.InstanceCount = 1u;
            params.MaxChunks = 16u;
            params.MaxVisibleMeshlets = 16u;
            params.TriangleBudget = k_DefaultTriangleBudget;

            const RunOptions fullDepthOpts
            {
                .ComputeReadback = ComputeReadbackMode::Full,
                .CopyDepth = true,
            };
            const RunOptions depthOpts{ .CopyDepth = true };
            const CpuReferenceResult cpu = RunCpuReference(mixedScene, params);
            const IndexedDrawList drawList = BuildIndexedDrawList(mixedScene, params);
            const IndexedRunOutput idxOut = RunIndexedGraph(boot, mixedScene, params, drawList, depthOpts);
            const MeshletRunOutput meshOut = RunMeshletsGraph(
                boot, mixedScene, params, params.MaxChunks, params.MaxVisibleMeshlets, 64u, fullDepthOpts);

            std::array<std::vector<CanonicalTriangle>, k_BinCount> gpuTris;
            const bool decoded = meshOut.Ok && DecodeGpuIndexTriangles(mixedScene, meshOut, gpuTris, "Check 6");
            const int32_t triErr =
                decoded ? CompareTriangleSets(cpu.TrianglesPerBin, gpuTris, "Check 6") : 1;
            const int32_t depthMismatches = CountDepthMismatches(idxOut.DepthPixels, meshOut.DepthPixels);
            const bool ok = idxOut.Ok && decoded && (triErr == 0) && (depthMismatches == 0) &&
                            (meshOut.Counters[k_CounterDroppedCount] == 0u);
            std::cout << std::format(
                "[Check 6] Mixed 16/32-bit two-part mesh: visible={}, depthMismatches={}, {}\n",
                meshOut.Counters[k_CounterVisibleMeshletCount],
                depthMismatches,
                ok ? "PASS" : "FAIL");
            failures += ok ? 0 : 1;
        }

        return failures;
    }

    int32_t RunChecks(HeadlessBoot& boot)
    {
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
            const uint32_t col = i % 4u;
            const uint32_t row = i / 4u;
            const float x = (static_cast<float>(col) - 1.5f) * 2.5f;
            const float y = (static_cast<float>(row) - 1.0f) * 2.5f;
            const float z = -6.0f - (static_cast<float>(i % 3u) * 1.5f);

            math::Float3 scale{ 1.0f, 1.0f, 1.0f };

            if (i == 2u)
            {
                scale = math::Float3{ -1.0f, 1.0f, 1.0f };
            }
            else if (i == 5u)
            {
                scale = math::Float3{ 1.3f, 0.7f, 1.0f };
            }

            scene.Instances.push_back(MakeInstance(*sphere, math::Float3{ x, y, z }, scale, i, i));
        }

        return RunChecks1To4(boot, scene) + RunChecks5And6(boot);
    }

    void PrintTimings(std::string_view label,
                      const std::optional<TimingSummary>& timings,
                      uint64_t triangles_drawn,
                      std::optional<uint32_t> visible_meshlets,
                      std::optional<uint32_t> dropped)
    {
        if (!timings.has_value())
        {
            std::cout << std::format("  {}: total=n/a (no timestamp block collected)\n", label);
            return;
        }

        if (visible_meshlets.has_value() && dropped.has_value())
        {
            std::cout << std::format(
                "  {}: median({}f) topLevel={:.4f} ms, tris={}, visibleMeshlets={}, dropped={}\n",
                label,
                timings->SampleCount,
                timings->TopLevelMedianMs,
                triangles_drawn,
                *visible_meshlets,
                *dropped);
        }
        else
        {
            std::cout << std::format("  {}: median({}f) topLevel={:.4f} ms, tris={}\n",
                                     label,
                                     timings->SampleCount,
                                     timings->TopLevelMedianMs,
                                     triangles_drawn);
        }

        for (const ScopeMedian& scope : timings->Scopes)
        {
            std::cout << std::format("    - {}: {:.4f} ms\n", scope.Name, scope.MedianMs);
        }
    }

    int32_t RunBenchRow(HeadlessBoot& boot,
                        const SceneData& scene,
                        const MeshDrawViewParams& params,
                        std::string_view cfg_name,
                        std::string_view mode_label,
                        uint32_t tris_per_instance,
                        bool supports_mesh_shader)
    {
        const RunOptions indexedBenchOpts
        {
            .DepthWidth = k_BenchWidth,
            .DepthHeight = k_BenchHeight,
            .ComputeReadback = ComputeReadbackMode::None,
            .CopyDepth = false,
            .EnableTimestamps = true,
            .WarmupFrames = k_BenchWarmupFrames,
            .MeasureFrames = k_BenchMeasureFrames,
        };
        const RunOptions meshletBenchOpts
        {
            .DepthWidth = k_BenchWidth,
            .DepthHeight = k_BenchHeight,
            .ComputeReadback = ComputeReadbackMode::CountersOnly,
            .CopyDepth = false,
            .EnableTimestamps = true,
            .WarmupFrames = k_BenchWarmupFrames,
            .MeasureFrames = k_BenchMeasureFrames,
        };

        int32_t failures = 0;
        const IndexedDrawList drawList = BuildIndexedDrawList(scene, params);
        std::cout << std::format("\n[Bench {} / {}] instances={} sourceTris={}\n",
                                 cfg_name,
                                 mode_label,
                                 params.InstanceCount,
                                 static_cast<uint64_t>(params.InstanceCount) * tris_per_instance);

        const IndexedRunOutput idxOut = RunIndexedGraph(boot, scene, params, drawList, indexedBenchOpts);
        PrintTimings("Indexed", idxOut.Timings, drawList.TotalTriangles, std::nullopt, std::nullopt);

        if (!idxOut.Ok)
        {
            std::cerr << std::format("[FAIL] Bench {} / {} Indexed failed\n", cfg_name, mode_label);
            ++failures;
        }

        const MeshletRunOutput meshOut = RunMeshletsGraph(boot,
                                                          scene,
                                                          params,
                                                          params.MaxChunks,
                                                          params.MaxVisibleMeshlets,
                                                          12'000'000u * 3u,
                                                          meshletBenchOpts);
        const uint32_t meshDropped = meshOut.Counters[k_CounterDroppedCount];
        PrintTimings("Meshlets",
                     meshOut.Timings,
                     SumBinTriangles(meshOut.Counters),
                     meshOut.Counters[k_CounterVisibleMeshletCount],
                     meshDropped);

        if (!meshOut.Ok || meshDropped > 0u)
        {
            std::cerr << std::format("[FAIL] Bench {} / {} Meshlets failed (ok={}, dropped={})\n",
                                     cfg_name,
                                     mode_label,
                                     meshOut.Ok,
                                     meshDropped);
            ++failures;
        }

        if (supports_mesh_shader)
        {
            const MeshShaderRunOutput msOut = RunMeshShaderGraph(
                boot, scene, params, params.MaxChunks, params.MaxVisibleMeshlets, meshletBenchOpts);
            const uint32_t msDropped = msOut.Counters[k_CounterDroppedCount];
            PrintTimings("MeshShaders",
                         msOut.Timings,
                         SumBinTriangles(msOut.Counters),
                         msOut.Counters[k_CounterVisibleMeshletCount],
                         msDropped);

            if (!msOut.Ok || msDropped > 0u)
            {
                std::cerr << std::format("[FAIL] Bench {} / {} MeshShaders failed (ok={}, dropped={})\n",
                                         cfg_name,
                                         mode_label,
                                         msOut.Ok,
                                         msDropped);
                ++failures;
            }
        }
        else
        {
            std::cout << "  MeshShaders: n/a (device does not support MeshShader)\n";
        }

        return failures;
    }

    int32_t RunMeasurements(HeadlessBoot& boot, bool supports_mesh_shader)
    {
#ifdef NDEBUG
        constexpr std::string_view k_Config = "Release/RelWithDebInfo";
#else
        constexpr std::string_view k_Config = "Debug";
#endif
        std::cout << std::format(
            "\n=== Measurements (build={}, {}x{}, warmup={}, median={}f, generated meshes) ===\n",
            k_Config,
            k_BenchWidth,
            k_BenchHeight,
            k_BenchWarmupFrames,
            k_BenchMeasureFrames);
        std::cout << "Note: GPU times use Loom PassTimestamps::On (widens barriers per Loom README).\n";

        SceneData baseMeshScene{};
        const std::optional<PackedMeshMeta> sphere =
            AppendCookedMeshToScene(baseMeshScene, BuildGeneratedSphereCooked(16, 32), 0u);

        if (!sphere.has_value())
        {
            return 1;
        }

        const uint32_t trisPerInstance = baseMeshScene.Lods[0].IndexCount / 3u;
        const float benchAspect = static_cast<float>(k_BenchWidth) / static_cast<float>(k_BenchHeight);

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

        struct BenchMode
        {
            std::string_view Label;
            uint32_t Flags;
        };

        const std::array<BenchMode, 2> modes
        {
            BenchMode{ "cull+lod", 0u },
            BenchMode
            {
                "nocull-lod0",
                k_ViewFlagDisableFrustumCull | k_ViewFlagDisableConeCull | k_ViewFlagForceLod,
            },
        };

        int32_t failures = 0;

        for (const BenchConfig& cfg : configs)
        {
            const uint32_t instanceCount = std::max(1u, cfg.TargetTris / trisPerInstance);
            SceneData scene = baseMeshScene;
            scene.MaterialTable.assign(
                instanceCount, PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));
            scene.Instances.reserve(instanceCount);
            const uint32_t gridSide =
                static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<double>(instanceCount))));

            for (uint32_t i = 0u; i < instanceCount; ++i)
            {
                const uint32_t col = i % gridSide;
                const uint32_t row = i / gridSide;
                const float x = (static_cast<float>(col) - (static_cast<float>(gridSide) * 0.5f)) * 2.5f;
                const float y = (static_cast<float>(row) - (static_cast<float>(gridSide) * 0.5f)) * 2.5f;
                scene.Instances.push_back(MakeInstance(
                    *sphere, math::Float3{ x, y, -cfg.CameraDist }, math::Float3{ 1.0f, 1.0f, 1.0f }, i, i));
            }

            for (const BenchMode& mode : modes)
            {
                MeshDrawViewParams params{};
                FillCameraViewParams(params,
                                     math::Float3{ 0.0f, 0.0f, 0.0f },
                                     math::Float3{ 0.0f, 0.0f, -cfg.CameraDist },
                                     1.0f,
                                     benchAspect,
                                     0.1f,
                                     k_BenchHeight);
                params.InstanceCount = instanceCount;
                params.MaxChunks = instanceCount * 2u;
                params.MaxVisibleMeshlets = k_MaxVisibleMeshletsLimit;
                params.TriangleBudget = 12'000'000u;
                params.Flags = mode.Flags;
                params.ForcedLod = 0u;

                failures += RunBenchRow(
                    boot, scene, params, cfg.Name, mode.Label, trisPerInstance, supports_mesh_shader);
            }
        }

        return failures;
    }

    enum class SmokePath : uint8_t
    {
        Invalid = 0,
        Indexed,
        Meshlets,
        MeshShaders,
    };

    struct SmokeRenderOutput
    {
        bool Ok{ false };
        std::vector<uint8_t> Lambert;
        std::vector<uint8_t> Normal;
        std::vector<uint8_t> Debug;
    };

    struct SmokeCopyRequest
    {
        GraphicsResource Readback;
        int32_t Width{ k_SmokeSize };
        int32_t Height{ k_SmokeSize };

        void Record(loom::RecordContext& context) const
        {
            rhi::CommandBuffer& cmd = context.CommandBuffer();
            const uint64_t planeBytes =
                static_cast<uint64_t>(Width) * static_cast<uint64_t>(Height) * 4u;
            const std::array<loom::ResourceKey<loom::Image>, 3> targets
            {
                k_SmokeLambertKey,
                k_SmokeNormalKey,
                k_SmokeDebugKey,
            };

            for (size_t i = 0u; i < targets.size(); ++i)
            {
                const GraphicsResource img = context.ImageOf(targets[i]);
                rhi::BufferImageCopy region{};
                region.BufferOffset = static_cast<uint64_t>(i) * planeBytes;
                region.Aspect = rhi::ImageAspect::Color;
                region.LayerCount = 1u;
                region.Width = static_cast<uint32_t>(Width);
                region.Height = static_cast<uint32_t>(Height);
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
    };

    void DeclareSmokeColorImage(loom::GraphBuilder& builder, loom::ResourceKey<loom::Image> key)
    {
        builder.Declare(loom::ImageDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(k_SmokeSize, k_SmokeSize, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    void AttachSmokeTargets(loom::DrawBuilder& pass, bool clear)
    {
        pass.Color(0,
                   k_SmokeLambertKey,
                   clear ? loom::ColorLoad::Clear(0.07f, 0.09f, 0.12f, 1.0f) : loom::ColorLoad::Keep(),
                   loom::AttachmentStore::Store,
                   loom::BlendMode::Opaque);
        pass.Color(1,
                   k_SmokeNormalKey,
                   clear ? loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 1.0f) : loom::ColorLoad::Keep(),
                   loom::AttachmentStore::Store,
                   loom::BlendMode::Opaque);
        pass.Color(2,
                   k_SmokeDebugKey,
                   clear ? loom::ColorLoad::Clear(0.04f, 0.05f, 0.07f, 1.0f) : loom::ColorLoad::Keep(),
                   loom::AttachmentStore::Store,
                   loom::BlendMode::Opaque);
        pass.Depth(k_DepthKey,
                   clear ? loom::DepthLoad::Clear(0.0f) : loom::DepthLoad::Keep(),
                   loom::AttachmentStore::Store,
                   loom::CompareOp::GreaterOrEqual,
                   loom::DepthWrite::Enabled);
    }

    void AddSmokeReadbackPass(loom::SequenceBuilder& seq, SmokeCopyRequest& copy)
    {
        constexpr loom::PassKey k_SmokeRead{ "MeshSmoke.Readback" };
        const auto buildRead = [&copy](loom::RecordBuilder& pass)
        {
            pass.Uses(k_SmokeLambertKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Uses(k_SmokeNormalKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Uses(k_SmokeDebugKey, loom::ResourceAccess::Read, loom::ImageUse::TransferSource);
            pass.Record(Delegate<void(loom::RecordContext&)>::Create<SmokeCopyRequest,
                                                                     &SmokeCopyRequest::Record>(&copy));
        };
        seq.AddRecord(k_SmokeRead, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildRead);
    }

    SmokeRenderOutput ReadbackSmokePlanes(ResourceContext& resources, GraphicsResource readback)
    {
        SmokeRenderOutput out{};
        const uint64_t planeBytes =
            static_cast<uint64_t>(k_SmokeSize) * static_cast<uint64_t>(k_SmokeSize) * 4u;
        const uint64_t totalBytes = planeBytes * 3u;
        auto mapReply = resources.MapBuffer(readback, totalBytes, 0u);

        if (resources.Wait(mapReply, k_TimeoutNs) != rhi::FutureState::Complete || mapReply.Get() == nullptr)
        {
            return out;
        }

        const auto* src = static_cast<const uint8_t*>(mapReply.Get());
        out.Lambert.assign(src, src + planeBytes);
        out.Normal.assign(src + planeBytes, src + (planeBytes * 2u));
        out.Debug.assign(src + (planeBytes * 2u), src + totalBytes);
        [[maybe_unused]] const rhi::FutureState unmapped =
            resources.Wait(resources.UnmapBuffer(readback, totalBytes, 0u), k_TimeoutNs);
        out.Ok = true;
        return out;
    }

    void ImportSmokeIndexedBuffers(loom::GraphBuilder& builder,
                                   const SceneData& scene,
                                   size_t flat_param_count)
    {
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_ViewParamsKey,
            .ByteSize = static_cast<int64_t>(sizeof(MeshDrawViewParams)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PartsKey,
            .ByteSize = ClampedBufferBytes(scene.Parts.size(), sizeof(MeshPartRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_InstancesKey,
            .ByteSize = ClampedBufferBytes(scene.Instances.size(), sizeof(InstanceRecord)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_PositionsHeapKey,
            .ByteSize = ClampedBufferBytes(scene.PositionsWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_AttributesHeapKey,
            .ByteSize = ClampedBufferBytes(scene.AttributesWords.size(), sizeof(uint32_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_IndexedParamsKey,
            .ByteSize = ClampedBufferBytes(flat_param_count, sizeof(IndexedDrawParams)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_StaticIndices16Key,
            .ByteSize = ClampedBufferBytes(scene.StaticIndices16.size(), sizeof(uint16_t)),
        });
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_StaticIndices32Key,
            .ByteSize = ClampedBufferBytes(scene.StaticIndices32.size(), sizeof(uint32_t)),
        });
        DeclareDepthImage(builder, k_SmokeSize, k_SmokeSize);
        DeclareSmokeColorImage(builder, k_SmokeLambertKey);
        DeclareSmokeColorImage(builder, k_SmokeNormalKey);
        DeclareSmokeColorImage(builder, k_SmokeDebugKey);
    }

    void SupplySmokeIndexedBuffers(loom::Graph& graph,
                                   ResourceContext& resources,
                                   const SceneData& scene,
                                   const MeshDrawViewParams& params,
                                   std::span<const IndexedDrawParams> flat_params)
    {
        constexpr BufferUsageBits k_Srv =
            BufferUsageBits::VertexShaderSRV | BufferUsageBits::FragmentShaderSRV;
        graph.Supply(k_ViewParamsKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ &params, 1u }), k_Srv, "SmokeView"));
        graph.Supply(k_PartsKey,
                     UploadBuffer(resources, std::as_bytes(std::span{ scene.Parts }), k_Srv, "SmokeParts"));
        graph.Supply(
            k_InstancesKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.Instances }), k_Srv, "SmokeInst"));
        graph.Supply(
            k_PositionsHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.PositionsWords }), k_Srv, "SmokePos"));
        graph.Supply(
            k_AttributesHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.AttributesWords }), k_Srv, "SmokeAttr"));
        graph.Supply(k_IndexedParamsKey,
                     UploadBuffer(resources, std::as_bytes(flat_params), k_Srv, "SmokeIdxParams"));
        graph.Supply(k_StaticIndices16Key,
                     UploadBuffer(resources,
                                  std::as_bytes(std::span{ scene.StaticIndices16 }),
                                  BufferUsageBits::IndexInput,
                                  "SmokeIdx16"));
        graph.Supply(k_StaticIndices32Key,
                     UploadBuffer(resources,
                                  std::as_bytes(std::span{ scene.StaticIndices32 }),
                                  BufferUsageBits::IndexInput,
                                  "SmokeIdx32"));
    }

    SmokeRenderOutput RunSmokeIndexedGraph(HeadlessBoot& boot,
                                           const SceneData& scene,
                                           const MeshDrawViewParams& params)
    {
        SmokeRenderOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        IndexedDrawList drawList = BuildIndexedDrawList(scene, params);

        for (IndexedDrawEntry& entry : drawList.Entries)
        {
            entry.Params.Pad0 = entry.LodIndex;
        }

        std::vector<IndexedDrawParams> flatParams;
        const std::vector<DrawGroup> groups = BuildDrawGroups(drawList, flatParams);

        const uint64_t totalBytes =
            static_cast<uint64_t>(k_SmokeSize) * static_cast<uint64_t>(k_SmokeSize) * 4u * 3u;
        const std::optional<GraphicsResource> readbackOpt =
            CreateReadbackBuffer(resources, totalBytes, "SmokeIndexedReadback");

        if (!readbackOpt.has_value())
        {
            return out;
        }

        GraphicsResource readback = *readbackOpt;
        SmokeCopyRequest copy{ .Readback = readback };

        loom::GraphBuilder builder{ "MeshSmoke.Indexed", "MeshSmoke.Shaders" };
        ImportSmokeIndexedBuffers(builder, scene, flatParams.size());

        std::vector<std::string> groupNames;
        groupNames.reserve(groups.size());

        for (size_t i = 0u; i < groups.size(); ++i)
        {
            groupNames.push_back(std::format("MeshSmoke.IdxGroup{}", i));
        }

        const int32_t totalPasses = static_cast<int32_t>(groups.size()) + 1;
        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            for (size_t i = 0u; i < groups.size(); ++i)
            {
                const DrawGroup& group = groups[i];
                const MeshPartRecord& part = scene.Parts[group.PartIndex];
                const MeshLodRecord& lod = scene.Lods[part.FirstLod + group.LodIndex];
                const bool index32 = (part.Flags & k_PartFlagIndex32Bit) != 0u;
                const bool first = (i == 0u);
                const auto buildDraw = [group, part, lod, index32, first](loom::DrawBuilder& pass)
                {
                    pass.Shaders("MeshDrawSmoke", "IndexedSmokeVS", "SmokeFS");
                    pass.Bind("ViewParams", k_ViewParamsKey);
                    pass.Bind("Parts", k_PartsKey);
                    pass.Bind("Instances", k_InstancesKey);
                    pass.Bind("PositionsHeap", k_PositionsHeapKey);
                    pass.Bind("AttributesHeap", k_AttributesHeapKey);
                    pass.Bind("IndexedParams", k_IndexedParamsKey);
                    pass.Raster(loom::RasterState
                    {
                        .Cull = group.Cull,
                        .Front = loom::FrontFace::CounterClockwise,
                    });
                    AttachSmokeTargets(pass, first);
                    pass.IndexBuffer(index32 ? k_StaticIndices32Key : k_StaticIndices16Key,
                                     index32 ? loom::IndexType::UInt32 : loom::IndexType::UInt16);
                    pass.DrawIndexed(static_cast<int32_t>(lod.IndexCount),
                                     static_cast<int32_t>(group.InstanceCount),
                                     static_cast<int32_t>(part.IndexBase + lod.FirstIndex),
                                     0,
                                     static_cast<int32_t>(group.FirstInstance));
                };
                const loom::PassKey key = loom::PassKey::FromName(builder, groupNames[i]);
                seq.AddDraw(key, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildDraw);
            }

            AddSmokeReadbackPass(seq, copy);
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
            return out;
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
            DestroyBuffer(resources, readback);
            return out;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        SupplySmokeIndexedBuffers(*graph, resources, scene, params, flatParams);

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        const bool ran = TickUntilAllRan(*graph, resources, totalPasses);

        std::array<GraphicsResource, 8> owned
        {
            graph->BufferOf(k_ViewParamsKey),
            graph->BufferOf(k_PartsKey),
            graph->BufferOf(k_InstancesKey),
            graph->BufferOf(k_PositionsHeapKey),
            graph->BufferOf(k_AttributesHeapKey),
            graph->BufferOf(k_IndexedParamsKey),
            graph->BufferOf(k_StaticIndices16Key),
            graph->BufferOf(k_StaticIndices32Key),
        };
        graph.reset();

        if (ran)
        {
            out = ReadbackSmokePlanes(resources, readback);
        }

        for (GraphicsResource& res : owned)
        {
            DestroyBuffer(resources, res);
        }

        DestroyBuffer(resources, readback);
        return out;
    }

    void AddSmokeMeshletOrMsDraws(loom::SequenceBuilder& seq, SmokePath path)
    {
        constexpr loom::PassKey k_Pass4{ "MeshSmoke.Pass4" };
        constexpr loom::PassKey k_MsDraw{ "MeshSmoke.MsDraw" };
        static constexpr std::array<loom::PassKey, k_BinCount> k_BinKeys
        {
            loom::PassKey{ "MeshSmoke.Bin0" },  loom::PassKey{ "MeshSmoke.Bin1" },
            loom::PassKey{ "MeshSmoke.Bin2" },  loom::PassKey{ "MeshSmoke.Bin3" },
            loom::PassKey{ "MeshSmoke.Bin4" },  loom::PassKey{ "MeshSmoke.Bin5" },
            loom::PassKey{ "MeshSmoke.Bin6" },  loom::PassKey{ "MeshSmoke.Bin7" },
            loom::PassKey{ "MeshSmoke.Bin8" },  loom::PassKey{ "MeshSmoke.Bin9" },
            loom::PassKey{ "MeshSmoke.Bin10" }, loom::PassKey{ "MeshSmoke.Bin11" },
        };

        if (path == SmokePath::Meshlets)
        {
            const auto buildPass4 = [](loom::DispatchBuilder& pass)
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
            };
            seq.AddDispatch(k_Pass4, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildPass4);

            for (uint32_t bin = 0u; bin < k_BinCount; ++bin)
            {
                const bool twoSided = (bin & 1u) != 0u;
                const bool firstBin = (bin == 0u);
                const int64_t argOffset = static_cast<int64_t>(bin) * 20;
                const auto buildBin = [argOffset, twoSided, firstBin](loom::DrawBuilder& pass)
                {
                    pass.Shaders("MeshDrawSmoke", "MeshletSmokeVS", "SmokeFS");
                    pass.Bind("ViewParams", k_ViewParamsKey);
                    pass.Bind("Parts", k_PartsKey);
                    pass.Bind("Lods", k_LodsKey);
                    pass.Bind("Instances", k_InstancesKey);
                    pass.Bind("PositionsHeap", k_PositionsHeapKey);
                    pass.Bind("AttributesHeap", k_AttributesHeapKey);
                    pass.Bind("MeshletsHeap", k_MeshletsHeapKey);
                    pass.Bind("MeshletVerticesHeap", k_MeshletVerticesHeapKey);
                    pass.Bind("VisibleMeshlets", k_VisibleMeshletsKey);
                    pass.Raster(loom::RasterState
                    {
                        .Cull = twoSided ? loom::CullMode::None : loom::CullMode::Back,
                        .Front = loom::FrontFace::CounterClockwise,
                    });
                    AttachSmokeTargets(pass, firstBin);
                    pass.IndexBuffer(k_IndicesKey, loom::IndexType::UInt32);
                    pass.DrawIndirect(k_DrawArgsKey, argOffset);
                };
                seq.AddDraw(
                    k_BinKeys[bin], loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildBin);
            }

            return;
        }

        const auto buildMs = [](loom::DrawBuilder& pass)
        {
            pass.MeshShaders("MeshDrawSmoke", "", "MeshletSmokeMS", "SmokeFS");
            pass.Bind("ViewParams", k_ViewParamsKey);
            pass.Bind("Parts", k_PartsKey);
            pass.Bind("Lods", k_LodsKey);
            pass.Bind("Instances", k_InstancesKey);
            pass.Bind("PositionsHeap", k_PositionsHeapKey);
            pass.Bind("AttributesHeap", k_AttributesHeapKey);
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
            AttachSmokeTargets(pass, true);
            pass.DrawMeshTasksIndirect(k_DispatchArgsKey, 12);
        };
        seq.AddDraw(k_MsDraw, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, buildMs);
    }

    SmokeRenderOutput RunSmokeMeshletOrMsGraph(HeadlessBoot& boot,
                                               const SceneData& scene,
                                               const MeshDrawViewParams& params,
                                               SmokePath path)
    {
        SmokeRenderOutput out{};
        ResourceContext& resources = boot.Gpu.Resources();
        const rhi::Device& device = *boot.Device.Rhi().GetDevice();
        const bootstrap::DeviceFilter filter = boot.Device.Filter();

        const uint64_t totalBytes =
            static_cast<uint64_t>(k_SmokeSize) * static_cast<uint64_t>(k_SmokeSize) * 4u * 3u;
        const std::optional<GraphicsResource> readbackOpt =
            CreateReadbackBuffer(resources, totalBytes, "SmokeReadback");

        if (!readbackOpt.has_value())
        {
            return out;
        }

        GraphicsResource readback = *readbackOpt;
        SmokeCopyRequest copy{ .Readback = readback };

        loom::GraphBuilder builder{ "MeshSmoke.Graph", "MeshSmoke.Shaders" };
        ImportMeshDrawSceneBuffers(builder, scene);
        builder.Import(loom::BufferImportDeclaration
        {
            .Key = k_AttributesHeapKey,
            .ByteSize = ClampedBufferBytes(scene.AttributesWords.size(), sizeof(uint32_t)),
        });
        DeclareFrameBuffer(builder, k_CountersKey, k_CounterWordCount * sizeof(uint32_t));
        DeclareFrameBuffer(
            builder,
            k_ChunksKey,
            std::max<uint64_t>(16u, static_cast<uint64_t>(params.MaxChunks) * sizeof(ChunkRecord)));
        DeclareFrameBuffer(
            builder,
            k_VisibleMeshletsKey,
            std::max<uint64_t>(16u,
                               static_cast<uint64_t>(params.MaxVisibleMeshlets) *
                                   sizeof(VisibleMeshletRecord)));
        DeclareFrameBuffer(builder, k_DispatchArgsKey, k_DispatchArgWordCount * sizeof(uint32_t));
        DeclareFrameBuffer(builder, k_DrawArgsKey, k_DrawArgWordCount * sizeof(uint32_t));

        if (path == SmokePath::Meshlets)
        {
            DeclareFrameBuffer(
                builder,
                k_IndicesKey,
                std::max<uint64_t>(16u, static_cast<uint64_t>(params.TriangleBudget) * 3u * sizeof(uint32_t)));
        }

        DeclareDepthImage(builder, k_SmokeSize, k_SmokeSize);
        DeclareSmokeColorImage(builder, k_SmokeLambertKey);
        DeclareSmokeColorImage(builder, k_SmokeNormalKey);
        DeclareSmokeColorImage(builder, k_SmokeDebugKey);

        const int32_t instanceGroups =
            std::max(1, (static_cast<int32_t>(scene.Instances.size()) + 63) / 64);
        const int32_t instGroupsX = std::min(instanceGroups, static_cast<int32_t>(k_MaxDispatchX));
        const int32_t instGroupsY =
            (instanceGroups + static_cast<int32_t>(k_MaxDispatchX) - 1) /
            static_cast<int32_t>(k_MaxDispatchX);

        static constexpr std::array<loom::PassKey, 5> k_ComputeKeys
        {
            loom::PassKey{ "MeshSmoke.Clear" },
            loom::PassKey{ "MeshSmoke.Pass1" },
            loom::PassKey{ "MeshSmoke.PrepPass2" },
            loom::PassKey{ "MeshSmoke.Pass2" },
            loom::PassKey{ "MeshSmoke.Pass3" },
        };
        const int32_t totalPasses =
            (path == SmokePath::Meshlets) ? (5 + 1 + static_cast<int32_t>(k_BinCount) + 1) : (5 + 1 + 1);

        const auto steps = [&](loom::SequenceBuilder& seq)
        {
            AddMeshDrawComputePasses(seq, instGroupsX, instGroupsY, k_ComputeKeys);
            AddSmokeMeshletOrMsDraws(seq, path);
            AddSmokeReadbackPass(seq, copy);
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
            return out;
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
            DestroyBuffer(resources, readback);
            return out;
        }

        std::unique_ptr<loom::Graph> graph = std::move(*realized);
        SupplyMeshDrawSceneBuffers(*graph, resources, scene, params);
        constexpr BufferUsageBits k_AttrSrv =
            BufferUsageBits::VertexShaderSRV | BufferUsageBits::MeshShaderSRV;
        graph->Supply(
            k_AttributesHeapKey,
            UploadBuffer(resources, std::as_bytes(std::span{ scene.AttributesWords }), k_AttrSrv, "Attrs"));

        while (!graph->Ready())
        {
            std::this_thread::yield();
        }

        const bool ran = TickUntilAllRan(*graph, resources, totalPasses);

        GraphicsResource attrBuf = graph->BufferOf(k_AttributesHeapKey);
        DestroyMeshDrawSceneBuffers(*graph, resources);
        graph.reset();

        if (ran)
        {
            out = ReadbackSmokePlanes(resources, readback);
        }

        DestroyBuffer(resources, attrBuf);
        DestroyBuffer(resources, readback);
        return out;
    }

    vy::cook::CookedMesh BuildMultiLodSphereCooked()
    {
        vy::cook::CookedMesh cooked{};
        math::Float3 minPos{ 1.0e9f, 1.0e9f, 1.0e9f };
        math::Float3 maxPos{ -1.0e9f, -1.0e9f, -1.0e9f };

        vy::cook::CookedMeshPart part{};
        part.NodeName = "lod_sphere";
        part.MaterialSlotName = "mat0";
        part.MaterialSlotIndex = 0;
        part.VertexOffset = 0;

        AppendSphereLod(cooked, part, 20, 40, 0.0f, minPos, maxPos);
        AppendSphereLod(cooked, part, 12, 24, 0.022f, minPos, maxPos);
        AppendSphereLod(cooked, part, 8, 16, 0.048f, minPos, maxPos);
        AppendSphereLod(cooked, part, 5, 10, 0.080f, minPos, maxPos);

        part.VertexCount = static_cast<int32_t>(cooked.Vertices.size());
        part.Bounds = vy::cook::CanonicalBounds{ .Min = minPos, .Max = maxPos };
        cooked.Bounds = part.Bounds;
        cooked.Parts.push_back(part);
        return cooked;
    }

    // Two-part sphere mesh: part 0 uses 16-bit vertex indices (left), part 1 is padded past
    // 65,536 vertices so it exercises 32-bit meshlet vertex indices (right) in one mesh.
    vy::cook::CookedMesh BuildMixed16And32SmokeMesh()
    {
        constexpr int32_t k_PadVerts = 65600;
        vy::cook::CookedMesh cooked{};
        math::Float3 minPos{ 1.0e9f, 1.0e9f, 1.0e9f };
        math::Float3 maxPos{ -1.0e9f, -1.0e9f, -1.0e9f };

        vy::cook::CookedMeshPart part0{};
        part0.NodeName = "smoke_part16";
        part0.MaterialSlotName = "mat0";
        part0.MaterialSlotIndex = 0;
        part0.VertexOffset = 0;
        AppendSphereLod(cooked, part0, 14, 28, 0.0f, minPos, maxPos);

        for (vy::cook::CanonicalVertex& v : cooked.Vertices)
        {
            v.Position.x -= 1.25f;
        }

        part0.VertexCount = static_cast<int32_t>(cooked.Vertices.size());

        vy::cook::CookedMeshPart part1{};
        part1.NodeName = "smoke_part32";
        part1.MaterialSlotName = "mat1";
        part1.MaterialSlotIndex = 1;
        part1.VertexOffset = part0.VertexCount;

        const size_t padStart = cooked.Vertices.size();
        cooked.Vertices.resize(padStart + static_cast<size_t>(k_PadVerts));

        for (size_t i = padStart; i < cooked.Vertices.size(); ++i)
        {
            cooked.Vertices[i].Position = math::Float3{ 1.25f, 0.0f, 0.0f };
            cooked.Vertices[i].Normal = math::Float3{ 0.0f, 1.0f, 0.0f };
            cooked.Vertices[i].Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f };
        }

        const size_t part1SphereStart = cooked.Vertices.size();
        AppendSphereLod(cooked, part1, 14, 28, 0.0f, minPos, maxPos);

        for (size_t i = part1SphereStart; i < cooked.Vertices.size(); ++i)
        {
            cooked.Vertices[i].Position.x += 1.25f;
        }

        part1.VertexCount = static_cast<int32_t>(cooked.Vertices.size()) - part1.VertexOffset;
        cooked.Bounds = vy::cook::ComputeCanonicalBounds(cooked.Vertices);
        part0.Bounds = cooked.Bounds;
        part1.Bounds = cooked.Bounds;
        cooked.Parts.push_back(std::move(part0));
        cooked.Parts.push_back(std::move(part1));
        return cooked;
    }

    bool WriteBinaryFile(const std::filesystem::path& path, std::span<const uint8_t> bytes)
    {
        std::ofstream file(path, std::ios::binary | std::ios::trunc);

        if (!file.is_open())
        {
            std::cerr << std::format("[FAIL] Cannot open smoke output '{}'\n", path.string());
            return false;
        }

        file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return file.good();
    }

    bool BuildGridSmokeScene(SceneData& out_scene, MeshDrawViewParams& out_params)
    {
        const std::optional<PackedMeshMeta> sphere =
            AppendCookedMeshToScene(out_scene, BuildGeneratedSphereCooked(16, 32), 0u);

        if (!sphere.has_value())
        {
            return false;
        }

        const std::array<std::pair<math::Float3, math::Float3>, 6> placements
        {
            std::pair{ math::Float3{ -2.35f, 1.2f, -7.8f }, math::Float3{ 1.0f, 1.0f, 1.0f } },
            std::pair{ math::Float3{ 0.0f, 1.2f, -7.8f }, math::Float3{ 1.32f, 0.74f, 1.0f } },
            std::pair{ math::Float3{ 2.35f, 1.2f, -7.8f }, math::Float3{ -1.0f, 1.0f, 1.0f } },
            std::pair{ math::Float3{ -2.35f, -1.2f, -7.8f }, math::Float3{ 0.74f, 1.32f, 1.0f } },
            std::pair{ math::Float3{ 0.0f, -1.2f, -7.8f }, math::Float3{ -1.25f, 0.80f, 1.0f } },
            std::pair{ math::Float3{ 2.35f, -1.2f, -7.8f }, math::Float3{ 1.0f, 1.0f, 1.0f } },
        };
        out_scene.MaterialTable.assign(
            placements.size(), PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));

        for (uint32_t i = 0u; i < static_cast<uint32_t>(placements.size()); ++i)
        {
            out_scene.Instances.push_back(
                MakeInstance(*sphere, placements[i].first, placements[i].second, i, i));
        }

        FillCameraViewParams(out_params,
                             math::Float3{ 0.0f, 0.0f, 0.0f },
                             math::Float3{ 0.0f, 0.0f, -7.8f },
                             0.85f,
                             1.0f,
                             0.1f,
                             k_SmokeSize);
        out_params.InstanceCount = static_cast<uint32_t>(out_scene.Instances.size());
        out_params.MaxChunks = 64u;
        out_params.MaxVisibleMeshlets = 4096u;
        out_params.TriangleBudget = 200'000u;
        out_params.Flags = k_ViewFlagForceLod;
        out_params.ForcedLod = 0u;
        out_params.Pad0 = 0u;
        return true;
    }

    bool BuildLodSmokeScene(SceneData& out_scene, MeshDrawViewParams& out_params)
    {
        const std::optional<PackedMeshMeta> lodSphere =
            AppendCookedMeshToScene(out_scene, BuildMultiLodSphereCooked(), 2u);

        if (!lodSphere.has_value())
        {
            return false;
        }

        const std::array<math::Float3, 4> positions
        {
            math::Float3{ -1.25f, 0.90f, -5.0f },
            math::Float3{ 1.55f, 1.05f, -7.8f },
            math::Float3{ -2.45f, -1.75f, -13.5f },
            math::Float3{ 4.30f, -3.10f, -25.0f },
        };
        out_scene.MaterialTable.assign(
            positions.size(), PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false));

        for (uint32_t i = 0u; i < static_cast<uint32_t>(positions.size()); ++i)
        {
            out_scene.Instances.push_back(
                MakeInstance(*lodSphere, positions[i], math::Float3{ 1.0f, 1.0f, 1.0f }, i, i));
        }

        FillCameraViewParams(out_params,
                             math::Float3{ 0.0f, 0.0f, 0.0f },
                             math::Float3{ 0.0f, 0.0f, -10.0f },
                             0.90f,
                             1.0f,
                             0.1f,
                             k_SmokeSize);
        out_params.MaxLodErrorPixels = 1.25f;
        out_params.InstanceCount = static_cast<uint32_t>(out_scene.Instances.size());
        out_params.MaxChunks = 64u;
        out_params.MaxVisibleMeshlets = 4096u;
        out_params.TriangleBudget = 200'000u;
        out_params.Flags = 0u;
        out_params.ForcedLod = 0u;
        out_params.Pad0 = 1u;
        return true;
    }

    int32_t RunSmokeDump(HeadlessBoot& boot,
                         const std::filesystem::path& dump_dir,
                         bool supports_mesh_shader)
    {
        std::error_code ec;
        std::filesystem::create_directories(dump_dir, ec);

        if (ec)
        {
            std::cerr << std::format("[FAIL] create_directories('{}'): {}\n", dump_dir.string(), ec.message());
            return 1;
        }

        SceneData gridScene{};
        MeshDrawViewParams gridParams{};
        SceneData lodScene{};
        MeshDrawViewParams lodParams{};

        if (!BuildGridSmokeScene(gridScene, gridParams) || !BuildLodSmokeScene(lodScene, lodParams))
        {
            return 1;
        }

        SceneData mixedScene{};
        const std::optional<PackedMeshMeta> mixed =
            AppendCookedMeshToScene(mixedScene, BuildMixed16And32SmokeMesh(), 1u);

        if (!mixed.has_value())
        {
            return 1;
        }

        mixedScene.MaterialTable =
        {
            PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false),
            PackMaterialEntry(vy::cook::MaterialClass::StandardOpaque, false),
        };
        mixedScene.Instances.push_back(
            MakeInstance(*mixed, math::Float3{ 0.0f, 0.0f, -6.2f }, math::Float3{ 1.0f, 1.0f, 1.0f }, 0u, 0u));

        MeshDrawViewParams mixedParams{};
        FillCameraViewParams(mixedParams,
                             math::Float3{ 0.0f, 0.0f, 0.0f },
                             math::Float3{ 0.0f, 0.0f, -6.2f },
                             0.85f,
                             1.0f,
                             0.1f,
                             k_SmokeSize);
        mixedParams.InstanceCount = 1u;
        mixedParams.MaxChunks = 64u;
        mixedParams.MaxVisibleMeshlets = 4096u;
        mixedParams.TriangleBudget = 200'000u;
        mixedParams.Flags = k_ViewFlagForceLod;
        mixedParams.ForcedLod = 0u;
        mixedParams.Pad0 = 0u;

        const SmokeRenderOutput mlGrid =
            RunSmokeMeshletOrMsGraph(boot, gridScene, gridParams, SmokePath::Meshlets);
        const SmokeRenderOutput idxGrid = RunSmokeIndexedGraph(boot, gridScene, gridParams);
        const SmokeRenderOutput msGrid =
            supports_mesh_shader
                ? RunSmokeMeshletOrMsGraph(boot, gridScene, gridParams, SmokePath::MeshShaders)
                : SmokeRenderOutput{ .Ok = true };
        const SmokeRenderOutput mlMixed =
            RunSmokeMeshletOrMsGraph(boot, mixedScene, mixedParams, SmokePath::Meshlets);
        const SmokeRenderOutput mlLod =
            RunSmokeMeshletOrMsGraph(boot, lodScene, lodParams, SmokePath::Meshlets);

        if (!mlGrid.Ok || !idxGrid.Ok || !msGrid.Ok || !mlMixed.Ok || !mlLod.Ok)
        {
            std::cerr << "[FAIL] Smoke dump render pass failed\n";
            return 1;
        }

        bool wrote = true;
        wrote = wrote && WriteBinaryFile(dump_dir / "lambert_meshlets.rgba", mlGrid.Lambert);
        wrote = wrote && WriteBinaryFile(dump_dir / "normals_meshlets.rgba", mlGrid.Normal);
        wrote = wrote && WriteBinaryFile(dump_dir / "meshlet_ids.rgba", mlMixed.Debug);
        wrote = wrote && WriteBinaryFile(dump_dir / "lod_levels.rgba", mlLod.Debug);
        wrote = wrote && WriteBinaryFile(dump_dir / "parity_indexed.rgba", idxGrid.Lambert);

        if (supports_mesh_shader)
        {
            wrote = wrote && WriteBinaryFile(dump_dir / "parity_meshshaders.rgba", msGrid.Lambert);
        }

        const std::string manifest = std::format(
            "{{\n"
            "  \"width\": {},\n"
            "  \"height\": {},\n"
            "  \"supports_mesh_shader\": {},\n"
            "  \"tiles\": [\n"
            "    {{ \"id\": \"lambert_meshlets\", \"label\": \"Lambert (Meshlets)\", \"file\": \"lambert_meshlets.rgba\" }},\n"
            "    {{ \"id\": \"normals_meshlets\", \"label\": \"World Normals (GBuffer)\", \"file\": \"normals_meshlets.rgba\" }},\n"
            "    {{ \"id\": \"meshlet_ids\", \"label\": \"Meshlet IDs (16/32b)\", \"file\": \"meshlet_ids.rgba\" }},\n"
            "    {{ \"id\": \"lod_levels\", \"label\": \"LOD Color (Near->Far)\", \"file\": \"lod_levels.rgba\" }},\n"
            "    {{ \"id\": \"parity_indexed\", \"label\": \"Path: Indexed (Lambert)\", \"file\": \"parity_indexed.rgba\" }},\n"
            "    {{ \"id\": \"parity_meshshaders\", \"label\": \"Path: MeshShaders\", \"file\": \"{}\" }}\n"
            "  ]\n"
            "}}\n",
            k_SmokeSize,
            k_SmokeSize,
            supports_mesh_shader ? "true" : "false",
            supports_mesh_shader ? "parity_meshshaders.rgba" : "");

        std::ofstream manifestFile(dump_dir / "manifest.json", std::ios::trunc);
        manifestFile << manifest;
        wrote = wrote && manifestFile.good();

        if (!wrote)
        {
            return 1;
        }

        std::cout << std::format("[Smoke] Wrote {}x{} smoke tiles to '{}'\n",
                                 k_SmokeSize,
                                 k_SmokeSize,
                                 dump_dir.string());
        return 0;
    }

    std::vector<bootstrap::Need> TestNeeds()
    {
        std::vector<bootstrap::Need> needs;
        needs.append_range(bootstrap::ShaderObjectNeeds());
        needs.push_back(bootstrap::NeutralNeed(
            bootstrap::DeviceCapability::MeshShader, bootstrap::NeedLevel::Wanted));
        return needs;
    }
} // namespace
