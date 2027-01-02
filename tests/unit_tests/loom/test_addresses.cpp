#include "AliasLayout.hpp"
#include "Compile.hpp"
#include "CompiledGraph.hpp"
#include "DecideRuns.hpp"
#include "Declarations.hpp"
#include "FramePlan.hpp"
#include "GraphBuilder.hpp"
#include "LoomDeviceLimits.hpp"
#include "LoomDiagnostic.hpp"
#include "LoomError.hpp"
#include "LoomKeys.hpp"
#include "PassBuilders.hpp"
#include "PlanBarriers.hpp"
#include "PlanQueues.hpp"
#include "SequenceBuilder.hpp"
#include "ShaderBundle.hpp"
#include "ShaderLibrary.host.hpp"
#include "ShaderLibraryTypes.hpp"
#include "alias/Packing.hpp"
#include "bind/BoundGraph.hpp"
#include "compile/CompiledData.hpp"
#include "freeze/FrozenGraph.hpp"
#include "freeze_test_helpers.hpp"
#include "order/OrderedGraph.hpp"
#include "profile_test_helpers.hpp"
#include "runtime/AddressSlices.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>

// Buffer device addresses with no GPU: the blocks that Bind finds, what it refuses (LM313 to LM315), and the proof that
// barriers come from the declared accesses. One graph compiles on spirv (bound buffers) and on spirv-modern-mutable
// (addresses), and every edge, use, barrier and queue segment must be equal.

using namespace freeze_tests;
using namespace profile_tests;

namespace
{

    namespace host = loom_test_shaders;
    namespace first = host::LoomAddresses::FirstCS;
    namespace hash = host::LoomAddresses::HashCS;
    namespace total = host::LoomAddresses::TotalCS;
    using FirstParams = first::Params<host::CookProfile::Spirv>;
    using HashParams = hash::Params<host::CookProfile::Spirv>;
    using TotalParams = total::Params<host::CookProfile::Spirv>;

    constexpr std::string_view k_Bound = k_BoundProfile;
    constexpr std::string_view k_Addresses = k_ModernProfile;
    constexpr uint32_t k_Count = 256u;
    constexpr int64_t k_Bytes = int64_t{ k_Count } * 4;
    constexpr int64_t k_Frames = 5;

    constexpr loom::ResourceKey<loom::Buffer> k_Uploaded{ "Addr.Uploaded" };
    constexpr loom::ResourceKey<loom::Buffer> k_ScratchA{ "Addr.ScratchA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ScratchB{ "Addr.ScratchB" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultA{ "Addr.ResultA" };
    constexpr loom::ResourceKey<loom::Buffer> k_ResultB{ "Addr.ResultB" };
    constexpr loom::ResourceKey<loom::Buffer> k_Total{ "Addr.Total" };
    // BindByName of HashCS with the prefix "Addr."
    constexpr loom::ResourceKey<loom::Buffer> k_HashSource{ "Addr.hash.Source" };
    constexpr loom::ResourceKey<loom::Buffer> k_HashTarget{ "Addr.hash.Target" };
    constexpr loom::SequenceKey k_Steps{ "Addr.Steps" };
    constexpr loom::PassKey k_FirstA{ "Addr.FirstA" };
    constexpr loom::PassKey k_HashA{ "Addr.HashA" };
    constexpr loom::PassKey k_FirstB{ "Addr.FirstB" };
    constexpr loom::PassKey k_HashB{ "Addr.HashB" };
    constexpr loom::PassKey k_Sum{ "Addr.Sum" };
    constexpr loom::PassKey k_Overwrite{ "Addr.Overwrite" };

    loom::BufferDeclaration BufferOf(loom::ResourceKey<loom::Buffer> key, loom::ResourceLifetime lifetime, loom::CpuAccess cpu);
    void BuildFirst(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> target, uint32_t seed);
    void BuildHash(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> source,
                   loom::ResourceKey<loom::Buffer> target, uint32_t seed);

    // A write then a read (ScratchA), a read then a write (ResultA), a history ring (Total), two Frame rows that share
    // memory (ScratchA and ScratchB), a host-written row (Uploaded), and Sum on `sum_queue`
    void BuildPlanGraph(loom::GraphBuilder& graph, loom::QueueAffinity sum_queue);

    // ScratchA and ScratchB share memory, so that the plans have a takeover
    loom::AliasLayout ScratchAliases(const loom::CompiledGraph& compiled);

    int32_t SlotCountOf(const loom::CompiledData& data, loom::BuiltInBinding built_in);
    int32_t PointerCountOf(const loom::CompiledData& data);

    // The buffer object behind an address: its copy, and its frame slot when each slot has its own object or the object
    // can be replaced
    std::string ObjectOf(const loom::CompiledData& data, const loom::BindingSlot& slot, int32_t frame_slot, int32_t phase);

}

// The main proof (brief section 6): the plans do not depend on the form of a slot
TEST(Addresses, BothProfilesPlanTheSameBarriers)
{
    for (const loom::QueueAffinity queue : { loom::QueueAffinity::Graphics, loom::QueueAffinity::AsyncCompute })
    {
        loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
        BuildPlanGraph(graph, queue);
        const std::optional<loom::CompiledGraph> bound = CompileClean(graph, k_Bound);
        const std::optional<loom::CompiledGraph> addresses = CompileClean(graph, k_Addresses);
        ASSERT_TRUE(bound.has_value());
        ASSERT_TRUE(addresses.has_value());

        // the profiles really differ: two buffers for each First and Hash pass, and three for Sum
        EXPECT_EQ(PointerCountOf(bound->Data()), 0);
        EXPECT_EQ(SlotCountOf(bound->Data(), loom::BuiltInBinding::AddressBlock), 0);
        EXPECT_EQ(PointerCountOf(addresses->Data()), 13);
        // Uploaded's block for the three First passes, and one group for each of the six passes
        EXPECT_EQ(SlotCountOf(addresses->Data(), loom::BuiltInBinding::AddressBlock), 9);

        ExpectSameCompile(bound->Data(), addresses->Data());

        const std::vector<std::string> boundPlans = PlansOf(*bound, ScratchAliases(*bound), k_Frames);
        const std::vector<std::string> addressPlans = PlansOf(*addresses, ScratchAliases(*addresses), k_Frames);
        EXPECT_EQ(boundPlans, addressPlans);
        EXPECT_NE(boundPlans.front().find("barrier"), std::string::npos) << "a graph with no barrier proves nothing";
    }
}

// FirstCS and HashCS read different fields of `hash`. A pass gets slots, and so edges, only for what its own entry
// point reads: FirstB stays on level 0, beside the writer of the buffer that HashCS reads.
TEST(Addresses, APassGetsOnlyWhatItsEntryPointReads)
{
    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
    graph.Declare(BufferOf(k_ScratchA, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.Declare(BufferOf(k_ResultB, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));

    const auto writeScratch = [](loom::DispatchBuilder& pass)
    {
        BuildFirst(pass, k_ScratchA, 1u);
    };

    const auto readScratch = [](loom::DispatchBuilder& pass)
    {
        BuildHash(pass, k_ScratchA, k_ResultA, 2u);
    };

    const auto other = [](loom::DispatchBuilder& pass)
    {
        BuildFirst(pass, k_ResultB, 3u);
    };

    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, writeScratch);
    graph.AddDispatch(k_HashA, k_EveryFrame, k_Graphics, readScratch);
    graph.AddDispatch(k_FirstB, k_EveryFrame, k_Graphics, other);

    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    EXPECT_EQ(data.Ordered.Levels, (std::vector<int32_t>{ 0, 1, 0 }));
    EXPECT_EQ(data.Passes[0].UseCount, 2);
    EXPECT_EQ(data.Passes[1].UseCount, 2);
    EXPECT_EQ(data.Passes[2].UseCount, 2);
}

// Each address names its block, and the block has the size that the shader declares
TEST(Addresses, EachAddressNamesItsBlock)
{
    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    BuildPlanGraph(graph, k_Graphics);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const loom::BoundPass& bound = data.BoundPasses[compiled->PassIndexOf(k_Sum)];
    const std::span<const loom::BindingSlot> slots = std::span{ data.Slots }.subspan(bound.FirstSlot, bound.SlotCount);
    ASSERT_EQ(slots.size(), 4u);

    // placement order: the bound block first, then the values in it by offset
    const loom::BindingSlot& block = slots[0];
    EXPECT_EQ(block.BuiltIn, loom::BuiltInBinding::AddressBlock);
    EXPECT_FALSE(block.Resource.IsValid());
    EXPECT_GE(block.BlockBytes, 24u);

    for (size_t index = 1u; index < slots.size(); ++index)
    {
        EXPECT_EQ(slots[index].Form, lodestone::PlacementKind::Pointer);
        EXPECT_EQ(slots[index].Group, block.Group);
        EXPECT_EQ(slots[index].Binding, block.Binding);
        EXPECT_EQ(slots[index].ValueOffset, (index - 1u) * 8u);
        EXPECT_TRUE(slots[index].Resource.IsValid());
    }

    EXPECT_TRUE(slots[1].Previous) << "Previous is the first field";
}

// The property that keeps a shared slice safe: every place in the buffer has one buffer object, for every pass, frame
// slot and ring phase that reads it. A second object there would be a wrong address, or a GPU fault.
TEST(Addresses, ASharedSliceNeverNeedsTwoAddressesInOnePlace)
{
    constexpr int32_t k_FrameSlots = 3;
    constexpr uint32_t k_Alignment = 64u;
    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    BuildPlanGraph(graph, k_Graphics);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const std::vector<int32_t> phases = PhasesOf(data);
    const loom::AddressSliceLayout layout = loom::PackAddressSlices(data, phases, k_FrameSlots, k_Alignment);
    std::map<uint32_t, std::string> objects;
    int32_t blockInstances = 0;

    for (size_t passIndex = 0u; passIndex < data.BoundPasses.size(); ++passIndex)
    {
        const loom::BoundPass& bound = data.BoundPasses[passIndex];
        uint32_t blockOffset = 0u;
        uint32_t blockBytes = 0u;

        for (int32_t instance = 0; instance < k_FrameSlots * phases[passIndex]; ++instance)
        {
            // the blocks come first in the slot order, so each address finds its block by group and binding
            std::map<std::pair<uint32_t, uint32_t>, std::pair<uint32_t, uint32_t>> blocks;

            for (int32_t slotIndex = bound.FirstSlot; slotIndex < bound.FirstSlot + bound.SlotCount; ++slotIndex)
            {
                const loom::BindingSlot& slot = data.Slots[slotIndex];

                if (slot.BuiltIn == loom::BuiltInBinding::AddressBlock)
                {
                    blockOffset = layout.OffsetOf(slotIndex, instance);
                    blockBytes = slot.BlockBytes;
                    blocks[{ slot.Group, slot.Binding }] = { blockOffset, blockBytes };
                    EXPECT_EQ(blockOffset % k_Alignment, 0u);
                    EXPECT_LE(blockOffset + blockBytes, layout.ByteSize);
                    ++blockInstances;
                    continue;
                }

                if (slot.Form != lodestone::PlacementKind::Pointer)
                {
                    continue;
                }

                const auto block = blocks.find({ slot.Group, slot.Binding });
                ASSERT_NE(block, blocks.end());
                const uint32_t offset = layout.OffsetOf(slotIndex, instance);
                EXPECT_EQ(offset, block->second.first + slot.ValueOffset) << "the shader reads the address from its own block";

                const std::string object = ObjectOf(data, slot, instance / phases[passIndex], instance % phases[passIndex]);
                const auto [place, isNew] = objects.try_emplace(offset, object);
                EXPECT_EQ(place->second, object) << "two objects at offset " << offset;
            }
        }
    }

    // 6 blocks of one phase and 3 of Uploaded in 3 frame slots, with Sum in two phases
    EXPECT_EQ(blockInstances, 30);
    EXPECT_LT(layout.SliceCount, blockInstances) << "nothing is shared";
    EXPECT_EQ(layout.ByteSize, static_cast<uint32_t>(layout.SliceCount) * k_Alignment) << "every block here fits 64 bytes";
}

// The graph's own buffers never change their object, so their slices serve every frame slot. Uploaded has one object per
// frame slot, and an import can be replaced while an older frame runs.
TEST(Addresses, OnlyBuffersThatCanChangeGetASlicePerFrameSlot)
{
    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
    graph.Declare(BufferOf(k_ScratchA, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.Declare(BufferOf(k_ResultB, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_HashSource, .ByteSize = k_Bytes });

    const auto writeScratch = [](loom::DispatchBuilder& pass)
    {
        BuildFirst(pass, k_ScratchA, 1u);
    };

    const auto readScratch = [](loom::DispatchBuilder& pass)
    {
        BuildHash(pass, k_ScratchA, k_ResultA, 2u);
    };

    const auto readImport = [](loom::DispatchBuilder& pass)
    {
        BuildHash(pass, k_HashSource, k_ResultB, 3u);
    };

    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, writeScratch);
    graph.AddDispatch(k_HashA, k_EveryFrame, k_Graphics, readScratch);
    graph.AddDispatch(k_HashB, k_EveryFrame, k_Graphics, readImport);
    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(compiled.has_value());

    const loom::CompiledData& data = compiled->Data();
    const loom::AddressSliceLayout layout = loom::PackAddressSlices(data, PhasesOf(data), 2, 64u);

    for (size_t slotIndex = 0u; slotIndex < data.Slots.size(); ++slotIndex)
    {
        const loom::BindingSlot& slot = data.Slots[slotIndex];

        if (slot.Form != lodestone::PlacementKind::Pointer)
        {
            continue;
        }

        const std::string_view key = data.Frozen.Resources[slot.Resource.Value].Key.Name;
        const bool same = layout.OffsetOf(static_cast<int32_t>(slotIndex), 0) == layout.OffsetOf(static_cast<int32_t>(slotIndex), 1);

        if (key == k_Uploaded.Name || key == k_HashSource.Name)
        {
            EXPECT_FALSE(same) << key;
        }

        if (key == k_ScratchA.Name || key == k_ResultA.Name)
        {
            EXPECT_TRUE(same) << key;
        }
    }
}

// The generated Bindings list has the names of both profiles: the buffers of spirv, and the blocks of
// spirv-modern-mutable. BindByName skips the blocks on each profile, and every buffer gets its key.
TEST(Addresses, BindByNameTakesTheGeneratedListOnBothProfiles)
{
    const auto named = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomAddresses", "HashCS");
        pass.BindByName(hash::Bindings);
        pass.Bind(hash::hash_Target, k_HashTarget, loom::AccessModifier::WriteOnly);
        pass.StaticParams(HashParams{ .seed = 1u, .count = k_Count });
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    const auto firstNamed = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomAddresses", "FirstCS");
        pass.BindByName(first::Bindings);
        pass.Bind(first::hash_Target, k_HashSource, loom::AccessModifier::WriteOnly);
        pass.StaticParams(FirstParams{ .seed = 1u, .count = k_Count });
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    const auto steps = [&named, &firstNamed](loom::SequenceBuilder& sequence)
    {
        sequence.SetBindPrefix("Addr.");
        sequence.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, firstNamed);
        sequence.AddDispatch(k_HashA, k_EveryFrame, k_Graphics, named);
    };

    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
    graph.Declare(BufferOf(k_HashSource, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
    graph.Declare(BufferOf(k_HashTarget, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.AddSequence(k_Steps, steps);

    const std::optional<loom::CompiledGraph> bound = CompileClean(graph, k_Bound);
    const std::optional<loom::CompiledGraph> addresses = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(bound.has_value());
    ASSERT_TRUE(addresses.has_value());
    ExpectSameCompile(bound->Data(), addresses->Data());
}

// LM301 still finds a real mistake in a BindByName list
TEST(Addresses, BindByNameOfAnUnknownNameIsStillLM301)
{
    constexpr std::array<std::string_view, 1> k_Wrong{ "hsah" };

    const auto build = [&k_Wrong](loom::DispatchBuilder& pass)
    {
        BuildFirst(pass, k_ResultA, 1u);
        pass.BindByName(k_Wrong);
    };

    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, build);
    EXPECT_EQ(OnlyErrorOf(graph, k_Bound, "hsah"), loom::DiagnosticCode::LM301);
    EXPECT_EQ(OnlyErrorOf(graph, k_Addresses, "hsah"), loom::DiagnosticCode::LM301);
}

// LM313: `mixed.Count` is plain data in Loom's own block, so nobody could write it
TEST(Addresses, ABlockWithPlainDataIsLM313)
{
    const auto build = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomAddressTest", "MixedCS");
        pass.Bind("mixed.Items", k_ScratchA);
        pass.Bind("spare.Written", k_ResultA, loom::AccessModifier::WriteOnly);
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Import(loom::BufferImportDeclaration{ .Key = k_ScratchA, .ByteSize = k_Bytes });
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, build);
    EXPECT_EQ(OnlyErrorOf(graph, k_Addresses, "mixed"), loom::DiagnosticCode::LM313);
}

// An address that no entry point reads is still an address: the block is not mixed
TEST(Addresses, AnUnreadAddressIsNotPlainData)
{
    const auto build = [](loom::DispatchBuilder& pass)
    {
        pass.Shader("LoomAddressTest", "SpareCS");
        pass.Bind("Uploaded", k_ScratchA);
        pass.Bind("spare.Written", k_ResultA, loom::AccessModifier::WriteOnly);
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    };

    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Import(loom::BufferImportDeclaration{ .Key = k_ScratchA, .ByteSize = k_Bytes });
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, build);

    const std::optional<loom::CompiledGraph> compiled = CompileClean(graph, k_Addresses);
    ASSERT_TRUE(compiled.has_value());
    EXPECT_EQ(PointerCountOf(compiled->Data()), 2);
}

// LM315: Loom fills the block, so an app that binds a buffer to it has made a mistake
TEST(Addresses, ABindOfABlockIsLM315)
{
    const auto build = [](loom::DispatchBuilder& pass)
    {
        BuildFirst(pass, k_ResultA, 1u);
        pass.Bind("hash", k_ScratchA);
    };

    loom::GraphBuilder graph{ "Addr.Graph", "Addr.Library" };
    graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
    graph.Import(loom::BufferImportDeclaration{ .Key = k_ScratchA, .ByteSize = k_Bytes });
    graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
    graph.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, build);
    EXPECT_EQ(OnlyErrorOf(graph, k_Addresses, "hash"), loom::DiagnosticCode::LM315);
}

namespace
{

    loom::BufferDeclaration BufferOf(loom::ResourceKey<loom::Buffer> key, loom::ResourceLifetime lifetime, loom::CpuAccess cpu)
    {
        return loom::BufferDeclaration
        {
            .Key = key,
            .Lifetime = lifetime,
            .Size = loom::SizeSource::Bytes(k_Bytes),
            .Cpu = cpu,
            .HistoryDepth = 0,
            .NoHistoryAction = loom::OnNoHistory::Invalid
        };
    }

    void BuildFirst(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> target, uint32_t seed)
    {
        pass.Shader("LoomAddresses", "FirstCS");
        pass.Bind(first::Uploaded, k_Uploaded);
        pass.Bind(first::hash_Target, target, loom::AccessModifier::WriteOnly);
        pass.StaticParams(FirstParams{ .seed = seed, .count = k_Count });
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    }

    void BuildHash(loom::DispatchBuilder& pass, loom::ResourceKey<loom::Buffer> source,
                   loom::ResourceKey<loom::Buffer> target, uint32_t seed)
    {
        pass.Shader("LoomAddresses", "HashCS");
        pass.Bind(hash::hash_Source, source);
        pass.Bind(hash::hash_Target, target, loom::AccessModifier::WriteOnly);
        pass.StaticParams(HashParams{ .seed = seed, .count = k_Count });
        pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
    }

    void BuildPlanGraph(loom::GraphBuilder& graph, loom::QueueAffinity sum_queue)
    {
        graph.Declare(BufferOf(k_Uploaded, loom::ResourceLifetime::Persistent, loom::CpuAccess::Upload));
        graph.Declare(BufferOf(k_ScratchA, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
        graph.Declare(BufferOf(k_ScratchB, loom::ResourceLifetime::Frame, loom::CpuAccess::None));
        graph.Declare(BufferOf(k_ResultA, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));
        graph.Declare(BufferOf(k_ResultB, loom::ResourceLifetime::Frame, loom::CpuAccess::Readback));

        loom::BufferDeclaration ring = BufferOf(k_Total, loom::ResourceLifetime::Persistent, loom::CpuAccess::Readback);
        ring.HistoryDepth = 1;
        ring.NoHistoryAction = loom::OnNoHistory::Clear;
        graph.Declare(ring);

        const auto firstA = [](loom::DispatchBuilder& pass)
        {
            BuildFirst(pass, k_ScratchA, 1u);
        };

        const auto hashA = [](loom::DispatchBuilder& pass)
        {
            BuildHash(pass, k_ScratchA, k_ResultA, 2u);
        };

        const auto firstB = [](loom::DispatchBuilder& pass)
        {
            BuildFirst(pass, k_ScratchB, 3u);
        };

        const auto hashB = [](loom::DispatchBuilder& pass)
        {
            BuildHash(pass, k_ScratchB, k_ResultB, 4u);
        };

        const auto sum = [](loom::DispatchBuilder& pass)
        {
            pass.Shader("LoomAddresses", "TotalCS");
            pass.BindPrevious(total::total_Previous, k_Total);
            pass.Bind(total::total_Current, k_ResultA);
            pass.Bind(total::total_Next, k_Total, loom::AccessModifier::WriteOnly);
            pass.StaticParams(TotalParams{ .count = k_Count });
            pass.DispatchThreads(static_cast<int32_t>(k_Count), 1, 1);
        };

        const auto overwrite = [](loom::DispatchBuilder& pass)
        {
            BuildFirst(pass, k_ResultA, 5u);
        };

        const auto steps = [&](loom::SequenceBuilder& sequence)
        {
            sequence.AddDispatch(k_FirstA, k_EveryFrame, k_Graphics, firstA);
            sequence.AddDispatch(k_HashA, k_EveryFrame, k_Graphics, hashA);
            sequence.AddDispatch(k_FirstB, k_EveryFrame, k_Graphics, firstB);
            sequence.AddDispatch(k_HashB, k_EveryFrame, k_Graphics, hashB);
            sequence.AddDispatch(k_Sum, k_EveryFrame, sum_queue, sum);
            sequence.AddDispatch(k_Overwrite, k_EveryFrame, k_Graphics, overwrite);
        };

        graph.AddSequence(k_Steps, steps);
    }

    loom::AliasLayout ScratchAliases(const loom::CompiledGraph& compiled)
    {
        const loom::CompiledData& data = compiled.Data();
        const loom::MemoryNeed need{ .Size = static_cast<uint64_t>(k_Bytes), .Alignment = 256u, .MemoryTypeBits = 1u };
        const std::vector<loom::MemoryNeed> needs(data.AliasCandidates.size(), need);
        loom::AliasLayout aliases = loom::PackAliases(data.AliasCandidates, needs, data.RowCount);
        EXPECT_TRUE(aliases.IsPlaced(compiled.ResourceIndexOf(k_ScratchA.ToRef())));
        EXPECT_TRUE(aliases.IsPlaced(compiled.ResourceIndexOf(k_ScratchB.ToRef())));
        return aliases;
    }

    int32_t SlotCountOf(const loom::CompiledData& data, loom::BuiltInBinding built_in)
    {
        const auto isBuiltIn = [built_in](const loom::BindingSlot& slot)
        {
            return slot.BuiltIn == built_in;
        };

        return static_cast<int32_t>(std::ranges::count_if(data.Slots, isBuiltIn));
    }

    int32_t PointerCountOf(const loom::CompiledData& data)
    {
        const auto isPointer = [](const loom::BindingSlot& slot)
        {
            return slot.Form == lodestone::PlacementKind::Pointer;
        };

        return static_cast<int32_t>(std::ranges::count_if(data.Slots, isPointer));
    }

    std::string ObjectOf(const loom::CompiledData& data, const loom::BindingSlot& slot, int32_t frame_slot, int32_t phase)
    {
        const int32_t row = slot.Resource.Value;
        const bool perSlot = data.Frozen.Resources[row].Origin == loom::ResourceOrigin::Imported || loom::IsHostWrittenRow(data, row);
        const int32_t copy = loom::CopyOf(data, row, phase, slot.Previous);
        return perSlot ? std::format("copy {} of slot {}", copy, frame_slot) : std::format("copy {}", copy);
    }

}
