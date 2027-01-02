#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_MESH_COOK_KINDS_HPP
#define DIAMOND_DOGS_VERITY_COOK_MESH_COOK_KINDS_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <array>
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
inline constexpr std::string_view k_CookedMeshPayload{ "Mesh/Cooked" };
inline constexpr uint32_t k_CookedMeshVersion = 1u;
inline constexpr uint32_t k_MeshoptimizerVersionPin = 1030u; // meshoptimizer 1.3

/** @brief Validation or decoding failure returned when reading a DDMK Mesh/Cooked buffer. */
enum class CookedMeshError : uint8_t
{
    Invalid = 0,
    Success = 1,
    Truncated = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidCounts = 5,
    NonFiniteData = 6,
    IndexOutOfRange = 7,
    EmptyMesh = 8,
};

/** @brief Returns a stable text name for a CookedMeshError value. */
[[nodiscard]] std::string_view ToString(CookedMeshError error) noexcept;

/** @brief Single meshlet cluster with culling sphere and normal cone bounds. */
struct CookedMeshlet
{
    uint32_t VertexOffset{ 0u };
    uint32_t TriangleOffset{ 0u };
    uint32_t VertexCount{ 0u };
    uint32_t TriangleCount{ 0u };
    math::Float3 SphereCenter{ 0.0f, 0.0f, 0.0f };
    float SphereRadius{ 0.0f };
    math::Float3 ConeApex{ 0.0f, 0.0f, 0.0f };
    math::Float3 ConeAxis{ 0.0f, 0.0f, 0.0f };
    float ConeCutoff{ 1.0f };

    friend bool operator==(const CookedMeshlet&, const CookedMeshlet&) noexcept = default;
};

/** @brief One level of detail inside a CookedMeshPart. */
struct CookedLod
{
    int32_t IndexOffset{ 0 };
    int32_t IndexCount{ 0 };
    /** @brief Deviation from LOD 0 in metres. */
    float SimplificationError{ 0.0f };
    int32_t MeshletOffset{ 0 };
    int32_t MeshletCount{ 0 };

    friend bool operator==(const CookedLod&, const CookedLod&) noexcept = default;
};

/** @brief Per-(node, material slot) sub-mesh inside a CookedMesh with LODs and meshlets. */
struct CookedMeshPart
{
    std::string NodeName;
    std::string MaterialSlotName;
    int32_t MaterialSlotIndex{ 0 };
    int32_t VertexOffset{ 0 };
    int32_t VertexCount{ 0 };
    CanonicalBounds Bounds{};
    std::vector<CookedLod> Lods;

    friend bool operator==(const CookedMeshPart&, const CookedMeshPart&) noexcept = default;
};

/** @brief Renderer-shaped Stage 3 cooked mesh containing optimized vertices, LODs, and meshlets. */
struct CookedMesh
{
    CanonicalBounds Bounds{};
    std::vector<CookedMeshPart> Parts;
    std::vector<CanonicalVertex> Vertices;
    std::vector<uint32_t> Indices;
    std::vector<CookedMeshlet> Meshlets;
    std::vector<uint32_t> MeshletVertices;
    std::vector<uint8_t> MeshletTriangles;

    friend bool operator==(const CookedMesh&, const CookedMesh&) noexcept = default;
};

/** @brief Validates finiteness, counts, and index ranges of a CookedMesh. */
[[nodiscard]] CookedMeshError ValidateCookedMesh(const CookedMesh& mesh) noexcept;

/** @brief Serializes a validated CookedMesh into deterministic little-endian DDMK bytes. */
[[nodiscard]] std::vector<std::byte> WriteCookedMesh(const CookedMesh& mesh);

/** @brief Validates and parses a DDMK Mesh/Cooked byte buffer. */
[[nodiscard]] std::expected<CookedMesh, CookedMeshError> ReadCookedMesh(std::span<const std::byte> bytes);

/** @brief Parameters for vy.MeshOptimize. */
struct MeshOptimizeParams
{
    bool GenerateTangents{ true };
    float DebrisRelativeSize{ 0.001f };
    float OverdrawThreshold{ 1.05f };
};

/** @brief Parameters for vy.MeshBuildLods. */
struct MeshBuildLodsParams
{
    int32_t LodCount{ 3 };
    float TargetRatio{ 0.5f };
    float MaxError{ 0.02f };
};

/** @brief Parameters for vy.MeshBuildMeshlets. */
struct MeshBuildMeshletsParams
{
    int32_t MaxVertices{ 64 };
    int32_t MaxTriangles{ 124 };
    float ConeWeight{ 0.25f };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::CookedMeshlet>
{
    using T = vy::cook::CookedMeshlet;

    static constexpr std::string_view Name = "vy.cook.CookedMeshlet";
    static constexpr std::tuple Fields
    {
        Field<T, uint32_t>{ "VertexOffset", &T::VertexOffset },
        Field<T, uint32_t>{ "TriangleOffset", &T::TriangleOffset },
        Field<T, uint32_t>{ "VertexCount", &T::VertexCount },
        Field<T, uint32_t>{ "TriangleCount", &T::TriangleCount },
        Field<T, math::Float3>{ "SphereCenter", &T::SphereCenter },
        Field<T, float>{ "SphereRadius", &T::SphereRadius },
        Field<T, math::Float3>{ "ConeApex", &T::ConeApex },
        Field<T, math::Float3>{ "ConeAxis", &T::ConeAxis },
        Field<T, float>{ "ConeCutoff", &T::ConeCutoff },
    };
};

template<>
struct Describe<vy::cook::MeshOptimizeParams>
{
    using T = vy::cook::MeshOptimizeParams;

    static constexpr std::string_view Name = "vy.cook.MeshOptimizeParams";
    static constexpr std::tuple Fields
    {
        Field<T, bool>{ "GenerateTangents", &T::GenerateTangents },
        Field<T, float>{ "DebrisRelativeSize",
                         &T::DebrisRelativeSize,
                         FieldMetadata{ .Range = FieldRange{ 0.0, 0.25 } } },
        Field<T, float>{ "OverdrawThreshold",
                         &T::OverdrawThreshold,
                         FieldMetadata{ .Range = FieldRange{ 1.0, 3.0 } } },
    };
};

template<>
struct Describe<vy::cook::MeshBuildLodsParams>
{
    using T = vy::cook::MeshBuildLodsParams;

    static constexpr std::string_view Name = "vy.cook.MeshBuildLodsParams";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "LodCount",
                           &T::LodCount,
                           FieldMetadata{ .Range = FieldRange{ 1.0, 4.0 } } },
        Field<T, float>{ "TargetRatio",
                         &T::TargetRatio,
                         FieldMetadata{ .Range = FieldRange{ 0.1, 0.9 } } },
        Field<T, float>{ "MaxError",
                         &T::MaxError,
                         FieldMetadata{ .Range = FieldRange{ 1.0e-5, 1.0 } } },
    };
};

template<>
struct Describe<vy::cook::MeshBuildMeshletsParams>
{
    using T = vy::cook::MeshBuildMeshletsParams;

    static constexpr std::string_view Name = "vy.cook.MeshBuildMeshletsParams";
    static constexpr std::tuple Fields
    {
        Field<T, int32_t>{ "MaxVertices",
                           &T::MaxVertices,
                           FieldMetadata{ .Range = FieldRange{ 16.0, 64.0 } } },
        Field<T, int32_t>{ "MaxTriangles",
                           &T::MaxTriangles,
                           FieldMetadata{ .Range = FieldRange{ 16.0, 124.0 } } },
        Field<T, float>{ "ConeWeight",
                         &T::ConeWeight,
                         FieldMetadata{ .Range = FieldRange{ 0.0, 1.0 } } },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Welds vertices, removes degenerates/debris, fills missing tangents via SIMD, and runs meshoptimizer passes. */
struct MeshOptimizeKind
{
    static constexpr std::string_view Name{ "vy.MeshOptimize" };
    static constexpr uint32_t Version{ (k_MeshoptimizerVersionPin * 100u) + 4u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MeshOptimizeParams>() };
    using Params = MeshOptimizeParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Mesh", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_CanonicalMeshPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Mesh", cc::ArtifactKind::CpuBytes, k_CanonicalMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for optimizing a DDMC mesh. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Optimizes a DDMC Mesh/Canonical artifact on a worker thread and writes a new DDMC artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};

/** @brief Builds a deterministic LOD chain per part from an optimized Mesh/Canonical into DDMK Mesh/Cooked. */
struct MeshBuildLodsKind
{
    static constexpr std::string_view Name{ "vy.MeshBuildLods" };
    static constexpr uint32_t Version{ (k_MeshoptimizerVersionPin * 100u) + 2u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MeshBuildLodsParams>() };
    using Params = MeshBuildLodsParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Mesh", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_CanonicalMeshPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Cooked", cc::ArtifactKind::CpuBytes, k_CookedMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for building mesh LODs. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Simplifies the mesh into a LOD chain on a worker thread and writes a DDMK Mesh/Cooked artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};

/** @brief Builds bounded meshlets and normal-cone culling bounds for every part and LOD of a DDMK Mesh/Cooked. */
struct MeshBuildMeshletsKind
{
    static constexpr std::string_view Name{ "vy.MeshBuildMeshlets" };
    static constexpr uint32_t Version{ (k_MeshoptimizerVersionPin * 100u) + 1u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MeshBuildMeshletsParams>() };
    using Params = MeshBuildMeshletsParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Cooked", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_CookedMeshPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Cooked", cc::ArtifactKind::CpuBytes, k_CookedMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for building meshlets. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Populates meshlet clusters and bounds on a worker thread and writes a DDMK Mesh/Cooked artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_MESH_COOK_KINDS_HPP
