#include "threading/WakeEvent.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <unistd.h>

namespace foundation::threading
{
namespace
{
    void SetNonBlocking(int32_t fd) noexcept;
} // namespace

struct WakeEvent::State
{
    int32_t ReadFd{ -1 };
    int32_t WriteFd{ -1 };
};

WakeEvent::WakeEvent() :
    state{ std::make_unique<State>() }
{
    int32_t fds[2]{ -1, -1 };

    if (::pipe(fds) == 0)
    {
        state->ReadFd = fds[0];
        state->WriteFd = fds[1];
        SetNonBlocking(state->ReadFd);
        SetNonBlocking(state->WriteFd);
    }
}

WakeEvent::~WakeEvent() noexcept
{
    if (state != nullptr)
    {
        if (state->ReadFd >= 0)
        {
            ::close(state->ReadFd);
            state->ReadFd = -1;
        }

        if (state->WriteFd >= 0)
        {
            ::close(state->WriteFd);
            state->WriteFd = -1;
        }
    }
}

void WakeEvent::Signal() noexcept
{
    if (state == nullptr || state->WriteFd < 0)
    {
        return;
    }

    const uint8_t byte = 1;
    static_cast<void>(::write(state->WriteFd, &byte, sizeof(byte)));
}

bool WakeEvent::Wait(int32_t timeout_ms) noexcept
{
    if (state == nullptr || state->ReadFd < 0)
    {
        return false;
    }

    pollfd descriptor{};
    descriptor.fd = state->ReadFd;
    descriptor.events = POLLIN;

    int32_t ready = 0;

    do
    {
        ready = ::poll(&descriptor, 1, timeout_ms);
    }
    while (ready < 0 && errno == EINTR);

    if (ready <= 0 || (descriptor.revents & POLLIN) == 0)
    {
        return false;
    }

    std::array<uint8_t, 64> drain{};

    while (::read(state->ReadFd, drain.data(), drain.size()) > 0)
    {
    }

    return true;
}

namespace
{
    void SetNonBlocking(int32_t fd) noexcept
    {
        const int32_t flags = ::fcntl(fd, F_GETFL, 0);

        if (flags >= 0)
        {
            static_cast<void>(::fcntl(fd, F_SETFL, flags | O_NONBLOCK));
        }

        const int32_t fdFlags = ::fcntl(fd, F_GETFD, 0);

        if (fdFlags >= 0)
        {
            static_cast<void>(::fcntl(fd, F_SETFD, fdFlags | FD_CLOEXEC));
        }
    }
} // namespace

} // namespace foundation::threading
