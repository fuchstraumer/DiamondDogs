#include "io/DirectoryWatcher.hpp"
#include "threading/WakeEvent.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string_view>
#include <thread>

namespace foundation::io
{
namespace
{
    constexpr int32_t k_IdleTimeoutMs = 50;
} // namespace

struct DirectoryWatcher::State
{
    foundation::threading::WakeEvent Wake;
    std::atomic<bool> Running{ false };
    std::atomic<bool> StopRequested{ false };
    std::atomic<bool> ScanRequested{ false };
    std::thread WatcherThread;
};

DirectoryWatcher::DirectoryWatcher() :
    state{ std::make_unique<State>() }
{
}

DirectoryWatcher::~DirectoryWatcher()
{
    Stop();
}

bool DirectoryWatcher::Start(std::filesystem::path root_dir,
                             DirectoryWatchCallbackFn callback,
                             void* user_data)
{
    static_cast<void>(root_dir);

    if (callback == nullptr || state == nullptr)
    {
        return false;
    }

    bool expected = false;

    if (!state->Running.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return false;
    }

    state->StopRequested.store(false, std::memory_order_release);
    state->ScanRequested.store(false, std::memory_order_release);

    State* rawState = state.get();
    state->WatcherThread = std::thread(
        [rawState, callback, user_data]()
        {
            while (!rawState->StopRequested.load(std::memory_order_acquire))
            {
                const bool signaled = rawState->Wake.Wait(k_IdleTimeoutMs);

                if (rawState->StopRequested.load(std::memory_order_acquire))
                {
                    break;
                }

                if (rawState->ScanRequested.exchange(false, std::memory_order_acq_rel))
                {
                    callback(user_data, DirectoryWatchEventKind::OverflowOrRescan, {});
                    continue;
                }

                if (!signaled)
                {
                    callback(user_data, DirectoryWatchEventKind::IdleTick, {});
                }
            }
        });

    return true;
}

void DirectoryWatcher::Stop()
{
    if (state == nullptr)
    {
        return;
    }

    if (!state->Running.load(std::memory_order_acquire))
    {
        return;
    }

    state->StopRequested.store(true, std::memory_order_release);
    state->Wake.Signal();

    if (state->WatcherThread.joinable())
    {
        state->WatcherThread.join();
    }

    state->Running.store(false, std::memory_order_release);
}

void DirectoryWatcher::RequestScan() noexcept
{
    if (state == nullptr)
    {
        return;
    }

    state->ScanRequested.store(true, std::memory_order_release);
    state->Wake.Signal();
}

bool DirectoryWatcher::IsRunning() const noexcept
{
    return state != nullptr && state->Running.load(std::memory_order_acquire);
}

} // namespace foundation::io
