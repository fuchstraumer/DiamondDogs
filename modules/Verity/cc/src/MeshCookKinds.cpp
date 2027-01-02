#include "verity/cook/MeshCookKinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "content/BinaryIo.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "meshoptimizer.h"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::MeshOptimizeKind>);
static_assert(cc::Kind<vy::cook::MeshBuildLodsKind>);
static_assert(cc::Kind<vy::cook::MeshBuildMeshletsKind>);
static_assert(vy::cook::k_MeshoptimizerVersionPin == MESHOPTIMIZER_VERSION,
              "Update k_MeshoptimizerVersionPin in MeshCookKinds.hpp when upgrading meshoptimizer");

namespace
{
constexpr std::array<std::byte, 4> k_DdmkMagic
{
    static_cast<std::byte>('D'),
    static_cast<std::byte>('D'),
    static_cast<std::byte>('M'),
    static_cast<std::byte>('K'),
};
constexpr size_t k_DdmkHeaderBytes = 76;
constexpr int32_t k_MaxParts = 65536;
constexpr int32_t k_MaxVertices = 16 * 1024 * 1024;
constexpr int32_t k_MaxIndices = 64 * 1024 * 1024;
constexpr int32_t k_MaxMeshlets = 4 * 1024 * 1024;
constexpr int32_t k_MaxNameBytes = 4096;
constexpr uint64_t k_MeshWorkerBaseRamBytes = 64ull * 1024ull * 1024ull;
constexpr uint64_t k_MeshWorkerMaxRamBytes = 2048ull * 1024ull * 1024ull;

struct WorkerCookOutcome
{
    std::vector<std::byte> Bytes;
    cc::DiagnosticCode ErrorCode{ cc::DiagnosticCode::Invalid };
    std::string FieldPath;
    std::string ErrorMessage;
};

[[nodiscard]] cc::KindResult FinishWorkerOutcome(WorkerCookOutcome&& outcome, cc::Context& context);
[[nodiscard]] vy::cook::CookedMeshError ValidateCookedMeshlets(const vy::cook::CookedMesh& mesh) noexcept;
[[nodiscard]] vy::cook::CookedMeshError ValidateCookedParts(const vy::cook::CookedMesh& mesh) noexcept;
[[nodiscard]] bool ReadCookedParts(foundation::content::BinaryReader& reader,
                                   uint32_t part_count,
                                   std::vector<vy::cook::CookedMeshPart>& out_parts);
[[nodiscard]] bool ReadCookedPayloadArrays(foundation::content::BinaryReader& reader,
                                           uint32_t vertex_count,
                                           uint32_t index_count,
                                           uint32_t meshlet_count,
                                           uint32_t meshlet_vert_count,
                                           uint32_t meshlet_tri_count,
                                           vy::cook::CookedMesh& out_mesh);

[[nodiscard]] int32_t FindRoot(std::vector<int32_t>& parent, int32_t x) noexcept;
void UnionRoots(std::vector<int32_t>& parent, int32_t a, int32_t b) noexcept;

void FilterDegenerateTriangles(std::span<const vy::cook::CanonicalVertex> vertices,
                               std::span<const uint32_t> indices,
                               std::vector<uint32_t>& out_indices);

struct PreparedMeshPart
{
    std::string NodeName;
    std::string MaterialSlotName;
    int32_t MaterialSlotIndex{ 0 };
    std::vector<vy::cook::CanonicalVertex> Vertices;
    std::vector<uint32_t> Indices;
};

struct DebrisCompBox
{
    bool Valid{ false };
    math::Float3 Min{ 0.0f, 0.0f, 0.0f };
    math::Float3 Max{ 0.0f, 0.0f, 0.0f };
    float Diag{ 0.0f };
};

void BuildDebrisComponentBoxes(std::span<const PreparedMeshPart> parts,
                               std::span<const int32_t> part_vert_offsets,
                               std::span<const math::Float3> all_positions,
                               std::span<const uint32_t> position_remap,
                               std::vector<int32_t>& parent,
                               std::vector<DebrisCompBox>& out_boxes,
                               int32_t& out_largest_root);

void PrunePartDebris(PreparedMeshPart& part,
                     size_t part_vertex_offset,
                     std::span<const uint32_t> position_remap,
                     std::vector<int32_t>& parent,
                     std::span<const DebrisCompBox> boxes,
                     int32_t largest_root,
                     float threshold);

void PruneDebrisTriangles(std::span<PreparedMeshPart> parts, float debris_relative_size);

[[nodiscard]] bool PreparePart(const vy::cook::CanonicalMesh& source,
                               const vy::cook::CanonicalMeshPart& part,
                               PreparedMeshPart& out_part);

void FinalizePart(PreparedMeshPart&& part,
                  const vy::cook::MeshOptimizeParams& params,
                  vy::cook::CanonicalMesh& dest);

void AppendCookedLod(vy::cook::CookedMesh& cooked,
                     vy::cook::CookedMeshPart& part,
                     std::span<const uint32_t> local_indices,
                     float error_metres);

void SplitAndCommitLodLevel(std::span<const uint32_t> simplified,
                            std::span<const int32_t> vertex_to_part,
                            float cumulative_error,
                            std::vector<std::vector<uint32_t>>& split_local,
                            std::vector<std::vector<uint32_t>>& last_part_local,
                            std::vector<float>& last_part_error,
                            vy::cook::CookedMesh& cooked);

void BuildMeshLods(const vy::cook::CanonicalMesh& source,
                   const vy::cook::MeshBuildLodsParams& params,
                   vy::cook::CookedMesh& cooked);

void BuildLodMeshlets(vy::cook::CookedMesh& cooked,
                      vy::cook::CookedLod& lod,
                      const vy::cook::MeshBuildMeshletsParams& params);
} // namespace

namespace vy::cook
{
std::string_view ToString(CookedMeshError error) noexcept
{
    switch (error)
    {
    case CookedMeshError::Invalid:
        return "Invalid";
    case CookedMeshError::Success:
        return "Success";
    case CookedMeshError::Truncated:
        return "Truncated";
    case CookedMeshError::InvalidMagic:
        return "InvalidMagic";
    case CookedMeshError::UnsupportedVersion:
        return "UnsupportedVersion";
    case CookedMeshError::InvalidCounts:
        return "InvalidCounts";
    case CookedMeshError::NonFiniteData:
        return "NonFiniteData";
    case CookedMeshError::IndexOutOfRange:
        return "IndexOutOfRange";
    case CookedMeshError::EmptyMesh:
        return "EmptyMesh";
    }

    return "Unknown";
}

CookedMeshError ValidateCookedMesh(const CookedMesh& mesh) noexcept
{
    if (mesh.Vertices.empty() || mesh.Indices.empty() || mesh.Parts.empty())
    {
        return CookedMeshError::EmptyMesh;
    }

    if (std::ssize(mesh.Parts) > k_MaxParts ||
        std::ssize(mesh.Vertices) > k_MaxVertices ||
        std::ssize(mesh.Indices) > k_MaxIndices ||
        std::ssize(mesh.Meshlets) > k_MaxMeshlets ||
        (mesh.Indices.size() % 3u) != 0u)
    {
        return CookedMeshError::InvalidCounts;
    }

    if (!foundation::reflect::AllFinite(mesh.Bounds) || mesh.Bounds.SphereRadius < 0.0f)
    {
        return CookedMeshError::NonFiniteData;
    }

    for (const CanonicalVertex& vertex : mesh.Vertices)
    {
        if (!foundation::reflect::AllFinite(vertex))
        {
            return CookedMeshError::NonFiniteData;
        }
    }

    const uint32_t totalVertices = static_cast<uint32_t>(mesh.Vertices.size());

    for (const uint32_t index : mesh.Indices)
    {
        if (index >= totalVertices)
        {
            return CookedMeshError::IndexOutOfRange;
        }
    }

    const CookedMeshError meshletErr = ValidateCookedMeshlets(mesh);

    if (meshletErr != CookedMeshError::Success)
    {
        return meshletErr;
    }

    return ValidateCookedParts(mesh);
}

std::vector<std::byte> WriteCookedMesh(const CookedMesh& mesh)
{
    if (ValidateCookedMesh(mesh) != CookedMeshError::Success)
    {
        return {};
    }

    static_assert(sizeof(CanonicalBounds) == 40u);
    static_assert(std::is_trivially_copyable_v<CanonicalBounds>);
    static_assert(sizeof(CanonicalVertex) == 48u);
    static_assert(std::is_trivially_copyable_v<CanonicalVertex>);
    static_assert(sizeof(CookedMeshlet) == 60u);
    static_assert(std::is_trivially_copyable_v<CookedMeshlet>);

    foundation::content::BinaryWriter writer;
    writer.Reserve(k_DdmkHeaderBytes +
                   (mesh.Vertices.size() * sizeof(CanonicalVertex)) +
                   (mesh.Indices.size() * sizeof(uint32_t)) +
                   (mesh.Meshlets.size() * sizeof(CookedMeshlet)) +
                   (mesh.MeshletVertices.size() * sizeof(uint32_t)) +
                   mesh.MeshletTriangles.size());

    writer.WriteBytes(k_DdmkMagic);
    writer.WriteU32(k_CookedMeshVersion);
    writer.WriteU32(static_cast<uint32_t>(mesh.Parts.size()));
    writer.WriteU32(static_cast<uint32_t>(mesh.Vertices.size()));
    writer.WriteU32(static_cast<uint32_t>(mesh.Indices.size()));
    writer.WriteU32(static_cast<uint32_t>(mesh.Meshlets.size()));
    writer.WriteU32(static_cast<uint32_t>(mesh.MeshletVertices.size()));
    writer.WriteU32(static_cast<uint32_t>(mesh.MeshletTriangles.size()));
    writer.WriteU32(0u);
    writer.WriteTrivial(mesh.Bounds);

    for (const CookedMeshPart& part : mesh.Parts)
    {
        writer.WriteU32(static_cast<uint32_t>(part.MaterialSlotIndex));
        writer.WriteU32(static_cast<uint32_t>(part.VertexOffset));
        writer.WriteU32(static_cast<uint32_t>(part.VertexCount));
        writer.WriteU32(static_cast<uint32_t>(part.Lods.size()));
        writer.WriteTrivial(part.Bounds);
        writer.WriteStringU32(part.NodeName);
        writer.WriteStringU32(part.MaterialSlotName);

        for (const CookedLod& lod : part.Lods)
        {
            writer.WriteU32(static_cast<uint32_t>(lod.IndexOffset));
            writer.WriteU32(static_cast<uint32_t>(lod.IndexCount));
            writer.WriteFloat(lod.SimplificationError);
            writer.WriteU32(static_cast<uint32_t>(lod.MeshletOffset));
            writer.WriteU32(static_cast<uint32_t>(lod.MeshletCount));
        }
    }

    writer.WriteTrivialSpan<CanonicalVertex>(mesh.Vertices);
    writer.WriteTrivialSpan<uint32_t>(mesh.Indices);
    writer.WriteTrivialSpan<CookedMeshlet>(mesh.Meshlets);
    writer.WriteTrivialSpan<uint32_t>(mesh.MeshletVertices);
    writer.WriteTrivialSpan<uint8_t>(mesh.MeshletTriangles);
    return writer.TakeBytes();
}

std::expected<CookedMesh, CookedMeshError> ReadCookedMesh(std::span<const std::byte> bytes)
{
    if (bytes.size() < k_DdmkHeaderBytes)
    {
        return std::unexpected(CookedMeshError::Truncated);
    }

    foundation::content::BinaryReader reader{ bytes };

    if (!reader.MatchMagic(k_DdmkMagic))
    {
        return std::unexpected(CookedMeshError::InvalidMagic);
    }

    uint32_t version = 0u;
    uint32_t partCount = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    uint32_t meshletCount = 0u;
    uint32_t meshletVertCount = 0u;
    uint32_t meshletTriCount = 0u;
    uint32_t reserved = 0u;
    CookedMesh mesh{};

    if (!reader.ReadU32(version) ||
        !reader.ReadU32(partCount) ||
        !reader.ReadU32(vertexCount) ||
        !reader.ReadU32(indexCount) ||
        !reader.ReadU32(meshletCount) ||
        !reader.ReadU32(meshletVertCount) ||
        !reader.ReadU32(meshletTriCount) ||
        !reader.ReadU32(reserved) ||
        !reader.ReadTrivial(mesh.Bounds))
    {
        return std::unexpected(CookedMeshError::Truncated);
    }

    if (version != k_CookedMeshVersion)
    {
        return std::unexpected(CookedMeshError::UnsupportedVersion);
    }

    if (reserved != 0u ||
        partCount == 0u ||
        vertexCount == 0u ||
        indexCount == 0u ||
        partCount > static_cast<uint32_t>(k_MaxParts) ||
        vertexCount > static_cast<uint32_t>(k_MaxVertices) ||
        indexCount > static_cast<uint32_t>(k_MaxIndices) ||
        meshletCount > static_cast<uint32_t>(k_MaxMeshlets) ||
        (indexCount % 3u) != 0u)
    {
        return std::unexpected(CookedMeshError::InvalidCounts);
    }

    if (!ReadCookedParts(reader, partCount, mesh.Parts) ||
        !ReadCookedPayloadArrays(reader,
                                 vertexCount,
                                 indexCount,
                                 meshletCount,
                                 meshletVertCount,
                                 meshletTriCount,
                                 mesh))
    {
        return std::unexpected(CookedMeshError::Truncated);
    }

    const CookedMeshError validationError = ValidateCookedMesh(mesh);

    if (validationError != CookedMeshError::Success)
    {
        return std::unexpected(validationError);
    }

    return mesh;
}

uint64_t MeshOptimizeKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_MeshWorkerBaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
    return std::min(k_MeshWorkerBaseRamBytes + (sourceBytes * 8ull), k_MeshWorkerMaxRamBytes);
}

foundation::Task<cc::KindResult> MeshOptimizeKind::Run(const Params& params,
                                                       cc::Inputs inputs,
                                                       cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.DebrisRelativeSize < 0.0f ||
        params.DebrisRelativeSize > 0.25f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              "DebrisRelativeSize",
                              "MeshOptimizeKind DebrisRelativeSize must be in [0, 0.25]");
    }

    if (params.OverdrawThreshold < 1.0f || params.OverdrawThreshold > 3.0f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              "OverdrawThreshold",
                              "MeshOptimizeKind OverdrawThreshold must be in [1.0, 3.0]");
    }

    const std::span<const std::byte> inputBytes = inputs.Get(0).ReadBytes();
    const auto work = [params, inputBytes]() -> WorkerCookOutcome
    {
        const std::expected<CanonicalMesh, CanonicalMeshError> parsed = ReadCanonicalMesh(inputBytes);

        if (!parsed.has_value())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::InvalidParams,
                .FieldPath = "Mesh",
                .ErrorMessage = "MeshOptimizeKind input is not a valid DDMC mesh: " +
                                std::string{ ToString(parsed.error()) },
            };
        }

        std::vector<PreparedMeshPart> preparedParts;
        preparedParts.reserve(parsed->Parts.size());

        for (const CanonicalMeshPart& part : parsed->Parts)
        {
            PreparedMeshPart prepared{};

            if (PreparePart(*parsed, part, prepared))
            {
                preparedParts.push_back(std::move(prepared));
            }
        }

        if (preparedParts.empty())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = "Mesh",
                .ErrorMessage = "MeshOptimizeKind removed all triangles as degenerate",
            };
        }

        PruneDebrisTriangles(preparedParts, params.DebrisRelativeSize);

        CanonicalMesh optimized{};
        optimized.Parts.reserve(preparedParts.size());

        for (PreparedMeshPart& prepared : preparedParts)
        {
            if (!prepared.Indices.empty())
            {
                FinalizePart(std::move(prepared), params, optimized);
            }
        }

        if (optimized.Parts.empty())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = "Mesh",
                .ErrorMessage = "MeshOptimizeKind removed all triangles as degenerate",
            };
        }

        optimized.Bounds = ComputeCanonicalBounds(optimized.Vertices);
        std::vector<std::byte> bytes = WriteCanonicalMesh(optimized);

        if (bytes.empty())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = {},
                .ErrorMessage = "MeshOptimizeKind failed to serialize DDMC output",
            };
        }

        return WorkerCookOutcome{ .Bytes = std::move(bytes) };
    };

    WorkerCookOutcome outcome = (context.Workers() != nullptr) ? (co_await context.Workers()->Run(work)) : work();
    co_return FinishWorkerOutcome(std::move(outcome), context);
}

uint64_t MeshBuildLodsKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_MeshWorkerBaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
    return std::min(k_MeshWorkerBaseRamBytes + (sourceBytes * 6ull), k_MeshWorkerMaxRamBytes);
}

foundation::Task<cc::KindResult> MeshBuildLodsKind::Run(const Params& params,
                                                        cc::Inputs inputs,
                                                        cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.LodCount < 1 ||
        params.LodCount > 4 ||
        params.TargetRatio < 0.1f ||
        params.TargetRatio > 0.9f ||
        params.MaxError < 1.0e-5f ||
        params.MaxError > 1.0f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              {},
                              "MeshBuildLodsKind parameters are out of valid range");
    }

    const std::span<const std::byte> inputBytes = inputs.Get(0).ReadBytes();
    const auto work = [params, inputBytes]() -> WorkerCookOutcome
    {
        const std::expected<CanonicalMesh, CanonicalMeshError> parsed = ReadCanonicalMesh(inputBytes);

        if (!parsed.has_value())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::InvalidParams,
                .FieldPath = "Mesh",
                .ErrorMessage = "MeshBuildLodsKind input is not a valid DDMC mesh: " +
                                std::string{ ToString(parsed.error()) },
            };
        }

        CookedMesh cooked{};
        cooked.Bounds = parsed->Bounds;
        cooked.Vertices = parsed->Vertices;
        BuildMeshLods(*parsed, params, cooked);

        std::vector<std::byte> bytes = WriteCookedMesh(cooked);

        if (bytes.empty())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = {},
                .ErrorMessage = "MeshBuildLodsKind failed to serialize DDMK output",
            };
        }

        return WorkerCookOutcome{ .Bytes = std::move(bytes) };
    };

    WorkerCookOutcome outcome = (context.Workers() != nullptr) ? (co_await context.Workers()->Run(work)) : work();
    co_return FinishWorkerOutcome(std::move(outcome), context);
}

uint64_t MeshBuildMeshletsKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_MeshWorkerBaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
    return std::min(k_MeshWorkerBaseRamBytes + (sourceBytes * 6ull), k_MeshWorkerMaxRamBytes);
}

foundation::Task<cc::KindResult> MeshBuildMeshletsKind::Run(const Params& params,
                                                            cc::Inputs inputs,
                                                            cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.MaxVertices < 16 ||
        params.MaxVertices > 64 ||
        params.MaxTriangles < 16 ||
        params.MaxTriangles > 124 ||
        params.ConeWeight < 0.0f ||
        params.ConeWeight > 1.0f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              {},
                              "MeshBuildMeshletsKind parameters are out of valid range");
    }

    const std::span<const std::byte> inputBytes = inputs.Get(0).ReadBytes();
    const auto work = [params, inputBytes]() -> WorkerCookOutcome
    {
        std::expected<CookedMesh, CookedMeshError> parsed = ReadCookedMesh(inputBytes);

        if (!parsed.has_value())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::InvalidParams,
                .FieldPath = "Cooked",
                .ErrorMessage = "MeshBuildMeshletsKind input is not a valid DDMK mesh: " +
                                std::string{ ToString(parsed.error()) },
            };
        }

        CookedMesh cooked = std::move(*parsed);
        cooked.Meshlets.clear();
        cooked.MeshletVertices.clear();
        cooked.MeshletTriangles.clear();

        for (CookedMeshPart& part : cooked.Parts)
        {
            for (CookedLod& lod : part.Lods)
            {
                BuildLodMeshlets(cooked, lod, params);
            }
        }

        std::vector<std::byte> bytes = WriteCookedMesh(cooked);

        if (bytes.empty())
        {
            return WorkerCookOutcome
            {
                .Bytes = {},
                .ErrorCode = cc::DiagnosticCode::ToolFailed,
                .FieldPath = {},
                .ErrorMessage = "MeshBuildMeshletsKind failed to serialize DDMK output",
            };
        }

        return WorkerCookOutcome{ .Bytes = std::move(bytes) };
    };

    WorkerCookOutcome outcome = (context.Workers() != nullptr) ? (co_await context.Workers()->Run(work)) : work();
    co_return FinishWorkerOutcome(std::move(outcome), context);
}
} // namespace vy::cook

namespace
{
cc::KindResult FinishWorkerOutcome(WorkerCookOutcome&& outcome, cc::Context& context)
{
    if (!outcome.ErrorMessage.empty())
    {
        return cc::FailRun(context,
                           outcome.ErrorCode,
                           std::move(outcome.FieldPath),
                           std::move(outcome.ErrorMessage));
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    return cc::SucceedRun();
}

vy::cook::CookedMeshError ValidateCookedMeshlets(const vy::cook::CookedMesh& mesh) noexcept
{
    const uint32_t totalVertices = static_cast<uint32_t>(mesh.Vertices.size());
    const uint32_t meshletVertCount = static_cast<uint32_t>(mesh.MeshletVertices.size());
    const uint32_t meshletTriBytes = static_cast<uint32_t>(mesh.MeshletTriangles.size());

    for (const vy::cook::CookedMeshlet& meshlet : mesh.Meshlets)
    {
        if (!foundation::reflect::AllFinite(meshlet) || meshlet.SphereRadius < 0.0f)
        {
            return vy::cook::CookedMeshError::NonFiniteData;
        }

        const uint64_t vertexEnd = static_cast<uint64_t>(meshlet.VertexOffset) + meshlet.VertexCount;
        const uint64_t triangleEnd =
            static_cast<uint64_t>(meshlet.TriangleOffset) + (static_cast<uint64_t>(meshlet.TriangleCount) * 3u);

        if (meshlet.VertexCount == 0u ||
            meshlet.TriangleCount == 0u ||
            vertexEnd > meshletVertCount ||
            triangleEnd > meshletTriBytes)
        {
            return vy::cook::CookedMeshError::IndexOutOfRange;
        }

        for (uint64_t i = meshlet.TriangleOffset; i < triangleEnd; ++i)
        {
            if (mesh.MeshletTriangles[static_cast<size_t>(i)] >= meshlet.VertexCount)
            {
                return vy::cook::CookedMeshError::IndexOutOfRange;
            }
        }
    }

    for (const uint32_t v : mesh.MeshletVertices)
    {
        if (v >= totalVertices)
        {
            return vy::cook::CookedMeshError::IndexOutOfRange;
        }
    }

    return vy::cook::CookedMeshError::Success;
}

vy::cook::CookedMeshError ValidateCookedParts(const vy::cook::CookedMesh& mesh) noexcept
{
    const int32_t vertexCount = static_cast<int32_t>(mesh.Vertices.size());
    const int32_t indexCount = static_cast<int32_t>(mesh.Indices.size());
    const int32_t meshletCount = static_cast<int32_t>(mesh.Meshlets.size());

    for (const vy::cook::CookedMeshPart& part : mesh.Parts)
    {
        if (!foundation::reflect::AllFinite(part.Bounds) || part.Bounds.SphereRadius < 0.0f)
        {
            return vy::cook::CookedMeshError::NonFiniteData;
        }

        if (part.MaterialSlotIndex < 0 ||
            part.VertexOffset < 0 ||
            part.VertexCount <= 0 ||
            part.VertexCount > (vertexCount - part.VertexOffset) ||
            part.Lods.empty())
        {
            return vy::cook::CookedMeshError::InvalidCounts;
        }

        const uint32_t firstVertex = static_cast<uint32_t>(part.VertexOffset);
        const uint32_t partVertexCount = static_cast<uint32_t>(part.VertexCount);

        for (const vy::cook::CookedLod& lod : part.Lods)
        {
            if (!foundation::reflect::AllFinite(lod.SimplificationError) || lod.SimplificationError < 0.0f)
            {
                return vy::cook::CookedMeshError::NonFiniteData;
            }

            if (lod.IndexOffset < 0 ||
                lod.IndexCount <= 0 ||
                (lod.IndexCount % 3) != 0 ||
                lod.IndexCount > (indexCount - lod.IndexOffset) ||
                lod.MeshletOffset < 0 ||
                lod.MeshletCount < 0 ||
                lod.MeshletCount > (meshletCount - lod.MeshletOffset))
            {
                return vy::cook::CookedMeshError::InvalidCounts;
            }

            const std::span<const uint32_t> lodIndices =
                std::span{ mesh.Indices }.subspan(static_cast<size_t>(lod.IndexOffset),
                                                  static_cast<size_t>(lod.IndexCount));

            for (const uint32_t index : lodIndices)
            {
                // unsigned underflow catches indices below firstVertex too
                if ((index - firstVertex) >= partVertexCount)
                {
                    return vy::cook::CookedMeshError::IndexOutOfRange;
                }
            }
        }
    }

    return vy::cook::CookedMeshError::Success;
}

bool ReadCookedParts(foundation::content::BinaryReader& reader,
                     uint32_t part_count,
                     std::vector<vy::cook::CookedMeshPart>& out_parts)
{
    out_parts.resize(part_count);

    for (uint32_t i = 0u; i < part_count; ++i)
    {
        vy::cook::CookedMeshPart& part = out_parts[i];
        uint32_t slotIndex = 0u;
        uint32_t vertOffset = 0u;
        uint32_t vertCount = 0u;
        uint32_t lodCount = 0u;

        if (!reader.ReadU32(slotIndex) ||
            !reader.ReadU32(vertOffset) ||
            !reader.ReadU32(vertCount) ||
            !reader.ReadU32(lodCount) ||
            !reader.ReadTrivial(part.Bounds) ||
            !reader.ReadStringU32(static_cast<size_t>(k_MaxNameBytes), part.NodeName) ||
            !reader.ReadStringU32(static_cast<size_t>(k_MaxNameBytes), part.MaterialSlotName) ||
            lodCount == 0u ||
            lodCount > 16u)
        {
            return false;
        }

        part.MaterialSlotIndex = static_cast<int32_t>(slotIndex);
        part.VertexOffset = static_cast<int32_t>(vertOffset);
        part.VertexCount = static_cast<int32_t>(vertCount);
        part.Lods.resize(lodCount);

        for (uint32_t lodIdx = 0u; lodIdx < lodCount; ++lodIdx)
        {
            vy::cook::CookedLod& lod = part.Lods[lodIdx];
            uint32_t idxOff = 0u;
            uint32_t idxCnt = 0u;
            uint32_t mlOff = 0u;
            uint32_t mlCnt = 0u;

            if (!reader.ReadU32(idxOff) ||
                !reader.ReadU32(idxCnt) ||
                !reader.ReadFloat(lod.SimplificationError) ||
                !reader.ReadU32(mlOff) ||
                !reader.ReadU32(mlCnt))
            {
                return false;
            }

            lod.IndexOffset = static_cast<int32_t>(idxOff);
            lod.IndexCount = static_cast<int32_t>(idxCnt);
            lod.MeshletOffset = static_cast<int32_t>(mlOff);
            lod.MeshletCount = static_cast<int32_t>(mlCnt);
        }
    }

    return true;
}

bool ReadCookedPayloadArrays(foundation::content::BinaryReader& reader,
                             uint32_t vertex_count,
                             uint32_t index_count,
                             uint32_t meshlet_count,
                             uint32_t meshlet_vert_count,
                             uint32_t meshlet_tri_count,
                             vy::cook::CookedMesh& out_mesh)
{
    return reader.ReadTrivialArray<vy::cook::CanonicalVertex>(vertex_count, out_mesh.Vertices) &&
           reader.ReadTrivialArray<uint32_t>(index_count, out_mesh.Indices) &&
           reader.ReadTrivialArray<vy::cook::CookedMeshlet>(meshlet_count, out_mesh.Meshlets) &&
           reader.ReadTrivialArray<uint32_t>(meshlet_vert_count, out_mesh.MeshletVertices) &&
           reader.ReadTrivialArray<uint8_t>(meshlet_tri_count, out_mesh.MeshletTriangles) &&
           reader.AtEnd();
}

int32_t FindRoot(std::vector<int32_t>& parent, int32_t x) noexcept
{
    int32_t root = x;

    while (parent[static_cast<size_t>(root)] != root)
    {
        root = parent[static_cast<size_t>(root)];
    }

    int32_t cur = x;

    while (parent[static_cast<size_t>(cur)] != root)
    {
        const int32_t next = parent[static_cast<size_t>(cur)];
        parent[static_cast<size_t>(cur)] = root;
        cur = next;
    }

    return root;
}

void UnionRoots(std::vector<int32_t>& parent, int32_t a, int32_t b) noexcept
{
    const int32_t ra = FindRoot(parent, a);
    const int32_t rb = FindRoot(parent, b);

    if (ra != rb)
    {
        parent[static_cast<size_t>(rb)] = ra;
    }
}

void FilterDegenerateTriangles(std::span<const vy::cook::CanonicalVertex> vertices,
                               std::span<const uint32_t> indices,
                               std::vector<uint32_t>& out_indices)
{
    out_indices.clear();
    out_indices.reserve(indices.size());

    for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
    {
        const uint32_t i0 = indices[i];
        const uint32_t i1 = indices[i + 1u];
        const uint32_t i2 = indices[i + 2u];

        if (i0 == i1 || i1 == i2 || i2 == i0)
        {
            continue;
        }

        const math::Vector p0 = math::ToVector(vertices[i0].Position);
        const math::Vector p1 = math::ToVector(vertices[i1].Position);
        const math::Vector p2 = math::ToVector(vertices[i2].Position);
        const math::Vector cross = (p1 - p0).Cross(p2 - p0);

        if (cross.LengthSq<3>() <= 1.0e-20f)
        {
            continue;
        }

        out_indices.push_back(i0);
        out_indices.push_back(i1);
        out_indices.push_back(i2);
    }
}

void BuildDebrisComponentBoxes(std::span<const PreparedMeshPart> parts,
                               std::span<const int32_t> part_vert_offsets,
                               std::span<const math::Float3> all_positions,
                               std::span<const uint32_t> position_remap,
                               std::vector<int32_t>& parent,
                               std::vector<DebrisCompBox>& out_boxes,
                               int32_t& out_largest_root)
{
    const size_t totalVerts = all_positions.size();
    out_boxes.assign(totalVerts, DebrisCompBox{});

    for (size_t p = 0u; p < parts.size(); ++p)
    {
        const size_t base = static_cast<size_t>(part_vert_offsets[p]);

        for (const uint32_t idx : parts[p].Indices)
        {
            const size_t globalIdx = base + idx;
            const int32_t root = FindRoot(parent, static_cast<int32_t>(position_remap[globalIdx]));
            DebrisCompBox& box = out_boxes[static_cast<size_t>(root)];
            const math::Float3& pos = all_positions[globalIdx];

            if (!box.Valid)
            {
                box.Valid = true;
                box.Min = pos;
                box.Max = pos;
            }
            else
            {
                box.Min = math::FromVector(math::ToVector(box.Min).Min(math::ToVector(pos)));
                box.Max = math::FromVector(math::ToVector(box.Max).Max(math::ToVector(pos)));
            }
        }
    }

    float largestDiag = -1.0f;
    out_largest_root = -1;

    for (size_t i = 0u; i < totalVerts; ++i)
    {
        if (!out_boxes[i].Valid)
        {
            continue;
        }

        const math::Vector ext = math::ToVector(out_boxes[i].Max) - math::ToVector(out_boxes[i].Min);
        out_boxes[i].Diag = ext.Length<3>();

        if (out_boxes[i].Diag > largestDiag)
        {
            largestDiag = out_boxes[i].Diag;
            out_largest_root = static_cast<int32_t>(i);
        }
    }
}

void PrunePartDebris(PreparedMeshPart& part,
                     size_t part_vertex_offset,
                     std::span<const uint32_t> position_remap,
                     std::vector<int32_t>& parent,
                     std::span<const DebrisCompBox> boxes,
                     int32_t largest_root,
                     float threshold)
{
    constexpr double k_DebrisAreaKeepFraction = 0.001;

    std::vector<uint32_t>& indices = part.Indices;
    double partTotalArea = 0.0;
    double partSmallArea = 0.0;
    int32_t partLargestRoot = -1;
    float partLargestDiag = -1.0f;

    for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
    {
        const math::Vector p0 = math::ToVector(part.Vertices[indices[i]].Position);
        const math::Vector p1 = math::ToVector(part.Vertices[indices[i + 1u]].Position);
        const math::Vector p2 = math::ToVector(part.Vertices[indices[i + 2u]].Position);
        const double triArea = 0.5 * static_cast<double>((p1 - p0).Cross(p2 - p0).Length<3>());
        const int32_t root =
            FindRoot(parent, static_cast<int32_t>(position_remap[part_vertex_offset + indices[i]]));
        const float diag = boxes[static_cast<size_t>(root)].Diag;

        partTotalArea += triArea;

        if (root != largest_root && diag < threshold)
        {
            partSmallArea += triArea;
        }

        if (diag > partLargestDiag)
        {
            partLargestDiag = diag;
            partLargestRoot = root;
        }
    }

    // Keep all small pieces when they make up more than 0.1% of this part's area (e.g. spines, leaves, bolts).
    if (partTotalArea > 0.0 && partSmallArea > (partTotalArea * k_DebrisAreaKeepFraction))
    {
        return;
    }

    std::vector<uint32_t> kept;
    kept.reserve(indices.size());

    for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
    {
        const int32_t root =
            FindRoot(parent, static_cast<int32_t>(position_remap[part_vertex_offset + indices[i]]));
        const float diag = boxes[static_cast<size_t>(root)].Diag;

        if (root == largest_root || diag >= threshold)
        {
            kept.push_back(indices[i]);
            kept.push_back(indices[i + 1u]);
            kept.push_back(indices[i + 2u]);
        }
    }

    if (kept.empty() && partLargestRoot >= 0)
    {
        for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
        {
            const int32_t root =
                FindRoot(parent, static_cast<int32_t>(position_remap[part_vertex_offset + indices[i]]));

            if (root == partLargestRoot)
            {
                kept.push_back(indices[i]);
                kept.push_back(indices[i + 1u]);
                kept.push_back(indices[i + 2u]);
            }
        }
    }

    indices = std::move(kept);
}

void PruneDebrisTriangles(std::span<PreparedMeshPart> parts, float debris_relative_size)
{
    if (debris_relative_size <= 0.0f || parts.empty())
    {
        return;
    }

    size_t totalVerts = 0u;
    size_t totalIndices = 0u;
    std::vector<int32_t> partVertOffsets;
    partVertOffsets.reserve(parts.size());

    for (const PreparedMeshPart& part : parts)
    {
        partVertOffsets.push_back(static_cast<int32_t>(totalVerts));
        totalVerts += part.Vertices.size();
        totalIndices += part.Indices.size();
    }

    if (totalVerts == 0u || totalIndices < 6u)
    {
        return;
    }

    std::vector<math::Float3> allPositions;
    allPositions.reserve(totalVerts);

    for (const PreparedMeshPart& part : parts)
    {
        for (const vy::cook::CanonicalVertex& v : part.Vertices)
        {
            allPositions.push_back(v.Position);
        }
    }

    // hard edges, UV seams, and material boundaries split vertices, so pieces connect by position
    std::vector<uint32_t> positionRemap(totalVerts);
    meshopt_generatePositionRemap(positionRemap.data(),
                                  &allPositions[0].x,
                                  totalVerts,
                                  sizeof(math::Float3));

    std::vector<int32_t> parent(totalVerts);
    std::ranges::iota(parent, 0);

    for (size_t p = 0u; p < parts.size(); ++p)
    {
        const size_t base = static_cast<size_t>(partVertOffsets[p]);
        const std::vector<uint32_t>& indices = parts[p].Indices;

        for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
        {
            const int32_t a = static_cast<int32_t>(positionRemap[base + indices[i]]);
            const int32_t b = static_cast<int32_t>(positionRemap[base + indices[i + 1u]]);
            const int32_t c = static_cast<int32_t>(positionRemap[base + indices[i + 2u]]);
            UnionRoots(parent, a, b);
            UnionRoots(parent, b, c);
        }
    }

    math::Vector wholeMin = math::ToVector(allPositions[0]);
    math::Vector wholeMax = wholeMin;

    for (size_t i = 1u; i < totalVerts; ++i)
    {
        const math::Vector p = math::ToVector(allPositions[i]);
        wholeMin = wholeMin.Min(p);
        wholeMax = wholeMax.Max(p);
    }

    const float wholeDiag = (wholeMax - wholeMin).Length<3>();

    if (wholeDiag <= 1.0e-8f)
    {
        return;
    }

    std::vector<DebrisCompBox> boxes;
    int32_t largestRoot = -1;
    BuildDebrisComponentBoxes(parts, partVertOffsets, allPositions, positionRemap, parent, boxes, largestRoot);

    const float threshold = wholeDiag * debris_relative_size;

    for (size_t p = 0u; p < parts.size(); ++p)
    {
        PrunePartDebris(parts[p],
                        static_cast<size_t>(partVertOffsets[p]),
                        positionRemap,
                        parent,
                        boxes,
                        largestRoot,
                        threshold);
    }
}

bool PreparePart(const vy::cook::CanonicalMesh& source,
                 const vy::cook::CanonicalMeshPart& part,
                 PreparedMeshPart& out_part)
{
    const std::span<const vy::cook::CanonicalVertex> rawVerts
    {
        source.Vertices.data() + part.VertexOffset,
        static_cast<size_t>(part.VertexCount),
    };

    std::vector<uint32_t> localIndices(static_cast<size_t>(part.IndexCount));
    const uint32_t srcBaseVertex = static_cast<uint32_t>(part.VertexOffset);

    for (int32_t i = 0; i < part.IndexCount; ++i)
    {
        localIndices[static_cast<size_t>(i)] =
            source.Indices[static_cast<size_t>(part.IndexOffset) + static_cast<size_t>(i)] - srcBaseVertex;
    }

    std::vector<uint32_t> cleanIndices;
    FilterDegenerateTriangles(rawVerts, localIndices, cleanIndices);

    if (cleanIndices.empty())
    {
        return false;
    }

    std::vector<uint32_t> remap(rawVerts.size());
    const size_t uniqueVerts = meshopt_generateVertexRemap(remap.data(),
                                                           cleanIndices.data(),
                                                           cleanIndices.size(),
                                                           rawVerts.data(),
                                                           rawVerts.size(),
                                                           sizeof(vy::cook::CanonicalVertex));

    out_part.NodeName = part.NodeName;
    out_part.MaterialSlotName = part.MaterialSlotName;
    out_part.MaterialSlotIndex = part.MaterialSlotIndex;
    out_part.Vertices.resize(uniqueVerts);
    out_part.Indices.resize(cleanIndices.size());
    meshopt_remapVertexBuffer(out_part.Vertices.data(),
                              rawVerts.data(),
                              rawVerts.size(),
                              sizeof(vy::cook::CanonicalVertex),
                              remap.data());
    meshopt_remapIndexBuffer(out_part.Indices.data(),
                             cleanIndices.data(),
                             cleanIndices.size(),
                             remap.data());
    return true;
}

void FinalizePart(PreparedMeshPart&& part,
                  const vy::cook::MeshOptimizeParams& params,
                  vy::cook::CanonicalMesh& dest)
{
    if (params.GenerateTangents)
    {
        vy::cook::ComputeMissingTangentsSimd(part.Vertices, part.Indices);
    }

    meshopt_optimizeVertexCache(part.Indices.data(),
                                part.Indices.data(),
                                part.Indices.size(),
                                part.Vertices.size());
    meshopt_optimizeOverdraw(part.Indices.data(),
                             part.Indices.data(),
                             part.Indices.size(),
                             &part.Vertices[0].Position.x,
                             part.Vertices.size(),
                             sizeof(vy::cook::CanonicalVertex),
                             params.OverdrawThreshold);

    std::vector<vy::cook::CanonicalVertex> fetchedVerts(part.Vertices.size());
    const size_t finalVertCount = meshopt_optimizeVertexFetch(fetchedVerts.data(),
                                                              part.Indices.data(),
                                                              part.Indices.size(),
                                                              part.Vertices.data(),
                                                              part.Vertices.size(),
                                                              sizeof(vy::cook::CanonicalVertex));
    fetchedVerts.resize(finalVertCount);

    const int32_t dstVertexOffset = static_cast<int32_t>(dest.Vertices.size());
    const int32_t dstIndexOffset = static_cast<int32_t>(dest.Indices.size());
    dest.Vertices.insert(dest.Vertices.end(), fetchedVerts.begin(), fetchedVerts.end());

    const uint32_t dstBaseVertex = static_cast<uint32_t>(dstVertexOffset);

    for (const uint32_t idx : part.Indices)
    {
        dest.Indices.push_back(dstBaseVertex + idx);
    }

    vy::cook::CanonicalMeshPart outPart{};
    outPart.NodeName = std::move(part.NodeName);
    outPart.MaterialSlotName = std::move(part.MaterialSlotName);
    outPart.MaterialSlotIndex = part.MaterialSlotIndex;
    outPart.VertexOffset = dstVertexOffset;
    outPart.VertexCount = static_cast<int32_t>(fetchedVerts.size());
    outPart.IndexOffset = dstIndexOffset;
    outPart.IndexCount = static_cast<int32_t>(part.Indices.size());
    outPart.Bounds = vy::cook::ComputeCanonicalBounds(fetchedVerts);
    dest.Parts.push_back(std::move(outPart));
}

void AppendCookedLod(vy::cook::CookedMesh& cooked,
                     vy::cook::CookedMeshPart& part,
                     std::span<const uint32_t> local_indices,
                     float error_metres)
{
    vy::cook::CookedLod lod{};
    lod.IndexOffset = static_cast<int32_t>(cooked.Indices.size());
    lod.IndexCount = static_cast<int32_t>(local_indices.size());
    lod.SimplificationError = error_metres;

    const uint32_t baseVertex = static_cast<uint32_t>(part.VertexOffset);

    for (const uint32_t localIdx : local_indices)
    {
        cooked.Indices.push_back(baseVertex + localIdx);
    }

    part.Lods.push_back(lod);
}

void SplitAndCommitLodLevel(std::span<const uint32_t> simplified,
                            std::span<const int32_t> vertex_to_part,
                            float cumulative_error,
                            std::vector<std::vector<uint32_t>>& split_local,
                            std::vector<std::vector<uint32_t>>& last_part_local,
                            std::vector<float>& last_part_error,
                            vy::cook::CookedMesh& cooked)
{
    for (std::vector<uint32_t>& partList : split_local)
    {
        partList.clear();
    }

    for (size_t i = 0u; (i + 2u) < simplified.size(); i += 3u)
    {
        const uint32_t i0 = simplified[i];
        const uint32_t i1 = simplified[i + 1u];
        const uint32_t i2 = simplified[i + 2u];
        const int32_t p0 = vertex_to_part[i0];

        if (p0 < 0 || p0 != vertex_to_part[i1] || p0 != vertex_to_part[i2])
        {
            continue;
        }

        const size_t partIdx = static_cast<size_t>(p0);
        const uint32_t baseVertex = static_cast<uint32_t>(cooked.Parts[partIdx].VertexOffset);
        split_local[partIdx].push_back(i0 - baseVertex);
        split_local[partIdx].push_back(i1 - baseVertex);
        split_local[partIdx].push_back(i2 - baseVertex);
    }

    for (size_t p = 0u; p < cooked.Parts.size(); ++p)
    {
        if (split_local[p].empty())
        {
            AppendCookedLod(cooked, cooked.Parts[p], last_part_local[p], last_part_error[p]);
            continue;
        }

        meshopt_optimizeVertexCache(split_local[p].data(),
                                    split_local[p].data(),
                                    split_local[p].size(),
                                    static_cast<size_t>(cooked.Parts[p].VertexCount));
        AppendCookedLod(cooked, cooked.Parts[p], split_local[p], cumulative_error);
        last_part_local[p] = split_local[p];
        last_part_error[p] = cumulative_error;
    }
}

void BuildMeshLods(const vy::cook::CanonicalMesh& source,
                   const vy::cook::MeshBuildLodsParams& params,
                   vy::cook::CookedMesh& cooked)
{
    const size_t partCount = source.Parts.size();
    cooked.Parts.reserve(partCount);

    std::vector<int32_t> vertexToPart(cooked.Vertices.size(), -1);
    std::vector<std::vector<uint32_t>> lastPartLocalIndices(partCount);
    std::vector<float> lastPartError(partCount, 0.0f);
    std::vector<uint32_t> currentIndices;
    currentIndices.reserve(source.Indices.size());

    for (size_t p = 0u; p < partCount; ++p)
    {
        const vy::cook::CanonicalMeshPart& srcPart = source.Parts[p];
        vy::cook::CookedMeshPart cookedPart{};
        cookedPart.NodeName = srcPart.NodeName;
        cookedPart.MaterialSlotName = srcPart.MaterialSlotName;
        cookedPart.MaterialSlotIndex = srcPart.MaterialSlotIndex;
        cookedPart.VertexOffset = srcPart.VertexOffset;
        cookedPart.VertexCount = srcPart.VertexCount;
        cookedPart.Bounds = srcPart.Bounds;

        const size_t vBegin = static_cast<size_t>(srcPart.VertexOffset);
        const size_t vEnd = vBegin + static_cast<size_t>(srcPart.VertexCount);
        std::fill(vertexToPart.begin() + static_cast<ptrdiff_t>(vBegin),
                  vertexToPart.begin() + static_cast<ptrdiff_t>(vEnd),
                  static_cast<int32_t>(p));

        const uint32_t baseVertex = static_cast<uint32_t>(srcPart.VertexOffset);
        std::vector<uint32_t>& lod0Local = lastPartLocalIndices[p];
        lod0Local.resize(static_cast<size_t>(srcPart.IndexCount));

        for (int32_t i = 0; i < srcPart.IndexCount; ++i)
        {
            const uint32_t globalIdx =
                source.Indices[static_cast<size_t>(srcPart.IndexOffset) + static_cast<size_t>(i)];
            lod0Local[static_cast<size_t>(i)] = globalIdx - baseVertex;
            currentIndices.push_back(globalIdx);
        }

        AppendCookedLod(cooked, cookedPart, lod0Local, 0.0f);
        cooked.Parts.push_back(std::move(cookedPart));
    }

    const float* allPositions = &cooked.Vertices[0].Position.x;
    const float errorToMetres =
        meshopt_simplifyScale(allPositions, cooked.Vertices.size(), sizeof(vy::cook::CanonicalVertex));
    float cumulativeError = 0.0f;
    std::vector<std::vector<uint32_t>> splitLocal(partCount);

    for (int32_t lodLevel = 1; lodLevel < params.LodCount; ++lodLevel)
    {
        const size_t currentTris = currentIndices.size() / 3u;

        if (currentTris <= 4u)
        {
            break;
        }

        const size_t targetTris =
            std::max<size_t>(1u, static_cast<size_t>(static_cast<float>(currentTris) * params.TargetRatio));
        const size_t targetIndices = targetTris * 3u;

        if (targetIndices >= currentIndices.size())
        {
            break;
        }

        // simplify the whole mesh together so shared material borders collapse symmetrically without cracking
        std::vector<uint32_t> simplified(currentIndices.size());
        float lodError = 0.0f;
        const size_t simplifiedCount = meshopt_simplify(simplified.data(),
                                                        currentIndices.data(),
                                                        currentIndices.size(),
                                                        allPositions,
                                                        cooked.Vertices.size(),
                                                        sizeof(vy::cook::CanonicalVertex),
                                                        targetIndices,
                                                        params.MaxError,
                                                        0u,
                                                        &lodError);

        if (simplifiedCount < 3u || simplifiedCount >= currentIndices.size())
        {
            break;
        }

        simplified.resize(simplifiedCount);
        // each level simplifies the one above it, so the errors add up
        cumulativeError += (lodError * errorToMetres);
        SplitAndCommitLodLevel(simplified,
                               vertexToPart,
                               cumulativeError,
                               splitLocal,
                               lastPartLocalIndices,
                               lastPartError,
                               cooked);
        currentIndices = std::move(simplified);
    }
}

void BuildLodMeshlets(vy::cook::CookedMesh& cooked,
                      vy::cook::CookedLod& lod,
                      const vy::cook::MeshBuildMeshletsParams& params)
{
    const size_t maxVertices = static_cast<size_t>(params.MaxVertices);
    const size_t maxTriangles = static_cast<size_t>(params.MaxTriangles);
    const float* allPositions = &cooked.Vertices[0].Position.x;
    const uint32_t* lodIndices = cooked.Indices.data() + lod.IndexOffset;
    const size_t lodIndexCount = static_cast<size_t>(lod.IndexCount);
    const size_t maxMeshlets = meshopt_buildMeshletsBound(lodIndexCount, maxVertices, maxTriangles);

    std::vector<meshopt_Meshlet> rawMeshlets(maxMeshlets);
    std::vector<uint32_t> rawMeshletVerts(lodIndexCount);
    std::vector<uint8_t> rawMeshletTris(lodIndexCount);

    const size_t builtCount = meshopt_buildMeshlets(rawMeshlets.data(),
                                                    rawMeshletVerts.data(),
                                                    rawMeshletTris.data(),
                                                    lodIndices,
                                                    lodIndexCount,
                                                    allPositions,
                                                    cooked.Vertices.size(),
                                                    sizeof(vy::cook::CanonicalVertex),
                                                    maxVertices,
                                                    maxTriangles,
                                                    params.ConeWeight);

    lod.MeshletOffset = static_cast<int32_t>(cooked.Meshlets.size());
    lod.MeshletCount = static_cast<int32_t>(builtCount);

    for (size_t m = 0u; m < builtCount; ++m)
    {
        const meshopt_Meshlet& raw = rawMeshlets[m];
        meshopt_optimizeMeshlet(rawMeshletVerts.data() + raw.vertex_offset,
                                rawMeshletTris.data() + raw.triangle_offset,
                                raw.triangle_count,
                                raw.vertex_count);

        const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
            rawMeshletVerts.data() + raw.vertex_offset,
            rawMeshletTris.data() + raw.triangle_offset,
            raw.triangle_count,
            allPositions,
            cooked.Vertices.size(),
            sizeof(vy::cook::CanonicalVertex));

        vy::cook::CookedMeshlet outMeshlet{};
        outMeshlet.VertexOffset = static_cast<uint32_t>(cooked.MeshletVertices.size());
        outMeshlet.TriangleOffset = static_cast<uint32_t>(cooked.MeshletTriangles.size());
        outMeshlet.VertexCount = raw.vertex_count;
        outMeshlet.TriangleCount = raw.triangle_count;
        outMeshlet.SphereCenter = math::Float3{ bounds.center[0], bounds.center[1], bounds.center[2] };
        outMeshlet.SphereRadius = bounds.radius;
        outMeshlet.ConeApex = math::Float3{ bounds.cone_apex[0], bounds.cone_apex[1], bounds.cone_apex[2] };
        outMeshlet.ConeAxis = math::Float3{ bounds.cone_axis[0], bounds.cone_axis[1], bounds.cone_axis[2] };
        outMeshlet.ConeCutoff = bounds.cone_cutoff;

        cooked.MeshletVertices.insert(cooked.MeshletVertices.end(),
                                      rawMeshletVerts.data() + raw.vertex_offset,
                                      rawMeshletVerts.data() + raw.vertex_offset + raw.vertex_count);
        cooked.MeshletTriangles.insert(
            cooked.MeshletTriangles.end(),
            rawMeshletTris.data() + raw.triangle_offset,
            rawMeshletTris.data() + raw.triangle_offset + (static_cast<size_t>(raw.triangle_count) * 3u));
        cooked.Meshlets.push_back(outMeshlet);
    }
}
} // namespace
