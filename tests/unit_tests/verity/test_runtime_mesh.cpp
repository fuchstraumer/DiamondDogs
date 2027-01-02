#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "ScratchFolder.hpp"
#include "SourceKind.hpp"
#include "SourceTable.hpp"
#include "ToolTable.hpp"
#include "assets/AssetTypes.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "content/Key.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "verity/AssetFile.hpp"
#include "verity/AssetHeader.hpp"
#include "verity/BlobStore.hpp"
#include "verity/Proposal.hpp"
#include "verity/Snapshot.hpp"
#include "verity/TypeRegistry.hpp"
#include "verity/VerityAssets.hpp"
#include "verity/VerityHost.hpp"
#include "verity/VerityIds.hpp"
#include "verity/VerityResult.hpp"
#include "verity/cook/AssetCookRules.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/MeshPackKind.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include "verity/cook/SnapshotCook.hpp"
#include <gtest/gtest.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <numbers>
#include <random>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using TriangleKey = std::tuple<uint32_t, uint32_t, uint32_t>;

[[nodiscard]] vy::cook::CookedMesh BuildSimpleGridCookedMesh(int32_t grid_size,
                                                             math::Float3 offset,
                                                             float spacing,
                                                             std::string node_name)
{
    vy::cook::CookedMesh mesh{};
    const int32_t sideVerts = grid_size + 1;
    mesh.Vertices.reserve(static_cast<size_t>(sideVerts) * static_cast<size_t>(sideVerts));

    for (int32_t y = 0; y < sideVerts; ++y)
    {
        for (int32_t x = 0; x < sideVerts; ++x)
        {
            const float px = offset.x + (static_cast<float>(x) * spacing);
            const float py = offset.y + (static_cast<float>(y) * spacing);
            const float pz = offset.z + (0.05f * std::sin(static_cast<float>(x) * 0.7f) *
                                         std::cos(static_cast<float>(y) * 0.9f));
            mesh.Vertices.push_back(vy::cook::CanonicalVertex
                                    {
                                        .Position = math::Float3{ px, py, pz },
                                        .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
                                        .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
                                        .Uv0 = math::Float2
                                        {
                                            static_cast<float>(x) / static_cast<float>(grid_size),
                                            static_cast<float>(y) / static_cast<float>(grid_size),
                                        },
                                    });
        }
    }

    for (int32_t y = 0; y < grid_size; ++y)
    {
        for (int32_t x = 0; x < grid_size; ++x)
        {
            const uint32_t i0 = static_cast<uint32_t>((y * sideVerts) + x);
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + static_cast<uint32_t>(sideVerts);
            const uint32_t i3 = i2 + 1u;
            mesh.Indices.push_back(i0);
            mesh.Indices.push_back(i1);
            mesh.Indices.push_back(i3);
            mesh.Indices.push_back(i0);
            mesh.Indices.push_back(i3);
            mesh.Indices.push_back(i2);
        }
    }

    // Recompute smooth vertex normals.
    std::vector<math::Float3> accumNormals(mesh.Vertices.size(), math::Float3{ 0.0f, 0.0f, 0.0f });

    for (size_t i = 0u; i < mesh.Indices.size(); i += 3u)
    {
        const math::Vector p0 = math::ToVector(mesh.Vertices[mesh.Indices[i]].Position);
        const math::Vector p1 = math::ToVector(mesh.Vertices[mesh.Indices[i + 1u]].Position);
        const math::Vector p2 = math::ToVector(mesh.Vertices[mesh.Indices[i + 2u]].Position);
        const math::Vector fn = (p1 - p0).Cross(p2 - p0);
        const math::Float3 fnF = math::FromVector(fn);

        for (size_t k = 0u; k < 3u; ++k)
        {
            math::Float3& acc = accumNormals[mesh.Indices[i + k]];
            acc.x += fnF.x;
            acc.y += fnF.y;
            acc.z += fnF.z;
        }
    }

    for (size_t i = 0u; i < mesh.Vertices.size(); ++i)
    {
        const math::Vector n = math::ToVector(accumNormals[i]);
        const float len = n.Length<3>();

        if (len > 1.0e-8f)
        {
            mesh.Vertices[i].Normal = math::FromVector(n * (1.0f / len));
        }

        const math::Vector nv = math::ToVector(mesh.Vertices[i].Normal);
        const math::Vector tx{ 1.0f, 0.0f, 0.0f, 0.0f };
        const math::Vector ortho = tx - (nv * tx.Dot<3>(nv));
        const float orthoLen = ortho.Length<3>();

        if (orthoLen > 1.0e-6f)
        {
            const math::Float3 td = math::FromVector(ortho * (1.0f / orthoLen));
            mesh.Vertices[i].Tangent = math::Float4{ td.x, td.y, td.z, 1.0f };
        }
    }

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);

    // Build simple meshlets (up to 64 verts / 124 tris).
    const size_t totalTris = mesh.Indices.size() / 3u;
    size_t triCursor = 0u;

    while (triCursor < totalTris)
    {
        vy::cook::CookedMeshlet ml{};
        ml.VertexOffset = static_cast<uint32_t>(mesh.MeshletVertices.size());
        ml.TriangleOffset = static_cast<uint32_t>(mesh.MeshletTriangles.size());
        std::vector<uint32_t> localVerts;

        while (triCursor < totalTris && ml.TriangleCount < 124u)
        {
            const uint32_t a = mesh.Indices[triCursor * 3u];
            const uint32_t b = mesh.Indices[(triCursor * 3u) + 1u];
            const uint32_t c = mesh.Indices[(triCursor * 3u) + 2u];
            const auto findOrCount = [&](uint32_t v, const std::vector<uint32_t>& extra) -> int32_t
            {
                for (size_t i = 0u; i < localVerts.size(); ++i)
                {
                    if (localVerts[i] == v)
                    {
                        return static_cast<int32_t>(i);
                    }
                }

                for (const uint32_t e : extra)
                {
                    if (e == v)
                    {
                        return -2;
                    }
                }

                return -1;
            };

            std::vector<uint32_t> toAdd;
            std::array<uint32_t, 3> triAbs{ a, b, c };

            for (const uint32_t v : triAbs)
            {
                if (findOrCount(v, toAdd) == -1)
                {
                    toAdd.push_back(v);
                }
            }

            if ((localVerts.size() + toAdd.size()) > 64u)
            {
                break;
            }

            for (const uint32_t v : toAdd)
            {
                localVerts.push_back(v);
                mesh.MeshletVertices.push_back(v);
            }

            for (const uint32_t v : triAbs)
            {
                const int32_t localIdx = findOrCount(v, {});
                mesh.MeshletTriangles.push_back(static_cast<uint8_t>(localIdx));
            }

            ++ml.TriangleCount;
            ++triCursor;
        }

        ml.VertexCount = static_cast<uint32_t>(localVerts.size());
        ml.SphereCenter = mesh.Bounds.SphereCenter;
        ml.SphereRadius = mesh.Bounds.SphereRadius;
        ml.ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f };
        ml.ConeCutoff = 1.0f;
        mesh.Meshlets.push_back(ml);
    }

    vy::cook::CookedMeshPart part{};
    part.NodeName = std::move(node_name);
    part.MaterialSlotName = "Default";
    part.MaterialSlotIndex = 0;
    part.VertexOffset = 0;
    part.VertexCount = static_cast<int32_t>(mesh.Vertices.size());
    part.Bounds = mesh.Bounds;
    part.Lods.push_back(vy::cook::CookedLod
                        {
                            .IndexOffset = 0,
                            .IndexCount = static_cast<int32_t>(mesh.Indices.size()),
                            .SimplificationError = 0.0f,
                            .MeshletOffset = 0,
                            .MeshletCount = static_cast<int32_t>(mesh.Meshlets.size()),
                        });
    mesh.Parts.push_back(std::move(part));
    return mesh;
}

[[nodiscard]] vy::cook::CookedMesh BuildSinglePartTriangleMesh(int32_t vertex_count,
                                                               std::string node_name)
{
    vy::cook::CookedMesh mesh{};
    mesh.Vertices.resize(static_cast<size_t>(vertex_count));

    for (int32_t i = 0; i < vertex_count; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(vertex_count);
        mesh.Vertices[static_cast<size_t>(i)] = vy::cook::CanonicalVertex
        {
            .Position = math::Float3{ t, std::sin(t * 10.0f) * 0.1f, static_cast<float>(i % 7) * 0.01f },
            .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
            .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
            .Uv0 = math::Float2{ t, std::fmod(t * 3.0f, 1.0f) },
        };
    }

    // One triangle touching the very last vertex so index range covers the full vertex count.
    const uint32_t v0 = 0u;
    const uint32_t v1 = 1u;
    const uint32_t v2 = static_cast<uint32_t>(vertex_count - 1);
    mesh.Indices = { v0, v1, v2 };
    mesh.MeshletVertices = { v0, v1, v2 };
    mesh.MeshletTriangles = { 0u, 1u, 2u };

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Meshlets.push_back(vy::cook::CookedMeshlet
                            {
                                .VertexOffset = 0u,
                                .TriangleOffset = 0u,
                                .VertexCount = 3u,
                                .TriangleCount = 1u,
                                .SphereCenter = mesh.Bounds.SphereCenter,
                                .SphereRadius = mesh.Bounds.SphereRadius,
                                .ConeApex = mesh.Bounds.SphereCenter,
                                .ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f },
                                .ConeCutoff = 1.0f,
                            });

    vy::cook::CookedMeshPart part{};
    part.NodeName = std::move(node_name);
    part.MaterialSlotName = "Slot";
    part.MaterialSlotIndex = 0;
    part.VertexOffset = 0;
    part.VertexCount = vertex_count;
    part.Bounds = mesh.Bounds;
    part.Lods.push_back(vy::cook::CookedLod
                        {
                            .IndexOffset = 0,
                            .IndexCount = 3,
                            .SimplificationError = 0.0f,
                            .MeshletOffset = 0,
                            .MeshletCount = 1,
                        });
    mesh.Parts.push_back(std::move(part));
    return mesh;
}

[[nodiscard]] double AngleDegrees(math::Float3 a, math::Float3 b) noexcept
{
    const double ax = static_cast<double>(a.x);
    const double ay = static_cast<double>(a.y);
    const double az = static_cast<double>(a.z);
    const double bx = static_cast<double>(b.x);
    const double by = static_cast<double>(b.y);
    const double bz = static_cast<double>(b.z);
    const double cx = (ay * bz) - (az * by);
    const double cy = (az * bx) - (ax * bz);
    const double cz = (ax * by) - (ay * bx);
    const double crossLen = std::sqrt((cx * cx) + (cy * cy) + (cz * cz));
    const double dot = (ax * bx) + (ay * by) + (az * bz);
    return std::atan2(crossLen, dot) * (180.0 / std::numbers::pi);
}

[[nodiscard]] uint32_t FloatBits(float value) noexcept
{
    uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(uint32_t));
    return bits;
}

[[nodiscard]] TriangleKey MakeOrderedTriangle(uint32_t a, uint32_t b, uint32_t c) noexcept
{
    if (a <= b && a <= c)
    {
        return TriangleKey{ a, b, c };
    }

    if (b <= a && b <= c)
    {
        return TriangleKey{ b, c, a };
    }

    return TriangleKey{ c, a, b };
}

[[nodiscard]] std::set<TriangleKey> CollectIndexedTriangles(const vy::cook::RuntimeMesh& mesh,
                                                            const vy::cook::RuntimePartRecord& part,
                                                            const vy::cook::RuntimeLodRecord& lod)
{
    std::set<TriangleKey> tris;
    const bool use32Bit =
        (part.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

    for (uint32_t i = 0u; i < lod.IndexCount; i += 3u)
    {
        uint32_t a = 0u;
        uint32_t b = 0u;
        uint32_t c = 0u;

        if (use32Bit)
        {
            a = mesh.Indices32[lod.FirstIndex + i];
            b = mesh.Indices32[lod.FirstIndex + i + 1u];
            c = mesh.Indices32[lod.FirstIndex + i + 2u];
        }
        else
        {
            a = mesh.Indices16[lod.FirstIndex + i];
            b = mesh.Indices16[lod.FirstIndex + i + 1u];
            c = mesh.Indices16[lod.FirstIndex + i + 2u];
        }

        tris.insert(MakeOrderedTriangle(a, b, c));
    }

    return tris;
}

[[nodiscard]] std::set<TriangleKey> CollectMeshletTriangles(const vy::cook::RuntimeMesh& mesh,
                                                            const vy::cook::RuntimePartRecord& part,
                                                            const vy::cook::RuntimeLodRecord& lod)
{
    std::set<TriangleKey> tris;
    const bool use32Bit =
        (part.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

    for (uint32_t m = 0u; m < lod.MeshletCount; ++m)
    {
        const vy::cook::RuntimeMeshletRecord& ml = mesh.Meshlets[lod.FirstMeshlet + m];

        for (uint32_t t = 0u; t < ml.TriangleCount; ++t)
        {
            uint32_t l0 = 0u;
            uint32_t l1 = 0u;
            uint32_t l2 = 0u;
            vy::cook::UnpackMeshletTriangle(mesh.MeshletTriangles[ml.FirstTriangle + t], l0, l1, l2);

            uint32_t a = 0u;
            uint32_t b = 0u;
            uint32_t c = 0u;

            if (use32Bit)
            {
                a = mesh.MeshletVertices32[ml.VertexOffset + l0];
                b = mesh.MeshletVertices32[ml.VertexOffset + l1];
                c = mesh.MeshletVertices32[ml.VertexOffset + l2];
            }
            else
            {
                a = mesh.MeshletVertices16[ml.VertexOffset + l0];
                b = mesh.MeshletVertices16[ml.VertexOffset + l1];
                c = mesh.MeshletVertices16[ml.VertexOffset + l2];
            }

            tris.insert(MakeOrderedTriangle(a, b, c));
        }
    }

    return tris;
}

void VerifyNormalTangentRoundTrip(math::Float3 normal, math::Float4 tangent)
{
    int16_t oct[2]{ 0, 0 };
    vy::cook::EncodeOctahedralNormal(normal, oct);
    const math::Float3 decodedNormal = vy::cook::DecodeOctahedralNormal(oct);
    EXPECT_LE(AngleDegrees(normal, decodedNormal), 0.01);

    const uint16_t packedTangent = vy::cook::EncodeTangentFrame(tangent, oct);
    const math::Float4 decodedTangent = vy::cook::DecodeTangentFrame(packedTangent, oct);
    const math::Float3 srcTan{ tangent.x, tangent.y, tangent.z };
    const math::Float3 dstTan{ decodedTangent.x, decodedTangent.y, decodedTangent.z };
    EXPECT_LE(AngleDegrees(srcTan, dstTan), 0.01);
    EXPECT_EQ(decodedTangent.w, (tangent.w < 0.0f) ? -1.0f : 1.0f);
}
} // namespace

// Check 1: Every decoded position is within half a Step of the source on each axis.
TEST(RuntimeMeshTest, QuantizedPositionsWithinHalfStep)
{
    const vy::cook::CookedMesh cooked = BuildSinglePartTriangleMesh(128, "Grid");
    const vy::cook::RuntimeMeshPackOptions options
    {
        .DrawPath = vy::cook::MeshDrawPath::Both,
        .MaxPositionStep = vy::cook::k_DefaultMaxPositionStep,
        .StepOverride = 0.0f,
    };

    const auto packed = vy::cook::PackRuntimeMesh(cooked, options);
    ASSERT_TRUE(packed.has_value());

    const auto parsed = vy::cook::ReadRuntimeMesh(packed->Bytes);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_EQ(parsed->Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout), 0u);
    ASSERT_GT(parsed->Header.Step, 0.0f);

    const float halfStep = parsed->Header.Step * 0.5f;

    for (size_t i = 0u; i < cooked.Vertices.size(); ++i)
    {
        const math::Float3 decoded = vy::cook::DecodeRuntimePosition(*parsed, static_cast<int32_t>(i));
        EXPECT_LE(std::abs(decoded.x - cooked.Vertices[i].Position.x), halfStep + 1.0e-7f);
        EXPECT_LE(std::abs(decoded.y - cooked.Vertices[i].Position.y), halfStep + 1.0e-7f);
        EXPECT_LE(std::abs(decoded.z - cooked.Vertices[i].Position.z), halfStep + 1.0e-7f);
    }
}

// Check 2 (Planted fault): Per-part boxes crack shared border vertices; mesh-wide snapped Origin/Step is bit-identical.
TEST(RuntimeMeshTest, SharedBorderVerticesBitIdenticalAcrossParts)
{
    const math::Float3 sharedA{ 1.00013f, 0.0f, 0.0f };
    const math::Float3 sharedB{ 1.00013f, 1.0f, 0.0f };

    vy::cook::CookedMesh mesh{};
    mesh.Vertices =
    {
        { math::Float3{ 0.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.0f, 0.0f } },
        { sharedA, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 1.0f, 0.0f } },
        { sharedB, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 1.0f, 1.0f } },
        { math::Float3{ 1.83f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.5f, 0.0f } },
        { sharedA, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.0f, 0.0f } },
        { math::Float3{ 2.3719f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 1.0f, 0.0f } },
        { sharedB, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.0f, 1.0f } },
        { math::Float3{ 0.29f, 1.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.2f, 1.0f } },
    };
    mesh.Indices = { 0u, 1u, 2u, 1u, 3u, 2u, 4u, 5u, 6u, 4u, 6u, 7u };
    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);

    vy::cook::CookedMeshPart partA{};
    partA.NodeName = "PartA";
    partA.MaterialSlotName = "MatA";
    partA.VertexOffset = 0;
    partA.VertexCount = 4;
    partA.Bounds = vy::cook::ComputeCanonicalBounds(std::span{ mesh.Vertices.data(), 4u });
    partA.Lods.push_back(vy::cook::CookedLod{ .IndexOffset = 0, .IndexCount = 6 });

    vy::cook::CookedMeshPart partB{};
    partB.NodeName = "PartB";
    partB.MaterialSlotName = "MatB";
    partB.VertexOffset = 4;
    partB.VertexCount = 4;
    partB.Bounds = vy::cook::ComputeCanonicalBounds(std::span{ mesh.Vertices.data() + 4u, 4u });
    partB.Lods.push_back(vy::cook::CookedLod{ .IndexOffset = 6, .IndexCount = 6 });

    mesh.Parts = { partA, partB };

    // Planted fault: naive per-part (min, extent / 65534) boxes produce different decoded floats for sharedA.
    const float stepA = (partA.Bounds.Max.x - partA.Bounds.Min.x) / static_cast<float>(vy::cook::k_MaxQuantizedPositionSteps);
    const float stepB = (partB.Bounds.Max.x - partB.Bounds.Min.x) / static_cast<float>(vy::cook::k_MaxQuantizedPositionSteps);
    const float qA = static_cast<float>(std::llround((static_cast<double>(sharedA.x) - partA.Bounds.Min.x) / stepA));
    const float qB = static_cast<float>(std::llround((static_cast<double>(sharedA.x) - partB.Bounds.Min.x) / stepB));
    const float perPartDecodedA = partA.Bounds.Min.x + (qA * stepA);
    const float perPartDecodedB = partB.Bounds.Min.x + (qB * stepB);
    EXPECT_NE(FloatBits(perPartDecodedA), FloatBits(perPartDecodedB));

    // DDMR mesh-wide snapped Origin/Step must decode shared border vertices bit-identically.
    const auto packed = vy::cook::PackRuntimeMesh(
        mesh,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Indexed });
    ASSERT_TRUE(packed.has_value());
    const auto parsed = vy::cook::ReadRuntimeMesh(packed->Bytes);
    ASSERT_TRUE(parsed.has_value());

    const math::Float3 decA1 = vy::cook::DecodeRuntimePosition(*parsed, 1);
    const math::Float3 decB1 = vy::cook::DecodeRuntimePosition(*parsed, 4);
    EXPECT_EQ(FloatBits(decA1.x), FloatBits(decB1.x));
    EXPECT_EQ(FloatBits(decA1.y), FloatBits(decB1.y));
    EXPECT_EQ(FloatBits(decA1.z), FloatBits(decB1.z));

    const math::Float3 decA2 = vy::cook::DecodeRuntimePosition(*parsed, 2);
    const math::Float3 decB2 = vy::cook::DecodeRuntimePosition(*parsed, 6);
    EXPECT_EQ(FloatBits(decA2.x), FloatBits(decB2.x));
    EXPECT_EQ(FloatBits(decA2.y), FloatBits(decB2.y));
    EXPECT_EQ(FloatBits(decA2.z), FloatBits(decB2.z));
}

// Check 3: 65,536 vertices -> 16-bit; 65,537 vertices -> 32-bit + warning diagnostic naming the part.
TEST(RuntimeMeshTest, IndexWidthBoundary65536Vs65537)
{
    const vy::cook::CookedMesh mesh16 = BuildSinglePartTriangleMesh(65536, "Part16Bit");
    const auto packed16 = vy::cook::PackRuntimeMesh(
        mesh16,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_TRUE(packed16.has_value());
    EXPECT_TRUE(packed16->Warnings.empty());

    const auto parsed16 = vy::cook::ReadRuntimeMesh(packed16->Bytes);
    ASSERT_TRUE(parsed16.has_value());
    EXPECT_EQ(parsed16->Parts[0].Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit), 0u);
    EXPECT_EQ(parsed16->Indices16.size(), 3u);
    EXPECT_TRUE(parsed16->Indices32.empty());
    EXPECT_EQ(parsed16->MeshletVertices16.size(), 3u);
    EXPECT_TRUE(parsed16->MeshletVertices32.empty());
    EXPECT_EQ(parsed16->Indices16[0], 0u);
    EXPECT_EQ(parsed16->Indices16[1], 1u);
    EXPECT_EQ(parsed16->Indices16[2], 65535u);

    const vy::cook::CookedMesh mesh32 = BuildSinglePartTriangleMesh(65537, "HugeWallPart");
    const auto packed32 = vy::cook::PackRuntimeMesh(
        mesh32,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_TRUE(packed32.has_value());
    ASSERT_EQ(packed32->Warnings.size(), 1u);
    EXPECT_NE(packed32->Warnings[0].find("HugeWallPart"), std::string::npos);

    const auto parsed32 = vy::cook::ReadRuntimeMesh(packed32->Bytes);
    ASSERT_TRUE(parsed32.has_value());
    EXPECT_NE(parsed32->Parts[0].Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit), 0u);
    EXPECT_TRUE(parsed32->Indices16.empty());
    EXPECT_EQ(parsed32->Indices32.size(), 3u);
    EXPECT_TRUE(parsed32->MeshletVertices16.empty());
    EXPECT_EQ(parsed32->MeshletVertices32.size(), 3u);
    EXPECT_EQ(parsed32->Indices32[0], 0u);
    EXPECT_EQ(parsed32->Indices32[1], 1u);
    EXPECT_EQ(parsed32->Indices32[2], 65536u);
}

// Check 4: DrawPath section trimming and identical triangle sets across Meshlets and Indexed on Both.
TEST(RuntimeMeshTest, DrawPathSectionsAndTriangleParity)
{
    const vy::cook::CookedMesh cooked = BuildSimpleGridCookedMesh(14, math::Float3{ 0.0f, 0.0f, 0.0f }, 0.1f, "Grid");

    const auto meshletsOnly = vy::cook::PackRuntimeMesh(
        cooked,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Meshlets });
    ASSERT_TRUE(meshletsOnly.has_value());
    const auto parsedMeshlets = vy::cook::ReadRuntimeMesh(meshletsOnly->Bytes);
    ASSERT_TRUE(parsedMeshlets.has_value());
    EXPECT_EQ(parsedMeshlets->Sections[vy::cook::runtime_section::k_Indices16].ByteSize, 0u);
    EXPECT_EQ(parsedMeshlets->Sections[vy::cook::runtime_section::k_Indices16].Count, 0u);
    EXPECT_EQ(parsedMeshlets->Sections[vy::cook::runtime_section::k_Indices32].ByteSize, 0u);
    EXPECT_EQ(parsedMeshlets->Sections[vy::cook::runtime_section::k_Indices32].Count, 0u);
    EXPECT_GT(parsedMeshlets->Sections[vy::cook::runtime_section::k_Meshlets].Count, 0u);

    const auto indexedOnly = vy::cook::PackRuntimeMesh(
        cooked,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Indexed });
    ASSERT_TRUE(indexedOnly.has_value());
    const auto parsedIndexed = vy::cook::ReadRuntimeMesh(indexedOnly->Bytes);
    ASSERT_TRUE(parsedIndexed.has_value());
    EXPECT_EQ(parsedIndexed->Sections[vy::cook::runtime_section::k_Meshlets].ByteSize, 0u);
    EXPECT_EQ(parsedIndexed->Sections[vy::cook::runtime_section::k_MeshletVertices16].ByteSize, 0u);
    EXPECT_EQ(parsedIndexed->Sections[vy::cook::runtime_section::k_MeshletVertices32].ByteSize, 0u);
    EXPECT_EQ(parsedIndexed->Sections[vy::cook::runtime_section::k_MeshletTriangles].ByteSize, 0u);
    EXPECT_GT(parsedIndexed->Sections[vy::cook::runtime_section::k_Indices16].Count, 0u);

    const auto both = vy::cook::PackRuntimeMesh(
        cooked,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_TRUE(both.has_value());
    const auto parsedBoth = vy::cook::ReadRuntimeMesh(both->Bytes);
    ASSERT_TRUE(parsedBoth.has_value());

    for (const vy::cook::RuntimePartRecord& part : parsedBoth->Parts)
    {
        for (uint32_t l = 0u; l < part.LodCount; ++l)
        {
            const vy::cook::RuntimeLodRecord& lod = parsedBoth->Lods[part.FirstLod + l];
            const std::set<TriangleKey> indexedTris = CollectIndexedTriangles(*parsedBoth, part, lod);
            const std::set<TriangleKey> meshletTris = CollectMeshletTriangles(*parsedBoth, part, lod);
            EXPECT_EQ(indexedTris, meshletTris);
        }
    }
}

// Check 5: Normals, tangents, and handedness stay within 0.01 degrees including z=0 and both poles.
TEST(RuntimeMeshTest, NormalAndTangentPrecisionAtPolesAndEquator)
{
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 0.0f, 1.0f, 0.0f, -1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, 0.0f, -1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, 0.0f, -1.0f }, math::Float4{ 0.0f, -1.0f, 0.0f, -1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 1.0f, 0.0f, 0.0f }, math::Float4{ 0.0f, 1.0f, 0.0f, 1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ -1.0f, 0.0f, 0.0f }, math::Float4{ 0.0f, 0.0f, 1.0f, -1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, 1.0f, 0.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f });
    VerifyNormalTangentRoundTrip(math::Float3{ 0.0f, -1.0f, 0.0f }, math::Float4{ 0.0f, 0.0f, -1.0f, -1.0f });

    std::mt19937 rng{ 42u }; // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> dist{ -1.0f, 1.0f };
    std::uniform_real_distribution<float> angleDist{ 0.0f, 2.0f * std::numbers::pi_v<float> };

    for (int32_t i = 0; i < 200; ++i)
    {
        const math::Vector rawN{ dist(rng), dist(rng), (i < 40) ? 0.0f : dist(rng), 0.0f };
        const float len = rawN.Length<3>();

        if (len < 1.0e-3f)
        {
            continue;
        }

        const math::Float3 n = math::FromVector(rawN * (1.0f / len));
        int16_t oct[2]{ 0, 0 };
        vy::cook::EncodeOctahedralNormal(n, oct);
        const bool upper = vy::cook::IsOctahedralUpperHemisphere(oct);
        const math::Float3 decodedN = vy::cook::DecodeOctahedralNormal(oct);
        math::Float3 b1{};
        math::Float3 b2{};
        vy::cook::BuildDuffBasis(decodedN, upper, b1, b2);
        const float angle = angleDist(rng);
        const math::Float3 tDir = math::FromVector(
            (math::ToVector(b1) * std::cos(angle)) + (math::ToVector(b2) * std::sin(angle)));
        const float sign = ((i % 2) == 0) ? 1.0f : -1.0f;
        VerifyNormalTangentRoundTrip(n, math::Float4{ tDir.x, tDir.y, tDir.z, sign });
    }
}

// Check 6: Bounding sphere contains all decoded vertices and cone test never culls front-facing triangles.
TEST(RuntimeMeshTest, MeshletBoundsContainVerticesAndZeroFalseConeCulls)
{
    const vy::cook::CookedMesh cooked = BuildSimpleGridCookedMesh(16, math::Float3{ -1.0f, -1.0f, 0.0f }, 0.12f, "Terrain");
    const auto packed = vy::cook::PackRuntimeMesh(
        cooked,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_TRUE(packed.has_value());
    const auto parsed = vy::cook::ReadRuntimeMesh(packed->Bytes);
    ASSERT_TRUE(parsed.has_value());
    ASSERT_GT(parsed->Meshlets.size(), 0u);

    std::mt19937 rng{ 1337u }; // NOLINT(bugprone-random-generator-seed)
    std::uniform_real_distribution<float> eyeDist{ -20.0f, 20.0f };
    std::vector<math::Float3> eyes;
    eyes.reserve(1000u);

    for (int32_t i = 0; i < 1000; ++i)
    {
        eyes.push_back(math::Float3{ eyeDist(rng), eyeDist(rng), eyeDist(rng) });
    }

    for (const vy::cook::RuntimeMeshletRecord& ml : parsed->Meshlets)
    {
        const vy::cook::RuntimePartRecord& part = parsed->Parts[ml.PartIndex];
        const math::Vector center{ ml.Center[0], ml.Center[1], ml.Center[2], 0.0f };

        for (uint32_t i = 0u; i < ml.VertexCount; ++i)
        {
            const uint32_t globalVert = part.VertexOffset + parsed->MeshletVertices16[ml.VertexOffset + i];
            const math::Vector pos = math::ToVector(
                vy::cook::DecodeRuntimePosition(*parsed, static_cast<int32_t>(globalVert)));
            const float dist = (pos - center).Length<3>();
            EXPECT_LE(dist, ml.Radius + 1.0e-4f);
        }

        const math::Vector axis
        {
            static_cast<float>(ml.ConeAxis[0]) / 127.0f,
            static_cast<float>(ml.ConeAxis[1]) / 127.0f,
            static_cast<float>(ml.ConeAxis[2]) / 127.0f,
            0.0f,
        };
        const float cutoff = static_cast<float>(ml.ConeCutoff) / 127.0f;

        if (cutoff >= 0.99f)
        {
            continue;
        }

        for (const math::Float3& eye : eyes)
        {
            const math::Vector delta = center - math::ToVector(eye);
            const float deltaLen = delta.Length<3>();
            const bool culled = delta.Dot<3>(axis) >= ((cutoff * deltaLen) + ml.Radius);

            if (!culled)
            {
                continue;
            }

            for (uint32_t t = 0u; t < ml.TriangleCount; ++t)
            {
                uint32_t l0 = 0u;
                uint32_t l1 = 0u;
                uint32_t l2 = 0u;
                vy::cook::UnpackMeshletTriangle(parsed->MeshletTriangles[ml.FirstTriangle + t], l0, l1, l2);
                const uint32_t v0 = part.VertexOffset + parsed->MeshletVertices16[ml.VertexOffset + l0];
                const uint32_t v1 = part.VertexOffset + parsed->MeshletVertices16[ml.VertexOffset + l1];
                const uint32_t v2 = part.VertexOffset + parsed->MeshletVertices16[ml.VertexOffset + l2];
                const math::Vector p0 = math::ToVector(vy::cook::DecodeRuntimePosition(*parsed, static_cast<int32_t>(v0)));
                const math::Vector p1 = math::ToVector(vy::cook::DecodeRuntimePosition(*parsed, static_cast<int32_t>(v1)));
                const math::Vector p2 = math::ToVector(vy::cook::DecodeRuntimePosition(*parsed, static_cast<int32_t>(v2)));
                const math::Vector triNormal = (p1 - p0).Cross(p2 - p0);
                const math::Vector toEye = math::ToVector(eye) - p0;
                EXPECT_LE(triNormal.Dot<3>(toEye), 1.0e-5f);
            }
        }
    }
}

// Check 7: Determinism and truncation fuzzing at every section border.
TEST(RuntimeMeshTest, DeterministicBytesAndSectionBorderTruncation)
{
    const vy::cook::CookedMesh cooked = BuildSimpleGridCookedMesh(10, math::Float3{ 0.0f, 0.0f, 0.0f }, 0.2f, "Det");
    const vy::cook::RuntimeMeshPackOptions options{ .DrawPath = vy::cook::MeshDrawPath::Both };

    const auto packed1 = vy::cook::PackRuntimeMesh(cooked, options);
    const auto packed2 = vy::cook::PackRuntimeMesh(cooked, options);
    ASSERT_TRUE(packed1.has_value());
    ASSERT_TRUE(packed2.has_value());
    EXPECT_EQ(packed1->Bytes, packed2->Bytes);

    const auto parsed = vy::cook::ReadRuntimeMesh(packed1->Bytes);
    ASSERT_TRUE(parsed.has_value());

    std::set<size_t> cutPoints{ 0u, 1u, 3u, 4u, 32u, 63u, 64u, parsed->Header.HeaderBytes - 1u };

    for (const vy::cook::RuntimeSectionEntry& section : parsed->Sections)
    {
        if (section.ByteSize > 0u)
        {
            EXPECT_EQ(section.Offset % vy::cook::k_RuntimeMeshAlignment, 0u);
            cutPoints.insert(static_cast<size_t>(section.Offset));
            cutPoints.insert(static_cast<size_t>(section.Offset + 1u));
            cutPoints.insert(static_cast<size_t>(section.Offset + section.ByteSize - 1u));
        }
    }

    for (const size_t cut : cutPoints)
    {
        if (cut >= packed1->Bytes.size())
        {
            continue;
        }

        const std::span<const std::byte> truncated{ packed1->Bytes.data(), cut };
        const auto res = vy::cook::ReadRuntimeMesh(truncated);
        EXPECT_FALSE(res.has_value()) << "Expected truncation failure at byte " << cut;
    }
}

TEST(RuntimeMeshTest, FullLayoutFallbackAndMeshletLimitsAndNoTangents)
{
    // Wide UV box > 8.0f triggers Full vertex layout.
    vy::cook::CookedMesh wideUv = BuildSinglePartTriangleMesh(16, "WideUv");
    wideUv.Vertices[0].Uv0 = math::Float2{ -5.0f, 0.0f };
    wideUv.Vertices[1].Uv0 = math::Float2{ 5.0f, 0.0f };
    wideUv.Vertices[2].Tangent.w = 0.0f;

    const auto packedWide = vy::cook::PackRuntimeMesh(
        wideUv,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_TRUE(packedWide.has_value());
    const auto parsedWide = vy::cook::ReadRuntimeMesh(packedWide->Bytes);
    ASSERT_TRUE(parsedWide.has_value());
    EXPECT_NE(parsedWide->Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout), 0u);
    EXPECT_NE(parsedWide->Parts[0].Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::NoTangents), 0u);
    EXPECT_EQ(parsedWide->FullAttributes[0].Tangent, 0u);

    // StepOverride too small returns PositionQuantizationOverflow.
    vy::cook::CookedMesh largeBounds = BuildSinglePartTriangleMesh(16, "Large");
    largeBounds.Vertices[1].Position.x = 100.0f;
    largeBounds.Bounds = vy::cook::ComputeCanonicalBounds(largeBounds.Vertices);
    largeBounds.Parts[0].Bounds = largeBounds.Bounds;

    const auto overflow = vy::cook::PackRuntimeMesh(
        largeBounds,
        vy::cook::RuntimeMeshPackOptions
        {
            .DrawPath = vy::cook::MeshDrawPath::Indexed,
            .MaxPositionStep = vy::cook::k_DefaultMaxPositionStep,
            .StepOverride = 1.0f / 4096.0f,
        });
    ASSERT_FALSE(overflow.has_value());
    EXPECT_EQ(overflow.error(), vy::cook::RuntimeMeshError::PositionQuantizationOverflow);

    // Meshlet vertex count > 64 is refused.
    vy::cook::CookedMesh badMeshlet = BuildSinglePartTriangleMesh(80, "BadMl");
    badMeshlet.MeshletVertices.resize(65u);

    for (uint32_t i = 0u; i < 65u; ++i)
    {
        badMeshlet.MeshletVertices[i] = i;
    }

    badMeshlet.Meshlets[0].VertexCount = 65u;
    const auto refused = vy::cook::PackRuntimeMesh(
        badMeshlet,
        vy::cook::RuntimeMeshPackOptions{ .DrawPath = vy::cook::MeshDrawPath::Both });
    ASSERT_FALSE(refused.has_value());
    EXPECT_EQ(refused.error(), vy::cook::RuntimeMeshError::MeshletLimitExceeded);
}

TEST(RuntimeMeshTest, StaticMeshRuleDrawPathWiringAndBuildClustersError)
{
    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "dd_runtime_mesh_rule_test";
    std::filesystem::remove_all(tempDir);

    vy::TypeRegistry types;
    ASSERT_TRUE(vy::RegisterBuiltinAssetTypes(types).Succeeded());
    types.Freeze();

    vy::HostOptions hostOpts{};
    hostOpts.EnableFileWatcher = false;
    hostOpts.EnableIndexWriter = false;

    vy::VerityHost host;
    ASSERT_TRUE(host.Open(tempDir, types, hostOpts).Succeeded());

    const std::array<std::byte, 4> dummyPayload{};
    const vy::BlobWriteResult putBlob = host.Blobs().Write(dummyPayload);
    ASSERT_TRUE(putBlob.Succeeded());

    vy::cook::CoreAssetCookTools tools{};
    tools.MeshImporterTool = foundation::content::BlobKey{ .Low = 0xAAu, .High = 0u };
    tools.DrawPath = vy::cook::MeshDrawPath::Both;

    vy::cook::CookRuleRegistry rules;
    vy::cook::RegisterCoreAssetCookRules(rules, &tools);

    asset::StaticMesh mesh{};
    mesh.SourceBlob = putBlob.Ref;
    mesh.SourceFormat = asset::MeshSourceFormat::MegapackMeshV3;
    mesh.BuildClusters = false;

    const vy::AssetId meshId = vy::GenerateAssetId();
    vy::AssetHeader header{};
    header.Id = meshId;
    header.Type = std::string{ vy::k_AssetStaticMeshTypeName };
    header.SchemaVersion = 1;
    header.Name = "NoClustersMesh";
    const vy::AssetWriteResult written = vy::WriteTypedAsset(header, mesh, {});
    ASSERT_TRUE(written.Succeeded());
    const vy::AssetReadResult read = vy::ReadAssetDocument(written.JsonText, types);
    ASSERT_TRUE(read.Succeeded());

    vy::Proposal prop{};
    prop.Proposer = vy::ProposerId{ .Kind = vy::ProposerKind::User, .Name = "runtime_mesh_test" };
    prop.Description = "add mesh";
    prop.Ops.push_back(vy::OpCreateAsset
                           {
                               .Asset = meshId,
                               .Type = std::string{ vy::k_AssetStaticMeshTypeName },
                               .LogicalPath = "meshes/no_clusters",
                               .Name = "NoClustersMesh",
                               .InitialDataJson = read.Document.DataJson,
                           });
    ASSERT_TRUE(host.GetCommitter().Submit(prop).Succeeded());

    cc::SourceTable sources;
    cc::ToolTable toolTable;
    cc::KindRegistry kinds;
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));

    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx{ .Snap = &*snap, .Types = &types, .Blobs = &host.Blobs(), .Sources = &sources, .Tools = &toolTable, .Rules = &rules };
        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(meshId);
        ASSERT_FALSE(lowered.Succeeded());
        bool sawBuildClusters = false;

        for (const vy::VerityDiagnostic& diag : lowered.Diagnostics)
        {
            if (diag.Message.contains("BuildClusters"))
            {
                sawBuildClusters = true;
            }
        }

        EXPECT_TRUE(sawBuildClusters);
    }

    // Switching DrawPath to Indexed skips vy.MeshBuildMeshlets and succeeds even with BuildClusters == false.
    tools.DrawPath = vy::cook::MeshDrawPath::Indexed;
    {
        const vy::SnapshotHandle snap = host.ReadSnapshot();
        vy::cook::SnapshotCookContext ctx{ .Snap = &*snap, .Types = &types, .Blobs = &host.Blobs(), .Sources = &sources, .Tools = &toolTable, .Rules = &rules };
        vy::cook::SnapshotCookBuilder builder{ ctx };
        const vy::cook::LowerAssetResult lowered = builder.LowerAsset(meshId);
        ASSERT_TRUE(lowered.Succeeded());

        bool sawMeshletsNode = false;
        bool sawPackNode = false;

        for (const cc::AuthoredNode& node : builder.Graph().Nodes)
        {
            if (node.KindName == vy::cook::MeshBuildMeshletsKind::Name)
            {
                sawMeshletsNode = true;
            }

            if (node.KindName == vy::cook::MeshPackKind::Name)
            {
                sawPackNode = true;
            }
        }

        EXPECT_FALSE(sawMeshletsNode);
        EXPECT_TRUE(sawPackNode);
        const vy::cook::LoweredAsset* loweredAsset = builder.FindLowered(meshId);
        ASSERT_NE(loweredAsset, nullptr);
        ASSERT_EQ(loweredAsset->DerivedOutputs.size(), 1u);
        EXPECT_EQ(loweredAsset->DerivedOutputs[0].Name, "RuntimeMesh");
    }

    host.Close();
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

namespace
{
struct PassthroughDdmkParams
{
    int32_t Tag{ 0 };
};
} // namespace

template<>
struct foundation::reflect::Describe<PassthroughDdmkParams>
{
    using T = PassthroughDdmkParams;

    static constexpr std::string_view Name{ "test.PassthroughDdmkParams" };
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "Tag", &T::Tag },
    };
};

namespace
{
struct PassthroughDdmkKind
{
    static constexpr std::string_view Name{ "test.PassthroughDdmk" };
    static constexpr uint32_t Version{ 1 };
    using Params = PassthroughDdmkParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Source" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Cooked", cc::ArtifactKind::CpuBytes, vy::cook::k_CookedMeshPayload },
    };

    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params&,
                                                              cc::Inputs inputs,
                                                              cc::Context& context)
    {
        const std::span<const std::byte> bytes = inputs.Get(0).ReadBytes();
        context.SetOutput(0,
                          cc::Artifact
                          {
                              .Kind = cc::ArtifactKind::CpuBytes,
                              .Bytes = std::vector<std::byte>{ bytes.begin(), bytes.end() },
                          });
        co_return cc::SucceedRun();
    }
};
} // namespace

TEST(RuntimeMeshTest, F10_StepOverrideRefusesNonPowerOfTwoAndRoundTripsPowerOfTwo)
{
    vy::cook::CookedMesh mesh{};
    mesh.Vertices =
    {
        { math::Float3{ 0.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.0f, 0.0f } },
        { math::Float3{ 1.0f, 0.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 1.0f, 0.0f } },
        { math::Float3{ 0.0f, 1.0f, 0.0f }, math::Float3{ 0.0f, 0.0f, 1.0f }, math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f }, math::Float2{ 0.0f, 1.0f } },
    };
    mesh.Indices = { 0u, 1u, 2u };
    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);

    vy::cook::CookedMeshPart part{};
    part.NodeName = "Tri";
    part.MaterialSlotName = "Mat";
    part.VertexOffset = 0;
    part.VertexCount = 3;
    part.Bounds = mesh.Bounds;
    part.Lods.push_back(vy::cook::CookedLod{ .IndexOffset = 0, .IndexCount = 3 });
    mesh.Parts.push_back(part);

    const auto badDirect = vy::cook::PackRuntimeMesh(
        mesh,
        vy::cook::RuntimeMeshPackOptions{
            .DrawPath = vy::cook::MeshDrawPath::Indexed,
            .StepOverride = 0.001f,
        });
    EXPECT_FALSE(badDirect.has_value());

    const auto goodDirect = vy::cook::PackRuntimeMesh(
        mesh,
        vy::cook::RuntimeMeshPackOptions{
            .DrawPath = vy::cook::MeshDrawPath::Indexed,
            .StepOverride = 1.0f / 4096.0f,
        });
    ASSERT_TRUE(goodDirect.has_value());
    const auto parsed = vy::cook::ReadRuntimeMesh(goodDirect->Bytes);
    ASSERT_TRUE(parsed.has_value());
    EXPECT_FLOAT_EQ(parsed->Header.Step, 1.0f / 4096.0f);

    const std::filesystem::path tempDir = std::filesystem::temp_directory_path() / "dd_runtime_mesh_f10";
    std::filesystem::remove_all(tempDir);
    std::filesystem::create_directories(tempDir);
    const std::filesystem::path ddmkPath = tempDir / "tri.ddmk";
    {
        const std::vector<std::byte> ddmk = vy::cook::WriteCookedMesh(mesh);
        std::ofstream out{ ddmkPath, std::ios::binary };
        ASSERT_TRUE(out.is_open());
        out.write(reinterpret_cast<const char*>(ddmk.data()), static_cast<std::streamsize>(ddmk.size()));
    }

    cc::KindRegistry kinds;
    ASSERT_TRUE(kinds.Register<cc::SourceKind>().has_value());
    ASSERT_TRUE(vy::cook::RegisterCoreAssetKinds(kinds));
    ASSERT_TRUE(kinds.Register<PassthroughDdmkKind>().has_value());
    kinds.Freeze();

    cc::SourceTable sources;
    const auto srcKey = sources.Add(ddmkPath);
    ASSERT_TRUE(srcKey.has_value());
    cc::ToolTable tools;
    cc::RecipeTable recipes;
    foundation::Scheduler scheduler;
    auto scratch = cc::ScratchFolder::Open(tempDir / "scratch");
    ASSERT_TRUE(scratch.has_value());
    cc::Executor exec{ scheduler, kinds, recipes };
    exec.UseSources(sources);
    exec.UseTools(tools, **scratch);

    auto runPack = [&](float step_override) -> cc::TargetState
    {
        cc::AuthoredGraph graph;
        const uint32_t srcIdx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::MakeSourceNode(*srcKey));
        const uint32_t passIdx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ PassthroughDdmkKind::Name },
                                  .Params = cc::ParamsBox::Make(PassthroughDdmkKind::Params{}),
                              });
        const uint32_t packIdx = static_cast<uint32_t>(graph.Nodes.size());
        graph.Nodes.push_back(cc::AuthoredNode
                              {
                                  .KindName = std::string{ vy::cook::MeshPackKind::Name },
                                  .Params = cc::ParamsBox::Make(vy::cook::MeshPackParams
                                                                {
                                                                    .DrawPath = vy::cook::MeshDrawPath::Indexed,
                                                                    .StepOverride = step_override,
                                                                }),
                              });
        graph.Edges.push_back(cc::AuthoredEdge{ srcIdx, "Contents", passIdx, "Source" });
        graph.Edges.push_back(cc::AuthoredEdge{ passIdx, "Cooked", packIdx, "Cooked" });

        const auto ingest = cc::Ingest(graph, kinds, recipes);
        EXPECT_TRUE(ingest.has_value());

        if (!ingest.has_value())
        {
            return cc::TargetState::Invalid;
        }

        cc::Root root{ exec };
        root.Retarget(ingest->NodeRecipes[packIdx], cc::Transience::Committed);

        while (root.View().State != cc::TargetState::Succeeded &&
               root.View().State != cc::TargetState::Failed)
        {
            scheduler.Tick();
        }

        return root.View().State;
    };

    EXPECT_EQ(runPack(0.001f), cc::TargetState::Failed);
    EXPECT_EQ(runPack(1.0f / 4096.0f), cc::TargetState::Succeeded);

    exec.Shutdown();

    while (!exec.Idle())
    {
        scheduler.Tick();
    }

    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
}

TEST(RuntimeMeshTest, Mixed16And32BitTwoPartMeshRoundTripsBothStreams)
{
    constexpr int32_t k_SmallVerts = 16;
    constexpr int32_t k_LargeVerts = 70000;

    vy::cook::CookedMesh mesh{};
    mesh.Vertices.resize(static_cast<size_t>(k_SmallVerts) + static_cast<size_t>(k_LargeVerts));

    for (int32_t i = 0; i < k_SmallVerts; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(k_SmallVerts);
        mesh.Vertices[static_cast<size_t>(i)] = vy::cook::CanonicalVertex
        {
            .Position = math::Float3{ -2.0f + t, 0.25f * static_cast<float>(i % 4), 0.0f },
            .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
            .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
            .Uv0 = math::Float2{ t, 0.5f },
        };
    }

    for (int32_t i = 0; i < k_LargeVerts; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(k_LargeVerts);
        const size_t dstIdx = static_cast<size_t>(k_SmallVerts) + static_cast<size_t>(i);
        mesh.Vertices[dstIdx] = vy::cook::CanonicalVertex
        {
            .Position = math::Float3{ 1.0f + t, 0.5f * std::sin(t * 6.0f), 0.1f * static_cast<float>(i % 3) },
            .Normal = math::Float3{ 0.0f, 0.0f, 1.0f },
            .Tangent = math::Float4{ 1.0f, 0.0f, 0.0f, 1.0f },
            .Uv0 = math::Float2{ t, 0.25f },
        };
    }

    // Part 0 (16-bit): two triangles within [0, k_SmallVerts).
    const std::array<uint32_t, 6> p0Indices{ 0u, 1u, 2u, 2u, 3u, 15u };
    mesh.Indices.insert(mesh.Indices.end(), p0Indices.begin(), p0Indices.end());
    mesh.MeshletVertices = { 0u, 1u, 2u, 3u, 15u };
    mesh.MeshletTriangles = { 0u, 1u, 2u, 2u, 3u, 4u };

    // Part 1 (32-bit): two triangles touching vertices above 65,535 relative to part 1.
    const uint32_t p1Base = static_cast<uint32_t>(k_SmallVerts);
    const uint32_t p1Last = p1Base + static_cast<uint32_t>(k_LargeVerts - 1);
    const uint32_t p1Prev = p1Base + static_cast<uint32_t>(k_LargeVerts - 2);
    const int32_t p1IndexOffset = static_cast<int32_t>(mesh.Indices.size());
    const std::array<uint32_t, 6> p1Indices{ p1Base, p1Base + 1u, p1Last, p1Base + 1u, p1Base + 2u, p1Prev };
    mesh.Indices.insert(mesh.Indices.end(), p1Indices.begin(), p1Indices.end());

    const uint32_t p1MvOffset = static_cast<uint32_t>(mesh.MeshletVertices.size());
    const uint32_t p1MtOffset = static_cast<uint32_t>(mesh.MeshletTriangles.size());
    const std::array<uint32_t, 5> p1Mv{ p1Base, p1Base + 1u, p1Last, p1Base + 2u, p1Prev };
    mesh.MeshletVertices.insert(mesh.MeshletVertices.end(), p1Mv.begin(), p1Mv.end());
    const std::array<uint8_t, 6> p1Mt{ 0u, 1u, 2u, 1u, 3u, 4u };
    mesh.MeshletTriangles.insert(mesh.MeshletTriangles.end(), p1Mt.begin(), p1Mt.end());

    mesh.Bounds = vy::cook::ComputeCanonicalBounds(mesh.Vertices);
    mesh.Meshlets =
    {
        vy::cook::CookedMeshlet
        {
            .VertexOffset = 0u,
            .TriangleOffset = 0u,
            .VertexCount = 5u,
            .TriangleCount = 2u,
            .SphereCenter = mesh.Bounds.SphereCenter,
            .SphereRadius = mesh.Bounds.SphereRadius,
            .ConeApex = mesh.Bounds.SphereCenter,
            .ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f },
            .ConeCutoff = 1.0f,
        },
        vy::cook::CookedMeshlet
        {
            .VertexOffset = p1MvOffset,
            .TriangleOffset = p1MtOffset,
            .VertexCount = 5u,
            .TriangleCount = 2u,
            .SphereCenter = mesh.Bounds.SphereCenter,
            .SphereRadius = mesh.Bounds.SphereRadius,
            .ConeApex = mesh.Bounds.SphereCenter,
            .ConeAxis = math::Float3{ 0.0f, 0.0f, 1.0f },
            .ConeCutoff = 1.0f,
        },
    };

    vy::cook::CookedMeshPart part0{};
    part0.NodeName = "SmallPart16";
    part0.MaterialSlotName = "Mat0";
    part0.MaterialSlotIndex = 0;
    part0.VertexOffset = 0;
    part0.VertexCount = k_SmallVerts;
    part0.Bounds = mesh.Bounds;
    part0.Lods.push_back(vy::cook::CookedLod
                         {
                             .IndexOffset = 0,
                             .IndexCount = 6,
                             .SimplificationError = 0.0f,
                             .MeshletOffset = 0,
                             .MeshletCount = 1,
                         });

    vy::cook::CookedMeshPart part1{};
    part1.NodeName = "LargePart32";
    part1.MaterialSlotName = "Mat1";
    part1.MaterialSlotIndex = 1;
    part1.VertexOffset = k_SmallVerts;
    part1.VertexCount = k_LargeVerts;
    part1.Bounds = mesh.Bounds;
    part1.Lods.push_back(vy::cook::CookedLod
                         {
                             .IndexOffset = p1IndexOffset,
                             .IndexCount = 6,
                             .SimplificationError = 0.0f,
                             .MeshletOffset = 1,
                             .MeshletCount = 1,
                         });

    mesh.Parts.push_back(std::move(part0));
    mesh.Parts.push_back(std::move(part1));

    const auto packed = vy::cook::PackRuntimeMesh(
        mesh,
        vy::cook::RuntimeMeshPackOptions{
            .DrawPath = vy::cook::MeshDrawPath::Both,
            .MaxPositionStep = vy::cook::k_DefaultMaxPositionStep,
            .StepOverride = 0.0f,
        });
    ASSERT_TRUE(packed.has_value());

    const auto parsed = vy::cook::ReadRuntimeMesh(packed->Bytes);
    ASSERT_TRUE(parsed.has_value());
    ASSERT_EQ(parsed->Parts.size(), 2u);

    const uint32_t bit32 = static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit);
    EXPECT_EQ(parsed->Parts[0].Flags & bit32, 0u);
    EXPECT_NE(parsed->Parts[1].Flags & bit32, 0u);
    EXPECT_EQ(parsed->Indices16.size(), 6u);
    EXPECT_EQ(parsed->Indices32.size(), 6u);
    EXPECT_EQ(parsed->MeshletVertices16.size(), 5u);
    EXPECT_EQ(parsed->MeshletVertices32.size(), 5u);

    const auto p0IdxTris = CollectIndexedTriangles(*parsed, parsed->Parts[0], parsed->Lods[parsed->Parts[0].FirstLod]);
    const auto p0MlTris = CollectMeshletTriangles(*parsed, parsed->Parts[0], parsed->Lods[parsed->Parts[0].FirstLod]);
    EXPECT_EQ(p0IdxTris, p0MlTris);
    EXPECT_EQ(p0IdxTris.size(), 2u);

    const auto p1IdxTris = CollectIndexedTriangles(*parsed, parsed->Parts[1], parsed->Lods[parsed->Parts[1].FirstLod]);
    const auto p1MlTris = CollectMeshletTriangles(*parsed, parsed->Parts[1], parsed->Lods[parsed->Parts[1].FirstLod]);
    EXPECT_EQ(p1IdxTris, p1MlTris);
    EXPECT_EQ(p1IdxTris.size(), 2u);
    EXPECT_TRUE(p1MlTris.contains(MakeOrderedTriangle(0u, 1u, static_cast<uint32_t>(k_LargeVerts - 1))));
    EXPECT_TRUE(p1MlTris.contains(MakeOrderedTriangle(1u, 2u, static_cast<uint32_t>(k_LargeVerts - 2))));
}
