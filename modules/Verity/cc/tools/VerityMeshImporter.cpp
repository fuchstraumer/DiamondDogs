// Standalone child-process FBX extractor invoked by vy::cook::FbxMeshExtractKind.
// CLI: VerityMeshImporter <input.fbx> <output.ddmc> [--scale=F] [--node-filter=NAME] [--no-tangents] [--crash]
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "reflect/FiniteCheck.hpp"
#include "ufbx.h"
#include "verity/cook/CanonicalMesh.hpp"
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <ios>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace
{
struct Options
{
    std::string InputPath;
    std::string OutputPath;
    std::string NodeFilter;
    float UnitScaleMeters{ 1.0f };
    bool KeepTangents{ true };
    bool SimulateCrash{ false };
};

void TriggerCrash();
[[nodiscard]] bool ParseFloat(std::string_view text, float& out_value) noexcept;
[[nodiscard]] bool ParseArgs(int argc, char** argv, Options& out_options);
[[nodiscard]] float MatrixDeterminant3x3(const ufbx_matrix& matrix) noexcept;
[[nodiscard]] math::Float3 ToFloat3(ufbx_vec3 value) noexcept;
[[nodiscard]] math::Float3 NormalizeOrUp(const math::Float3& value) noexcept;
[[nodiscard]] math::Float4 ExtractFbxTangent(const ufbx_mesh& mesh,
                                             const ufbx_matrix& normal_matrix,
                                             size_t face_corner_index,
                                             const math::Float3& world_normal) noexcept;
[[nodiscard]] vy::cook::CanonicalVertex BuildCornerVertex(const ufbx_mesh& mesh,
                                                          const ufbx_matrix& geom_to_world,
                                                          const ufbx_matrix& normal_to_world,
                                                          uint32_t corner,
                                                          const Options& options) noexcept;
void ExtractFbxPart(const ufbx_mesh& mesh,
                    const ufbx_mesh_part& ufbx_part,
                    std::string_view node_name,
                    const ufbx_matrix& geom_to_world,
                    const ufbx_matrix& normal_to_world,
                    bool flip_winding,
                    const Options& options,
                    std::vector<uint32_t>& tri_indices,
                    vy::cook::CanonicalMesh& canonical);
void ExtractFbxScene(const ufbx_scene& scene,
                     const Options& options,
                     vy::cook::CanonicalMesh& canonical);
} // namespace

int main(int argc, char** argv)
{
    Options options;

    if (!ParseArgs(argc, argv, options))
    {
        std::fputs(
            "Usage: VerityMeshImporter <input.fbx> <output.ddmc> [--scale=F] [--node-filter=NAME] [--no-tangents] [--crash]\n",
            stderr);
        return 1;
    }

    if (options.SimulateCrash)
    {
        TriggerCrash();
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
        std::fprintf(stderr, "VerityMeshImporter: ufbx_load_file failed: %s\n", error.description.data);
        return 2;
    }

    vy::cook::CanonicalMesh canonical{};
    ExtractFbxScene(*scene, options, canonical);
    ufbx_free_scene(scene);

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
void TriggerCrash()
{
    std::fputs("VerityMeshImporter: simulating unhandled crash\n", stderr);
    std::fflush(stderr);
    volatile int* target = nullptr;
    *target = 1;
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

        if (arg == "--crash")
        {
            out_options.SimulateCrash = true;
        }
        else if (arg == "--no-tangents")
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

math::Float4 ExtractFbxTangent(const ufbx_mesh& mesh,
                               const ufbx_matrix& normal_matrix,
                               size_t face_corner_index,
                               const math::Float3& world_normal) noexcept
{
    if (!mesh.vertex_tangent.exists)
    {
        return math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
    }

    const ufbx_vec3 rawT = ufbx_get_vertex_vec3(&mesh.vertex_tangent, face_corner_index);
    const ufbx_vec3 xformT = ufbx_transform_direction(&normal_matrix, rawT);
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
        const ufbx_vec3 xformB = ufbx_transform_direction(&normal_matrix, rawB);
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
    return math::Float4{ t3.x, t3.y, t3.z, handedness };
}

vy::cook::CanonicalVertex BuildCornerVertex(const ufbx_mesh& mesh,
                                            const ufbx_matrix& geom_to_world,
                                            const ufbx_matrix& normal_to_world,
                                            uint32_t corner,
                                            const Options& options) noexcept
{
    const ufbx_vec3 rawPos = ufbx_get_vertex_vec3(&mesh.vertex_position, corner);
    const ufbx_vec3 worldPos = ufbx_transform_position(&geom_to_world, rawPos);

    math::Float3 worldNormal{ 0.0f, 1.0f, 0.0f };

    if (mesh.vertex_normal.exists)
    {
        const ufbx_vec3 rawN = ufbx_get_vertex_vec3(&mesh.vertex_normal, corner);
        const ufbx_vec3 xformN = ufbx_transform_direction(&normal_to_world, rawN);
        worldNormal = NormalizeOrUp(ToFloat3(xformN));
    }

    math::Float2 uv0{ 0.0f, 0.0f };

    if (mesh.vertex_uv.exists)
    {
        const ufbx_vec2 rawUv = ufbx_get_vertex_vec2(&mesh.vertex_uv, corner);
        uv0 = math::Float2{ static_cast<float>(rawUv.x), static_cast<float>(rawUv.y) };
    }

    vy::cook::CanonicalVertex vertex{};
    vertex.Position = math::Float3
    {
        static_cast<float>(worldPos.x) * options.UnitScaleMeters,
        static_cast<float>(worldPos.y) * options.UnitScaleMeters,
        static_cast<float>(worldPos.z) * options.UnitScaleMeters,
    };
    vertex.Normal = worldNormal;
    vertex.Tangent = options.KeepTangents
                         ? ExtractFbxTangent(mesh, normal_to_world, corner, worldNormal)
                         : math::Float4{ 0.0f, 0.0f, 0.0f, 0.0f };
    vertex.Uv0 = uv0;
    return vertex;
}

void ExtractFbxPart(const ufbx_mesh& mesh,
                    const ufbx_mesh_part& ufbx_part,
                    std::string_view node_name,
                    const ufbx_matrix& geom_to_world,
                    const ufbx_matrix& normal_to_world,
                    bool flip_winding,
                    const Options& options,
                    std::vector<uint32_t>& tri_indices,
                    vy::cook::CanonicalMesh& canonical)
{
    const int32_t partVertexOffset = static_cast<int32_t>(canonical.Vertices.size());
    const int32_t partIndexOffset = static_cast<int32_t>(canonical.Indices.size());

    for (size_t f = 0u; f < ufbx_part.num_faces; ++f)
    {
        const ufbx_face face = mesh.faces.data[ufbx_part.face_indices.data[f]];

        if (face.num_indices < 3u)
        {
            continue;
        }

        const size_t maxTriIndices = (face.num_indices - 2u) * 3u;

        if (tri_indices.size() < maxTriIndices)
        {
            tri_indices.resize(maxTriIndices);
        }

        const uint32_t numTris =
            ufbx_triangulate_face(tri_indices.data(), tri_indices.size(), &mesh, face);

        for (uint32_t t = 0u; t < numTris; ++t)
        {
            const uint32_t c0 = tri_indices[static_cast<size_t>(t * 3u)];
            const uint32_t c1 = tri_indices[static_cast<size_t>((t * 3u) + (flip_winding ? 2u : 1u))];
            const uint32_t c2 = tri_indices[static_cast<size_t>((t * 3u) + (flip_winding ? 1u : 2u))];
            const uint32_t corners[3]{ c0, c1, c2 };

            for (const uint32_t corner : corners)
            {
                const uint32_t outIndex = static_cast<uint32_t>(canonical.Vertices.size());
                canonical.Vertices.push_back(
                    BuildCornerVertex(mesh, geom_to_world, normal_to_world, corner, options));
                canonical.Indices.push_back(outIndex);
            }
        }
    }

    const int32_t partVertexCount = static_cast<int32_t>(canonical.Vertices.size()) - partVertexOffset;
    const int32_t partIndexCount = static_cast<int32_t>(canonical.Indices.size()) - partIndexOffset;

    if (partVertexCount <= 0 || partIndexCount <= 0)
    {
        return;
    }

    std::string materialSlotName;

    if (ufbx_part.index < mesh.materials.count && mesh.materials.data[ufbx_part.index] != nullptr)
    {
        const ufbx_material* mat = mesh.materials.data[ufbx_part.index];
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

void ExtractFbxScene(const ufbx_scene& scene,
                     const Options& options,
                     vy::cook::CanonicalMesh& canonical)
{
    std::vector<uint32_t> triIndices;

    for (size_t nodeIndex = 0u; nodeIndex < scene.nodes.count; ++nodeIndex)
    {
        const ufbx_node* node = scene.nodes.data[nodeIndex];

        if (node == nullptr || node->mesh == nullptr)
        {
            continue;
        }

        const std::string_view nodeName{ node->name.data, node->name.length };

        if (!options.NodeFilter.empty() && nodeName != options.NodeFilter)
        {
            continue;
        }

        const ufbx_mesh& mesh = *node->mesh;
        const ufbx_matrix geomToWorld = node->geometry_to_world;
        const ufbx_matrix normalToWorld = ufbx_matrix_for_normals(&geomToWorld);
        const bool flipWinding = (MatrixDeterminant3x3(geomToWorld) < 0.0f);

        for (size_t partIdx = 0u; partIdx < mesh.material_parts.count; ++partIdx)
        {
            const ufbx_mesh_part& ufbxPart = mesh.material_parts.data[partIdx];

            if (ufbxPart.num_triangles == 0u)
            {
                continue;
            }

            ExtractFbxPart(mesh,
                           ufbxPart,
                           nodeName,
                           geomToWorld,
                           normalToWorld,
                           flipWinding,
                           options,
                           triIndices,
                           canonical);
        }
    }
}
} // namespace
