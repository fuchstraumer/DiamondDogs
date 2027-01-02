#include "verity/cook/RuntimeMesh.hpp"
#include "content/BinaryIo.hpp"
#include "math/Math.hpp"
#include "math/MathStorage.hpp"
#include "meshoptimizer.h"
#include "reflect/Describe.hpp"
#include "reflect/FiniteCheck.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

static_assert(foundation::reflect::EnumCasesCoverEnumerators<vy::cook::MeshDrawPath>());

namespace
{
constexpr std::array<std::byte, 4> k_DdmrMagic
{
    static_cast<std::byte>('D'),
    static_cast<std::byte>('D'),
    static_cast<std::byte>('M'),
    static_cast<std::byte>('R'),
};
constexpr uint32_t k_DdmrHeaderTableBytes =
    static_cast<uint32_t>(sizeof(vy::cook::RuntimeMeshHeader) +
                          (vy::cook::k_RuntimeMeshSectionCount * sizeof(vy::cook::RuntimeSectionEntry)));
static_assert((k_DdmrHeaderTableBytes % vy::cook::k_RuntimeMeshAlignment) == 0u);

constexpr int32_t k_OctScale = 32767;
constexpr uint32_t k_PackedTriangleUnusedMask = ~0x3FFFFu;
constexpr uint32_t k_MaxNameBytes = 4096u;
constexpr uint32_t k_MaxParts = 65536u;
constexpr uint32_t k_MaxLodsPerPart = 16u;

[[nodiscard]] uint16_t QuantizePositionAxis(float value, float origin, float step) noexcept;
[[nodiscard]] uint16_t QuantizeUvAxis(float value, float origin, float extent) noexcept;
void ComputePartUvBounds(std::span<const vy::cook::CanonicalVertex> vertices,
                         float out_origin[2],
                         float out_extent[2]) noexcept;
void AlignWriterTo16(foundation::content::BinaryWriter& writer);
[[nodiscard]] bool WriteNamesSection(const vy::cook::CookedMesh& cooked,
                                     std::vector<std::byte>& out_bytes);
[[nodiscard]] bool ReadNamesSection(std::span<const std::byte> section_bytes,
                                    uint32_t part_count,
                                    std::vector<std::string>& out_node_names,
                                    std::vector<std::string>& out_slot_names);
[[nodiscard]] bool CheckSectionBounds(const vy::cook::RuntimeSectionEntry& entry,
                                      size_t file_size,
                                      size_t header_bytes,
                                      uint32_t element_stride) noexcept;
[[nodiscard]] vy::cook::RuntimeMeshError ValidateRuntimeSections(
    const vy::cook::RuntimeMeshHeader& header,
    std::span<const vy::cook::RuntimeSectionEntry, vy::cook::k_RuntimeMeshSectionCount> sections,
    size_t file_size) noexcept;
[[nodiscard]] vy::cook::RuntimeMeshError ValidateRuntimeLodIndices(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimePartRecord& part,
    const vy::cook::RuntimeLodRecord& lod,
    bool use_32bit) noexcept;
[[nodiscard]] vy::cook::RuntimeMeshError ValidateRuntimePart(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimePartRecord& part,
    uint32_t vertex_count) noexcept;
[[nodiscard]] vy::cook::RuntimeMeshError ValidateRuntimeMeshlet(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimeMeshletRecord& meshlet) noexcept;
[[nodiscard]] vy::cook::RuntimeMeshError ValidateRuntimeContents(const vy::cook::RuntimeMesh& mesh) noexcept;
void AppendLodIndices(const vy::cook::CookedMesh& cooked,
                      const vy::cook::CookedLod& src_lod,
                      uint32_t base_vertex,
                      bool use_32bit,
                      vy::cook::RuntimeMesh& out_mesh,
                      vy::cook::RuntimeLodRecord& out_lod);
[[nodiscard]] bool AppendSingleMeshlet(const vy::cook::CookedMesh& cooked,
                                       const vy::cook::CookedMeshlet& src_meshlet,
                                       int32_t part_index,
                                       uint32_t base_vertex,
                                       bool use_32bit,
                                       std::span<const math::Float3> decoded_positions,
                                       std::vector<uint32_t>& abs_meshlet_verts,
                                       std::vector<uint8_t>& local_tris,
                                       vy::cook::RuntimeMesh& out_mesh,
                                       vy::cook::RuntimeMeshError& out_error);
[[nodiscard]] bool AppendPartGeometry(const vy::cook::CookedMesh& cooked,
                                      const vy::cook::CookedMeshPart& part,
                                      int32_t part_index,
                                      vy::cook::MeshDrawPath draw_path,
                                      vy::cook::RuntimeMesh& out_mesh,
                                      std::vector<std::string>& out_warnings,
                                      vy::cook::RuntimeMeshError& out_error);
[[nodiscard]] bool AppendPartLodsAndMeshlets(const vy::cook::CookedMesh& cooked,
                                             const vy::cook::CookedMeshPart& part,
                                             int32_t part_index,
                                             bool use_32bit,
                                             vy::cook::MeshDrawPath draw_path,
                                             std::span<const math::Float3> decoded_positions,
                                             vy::cook::RuntimeMesh& out_mesh,
                                             vy::cook::RuntimeMeshError& out_error);
[[nodiscard]] std::vector<std::byte> SerializeRuntimeMesh(const vy::cook::RuntimeMesh& mesh,
                                                          std::span<const std::byte> names_bytes);
} // namespace

namespace vy::cook
{
std::string_view ToString(MeshDrawPath path) noexcept
{
    switch (path)
    {
    case MeshDrawPath::Invalid:
        return "Invalid";
    case MeshDrawPath::Meshlets:
        return "Meshlets";
    case MeshDrawPath::Indexed:
        return "Indexed";
    case MeshDrawPath::Both:
        return "Both";
    }

    return "Unknown";
}

std::string_view ToString(RuntimeMeshError error) noexcept
{
    switch (error)
    {
    case RuntimeMeshError::Invalid:
        return "Invalid";
    case RuntimeMeshError::Success:
        return "Success";
    case RuntimeMeshError::Truncated:
        return "Truncated";
    case RuntimeMeshError::InvalidMagic:
        return "InvalidMagic";
    case RuntimeMeshError::UnsupportedVersion:
        return "UnsupportedVersion";
    case RuntimeMeshError::InvalidHeader:
        return "InvalidHeader";
    case RuntimeMeshError::MisalignedSection:
        return "MisalignedSection";
    case RuntimeMeshError::SectionOutOfBounds:
        return "SectionOutOfBounds";
    case RuntimeMeshError::InvalidSectionSize:
        return "InvalidSectionSize";
    case RuntimeMeshError::InvalidCounts:
        return "InvalidCounts";
    case RuntimeMeshError::NonFiniteData:
        return "NonFiniteData";
    case RuntimeMeshError::IndexOutOfRange:
        return "IndexOutOfRange";
    case RuntimeMeshError::MeshletLimitExceeded:
        return "MeshletLimitExceeded";
    case RuntimeMeshError::PositionQuantizationOverflow:
        return "PositionQuantizationOverflow";
    case RuntimeMeshError::EmptyMesh:
        return "EmptyMesh";
    }

    return "Unknown";
}

bool IsOctahedralUpperHemisphere(const int16_t oct[2]) noexcept
{
    const int32_t absX = std::abs(static_cast<int32_t>(oct[0]));
    const int32_t absY = std::abs(static_cast<int32_t>(oct[1]));
    return (k_OctScale - absX - absY) >= 0;
}

void EncodeOctahedralNormal(math::Float3 normal, int16_t out_oct[2]) noexcept
{
    const math::Vector vec = math::ToVector(normal);
    const float lenSq = vec.LengthSq<3>();

    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12f)
    {
        out_oct[0] = 0;
        out_oct[1] = 0;
        return;
    }

    const math::Float3 unit = math::FromVector(vec * (1.0f / std::sqrt(lenSq)));
    const double l1 =
        static_cast<double>(std::abs(unit.x)) +
        static_cast<double>(std::abs(unit.y)) +
        static_cast<double>(std::abs(unit.z));
    double ox = static_cast<double>(unit.x) / l1;
    double oy = static_cast<double>(unit.y) / l1;

    if (unit.z < 0.0f)
    {
        const double signX = (ox >= 0.0) ? 1.0 : -1.0;
        const double signY = (oy >= 0.0) ? 1.0 : -1.0;
        const double foldedX = (1.0 - std::abs(oy)) * signX;
        const double foldedY = (1.0 - std::abs(ox)) * signY;
        ox = foldedX;
        oy = foldedY;
    }

    const long qx = std::clamp(std::lround(ox * static_cast<double>(k_OctScale)),
                               static_cast<long>(-k_OctScale),
                               static_cast<long>(k_OctScale));
    const long qy = std::clamp(std::lround(oy * static_cast<double>(k_OctScale)),
                               static_cast<long>(-k_OctScale),
                               static_cast<long>(k_OctScale));
    out_oct[0] = static_cast<int16_t>(qx);
    out_oct[1] = static_cast<int16_t>(qy);
}

math::Float3 DecodeOctahedralNormal(const int16_t oct[2]) noexcept
{
    const float invScale = 1.0f / static_cast<float>(k_OctScale);
    float ox = static_cast<float>(oct[0]) * invScale;
    float oy = static_cast<float>(oct[1]) * invScale;
    const float oz = 1.0f - std::abs(ox) - std::abs(oy);

    if (!IsOctahedralUpperHemisphere(oct))
    {
        const float signX = (oct[0] >= 0) ? 1.0f : -1.0f;
        const float signY = (oct[1] >= 0) ? 1.0f : -1.0f;
        const float foldedX = (1.0f - std::abs(oy)) * signX;
        const float foldedY = (1.0f - std::abs(ox)) * signY;
        ox = foldedX;
        oy = foldedY;
    }

    const math::Vector dir{ ox, oy, oz, 0.0f };
    const float lenSq = dir.LengthSq<3>();

    if (lenSq <= 1.0e-12f)
    {
        return math::Float3{ 0.0f, 0.0f, 1.0f };
    }

    return math::FromVector(dir * (1.0f / std::sqrt(lenSq)));
}

void BuildDuffBasis(math::Float3 decoded_normal,
                    bool positive_z,
                    math::Float3& out_b1,
                    math::Float3& out_b2) noexcept
{
    const float sign = positive_z ? 1.0f : -1.0f;
    const float a = -1.0f / (sign + decoded_normal.z);
    const float b = (decoded_normal.x * decoded_normal.y) * a;
    out_b1 = math::Float3
    {
        1.0f + ((sign * decoded_normal.x * decoded_normal.x) * a),
        sign * b,
        -sign * decoded_normal.x,
    };
    out_b2 = math::Float3
    {
        b,
        sign + ((decoded_normal.y * decoded_normal.y) * a),
        -decoded_normal.y,
    };
}

uint16_t EncodeTangentFrame(math::Float4 tangent, const int16_t normal_oct[2]) noexcept
{
    if (tangent.w == 0.0f)
    {
        return 0u;
    }

    const bool positiveZ = IsOctahedralUpperHemisphere(normal_oct);
    const math::Float3 decodedNormal = DecodeOctahedralNormal(normal_oct);
    math::Float3 b1{};
    math::Float3 b2{};
    BuildDuffBasis(decodedNormal, positiveZ, b1, b2);

    const math::Vector nVec = math::ToVector(decodedNormal);
    const math::Vector tRaw{ tangent.x, tangent.y, tangent.z, 0.0f };
    const math::Vector tOrtho = tRaw - (nVec * tRaw.Dot<3>(nVec));
    const float lenSq = tOrtho.LengthSq<3>();

    if (!std::isfinite(lenSq) || lenSq <= 1.0e-12f)
    {
        return (tangent.w < 0.0f) ? k_TangentSignBit : 0u;
    }

    const math::Vector tUnit = tOrtho * (1.0f / std::sqrt(lenSq));
    const double projX = static_cast<double>(tUnit.Dot<3>(math::ToVector(b1)));
    const double projY = static_cast<double>(tUnit.Dot<3>(math::ToVector(b2)));
    double angle = std::atan2(projY, projX);

    if (angle < 0.0)
    {
        angle += (2.0 * std::numbers::pi);
    }

    const double normalized = angle / (2.0 * std::numbers::pi);
    const long quantized = std::lround(normalized * static_cast<double>(k_TangentAngleSteps));
    const uint16_t angleBits = static_cast<uint16_t>(quantized) & k_TangentAngleMask;
    const uint16_t signBit = (tangent.w < 0.0f) ? k_TangentSignBit : 0u;
    return static_cast<uint16_t>(angleBits | signBit);
}

math::Float4 DecodeTangentFrame(uint16_t packed, const int16_t normal_oct[2]) noexcept
{
    const bool positiveZ = IsOctahedralUpperHemisphere(normal_oct);
    const math::Float3 decodedNormal = DecodeOctahedralNormal(normal_oct);
    math::Float3 b1{};
    math::Float3 b2{};
    BuildDuffBasis(decodedNormal, positiveZ, b1, b2);

    const uint16_t angleBits = packed & k_TangentAngleMask;
    const double angle =
        (static_cast<double>(angleBits) * (2.0 * std::numbers::pi)) /
        static_cast<double>(k_TangentAngleSteps);
    const float cosAngle = static_cast<float>(std::cos(angle));
    const float sinAngle = static_cast<float>(std::sin(angle));

    const math::Vector tangentVec =
        (math::ToVector(b1) * cosAngle) + (math::ToVector(b2) * sinAngle);
    const math::Float3 tangentDir = math::FromVector(tangentVec);
    const float handedness = ((packed & k_TangentSignBit) != 0u) ? -1.0f : 1.0f;
    return math::Float4{ tangentDir.x, tangentDir.y, tangentDir.z, handedness };
}

bool ComputeRuntimePositionQuantization(math::Float3 bounds_min,
                                        math::Float3 bounds_max,
                                        float step_override,
                                        math::Float3& out_origin,
                                        float& out_step) noexcept
{
    if (!foundation::reflect::AllFinite(bounds_min) || !foundation::reflect::AllFinite(bounds_max))
    {
        return false;
    }

    const double maxSpan = std::max(
        {
            static_cast<double>(bounds_max.x) - static_cast<double>(bounds_min.x),
            static_cast<double>(bounds_max.y) - static_cast<double>(bounds_min.y),
            static_cast<double>(bounds_max.z) - static_cast<double>(bounds_min.z),
        });

    if (step_override > 0.0f)
    {
        if (!IsPowerOfTwoPositive(step_override))
        {
            return false;
        }

        const double step = static_cast<double>(step_override);
        const double ox = std::floor(static_cast<double>(bounds_min.x) / step) * step;
        const double oy = std::floor(static_cast<double>(bounds_min.y) / step) * step;
        const double oz = std::floor(static_cast<double>(bounds_min.z) / step) * step;
        const double stepsX = (static_cast<double>(bounds_max.x) - ox) / step;
        const double stepsY = (static_cast<double>(bounds_max.y) - oy) / step;
        const double stepsZ = (static_cast<double>(bounds_max.z) - oz) / step;
        const double limit = static_cast<double>(k_MaxQuantizedPositionSteps);

        if (stepsX > limit || stepsY > limit || stepsZ > limit)
        {
            return false;
        }

        out_origin = math::Float3
        {
            static_cast<float>(ox),
            static_cast<float>(oy),
            static_cast<float>(oz),
        };
        out_step = step_override;
        return std::isfinite(out_origin.x) && std::isfinite(out_origin.y) && std::isfinite(out_origin.z);
    }

    int32_t exponent = -24;

    if (maxSpan > 0.0)
    {
        const double minStep = maxSpan / static_cast<double>(k_MaxQuantizedPositionSteps);
        int exp = 0;
        (void)std::frexp(minStep, &exp);
        exponent = std::max(exponent, static_cast<int32_t>(exp - 1));
    }

    for (int32_t attempt = 0; attempt < 64; ++attempt)
    {
        const double step = std::ldexp(1.0, exponent + attempt);
        const double ox = std::floor(static_cast<double>(bounds_min.x) / step) * step;
        const double oy = std::floor(static_cast<double>(bounds_min.y) / step) * step;
        const double oz = std::floor(static_cast<double>(bounds_min.z) / step) * step;
        const double stepsX = (static_cast<double>(bounds_max.x) - ox) / step;
        const double stepsY = (static_cast<double>(bounds_max.y) - oy) / step;
        const double stepsZ = (static_cast<double>(bounds_max.z) - oz) / step;
        const double limit = static_cast<double>(k_MaxQuantizedPositionSteps);

        if (stepsX <= limit && stepsY <= limit && stepsZ <= limit)
        {
            out_origin = math::Float3
            {
                static_cast<float>(ox),
                static_cast<float>(oy),
                static_cast<float>(oz),
            };
            out_step = static_cast<float>(step);
            return std::isfinite(out_origin.x) &&
                   std::isfinite(out_origin.y) &&
                   std::isfinite(out_origin.z) &&
                   std::isfinite(out_step);
        }
    }

    return false;
}

std::expected<RuntimeMeshPackResult, RuntimeMeshError> PackRuntimeMesh(
    const CookedMesh& cooked,
    const RuntimeMeshPackOptions& options)
{
    if (options.DrawPath == MeshDrawPath::Invalid ||
        !std::isfinite(options.MaxPositionStep) ||
        options.MaxPositionStep <= 0.0f ||
        !std::isfinite(options.StepOverride) ||
        options.StepOverride < 0.0f)
    {
        return std::unexpected(RuntimeMeshError::NonFiniteData);
    }

    if (options.StepOverride > 0.0f && !IsPowerOfTwoPositive(options.StepOverride))
    {
        return std::unexpected(RuntimeMeshError::InvalidHeader);
    }

    const CookedMeshError cookedErr = ValidateCookedMesh(cooked);

    if (cookedErr != CookedMeshError::Success)
    {
        return std::unexpected(RuntimeMeshError::EmptyMesh);
    }

    if (cooked.Parts.size() > k_MaxParts)
    {
        return std::unexpected(RuntimeMeshError::InvalidCounts);
    }

    math::Float3 origin{};
    float step = 0.0f;

    if (!ComputeRuntimePositionQuantization(cooked.Bounds.Min,
                                            cooked.Bounds.Max,
                                            options.StepOverride,
                                            origin,
                                            step))
    {
        return std::unexpected(RuntimeMeshError::PositionQuantizationOverflow);
    }

    bool useFullLayout = (options.StepOverride <= 0.0f) && (step > options.MaxPositionStep);
    RuntimeMesh runtime{};
    runtime.Parts.reserve(cooked.Parts.size());

    for (const CookedMeshPart& part : cooked.Parts)
    {
        float uvOrigin[2]{ 0.0f, 0.0f };
        float uvExtent[2]{ 0.0f, 0.0f };
        const std::span<const CanonicalVertex> partVerts
        {
            cooked.Vertices.data() + part.VertexOffset,
            static_cast<size_t>(part.VertexCount),
        };
        ComputePartUvBounds(partVerts, uvOrigin, uvExtent);

        if (uvExtent[0] > k_MaxQuantizedUvExtent || uvExtent[1] > k_MaxQuantizedUvExtent)
        {
            useFullLayout = true;
        }
    }

    uint32_t meshFlags = 0u;

    if (useFullLayout)
    {
        meshFlags |= static_cast<uint32_t>(RuntimeMeshFlags::FullVertexLayout);
    }

    if (options.DrawPath == MeshDrawPath::Meshlets || options.DrawPath == MeshDrawPath::Both)
    {
        meshFlags |= static_cast<uint32_t>(RuntimeMeshFlags::HasMeshlets);
    }

    if (options.DrawPath == MeshDrawPath::Indexed || options.DrawPath == MeshDrawPath::Both)
    {
        meshFlags |= static_cast<uint32_t>(RuntimeMeshFlags::HasIndexed);
    }

    runtime.Header.Version = k_RuntimeMeshVersion;
    runtime.Header.HeaderBytes = k_DdmrHeaderTableBytes;
    runtime.Header.Flags = meshFlags;
    runtime.Header.Origin[0] = origin.x;
    runtime.Header.Origin[1] = origin.y;
    runtime.Header.Origin[2] = origin.z;
    runtime.Header.Step = step;
    runtime.Header.BoundsMin[0] = cooked.Bounds.Min.x;
    runtime.Header.BoundsMin[1] = cooked.Bounds.Min.y;
    runtime.Header.BoundsMin[2] = cooked.Bounds.Min.z;
    runtime.Header.BoundsMax[0] = cooked.Bounds.Max.x;
    runtime.Header.BoundsMax[1] = cooked.Bounds.Max.y;
    runtime.Header.BoundsMax[2] = cooked.Bounds.Max.z;
    runtime.Header.SectionCount = k_RuntimeMeshSectionCount;
    runtime.Header.Reserved = 0u;

    std::vector<math::Float3> decodedPositions;
    decodedPositions.reserve(cooked.Vertices.size());

    if (useFullLayout)
    {
        runtime.FullPositions.reserve(cooked.Vertices.size());
        runtime.FullAttributes.reserve(cooked.Vertices.size());
    }
    else
    {
        runtime.QuantizedPositions.reserve(cooked.Vertices.size());
        runtime.QuantizedAttributes.reserve(cooked.Vertices.size());
    }

    std::vector<std::string> warnings;
    RuntimeMeshError packError = RuntimeMeshError::Success;

    for (size_t partIdx = 0u; partIdx < cooked.Parts.size(); ++partIdx)
    {
        const CookedMeshPart& part = cooked.Parts[partIdx];

        if (!AppendPartGeometry(cooked,
                                part,
                                static_cast<int32_t>(partIdx),
                                options.DrawPath,
                                runtime,
                                warnings,
                                packError))
        {
            return std::unexpected(packError);
        }
    }

    for (size_t v = 0u; v < cooked.Vertices.size(); ++v)
    {
        decodedPositions.push_back(DecodeRuntimePosition(runtime, static_cast<int32_t>(v)));
    }

    for (size_t partIdx = 0u; partIdx < cooked.Parts.size(); ++partIdx)
    {
        const CookedMeshPart& part = cooked.Parts[partIdx];
        const bool use32Bit =
            (runtime.Parts[partIdx].Flags & static_cast<uint32_t>(RuntimePartFlags::Index32Bit)) != 0u;

        if (!AppendPartLodsAndMeshlets(cooked,
                                       part,
                                       static_cast<int32_t>(partIdx),
                                       use32Bit,
                                       options.DrawPath,
                                       decodedPositions,
                                       runtime,
                                       packError))
        {
            return std::unexpected(packError);
        }
    }

    std::vector<std::byte> namesBytes;

    if (!WriteNamesSection(cooked, namesBytes))
    {
        return std::unexpected(RuntimeMeshError::InvalidCounts);
    }

    RuntimeMeshPackResult result{};
    result.Bytes = SerializeRuntimeMesh(runtime, namesBytes);
    result.Warnings = std::move(warnings);
    return result;
}

std::expected<RuntimeMesh, RuntimeMeshError> ReadRuntimeMesh(std::span<const std::byte> bytes)
{
    if (bytes.size() < sizeof(RuntimeMeshHeader))
    {
        return std::unexpected(RuntimeMeshError::Truncated);
    }

    RuntimeMesh mesh{};
    std::memcpy(&mesh.Header, bytes.data(), sizeof(RuntimeMeshHeader));

    if (std::memcmp(mesh.Header.Magic, k_DdmrMagic.data(), k_DdmrMagic.size()) != 0)
    {
        return std::unexpected(RuntimeMeshError::InvalidMagic);
    }

    if (mesh.Header.Version != k_RuntimeMeshVersion)
    {
        return std::unexpected(RuntimeMeshError::UnsupportedVersion);
    }

    if (mesh.Header.SectionCount != k_RuntimeMeshSectionCount ||
        mesh.Header.Reserved != 0u ||
        mesh.Header.HeaderBytes != k_DdmrHeaderTableBytes ||
        bytes.size() < mesh.Header.HeaderBytes)
    {
        return std::unexpected(RuntimeMeshError::InvalidHeader);
    }

    const bool headerFinite =
        std::isfinite(mesh.Header.Origin[0]) &&
        std::isfinite(mesh.Header.Origin[1]) &&
        std::isfinite(mesh.Header.Origin[2]) &&
        std::isfinite(mesh.Header.Step) &&
        mesh.Header.Step >= 0.0f &&
        std::isfinite(mesh.Header.BoundsMin[0]) &&
        std::isfinite(mesh.Header.BoundsMin[1]) &&
        std::isfinite(mesh.Header.BoundsMin[2]) &&
        std::isfinite(mesh.Header.BoundsMax[0]) &&
        std::isfinite(mesh.Header.BoundsMax[1]) &&
        std::isfinite(mesh.Header.BoundsMax[2]);

    if (!headerFinite)
    {
        return std::unexpected(RuntimeMeshError::NonFiniteData);
    }

    std::memcpy(mesh.Sections.data(),
                bytes.data() + sizeof(RuntimeMeshHeader),
                k_RuntimeMeshSectionCount * sizeof(RuntimeSectionEntry));

    const RuntimeMeshError sectionErr = ValidateRuntimeSections(mesh.Header, mesh.Sections, bytes.size());

    if (sectionErr != RuntimeMeshError::Success)
    {
        return std::unexpected(sectionErr);
    }

    auto readArray = [&bytes]<typename T>(const RuntimeSectionEntry& entry, std::vector<T>& out)
    {
        out.resize(entry.Count);

        if (entry.ByteSize > 0u)
        {
            std::memcpy(out.data(), bytes.data() + entry.Offset, entry.ByteSize);
        }
    };

    readArray(mesh.Sections[runtime_section::k_Parts], mesh.Parts);
    readArray(mesh.Sections[runtime_section::k_Lods], mesh.Lods);
    readArray(mesh.Sections[runtime_section::k_Meshlets], mesh.Meshlets);

    const bool fullLayout =
        (mesh.Header.Flags & static_cast<uint32_t>(RuntimeMeshFlags::FullVertexLayout)) != 0u;

    if (fullLayout)
    {
        readArray(mesh.Sections[runtime_section::k_Positions], mesh.FullPositions);
        readArray(mesh.Sections[runtime_section::k_Attributes], mesh.FullAttributes);
    }
    else
    {
        readArray(mesh.Sections[runtime_section::k_Positions], mesh.QuantizedPositions);
        readArray(mesh.Sections[runtime_section::k_Attributes], mesh.QuantizedAttributes);
    }

    readArray(mesh.Sections[runtime_section::k_Indices16], mesh.Indices16);
    readArray(mesh.Sections[runtime_section::k_Indices32], mesh.Indices32);
    readArray(mesh.Sections[runtime_section::k_MeshletVertices16], mesh.MeshletVertices16);
    readArray(mesh.Sections[runtime_section::k_MeshletVertices32], mesh.MeshletVertices32);
    readArray(mesh.Sections[runtime_section::k_MeshletTriangles], mesh.MeshletTriangles);

    const RuntimeSectionEntry& namesEntry = mesh.Sections[runtime_section::k_Names];

    if (namesEntry.ByteSize > 0u)
    {
        const std::span<const std::byte> namesSlice = bytes.subspan(
            static_cast<size_t>(namesEntry.Offset),
            static_cast<size_t>(namesEntry.ByteSize));

        if (!ReadNamesSection(namesSlice,
                              static_cast<uint32_t>(mesh.Parts.size()),
                              mesh.PartNodeNames,
                              mesh.PartMaterialSlotNames))
        {
            return std::unexpected(RuntimeMeshError::InvalidSectionSize);
        }
    }

    const RuntimeMeshError contentErr = ValidateRuntimeContents(mesh);

    if (contentErr != RuntimeMeshError::Success)
    {
        return std::unexpected(contentErr);
    }

    return mesh;
}

math::Float3 DecodeRuntimePosition(const RuntimeMesh& mesh, int32_t vertex_index) noexcept
{
    const bool fullLayout =
        (mesh.Header.Flags & static_cast<uint32_t>(RuntimeMeshFlags::FullVertexLayout)) != 0u;

    if (fullLayout)
    {
        const RuntimeFullPosition& p = mesh.FullPositions[static_cast<size_t>(vertex_index)];
        return math::Float3{ p.X, p.Y, p.Z };
    }

    const RuntimeQuantizedPosition& q = mesh.QuantizedPositions[static_cast<size_t>(vertex_index)];
    return math::Float3
    {
        mesh.Header.Origin[0] + (static_cast<float>(q.X) * mesh.Header.Step),
        mesh.Header.Origin[1] + (static_cast<float>(q.Y) * mesh.Header.Step),
        mesh.Header.Origin[2] + (static_cast<float>(q.Z) * mesh.Header.Step),
    };
}

math::Float2 DecodeRuntimeUv(const RuntimeMesh& mesh,
                             const RuntimePartRecord& part,
                             int32_t vertex_index) noexcept
{
    const bool fullLayout =
        (mesh.Header.Flags & static_cast<uint32_t>(RuntimeMeshFlags::FullVertexLayout)) != 0u;

    if (fullLayout)
    {
        const RuntimeFullAttributes& attr = mesh.FullAttributes[static_cast<size_t>(vertex_index)];
        return math::Float2{ attr.Uv[0], attr.Uv[1] };
    }

    const RuntimeQuantizedAttributes& attr =
        mesh.QuantizedAttributes[static_cast<size_t>(vertex_index)];
    constexpr float k_InvU16 = 1.0f / 65535.0f;
    return math::Float2
    {
        part.UvOrigin[0] + ((static_cast<float>(attr.Uv[0]) * k_InvU16) * part.UvExtent[0]),
        part.UvOrigin[1] + ((static_cast<float>(attr.Uv[1]) * k_InvU16) * part.UvExtent[1]),
    };
}
bool IsPowerOfTwoPositive(float value) noexcept
{
    if (!std::isfinite(value) || value <= 0.0f)
    {
        return false;
    }

    int exp = 0;
    const float mantissa = std::frexp(value, &exp);
    return mantissa == 0.5f;
}
} // namespace vy::cook

namespace
{
uint16_t QuantizePositionAxis(float value, float origin, float step) noexcept
{
    const double scaled = (static_cast<double>(value) - static_cast<double>(origin)) /
                          static_cast<double>(step);
    const long long q = std::clamp(
        std::llround(scaled),
        0LL,
        static_cast<long long>(vy::cook::k_MaxQuantizedPositionSteps));
    return static_cast<uint16_t>(q);
}

uint16_t QuantizeUvAxis(float value, float origin, float extent) noexcept
{
    if (extent <= 0.0f)
    {
        return 0u;
    }

    const double norm = (static_cast<double>(value) - static_cast<double>(origin)) /
                        static_cast<double>(extent);
    const long long q = std::clamp(std::llround(norm * 65535.0), 0LL, 65535LL);
    return static_cast<uint16_t>(q);
}

void ComputePartUvBounds(std::span<const vy::cook::CanonicalVertex> vertices,
                         float out_origin[2],
                         float out_extent[2]) noexcept
{
    if (vertices.empty())
    {
        out_origin[0] = 0.0f;
        out_origin[1] = 0.0f;
        out_extent[0] = 0.0f;
        out_extent[1] = 0.0f;
        return;
    }

    float minU = vertices[0].Uv0.x;
    float maxU = vertices[0].Uv0.x;
    float minV = vertices[0].Uv0.y;
    float maxV = vertices[0].Uv0.y;

    for (const vy::cook::CanonicalVertex& vertex : vertices)
    {
        minU = std::min(minU, vertex.Uv0.x);
        maxU = std::max(maxU, vertex.Uv0.x);
        minV = std::min(minV, vertex.Uv0.y);
        maxV = std::max(maxV, vertex.Uv0.y);
    }

    out_origin[0] = minU;
    out_origin[1] = minV;
    out_extent[0] = std::max(0.0f, maxU - minU);
    out_extent[1] = std::max(0.0f, maxV - minV);
}

void AlignWriterTo16(foundation::content::BinaryWriter& writer)
{
    const size_t rem = writer.Size() % vy::cook::k_RuntimeMeshAlignment;

    if (rem == 0u)
    {
        return;
    }

    const size_t pad = vy::cook::k_RuntimeMeshAlignment - rem;
    const std::array<std::byte, vy::cook::k_RuntimeMeshAlignment> zeros{};
    writer.WriteBytes(std::span<const std::byte>{ zeros.data(), pad });
}

bool WriteNamesSection(const vy::cook::CookedMesh& cooked, std::vector<std::byte>& out_bytes)
{
    foundation::content::BinaryWriter writer;

    for (const vy::cook::CookedMeshPart& part : cooked.Parts)
    {
        if (part.NodeName.size() > k_MaxNameBytes || part.MaterialSlotName.size() > k_MaxNameBytes)
        {
            return false;
        }

        writer.WriteStringU32(part.NodeName);
        writer.WriteStringU32(part.MaterialSlotName);
    }

    out_bytes = writer.TakeBytes();
    return true;
}

bool ReadNamesSection(std::span<const std::byte> section_bytes,
                      uint32_t part_count,
                      std::vector<std::string>& out_node_names,
                      std::vector<std::string>& out_slot_names)
{
    foundation::content::BinaryReader reader{ section_bytes };
    out_node_names.resize(part_count);
    out_slot_names.resize(part_count);

    for (uint32_t i = 0u; i < part_count; ++i)
    {
        if (!reader.ReadStringU32(k_MaxNameBytes, out_node_names[i]) ||
            !reader.ReadStringU32(k_MaxNameBytes, out_slot_names[i]))
        {
            return false;
        }
    }

    return reader.AtEnd();
}

bool CheckSectionBounds(const vy::cook::RuntimeSectionEntry& entry,
                        size_t file_size,
                        size_t header_bytes,
                        uint32_t element_stride) noexcept
{
    if (entry.ByteSize == 0u)
    {
        return entry.Count == 0u;
    }

    if ((entry.Offset % vy::cook::k_RuntimeMeshAlignment) != 0u ||
        entry.Offset < header_bytes ||
        entry.Offset > file_size ||
        entry.ByteSize > (file_size - entry.Offset))
    {
        return false;
    }

    if (element_stride > 0u)
    {
        const uint32_t maxCount = std::numeric_limits<uint32_t>::max() / element_stride;

        if (entry.Count > maxCount || entry.ByteSize != (entry.Count * element_stride))
        {
            return false;
        }
    }

    return true;
}

vy::cook::RuntimeMeshError ValidateRuntimeSections(
    const vy::cook::RuntimeMeshHeader& header,
    std::span<const vy::cook::RuntimeSectionEntry, vy::cook::k_RuntimeMeshSectionCount> sections,
    size_t file_size) noexcept
{
    const bool fullLayout =
        (header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;

    if (!fullLayout && !vy::cook::IsPowerOfTwoPositive(header.Step))
    {
        return vy::cook::RuntimeMeshError::InvalidHeader;
    }

    const std::array<uint32_t, vy::cook::k_RuntimeMeshSectionCount> strides
    {
        static_cast<uint32_t>(sizeof(vy::cook::RuntimePartRecord)),
        static_cast<uint32_t>(sizeof(vy::cook::RuntimeLodRecord)),
        static_cast<uint32_t>(sizeof(vy::cook::RuntimeMeshletRecord)),
        fullLayout ? static_cast<uint32_t>(sizeof(vy::cook::RuntimeFullPosition))
                   : static_cast<uint32_t>(sizeof(vy::cook::RuntimeQuantizedPosition)),
        fullLayout ? static_cast<uint32_t>(sizeof(vy::cook::RuntimeFullAttributes))
                   : static_cast<uint32_t>(sizeof(vy::cook::RuntimeQuantizedAttributes)),
        static_cast<uint32_t>(sizeof(uint16_t)),
        static_cast<uint32_t>(sizeof(uint32_t)),
        static_cast<uint32_t>(sizeof(uint16_t)),
        static_cast<uint32_t>(sizeof(uint32_t)),
        static_cast<uint32_t>(sizeof(uint32_t)),
        0u,
    };

    for (size_t i = 0u; i < vy::cook::k_RuntimeMeshSectionCount; ++i)
    {
        const vy::cook::RuntimeSectionEntry& entry = sections[i];

        if (entry.ByteSize > 0u && (entry.Offset % vy::cook::k_RuntimeMeshAlignment) != 0u)
        {
            return vy::cook::RuntimeMeshError::MisalignedSection;
        }

        if (entry.ByteSize > 0u &&
            (entry.Offset < header.HeaderBytes ||
             entry.Offset > file_size ||
             entry.ByteSize > (file_size - entry.Offset)))
        {
            return vy::cook::RuntimeMeshError::SectionOutOfBounds;
        }

        if (!CheckSectionBounds(entry, file_size, header.HeaderBytes, strides[i]))
        {
            return vy::cook::RuntimeMeshError::InvalidSectionSize;
        }
    }

    const uint32_t posCount = sections[vy::cook::runtime_section::k_Positions].Count;
    const uint32_t attrCount = sections[vy::cook::runtime_section::k_Attributes].Count;
    const uint32_t partCount = sections[vy::cook::runtime_section::k_Parts].Count;
    const uint32_t lodCount = sections[vy::cook::runtime_section::k_Lods].Count;

    if (posCount == 0u || posCount != attrCount || partCount == 0u || lodCount == 0u)
    {
        return vy::cook::RuntimeMeshError::InvalidCounts;
    }

    return vy::cook::RuntimeMeshError::Success;
}

vy::cook::RuntimeMeshError ValidateRuntimeLodIndices(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimePartRecord& part,
    const vy::cook::RuntimeLodRecord& lod,
    bool use_32bit) noexcept
{
    if ((lod.IndexCount % 3u) != 0u)
    {
        return vy::cook::RuntimeMeshError::InvalidCounts;
    }

    if (use_32bit)
    {
        if (lod.FirstIndex > mesh.Indices32.size() ||
            lod.IndexCount > (mesh.Indices32.size() - lod.FirstIndex))
        {
            return vy::cook::RuntimeMeshError::IndexOutOfRange;
        }

        for (uint32_t i = 0u; i < lod.IndexCount; ++i)
        {
            if (mesh.Indices32[static_cast<size_t>(lod.FirstIndex) + i] >= part.VertexCount)
            {
                return vy::cook::RuntimeMeshError::IndexOutOfRange;
            }
        }

        return vy::cook::RuntimeMeshError::Success;
    }

    if (lod.FirstIndex > mesh.Indices16.size() ||
        lod.IndexCount > (mesh.Indices16.size() - lod.FirstIndex))
    {
        return vy::cook::RuntimeMeshError::IndexOutOfRange;
    }

    for (uint32_t i = 0u; i < lod.IndexCount; ++i)
    {
        if (mesh.Indices16[static_cast<size_t>(lod.FirstIndex) + i] >= part.VertexCount)
        {
            return vy::cook::RuntimeMeshError::IndexOutOfRange;
        }
    }

    return vy::cook::RuntimeMeshError::Success;
}

vy::cook::RuntimeMeshError ValidateRuntimePart(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimePartRecord& part,
    uint32_t vertex_count) noexcept
{
    const bool use32Bit =
        (part.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;

    if (part.VertexCount == 0u ||
        part.VertexCount > vertex_count ||
        part.VertexOffset > (vertex_count - part.VertexCount) ||
        part.LodCount == 0u ||
        part.LodCount > k_MaxLodsPerPart ||
        part.FirstLod > mesh.Lods.size() ||
        part.LodCount > (mesh.Lods.size() - part.FirstLod))
    {
        return vy::cook::RuntimeMeshError::InvalidCounts;
    }

    if (!use32Bit && part.VertexCount > vy::cook::k_MaxIndex16VertexCount)
    {
        return vy::cook::RuntimeMeshError::InvalidCounts;
    }

    for (uint32_t l = 0u; l < part.LodCount; ++l)
    {
        const vy::cook::RuntimeLodRecord& lod = mesh.Lods[static_cast<size_t>(part.FirstLod) + l];

        if (!std::isfinite(lod.SimplificationError) || lod.SimplificationError < 0.0f)
        {
            return vy::cook::RuntimeMeshError::NonFiniteData;
        }

        if (lod.IndexCount > 0u)
        {
            const vy::cook::RuntimeMeshError idxErr =
                ValidateRuntimeLodIndices(mesh, part, lod, use32Bit);

            if (idxErr != vy::cook::RuntimeMeshError::Success)
            {
                return idxErr;
            }
        }

        if (lod.MeshletCount > 0u &&
            (lod.FirstMeshlet > mesh.Meshlets.size() ||
             lod.MeshletCount > (mesh.Meshlets.size() - lod.FirstMeshlet)))
        {
            return vy::cook::RuntimeMeshError::IndexOutOfRange;
        }
    }

    return vy::cook::RuntimeMeshError::Success;
}

template<typename T>
[[nodiscard]] bool ValidateMeshletVertexSlice(std::span<const T> vertices,
                                              uint32_t vertex_offset,
                                              uint32_t vertex_count,
                                              uint32_t part_vertex_count) noexcept
{
    if (vertex_offset > vertices.size() || vertex_count > (vertices.size() - vertex_offset))
    {
        return false;
    }

    for (uint32_t i = 0u; i < vertex_count; ++i)
    {
        if (vertices[static_cast<size_t>(vertex_offset) + i] >= part_vertex_count)
        {
            return false;
        }
    }

    return true;
}

vy::cook::RuntimeMeshError ValidateRuntimeMeshlet(
    const vy::cook::RuntimeMesh& mesh,
    const vy::cook::RuntimeMeshletRecord& meshlet) noexcept
{
    if (meshlet.PartIndex >= mesh.Parts.size())
    {
        return vy::cook::RuntimeMeshError::IndexOutOfRange;
    }

    if (meshlet.VertexCount == 0u ||
        meshlet.TriangleCount == 0u ||
        meshlet.VertexCount > vy::cook::k_MaxMeshletVertices ||
        meshlet.TriangleCount > vy::cook::k_MaxMeshletTriangles)
    {
        return vy::cook::RuntimeMeshError::MeshletLimitExceeded;
    }

    const vy::cook::RuntimePartRecord& part = mesh.Parts[meshlet.PartIndex];
    const bool use32Bit =
        (part.Flags & static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit)) != 0u;
    const bool vertsValid =
        use32Bit
            ? ValidateMeshletVertexSlice<uint32_t>(mesh.MeshletVertices32,
                                                   meshlet.VertexOffset,
                                                   meshlet.VertexCount,
                                                   part.VertexCount)
            : ValidateMeshletVertexSlice<uint16_t>(mesh.MeshletVertices16,
                                                   meshlet.VertexOffset,
                                                   meshlet.VertexCount,
                                                   part.VertexCount);

    if (!vertsValid)
    {
        return vy::cook::RuntimeMeshError::IndexOutOfRange;
    }

    if (meshlet.FirstTriangle > mesh.MeshletTriangles.size() ||
        meshlet.TriangleCount > (mesh.MeshletTriangles.size() - meshlet.FirstTriangle))
    {
        return vy::cook::RuntimeMeshError::IndexOutOfRange;
    }

    for (uint32_t t = 0u; t < meshlet.TriangleCount; ++t)
    {
        const uint32_t packed = mesh.MeshletTriangles[static_cast<size_t>(meshlet.FirstTriangle) + t];

        if ((packed & k_PackedTriangleUnusedMask) != 0u)
        {
            return vy::cook::RuntimeMeshError::InvalidCounts;
        }

        uint32_t v0 = 0u;
        uint32_t v1 = 0u;
        uint32_t v2 = 0u;
        vy::cook::UnpackMeshletTriangle(packed, v0, v1, v2);

        if (v0 >= meshlet.VertexCount || v1 >= meshlet.VertexCount || v2 >= meshlet.VertexCount)
        {
            return vy::cook::RuntimeMeshError::IndexOutOfRange;
        }
    }

    return vy::cook::RuntimeMeshError::Success;
}

vy::cook::RuntimeMeshError ValidateRuntimeContents(const vy::cook::RuntimeMesh& mesh) noexcept
{
    const bool fullLayout =
        (mesh.Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;
    const uint32_t vertexCount = fullLayout
                                     ? static_cast<uint32_t>(mesh.FullPositions.size())
                                     : static_cast<uint32_t>(mesh.QuantizedPositions.size());

    for (const vy::cook::RuntimePartRecord& part : mesh.Parts)
    {
        const vy::cook::RuntimeMeshError partErr = ValidateRuntimePart(mesh, part, vertexCount);

        if (partErr != vy::cook::RuntimeMeshError::Success)
        {
            return partErr;
        }
    }

    for (const vy::cook::RuntimeMeshletRecord& meshlet : mesh.Meshlets)
    {
        const vy::cook::RuntimeMeshError meshletErr = ValidateRuntimeMeshlet(mesh, meshlet);

        if (meshletErr != vy::cook::RuntimeMeshError::Success)
        {
            return meshletErr;
        }
    }

    return vy::cook::RuntimeMeshError::Success;
}

bool AppendPartGeometry(const vy::cook::CookedMesh& cooked,
                        const vy::cook::CookedMeshPart& part,
                        int32_t part_index,
                        vy::cook::MeshDrawPath draw_path,
                        vy::cook::RuntimeMesh& out_mesh,
                        std::vector<std::string>& out_warnings,
                        vy::cook::RuntimeMeshError& out_error)
{
    const std::span<const vy::cook::CanonicalVertex> partVerts
    {
        cooked.Vertices.data() + part.VertexOffset,
        static_cast<size_t>(part.VertexCount),
    };

    const bool use32Bit = part.VertexCount > static_cast<int32_t>(vy::cook::k_MaxIndex16VertexCount);
    bool noTangents = false;

    for (const vy::cook::CanonicalVertex& v : partVerts)
    {
        if (v.Tangent.w == 0.0f)
        {
            noTangents = true;
            break;
        }
    }

    uint32_t partFlags = 0u;

    if (use32Bit)
    {
        partFlags |= static_cast<uint32_t>(vy::cook::RuntimePartFlags::Index32Bit);

        if (draw_path == vy::cook::MeshDrawPath::Indexed || draw_path == vy::cook::MeshDrawPath::Both)
        {
            const std::string partLabel = part.NodeName.empty()
                                              ? ("part_" + std::to_string(part_index))
                                              : part.NodeName;
            out_warnings.push_back(
                "Part '" + partLabel + "' has " + std::to_string(part.VertexCount) +
                " vertices (> 65536) and requires 32-bit indices.");
        }
    }

    if (noTangents)
    {
        partFlags |= static_cast<uint32_t>(vy::cook::RuntimePartFlags::NoTangents);
    }

    vy::cook::RuntimePartRecord record{};
    record.Flags = partFlags;
    record.MaterialSlotIndex = static_cast<uint32_t>(part.MaterialSlotIndex);
    record.VertexOffset = static_cast<uint32_t>(part.VertexOffset);
    record.VertexCount = static_cast<uint32_t>(part.VertexCount);
    record.FirstLod = static_cast<uint32_t>(out_mesh.Lods.size());
    record.LodCount = static_cast<uint32_t>(part.Lods.size());
    ComputePartUvBounds(partVerts, record.UvOrigin, record.UvExtent);
    record.BoundsMin[0] = part.Bounds.Min.x;
    record.BoundsMin[1] = part.Bounds.Min.y;
    record.BoundsMin[2] = part.Bounds.Min.z;
    record.BoundsMax[0] = part.Bounds.Max.x;
    record.BoundsMax[1] = part.Bounds.Max.y;
    record.BoundsMax[2] = part.Bounds.Max.z;
    out_mesh.Parts.push_back(record);

    const bool fullLayout =
        (out_mesh.Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;

    for (const vy::cook::CanonicalVertex& v : partVerts)
    {
        int16_t normalOct[2]{ 0, 0 };
        vy::cook::EncodeOctahedralNormal(v.Normal, normalOct);
        const uint16_t tangentPacked = noTangents
                                           ? uint16_t{ 0u }
                                           : vy::cook::EncodeTangentFrame(v.Tangent, normalOct);

        if (fullLayout)
        {
            out_mesh.FullPositions.push_back(
                vy::cook::RuntimeFullPosition{ v.Position.x, v.Position.y, v.Position.z });
            out_mesh.FullAttributes.push_back(vy::cook::RuntimeFullAttributes
                                              {
                                                  .NormalOct = { normalOct[0], normalOct[1] },
                                                  .Tangent = tangentPacked,
                                                  .Spare = 0u,
                                                  .Uv = { v.Uv0.x, v.Uv0.y },
                                              });
        }
        else
        {
            out_mesh.QuantizedPositions.push_back(
                vy::cook::RuntimeQuantizedPosition
                {
                    .X = QuantizePositionAxis(v.Position.x, out_mesh.Header.Origin[0], out_mesh.Header.Step),
                    .Y = QuantizePositionAxis(v.Position.y, out_mesh.Header.Origin[1], out_mesh.Header.Step),
                    .Z = QuantizePositionAxis(v.Position.z, out_mesh.Header.Origin[2], out_mesh.Header.Step),
                    .Spare = 0u,
                });
            out_mesh.QuantizedAttributes.push_back(
                vy::cook::RuntimeQuantizedAttributes
                {
                    .NormalOct = { normalOct[0], normalOct[1] },
                    .Tangent = tangentPacked,
                    .Spare = 0u,
                    .Uv =
                    {
                        QuantizeUvAxis(v.Uv0.x, record.UvOrigin[0], record.UvExtent[0]),
                        QuantizeUvAxis(v.Uv0.y, record.UvOrigin[1], record.UvExtent[1]),
                    },
                });
        }
    }

    out_error = vy::cook::RuntimeMeshError::Success;
    return true;
}

void AppendLodIndices(const vy::cook::CookedMesh& cooked,
                      const vy::cook::CookedLod& src_lod,
                      uint32_t base_vertex,
                      bool use_32bit,
                      vy::cook::RuntimeMesh& out_mesh,
                      vy::cook::RuntimeLodRecord& out_lod)
{
    const std::span<const uint32_t> srcIndices
    {
        cooked.Indices.data() + src_lod.IndexOffset,
        static_cast<size_t>(src_lod.IndexCount),
    };

    if (use_32bit)
    {
        out_lod.FirstIndex = static_cast<uint32_t>(out_mesh.Indices32.size());
        out_lod.IndexCount = static_cast<uint32_t>(srcIndices.size());

        for (const uint32_t index : srcIndices)
        {
            out_mesh.Indices32.push_back(index - base_vertex);
        }

        return;
    }

    out_lod.FirstIndex = static_cast<uint32_t>(out_mesh.Indices16.size());
    out_lod.IndexCount = static_cast<uint32_t>(srcIndices.size());

    for (const uint32_t index : srcIndices)
    {
        out_mesh.Indices16.push_back(static_cast<uint16_t>(index - base_vertex));
    }
}

bool AppendSingleMeshlet(const vy::cook::CookedMesh& cooked,
                         const vy::cook::CookedMeshlet& src_meshlet,
                         int32_t part_index,
                         uint32_t base_vertex,
                         bool use_32bit,
                         std::span<const math::Float3> decoded_positions,
                         std::vector<uint32_t>& abs_meshlet_verts,
                         std::vector<uint8_t>& local_tris,
                         vy::cook::RuntimeMesh& out_mesh,
                         vy::cook::RuntimeMeshError& out_error)
{
    if (src_meshlet.VertexCount == 0u ||
        src_meshlet.TriangleCount == 0u ||
        src_meshlet.VertexCount > vy::cook::k_MaxMeshletVertices ||
        src_meshlet.TriangleCount > vy::cook::k_MaxMeshletTriangles)
    {
        out_error = vy::cook::RuntimeMeshError::MeshletLimitExceeded;
        return false;
    }

    const std::span<const uint32_t> srcVerts
    {
        cooked.MeshletVertices.data() + src_meshlet.VertexOffset,
        src_meshlet.VertexCount,
    };
    const std::span<const uint8_t> srcTris
    {
        cooked.MeshletTriangles.data() + src_meshlet.TriangleOffset,
        static_cast<size_t>(src_meshlet.TriangleCount) * 3u,
    };

    abs_meshlet_verts.assign(srcVerts.begin(), srcVerts.end());
    local_tris.assign(srcTris.begin(), srcTris.end());

    const meshopt_Bounds bounds = meshopt_computeMeshletBounds(
        abs_meshlet_verts.data(),
        local_tris.data(),
        src_meshlet.TriangleCount,
        &decoded_positions[0].x,
        decoded_positions.size(),
        sizeof(math::Float3));

    vy::cook::RuntimeMeshletRecord dstMeshlet{};
    dstMeshlet.Center[0] = bounds.center[0];
    dstMeshlet.Center[1] = bounds.center[1];
    dstMeshlet.Center[2] = bounds.center[2];
    dstMeshlet.Radius = bounds.radius;
    dstMeshlet.ConeAxis[0] = bounds.cone_axis_s8[0];
    dstMeshlet.ConeAxis[1] = bounds.cone_axis_s8[1];
    dstMeshlet.ConeAxis[2] = bounds.cone_axis_s8[2];
    dstMeshlet.ConeCutoff = bounds.cone_cutoff_s8;
    dstMeshlet.VertexCount = static_cast<uint8_t>(src_meshlet.VertexCount);
    dstMeshlet.TriangleCount = static_cast<uint8_t>(src_meshlet.TriangleCount);
    dstMeshlet.PartIndex = static_cast<uint16_t>(part_index);

    if (use_32bit)
    {
        dstMeshlet.VertexOffset = static_cast<uint32_t>(out_mesh.MeshletVertices32.size());

        for (const uint32_t vertex : srcVerts)
        {
            out_mesh.MeshletVertices32.push_back(vertex - base_vertex);
        }
    }
    else
    {
        dstMeshlet.VertexOffset = static_cast<uint32_t>(out_mesh.MeshletVertices16.size());

        for (const uint32_t vertex : srcVerts)
        {
            out_mesh.MeshletVertices16.push_back(static_cast<uint16_t>(vertex - base_vertex));
        }
    }

    dstMeshlet.FirstTriangle = static_cast<uint32_t>(out_mesh.MeshletTriangles.size());

    for (uint32_t t = 0u; t < src_meshlet.TriangleCount; ++t)
    {
        const size_t triBase = static_cast<size_t>(t) * 3u;
        out_mesh.MeshletTriangles.push_back(
            vy::cook::PackMeshletTriangle(srcTris[triBase],
                                          srcTris[triBase + 1u],
                                          srcTris[triBase + 2u]));
    }

    out_mesh.Meshlets.push_back(dstMeshlet);
    return true;
}

bool AppendPartLodsAndMeshlets(const vy::cook::CookedMesh& cooked,
                               const vy::cook::CookedMeshPart& part,
                               int32_t part_index,
                               bool use_32bit,
                               vy::cook::MeshDrawPath draw_path,
                               std::span<const math::Float3> decoded_positions,
                               vy::cook::RuntimeMesh& out_mesh,
                               vy::cook::RuntimeMeshError& out_error)
{
    const bool emitIndexed =
        (draw_path == vy::cook::MeshDrawPath::Indexed || draw_path == vy::cook::MeshDrawPath::Both);
    const bool emitMeshlets =
        (draw_path == vy::cook::MeshDrawPath::Meshlets || draw_path == vy::cook::MeshDrawPath::Both);
    const uint32_t baseVertex = static_cast<uint32_t>(part.VertexOffset);

    out_mesh.Parts[static_cast<size_t>(part_index)].FirstLod = static_cast<uint32_t>(out_mesh.Lods.size());
    std::vector<uint32_t> absMeshletVerts;
    std::vector<uint8_t> localTris;

    for (const vy::cook::CookedLod& srcLod : part.Lods)
    {
        vy::cook::RuntimeLodRecord dstLod{};
        dstLod.SimplificationError = srcLod.SimplificationError;

        if (emitIndexed)
        {
            AppendLodIndices(cooked, srcLod, baseVertex, use_32bit, out_mesh, dstLod);
        }

        if (emitMeshlets && srcLod.MeshletCount > 0)
        {
            dstLod.FirstMeshlet = static_cast<uint32_t>(out_mesh.Meshlets.size());
            dstLod.MeshletCount = static_cast<uint32_t>(srcLod.MeshletCount);

            for (int32_t m = 0; m < srcLod.MeshletCount; ++m)
            {
                const vy::cook::CookedMeshlet& srcMeshlet =
                    cooked.Meshlets[static_cast<size_t>(srcLod.MeshletOffset) + static_cast<size_t>(m)];

                if (!AppendSingleMeshlet(cooked,
                                         srcMeshlet,
                                         part_index,
                                         baseVertex,
                                         use_32bit,
                                         decoded_positions,
                                         absMeshletVerts,
                                         localTris,
                                         out_mesh,
                                         out_error))
                {
                    return false;
                }
            }
        }

        out_mesh.Lods.push_back(dstLod);
    }

    out_error = vy::cook::RuntimeMeshError::Success;
    return true;
}

std::vector<std::byte> SerializeRuntimeMesh(const vy::cook::RuntimeMesh& mesh,
                                            std::span<const std::byte> names_bytes)
{
    foundation::content::BinaryWriter writer;
    writer.WriteTrivial(mesh.Header);

    const std::array<vy::cook::RuntimeSectionEntry, vy::cook::k_RuntimeMeshSectionCount> placeholder{};
    writer.WriteTrivialSpan<vy::cook::RuntimeSectionEntry>(placeholder);

    std::array<vy::cook::RuntimeSectionEntry, vy::cook::k_RuntimeMeshSectionCount> sections{};
    const auto writeSection = [&writer, &sections](int32_t section_idx,
                                                   std::span<const std::byte> payload,
                                                   uint32_t count)
    {
        if (payload.empty())
        {
            sections[static_cast<size_t>(section_idx)] = vy::cook::RuntimeSectionEntry{};
            return;
        }

        AlignWriterTo16(writer);
        sections[static_cast<size_t>(section_idx)] = vy::cook::RuntimeSectionEntry
        {
            .Offset = static_cast<uint64_t>(writer.Size()),
            .ByteSize = static_cast<uint32_t>(payload.size()),
            .Count = count,
        };
        writer.WriteBytes(payload);
    };

    const bool fullLayout =
        (mesh.Header.Flags & static_cast<uint32_t>(vy::cook::RuntimeMeshFlags::FullVertexLayout)) != 0u;

    writeSection(vy::cook::runtime_section::k_Parts,
                 std::as_bytes(std::span{ mesh.Parts }),
                 static_cast<uint32_t>(mesh.Parts.size()));
    writeSection(vy::cook::runtime_section::k_Lods,
                 std::as_bytes(std::span{ mesh.Lods }),
                 static_cast<uint32_t>(mesh.Lods.size()));
    writeSection(vy::cook::runtime_section::k_Meshlets,
                 std::as_bytes(std::span{ mesh.Meshlets }),
                 static_cast<uint32_t>(mesh.Meshlets.size()));

    if (fullLayout)
    {
        writeSection(vy::cook::runtime_section::k_Positions,
                     std::as_bytes(std::span{ mesh.FullPositions }),
                     static_cast<uint32_t>(mesh.FullPositions.size()));
        writeSection(vy::cook::runtime_section::k_Attributes,
                     std::as_bytes(std::span{ mesh.FullAttributes }),
                     static_cast<uint32_t>(mesh.FullAttributes.size()));
    }
    else
    {
        writeSection(vy::cook::runtime_section::k_Positions,
                     std::as_bytes(std::span{ mesh.QuantizedPositions }),
                     static_cast<uint32_t>(mesh.QuantizedPositions.size()));
        writeSection(vy::cook::runtime_section::k_Attributes,
                     std::as_bytes(std::span{ mesh.QuantizedAttributes }),
                     static_cast<uint32_t>(mesh.QuantizedAttributes.size()));
    }

    writeSection(vy::cook::runtime_section::k_Indices16,
                 std::as_bytes(std::span{ mesh.Indices16 }),
                 static_cast<uint32_t>(mesh.Indices16.size()));
    writeSection(vy::cook::runtime_section::k_Indices32,
                 std::as_bytes(std::span{ mesh.Indices32 }),
                 static_cast<uint32_t>(mesh.Indices32.size()));
    writeSection(vy::cook::runtime_section::k_MeshletVertices16,
                 std::as_bytes(std::span{ mesh.MeshletVertices16 }),
                 static_cast<uint32_t>(mesh.MeshletVertices16.size()));
    writeSection(vy::cook::runtime_section::k_MeshletVertices32,
                 std::as_bytes(std::span{ mesh.MeshletVertices32 }),
                 static_cast<uint32_t>(mesh.MeshletVertices32.size()));
    writeSection(vy::cook::runtime_section::k_MeshletTriangles,
                 std::as_bytes(std::span{ mesh.MeshletTriangles }),
                 static_cast<uint32_t>(mesh.MeshletTriangles.size()));
    writeSection(vy::cook::runtime_section::k_Names,
                 names_bytes,
                 static_cast<uint32_t>(mesh.Parts.size()));

    std::vector<std::byte> bytes = writer.TakeBytes();
    std::memcpy(bytes.data() + sizeof(vy::cook::RuntimeMeshHeader),
                sections.data(),
                sizeof(sections));
    return bytes;
}
} // namespace
