#pragma once
#ifndef DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
#define DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
#include "ClimateTypes.hpp"
#include "threading/CpuTopology.hpp"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <span>
#include <thread>
#include <vector>

namespace planet::climate
{
/** Chord between two cell centers projected onto the first cell's east and north axes. */
struct EdgeTangent
{
    double East;
    double North;
};

/** Unit direction of a cell edge in the local east and north frame, with the center distance in meters. */
struct EdgeOutwardUnit
{
    double East;
    double North;
    double DistanceM;
};

/** Returns the Magnus saturation vapour pressure in Pa for a temperature in degrees Celsius. */
[[nodiscard]] double SaturationVaporPressurePa(double temp_c) noexcept;

/** Returns the saturation specific humidity in kg/kg using the derived water-to-air molar mass ratio. */
[[nodiscard]] double SaturationSpecificHumidity(double temp_c,
                                                double pressure_pa,
                                                double water_air_molar_ratio) noexcept;

/** Legacy overload using Earth's dry-air molar mass ratio. */
[[nodiscard]] double SaturationSpecificHumidity(double temp_c, double pressure_pa) noexcept;

/** Returns d(q_sat)/dT in kg/kg/K for the given surface pressure and water-to-air molar mass ratio. */
[[nodiscard]] double DqStarDT(double temp_k,
                              double pressure_pa,
                              double water_air_molar_ratio) noexcept;

/** Legacy overload at Earth surface pressure and dry-air molar mass. */
[[nodiscard]] double DqStarDT(double temp_k) noexcept;

/** Returns the Arrhenius moisture-transport coefficient, clamped to the configured beta range. */
[[nodiscard]] double ComputeBeta(double t_surf_c, double beta0) noexcept;

[[nodiscard]] EdgeTangent ProjectChordToTangent(const SphereMeshFV& mesh,
                                                  int32_t cell,
                                                  int32_t neighbor) noexcept;

[[nodiscard]] EdgeOutwardUnit ComputeEdgeOutwardUnit(const SphereMeshFV& mesh,
                                                     int32_t cell,
                                                     int32_t neighbor) noexcept;

/** Projects per-cell east and north components onto Cartesian axes (mesh.CellCount values). */
void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<double> out_x,
                               std::span<double> out_y,
                               std::span<double> out_z) noexcept;

void ProjectTangentToCartesian(const SphereMeshFV& mesh,
                               std::span<const float> east,
                               std::span<const float> north,
                               std::span<float> out_x,
                               std::span<float> out_y,
                               std::span<float> out_z) noexcept;

[[nodiscard]] double DotDouble(std::span<const float> a, std::span<const float> b) noexcept;
[[nodiscard]] double DotDouble(std::span<const double> a, std::span<const double> b) noexcept;
[[nodiscard]] double Norm2Double(std::span<const double> a) noexcept;

/** Computes y += alpha * x. */
void AxpyDouble(std::span<double> y, double alpha, std::span<const double> x) noexcept;

/** Computes y = scale * y + x. */
void ScaleAddDouble(std::span<double> y, double scale, std::span<const double> x) noexcept;

void WidenToDouble(std::span<const float> src, std::span<double> dst) noexcept;
void NarrowToFloat(std::span<const double> src, std::span<float> dst) noexcept;

/** Blurs a pad_w by pad_h row-major field with a separable Gaussian and clamped edges. */
void GaussianBlur2D(int32_t pad_w,
                    int32_t pad_h,
                    double sigma_px,
                    std::span<const float> src,
                    std::vector<float>& dst,
                    std::vector<float>& scratch);

/** Returns the cached physical performance-core IDs for climate compute workers. */
[[nodiscard]] std::span<const uint32_t> GetPerformanceCoreIds() noexcept;

/** Executes body(worker_index, task_index) across [0, task_count) with lock-free atomic work claiming. */
template<typename Func>
void ParallelFor(int32_t task_count, int32_t max_threads, Func&& body)
{
    if (task_count <= 0)
    {
        return;
    }

    const std::span<const uint32_t> pCores = GetPerformanceCoreIds();
    const int32_t defaultThreads = !pCores.empty()
        ? static_cast<int32_t>(pCores.size())
        : std::max(1, static_cast<int32_t>(std::thread::hardware_concurrency()));
    const int32_t limit = (max_threads > 0) ? std::min(defaultThreads, max_threads) : defaultThreads;
    const int32_t workerCount = std::min(task_count, limit);

    const foundation::threading::ScopedThreadPin mainPin(pCores);

    if (workerCount <= 1)
    {
        for (int32_t idx = 0; idx < task_count; ++idx)
        {
            body(0, idx);
        }

        return;
    }

    std::atomic<int32_t> nextTask{ 0 };
    std::vector<std::jthread> workers;
    workers.reserve(static_cast<size_t>(workerCount - 1));

    const auto runWorker = [&nextTask, task_count, pCores, &body](int32_t worker_idx)
    {
        if (worker_idx > 0 && !pCores.empty())
        {
            (void)foundation::threading::PinCurrentThread(pCores);
        }

        while (true)
        {
            const int32_t idx = nextTask.fetch_add(1, std::memory_order_relaxed);

            if (idx >= task_count)
            {
                break;
            }

            body(worker_idx, idx);
        }
    };

    for (int32_t w = 1; w < workerCount; ++w)
    {
        workers.emplace_back(runWorker, w);
    }

    runWorker(0);
}
}

#endif // !DIAMOND_DOGS_PLANET_GEN_CLIMATE_MATH_HPP
