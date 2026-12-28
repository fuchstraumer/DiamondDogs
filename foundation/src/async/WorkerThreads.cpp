#include "async/WorkerThreads.hpp"
#include "async/Scheduler.hpp"
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace foundation
{

WorkerThreads::WorkerThreads(Scheduler& scheduler, int32_t thread_count) : scheduler{ &scheduler }
{
    assert(thread_count > 0 && thread_count <= static_cast<int32_t>(k_QueueSize) &&
           "each thread needs a queue slot of its own to wait on");

    this->scheduler->AddSource(*this);
    threads.reserve(static_cast<size_t>(thread_count));

    for (int32_t index = 0; index < thread_count; ++index)
    {
        threads.emplace_back(&WorkerThreads::runWorker, this);
    }
}

WorkerThreads::~WorkerThreads()
{
    assert(unfinished.empty() && "tick the Scheduler until every coroutine that awaits Run has finished");

    // one ending job for each thread. A deque, because a Job cannot move
    std::deque<Job> endings(threads.size());

    for (Job& ending : endings)
    {
        [[maybe_unused]] const bool pushed = tryPush(ending);
        assert(pushed && "no work is left, so the queue has room for one job for each thread");
    }

    // joined here, because the endings must live until every thread took one
    threads.clear();
    scheduler->RemoveSource(*this);
}

int32_t WorkerThreads::ThreadCount() const noexcept
{
    return static_cast<int32_t>(threads.size());
}

int32_t WorkerThreads::UnfinishedCount() const noexcept
{
    return static_cast<int32_t>(unfinished.size());
}

void WorkerThreads::Poll()
{
    const auto resumeFinished = [](Job* job)
    {
        if (!job->Finished.load(std::memory_order_acquire))
        {
            return false;
        }

        job->Resumable.Signal(1u);
        return true;
    };

    // the frames that own these jobs resume later in this Tick, so every job is still alive here
    std::erase_if(unfinished, resumeFinished);
}

bool WorkerThreads::tryPush(Job& job)
{
    std::atomic<Job*>& slot = slots[nextToPush % k_QueueSize];

    // a worker empties a slot and never fills one, so an empty slot stays empty until this store
    if (slot.load(std::memory_order_acquire) != nullptr)
    {
        return false;
    }

    if (job.Execute != nullptr)
    {
        unfinished.push_back(&job);
    }

    ++nextToPush;
    slot.store(&job, std::memory_order_release);
    slot.notify_one();

    return true;
}

void WorkerThreads::runWorker()
{
    while (true)
    {
        const uint64_t ticket = nextToTake.fetch_add(1u, std::memory_order_relaxed);
        std::atomic<Job*>& slot = slots[ticket % k_QueueSize];
        Job* job = slot.exchange(nullptr, std::memory_order_acq_rel);

        // two workers can meet at one slot when the queue has wrapped: the exchange gives each job to one of them, and
        // the other waits for the next job of this slot
        while (job == nullptr)
        {
            slot.wait(nullptr, std::memory_order_acquire);
            job = slot.exchange(nullptr, std::memory_order_acq_rel);
        }

        if (job->Execute == nullptr)
        {
            return;
        }

        job->Execute(job->Context);
        job->Finished.store(true, std::memory_order_release);
    }
}

}
