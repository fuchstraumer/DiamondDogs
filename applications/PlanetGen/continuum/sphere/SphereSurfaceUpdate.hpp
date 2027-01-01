#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_UPDATE_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_UPDATE_HPP

#include "SphereFlood.hpp"
#include "SphereMud.hpp"
#include "SphereSeaMud.hpp"
#include "SpherePlateDrift.hpp"
#include "SphereRain.hpp"
#include "SphereRivers.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include "SphereVolcanoes.hpp"
#include "SphereWaves.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace planet::patch
{
    class DesertClock;
}

namespace continuum::sphere
{

struct HostRunState;

// The planet as the GPU had it at one moment
struct SurfaceFields
{
    std::vector<float> ThicknessKm;
    std::vector<float> DynamicTopoKm; // SolveSurface takes its mean away
    std::vector<float> VelKmPerMy;    // 4 floats per cell
    std::vector<float> OceanElevKm;
    std::vector<float> OceanState;    // 2 floats per cell
    std::vector<float> FlexureKm;
    std::vector<float> ArcState;      // 4 floats per cell, only with separate volcanoes
    std::vector<float> MarkerHistory; // 4 floats per cell, only with markers
    std::vector<float> RockTimes;     // 4 floats per cell, only with markers
    std::vector<float> TraitMass;
};

// What follows from the fields: the height, the sea, and the way of the water
struct SurfaceMap
{
    std::vector<float> ElevationKm;
    std::vector<float> AboveSeaKm;
    std::vector<uint8_t> ConnectedOcean;
    LandFlood Flood;
    BasinMap Basins;
    DepressionStats Depressions;
    double SeaLevelKm;
    float DynamicTopoMeanKm;
    int32_t EnclosedBasinCells;
    int32_t PeakEnclosedBasinCells;
    double Cfl;
    double PeakCfl;
};

struct SurfaceMoment
{
    double TimeMy;
    double StepMy;
    bool WantsRifts;
};

/** The CPU work of the slow processes. It has all its memory, so that another thread can own it for one update. */
class SurfaceUpdate final
{
public:
    SurfaceUpdate(const SphereMeshData& mesh,
                  const RunOptions& options,
                  size_t source_slots,
                  planet::patch::DesertClock& desert_clock,
                  HostRunState& io_host);

    /** Finds the surface of Fields: Map. */
    void SolveSurface(const SurfaceMoment& moment);
    /** SolveSurface, then volcanoes, waves, deserts, rain, rivers, mud, and heat rifts. Leaves the result in the host state. */
    void RunSlowProcesses(const SurfaceMoment& moment);

    SurfaceFields Fields;
    SurfaceMap Map;

private:
    void updateDeserts(const SurfaceMoment& moment);
    void findConnectedOcean();
    void updateRivers(const SurfaceMoment& moment);
    void updateMud(const SurfaceMoment& moment);
    void updateRifts(const SurfaceMoment& moment);
    void updatePlateDrift(const SurfaceMoment& moment);

    const SphereMeshData& mesh;
    const RunOptions& options;
    size_t sourceSlots;
    planet::patch::DesertClock& desertClock;
    HostRunState& host;
    VolcanoLava volcanoLava;
    WaveMap waves;
    RainField rain;
    RiverMap rivers;
    MudMap mud;
    SeaMudMap seaMud;
    std::vector<float> terraneIds;
    std::vector<float> lowShare;
    PlateDriftGrid plateGrid;
};

/** One thread that does one job at a time beside its owner. The owner hands the data over with Start and has it back
 * after WaitUntilIdle. One atomic says whose turn it is, so there is no lock. */
class SideThread final
{
public:
    SideThread();
    ~SideThread();
    SideThread(const SideThread&) = delete;
    SideThread& operator=(const SideThread&) = delete;

    /** The thread must be idle. */
    void Start(std::function<void()> job);
    void WaitUntilIdle() const noexcept;

private:
    enum class Turn : uint32_t
    {
        Owner = 0,
        Worker,
        Quit,
    };

    void run();

    std::function<void()> work;
    std::atomic<Turn> turn{ Turn::Owner };
    std::jthread thread;
};

}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_SURFACE_UPDATE_HPP
