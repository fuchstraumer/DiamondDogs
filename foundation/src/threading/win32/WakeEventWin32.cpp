#include "threading/WakeEvent.hpp"

#include <cstdint>
#include <memory>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace foundation::threading
{

struct WakeEvent::State
{
    HANDLE Event{ nullptr };
};

WakeEvent::WakeEvent() :
    state{ std::make_unique<State>() }
{
    state->Event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

WakeEvent::~WakeEvent() noexcept
{
    if (state != nullptr && state->Event != nullptr)
    {
        CloseHandle(state->Event);
        state->Event = nullptr;
    }
}

void WakeEvent::Signal() noexcept
{
    if (state != nullptr && state->Event != nullptr)
    {
        SetEvent(state->Event);
    }
}

bool WakeEvent::Wait(int32_t timeout_ms) noexcept
{
    if (state == nullptr || state->Event == nullptr)
    {
        return false;
    }

    const DWORD waitMs = timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms);
    return WaitForSingleObject(state->Event, waitMs) == WAIT_OBJECT_0;
}

} // namespace foundation::threading
