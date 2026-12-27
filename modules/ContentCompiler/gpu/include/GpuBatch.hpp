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

    // The GPU half of the content compiler: one Loom graph (a program) per authored graph shape, the table of GPU
    // artifacts, and the claims on each program's import rows. It is the GpuSeam of an executor, both members. One
    // thread, the executor's. The module README, section "GPU kinds", explains it.
    class GpuBatch final : public GpuArtifactOwner
    {
    public:
        // The bundle that compile_inputs names, the context, the device and the sink must outlive the batch: a
        // structure edit compiles a new program later.
        GpuBatch(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                 loom::DiagnosticSink& loom_sink);
        // Destroys each program's graph; each waits for its last submit. Destroy the executor first, so that every
        // GPU artifact is released.
        ~GpuBatch();
        // the executor and each run hold the address
        GpuBatch(const GpuBatch&) = delete;
        GpuBatch& operator=(const GpuBatch&) = delete;
        GpuBatch(GpuBatch&&) = delete;
        GpuBatch& operator=(GpuBatch&&) = delete;

        // For RegisterGpuKind (GpuKind.hpp), before the first AddProgram.
        void AddKindOps(KindId kind, const GpuKindOps& ops);

        // Builds one Loom graph from the GPU nodes of the graph, then compiles and realizes it. Refused (each
        // diagnostic GpuProgramRefused) when Loom refuses it, or when a node that is not a GPU kind feeds a GPU node.
        // The registry must be frozen.
        [[nodiscard]] std::expected<GpuProgramId, std::vector<Diagnostic>> AddProgram(const AuthoredGraph& graph,
                                                                                      const KindRegistry& registry);
        // Maps each recipe of one ingest of the graph to its node in the program. Call it after each Ingest of the
        // graph, before a root wants its recipes. Returns GpuGraphShapeChanged when the graph's nodes or edges differ
        // from the program's; empty is success. A recipe that another Bind mapped takes the newest node.
        [[nodiscard]] std::vector<Diagnostic> Bind(GpuProgramId program, const AuthoredGraph& graph,
                                                   const IngestResult& ingest);

        // Ticks each program's graph once, then marks the artifacts of each pass that ran Ready and frees its claims.
        // Never blocks. Call it after the scheduler's Tick.
        void Tick(std::chrono::duration<double> delta_time);
        // True when every program's graph has its rows and pipelines (loom::Graph::Ready). Never blocks.
        [[nodiscard]] bool Ready();
        // Each program's timeline and the value of its last submit, for ResourceContext::Tick.
        void AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const;

        // The artifact must not be released yet.
        [[nodiscard]] GpuArtifactFacts FactsOf(GpuArtifactId artifact) const;
        // Passes that failed after their run recorded (the README: "a run records; it does not wait").
        [[nodiscard]] std::span<const Diagnostic> LateFailures() const noexcept;

        // For GpuRun only.
        [[nodiscard]] GpuRecordResult Record(const GpuRecordRequest& request);

        void ReleaseGpuArtifact(GpuArtifactId artifact) override;

    private:
        std::unique_ptr<GpuBatchState> state;
    };
}

#endif // !DIAMOND_DOGS_CC_GPU_BATCH_HPP
