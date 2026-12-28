#pragma once
#ifndef FOUNDATION_ASYNC_WORKER_THREADS_HPP
#define FOUNDATION_ASYNC_WORKER_THREADS_HPP
#include "async/Task.hpp"
#include "async/Timeline.hpp"
#include "async/TimelineSource.hpp"
#include "async/Yield.hpp"
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace foundation
{

class Scheduler;

/**@brief Threads that run blocking work for the coroutines of one Scheduler. `co_await workers.Run(work)` calls `work`
 * on a worker, and the coroutine resumes on the owner thread with the result. The README, section "WorkerThreads",
 * explains the handoff and what `work` may touch.
 *
 * Every member function is for the owner thread of the Scheduler. The Scheduler must outlive this object. */
class WorkerThreads final : public TimelineSource
{
public:
    WorkerThreads(Scheduler& scheduler, int32_t thread_count);
    /** @brief Asserts that no work is left, then ends and joins the threads. Tick the Scheduler until every coroutine
     * that awaits Run has finished first. */
    ~WorkerThreads() override;

    /** @brief Runs `work` on a worker thread, in the order of the calls. The Task keeps `work` in its own frame until
     * it finishes. When the queue is full, the Task yields until there is room, and that order can change. */
    template<typename Work>
    [[nodiscard]] Task<std::invoke_result_t<Work&>> Run(Work work);

    [[nodiscard]] int32_t ThreadCount() const noexcept;
    /** @brief Returns the work that was handed over and has not finished, as the last Tick saw it. */
    [[nodiscard]] int32_t UnfinishedCount() const noexcept;

    /** @brief Called by the Scheduler at the start of each Tick. Resumes the coroutines whose work has finished. */
    void Poll() override;

private:
    // Lives in the frame of the coroutine that awaits it.
    struct Job
    {
        // null ends the worker that takes the job
        void (*Execute)(void* context){ nullptr };
        void* Context{ nullptr };
        // the worker's last access to the job. The owner thread may free the job as soon as it reads true
        std::atomic<bool> Finished{ false };
        // the owner thread signals it, so no worker ever touches the timeline
        Timeline Resumable;
    };

    static constexpr size_t k_QueueSize = 256u;

    [[nodiscard]] bool tryPush(Job& job);
    void runWorker();

    Scheduler* scheduler{ nullptr };
    // a job passes from the owner thread to the one worker that exchanges it out of its slot
    std::array<std::atomic<Job*>, k_QueueSize> slots{};
    std::atomic<uint64_t> nextToTake{ 0u };
    uint64_t nextToPush{ 0u };
    std::vector<Job*> unfinished;
    std::vector<std::jthread> threads;
};

template<typename Work>
Task<std::invoke_result_t<Work&>> WorkerThreads::Run(Work work)
{
    using Result = std::invoke_result_t<Work&>;

    struct Call
    {
        Work* Function;
        std::optional<detail::StoredType<Result>> Value;
    };

    Call call{ &work, std::nullopt };
    Job job;
    job.Context = &call;
    job.Execute = [](void* context)
    {
        Call& target = *static_cast<Call*>(context);

        if constexpr (std::is_void_v<Result>)
        {
            (*target.Function)();
        }
        else
        {
            target.Value.emplace((*target.Function)());
        }
    };

    while (!tryPush(job))
    {
        co_await Yield();
    }

    // nobody calls Fail on this timeline
    (void)co_await job.Resumable.Until(1u);

    if constexpr (!std::is_void_v<Result>)
    {
        co_return std::move(*call.Value);
    }
}

}

#endif // !FOUNDATION_ASYNC_WORKER_THREADS_HPP
