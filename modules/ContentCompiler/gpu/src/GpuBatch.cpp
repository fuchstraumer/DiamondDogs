#include "GpuBatch.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Device.hpp"
#include "ContentDiagnostic.hpp"
#include "ContentTypes.hpp"
#include "Declarations.hpp"
#include "ExecutorTypes.hpp"
#include "FramePlan.hpp"
#include "GpuKind.hpp"
#include "GpuKindTypes.hpp"
#include "GraphBuilder.hpp"
#include "ImageDataFormats.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ResourceContext.hpp"
#include "ResourceFlags.hpp"
#include "ResourceFuture.hpp"
#include "ResourceTypes.hpp"
#include "RhiResourceFlags.hpp"
#include <vulkan/vulkan_core.h>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace
{
    constexpr int32_t k_ProgramFrameSlots = 2;
    constexpr uint64_t k_ReservedPartOfGpuBudget = 8;

    struct InputLink
    {
        int32_t Node{ -1 };
        int32_t Output{ -1 };
    };

    struct ImportRow
    {
        loom::ResourceKey<loom::Image> Key;
        cc::GpuArtifactId Holding;
        // Count of triggered, unsubmitted passes reading or writing this row.
        int32_t Claims{ 0 };
    };

    struct ClaimedInput
    {
        InputLink Row;
        cc::GpuArtifactId Artifact;
    };

    struct ProgramNode
    {
        std::string KindName;
        bool IsGpu{ false };
        cc::GpuKindOps Ops;
        std::optional<loom::PassKey> Pass;
        int32_t PassIndex{ -1 };
        std::string ParamsName;
        std::vector<InputLink> Inputs;
        std::vector<ImportRow> Rows;
        // From Record() until the GPU has the pass, or the pass failed.
        bool Busy{ false };
        // Its images exist and its pass is triggered.
        bool IsTriggered{ false };
        cc::RecipeId Recipe;
        std::vector<cc::GpuArtifactId> PendingOutputs;
        // Parallel to PendingOutputs until IsTriggered.
        std::vector<rhi::ResourceFuture<GraphicsResource>> PendingImages;
        std::vector<ClaimedInput> ClaimedInputs;
    };

    // Canonical edge tuple for order-independent topology comparison.
    using EdgeShape = std::tuple<uint32_t, std::string, uint32_t, std::string>;

    struct ArtifactEntry
    {
        cc::GpuArtifactFacts Facts;
        uint32_t Program{ 0 };
        int32_t Node{ -1 };
        int32_t Output{ -1 };
        // Count of unsubmitted passes that read or write the image, in every program.
        int32_t Claims{ 0 };
        // Every program that used the image.
        std::vector<uint32_t> UsedBy;
        bool Released{ false };
        bool Destroyed{ false };
    };

    struct GpuUse
    {
        uint32_t Program{ 0 };
        uint64_t Value{ 0 };
    };

    // Released image awaiting GPU completion of each last use.
    struct HeldImage
    {
        GraphicsResource Image;
        std::vector<GpuUse> LastUses;
    };

    // A submitted run that the GPU may not have finished.
    struct SubmittedRun
    {
        cc::RecipeId Recipe;
        GpuUse Work;
    };

    struct EndedRun
    {
        cc::RecipeId Recipe;
        bool Submitted{ false };
        std::vector<cc::Diagnostic> Problems;
    };

    struct NodeLocation
    {
        uint32_t Program{ 0 };
        int32_t Node{ -1 };
    };

    [[nodiscard]] std::vector<EdgeShape> SortedEdges(const cc::AuthoredGraph& graph);
    [[nodiscard]] cc::Diagnostic MakeError(cc::DiagnosticCode code, std::vector<uint32_t> nodes, std::string message);
    [[nodiscard]] int32_t IndexOfName(std::span<const cc::Slot> slots, std::string_view name);
    [[nodiscard]] int32_t IndexOfName(std::span<const cc::Output> outputs, std::string_view name);
    [[nodiscard]] ImageCreateInfo FieldImageInfo(cc::GpuImageShape shape);
    [[nodiscard]] std::string_view ReasonText(loom::SkipReason reason) noexcept;
}

namespace cc
{
    struct GpuProgram
    {
        uint32_t Id{ 0 };
        // Keep Builder alive so runtime key names remain resolvable for per-run ParamsKey lookups.
        // todo-ship: Maybe worth a Loom request row, to ask for a move-only bundle of string data
        // and other such data that needs to persist beyond the scope of the graph *builder* itself.
        std::string GraphName;
        std::string LibraryName;
        std::unique_ptr<loom::GraphBuilder> Builder;
        std::unique_ptr<loom::Graph> Graph;
        std::vector<ProgramNode> Nodes;
        std::vector<EdgeShape> Edges;
        // The Busy nodes in the order of their Record(), so a node comes after the nodes that it reads from.
        std::vector<int32_t> InFlight;
        // Loom could not submit. That is permanent (a lost device), and its passes must never run later.
        bool IsLost{ false };
    };

    struct GpuBatchState
    {
        GpuBatchState(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                      loom::DiagnosticSink& loom_sink)
            : Resources{ &resources }, Device{ &device }, CompileInputs{ compile_inputs }, LoomSink{ &loom_sink }
        {
        }

        ResourceContext* Resources{ nullptr };
        const rhi::Device* Device{ nullptr };
        loom::CompileInputs CompileInputs;
        loom::DiagnosticSink* LoomSink{ nullptr };
        std::unordered_map<uint32_t, GpuKindOps> KindOps;
        // Indexed by (program_id - 1).
        std::vector<std::unique_ptr<GpuProgram>> Programs;
        std::unordered_map<RecipeId, NodeLocation, RecipeIdHasher> RecipeNodes;
        // Indexed by GpuArtifactId; index 0 is unused (IDs are not reused in v0).
        std::vector<ArtifactEntry> Artifacts{ 1 };
        GpuRunListener* Listener{ nullptr };
        std::vector<EndedRun> Ended;
        std::vector<SubmittedRun> Submitted;
        std::vector<HeldImage> HeldImages;
        std::vector<rhi::OperationFuture> PendingDestroys;

        [[nodiscard]] GpuProgram& ProgramOf(uint32_t id)
        {
            assert(id >= 1 && id <= Programs.size() && "not a program of this batch");

            return *Programs[id - 1];
        }

        void DestroyImage(GraphicsResource image)
        {
            if (image)
            {
                PendingDestroys.push_back(Resources->DestroyResource(image));
            }
        }

        // Supplies and triggers each recorded node whose images exist and whose inputs are on their way.
        void TriggerRecorded(GpuProgram& program);
        // Handles the plan of the program's last Tick.
        void EndRuns(GpuProgram& program, bool submitted);
        void EndRun(GpuProgram& program, ProgramNode& node, bool ran, std::string_view problem);
        [[nodiscard]] bool HasFailedInput(const ProgramNode& node) const;
        // Tells the listener. Call it when no loop of the batch is active, because the executor calls back.
        void ReportRuns(std::span<const uint64_t> finished);

        void DestroyIfUnneeded(GpuArtifactId artifact);
        // The timeline value that each program has reached. Polls the timelines directly, because ResourceContext caps
        // registered timelines at k_MaxConsumerTimelines.
        [[nodiscard]] std::vector<uint64_t> FinishedValues();
        void DestroyFinishedImages(std::span<const uint64_t> finished);
        void WaitForPrograms();
        void SupplyAgain(GpuProgram& program, ImportRow& row, GpuArtifactId artifact);
    };

    uint64_t ByteSizeOf(GpuImageShape shape) noexcept
    {
        return static_cast<uint64_t>(shape.Width) * shape.Height * sizeof(float);
    }

    namespace detail
    {
        KindResult FailGpuRun(Context& context, std::string_view kind_name, std::string_view message)
        {
            context.Report(Diagnostic
            {
                .Level = Severity::Error,
                .Message = std::format("{}: {}", kind_name, message),
            });

            return KindResult{ .Status = KindStatus::Failed };
        }
    }

    GpuBatch::GpuBatch(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                       loom::DiagnosticSink& loom_sink)
        : state{ std::make_unique<GpuBatchState>(resources, device, compile_inputs, loom_sink) }
    {
    }

    GpuBatch::~GpuBatch()
    {
        std::vector<GraphicsResource> leftOver;

        for (const HeldImage& held : state->HeldImages)
        {
            leftOver.push_back(held.Image);
        }

        for (const ArtifactEntry& entry : state->Artifacts)
        {
            if (entry.Released && !entry.Destroyed)
            {
                leftOver.push_back(entry.Facts.Image);
            }
        }

        for (const std::unique_ptr<GpuProgram>& program : state->Programs)
        {
            for (ProgramNode& node : program->Nodes)
            {
                for (const rhi::ResourceFuture<GraphicsResource>& image : node.PendingImages)
                {
                    if (state->Resources->Wait(image, rhi::k_WaitForever) != rhi::FutureState::Failed)
                    {
                        leftOver.push_back(image.Get());
                    }
                }

                node.PendingImages.clear();
            }
        }

        // A program can wait for the timeline of another one, so every program ends before the first one goes.
        state->WaitForPrograms();
        state->Programs.clear();

        for (const GraphicsResource image : leftOver)
        {
            state->DestroyImage(image);
        }
    }

    void GpuBatch::AddKindOps(KindId kind, const GpuKindOps& ops)
    {
        assert(state->Programs.empty() && "add every GPU kind before the first program");

        state->KindOps[kind.Value] = ops;
    }

    std::expected<GpuProgramId, std::vector<Diagnostic>> GpuBatch::AddProgram(const AuthoredGraph& graph,
                                                                              const KindRegistry& registry)
    {
        assert(registry.IsFrozen() && "freeze the registry before a program reads it");

        std::vector<Diagnostic> diagnostics;
        std::unique_ptr<GpuProgram> program = std::make_unique<GpuProgram>();
        program->Id = static_cast<uint32_t>(state->Programs.size()) + 1u;
        program->GraphName = std::format("Cc{}.Program", program->Id);
        program->LibraryName = std::format("Cc{}.Shaders", program->Id);
        program->Builder = std::make_unique<loom::GraphBuilder>(program->GraphName, program->LibraryName);
        program->Nodes.resize(graph.Nodes.size());
        program->Edges = SortedEdges(graph);

        loom::GraphBuilder& builder = *program->Builder;
        int32_t gpuNodeCount = 0;

        for (size_t index = 0; index < graph.Nodes.size(); ++index)
        {
            ProgramNode& node = program->Nodes[index];
            node.KindName = graph.Nodes[index].KindName;

            const std::optional<KindId> kind = registry.Find(node.KindName);
            const auto ops = kind.has_value() ? state->KindOps.find(kind->Value) : state->KindOps.end();

            if (ops == state->KindOps.end())
            {
                continue;
            }

            const KindOps& kindOps = registry.Ops(*kind);
            node.IsGpu = true;
            node.Ops = ops->second;
            node.Inputs.resize(kindOps.Slots.size());
            node.ParamsName = std::format("Cc{}.Node{}Params", program->Id, index);
            node.Pass = loom::PassKey::FromName(builder, std::format("Cc{}.Node{}", program->Id, index));
            assert(node.Pass.has_value() && "the pass name is Module.Name");
            ++gpuNodeCount;

            for (size_t output = 0; output < kindOps.Outputs.size(); ++output)
            {
                const std::string name = std::format("Cc{}.Node{}Out{}", program->Id, index, output);
                const loom::ResourceKey<loom::Image> key = loom::ResourceKey<loom::Image>::FromName(builder, name);
                node.Rows.push_back(ImportRow{ .Key = key });
                builder.Import(loom::ImportDeclaration
                {
                    .Key = key,
                    .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1),
                });
            }
        }

        if (gpuNodeCount == 0)
        {
            diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, {}, "the graph has no GPU node"));

            return std::unexpected(std::move(diagnostics));
        }

        for (const AuthoredEdge& edge : graph.Edges)
        {
            ProgramNode& consumer = program->Nodes[edge.ToNode];

            if (!consumer.IsGpu)
            {
                continue;
            }

            const ProgramNode& producer = program->Nodes[edge.FromNode];

            if (!producer.IsGpu)
            {
                diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, { edge.FromNode, edge.ToNode },
                                                std::format("{} (node {}) feeds the GPU node {}, and it is not a GPU "
                                                            "kind; a GPU node reads GPU nodes of its program only",
                                                            producer.KindName, edge.FromNode, edge.ToNode)));
                continue;
            }

            const KindOps& consumerOps = registry.Ops(*registry.Find(consumer.KindName));
            const KindOps& producerOps = registry.Ops(*registry.Find(producer.KindName));
            const int32_t slot = IndexOfName(consumerOps.Slots, edge.ToSlot);
            const int32_t output = IndexOfName(producerOps.Outputs, edge.FromOutput);
            assert(slot >= 0 && output >= 0 && "Ingest refuses an unknown slot or output");

            consumer.Inputs[slot] = InputLink{ .Node = static_cast<int32_t>(edge.FromNode), .Output = output };
        }

        if (!diagnostics.empty())
        {
            return std::unexpected(std::move(diagnostics));
        }

        bool paramsDeclared = true;

        for (size_t index = 0; index < program->Nodes.size(); ++index)
        {
            const ProgramNode& node = program->Nodes[index];

            if (!node.IsGpu)
            {
                continue;
            }

            const auto declare = [&program, &builder, &node, &paramsDeclared](loom::DispatchBuilder& pass)
            {
                pass.Shader(node.Ops.ShaderModule, node.Ops.EntryPoint);

                for (size_t slot = 0; slot < node.Inputs.size(); ++slot)
                {
                    const InputLink link = node.Inputs[slot];

                    if (link.Node >= 0)
                    {
                        const ImportRow& source = program->Nodes[link.Node].Rows[link.Output];
                        pass.Bind(node.Ops.SlotBindings[slot], source.Key, loom::AccessModifier::ReadOnly);
                    }
                }

                for (size_t output = 0; output < node.Rows.size(); ++output)
                {
                    pass.Bind(node.Ops.OutputBindings[output], node.Rows[output].Key, loom::AccessModifier::WriteOnly);
                }

                if (node.Ops.DeclareParams != nullptr)
                {
                    paramsDeclared = node.Ops.DeclareParams(pass, builder, node.ParamsName) && paramsDeclared;
                }

                pass.DispatchThreadsOver(node.Rows.front().Key);
            };

            builder.AddDispatch(*node.Pass, loom::RunPolicy::OnTrigger, loom::QueueAffinity::Graphics, declare);
        }

        assert(paramsDeclared && "each params name is Module.Name");

        // Compile diagnostics view into stage-local buffers, so collect them before Compile returns.
        loom::CollectingSink compileSink;
        std::optional<loom::CompiledGraph> compiled = loom::Compile(builder, state->CompileInputs, compileSink);

        if (!compiled.has_value())
        {
            for (const loom::Diagnostic& diagnostic : compileSink.Diagnostics())
            {
                diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, {},
                                                std::format("Loom {}: {} (pass '{}', resource '{}', binding '{}')",
                                                            loom::ToString(diagnostic.Code),
                                                            loom::SummaryOf(diagnostic.Code), diagnostic.Pass.Name,
                                                            diagnostic.Resource.Name, diagnostic.Binding)));
            }

            return std::unexpected(std::move(diagnostics));
        }

        for (ProgramNode& node : program->Nodes)
        {
            if (node.IsGpu)
            {
                node.PassIndex = compiled->PassIndexOf(*node.Pass);
            }
        }

        const loom::RealizeInputs realizeInputs
        {
            .Resources = *state->Resources,
            .Device = *state->Device,
            .FrameSlots = k_ProgramFrameSlots,
            .Timestamps = loom::PassTimestamps::Off,
            // Program graphs declare only imported images, which never alias.
            .Aliasing = loom::MemoryAliasing::Off,
            .Sink = *state->LoomSink,
            .FrameTargets = {},
            .TargetSettleSeconds = 0.0,
        };

        loom::RealizeResult realized = loom::Graph::Realize(std::move(*compiled), realizeInputs);

        if (!realized.has_value())
        {
            diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, {},
                                            std::format("Loom Realize refused the program: {}",
                                                        loom::ToString(realized.error()))));

            return std::unexpected(std::move(diagnostics));
        }

        program->Graph = std::move(*realized);

        const GpuProgramId id{ program->Id };
        state->Programs.push_back(std::move(program));

        return id;
    }

    std::vector<Diagnostic> GpuBatch::Bind(GpuProgramId program_id, const AuthoredGraph& graph,
                                           const IngestResult& ingest)
    {
        GpuProgram& program = state->ProgramOf(program_id.Value);
        bool sameShape = graph.Nodes.size() == program.Nodes.size() && SortedEdges(graph) == program.Edges;

        for (size_t index = 0; sameShape && index < program.Nodes.size(); ++index)
        {
            sameShape = graph.Nodes[index].KindName == program.Nodes[index].KindName;
        }

        if (!sameShape)
        {
            return { MakeError(DiagnosticCode::GpuGraphShapeChanged, {},
                               std::format("the graph has other nodes or edges than program {}; a structure edit "
                                           "needs a new program (AddProgram)", program.Id)) };
        }

        assert(ingest.NodeRecipes.size() == program.Nodes.size() && "the ingest is of this graph");

        for (size_t index = 0; index < program.Nodes.size(); ++index)
        {
            if (program.Nodes[index].IsGpu)
            {
                state->RecipeNodes[ingest.NodeRecipes[index]] = NodeLocation{ program.Id, static_cast<int32_t>(index) };
            }
        }

        return {};
    }

    void GpuBatch::Tick(std::chrono::duration<double> delta_time)
    {
        for (const std::unique_ptr<GpuProgram>& program : state->Programs)
        {
            if (program->IsLost)
            {
                continue;
            }

            state->TriggerRecorded(*program);

            const loom::TickResult result = program->Graph->Tick(delta_time);

            // NoFrameSlot leaves LastPlan() pointing to the previous Tick's plan.
            if (result.Status == loom::TickStatus::NoFrameSlot)
            {
                continue;
            }

            program->IsLost = result.Status == loom::TickStatus::Failed;
            state->EndRuns(*program, result.Status == loom::TickStatus::Submitted);
        }

        const std::vector<uint64_t> finished = state->FinishedValues();
        state->ReportRuns(finished);
        state->DestroyFinishedImages(finished);

        const auto done = [](const rhi::OperationFuture& future)
        {
            return future.IsDone();
        };

        std::erase_if(state->PendingDestroys, done);
    }

    bool GpuBatch::Ready()
    {
        bool ready = true;

        for (const std::unique_ptr<GpuProgram>& program : state->Programs)
        {
            ready = program->Graph->Ready() && ready;
        }

        return ready;
    }

    void GpuBatch::AppendPendingValues(std::vector<ConsumerTimelineValue>& values) const
    {
        for (const std::unique_ptr<GpuProgram>& program : state->Programs)
        {
            // Use LastSubmit, not PendingValue: an idle program never signals PendingValue and would stall destroys.
            values.push_back(ConsumerTimelineValue{ program->Graph->Timeline(), program->Graph->LastSubmit().Value });
        }
    }

    GpuArtifactFacts GpuBatch::FactsOf(GpuArtifactId artifact) const
    {
        assert(artifact.IsValid() && artifact.Value < state->Artifacts.size() && "not an artifact of this batch");
        assert(!state->Artifacts[artifact.Value].Released && "the artifact was released");

        return state->Artifacts[artifact.Value].Facts;
    }

    GpuRecordResult GpuBatch::Record(const GpuRecordRequest& request)
    {
        GpuRecordResult result;
        const auto location = state->RecipeNodes.find(request.Recipe);

        if (location == state->RecipeNodes.end())
        {
            result.Status = GpuRecordStatus::Failed;
            result.Message = "the recipe has no node in a GPU program; Bind its ingest to a program before a root "
                             "wants it";

            return result;
        }

        GpuProgram& program = state->ProgramOf(location->second.Program);
        ProgramNode& node = program.Nodes[location->second.Node];
        assert(request.Inputs.size() == node.Inputs.size() && request.Outputs.size() == node.Rows.size());

        if (program.IsLost)
        {
            result.Status = GpuRecordStatus::Failed;
            result.Message = "the GPU program could not submit its work, and does not run again";

            return result;
        }

        if (node.Busy)
        {
            result.Status = GpuRecordStatus::Blocked;

            return result;
        }

        // Validate all input/output row claims before mutating any state below.
        for (size_t slot = 0; slot < node.Inputs.size(); ++slot)
        {
            const InputLink link = node.Inputs[slot];
            const GpuArtifactId input = request.Inputs[slot];

            if (link.Node < 0 || !input.IsValid())
            {
                continue;
            }

            const ArtifactEntry& entry = state->Artifacts[input.Value];
            const ImportRow& row = program.Nodes[link.Node].Rows[link.Output];

            if (entry.Facts.State == GpuArtifactState::Failed)
            {
                result.Status = GpuRecordStatus::Failed;
                result.Message = std::format("the input of {} failed on the GPU", node.Ops.SlotBindings[slot]);

                return result;
            }

            if (row.Holding == input)
            {
                continue;
            }

            // An equal node or another program makes the image. Loom orders passes by row, so it does not know of that
            // write, and this pass must be in a later submit.
            if (row.Claims > 0 || entry.Facts.State == GpuArtifactState::Recorded)
            {
                result.Status = GpuRecordStatus::Blocked;

                return result;
            }
        }

        for (const ImportRow& row : node.Rows)
        {
            if (row.Claims > 0)
            {
                result.Status = GpuRecordStatus::Blocked;

                return result;
            }
        }

        for (size_t slot = 0; slot < node.Inputs.size(); ++slot)
        {
            const InputLink link = node.Inputs[slot];
            const GpuArtifactId input = request.Inputs[slot];

            if (link.Node >= 0 && input.IsValid())
            {
                state->SupplyAgain(program, program.Nodes[link.Node].Rows[link.Output], input);
            }
        }

        for (size_t output = 0; output < node.Rows.size(); ++output)
        {
            ImportRow& row = node.Rows[output];
            const GpuImageShape shape = request.Outputs[output];
            const GpuArtifactId id{ static_cast<uint32_t>(state->Artifacts.size()) };

            ArtifactEntry entry;
            entry.Facts.State = GpuArtifactState::Recorded;
            entry.Facts.Shape = shape;
            entry.Program = program.Id;
            entry.Node = location->second.Node;
            entry.Output = static_cast<int32_t>(output);
            entry.Claims = 1;
            state->Artifacts.push_back(std::move(entry));

            node.PendingImages.push_back(state->Resources->CreateImage(FieldImageInfo(shape)));
            row.Holding = id;
            ++row.Claims;
            node.PendingOutputs.push_back(id);
            result.Outputs.push_back(id);
        }

        for (size_t slot = 0; slot < node.Inputs.size(); ++slot)
        {
            const InputLink link = node.Inputs[slot];
            const GpuArtifactId input = request.Inputs[slot];

            if (link.Node >= 0 && input.IsValid())
            {
                ++program.Nodes[link.Node].Rows[link.Output].Claims;
                ++state->Artifacts[input.Value].Claims;
                node.ClaimedInputs.push_back(ClaimedInput{ .Row = link, .Artifact = input });
            }
        }

        if (request.SetParams != nullptr)
        {
            request.SetParams(*program.Graph, *program.Builder, node.ParamsName, request.ShaderParams);
        }

        node.Busy = true;
        node.IsTriggered = false;
        node.Recipe = request.Recipe;
        program.InFlight.push_back(location->second.Node);
        result.Status = GpuRecordStatus::Recorded;

        return result;
    }

    void GpuBatch::ReleaseGpuArtifact(GpuArtifactId artifact)
    {
        assert(artifact.IsValid() && artifact.Value < state->Artifacts.size() && "not an artifact of this batch");

        ArtifactEntry& entry = state->Artifacts[artifact.Value];
        assert(!entry.Released && "an artifact is released once");

        entry.Released = true;
        state->DestroyIfUnneeded(artifact);
    }

    void GpuBatch::ReportRunsTo(GpuRunListener* listener)
    {
        assert((listener == nullptr || state->Listener == nullptr) && "a batch works for one executor");

        state->Listener = listener;
        state->Submitted.clear();
    }

    uint64_t GpuBatch::AvailableGpuBytes() const
    {
        const MemoryBudgetSnapshot budgets = state->Resources->MemoryBudgets();
        MemoryHeapBudget largest;

        for (const MemoryHeapBudget& heap : std::span{ budgets.Heaps }.first(static_cast<size_t>(budgets.HeapCount)))
        {
            if (heap.DeviceLocal && heap.BudgetBytes > largest.BudgetBytes)
            {
                largest = heap;
            }
        }

        const uint64_t reserved = largest.UsageBytes + largest.BudgetBytes / k_ReservedPartOfGpuBudget;

        return largest.BudgetBytes > reserved ? largest.BudgetBytes - reserved : 0;
    }

    void GpuBatchState::TriggerRecorded(GpuProgram& program)
    {
        // a copy, because EndRun() changes the list
        const std::vector<int32_t> inFlight = program.InFlight;

        for (const int32_t index : inFlight)
        {
            ProgramNode& node = program.Nodes[index];

            if (node.IsTriggered)
            {
                continue;
            }

            const auto isPending = [](const rhi::ResourceFuture<GraphicsResource>& image)
            {
                return image.State() == rhi::FutureState::Pending;
            };
            const auto hasFailed = [](const rhi::ResourceFuture<GraphicsResource>& image)
            {
                return image.State() == rhi::FutureState::Failed;
            };
            // Every claimed input of this program that is not Ready is made by a node before this one.
            const auto isNotTriggered = [this, &program](const ClaimedInput& input)
            {
                const ArtifactEntry& entry = Artifacts[input.Artifact.Value];

                return entry.Facts.State == GpuArtifactState::Recorded && !program.Nodes[entry.Node].IsTriggered;
            };

            if (std::ranges::any_of(node.PendingImages, isPending))
            {
                continue;
            }

            const bool imageFailed = std::ranges::any_of(node.PendingImages, hasFailed);

            // The images that exist belong to their artifacts from here, also if the run fails.
            for (size_t output = 0; output < node.PendingImages.size(); ++output)
            {
                if (!hasFailed(node.PendingImages[output]))
                {
                    Artifacts[node.PendingOutputs[output].Value].Facts.Image = node.PendingImages[output].Get();
                }
            }

            if (imageFailed)
            {
                EndRun(program, node, false, "the resource context could not create an image for it");
                continue;
            }

            if (HasFailedInput(node))
            {
                EndRun(program, node, false, "an input failed");
                continue;
            }

            if (std::ranges::any_of(node.ClaimedInputs, isNotTriggered))
            {
                continue;
            }

            // Loom keeps a trigger until the pass has run. So a pass is triggered only when nothing of ours can fail, or
            // it could run later, on an image that is destroyed by then.
            for (size_t output = 0; output < node.PendingImages.size(); ++output)
            {
                const ArtifactEntry& entry = Artifacts[node.PendingOutputs[output].Value];
                // Newly created image has undefined contents.
                program.Graph->Supply(node.Rows[entry.Output].Key, std::move(node.PendingImages[output]),
                                      ImageUsageBits::Discard);
            }

            node.PendingImages.clear();
            node.IsTriggered = true;
            program.Graph->Trigger(*node.Pass);
        }
    }

    bool GpuBatchState::HasFailedInput(const ProgramNode& node) const
    {
        const auto hasFailed = [this](const ClaimedInput& input)
        {
            return Artifacts[input.Artifact.Value].Facts.State == GpuArtifactState::Failed;
        };

        return std::ranges::any_of(node.ClaimedInputs, hasFailed);
    }

    void GpuBatchState::EndRuns(GpuProgram& program, bool submitted)
    {
        const loom::FramePlan& plan = program.Graph->LastPlan();
        const std::vector<int32_t> inFlight = program.InFlight;

        for (const int32_t index : inFlight)
        {
            ProgramNode& node = program.Nodes[index];

            if (program.IsLost)
            {
                EndRun(program, node, false, "the GPU program could not submit its work; Loom's sink has the cause");
                continue;
            }

            if (!node.IsTriggered)
            {
                continue;
            }

            const loom::SkipReason reason = plan.Decisions[node.PassIndex].Reason;

            if (submitted && reason == loom::SkipReason::Ran)
            {
                EndRun(program, node, true, {});
            }
            else if (reason == loom::SkipReason::Failed || reason == loom::SkipReason::PipelineFailed)
            {
                EndRun(program, node, false, ReasonText(reason));
            }
            else if (HasFailedInput(node))
            {
                EndRun(program, node, false, "an input failed");
            }
        }
    }

    void GpuBatchState::ReportRuns(std::span<const uint64_t> finished)
    {
        const std::vector<EndedRun> ended = std::exchange(Ended, {});

        // Null after the executor is gone.
        if (Listener == nullptr)
        {
            return;
        }

        for (const EndedRun& run : ended)
        {
            Listener->OnRecordedRunEnded(run.Recipe, run.Submitted, run.Problems);
        }

        const auto isFinished = [this, finished](const SubmittedRun& run)
        {
            return finished[run.Work.Program - 1] >= run.Work.Value || ProgramOf(run.Work.Program).IsLost;
        };
        const auto isUnfinished = [&isFinished](const SubmittedRun& run)
        {
            return !isFinished(run);
        };
        const auto done = std::ranges::stable_partition(Submitted, isUnfinished);
        const std::vector<SubmittedRun> finishedRuns(done.begin(), done.end());
        Submitted.erase(done.begin(), done.end());

        for (const SubmittedRun& run : finishedRuns)
        {
            Listener->OnGpuWorkFinished(run.Recipe);
        }
    }

    void GpuBatchState::WaitForPrograms()
    {
        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            const rhi::GpuWait last = program->Graph->LastSubmit();
            const VkSemaphore timeline = program->Graph->Timeline().As<VkSemaphore>();
            const VkSemaphoreWaitInfo wait
            {
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                .semaphoreCount = 1,
                .pSemaphores = &timeline,
                .pValues = &last.Value,
            };
            // a lost device ends the wait with an error, and then nothing runs
            [[maybe_unused]] const VkResult waited =
                vkWaitSemaphores(Device->Handle().As<VkDevice>(), &wait, std::numeric_limits<uint64_t>::max());
        }
    }

    void GpuBatchState::DestroyIfUnneeded(GpuArtifactId artifact)
    {
        ArtifactEntry& entry = Artifacts[artifact.Value];

        if (!entry.Released || entry.Destroyed || entry.Facts.State == GpuArtifactState::Recorded)
        {
            return;
        }

        if (entry.Claims > 0)
        {
            return;
        }

        HeldImage held{ .Image = entry.Facts.Image, .LastUses = {} };

        for (const uint32_t program : entry.UsedBy)
        {
            held.LastUses.push_back(GpuUse{ .Program = program, .Value = ProgramOf(program).Graph->LastSubmit().Value });
        }

        HeldImages.push_back(std::move(held));
        entry.Destroyed = true;
    }

    std::vector<uint64_t> GpuBatchState::FinishedValues()
    {
        std::vector<uint64_t> finished(Programs.size(), 0);

        if (HeldImages.empty() && Submitted.empty())
        {
            return finished;
        }

        for (size_t index = 0; index < Programs.size(); ++index)
        {
            const VkSemaphore timeline = Programs[index]->Graph->Timeline().As<VkSemaphore>();

            // On device lost, retain images until batch destruction.
            if (vkGetSemaphoreCounterValue(Device->Handle().As<VkDevice>(), timeline, &finished[index]) != VK_SUCCESS)
            {
                finished[index] = 0;
            }
        }

        return finished;
    }

    void GpuBatchState::DestroyFinishedImages(std::span<const uint64_t> finished)
    {
        const auto destroyFinished = [this, &finished](const HeldImage& held)
        {
            const auto isInUse = [&finished](const GpuUse& use)
            {
                return finished[use.Program - 1] < use.Value;
            };

            if (std::ranges::any_of(held.LastUses, isInUse))
            {
                return false;
            }

            DestroyImage(held.Image);

            return true;
        };

        std::erase_if(HeldImages, destroyFinished);
    }

    void GpuBatchState::SupplyAgain(GpuProgram& program, ImportRow& row, GpuArtifactId artifact)
    {
        if (row.Holding == artifact)
        {
            return;
        }

        const ArtifactEntry& entry = Artifacts[artifact.Value];
        assert(entry.Facts.State == GpuArtifactState::Ready && row.Claims == 0);

        // Batch retains ownership; v0 field images always rest in GENERAL (ComputeShaderUAV) between submits.
        program.Graph->Supply(row.Key, Resources->ReferenceResource(entry.Facts.Image), ImageUsageBits::ComputeShaderUAV,
                               entry.Facts.Ready);
        row.Holding = artifact;
    }

    void GpuBatchState::EndRun(GpuProgram& program, ProgramNode& node, bool ran, std::string_view problem)
    {
        const rhi::GpuWait submitted = program.Graph->LastSubmit();
        const auto endUse = [this, &program, ran](GpuArtifactId id)
        {
            ArtifactEntry& entry = Artifacts[id.Value];
            --entry.Claims;

            if (ran && std::ranges::find(entry.UsedBy, program.Id) == entry.UsedBy.end())
            {
                entry.UsedBy.push_back(program.Id);
            }

            DestroyIfUnneeded(id);
        };

        for (const GpuArtifactId id : node.PendingOutputs)
        {
            ArtifactEntry& entry = Artifacts[id.Value];
            entry.Facts.State = ran ? GpuArtifactState::Ready : GpuArtifactState::Failed;

            if (ran)
            {
                entry.Facts.Ready = submitted;
            }

            --node.Rows[entry.Output].Claims;
            endUse(id);
        }

        for (const ClaimedInput& input : node.ClaimedInputs)
        {
            --program.Nodes[input.Row.Node].Rows[input.Row.Output].Claims;
            endUse(input.Artifact);
        }

        EndedRun ended{ .Recipe = node.Recipe, .Submitted = ran, .Problems = {} };

        if (ran)
        {
            Submitted.push_back(SubmittedRun{ node.Recipe, GpuUse{ program.Id, submitted.Value } });
        }
        else
        {
            ended.Problems.push_back(MakeError(DiagnosticCode::GpuPassFailed, {},
                                               std::format("{} failed on the GPU: {}", node.KindName, problem)));
        }

        Ended.push_back(std::move(ended));

        // Loom would keep the trigger. It would then skip every reader of this node's rows, and could run the pass later on
        // an image that is destroyed by then.
        if (!ran && node.IsTriggered)
        {
            program.Graph->CancelTrigger(*node.Pass);
        }

        const int32_t index = static_cast<int32_t>(&node - program.Nodes.data());
        std::erase(program.InFlight, index);
        node.PendingOutputs.clear();
        node.PendingImages.clear();
        node.ClaimedInputs.clear();
        node.Busy = false;
        node.IsTriggered = false;
    }
}

namespace
{
    std::vector<EdgeShape> SortedEdges(const cc::AuthoredGraph& graph)
    {
        std::vector<EdgeShape> edges;
        edges.reserve(graph.Edges.size());

        for (const cc::AuthoredEdge& edge : graph.Edges)
        {
            edges.emplace_back(edge.FromNode, edge.FromOutput, edge.ToNode, edge.ToSlot);
        }

        std::ranges::sort(edges);

        return edges;
    }

    cc::Diagnostic MakeError(cc::DiagnosticCode code, std::vector<uint32_t> nodes, std::string message)
    {
        return cc::Diagnostic
        {
            .Level = cc::Severity::Error,
            .Code = code,
            .Nodes = std::move(nodes),
            .Message = std::move(message),
        };
    }

    int32_t IndexOfName(std::span<const cc::Slot> slots, std::string_view name)
    {
        for (size_t index = 0; index < slots.size(); ++index)
        {
            if (slots[index].Name == name)
            {
                return static_cast<int32_t>(index);
            }
        }

        return -1;
    }

    int32_t IndexOfName(std::span<const cc::Output> outputs, std::string_view name)
    {
        for (size_t index = 0; index < outputs.size(); ++index)
        {
            if (outputs[index].Name == name)
            {
                return static_cast<int32_t>(index);
            }
        }

        return -1;
    }

    ImageCreateInfo FieldImageInfo(cc::GpuImageShape shape)
    {
        ImageCreateInfo info{};
        info.Domain = ResourceDomain::GPUOnly;
        // Storage for compute field kinds; TransferSource for viewer/test readback.
        info.Usage = ImageUsageBits::ComputeShaderUAV | ImageUsageBits::TransferSource;
        info.Type = ImageType::Type2D;
        info.Format = ImageFormat{ ImageComponentFormats::R32, ImageDataType::Float };
        info.Width = shape.Width;
        info.Height = shape.Height;
        info.Depth = 1u;
        info.Name = "cc.GpuField";

        ImageViewCreateInfo view{};
        view.ViewType = ImageViewType::Type2D;
        view.Range = ImageRange{ ImageAspectFlags::Color, 0u, 1u, 0u, 1u };
        info.ViewInfo = view;

        return info;
    }

    std::string_view ReasonText(loom::SkipReason reason) noexcept
    {
        switch (reason)
        {
        case loom::SkipReason::Failed:
            return "a row failed (an image create failed, LM701 or LM702)";
        case loom::SkipReason::PipelineFailed:
            return "the pipeline failed (LM705)";
        default:
            return "another reason";
        }
    }
}
