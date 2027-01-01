#include "SvarogMeshes.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "world/WorldTypes.hpp"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

namespace svarog
{
namespace
{
    constexpr int32_t k_GridHalfExtent = 10;
    constexpr int32_t k_CylinderSegments = 16;
    constexpr int32_t k_SphereStacks = 12;
    constexpr int32_t k_SphereSlices = 24;
    constexpr float k_PrismHalfDepth = 0.866f;

    void AddTriangle(std::vector<SceneVertex>& vertices, math::Float3 a, math::Float3 b, math::Float3 c);
    void AddQuad(std::vector<SceneVertex>& vertices,
                 const math::Float3& a,
                 const math::Float3& b,
                 const math::Float3& c,
                 const math::Float3& d);
    void AddLine(std::vector<SceneVertex>& vertices,
                 const math::Float3& start,
                 const math::Float3& end,
                 const math::Float4& color);
    void AddBox(std::vector<SceneVertex>& vertices);
    void AddPrism(std::vector<SceneVertex>& vertices);
    void AddCylinder(std::vector<SceneVertex>& vertices);
    void AddSphere(std::vector<SceneVertex>& vertices);
    void AddGrid(std::vector<SceneVertex>& vertices);
} // namespace

int32_t ShapeIndex(world::PrimitiveShape shape) noexcept
{
    switch (shape)
    {
    case world::PrimitiveShape::Prism:
        return 1;
    case world::PrimitiveShape::Cylinder:
        return 2;
    case world::PrimitiveShape::Sphere:
        return 3;
    default:
        return 0;
    }
}

SceneGeometry BuildSceneGeometry()
{
    using BuildFunction = void (*)(std::vector<SceneVertex>&);
    // same order as ShapeIndex
    constexpr BuildFunction k_Builders[k_ShapeCount]{ &AddBox, &AddPrism, &AddCylinder, &AddSphere };

    SceneGeometry geometry;

    for (int32_t shape = 0; shape < k_ShapeCount; ++shape)
    {
        const int32_t first = static_cast<int32_t>(geometry.Vertices.size());
        k_Builders[shape](geometry.Vertices);
        geometry.Shapes[shape] = VertexRange{ first, static_cast<int32_t>(geometry.Vertices.size()) - first };
    }

    const int32_t gridFirst = static_cast<int32_t>(geometry.Vertices.size());
    AddGrid(geometry.Vertices);
    geometry.Grid = VertexRange{ gridFirst, static_cast<int32_t>(geometry.Vertices.size()) - gridFirst };
    return geometry;
}

std::optional<float> RayTriangles(const math::Float3& origin,
                                  const math::Float3& direction,
                                  std::span<const SceneVertex> triangles) noexcept
{
    using math::Vector;
    constexpr float k_MinDeterminant = 1.0e-8f;

    const Vector rayOrigin = math::ToVector(origin);
    const Vector rayDirection = math::ToVector(direction);
    std::optional<float> closest;

    // Moller and Trumbore, "Fast, Minimum Storage Ray/Triangle Intersection" (1997)
    for (size_t index = 0; index + 2u < triangles.size(); index += 3u)
    {
        const Vector v0 = math::ToVector(math::Float3{ triangles[index].Position.x,
                                                       triangles[index].Position.y,
                                                       triangles[index].Position.z });
        const Vector v1 = math::ToVector(math::Float3{ triangles[index + 1u].Position.x,
                                                       triangles[index + 1u].Position.y,
                                                       triangles[index + 1u].Position.z });
        const Vector v2 = math::ToVector(math::Float3{ triangles[index + 2u].Position.x,
                                                       triangles[index + 2u].Position.y,
                                                       triangles[index + 2u].Position.z });

        const Vector edge1 = v1 - v0;
        const Vector edge2 = v2 - v0;
        const Vector pVector = rayDirection.Cross(edge2);
        const float determinant = edge1.Dot<3>(pVector);

        // a positive determinant is a front face
        if (determinant < k_MinDeterminant)
        {
            continue;
        }

        const float inverseDeterminant = 1.0f / determinant;
        const Vector tVector = rayOrigin - v0;
        const float u = tVector.Dot<3>(pVector) * inverseDeterminant;
        const Vector qVector = tVector.Cross(edge1);
        const float v = rayDirection.Dot<3>(qVector) * inverseDeterminant;
        const float t = edge2.Dot<3>(qVector) * inverseDeterminant;

        if (u < 0.0f || v < 0.0f || u + v > 1.0f || t < 0.0f)
        {
            continue;
        }

        if (!closest.has_value() || t < *closest)
        {
            closest = t;
        }
    }

    return closest;
}

namespace
{
    // every primitive is convex and centred on the origin, so the outward side fixes the winding
    void AddTriangle(std::vector<SceneVertex>& vertices, math::Float3 a, math::Float3 b, math::Float3 c)
    {
        using math::Vector;
        const Vector v0 = math::ToVector(a);
        const Vector v1 = math::ToVector(b);
        const Vector v2 = math::ToVector(c);
        Vector normal = (v1 - v0).Cross(v2 - v0).Normalize<3>();

        if (normal.Dot<3>(v0 + v1 + v2) < 0.0f)
        {
            const math::Float3 swapped = b;
            b = c;
            c = swapped;
            normal = -normal;
        }

        const math::Float3 n = math::FromVector(normal);
        const math::Float4 packedNormal{ n.x, n.y, n.z, 0.0f };
        vertices.push_back(SceneVertex{ math::Float4{ a.x, a.y, a.z, 1.0f }, packedNormal });
        vertices.push_back(SceneVertex{ math::Float4{ b.x, b.y, b.z, 1.0f }, packedNormal });
        vertices.push_back(SceneVertex{ math::Float4{ c.x, c.y, c.z, 1.0f }, packedNormal });
    }

    void AddQuad(std::vector<SceneVertex>& vertices,
                 const math::Float3& a,
                 const math::Float3& b,
                 const math::Float3& c,
                 const math::Float3& d)
    {
        AddTriangle(vertices, a, b, c);
        AddTriangle(vertices, a, c, d);
    }

    // the grid keeps its color in Normal, which the line shader reads
    void AddLine(std::vector<SceneVertex>& vertices,
                 const math::Float3& start,
                 const math::Float3& end,
                 const math::Float4& color)
    {
        vertices.push_back(SceneVertex{ math::Float4{ start.x, start.y, start.z, 1.0f }, color });
        vertices.push_back(SceneVertex{ math::Float4{ end.x, end.y, end.z, 1.0f }, color });
    }

    void AddBox(std::vector<SceneVertex>& vertices)
    {
        const math::Float3 corners[8]
        {
            { -1.0f, -1.0f, -1.0f }, {  1.0f, -1.0f, -1.0f },
            {  1.0f,  1.0f, -1.0f }, { -1.0f,  1.0f, -1.0f },
            { -1.0f, -1.0f,  1.0f }, {  1.0f, -1.0f,  1.0f },
            {  1.0f,  1.0f,  1.0f }, { -1.0f,  1.0f,  1.0f },
        };

        AddQuad(vertices, corners[0], corners[1], corners[2], corners[3]);
        AddQuad(vertices, corners[4], corners[5], corners[6], corners[7]);
        AddQuad(vertices, corners[0], corners[1], corners[5], corners[4]);
        AddQuad(vertices, corners[3], corners[2], corners[6], corners[7]);
        AddQuad(vertices, corners[0], corners[3], corners[7], corners[4]);
        AddQuad(vertices, corners[1], corners[2], corners[6], corners[5]);
    }

    void AddPrism(std::vector<SceneVertex>& vertices)
    {
        const math::Float3 corners[6]
        {
            { -1.0f, -1.0f,  k_PrismHalfDepth },
            {  1.0f, -1.0f,  k_PrismHalfDepth },
            {  0.0f, -1.0f, -k_PrismHalfDepth },
            { -1.0f,  1.0f,  k_PrismHalfDepth },
            {  1.0f,  1.0f,  k_PrismHalfDepth },
            {  0.0f,  1.0f, -k_PrismHalfDepth },
        };

        AddTriangle(vertices, corners[0], corners[1], corners[2]);
        AddTriangle(vertices, corners[3], corners[4], corners[5]);
        AddQuad(vertices, corners[0], corners[1], corners[4], corners[3]);
        AddQuad(vertices, corners[1], corners[2], corners[5], corners[4]);
        AddQuad(vertices, corners[2], corners[0], corners[3], corners[5]);
    }

    void AddCylinder(std::vector<SceneVertex>& vertices)
    {
        constexpr float k_Step = 2.0f * std::numbers::pi_v<float> / static_cast<float>(k_CylinderSegments);

        for (int32_t segment = 0; segment < k_CylinderSegments; ++segment)
        {
            const float angle0 = k_Step * static_cast<float>(segment);
            const float angle1 = k_Step * static_cast<float>(segment + 1);
            const math::Float3 bottom0{ std::cos(angle0), -1.0f, std::sin(angle0) };
            const math::Float3 bottom1{ std::cos(angle1), -1.0f, std::sin(angle1) };
            const math::Float3 top0{ bottom0.x, 1.0f, bottom0.z };
            const math::Float3 top1{ bottom1.x, 1.0f, bottom1.z };

            AddTriangle(vertices, math::Float3{ 0.0f, -1.0f, 0.0f }, bottom0, bottom1);
            AddTriangle(vertices, math::Float3{ 0.0f, 1.0f, 0.0f }, top0, top1);
            AddQuad(vertices, bottom0, bottom1, top1, top0);
        }
    }

    void AddSphere(std::vector<SceneVertex>& vertices)
    {
        const auto point = [](int32_t stack, int32_t slice)
        {
            const float phi = std::numbers::pi_v<float> * static_cast<float>(stack) /
                              static_cast<float>(k_SphereStacks);
            const float theta = 2.0f * std::numbers::pi_v<float> * static_cast<float>(slice) /
                                static_cast<float>(k_SphereSlices);
            return math::Float3
            {
                std::sin(phi) * std::cos(theta),
                std::cos(phi),
                std::sin(phi) * std::sin(theta),
            };
        };

        for (int32_t stack = 0; stack < k_SphereStacks; ++stack)
        {
            for (int32_t slice = 0; slice < k_SphereSlices; ++slice)
            {
                // the quads at the poles collapse to one triangle
                if (stack > 0)
                {
                    AddTriangle(vertices, point(stack, slice), point(stack + 1, slice), point(stack, slice + 1));
                }

                if (stack < k_SphereStacks - 1)
                {
                    AddTriangle(vertices,
                                point(stack, slice + 1),
                                point(stack + 1, slice),
                                point(stack + 1, slice + 1));
                }
            }
        }
    }

    void AddGrid(std::vector<SceneVertex>& vertices)
    {
        // linear AP1
        const math::Float4 lineColor{ 0.060f, 0.068f, 0.090f, 1.0f };
        const math::Float4 xAxisColor{ 0.420f, 0.085f, 0.060f, 1.0f };
        const math::Float4 zAxisColor{ 0.090f, 0.190f, 0.660f, 1.0f };
        const float extent = static_cast<float>(k_GridHalfExtent);

        for (int32_t line = -k_GridHalfExtent; line <= k_GridHalfExtent; ++line)
        {
            const float coordinate = static_cast<float>(line);
            AddLine(vertices,
                    math::Float3{ coordinate, 0.0f, -extent },
                    math::Float3{ coordinate, 0.0f, extent },
                    line == 0 ? zAxisColor : lineColor);
            AddLine(vertices,
                    math::Float3{ -extent, 0.0f, coordinate },
                    math::Float3{ extent, 0.0f, coordinate },
                    line == 0 ? xAxisColor : lineColor);
        }
    }
} // namespace
} // namespace svarog
