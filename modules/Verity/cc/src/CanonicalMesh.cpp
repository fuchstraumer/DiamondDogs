#include "verity/cook/CanonicalMesh.hpp"
#include "math/Batch.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "reflect/FiniteCheck.hpp"
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace
{
constexpr std::array<std::byte, 4> k_DdmcMagic
{
    static_cast<std::byte>('D'),
    static_cast<std::byte>('D'),
    static_cast<std::byte>('M'),
    static_cast<std::byte>('C'),
};
constexpr size_t k_DdmcHeaderBytes = 64;
constexpr size_t k_DdmcVertexBytes = 48;
constexpr size_t k_DdmcPartFixedBytes = 68;
constexpr int32_t k_MaxParts = 65536;
constexpr int32_t k_MaxVertices = 16 * 1024 * 1024;
constexpr int32_t k_MaxIndices = 64 * 1024 * 1024;
constexpr int32_t k_MaxNameBytes = 4096;

struct TangentSoaBuffers
{
    std::vector<uint8_t> KeepExisting;
    std::vector<float> Nx;
    std::vector<float> Ny;
    std::vector<float> Nz;
    std::vector<float> Tx;
    std::vector<float> Ty;
    std::vector<float> Tz;
    std::vector<float> Bx;
    std::vector<float> By;
    std::vector<float> Bz;
    std::vector<float> ExistingSign;
};

void AppendU32(std::vector<std::byte>& out, uint32_t value);
void AppendFloat(std::vector<std::byte>& out, float value);
void AppendFloat3(std::vector<std::byte>& out, const math::Float3& value);
void AppendBounds(std::vector<std::byte>& out, const vy::cook::CanonicalBounds& bounds);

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
[[nodiscard]] bool HasValidTangent(const vy::cook::CanonicalVertex& vertex) noexcept;
void AccumulateTriangleTangents(std::span<const vy::cook::CanonicalVertex> vertices,
                                std::span<const uint32_t> indices,
                                TangentSoaBuffers& soa) noexcept;
void OrthonormalizeTangentsSimd(const TangentSoaBuffers& soa,
                                int32_t padded_count,
                                std::span<vy::cook::CanonicalVertex> vertices);
} // namespace

namespace vy::cook
{
std::string_view ToString(CanonicalMeshError error) noexcept
{
    switch (error)
    {
    case CanonicalMeshError::Invalid:
        return "Invalid";
    case CanonicalMeshError::Success:
        return "Success";
    case CanonicalMeshError::Truncated:
        return "Truncated";
    case CanonicalMeshError::InvalidMagic:
        return "InvalidMagic";
    case CanonicalMeshError::UnsupportedVersion:
        return "UnsupportedVersion";
    case CanonicalMeshError::InvalidCounts:
        return "InvalidCounts";
    case CanonicalMeshError::NonFiniteVertex:
        return "NonFiniteVertex";
    case CanonicalMeshError::IndexOutOfRange:
        return "IndexOutOfRange";
    case CanonicalMeshError::EmptyMesh:
        return "EmptyMesh";
    }

    return "Unknown";
}

CanonicalBounds ComputeCanonicalBounds(std::span<const CanonicalVertex> vertices) noexcept
{
    CanonicalBounds bounds{};

    if (vertices.empty())
    {
        return bounds;
    }

    const math::Vector first = math::ToVector(vertices[0].Position);
    math::Vector minVec = first;
    math::Vector maxVec = first;

    for (size_t i = 1u; i < vertices.size(); ++i)
    {
        const math::Vector pos = math::ToVector(vertices[i].Position);
        minVec = minVec.Min(pos);
        maxVec = maxVec.Max(pos);
    }

    const math::Vector center = (minVec + maxVec) * 0.5f;
    float maxDistSq = 0.0f;

    for (const CanonicalVertex& vertex : vertices)
    {
        const math::Vector delta = math::ToVector(vertex.Position) - center;
        const float distSq = delta.LengthSq<3>();
        maxDistSq = std::max(maxDistSq, distSq);
    }

    bounds.Min = math::FromVector(minVec);
    bounds.Max = math::FromVector(maxVec);
    bounds.SphereCenter = math::FromVector(center);
    bounds.SphereRadius = std::sqrt(maxDistSq);
    return bounds;
}

CanonicalMeshError ValidateCanonicalMesh(const CanonicalMesh& mesh) noexcept
{
    if (mesh.Vertices.empty() || mesh.Indices.empty() || mesh.Parts.empty())
    {
        return CanonicalMeshError::EmptyMesh;
    }

    if (std::ssize(mesh.Parts) > k_MaxParts ||
        std::ssize(mesh.Vertices) > k_MaxVertices ||
        std::ssize(mesh.Indices) > k_MaxIndices ||
        (mesh.Indices.size() % 3u) != 0u)
    {
        return CanonicalMeshError::InvalidCounts;
    }

    if (!foundation::reflect::AllFinite(mesh.Bounds) || mesh.Bounds.SphereRadius < 0.0f)
    {
        return CanonicalMeshError::NonFiniteVertex;
    }

    for (const CanonicalVertex& vertex : mesh.Vertices)
    {
        if (!foundation::reflect::AllFinite(vertex))
        {
            return CanonicalMeshError::NonFiniteVertex;
        }
    }

    const uint32_t totalVertices = static_cast<uint32_t>(mesh.Vertices.size());

    for (const uint32_t index : mesh.Indices)
    {
        if (index >= totalVertices)
        {
            return CanonicalMeshError::IndexOutOfRange;
        }
    }

    const int32_t vertexCount = static_cast<int32_t>(mesh.Vertices.size());
    const int32_t indexCount = static_cast<int32_t>(mesh.Indices.size());

    for (const CanonicalMeshPart& part : mesh.Parts)
    {
        if (!foundation::reflect::AllFinite(part.Bounds) || part.Bounds.SphereRadius < 0.0f)
        {
            return CanonicalMeshError::NonFiniteVertex;
        }

        if (part.MaterialSlotIndex < 0 ||
            part.VertexOffset < 0 ||
            part.VertexCount <= 0 ||
            part.IndexOffset < 0 ||
            part.IndexCount <= 0 ||
            (part.IndexCount % 3) != 0 ||
            part.VertexCount > (vertexCount - part.VertexOffset) ||
            part.IndexCount > (indexCount - part.IndexOffset))
        {
            return CanonicalMeshError::InvalidCounts;
        }

        const uint32_t firstVertex = static_cast<uint32_t>(part.VertexOffset);
        const uint32_t partVertexCount = static_cast<uint32_t>(part.VertexCount);
        const std::span<const uint32_t> partIndices =
            std::span{ mesh.Indices }.subspan(static_cast<size_t>(part.IndexOffset),
                                              static_cast<size_t>(part.IndexCount));

        for (const uint32_t index : partIndices)
        {
            // unsigned underflow catches indices below firstVertex too
            if ((index - firstVertex) >= partVertexCount)
            {
                return CanonicalMeshError::IndexOutOfRange;
            }
        }
    }

    return CanonicalMeshError::Success;
}

std::vector<std::byte> WriteCanonicalMesh(const CanonicalMesh& mesh)
{
    if (ValidateCanonicalMesh(mesh) != CanonicalMeshError::Success)
    {
        return {};
    }

    size_t partsBytes = 0u;

    for (const CanonicalMeshPart& part : mesh.Parts)
    {
        partsBytes += k_DdmcPartFixedBytes + part.NodeName.size() + part.MaterialSlotName.size();
    }

    const size_t verticesBytes = mesh.Vertices.size() * k_DdmcVertexBytes;
    const size_t indicesBytes = mesh.Indices.size() * sizeof(uint32_t);
    std::vector<std::byte> out;
    out.reserve(k_DdmcHeaderBytes + partsBytes + verticesBytes + indicesBytes);

    out.insert(out.end(), k_DdmcMagic.begin(), k_DdmcMagic.end());
    AppendU32(out, k_CanonicalMeshVersion);
    AppendU32(out, static_cast<uint32_t>(mesh.Parts.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.Vertices.size()));
    AppendU32(out, static_cast<uint32_t>(mesh.Indices.size()));
    AppendU32(out, 0u);
    AppendBounds(out, mesh.Bounds);

    for (const CanonicalMeshPart& part : mesh.Parts)
    {
        AppendU32(out, static_cast<uint32_t>(part.MaterialSlotIndex));
        AppendU32(out, static_cast<uint32_t>(part.VertexOffset));
        AppendU32(out, static_cast<uint32_t>(part.VertexCount));
        AppendU32(out, static_cast<uint32_t>(part.IndexOffset));
        AppendU32(out, static_cast<uint32_t>(part.IndexCount));
        AppendBounds(out, part.Bounds);

        AppendU32(out, static_cast<uint32_t>(part.NodeName.size()));
        const auto* nodeBytes = reinterpret_cast<const std::byte*>(part.NodeName.data());
        out.insert(out.end(), nodeBytes, nodeBytes + part.NodeName.size());

        AppendU32(out, static_cast<uint32_t>(part.MaterialSlotName.size()));
        const auto* slotBytes = reinterpret_cast<const std::byte*>(part.MaterialSlotName.data());
        out.insert(out.end(), slotBytes, slotBytes + part.MaterialSlotName.size());
    }

    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(CanonicalVertex) == k_DdmcVertexBytes);
    static_assert(std::is_trivially_copyable_v<CanonicalVertex>);

    const size_t vertStart = out.size();
    out.resize(vertStart + verticesBytes);
    std::memcpy(out.data() + vertStart, mesh.Vertices.data(), verticesBytes);

    const size_t idxStart = out.size();
    out.resize(idxStart + indicesBytes);
    std::memcpy(out.data() + idxStart, mesh.Indices.data(), indicesBytes);

    return out;
}

std::expected<CanonicalMesh, CanonicalMeshError> ReadCanonicalMesh(std::span<const std::byte> bytes)
{
    if (bytes.size() < k_DdmcHeaderBytes)
    {
        return std::unexpected(CanonicalMeshError::Truncated);
    }

    for (size_t i = 0u; i < k_DdmcMagic.size(); ++i)
    {
        if (bytes[i] != k_DdmcMagic[i])
        {
            return std::unexpected(CanonicalMeshError::InvalidMagic);
        }
    }

    size_t cursor = 4u;
    uint32_t version = 0u;
    uint32_t partCount = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    uint32_t reserved = 0u;
    CanonicalMesh mesh{};

    if (!ReadU32(bytes, cursor, version) ||
        !ReadU32(bytes, cursor, partCount) ||
        !ReadU32(bytes, cursor, vertexCount) ||
        !ReadU32(bytes, cursor, indexCount) ||
        !ReadU32(bytes, cursor, reserved) ||
        !ReadBounds(bytes, cursor, mesh.Bounds))
    {
        return std::unexpected(CanonicalMeshError::Truncated);
    }

    if (version != k_CanonicalMeshVersion)
    {
        return std::unexpected(CanonicalMeshError::UnsupportedVersion);
    }

    if (reserved != 0u ||
        partCount == 0u ||
        vertexCount == 0u ||
        indexCount == 0u ||
        partCount > static_cast<uint32_t>(k_MaxParts) ||
        vertexCount > static_cast<uint32_t>(k_MaxVertices) ||
        indexCount > static_cast<uint32_t>(k_MaxIndices) ||
        (indexCount % 3u) != 0u)
    {
        return std::unexpected(CanonicalMeshError::InvalidCounts);
    }

    mesh.Parts.resize(partCount);

    for (uint32_t i = 0u; i < partCount; ++i)
    {
        CanonicalMeshPart& part = mesh.Parts[i];
        uint32_t slotIndex = 0u;
        uint32_t vertOffset = 0u;
        uint32_t vertCount = 0u;
        uint32_t idxOffset = 0u;
        uint32_t idxCount = 0u;

        if (!ReadU32(bytes, cursor, slotIndex) ||
            !ReadU32(bytes, cursor, vertOffset) ||
            !ReadU32(bytes, cursor, vertCount) ||
            !ReadU32(bytes, cursor, idxOffset) ||
            !ReadU32(bytes, cursor, idxCount) ||
            !ReadBounds(bytes, cursor, part.Bounds) ||
            !ReadString(bytes, cursor, part.NodeName) ||
            !ReadString(bytes, cursor, part.MaterialSlotName))
        {
            return std::unexpected(CanonicalMeshError::Truncated);
        }

        part.MaterialSlotIndex = static_cast<int32_t>(slotIndex);
        part.VertexOffset = static_cast<int32_t>(vertOffset);
        part.VertexCount = static_cast<int32_t>(vertCount);
        part.IndexOffset = static_cast<int32_t>(idxOffset);
        part.IndexCount = static_cast<int32_t>(idxCount);
    }

    const size_t remainingNeeded =
        (static_cast<size_t>(vertexCount) * k_DdmcVertexBytes) +
        (static_cast<size_t>(indexCount) * sizeof(uint32_t));

    if ((bytes.size() - cursor) != remainingNeeded)
    {
        return std::unexpected(CanonicalMeshError::Truncated);
    }

    static_assert(std::endian::native == std::endian::little);
    static_assert(sizeof(CanonicalVertex) == k_DdmcVertexBytes);
    static_assert(std::is_trivially_copyable_v<CanonicalVertex>);

    const size_t verticesBytes = static_cast<size_t>(vertexCount) * k_DdmcVertexBytes;
    const size_t indicesBytes = static_cast<size_t>(indexCount) * sizeof(uint32_t);
    mesh.Vertices.resize(vertexCount);
    std::memcpy(mesh.Vertices.data(), bytes.data() + cursor, verticesBytes);
    cursor += verticesBytes;

    mesh.Indices.resize(indexCount);
    std::memcpy(mesh.Indices.data(), bytes.data() + cursor, indicesBytes);

    const CanonicalMeshError validationError = ValidateCanonicalMesh(mesh);

    if (validationError != CanonicalMeshError::Success)
    {
        return std::unexpected(validationError);
    }

    return mesh;
}

void ComputeMissingTangentsSimd(std::span<CanonicalVertex> vertices,
                                std::span<const uint32_t> indices)
{
    const int32_t vertexCount = static_cast<int32_t>(vertices.size());

    if (vertexCount == 0)
    {
        return;
    }

    constexpr int32_t k_Lanes = math::k_FloatLanes;
    const int32_t paddedCount = ((vertexCount + k_Lanes - 1) / k_Lanes) * k_Lanes;
    const size_t paddedSize = static_cast<size_t>(paddedCount);

    TangentSoaBuffers soa{};
    soa.KeepExisting.assign(paddedSize, 0u);
    soa.Nx.assign(paddedSize, 0.0f);
    soa.Ny.assign(paddedSize, 1.0f);
    soa.Nz.assign(paddedSize, 0.0f);
    soa.Tx.assign(paddedSize, 0.0f);
    soa.Ty.assign(paddedSize, 0.0f);
    soa.Tz.assign(paddedSize, 0.0f);
    soa.Bx.assign(paddedSize, 0.0f);
    soa.By.assign(paddedSize, 0.0f);
    soa.Bz.assign(paddedSize, 0.0f);
    soa.ExistingSign.assign(paddedSize, 1.0f);

    int32_t missingCount = 0;

    for (int32_t i = 0; i < vertexCount; ++i)
    {
        const size_t idx = static_cast<size_t>(i);
        const CanonicalVertex& v = vertices[idx];
        soa.Nx[idx] = v.Normal.x;
        soa.Ny[idx] = v.Normal.y;
        soa.Nz[idx] = v.Normal.z;

        if (HasValidTangent(v))
        {
            soa.KeepExisting[idx] = 1u;
            soa.Tx[idx] = v.Tangent.x;
            soa.Ty[idx] = v.Tangent.y;
            soa.Tz[idx] = v.Tangent.z;
            soa.ExistingSign[idx] = (v.Tangent.w < 0.0f) ? -1.0f : 1.0f;
        }
        else
        {
            ++missingCount;
        }
    }

    if (missingCount > 0)
    {
        AccumulateTriangleTangents(vertices, indices, soa);
    }

    OrthonormalizeTangentsSimd(soa, paddedCount, vertices);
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

bool HasValidTangent(const vy::cook::CanonicalVertex& vertex) noexcept
{
    if (std::fabs(vertex.Tangent.w) < 0.5f)
    {
        return false;
    }

    const math::Vector t = math::ToVector(math::Float3{ vertex.Tangent.x, vertex.Tangent.y, vertex.Tangent.z });
    return t.LengthSq<3>() > 1.0e-6f;
}

void AccumulateTriangleTangents(std::span<const vy::cook::CanonicalVertex> vertices,
                                std::span<const uint32_t> indices,
                                TangentSoaBuffers& soa) noexcept
{
    const uint32_t vertexCount = static_cast<uint32_t>(vertices.size());
    const int32_t indexCount = static_cast<int32_t>(indices.size());

    for (int32_t tri = 0; (tri + 2) < indexCount; tri += 3)
    {
        const uint32_t i0 = indices[static_cast<size_t>(tri)];
        const uint32_t i1 = indices[static_cast<size_t>(tri) + 1u];
        const uint32_t i2 = indices[static_cast<size_t>(tri) + 2u];

        if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount)
        {
            continue;
        }

        if (soa.KeepExisting[i0] != 0u && soa.KeepExisting[i1] != 0u && soa.KeepExisting[i2] != 0u)
        {
            continue;
        }

        const vy::cook::CanonicalVertex& v0 = vertices[i0];
        const vy::cook::CanonicalVertex& v1 = vertices[i1];
        const vy::cook::CanonicalVertex& v2 = vertices[i2];

        const math::Vector p0 = math::ToVector(v0.Position);
        const math::Vector edge1 = math::ToVector(v1.Position) - p0;
        const math::Vector edge2 = math::ToVector(v2.Position) - p0;

        const float du1 = v1.Uv0.x - v0.Uv0.x;
        const float dv1 = v1.Uv0.y - v0.Uv0.y;
        const float du2 = v2.Uv0.x - v0.Uv0.x;
        const float dv2 = v2.Uv0.y - v0.Uv0.y;
        const float det = (du1 * dv2) - (du2 * dv1);

        if (std::fabs(det) <= 1.0e-12f)
        {
            continue;
        }

        const float invDet = 1.0f / det;
        const math::Float3 ft = math::FromVector(((edge1 * dv2) - (edge2 * dv1)) * invDet);
        const math::Float3 fb = math::FromVector(((edge2 * du1) - (edge1 * du2)) * invDet);

        const std::array<uint32_t, 3> triVerts{ i0, i1, i2 };

        for (const uint32_t vi : triVerts)
        {
            if (soa.KeepExisting[vi] == 0u)
            {
                soa.Tx[vi] += ft.x;
                soa.Ty[vi] += ft.y;
                soa.Tz[vi] += ft.z;
                soa.Bx[vi] += fb.x;
                soa.By[vi] += fb.y;
                soa.Bz[vi] += fb.z;
            }
        }
    }
}

void OrthonormalizeTangentsSimd(const TangentSoaBuffers& soa,
                                int32_t padded_count,
                                std::span<vy::cook::CanonicalVertex> vertices)
{
    constexpr int32_t k_Lanes = math::k_FloatLanes;
    using FloatBatch = math::Batch<float, k_Lanes>;
    using MaskBatch = math::BatchMask<k_Lanes>;

    const FloatBatch eps = FloatBatch::Replicate(1.0e-12f);
    const FloatBatch zero = FloatBatch::Zero();
    const FloatBatch one = FloatBatch::Replicate(1.0f);
    const FloatBatch negOne = FloatBatch::Replicate(-1.0f);
    const FloatBatch upThreshold = FloatBatch::Replicate(0.9f);

    const size_t paddedSize = static_cast<size_t>(padded_count);
    std::vector<float> outTx(paddedSize, 1.0f);
    std::vector<float> outTy(paddedSize, 0.0f);
    std::vector<float> outTz(paddedSize, 0.0f);
    std::vector<float> outTw(paddedSize, 1.0f);

    for (int32_t base = 0; base < padded_count; base += k_Lanes)
    {
        const size_t off = static_cast<size_t>(base);
        const FloatBatch vNx = FloatBatch::Load(soa.Nx.data() + off);
        const FloatBatch vNy = FloatBatch::Load(soa.Ny.data() + off);
        const FloatBatch vNz = FloatBatch::Load(soa.Nz.data() + off);
        const FloatBatch vTx = FloatBatch::Load(soa.Tx.data() + off);
        const FloatBatch vTy = FloatBatch::Load(soa.Ty.data() + off);
        const FloatBatch vTz = FloatBatch::Load(soa.Tz.data() + off);
        const FloatBatch vBx = FloatBatch::Load(soa.Bx.data() + off);
        const FloatBatch vBy = FloatBatch::Load(soa.By.data() + off);
        const FloatBatch vBz = FloatBatch::Load(soa.Bz.data() + off);

        const FloatBatch nLenSq = vNx.MultiplyAdd(vNx, vNy.MultiplyAdd(vNy, vNz * vNz));
        const MaskBatch nValid = nLenSq.CompareGreater(eps);
        const FloatBatch nInvLen = one / nLenSq.Max(eps).Sqrt();
        const FloatBatch uNx = math::Select(nValid, zero, vNx * nInvLen);
        const FloatBatch uNy = math::Select(nValid, one, vNy * nInvLen);
        const FloatBatch uNz = math::Select(nValid, zero, vNz * nInvLen);

        const FloatBatch nDotT = uNx.MultiplyAdd(vTx, uNy.MultiplyAdd(vTy, uNz * vTz));
        const FloatBatch oTx = vTx - (uNx * nDotT);
        const FloatBatch oTy = vTy - (uNy * nDotT);
        const FloatBatch oTz = vTz - (uNz * nDotT);
        const FloatBatch oLenSq = oTx.MultiplyAdd(oTx, oTy.MultiplyAdd(oTy, oTz * oTz));
        const MaskBatch tValid = oLenSq.CompareGreater(eps);
        const FloatBatch tInvLen = one / oLenSq.Max(eps).Sqrt();
        const FloatBatch normTx = oTx * tInvLen;
        const FloatBatch normTy = oTy * tInvLen;
        const FloatBatch normTz = oTz * tInvLen;

        const MaskBatch nearY = uNy.Abs().CompareGreater(upThreshold);
        const FloatBatch ax = math::Select(nearY, zero, one);
        const FloatBatch ay = math::Select(nearY, one, zero);
        const FloatBatch fTx = ay * uNz;
        const FloatBatch fTy = -(ax * uNz);
        const FloatBatch fTz = (ax * uNy) - (ay * uNx);
        const FloatBatch fLenSq = fTx.MultiplyAdd(fTx, fTy.MultiplyAdd(fTy, fTz * fTz));
        const FloatBatch fInvLen = one / fLenSq.Max(eps).Sqrt();

        const FloatBatch finalTx = math::Select(tValid, fTx * fInvLen, normTx);
        const FloatBatch finalTy = math::Select(tValid, fTy * fInvLen, normTy);
        const FloatBatch finalTz = math::Select(tValid, fTz * fInvLen, normTz);

        const FloatBatch crossX = (uNy * finalTz) - (uNz * finalTy);
        const FloatBatch crossY = (uNz * finalTx) - (uNx * finalTz);
        const FloatBatch crossZ = (uNx * finalTy) - (uNy * finalTx);
        const FloatBatch handedDot = crossX.MultiplyAdd(vBx, crossY.MultiplyAdd(vBy, crossZ * vBz));
        const MaskBatch negHanded = handedDot.CompareLess(zero);
        const FloatBatch computedW = math::Select(tValid, one, math::Select(negHanded, one, negOne));

        const MaskBatch keepMask = MaskBatch::LoadBytes(soa.KeepExisting.data() + off);
        const FloatBatch keptW = FloatBatch::Load(soa.ExistingSign.data() + off);
        const FloatBatch finalW = math::Select(keepMask, computedW, keptW);

        finalTx.Store(outTx.data() + off);
        finalTy.Store(outTy.data() + off);
        finalTz.Store(outTz.data() + off);
        finalW.Store(outTw.data() + off);
    }

    for (size_t idx = 0u; idx < vertices.size(); ++idx)
    {
        vertices[idx].Tangent = math::Float4{ outTx[idx], outTy[idx], outTz[idx], outTw[idx] };
    }
}
} // namespace
