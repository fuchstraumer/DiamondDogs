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

    // For tests and tools: what the batch remembers. Neither number may grow with the count of edits.
    struct GpuBatchCounts
    {
        size_t BoundRecipes{ 0 };
        size_t ArtifactSlots{ 0 };
        size_t Programs{ 0 };
    };

    // The programs of closed graph shapes that a batch keeps, so that an undo of a wire edit makes no program.
    inline constexpr size_t k_MaxClosedPrograms{ 8 };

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

        // The model of the card, and its driver.
        [[nodiscard]] const GpuIdentity& Identity() const noexcept;

        // Called by RegisterGpuKind() before the first AddProgram().
        void AddKindOps(KindId kind, const GpuKindOps& ops);

        // Call this after each Ingest() of an open graph, before a root wants its recipes. Finds the program of this graph
        // shape or makes one, and binds the recipes to it. Keep the hold while the graph is open, and replace it after the
        // roots have the recipes of the next edit. Tick() removes the programs that nobody holds, except the last few.
        // The hold is null for a graph with no GPU node.
        [[nodiscard]] std::expected<GpuProgramHold, std::vector<Diagnostic>> OpenGraph(const AuthoredGraph& graph,
                                                                                       const KindRegistry& registry,
                                                                                       const IngestResult& ingest);

        // For tests that need two programs of one shape. The program stays as long as the batch.
        // Compiles and realizes one Loom graph for the GPU nodes in graph. Requires a frozen registry and
        // rejects CPU nodes feeding GPU nodes.
        [[nodiscard]] std::expected<GpuProgramId, std::vector<Diagnostic>> AddProgram(const AuthoredGraph& graph,
                                                                                      const KindRegistry& registry);
        // Maps ingested recipes to nodes in program; returns GpuGraphShapeChanged on topology mismatch.
        // A recipe that several nodes or programs share runs in the node that was bound last. The others read its image.
        [[nodiscard]] std::vector<Diagnostic> Bind(GpuProgramId program, const AuthoredGraph& graph,
                                                   const IngestResult& ingest);

        // Non-blocking. Submits each program graph, and tells the executor which recorded runs the GPU has now, which
        // failed, and which it has finished. Call after scheduler.Tick().
        void Tick(std::chrono::duration<double> delta_time);
        [[nodiscard]] bool Ready();
        // Appends each program's timeline and last-submit value for ResourceContext::Tick().
        void AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const;

        [[nodiscard]] GpuArtifactFacts FactsOf(GpuArtifactId artifact) const;

        [[nodiscard]] GpuRecordResult Record(const GpuRecordRequest& request);
        [[nodiscard]] GpuBatchCounts Counts() const noexcept;

        void ReleaseGpuArtifact(GpuArtifactId artifact) override;
        void ForgetRecipe(RecipeId recipe) override;
        void ReportRunsTo(GpuRunListener* listener) override;
        // What the driver has left in the device-local heap, less an eighth of its budget. 0 before the first Tick of the
        // resource context.
        [[nodiscard]] uint64_t AvailableGpuBytes() const override;

    private:
        std::unique_ptr<GpuBatchState> state;
    };
}

#endif // !DIAMOND_DOGS_CC_GPU_BATCH_HPP
