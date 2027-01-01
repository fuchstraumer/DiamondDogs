#pragma once
#ifndef DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_COMMON_HPP
#define DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_COMMON_HPP

#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceFlags.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include "Iteration.hpp"
#include "SphereConstants.hpp"
#include "SphereTypes.hpp"
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace continuum::sphere::detail
{
    inline constexpr loom::RunPolicy k_Trigger = loom::RunPolicy::OnTrigger;
    inline constexpr loom::QueueAffinity k_Queue = loom::QueueAffinity::Graphics;

    struct GraphBufferSizes
    {
        int64_t CellF1;
        int64_t CellF2;
        int64_t CellF4;
        int64_t CellU4;
        int64_t EdgeU2;
        int64_t EdgeF1;
        int64_t EdgeF4;
        int64_t Partial;
        int64_t MarkerPool;
        int64_t MarkerTileU1;
    };

    [[nodiscard]] inline GraphBufferSizes GetGraphBufferSizes(const GraphConfig& cfg)
    {
        const int64_t cellF1Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(float));
        const int64_t cellF2Bytes = cellF1Bytes * 2;
        const int64_t cellF4Bytes = cellF1Bytes * 4;
        const int64_t cellU4Bytes = static_cast<int64_t>(cfg.CellCount) * static_cast<int64_t>(sizeof(uint32_t)) * 4;
        const int64_t edgeU2Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(uint32_t)) * 2;
        const int64_t edgeF1Bytes = static_cast<int64_t>(cfg.EdgeCount) * static_cast<int64_t>(sizeof(float));
        const int64_t edgeF4Bytes = edgeF1Bytes * 4;
        const int64_t partialBytes = static_cast<int64_t>(cfg.PartialCount) * static_cast<int64_t>(sizeof(float));
        const int64_t markerPoolBytes = static_cast<int64_t>(cfg.MarkerPoolTiles)
            * static_cast<int64_t>(k_MarkerTileCapacity)
            * static_cast<int64_t>(k_MarkerRecordBytes);
        const int64_t markerTileU1Bytes = static_cast<int64_t>(cfg.MarkerTileCount) * static_cast<int64_t>(sizeof(uint32_t));

        return GraphBufferSizes
        {
            .CellF1 = cellF1Bytes,
            .CellF2 = cellF2Bytes,
            .CellF4 = cellF4Bytes,
            .CellU4 = cellU4Bytes,
            .EdgeU2 = edgeU2Bytes,
            .EdgeF1 = edgeF1Bytes,
            .EdgeF4 = edgeF4Bytes,
            .Partial = partialBytes,
            .MarkerPool = markerPoolBytes,
            .MarkerTileU1 = markerTileU1Bytes
        };
    }

    inline void DeclareSameSizedPersistentBuffers(loom::GraphBuilder& graph,
                                                  const std::span<const loom::ResourceKey<loom::Buffer>> keys,
                                                  int64_t byte_size)
    {
        for (const auto& key : keys)
        {
            graph.Import(loom::BufferImportDeclaration{ .Key = key, .ByteSize = byte_size });
        }
    }

    inline void DeclarePersistentBuffer(loom::GraphBuilder& graph,
                                        loom::ResourceKey<loom::Buffer> key,
                                        int64_t bytes,
                                        const GraphConfig& cfg)
    {
        graph.Declare(loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = cfg.PersistentCpuAccess,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    inline void DeclarePerFrameBuffer(loom::GraphBuilder& graph,
                                      loom::ResourceKey<loom::Buffer> key,
                                      int64_t bytes)
    {
        graph.Declare(loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    inline loom::PingPong<loom::Buffer> DeclarePerFramePingPong(loom::GraphBuilder& graph,
                                                                loom::ResourceKey<loom::Buffer> key,
                                                                int64_t bytes)
    {
        return graph.DeclarePingPong(loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Frame,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });
    }

    inline void AddSphereDispatch(loom::SequenceBuilder& seq,
                                  loom::PassKey passKey,
                                  std::string_view entry,
                                  std::span<const std::string_view> bindings,
                                  int32_t threads)
    {
        seq.AddDispatch(passKey, k_Trigger, k_Queue, [&](loom::DispatchBuilder& pass)
        {
            pass.Shader("ContinuumSphere", entry);
            pass.BindByName(bindings);
            pass.DispatchThreads(threads, 1, 1);
        });
    }

    inline void EmitPtCellGrad(loom::DispatchBuilder& pass,
                               int32_t cell_count,
                               std::optional<loom::ResourceKey<loom::Buffer>> vel_override = std::nullopt)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        pass.Shader("ContinuumSphere", "PtCellGradCS");
        pass.BindByName(sc::PtCellGradCS::Bindings);
        if (vel_override.has_value())
        {
            pass.Bind("VelIn", *vel_override);
        }
        pass.DispatchThreads(cell_count, 1, 1);
    }

    inline void EmitPtEdgeTraction(loom::DispatchBuilder& pass,
                                   int32_t edge_count,
                                   std::optional<loom::ResourceKey<loom::Buffer>> vel_override = std::nullopt)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        pass.Shader("ContinuumSphere", "PtEdgeTractionCS");
        pass.BindByName(sc::PtEdgeTractionCS::Bindings);
        if (vel_override.has_value())
        {
            pass.Bind("VelIn", *vel_override);
        }
        pass.DispatchThreads(edge_count, 1, 1);
    }

    inline void EmitCornerForce(loom::DispatchBuilder& pass, int32_t corner_count, loom::ResourceKey<loom::Buffer> vel)
    {
        namespace sc = planet_continuum_shaders::ContinuumSphere;
        pass.Shader("ContinuumSphere", "CornerForceCS");
        pass.BindByName(sc::CornerForceCS::Bindings);
        pass.Bind("VelIn", vel);
        pass.DispatchThreads(corner_count, 1, 1);
    }

    // Pass builders implemented in sibling TUs
    void BuildPrepPassGroup(const GraphConfig& cfg, loom::SequenceBuilder& seq);
    void BuildVelAndEdotPassGroup(const GraphConfig& cfg,
                                  loom::SequenceBuilder& seq,
                                  const loom::PingPong<loom::Buffer>& smooth_ring);
    void BuildTransportPassGroup(loom::GraphBuilder& graph,
                                 const GraphConfig& cfg,
                                 loom::SequenceBuilder& seq);
    void BuildMarkerPassGroups(const GraphConfig& cfg, loom::SequenceBuilder& seq);
    void BuildFlexurePassGroup(const GraphConfig& cfg,
                               loom::SequenceBuilder& seq,
                               const std::optional<loom::PingPong<loom::Buffer>>& flex_ring,
                               loom::ResourceKey<loom::Buffer> flex_initial);
    void BuildRenderSheetPassGroup(const GraphConfig& cfg, loom::SequenceBuilder& seq);
}

#endif // !DIAMOND_DOGS_PLANETGEN_SPHERE_GRAPH_COMMON_HPP
