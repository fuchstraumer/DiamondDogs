#include "CountScene.hpp"
#include "Declarations.hpp"
#include "GraphBuilder.hpp"
#include "LoomGraph.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PassStatements.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderLibrary.host.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace
{

using namespace loom_count;
namespace host = webgpu_loom_draw_test_shaders;
using ColorParams = host::LoomOverlay::OverlayPS::Params<host::CookProfile::Wgsl>;

constexpr loom::ResourceKey<loom::Buffer> k_Arguments{ "LoomCount.Arguments" };
constexpr loom::ResourceKey<loom::Buffer> k_IndexedArguments{ "LoomCount.IndexedArguments" };
constexpr loom::ResourceKey<loom::Buffer> k_Counts{ "LoomCount.Counts" };
constexpr loom::ResourceKey<loom::Buffer> k_Indices{ "LoomCount.Indices" };
constexpr loom::SequenceKey k_Passes{ "LoomCount.Passes" };
constexpr loom::PassKey k_Red{ "LoomCount.Red" };
constexpr loom::PassKey k_Green{ "LoomCount.Green" };

constexpr uint32_t k_ColumnVertices = 6u;

// The arguments of a draw, as WebGPU reads them
struct DrawArguments
{
    uint32_t VertexCount;
    uint32_t InstanceCount;
    uint32_t FirstVertex;
    uint32_t FirstInstance;
};

struct DrawIndexedArguments
{
    uint32_t IndexCount;
    uint32_t InstanceCount;
    uint32_t FirstIndex;
    int32_t VertexOffset;
    uint32_t FirstInstance;
};

// Past the start: a draw that reads offset 0 fills column 0 with red, or column 3 with green
constexpr std::array<DrawArguments, 4u> k_DrawData
{
    DrawArguments{ k_ColumnVertices, 1u, 0u * k_ColumnVertices, 0u },
    DrawArguments{ k_ColumnVertices, 1u, 1u * k_ColumnVertices, 0u },
    DrawArguments{ k_ColumnVertices, 1u, 2u * k_ColumnVertices, 0u },
    DrawArguments{ k_ColumnVertices, 1u, 3u * k_ColumnVertices, 0u },
};

constexpr std::array<DrawIndexedArguments, 4u> k_IndexedDrawData
{
    DrawIndexedArguments{ k_ColumnVertices, 1u, 0u, 18, 0u },
    DrawIndexedArguments{ k_ColumnVertices, 1u, 0u, 0, 0u },
    DrawIndexedArguments{ k_ColumnVertices, 1u, 0u, 12, 0u },
    DrawIndexedArguments{ k_ColumnVertices, 1u, 0u, 6, 0u },
};

constexpr std::array<uint32_t, 3u> k_CountData{ 1u, 2u, 5u };
constexpr std::array<uint16_t, k_ColumnVertices> k_IndexData{ 0u, 1u, 2u, 3u, 4u, 5u };

loom::BufferDeclaration HostBuffer(loom::ResourceKey<loom::Buffer> key, size_t bytes);

}

namespace loom_count
{

void BuildCountGraph(loom::GraphBuilder& graph)
{
    graph.Import(k_CountScreen);
    graph.Declare(HostBuffer(k_Arguments, sizeof(k_DrawData)));
    graph.Declare(HostBuffer(k_IndexedArguments, sizeof(k_IndexedDrawData)));
    graph.Declare(HostBuffer(k_Counts, sizeof(k_CountData)));
    graph.Declare(HostBuffer(k_Indices, sizeof(k_IndexData)));

    const auto red = [](loom::DrawBuilder& pass)
    {
        pass.Shaders("LoomOverlay", "ColumnVS", "OverlayPS");
        pass.StaticParams(ColorParams{ .color = { 1.0f, 0.0f, 0.0f, 1.0f } });
        pass.Color(0, k_CountScreen, loom::ColorLoad::Clear(0.0f, 0.0f, 0.0f, 1.0f), loom::AttachmentStore::Store,
                   loom::BlendMode::Opaque);
        pass.DrawIndirectCount(k_Arguments, sizeof(DrawArguments), k_Counts, 4, 3);
    };

    const auto green = [](loom::DrawBuilder& pass)
    {
        pass.Shaders("LoomOverlay", "ColumnVS", "OverlayPS");
        pass.StaticParams(ColorParams{ .color = { 0.0f, 1.0f, 0.0f, 0.0f } });
        pass.Color(0, k_CountScreen, loom::ColorLoad::Keep(), loom::AttachmentStore::Store, loom::BlendMode::Additive);
        pass.IndexBuffer(k_Indices, loom::IndexType::UInt16);
        pass.DrawIndirectCount(k_IndexedArguments, sizeof(DrawIndexedArguments), k_Counts, 8, 2);
    };

    const auto passes = [&red, &green](loom::SequenceBuilder& sequence)
    {
        sequence.AddDraw(k_Red, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, red);
        sequence.AddDraw(k_Green, loom::RunPolicy::EveryFrame, loom::QueueAffinity::Graphics, green);
    };

    graph.AddSequence(k_Passes, passes);
}

void WriteCountInputs(loom::Graph& graph)
{
    graph.Write(k_Arguments, std::as_bytes(std::span{ k_DrawData }));
    graph.Write(k_IndexedArguments, std::as_bytes(std::span{ k_IndexedDrawData }));
    graph.Write(k_Counts, std::as_bytes(std::span{ k_CountData }));
    graph.Write(k_Indices, std::as_bytes(std::span{ k_IndexData }));
}

std::optional<std::array<int32_t, 4u>> ExpectedCount(int32_t x, [[maybe_unused]] int32_t y, int32_t size) noexcept
{
    constexpr std::array<std::array<int32_t, 4u>, 4u> k_Columns
    {
        std::array<int32_t, 4u>{ 0, 255, 0, 255 },
        std::array<int32_t, 4u>{ 255, 0, 0, 255 },
        std::array<int32_t, 4u>{ 255, 255, 0, 255 },
        std::array<int32_t, 4u>{ 0, 0, 0, 255 },
    };

    return k_Columns[static_cast<size_t>(x * 4 / size)];
}

}

namespace
{

loom::BufferDeclaration HostBuffer(loom::ResourceKey<loom::Buffer> key, size_t bytes)
{
    return loom::BufferDeclaration
    {
        .Key = key,
        .Lifetime = loom::ResourceLifetime::Persistent,
        .Size = loom::SizeSource::Bytes(static_cast<int64_t>(bytes)),
        .Cpu = loom::CpuAccess::Upload,
        .HistoryDepth = 0,
        .NoHistoryAction = loom::OnNoHistory::Invalid,
    };
}

}
