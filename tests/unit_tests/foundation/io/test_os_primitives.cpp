#include <gtest/gtest.h>

#include "io/AppendFile.hpp"
#include "io/DirectoryWatcher.hpp"
#include "io/FileLock.hpp"
#include "io/TextFile.hpp"
#include "system/OsRandom.hpp"
#include "threading/WakeEvent.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace
{
    class OsPrimitivesTest : public ::testing::Test
    {
    protected:
        void SetUp() override
        {
            const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
            folder = std::filesystem::temp_directory_path() / (std::string{ "dd_os_prim_" } + info->name());

            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
            std::filesystem::create_directories(folder);
        }

        void TearDown() override
        {
            std::error_code ignored;
            std::filesystem::remove_all(folder, ignored);
        }

        [[nodiscard]] std::filesystem::path PathOf(std::string_view name) const
        {
            return folder / name;
        }

    private:
        std::filesystem::path folder;
    };

    struct WatcherProbe
    {
        std::atomic<int32_t> FileChangedCount{ 0 };
        std::atomic<int32_t> RescanCount{ 0 };
        std::atomic<int32_t> IdleTickCount{ 0 };
        std::atomic<bool> SawTargetFile{ false };
        std::string_view TargetName;
        foundation::threading::WakeEvent EventWake;
    };

    void OnWatcherEvent(void* user_data,
                        foundation::io::DirectoryWatchEventKind kind,
                        std::string_view relative_path)
    {
        auto* probe = static_cast<WatcherProbe*>(user_data);

        switch (kind)
        {
        case foundation::io::DirectoryWatchEventKind::FileChanged:
            probe->FileChangedCount.fetch_add(1, std::memory_order_release);

            if (relative_path == probe->TargetName)
            {
                probe->SawTargetFile.store(true, std::memory_order_release);
                probe->EventWake.Signal();
            }

            break;
        case foundation::io::DirectoryWatchEventKind::OverflowOrRescan:
            probe->RescanCount.fetch_add(1, std::memory_order_release);
            probe->EventWake.Signal();
            break;
        case foundation::io::DirectoryWatchEventKind::IdleTick:
            probe->IdleTickCount.fetch_add(1, std::memory_order_release);
            break;
        case foundation::io::DirectoryWatchEventKind::Invalid:
            break;
        }
    }
} // namespace

TEST_F(OsPrimitivesTest, FillRandomBytesProducesNonZeroDistinctOutput)
{
    std::array<std::byte, 16> first{};
    std::array<std::byte, 16> second{};

    foundation::system::FillRandomBytes(std::span<std::byte>{});
    foundation::system::FillRandomBytes(first);
    foundation::system::FillRandomBytes(second);

    const bool firstHasNonZero = std::ranges::any_of(
        first,
        [](std::byte value)
        {
            return value != std::byte{ 0 };
        });

    EXPECT_TRUE(firstHasNonZero);
    EXPECT_NE(first, second);
}

TEST_F(OsPrimitivesTest, FileLockAcquiresWritesPayloadBlocksSecondAndMoves)
{
    const std::filesystem::path lockPath = PathOf("nested") / "instance.lock";
    foundation::io::FileLock first;

    ASSERT_EQ(first.TryAcquire(lockPath, "pid=12345\n"), foundation::io::FileLockResult::Success);
    EXPECT_TRUE(first.IsHeld());
    EXPECT_EQ(first.Path(), lockPath);
    EXPECT_EQ(first.TryAcquire(lockPath, "pid=99999\n"), foundation::io::FileLockResult::AlreadyHeld);

    const std::optional<std::string> payload = foundation::io::ReadTextFile(lockPath);
    ASSERT_TRUE(payload.has_value());
    EXPECT_EQ(*payload, "pid=12345\n");

    foundation::io::FileLock second;
    EXPECT_EQ(second.TryAcquire(lockPath, "pid=2\n"), foundation::io::FileLockResult::AlreadyLocked);
    EXPECT_FALSE(second.IsHeld());

    foundation::io::FileLock moved{ std::move(first) };
    EXPECT_FALSE(first.IsHeld());
    EXPECT_TRUE(moved.IsHeld());
    EXPECT_EQ(moved.Path(), lockPath);
    EXPECT_EQ(second.TryAcquire(lockPath, "pid=2\n"), foundation::io::FileLockResult::AlreadyLocked);

    moved.Release();
    EXPECT_FALSE(moved.IsHeld());
    EXPECT_TRUE(moved.Path().empty());

    ASSERT_EQ(second.TryAcquire(lockPath, "pid=2\n"), foundation::io::FileLockResult::Success);
    second.Release();
}

TEST_F(OsPrimitivesTest, AppendFileAppendsTruncatesAndMoves)
{
    const std::filesystem::path logPath = PathOf("logs") / "journal.log";
    foundation::io::AppendFile file;

    EXPECT_EQ(file.AppendAndFlush("closed"), foundation::io::AppendFileResult::NotOpen);
    ASSERT_EQ(file.Open(logPath), foundation::io::AppendFileResult::Success);
    EXPECT_TRUE(file.IsOpen());
    EXPECT_EQ(file.Path(), logPath);

    ASSERT_EQ(file.AppendAndFlush("alpha\n"), foundation::io::AppendFileResult::Success);
    ASSERT_EQ(file.AppendAndFlush("beta\n"), foundation::io::AppendFileResult::Success);

    foundation::io::AppendFile moved{ std::move(file) };
    EXPECT_FALSE(file.IsOpen());
    EXPECT_TRUE(moved.IsOpen());
    ASSERT_EQ(moved.AppendAndFlush("gamma\n"), foundation::io::AppendFileResult::Success);

    const std::optional<std::string> beforeTruncate = foundation::io::ReadTextFile(logPath);
    ASSERT_TRUE(beforeTruncate.has_value());
    EXPECT_EQ(*beforeTruncate, "alpha\nbeta\ngamma\n");

    ASSERT_EQ(moved.TruncateAndFlush(), foundation::io::AppendFileResult::Success);
    const std::optional<std::string> afterTruncate = foundation::io::ReadTextFile(logPath);
    ASSERT_TRUE(afterTruncate.has_value());
    EXPECT_TRUE(afterTruncate->empty());

    moved.Close();
    EXPECT_FALSE(moved.IsOpen());
}

TEST_F(OsPrimitivesTest, WakeEventHandlesTimeoutPreSignalAndCrossThreadSignal)
{
    foundation::threading::WakeEvent wake;

    EXPECT_FALSE(wake.Wait(20));

    wake.Signal();
    EXPECT_TRUE(wake.Wait(100));
    EXPECT_FALSE(wake.Wait(20));

    std::atomic<bool> woken{ false };
    std::thread waiter(
        [&wake, &woken]()
        {
            woken.store(wake.Wait(2000), std::memory_order_release);
        });

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    wake.Signal();
    waiter.join();

    EXPECT_TRUE(woken.load(std::memory_order_acquire));
}

TEST_F(OsPrimitivesTest, DirectoryWatcherDetectsNewFileAndRequestScan)
{
    const std::filesystem::path watchDir = PathOf("watched");
    std::filesystem::create_directories(watchDir);

    WatcherProbe probe;
    probe.TargetName = "hello.txt";

    foundation::io::DirectoryWatcher watcher;
    ASSERT_TRUE(watcher.Start(watchDir, &OnWatcherEvent, &probe));
    EXPECT_TRUE(watcher.IsRunning());
    EXPECT_FALSE(watcher.Start(watchDir, &OnWatcherEvent, &probe));

    watcher.RequestScan();
    bool sawRescan = false;

    for (int32_t attempt = 0; attempt < 20; ++attempt)
    {
        if (probe.RescanCount.load(std::memory_order_acquire) > 0)
        {
            sawRescan = true;
            break;
        }

        static_cast<void>(probe.EventWake.Wait(50));
    }

    EXPECT_TRUE(sawRescan);

#if defined(_WIN32) || defined(__linux__)
    ASSERT_TRUE(foundation::io::ReplaceTextFile(watchDir / "hello.txt", "world"));

    for (int32_t attempt = 0; attempt < 40; ++attempt)
    {
        if (probe.SawTargetFile.load(std::memory_order_acquire))
        {
            break;
        }

        static_cast<void>(probe.EventWake.Wait(50));
    }

    EXPECT_TRUE(probe.SawTargetFile.load(std::memory_order_acquire));
#endif

    watcher.Stop();
    EXPECT_FALSE(watcher.IsRunning());
    watcher.Stop();
}
