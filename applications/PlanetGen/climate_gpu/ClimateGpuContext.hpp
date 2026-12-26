#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_CONTEXT_HPP
#define DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_CONTEXT_HPP

#include "ClimateGpuTypes.hpp"
#include "GpuSolverTypes.hpp"
#include "ResourceTypes.hpp"
#include "RhiHandle.hpp"
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

struct HeadlessBoot;
class ResourceContext;

namespace loom
{
class Graph;
}

namespace planet::climate::gpu
{
enum class ClimateGpuValidation : uint8_t
{
    Invalid = 0,
    None = 1,
    Full = 2,
};

enum class ClimateGpuProfile : uint8_t
{
    Invalid = 0,
    Bound = 1,
    DeviceAddress = 2,
};

struct ClimateGpuContextConfig
{
    uint32_t Order;
    int32_t PreSweeps;
    int32_t PostSweeps;
    planet::solver::GpuCycleKind CycleKind;
    int32_t WCycleStartLevel;
    ClimateGpuValidation Validation;
    ClimateGpuProfile Profile;
    std::span<char* const> CommandLineArgs;
};

struct ClimateScalarGpuBuffers
{
    std::vector<GraphicsResource> Uniforms;
    GraphicsResource Diag;
    GraphicsResource Nbr03;
    GraphicsResource Nbr47;
    GraphicsResource Off03;
    GraphicsResource Off47;
    GraphicsResource ActiveMask;
    GraphicsResource OuterX;
    GraphicsResource OuterB;
    GraphicsResource BicgScalars;
    GraphicsResource OuterXReadback;
    GraphicsResource ScalarsReadback;
};

struct ClimateBlock2GpuBuffers
{
    std::vector<GraphicsResource> Uniforms;
    GraphicsResource Diag;
    GraphicsResource Nbr03;
    GraphicsResource Nbr47;
    GraphicsResource Off00_03;
    GraphicsResource Off00_47;
    GraphicsResource Off11_03;
    GraphicsResource Off11_47;
    GraphicsResource OuterX;
    GraphicsResource OuterB;
    GraphicsResource BicgScalars;
    GraphicsResource OuterXReadback;
    GraphicsResource ScalarsReadback;
};

struct ClimateEnergyWindsGpuBuffers
{
    GraphicsResource Uniforms;
    GraphicsResource CellDirSinLat;
    GraphicsResource CellBasisEast;
    GraphicsResource CellBasisNorth;
    GraphicsResource CellRingIdx;
    GraphicsResource CellMaskFlags;
    GraphicsResource SurfaceProps;
    GraphicsResource EdgeNbr;
    GraphicsResource EdgeLenM;
    GraphicsResource EdgeDistM;
    GraphicsResource EdgeGeom;
    GraphicsResource EdgeNormX;
    GraphicsResource EdgeNormY;
    GraphicsResource EdgeNormZ;
    GraphicsResource LapNbr03;
    GraphicsResource LapNbr47;
    GraphicsResource LapGeom03;
    GraphicsResource LapGeom47;
    GraphicsResource RingW0;
    GraphicsResource RingW1Re;
    GraphicsResource RingW1Im;
    GraphicsResource RingW2Re;
    GraphicsResource RingW2Im;
    GraphicsResource TidalQ;
    GraphicsResource RingStart;
    GraphicsResource RingCells;
    GraphicsResource RingSinLat;
    GraphicsResource LonBinStart;
    GraphicsResource LonBinCells;
    GraphicsResource CellLonFracLat;
    GraphicsResource EwT0;
    GraphicsResource EwWindStress;
    GraphicsResource EwAnnualWind;
    GraphicsResource EwAnnualSurfaceTau;
    GraphicsResource EwWindScalars;
    GraphicsResource EwItczMonthly;
    GraphicsResource SeaIceFrac;
    GraphicsResource UpwellingMDay;
    GraphicsResource OceanDeepT;
    GraphicsResource OceanHeatFlux;
    GraphicsResource OceanStats;
    GraphicsResource CloudFracMean;
    GraphicsResource OlrMeanWM2;
    GraphicsResource TempMeanC;
    GraphicsResource TempAmpC;
    GraphicsResource WindScalarsReadback;
    GraphicsResource OceanStatsReadback;
    GraphicsResource CellF2Readback;
};

struct ClimateMoistureGpuBuffers
{
    GraphicsResource Uniforms;
    GraphicsResource DirSinLat;
    GraphicsResource EastElev;
    GraphicsResource NorthMask;
    GraphicsResource EdgeNbr;
    GraphicsResource EdgeLenM;
    GraphicsResource EdgeDistM;
    GraphicsResource LapNbr03;
    GraphicsResource LapNbr47;
    GraphicsResource LapGeom03;
    GraphicsResource LapGeom47;
    GraphicsResource RingQMonthly;
    GraphicsResource MonthlyTempC;
    GraphicsResource MonthlyWindEast;
    GraphicsResource MonthlyWindNorth;
    GraphicsResource MonthlyPrecipMS;
    GraphicsResource MonthlyPrecipMYr;
    GraphicsResource MonthlyEvapMS;
    GraphicsResource MonthlyVapourFlux;
    GraphicsResource MonthlyCloudFlux;
    GraphicsResource MonthlyStormTrack;
    GraphicsResource MonthlyConvective;
    GraphicsResource MonthlyCloudLow;
    GraphicsResource MonthlyCloudMid;
    GraphicsResource MonthlyCloudHigh;
    GraphicsResource PrecipAnnualMYr;
    GraphicsResource EvapAnnualMYr;
    GraphicsResource PetAnnualMYr;
    GraphicsResource FloodRainShare;
    GraphicsResource SeasonalityIndex;
    GraphicsResource AridityIndex;
    GraphicsResource GlobalStats;
    GraphicsResource MonthlyReadback;
    GraphicsResource AnnualReadback;
    GraphicsResource StatsReadback;
};

// Owns headless Vulkan boot, compiled ClimateSphere Loom graph, and persistent imported buffers.
class ClimateGpuContext final
{
public:
    ClimateGpuContext() noexcept;
    ~ClimateGpuContext();

    ClimateGpuContext(const ClimateGpuContext&) = delete;
    ClimateGpuContext& operator=(const ClimateGpuContext&) = delete;

    [[nodiscard]] bool Initialize(const ClimateGpuContextConfig& config);
    void Shutdown() noexcept;

    [[nodiscard]] bool IsReady() const noexcept;
    [[nodiscard]] const ClimateGpuGraphLayout& Layout() const noexcept;
    [[nodiscard]] const ClimateScalarGpuBuffers& ScalarBuffers() const noexcept;
    [[nodiscard]] const ClimateBlock2GpuBuffers& Block2Buffers() const noexcept;
    [[nodiscard]] const ClimateEnergyWindsGpuBuffers& EnergyWindsBuffers() const noexcept;
    [[nodiscard]] const ClimateMoistureGpuBuffers& MoistureBuffers() const noexcept;
    [[nodiscard]] loom::Graph& Graph() noexcept;
    [[nodiscard]] ResourceContext& Resources() noexcept;

    [[nodiscard]] bool UploadBytes(GraphicsResource dst, std::span<const std::byte> src);
    [[nodiscard]] bool UploadFloats(GraphicsResource dst, std::span<const float> src);
    [[nodiscard]] bool UploadUints(GraphicsResource dst, std::span<const uint32_t> src);
    [[nodiscard]] bool UploadInts(GraphicsResource dst, std::span<const int32_t> src);
    [[nodiscard]] bool UploadUniform(GraphicsResource dst, const ClimateGpuUniforms& uniform);
    [[nodiscard]] bool ReadbackFloats(GraphicsResource src,
                                      GraphicsResource staging,
                                      std::span<float> dst);
    [[nodiscard]] bool TickGroup(loom::PassGroupKey group);
    [[nodiscard]] bool WaitForGpu();

private:
    bool createBuffers();
    void destroyBuffers() noexcept;

    std::unique_ptr<HeadlessBoot> boot;
    std::unique_ptr<loom::Graph> graph;
    ClimateGpuGraphLayout layout;
    ClimateScalarGpuBuffers scalarBuffers;
    ClimateBlock2GpuBuffers block2Buffers;
    ClimateEnergyWindsGpuBuffers ewBuffers;
    ClimateMoistureGpuBuffers moistureBuffers;
    std::vector<GraphicsResource> ownedResources;
    bool initialized{ false };
};
}

#endif // !DIAMOND_DOGS_PLANETGEN_CLIMATE_GPU_CONTEXT_HPP
