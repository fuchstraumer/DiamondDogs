#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_EROSION_FFT_HPP
#define DIAMOND_DOGS_PLANET_GEN_EROSION_FFT_HPP
#include "LoomKeys.hpp"
#include <cstdint>
#include <filesystem>
#include <string_view>

struct HeadlessBoot;

namespace loom
{
    class GraphBuilder;
    class SequenceBuilder;
}

namespace planet::erosion
{
    enum class FftDirection : uint8_t
    {
        Invalid = 0,
        Forward = 1,
        Inverse = 2,
    };

    // Appends in-place row/column passes ("<prefix>.Rows", "<prefix>.Columns") for a square float2 2D FFT
    // (size in {256, 512, 1024}; forward = unscaled e^-i, inverse = 1/size per axis e^+i). Caller opens the pass group.
    void AddFft2D(loom::SequenceBuilder& seq,
                  loom::GraphBuilder& graph,
                  loom::ResourceKey<loom::Buffer> data,
                  int32_t size,
                  FftDirection direction,
                  std::string_view pass_name_prefix);

    // Runs 256/512/1024 forward+inverse GPU FFT tests and dumps float32 (N, 2N) .npy files to out_dir for fft_check.py.
    [[nodiscard]] bool RunFftSelfTest(HeadlessBoot& boot, const std::filesystem::path& out_dir);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_FFT_HPP
