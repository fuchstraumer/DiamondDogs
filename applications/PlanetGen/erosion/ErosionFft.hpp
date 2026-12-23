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

    // Adds a 2D FFT of the size x size complex buffer `data` to the sequence: a row pass, then a column pass, in
    // place. The buffer holds float2 (real, imaginary), row-major. The size is 256, 512 or 1024. Forward uses e^-i and
    // does not scale. Inverse uses e^+i and scales by 1 / size per axis. The caller imports the buffer and opens
    // the pass group. The pass names are pass_name_prefix + ".Rows" and ".Columns".
    void AddFft2D(loom::SequenceBuilder& seq,
                  loom::GraphBuilder& graph,
                  loom::ResourceKey<loom::Buffer> data,
                  int32_t size,
                  FftDirection direction,
                  std::string_view pass_name_prefix);

    // Runs the FFT on the GPU for sizes 256, 512 and 1024 on a random complex field and on a real terrain-like field.
    // For each case it writes <name>_<size>_in.npy, _fwd.npy and _roundtrip.npy to out_dir. Each file is a float32
    // array of shape (size, 2 * size): view it as complex64 of shape (size, size). fft_check.py compares the files
    // with numpy.
    [[nodiscard]] bool RunFftSelfTest(HeadlessBoot& boot, const std::filesystem::path& out_dir);
}

#endif // !DIAMOND_DOGS_PLANET_GEN_EROSION_FFT_HPP
