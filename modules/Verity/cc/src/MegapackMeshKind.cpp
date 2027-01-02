#include "verity/cook/MegapackMeshKind.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "KindRegistry.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"
#include "math/MathStorage.hpp"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static_assert(cc::Kind<vy::cook::MegapackMeshImportKind>);

namespace
{
// Exact wire layout matching C:\SoftwareDev\Megascans\packer\include\MeshPacker.hpp (version 3).
// Megapack MeshPacker.cpp conventions:
// - Vertex Position/Normal/Tangent are already baked into mesh world space. Do not re-apply
//   PackedMeshNode::NodeToWorld rotation on import; when SourceNodeFilter selects a node, subtract only its
//   translation (NodeToWorld[9..11]) before UnitScaleMeters so the extracted node sits at the origin while
//   keeping its authored orientation.
// - Vertex TexCoord is copied verbatim from FBX (V = 0 at bottom); we flip V to 1 - V and negate Tangent.w
//   on import so cooked UVs have V = 0 at top and bitangent points down the image.
// - Clusters are built loosely via 128-triangle clodBuild archival masters so source topology is untouched;
//   leaf clusters with RefinedGroup == k_PackedMeshNoRefinedGroup reconstruct the full LOD0 triangle list.
constexpr uint32_t k_PackedMeshMagic = 0x4B50534Du;
constexpr uint32_t k_PackedMeshVersion = 3u;
constexpr uint32_t k_PackedMeshNoRefinedGroup = 0xFFFFFFFFu;
constexpr uint64_t k_MegapackBaseRamBytes = 32ull * 1024ull * 1024ull;
constexpr uint64_t k_MegapackMaxRamBytes = 2048ull * 1024ull * 1024ull;

struct MegapackWorkerOutcome
{
    std::vector<std::byte> Bytes;
    std::string FieldPath;
    std::string ErrorMessage;
};

struct PackedMeshVertex
{
    float Position[3];
    float Normal[3];
    float TexCoord[2];
    float Tangent[4];
};
static_assert(sizeof(PackedMeshVertex) == 48);

struct PackedMeshGroup
{
    uint32_t Depth;
    float Center[3];
    float Radius;
    float Error;
    uint32_t FirstCluster;
    uint32_t ClusterCount;
};
static_assert(sizeof(PackedMeshGroup) == 32);

struct PackedMeshCluster
{
    float Center[3];
    float Radius;
    int8_t ConeAxis[3];
    int8_t ConeCutoff;
    uint32_t RefinedGroup;
    uint32_t VertexOffset;
    uint32_t TriangleOffset;
    uint32_t VertexCount;
    uint32_t TriangleCount;
};
static_assert(sizeof(PackedMeshCluster) == 40);

struct PackedMeshNode
{
    uint32_t NameOffset;
    uint32_t FirstPart;
    uint32_t PartCount;
    float NodeToWorld[12];
    float BoundsMin[3];
    float BoundsMax[3];
};
static_assert(sizeof(PackedMeshNode) == 84);

struct PackedMeshPart
{
    uint32_t NodeIndex;
    uint32_t MaterialIndex;
    uint32_t FirstVertex;
    uint32_t VertexCount;
    uint32_t FirstGroup;
    uint32_t GroupCount;
    uint32_t FirstCluster;
    uint32_t ClusterCount;
    uint32_t FirstVertexReference;
    uint32_t VertexReferenceCount;
    uint32_t TriangleByteOffset;
    uint32_t TriangleByteCount;
    uint32_t LevelCount;
    float BoundsMin[3];
    float BoundsMax[3];
};
static_assert(sizeof(PackedMeshPart) == 76);

struct PackedMeshMaterial
{
    uint32_t NameOffset;
};
static_assert(sizeof(PackedMeshMaterial) == 4);

struct PackedMeshHeader
{
    uint32_t Magic;
    uint32_t Version;
    uint32_t VertexCount;
    uint32_t VertexStride;
    uint32_t GroupCount;
    uint32_t ClusterCount;
    uint32_t VertexReferenceCount;
    uint32_t TriangleByteCount;
    uint32_t LevelCount;
    float BoundsMin[3];
    float BoundsMax[3];
    uint32_t NodeCount;
    uint32_t PartCount;
    uint32_t MaterialCount;
    uint32_t StringTableByteCount;
};
static_assert(sizeof(PackedMeshHeader) == 76);

struct UnpackedMegapackFile
{
    PackedMeshHeader Header{};
    std::span<const std::byte> StringTable;
    std::vector<PackedMeshNode> Nodes;
    std::vector<PackedMeshPart> Parts;
    std::vector<PackedMeshMaterial> Materials;
    std::vector<PackedMeshVertex> Vertices;
    std::vector<PackedMeshCluster> Clusters;
    std::vector<uint32_t> VertexRefs;
    std::span<const std::byte> TriangleBytes;
};

[[nodiscard]] bool ReadStringTableEntry(std::span<const std::byte> table,
                                        uint32_t offset,
                                        std::string& out_name);

[[nodiscard]] vy::cook::MegapackMeshError ParseMegapackSections(std::span<const std::byte> bytes,
                                                                UnpackedMegapackFile& out_file);

[[nodiscard]] vy::cook::MegapackMeshError AppendClusterTriangles(const UnpackedMegapackFile& file,
                                                                 const PackedMeshPart& packed_part,
                                                                 const PackedMeshCluster& cluster,
                                                                 int32_t dst_vertex_offset,
                                                                 std::vector<uint32_t>& out_indices);

[[nodiscard]] vy::cook::MegapackMeshError DecodeMegapackPart(const UnpackedMegapackFile& file,
                                                             const PackedMeshPart& packed_part,
                                                             std::string_view node_filter,
                                                             float unit_scale_meters,
                                                             vy::cook::CanonicalMesh& out_mesh);
} // namespace

namespace vy::cook
{
std::string_view ToString(MegapackMeshError error) noexcept
{
    switch (error)
    {
    case MegapackMeshError::Invalid:
        return "Invalid";
    case MegapackMeshError::Success:
        return "Success";
    case MegapackMeshError::Truncated:
        return "Truncated";
    case MegapackMeshError::InvalidMagic:
        return "InvalidMagic";
    case MegapackMeshError::UnsupportedVersion:
        return "UnsupportedVersion";
    case MegapackMeshError::InvalidLayout:
        return "InvalidLayout";
    case MegapackMeshError::IndexOutOfRange:
        return "IndexOutOfRange";
    case MegapackMeshError::EmptySelection:
        return "EmptySelection";
    case MegapackMeshError::AmbiguousNodeFilter:
        return "AmbiguousNodeFilter";
    }

    return "Unknown";
}

std::expected<CanonicalMesh, MegapackMeshError> DecodeMegapackMeshV3(
    std::span<const std::byte> bytes,
    std::string_view node_filter,
    float unit_scale_meters)
{
    if (!foundation::reflect::AllFinite(unit_scale_meters) || unit_scale_meters <= 0.0f)
    {
        return std::unexpected(MegapackMeshError::InvalidLayout);
    }

    UnpackedMegapackFile file{};
    const MegapackMeshError parseErr = ParseMegapackSections(bytes, file);

    if (parseErr != MegapackMeshError::Success)
    {
        return std::unexpected(parseErr);
    }

    if (!node_filter.empty())
    {
        size_t matchCount = 0u;

        for (const PackedMeshNode& node : file.Nodes)
        {
            std::string nodeName;

            if (!ReadStringTableEntry(file.StringTable, node.NameOffset, nodeName))
            {
                return std::unexpected(MegapackMeshError::InvalidLayout);
            }

            if (nodeName == node_filter)
            {
                ++matchCount;
            }
        }

        if (matchCount > 1u)
        {
            return std::unexpected(MegapackMeshError::AmbiguousNodeFilter);
        }
    }

    CanonicalMesh out{};
    out.Parts.reserve(file.Parts.size());

    for (const PackedMeshPart& packedPart : file.Parts)
    {
        const MegapackMeshError partErr =
            DecodeMegapackPart(file, packedPart, node_filter, unit_scale_meters, out);

        if (partErr != MegapackMeshError::Success)
        {
            return std::unexpected(partErr);
        }
    }

    if (out.Parts.empty())
    {
        return std::unexpected(MegapackMeshError::EmptySelection);
    }

    out.Bounds = ComputeCanonicalBounds(out.Vertices);

    if (ValidateCanonicalMesh(out) != CanonicalMeshError::Success)
    {
        return std::unexpected(MegapackMeshError::InvalidLayout);
    }

    return out;
}

uint64_t MegapackMeshImportKind::RamBytes(const Params&, const cc::Inputs& inputs)
{
    if (!inputs.Has(0))
    {
        return k_MegapackBaseRamBytes;
    }

    const uint64_t sourceBytes = static_cast<uint64_t>(inputs.Get(0).ReadBytes().size());
    return std::min(k_MegapackBaseRamBytes + (sourceBytes * 6ull), k_MegapackMaxRamBytes);
}

foundation::Task<cc::KindResult> MegapackMeshImportKind::Run(const Params& params,
                                                             cc::Inputs inputs,
                                                             cc::Context& context)
{
    if (!foundation::reflect::AllFinite(params) ||
        params.UnitScaleMeters < 1.0e-4f ||
        params.UnitScaleMeters > 1.0e4f)
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::InvalidParams,
                              "UnitScaleMeters",
                              "MegapackMeshImportKind UnitScaleMeters must be in [1e-4, 1e4]");
    }

    const std::span<const std::byte> inputBytes = inputs.Get(0).ReadBytes();
    const auto work = [params, inputBytes]() -> MegapackWorkerOutcome
    {
        const std::expected<CanonicalMesh, MegapackMeshError> decoded =
            DecodeMegapackMeshV3(inputBytes, params.SourceNodeFilter, params.UnitScaleMeters);

        if (!decoded.has_value())
        {
            return MegapackWorkerOutcome
            {
                .Bytes = {},
                .FieldPath = "Source",
                .ErrorMessage = "MegapackMeshImportKind failed to decode .mesh v3: " +
                                std::string{ ToString(decoded.error()) },
            };
        }

        std::vector<std::byte> bytes = WriteCanonicalMesh(*decoded);

        if (bytes.empty())
        {
            return MegapackWorkerOutcome
            {
                .Bytes = {},
                .FieldPath = {},
                .ErrorMessage = "MegapackMeshImportKind failed to serialize DDMC output",
            };
        }

        return MegapackWorkerOutcome{ .Bytes = std::move(bytes) };
    };

    MegapackWorkerOutcome outcome =
        (context.Workers() != nullptr) ? (co_await context.Workers()->Run(work)) : work();

    if (!outcome.ErrorMessage.empty())
    {
        co_return cc::FailRun(context,
                              cc::DiagnosticCode::ToolFailed,
                              std::move(outcome.FieldPath),
                              std::move(outcome.ErrorMessage));
    }

    context.SetOutput(0, cc::Artifact{ .Kind = cc::ArtifactKind::CpuBytes, .Bytes = std::move(outcome.Bytes) });
    co_return cc::SucceedRun();
}
} // namespace vy::cook

namespace
{
bool ReadStringTableEntry(std::span<const std::byte> table,
                          uint32_t offset,
                          std::string& out_name)
{
    if (offset >= table.size())
    {
        return false;
    }

    size_t end = static_cast<size_t>(offset);

    while (end < table.size() && table[end] != static_cast<std::byte>(0))
    {
        ++end;
    }

    if (end >= table.size())
    {
        return false;
    }

    out_name.assign(reinterpret_cast<const char*>(table.data() + offset), end - static_cast<size_t>(offset));
    return true;
}

vy::cook::MegapackMeshError ParseMegapackSections(std::span<const std::byte> bytes,
                                                  UnpackedMegapackFile& out_file)
{
    if (bytes.size() < sizeof(PackedMeshHeader))
    {
        return vy::cook::MegapackMeshError::Truncated;
    }

    std::memcpy(&out_file.Header, bytes.data(), sizeof(PackedMeshHeader));
    const PackedMeshHeader& h = out_file.Header;

    if (h.Magic != k_PackedMeshMagic)
    {
        return vy::cook::MegapackMeshError::InvalidMagic;
    }

    if (h.Version != k_PackedMeshVersion)
    {
        return vy::cook::MegapackMeshError::UnsupportedVersion;
    }

    if (h.VertexStride != sizeof(PackedMeshVertex) ||
        h.VertexCount == 0u ||
        h.PartCount == 0u ||
        h.ClusterCount == 0u)
    {
        return vy::cook::MegapackMeshError::InvalidLayout;
    }

    const size_t stringPadding = (4u - (h.StringTableByteCount & 3u)) & 3u;
    const size_t trianglePadding = (4u - (h.TriangleByteCount & 3u)) & 3u;

    const size_t nodesOffset = sizeof(PackedMeshHeader);
    const size_t partsOffset = nodesOffset + (static_cast<size_t>(h.NodeCount) * sizeof(PackedMeshNode));
    const size_t materialsOffset = partsOffset + (static_cast<size_t>(h.PartCount) * sizeof(PackedMeshPart));
    const size_t stringsOffset =
        materialsOffset + (static_cast<size_t>(h.MaterialCount) * sizeof(PackedMeshMaterial));
    const size_t verticesOffset = stringsOffset + static_cast<size_t>(h.StringTableByteCount) + stringPadding;
    const size_t groupsOffset = verticesOffset + (static_cast<size_t>(h.VertexCount) * sizeof(PackedMeshVertex));
    const size_t clustersOffset = groupsOffset + (static_cast<size_t>(h.GroupCount) * sizeof(PackedMeshGroup));
    const size_t vertRefsOffset =
        clustersOffset + (static_cast<size_t>(h.ClusterCount) * sizeof(PackedMeshCluster));
    const size_t trianglesOffset =
        vertRefsOffset + (static_cast<size_t>(h.VertexReferenceCount) * sizeof(uint32_t));
    const size_t totalBytes = trianglesOffset + static_cast<size_t>(h.TriangleByteCount) + trianglePadding;

    if (bytes.size() < totalBytes)
    {
        return vy::cook::MegapackMeshError::Truncated;
    }

    out_file.StringTable = bytes.subspan(stringsOffset, static_cast<size_t>(h.StringTableByteCount));
    out_file.TriangleBytes = bytes.subspan(trianglesOffset, static_cast<size_t>(h.TriangleByteCount));

    out_file.Nodes.resize(h.NodeCount);

    if (!out_file.Nodes.empty())
    {
        std::memcpy(out_file.Nodes.data(), bytes.data() + nodesOffset, out_file.Nodes.size() * sizeof(PackedMeshNode));
    }

    out_file.Parts.resize(h.PartCount);
    std::memcpy(out_file.Parts.data(), bytes.data() + partsOffset, out_file.Parts.size() * sizeof(PackedMeshPart));

    out_file.Materials.resize(h.MaterialCount);

    if (!out_file.Materials.empty())
    {
        std::memcpy(out_file.Materials.data(),
                    bytes.data() + materialsOffset,
                    out_file.Materials.size() * sizeof(PackedMeshMaterial));
    }

    out_file.Vertices.resize(h.VertexCount);
    std::memcpy(out_file.Vertices.data(),
                bytes.data() + verticesOffset,
                out_file.Vertices.size() * sizeof(PackedMeshVertex));

    out_file.Clusters.resize(h.ClusterCount);
    std::memcpy(out_file.Clusters.data(),
                bytes.data() + clustersOffset,
                out_file.Clusters.size() * sizeof(PackedMeshCluster));

    out_file.VertexRefs.resize(h.VertexReferenceCount);

    if (!out_file.VertexRefs.empty())
    {
        std::memcpy(out_file.VertexRefs.data(),
                    bytes.data() + vertRefsOffset,
                    out_file.VertexRefs.size() * sizeof(uint32_t));
    }

    return vy::cook::MegapackMeshError::Success;
}

vy::cook::MegapackMeshError AppendClusterTriangles(const UnpackedMegapackFile& file,
                                                   const PackedMeshPart& packed_part,
                                                   const PackedMeshCluster& cluster,
                                                   int32_t dst_vertex_offset,
                                                   std::vector<uint32_t>& out_indices)
{
    if ((static_cast<uint64_t>(cluster.VertexOffset) + cluster.VertexCount) > file.Header.VertexReferenceCount ||
        (static_cast<uint64_t>(cluster.TriangleOffset) + (static_cast<uint64_t>(cluster.TriangleCount) * 3u)) >
            file.Header.TriangleByteCount)
    {
        return vy::cook::MegapackMeshError::IndexOutOfRange;
    }

    const size_t triIndexCount = static_cast<size_t>(cluster.TriangleCount) * 3u;
    out_indices.reserve(out_indices.size() + triIndexCount);

    for (size_t i = 0u; i < triIndexCount; ++i)
    {
        const uint8_t localVert = static_cast<uint8_t>(file.TriangleBytes[cluster.TriangleOffset + i]);

        if (localVert >= cluster.VertexCount)
        {
            return vy::cook::MegapackMeshError::IndexOutOfRange;
        }

        const uint32_t globalVert = file.VertexRefs[cluster.VertexOffset + localVert];

        if (globalVert < packed_part.FirstVertex ||
            globalVert >= (packed_part.FirstVertex + packed_part.VertexCount))
        {
            return vy::cook::MegapackMeshError::IndexOutOfRange;
        }

        out_indices.push_back(static_cast<uint32_t>(dst_vertex_offset) + (globalVert - packed_part.FirstVertex));
    }

    return vy::cook::MegapackMeshError::Success;
}

vy::cook::MegapackMeshError DecodeMegapackPart(const UnpackedMegapackFile& file,
                                               const PackedMeshPart& packed_part,
                                               std::string_view node_filter,
                                               float unit_scale_meters,
                                               vy::cook::CanonicalMesh& out_mesh)
{
    std::string nodeName;

    if (packed_part.NodeIndex < file.Nodes.size() &&
        !ReadStringTableEntry(file.StringTable, file.Nodes[packed_part.NodeIndex].NameOffset, nodeName))
    {
        return vy::cook::MegapackMeshError::InvalidLayout;
    }

    if (!node_filter.empty() && nodeName != node_filter)
    {
        return vy::cook::MegapackMeshError::Success;
    }

    std::string materialName;

    if (packed_part.MaterialIndex < file.Materials.size() &&
        !ReadStringTableEntry(file.StringTable, file.Materials[packed_part.MaterialIndex].NameOffset, materialName))
    {
        return vy::cook::MegapackMeshError::InvalidLayout;
    }

    if ((static_cast<uint64_t>(packed_part.FirstVertex) + packed_part.VertexCount) > file.Header.VertexCount ||
        (static_cast<uint64_t>(packed_part.FirstCluster) + packed_part.ClusterCount) > file.Header.ClusterCount)
    {
        return vy::cook::MegapackMeshError::IndexOutOfRange;
    }

    float pivotOffsetX = 0.0f;
    float pivotOffsetY = 0.0f;
    float pivotOffsetZ = 0.0f;

    if (!node_filter.empty() && packed_part.NodeIndex < file.Nodes.size())
    {
        const PackedMeshNode& node = file.Nodes[packed_part.NodeIndex];
        pivotOffsetX = node.NodeToWorld[9];
        pivotOffsetY = node.NodeToWorld[10];
        pivotOffsetZ = node.NodeToWorld[11];
    }

    const int32_t dstVertexOffset = static_cast<int32_t>(out_mesh.Vertices.size());
    const int32_t dstIndexOffset = static_cast<int32_t>(out_mesh.Indices.size());

    out_mesh.Vertices.reserve(out_mesh.Vertices.size() + static_cast<size_t>(packed_part.VertexCount));

    for (uint32_t v = 0u; v < packed_part.VertexCount; ++v)
    {
        const PackedMeshVertex& src = file.Vertices[packed_part.FirstVertex + v];
        vy::cook::CanonicalVertex dst{};
        dst.Position = math::Float3
        {
            (src.Position[0] - pivotOffsetX) * unit_scale_meters,
            (src.Position[1] - pivotOffsetY) * unit_scale_meters,
            (src.Position[2] - pivotOffsetZ) * unit_scale_meters,
        };
        dst.Normal = math::Float3{ src.Normal[0], src.Normal[1], src.Normal[2] };
        const float tangentW = (src.Tangent[3] == 0.0f) ? 0.0f : -src.Tangent[3];
        dst.Tangent = math::Float4{ src.Tangent[0], src.Tangent[1], src.Tangent[2], tangentW };
        dst.Uv0 = math::Float2{ src.TexCoord[0], 1.0f - src.TexCoord[1] };
        out_mesh.Vertices.push_back(dst);
    }

    for (uint32_t c = 0u; c < packed_part.ClusterCount; ++c)
    {
        const PackedMeshCluster& cluster = file.Clusters[packed_part.FirstCluster + c];

        if (cluster.RefinedGroup != k_PackedMeshNoRefinedGroup)
        {
            continue;
        }

        const vy::cook::MegapackMeshError triErr =
            AppendClusterTriangles(file, packed_part, cluster, dstVertexOffset, out_mesh.Indices);

        if (triErr != vy::cook::MegapackMeshError::Success)
        {
            return triErr;
        }
    }

    const int32_t partIndexCount = static_cast<int32_t>(out_mesh.Indices.size()) - dstIndexOffset;

    if (partIndexCount <= 0)
    {
        out_mesh.Vertices.resize(static_cast<size_t>(dstVertexOffset));
        return vy::cook::MegapackMeshError::Success;
    }

    const std::span<const vy::cook::CanonicalVertex> partVerts
    {
        out_mesh.Vertices.data() + dstVertexOffset,
        static_cast<size_t>(packed_part.VertexCount),
    };

    vy::cook::CanonicalMeshPart part{};
    part.NodeName = std::move(nodeName);
    part.MaterialSlotName = std::move(materialName);
    part.MaterialSlotIndex = static_cast<int32_t>(packed_part.MaterialIndex);
    part.VertexOffset = dstVertexOffset;
    part.VertexCount = static_cast<int32_t>(packed_part.VertexCount);
    part.IndexOffset = dstIndexOffset;
    part.IndexCount = partIndexCount;
    part.Bounds = vy::cook::ComputeCanonicalBounds(partVerts);
    out_mesh.Parts.push_back(std::move(part));
    return vy::cook::MegapackMeshError::Success;
}
} // namespace
