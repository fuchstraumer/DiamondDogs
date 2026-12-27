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
    // Frames in flight of each program's graph. Two, so that the CPU records the next Tick while the GPU runs one.
    constexpr int32_t k_ProgramFrameSlots = 2;

    // A slot's producer: a node of the same program and one of its outputs. Node -1 is a slot with no edge.
    struct InputLink
    {
        int32_t Node{ -1 };
        int32_t Output{ -1 };
    };

    // One import row of a program: one output of one GPU node.
    struct ImportRow
    {
        loom::ResourceKey<loom::Image> Key;
        // the artifact that the row holds now; invalid before the first run
        cc::GpuArtifactId Holding;
        // the runs whose pass reads or writes the row and has not run yet
        int32_t Claims{ 0 };
    };

    struct ProgramNode
    {
        std::string KindName;
        bool IsGpu{ false };
        cc::GpuKindOps Ops;
        std::optional<loom::PassKey> Pass;
        int32_t PassIndex{ -1 };
        std::string ParamsName;
        // one per slot of the kind
        std::vector<InputLink> Inputs;
        // one per output of the kind
        std::vector<ImportRow> Rows;
        // the run in flight: its pass is triggered and has not run yet
        bool Busy{ false };
        std::vector<cc::GpuArtifactId> PendingOutputs;
        std::vector<InputLink> ClaimedInputs;
    };

    // An edge in a form that sorts, so that two files with the same edges in another order have one shape.
    using EdgeShape = std::tuple<uint32_t, std::string, uint32_t, std::string>;

    struct ArtifactEntry
    {
        cc::GpuArtifactFacts Facts;
        uint32_t Program{ 0 };
        int32_t Node{ -1 };
        int32_t Output{ -1 };
        // the core released it; its image is destroyed once the batch knows the image and no pass still needs it
        bool Released{ false };
        bool Destroyed{ false };
    };

    // An image that nobody needs, held until the last submit of its program's graph has finished.
    struct HeldImage
    {
        GraphicsResource Image;
        uint32_t Program{ 0 };
        uint64_t LastUse{ 0 };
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
        // the builder stays: it keeps the runtime key names, and it gives each run its typed ParamsKey again
        std::string GraphName;
        std::string LibraryName;
        std::unique_ptr<loom::GraphBuilder> Builder;
        std::unique_ptr<loom::Graph> Graph;
        std::vector<ProgramNode> Nodes;
        std::vector<EdgeShape> Edges;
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
        // index = id - 1
        std::vector<std::unique_ptr<GpuProgram>> Programs;
        std::unordered_map<RecipeId, NodeLocation, RecipeIdHasher> RecipeNodes;
        // index = id; index 0 is unused, because id 0 is invalid. Ids are not reused in v0
        std::vector<ArtifactEntry> Artifacts{ 1 };
        std::vector<Diagnostic> LateFailures;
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

        // Destroys the image of a released artifact, unless its pass has not run or a recorded pass still reads it.
        // FinishRun calls it again when those claims end.
        void DestroyIfUnneeded(GpuArtifactId artifact);
        // Destroys each held image whose last use has finished on the GPU. ResourceContext cannot be asked to wait for
        // it: it knows only k_MaxConsumerTimelines timelines, and a batch can have more programs than that.
        void DestroyFinishedImages();

        // The pass of the node ran (or failed for good): its artifacts get their final state, and its claims end.
        void FinishRun(GpuProgram& program, ProgramNode& node, bool ran);
        // Supplies the image of a Ready artifact to an unclaimed row again, as a reference, when the row holds
        // another artifact. A cached producer whose row a later run of it replaced uses this.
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

        // a released artifact whose pass never ran: the graph still knows its image, if the create finished
        for (ArtifactEntry& entry : state->Artifacts)
        {
            if (!entry.Released || entry.Destroyed)
            {
                continue;
            }

            GraphicsResource image = entry.Facts.Image;

            if (entry.Facts.State == GpuArtifactState::Recorded)
            {
                GpuProgram& program = state->ProgramOf(entry.Program);
                image = program.Graph->ImageOf(program.Nodes[entry.Node].Rows[entry.Output].Key);
            }

            leftOver.push_back(image);
        }

        // each graph waits for its last submit, so no image is in use after this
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

        // the nodes, the keys of each GPU node, and its imports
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

        // the edges into GPU nodes; Ingest has checked every name already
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

        // the passes: one dispatch per GPU node, over its first output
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

        // Compile's diagnostics view into its stage data, so a local sink copies them out before it returns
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
            // imports never alias, and a program declares nothing else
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
            const loom::TickResult result = program->Graph->Tick(delta_time);

            // the graph decided nothing: the plan is the one of an earlier Tick
            if (result.Status == loom::TickStatus::NoFrameSlot)
            {
                continue;
            }

            const loom::FramePlan& plan = program->Graph->LastPlan();
            const bool submitted = result.Status == loom::TickStatus::Submitted;

            for (ProgramNode& node : program->Nodes)
            {
                if (!node.Busy)
                {
                    continue;
                }

                const loom::SkipReason reason = plan.Decisions[node.PassIndex].Reason;
                const bool failedForGood = reason == loom::SkipReason::Failed || reason == loom::SkipReason::PipelineFailed;

                if (submitted && reason == loom::SkipReason::Ran)
                {
                    state->FinishRun(*program, node, true);
                }
                else if (failedForGood)
                {
                    const uint32_t nodeIndex = static_cast<uint32_t>(&node - program->Nodes.data());
                    state->LateFailures.push_back(MakeError(DiagnosticCode::GpuPassFailed, { nodeIndex },
                                                            std::format("the pass of {} (node {}) skipped for good: {}; "
                                                                        "Loom's sink has the cause", node.KindName,
                                                                        nodeIndex, ReasonText(reason))));
                    state->FinishRun(*program, node, false);
                }
            }
        }

        state->DestroyFinishedImages();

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
            // not PendingValue: a program that is not triggered again never signals that, and every destroy in the
            // context would wait for it
            values.push_back(ConsumerTimelineValue{ program->Graph->Timeline(), program->Graph->LastSubmit().Value });
        }
    }

    GpuArtifactFacts GpuBatch::FactsOf(GpuArtifactId artifact) const
    {
        assert(artifact.IsValid() && artifact.Value < state->Artifacts.size() && "not an artifact of this batch");
        assert(!state->Artifacts[artifact.Value].Released && "the artifact was released");

        return state->Artifacts[artifact.Value].Facts;
    }

    std::span<const Diagnostic> GpuBatch::LateFailures() const noexcept
    {
        return state->LateFailures;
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

        // one run per node at a time: the trigger of the last one has not run yet
        if (node.Busy)
        {
            result.Status = GpuRecordStatus::Blocked;

            return result;
        }

        // each input row must hold the artifact the run reads. a row that holds another one waits while it is
        // claimed, and takes the artifact's image again in the commit below when it is not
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

            if (row.Claims > 0)
            {
                result.Status = GpuRecordStatus::Blocked;

                return result;
            }
        }

        // an output row that a pass still reads or writes cannot take a new image yet
        for (const ImportRow& row : node.Rows)
        {
            if (row.Claims > 0)
            {
                result.Status = GpuRecordStatus::Blocked;

                return result;
            }
        }

        // commit: nothing below can refuse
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
            state->Artifacts.push_back(entry);

            // the image has no contents yet, so the graph starts it from UNDEFINED
            program.Graph->Supply(row.Key, state->Resources->CreateImage(FieldImageInfo(shape)), ImageUsageBits::Discard);
            row.Holding = id;
            ++row.Claims;
            node.PendingOutputs.push_back(id);
            result.Outputs.push_back(id);
        }

        for (const InputLink link : node.Inputs)
        {
            if (link.Node >= 0)
            {
                ++program.Nodes[link.Node].Rows[link.Output].Claims;
                node.ClaimedInputs.push_back(link);
            }
        }

        if (request.SetParams != nullptr)
        {
            request.SetParams(*program.Graph, *program.Builder, node.ParamsName, request.ShaderParams);
        }

        program.Graph->Trigger(*node.Pass);
        node.Busy = true;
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

    void GpuBatchState::DestroyIfUnneeded(GpuArtifactId artifact)
    {
        ArtifactEntry& entry = Artifacts[artifact.Value];

        // a Recorded artifact has no image to name yet
        if (!entry.Released || entry.Destroyed || entry.Facts.State == GpuArtifactState::Recorded)
        {
            return;
        }

        const ImportRow& row = ProgramOf(entry.Program).Nodes[entry.Node].Rows[entry.Output];

        if (row.Holding == artifact && row.Claims > 0)
        {
            return;
        }

        // no pass claims it, so no later submit of the program uses it
        const uint64_t lastUse = ProgramOf(entry.Program).Graph->LastSubmit().Value;
        HeldImages.push_back(HeldImage{ .Image = entry.Facts.Image, .Program = entry.Program, .LastUse = lastUse });
        entry.Destroyed = true;
    }

    void GpuBatchState::DestroyFinishedImages()
    {
        if (HeldImages.empty())
        {
            return;
        }

        // one counter read for each program, not for each image
        std::vector<uint64_t> finished(Programs.size(), 0);

        for (size_t index = 0; index < Programs.size(); ++index)
        {
            const VkSemaphore timeline = Programs[index]->Graph->Timeline().As<VkSemaphore>();

            // a lost device reads nothing, and the images then stay until the batch goes
            if (vkGetSemaphoreCounterValue(Device->Handle().As<VkDevice>(), timeline, &finished[index]) != VK_SUCCESS)
            {
                finished[index] = 0;
            }
        }

        const auto destroyFinished = [this, &finished](const HeldImage& held)
        {
            if (finished[held.Program - 1] < held.LastUse)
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

        // a Recorded artifact keeps its row claimed, so a row that holds another one here holds a Ready artifact
        const ArtifactEntry& entry = Artifacts[artifact.Value];
        assert(entry.Facts.State == GpuArtifactState::Ready && row.Claims == 0);

        // the batch keeps owning the image: the reference only gives the graph a new future for it. the last pass
        // that wrote it left it in GENERAL, and every submit that reads it waits for that pass's submit
        program.Graph->Supply(row.Key, Resources->ReferenceResource(entry.Facts.Image), ImageUsageBits::ComputeShaderUAV,
                               entry.Facts.Ready);
        row.Holding = artifact;
    }

    void GpuBatchState::FinishRun(GpuProgram& program, ProgramNode& node, bool ran)
    {
        const rhi::GpuWait submitted = program.Graph->LastSubmit();

        for (const GpuArtifactId id : node.PendingOutputs)
        {
            ArtifactEntry& entry = Artifacts[id.Value];
            ImportRow& row = node.Rows[entry.Output];

            // the claims kept every other supply off this row, so the graph's image is this artifact's
            entry.Facts.State = ran ? GpuArtifactState::Ready : GpuArtifactState::Failed;
            entry.Facts.Image = program.Graph->ImageOf(row.Key);

            if (ran)
            {
                entry.Facts.Ready = submitted;
            }

            --row.Claims;
            DestroyIfUnneeded(id);
        }

        for (const InputLink link : node.ClaimedInputs)
        {
            ImportRow& row = program.Nodes[link.Node].Rows[link.Output];
            --row.Claims;
            DestroyIfUnneeded(row.Holding);
        }

        node.PendingOutputs.clear();
        node.ClaimedInputs.clear();
        node.Busy = false;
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
        // storage for every field kind (the README's v0 conventions), and a transfer source for a viewer or a test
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
