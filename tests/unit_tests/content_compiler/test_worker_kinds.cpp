#include <gtest/gtest.h>

#include "test_kinds.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "FieldKinds.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/WorkerThreads.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace
{
    constexpr std::chrono::seconds k_Timeout{ 20 };

    // the work of workertest.Gated waits until the test opens it
    std::atomic<bool> gate{ false };

    // Adds 1 to each sample of its source on a worker thread, after the gate opens.
    struct GatedKind
    {
        static constexpr std::string_view Name{ "workertest.Gated" };
        static constexpr uint32_t Version{ 1 };
        using Params = cc::field::AddParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ cc::field::k_FieldOutput, cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs inputs, cc::Context& context)
        {
            // taken on the executor's thread; the reference lives until Run returns
            const cc::Artifact& source = inputs.Get(0);

            const auto addOne = [&source]
            {
                gate.wait(false, std::memory_order_acquire);
                std::expected<cc::field::FieldSamples, std::string> field = cc::field::ReadFieldArtifact(source);

                for (float& sample : field->Samples)
                {
                    sample += 1.0f;
                }

                return cc::field::MakeFieldArtifact(*field);
            };

            context.SetOutput(0, co_await context.Workers()->Run(addOne));

            co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
        }
    };

    // the work of workertest.Endless on its worker thread
    std::atomic<bool> endlessStarted{ false };

    // Works on a worker thread until it is told to stop.
    struct EndlessKind
    {
        static constexpr std::string_view Name{ "workertest.Endless" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StopUse StopUsage{ cc::StopUse::StopsEarly };
        using Params = cc::field::AddParams;
        static constexpr std::array<cc::Slot, 0> Slots{};
        static constexpr std::array Outputs
        {
            cc::Output{ cc::field::k_FieldOutput, cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params&, cc::Inputs, cc::Context& context)
        {
            const auto workUntilStopped = [&context]
            {
                context.SetProgress(0.5f);
                endlessStarted.store(true, std::memory_order_release);
                const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Timeout;

                while (!context.StopRequested() && std::chrono::steady_clock::now() < deadline)
                {
                    std::this_thread::yield();
                }
            };

            co_await context.Workers()->Run(workUntilStopped);

            co_return cc::KindResult{ .Status = cc::KindStatus::Stopped };
        }
    };
}

TEST(WorkerKindTest, OtherNodesRunWhileAKindWorksOnAWorker)
{
    gate.store(false);

    cc::KindRegistry registry;
    ASSERT_TRUE(cc::field::RegisterFieldKinds(registry).empty());
    ASSERT_TRUE(registry.Register<GatedKind>().has_value());
    registry.Freeze();

    cc::AuthoredGraph graph;
    const uint32_t source = cctest::AddNode(graph, cc::field::ConstKind::Name,
                                            cc::ParamsBox::Make(cc::field::ConstParams{ 2u, 2u, 1.0f }));
    const uint32_t gated = cctest::AddNode(graph, GatedKind::Name, cc::ParamsBox::Make(cc::field::AddParams{}));
    const uint32_t after = cctest::AddNode(graph, cc::field::ScaleBiasKind::Name,
                                           cc::ParamsBox::Make(cc::field::ScaleBiasParams{ .Scale = 10.0f }));
    cctest::Connect(graph, source, cc::field::k_FieldOutput, gated, "Source");
    cctest::Connect(graph, gated, cc::field::k_FieldOutput, after, "Source");

    // enough other artifacts that the table grows while the worker reads the input
    std::vector<uint32_t> others;

    for (int32_t index = 0; index < 64; ++index)
    {
        const cc::field::ConstParams params{ 2u, 2u, 100.0f + static_cast<float>(index) };
        others.push_back(cctest::AddNode(graph, cc::field::ConstKind::Name, cc::ParamsBox::Make(params)));
    }

    cc::RecipeTable recipes;
    const auto ingest = cc::Ingest(graph, cc::Quality::Preview, registry, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 1 };
    cc::Executor executor{ scheduler, registry, recipes };
    executor.UseWorkers(workers);

    {
        cc::Root slow{ executor };
        cc::Root quick{ executor };
        slow.Retarget(ingest->NodeRecipes[after], cc::Transience::Transient);
        scheduler.Tick();

        for (const uint32_t other : others)
        {
            quick.Retarget(ingest->NodeRecipes[other], cc::Transience::Transient);
            scheduler.Tick();
            EXPECT_FALSE(quick.View().Stale);
        }

        EXPECT_TRUE(slow.View().Stale);
        EXPECT_FALSE(executor.Idle());

        gate.store(true, std::memory_order_release);
        gate.notify_all();
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Timeout;

        while (!executor.Idle() && std::chrono::steady_clock::now() < deadline)
        {
            scheduler.Tick();
            std::this_thread::yield();
        }

        ASSERT_EQ(slow.View().Outputs.size(), 1u);
        const auto field = cc::field::ReadFieldArtifact(executor.Artifacts().Get(slow.View().Outputs[0]));
        ASSERT_TRUE(field.has_value());
        EXPECT_EQ(field->Samples, std::vector<float>(4u, 20.0f));
    }

    scheduler.Tick();
}

TEST(WorkerKindTest, WorkOnAWorkerSeesTheStopRequestAndReportsProgress)
{
    endlessStarted.store(false);

    cc::KindRegistry registry;
    ASSERT_TRUE(registry.Register<EndlessKind>().has_value());
    registry.Freeze();

    cc::AuthoredGraph graph;
    const uint32_t endless = cctest::AddNode(graph, EndlessKind::Name, cc::ParamsBox::Make(cc::field::AddParams{}));
    cc::RecipeTable recipes;
    const auto ingest = cc::Ingest(graph, cc::Quality::Preview, registry, recipes);
    ASSERT_TRUE(ingest.has_value());

    foundation::Scheduler scheduler;
    foundation::WorkerThreads workers{ scheduler, 1 };
    cc::Executor executor{ scheduler, registry, recipes };
    executor.UseWorkers(workers);
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    const std::chrono::steady_clock::time_point deadline = start + 2 * k_Timeout;

    {
        cc::Root root{ executor };
        root.Retarget(ingest->NodeRecipes[endless], cc::Transience::Transient);
        scheduler.Tick();

        while (!endlessStarted.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
        }

        EXPECT_EQ(root.View().State, cc::TargetState::Running);
        EXPECT_EQ(root.View().Progress, 0.5f);
        root.Clear();

        while (!executor.Idle() && std::chrono::steady_clock::now() < deadline)
        {
            scheduler.Tick();
            std::this_thread::yield();
        }
    }

    EXPECT_TRUE(executor.Idle());
    // the work gives up on its own at k_Timeout, so a later end means that it never saw the request
    EXPECT_LT(std::chrono::steady_clock::now() - start, k_Timeout);
    scheduler.Tick();
}
