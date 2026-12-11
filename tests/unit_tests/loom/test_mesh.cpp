#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "Declarations.hpp"
#include "DeviceCapability.hpp"
#include "DeviceRequirements.hpp"
#include "GraphBuilder.hpp"
#include "GraphDeviceNeeds.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibraryTypes.hpp"
#include "compile/CompiledData.hpp"
#include "freeze_test_helpers.hpp"
#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <gtest/gtest.h>

// Mesh draws with no GPU: what MeshShaders and the DrawMeshTasks forms compile to (the stages and their entry points,
// the bound slots of the task stage, the indirect reads), the form rules (LM123), the task stage check (LM202), the
// 12-byte arguments (LM401), the group count limits (LM601), and the device needs.

using namespace freeze_tests;

namespace
{

    constexpr loom::ResourceKey<loom::Buffer> k_Positions{ "Mesh.Positions" };
    constexpr loom::ResourceKey<loom::Buffer> k_Visible{ "Mesh.Visible" };
    constexpr loom::ResourceKey<loom::Buffer> k_Arguments{ "Mesh.Arguments" };
    constexpr loom::ResourceKey<loom::Buffer> k_DrawCount{ "Mesh.DrawCount" };
    constexpr loom::ResourceKey<loom::Image> k_Color{ "Mesh.Color" };
    constexpr loom::PassKey k_Draw{ "Mesh.Draw" };

    // The only pass, so its index is 0
    constexpr int32_t k_DrawPass = 0;

    // The device limits of the tests: 64 groups per task axis, 128 per mesh axis
    constexpr uint32_t k_TaskGroups = 64u;
    constexpr uint32_t k_MeshGroups = 128u;

    const rhi::ShaderBundle& SpirvBundle()
    {
        static std::optional<rhi::ShaderBundle> bundle;

        if (!bundle.has_value())
        {
            rhi::ShaderBundleResult<rhi::ShaderBundle> opened = rhi::ShaderBundle::Open(LOOM_TEST_BUNDLE, "spirv");
            EXPECT_TRUE(opened.has_value()) << rhi::ToString(opened.error());
            bundle.emplace(std::move(*opened));
        }

        return *bundle;
    }

    bool SupportsEverything(void*, std::string_view)
    {
        return true;
    }

    loom::CompileInputs Inputs()
    {
        return loom::CompileInputs
        {
            .Bundle = SpirvBundle(),
            .Supports = &SupportsEverything,
            .SupportsUser = nullptr,
            .ShaderLimits = loom::ShaderDeviceLimits
            {
                .MaxWorkgroupMemoryBytes = 49152u,
                .MaxInvocationsPerWorkgroup = 1024u,
                .MaxWorkgroupSizeX = 1024u,
                .MaxWorkgroupSizeY = 1024u,
                .MaxWorkgroupSizeZ = 64u,
                .MaxPushConstantBytes = 256u,
            },
            .Limits = loom::LayoutLimits
            {
                .MaxComputeWorkGroupCountX = 65535u,
                .MaxComputeWorkGroupCountY = 65535u,
                .MaxComputeWorkGroupCountZ = 65535u,
                .MaxColorAttachments = 8u,
                .MaxBoundDescriptorSets = 4u,
                .MaxPerStageDescriptorSamplers = 16u,
                .MaxPerStageDescriptorUniformBuffers = 12u,
                .MaxPerStageDescriptorStorageBuffers = 8u,
                .MaxPerStageDescriptorSampledImages = 16u,
                .MaxPerStageDescriptorStorageImages = 4u,
                .MaxPerStageResources = 128u,
                .MaxUniformBufferRange = 16384u,
                .MaxStorageBufferRange = 134217728u,
                .MaxImageDimension1D = 4096u,
                .MaxImageDimension2D = 4096u,
                .MaxImageDimension3D = 256u,
                .MaxTaskWorkGroupCountX = k_TaskGroups,
                .MaxTaskWorkGroupCountY = k_TaskGroups,
                .MaxTaskWorkGroupCountZ = k_TaskGroups,
                .MaxTaskWorkGroupTotalCount = k_TaskGroups * k_TaskGroups,
                .MaxMeshWorkGroupCountX = k_MeshGroups,
                .MaxMeshWorkGroupCountY = k_MeshGroups,
                .MaxMeshWorkGroupCountZ = k_MeshGroups,
                .MaxMeshWorkGroupTotalCount = k_MeshGroups * k_MeshGroups,
            },
        };
    }

    loom::BufferDeclaration Bytes(loom::ResourceKey<loom::Buffer> key, int64_t bytes)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Size = loom::SizeSource::Bytes(bytes),
            .Cpu = loom::CpuAccess::Upload,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        };
    }

    // What the draw pass states besides its resources: the shaders and the form
    enum class MeshForm : uint8_t
    {
        Direct,
        Indirect,
        IndirectCount,
        // Shaders (a vertex stage) with DrawMeshTasks: LM123
        VertexShadersWithMeshForm,
        // MeshShaders with Draw: LM123
        MeshShadersWithVertexForm,
        // MeshShaders with a vertex buffer: LM123
        MeshShadersWithVertexBuffer,
    };

    struct MeshGraphOptions
    {
        MeshForm Form{ MeshForm::Direct };
        std::string_view TaskEntryPoint{ "MeshTaskAS" };
        int32_t Groups{ 4 };
        int64_t ArgumentBytes{ 12 };
        int32_t MaxDraws{ 1 };
    };

    void StateForm(loom::DrawBuilder& pass, const MeshGraphOptions& options)
    {
        switch (options.Form)
        {
        case MeshForm::Direct:
            pass.DrawMeshTasks(options.Groups, 1, 1);
            break;
        case MeshForm::Indirect:
            pass.DrawMeshTasksIndirect(k_Arguments, 0);
            break;
        case MeshForm::IndirectCount:
            pass.DrawMeshTasksIndirectCount(k_Arguments, 0, k_DrawCount, 0, options.MaxDraws);
            break;
        case MeshForm::VertexShadersWithMeshForm:
            pass.DrawMeshTasks(options.Groups, 1, 1);
            break;
        case MeshForm::MeshShadersWithVertexForm:
            pass.Draw(3, 1, 0, 0);
            break;
        case MeshForm::MeshShadersWithVertexBuffer:
            pass.VertexBuffer(0, k_Positions);
            pass.DrawMeshTasks(options.Groups, 1, 1);
            break;
        }
    }

    void BuildMeshGraph(loom::GraphBuilder& graph, const MeshGraphOptions& options)
    {
        graph.Declare(Bytes(k_Positions, 4096));
        graph.Declare(Bytes(k_Visible, 1024));
        graph.Declare(Bytes(k_Arguments, options.ArgumentBytes));
        graph.Declare(Bytes(k_DrawCount, 4));
        graph.Declare(loom::ImageDeclaration
        {
            .Key = k_Color,
            .Lifetime = loom::ResourceLifetime::Persistent,
            .Format = lodestone::TextureFormat::RGBA8Unorm,
            .Extent = loom::ExtentSource::Fixed(64, 64, 1),
            .Mips = loom::MipSource::One(),
            .Layers = loom::LayerSource::Fixed(1),
            .Cpu = loom::CpuAccess::None,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid,
        });

        const auto draw = [&options](loom::DrawBuilder& pass)
        {
            if (options.Form == MeshForm::VertexShadersWithMeshForm)
            {
                pass.Shaders("LoomLayoutTest", "LayoutVS", "ColorPS");
            }
            else
            {
                pass.MeshShaders("LoomMesh", options.TaskEntryPoint, "MeshMS", "MeshPS");
                pass.Bind("Positions", k_Positions);

                if (!options.TaskEntryPoint.empty())
                {
                    pass.Bind("Visible", k_Visible);
                }
            }

            pass.Color(0, k_Color, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 0.0f), loom::AttachmentStore::Store,
                       loom::BlendMode::Opaque);
            StateForm(pass, options);
        };

        graph.AddDraw(k_Draw, k_EveryFrame, k_Graphics, draw);
    }

    std::optional<loom::CompiledGraph> CompileMeshGraph(const MeshGraphOptions& options, loom::CollectingSink& sink)
    {
        loom::GraphBuilder graph{ "Mesh.Graph", "Mesh.Library" };
        BuildMeshGraph(graph, options);
        return loom::Compile(graph, Inputs(), sink);
    }

    bool Reported(const loom::CollectingSink& sink, loom::DiagnosticCode code)
    {
        const auto hasCode = [code](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Code == code;
        };

        return std::ranges::any_of(sink.Diagnostics(), hasCode);
    }

    // The first error, else the first diagnostic: the color target is never read, so every graph warns LM504
    std::string FirstDiagnostic(const loom::CollectingSink& sink)
    {
        const auto isError = [](const loom::Diagnostic& diagnostic)
        {
            return diagnostic.Severity == loom::DiagnosticSeverity::Error;
        };

        const auto error = std::ranges::find_if(sink.Diagnostics(), isError);

        if (error != sink.Diagnostics().end())
        {
            return std::format("{} (binding '{}', field '{}')", loom::ToString(error->Code), error->Binding,
                               error->Actual.FieldName);
        }

        if (sink.Diagnostics().empty())
        {
            return "no diagnostic";
        }

        return std::string{ loom::ToString(sink.Diagnostics().front().Code) };
    }

    const loom::PassUse* UseOf(const loom::CompiledData& data, int32_t pass, int32_t row)
    {
        const loom::CompiledPass& compiled = data.Passes[pass];

        for (int32_t useIndex = compiled.FirstUse; useIndex < compiled.FirstUse + compiled.UseCount; ++useIndex)
        {
            if (data.Uses[useIndex].Resource == row)
            {
                return &data.Uses[useIndex];
            }
        }

        return nullptr;
    }

    const loom::CompiledStage* StageOf(const loom::CompiledPipeline& pipeline, lodestone::ShaderStageKind stage)
    {
        const auto matches = [stage](const loom::CompiledStage& compiled)
        {
            return compiled.Stage == stage;
        };

        const auto found = std::ranges::find_if(pipeline.Stages, matches);
        return found == pipeline.Stages.end() ? nullptr : &*found;
    }

    bool NeedsCapability(const loom::GraphDeviceNeeds& needs, bootstrap::DeviceCapability capability)
    {
        const auto matches = [capability](const bootstrap::Need& need)
        {
            return need.Neutral == capability && need.Level == bootstrap::NeedLevel::Required;
        };

        return std::ranges::any_of(needs.Needs, matches);
    }

}

// Compile: the pipeline and the uses

// A task, a mesh and a fragment stage: one pipeline with three stages, each named by its own entry point. Slang's
// amplification stage is Vulkan's task stage.
TEST(Mesh, ATaskMeshFragmentDrawHasThreeStages)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileMeshGraph(MeshGraphOptions{}, sink);
    ASSERT_TRUE(compiled.has_value()) << FirstDiagnostic(sink);

    const loom::CompiledData& data = compiled->Data();
    ASSERT_EQ(data.Pipelines.size(), 1u);
    const loom::CompiledPipeline& pipeline = data.Pipelines.front();
    ASSERT_EQ(pipeline.Stages.size(), 3u);

    const loom::CompiledStage* mesh = StageOf(pipeline, lodestone::ShaderStageKind::Mesh);
    const loom::CompiledStage* fragment = StageOf(pipeline, lodestone::ShaderStageKind::Fragment);
    const loom::CompiledStage* task = StageOf(pipeline, lodestone::ShaderStageKind::Amplification);
    const loom::CompiledStage* taskByVulkanName = StageOf(pipeline, lodestone::ShaderStageKind::Task);
    ASSERT_NE(mesh, nullptr);
    ASSERT_NE(fragment, nullptr);
    ASSERT_TRUE(task != nullptr || taskByVulkanName != nullptr);

    EXPECT_EQ(mesh->EntryPoint, "MeshMS");
    EXPECT_EQ(fragment->EntryPoint, "MeshPS");
    EXPECT_EQ((task != nullptr ? task : taskByVulkanName)->EntryPoint, "MeshTaskAS");
    EXPECT_FALSE(mesh->ShaderCode.empty());
}

// With no task stage, the pipeline has the mesh and the fragment stage only
TEST(Mesh, AMeshOnlyDrawHasTwoStages)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileMeshGraph(MeshGraphOptions{ .TaskEntryPoint = "" }, sink);
    ASSERT_TRUE(compiled.has_value()) << FirstDiagnostic(sink);

    const loom::CompiledPipeline& pipeline = compiled->Data().Pipelines.front();
    ASSERT_EQ(pipeline.Stages.size(), 2u);
    EXPECT_NE(StageOf(pipeline, lodestone::ShaderStageKind::Mesh), nullptr);
    EXPECT_NE(StageOf(pipeline, lodestone::ShaderStageKind::Fragment), nullptr);
}

// The mesh stage reads Positions and the task stage reads Visible: each use's scope names its own stage, so the
// barriers wait for the right one
TEST(Mesh, EachStageReadsItsOwnBindings)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled = CompileMeshGraph(MeshGraphOptions{}, sink);
    ASSERT_TRUE(compiled.has_value()) << FirstDiagnostic(sink);

    const loom::CompiledData& data = compiled->Data();
    const loom::PassUse* positions = UseOf(data, k_DrawPass, compiled->ResourceIndexOf(k_Positions.ToRef()));
    const loom::PassUse* visible = UseOf(data, k_DrawPass, compiled->ResourceIndexOf(k_Visible.ToRef()));
    ASSERT_NE(positions, nullptr);
    ASSERT_NE(visible, nullptr);

    EXPECT_NE(positions->Scope.Stages & rhi::PipelineStage::MeshShader, rhi::PipelineStage::None);
    EXPECT_NE(visible->Scope.Stages & rhi::PipelineStage::TaskShader, rhi::PipelineStage::None);
    EXPECT_EQ(visible->Access, loom::ResourceAccess::Read);
}

// The indirect forms read their arguments, and the count form its count, as indirect commands
TEST(Mesh, IndirectFormsReadTheirArgumentsAndCount)
{
    loom::CollectingSink sink;
    const std::optional<loom::CompiledGraph> compiled =
        CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::IndirectCount, .ArgumentBytes = 36, .MaxDraws = 3 }, sink);
    ASSERT_TRUE(compiled.has_value()) << FirstDiagnostic(sink);

    const loom::CompiledData& data = compiled->Data();

    for (const loom::ResourceKey<loom::Buffer> key : { k_Arguments, k_DrawCount })
    {
        const loom::PassUse* use = UseOf(data, k_DrawPass, compiled->ResourceIndexOf(key.ToRef()));
        ASSERT_NE(use, nullptr);
        EXPECT_EQ(use->Access, loom::ResourceAccess::Read);
        EXPECT_EQ(use->Scope.Stages, rhi::PipelineStage::DrawIndirect);
        EXPECT_EQ(use->Scope.Accesses, rhi::Access::IndirectCommandRead);
    }
}

// Freeze: the form rules

TEST(Mesh, VertexShadersWithAMeshFormIsLM123)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::VertexShadersWithMeshForm }, sink).has_value());
    EXPECT_TRUE(Reported(sink, loom::DiagnosticCode::LM123)) << FirstDiagnostic(sink);
}

TEST(Mesh, MeshShadersWithAVertexFormIsLM123)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::MeshShadersWithVertexForm }, sink).has_value());
    EXPECT_TRUE(Reported(sink, loom::DiagnosticCode::LM123)) << FirstDiagnostic(sink);
}

TEST(Mesh, MeshShadersWithAVertexBufferIsLM123)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::MeshShadersWithVertexBuffer }, sink).has_value());
    EXPECT_TRUE(Reported(sink, loom::DiagnosticCode::LM123)) << FirstDiagnostic(sink);
}

TEST(Mesh, ANegativeGroupCountIsLM109)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Groups = -1 }, sink).has_value());
    EXPECT_TRUE(Reported(sink, loom::DiagnosticCode::LM109)) << FirstDiagnostic(sink);
}

// Resolve: a task entry point that is a mesh stage does not fit
TEST(Mesh, AMeshStageAsTheTaskStageIsLM202)
{
    loom::CollectingSink sink;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .TaskEntryPoint = "MeshMS" }, sink).has_value());
    EXPECT_TRUE(Reported(sink, loom::DiagnosticCode::LM202)) << FirstDiagnostic(sink);
}

// Size: 12 bytes per mesh draw

TEST(Mesh, IndirectArgumentsNeedTwelveBytes)
{
    loom::CollectingSink fits;
    EXPECT_TRUE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::Indirect, .ArgumentBytes = 12 }, fits).has_value())
        << FirstDiagnostic(fits);

    loom::CollectingSink tooSmall;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::Indirect, .ArgumentBytes = 11 }, tooSmall).has_value());
    EXPECT_TRUE(Reported(tooSmall, loom::DiagnosticCode::LM401)) << FirstDiagnostic(tooSmall);
}

// MaxDraws draws of 12 bytes each, packed tightly
TEST(Mesh, IndirectCountNeedsRoomForEveryDraw)
{
    loom::CollectingSink fits;
    EXPECT_TRUE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::IndirectCount, .ArgumentBytes = 36, .MaxDraws = 3 }, fits).has_value())
        << FirstDiagnostic(fits);

    loom::CollectingSink tooSmall;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Form = MeshForm::IndirectCount, .ArgumentBytes = 35, .MaxDraws = 3 }, tooSmall).has_value());
    EXPECT_TRUE(Reported(tooSmall, loom::DiagnosticCode::LM401)) << FirstDiagnostic(tooSmall);
}

// Layout: the group counts against the first stage's limits

TEST(Mesh, TaskGroupsPastTheTaskLimitAreLM601)
{
    loom::CollectingSink fits;
    EXPECT_TRUE(CompileMeshGraph(MeshGraphOptions{ .Groups = static_cast<int32_t>(k_TaskGroups) }, fits).has_value())
        << FirstDiagnostic(fits);

    loom::CollectingSink over;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .Groups = static_cast<int32_t>(k_TaskGroups) + 1 }, over).has_value());
    EXPECT_TRUE(Reported(over, loom::DiagnosticCode::LM601)) << FirstDiagnostic(over);
}

// With no task stage, the draw launches mesh groups, so the mesh limit applies: more than the task limit is fine
TEST(Mesh, WithNoTaskStageTheMeshLimitApplies)
{
    const int32_t pastTask = static_cast<int32_t>(k_TaskGroups) + 1;

    loom::CollectingSink fits;
    EXPECT_TRUE(CompileMeshGraph(MeshGraphOptions{ .TaskEntryPoint = "", .Groups = pastTask }, fits).has_value())
        << FirstDiagnostic(fits);

    loom::CollectingSink over;
    EXPECT_FALSE(CompileMeshGraph(MeshGraphOptions{ .TaskEntryPoint = "", .Groups = static_cast<int32_t>(k_MeshGroups) + 1 }, over).has_value());
    EXPECT_TRUE(Reported(over, loom::DiagnosticCode::LM601)) << FirstDiagnostic(over);
}

// The device needs: MeshShader for any mesh draw, and DrawIndirectCount too for the count form

TEST(Mesh, AMeshDrawRequiresMeshShader)
{
    loom::GraphBuilder graph{ "Mesh.Graph", "Mesh.Library" };
    BuildMeshGraph(graph, MeshGraphOptions{});
    const loom::GraphDeviceNeeds needs = loom::GatherDeviceNeeds(graph, "Mesh.ldmanifest");

    EXPECT_TRUE(NeedsCapability(needs, bootstrap::DeviceCapability::MeshShader));
    EXPECT_FALSE(NeedsCapability(needs, bootstrap::DeviceCapability::DrawIndirectCount));
}

TEST(Mesh, TheCountFormAlsoRequiresDrawIndirectCount)
{
    loom::GraphBuilder graph{ "Mesh.Graph", "Mesh.Library" };
    BuildMeshGraph(graph, MeshGraphOptions{ .Form = MeshForm::IndirectCount, .ArgumentBytes = 12 });
    const loom::GraphDeviceNeeds needs = loom::GatherDeviceNeeds(graph, "Mesh.ldmanifest");

    EXPECT_TRUE(NeedsCapability(needs, bootstrap::DeviceCapability::MeshShader));
    EXPECT_TRUE(NeedsCapability(needs, bootstrap::DeviceCapability::DrawIndirectCount));
}
