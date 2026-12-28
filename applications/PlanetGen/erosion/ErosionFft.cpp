#include "ErosionFft.hpp"
#include "Declarations.hpp"
#include "ErosionGpu.hpp"
#include "ErosionIo.hpp"
#include "ErosionTypes.hpp"
#include "GraphBuilder.hpp"
#include "HeadlessBoot.hpp"
#include "LoomGraph.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <iostream>
#include <memory>
#include <numbers>
#include <random>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace
{
    namespace ep = planet_erosion_shaders::ErosionPatch;

    constexpr loom::ResourceKey<loom::Buffer> k_FftDataKey{ "Erosion.FftData" };
    constexpr loom::PassGroupKey k_FftGroupKey{ "Erosion.FftGroup" };
    constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;
    constexpr int32_t k_FftSizes[]{ 256, 512, 1024 };

    // Complex values are interleaved (real, imaginary), size * size of them.
    [[nodiscard]] bool RunFft2D(HeadlessBoot& boot,
                                int32_t size,
                                planet::erosion::FftDirection direction,
                                std::span<const float> in_field,
                                std::vector<float>& out_field);
    [[nodiscard]] std::vector<float> MakeRandomComplexField(int32_t size, uint32_t seed);
    [[nodiscard]] std::vector<float> MakeTerrainLikeRealField(int32_t size, uint32_t seed);
    [[nodiscard]] bool RunCase(HeadlessBoot& boot,
                               const std::filesystem::path& out_dir,
                               std::string_view case_name,
                               int32_t size,
                               std::span<const float> input);
}

namespace planet::erosion
{
    void AddFft2D(loom::SequenceBuilder& seq,
                  loom::GraphBuilder& graph,
                  loom::ResourceKey<loom::Buffer> data,
                  int32_t size,
                  FftDirection direction,
                  std::string_view pass_name_prefix)
    {
        const uint32_t groupCount = static_cast<uint32_t>(size) / 4u;
        const uint32_t threadCount = groupCount * 256u;
        const uint32_t inverse = (direction == FftDirection::Inverse) ? 1u : 0u;

        const ep::ErosionFftRowsCS::Params<planet_erosion_shaders::CookProfile::Spirv> rowParams
        {
            static_cast<uint32_t>(size),
            inverse,
        };
        const ep::ErosionFftColumnsCS::Params<planet_erosion_shaders::CookProfile::Spirv> columnParams
        {
            static_cast<uint32_t>(size),
            inverse,
        };

        const auto buildRows = [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", "ErosionFftRowsCS");
            pass.Bind("FftDataRW", data);
            pass.StaticParams(rowParams);
            pass.DispatchThreads(static_cast<int32_t>(threadCount), 1, 1);
        };
        const auto buildColumns = [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ErosionPatch", "ErosionFftColumnsCS");
            pass.Bind("FftDataRW", data);
            pass.StaticParams(columnParams);
            pass.DispatchThreads(static_cast<int32_t>(threadCount), 1, 1);
        };

        const loom::PassKey rowsKey = loom::PassKey::FromName(graph, std::format("{}.Rows", pass_name_prefix));
        const loom::PassKey columnsKey = loom::PassKey::FromName(graph, std::format("{}.Columns", pass_name_prefix));
        seq.AddDispatch(rowsKey, k_Trigger, k_Queue, buildRows);
        seq.AddDispatch(columnsKey, k_Trigger, k_Queue, buildColumns);
    }

    bool RunFftSelfTest(HeadlessBoot& boot, const std::filesystem::path& out_dir)
    {
        std::error_code error;
        std::filesystem::create_directories(out_dir, error);

        if (error)
        {
            std::cerr << std::format("PlanetErosionPatch: cannot create {}\n", out_dir.string());
            return false;
        }

        for (const int32_t size : k_FftSizes)
        {
            const std::vector<float> randomField = MakeRandomComplexField(size, 1234u + static_cast<uint32_t>(size));
            const std::vector<float> terrainField = MakeTerrainLikeRealField(size, 99u + static_cast<uint32_t>(size));

            if (!RunCase(boot, out_dir, "random", size, randomField) ||
                !RunCase(boot, out_dir, "real", size, terrainField))
            {
                return false;
            }
        }

        std::cout << std::format("FFT self-test files written to {}\n", out_dir.string());
        return true;
    }
}

namespace
{
    bool RunFft2D(HeadlessBoot& boot,
                  int32_t size,
                  planet::erosion::FftDirection direction,
                  std::span<const float> in_field,
                  std::vector<float>& out_field)
    {
        using namespace planet::erosion;
        const int64_t byteSize = static_cast<int64_t>(in_field.size_bytes());
        out_field.assign(in_field.size(), 0.0f);

        loom::GraphBuilder builder{ "ErosionFft", "planet_erosion_shaders" };
        builder.Import(loom::BufferImportDeclaration{ .Key = k_FftDataKey, .ByteSize = byteSize });

        const auto buildSequence = [&](loom::SequenceBuilder& seq)
        {
            loom::PassGroupScope scope = seq.OpenGroup(k_FftGroupKey);
            AddFft2D(seq, builder, k_FftDataKey, size, direction, "Erosion.Fft");
        };
        builder.AddSequence(Keys::MainSequence, buildSequence);

        std::unique_ptr<loom::Graph> graph = CompileAndRealize(boot, builder, "fft");

        if (graph == nullptr)
        {
            return false;
        }

        ResourceContext& resources = boot.Gpu.Resources();
        GraphicsResource handles[2]{};

        const bool uploaded =
            CreateAndSupplyBufferBytes(resources, *graph, k_FftDataKey, std::as_bytes(in_field),
                                       k_GpuUav, ResourceDomain::GPUOnly, "Erosion.Fft.Data", handles[0]) &&
            CreateReadbackBuffer(resources, static_cast<uint64_t>(byteSize), "Erosion.Fft.Readback", handles[1]);

        const bool ran =
            uploaded &&
            WaitGraphReady(*graph, resources) &&
            TickPassGroup(*graph, resources, k_FftGroupKey) &&
            ReadbackBytes(resources, *graph, handles[0], handles[1], std::as_writable_bytes(std::span{ out_field }));

        graph.reset();
        DestroyHandles(resources, handles);
        return ran;
    }

    std::vector<float> MakeRandomComplexField(int32_t size, uint32_t seed)
    {
        std::mt19937 generator{ seed };
        std::uniform_real_distribution<float> distribution{ -1.0f, 1.0f };
        std::vector<float> field(static_cast<size_t>(size) * static_cast<size_t>(size) * 2u);

        for (float& value : field)
        {
            value = distribution(generator);
        }

        return field;
    }

    std::vector<float> MakeTerrainLikeRealField(int32_t size, uint32_t seed)
    {
        std::mt19937 generator{ seed };
        std::uniform_real_distribution<float> noise{ -100.0f, 100.0f };
        std::vector<float> field(static_cast<size_t>(size) * static_cast<size_t>(size) * 2u, 0.0f);
        const double twoPi = 2.0 * std::numbers::pi;

        for (int32_t y = 0; y < size; ++y)
        {
            for (int32_t x = 0; x < size; ++x)
            {
                const double u = static_cast<double>(x) / static_cast<double>(size);
                const double v = static_cast<double>(y) / static_cast<double>(size);
                const double sines =
                    2000.0 * std::sin(twoPi * (3.0 * u + 2.0 * v)) +
                    1000.0 * std::sin(twoPi * (7.0 * u - 5.0 * v) + 1.0) +
                    500.0 * std::sin(twoPi * (23.0 * u + 17.0 * v) + 2.0) +
                    250.0 * std::sin(twoPi * (61.0 * u - 47.0 * v) + 3.0);
                const double height = 2500.0 + 0.5 * sines + static_cast<double>(noise(generator));
                const size_t index = (static_cast<size_t>(y) * static_cast<size_t>(size) + static_cast<size_t>(x)) * 2u;
                field[index] = static_cast<float>(std::clamp(height, 0.0, 5000.0));
            }
        }

        return field;
    }

    bool RunCase(HeadlessBoot& boot,
                 const std::filesystem::path& out_dir,
                 std::string_view case_name,
                 int32_t size,
                 std::span<const float> input)
    {
        using namespace planet::erosion;
        std::vector<float> forward;
        std::vector<float> roundTrip;

        if (!RunFft2D(boot, size, FftDirection::Forward, input, forward) ||
            !RunFft2D(boot, size, FftDirection::Inverse, forward, roundTrip))
        {
            std::cerr << std::format("PlanetErosionPatch: FFT {} {} failed\n", case_name, size);
            return false;
        }

        const int32_t width = size * 2;
        const std::string stem = std::format("{}_{}", case_name, size);

        return WriteNpyFloat2D(out_dir / (stem + "_in.npy"), size, width, input) &&
               WriteNpyFloat2D(out_dir / (stem + "_fwd.npy"), size, width, forward) &&
               WriteNpyFloat2D(out_dir / (stem + "_roundtrip.npy"), size, width, roundTrip);
    }
}
