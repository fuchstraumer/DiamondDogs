#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_CANONICAL_MESH_HPP
#define DIAMOND_DOGS_VERITY_COOK_CANONICAL_MESH_HPP
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/MathReflect.hpp"
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace vy::cook
{
inline constexpr std::string_view k_CanonicalMeshPayload{ "Mesh/Canonical" };
inline constexpr uint32_t k_CanonicalMeshVersion = 1u;

/** @brief Validation or decoding failure returned when reading a DDMC Mesh/Canonical buffer. */
enum class CanonicalMeshError : uint8_t
{
    Invalid = 0,
    Success = 1,
    Truncated = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidCounts = 5,
    NonFiniteVertex = 6,
    IndexOutOfRange = 7,
    EmptyMesh = 8,
};

/** @brief Returns a stable text name for a CanonicalMeshError value. */
[[nodiscard]] std::string_view ToString(CanonicalMeshError error) noexcept;

/** @brief Single canonical vertex in right-handed +Y-up metres.
 * Uv0 uses V = 0 at the top of the image. Cooked normal maps are green-down (DirectX).
 * Bitangent is cross(Normal, Tangent.xyz) * Tangent.w and points down the image (+V).
 * Tangent.w is +/-1 when valid, or 0 when missing. */
struct CanonicalVertex
{
    math::Float3 Position{ 0.0f, 0.0f, 0.0f };
    math::Float3 Normal{ 0.0f, 1.0f, 0.0f };
    math::Float4 Tangent{ 0.0f, 0.0f, 0.0f, 0.0f };
    math::Float2 Uv0{ 0.0f, 0.0f };

    friend bool operator==(const CanonicalVertex&, const CanonicalVertex&) noexcept = default;
};

/** @brief Axis-aligned bounding box and tight bounding sphere of a mesh or part. */
struct CanonicalBounds
{
    math::Float3 Min{ 0.0f, 0.0f, 0.0f };
    math::Float3 Max{ 0.0f, 0.0f, 0.0f };
    math::Float3 SphereCenter{ 0.0f, 0.0f, 0.0f };
    float SphereRadius{ 0.0f };

    friend bool operator==(const CanonicalBounds&, const CanonicalBounds&) noexcept = default;
};

/** @brief Contiguous vertex and triangle index range belonging to one (node, material slot) sub-mesh. */
struct CanonicalMeshPart
{
    std::string NodeName;
    std::string MaterialSlotName;
    int32_t MaterialSlotIndex{ 0 };
    int32_t VertexOffset{ 0 };
    int32_t VertexCount{ 0 };
    int32_t IndexOffset{ 0 };
    int32_t IndexCount{ 0 };
    CanonicalBounds Bounds{};

    friend bool operator==(const CanonicalMeshPart&, const CanonicalMeshPart&) noexcept = default;
};

/** @brief Validated Stage 2 canonical intermediate mesh shared across all Stage 3 cook kinds. */
struct CanonicalMesh
{
    CanonicalBounds Bounds{};
    std::vector<CanonicalMeshPart> Parts;
    std::vector<CanonicalVertex> Vertices;
    std::vector<uint32_t> Indices;

    friend bool operator==(const CanonicalMesh&, const CanonicalMesh&) noexcept = default;
};

/** @brief Computes exact AABB and bounding sphere from a span of canonical vertices. */
[[nodiscard]] CanonicalBounds ComputeCanonicalBounds(std::span<const CanonicalVertex> vertices) noexcept;

/** @brief Validates finiteness, part ranges, and triangle index bounds of a CanonicalMesh. */
[[nodiscard]] CanonicalMeshError ValidateCanonicalMesh(const CanonicalMesh& mesh) noexcept;

/** @brief Serializes a validated CanonicalMesh into deterministic little-endian DDMC bytes. */
[[nodiscard]] std::vector<std::byte> WriteCanonicalMesh(const CanonicalMesh& mesh);

/** @brief Validates and parses a DDMC Mesh/Canonical byte buffer. */
[[nodiscard]] std::expected<CanonicalMesh, CanonicalMeshError> ReadCanonicalMesh(
    std::span<const std::byte> bytes);

/** @brief Preserves valid existing tangents and computes missing tangents via SIMD-batched Gram-Schmidt orthogonalization. */
void ComputeMissingTangentsSimd(std::span<CanonicalVertex> vertices,
                                std::span<const uint32_t> indices);
} // namespace vy::cook

template<>
struct foundation::reflect::Describe<vy::cook::CanonicalVertex>
{
    using T = vy::cook::CanonicalVertex;

    static constexpr std::string_view Name{ "vy.cook.CanonicalVertex" };
    static constexpr std::tuple Fields
    {
        Field<T, math::Float3>{ "Position", &T::Position },
        Field<T, math::Float3>{ "Normal", &T::Normal },
        Field<T, math::Float4>{ "Tangent", &T::Tangent },
        Field<T, math::Float2>{ "Uv0", &T::Uv0 },
    };
};

template<>
struct foundation::reflect::Describe<vy::cook::CanonicalBounds>
{
    using T = vy::cook::CanonicalBounds;

    static constexpr std::string_view Name{ "vy.cook.CanonicalBounds" };
    static constexpr std::tuple Fields
    {
        Field<T, math::Float3>{ "Min", &T::Min },
        Field<T, math::Float3>{ "Max", &T::Max },
        Field<T, math::Float3>{ "SphereCenter", &T::SphereCenter },
        Field<T, float>{ "SphereRadius", &T::SphereRadius },
    };
};

#endif // !DIAMOND_DOGS_VERITY_COOK_CANONICAL_MESH_HPP
