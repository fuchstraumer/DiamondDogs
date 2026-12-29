#pragma once
#ifndef DIAMOND_DOGS_CC_GPU_BATCH_HPP
#define DIAMOND_DOGS_CC_GPU_BATCH_HPP
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "ExecutorTypes.hpp"
#include "GpuKindTypes.hpp"
#include <chrono>
#include <cstddef>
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
    struct GpuIdentity;
    struct IngestResult;

    // Diagnostic counts for tests and profiling; none should grow unboundedly with edits.
    struct GpuBatchCounts
    {
        size_t BoundRecipes{ 0 };
        size_t ArtifactSlots{ 0 };
        size_t Programs{ 0 };
    };

    // Maximum closed graph-shape programs retained as an LRU cache so undo/redo avoids recompilation.
    inline constexpr size_t k_MaxClosedPrograms{ 8 };

    // Single-threaded Loom GPU backend for Executor; compiles one GpuProgram per GPU subgraph shape.
    class GpuBatch final : public GpuArtifactOwner
    {
    public:
        // resources, device, compile_inputs (and its shader bundle), and loom_sink must outlive this batch.
        GpuBatch(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                 loom::DiagnosticSink& loom_sink);
        // Destroy all GpuProgramHold instances and the Executor first so every GPU artifact is released before teardown.
        ~GpuBatch();
        // Executor, GpuProgramHold, and active GPU runs hold non-owning pointers to this batch.
        GpuBatch(const GpuBatch&) = delete;
        GpuBatch& operator=(const GpuBatch&) = delete;
        GpuBatch(GpuBatch&&) = delete;
        GpuBatch& operator=(GpuBatch&&) = delete;

        [[nodiscard]] const GpuIdentity& Identity() const noexcept;

        // Called by RegisterGpuKind() before the first AddProgram() or OpenGraph().
        void AddKindOps(KindId kind, const GpuKindOps& ops);

        // Call after each Ingest() of an open graph, before roots target its recipes. Reuses an existing program for
        // the graph's GPU subgraph shape or compiles a new one, then binds recipes to it. Retain the returned hold
        // while the graph is open; Tick() evicts unheld programs beyond k_MaxClosedPrograms. Returns an invalid hold
        // when the graph contains no GPU nodes.
        [[nodiscard]] std::expected<GpuProgramHold, std::vector<Diagnostic>> OpenGraph(const AuthoredGraph& graph,
                                                                                       const KindRegistry& registry,
                                                                                       const IngestResult& ingest);

        // Compiles and realizes a permanent Loom graph for the GPU nodes in graph (used directly by tests needing
        // distinct programs of identical shape). Requires a frozen registry and rejects CPU nodes feeding GPU nodes.
        [[nodiscard]] std::expected<GpuProgramId, std::vector<Diagnostic>> AddProgram(const AuthoredGraph& graph,
                                                                                      const KindRegistry& registry);
        // Maps ingested recipes to nodes in program; returns GpuGraphShapeChanged on GPU topology mismatch.
        // A recipe shared across nodes or programs executes in the node bound last; other readers consume its image.
        [[nodiscard]] std::vector<Diagnostic> Bind(GpuProgramId program, const AuthoredGraph& graph,
                                                   const IngestResult& ingest);

        // Non-blocking. Submits each program graph, reports submitted/failed/finished runs to the executor,
        // retires completed images, and evicts excess closed programs. Call after scheduler.Tick().
        void Tick(std::chrono::duration<double> delta_time);
        [[nodiscard]] bool Ready();
        // Appends each program's timeline and last-submit value. Note: ResourceContext caps registered consumer
        // timelines at k_MaxConsumerTimelines (4); GpuBatch retires its own images directly without relying on it.
        void AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const;

        [[nodiscard]] GpuArtifactFacts FactsOf(GpuArtifactId artifact) const;

        [[nodiscard]] GpuRecordResult Record(const GpuRecordRequest& request);
        [[nodiscard]] GpuBatchCounts Counts() const noexcept;

        void ReleaseGpuArtifact(GpuArtifactId artifact) override;
        void ForgetRecipe(RecipeId recipe) override;
        void ReportRunsTo(GpuRunListener* listener) override;
        // Available bytes in the largest device-local heap minus an eighth of its budget (0 before first ResourceContext::Tick).
        [[nodiscard]] uint64_t AvailableGpuBytes() const override;

    private:
        friend class GpuProgramHold;

        void holdProgram(GpuProgramId id) noexcept;
        void releaseProgram(GpuProgramId id) noexcept;

        std::unique_ptr<GpuBatchState> state;
    };
}

#endif // !DIAMOND_DOGS_CC_GPU_BATCH_HPP
