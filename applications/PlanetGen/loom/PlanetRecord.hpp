#pragma once
#ifndef DIAMOND_DOGS_PLANET_LOOM_RECORD_HPP
#define DIAMOND_DOGS_PLANET_LOOM_RECORD_HPP

#include "PlanetPresets.hpp"
#include "StepState.hpp"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace planet_loom
{
    enum class RecordLayout : uint8_t
    {
        Invalid = 0,
        Stacked,
        Single,
    };

    struct PlanetRecordOptions
    {
        std::filesystem::path OutputDir;
        std::string Prefix;
        std::vector<uint32_t> Layers;
        RecordLayout Layout;
        PlanetPreset Preset;
        ShapingPreset Shaping;
        uint64_t Seed;
        uint32_t Order;
        uint32_t Steps;
        float Dt;
        uint32_t Width;
        uint32_t Height;
        uint32_t Projection;
        uint32_t RecordEvery;
        int32_t FrameRate;
        int32_t ConstantQp;
        int32_t GopLength;
        int32_t QualityLevel;
        std::optional<int32_t> QueueOverride;
        bool RawAnnexB;
        bool Words;
        bool ValidationFull;
        bool Timestamps;
        bool PlumesEnabled;
        bool RiftEnabled;
        bool ErosionEnabled;
        bool Explain;
    };

    /** Runs headless PlanetGenLoom simulation and encodes one or more HEVC streams directly on the GPU
     *  encode queues, spreading streams across available NVENC queues. */
    [[nodiscard]] bool RunRecordSimulation(std::span<char* const> arguments,
                                           const PlanetRecordOptions& options,
                                           const planet::HealpixInitialState& initial);
}

#endif // !DIAMOND_DOGS_PLANET_LOOM_RECORD_HPP
