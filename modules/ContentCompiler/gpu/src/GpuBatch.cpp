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
#include "containers/SmallVector.hpp"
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
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

namespace cc
{
    struct GpuProgram;
}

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
        // The program whose timeline Loom waits for before it reads the image. 0 when this program made the image.
        uint32_t SuppliedFrom{ 0 };
    };

    struct ClaimedInput
    {
        InputLink Row;
        cc::GpuArtifactId Artifact;
    };

    // What a recorded run holds until it ends.
    struct InFlightRun
    {
        cc::RecipeId Recipe;
        std::vector<cc::GpuArtifactId> Outputs;
        std::vector<ClaimedInput> ClaimedInputs;
    };

    // The three states of a GPU node. Each one contains only the data that is valid in it.
    struct NodeFree
    {
    };

    struct NodeWaitingForImages
    {
        InFlightRun Run;
        // Parallel to Run.Outputs.
        std::vector<rhi::ResourceFuture<GraphicsResource>> Images;
    };

    // Loom has the images and the trigger.
    struct NodeTriggered
    {
        InFlightRun Run;
    };

    using ProgramNodeState = std::variant<NodeFree, NodeWaitingForImages, NodeTriggered>;

    struct ProgramNode
    {
        std::string KindName;
        cc::GpuKindOps Ops;
        std::optional<loom::PassKey> Pass;
        int32_t PassIndex{ -1 };
        std::string ParamsName;
        std::vector<InputLink> Inputs;
        std::vector<ImportRow> Rows;
        // Recipe bound by the most recent Bind(). GpuBatchState::RecipeNodes decides which node executes it.
        cc::RecipeId Recipe;
        ProgramNodeState State;
    };

    // Moves the data of the node's state out, and leaves the node free. The node must be in state S.
    template<typename S>
    [[nodiscard]] S TakeState(ProgramNode& node)
    {
        assert(std::holds_alternative<S>(node.State) && "the node is in another state");

        S taken = std::move(*std::get_if<S>(&node.State));
        node.State = NodeFree{};

        return taken;
    }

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
        // Counts the artifacts that used this slot before.
        uint32_t Generation{ 0 };
    };

    struct ProgramUse
    {
        uint32_t Program{ 0 };
        uint64_t Value{ 0 };
    };

    // The last submit that a reader had made when a program was removed.
    struct ReaderUse
    {
        const loom::Graph* Reader{ nullptr };
        uint64_t Value{ 0 };
    };

    // Released image awaiting GPU completion of each last use.
    struct HeldImage
    {
        GraphicsResource Image;
        std::vector<ProgramUse> LastUses;
    };

    // A submitted run that the GPU may not have finished.
    struct SubmittedRun
    {
        cc::RecipeId Recipe;
        ProgramUse Work;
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

    struct GpuGraphShape
    {
        std::vector<uint32_t> AuthoredNodes;
        std::vector<std::string_view> KindNames;
        std::vector<EdgeShape> Edges;
        bool HasCpuToGpuEdge{ false };
    };

    [[nodiscard]] GpuGraphShape ExtractGpuShape(const cc::AuthoredGraph& graph,
                                                const std::unordered_set<std::string_view>& gpu_kind_names);
    [[nodiscard]] bool HasShapeOf(const cc::GpuProgram& program, const GpuGraphShape& shape);
    [[nodiscard]] cc::Diagnostic MakeError(cc::DiagnosticCode code, std::vector<uint32_t> nodes, std::string message);
    [[nodiscard]] int32_t IndexOfName(std::span<const cc::Slot> slots, std::string_view name);
    [[nodiscard]] int32_t IndexOfName(std::span<const cc::Output> outputs, std::string_view name);
    [[nodiscard]] ImageCreateInfo FieldImageInfo(cc::GpuImageShape shape);
    [[nodiscard]] cc::GpuIdentity ReadIdentity(const rhi::Device& device);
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
        // The nodes that are not free, in the order of their Record(), so a node comes after the nodes that it reads from.
        std::vector<int32_t> InFlight;
        // Loom failed to submit (e.g., device lost); passes in this program never run again.
        bool IsLost{ false };
        // True for programs created via OpenGraph() that are eligible for LRU eviction once Holds reaches 0.
        bool IsManaged{ false };
        int32_t Holds{ 0 };
        // GpuBatchState::Openings counter at the last OpenGraph() hit on this program.
        uint64_t LastOpened{ 0 };
        // Set when Record() queries a node since the last Tick(), indicating a blocked run may retry.
        bool WasAsked{ false };
        // Timeline value reached by the GPU as observed in the last ReadFinishedValues().
        uint64_t FinishedValue{ 0 };
    };

    // An evicted program whose timeline semaphore an in-flight reader submit may still reference.
    struct RetiringProgram
    {
        std::unique_ptr<GpuProgram> Program;
        foundation::SmallVector<ReaderUse, 4> Uses;
    };

    struct GpuBatchState
    {
        GpuBatchState(ResourceContext& resources, const rhi::Device& device, const loom::CompileInputs& compile_inputs,
                      loom::DiagnosticSink& loom_sink)
            : Resources{ &resources }, Device{ &device }, Identity{ ReadIdentity(device) },
              CompileInputs{ compile_inputs }, LoomSink{ &loom_sink }
        {
        }

        ResourceContext* Resources{ nullptr };
        const rhi::Device* Device{ nullptr };
        GpuIdentity Identity;
        loom::CompileInputs CompileInputs;
        loom::DiagnosticSink* LoomSink{ nullptr };
        std::unordered_map<uint32_t, GpuKindOps> KindOps;
        std::unordered_set<std::string_view> GpuKindNames;
        // In the order of their ids. An id is never used again.
        std::vector<std::unique_ptr<GpuProgram>> Programs;
        uint32_t LastProgramId{ 0 };
        uint64_t Openings{ 0 };
        std::unordered_map<RecipeId, NodeLocation, RecipeIdHasher> RecipeNodes;
        // Indexed by GpuArtifactId::Value; index 0 is unused.
        std::vector<ArtifactEntry> Artifacts{ 1 };
        std::vector<uint32_t> FreeArtifactSlots;
        GpuRunListener* Listener{ nullptr };
        std::vector<EndedRun> Ended;
        std::vector<SubmittedRun> Submitted;
        std::vector<HeldImage> HeldImages;
        std::vector<rhi::OperationFuture> PendingDestroys;
        std::vector<const loom::Graph*> Readers;
        std::vector<RetiringProgram> Retiring;

        // Null for a program that is gone.
        [[nodiscard]] GpuProgram* FindProgram(uint32_t id);
        [[nodiscard]] GpuProgram& ProgramOf(uint32_t id);

        // The reference is valid until the next AddArtifact().
        [[nodiscard]] ArtifactEntry& EntryOf(GpuArtifactId id)
        {
            assert(id.IsValid() && id.Value < Artifacts.size() && "not an artifact of this batch");
            assert(Artifacts[id.Value].Generation == id.Generation && "the artifact is gone");

            return Artifacts[id.Value];
        }

        [[nodiscard]] GpuArtifactId AddArtifact(ArtifactEntry entry);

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

        // The moves between the states of a node, after GpuBatch::Record. Each one takes the state that it ends.
        [[nodiscard]] NodeTriggered TriggerNode(GpuProgram& program, ProgramNode& node,
                                                NodeWaitingForImages waiting);
        void CompleteRun(GpuProgram& program, ProgramNode& node, NodeTriggered triggered);
        void FailRun(GpuProgram& program, ProgramNode& node, NodeWaitingForImages waiting,
                     std::string_view problem);
        void FailRun(GpuProgram& program, ProgramNode& node, NodeTriggered triggered,
                     std::string_view problem);

        // Gives back what the run held.
        void ReleaseRun(GpuProgram& program, ProgramNode& node, const InFlightRun& run, bool ran);
        void ReportFailure(const ProgramNode& node, const InFlightRun& run, std::string_view problem);
        [[nodiscard]] bool HasFailedInput(const InFlightRun& run);
        // Tells the listener. Call it when no loop of the batch is active, because the executor calls back.
        void ReportRuns();

        void DestroyIfUnneeded(GpuArtifactId artifact);
        // Polls the timelines directly, because ResourceContext caps registered timelines at k_MaxConsumerTimelines.
        void ReadFinishedValues();
        // A program goes only after the GPU has finished all its work, so work of a program that is gone is finished.
        [[nodiscard]] bool IsFinished(const ProgramUse& use);
        void DestroyFinishedImages();
        // Removes the programs of closed graph shapes, except the k_MaxClosedPrograms that were opened last.
        void RemoveClosedPrograms();
        // True when no run is recorded or blocked, and the GPU has finished every submit of the batch.
        [[nodiscard]] bool IsQuiet() const;
        // Cuts every tie of the batch to the timeline of the program, and retires it. The batch must be quiet.
        void RemoveProgram(uint32_t id);
        void DestroyRetiredPrograms();
        // Blocks until the GPU has finished the last submit of the graph.
        void WaitForGraph(const loom::Graph& graph) const;
        void WaitForPrograms();
        void SupplyAgain(GpuProgram& program, ImportRow& row, GpuArtifactId artifact);
    };

    uint64_t ByteSizeOf(GpuImageShape shape) noexcept
    {
        return static_cast<uint64_t>(shape.Width) * shape.Height * sizeof(float);
    }

    GpuProgramHold::GpuProgramHold(GpuBatch& batch, GpuProgramId id) noexcept :
        batch{ &batch },
        id{ id }
    {
        this->batch->holdProgram(this->id);
    }

    GpuProgramHold::~GpuProgramHold()
    {
        release();
    }

    GpuProgramHold::GpuProgramHold(const GpuProgramHold& other) noexcept :
        batch{ other.batch },
        id{ other.id }
    {
        if (batch != nullptr)
        {
            batch->holdProgram(id);
        }
    }

    GpuProgramHold& GpuProgramHold::operator=(const GpuProgramHold& other) noexcept
    {
        if (this != &other)
        {
            release();
            batch = other.batch;
            id = other.id;

            if (batch != nullptr)
            {
                batch->holdProgram(id);
            }
        }

        return *this;
    }

    GpuProgramHold::GpuProgramHold(GpuProgramHold&& other) noexcept :
        batch{ std::exchange(other.batch, nullptr) },
        id{ std::exchange(other.id, GpuProgramId{}) }
    {
    }

    GpuProgramHold& GpuProgramHold::operator=(GpuProgramHold&& other) noexcept
    {
        if (this != &other)
        {
            release();
            batch = std::exchange(other.batch, nullptr);
            id = std::exchange(other.id, GpuProgramId{});
        }

        return *this;
    }

    bool GpuProgramHold::IsValid() const noexcept
    {
        return batch != nullptr && id.Value != 0;
    }

    GpuProgramId GpuProgramHold::Id() const noexcept
    {
        return id;
    }

    void GpuProgramHold::release() noexcept
    {
        if (batch != nullptr)
        {
            batch->releaseProgram(id);
            batch = nullptr;
            id = GpuProgramId{};
        }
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
            if (entry.Released)
            {
                leftOver.push_back(entry.Facts.Image);
            }
        }

        for (const std::unique_ptr<GpuProgram>& program : state->Programs)
        {
            assert(program->Holds == 0 && "destroy all GpuProgramHold objects before GpuBatch");

            for (ProgramNode& node : program->Nodes)
            {
                const NodeWaitingForImages* const waiting = std::get_if<NodeWaitingForImages>(&node.State);

                if (waiting == nullptr)
                {
                    continue;
                }

                for (const rhi::ResourceFuture<GraphicsResource>& image : waiting->Images)
                {
                    if (state->Resources->Wait(image, rhi::k_WaitForever) != rhi::FutureState::Failed)
                    {
                        leftOver.push_back(image.Get());
                    }
                }

                node.State = NodeFree{};
            }
        }

        // A program or a reader can wait for the timeline of another program, so all of them end before the first one goes.
        state->WaitForPrograms();

        for (const loom::Graph* const reader : state->Readers)
        {
            state->WaitForGraph(*reader);
        }

        state->Retiring.clear();
        state->Programs.clear();

        for (const GraphicsResource image : leftOver)
        {
            state->DestroyImage(image);
        }
    }

    const GpuIdentity& GpuBatch::Identity() const noexcept
    {
        return state->Identity;
    }

    void GpuBatch::AddKindOps(KindId kind, const GpuKindOps& ops)
    {
        assert(state->Programs.empty() && "add every GPU kind before the first program");
        assert(!ops.KindName.empty() && "GpuKindOps requires a non-empty KindName");

        state->KindOps[kind.Value] = ops;
        state->GpuKindNames.insert(ops.KindName);
    }

    std::expected<GpuProgramId, std::vector<Diagnostic>> GpuBatch::AddProgram(const AuthoredGraph& graph,
                                                                              const KindRegistry& registry)
    {
        assert(registry.IsFrozen() && "freeze the registry before a program reads it");

        std::vector<Diagnostic> diagnostics;
        std::unique_ptr<GpuProgram> program = std::make_unique<GpuProgram>();
        program->Id = ++state->LastProgramId;
        program->GraphName = std::format("Cc{}.Program", program->Id);
        program->LibraryName = std::format("Cc{}.Shaders", program->Id);
        program->Builder = std::make_unique<loom::GraphBuilder>(program->GraphName, program->LibraryName);

        loom::GraphBuilder& builder = *program->Builder;
        std::vector<int32_t> gpuIndexOf(graph.Nodes.size(), -1);

        for (size_t index = 0; index < graph.Nodes.size(); ++index)
        {
            const std::optional<KindId> kind = registry.Find(graph.Nodes[index].KindName);
            const auto ops = kind.has_value() ? state->KindOps.find(kind->Value) : state->KindOps.end();

            if (ops == state->KindOps.end())
            {
                continue;
            }

            const int32_t gpuIndex = static_cast<int32_t>(program->Nodes.size());
            gpuIndexOf[index] = gpuIndex;

            const KindOps& kindOps = registry.Ops(*kind);
            ProgramNode node;
            node.KindName = graph.Nodes[index].KindName;
            node.Ops = ops->second;
            node.Inputs.resize(kindOps.Slots.size());
            node.ParamsName = std::format("Cc{}.Node{}Params", program->Id, gpuIndex);
            node.Pass = loom::PassKey::FromName(builder, std::format("Cc{}.Node{}", program->Id, gpuIndex));
            assert(node.Pass.has_value() && "pass name must follow Module.Name format");

            for (size_t output = 0; output < kindOps.Outputs.size(); ++output)
            {
                const std::string name = std::format("Cc{}.Node{}Out{}", program->Id, gpuIndex, output);
                const loom::ResourceKey<loom::Image> key = loom::ResourceKey<loom::Image>::FromName(builder, name);
                node.Rows.push_back(ImportRow{ .Key = key });
                builder.Import(loom::ImportDeclaration
                {
                    .Key = key,
                    .Expectation = loom::ImageExpectation::AnyExtent(lodestone::TextureFormat::R32Float, 1),
                });
            }

            program->Nodes.push_back(std::move(node));
        }

        if (program->Nodes.empty())
        {
            diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, {}, "the graph has no GPU node"));

            return std::unexpected(std::move(diagnostics));
        }

        for (const AuthoredEdge& edge : graph.Edges)
        {
            const int32_t toGpu = gpuIndexOf[edge.ToNode];

            if (toGpu < 0)
            {
                continue;
            }

            const int32_t fromGpu = gpuIndexOf[edge.FromNode];

            if (fromGpu < 0)
            {
                diagnostics.push_back(MakeError(DiagnosticCode::GpuProgramRefused, { edge.FromNode, edge.ToNode },
                                                std::format("{} (node {}) feeds GPU node {}, and is not a GPU kind; "
                                                            "a GPU node can only read GPU nodes in its program",
                                                            graph.Nodes[edge.FromNode].KindName, edge.FromNode,
                                                            edge.ToNode)));
                continue;
            }

            ProgramNode& consumer = program->Nodes[static_cast<size_t>(toGpu)];
            const ProgramNode& producer = program->Nodes[static_cast<size_t>(fromGpu)];
            const KindOps& consumerOps = registry.Ops(*registry.Find(consumer.KindName));
            const KindOps& producerOps = registry.Ops(*registry.Find(producer.KindName));
            const int32_t slot = IndexOfName(consumerOps.Slots, edge.ToSlot);
            const int32_t output = IndexOfName(producerOps.Outputs, edge.FromOutput);
            assert(slot >= 0 && output >= 0 && "Ingest refuses unknown slot or output names");

            consumer.Inputs[static_cast<size_t>(slot)] = InputLink{ .Node = fromGpu, .Output = output };
            program->Edges.emplace_back(static_cast<uint32_t>(fromGpu), edge.FromOutput,
                                        static_cast<uint32_t>(toGpu), edge.ToSlot);
        }

        std::ranges::sort(program->Edges);

        if (!diagnostics.empty())
        {
            return std::unexpected(std::move(diagnostics));
        }

        bool paramsDeclared = true;

        for (const ProgramNode& node : program->Nodes)
        {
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
            node.PassIndex = compiled->PassIndexOf(*node.Pass);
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

    std::expected<GpuProgramHold, std::vector<Diagnostic>> GpuBatch::OpenGraph(const AuthoredGraph& graph,
                                                                               const KindRegistry& registry,
                                                                               const IngestResult& ingest)
    {
        const GpuGraphShape shape = ExtractGpuShape(graph, state->GpuKindNames);

        if (shape.AuthoredNodes.empty())
        {
            return GpuProgramHold{};
        }

        const auto isUsable = [&shape](const std::unique_ptr<GpuProgram>& program)
        {
            return program->IsManaged && !program->IsLost && HasShapeOf(*program, shape);
        };
        const auto found = std::ranges::find_if(state->Programs, isUsable);
        GpuProgram* program = found != state->Programs.end() ? found->get() : nullptr;

        if (program == nullptr)
        {
            const std::expected<GpuProgramId, std::vector<Diagnostic>> added = AddProgram(graph, registry);

            if (!added.has_value())
            {
                return std::unexpected(added.error());
            }

            program = &state->ProgramOf(added->Value);
            program->IsManaged = true;
        }

        program->LastOpened = ++state->Openings;
        const GpuProgramId programId{ program->Id };
        std::vector<Diagnostic> refused = Bind(programId, graph, ingest);

        if (!refused.empty())
        {
            return std::unexpected(std::move(refused));
        }

        return GpuProgramHold{ *this, programId };
    }

    std::vector<Diagnostic> GpuBatch::Bind(GpuProgramId program_id, const AuthoredGraph& graph,
                                           const IngestResult& ingest)
    {
        GpuProgram& program = state->ProgramOf(program_id.Value);
        const GpuGraphShape shape = ExtractGpuShape(graph, state->GpuKindNames);

        if (!HasShapeOf(program, shape))
        {
            return { MakeError(DiagnosticCode::GpuGraphShapeChanged, {},
                               std::format("graph GPU topology differs from program {}; a structural edit "
                                           "requires a new program (AddProgram)", program.Id)) };
        }

        assert(ingest.NodeRecipes.size() == graph.Nodes.size() && "ingest must match the authored graph");

        for (size_t gpuIndex = 0; gpuIndex < program.Nodes.size(); ++gpuIndex)
        {
            const uint32_t authoredIndex = shape.AuthoredNodes[gpuIndex];
            program.Nodes[gpuIndex].Recipe = ingest.NodeRecipes[authoredIndex];
            state->RecipeNodes[ingest.NodeRecipes[authoredIndex]] =
                NodeLocation{ program.Id, static_cast<int32_t>(gpuIndex) };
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

        state->ReadFinishedValues();
        state->ReportRuns();
        state->DestroyFinishedImages();
        state->RemoveClosedPrograms();
        state->DestroyRetiredPrograms();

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
        const ArtifactEntry& entry = state->EntryOf(artifact);
        assert(!entry.Released && "the artifact was released");

        return entry.Facts;
    }

    void GpuBatch::AddReader(const loom::Graph& reader)
    {
        assert(!std::ranges::contains(state->Readers, &reader) && "add a reader once");

        state->Readers.push_back(&reader);
    }

    void GpuBatch::RemoveReader(const loom::Graph& reader)
    {
        state->WaitForGraph(reader);
        std::erase(state->Readers, &reader);

        for (RetiringProgram& retiring : state->Retiring)
        {
            const auto removed = std::ranges::remove_if(retiring.Uses, [&reader](const ReaderUse& use)
            {
                return use.Reader == &reader;
            });
            retiring.Uses.erase(removed.begin(), removed.end());
        }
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
        program.WasAsked = true;
        assert(request.Inputs.size() == node.Inputs.size() && request.Outputs.size() == node.Rows.size());

        if (program.IsLost)
        {
            result.Status = GpuRecordStatus::Failed;
            result.Message = "the GPU program could not submit its work, and does not run again";

            return result;
        }

        if (!std::holds_alternative<NodeFree>(node.State))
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

            const ArtifactEntry& entry = state->EntryOf(input);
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

        NodeWaitingForImages waiting;
        waiting.Run.Recipe = request.Recipe;

        for (size_t output = 0; output < node.Rows.size(); ++output)
        {
            ImportRow& row = node.Rows[output];
            const GpuImageShape shape = request.Outputs[output];

            ArtifactEntry entry;
            entry.Facts.State = GpuArtifactState::Recorded;
            entry.Facts.Shape = shape;
            entry.Program = program.Id;
            entry.Node = location->second.Node;
            entry.Output = static_cast<int32_t>(output);
            entry.Claims = 1;
            const GpuArtifactId id = state->AddArtifact(std::move(entry));

            waiting.Images.push_back(state->Resources->CreateImage(FieldImageInfo(shape)));
            row.Holding = id;
            row.SuppliedFrom = 0;
            ++row.Claims;
            waiting.Run.Outputs.push_back(id);
            result.Outputs.push_back(id);
        }

        for (size_t slot = 0; slot < node.Inputs.size(); ++slot)
        {
            const InputLink link = node.Inputs[slot];
            const GpuArtifactId input = request.Inputs[slot];

            if (link.Node >= 0 && input.IsValid())
            {
                ++program.Nodes[link.Node].Rows[link.Output].Claims;
                ++state->EntryOf(input).Claims;
                waiting.Run.ClaimedInputs.push_back(ClaimedInput{ .Row = link, .Artifact = input });
            }
        }

        if (request.SetParams != nullptr)
        {
            request.SetParams(*program.Graph, *program.Builder, node.ParamsName, request.ShaderParams);
        }

        node.State = std::move(waiting);
        program.InFlight.push_back(location->second.Node);
        result.Status = GpuRecordStatus::Recorded;

        return result;
    }

    void GpuBatch::ReleaseGpuArtifact(GpuArtifactId artifact)
    {
        ArtifactEntry& entry = state->EntryOf(artifact);
        assert(!entry.Released && "an artifact is released once");

        entry.Released = true;
        state->DestroyIfUnneeded(artifact);
    }

    void GpuBatch::ForgetRecipe(RecipeId recipe)
    {
        state->RecipeNodes.erase(recipe);
    }

    GpuBatchCounts GpuBatch::Counts() const noexcept
    {
        return GpuBatchCounts
        {
            .BoundRecipes = state->RecipeNodes.size(),
            .ArtifactSlots = state->Artifacts.size() - 1,
            .Programs = state->Programs.size(),
            .RetiringPrograms = state->Retiring.size(),
        };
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

    void GpuBatch::holdProgram(GpuProgramId id) noexcept
    {
        ++state->ProgramOf(id.Value).Holds;
    }

    void GpuBatch::releaseProgram(GpuProgramId id) noexcept
    {
        GpuProgram& program = state->ProgramOf(id.Value);
        assert(program.Holds > 0 && "program hold count underflow");

        --program.Holds;
    }

    GpuProgram* GpuBatchState::FindProgram(uint32_t id)
    {
        const auto idOf = [](const std::unique_ptr<GpuProgram>& program)
        {
            return program->Id;
        };
        const auto found = std::ranges::lower_bound(Programs, id, {}, idOf);

        return found != Programs.end() && (*found)->Id == id ? found->get() : nullptr;
    }

    GpuProgram& GpuBatchState::ProgramOf(uint32_t id)
    {
        GpuProgram* const program = FindProgram(id);
        assert(program != nullptr && "not a program of this batch");

        return *program;
    }

    GpuArtifactId GpuBatchState::AddArtifact(ArtifactEntry entry)
    {
        if (FreeArtifactSlots.empty())
        {
            FreeArtifactSlots.push_back(static_cast<uint32_t>(Artifacts.size()));
            Artifacts.emplace_back();
        }

        const uint32_t slot = FreeArtifactSlots.back();
        FreeArtifactSlots.pop_back();
        entry.Generation = Artifacts[slot].Generation;
        Artifacts[slot] = std::move(entry);

        return GpuArtifactId{ slot, Artifacts[slot].Generation };
    }

    void GpuBatchState::TriggerRecorded(GpuProgram& program)
    {
        // a copy, because FailRun() changes the list
        const std::vector<int32_t> inFlight = program.InFlight;

        for (const int32_t index : inFlight)
        {
            ProgramNode& node = program.Nodes[index];
            assert(!std::holds_alternative<NodeFree>(node.State) && "a free node is not in flight");
            // Dangles after TakeState().
            const NodeWaitingForImages* const waiting = std::get_if<NodeWaitingForImages>(&node.State);

            if (waiting == nullptr)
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
                const ArtifactEntry& entry = EntryOf(input.Artifact);

                return entry.Facts.State == GpuArtifactState::Recorded &&
                       !std::holds_alternative<NodeTriggered>(program.Nodes[entry.Node].State);
            };

            if (std::ranges::any_of(waiting->Images, isPending))
            {
                continue;
            }

            const bool imageFailed = std::ranges::any_of(waiting->Images, hasFailed);

            // The images that exist belong to their artifacts from here, also if the run fails.
            for (size_t output = 0; output < waiting->Images.size(); ++output)
            {
                if (!hasFailed(waiting->Images[output]))
                {
                    EntryOf(waiting->Run.Outputs[output]).Facts.Image = waiting->Images[output].Get();
                }
            }

            if (imageFailed)
            {
                FailRun(program, node, TakeState<NodeWaitingForImages>(node),
                        "the resource context could not create an image for it");
                continue;
            }

            if (HasFailedInput(waiting->Run))
            {
                FailRun(program, node, TakeState<NodeWaitingForImages>(node), "an input failed");
                continue;
            }

            if (std::ranges::any_of(waiting->Run.ClaimedInputs, isNotTriggered))
            {
                continue;
            }

            node.State = TriggerNode(program, node, TakeState<NodeWaitingForImages>(node));
        }
    }

    // Loom keeps a trigger until the pass has run. So a pass is triggered only when nothing of ours can fail,
    // or it could run later, on an image that is destroyed by then.
    NodeTriggered GpuBatchState::TriggerNode(GpuProgram& program, ProgramNode& node,
                                             NodeWaitingForImages waiting)
    {
        for (size_t output = 0; output < waiting.Images.size(); ++output)
        {
            const ArtifactEntry& entry = EntryOf(waiting.Run.Outputs[output]);
            // Newly created image has undefined contents.
            program.Graph->Supply(node.Rows[entry.Output].Key, std::move(waiting.Images[output]),
                                  ImageUsageBits::Discard);
        }

        program.Graph->Trigger(*node.Pass);

        return NodeTriggered{ .Run = std::move(waiting.Run) };
    }

    bool GpuBatchState::HasFailedInput(const InFlightRun& run)
    {
        const auto hasFailed = [this](const ClaimedInput& input)
        {
            return EntryOf(input.Artifact).Facts.State == GpuArtifactState::Failed;
        };

        return std::ranges::any_of(run.ClaimedInputs, hasFailed);
    }

    void GpuBatchState::EndRuns(GpuProgram& program, bool submitted)
    {
        constexpr std::string_view k_LostProblem
        {
            "the GPU program could not submit its work; Loom's sink has the cause"
        };
        const loom::FramePlan& plan = program.Graph->LastPlan();
        const std::vector<int32_t> inFlight = program.InFlight;

        for (const int32_t index : inFlight)
        {
            ProgramNode& node = program.Nodes[index];
            // Dangles after TakeState().
            const NodeTriggered* const triggered = std::get_if<NodeTriggered>(&node.State);

            if (triggered == nullptr)
            {
                if (program.IsLost)
                {
                    FailRun(program, node, TakeState<NodeWaitingForImages>(node), k_LostProblem);
                }

                continue;
            }

            const loom::SkipReason reason = plan.Decisions[node.PassIndex].Reason;

            if (program.IsLost)
            {
                FailRun(program, node, TakeState<NodeTriggered>(node), k_LostProblem);
            }
            else if (submitted && reason == loom::SkipReason::Ran)
            {
                CompleteRun(program, node, TakeState<NodeTriggered>(node));
            }
            else if (reason == loom::SkipReason::Failed || reason == loom::SkipReason::PipelineFailed)
            {
                FailRun(program, node, TakeState<NodeTriggered>(node), ReasonText(reason));
            }
            else if (HasFailedInput(triggered->Run))
            {
                FailRun(program, node, TakeState<NodeTriggered>(node), "an input failed");
            }
        }
    }

    void GpuBatchState::ReportRuns()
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

        const auto isUnfinished = [this](const SubmittedRun& run)
        {
            return !IsFinished(run.Work) && !ProgramOf(run.Work.Program).IsLost;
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
            WaitForGraph(*program->Graph);
        }
    }

    void GpuBatchState::WaitForGraph(const loom::Graph& graph) const
    {
        const rhi::GpuWait last = graph.LastSubmit();
        const VkSemaphore timeline = graph.Timeline().As<VkSemaphore>();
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

    void GpuBatchState::DestroyRetiredPrograms()
    {
        const auto isFinished = [this](const ReaderUse& use)
        {
            uint64_t reached = 0;
            const VkSemaphore timeline = use.Reader->Timeline().As<VkSemaphore>();

            return vkGetSemaphoreCounterValue(Device->Handle().As<VkDevice>(), timeline, &reached) == VK_SUCCESS &&
                   reached >= use.Value;
        };
        const auto hasNoUse = [&isFinished](const RetiringProgram& retiring)
        {
            return std::ranges::all_of(retiring.Uses, isFinished);
        };
        std::erase_if(Retiring, hasNoUse);
    }

    void GpuBatchState::DestroyIfUnneeded(GpuArtifactId artifact)
    {
        ArtifactEntry& entry = EntryOf(artifact);

        if (!entry.Released || entry.Facts.State == GpuArtifactState::Recorded)
        {
            return;
        }

        if (entry.Claims > 0)
        {
            return;
        }

        HeldImage held{ .Image = entry.Facts.Image, .LastUses = {} };

        for (const uint32_t id : entry.UsedBy)
        {
            if (const GpuProgram* const program = FindProgram(id))
            {
                held.LastUses.push_back(ProgramUse{ .Program = id, .Value = program->Graph->LastSubmit().Value });
            }
        }

        HeldImages.push_back(std::move(held));

        // A row of a program can still have the old id, and the new generation tells that it is another image.
        entry = ArtifactEntry{ .Generation = entry.Generation + 1 };
        FreeArtifactSlots.push_back(artifact.Value);
    }

    void GpuBatchState::ReadFinishedValues()
    {
        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            if (program->FinishedValue >= program->Graph->LastSubmit().Value)
            {
                continue;
            }

            const VkSemaphore timeline = program->Graph->Timeline().As<VkSemaphore>();
            uint64_t reached = 0;

            // On device lost, retain images and programs until batch destruction.
            if (vkGetSemaphoreCounterValue(Device->Handle().As<VkDevice>(), timeline, &reached) == VK_SUCCESS)
            {
                program->FinishedValue = reached;
            }
        }
    }

    bool GpuBatchState::IsFinished(const ProgramUse& use)
    {
        const GpuProgram* const program = FindProgram(use.Program);

        return program == nullptr || program->FinishedValue >= use.Value;
    }

    void GpuBatchState::RemoveClosedPrograms()
    {
        std::vector<const GpuProgram*> closed;

        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            if (program->IsManaged && program->Holds == 0)
            {
                closed.push_back(program.get());
            }
        }

        if (closed.size() > k_MaxClosedPrograms && IsQuiet())
        {
            std::ranges::sort(closed, {}, &GpuProgram::LastOpened);
            closed.resize(closed.size() - k_MaxClosedPrograms);

            for (const GpuProgram* const program : closed)
            {
                RemoveProgram(program->Id);
            }
        }

        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            program->WasAsked = false;
        }
    }

    bool GpuBatchState::IsQuiet() const
    {
        const auto isQuiet = [](const std::unique_ptr<GpuProgram>& program)
        {
            return program->InFlight.empty() && !program->WasAsked &&
                   program->FinishedValue >= program->Graph->LastSubmit().Value;
        };

        return std::ranges::all_of(Programs, isQuiet);
    }

    void GpuBatchState::RemoveProgram(uint32_t id)
    {
        const rhi::TimelineSemaphoreHandle timeline = ProgramOf(id).Graph->Timeline();

        for (ArtifactEntry& entry : Artifacts)
        {
            if (entry.Facts.Ready.Semaphore == timeline)
            {
                entry.Facts.Ready = rhi::GpuWait{};
            }
        }

        std::unordered_set<RecipeId, RecipeIdHasher> homeless;
        const auto takeOfProgram = [id, &homeless](const auto& recipe_node)
        {
            const bool isOfProgram = recipe_node.second.Program == id;

            if (isOfProgram)
            {
                homeless.insert(recipe_node.first);
            }

            return isOfProgram;
        };
        std::erase_if(RecipeNodes, takeOfProgram);

        const auto removed = std::ranges::find(Programs, id, &GpuProgram::Id);
        RetiringProgram retiring{ .Program = std::move(*removed), .Uses = {} };
        Programs.erase(removed);

        for (const loom::Graph* const reader : Readers)
        {
            retiring.Uses.push_back(ReaderUse{ .Reader = reader, .Value = reader->LastSubmit().Value });
        }

        Retiring.push_back(std::move(retiring));

        // Re-home shared recipes onto surviving programs: closed programs first as fallback, then open/permanent
        // programs so an active graph always owns its shared recipes over a closed LRU entry.
        const auto rehomeFrom = [this, &homeless](const GpuProgram& program)
        {
            for (size_t index = 0; index < program.Nodes.size(); ++index)
            {
                const ProgramNode& node = program.Nodes[index];

                if (homeless.contains(node.Recipe))
                {
                    RecipeNodes[node.Recipe] = NodeLocation{ program.Id, static_cast<int32_t>(index) };
                }
            }
        };

        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            // Loom may still hold a wait for the removed timeline on an unrun row; clearing Holding forces SupplyAgain.
            for (ProgramNode& node : program->Nodes)
            {
                for (ImportRow& row : node.Rows)
                {
                    if (row.SuppliedFrom == id)
                    {
                        row.Holding = GpuArtifactId{};
                        row.SuppliedFrom = 0;
                    }
                }
            }

            if (program->IsManaged && program->Holds == 0)
            {
                rehomeFrom(*program);
            }
        }

        for (const std::unique_ptr<GpuProgram>& program : Programs)
        {
            if (!program->IsManaged || program->Holds > 0)
            {
                rehomeFrom(*program);
            }
        }
    }

    void GpuBatchState::DestroyFinishedImages()
    {
        const auto destroyFinished = [this](const HeldImage& held)
        {
            const auto isInUse = [this](const ProgramUse& use)
            {
                return !IsFinished(use);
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

        const ArtifactEntry& entry = EntryOf(artifact);
        assert(entry.Facts.State == GpuArtifactState::Ready && row.Claims == 0);

        // Batch retains ownership; v0 field images always rest in GENERAL (ComputeShaderUAV) between submits.
        program.Graph->Supply(row.Key, Resources->ReferenceResource(entry.Facts.Image), ImageUsageBits::ComputeShaderUAV,
                               entry.Facts.Ready);
        row.Holding = artifact;
        row.SuppliedFrom = entry.Program;
    }

    void GpuBatchState::CompleteRun(GpuProgram& program, ProgramNode& node, NodeTriggered triggered)
    {
        const InFlightRun& run = triggered.Run;
        ReleaseRun(program, node, run, true);
        Submitted.push_back(SubmittedRun{ run.Recipe, ProgramUse{ program.Id, program.Graph->LastSubmit().Value } });
        Ended.push_back(EndedRun{ .Recipe = run.Recipe, .Submitted = true, .Problems = {} });
    }

    void GpuBatchState::FailRun(GpuProgram& program, ProgramNode& node, NodeWaitingForImages waiting,
                                std::string_view problem)
    {
        ReleaseRun(program, node, waiting.Run, false);
        ReportFailure(node, waiting.Run, problem);
    }

    void GpuBatchState::FailRun(GpuProgram& program, ProgramNode& node, NodeTriggered triggered,
                                std::string_view problem)
    {
        // Loom would keep the trigger. It would then skip every reader of this node's rows, and could run the
        // pass later on an image that is destroyed by then.
        program.Graph->CancelTrigger(*node.Pass);
        ReleaseRun(program, node, triggered.Run, false);
        ReportFailure(node, triggered.Run, problem);
    }

    void GpuBatchState::ReleaseRun(GpuProgram& program, ProgramNode& node, const InFlightRun& run, bool ran)
    {
        const rhi::GpuWait submitted = program.Graph->LastSubmit();
        const auto endUse = [this, &program, ran](GpuArtifactId id)
        {
            ArtifactEntry& entry = EntryOf(id);
            --entry.Claims;

            if (ran && std::ranges::find(entry.UsedBy, program.Id) == entry.UsedBy.end())
            {
                entry.UsedBy.push_back(program.Id);
            }

            DestroyIfUnneeded(id);
        };

        for (const GpuArtifactId id : run.Outputs)
        {
            ArtifactEntry& entry = EntryOf(id);
            entry.Facts.State = ran ? GpuArtifactState::Ready : GpuArtifactState::Failed;

            if (ran)
            {
                entry.Facts.Ready = submitted;
            }

            --node.Rows[entry.Output].Claims;
            endUse(id);
        }

        for (const ClaimedInput& input : run.ClaimedInputs)
        {
            --program.Nodes[input.Row.Node].Rows[input.Row.Output].Claims;
            endUse(input.Artifact);
        }

        const int32_t index = static_cast<int32_t>(&node - program.Nodes.data());
        std::erase(program.InFlight, index);
    }

    void GpuBatchState::ReportFailure(const ProgramNode& node, const InFlightRun& run, std::string_view problem)
    {
        EndedRun ended{ .Recipe = run.Recipe, .Submitted = false, .Problems = {} };
        ended.Problems.push_back(MakeError(DiagnosticCode::GpuPassFailed, {},
                                           std::format("{} failed on the GPU: {}", node.KindName, problem)));
        Ended.push_back(std::move(ended));
    }
}

namespace
{
    GpuGraphShape ExtractGpuShape(const cc::AuthoredGraph& graph,
                                  const std::unordered_set<std::string_view>& gpu_kind_names)
    {
        GpuGraphShape shape;
        std::vector<int32_t> gpuIndexOf(graph.Nodes.size(), -1);

        for (size_t index = 0; index < graph.Nodes.size(); ++index)
        {
            if (!gpu_kind_names.contains(graph.Nodes[index].KindName))
            {
                continue;
            }

            gpuIndexOf[index] = static_cast<int32_t>(shape.AuthoredNodes.size());
            shape.AuthoredNodes.push_back(static_cast<uint32_t>(index));
            shape.KindNames.push_back(graph.Nodes[index].KindName);
        }

        shape.Edges.reserve(graph.Edges.size());

        for (const cc::AuthoredEdge& edge : graph.Edges)
        {
            const int32_t toGpu = gpuIndexOf[edge.ToNode];

            if (toGpu < 0)
            {
                continue;
            }

            const int32_t fromGpu = gpuIndexOf[edge.FromNode];

            if (fromGpu < 0)
            {
                shape.HasCpuToGpuEdge = true;
                continue;
            }

            shape.Edges.emplace_back(static_cast<uint32_t>(fromGpu), edge.FromOutput,
                                     static_cast<uint32_t>(toGpu), edge.ToSlot);
        }

        std::ranges::sort(shape.Edges);

        return shape;
    }

    bool HasShapeOf(const cc::GpuProgram& program, const GpuGraphShape& shape)
    {
        if (shape.HasCpuToGpuEdge)
        {
            return false;
        }

        const auto hasKindOf = [](std::string_view kind_name, const ProgramNode& node)
        {
            return kind_name == node.KindName;
        };

        return std::ranges::equal(shape.Edges, program.Edges) &&
               std::ranges::equal(shape.KindNames, program.Nodes, hasKindOf);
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

    // The model and not the single card, because equal cards with equal drivers give equal results.
    cc::GpuIdentity ReadIdentity(const rhi::Device& device)
    {
        VkPhysicalDeviceDriverProperties driver{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
        VkPhysicalDeviceProperties2 properties{ .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver };
        vkGetPhysicalDeviceProperties2(device.GetPhysicalDevice().As<VkPhysicalDevice>(), &properties);
        const VkPhysicalDeviceProperties& card = properties.properties;

        return cc::GpuIdentity
        {
            .Card = std::format("{:04x}:{:04x}", card.vendorID, card.deviceID),
            .Driver = std::format("{}:{:08x}", static_cast<int32_t>(driver.driverID), card.driverVersion),
        };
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
