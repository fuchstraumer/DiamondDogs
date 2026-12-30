#pragma once
#ifndef DIAMOND_DOGS_FOUNDATION_THREADING_WAKE_EVENT_HPP
#define DIAMOND_DOGS_FOUNDATION_THREADING_WAKE_EVENT_HPP
#include <cstdint>
#include <memory>

namespace foundation::threading
{

/** @brief Lightweight auto-reset cross-thread wakeup signal without a mutex. */
class WakeEvent
{
public:
    WakeEvent();
    ~WakeEvent() noexcept;
    WakeEvent(const WakeEvent&) = delete;
    WakeEvent& operator=(const WakeEvent&) = delete;
    WakeEvent(WakeEvent&&) = delete;
    WakeEvent& operator=(WakeEvent&&) = delete;

    /** @brief Signals the event so a waiting or subsequent Wait call wakes up. */
    void Signal() noexcept;

    /** @brief Waits until signaled or until timeout_ms elapses. A negative timeout waits indefinitely. Returns
     *  true if woken by a signal and false on timeout. */
    bool Wait(int32_t timeout_ms) noexcept;

private:
    struct State;

    std::unique_ptr<State> state;
};

} // namespace foundation::threading

#endif // !DIAMOND_DOGS_FOUNDATION_THREADING_WAKE_EVENT_HPP
