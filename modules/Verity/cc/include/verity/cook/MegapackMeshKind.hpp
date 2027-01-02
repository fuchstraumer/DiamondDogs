#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_MEGAPACK_MESH_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_MEGAPACK_MESH_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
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

namespace vy::cook
{
/** @brief Parameters controlling in-process megapack .mesh v3 decoding to Mesh/Canonical. */
struct MegapackMeshImportParams
{
    std::string SourceNodeFilter;
    float UnitScaleMeters{ 1.0f };
};

/** @brief Validation or decode error returned by DecodeMegapackMeshV3. */
enum class MegapackMeshError : uint8_t
{
    Invalid = 0,
    Success = 1,
    Truncated = 2,
    InvalidMagic = 3,
    UnsupportedVersion = 4,
    InvalidLayout = 5,
    IndexOutOfRange = 6,
    EmptySelection = 7,
    AmbiguousNodeFilter = 8,
};

/** @brief Returns a stable text name for a MegapackMeshError value. */
[[nodiscard]] std::string_view ToString(MegapackMeshError error) noexcept;

/** @brief Decodes a megapack .mesh v3 buffer directly into a validated Stage 2 CanonicalMesh. */
[[nodiscard]] std::expected<CanonicalMesh, MegapackMeshError> DecodeMegapackMeshV3(
    std::span<const std::byte> bytes,
    std::string_view node_filter,
    float unit_scale_meters);
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::MegapackMeshImportParams>
{
    using T = vy::cook::MegapackMeshImportParams;

    static constexpr std::string_view Name = "vy.cook.MegapackMeshImportParams";
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "SourceNodeFilter", &T::SourceNodeFilter },
        Field<T, float>{ "UnitScaleMeters",
                         &T::UnitScaleMeters,
                         FieldMetadata{ .Range = FieldRange{ 1.0e-4, 1.0e4 } } },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Decodes a pre-packed megapack .mesh v3 Source artifact into DDMC Mesh/Canonical. */
struct MegapackMeshImportKind
{
    static constexpr std::string_view Name{ "vy.MegapackMeshImport" };
    static constexpr uint32_t Version{ 4 };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MegapackMeshImportParams>() };
    using Params = MegapackMeshImportParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Source" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Mesh", cc::ArtifactKind::CpuBytes, k_CanonicalMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for decoding a megapack .mesh v3 payload. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Decodes Source .mesh v3 bytes on a worker thread and emits a validated DDMC Mesh/Canonical artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_MEGAPACK_MESH_KIND_HPP
