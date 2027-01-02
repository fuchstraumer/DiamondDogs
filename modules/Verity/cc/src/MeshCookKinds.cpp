#include "verity/cook/MeshCookKinds.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "meshoptimizer.h"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <numeric>
#include <span>
#include <string>
#include <string_view>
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

void AppendU32(std::vector<std::byte>& out, uint32_t value);
void AppendFloat(std::vector<std::byte>& out, float value);
void AppendFloat3(std::vector<std::byte>& out, const math::Float3& value);
void AppendBounds(std::vector<std::byte>& out, const vy::cook::CanonicalBounds& bounds);
void AppendString(std::vector<std::byte>& out, std::string_view text);

[[nodiscard]] bool ReadU32(std::span<const std::byte> bytes, size_t& cursor, uint32_t& out_value) noexcept;
[[nodiscard]] bool ReadFloat(std::span<const std::byte> bytes, size_t& cursor, float& out_value) noexcept;
[[nodiscard]] bool ReadFloat3(std::span<const std::byte> bytes,
                              size_t& cursor,
                              math::Float3& out_value) noexcept;
[[nodiscard]] bool ReadBounds(std::span<const std::byte> bytes,
                              size_t& cursor,
                              vy::cook::CanonicalBounds& out_bounds) noexcept;
[[nodiscard]] bool ReadString(std::span<const std::byte> bytes,
                              size_t& cursor,
                              std::string& out_text);

[[nodiscard]] vy::cook::CookedMeshError ValidateCookedMeshlets(const vy::cook::CookedMesh& mesh) noexcept;
[[nodiscard]] vy::cook::CookedMeshError ValidateCookedParts(const vy::cook::CookedMesh& mesh) noexcept;
[[nodiscard]] bool ReadCookedParts(std::span<const std::byte> bytes,
                                   size_t& cursor,
                                   uint32_t part_count,
                                   std::vector<vy::cook::CookedMeshPart>& out_parts);
[[nodiscard]] bool ReadCookedPayloadArrays(std::span<const std::byte> bytes,
                                           size_t& cursor,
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

void PruneDebrisTriangles(std::span<const vy::cook::CanonicalVertex> vertices,
                          float debris_relative_size,
                          std::vector<uint32_t>& indices);

[[nodiscard]] bool OptimizePart(const vy::cook::CanonicalMesh& source,
                                const vy::cook::CanonicalMeshPart& part,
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

    std::vector<std::byte> out;
    out.reserve(k_DdmkHeaderBytes +
                (mesh.Vertices.size() * 48u) +
                (mesh.Indices.size() * sizeof(uint32_t)) +
                (mesh.Meshlets.size() * 60u) +
                (mesh.MeshletVertices.size() * sizeof(uint32_t)) +
                mesh.MeshletTriangles.size());

    out.insert(out.end(), k_DdmkMagic.begin(), k_DdmkMagic.end());
    AppendU32(out, k_CookedMeshVersion);
    AppendU32(out, static_cast<uint32_t>(mesh.Parts.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.Vertices.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.Indices.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.Meshlets.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.MeshletVertices.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.MeshletTriangles.size()));
    AppendU32(out, 0u);
    AppendBounds(out, mesh.Bounds);

    for (const CookedMeshPart& part : mesh.Parts)
    {
        AppendU32(out, static_cast<uint32_t>(part.MaterialSlotIndex));
        AppendU32(out, static_cast<uint32_t>(part.VertexOffset));
        AppendU32(out, static_cast<uint32_t>(part.VertexCount));
        AppendU32(out, static_cast<uint32_t>(part.Lods.size()));
        AppendBounds(out, part.Bounds);
        AppendString(out, part.NodeName);
        AppendString(out, part.MaterialSlotName);

        for (const CookedLod& lod : part.Lods)
        {
            AppendU32(out, static_cast<uint32_t>(lod.IndexOffset));
            AppendU32(out, static_cast<uint32_t>(lod.IndexCount));
            AppendFloat(out, lod.SimplificationError);
            AppendU32(out, static_cast<uint32_t>(lod.MeshletOffset));
            AppendU32(out, static_cast<uint32_t>(lod.MeshletCount));
        }
    }

    for (const CanonicalVertex& vertex : mesh.Vertices)
    {
        AppendFloat3(out, vertex.Position);
        AppendFloat3(out, vertex.Normal);
        AppendFloat(out, vertex.Tangent.x);
        AppendFloat(out, vertex.Tangent.y);
        AppendFloat(out, vertex.Tangent.z);
        AppendFloat(out, vertex.Tangent.w);
        AppendFloat(out, vertex.Uv0.x);
        AppendFloat(out, vertex.Uv0.y);
    }

    for (const uint32_t index : mesh.Indices)
    {
        AppendU32(out, index);
    }

    for (const CookedMeshlet& meshlet : mesh.Meshlets)
    {
        AppendU32(out, meshlet.VertexOffset);
        AppendU32(out, meshlet.TriangleOffset);
        AppendU32(out, meshlet.VertexCount);
        AppendU32(out, meshlet.TriangleCount);
        AppendFloat3(out, meshlet.SphereCenter);
        AppendFloat(out, meshlet.SphereRadius);
        AppendFloat3(out, meshlet.ConeApex);
        AppendFloat3(out, meshlet.ConeAxis);
        AppendFloat(out, meshlet.ConeCutoff);
    }

    for (const uint32_t v : mesh.MeshletVertices)
    {
        AppendU32(out, v);
    }

    const auto* triBytes = reinterpret_cast<const std::byte*>(mesh.MeshletTriangles.data());
    out.insert(out.end(), triBytes, triBytes + mesh.MeshletTriangles.size());
    return out;
}

std::expected<CookedMesh, CookedMeshError> ReadCookedMesh(std::span<const std::byte> bytes)
{
    if (bytes.size() < k_DdmkHeaderBytes)
    {
        return std::unexpected(CookedMeshError::Truncated);
    }

    for (size_t i = 0u; i < k_DdmkMagic.size(); ++i)
    {
        if (bytes[i] != k_DdmkMagic[i])
        {
            return std::unexpected(CookedMeshError::InvalidMagic);
        }
    }

    size_t cursor = 4u;
    uint32_t version = 0u;
    uint32_t partCount = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    uint32_t meshletCount = 0u;
    uint32_t meshletVertCount = 0u;
    uint32_t meshletTriCount = 0u;
    uint32_t reserved = 0u;
    CookedMesh mesh{};

    if (!ReadU32(bytes, cursor, version) ||
        !ReadU32(bytes, cursor, partCount) ||
        !ReadU32(bytes, cursor, vertexCount) ||
        !ReadU32(bytes, cursor, indexCount) ||
        !ReadU32(bytes, cursor, meshletCount) ||
        !ReadU32(bytes, cursor, meshletVertCount) ||
        !ReadU32(bytes, cursor, meshletTriCount) ||
        !ReadU32(bytes, cursor, reserved) ||
        !ReadBounds(bytes, cursor, mesh.Bounds))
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

    if (!ReadCookedParts(bytes, cursor, partCount, mesh.Parts) ||
        !ReadCookedPayloadArrays(bytes,
                                 cursor,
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
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "DebrisRelativeSize",
                           .Message = "MeshOptimizeKind DebrisRelativeSize must be in [0, 0.25]",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    if (params.OverdrawThreshold < 1.0f || params.OverdrawThreshold > 3.0f)
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = "OverdrawThreshold",
                           .Message = "MeshOptimizeKind OverdrawThreshold must be in [1.0, 3.0]",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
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

        CanonicalMesh optimized{};
        optimized.Parts.reserve(parsed->Parts.size());

        for (const CanonicalMeshPart& part : parsed->Parts)
        {
            (void)OptimizePart(*parsed, part, params, optimized);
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

    if (!outcome.ErrorMessage.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = outcome.ErrorCode,
                           .Nodes = {},
                           .FieldPath = std::move(outcome.FieldPath),
                           .Message = std::move(outcome.ErrorMessage),
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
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
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "MeshBuildLodsKind parameters are out of valid range",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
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

    if (!outcome.ErrorMessage.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = outcome.ErrorCode,
                           .Nodes = {},
                           .FieldPath = std::move(outcome.FieldPath),
                           .Message = std::move(outcome.ErrorMessage),
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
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
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = cc::DiagnosticCode::InvalidParams,
                           .Nodes = {},
                           .FieldPath = {},
                           .Message = "MeshBuildMeshletsKind parameters are out of valid range",
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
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

    if (!outcome.ErrorMessage.empty())
    {
        context.Report(cc::Diagnostic
                       {
                           .Level = cc::Severity::Error,
                           .Code = outcome.ErrorCode,
                           .Nodes = {},
                           .FieldPath = std::move(outcome.FieldPath),
                           .Message = std::move(outcome.ErrorMessage),
                       });
        co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
}
} // namespace vy::cook

namespace
{
void AppendU32(std::vector<std::byte>& out, uint32_t value)
{
    out.push_back(static_cast<std::byte>(value & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 8u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 16u) & 0xFFu));
    out.push_back(static_cast<std::byte>((value >> 24u) & 0xFFu));
}

void AppendFloat(std::vector<std::byte>& out, float value)
{
    AppendU32(out, std::bit_cast<uint32_t>(value));
}

void AppendFloat3(std::vector<std::byte>& out, const math::Float3& value)
{
    AppendFloat(out, value.x);
    AppendFloat(out, value.y);
    AppendFloat(out, value.z);
}

void AppendBounds(std::vector<std::byte>& out, const vy::cook::CanonicalBounds& bounds)
{
    AppendFloat3(out, bounds.Min);
    AppendFloat3(out, bounds.Max);
    AppendFloat3(out, bounds.SphereCenter);
    AppendFloat(out, bounds.SphereRadius);
}

void AppendString(std::vector<std::byte>& out, std::string_view text)
{
    AppendU32(out, static_cast<uint32_t>(text.size()));
    const auto* raw = reinterpret_cast<const std::byte*>(text.data());
    out.insert(out.end(), raw, raw + text.size());
}

bool ReadU32(std::span<const std::byte> bytes, size_t& cursor, uint32_t& out_value) noexcept
{
    if ((bytes.size() - cursor) < 4u)
    {
        return false;
    }

    out_value = static_cast<uint32_t>(bytes[cursor]) |
                (static_cast<uint32_t>(bytes[cursor + 1u]) << 8u) |
                (static_cast<uint32_t>(bytes[cursor + 2u]) << 16u) |
                (static_cast<uint32_t>(bytes[cursor + 3u]) << 24u);
    cursor += 4u;
    return true;
}

bool ReadFloat(std::span<const std::byte> bytes, size_t& cursor, float& out_value) noexcept
{
    uint32_t bits = 0u;

    if (!ReadU32(bytes, cursor, bits))
    {
        return false;
    }

    out_value = std::bit_cast<float>(bits);
    return true;
}

bool ReadFloat3(std::span<const std::byte> bytes, size_t& cursor, math::Float3& out_value) noexcept
{
    return ReadFloat(bytes, cursor, out_value.x) &&
           ReadFloat(bytes, cursor, out_value.y) &&
           ReadFloat(bytes, cursor, out_value.z);
}

bool ReadBounds(std::span<const std::byte> bytes,
                size_t& cursor,
                vy::cook::CanonicalBounds& out_bounds) noexcept
{
    return ReadFloat3(bytes, cursor, out_bounds.Min) &&
           ReadFloat3(bytes, cursor, out_bounds.Max) &&
           ReadFloat3(bytes, cursor, out_bounds.SphereCenter) &&
           ReadFloat(bytes, cursor, out_bounds.SphereRadius);
}

bool ReadString(std::span<const std::byte> bytes, size_t& cursor, std::string& out_text)
{
    uint32_t len = 0u;

    if (!ReadU32(bytes, cursor, len) || len > static_cast<uint32_t>(k_MaxNameBytes))
    {
        return false;
    }

    if ((bytes.size() - cursor) < static_cast<size_t>(len))
    {
        return false;
    }

    out_text.assign(reinterpret_cast<const char*>(bytes.data() + cursor), static_cast<size_t>(len));
    cursor += static_cast<size_t>(len);
    return true;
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

bool ReadCookedParts(std::span<const std::byte> bytes,
                     size_t& cursor,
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

        if (!ReadU32(bytes, cursor, slotIndex) ||
            !ReadU32(bytes, cursor, vertOffset) ||
            !ReadU32(bytes, cursor, vertCount) ||
            !ReadU32(bytes, cursor, lodCount) ||
            !ReadBounds(bytes, cursor, part.Bounds) ||
            !ReadString(bytes, cursor, part.NodeName) ||
            !ReadString(bytes, cursor, part.MaterialSlotName) ||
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

            if (!ReadU32(bytes, cursor, idxOff) ||
                !ReadU32(bytes, cursor, idxCnt) ||
                !ReadFloat(bytes, cursor, lod.SimplificationError) ||
                !ReadU32(bytes, cursor, mlOff) ||
                !ReadU32(bytes, cursor, mlCnt))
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

bool ReadCookedPayloadArrays(std::span<const std::byte> bytes,
                             size_t& cursor,
                             uint32_t vertex_count,
                             uint32_t index_count,
                             uint32_t meshlet_count,
                             uint32_t meshlet_vert_count,
                             uint32_t meshlet_tri_count,
                             vy::cook::CookedMesh& out_mesh)
{
    const size_t tailNeeded =
        (static_cast<size_t>(vertex_count) * 48u) +
        (static_cast<size_t>(index_count) * sizeof(uint32_t)) +
        (static_cast<size_t>(meshlet_count) * 60u) +
        (static_cast<size_t>(meshlet_vert_count) * sizeof(uint32_t)) +
        static_cast<size_t>(meshlet_tri_count);

    if ((bytes.size() - cursor) != tailNeeded)
    {
        return false;
    }

    out_mesh.Vertices.resize(vertex_count);

    for (uint32_t i = 0u; i < vertex_count; ++i)
    {
        vy::cook::CanonicalVertex& vertex = out_mesh.Vertices[i];

        if (!ReadFloat3(bytes, cursor, vertex.Position) ||
            !ReadFloat3(bytes, cursor, vertex.Normal) ||
            !ReadFloat(bytes, cursor, vertex.Tangent.x) ||
            !ReadFloat(bytes, cursor, vertex.Tangent.y) ||
            !ReadFloat(bytes, cursor, vertex.Tangent.z) ||
            !ReadFloat(bytes, cursor, vertex.Tangent.w) ||
            !ReadFloat(bytes, cursor, vertex.Uv0.x) ||
            !ReadFloat(bytes, cursor, vertex.Uv0.y))
        {
            return false;
        }
    }

    out_mesh.Indices.resize(index_count);

    for (uint32_t i = 0u; i < index_count; ++i)
    {
        if (!ReadU32(bytes, cursor, out_mesh.Indices[i]))
        {
            return false;
        }
    }

    out_mesh.Meshlets.resize(meshlet_count);

    for (uint32_t i = 0u; i < meshlet_count; ++i)
    {
        vy::cook::CookedMeshlet& meshlet = out_mesh.Meshlets[i];

        if (!ReadU32(bytes, cursor, meshlet.VertexOffset) ||
            !ReadU32(bytes, cursor, meshlet.TriangleOffset) ||
            !ReadU32(bytes, cursor, meshlet.VertexCount) ||
            !ReadU32(bytes, cursor, meshlet.TriangleCount) ||
            !ReadFloat3(bytes, cursor, meshlet.SphereCenter) ||
            !ReadFloat(bytes, cursor, meshlet.SphereRadius) ||
            !ReadFloat3(bytes, cursor, meshlet.ConeApex) ||
            !ReadFloat3(bytes, cursor, meshlet.ConeAxis) ||
            !ReadFloat(bytes, cursor, meshlet.ConeCutoff))
        {
            return false;
        }
    }

    out_mesh.MeshletVertices.resize(meshlet_vert_count);

    for (uint32_t i = 0u; i < meshlet_vert_count; ++i)
    {
        if (!ReadU32(bytes, cursor, out_mesh.MeshletVertices[i]))
        {
            return false;
        }
    }

    out_mesh.MeshletTriangles.resize(meshlet_tri_count);

    for (uint32_t i = 0u; i < meshlet_tri_count; ++i)
    {
        out_mesh.MeshletTriangles[i] = static_cast<uint8_t>(bytes[cursor + i]);
    }

    return true;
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

void PruneDebrisTriangles(std::span<const vy::cook::CanonicalVertex> vertices,
                          float debris_relative_size,
                          std::vector<uint32_t>& indices)
{
    if (debris_relative_size <= 0.0f || vertices.empty() || indices.size() < 6u)
    {
        return;
    }

    const int32_t vertCount = static_cast<int32_t>(vertices.size());
    // hard edges and UV seams split vertices, so pieces connect by position and not by index
    std::vector<uint32_t> positionRemap(vertices.size());
    meshopt_generatePositionRemap(positionRemap.data(),
                                  &vertices[0].Position.x,
                                  vertices.size(),
                                  sizeof(vy::cook::CanonicalVertex));
    std::vector<int32_t> parent(static_cast<size_t>(vertCount));
    std::ranges::iota(parent, 0);

    for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
    {
        const int32_t a = static_cast<int32_t>(positionRemap[indices[i]]);
        const int32_t b = static_cast<int32_t>(positionRemap[indices[i + 1u]]);
        const int32_t c = static_cast<int32_t>(positionRemap[indices[i + 2u]]);
        UnionRoots(parent, a, b);
        UnionRoots(parent, b, c);
    }

    struct CompBox
    {
        bool Valid{ false };
        math::Float3 Min{ 0.0f, 0.0f, 0.0f };
        math::Float3 Max{ 0.0f, 0.0f, 0.0f };
    };

    std::vector<CompBox> boxes(static_cast<size_t>(vertCount));
    const vy::cook::CanonicalBounds whole = vy::cook::ComputeCanonicalBounds(vertices);
    const math::Vector wholeExtent = math::ToVector(whole.Max) - math::ToVector(whole.Min);
    const float wholeDiag = wholeExtent.Length<3>();

    if (wholeDiag <= 1.0e-8f)
    {
        return;
    }

    for (const uint32_t idx : indices)
    {
        const int32_t root = FindRoot(parent, static_cast<int32_t>(positionRemap[idx]));
        CompBox& box = boxes[static_cast<size_t>(root)];
        const math::Float3& p = vertices[idx].Position;

        if (!box.Valid)
        {
            box.Valid = true;
            box.Min = p;
            box.Max = p;
        }
        else
        {
            box.Min = math::FromVector(math::ToVector(box.Min).Min(math::ToVector(p)));
            box.Max = math::FromVector(math::ToVector(box.Max).Max(math::ToVector(p)));
        }
    }

    const float threshold = wholeDiag * debris_relative_size;
    float largestDiag = -1.0f;
    int32_t largestRoot = -1;

    for (int32_t i = 0; i < vertCount; ++i)
    {
        if (!boxes[static_cast<size_t>(i)].Valid)
        {
            continue;
        }

        const math::Vector ext =
            math::ToVector(boxes[static_cast<size_t>(i)].Max) - math::ToVector(boxes[static_cast<size_t>(i)].Min);
        const float diag = ext.Length<3>();

        if (diag > largestDiag)
        {
            largestDiag = diag;
            largestRoot = i;
        }
    }

    std::vector<uint32_t> kept;
    kept.reserve(indices.size());

    for (size_t i = 0u; (i + 2u) < indices.size(); i += 3u)
    {
        const int32_t root = FindRoot(parent, static_cast<int32_t>(positionRemap[indices[i]]));
        const CompBox& box = boxes[static_cast<size_t>(root)];
        const math::Vector ext = math::ToVector(box.Max) - math::ToVector(box.Min);
        const float diag = ext.Length<3>();

        if (root == largestRoot || diag >= threshold)
        {
            kept.push_back(indices[i]);
            kept.push_back(indices[i + 1u]);
            kept.push_back(indices[i + 2u]);
        }
    }

    if (!kept.empty())
    {
        indices = std::move(kept);
    }
}

bool OptimizePart(const vy::cook::CanonicalMesh& source,
                  const vy::cook::CanonicalMeshPart& part,
                  const vy::cook::MeshOptimizeParams& params,
                  vy::cook::CanonicalMesh& dest)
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

    std::vector<vy::cook::CanonicalVertex> weldedVerts(uniqueVerts);
    std::vector<uint32_t> weldedIndices(cleanIndices.size());
    meshopt_remapVertexBuffer(weldedVerts.data(),
                              rawVerts.data(),
                              rawVerts.size(),
                              sizeof(vy::cook::CanonicalVertex),
                              remap.data());
    meshopt_remapIndexBuffer(weldedIndices.data(),
                             cleanIndices.data(),
                             cleanIndices.size(),
                             remap.data());

    PruneDebrisTriangles(weldedVerts, params.DebrisRelativeSize, weldedIndices);

    if (params.GenerateTangents)
    {
        vy::cook::ComputeMissingTangentsSimd(weldedVerts, weldedIndices);
    }

    meshopt_optimizeVertexCache(weldedIndices.data(),
                                weldedIndices.data(),
                                weldedIndices.size(),
                                weldedVerts.size());
    meshopt_optimizeOverdraw(weldedIndices.data(),
                             weldedIndices.data(),
                             weldedIndices.size(),
                             &weldedVerts[0].Position.x,
                             weldedVerts.size(),
                             sizeof(vy::cook::CanonicalVertex),
                             params.OverdrawThreshold);

    std::vector<vy::cook::CanonicalVertex> fetchedVerts(weldedVerts.size());
    const size_t finalVertCount = meshopt_optimizeVertexFetch(fetchedVerts.data(),
                                                              weldedIndices.data(),
                                                              weldedIndices.size(),
                                                              weldedVerts.data(),
                                                              weldedVerts.size(),
                                                              sizeof(vy::cook::CanonicalVertex));
    fetchedVerts.resize(finalVertCount);

    const int32_t dstVertexOffset = static_cast<int32_t>(dest.Vertices.size());
    const int32_t dstIndexOffset = static_cast<int32_t>(dest.Indices.size());
    dest.Vertices.insert(dest.Vertices.end(), fetchedVerts.begin(), fetchedVerts.end());

    const uint32_t dstBaseVertex = static_cast<uint32_t>(dstVertexOffset);

    for (const uint32_t idx : weldedIndices)
    {
        dest.Indices.push_back(dstBaseVertex + idx);
    }

    vy::cook::CanonicalMeshPart outPart{};
    outPart.NodeName = part.NodeName;
    outPart.MaterialSlotName = part.MaterialSlotName;
    outPart.MaterialSlotIndex = part.MaterialSlotIndex;
    outPart.VertexOffset = dstVertexOffset;
    outPart.VertexCount = static_cast<int32_t>(fetchedVerts.size());
    outPart.IndexOffset = dstIndexOffset;
    outPart.IndexCount = static_cast<int32_t>(weldedIndices.size());
    outPart.Bounds = vy::cook::ComputeCanonicalBounds(fetchedVerts);
    dest.Parts.push_back(std::move(outPart));
    return true;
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
