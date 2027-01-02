#pragma once
#ifndef DIAMOND_DOGS_VERITY_COOK_FBX_MESH_EXTRACT_KIND_HPP
#define DIAMOND_DOGS_VERITY_COOK_FBX_MESH_EXTRACT_KIND_HPP
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include "reflect/SchemaHash.hpp"
#include "verity/cook/CanonicalMesh.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>

namespace vy::cook
{
inline constexpr uint32_t k_UfbxVersionPin = 23001u; // ufbx 0.23.1

/** @brief Parameters controlling child-process FBX extraction via VerityMeshImporter. */
struct FbxMeshExtractParams
{
    std::string SourceNodeFilter;
    float UnitScaleMeters{ 1.0f };
    bool KeepTangents{ true };
    bool SimulateCrash{ false };
};
} // namespace vy::cook

namespace foundation::reflect
{
template<>
struct Describe<vy::cook::FbxMeshExtractParams>
{
    using T = vy::cook::FbxMeshExtractParams;

    static constexpr std::string_view Name = "vy.cook.FbxMeshExtractParams";
    static constexpr std::tuple Fields
    {
        Field<T, std::string>{ "SourceNodeFilter", &T::SourceNodeFilter },
        Field<T, float>{ "UnitScaleMeters",
                         &T::UnitScaleMeters,
                         FieldMetadata{ .Range = FieldRange{ 1.0e-4, 1.0e4 } } },
        Field<T, bool>{ "KeepTangents", &T::KeepTangents },
        Field<T, bool>{ "SimulateCrash", &T::SimulateCrash },
    };
};
} // namespace foundation::reflect

namespace vy::cook
{
/** @brief Invokes VerityMeshImporter as a child process to extract an FBX source into DDMC Mesh/Canonical. */
struct FbxMeshExtractKind
{
    static constexpr std::string_view Name{ "vy.FbxMeshExtract" };
    static constexpr uint32_t Version{ (k_UfbxVersionPin * 100u) + 2u };
    static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
    static constexpr uint64_t ParamsSchema{ foundation::reflect::SchemaHash<FbxMeshExtractParams>() };
    static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
    static constexpr cc::ChildProcessRules ChildProcess
    {
        .TimeoutSeconds = 120,
        .MaxCrashes = 3,
        .CrashWindowSeconds = 600,
    };
    using Params = FbxMeshExtractParams;
    static constexpr std::array Slots
    {
        cc::Slot{ "Importer", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, cc::k_ToolPayload },
        cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes, "Source" },
    };
    static constexpr std::array Outputs
    {
        cc::Output{ "Mesh", cc::ArtifactKind::CpuBytes, k_CanonicalMeshPayload },
    };

    /** @brief Returns a conservative RAM estimate in bytes for the child FBX importer process. */
    [[nodiscard]] static uint64_t RamBytes(const Params& params, const cc::Inputs& inputs);

    /** @brief Executes VerityMeshImporter via cc::RunTool and validates the resulting DDMC artifact. */
    [[nodiscard]] static foundation::Task<cc::KindResult> Run(const Params& params,
                                                              cc::Inputs inputs,
                                                              cc::Context& context);
};
} // namespace vy::cook

#endif // !DIAMOND_DOGS_VERITY_COOK_FBX_MESH_EXTRACT_KIND_HPP
