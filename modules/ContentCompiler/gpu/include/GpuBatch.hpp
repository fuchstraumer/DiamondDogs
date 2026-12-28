#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_BATCH_HPP
#define DIAMOND_DOGS_CC_GPU_BATCH_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "GpuKindTypes.hpp"
#include <chrono>
#include <expected>
#include <memory>
#include <span>
#include <vector>

class ResourceContext;
struct ConsumerTimelineValue;

namespace rhi
{
    class Device;
}

namespace loom
{
    class DiagnosticSink;
    struct CompileInputs;
}

namespace cc
{
    class KindRegistry;
    struct AuthoredGraph;
    struct GpuBatchState;
    struct IngestResult;

    // Single-threaded Loom GPU backend for Executor; compiles one GpuProgram per authored graph shape.
    class GpuBatch final : public GpuArtifactOwner
    {
    public:
        // resources, device, compile_inputs (and its shader bundle), and loom_sink must outlive the batch.
        GpuBatch(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                 loom::DiagnosticSink& loom_sink);
        // Destroy the Executor first so every GPU artifact is released before program graphs tear down.
        ~GpuBatch();
        // Executor and active GPU runs hold non-owning pointers to this batch.
        GpuBatch(const GpuBatch&) = delete;
        GpuBatch& operator=(const GpuBatch&) = delete;
        GpuBatch(GpuBatch&&) = delete;
        GpuBatch& operator=(GpuBatch&&) = delete;

        // Called by RegisterGpuKind() before the first AddProgram().
        void AddKindOps(KindId kind, const GpuKindOps& ops);

        // Compiles and realizes one Loom graph for the GPU nodes in graph. Requires a frozen registry and
        // rejects CPU nodes feeding GPU nodes.
        [[nodiscard]] std::expected<GpuProgramId, std::vector<Diagnostic>> AddProgram(const AuthoredGraph& graph,
                                                                                      const KindRegistry& registry);
        // Maps ingested recipes to nodes in program; returns GpuGraphShapeChanged on topology mismatch.
        // Note: rebinding a shared recipe overwrites its prior program/node mapping.
        [[nodiscard]] std::vector<Diagnostic> Bind(GpuProgramId program, const AuthoredGraph& graph,
                                                   const IngestResult& ingest);

        // Non-blocking. Submits each program graph, promotes executed outputs to Ready, and releases claims.
        // Call after scheduler.Tick().
        void Tick(std::chrono::duration<double> delta_time);
        [[nodiscard]] bool Ready();
        // Appends each program's timeline and last-submit value for ResourceContext::Tick().
        void AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const;

        [[nodiscard]] GpuArtifactFacts FactsOf(GpuArtifactId artifact) const;
        // Diagnostics for passes that failed permanently during Tick() after GpuRun() had already recorded them.
        [[nodiscard]] std::span<const Diagnostic> LateFailures() const noexcept;

        [[nodiscard]] GpuRecordResult Record(const GpuRecordRequest& request);

        void ReleaseGpuArtifact(GpuArtifactId artifact) override;

    private:
        std::unique_ptr<GpuBatchState> state;
    };
}

#endif // !DIAMOND_DOGS_CC_GPU_BATCH_HPP
