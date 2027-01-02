#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_MESH_PACK_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_MESH_PACK_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/cook/MeshCookKinds.hpp"
#include "verity/cook/RuntimeMesh.hpp"
#include <array>
#include <cstdint>
#include <string_view>
#include <tuple>

namespace vy::cook
{
/** @brief Parameters for vy.MeshPack controlling draw path and position quantization policy. */
struct MeshPackParams
{
    MeshDrawPath DrawPath{ MeshDrawPath::Both };
    float MaxPositionStep{ k_DefaultMaxPositionStep };
    float StepOverride{ 0.0f };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::MeshPackParams>
{
    using T = vy::cook::MeshPackParams;

    static constexpr std::string_view Name = "vy.cook.MeshPackParams";
    static constexpr std::tuple Fields
    {
        Field<T, vy::cook::MeshDrawPath>{ "DrawPath", &T::DrawPath },
        Field<T, float>{ "MaxPositionStep",
                         &T::MaxPositionStep,
                         FieldMetadata{ .Range = FieldRange{ 1.0e-6, 1.0 } } },
        Field<T, float>{ "StepOverride",
                         &T::StepOverride,
                         FieldMetadata{ .Range = FieldRange{ 0.0, 1.0 } } },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Packs a DDMK Mesh/Cooked artifact into a 16-byte-aligned DDMR v1 Mesh/Runtime artifact. */
struct MeshPackKind
{
    static constexpr std::string_view Name{ "vy.MeshPack" };
    static constexpr uint32_t Version{ (k_MeshoptimizerVersionPin * 100u) + 1u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<MeshPackParams>() };
    using Params = MeshPackParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Cooked", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, k_CookedMeshPayload },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Runtime", cc::ArtifactKind::CpuBytes, k_RuntimeMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for packing a DDMK mesh into DDMR v1. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Packs a DDMK Mesh/Cooked artifact on a worker thread and writes DDMR v1 bytes. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_MESH_PACK_KIND_HPP
