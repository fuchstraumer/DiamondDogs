#include "SphereRunner.hpp"
#include "DescriptorFile.hpp"
#include "ContinuumArchive.hpp"
#include "GpuBicgStabRunner.hpp"
#include "GpuSolverTypes.hpp"
#include "PatchTransforms.hpp"
#include "TerraneStrata.hpp"
#include "TerraneWeld.hpp"
#include "geo/Drainage.hpp"
#include "geo/Healpix.hpp"
#include "LoomKeys.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "Checkpoint.hpp"
#include "SphereOptions.hpp"
#include "SphereCheckpoint.hpp"
#include "SphereConstants.hpp"
#include "SphereGpu.hpp"
#include "SphereGraphCommon.hpp"
#include "SphereMesh.hpp"
#include "MantleSources.hpp"
#include "SphereScene.hpp"
#include "SphereSurface.hpp"
#include "SphereRifts.hpp"
#include "SphereFlood.hpp"
#include "SphereRivers.hpp"
#include "SphereVolcanoes.hpp"
#include "SphereWaves.hpp"
#include "Device.hpp"
#include "FrameCapture.hpp"
#include "LoomGraph.hpp"
#include "ResourceContext.hpp"
#include "SphereTypes.hpp"
#include <algorithm>
#include <map>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace continuum::sphere
{
    using math::Double3;

namespace
{
    struct ContinuumBicgRunContext
    {
        loom::Graph* Graph;
        ResourceContext* Resources;
        GpuTimeBook* GpuBook;
        const SimResources* Sim;
        const RunOptions* Options;
        bool DumpGroups;
    };

    bool TickContinuumBicgGroup(void* user_data, loom::PassGroupKey group);
    bool ReadContinuumBicgScalars(void* user_data, std::span<float> dst);
    bool OnContinuumBicgIteration(void* user_data, int32_t iteration, double rel_residual);

    double MantleEnvelopeHost(const MantleSourceSpec& spec, double time_my) noexcept;
    void BuildLobateLipFootprint(const SphereMeshData& mesh,
                                 std::span<const float> thickness_km,
                                 const MantleSourceSpec& spec,
                                 double total_vol_km3,
                                 double crust_buoyancy,
                                 std::vector<float>& out_lip_km);
}
    bool CreateSimResources(ResourceContext& resources,
                            loom::Graph& graph,
                            const SphereMeshData& mesh,
                            const SphereSceneData& scene,
                            const MultigridData& mg,
                            const GraphConfig& cfg,
                            const RunOptions& options,
                            std::span<const MgLevelKeys> level_keys,
                            const CheckpointReader* checkpoint,
                            UniformsHost& out_uniforms,
                            SimResources& out_sim)
    {
        const std::vector<float> zeroCells(static_cast<size_t>(mesh.CellCount), 0.0f);
        const std::vector<float> zeroCellVec4(static_cast<size_t>(mesh.CellCount) * 4u, 0.0f);
        const std::vector<float> zeroArcBudget(16u, 0.0f);
        const std::vector<float> noBasinTargets(static_cast<size_t>(mesh.CellCount), k_NoBasinTargetKm);
        // the capture at step 0 writes the real one before a pass reads it
        const std::array<float, 4> initialSeaState{};
        // a floor with the depth of its age, or the sea falls by about 1 km in the first steps
        const double initialFloorKm = k_RidgeElevationKm - (k_SeaFloorSinkKmPerRootMy * std::sqrt(k_InitialSeaFloorAgeMy));
        std::vector<float> initOceanState(static_cast<size_t>(mesh.CellCount) * 2u, 0.0f);
        std::vector<float> initOceanElev(static_cast<size_t>(mesh.CellCount), 0.0f);

        for (size_t i = 0u; i < static_cast<size_t>(mesh.CellCount); ++i)
        {
            if (scene.T0[i] <= 20.0f)
            {
                initOceanState[i * 2u + 0u] = static_cast<float>(k_InitialSeaFloorAgeMy);
                initOceanState[i * 2u + 1u] = 0.0f;
                initOceanElev[i] = static_cast<float>(initialFloorKm);
            }
        }

        out_uniforms = MakeUniforms(mesh, scene, options, cfg.SmoothSweeps, cfg.ChannelSubsteps);

        SimBuffers& bufs = out_sim.Buffers;
        // All state goes through createState, createHostState or createEmptyState, so that a checkpoint has it and a
        // run can go on from it.
        using BufferKey = loom::ResourceKey<loom::Buffer>;
        using StartBytes = std::optional<std::span<const std::byte>>;
        const auto saved = [&](BufferKey key, uint64_t byte_size) -> StartBytes
        {
            const StartBytes block = checkpoint->Block(key.Name);

            if (!block.has_value() || block->size() != byte_size)
            {
                std::cerr << std::format("PlanetContinuumSphere: the checkpoint has no valid block {}\n", key.Name);
                return std::nullopt;
            }

            return block;
        };
        const auto savedOr = [&](BufferKey key, std::span<const std::byte> at_start) -> StartBytes
        {
            return (checkpoint != nullptr) ? saved(key, at_start.size()) : StartBytes{ at_start };
        };
        const auto listAsState = [&](BufferKey key, uint64_t byte_size, GraphicsResource handle)
        {
            out_sim.State.push_back(StateBuffer{ .Name = key.Name, .Buffer = handle, .ByteSize = byte_size });
        };
        const auto createState = [&](BufferKey key, std::span<const std::byte> at_start, GraphicsResource& out_handle)
        {
            const StartBytes bytes = savedOr(key, at_start);
            const bool made = bytes.has_value()
                && CreateAndSupplyBufferBytes(resources, graph, key, *bytes, key.Name, out_handle);
            listAsState(key, at_start.size(), out_handle);
            return made;
        };
        const auto createHostState = [&](BufferKey key, std::span<const std::byte> at_start, GraphicsResource& out_handle)
        {
            const StartBytes bytes = savedOr(key, at_start);
            const bool made = bytes.has_value()
                && CreateAndSupplyHostWriteBufferBytes(resources, graph, key, *bytes, key.Name, out_handle);
            listAsState(key, at_start.size(), out_handle);
            return made;
        };
        // Without river wear it stays zero and is no state, so that checkpoints do not need it.
        const auto createRiverWear = [&](GraphicsResource& out_handle)
        {
            const std::span<const std::byte> none = std::as_bytes(std::span{ zeroCells });
            return HasRivers(options)
                ? createHostState(RiverWearKey, none, out_handle)
                : CreateAndSupplyHostWriteBufferBytes(resources, graph, RiverWearKey, none, RiverWearKey.Name, out_handle);
        };
        // Only separate volcanoes need these between two steps. A checkpoint from before them starts them with zeros.
        const auto createVolcanoState = [&](BufferKey key, decltype(&CreateAndSupplyBufferBytes) create, GraphicsResource& out_handle)
        {
            const std::span<const std::byte> none = std::as_bytes(std::span{ zeroCellVec4 });
            const bool isSaved = HasVolcanoes(options) && checkpoint != nullptr && checkpoint->Block(key.Name).has_value();
            const StartBytes bytes = isSaved ? saved(key, none.size()) : StartBytes{ none };
            const bool made = bytes.has_value() && create(resources, graph, key, *bytes, key.Name, out_handle);

            if (HasVolcanoes(options))
            {
                listAsState(key, none.size(), out_handle);
            }

            return made;
        };
        const auto createWaveWear = [&](GraphicsResource& out_handle)
        {
            const std::span<const std::byte> none = std::as_bytes(std::span{ zeroCells });
            const bool isSaved = HasWaves(options) && checkpoint != nullptr && checkpoint->Block(WaveWearKey.Name).has_value();
            const StartBytes bytes = isSaved ? saved(WaveWearKey, none.size()) : StartBytes{ none };
            const bool made = bytes.has_value()
                && CreateAndSupplyHostWriteBufferBytes(resources, graph, WaveWearKey, *bytes, WaveWearKey.Name, out_handle);

            if (HasWaves(options))
            {
                listAsState(WaveWearKey, none.size(), out_handle);
            }

            return made;
        };
        // MarkerInitGroup writes these at the start of a run
        const auto createEmptyState = [&](BufferKey key, int64_t byte_size, GraphicsResource& out_handle)
        {
            const uint64_t size = static_cast<uint64_t>(byte_size);
            const StartBytes bytes = (checkpoint != nullptr) ? saved(key, size) : std::nullopt;
            bool made = false;

            if (bytes.has_value())
            {
                made = CreateAndSupplyBufferBytes(resources, graph, key, *bytes, key.Name, out_handle);
            }
            else if (checkpoint == nullptr)
            {
                made = CreateAndSupplyEmptyBuffer(resources, graph, key, size, key.Name, out_handle);
            }

            listAsState(key, size, out_handle);
            return made;
        };

        const std::vector<float> zeroRockFamily(static_cast<size_t>(mesh.CellCount) * static_cast<size_t>(k_MarkerFamilyCount), 0.0f);
        const bool created =
            CreateAndSupplyUniformBuffer(resources, graph, ParamsKey, out_uniforms, bufs.Params) &&
            CreateAndSupplyBufferBytes(resources, graph, CellPosKey, std::as_bytes(std::span{ mesh.CellPos }), "Sphere.CellPos", bufs.CellPos) &&
            CreateAndSupplyBufferBytes(resources, graph, CellEdgesKey, std::as_bytes(std::span{ mesh.CellEdges }), "Sphere.CellEdges", bufs.CellEdges) &&
            CreateAndSupplyBufferBytes(resources, graph, EdgeCellsKey, std::as_bytes(std::span{ mesh.EdgeCells }), "Sphere.EdgeCells", bufs.EdgeCells) &&
            CreateAndSupplyBufferBytes(resources, graph, EdgeNormalLenKey, std::as_bytes(std::span{ mesh.EdgeNormalLen }), "Sphere.EdgeNormalLen", bufs.EdgeNormalLen) &&
            CreateAndSupplyBufferBytes(resources, graph, EdgeMidDistKey, std::as_bytes(std::span{ mesh.EdgeMidDist }), "Sphere.EdgeMidDist", bufs.EdgeMidDist) &&
            CreateAndSupplyBufferBytes(resources, graph, CellNbrsKey, std::as_bytes(std::span{ mesh.CellNbrs }), "Sphere.CellNbrs", bufs.CellNbrs) &&
            CreateAndSupplyBufferBytes(resources, graph, CellNbrWKey, std::as_bytes(std::span{ mesh.CellNbrW }), "Sphere.CellNbrW", bufs.CellNbrW) &&
            createState(ThicknessKey, std::as_bytes(std::span{ scene.T0 }), bufs.Thickness) &&
            createState(VolcKey, std::as_bytes(std::span{ zeroCells }), bufs.Volc) &&
            createState(TraitKey, std::as_bytes(std::span{ scene.Trait0 }), bufs.Trait) &&
            createState(DamageKey, std::as_bytes(std::span{ zeroCells }), bufs.Damage) &&
            createState(CrustHeatKey, std::as_bytes(std::span{ zeroCells }), bufs.CrustHeat) &&
            createState(MaficKey, std::as_bytes(std::span{ scene.Mafic0 }), bufs.Mafic) &&
            createState(LipKey, std::as_bytes(std::span{ scene.Lip0 }), bufs.Lip) &&
            createState(TerraneSeedKey, std::as_bytes(std::span{ scene.TerraneSeed }), bufs.TerraneSeed) &&
            createState(RockFamilyKey, std::as_bytes(std::span{ zeroRockFamily }), bufs.RockFamily) &&
            createState(BasinFillKey, std::as_bytes(std::span{ zeroCells }), bufs.BasinFill) &&
            createHostState(LipDepositKey, std::as_bytes(std::span{ zeroCells }), bufs.LipDeposit) &&
            createHostState(BasinTargetKey, std::as_bytes(std::span{ noBasinTargets }), bufs.BasinTarget) &&
            createRiverWear(bufs.RiverWear) &&
            createVolcanoState(VolcanoLavaKey, &CreateAndSupplyHostWriteBufferBytes, bufs.VolcanoLava) &&
            createWaveWear(bufs.WaveWear) &&
            createVolcanoState(ArcBKey, &CreateAndSupplyBufferBytes, bufs.Arc) &&
            CreateAndSupplyHostWriteBufferBytes(resources, graph, ConnectedOceanKey, std::as_bytes(std::span{ zeroCells }), "Sphere.ConnectedOcean", bufs.ConnectedOcean) &&
            createHostState(SeaStateKey, std::as_bytes(std::span{ initialSeaState }), bufs.SeaState) &&
            createState(EdotKey, std::as_bytes(std::span{ zeroCells }), bufs.Edot) &&
            createState(OceanStateKey, std::as_bytes(std::span{ initOceanState }), bufs.OceanState) &&
            createState(OceanElevKey, std::as_bytes(std::span{ initOceanElev }), bufs.OceanElev) &&
            createState(ArcBudgetKey, std::as_bytes(std::span{ zeroArcBudget }), bufs.ArcBudget) &&
            CreateReadbackBuffer(resources, sizeof(float) * 16u, "Sphere.ArcBudgetReadback", bufs.ArcBudgetReadback) &&
            createState(FlexureOffsetKey, std::as_bytes(std::span{ zeroCells }), bufs.FlexureOffset) &&
            CreateAndSupplyBufferBytes(resources, graph, DynamicTopoKey, std::as_bytes(std::span{ zeroCells }), "Sphere.DynamicTopo", bufs.DynamicTopo) &&
            CreateAndSupplyBufferBytes(resources, graph, DriveAKey, std::as_bytes(std::span{ scene.DriveA }), "Sphere.DriveA", bufs.DriveA) &&
            CreateAndSupplyBufferBytes(resources, graph, DriveBKey, std::as_bytes(std::span{ scene.DriveB }), "Sphere.DriveB", bufs.DriveB) &&
            CreateAndSupplyBufferBytes(resources, graph, DriveKey, std::as_bytes(std::span{ zeroCellVec4 }), "Sphere.Drive", bufs.Drive) &&
            createHostState(MantleSourcesKey, std::as_bytes(std::span{ scene.MantleSourceRecords }), bufs.MantleSources) &&
            createState(VelKey, std::as_bytes(std::span{ zeroCellVec4 }), bufs.Vel) &&
            CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(mesh.CellCount), "Sphere.CellReadback", bufs.CellReadback) &&
            CreateReadbackBuffer(resources, sizeof(float) * 4u * static_cast<uint64_t>(mesh.CellCount), "Sphere.FoldFieldReadback", bufs.FoldFieldReadback);

        bool markerCreated = true;

        if (cfg.MarkerTileCount > 0)
        {
            const std::vector<int32_t> zeroAlloc(static_cast<size_t>(k_MarkerAllocHeaderInts + cfg.MarkerPoolTiles), 0);
            const std::vector<float> zeroVolcHistory(static_cast<size_t>(mesh.CellCount) * 4u, 0.0f);
            const detail::GraphBufferSizes sizes = detail::GetGraphBufferSizes(cfg);
            markerCreated =
                createEmptyState(MarkerPoolKey, sizes.MarkerPool, bufs.MarkerPool) &&
                createEmptyState(MarkerPageTableKey, sizes.MarkerTileU1, bufs.MarkerPageTable) &&
                createEmptyState(MarkerTileCountKey, sizes.MarkerTileU1, bufs.MarkerTileCount) &&
                createState(MarkerAllocatorKey, std::as_bytes(std::span{ zeroAlloc }), bufs.MarkerAllocator) &&
                createState(FoldFieldKey, std::as_bytes(std::span{ zeroCellVec4 }), bufs.FoldField) &&
                createState(MarkerHistoryKey, std::as_bytes(std::span{ zeroCellVec4 }), bufs.MarkerHistory) &&
                createState(VolcHistoryKey, std::as_bytes(std::span{ zeroVolcHistory }), bufs.VolcHistory) &&
                CreateReadbackBuffer(resources, sizeof(float) * 4u * static_cast<uint64_t>(mesh.CellCount), "Sphere.VolcHistoryReadback", bufs.VolcHistoryReadback) &&
                createState(TectHistoryKey, std::as_bytes(std::span{ zeroVolcHistory }), bufs.TectHistory) &&
                createState(RockTimesKey, std::as_bytes(std::span{ zeroVolcHistory }), bufs.RockTimes) &&
                CreateReadbackBuffer(resources, sizeof(float) * 4u * static_cast<uint64_t>(mesh.CellCount), "Sphere.TectHistoryReadback", bufs.TectHistoryReadback) &&
                CreateReadbackBuffer(resources, sizeof(float) * 4u * static_cast<uint64_t>(mesh.CellCount), "Sphere.RockTimesReadback", bufs.RockTimesReadback) &&
                CreateReadbackBuffer(resources, sizeof(int32_t) * static_cast<uint64_t>(k_MarkerAllocHeaderInts + cfg.MarkerPoolTiles), "Sphere.MarkerAllocReadback", bufs.MarkerAllocReadback) &&
                CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(mesh.CellCount) * static_cast<uint64_t>(k_MarkerFamilyCount), "Sphere.RockFamilyReadback", bufs.RockFamilyReadback);
        }

        bool mgCreated = true;
        const auto supplyBytes = [&](loom::ResourceKey<loom::Buffer> key, std::span<const std::byte> bytes, const std::string& name)
        {
            GraphicsResource handle{};
            mgCreated = mgCreated && CreateAndSupplyBufferBytes(resources, graph, key, bytes, name, handle);
            out_sim.MgImports.push_back(handle);
        };

        for (size_t level = 0; level < level_keys.size(); ++level)
        {
            const MgLevelKeys& keys = level_keys[level];

            if (level > 0u)
            {
                const SphereMeshData& coarse = mg.CoarseMeshes[level - 1u];
                const UniformsHost levelUniforms = MakeUniforms(coarse, scene, options, cfg.SmoothSweeps, cfg.ChannelSubsteps);
                GraphicsResource params{};
                mgCreated = mgCreated && CreateAndSupplyUniformBuffer(resources, graph, keys.Params, levelUniforms, params);
                out_sim.MgImports.push_back(params);
                supplyBytes(keys.CellPos, std::as_bytes(std::span{ coarse.CellPos }), keys.Prefix + "CellPos");
                supplyBytes(keys.RestrictStart, std::as_bytes(std::span{ mg.RestrictStart[level] }), keys.Prefix + "RestrictStart");
                supplyBytes(keys.RestrictList, std::as_bytes(std::span{ mg.RestrictList[level] }), keys.Prefix + "RestrictList");
            }
            else if (cfg.GalAssemble == GalAssembleKind::Probe)
            {
                supplyBytes(GalColourKey, std::as_bytes(std::span{ mg.Colour }), "Sphere.GalColour");
            }

            supplyBytes(keys.GalRowStart, std::as_bytes(std::span{ mg.GalRowStart[level] }), keys.Prefix + "GalRowStart");
            supplyBytes(keys.GalCols, std::as_bytes(std::span{ mg.GalCols[level] }), keys.Prefix + "GalCols");

            if (level > 0u)
            {
                const std::vector<uint32_t>& rowStart = mg.GalRowStart[level];
                std::vector<uint32_t> rowOf(mg.GalCols[level].size(), 0u);

                for (size_t row = 0; row + 1u < rowStart.size(); ++row)
                {
                    for (uint32_t s = rowStart[row]; s < rowStart[row + 1u]; ++s)
                    {
                        rowOf[s] = static_cast<uint32_t>(row);
                    }
                }

                supplyBytes(keys.GalRowOf, std::as_bytes(std::span{ rowOf }), keys.Prefix + "GalRowOf");
            }

            if (level + 1u < level_keys.size())
            {
                supplyBytes(keys.ProlongIdx, std::as_bytes(std::span{ mg.ProlongIdx[level] }), keys.Prefix + "ProlongIdx");
                supplyBytes(keys.ProlongW, std::as_bytes(std::span{ mg.ProlongW[level] }), keys.Prefix + "ProlongW");
                supplyBytes(keys.ApRowStart, std::as_bytes(std::span{ mg.ApRowStart[level] }), keys.Prefix + "ApRowStart");
                supplyBytes(keys.ApCols, std::as_bytes(std::span{ mg.ApCols[level] }), keys.Prefix + "ApCols");
                const std::vector<uint32_t>& apStart = mg.ApRowStart[level];
                std::vector<uint32_t> apRowOf(mg.ApCols[level].size(), 0u);

                for (size_t row = 0; row + 1u < apStart.size(); ++row)
                {
                    for (uint32_t s = apStart[row]; s < apStart[row + 1u]; ++s)
                    {
                        apRowOf[s] = static_cast<uint32_t>(row);
                    }
                }

                supplyBytes(keys.ApRowOf, std::as_bytes(std::span{ apRowOf }), keys.Prefix + "ApRowOf");
            }
        }

        const std::vector<float> zeroScalars(static_cast<size_t>(k_BicgScalarCount), 0.0f);

        for (size_t level = 0; level < level_keys.size(); ++level)
        {
            const MgLevelKeys& keys = level_keys[level];
            const int64_t cells = (level == 0u) ? mesh.CellCount : mg.CoarseMeshes[level - 1u].CellCount;
            const int64_t vecBytes = cells * 16;
            const int64_t galBytes = static_cast<int64_t>(mg.GalCols[level].size()) * 16;
            out_sim.DumpBuffers.push_back(DumpBuffer{ keys.Prefix + "CellCoeff", keys.CellCoeff, vecBytes });
            out_sim.DumpBuffers.push_back(DumpBuffer{ keys.Prefix + "GalBlocks", keys.GalBlocks, galBytes });
            out_sim.DumpBuffers.push_back(DumpBuffer{ keys.Prefix + "MgX", keys.MgX, vecBytes });
            out_sim.DumpBuffers.push_back(DumpBuffer{ keys.Prefix + "MgB", keys.MgB, vecBytes });

            if (level + 1u < level_keys.size())
            {
                out_sim.DumpBuffers.push_back(DumpBuffer{ keys.Prefix + "MgR", keys.MgR, vecBytes });
            }
        }

        const int64_t cellVecBytes = static_cast<int64_t>(mesh.CellCount) * 16;
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiR", BiRKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiP", BiPKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiV", BiVKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiS", BiSKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiT", BiTKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiPh", BiPhKey, cellVecBytes });
        out_sim.DumpBuffers.push_back(DumpBuffer{ "BiSh", BiShKey, cellVecBytes });

        if (!options.DumpGroupsDir.empty())
        {
            int64_t largest = 0;

            for (const DumpBuffer& entry : out_sim.DumpBuffers)
            {
                largest = std::max(largest, entry.Bytes);
            }

            mgCreated = mgCreated && CreateReadbackBuffer(resources, static_cast<uint64_t>(largest), "Sphere.DumpReadback", out_sim.DumpReadback);

            // The block CSR row offsets per level, so that a reader can find each row's diagonal block (the first)
            std::error_code dirError{};
            std::filesystem::create_directories(options.DumpGroupsDir, dirError);

            const auto writeU32 = [&](const std::vector<uint32_t>& values, const std::string& name)
            {
                std::ofstream out(options.DumpGroupsDir / name, std::ios::binary);
                out.write(reinterpret_cast<const char*>(values.data()),
                          static_cast<std::streamsize>(values.size() * sizeof(uint32_t)));
            };

            for (size_t level = 0; level < mg.GalRowStart.size(); ++level)
            {
                writeU32(mg.GalRowStart[level], std::format("L{}GalRowStart.u32", level));
                writeU32(mg.GalCols[level], std::format("L{}GalCols.u32", level));
            }

            for (size_t level = 0; level < mg.ProlongIdx.size(); ++level)
            {
                writeU32(mg.ProlongIdx[level], std::format("L{}ProlongIdx.u32", level));
                std::ofstream weightsOut(options.DumpGroupsDir / std::format("L{}ProlongW.f32", level), std::ios::binary);
                weightsOut.write(reinterpret_cast<const char*>(mg.ProlongW[level].data()),
                                 static_cast<std::streamsize>(mg.ProlongW[level].size() * sizeof(float)));
            }
        }

        mgCreated = mgCreated
            && CreateAndSupplyBufferBytes(resources, graph, BicgScalarsKey, std::as_bytes(std::span{ zeroScalars }), "Sphere.BicgScalars", out_sim.BicgScalars)
            && CreateReadbackBuffer(resources, sizeof(float) * static_cast<uint64_t>(k_BicgScalarCount), "Sphere.BicgScalarsReadback", out_sim.BicgScalarsReadback);

        if (!created || !markerCreated || !mgCreated)
        {
            std::cerr << "PlanetContinuumSphere: buffer creation failed\n";
            return false;
        }

        const auto readyDeadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(k_TimeoutNs);

        while (!graph.Ready() && std::chrono::steady_clock::now() < readyDeadline)
        {
            std::this_thread::yield();
        }

        if (!graph.Ready())
        {
            std::cerr << "PlanetContinuumSphere: graph did not become ready\n";
            return false;
        }

        return true;
    }

    // --dump-groups: every DumpBuffers entry as <dir>/<stage>/<name>.f32
    static bool DumpGraphBuffers(ResourceContext& resources,
                          const loom::Graph& graph,
                          std::span<const DumpBuffer> buffers,
                          GraphicsResource staging,
                          const std::filesystem::path& dir)
    {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        for (const DumpBuffer& entry : buffers)
        {
            const GraphicsResource src = graph.BufferOf(entry.Key);

            if (!src)
            {
                std::cerr << std::format("PlanetContinuumSphere: no object for {}\n", entry.Name);
                return false;
            }

            std::vector<float> values(static_cast<size_t>(entry.Bytes) / sizeof(float), 0.0f);

            if (!ReadbackFloats(resources, graph, src, staging, values) || !WriteBinaryFloats(dir / (entry.Name + ".f32"), values))
            {
                std::cerr << std::format("PlanetContinuumSphere: dump of {} failed\n", entry.Name);
                return false;
            }
        }

        return true;
    }

    bool RunSimulationLoop(const rhi::Device& device,
                           ResourceContext& resources,
                           loom::Graph& graph_ref,
                           const SphereMeshData& mesh,
                           const SphereSceneData& scene,
                           const RunOptions& options,
                           const UniformsHost& initialUniforms,
                           const SimResources& sim,
                           const CheckpointReader* checkpoint,
                           RunResult& out_result)
    {
        loom::Graph* const graph = &graph_ref;
        const SimBuffers& bufs = sim.Buffers;

    std::unique_ptr<capture::FrameCapture> frameCapture;

    if (!options.OutDir.empty())
    {
        std::error_code ec{};
        std::filesystem::create_directories(options.OutDir, ec);

        if (ec)
        {
            std::cerr << std::format("PlanetContinuumSphere: failed to create {}\n", options.OutDir.string());
            return false;
        }

        frameCapture = std::make_unique<capture::FrameCapture>(resources, 1u, options.OutDir, 4u);
    }

    std::vector<float> scratchCell(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchTrait(static_cast<size_t>(mesh.CellCount), 0.0f);
    // Live mantle sources: heat-driven rifts are added at captures into the reserved slots
    std::optional<HostRunState> hostStart = (checkpoint != nullptr) ? LoadHostState(*checkpoint) : StartHostState(mesh, scene);

    if (!hostStart.has_value())
    {
        return false;
    }

    HostRunState host = std::move(*hostStart);
    const double v0 = host.StartVolumeKm3;
    planet::patch::DesertClock desertClock{ mesh.Order, host.DesertMy };
    std::vector<MantleSourceSpec>& liveSources = host.LiveSources;
    std::vector<float> liveRecords = scene.MantleSourceRecords;
    const size_t sourceSlots = scene.MantleSourceRecords.size() / (k_MantleSourceStride * 4u);
    HeatRiftState& heatRifts = host.HeatRifts;
    const foundation::content::Hash128 startHash = HashOfStart(mesh, scene);
    const int32_t firstStep = scene.Time.Step();
    std::vector<float> scratchDynTopo(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchOceanElev(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchOceanState(static_cast<size_t>(mesh.CellCount) * 2u, 0.0f);
    std::vector<float> scratchFlexure(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchLowShare(static_cast<size_t>(mesh.CellCount), 0.5f);
    std::vector<float> scratchVel(HasVolcanoes(options) ? static_cast<size_t>(mesh.CellCount) * 4u : 0u);
    VolcanoLava volcanoLava{};
    std::vector<float> scratchDesertIds(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchElevation(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<float> scratchElevAboveSea(static_cast<size_t>(mesh.CellCount), 0.0f);
    std::vector<uint8_t> scratchConnectedOceanU8(static_cast<size_t>(mesh.CellCount), 0u);
    std::vector<float> scratchConnectedOceanF32(static_cast<size_t>(mesh.CellCount), 0.0f);
    LandFlood flood{};
    BasinMap basins{};
    RiverMap rivers{};
    WaveMap waves{};
    std::vector<float> scratchRockFamily(static_cast<size_t>(mesh.CellCount) * static_cast<size_t>(k_MarkerFamilyCount), 0.0f);
    std::vector<float> scratchFoldField(static_cast<size_t>(mesh.CellCount) * 4u, 0.0f);
    std::vector<float> lipFootprintKm(static_cast<size_t>(mesh.CellCount), 0.0f);
    const bool markersActive = mesh.Order >= 3u;
    std::optional<planet::patch::ContinuumArchiveWriter> rawArchive;
    int32_t rawFrameIdx = 0;
    bool rawArchiveWritten = false;
    bool rawMarkersWritten = false;
    std::vector<float> scratchFoldStrike;
    std::vector<float> scratchFoldShortening;
    std::vector<float> scratchTerraneId;
    std::vector<float> scratchDesertMy;
    std::vector<float> scratchPeakDamage;
    std::vector<float> scratchVelEast;
    std::vector<float> scratchVelNorth;
    std::vector<float> scratchVelDiv;
    std::vector<float> scratchVolcHistory;
    std::vector<float> scratchVolcSource;
    std::vector<float> scratchLastEruptionMy;
    std::vector<float> scratchVolcIntensity;
    std::vector<float> scratchColdStrain;
    std::vector<float> scratchMetaGrade;
    std::vector<float> scratchWornKm;
    std::vector<float> scratchTectHistory;
    std::vector<float> scratchRockTimes;
    std::vector<float> scratchRockUplift;
    std::vector<float> scratchLandMy;
    std::vector<float> scratchHotMy;
    std::vector<float> scratchWarmCarbonateKm;
    std::vector<float> scratchCoolClasticKm;
    std::vector<float> scratchPeakExtension;
    std::vector<float> scratchLastOrogenyMy;
    std::vector<float> savedThickness;
    DepressionStats finalDepressions{};
    int32_t finalEnclosedBasinCells = 0;
    int32_t peakEnclosedBasinCells = 0;
    std::vector<double> capturedTimes;
    std::vector<double> capturedSeaLevels;
    std::vector<double> rawTimes;
    std::vector<double> rawSeaLevels;
    std::vector<ShelfStats> capturedShelf;
    std::vector<int32_t> ptItersPerStep;
    ptItersPerStep.reserve(static_cast<size_t>(scene.Time.StepCount()) + 1u);
    std::vector<float> stepTimeMy;
    std::vector<float> ptInitResidPerStep;
    std::vector<float> ptFinalResidPerStep;
    stepTimeMy.reserve(static_cast<size_t>(scene.Time.StepCount()) + 1u);
    ptInitResidPerStep.reserve(static_cast<size_t>(scene.Time.StepCount()) + 1u);
    ptFinalResidPerStep.reserve(static_cast<size_t>(scene.Time.StepCount()) + 1u);

    if (options.DumpRawFrames && !options.OutDir.empty())
    {
        uint32_t maxRawFrames = 0u;

        for (const int32_t captureStep : scene.Time.DueSteps(TimelineListener::SavedFrame))
        {
            const double captureMy = static_cast<double>(captureStep) * scene.Time.StepMy();
            const bool inRun = captureStep >= firstStep && captureStep <= scene.Time.LastStep();

            if (inRun && captureMy >= options.DumpRawFromMy && captureMy <= options.DumpRawToMy)
            {
                ++maxRawFrames;
            }
        }

        if (maxRawFrames > 0u)
        {
            std::vector<planet::patch::PconChannelSpec> channels
            {
                planet::patch::PconChannelSpec{ "T", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "elevation", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "volc", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "trait", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "damage", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "crust_heat", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "mafic", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "edot", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "ocean_elev", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "flexure_offset", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "dynamic_topo", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "lip", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "depression_depth", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "basin_fill", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "connected_ocean", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "vel_east", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "vel_north", 1u, planet::patch::PconElementType::Float32 },
                planet::patch::PconChannelSpec{ "vel_div", 1u, planet::patch::PconElementType::Float32 },
            };

            const size_t baseCells = static_cast<size_t>(mesh.CellCount);
            scratchVelEast.resize(baseCells, 0.0f);
            scratchVelNorth.resize(baseCells, 0.0f);
            scratchVelDiv.resize(baseCells, 0.0f);

            if (markersActive)
            {
                channels.push_back(planet::patch::PconChannelSpec{
                    "rock_family",
                    static_cast<uint32_t>(k_MarkerFamilyCount),
                    planet::patch::PconElementType::Float32,
                });
                channels.push_back(planet::patch::PconChannelSpec{ "fold_strike", 3u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "fold_shortening", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "terrane_id", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "desert_my", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "peak_damage", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "volc_source", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "last_eruption_my", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "volc_intensity", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "meta_grade", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "cold_strain", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "worn_km", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "last_orogeny_my", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "warm_carbonate_km", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "cool_clastic_km", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "rock_uplift", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "land_my", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "hot_my", 1u, planet::patch::PconElementType::Float32 });
                channels.push_back(planet::patch::PconChannelSpec{ "peak_extension", 1u, planet::patch::PconElementType::Float32 });

                const size_t nCells = static_cast<size_t>(mesh.CellCount);
                scratchFoldStrike.resize(nCells * 3u, 0.0f);
                scratchFoldShortening.resize(nCells, 0.0f);
                scratchTerraneId.resize(nCells, 0.0f);
                scratchDesertMy.resize(nCells, 0.0f);
                scratchPeakDamage.resize(nCells, 0.0f);
                scratchVolcHistory.resize(nCells * 4u, 0.0f);
                scratchVolcSource.resize(nCells, 0.0f);
                scratchLastEruptionMy.resize(nCells, -1.0f);
                scratchVolcIntensity.resize(nCells, 0.0f);
                scratchColdStrain.resize(nCells, 0.0f);
                scratchMetaGrade.resize(nCells, 0.0f);
                scratchWornKm.resize(nCells, 0.0f);
                scratchTectHistory.resize(nCells * 4u, 0.0f);
                scratchRockTimes.resize(nCells * 4u, 0.0f);
                scratchRockUplift.resize(nCells, 0.0f);
                scratchLandMy.resize(nCells, 0.0f);
                scratchHotMy.resize(nCells, 0.0f);
                scratchWarmCarbonateKm.resize(nCells, 0.0f);
                scratchCoolClasticKm.resize(nCells, 0.0f);
                scratchPeakExtension.resize(nCells, 0.0f);
                scratchLastOrogenyMy.resize(nCells, -1.0f);
            }

            std::expected<planet::patch::ContinuumArchiveWriter, planet::patch::PconError> created =
                planet::patch::ContinuumArchiveWriter::Create(
                    options.OutDir / "continuum.pcon",
                    mesh.Order,
                    static_cast<uint32_t>(mesh.CellCount),
                    maxRawFrames,
                    channels,
                    StorageOfFiles(options));

            if (!created.has_value())
            {
                std::cerr << std::format("PlanetContinuumSphere: failed to create continuum.pcon: {}\n",
                                         planet::patch::ToString(created.error()));
                return false;
            }

            rawArchive = std::move(*created);
            rawArchiveWritten = true;
            rawMarkersWritten = markersActive;
        }
    }

    const std::array<GpuTimeGroup, 11> timeGroups
    {
        GpuTimeGroup{ PrepGroup, GpuTimeSlot::Prep },
        GpuTimeGroup{ MgSetupGroup, GpuTimeSlot::Solve },
        GpuTimeGroup{ BicgInitGroup, GpuTimeSlot::Solve },
        GpuTimeGroup{ BicgIterGroup, GpuTimeSlot::Solve },
        GpuTimeGroup{ SolveFinalGroup, GpuTimeSlot::Solve },
        GpuTimeGroup{ VelAndEdotGroup, GpuTimeSlot::Vel },
        GpuTimeGroup{ TransportGroup, GpuTimeSlot::Transport },
        GpuTimeGroup{ MarkerInitGroup, GpuTimeSlot::Markers },
        GpuTimeGroup{ MarkerStepGroup, GpuTimeSlot::Markers },
        GpuTimeGroup{ FlexureGroup, GpuTimeSlot::Render },
        GpuTimeGroup{ RenderSheetGroup, GpuTimeSlot::Render },
    };
    GpuTimeBook gpuBook{};

    if (!BuildGpuTimeBook(*graph, timeGroups, gpuBook))
    {
        return false;
    }

    StepTimings totalTimings{ 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
    double maxRelResid = 0.0;
    float maxEdotSeen = 0.0f;
    double maxCflSeen = 0.0;
    float finalTMax = 0.0f;
    float finalTMin = 0.0f;
    double finalVol = v0;
    double finalPlumeVol = 0.0;
    double finalSubductedVol = 0.0;
    double finalDenudedVol = 0.0;
    double finalBasinInfillVol = 0.0;
    double finalLandFrac = 0.0;
    size_t nextCaptureIdx = 0u;

    const auto wallStart = std::chrono::steady_clock::now();

    if (markersActive && checkpoint == nullptr)
    {
        if (!TickGroup(*graph, resources, MarkerInitGroup, gpuBook))
        {
            return false;
        }
    }

    for (Timeline time = scene.Time;; time.Advance())
    {
        const int32_t step = time.Step();
        const double tMy = time.NowMy();
        const bool checkpointDue = time.IsDue(TimelineListener::Checkpoint) || (time.AtEnd() && time.StopsEarly());

        if (checkpointDue && step != firstStep)
        {
            host.DesertMy.assign_range(desertClock.MyByTerrane());

            if (!SaveCheckpoint(resources, *graph, sim, mesh, time, startHash, host, options.OutDir, StorageOfFiles(options)))
            {
                return false;
            }
        }

        float driveAlpha = 0.0f;

        if (scene.DriveBlendEndMy > scene.DriveBlendStartMy)
        {
            const double alphaD = (tMy - scene.DriveBlendStartMy) / (scene.DriveBlendEndMy - scene.DriveBlendStartMy);
            driveAlpha = static_cast<float>(std::clamp(alphaD, 0.0, 1.0));
        }

        const MantleDrivePushParams drivePush{ .timeMy = static_cast<float>(tMy), .driveAlpha = driveAlpha };
        graph->Set(MantleDrivePushKey, drivePush);

        if (!TickGroup(*graph, resources, PrepGroup, gpuBook))
        {
            return false;
        }

        const float solveTol = k_SolveTolerance;

        const bool dumpGroups = (step == options.DumpGroupsStep) && !options.DumpGroupsDir.empty();
        ContinuumBicgRunContext runCtx
        {
            .Graph = graph,
            .Resources = &resources,
            .GpuBook = &gpuBook,
            .Sim = &sim,
            .Options = &options,
            .DumpGroups = dumpGroups,
        };
        const planet::solver::GpuSolverConfig solverConfig
        {
            .LevelCount = 0,
            .LevelCells = {},
            .PreSweeps = static_cast<int32_t>(k_MgPreSweeps),
            .PostSweeps = static_cast<int32_t>(k_MgPostSweeps),
            .CycleKind = planet::solver::GpuCycleKind::VCycle,
            .WCycleStartLevel = 0,
            .BicgRestartIters = k_BicgRestartIters,
            .MaxIterations = k_BicgMaxIters,
            .RelativeTolerance = static_cast<double>(solveTol),
            .MaxRefinementPasses = 1,
            .VerboseStats = false,
        };
        const planet::solver::GpuBicgGroupKeys solverGroups
        {
            .KeyPrefix = "Sphere.",
            .InitGroup = BicgInitGroup,
            .IterGroup = BicgIterGroup,
            .RefineInitGroup = std::nullopt,
            .RefineAccumGroup = std::nullopt,
        };
        const planet::solver::GpuSolverRunnerCallbacks runnerCallbacks
        {
            .UserData = &runCtx,
            .TickGroup = &TickContinuumBicgGroup,
            .ReadBicgScalars = &ReadContinuumBicgScalars,
            // any callback makes the solver wait for each iteration, so only the dump has one
            .OnIterationComplete = runCtx.DumpGroups ? &OnContinuumBicgIteration : nullptr,
        };

        // every step: a preconditioner that is one step old diverges at once (README, "Velocity Solver")
        constexpr bool k_RunSetup = true;
        planet::solver::GpuSolverStats solverStats{};

        if (!planet::solver::RunGpuBicgStab(solverConfig,
                                            solverGroups,
                                            MgSetupGroup,
                                            k_RunSetup,
                                            runnerCallbacks,
                                            solverStats))
        {
            return false;
        }

        const int32_t iters = solverStats.Iterations;
        const double initResid = solverStats.InitRelResidual;
        const double relResid = solverStats.TrueRelResidual;

        if (!TickGroup(*graph, resources, SolveFinalGroup, gpuBook))
        {
            return false;
        }

        ptItersPerStep.push_back(iters);
        stepTimeMy.push_back(static_cast<float>(tMy));
        ptInitResidPerStep.push_back(static_cast<float>(initResid));
        ptFinalResidPerStep.push_back(static_cast<float>(relResid));
        maxRelResid = std::max(maxRelResid, relResid);

        // Input of the solver prototype: the mesh, the inputs of the solve and the velocity of one step.
        if (step == options.DumpSolveStep && !options.OutDir.empty())
        {
            if (!DumpSolveState(resources, *graph, bufs, mesh, initialUniforms, options.OutDir, driveAlpha, iters, relResid))
            {
                return false;
            }
        }

        // A solve that misses its tolerance stops the run: its velocity is wrong, and its frames would look valid
        if (!(relResid <= static_cast<double>(solveTol)))
        {
            std::cerr << std::format(
                "PlanetContinuumSphere: velocity solve did not converge at step {} (t = {:.2f} My): relative residual "
                "{:.3e} after {} iterations, tolerance {:.1e}\n",
                step, tMy, relResid, iters, solveTol);
            return false;
        }

        if (!TickGroup(*graph, resources, VelAndEdotGroup, gpuBook))
        {
            return false;
        }

        const bool slowProcessesDue = time.IsDue(TimelineListener::SlowProcesses);
        const bool shouldCapture = time.IsDue(TimelineListener::SavedFrame);
        const bool rawFrame = options.DumpRawFrames && shouldCapture
            && tMy >= options.DumpRawFromMy && tMy <= options.DumpRawToMy;
        const bool isFinal = time.AtEnd();
        double seaLevelKm = 0.0;
        float dynTopoMean = 0.0f;
        DepressionStats depressions{};
        std::array<float, 16> arcBudgetVals{};

        // A frame measures the surface as it is now. Only the slow processes write what the physics reads.
        if (slowProcessesDue || shouldCapture || isFinal)
        {
            if (slowProcessesDue && options.World.ElasticThicknessKm > 0.0)
            {
                if (!TickGroup(*graph, resources, FlexureGroup, gpuBook))
                {
                    return false;
                }
            }

            if (!ReadbackFloats(resources, *graph, bufs.Thickness, bufs.CellReadback, scratchCell))
            {
                return false;
            }

            if (!ReadbackFloats(resources, *graph, bufs.DynamicTopo, bufs.CellReadback, scratchDynTopo))
            {
                return false;
            }

            // Remove sphere-wide mean from dynamic topography so mantle swells/troughs stay volume-neutral.
            double dynTopoSum = 0.0;

            for (const float dVal : scratchDynTopo)
            {
                dynTopoSum += static_cast<double>(dVal);
            }

            dynTopoMean = (!scratchDynTopo.empty())
                ? static_cast<float>(dynTopoSum / static_cast<double>(scratchDynTopo.size()))
                : 0.0f;

            if (dynTopoMean != 0.0f)
            {
                for (float& dVal : scratchDynTopo)
                {
                    dVal -= dynTopoMean;
                }
            }

            double captureCfl = 0.0;

            if (bufs.FoldFieldReadback)
            {
                if (!ReadbackFloats(resources, *graph, bufs.Vel, bufs.FoldFieldReadback, scratchFoldField))
                {
                    return false;
                }

                double maxSpeedSq = 0.0;
                const size_t nCells = static_cast<size_t>(mesh.CellCount);

                for (size_t c = 0u; c < nCells; ++c)
                {
                    const double vx = static_cast<double>(scratchFoldField[c * 4u + 0u]);
                    const double vy = static_cast<double>(scratchFoldField[c * 4u + 1u]);
                    const double vz = static_cast<double>(scratchFoldField[c * 4u + 2u]);
                    maxSpeedSq = std::max(maxSpeedSq, vx * vx + vy * vy + vz * vz);
                }

                captureCfl = std::sqrt(maxSpeedSq) * scene.Time.StepMy() / mesh.DxKm;
                maxCflSeen = std::max(maxCflSeen, captureCfl);
            }

            if (!ReadbackFloats(resources, *graph, bufs.ArcBudget, bufs.ArcBudgetReadback, arcBudgetVals))
            {
                return false;
            }

            // Read back ocean bathymetry, trench state, and flexure before solving sea level so every consumer
            // (sea level, shelf, depressions, Atlas, and raw elevation_frames.f32) uses the exact same surface.
            if (!ReadbackFloats(resources, *graph, bufs.OceanElev, bufs.CellReadback, scratchOceanElev) ||
                !ReadbackFloats(resources, *graph, bufs.OceanState, bufs.FoldFieldReadback, scratchOceanState) ||
                !ReadbackFloats(resources, *graph, bufs.FlexureOffset, bufs.CellReadback, scratchFlexure))
            {
                return false;
            }

            if (slowProcessesDue && HasVolcanoes(options))
            {
                // the velocity took the place of the fold field above
                std::swap(scratchVel, scratchFoldField);

                if (!ReadbackFloats(resources, *graph, bufs.Arc, bufs.FoldFieldReadback, scratchFoldField))
                {
                    return false;
                }

                const VolcanoFields volcanoFields
                {
                    .ThicknessKm = scratchCell,
                    .ArcState = scratchFoldField,
                    .OceanState = scratchOceanState,
                    .VelKmPerMy = scratchVel,
                };
                UpdateVolcanoes(mesh, host.LiveSources, MakeVolcanoLaw(options), volcanoFields, tMy, host.Volcanic, volcanoLava);

                if (!UploadHostFloats(resources, bufs.VolcanoLava, volcanoLava.PerCell))
                {
                    return false;
                }
            }

            ComputeElevationField(scratchCell, scratchOceanElev, scratchOceanState, scratchFlexure, scratchDynTopo,
                                  options.World.CrustBuoyancy,
                                  scratchElevation);

            seaLevelKm = SolveSeaLevelForWaterVolume(scratchElevation, mesh.CellAreaKm2, options.World.WaterVolumeKm3);
            const float seaLevelF = static_cast<float>(seaLevelKm);

            for (size_t i = 0u; i < scratchElevation.size(); ++i)
            {
                scratchElevAboveSea[i] = scratchElevation[i] - seaLevelF;
            }

            const planet::patch::ConnectedOceanStats connectedStats = planet::patch::FloodConnectedOceanSphere(
                mesh.Order,
                scratchCell,
                scratchElevAboveSea,
                static_cast<float>(k_SeaBasinThickKm),
                scratchConnectedOceanU8);

            for (size_t i = 0u; i < scratchConnectedOceanU8.size(); ++i)
            {
                scratchConnectedOceanF32[i] = (scratchConnectedOceanU8[i] != 0u) ? 1.0f : 0.0f;
            }

            if (!UploadHostFloats(resources, bufs.ConnectedOcean, scratchConnectedOceanF32))
            {
                return false;
            }

            if (slowProcessesDue && HasWaves(options))
            {
                SolveWaves(mesh, scratchElevAboveSea, scratchConnectedOceanU8, MakeWaveLaw(options), waves);

                if (!UploadHostFloats(resources, bufs.WaveWear, waves.WearKmPerMy))
                {
                    return false;
                }
            }

            peakEnclosedBasinCells = std::max(peakEnclosedBasinCells, connectedStats.EnclosedBasinCells);

            if (isFinal)
            {
                finalEnclosedBasinCells = connectedStats.EnclosedBasinCells;
            }

            if (shouldCapture || isFinal)
            {
                capturedShelf.push_back(MeasureShelf(scratchCell, scratchElevation, scratchConnectedOceanU8, mesh, seaLevelKm, tMy, captureCfl));
            }

            // Only counts, for the rock of the erosion. The terrane is the one of the last marker pass.
            if (slowProcessesDue && markersActive)
            {
                if (!ReadbackFloats(resources, *graph, bufs.MarkerHistory, bufs.FoldFieldReadback, scratchFoldField))
                {
                    return false;
                }

                for (size_t i = 0u; i < scratchDesertIds.size(); ++i)
                {
                    scratchDesertIds[i] = scratchFoldField[i * 4u];
                }

                desertClock.Add(scratchDesertIds, scratchCell, scratchElevation, seaLevelKm, tMy - host.DesertUntilMy);
                host.DesertUntilMy = tMy;
            }

            // The sink measures land height against this sea until the next update.
            const std::array<float, 4> seaState{ static_cast<float>(seaLevelKm), dynTopoMean, 0.0f, 0.0f };

            if (slowProcessesDue && !UploadHostFloats(resources, bufs.SeaState, seaState))
            {
                return false;
            }

            // Closed depressions of the unified surface (depth below their spill height), a raw layer for L1
            // small orders have steps longer than the interval
            const double sinceUpdateMy = std::max(k_SurfaceUpdateMy, scene.Time.StepMy());
            const double basinFillFraction = 1.0 - std::exp2(-sinceUpdateMy / k_BasinHalfFillMy);
            const FlowWays ways = HasRivers(options) ? FlowWays::SidesAndCorners : FlowWays::Sides;
            FloodLand(mesh, scratchCell, scratchElevation, seaLevelKm, ways, flood);
            depressions = SolveDepressions(mesh, scratchElevation, seaLevelKm, k_DepressionMinDepthKm, basinFillFraction, flood, basins);

            if (slowProcessesDue && !UploadHostFloats(resources, bufs.BasinTarget, basins.FillTargetKm))
            {
                return false;
            }

            if (slowProcessesDue && HasRivers(options))
            {
                if (markersActive)
                {
                    if (!ReadbackFloats(resources, *graph, bufs.RockTimes, bufs.RockTimesReadback, scratchFoldField))
                    {
                        return false;
                    }

                    for (size_t i = 0u; i < scratchLowShare.size(); ++i)
                    {
                        scratchLowShare[i] = scratchFoldField[(i * 4u) + 3u];
                    }
                }

                const RiverLaw law = MakeRiverLaw(options, sinceUpdateMy);
                SolveRivers(mesh, scratchElevation, seaLevelKm, flood, basins, scratchLowShare, law, rivers);

                if (!UploadHostFloats(resources, bufs.RiverWear, rivers.WearKmPerMy))
                {
                    return false;
                }
            }

            if (slowProcessesDue && options.Scene == SphereSceneKind::NoiseEarth && !isFinal)
            {
                if (!ReadbackFloats(resources, *graph, bufs.Trait, bufs.CellReadback, scratchTrait))
                {
                    return false;
                }

                std::vector<MantleSourceSpec> riftSources;
                const int32_t added = UpdateHeatRifts(mesh, scratchCell, scratchTrait, options.HeatRift, tMy, heatRifts, riftSources);

                if (added > 0 && liveSources.size() + riftSources.size() <= sourceSlots)
                {
                    liveSources.insert(liveSources.end(), riftSources.begin(), riftSources.end());
                    const int32_t freeSlots = static_cast<int32_t>(sourceSlots - liveSources.size());
                    PackMantleSourceRecords(liveSources, freeSlots, mesh.RadiusKm, liveRecords);

                    if (!UploadHostFloats(resources, bufs.MantleSources, liveRecords))
                    {
                        return false;
                    }

                    const RiftEvent& ev = heatRifts.Events.back();
                    std::cout << std::format("[heat rift] t={:.1f} My heat={:.2f} lat={:.1f} lon={:.1f} length={:.0f} km segments={} stiffness={:.2f}\n",
                        ev.TimeMy, ev.HeatPeak, std::asin(ev.Center.z) * 180.0 / std::numbers::pi,
                        std::atan2(ev.Center.y, ev.Center.x) * 180.0 / std::numbers::pi, ev.LengthKm, ev.Segments, ev.MeanStiffness);
                }
                else if (added > 0)
                {
                    heatRifts.Events.pop_back();
                    std::cout << std::format("[heat rift] t={:.1f} My: no free source slots, rift dropped\n", tMy);
                }
            }
        }

        if (shouldCapture || isFinal)
        {
            if (isFinal)
            {
                finalDepressions = depressions;
            }

            if (rawFrame && rawArchive.has_value())
            {
                if (rawArchive->WriteFloatFrame("depression_depth", rawFrameIdx, basins.DepthKm) != planet::patch::PconError::Success)
                {
                    return false;
                }
            }

            if (isFinal)
            {
                finalVol = 0.0;
                finalTMax = 0.0f;
                finalTMin = 1e9f;
                int32_t landCells = 0;

                for (size_t i = 0u; i < scratchCell.size(); ++i)
                {
                    const float tVal = scratchCell[i];
                    finalVol += static_cast<double>(tVal);
                    finalTMax = std::max(finalTMax, tVal);
                    finalTMin = std::min(finalTMin, tVal);

                    const double elev = ((tVal > static_cast<float>(k_EpsKm))
                        ? (static_cast<double>(tVal) - k_T0Km) * options.World.CrustBuoyancy
                        : k_OceanFloorKm) + static_cast<double>(scratchDynTopo[i]);

                    if (elev >= seaLevelKm)
                    {
                        ++landCells;
                    }
                }

                finalVol *= mesh.CellAreaKm2;
                finalLandFrac = static_cast<double>(landCells) / static_cast<double>(mesh.CellCount);
            }

            if (rawFrame && rawArchive.has_value())
            {
                savedThickness = scratchCell;

                if (rawArchive->WriteFloatFrame("T", rawFrameIdx, scratchCell) != planet::patch::PconError::Success ||
                    rawArchive->WriteFloatFrame("dynamic_topo", rawFrameIdx, scratchDynTopo) != planet::patch::PconError::Success ||
                    rawArchive->WriteFloatFrame("elevation", rawFrameIdx, scratchElevation) != planet::patch::PconError::Success ||
                    rawArchive->WriteFloatFrame("connected_ocean", rawFrameIdx, scratchConnectedOceanF32) != planet::patch::PconError::Success)
                {
                    return false;
                }
            }

            if (!ReadbackFloats(resources, *graph, bufs.Volc, bufs.CellReadback, scratchCell))
            {
                return false;
            }

            if (isFinal)
            {
                finalPlumeVol = 0.0;

                for (const float vVal : scratchCell)
                {
                    finalPlumeVol += static_cast<double>(vVal);
                }

                finalPlumeVol = (finalPlumeVol
                    + static_cast<double>(arcBudgetVals[14]) + static_cast<double>(arcBudgetVals[15]))
                    * mesh.CellAreaKm2;

                finalSubductedVol = (static_cast<double>(arcBudgetVals[2]) + static_cast<double>(arcBudgetVals[3]))
                    * mesh.CellAreaKm2;
                finalBasinInfillVol = (static_cast<double>(arcBudgetVals[10]) + static_cast<double>(arcBudgetVals[11]))
                    * mesh.CellAreaKm2;
                finalDenudedVol = (static_cast<double>(arcBudgetVals[6]) + static_cast<double>(arcBudgetVals[7]))
                    * mesh.CellAreaKm2;
            }

            if (rawFrame && rawArchive.has_value())
            {
                if (rawArchive->WriteFloatFrame("volc", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }
            }

            if (!ReadbackFloats(resources, *graph, bufs.Edot, bufs.CellReadback, scratchCell))
            {
                return false;
            }

            for (const float eVal : scratchCell)
            {
                maxEdotSeen = std::max(maxEdotSeen, eVal);
            }

            if (rawFrame && rawArchive.has_value())
            {
                if (rawArchive->WriteFloatFrame("edot", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.Trait, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("trait", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.Damage, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("damage", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.CrustHeat, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("crust_heat", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.Mafic, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("mafic", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.Lip, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("lip", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.BasinFill, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("basin_fill", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.OceanElev, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("ocean_elev", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (!ReadbackFloats(resources, *graph, bufs.FlexureOffset, bufs.CellReadback, scratchCell) ||
                    rawArchive->WriteFloatFrame("flexure_offset", rawFrameIdx, scratchCell) != planet::patch::PconError::Success)
                {
                    return false;
                }

                if (bufs.FoldFieldReadback)
                {
                    if (!ReadbackFloats(resources, *graph, bufs.Vel, bufs.FoldFieldReadback, scratchFoldField))
                    {
                        return false;
                    }

                    const size_t nCells = static_cast<size_t>(mesh.CellCount);

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        const double rx = static_cast<double>(mesh.CellPos[c * 4u + 0u]);
                        const double ry = static_cast<double>(mesh.CellPos[c * 4u + 1u]);
                        const double rz = static_cast<double>(mesh.CellPos[c * 4u + 2u]);
                        const double rawEx = -ry;
                        const double rawEy = rx;
                        const double eastLen = std::sqrt(rawEx * rawEx + rawEy * rawEy);
                        const double ex = (eastLen > 1e-12) ? (rawEx / eastLen) : 0.0;
                        const double ey = (eastLen > 1e-12) ? (rawEy / eastLen) : 1.0;
                        const double nx = -rz * ey;
                        const double ny = rz * ex;
                        const double nz = rx * ey - ry * ex;

                        const double vx = static_cast<double>(scratchFoldField[c * 4u + 0u]);
                        const double vy = static_cast<double>(scratchFoldField[c * 4u + 1u]);
                        const double vz = static_cast<double>(scratchFoldField[c * 4u + 2u]);
                        scratchVelEast[c] = static_cast<float>(vx * ex + vy * ey);
                        scratchVelNorth[c] = static_cast<float>(vx * nx + vy * ny + vz * nz);

                        double divSum = 0.0;

                        for (size_t k = 0u; k < 4u; ++k)
                        {
                            const uint32_t packedEdge = mesh.CellEdges[c * 4u + k];
                            const uint32_t edgeIdx = packedEdge & ~k_EdgeSignMask;
                            const double sign = ((packedEdge & k_EdgeSignMask) != 0u) ? -1.0 : 1.0;
                            const size_t cellA = static_cast<size_t>(mesh.EdgeCells[edgeIdx * 2u + 0u]);
                            const size_t cellB = static_cast<size_t>(mesh.EdgeCells[edgeIdx * 2u + 1u]);
                            const double vMx = 0.5 * (static_cast<double>(scratchFoldField[cellA * 4u + 0u])
                                                    + static_cast<double>(scratchFoldField[cellB * 4u + 0u]));
                            const double vMy = 0.5 * (static_cast<double>(scratchFoldField[cellA * 4u + 1u])
                                                    + static_cast<double>(scratchFoldField[cellB * 4u + 1u]));
                            const double vMz = 0.5 * (static_cast<double>(scratchFoldField[cellA * 4u + 2u])
                                                    + static_cast<double>(scratchFoldField[cellB * 4u + 2u]));
                            const double enX = static_cast<double>(mesh.EdgeNormalLen[edgeIdx * 4u + 0u]);
                            const double enY = static_cast<double>(mesh.EdgeNormalLen[edgeIdx * 4u + 1u]);
                            const double enZ = static_cast<double>(mesh.EdgeNormalLen[edgeIdx * 4u + 2u]);
                            const double enLen = static_cast<double>(mesh.EdgeNormalLen[edgeIdx * 4u + 3u]);
                            divSum += sign * enLen * (vMx * enX + vMy * enY + vMz * enZ);
                        }

                        const double invArea = static_cast<double>(mesh.CellPos[c * 4u + 3u]);
                        scratchVelDiv[c] = static_cast<float>(divSum * invArea);
                    }

                    if (rawArchive->WriteFloatFrame("vel_east", rawFrameIdx, scratchVelEast) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("vel_north", rawFrameIdx, scratchVelNorth) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("vel_div", rawFrameIdx, scratchVelDiv) != planet::patch::PconError::Success)
                    {
                        return false;
                    }
                }

                if (markersActive)
                {
                    if (!ReadbackFloats(resources, *graph, bufs.RockFamily, bufs.RockFamilyReadback, scratchRockFamily) ||
                        rawArchive->WriteFloatFrame("rock_family", rawFrameIdx, scratchRockFamily) != planet::patch::PconError::Success)
                    {
                        return false;
                    }

                    if (!ReadbackFloats(resources, *graph, bufs.FoldField, bufs.FoldFieldReadback, scratchFoldField))
                    {
                        return false;
                    }

                    const size_t nCells = static_cast<size_t>(mesh.CellCount);

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        scratchFoldStrike[c * 3u + 0u] = scratchFoldField[c * 4u + 0u];
                        scratchFoldStrike[c * 3u + 1u] = scratchFoldField[c * 4u + 1u];
                        scratchFoldStrike[c * 3u + 2u] = scratchFoldField[c * 4u + 2u];
                        scratchFoldShortening[c] = scratchFoldField[c * 4u + 3u];
                    }

                    if (rawArchive->WriteFloatFrame("fold_strike", rawFrameIdx, scratchFoldStrike) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("fold_shortening", rawFrameIdx, scratchFoldShortening) != planet::patch::PconError::Success)
                    {
                        return false;
                    }

                    if (!ReadbackFloats(resources, *graph, bufs.MarkerHistory, bufs.FoldFieldReadback, scratchFoldField))
                    {
                        return false;
                    }

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        scratchTerraneId[c] = scratchFoldField[c * 4u + 0u];
                        scratchPeakDamage[c] = scratchFoldField[c * 4u + 1u];
                        scratchColdStrain[c] = scratchFoldField[c * 4u + 2u];
                        scratchMetaGrade[c] = scratchFoldField[c * 4u + 3u];
                    }

                    // Only the saved map: the markers keep the origin of every small piece
                    (void)planet::patch::WeldSmallTerranes(mesh.Order,
                                                           savedThickness,
                                                           static_cast<float>(k_SeaBasinThickKm),
                                                           planet::patch::MinTerraneCells(mesh.CellAreaKm2),
                                                           scratchTerraneId);

                    desertClock.WriteCells(scratchTerraneId, savedThickness, scratchDesertMy);

                    if (rawArchive->WriteFloatFrame("terrane_id", rawFrameIdx, scratchTerraneId) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("desert_my", rawFrameIdx, scratchDesertMy) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("peak_damage", rawFrameIdx, scratchPeakDamage) != planet::patch::PconError::Success)
                    {
                        return false;
                    }

                    if (!ReadbackFloats(resources, *graph, bufs.VolcHistory, bufs.VolcHistoryReadback, scratchVolcHistory))
                    {
                        return false;
                    }

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        scratchVolcSource[c] = scratchVolcHistory[c * 4u + 0u];
                        scratchLastEruptionMy[c] = scratchVolcHistory[c * 4u + 1u];
                        scratchVolcIntensity[c] = scratchVolcHistory[c * 4u + 2u];
                        scratchWornKm[c] = scratchVolcHistory[c * 4u + 3u];
                    }

                    if (!ReadbackFloats(resources, *graph, bufs.RockTimes, bufs.RockTimesReadback, scratchRockTimes))
                    {
                        return false;
                    }

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        scratchRockUplift[c] = scratchRockTimes[c * 4u + 0u];
                        scratchLandMy[c] = scratchRockTimes[c * 4u + 1u];
                        scratchHotMy[c] = scratchRockTimes[c * 4u + 2u];
                    }

                    if (!ReadbackFloats(resources, *graph, bufs.TectHistory, bufs.TectHistoryReadback, scratchTectHistory))
                    {
                        return false;
                    }

                    for (size_t c = 0u; c < nCells; ++c)
                    {
                        scratchWarmCarbonateKm[c] = scratchTectHistory[c * 4u + 0u];
                        scratchCoolClasticKm[c] = scratchTectHistory[c * 4u + 1u];
                        scratchPeakExtension[c] = scratchTectHistory[c * 4u + 2u];
                        scratchLastOrogenyMy[c] = scratchTectHistory[c * 4u + 3u];
                    }

                    if (rawArchive->WriteFloatFrame("volc_source", rawFrameIdx, scratchVolcSource) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("last_eruption_my", rawFrameIdx, scratchLastEruptionMy) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("volc_intensity", rawFrameIdx, scratchVolcIntensity) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("meta_grade", rawFrameIdx, scratchMetaGrade) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("cold_strain", rawFrameIdx, scratchColdStrain) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("worn_km", rawFrameIdx, scratchWornKm) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("last_orogeny_my", rawFrameIdx, scratchLastOrogenyMy) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("warm_carbonate_km", rawFrameIdx, scratchWarmCarbonateKm) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("cool_clastic_km", rawFrameIdx, scratchCoolClasticKm) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("rock_uplift", rawFrameIdx, scratchRockUplift) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("land_my", rawFrameIdx, scratchLandMy) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("hot_my", rawFrameIdx, scratchHotMy) != planet::patch::PconError::Success ||
                        rawArchive->WriteFloatFrame("peak_extension", rawFrameIdx, scratchPeakExtension) != planet::patch::PconError::Success)
                    {
                        return false;
                    }
                }
            }

            if (shouldCapture)
            {
                capturedTimes.push_back(tMy);
                capturedSeaLevels.push_back(seaLevelKm);

                if (rawFrame && rawArchive.has_value())
                {
                    rawTimes.push_back(tMy);
                    rawSeaLevels.push_back(seaLevelKm);
                    ++rawFrameIdx;

                    if (rawArchive->PublishFrames(static_cast<uint32_t>(rawFrameIdx)) != planet::patch::PconError::Success)
                    {
                        return false;
                    }
                }

                if (frameCapture)
                {
                    const RenderSheetPushParams sheetPush
                    {
                        .sheetParams =
                        {
                            static_cast<float>(k_SheetWidth),
                            static_cast<float>(k_SheetHeight),
                            static_cast<float>(seaLevelKm),
                            0.0f,
                        },
                        .dynTopoMean = dynTopoMean,
                    };
                    graph->Set(RenderSheetPushKey, sheetPush);

                    if (!TickGroup(*graph, resources, RenderSheetGroup, gpuBook))
                    {
                        return false;
                    }

                    const GraphicsResource sheetImage = graph->ImageOf(SheetImageKey);
                    const std::string capName = std::format("sheet_{:03d}_{:03d}my",
                                                            nextCaptureIdx,
                                                            static_cast<int32_t>(std::round(tMy)));

                    if (!CaptureSheetPng(device, *frameCapture, sheetImage, k_SheetWidth, k_SheetHeight, capName))
                    {
                        std::cerr << "PlanetContinuumSphere: FrameCapture failed\n";
                        return false;
                    }

                    if (isFinal)
                    {
                        const RenderSheetPushParams polarPush
                        {
                            .sheetParams =
                            {
                                static_cast<float>(k_SheetWidth),
                                static_cast<float>(k_SheetHeight),
                                static_cast<float>(seaLevelKm),
                                1.0f,
                            },
                            .dynTopoMean = dynTopoMean,
                        };
                        graph->Set(RenderSheetPushKey, polarPush);

                        if (!TickGroup(*graph, resources, RenderSheetGroup, gpuBook))
                        {
                            return false;
                        }

                        if (!CaptureSheetPng(device, *frameCapture, sheetImage, k_SheetWidth, k_SheetHeight, "sheet_polar_final"))
                        {
                            std::cerr << "PlanetContinuumSphere: polar FrameCapture failed\n";
                            return false;
                        }
                    }
                }

                ++nextCaptureIdx;
            }
        }

        if (isFinal)
        {
            break;
        }

        const double timeMidMy = tMy + 0.5 * scene.Time.StepMy();
        float lipStepFrac = 0.0f;
        float lipTrait = 0.0f;

        if (options.LipScale > 0.0)
        {
            for (int32_t s = 0; s < static_cast<int32_t>(liveSources.size()); ++s)
            {
                const MantleSourceSpec& spec = liveSources[static_cast<size_t>(s)];

                if (spec.LipFactor <= 0.0 || spec.DepositKm3PerYr <= 0.0)
                {
                    continue;
                }

                const double env = MantleEnvelopeHost(spec, timeMidMy);

                if (env <= 0.0)
                {
                    continue;
                }

                const double effDurationMy = std::max(
                    (spec.EndMy - spec.StartMy) - 0.5 * (spec.RampInMy + spec.RampOutMy),
                    1e-6);

                if (s != host.ActiveLipSource)
                {
                    if (!ReadbackFloats(resources, *graph, bufs.Thickness, bufs.CellReadback, scratchCell))
                    {
                        return false;
                    }

                    const double totalVolKm3 = spec.DepositKm3PerYr * k_YearsPerMy * effDurationMy
                        * spec.LipFactor * options.LipScale;
                    BuildLobateLipFootprint(mesh,
                                            scratchCell,
                                            spec,
                                            totalVolKm3,
                                            options.World.CrustBuoyancy,
                                            lipFootprintKm);

                    if (!UploadHostFloats(resources, bufs.LipDeposit, lipFootprintKm))
                    {
                        return false;
                    }

                    host.ActiveLipSource = s;
                }

                lipStepFrac = static_cast<float>((env * scene.Time.StepMy()) / effDurationMy);
                lipTrait = static_cast<float>(spec.DepositTrait);
                break;
            }
        }

        const MantleDepositPushParams depositPush
        {
            .timeMidMy = static_cast<float>(timeMidMy),
            .dtMy = static_cast<float>(scene.Time.StepMy()),
            .lipStepFrac = lipStepFrac,
            .lipTrait = lipTrait,
        };
        graph->Set(MantleDepositPushKey, depositPush);

        if (!TickGroup(*graph, resources, TransportGroup, gpuBook))
        {
            return false;
        }

        if (markersActive)
        {
            const MarkerTileSortPushParams markerPush
            {
                .timeMidMy = static_cast<float>(timeMidMy),
                .lipStepFrac = lipStepFrac,
            };
            graph->Set(MarkerTileSortPushKey, markerPush);

            if (!TickGroup(*graph, resources, MarkerStepGroup, gpuBook))
            {
                return false;
            }
        }
    }

    int32_t markerActiveTilesFinal = 0;
    int32_t markerOverflowCount = 0;
    int32_t markerLostCount = 0;

    if (markersActive)
    {
        std::vector<float> allocDump(static_cast<size_t>(k_MarkerAllocHeaderInts) + static_cast<size_t>(initialUniforms.MarkerPoolTiles), 0.0f);

        if (ReadbackFloats(resources, *graph, bufs.MarkerAllocator, bufs.MarkerAllocReadback, allocDump))
        {
            int32_t freeTop = 0;
            int32_t overflow = 0;
            int32_t lost = 0;
            std::memcpy(&freeTop, &allocDump[0], sizeof(int32_t));
            std::memcpy(&overflow, &allocDump[1], sizeof(int32_t));
            std::memcpy(&lost, &allocDump[3], sizeof(int32_t));
            markerActiveTilesFinal = static_cast<int32_t>(initialUniforms.MarkerPoolTiles) - freeTop;
            markerOverflowCount = overflow;
            markerLostCount = lost;
        }
    }

    const auto wallEnd = std::chrono::steady_clock::now();
    const double wallSeconds = std::chrono::duration<double>(wallEnd - wallStart).count();

    if (rawArchive.has_value())
    {
        const planet::patch::PconError finRes = rawArchive->Finalize(static_cast<uint32_t>(rawFrameIdx));

        if (finRes != planet::patch::PconError::Success)
        {
            std::cerr << std::format("PlanetContinuumSphere: failed to finalize continuum.pcon: {}\n",
                                     planet::patch::ToString(finRes));
            return false;
        }

        rawArchive->Close();
    }

    if (frameCapture)
    {
        frameCapture->Flush();
    }

        out_result.FirstStep = firstStep;
        out_result.V0Km3 = v0;
        out_result.FinalVolKm3 = finalVol;
        out_result.FinalPlumeVolKm3 = finalPlumeVol;
        out_result.FinalSubductedVolKm3 = finalSubductedVol;
        out_result.FinalDenudedVolKm3 = finalDenudedVol;
        out_result.FinalBasinInfillVolKm3 = finalBasinInfillVol;
        out_result.FinalTMaxKm = finalTMax;
        out_result.FinalTMinKm = finalTMin;
        out_result.FinalLandFrac = finalLandFrac;
        out_result.MaxEdot = maxEdotSeen;
        out_result.MaxCfl = maxCflSeen;
        out_result.MaxRelResid = maxRelResid;
        out_result.WallSeconds = wallSeconds;
        totalTimings.PrepMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Prep)];
        totalTimings.PtMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Solve)];
        totalTimings.VelMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Vel)];
        totalTimings.TransportMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Transport)];
        totalTimings.MarkerMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Markers)];
        totalTimings.RenderMs = gpuBook.Ms[static_cast<size_t>(GpuTimeSlot::Render)];
        out_result.Timings = totalTimings;
        out_result.GpuBlocksSeen = gpuBook.BlocksSeen;
        out_result.GpuSubmits = gpuBook.Submits;
        out_result.PtItersPerStep = std::move(ptItersPerStep);
        out_result.StepTimeMy = std::move(stepTimeMy);
        out_result.PtInitResidPerStep = std::move(ptInitResidPerStep);
        out_result.PtFinalResidPerStep = std::move(ptFinalResidPerStep);
        out_result.CapturedTimes = std::move(capturedTimes);
        out_result.CapturedSeaLevels = std::move(capturedSeaLevels);
        out_result.RawTimes = std::move(rawTimes);
        out_result.RawSeaLevels = std::move(rawSeaLevels);
        out_result.RawArchiveWritten = rawArchiveWritten;
        out_result.RawMarkersWritten = rawMarkersWritten;
        out_result.CapturedShelf = std::move(capturedShelf);
        out_result.FinalDepressions = finalDepressions;
        out_result.HeatRiftEvents = heatRifts.Events;
        out_result.FinalEnclosedBasinCells = finalEnclosedBasinCells;
        out_result.PeakEnclosedBasinCells = peakEnclosedBasinCells;
        out_result.MarkerActiveTilesFinal = markerActiveTilesFinal;
        out_result.MarkerOverflowCount = markerOverflowCount;
        out_result.MarkerLostCount = markerLostCount;
        out_result.PngWritten = frameCapture ? frameCapture->WrittenCount() : 0u;
        out_result.PngFailed = frameCapture ? frameCapture->FailedCount() : 0u;
        frameCapture.reset();
        return true;
    }

    bool WriteAndPrintSummary(const SphereMeshData& mesh,
                              const SphereSceneData& scene,
                              const RunOptions& options,
                              const RunResult& result)
    {
        const double ledgerRelErr = std::abs(result.FinalVolKm3 - result.V0Km3 - result.FinalPlumeVolKm3 + result.FinalSubductedVolKm3 + result.FinalDenudedVolKm3)
            / std::max(result.V0Km3, 1e-12);
        int64_t totalPtIters = 0;
        int32_t maxPtIters = 0;

        for (const int32_t it : result.PtItersPerStep)
        {
            totalPtIters += static_cast<int64_t>(it);
            maxPtIters = std::max(maxPtIters, it);
        }

        // a run from a checkpoint, or one that stops early, has only a part of the steps
        const double stepCountD = static_cast<double>(std::max(result.PtItersPerStep.size(), size_t{ 1u }));
        const double meanPtIters = static_cast<double>(totalPtIters) / stepCountD;

        // Solver histogram: percentiles, steps that hit the iteration cap, and the count for each iteration number
        std::vector<int32_t> sortedIters = result.PtItersPerStep;
        std::sort(sortedIters.begin(), sortedIters.end());
        const auto iterPercentile = [&sortedIters](double q)
        {
            if (sortedIters.empty())
            {
                return 0;
            }

            const size_t at = static_cast<size_t>(q * static_cast<double>(sortedIters.size() - 1u));
            return sortedIters[at];
        };
        const int64_t stepsAtCap = std::count_if(result.PtItersPerStep.begin(), result.PtItersPerStep.end(),
                                                 [](int32_t it) { return it >= k_BicgMaxIters; });
        std::map<int32_t, int64_t> iterHistogram;

        for (const int32_t it : result.PtItersPerStep)
        {
            ++iterHistogram[it];
        }
        const double totalGpuMs = result.Timings.PrepMs + result.Timings.PtMs
            + result.Timings.VelMs + result.Timings.TransportMs + result.Timings.MarkerMs;
        const double gpuMsPerStep = totalGpuMs / stepCountD;

        if (!options.OutDir.empty())
        {
            if (options.DumpRawFrames && result.RawArchiveWritten)
            {
                // One entry per raw frame: its time and sea level, in the order of continuum.pcon
                std::ofstream rawIndex(options.OutDir / "raw_frames.json");
                rawIndex << "{\n  \"order\": " << mesh.Order << ",\n  \"cells\": " << mesh.CellCount << ",\n";
                rawIndex << "  \"archive_file\": \"continuum.pcon\",\n";
                // the patch tool and the erosion must use the planet of the run, not Earth
                rawIndex << "  \"" << planet::k_PlanetRecordMember << "\": "
                         << planet::WritePlanetDescriptor(options.Planet) << ",\n";

                // Unified elevation law (blend of Parsons-Sclater seafloor and Airy isostasy over 0..ocean_blend_km,
                // minus post-blend trench depth, plus flexure and zero-mean dynamic topography); baked into elevation.
                rawIndex << std::format("  \"elevation\": {{ \"t0_km\": {:.6f}, \"elev_per_t\": {:.9f}, "
                                        "\"ocean_floor_km\": {:.6f}, \"land_eps_km\": {:.6f} }},\n",
                                        k_T0Km, options.World.CrustBuoyancy, k_OceanFloorKm, k_EpsKm);
                rawIndex << "  \"ocean_blend_km\": 20.0,\n";
                rawIndex << std::format("  \"flexure_te_km\": {:.2f},\n  \"flexure_gain\": {:.3f},\n",
                                        options.World.ElasticThicknessKm, options.FlexureGain);
                rawIndex << std::format("  \"dynamic_topo_scale\": {:.3f},\n", options.DynamicTopoScale);
                rawIndex << std::format("  \"hotspot_scale\": {:.3f},\n", options.HotspotScale);
                rawIndex << std::format("  \"hotspot_frequency\": {:.3f},\n", options.DriveShape.HotspotFrequency);
                rawIndex << std::format("  \"lip_scale\": {:.3f},\n", options.LipScale);

                if (result.RawMarkersWritten)
                {
                    rawIndex << "  \"rock_families\": [\"mafic_volcanic\", \"felsic_volcanic\", \"granitic\", \"sandstone\", \"shale_slate\", \"limestone\", \"metamorphic\", \"impact_breccia\", \"regolith\", \"ice_rich\"],\n";
                    rawIndex << "  \"volc_source_note\": \"0=none, 1=arc, 2=hotspot, 3=rift, 4=LIP\",\n";
                    rawIndex << "  \"volc_intensity_note\": \"0..1 normalized eruption intensity of the most recent volcanic source\",\n";
                    rawIndex << "  \"meta_grade_note\": \"0=none, 1=greenschist, 2=amphibolite, 3=granulite, at the bottom of the crust at its thickest\",\n";
                    rawIndex << "  \"cold_strain_note\": \"strain of the rock now at the surface since it was cold enough to break, 0 to 4.095\",\n";
                    rawIndex << "  \"worn_km_note\": \"rock that denudation took off the top of the crust, in km\",\n";
                    rawIndex << "  \"damage_note\": \"damage is thickness x damage (km); peak_damage is damage, 0 to 1.5\",\n";
                    rawIndex << "  \"tect_history_note\": \"last_orogeny_my (-1 if none), warm_carbonate_km and cool_clastic_km (shelf rock that is left), peak_extension (cumulative ln(beta), damped on basin inversion)\",\n";
                    rawIndex << "  \"desert_my_note\": \"My that the terrane of the cell was dry lowland in the desert belt, mean over the terrane\",\n";
                    rawIndex << "  \"rock_times_note\": \"rock_uplift: km per My from thicker or thinner crust, before the wear, mean over 7.5 My; land_my: My above the sea, -1 under it; hot_my: My since the crust was stretched or magma came in\",\n";
                }

                rawIndex << "  \"frames\": [\n";

                for (size_t i = 0; i < result.RawTimes.size(); ++i)
                {
                    const char* const separator = (i + 1u < result.RawTimes.size()) ? "," : "";
                    rawIndex << std::format("    {{ \"t_my\": {:.4f}, \"sea_level_km\": {:.6f} }}{}\n",
                                            result.RawTimes[i], result.RawSeaLevels[i], separator);
                }

                rawIndex << "  ]\n}\n";
            }

            std::string escapedCmd{};
            escapedCmd.reserve(options.CommandLine.size() + 16u);

            for (const char ch : options.CommandLine)
            {
                if (ch == '\\' || ch == '"')
                {
                    escapedCmd.push_back('\\');
                }

                escapedCmd.push_back(ch);
            }

            std::string json{};
            json.reserve(4096u);
            json += "{\n";
            json += std::format("  \"name\": \"{}\",\n", scene.Name);
            json += std::format("  \"command_line\": \"{}\",\n", escapedCmd);
            json += std::format("  \"order\": {},\n", mesh.Order);
            json += std::format("  \"cell_count\": {},\n", mesh.CellCount);
            json += std::format("  \"edge_count\": {},\n", mesh.EdgeCount);
            json += std::format("  \"dx_km\": {:.4f},\n", mesh.DxKm);
            json += std::format("  \"dt_my\": {:.6f},\n", scene.Time.StepMy());
            json += std::format("  \"mantle_sources\": {},\n", scene.MantleSources.size());
            json += std::format("  \"peak_drive_km_per_my\": {:.3f},\n", scene.PeakDriveKmPerMy);
            json += std::format("  \"n_steps\": {},\n", scene.Time.StepCount());
            json += std::format("  \"first_step\": {},\n", result.FirstStep);
            json += std::format("  \"n_frames\": {},\n", result.CapturedTimes.size());
            json += std::format("  \"mesh_max_closure_err\": {:.6e},\n", mesh.MaxClosureErr);
            json += std::format("  \"pt_iters_mean\": {:.2f},\n", meanPtIters);
            json += std::format("  \"pt_iters_max\": {},\n", maxPtIters);
            json += std::format("  \"pt_iters_p50_p90_p99\": [{}, {}, {}],\n",
                                iterPercentile(0.50), iterPercentile(0.90), iterPercentile(0.99));
            json += std::format("  \"pt_iters_cap\": {},\n  \"pt_steps_at_cap\": {},\n", k_BicgMaxIters, stepsAtCap);
            json += "  \"pt_iters_histogram\": {";

            bool firstBin = true;

            for (const auto& [it, count] : iterHistogram)
            {
                json += std::format("{}\"{}\": {}", firstBin ? "" : ", ", it, count);
                firstBin = false;
            }

            json += "},\n";
            json += std::format("  \"max_rel_resid\": {:.6e},\n", result.MaxRelResid);
            json += std::format("  \"max_edot\": {:.6e},\n", result.MaxEdot);
            json += std::format("  \"capture_max_cfl\": {:.4f},\n", result.MaxCfl);
            json += std::format("  \"max_cfl\": {:.4f},\n", result.MaxCfl);
            json += std::format("  \"gpu_timers\": \"{}\",\n", (RHI_GPU_TIMERS_ENABLED != 0) ? "on" : "compiled out (Release)");
            json += std::format("  \"gpu_blocks_seen\": {},\n  \"gpu_submits\": {},\n", result.GpuBlocksSeen, result.GpuSubmits);
            json += std::format("  \"gpu_ms_per_step\": {:.4f},\n", gpuMsPerStep);
            json += std::format("  \"gpu_ms_prep\": {:.4f},\n", result.Timings.PrepMs / stepCountD);
            json += std::format("  \"gpu_ms_pt\": {:.4f},\n", result.Timings.PtMs / stepCountD);
            json += std::format("  \"gpu_ms_vel\": {:.4f},\n", result.Timings.VelMs / stepCountD);
            json += std::format("  \"gpu_ms_transport\": {:.4f},\n", result.Timings.TransportMs / stepCountD);
            json += std::format("  \"gpu_ms_markers\": {:.4f},\n", result.Timings.MarkerMs / stepCountD);
            json += std::format("  \"marker_active_tiles\": {},\n", result.MarkerActiveTilesFinal);
            json += std::format("  \"marker_overflow\": {},\n", result.MarkerOverflowCount);
            json += std::format("  \"marker_lost\": {},\n", result.MarkerLostCount);
            json += std::format("  \"wall_seconds\": {:.3f},\n", result.WallSeconds);
            json += std::format("  \"final_tmax\": {:.4f},\n", result.FinalTMaxKm);
            json += std::format("  \"final_tmin\": {:.6f},\n", result.FinalTMinKm);
            json += std::format("  \"final_land_frac\": {:.4f},\n", result.FinalLandFrac);
            json += std::format("  \"slab_depth_km\": {:.1f},\n", options.SlabDepthKm);
            json += std::format("  \"slab_dip_deg\": {:.1f},\n", options.SlabDipDeg);
            json += std::format("  \"arc_band_width_km\": {:.1f},\n", options.ArcBandWidthKm);
            json += std::format("  \"arc_groups\": {:.2f},\n", options.ArcGroups);
            json += std::format("  \"hotspot_groups\": {:.2f},\n", options.HotspotGroups);
            json += std::format("  \"terrane_count\": {},\n", options.TerraneCount);
            json += std::format("  \"subducted_vol_km3\": {:.3e},\n", result.FinalSubductedVolKm3);
            json += std::format("  \"wear\": {:.3f},\n", options.Wear);
            json += std::format("  \"river_wear\": {:.3f},\n", options.RiverWear);
            json += std::format("  \"wave_wear\": {:.3f},\n", options.WaveWear);
            json += std::format("  \"wave_rock\": {:.3f},\n", options.WaveRock);
            json += std::format("  \"river_closed_depth_km\": {:.3f},\n", options.RiverClosedDepthKm);
            json += std::format("  \"river_valleys\": {:.3f},\n", options.RiverValleys);
            json += "  \"heat_rifts\": [";

            for (size_t e = 0u; e < result.HeatRiftEvents.size(); ++e)
            {
                const RiftEvent& ev = result.HeatRiftEvents[e];
                json += std::format("{}{{\"t_my\": {:.2f}, \"heat\": {:.3f}, \"lat\": {:.2f}, \"lon\": {:.2f}, \"length_km\": {:.0f}, \"segments\": {}, \"stiffness\": {:.3f}}}",
                    (e == 0u) ? "" : ", ", ev.TimeMy, ev.HeatPeak, std::asin(ev.Center.z) * 180.0 / std::numbers::pi,
                    std::atan2(ev.Center.y, ev.Center.x) * 180.0 / std::numbers::pi, ev.LengthKm, ev.Segments, ev.MeanStiffness);
            }

            json += "],\n";
            json += std::format("  \"depressions\": {{ \"count\": {}, \"cell_frac\": {:.5f}, \"max_depth_km\": {:.3f}, \"highest_surface_km\": {:.3f}, \"lowest_surface_km\": {:.3f} }},\n",
                                result.FinalDepressions.Count, result.FinalDepressions.CellFrac, result.FinalDepressions.MaxDepthKm,
                                result.FinalDepressions.HighestSurfaceKm, result.FinalDepressions.LowestSurfaceKm);
            json += std::format("  \"enclosed_basin_cells_final\": {},\n  \"enclosed_basin_cells_peak\": {},\n",
                                result.FinalEnclosedBasinCells, result.PeakEnclosedBasinCells);
            json += std::format("  \"denuded_lost_vol_km3\": {:.3e},\n", result.FinalDenudedVolKm3);
            json += std::format("  \"basin_infill_vol_km3\": {:.3e},\n", result.FinalBasinInfillVolKm3);
            json += std::format("  \"ledger_rel_err\": {:.6e},\n", ledgerRelErr);
            json += std::format("  \"png_written\": {},\n", result.PngWritten);
            json += std::format("  \"png_failed\": {},\n", result.PngFailed);
            json += "  \"shelf\": [\n";

            for (size_t i = 0; i < result.CapturedShelf.size(); ++i)
            {
                const ShelfStats& shelf = result.CapturedShelf[i];
                const bool last = (i + 1u == result.CapturedShelf.size());
                json += std::format("    {{\"t_my\": {:.3f}, \"land_frac\": {:.5f}, \"crust_frac\": {:.5f}, "
                                    "\"shelf_frac\": {:.5f}, \"shelf_of_crust_frac\": {:.5f}, \"coast_km\": {:.1f}, "
                                    "\"mean_shelf_width_km\": {:.1f}, \"mean_land_thick_km\": {:.2f}, "
                                    "\"film_frac\": {:.5f}, \"max_cfl\": {:.4f}, \"enclosed_basin_cells\": {}}}{}\n",
                                    shelf.TimeMy, shelf.LandFrac, shelf.CrustFrac, shelf.ShelfFrac,
                                    shelf.ShelfOfCrustFrac, shelf.CoastKm, shelf.MeanShelfWidthKm,
                                    shelf.MeanLandThickKm, shelf.FilmFrac, shelf.MaxCfl, shelf.EnclosedBasinCells, last ? "" : ",");
            }

            json += "  ]\n";
            json += "}\n";

            std::ofstream summaryFile(options.OutDir / "summary.json", std::ios::binary);
            summaryFile.write(json.data(), static_cast<std::streamsize>(json.size()));

            std::string csv = "step,t_my,iters,init_resid,final_resid\n";

            for (size_t i = 0u; i < result.PtItersPerStep.size(); ++i)
            {
                csv += std::format("{},{:.4f},{},{:.4e},{:.4e}\n", static_cast<size_t>(result.FirstStep) + i, result.StepTimeMy[i], result.PtItersPerStep[i],
                                   result.PtInitResidPerStep[i], result.PtFinalResidPerStep[i]);
            }

            std::ofstream stepsFile(options.OutDir / "solver_steps.csv", std::ios::binary);
            stepsFile.write(csv.data(), static_cast<std::streamsize>(csv.size()));
        }

        const ShelfStats finalShelf = result.CapturedShelf.empty() ? ShelfStats{} : result.CapturedShelf.back();

        std::cout << std::format(
            "[{}:o{}] cells={} dx={:.1f}km dt={:.3f}My steps={} frames={} Tmax={:.2f} Tmin={:.4f} "
            "meanT_land={:.1f}km film={:.2f}% cfl={:.3f} "
            "land={:.1f}% shelf={:.1f}% shelf_width={:.0f}km edotMax={:.4f} ledger={:.2e} pt_mean={:.1f} pt_max={} resid={:.2e} "
            "gpu_ms/step={:.3f} (prep={:.3f} pt={:.3f} vel={:.3f} tr={:.3f} mk={:.3f} tiles={} ovf={} lost={}) wall={:.2f}s pngs={}\n",
            scene.Name, mesh.Order, mesh.CellCount, mesh.DxKm, scene.Time.StepMy(), scene.Time.StepCount(), result.CapturedTimes.size(),
            result.FinalTMaxKm, result.FinalTMinKm, finalShelf.MeanLandThickKm, finalShelf.FilmFrac * 100.0,
            result.MaxCfl, result.FinalLandFrac * 100.0,
            finalShelf.ShelfFrac * 100.0, finalShelf.MeanShelfWidthKm, result.MaxEdot, ledgerRelErr,
            meanPtIters, maxPtIters, result.MaxRelResid, gpuMsPerStep,
            result.Timings.PrepMs / stepCountD, result.Timings.PtMs / stepCountD,
            result.Timings.VelMs / stepCountD, result.Timings.TransportMs / stepCountD,
            result.Timings.MarkerMs / stepCountD, result.MarkerActiveTilesFinal, result.MarkerOverflowCount,
            result.MarkerLostCount, result.WallSeconds, result.PngWritten);
        return true;
    }

    void DestroySimResources(ResourceContext& resources,
                             std::unique_ptr<loom::Graph>& graph,
                             SimResources& sim)
    {
        if (graph)
        {
            const rhi::GpuWait finalWait = graph->LastSubmit();

            if (finalWait.Semaphore.Get() != 0u)
            {
                const ConsumerTimelineValue pending{ graph->Timeline(), graph->PendingValue() };
                resources.Tick(std::span{ &pending, 1u });
                [[maybe_unused]] const bool waited = graph->WaitForFrameSlot(std::chrono::nanoseconds(k_TimeoutNs));
            }

            graph.reset();
        }

        for (const GraphicsResource handle : sim.MgImports)
        {
            WaitAndDestroy(resources, handle);
        }

        WaitAndDestroy(resources, sim.BicgScalarsReadback);
        WaitAndDestroy(resources, sim.DumpReadback);
        WaitAndDestroy(resources, sim.BicgScalars);

        SimBuffers& bufs = sim.Buffers;
        WaitAndDestroy(resources, bufs.FoldFieldReadback);
        WaitAndDestroy(resources, bufs.RockFamilyReadback);
        WaitAndDestroy(resources, bufs.MarkerAllocReadback);
        WaitAndDestroy(resources, bufs.TectHistoryReadback);
        WaitAndDestroy(resources, bufs.RockTimesReadback);
        WaitAndDestroy(resources, bufs.TectHistory);
        WaitAndDestroy(resources, bufs.RockTimes);
        WaitAndDestroy(resources, bufs.VolcHistoryReadback);
        WaitAndDestroy(resources, bufs.VolcHistory);
        WaitAndDestroy(resources, bufs.MarkerHistory);
        WaitAndDestroy(resources, bufs.FoldField);
        WaitAndDestroy(resources, bufs.RockFamily);
        WaitAndDestroy(resources, bufs.MarkerAllocator);
        WaitAndDestroy(resources, bufs.MarkerTileCount);
        WaitAndDestroy(resources, bufs.MarkerPageTable);
        WaitAndDestroy(resources, bufs.MarkerPool);
        WaitAndDestroy(resources, bufs.CellReadback);
        WaitAndDestroy(resources, bufs.Vel);
        WaitAndDestroy(resources, bufs.MantleSources);
        WaitAndDestroy(resources, bufs.Drive);
        WaitAndDestroy(resources, bufs.DriveB);
        WaitAndDestroy(resources, bufs.DriveA);
        WaitAndDestroy(resources, bufs.DynamicTopo);
        WaitAndDestroy(resources, bufs.FlexureOffset);
        WaitAndDestroy(resources, bufs.ArcBudgetReadback);
        WaitAndDestroy(resources, bufs.ArcBudget);
        WaitAndDestroy(resources, bufs.OceanElev);
        WaitAndDestroy(resources, bufs.OceanState);
        WaitAndDestroy(resources, bufs.Edot);
        WaitAndDestroy(resources, bufs.LipDeposit);
        WaitAndDestroy(resources, bufs.BasinFill);
        WaitAndDestroy(resources, bufs.SeaState);
        WaitAndDestroy(resources, bufs.BasinTarget);
        WaitAndDestroy(resources, bufs.RiverWear);
        WaitAndDestroy(resources, bufs.VolcanoLava);
        WaitAndDestroy(resources, bufs.WaveWear);
        WaitAndDestroy(resources, bufs.Arc);
        WaitAndDestroy(resources, bufs.TerraneSeed);
        WaitAndDestroy(resources, bufs.ConnectedOcean);
        WaitAndDestroy(resources, bufs.Lip);
        WaitAndDestroy(resources, bufs.Damage);
        WaitAndDestroy(resources, bufs.CrustHeat);
        WaitAndDestroy(resources, bufs.Mafic);
        WaitAndDestroy(resources, bufs.Trait);
        WaitAndDestroy(resources, bufs.Volc);
        WaitAndDestroy(resources, bufs.Thickness);
        WaitAndDestroy(resources, bufs.CellNbrW);
        WaitAndDestroy(resources, bufs.CellNbrs);
        WaitAndDestroy(resources, bufs.EdgeMidDist);
        WaitAndDestroy(resources, bufs.EdgeNormalLen);
        WaitAndDestroy(resources, bufs.EdgeCells);
        WaitAndDestroy(resources, bufs.CellEdges);
        WaitAndDestroy(resources, bufs.CellPos);
        WaitAndDestroy(resources, bufs.Params);
    }

namespace
{
    double MantleEnvelopeHost(const MantleSourceSpec& spec, double time_my) noexcept
    {
        const double uIn = std::clamp((time_my - spec.StartMy) / std::max(spec.RampInMy, 1e-6), 0.0, 1.0);
        const double uOut = std::clamp((spec.EndMy - time_my) / std::max(spec.RampOutMy, 1e-6), 0.0, 1.0);
        return (uIn * uIn * (3.0 - 2.0 * uIn)) * (uOut * uOut * (3.0 - 2.0 * uOut));
    }

    // Lobate flood-basalt ponding using geo::ClassifyDrainage + priority-flood reachability from the vent.
    // Lava flows downhill, fills depressions first, spills over saddles, and stops at mountain divides.
    void BuildLobateLipFootprint(const SphereMeshData& mesh,
                                 std::span<const float> thickness_km,
                                 const MantleSourceSpec& spec,
                                 double total_vol_km3,
                                 double crust_buoyancy,
                                 std::vector<float>& out_lip_km)
    {
        const size_t nCells = static_cast<size_t>(mesh.CellCount);
        out_lip_km.assign(nCells, 0.0f);

        if (total_vol_km3 <= 0.0 || nCells == 0u)
        {
            return;
        }

        std::vector<float> elevM(nCells, 0.0f);

        for (size_t i = 0u; i < nCells; ++i)
        {
            const double tVal = static_cast<double>(thickness_km[i]);
            const double elevKm = (tVal > k_EpsKm)
                ? (tVal - k_T0Km) * crust_buoyancy
                : k_OceanFloorKm;
            elevM[i] = static_cast<float>(elevKm * 1000.0);
        }

        const geo::DrainageField drainage = geo::ClassifyDrainage(mesh.Order, elevM, mesh.RadiusKm * 1000.0);
        const Double3 ventDir = NormalizedOrPole(spec.Start);
        const uint64_t ventCell = geo::HealpixNestedIndex(ventDir, mesh.Order);
        const double maxReachKm = 1.85 * spec.RadiusKm;
        constexpr double k_LavaSlopeMPerKm = 1.5;
        // Lobes: the lava's slope cost changes with direction around the vent (seeded by the vent), so flows on
        // flat crust run out as tongues instead of a disc
        const Double3 lobeRef = (std::abs(ventDir.z) < 0.9) ? Double3{ 0.0, 0.0, 1.0 } : Double3{ 1.0, 0.0, 0.0 };
        const Double3 lobeE1 = NormalizedOrPole(lobeRef.Cross(ventDir));
        const Double3 lobeE2 = ventDir.Cross(lobeE1);
        std::array<double, 3> lobePhase{};
        uint64_t lobeState = static_cast<uint64_t>(ventCell) * 0x9e3779b97f4a7c15ull + 0x6c6f6265ull;

        for (double& phase : lobePhase)
        {
            // splitmix64 step
            lobeState += 0x9e3779b97f4a7c15ull;
            uint64_t z = lobeState;
            z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ull;
            z = (z ^ (z >> 27u)) * 0x94d049bb133111ebull;
            z ^= z >> 31u;
            phase = 2.0 * std::numbers::pi * static_cast<double>(z >> 11u) * 0x1.0p-53;
        }

        const auto lobeFactor = [&](Double3 dir) -> double
        {
            const double theta = std::atan2(dir.Dot(lobeE2), dir.Dot(lobeE1));
            const double lobes = 0.45 * std::sin(2.0 * theta + lobePhase[0])
                + 0.30 * std::sin(3.0 * theta + lobePhase[1])
                + 0.20 * std::sin(5.0 * theta + lobePhase[2]);
            return std::exp(lobes);
        };

        // Priority-flood from the vent: reachElevM[i] is the lowest peak elevation along any path from vent to i.
        struct QueueNode
        {
            double ElevM;
            uint32_t Cell;

            bool operator>(const QueueNode& rhs) const noexcept
            {
                return ElevM > rhs.ElevM;
            }
        };

        struct Candidate
        {
            uint32_t Cell;
            double BarrierM;
            double BaseM;
        };

        std::vector<uint8_t> visited(nCells, 0u);
        std::priority_queue<QueueNode, std::vector<QueueNode>, std::greater<QueueNode>> pq;
        std::vector<Candidate> candidates;
        candidates.reserve(2048u);

        const double ventElevM = static_cast<double>(elevM[static_cast<size_t>(ventCell)]);
        visited[static_cast<size_t>(ventCell)] = 1u;
        pq.push(QueueNode{ .ElevM = ventElevM, .Cell = static_cast<uint32_t>(ventCell) });

        while (!pq.empty())
        {
            const QueueNode cur = pq.top();
            pq.pop();

            const double distKm = GeodesicKm(mesh.CellDirs[cur.Cell], ventDir, mesh.RadiusKm);
            const double slopeM = k_LavaSlopeMPerKm * distKm * lobeFactor(mesh.CellDirs[cur.Cell]);
            // Depressions (PondDepth_m > 0) share their spill rim once reached and pool from true elevM.
            const double cellElevM = static_cast<double>(elevM[cur.Cell]);
            const double pondM = static_cast<double>(drainage.PondDepth_m[cur.Cell]);
            const double barrierM = std::max(cur.ElevM, cellElevM + pondM) + slopeM;
            const double baseM = cellElevM + slopeM;
            candidates.push_back(Candidate{ .Cell = cur.Cell, .BarrierM = barrierM, .BaseM = baseM });

            const std::array<int64_t, 8> n8 = geo::HealpixNeighbors8(static_cast<uint64_t>(cur.Cell), mesh.Order);

            for (const int64_t nb64 : n8)
            {
                if (nb64 < 0)
                {
                    continue;
                }

                const uint32_t nb = static_cast<uint32_t>(nb64);

                if (visited[nb] != 0u)
                {
                    continue;
                }

                if (GeodesicKm(mesh.CellDirs[nb], ventDir, mesh.RadiusKm) * lobeFactor(mesh.CellDirs[nb]) > maxReachKm)
                {
                    continue;
                }

                visited[nb] = 1u;
                const double nbReachM = std::max(cur.ElevM, static_cast<double>(elevM[nb]));
                pq.push(QueueNode{ .ElevM = nbReachM, .Cell = nb });
            }
        }

        if (candidates.empty())
        {
            return;
        }

        double loM = std::numeric_limits<double>::max();
        double hiM = std::numeric_limits<double>::lowest();

        for (const Candidate& c : candidates)
        {
            loM = std::min(loM, c.BaseM);
            hiM = std::max(hiM, c.BarrierM);
        }

        hiM += 25000.0;

        const auto evalVolKm3 = [&](double level_m) -> double
        {
            double sumM = 0.0;

            for (const Candidate& c : candidates)
            {
                if (level_m > c.BarrierM)
                {
                    sumM += std::max(0.0, level_m - c.BaseM);
                }
            }

            return (sumM * 1.0e-3) * mesh.CellAreaKm2;
        };

        for (int32_t iter = 0; iter < 56; ++iter)
        {
            const double midM = 0.5 * (loM + hiM);

            if (evalVolKm3(midM) < total_vol_km3)
            {
                loM = midM;
            }
            else
            {
                hiM = midM;
            }
        }

        const double fillLevelM = 0.5 * (loM + hiM);

        for (const Candidate& c : candidates)
        {
            if (fillLevelM > c.BarrierM)
            {
                const double thickKm = std::max(0.0, fillLevelM - c.BaseM) * 1.0e-3;
                out_lip_km[c.Cell] = static_cast<float>(thickKm);
            }
        }
    }

    bool TickContinuumBicgGroup(void* user_data, loom::PassGroupKey group)
    {
        ContinuumBicgRunContext* ctx = static_cast<ContinuumBicgRunContext*>(user_data);
        return TickGroup(*ctx->Graph, *ctx->Resources, group, *ctx->GpuBook);
    }

    bool ReadContinuumBicgScalars(void* user_data, std::span<float> dst)
    {
        ContinuumBicgRunContext* ctx = static_cast<ContinuumBicgRunContext*>(user_data);
        return ReadbackFloats(*ctx->Resources,
                              *ctx->Graph,
                              ctx->Sim->BicgScalars,
                              ctx->Sim->BicgScalarsReadback,
                              dst);
    }

    bool OnContinuumBicgIteration(void* user_data, int32_t iteration, double rel_residual)
    {
        ContinuumBicgRunContext* ctx = static_cast<ContinuumBicgRunContext*>(user_data);
        (void)rel_residual;

        if (iteration == 0)
        {
            return DumpGraphBuffers(*ctx->Resources,
                                    *ctx->Graph,
                                    ctx->Sim->DumpBuffers,
                                    ctx->Sim->DumpReadback,
                                    ctx->Options->DumpGroupsDir / "after_init");
        }

        if (iteration <= k_DumpGroupIters)
        {
            return DumpGraphBuffers(*ctx->Resources,
                                    *ctx->Graph,
                                    ctx->Sim->DumpBuffers,
                                    ctx->Sim->DumpReadback,
                                    ctx->Options->DumpGroupsDir / std::format("after_iter{}", iteration));
        }

        return true;
    }
}
}
