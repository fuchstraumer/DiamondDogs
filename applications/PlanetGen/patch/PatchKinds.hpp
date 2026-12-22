#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_PATCH_KINDS_HPP
#define DIAMOND_DOGS_PLANET_GEN_PATCH_KINDS_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "async/Task.hpp"
#include "reflect/Describe.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace cc
{
    class KindRegistry;
}

namespace planet::patch
{
    struct ConnectedOceanPatchParams
    {
        float SeaLevelM{ 0.0f };
        bool KeepEnclosed{ false };
    };

    struct ExtractContinuumPatchParams
    {
        std::string RunDir;
        int32_t FrameIndex{ -1 };
        double TargetTimeMy{ 0.0 };
        double CenterLatDeg{ 0.0 };
        double CenterLonDeg{ 0.0 };
        double SizeKm{ 640.0 };
        uint32_t InnerPx{ 512u };
        uint32_t MarginPx{ 128u };
        double InflowContext{ 2.5 };
        bool UseL0ConnectedOcean{ true };
        bool KeepEnclosedOcean{ false };
    };

    // Takes a 2D height field (cc::field::FieldSamples) and emits border-connected Ocean and EnclosedBasin masks.
    struct ConnectedOceanPatchKind
    {
        static constexpr std::string_view Name{ "planet.ConnectedOceanPatch" };
        static constexpr uint32_t Version{ 1u };
        using Params = ConnectedOceanPatchParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Height", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Ocean", cc::ArtifactKind::CpuBytes },
            cc::Output{ "EnclosedBasin", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // Extracts a gnomonic L1 erosion patch from a PlanetContinuumSphere raw capture into cc::field::FieldSamples outputs.
    struct ExtractContinuumPatchKind
    {
        static constexpr std::string_view Name{ "planet.ExtractContinuumPatch" };
        static constexpr uint32_t Version{ 1u };
        using Params = ExtractContinuumPatchParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ "StartM", cc::ArtifactKind::CpuBytes },
            cc::Output{ "UMPerYr", cc::ArtifactKind::CpuBytes },
            cc::Output{ "KMult", cc::ArtifactKind::CpuBytes },
            cc::Output{ "Ocean", cc::ArtifactKind::CpuBytes },
            cc::Output{ "EdgeInflowM2", cc::ArtifactKind::CpuBytes },
            cc::Output{ "BasinFillKm", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    // Registers all planet patch kinds into the ContentCompiler registry. Empty return means success.
    [[nodiscard]] std::vector<cc::Diagnostic> RegisterPatchKinds(cc::KindRegistry& registry);
}

namespace foundation::reflect
{
    template<>
    struct Describe<planet::patch::ConnectedOceanPatchParams>
    {
        using T = planet::patch::ConnectedOceanPatchParams;

        static constexpr std::string_view Name = "planet.ConnectedOceanPatchParams";
        static constexpr std::tuple Fields
        {
            Field<T, float>{ "SeaLevelM", &T::SeaLevelM },
            Field<T, bool>{ "KeepEnclosed", &T::KeepEnclosed },
        };
    };

    template<>
    struct Describe<planet::patch::ExtractContinuumPatchParams>
    {
        using T = planet::patch::ExtractContinuumPatchParams;

        static constexpr std::string_view Name = "planet.ExtractContinuumPatchParams";
        static constexpr std::tuple Fields
        {
            Field<T, std::string>{ "RunDir", &T::RunDir },
            Field<T, int32_t>{ "FrameIndex", &T::FrameIndex },
            Field<T, double>{ "TargetTimeMy", &T::TargetTimeMy },
            Field<T, double>{ "CenterLatDeg", &T::CenterLatDeg },
            Field<T, double>{ "CenterLonDeg", &T::CenterLonDeg },
            Field<T, double>{ "SizeKm", &T::SizeKm },
            Field<T, uint32_t>{ "InnerPx", &T::InnerPx },
            Field<T, uint32_t>{ "MarginPx", &T::MarginPx },
            Field<T, double>{ "InflowContext", &T::InflowContext },
            Field<T, bool>{ "UseL0ConnectedOcean", &T::UseL0ConnectedOcean },
            Field<T, bool>{ "KeepEnclosedOcean", &T::KeepEnclosedOcean },
        };
    };
}

#endif // !DIAMOND_DOGS_PLANET_GEN_PATCH_KINDS_HPP
