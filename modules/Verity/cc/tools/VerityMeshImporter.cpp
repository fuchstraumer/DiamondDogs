// Standalone child-process FBX extractor invoked by vy::cook::FbxMeshExtractKind.
// CLI: VerityMeshImporter <input.fbx> <output.ddmc> [--scale=F] [--node-filter=NAME] [--no-tangents]
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "reflect/FiniteCheck.hpp"
#include "ufbx.h"
#include "verity/cook/CanonicalMesh.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <ios>
#include <limits>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

static_assert(UFBX_VERSION == 23001u, // NOLINT(readability-math-missing-parentheses)
              "Update k_UfbxVersionPin in FbxMeshExtractKind.hpp when upgrading ufbx");

namespace
{
constexpr uint32_t k_EmptyVertexSlot = std::numeric_limits<uint32_t>::max();
constexpr int k_OutOfMemoryExitCode = 7;

struct Options
{
    std::string InputPath;
    std::string OutputPath;
    std::string NodeFilter;
    float UnitScaleMeters{ 1.0f };
    bool KeepTangents{ true };
};

struct LodGroupSkipInfo
{
    bool Skipped{ false };
    size_t LevelIndex{ 0u };
    std::string_view GroupName;
};

struct SceneTotals
{
    size_t PartCount{ 0u };
    size_t IndexCount{ 0u };
    size_t EstimatedVertexCount{ 0u };
    size_t MaxFaceTriangles{ 0u };
};

struct PartVertexWelder
{
    std::vector<uint32_t> Slots;

    void Reset(size_t expected_unique);
    void Rehash(std::span<const vy::cook::CanonicalVertex> part_verts);
    [[nodiscard]] uint32_t Insert(const vy::cook::CanonicalVertex& vertex,
                                  size_t part_vertex_offset,
                                  std::vector<vy::cook::CanonicalVertex>& all_vertices);
};

struct PartTransformContext
{
    ufbx_matrix GeomToWorld{};
    ufbx_matrix NormalToWorld{};
    bool FlipWinding{ false };
    const Options* Opts{ nullptr };
    std::span<const math::Float3> WorldPositions;
    std::span<const math::Float3> WorldNormals;
};

[[noreturn]] void OnOutOfMemory() noexcept;
[[nodiscard]] bool ParseFloat(std::string_view text, float& out_value) noexcept;
[[nodiscard]] bool ParseArgs(int argc, char** argv, Options& out_options);
[[nodiscard]] float MatrixDeterminant3x3(const ufbx_matrix& matrix) noexcept;
[[nodiscard]] math::Float3 ToFloat3(ufbx_vec3 value) noexcept;
[[nodiscard]] math::Float3 NormalizeOrUp(const math::Float3& value) noexcept;
[[nodiscard]] vy::cook::CanonicalVertex NormalizeVertexZeros(vy::cook::CanonicalVertex vertex) noexcept;
[[nodiscard]] uint64_t HashCanonicalVertex(const vy::cook::CanonicalVertex& vertex) noexcept;
[[nodiscard]] LodGroupSkipInfo CheckLodGroupAncestor(const ufbx_node* node) noexcept;
[[nodiscard]] SceneTotals CountSceneTotals(const ufbx_scene& scene, const Options& options) noexcept;
[[nodiscard]] math::Float4 ExtractFbxTangent(const ufbx_mesh& mesh,
                                             const ufbx_matrix& geom_to_world,
                                             size_t face_corner_index,
                                             const math::Float3& world_normal) noexcept;
[[nodiscard]] vy::cook::CanonicalVertex BuildCornerVertex(const ufbx_mesh& mesh,
                                                          const PartTransformContext& xform,
                                                          uint32_t corner) noexcept;
void ExtractFbxPart(const ufbx_mesh& mesh,
                    const ufbx_material_list& node_materials,
                    const ufbx_mesh_part& ufbx_part,
                    std::string_view node_name,
                    const PartTransformContext& xform,
                    std::vector<uint32_t>& tri_indices,
                    PartVertexWelder& welder,
                    vy::cook::CanonicalMesh& canonical);
[[nodiscard]] size_t CountMatchingFbxNodes(const ufbx_scene& scene, std::string_view node_filter) noexcept;
void ExtractFbxNode(const ufbx_node& node,
                    std::string_view node_name,
                    const Options& options,
                    std::vector<uint32_t>& tri_indices,
                    PartVertexWelder& welder,
                    vy::cook::CanonicalMesh& canonical);
[[nodiscard]] bool ExtractFbxScene(const ufbx_scene& scene,
                                   const Options& options,
                                   vy::cook::CanonicalMesh& canonical);
} // namespace

int main(int argc, char** argv)
{
    std::set_new_handler(OnOutOfMemory);

    Options options;

    if (!ParseArgs(argc, argv, options))
    {
        std::fputs(
            "Usage: VerityMeshImporter <input.fbx> <output.ddmc> [--scale=F] [--node-filter=NAME] [--no-tangents]\n",
            stderr);
        return 1;
    }

    ufbx_load_opts loadOpts{};
    loadOpts.target_axes = ufbx_axes_right_handed_y_up;
    loadOpts.target_unit_meters = 1.0;
    loadOpts.space_conversion = UFBX_SPACE_CONVERSION_MODIFY_GEOMETRY;
    loadOpts.generate_missing_normals = true;
    loadOpts.normalize_normals = true;
    loadOpts.normalize_tangents = true;
    loadOpts.retain_vertex_attrib_w = true;
    loadOpts.ignore_animation = true;

    ufbx_error error{};
    ufbx_scene* scene = ufbx_load_file(options.InputPath.c_str(), &loadOpts, &error);

    if (scene == nullptr)
    {
        if (error.type == UFBX_ERROR_OUT_OF_MEMORY)
        {
            std::fputs("VerityMeshImporter: mesh needs more memory than its limit\n", stderr);
            return k_OutOfMemoryExitCode;
        }

        std::fprintf(stderr, "VerityMeshImporter: ufbx_load_file failed: %s\n", error.description.data);
        return 2;
    }

    vy::cook::CanonicalMesh canonical{};
    const bool extractedOk = ExtractFbxScene(*scene, options, canonical);
    ufbx_free_scene(scene);

    if (!extractedOk)
    {
        return 4;
    }

    if (canonical.Parts.empty())
    {
        std::fputs("VerityMeshImporter: FBX scene produced zero mesh parts\n", stderr);
        return 3;
    }

    canonical.Bounds = vy::cook::ComputeCanonicalBounds(canonical.Vertices);
    const std::vector<std::byte> encoded = vy::cook::WriteCanonicalMesh(canonical);

    if (encoded.empty())
    {
        std::fputs("VerityMeshImporter: extracted mesh failed DDMC validation\n", stderr);
        return 4;
    }

    std::ofstream output{ options.OutputPath, std::ios::binary | std::ios::trunc };

    if (!output.is_open())
    {
        std::fprintf(stderr, "VerityMeshImporter: failed to open output '%s'\n", options.OutputPath.c_str());
        return 5;
    }

    output.write(reinterpret_cast<const char*>(encoded.data()), static_cast<std::streamsize>(encoded.size()));
    output.close();

    if (!output)
    {
        std::fprintf(stderr, "VerityMeshImporter: failed to write output '%s'\n", options.OutputPath.c_str());
        return 6;
    }

    return 0;
}

namespace
{
void OnOutOfMemory() noexcept
{
    // exit cleanly without crashing so memory limits do not disable the kind
    std::fputs("VerityMeshImporter: mesh needs more memory than its limit\n", stderr);
    std::fflush(stderr);
    std::_Exit(k_OutOfMemoryExitCode);
}

void PartVertexWelder::Reset(size_t expected_unique)
{
    size_t tableSize = 64u;
    const size_t target = std::max<size_t>(expected_unique, 32u) * 2u;

    while (tableSize < target && tableSize <= (static_cast<size_t>(1u) << 28u))
    {
        tableSize <<= 1u;
    }

    Slots.assign(tableSize, k_EmptyVertexSlot);
}

void PartVertexWelder::Rehash(std::span<const vy::cook::CanonicalVertex> part_verts)
{
    const size_t newSize = Slots.size() * 2u;
    const size_t mask = newSize - 1u;
    std::vector<uint32_t> grown(newSize, k_EmptyVertexSlot);

    for (uint32_t localIdx = 0u; localIdx < static_cast<uint32_t>(part_verts.size()); ++localIdx)
    {
        size_t pos = static_cast<size_t>(HashCanonicalVertex(part_verts[localIdx])) & mask;

        while (grown[pos] != k_EmptyVertexSlot)
        {
            pos = (pos + 1u) & mask;
        }

        grown[pos] = localIdx;
    }

    Slots = std::move(grown);
}

uint32_t PartVertexWelder::Insert(const vy::cook::CanonicalVertex& vertex,
                                  size_t part_vertex_offset,
                                  std::vector<vy::cook::CanonicalVertex>& all_vertices)
{
    const size_t partCount = all_vertices.size() - part_vertex_offset;

    if (((partCount + 1u) * 2u) > Slots.size())
    {
        Rehash(std::span<const vy::cook::CanonicalVertex>{ all_vertices.data() + part_vertex_offset, partCount });
    }

    const size_t mask = Slots.size() - 1u;
    size_t pos = static_cast<size_t>(HashCanonicalVertex(vertex)) & mask;

    while (Slots[pos] != k_EmptyVertexSlot)
    {
        const uint32_t existingLocal = Slots[pos];
        const vy::cook::CanonicalVertex& existing = all_vertices[part_vertex_offset + existingLocal];

        if (existing == vertex)
        {
            return static_cast<uint32_t>(part_vertex_offset) + existingLocal;
        }

        pos = (pos + 1u) & mask;
    }

    const uint32_t newLocal = static_cast<uint32_t>(partCount);
    Slots[pos] = newLocal;
    all_vertices.push_back(vertex);
    return static_cast<uint32_t>(part_vertex_offset) + newLocal;
}

bool ParseFloat(std::string_view text, float& out_value) noexcept
{
    float parsed = 0.0f;
    const std::from_chars_result result = std::from_chars(text.data(), text.data() + text.size(), parsed);

    if (result.ec != std::errc{} ||
        result.ptr != (text.data() + text.size()) ||
        !foundation::reflect::AllFinite(parsed))
    {
        return false;
    }

    out_value = parsed;
    return true;
}

bool ParseArgs(int argc, char** argv, Options& out_options)
{
    if (argc < 3)
    {
        return false;
    }

    out_options.InputPath = argv[1];
    out_options.OutputPath = argv[2];

    for (int i = 3; i < argc; ++i)
    {
        const std::string_view arg{ argv[i] };

        if (arg == "--no-tangents")
        {
            out_options.KeepTangents = false;
        }
        else if (arg.starts_with("--scale="))
        {
            float scale = 1.0f;

            if (!ParseFloat(arg.substr(8), scale) || scale <= 0.0f)
            {
                std::fputs("VerityMeshImporter: --scale must be a positive finite float\n", stderr);
                return false;
            }

            out_options.UnitScaleMeters = scale;
        }
        else if (arg.starts_with("--node-filter="))
        {
            out_options.NodeFilter = std::string{ arg.substr(14) };
        }
        else
        {
            std::fprintf(stderr, "VerityMeshImporter: unknown argument '%s'\n", argv[i]);
            return false;
        }
    }

    return true;
}

float MatrixDeterminant3x3(const ufbx_matrix& matrix) noexcept
{
    const math::Vector c0 = math::ToVector(ToFloat3(matrix.cols[0]));
    const math::Vector c1 = math::ToVector(ToFloat3(matrix.cols[1]));
    const math::Vector c2 = math::ToVector(ToFloat3(matrix.cols[2]));
    return c0.Dot<3>(c1.Cross(c2));
}

math::Float3 ToFloat3(ufbx_vec3 value) noexcept
{
    return math::Float3
    {
        static_cast<float>(value.x),
        static_cast<float>(value.y),
        static_cast<float>(value.z),
    };
}

math::Float3 NormalizeOrUp(const math::Float3& value) noexcept
{
    const math::Vector v = math::ToVector(value);
    const float lenSq = v.LengthSq<3>();

    if (!foundation::reflect::AllFinite(lenSq) || lenSq <= 1.0e-12f)
    {
        return math::Float3{ 0.0f, 1.0f, 0.0f };
    }

    return math::FromVector(v * (1.0f / std::sqrt(lenSq)));
}

vy::cook::CanonicalVertex NormalizeVertexZeros(vy::cook::CanonicalVertex vertex) noexcept
{
    // IEEE-754 round-to-nearest-even turns -0.0f + 0.0f into +0.0f so hashes and comparisons match
    vertex.Position.x += 0.0f;
    vertex.Position.y += 0.0f;
    vertex.Position.z += 0.0f;
    vertex.Normal.x += 0.0f;
    vertex.Normal.y += 0.0f;
    vertex.Normal.z += 0.0f;
    vertex.Tangent.x += 0.0f;
    vertex.Tangent.y += 0.0f;
    vertex.Tangent.z += 0.0f;
    vertex.Tangent.w += 0.0f;
    vertex.Uv0.x += 0.0f;
    vertex.Uv0.y += 0.0f;
    return vertex;
}

uint64_t HashCanonicalVertex(const vy::cook::CanonicalVertex& vertex) noexcept
{
    std::array<uint32_t, 12> words{};
    static_assert(sizeof(vertex) == sizeof(words));
    std::memcpy(words.data(), &vertex, sizeof(words));

    uint64_t hash = 14695981039346656037ull;

    for (const uint32_t w : words)
    {
        hash ^= static_cast<uint64_t>(w);
        hash *= 1099511628211ull;
    }

    return hash;
}

LodGroupSkipInfo CheckLodGroupAncestor(const ufbx_node* node) noexcept
{
    const ufbx_node* child = node;
    const ufbx_node* parent = (node != nullptr) ? node->parent : nullptr;

    while (parent != nullptr)
    {
        if (parent->attrib_type == UFBX_ELEMENT_LOD_GROUP)
        {
            size_t childIndex = 0u;

            for (size_t i = 0u; i < parent->children.count; ++i)
            {
                if (parent->children.data[i] == child)
                {
                    childIndex = i;
                    break;
                }
            }

            if (childIndex > 0u)
            {
                return LodGroupSkipInfo
                {
                    .Skipped = true,
                    .LevelIndex = childIndex,
                    .GroupName = std::string_view{ parent->name.data, parent->name.length },
                };
            }
        }

        child = parent;
        parent = parent->parent;
    }

    return LodGroupSkipInfo{};
}

SceneTotals CountSceneTotals(const ufbx_scene& scene, const Options& options) noexcept
{
    SceneTotals totals{};

    for (size_t nodeIndex = 0u; nodeIndex < scene.nodes.count; ++nodeIndex)
    {
        const ufbx_node* node = scene.nodes.data[nodeIndex];

        if (node == nullptr || node->mesh == nullptr)
        {
            continue;
        }

        if (CheckLodGroupAncestor(node).Skipped)
        {
            continue;
        }

        const std::string_view nodeName{ node->name.data, node->name.length };

        if (!options.NodeFilter.empty() && nodeName != options.NodeFilter)
        {
            continue;
        }

        const ufbx_mesh& mesh = *node->mesh;
        totals.MaxFaceTriangles = std::max(totals.MaxFaceTriangles, mesh.max_face_triangles);

        for (size_t partIdx = 0u; partIdx < mesh.material_parts.count; ++partIdx)
        {
            const ufbx_mesh_part& ufbxPart = mesh.material_parts.data[partIdx];

            if (ufbxPart.num_triangles == 0u)
            {
                continue;
            }

            ++totals.PartCount;
            const size_t partIndices = ufbxPart.num_triangles * 3u;
            totals.IndexCount += partIndices;
            totals.EstimatedVertexCount += std::min(mesh.num_vertices, partIndices);
        }
    }

    return totals;
}

math::Float4 ExtractFbxTangent(const ufbx_mesh& mesh,
                               const ufbx_matrix& geom_to_world,
                               size_t face_corner_index,
                               const math::Float3& world_normal) noexcept
{
    if (!mesh.vertex_tangent.exists)
    {
        return math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
    }

    const ufbx_vec3 rawT = ufbx_get_vertex_vec3(&mesh.vertex_tangent, face_corner_index);
    const ufbx_vec3 xformT = ufbx_transform_direction(&geom_to_world, rawT);
    const math::Vector n = math::ToVector(world_normal);
    const math::Vector tRaw = math::ToVector(ToFloat3(xformT));
    const math::Vector tOrtho = tRaw - (n * n.Dot<3>(tRaw));
    const float lenSq = tOrtho.LengthSq<3>();

    if (!foundation::reflect::AllFinite(lenSq) || lenSq <= 1.0e-8f)
    {
        return math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
    }

    const math::Vector tUnit = tOrtho * (1.0f / std::sqrt(lenSq));
    float handedness = 1.0f;

    if (mesh.vertex_bitangent.exists)
    {
        const ufbx_vec3 rawB = ufbx_get_vertex_vec3(&mesh.vertex_bitangent, face_corner_index);
        const ufbx_vec3 xformB = ufbx_transform_direction(&geom_to_world, rawB);
        const math::Vector b = math::ToVector(ToFloat3(xformB));
        const float dot = n.Cross(tUnit).Dot<3>(b);

        if (foundation::reflect::AllFinite(dot) && dot < 0.0f)
        {
            handedness = -1.0f;
        }
    }
    else if (mesh.vertex_tangent.values_w.count > 0u)
    {
        const uint32_t valueIndex = mesh.vertex_tangent.indices.data[face_corner_index];

        if (valueIndex < mesh.vertex_tangent.values_w.count)
        {
            const float rawW = static_cast<float>(mesh.vertex_tangent.values_w.data[valueIndex]);

            if (foundation::reflect::AllFinite(rawW) && rawW < 0.0f)
            {
                handedness = -1.0f;
            }
        }
    }

    const math::Float3 t3 = math::FromVector(tUnit);
    // negate handedness to match the flipped cooked V axis (bitangent points down the image)
    return math::Float4{ t3.x, t3.y, t3.z, -handedness };
}

vy::cook::CanonicalVertex BuildCornerVertex(const ufbx_mesh& mesh,
                                            const PartTransformContext& xform,
                                            uint32_t corner) noexcept
{
    const uint32_t posIdx = mesh.vertex_position.indices.data[corner];
    const math::Float3 worldPos = xform.WorldPositions[posIdx];

    math::Float3 worldNormal{ 0.0f, 1.0f, 0.0f };

    if (!xform.WorldNormals.empty())
    {
        const uint32_t normIdx = mesh.vertex_normal.indices.data[corner];
        worldNormal = xform.WorldNormals[normIdx];
    }

    math::Float2 uv0{ 0.0f, 0.0f };

    if (mesh.vertex_uv.exists)
    {
        const ufbx_vec2 rawUv = ufbx_get_vertex_vec2(&mesh.vertex_uv, corner);
        // flip FBX V (bottom-up) to cooked V (top-down, V = 0 at top)
        uv0 = math::Float2{ static_cast<float>(rawUv.x), 1.0f - static_cast<float>(rawUv.y) };
    }

    vy::cook::CanonicalVertex vertex{};
    vertex.Position = worldPos;
    vertex.Normal = worldNormal;
    vertex.Tangent = xform.Opts->KeepTangents
                         ? ExtractFbxTangent(mesh, xform.GeomToWorld, corner, worldNormal)
                         : math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
    vertex.Uv0 = uv0;
    return NormalizeVertexZeros(vertex);
}

void ExtractFbxPart(const ufbx_mesh& mesh,
                    const ufbx_material_list& node_materials,
                    const ufbx_mesh_part& ufbx_part,
                    std::string_view node_name,
                    const PartTransformContext& xform,
                    std::vector<uint32_t>& tri_indices,
                    PartVertexWelder& welder,
                    vy::cook::CanonicalMesh& canonical)
{
    const size_t partVertexOffsetSize = canonical.Vertices.size();
    const int32_t partVertexOffset = static_cast<int32_t>(partVertexOffsetSize);
    const int32_t partIndexOffset = static_cast<int32_t>(canonical.Indices.size());
    const size_t expectedUnique = std::min(mesh.num_vertices, ufbx_part.num_triangles * 3u);
    welder.Reset(expectedUnique);
    std::vector<uint32_t> faceOutIndices;

    for (size_t f = 0u; f < ufbx_part.num_faces; ++f)
    {
        const ufbx_face face = mesh.faces.data[ufbx_part.face_indices.data[f]];

        if (face.num_indices < 3u)
        {
            continue;
        }

        // weld each unique corner of the polygon once before triangulating so shared quad/ngon diagonals are free
        faceOutIndices.resize(face.num_indices);

        for (uint32_t k = 0u; k < face.num_indices; ++k)
        {
            const vy::cook::CanonicalVertex vertex =
                BuildCornerVertex(mesh, xform, face.index_begin + k);
            faceOutIndices[k] = welder.Insert(vertex, partVertexOffsetSize, canonical.Vertices);
        }

        const size_t maxTriIndices = static_cast<size_t>(face.num_indices - 2u) * 3u;

        if (tri_indices.size() < maxTriIndices)
        {
            tri_indices.resize(maxTriIndices);
        }

        const uint32_t numTris =
            ufbx_triangulate_face(tri_indices.data(), tri_indices.size(), &mesh, face);

        for (uint32_t t = 0u; t < numTris; ++t)
        {
            const size_t triBase = static_cast<size_t>(t) * 3u;
            const uint32_t c0 = tri_indices[triBase] - face.index_begin;
            const uint32_t c1 = tri_indices[triBase + (xform.FlipWinding ? 2u : 1u)] - face.index_begin;
            const uint32_t c2 = tri_indices[triBase + (xform.FlipWinding ? 1u : 2u)] - face.index_begin;
            canonical.Indices.push_back(faceOutIndices[c0]);
            canonical.Indices.push_back(faceOutIndices[c1]);
            canonical.Indices.push_back(faceOutIndices[c2]);
        }
    }

    const int32_t partVertexCount = static_cast<int32_t>(canonical.Vertices.size()) - partVertexOffset;
    const int32_t partIndexCount = static_cast<int32_t>(canonical.Indices.size()) - partIndexOffset;

    if (partVertexCount <= 0 || partIndexCount <= 0)
    {
        return;
    }

    // per-instance materials live on node->materials; fall back to mesh.materials per slot
    const ufbx_material* mat = nullptr;

    if (ufbx_part.index < node_materials.count && node_materials.data[ufbx_part.index] != nullptr)
    {
        mat = node_materials.data[ufbx_part.index];
    }
    else if (ufbx_part.index < mesh.materials.count && mesh.materials.data[ufbx_part.index] != nullptr)
    {
        mat = mesh.materials.data[ufbx_part.index];
    }

    std::string materialSlotName;

    if (mat != nullptr)
    {
        materialSlotName.assign(mat->name.data, mat->name.length);
    }

    const std::span<const vy::cook::CanonicalVertex> partVerts
    {
        canonical.Vertices.data() + partVertexOffset,
        static_cast<size_t>(partVertexCount),
    };

    vy::cook::CanonicalMeshPart part{};
    part.NodeName = std::string{ node_name };
    part.MaterialSlotName = std::move(materialSlotName);
    part.MaterialSlotIndex = static_cast<int32_t>(ufbx_part.index);
    part.VertexOffset = partVertexOffset;
    part.VertexCount = partVertexCount;
    part.IndexOffset = partIndexOffset;
    part.IndexCount = partIndexCount;
    part.Bounds = vy::cook::ComputeCanonicalBounds(partVerts);
    canonical.Parts.push_back(std::move(part));
}

size_t CountMatchingFbxNodes(const ufbx_scene& scene, std::string_view node_filter) noexcept
{
    size_t matchCount = 0u;

    for (size_t nodeIndex = 0u; nodeIndex < scene.nodes.count; ++nodeIndex)
    {
        const ufbx_node* node = scene.nodes.data[nodeIndex];

        if (node == nullptr || node->mesh == nullptr || CheckLodGroupAncestor(node).Skipped)
        {
            continue;
        }

        const std::string_view nodeName{ node->name.data, node->name.length };

        if (nodeName == node_filter)
        {
            ++matchCount;
        }
    }

    return matchCount;
}

void ExtractFbxNode(const ufbx_node& node,
                    std::string_view node_name,
                    const Options& options,
                    std::vector<uint32_t>& tri_indices,
                    PartVertexWelder& welder,
                    vy::cook::CanonicalMesh& canonical)
{
    const ufbx_mesh& mesh = *node.mesh;
    const ufbx_matrix geomToWorld = node.geometry_to_world;
    const ufbx_matrix normalToWorld = ufbx_matrix_for_normals(&geomToWorld);
    const double pivotOffsetX = options.NodeFilter.empty() ? 0.0 : node.node_to_world.m03;
    const double pivotOffsetY = options.NodeFilter.empty() ? 0.0 : node.node_to_world.m13;
    const double pivotOffsetZ = options.NodeFilter.empty() ? 0.0 : node.node_to_world.m23;
    std::vector<math::Float3> worldPositions(mesh.vertex_position.values.count);

    for (size_t i = 0u; i < mesh.vertex_position.values.count; ++i)
    {
        const ufbx_vec3 wp = ufbx_transform_position(&geomToWorld, mesh.vertex_position.values.data[i]);
        worldPositions[i] = math::Float3
        {
            static_cast<float>(wp.x - pivotOffsetX) * options.UnitScaleMeters,
            static_cast<float>(wp.y - pivotOffsetY) * options.UnitScaleMeters,
            static_cast<float>(wp.z - pivotOffsetZ) * options.UnitScaleMeters,
        };
    }

    std::vector<math::Float3> worldNormals;

    if (mesh.vertex_normal.exists)
    {
        worldNormals.resize(mesh.vertex_normal.values.count);

        for (size_t i = 0u; i < mesh.vertex_normal.values.count; ++i)
        {
            const ufbx_vec3 wn = ufbx_transform_direction(&normalToWorld, mesh.vertex_normal.values.data[i]);
            worldNormals[i] = NormalizeOrUp(ToFloat3(wn));
        }
    }

    const PartTransformContext xform
    {
        .GeomToWorld = geomToWorld,
        .NormalToWorld = normalToWorld,
        .FlipWinding = (MatrixDeterminant3x3(geomToWorld) < 0.0f),
        .Opts = &options,
        .WorldPositions = worldPositions,
        .WorldNormals = worldNormals,
    };

    for (size_t partIdx = 0u; partIdx < mesh.material_parts.count; ++partIdx)
    {
        const ufbx_mesh_part& ufbxPart = mesh.material_parts.data[partIdx];

        if (ufbxPart.num_triangles == 0u)
        {
            continue;
        }

        ExtractFbxPart(mesh,
                       node.materials,
                       ufbxPart,
                       node_name,
                       xform,
                       tri_indices,
                       welder,
                       canonical);
    }
}

bool ExtractFbxScene(const ufbx_scene& scene,
                     const Options& options,
                     vy::cook::CanonicalMesh& canonical)
{
    if (!options.NodeFilter.empty())
    {
        const size_t matchCount = CountMatchingFbxNodes(scene, options.NodeFilter);

        if (matchCount > 1u)
        {
            std::fprintf(stderr,
                         "VerityMeshImporter: ambiguous --node-filter '%s' matched %zu nodes\n",
                         options.NodeFilter.c_str(),
                         matchCount);
            return false;
        }
    }

    const SceneTotals totals = CountSceneTotals(scene, options);
    canonical.Parts.reserve(totals.PartCount);
    canonical.Indices.reserve(totals.IndexCount);
    canonical.Vertices.reserve(totals.EstimatedVertexCount);

    std::vector<uint32_t> triIndices(totals.MaxFaceTriangles * 3u);
    PartVertexWelder welder{};

    for (size_t nodeIndex = 0u; nodeIndex < scene.nodes.count; ++nodeIndex)
    {
        const ufbx_node* node = scene.nodes.data[nodeIndex];

        if (node == nullptr || node->mesh == nullptr)
        {
            continue;
        }

        const std::string_view nodeName{ node->name.data, node->name.length };
        const LodGroupSkipInfo lodSkip = CheckLodGroupAncestor(node);

        if (lodSkip.Skipped)
        {
            std::fprintf(stdout,
                         "skipped LOD level %zu in group '%.*s' for node '%.*s'\n",
                         lodSkip.LevelIndex,
                         static_cast<int>(lodSkip.GroupName.size()),
                         lodSkip.GroupName.data(),
                         static_cast<int>(nodeName.size()),
                         nodeName.data());
            continue;
        }

        if (!options.NodeFilter.empty() && nodeName != options.NodeFilter)
        {
            continue;
        }

        ExtractFbxNode(*node, nodeName, options, triIndices, welder, canonical);
    }

    return true;
}
} // namespace
