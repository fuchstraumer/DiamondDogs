#pragma once
#ifndef DIAMOND_DOGS_PLANET_CHECK_HARNESS_HPP
#define DIAMOND_DOGS_PLANET_CHECK_HARNESS_HPP
#include "StepState.hpp"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>

namespace planet
{
    class GpuBuffers;
    class PlanetSession;

    struct CheckContext
    {
        PlanetSession& Session;
        CrustFlagChoice CrustFlags{ CrustFlagChoice::Invalid };
        uint32_t SubgroupCap{ 1u };
        std::filesystem::path FrontSnapshotDir;
    };

    struct DispatchStage
    {
        std::string_view EntryPoint;
        uint32_t ThreadCount{ 0u };
    };

    struct ZeroBufferSpec
    {
        std::string_view BufferName;
        size_t ByteSize{ 0u };
        bool Readable{ false };
    };

    [[nodiscard]] bool AddZeroedBuffers(GpuBuffers& buffers, std::span<const ZeroBufferSpec> specs);

    [[nodiscard]] bool RunDispatches(PlanetSession& session,
                                     const PlanetShaders& shaders,
                                     const GpuBuffers& buffers,
                                     std::span<const DispatchStage> stages);
}

#endif // !DIAMOND_DOGS_PLANET_CHECK_HARNESS_HPP
