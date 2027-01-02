#include "net/Socket.hpp"
#include <arpa/inet.h>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <optional>
#include <poll.h>
#include <span>
#include <string_view>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace
{
    constexpr uintptr_t k_ClosedSocket = ~uintptr_t{ 0u };
    constexpr int32_t k_MaxPort = 65535;

    [[nodiscard]] int ToFd(uintptr_t handle) noexcept;
    [[nodiscard]] bool MakeNonBlocking(int fd) noexcept;
    [[nodiscard]] bool DisableNagle(int fd) noexcept;
    [[nodiscard]] sockaddr_in MakeLoopbackAddress(int32_t port) noexcept;
    [[nodiscard]] foundation::net::SocketIo ReadIoResult(ssize_t count) noexcept;
} // namespace

namespace foundation::net
{
    std::string_view ToString(SocketResult result) noexcept
    {
        switch (result)
        {
        case SocketResult::Invalid:
            return "Invalid";
        case SocketResult::Success:
            return "Success";
        case SocketResult::NetworkStartFailed:
            return "NetworkStartFailed";
        case SocketResult::InvalidPort:
            return "InvalidPort";
        case SocketResult::SocketFailed:
            return "SocketFailed";
        case SocketResult::PortInUse:
            return "PortInUse";
        case SocketResult::ConnectFailed:
            return "ConnectFailed";
        }

        return "Invalid";
    }

    std::expected<NetworkSession, SocketResult> NetworkSession::Start() noexcept
    {
        NetworkSession session{};
        session.active = true;

        return session;
    }

    NetworkSession::NetworkSession(NetworkSession&& other) noexcept :
        active{ std::exchange(other.active, false) }
    {
    }

    NetworkSession& NetworkSession::operator=(NetworkSession&& other) noexcept
    {
        if (this != &other)
        {
            active = std::exchange(other.active, false);
        }

        return *this;
    }

    NetworkSession::~NetworkSession() = default;

    TcpSocket::TcpSocket(uintptr_t handle) noexcept :
        handle{ handle }
    {
    }

    TcpSocket::TcpSocket(TcpSocket&& other) noexcept :
        handle{ std::exchange(other.handle, k_ClosedSocket) }
    {
    }

    TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept
    {
        if (this != &other)
        {
            Close();
            handle = std::exchange(other.handle, k_ClosedSocket);
        }

        return *this;
    }

    TcpSocket::~TcpSocket()
    {
        Close();
    }

    bool TcpSocket::IsOpen() const noexcept
    {
        return handle != k_ClosedSocket;
    }

    uintptr_t TcpSocket::Handle() const noexcept
    {
        return handle;
    }

    void TcpSocket::Close() noexcept
    {
        if (handle != k_ClosedSocket)
        {
            ::close(ToFd(handle));
            handle = k_ClosedSocket;
        }
    }

    SocketIo TcpSocket::Receive(std::span<std::byte> bytes) noexcept
    {
        ssize_t count = -1;

        do
        {
            count = ::recv(ToFd(handle), bytes.data(), bytes.size(), 0);
        } while (count < 0 && errno == EINTR);

        if (count == 0)
        {
            return SocketIo{ .Kind = SocketIoKind::Closed };
        }

        return ReadIoResult(count);
    }

    SocketIo TcpSocket::Send(std::span<const std::byte> bytes) noexcept
    {
        ssize_t count = -1;

        do
        {
            count = ::send(ToFd(handle), bytes.data(), bytes.size(), MSG_NOSIGNAL);
        } while (count < 0 && errno == EINTR);

        return ReadIoResult(count);
    }

    std::expected<TcpSocket, SocketResult> OpenLoopbackListener(int32_t port) noexcept
    {
        if (port < 0 || port > k_MaxPort)
        {
            return std::unexpected(SocketResult::InvalidPort);
        }

        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_TCP);

        if (fd < 0)
        {
            return std::unexpected(SocketResult::SocketFailed);
        }

        TcpSocket listener{ static_cast<uintptr_t>(fd) };
        const sockaddr_in address = MakeLoopbackAddress(port);

        if (::bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
        {
            const bool portTaken = (errno == EADDRINUSE || errno == EACCES);
            return std::unexpected(portTaken ? SocketResult::PortInUse : SocketResult::SocketFailed);
        }

        if (::listen(fd, SOMAXCONN) != 0)
        {
            return std::unexpected(SocketResult::SocketFailed);
        }

        return listener;
    }

    std::expected<TcpSocket, SocketResult> ConnectLoopback(int32_t port) noexcept
    {
        if (port <= 0 || port > k_MaxPort)
        {
            return std::unexpected(SocketResult::InvalidPort);
        }

        const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);

        if (fd < 0)
        {
            return std::unexpected(SocketResult::SocketFailed);
        }

        TcpSocket client{ static_cast<uintptr_t>(fd) };
        const sockaddr_in address = MakeLoopbackAddress(port);

        if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0)
        {
            return std::unexpected(SocketResult::ConnectFailed);
        }

        if (!DisableNagle(fd) || !MakeNonBlocking(fd))
        {
            return std::unexpected(SocketResult::SocketFailed);
        }

        return client;
    }

    int32_t LocalPort(const TcpSocket& socket) noexcept
    {
        sockaddr_in address{};
        socklen_t addressLength = sizeof(address);

        if (::getsockname(ToFd(socket.Handle()), reinterpret_cast<sockaddr*>(&address), &addressLength) != 0)
        {
            return -1;
        }

        return static_cast<int32_t>(ntohs(address.sin_port));
    }

    std::optional<TcpSocket> AcceptClient(const TcpSocket& listener) noexcept
    {
        const int clientFd = ::accept4(ToFd(listener.Handle()), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);

        if (clientFd < 0)
        {
            return std::nullopt;
        }

        TcpSocket accepted{ static_cast<uintptr_t>(clientFd) };

        if (!DisableNagle(clientFd))
        {
            return std::nullopt;
        }

        return accepted;
    }

    int32_t PeerPort(const TcpSocket& socket) noexcept
    {
        sockaddr_in address{};
        socklen_t addressLength = sizeof(address);

        if (::getpeername(ToFd(socket.Handle()), reinterpret_cast<sockaddr*>(&address), &addressLength) != 0)
        {
            return -1;
        }

        return static_cast<int32_t>(ntohs(address.sin_port));
    }

    void Poll(std::span<PollEntry> entries, int32_t timeout_milliseconds) noexcept
    {
        assert(std::ssize(entries) <= k_MaxPollEntries);

        std::array<struct pollfd, k_MaxPollEntries> descriptors{};
        nfds_t descriptorCount = 0u;

        for (const PollEntry& entry : entries)
        {
            short events = POLLRDHUP;

            if (entry.WantRead)
            {
                events = static_cast<short>(events | POLLIN);
            }

            if (entry.WantWrite)
            {
                events = static_cast<short>(events | POLLOUT);
            }

            descriptors[descriptorCount].fd = ToFd(entry.Socket->Handle());
            descriptors[descriptorCount].events = events;
            descriptors[descriptorCount].revents = 0;
            ++descriptorCount;
        }

        int readyCount = 0;

        do
        {
            readyCount = ::poll(descriptors.data(), descriptorCount, timeout_milliseconds);
        } while (readyCount < 0 && errno == EINTR);

        if (readyCount < 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds{ timeout_milliseconds });
            return;
        }

        for (nfds_t index = 0u; index < descriptorCount; ++index)
        {
            PollEntry& entry = entries[index];
            const short ready = descriptors[index].revents;

            entry.Readable = entry.WantRead && ((ready & POLLIN) != 0);
            entry.Writable = entry.WantWrite && ((ready & POLLOUT) != 0);
            entry.Failed = (ready & (POLLRDHUP | POLLHUP | POLLERR | POLLNVAL)) != 0;
        }
    }
}

namespace
{
    int ToFd(uintptr_t handle) noexcept
    {
        return static_cast<int>(handle);
    }

    bool MakeNonBlocking(int fd) noexcept
    {
        const int flags = ::fcntl(fd, F_GETFL, 0);

        if (flags < 0)
        {
            return false;
        }

        return ::fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
    }

    bool DisableNagle(int fd) noexcept
    {
        const int noDelay = 1;

        return ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &noDelay, sizeof(noDelay)) == 0;
    }

    sockaddr_in MakeLoopbackAddress(int32_t port) noexcept
    {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(static_cast<uint16_t>(port));

        return address;
    }

    foundation::net::SocketIo ReadIoResult(ssize_t count) noexcept
    {
        if (count >= 0)
        {
            return foundation::net::SocketIo
            {
                .Kind = foundation::net::SocketIoKind::Transferred,
                .Bytes = static_cast<int32_t>(count),
            };
        }

        if (errno == EAGAIN || errno == EWOULDBLOCK)
        {
            return foundation::net::SocketIo{ .Kind = foundation::net::SocketIoKind::WouldBlock };
        }

        return foundation::net::SocketIo{ .Kind = foundation::net::SocketIoKind::Closed };
    }
} // namespace
