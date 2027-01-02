#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_RUNTIME_MESH_HPP
#define DIAMOND_DOGS_VERITY_COOK_RUNTIME_MESH_HPP
#include "math/MathStorage.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace vy::cook
{
struct CookedMesh;

inline constexpr std::string_view k_RuntimeMeshPayload{ "Mesh/Runtime" };
inline constexpr uint32_t k_RuntimeMeshVersion = 1u;
inline constexpr uint32_t k_RuntimeMeshAlignment = 16u;
inline constexpr uint32_t k_RuntimeMeshSectionCount = 11u;
inline constexpr uint32_t k_MaxMeshletVertices = 64u;
inline constexpr uint32_t k_MaxMeshletTriangles = 124u;
inline constexpr uint32_t k_MaxQuantizedPositionSteps = 65534u;
inline constexpr uint32_t k_MaxIndex16VertexCount = 65536u;
inline constexpr float k_DefaultMaxPositionStep = 1.0f / 2048.0f;
inline constexpr float k_MaxQuantizedUvExtent = 8.0f;

// Tangent uint16_t bit layout (shared with Part B runtime shader decoder):
//   bits  0..14 (0x7FFFu): angle in [0, 2*pi) around the decoded normal from Duff b1.
//   bit   15    (0x8000u): handedness sign (0 = +1.0f, 1 = -1.0f).
inline constexpr uint16_t k_TangentAngleMask = 0x7FFFu;
inline constexpr uint16_t k_TangentSignBit = 0x8000u;
inline constexpr uint32_t k_TangentAngleSteps = 32768u;

namespace runtime_section
{
inline constexpr int32_t k_Parts = 0;
inline constexpr int32_t k_Lods = 1;
inline constexpr int32_t k_Meshlets = 2;
inline constexpr int32_t k_Positions = 3;
inline constexpr int32_t k_Attributes = 4;
inline constexpr int32_t k_Indices16 = 5;
inline constexpr int32_t k_Indices32 = 6;
inline constexpr int32_t k_MeshletVertices16 = 7;
inline constexpr int32_t k_MeshletVertices32 = 8;
inline constexpr int32_t k_MeshletTriangles = 9;
inline constexpr int32_t k_Names = 10;
} // namespace runtime_section

/** @brief Selects which draw-path sections are emitted into a DDMR runtime mesh. */
enum class MeshDrawPath : uint8_t
{
    Invalid = 0,
    Meshlets = 1,
    Indexed = 2,
    Both = 3,
};

/** @brief Returns a stable text name for a MeshDrawPath value. */
[[nodiscard]] std::string_view ToString(MeshDrawPath path) noexcept;

/** @brief Validation or packing failure returned for DDMR Mesh/Runtime buffers. */
enum class RuntimeMeshError : uint8_t
{
    Invalid = 0,
    Success = 1,
    Truncated = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidHeader = 5,
    MisalignedSection = 6,
    SectionOutOfBounds = 7,
    InvalidSectionSize = 8,
    InvalidCounts = 9,
    NonFiniteData = 10,
    IndexOutOfRange = 11,
    MeshletLimitExceeded = 12,
    PositionQuantizationOverflow = 13,
    EmptyMesh = 14,
};

/** @brief Returns a stable text name for a RuntimeMeshError value. */
[[nodiscard]] std::string_view ToString(RuntimeMeshError error) noexcept;

/** @brief Mesh-wide flags stored in RuntimeMeshHeader::Flags. */
enum class RuntimeMeshFlags : uint32_t
{
    Invalid = 0u,
    FullVertexLayout = 1u << 0u,
    HasMeshlets = 1u << 1u,
    HasIndexed = 1u << 2u,
};

[[nodiscard]] constexpr RuntimeMeshFlags operator|(RuntimeMeshFlags lhs, RuntimeMeshFlags rhs) noexcept
{
    return static_cast<RuntimeMeshFlags>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
}

[[nodiscard]] constexpr RuntimeMeshFlags operator&(RuntimeMeshFlags lhs, RuntimeMeshFlags rhs) noexcept
{
    return static_cast<RuntimeMeshFlags>(static_cast<uint32_t>(lhs) & static_cast<uint32_t>(rhs));
}

/** @brief Per-part flags stored in RuntimePartRecord::Flags. */
enum class RuntimePartFlags : uint32_t
{
    Invalid = 0u,
    Index32Bit = 1u << 0u,
    NoTangents = 1u << 1u,
};

[[nodiscard]] constexpr RuntimePartFlags operator|(RuntimePartFlags lhs, RuntimePartFlags rhs) noexcept
{
    return static_cast<RuntimePartFlags>(static_cast<uint32_t>(lhs) | static_cast<uint32_t>(rhs));
}

[[nodiscard]] constexpr RuntimePartFlags operator&(RuntimePartFlags lhs, RuntimePartFlags rhs) noexcept
{
    return static_cast<RuntimePartFlags>(static_cast<uint32_t>(lhs) & static_cast<uint32_t>(rhs));
}

/** @brief Fixed DDMR v1 file header placed at byte offset 0. */
struct RuntimeMeshHeader
{
    uint8_t Magic[4]{ 'D', 'D', 'M', 'R' };
    uint32_t Version{ k_RuntimeMeshVersion };
    uint32_t HeaderBytes{ 0u };
    uint32_t Flags{ 0u };
    float Origin[3]{ 0.0f, 0.0f, 0.0f };
    float Step{ 0.0f };
    float BoundsMin[3]{ 0.0f, 0.0f, 0.0f };
    float BoundsMax[3]{ 0.0f, 0.0f, 0.0f };
    uint32_t SectionCount{ k_RuntimeMeshSectionCount };
    uint32_t Reserved{ 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeMeshHeader>);
static_assert(sizeof(RuntimeMeshHeader) == 64u);
static_assert(offsetof(RuntimeMeshHeader, Magic) == 0u);
static_assert(offsetof(RuntimeMeshHeader, Version) == 4u);
static_assert(offsetof(RuntimeMeshHeader, HeaderBytes) == 8u);
static_assert(offsetof(RuntimeMeshHeader, Flags) == 12u);
static_assert(offsetof(RuntimeMeshHeader, Origin) == 16u);
static_assert(offsetof(RuntimeMeshHeader, Step) == 28u);
static_assert(offsetof(RuntimeMeshHeader, BoundsMin) == 32u);
static_assert(offsetof(RuntimeMeshHeader, BoundsMax) == 44u);
static_assert(offsetof(RuntimeMeshHeader, SectionCount) == 56u);
static_assert(offsetof(RuntimeMeshHeader, Reserved) == 60u);

/** @brief Section table descriptor specifying byte offset, byte size, and element count. */
struct RuntimeSectionEntry
{
    uint64_t Offset{ 0u };
    uint32_t ByteSize{ 0u };
    uint32_t Count{ 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeSectionEntry>);
static_assert(sizeof(RuntimeSectionEntry) == 16u);
static_assert(offsetof(RuntimeSectionEntry, Offset) == 0u);
static_assert(offsetof(RuntimeSectionEntry, ByteSize) == 8u);
static_assert(offsetof(RuntimeSectionEntry, Count) == 12u);

/** @brief Wire record describing one sub-mesh part and its per-part UV quantization box. */
struct RuntimePartRecord
{
    uint32_t Flags{ 0u };
    uint32_t MaterialSlotIndex{ 0u };
    uint32_t VertexOffset{ 0u };
    uint32_t VertexCount{ 0u };
    uint32_t FirstLod{ 0u };
    uint32_t LodCount{ 0u };
    float UvOrigin[2]{ 0.0f, 0.0f };
    float UvExtent[2]{ 0.0f, 0.0f };
    float BoundsMin[3]{ 0.0f, 0.0f, 0.0f };
    float BoundsMax[3]{ 0.0f, 0.0f, 0.0f };
};

static_assert(std::is_trivially_copyable_v<RuntimePartRecord>);
static_assert(sizeof(RuntimePartRecord) == 64u);
static_assert(offsetof(RuntimePartRecord, Flags) == 0u);
static_assert(offsetof(RuntimePartRecord, MaterialSlotIndex) == 4u);
static_assert(offsetof(RuntimePartRecord, VertexOffset) == 8u);
static_assert(offsetof(RuntimePartRecord, VertexCount) == 12u);
static_assert(offsetof(RuntimePartRecord, FirstLod) == 16u);
static_assert(offsetof(RuntimePartRecord, LodCount) == 20u);
static_assert(offsetof(RuntimePartRecord, UvOrigin) == 24u);
static_assert(offsetof(RuntimePartRecord, UvExtent) == 32u);
static_assert(offsetof(RuntimePartRecord, BoundsMin) == 40u);
static_assert(offsetof(RuntimePartRecord, BoundsMax) == 52u);

/** @brief Wire record describing one LOD level inside a RuntimePartRecord. */
struct RuntimeLodRecord
{
    uint32_t FirstIndex{ 0u };
    uint32_t IndexCount{ 0u };
    uint32_t FirstMeshlet{ 0u };
    uint32_t MeshletCount{ 0u };
    float SimplificationError{ 0.0f };
    uint32_t Reserved{ 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeLodRecord>);
static_assert(sizeof(RuntimeLodRecord) == 24u);
static_assert(offsetof(RuntimeLodRecord, FirstIndex) == 0u);
static_assert(offsetof(RuntimeLodRecord, IndexCount) == 4u);
static_assert(offsetof(RuntimeLodRecord, FirstMeshlet) == 8u);
static_assert(offsetof(RuntimeLodRecord, MeshletCount) == 12u);
static_assert(offsetof(RuntimeLodRecord, SimplificationError) == 16u);
static_assert(offsetof(RuntimeLodRecord, Reserved) == 20u);

/** @brief Compact 32-byte meshlet record with bounds computed from decoded vertex positions. */
struct RuntimeMeshletRecord
{
    float Center[3]{ 0.0f, 0.0f, 0.0f };
    float Radius{ 0.0f };
    int8_t ConeAxis[3]{ 0, 0, 0 };
    int8_t ConeCutoff{ 127 };
    uint32_t VertexOffset{ 0u };
    uint32_t FirstTriangle{ 0u };
    uint8_t VertexCount{ 0u };
    uint8_t TriangleCount{ 0u };
    uint16_t PartIndex{ 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeMeshletRecord>);
static_assert(sizeof(RuntimeMeshletRecord) == 32u);
static_assert(offsetof(RuntimeMeshletRecord, Center) == 0u);
static_assert(offsetof(RuntimeMeshletRecord, Radius) == 12u);
static_assert(offsetof(RuntimeMeshletRecord, ConeAxis) == 16u);
static_assert(offsetof(RuntimeMeshletRecord, ConeCutoff) == 19u);
static_assert(offsetof(RuntimeMeshletRecord, VertexOffset) == 20u);
static_assert(offsetof(RuntimeMeshletRecord, FirstTriangle) == 24u);
static_assert(offsetof(RuntimeMeshletRecord, VertexCount) == 28u);
static_assert(offsetof(RuntimeMeshletRecord, TriangleCount) == 29u);
static_assert(offsetof(RuntimeMeshletRecord, PartIndex) == 30u);

/** @brief Quantized vertex position relative to mesh-wide Origin and power-of-two Step (8 bytes). */
struct RuntimeQuantizedPosition
{
    uint16_t X{ 0u };
    uint16_t Y{ 0u };
    uint16_t Z{ 0u };
    uint16_t Spare{ 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeQuantizedPosition>);
static_assert(sizeof(RuntimeQuantizedPosition) == 8u);
static_assert(offsetof(RuntimeQuantizedPosition, X) == 0u);
static_assert(offsetof(RuntimeQuantizedPosition, Y) == 2u);
static_assert(offsetof(RuntimeQuantizedPosition, Z) == 4u);
static_assert(offsetof(RuntimeQuantizedPosition, Spare) == 6u);

/** @brief Quantized vertex attributes using octahedral normal, packed tangent, and per-part UV (12 bytes). */
struct RuntimeQuantizedAttributes
{
    int16_t NormalOct[2]{ 0, 0 };
    uint16_t Tangent{ 0u };
    uint16_t Spare{ 0u };
    uint16_t Uv[2]{ 0u, 0u };
};

static_assert(std::is_trivially_copyable_v<RuntimeQuantizedAttributes>);
static_assert(sizeof(RuntimeQuantizedAttributes) == 12u);
static_assert(offsetof(RuntimeQuantizedAttributes, NormalOct) == 0u);
static_assert(offsetof(RuntimeQuantizedAttributes, Tangent) == 4u);
static_assert(offsetof(RuntimeQuantizedAttributes, Spare) == 6u);
static_assert(offsetof(RuntimeQuantizedAttributes, Uv) == 8u);

/** @brief Full-precision vertex position fallback (12 bytes). */
struct RuntimeFullPosition
{
    float X{ 0.0f };
    float Y{ 0.0f };
    float Z{ 0.0f };
};

static_assert(std::is_trivially_copyable_v<RuntimeFullPosition>);
static_assert(sizeof(RuntimeFullPosition) == 12u);
static_assert(offsetof(RuntimeFullPosition, X) == 0u);
static_assert(offsetof(RuntimeFullPosition, Y) == 4u);
static_assert(offsetof(RuntimeFullPosition, Z) == 8u);

/** @brief Full-UV vertex attribute fallback with octahedral normal and packed tangent (16 bytes). */
struct RuntimeFullAttributes
{
    int16_t NormalOct[2]{ 0, 0 };
    uint16_t Tangent{ 0u };
    uint16_t Spare{ 0u };
    float Uv[2]{ 0.0f, 0.0f };
};

static_assert(std::is_trivially_copyable_v<RuntimeFullAttributes>);
static_assert(sizeof(RuntimeFullAttributes) == 16u);
static_assert(offsetof(RuntimeFullAttributes, NormalOct) == 0u);
static_assert(offsetof(RuntimeFullAttributes, Tangent) == 4u);
static_assert(offsetof(RuntimeFullAttributes, Spare) == 6u);
static_assert(offsetof(RuntimeFullAttributes, Uv) == 8u);

/** @brief Options controlling DDMR v1 packing from a DDMK CookedMesh. */
struct RuntimeMeshPackOptions
{
    MeshDrawPath DrawPath{ MeshDrawPath::Both };
    float MaxPositionStep{ k_DefaultMaxPositionStep };
    float StepOverride{ 0.0f };
};

/** @brief Serialized DDMR bytes and any non-fatal packing warnings (e.g. 32-bit index fallback). */
struct RuntimeMeshPackResult
{
    std::vector<std::byte> Bytes;
    std::vector<std::string> Warnings;
};

/** @brief Decoded owning view of a validated DDMR v1 runtime mesh file. */
struct RuntimeMesh
{
    RuntimeMeshHeader Header{};
    std::array<RuntimeSectionEntry, k_RuntimeMeshSectionCount> Sections{};
    std::vector<RuntimePartRecord> Parts;
    std::vector<RuntimeLodRecord> Lods;
    std::vector<RuntimeMeshletRecord> Meshlets;
    std::vector<RuntimeQuantizedPosition> QuantizedPositions;
    std::vector<RuntimeQuantizedAttributes> QuantizedAttributes;
    std::vector<RuntimeFullPosition> FullPositions;
    std::vector<RuntimeFullAttributes> FullAttributes;
    std::vector<uint16_t> Indices16;
    std::vector<uint32_t> Indices32;
    std::vector<uint16_t> MeshletVertices16;
    std::vector<uint32_t> MeshletVertices32;
    std::vector<uint32_t> MeshletTriangles;
    std::vector<std::string> PartNodeNames;
    std::vector<std::string> PartMaterialSlotNames;
};

/** @brief Returns true when the quantized integer octahedral coordinate lies in the upper hemisphere. */
[[nodiscard]] bool IsOctahedralUpperHemisphere(const int16_t oct[2]) noexcept;

/** @brief Encodes a unit normal into signed 16-bit octahedral coordinates in [-32767, 32767]. */
void EncodeOctahedralNormal(math::Float3 normal, int16_t out_oct[2]) noexcept;

/** @brief Decodes signed 16-bit octahedral coordinates using the integer sign check for z >= 0. */
[[nodiscard]] math::Float3 DecodeOctahedralNormal(const int16_t oct[2]) noexcept;

/** @brief Builds the branchless Duff et al. (2017) orthonormal basis from a decoded normal. */
void BuildDuffBasis(math::Float3 decoded_normal,
                    bool positive_z,
                    math::Float3& out_b1,
                    math::Float3& out_b2) noexcept;

/** @brief Encodes a tangent angle (15 bits) and handedness sign (MSB) relative to the decoded normal basis. */
[[nodiscard]] uint16_t EncodeTangentFrame(math::Float4 tangent, const int16_t normal_oct[2]) noexcept;

/** @brief Decodes a packed tangent uint16_t back into a unit tangent xyz and +/-1 handedness w. */
[[nodiscard]] math::Float4 DecodeTangentFrame(uint16_t packed, const int16_t normal_oct[2]) noexcept;

/** @brief Packs three 6-bit local meshlet triangle indices into bits 0..17 of a uint32_t. */
[[nodiscard]] constexpr uint32_t PackMeshletTriangle(uint32_t v0, uint32_t v1, uint32_t v2) noexcept
{
    return (v0 & 0x3Fu) | ((v1 & 0x3Fu) << 6u) | ((v2 & 0x3Fu) << 12u);
}

/** @brief Unpacks three 6-bit local meshlet triangle indices from bits 0..17 of a uint32_t. */
constexpr void UnpackMeshletTriangle(uint32_t packed,
                                     uint32_t& out_v0,
                                     uint32_t& out_v1,
                                     uint32_t& out_v2) noexcept
{
    out_v0 = packed & 0x3Fu;
    out_v1 = (packed >> 6u) & 0x3Fu;
    out_v2 = (packed >> 12u) & 0x3Fu;
}

/** @brief Returns true when value is finite, positive, and an exact power of two. */
[[nodiscard]] bool IsPowerOfTwoPositive(float value) noexcept;

/** @brief Computes the snapped mesh-wide Origin and power-of-two Step fitting bounds in 65,534 steps. */
[[nodiscard]] bool ComputeRuntimePositionQuantization(math::Float3 bounds_min,
                                                      math::Float3 bounds_max,
                                                      float step_override,
                                                      math::Float3& out_origin,
                                                      float& out_step) noexcept;

/** @brief Packs a validated DDMK CookedMesh into deterministic 16-byte-aligned DDMR v1 bytes. */
[[nodiscard]] std::expected<RuntimeMeshPackResult, RuntimeMeshError> PackRuntimeMesh(
    const CookedMesh& cooked,
    const RuntimeMeshPackOptions& options);

/** @brief Validates and parses a DDMR v1 byte buffer with overflow-safe bounds checks. */
[[nodiscard]] std::expected<RuntimeMesh, RuntimeMeshError> ReadRuntimeMesh(
    std::span<const std::byte> bytes);

/** @brief Decodes one vertex position from a RuntimeMesh in world/local metres. */
[[nodiscard]] math::Float3 DecodeRuntimePosition(const RuntimeMesh& mesh, int32_t vertex_index) noexcept;

/** @brief Decodes one vertex UV from a RuntimeMesh using the owning part's UV box when quantized. */
[[nodiscard]] math::Float2 DecodeRuntimeUv(const RuntimeMesh& mesh,
                                           const RuntimePartRecord& part,
                                           int32_t vertex_index) noexcept;
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::MeshDrawPath>
{
    using T = vy::cook::MeshDrawPath;

    static constexpr std::string_view Name = "vy.cook.MeshDrawPath";
    static constexpr std::array Cases
    {
        EnumCase<T>{ "Invalid", T::Invalid },
        EnumCase<T>{ "Meshlets", T::Meshlets },
        EnumCase<T>{ "Indexed", T::Indexed },
        EnumCase<T>{ "Both", T::Both },
    };
};
} // namespace foundation::reflect

#endif // !DIAMOND_DOGS_VERITY_COOK_RUNTIME_MESH_HPP
