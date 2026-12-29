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
    class Graph;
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
        // Evicted programs whose timeline semaphore a reader's in-flight submit can still reference.
        size_t RetiringPrograms{ 0 };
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
        // Appends each program's timeline and last-submit value. ResourceContext::Tick() reads only the first
        // k_MaxConsumerTimelines (4) values and silently drops the rest, so put application timelines first. GpuBatch retires its own images directly and does not rely on these values.
        void AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const;

        // Ready waits on the timeline of a program that a later Tick() can evict. A graph that passes Ready to Supply()
        // must be registered with AddReader().
        [[nodiscard]] GpuArtifactFacts FactsOf(GpuArtifactId artifact) const;

        // Registers an application graph that waits on GpuArtifactFacts::Ready. An evicted program keeps its timeline
        // semaphore alive until every submit the reader made before the eviction has completed. Pending supplies (the
        // pass has not run yet) are not covered: after each GpuBatch::Tick() and before the reader's next Tick(),
        // compare Ready with the supplied wait and re-supply if it changed. The reader must outlive the batch or be
        // removed.
        void AddReader(const loom::Graph& reader);
        // Blocks until the GPU has finished the work of the reader.
        void RemoveReader(const loom::Graph& reader);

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
