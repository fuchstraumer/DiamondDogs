#include "SphereSurfaceUpdate.hpp"
#include "MantleSources.hpp"
#include "PatchTransforms.hpp"
#include "SphereCheckpoint.hpp"
#include "SphereConstants.hpp"
#include "SphereFlood.hpp"
#include "SphereMud.hpp"
#include "SpherePlateDrift.hpp"
#include "SphereRain.hpp"
#include "SphereRifts.hpp"
#include "SphereScene.hpp"
#include "SphereRivers.hpp"
#include "SphereSurface.hpp"
#include "SphereTypes.hpp"
#include "SphereVolcanoes.hpp"
#include "SphereWaves.hpp"
#include "TerraneStrata.hpp"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <span>
#include <thread>
#include <utility>
#include <vector>

namespace continuum::sphere
{

namespace
{
    [[nodiscard]] float RemoveMean(std::vector<float>& io_values) noexcept;
    [[nodiscard]] double FastestKmPerMy(const std::vector<float>& vel) noexcept;
}

SurfaceUpdate::SurfaceUpdate(const SphereMeshData& mesh_data,
                             const RunOptions& run_options,
                             size_t source_slots,
                             planet::patch::DesertClock& desert_clock,
                             HostRunState& io_host) :
    Fields{},
    Map{},
    mesh{ mesh_data },
    options{ run_options },
    sourceSlots{ source_slots },
    desertClock{ desert_clock },
    host{ io_host },
    volcanoLava{},
    waves{},
    rain{ MakeRainField(mesh_data.Order, k_RainOrder) },
    rivers{},
    mud{},
    terraneIds{},
    lowShare{},
    plateGrid{}
{
    const size_t cells = static_cast<size_t>(mesh.CellCount);
    const bool hasMarkers = mesh.Order >= 3u;
    Fields.ThicknessKm.resize(cells);
    Fields.DynamicTopoKm.resize(cells);
    Fields.VelKmPerMy.resize(cells * 4u);
    Fields.OceanElevKm.resize(cells);
    Fields.OceanState.resize(cells * 2u);
    Fields.FlexureKm.resize(cells);
    Fields.ArcState.resize(HasVolcanoes(options) ? cells * 4u : 0u);
    Fields.MarkerHistory.resize(hasMarkers ? cells * 4u : 0u);
    Fields.RockTimes.resize((hasMarkers && HasRivers(options)) ? cells * 4u : 0u);
    Fields.TraitMass.resize(cells);
    Map.ElevationKm.resize(cells);
    Map.AboveSeaKm.resize(cells);
    Map.ConnectedOcean.resize(cells);
    terraneIds.resize(cells);
    lowShare.resize(cells, 0.5f);

    if (HasPlateDrift(options))
    {
        plateGrid = MakePlateDriftGrid(mesh.RadiusKm);
    }
}

void SurfaceUpdate::SolveSurface(const SurfaceMoment& moment)
{
    // Remove sphere-wide mean from dynamic topography so mantle swells/troughs stay volume-neutral.
    Map.DynamicTopoMeanKm = RemoveMean(Fields.DynamicTopoKm);
    Map.Cfl = FastestKmPerMy(Fields.VelKmPerMy) * moment.StepMy / mesh.DxKm;
    Map.PeakCfl = std::max(Map.PeakCfl, Map.Cfl);

    ComputeElevationField(Fields.ThicknessKm,
                          Fields.OceanElevKm,
                          Fields.OceanState,
                          Fields.FlexureKm,
                          Fields.DynamicTopoKm,
                          options.World.CrustBuoyancy,
                          Map.ElevationKm);
    Map.SeaLevelKm = SolveSeaLevelForWaterVolume(Map.ElevationKm, mesh.CellAreaKm2, options.World.WaterVolumeKm3);
    const float seaLevelF = static_cast<float>(Map.SeaLevelKm);

    for (size_t cell = 0u; cell < Map.ElevationKm.size(); ++cell)
    {
        Map.AboveSeaKm[cell] = Map.ElevationKm[cell] - seaLevelF;
    }

    // Closed depressions of the unified surface (depth below their spill height), a raw layer for L1
    // small orders have steps longer than the interval
    const double sinceUpdateMy = std::max(k_SurfaceUpdateMy, moment.StepMy);
    const double fillFraction = 1.0 - std::exp2(-sinceUpdateMy / k_BasinHalfFillMy);
    const FlowWays ways = HasRivers(options) ? FlowWays::SidesAndCorners : FlowWays::Sides;
    FloodLand(mesh, Fields.ThicknessKm, Map.ElevationKm, Map.SeaLevelKm, ways, Map.Flood);
    findConnectedOcean();
    Map.Depressions = SolveDepressions(mesh,
                                       Map.ElevationKm,
                                       Map.SeaLevelKm,
                                       k_DepressionMinDepthKm,
                                       fillFraction,
                                       Map.Flood,
                                       Map.Basins);
}

void SurfaceUpdate::findConnectedOcean()
{
    const std::span<const uint32_t> atSea = std::span{ Map.Flood.DownstreamFirst }.first(Map.Flood.FirstLand);

    // The flood starts with the same search, if it sees corners and has an ocean basin to start from.
    if (Map.Flood.Ways == FlowWays::SidesAndCorners && !atSea.empty())
    {
        Map.ConnectedOcean.assign(Map.ElevationKm.size(), 0u);

        for (const uint32_t cell : atSea)
        {
            Map.ConnectedOcean[cell] = 1u;
        }

        const auto isBelowSea = [](float above_sea_km) { return above_sea_km < 0.0f; };
        const int64_t belowSea = std::ranges::count_if(Map.AboveSeaKm, isBelowSea);
        Map.EnclosedBasinCells = static_cast<int32_t>(std::max(belowSea - std::ssize(atSea), int64_t{ 0 }));
    }
    else
    {
        const planet::patch::ConnectedOceanStats connected = planet::patch::FloodConnectedOceanSphere(
            mesh.Order,
            Fields.ThicknessKm,
            Map.AboveSeaKm,
            static_cast<float>(k_SeaBasinThickKm),
            Map.ConnectedOcean);
        Map.EnclosedBasinCells = connected.EnclosedBasinCells;
    }

    Map.PeakEnclosedBasinCells = std::max(Map.PeakEnclosedBasinCells, Map.EnclosedBasinCells);
}

void SurfaceUpdate::RunSlowProcesses(const SurfaceMoment& moment)
{
    SolveSurface(moment);
    SurfaceResult& result = host.Pending;

    if (HasVolcanoes(options))
    {
        const VolcanoFields volcanoFields
        {
            .ThicknessKm = Fields.ThicknessKm,
            .ArcState = Fields.ArcState,
            .OceanState = Fields.OceanState,
            .VelKmPerMy = Fields.VelKmPerMy,
        };
        UpdateVolcanoes(mesh, host.LiveSources, MakeVolcanoLaw(options), volcanoFields, moment.TimeMy, host.Volcanic, volcanoLava);
        std::swap(result.VolcanoLava, volcanoLava.PerCell);
    }

    if (HasWaves(options))
    {
        SolveWaves(mesh, Map.AboveSeaKm, Map.ConnectedOcean, MakeWaveLaw(options), waves);
        std::swap(result.WaveWear, waves.WearKmPerMy);
    }

    updateDeserts(moment);
    // The sink measures land height against this sea until the next update.
    result.SeaState = { static_cast<float>(Map.SeaLevelKm), Map.DynamicTopoMeanKm, 0.0f, 0.0f };
    result.BasinTarget = Map.Basins.FillTargetKm;

    if (HasRain(options))
    {
        SolveRain(Map.AboveSeaKm, options, rain);
        result.Rain = rain.Share;
    }

    updateRivers(moment);
    updateMud(moment);
    updateRifts(moment);
    updatePlateDrift(moment);
    result.IsThere = true;
}

// Only counts, for the rock of the erosion. The terrane is the one of the last marker pass.
void SurfaceUpdate::updateDeserts(const SurfaceMoment& moment)
{
    if (Fields.MarkerHistory.empty())
    {
        return;
    }

    for (size_t cell = 0u; cell < terraneIds.size(); ++cell)
    {
        terraneIds[cell] = Fields.MarkerHistory[cell * 4u];
    }

    desertClock.Add(terraneIds, Fields.ThicknessKm, Map.ElevationKm, Map.SeaLevelKm, moment.TimeMy - host.DesertUntilMy);
    host.DesertUntilMy = moment.TimeMy;
}

void SurfaceUpdate::updateRivers(const SurfaceMoment& moment)
{
    if (!HasRivers(options))
    {
        return;
    }

    if (!Fields.RockTimes.empty())
    {
        for (size_t cell = 0u; cell < lowShare.size(); ++cell)
        {
            lowShare[cell] = Fields.RockTimes[(cell * 4u) + 3u];
        }
    }

    const RiverLaw law = MakeRiverLaw(options, std::max(k_SurfaceUpdateMy, moment.StepMy));
    SolveRivers(mesh, Map.ElevationKm, Map.SeaLevelKm, Map.Flood, Map.Basins, lowShare, rain, law, rivers);
    std::swap(host.Pending.RiverWear, rivers.WearKmPerMy);
}

void SurfaceUpdate::updateMud(const SurfaceMoment& moment)
{
    const MudSurface surface
    {
        .ThicknessKm = Fields.ThicknessKm,
        .AboveSeaKm = Map.AboveSeaKm,
        .OceanState = Fields.OceanState,
        .BasinTargetKm = Map.Basins.FillTargetKm,
        .RiverWearKmPerMy = host.Pending.RiverWear,
        .WaveWearKmPerMy = host.Pending.WaveWear,
    };
    // one rain for the slopes of the planet: only the shares of its pieces count
    SolveMud(mesh, surface, MakeMudLaw(mesh, options, moment.StepMy, rain.At(0u)), mud);
    host.Pending.MudShare = mud.RoomShare;
    host.Pending.SeaState[2] = mud.LargestShare;

    if (HasSeaMud(options))
    {
        const std::span<const uint32_t> receiver = HasRivers(options) ? rivers.Receiver : Map.Flood.Receiver;
        SolveSeaMud(mesh, Map.Flood, receiver, mud.CellShedKm, moment.StepMy, seaMud);
        host.Pending.SeaMudSource = seaMud.SourceKmPerMy;
    }
}

void SurfaceUpdate::updateRifts(const SurfaceMoment& moment)
{
    host.Pending.NewSources.clear();
    host.Pending.RiftWasDropped = false;

    if (!moment.WantsRifts)
    {
        return;
    }

    std::vector<MantleSourceSpec> riftSources;
    const int32_t added = UpdateHeatRifts(mesh,
                                          Fields.ThicknessKm,
                                          Fields.TraitMass,
                                          options.HeatRift,
                                          moment.TimeMy,
                                          host.HeatRifts,
                                          riftSources);

    if (added <= 0)
    {
        return;
    }

    if (host.LiveSources.size() + riftSources.size() > sourceSlots)
    {
        host.HeatRifts.Events.pop_back();
        host.Pending.RiftWasDropped = true;
        return;
    }

    host.Pending.NewSources = std::move(riftSources);
}

void SurfaceUpdate::updatePlateDrift(const SurfaceMoment& moment)
{
    if (!HasPlateDrift(options))
    {
        return;
    }

    const std::vector<math::Double3> push = EvaluateCellFlow(host.LiveSources, moment.TimeMy, plateGrid.Dirs, mesh.RadiusKm);
    const std::vector<double> shares = ContinentShares(mesh, Fields.ThicknessKm);
    SolvePlateTurns(plateGrid, shares, push, PlateReachKm(options), host.Pending.PlateTurn);
}

SideThread::SideThread() : work{}, thread{ [this] { run(); } }
{
}

SideThread::~SideThread()
{
    WaitUntilIdle();
    turn.store(Turn::Quit, std::memory_order_release);
    turn.notify_one();
}

void SideThread::Start(std::function<void()> job)
{
    assert(turn.load(std::memory_order_acquire) == Turn::Owner);
    work = std::move(job);
    turn.store(Turn::Worker, std::memory_order_release);
    turn.notify_one();
}

void SideThread::WaitUntilIdle() const noexcept
{
    turn.wait(Turn::Worker, std::memory_order_acquire);
}

void SideThread::run()
{
    while (true)
    {
        turn.wait(Turn::Owner, std::memory_order_acquire);

        if (turn.load(std::memory_order_acquire) == Turn::Quit)
        {
            return;
        }

        work();
        turn.store(Turn::Owner, std::memory_order_release);
        turn.notify_one();
    }
}

namespace
{
    float RemoveMean(std::vector<float>& io_values) noexcept
    {
        double sum = 0.0;

        for (const float value : io_values)
        {
            sum += static_cast<double>(value);
        }

        const float mean = io_values.empty() ? 0.0f : static_cast<float>(sum / static_cast<double>(io_values.size()));

        if (mean != 0.0f)
        {
            for (float& value : io_values)
            {
                value -= mean;
            }
        }

        return mean;
    }

    double FastestKmPerMy(const std::vector<float>& vel) noexcept
    {
        double fastestSq = 0.0;

        for (size_t first = 0u; first < vel.size(); first += 4u)
        {
            const double x = static_cast<double>(vel[first]);
            const double y = static_cast<double>(vel[first + 1u]);
            const double z = static_cast<double>(vel[first + 2u]);
            fastestSq = std::max(fastestSq, (x * x) + (y * y) + (z * z));
        }

        return std::sqrt(fastestSq);
    }
}

}
