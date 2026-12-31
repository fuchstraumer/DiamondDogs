#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include "test_executor_kinds.hpp"
#include "test_kinds.hpp"
#include "ArtifactStore.hpp"
#include "ContentTypes.hpp"
#include "Executor.hpp"
#include "ExecutorTypes.hpp"
#include "Ingest.hpp"
#include "KindRegistry.hpp"
#include "ParamsBox.hpp"
#include "RecipeTable.hpp"
#include "async/Scheduler.hpp"
#include "async/Task.hpp"
#include "async/Yield.hpp"
#include "content/Key.hpp"
#ifdef _WIN32
#include "io/FileStorage.hpp"
#endif
#include "system/MemoryInfo.hpp"

#ifndef __EMSCRIPTEN__
#include "async/WorkerThreads.hpp"
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <latch>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

using foundation::content::RecipeKey;
using testing::ElementsAre;
using testing::IsEmpty;

namespace
{
    constexpr std::chrono::seconds k_Timeout{ 20 };
    constexpr uint64_t k_NoLimit = 1ull << 40;
    constexpr uint64_t k_MoreThanAnyDisk = 1ull << 62;

    int32_t g_StoredRuns{ 0 };
    // One Tick between the start and the end of a stored run. Each session resets it.
    bool g_StoredRunYields{ false };

    // exec.Offset that is stored on disk. A negative delta fails.
    struct StoredOffsetKind
    {
        static constexpr std::string_view Name{ "storetest.Offset" };
        static constexpr uint32_t Version{ 1 };
        static constexpr cc::StoreUse StoreUsage{ cc::StoreUse::Disk };
        static constexpr uint64_t ParamsSchema{ 3086838530424061692ull };
        using Params = cctest::DeltaParams;
        static constexpr std::array Slots
        {
            cc::Slot{ "Source", cc::SlotUse::Required, cc::ArtifactKind::CpuBytes },
        };
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::CpuBytes },
        };

        static foundation::Task<cc::KindResult> Run(const Params& params, cc::Inputs inputs, cc::Context& context);
    };

    struct StoredGpuKind : StoredOffsetKind
    {
        static constexpr std::array Outputs
        {
            cc::Output{ "Value", cc::ArtifactKind::GpuImage },
        };
    };

    static_assert(cc::Kind<StoredOffsetKind>);
    static_assert(!cc::Kind<StoredGpuKind>);

    class ArtifactStoreTest : public testing::Test
    {
    protected:
        void SetUp() override;
        void TearDown() override;

        std::unique_ptr<cc::ArtifactStore> OpenStore(uint64_t max_unnamed_bytes) const;
        std::unique_ptr<cc::ArtifactStore> OpenStoreWithReserve(uint64_t min_free_disk_bytes) const;
        // Stores one output of this many bytes under a key made from the number.
        void StoreOne(cc::ArtifactStore& store, uint64_t number, size_t byte_count) const;
        std::filesystem::path EntryPath(const RecipeKey& key) const;
        // the numbers of the results that have a file
        std::vector<uint64_t> StoredNumbers() const;

        std::filesystem::path folder;
    };

    // One session: a new recipe table, executor and store over the same folder, as after a restart of the program.
    // Number 1 -> stored Offset +10 -> Offset +100 -> Offset +1000, and a Sum that reads the stored one and the Number 5.
    // Number 1 -> each of Steps, stored Offsets of +20, +21, +22 and +23: the results of a slider.
    class Session
    {
    public:
        explicit Session(std::unique_ptr<cc::ArtifactStore> artifact_store);
        ~Session();
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        // Shows a recipe in a new root, ticks until Idle, and returns its value.
        float Show(cc::RecipeId recipe, cc::Transience transience);
        void TickUntilIdle();

        cc::RecipeId Stored;
        cc::RecipeId After;
        cc::RecipeId Last;
        cc::RecipeId Mixed;
        cc::RecipeId Failing;
        cc::RecipeId Twice;
        cc::RecipeId Other;
        std::array<cc::RecipeId, 4> Steps;

        cc::RecipeTable Recipes;
        cc::IngestResult OpenGraph;
        std::unique_ptr<cc::ArtifactStore> Store;
        foundation::Scheduler Scheduler;
        std::unique_ptr<cc::Executor> Executor;

    private:
        cc::KindRegistry registry;
    };

    RecipeKey KeyOf(uint64_t number);
    std::vector<std::byte> BytesOf(std::string_view text);
    cc::Artifact ArtifactOf(std::vector<std::byte> bytes);
    void FlipByte(const std::filesystem::path& path, uint64_t offset);
}

TEST_F(ArtifactStoreTest, AResultComesBackByteForByte)
{
    const std::vector<std::byte> recipe = BytesOf("the recipe");
    const cc::Artifact first = ArtifactOf(BytesOf("some bytes"));
    const cc::Artifact empty = ArtifactOf({});
    const cc::Artifact large = ArtifactOf(std::vector<std::byte>(100'000, std::byte{ 7 }));
    const std::array<const cc::Artifact*, 3> outputs{ &first, &empty, &large };

    {
        const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
        const cc::StoreEntry entry{ .Key = KeyOf(1), .Recipe = recipe, .Outputs = outputs };
        ASSERT_EQ(store->Write(entry), cc::StoreError::Success);
    }

    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    const cc::StoreResult<std::vector<cc::Artifact>> loaded = store->Load(KeyOf(1), recipe, 3);
    ASSERT_TRUE(loaded.has_value()) << cc::ToString(loaded.error());

    for (size_t index = 0; index < outputs.size(); ++index)
    {
        const cc::Artifact& artifact = (*loaded)[index];
        EXPECT_EQ(artifact.Kind, cc::ArtifactKind::CpuBytes);
        EXPECT_TRUE(std::ranges::equal(artifact.ReadBytes(), outputs[index]->ReadBytes())) << "output " << index;
        EXPECT_EQ(reinterpret_cast<uintptr_t>(artifact.ReadBytes().data()) % 64u, 0u);
    }

    EXPECT_EQ(store->Verify(KeyOf(1)), cc::StoreError::Success);
    EXPECT_EQ(store->Load(KeyOf(2), recipe, 3).error(), cc::StoreError::Missing);
    EXPECT_EQ(store->Counts().Hits, 1);
    EXPECT_EQ(store->Counts().Misses, 1);
}

TEST_F(ArtifactStoreTest, AFileThatIsNotWholeIsRefused)
{
    const std::vector<std::byte> recipe = BytesOf("the recipe");
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    const std::filesystem::path path = EntryPath(KeyOf(1));

    const auto errorAfter = [&](auto damage)
    {
        StoreOne(*store, 1, 1000);
        damage();
        const cc::StoreResult<std::vector<cc::Artifact>> loaded = store->Load(KeyOf(1), recipe, 1);

        return loaded.has_value() ? cc::StoreError::Success : loaded.error();
    };

    EXPECT_EQ(errorAfter([] {}), cc::StoreError::Success);
    EXPECT_EQ(errorAfter([&] { FlipByte(path, 0); }), cc::StoreError::NotAResult);
    EXPECT_EQ(errorAfter([&] { FlipByte(path, 8); }), cc::StoreError::OtherVersion);
    // a size in the header, the offset of the output, and the recipe
    EXPECT_EQ(errorAfter([&] { FlipByte(path, 32); }), cc::StoreError::Damaged);
    EXPECT_EQ(errorAfter([&] { FlipByte(path, 72); }), cc::StoreError::Damaged);
    EXPECT_EQ(errorAfter([&] { FlipByte(path, 105); }), cc::StoreError::Damaged);
    EXPECT_EQ(errorAfter([&] { std::filesystem::resize_file(path, 500); }), cc::StoreError::Damaged);
    EXPECT_EQ(errorAfter([&] { std::filesystem::resize_file(path, 20); }), cc::StoreError::NotAResult);
    EXPECT_EQ(store->Counts().Rejected, 7);

    // a file under the name of another key
    StoreOne(*store, 1, 1000);
    std::filesystem::copy_file(path, EntryPath(KeyOf(2)));
    EXPECT_EQ(store->Load(KeyOf(2), recipe, 1).error(), cc::StoreError::Damaged);
}

TEST_F(ArtifactStoreTest, OnlyVerifyFindsAChangedOutput)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    StoreOne(*store, 1, 1000);
    FlipByte(EntryPath(KeyOf(1)), std::filesystem::file_size(EntryPath(KeyOf(1))) - 1);

    EXPECT_TRUE(store->Load(KeyOf(1), BytesOf("the recipe"), 1).has_value());
    EXPECT_EQ(store->Verify(KeyOf(1)), cc::StoreError::Damaged);
}

TEST_F(ArtifactStoreTest, EqualKeysOfOtherRecipesAreNeverMixed)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    StoreOne(*store, 1, 10);

    EXPECT_EQ(store->Load(KeyOf(1), BytesOf("THE recipe"), 1).error(), cc::StoreError::KeyCollision);
}

TEST_F(ArtifactStoreTest, OpenRemovesUnfinishedResultsAndNothingElse)
{
    const std::filesystem::path unfinished = folder / (EntryPath(KeyOf(1)).filename().string() + ".0123.part");
    const std::filesystem::path foreign = folder / "notes.part";
    const std::filesystem::path almost = folder / "planet.ccresult";

    for (const std::filesystem::path& path : { unfinished, foreign, almost })
    {
        std::ofstream{ path } << "text";
    }

    OpenStore(0);

    EXPECT_FALSE(std::filesystem::exists(unfinished));
    EXPECT_TRUE(std::filesystem::exists(foreign));
    EXPECT_TRUE(std::filesystem::exists(almost));
}

TEST_F(ArtifactStoreTest, TheResultThatWasUnusedForTheLongestTimeIsDeletedFirst)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(35'000);
    StoreOne(*store, 1, 10'000);
    StoreOne(*store, 2, 10'000);
    StoreOne(*store, 3, 10'000);
    ASSERT_TRUE(store->Load(KeyOf(1), BytesOf("the recipe"), 1).has_value());

    StoreOne(*store, 4, 10'000);

    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 3u, 4u));
    EXPECT_EQ(store->Counts().Deleted, 1);
}

TEST_F(ArtifactStoreTest, ANewResultStaysAlsoWhenItIsLargerThanTheLimit)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(5'000);
    StoreOne(*store, 1, 1'000);
    StoreOne(*store, 2, 10'000);

    EXPECT_THAT(StoredNumbers(), ElementsAre(2u));
}

TEST_F(ArtifactStoreTest, ANamedResultIsNeverDeletedAndDoesNotCount)
{
    {
        const std::unique_ptr<cc::ArtifactStore> store = OpenStore(15'000);
        StoreOne(*store, 1, 10'000);
        ASSERT_EQ(store->AddName("Pangaea 2", KeyOf(1)), cc::StoreError::Success);
        StoreOne(*store, 2, 10'000);
        EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u));
        StoreOne(*store, 3, 10'000);
        EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 3u));
    }

    // the name is still there in the next session
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(0);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u));
    const cc::StoreResult<std::vector<cc::StoredName>> names = store->Names();
    ASSERT_TRUE(names.has_value());
    ASSERT_EQ(names->size(), 1u);
    EXPECT_EQ(names->front().Name, "Pangaea 2");
    EXPECT_EQ(names->front().Key, KeyOf(1));

    EXPECT_EQ(store->RemoveName("Pangaea 2"), cc::StoreError::Success);
    OpenStore(0);
    EXPECT_THAT(StoredNumbers(), IsEmpty());
}

TEST_F(ArtifactStoreTest, TheFolderIsListedOnceAlsoWhenEachWriteDeletesAnOldResult)
{
    constexpr uint64_t k_FirstNumber = 100;
    constexpr uint64_t k_Writes = 100;
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(50'000);
    StoreOne(*store, 1, 10'000);
    ASSERT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);

    for (uint64_t number = k_FirstNumber; number < k_FirstNumber + k_Writes; ++number)
    {
        StoreOne(*store, number, 10'000);
    }

    EXPECT_GT(store->Counts().Deleted, 90);
    EXPECT_EQ(store->Counts().FolderScans, 1);
    EXPECT_TRUE(std::filesystem::exists(EntryPath(KeyOf(1))));
}

TEST_F(ArtifactStoreTest, WritingAResultAgainDoesNotCountItTwice)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(25'000);
    StoreOne(*store, 1, 10'000);

    for (int32_t repeat = 0; repeat < 5; ++repeat)
    {
        StoreOne(*store, 2, 10'000);
    }

    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u));

    // a result with a name does not count, also when it is written again
    ASSERT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);
    StoreOne(*store, 1, 10'000);
    StoreOne(*store, 3, 10'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 3u));
}

TEST_F(ArtifactStoreTest, ARemovedNameMakesItsResultDeletableAgain)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(15'000);
    StoreOne(*store, 1, 10'000);
    ASSERT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);
    ASSERT_EQ(store->RemoveName("home"), cc::StoreError::Success);

    StoreOne(*store, 2, 10'000);

    EXPECT_THAT(StoredNumbers(), ElementsAre(2u));
}

// Two programs with one folder.
TEST_F(ArtifactStoreTest, ASecondStoreCanNameDeleteAndAddResults)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(25'000);
    StoreOne(*store, 1, 10'000);
    StoreOne(*store, 2, 10'000);
    const std::unique_ptr<cc::ArtifactStore> other = OpenStore(k_NoLimit);

    // the name is newer than the index of the first store
    ASSERT_EQ(other->AddName("home", KeyOf(1)), cc::StoreError::Success);
    StoreOne(*store, 3, 10'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 3u));

    // a result that is gone is a miss, and its bytes no longer count, so the older one can stay
    ASSERT_TRUE(std::filesystem::remove(EntryPath(KeyOf(3))));
    EXPECT_EQ(store->Load(KeyOf(3), BytesOf("the recipe"), 1).error(), cc::StoreError::Missing);
    StoreOne(*store, 4, 10'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 4u));

    // a result that the other one wrote counts from the first load
    StoreOne(*other, 5, 10'000);
    ASSERT_TRUE(store->Load(KeyOf(5), BytesOf("the recipe"), 1).has_value());
    StoreOne(*store, 6, 10'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 5u, 6u));

    // the oldest one is gone and nobody noticed: its space is free, and nothing else is deleted for it
    ASSERT_TRUE(std::filesystem::remove(EntryPath(KeyOf(5))));
    const int32_t deletedBefore = store->Counts().Deleted;
    StoreOne(*store, 7, 10'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 6u, 7u));
    EXPECT_EQ(store->Counts().Deleted, deletedBefore);
}

TEST_F(ArtifactStoreTest, MakingRoomRespectsANameThatAnotherStoreGave)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStoreWithReserve(100'000);
    StoreOne(*store, 1, 10'000);
    StoreOne(*store, 2, 10'000);
    const std::unique_ptr<cc::ArtifactStore> other = OpenStore(k_NoLimit);
    ASSERT_EQ(other->AddName("home", KeyOf(1)), cc::StoreError::Success);
    const cc::Artifact output = ArtifactOf(std::vector<std::byte>(10'000));
    const std::array<const cc::Artifact*, 1> outputs{ &output };
    const std::vector<std::byte> recipe = BytesOf("the recipe");

    EXPECT_EQ(store->MakeRoomFor({ .Key = KeyOf(3), .Recipe = recipe, .Outputs = outputs }, 110'000),
              cc::StoreError::Success);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u));
}

TEST_F(ArtifactStoreTest, TheNextSessionKnowsWhichResultWasUsedLast)
{
    {
        const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
        StoreOne(*store, 1, 10'000);
        StoreOne(*store, 2, 10'000);
        StoreOne(*store, 3, 10'000);
        ASSERT_TRUE(store->Load(KeyOf(1), BytesOf("the recipe"), 1).has_value());
    }

    OpenStore(25'000);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 3u));
}

#ifdef _WIN32
TEST_F(ArtifactStoreTest, ALargeResultIsCompressedAndTheLimitCountsItsBytesOnTheDisk)
{
    constexpr size_t k_Bytes = 1'000'000;
    const std::vector<std::byte> recipe = BytesOf("the recipe");
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(2 * k_Bytes);

    for (const uint64_t number : { 1, 2, 3, 4 })
    {
        StoreOne(*store, number, k_Bytes);
    }

    const std::optional<uint64_t> onDisk = foundation::io::SizeOnDisk(EntryPath(KeyOf(1)));
    ASSERT_TRUE(onDisk.has_value());

    if (*onDisk >= k_Bytes)
    {
        GTEST_SKIP() << "the volume of the temporary folder cannot compress";
    }

    // four plain ones would be over the limit
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 3u, 4u));
    EXPECT_EQ(store->Verify(KeyOf(1)), cc::StoreError::Success);
    const cc::StoreResult<std::vector<cc::Artifact>> loaded = store->Load(KeyOf(1), recipe, 1);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(std::ranges::count(loaded->front().ReadBytes(), std::byte{ 3 }), std::ptrdiff_t{ k_Bytes });
}

TEST_F(ArtifactStoreTest, AStoreCanLeaveItsResultsPlain)
{
    constexpr size_t k_Bytes = 1'000'000;
    auto store = cc::ArtifactStore::Open(cc::StoreOptions{ .Folder = folder, .CompressFiles = false, .Origin = "test" });
    ASSERT_TRUE(store.has_value());
    StoreOne(**store, 1, k_Bytes);

    EXPECT_GE(foundation::io::SizeOnDisk(EntryPath(KeyOf(1))).value_or(0), k_Bytes);
}
#endif

TEST_F(ArtifactStoreTest, ANameIsNeverTakenFromAnotherResult)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    StoreOne(*store, 1, 10);
    StoreOne(*store, 2, 10);

    EXPECT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);
    EXPECT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);
    EXPECT_EQ(store->AddName("home", KeyOf(2)), cc::StoreError::NameTaken);
    EXPECT_EQ(store->AddName("other", KeyOf(3)), cc::StoreError::Missing);
    EXPECT_EQ(store->RemoveName("nobody"), cc::StoreError::Missing);

    for (const std::string_view name : { "", " a", "a ", "../a", "a/b", "a.b", "C:a" })
    {
        EXPECT_EQ(store->AddName(name, KeyOf(1)), cc::StoreError::InvalidName) << name;
    }

    ASSERT_EQ(store->Names()->size(), 1u);
    EXPECT_EQ(store->Names()->front().Key, KeyOf(1));
}

TEST_F(ArtifactStoreTest, NothingIsDeletedWhileANameCannotBeRead)
{
    {
        const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
        StoreOne(*store, 1, 10);
    }

    std::filesystem::create_directories(folder / "names");
    std::ofstream{ folder / "names" / "name-broken.txt" } << "not a key";
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(0);

    EXPECT_THAT(StoredNumbers(), ElementsAre(1u));
    EXPECT_TRUE(store->LastProblem().has_value());
}

TEST_F(ArtifactStoreTest, TheNextSessionRunsNeitherAStoredResultNorItsInputs)
{
    {
        Session session{ OpenStore(k_NoLimit) };
        EXPECT_EQ(session.Show(session.After, cc::Transience::Committed), 111.0f);
        EXPECT_EQ(session.Store->Counts().Writes, 1);
        EXPECT_EQ(g_StoredRuns, 1);
    }

    Session session{ OpenStore(k_NoLimit) };
    EXPECT_EQ(session.Show(session.After, cc::Transience::Committed), 111.0f);

    EXPECT_EQ(g_StoredRuns, 0);
    EXPECT_EQ(cctest::Counts().Number, 0);
    EXPECT_EQ(cctest::Counts().Offset, 1);
    // what came from the store is not written again, also when it is wanted again
    session.Show(session.Stored, cc::Transience::Committed);
    EXPECT_EQ(session.Store->Counts().Writes, 0);
}

TEST_F(ArtifactStoreTest, ARowThatReadsAStoredAndANewResultWaitsForBoth)
{
    {
        Session session{ OpenStore(k_NoLimit) };
        session.Show(session.Stored, cc::Transience::Committed);
    }

    Session session{ OpenStore(k_NoLimit) };
    EXPECT_EQ(session.Show(session.Mixed, cc::Transience::Committed), 16.0f);
    EXPECT_EQ(session.Show(session.Twice, cc::Transience::Committed), 22.0f);
    EXPECT_EQ(g_StoredRuns, 0);
    EXPECT_EQ(cctest::Counts().Number, 1);
    EXPECT_EQ(session.Store->Counts().Hits, 1);
}

TEST_F(ArtifactStoreTest, AStoredTargetIsReadyWithoutATick)
{
    {
        Session session{ OpenStore(k_NoLimit) };
        session.Show(session.Stored, cc::Transience::Committed);
    }

    Session session{ OpenStore(k_NoLimit) };
    cc::Root root{ *session.Executor };
    root.Retarget(session.Stored, cc::Transience::Transient);

    EXPECT_FALSE(root.View().Stale);
    EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
    EXPECT_TRUE(session.Executor->Idle());
}

TEST_F(ArtifactStoreTest, AScrubWritesNothingAndTheCommitOfItsResultDoes)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.Stored, cc::Transience::Transient);
    EXPECT_THAT(session.Store->Counts().Writes, 0);

    session.Show(session.Stored, cc::Transience::Committed);
    session.Show(session.Stored, cc::Transience::Committed);

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, ACommitWritesTheInputsThatAScrubMade)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.Last, cc::Transience::Transient);
    ASSERT_EQ(session.Store->Counts().Writes, 0);

    session.Show(session.Last, cc::Transience::Committed);

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, ACommitReachesAResultAboveAnInputThatWasFreed)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.Last, cc::Transience::Transient);
    // Stored is used again, so After is the oldest of the two that nobody wants
    session.Show(session.Stored, cc::Transience::Transient);
    cc::Root last{ *session.Executor };
    last.Retarget(session.Last, cc::Transience::Transient);
    session.Executor->SetTransientBudget(sizeof(float));
    ASSERT_EQ(session.Executor->UnusedTransientBytes(), sizeof(float));

    last.Retarget(session.Last, cc::Transience::Committed);
    session.TickUntilIdle();

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, ADamagedResultRunsAgainAndIsReplaced)
{
    RecipeKey key;

    {
        Session session{ OpenStore(k_NoLimit) };
        session.Show(session.Stored, cc::Transience::Committed);
        key = session.Recipes.Get(session.Stored).Key;
    }

    FlipByte(EntryPath(key), 40);

    {
        Session session{ OpenStore(k_NoLimit) };
        EXPECT_EQ(session.Show(session.Stored, cc::Transience::Committed), 11.0f);
        EXPECT_EQ(g_StoredRuns, 1);
        EXPECT_EQ(session.Store->Counts().Rejected, 1);
    }

    Session session{ OpenStore(k_NoLimit) };
    EXPECT_EQ(session.Show(session.Stored, cc::Transience::Committed), 11.0f);
    EXPECT_EQ(g_StoredRuns, 0);
}

TEST_F(ArtifactStoreTest, AFailureIsNotStored)
{
    Session session{ OpenStore(k_NoLimit) };
    cc::Root root{ *session.Executor };
    root.Retarget(session.Failing, cc::Transience::Committed);
    session.TickUntilIdle();

    EXPECT_EQ(root.View().Error.Code, cc::ContentErrorCode::KindFailed);
    EXPECT_THAT(StoredNumbers(), IsEmpty());
}

TEST_F(ArtifactStoreTest, AResultThatCannotBeWrittenIsShownAndReported)
{
    Session session{ OpenStore(k_NoLimit) };
    std::filesystem::remove_all(folder);

    EXPECT_EQ(session.Show(session.Stored, cc::Transience::Committed), 11.0f);
    EXPECT_EQ(session.Store->Counts().WriteFailures, 1);
    EXPECT_TRUE(session.Store->LastProblem().has_value());
}

TEST_F(ArtifactStoreTest, AFullDiskRefusesAResultAndDeletesNothingForIt)
{
    Session session{ OpenStoreWithReserve(k_MoreThanAnyDisk) };
    StoreOne(*session.Store, 1, 10);

    EXPECT_EQ(session.Show(session.Stored, cc::Transience::Committed), 11.0f);

    EXPECT_EQ(session.Store->Counts().WriteFailures, 1);
    EXPECT_EQ(session.Store->Counts().Deleted, 0);
    ASSERT_TRUE(session.Store->LastProblem().has_value());
    EXPECT_THAT(session.Store->LastProblem()->Message, testing::HasSubstr("free space"));
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u));
    EXPECT_FALSE(std::filesystem::exists(EntryPath(session.Recipes.Get(session.Stored).Key)));
}

TEST_F(ArtifactStoreTest, OldUnnamedResultsMakeRoomForANewOne)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStoreWithReserve(100'000);
    StoreOne(*store, 1, 10'000);
    StoreOne(*store, 2, 10'000);
    StoreOne(*store, 3, 10'000);
    ASSERT_EQ(store->AddName("home", KeyOf(1)), cc::StoreError::Success);
    const cc::Artifact output = ArtifactOf(std::vector<std::byte>(10'000));
    const std::array<const cc::Artifact*, 1> outputs{ &output };
    const std::vector<std::byte> recipe = BytesOf("the recipe");
    const cc::StoreEntry entry{ .Key = KeyOf(4), .Recipe = recipe, .Outputs = outputs };

    // the file is a little larger than its output, so it does not fit above the reserve
    EXPECT_EQ(store->MakeRoomFor(entry, 111'000), cc::StoreError::Success);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 3u));

    // the two without a name would not be enough, so they stay
    EXPECT_EQ(store->MakeRoomFor(entry, 80'000), cc::StoreError::NotEnoughDiskSpace);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 2u, 3u));

    // number 1 is the oldest and has a name, and number 2 is enough
    EXPECT_EQ(store->MakeRoomFor(entry, 110'000), cc::StoreError::Success);
    EXPECT_THAT(StoredNumbers(), ElementsAre(1u, 3u));
    EXPECT_EQ(store->Counts().Deleted, 1);
}

TEST_F(ArtifactStoreTest, ACommittedResultOnDiskLeavesRamAndComesBackWithoutARun)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.Stored, cc::Transience::Committed);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), sizeof(float));
    EXPECT_EQ(session.Executor->PinnedBytes(), sizeof(float));

    session.Executor->SetTransientBudget(0);
    // the Number is Committed too, and its kind is not stored
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);

    EXPECT_EQ(session.Show(session.Stored, cc::Transience::Transient), 11.0f);
    EXPECT_EQ(g_StoredRuns, 1);
    EXPECT_EQ(session.Store->Counts().Hits, 1);
    EXPECT_EQ(session.Store->Counts().Writes, 1);
}

TEST_F(ArtifactStoreTest, ACommitIsSavedAlsoIfItsGraphIsClosedDuringTheRun)
{
    Session session{ OpenStore(k_NoLimit) };
    g_StoredRunYields = true;

    {
        cc::Root root{ *session.Executor };
        root.Retarget(session.Stored, cc::Transience::Committed);
        session.Scheduler.Tick();
        ASSERT_EQ(g_StoredRuns, 1);
        ASSERT_FALSE(session.Executor->Idle());
    }

    session.OpenGraph = cc::IngestResult{};
    session.TickUntilIdle();

    EXPECT_EQ(session.Store->Counts().Writes, 1);
}

TEST_F(ArtifactStoreTest, ATakenResultThatIsOnDiskIsLoadedAgainWithoutARun)
{
    Session session{ OpenStore(k_NoLimit) };
    cc::Root root{ *session.Executor };
    root.Retarget(session.Stored, cc::Transience::Committed);
    session.TickUntilIdle();
    ASSERT_EQ(session.Store->Counts().Writes, 1);

    std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();
    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, 0u);

    // the second time it is a mapped file, which is shared and never copied
    root.Retarget(session.Stored, cc::Transience::Transient);
    taken = root.Take();
    ASSERT_TRUE(taken.has_value());
    EXPECT_FALSE(taken->Outputs[0].Mapped.empty());
    EXPECT_EQ(taken->CopiedBytes, 0u);
    EXPECT_EQ(cctest::FloatOf(taken->Outputs[0]), 11.0f);
    EXPECT_EQ(g_StoredRuns, 1);
}

// Moving it out would lose a run that can take hours: the disk does not have it yet.
TEST_F(ArtifactStoreTest, AResultThatIsNotSavedYetIsCopiedAndTheNextCommitSavesIt)
{
    Session session{ OpenStore(k_NoLimit) };
    cc::Root root{ *session.Executor };
    root.Retarget(session.Stored, cc::Transience::Transient);
    session.TickUntilIdle();

    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, sizeof(float));
    EXPECT_EQ(session.Show(session.Stored, cc::Transience::Committed), 11.0f);
    EXPECT_EQ(g_StoredRuns, 1);
    EXPECT_EQ(session.Store->Counts().Writes, 1);
}

TEST_F(ArtifactStoreTest, AResultThatNobodyWantsLeavesRamWhenItsWriteEnds)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.After, cc::Transience::Committed);

    // Number and After stay, and Stored between them is on disk
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 2);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), 0u);
    EXPECT_EQ(session.Show(session.Mixed, cc::Transience::Committed), 16.0f);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, ACommitKeepsAStoredResultFreeable)
{
    {
        Session session{ OpenStore(k_NoLimit) };
        session.Show(session.Stored, cc::Transience::Committed);
    }

    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.After, cc::Transience::Transient);
    // both are finished now, so the commit only passes over Stored
    session.Show(session.After, cc::Transience::Committed);
    session.Executor->SetTransientBudget(0);
    // the file is mapped and counts as 0 bytes, so it leaves only when something that costs memory does
    session.Show(session.Steps[0], cc::Transience::Transient);
    session.TickUntilIdle();

    // only After, which its kind does not store
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);
}

TEST_F(ArtifactStoreTest, AScrubResultOverTheBudgetIsWrittenBeforeItIsFreed)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Executor->SetTransientBudget(0);
    session.Show(session.Stored, cc::Transience::Transient);
    session.TickUntilIdle();

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);

    EXPECT_EQ(session.Show(session.Last, cc::Transience::Committed), 1111.0f);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, AScrubResultThatCannotBeWrittenStaysForTheCommit)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Executor->SetTransientBudget(0);
    std::filesystem::remove_all(folder);
    session.Show(session.Stored, cc::Transience::Transient);
    session.TickUntilIdle();
    ASSERT_EQ(session.Store->Counts().WriteFailures, 1);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), sizeof(float));

    // a scrub does not try the disk again, and a commit does
    session.Show(session.Stored, cc::Transience::Transient);
    EXPECT_EQ(session.Store->Counts().WriteFailures, 1);
    session.Show(session.Stored, cc::Transience::Committed);
    EXPECT_EQ(session.Store->Counts().WriteFailures, 2);
    EXPECT_EQ(session.Executor->PinnedBytes(), sizeof(float));
    session.Show(session.Stored, cc::Transience::Transient);
    EXPECT_EQ(session.Store->Counts().WriteFailures, 2);

    std::filesystem::create_directories(folder);
    session.Show(session.Stored, cc::Transience::Committed);
    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(session.Executor->PinnedBytes(), 0u);
    EXPECT_EQ(g_StoredRuns, 1);
}

TEST_F(ArtifactStoreTest, OnAFullDiskOnlyTheNewestScrubResultStaysInRam)
{
    Session session{ OpenStoreWithReserve(k_MoreThanAnyDisk) };
    session.Executor->SetTransientBudget(0);

    for (const cc::RecipeId step : session.Steps)
    {
        session.Show(step, cc::Transience::Transient);
        session.TickUntilIdle();
        EXPECT_LE(session.Executor->UnusedTransientBytes(), sizeof(float));
    }

    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);
    session.Show(session.Steps[3], cc::Transience::Committed);
    EXPECT_EQ(g_StoredRuns, 4);
}

TEST_F(ArtifactStoreTest, MemoryPressureWritesAResultBeforeItFreesIt)
{
    Session session{ OpenStore(k_NoLimit) };
    session.Show(session.Stored, cc::Transience::Transient);
    ASSERT_EQ(session.Store->Counts().Writes, 0);
    const foundation::system::SystemMemory low{ .TotalRamBytes = 16'000 };

    session.Executor->CheckMemory(low, foundation::system::ProcessMemory{});
    session.TickUntilIdle();

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
}

TEST_F(ArtifactStoreTest, AResultThatCannotBeWrittenDoesNotPushOutTheOthers)
{
    Session session{ OpenStoreWithReserve(k_MoreThanAnyDisk) };
    session.Executor->SetTransientBudget(0);
    session.Show(session.Steps[0], cc::Transience::Transient);
    session.TickUntilIdle();
    session.Executor->SetTransientBudget(sizeof(float));

    session.Show(session.Other, cc::Transience::Transient);
    const int32_t runsBefore = cctest::Counts().Number;
    session.Show(session.Other, cc::Transience::Transient);

    EXPECT_EQ(cctest::Counts().Number, runsBefore);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), 2 * sizeof(float));
}

#ifndef __EMSCRIPTEN__
TEST_F(ArtifactStoreTest, AResultThatIsTakenDuringItsWriteIsCopied)
{
    Session session{ OpenStore(k_NoLimit) };
    foundation::WorkerThreads workers{ session.Scheduler, 1 };
    session.Executor->UseWorkers(workers);
    cc::Root root{ *session.Executor };
    root.Retarget(session.Stored, cc::Transience::Committed);

    while (root.View().Stale)
    {
        session.Scheduler.Tick();
    }

    ASSERT_FALSE(session.Executor->Idle());
    const std::expected<cc::TakenResult, cc::TakeError> taken = root.Take();

    ASSERT_TRUE(taken.has_value());
    EXPECT_EQ(taken->CopiedBytes, sizeof(float));
    session.TickUntilIdle();
    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(session.Store->Verify(session.Recipes.Get(session.Stored).Key), cc::StoreError::Success);
    session.Scheduler.Tick();
}

TEST_F(ArtifactStoreTest, AResultThatIsWantedDuringItsWriteStays)
{
    Session session{ OpenStore(k_NoLimit) };
    foundation::WorkerThreads workers{ session.Scheduler, 1 };
    session.Executor->UseWorkers(workers);
    session.Executor->SetTransientBudget(0);

    {
        cc::Root root{ *session.Executor };
        root.Retarget(session.Stored, cc::Transience::Transient);
        session.TickUntilIdle();
        root.Clear();
        ASSERT_FALSE(session.Executor->Idle());
        root.Retarget(session.Stored, cc::Transience::Committed);
        session.TickUntilIdle();

        EXPECT_EQ(session.Store->Counts().Writes, 1);
        EXPECT_EQ(root.View().State, cc::TargetState::Succeeded);
        EXPECT_EQ(session.Executor->UnusedTransientBytes(), 0u);
    }

    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 0);
    EXPECT_EQ(g_StoredRuns, 1);
    session.Scheduler.Tick();
}

TEST_F(ArtifactStoreTest, AResultThatIsLetGoAgainDuringItsWriteStaysUntilTheWriteEnds)
{
    Session session{ OpenStore(k_NoLimit) };
    foundation::WorkerThreads workers{ session.Scheduler, 1 };
    session.Executor->UseWorkers(workers);
    session.Executor->SetTransientBudget(0);
    cc::Root root{ *session.Executor };
    root.Retarget(session.Stored, cc::Transience::Transient);
    session.TickUntilIdle();
    cc::Root other{ *session.Executor };
    other.Retarget(session.Other, cc::Transience::Transient);
    session.TickUntilIdle();
    // the root lets go of its outputs too, so only the row still keeps them
    root.Retarget(session.Other, cc::Transience::Transient);
    root.Retarget(session.Stored, cc::Transience::Transient);
    root.Retarget(session.Other, cc::Transience::Transient);

    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 2);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), 0u);
    session.TickUntilIdle();
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);
    EXPECT_EQ(session.Store->Counts().Writes, 1);
}

TEST_F(ArtifactStoreTest, ASlowDiskDoesNotFillTheRam)
{
    Session session{ OpenStore(k_NoLimit) };
    foundation::WorkerThreads workers{ session.Scheduler, 1 };
    session.Executor->UseWorkers(workers);
    session.Executor->SetTransientBudget(0);
    std::latch diskIsReady{ 1 };
    const auto blockTheWorker = [&]() -> foundation::Task<void>
    {
        co_await workers.Run([&diskIsReady] { diskIsReady.wait(); });
    };
    session.Scheduler.Spawn(blockTheWorker());
    session.Scheduler.Tick();

    cc::Root root{ *session.Executor };

    for (const cc::RecipeId step : session.Steps)
    {
        root.Retarget(step, cc::Transience::Transient);
        session.Scheduler.Tick();
        ASSERT_EQ(root.View().State, cc::TargetState::Succeeded);
    }

    // step 0 waits for the disk, step 1 was freed, step 2 is the newest that nobody wants, and step 3 is shown
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 3);
    EXPECT_EQ(session.Executor->UnusedTransientBytes(), sizeof(float));

    diskIsReady.count_down();
    session.TickUntilIdle();
    EXPECT_EQ(session.Store->Counts().Writes, 2);
    EXPECT_EQ(session.Executor->Artifacts().LiveCount(), 1);

    session.Show(session.Steps[0], cc::Transience::Transient);
    session.Show(session.Steps[2], cc::Transience::Transient);
    EXPECT_EQ(g_StoredRuns, 4);
    // the result that it shows is written now, and the workers must outlive that
    root.Clear();
    session.TickUntilIdle();
}

TEST_F(ArtifactStoreTest, TheExecutorIsNotIdleWhileAWorkerWritesAResult)
{
    Session session{ OpenStore(k_NoLimit) };
    foundation::WorkerThreads workers{ session.Scheduler, 1 };
    session.Executor->UseWorkers(workers);

    {
        cc::Root root{ *session.Executor };
        root.Retarget(session.Stored, cc::Transience::Committed);
        // a worker's result is noticed at the start of a later Tick, so the write cannot be over after this one
        session.Scheduler.Tick();
        EXPECT_FALSE(root.View().Stale);
        EXPECT_FALSE(session.Executor->Idle());
        EXPECT_EQ(session.Store->Counts().Writes, 0);
        session.TickUntilIdle();
    }

    EXPECT_EQ(session.Store->Counts().Writes, 1);
    EXPECT_EQ(session.Store->Verify(session.Recipes.Get(session.Stored).Key), cc::StoreError::Success);
    session.Scheduler.Tick();
}
#endif

#ifdef _WIN32
TEST_F(ArtifactStoreTest, AResultThatIsShownIsNotDeleted)
{
    const std::unique_ptr<cc::ArtifactStore> store = OpenStore(k_NoLimit);
    StoreOne(*store, 1, 1000);

    {
        const cc::StoreResult<std::vector<cc::Artifact>> shown = store->Load(KeyOf(1), BytesOf("the recipe"), 1);
        ASSERT_TRUE(shown.has_value());
        OpenStore(0);
        EXPECT_THAT(StoredNumbers(), ElementsAre(1u));

        // a second write of the same result cannot replace the open file, and does not need to
        const cc::Artifact output = ArtifactOf(std::vector<std::byte>(1000));
        const std::array<const cc::Artifact*, 1> outputs{ &output };
        const std::vector<std::byte> recipe = BytesOf("the recipe");
        EXPECT_EQ(store->Write({ .Key = KeyOf(1), .Recipe = recipe, .Outputs = outputs }), cc::StoreError::Success);
    }

    OpenStore(0);
    EXPECT_THAT(StoredNumbers(), IsEmpty());
    EXPECT_TRUE(std::filesystem::is_empty(folder));
}
#endif

namespace
{
    foundation::Task<cc::KindResult> StoredOffsetKind::Run(const Params& params, cc::Inputs inputs,
                                                           cc::Context& context)
    {
        ++g_StoredRuns;

        if (g_StoredRunYields)
        {
            co_await foundation::Yield();
        }

        if (params.Delta < 0.0f)
        {
            co_return cc::KindResult{ .Status = cc::KindStatus::Failed };
        }

        context.SetOutput(0, cctest::MakeFloatArtifact(cctest::FloatOf(inputs.Get(0)) + params.Delta));

        co_return cc::KindResult{ .Status = cc::KindStatus::Succeeded };
    }

    void ArtifactStoreTest::SetUp()
    {
        const std::string testName = testing::UnitTest::GetInstance()->current_test_info()->name();
        folder = std::filesystem::temp_directory_path() / "dd_cc_store" /
                 (testName + std::to_string(std::random_device{}()));
        ASSERT_TRUE(std::filesystem::create_directories(folder));
    }

    void ArtifactStoreTest::TearDown()
    {
        std::error_code error;
        std::filesystem::remove_all(folder, error);
    }

    std::unique_ptr<cc::ArtifactStore> ArtifactStoreTest::OpenStore(uint64_t max_unnamed_bytes) const
    {
        auto store = cc::ArtifactStore::Open(cc::StoreOptions
        {
            .Folder = folder,
            .MaxUnnamedBytes = max_unnamed_bytes,
            .Origin = "test",
        });

        if (!store.has_value())
        {
            ADD_FAILURE() << store.error().Message;
            std::abort();
        }

        return std::move(*store);
    }

    std::unique_ptr<cc::ArtifactStore> ArtifactStoreTest::OpenStoreWithReserve(uint64_t min_free_disk_bytes) const
    {
        auto store = cc::ArtifactStore::Open(cc::StoreOptions
        {
            .Folder = folder,
            .MaxUnnamedBytes = k_NoLimit,
            .MinFreeDiskBytes = min_free_disk_bytes,
            .Origin = "test",
        });

        if (!store.has_value())
        {
            ADD_FAILURE() << store.error().Message;
            std::abort();
        }

        return std::move(*store);
    }

    void ArtifactStoreTest::StoreOne(cc::ArtifactStore& store, uint64_t number, size_t byte_count) const
    {
        const cc::Artifact output = ArtifactOf(std::vector<std::byte>(byte_count, std::byte{ 3 }));
        const std::array<const cc::Artifact*, 1> outputs{ &output };
        const std::vector<std::byte> recipe = BytesOf("the recipe");
        const cc::StoreError result = store.Write({ .Key = KeyOf(number), .Recipe = recipe, .Outputs = outputs });
        EXPECT_EQ(result, cc::StoreError::Success);
        store.FinishWrite(KeyOf(number), result);
        // the order of use comes from the file times
        std::this_thread::sleep_for(std::chrono::milliseconds{ 2 });
    }

    std::filesystem::path ArtifactStoreTest::EntryPath(const RecipeKey& key) const
    {
        return folder / (foundation::content::ToHex(key) + ".ccresult");
    }

    std::vector<uint64_t> ArtifactStoreTest::StoredNumbers() const
    {
        constexpr uint64_t k_HighestNumber = 9;
        std::vector<uint64_t> numbers;

        for (uint64_t number = 1; number <= k_HighestNumber; ++number)
        {
            if (std::filesystem::exists(EntryPath(KeyOf(number))))
            {
                numbers.push_back(number);
            }
        }

        return numbers;
    }

    Session::Session(std::unique_ptr<cc::ArtifactStore> artifact_store) : Store{ std::move(artifact_store) }
    {
        g_StoredRuns = 0;
        g_StoredRunYields = false;
        cctest::ResetRuns();
        const bool allRegistered = registry.Register<cctest::NumberKind>().has_value() &&
                                   registry.Register<cctest::OffsetKind>().has_value() &&
                                   registry.Register<cctest::SumKind>().has_value() &&
                                   registry.Register<StoredOffsetKind>().has_value();
        EXPECT_TRUE(allRegistered);
        registry.Freeze();

        const auto offsetParams = [](float delta)
        {
            return cc::ParamsBox::Make(cctest::DeltaParams{ delta });
        };
        const auto numberParams = [](float value)
        {
            return cc::ParamsBox::Make(cctest::NumberParams{ value });
        };

        cc::AuthoredGraph graph;
        const uint32_t number = cctest::AddNode(graph, cctest::NumberKind::Name, numberParams(1.0f));
        const uint32_t other = cctest::AddNode(graph, cctest::NumberKind::Name, numberParams(5.0f));
        const uint32_t stored = cctest::AddNode(graph, StoredOffsetKind::Name, offsetParams(10.0f));
        const uint32_t failing = cctest::AddNode(graph, StoredOffsetKind::Name, offsetParams(-1.0f));
        const uint32_t after = cctest::AddNode(graph, cctest::OffsetKind::Name, offsetParams(100.0f));
        const uint32_t last = cctest::AddNode(graph, cctest::OffsetKind::Name, offsetParams(1000.0f));
        const uint32_t mixed = cctest::AddNode(graph, cctest::SumKind::Name, cc::ParamsBox::Make(cctest::TagParams{ 1 }));
        const uint32_t twice = cctest::AddNode(graph, cctest::SumKind::Name, cc::ParamsBox::Make(cctest::TagParams{ 2 }));
        cctest::Connect(graph, number, "Value", stored, "Source");
        cctest::Connect(graph, number, "Value", failing, "Source");
        cctest::Connect(graph, stored, "Value", after, "Source");
        cctest::Connect(graph, after, "Value", last, "Source");
        cctest::Connect(graph, stored, "Value", mixed, "Left");
        cctest::Connect(graph, other, "Value", mixed, "Right");
        cctest::Connect(graph, stored, "Value", twice, "Left");
        cctest::Connect(graph, stored, "Value", twice, "Right");
        std::array<uint32_t, 4> steps{};

        for (size_t index = 0; index < steps.size(); ++index)
        {
            const float delta = 20.0f + static_cast<float>(index);
            steps[index] = cctest::AddNode(graph, StoredOffsetKind::Name, offsetParams(delta));
            cctest::Connect(graph, number, "Value", steps[index], "Source");
        }

        const auto ingest = cc::Ingest(graph, registry, Recipes);

        if (!ingest.has_value())
        {
            ADD_FAILURE() << "the test graph was refused";
            std::abort();
        }

        OpenGraph = *ingest;
        const std::vector<cc::RecipeId>& ids = ingest->NodeRecipes;
        Stored = ids[stored];
        After = ids[after];
        Last = ids[last];
        Mixed = ids[mixed];
        Failing = ids[failing];
        Twice = ids[twice];
        Other = ids[other];

        for (size_t index = 0; index < steps.size(); ++index)
        {
            Steps[index] = ids[steps[index]];
        }

        Executor = std::make_unique<cc::Executor>(Scheduler, registry, Recipes);
        Executor->UseStore(*Store);
    }

    Session::~Session()
    {
        Executor->Shutdown();
        TickUntilIdle();
        Executor.reset();
    }

    float Session::Show(cc::RecipeId recipe, cc::Transience transience)
    {
        cc::Root root{ *Executor };
        root.Retarget(recipe, transience);
        TickUntilIdle();
        const cc::RootView view = root.View();

        if (view.Stale || view.Outputs.size() != 1u)
        {
            ADD_FAILURE() << "the root does not show its target";
            return 0.0f;
        }

        const cc::ArtifactRef output = view.Outputs[0];

        return cctest::FloatOf(Executor->Artifacts().Get(output));
    }

    void Session::TickUntilIdle()
    {
        const std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + k_Timeout;

        while (!Executor->Idle() && std::chrono::steady_clock::now() < deadline)
        {
            Scheduler.Tick();
        }

        // one more, so that the scheduler destroys the coroutines that finished
        Scheduler.Tick();
        EXPECT_TRUE(Executor->Idle());
    }

    RecipeKey KeyOf(uint64_t number)
    {
        return RecipeKey{ .Low = number, .High = 0xABCDull };
    }

    std::vector<std::byte> BytesOf(std::string_view text)
    {
        const std::span<const std::byte> bytes = std::as_bytes(std::span{ text });

        return std::vector<std::byte>(bytes.begin(), bytes.end());
    }

    cc::Artifact ArtifactOf(std::vector<std::byte> bytes)
    {
        cc::Artifact artifact;
        artifact.Kind = cc::ArtifactKind::CpuBytes;
        artifact.Bytes = std::move(bytes);

        return artifact;
    }

    void FlipByte(const std::filesystem::path& path, uint64_t offset)
    {
        std::fstream file{ path, std::ios::binary | std::ios::in | std::ios::out };
        file.seekg(static_cast<std::streamoff>(offset));
        const char value = static_cast<char>(file.get() ^ 0x5A);
        file.seekp(static_cast<std::streamoff>(offset));
        file.put(value);
        file.close();
        ASSERT_FALSE(file.fail());
    }
}
