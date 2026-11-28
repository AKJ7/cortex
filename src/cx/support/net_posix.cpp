// The POSIX implementation of net.hpp. (Both net_*.cpp files are compiled everywhere
// when cx builds itself, so each guards its own platform.)
#ifndef _WIN32

#include "cx/support/net.hpp"

#include <cerrno>
#include <cstring>
#include <utility>

#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace cx::net {
namespace {

int fd_of(const Socket& socket) { return static_cast<int>(socket.handle()); }

std::uintptr_t to_handle(int fd) { return fd < 0 ? Socket::kInvalid : static_cast<std::uintptr_t>(fd); }

} // namespace

Socket::~Socket() {
    if (valid()) {
        ::close(static_cast<int>(handle_));
    }
}

Socket::Socket(Socket&& other) noexcept : handle_(std::exchange(other.handle_, kInvalid)) {}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        if (valid()) {
            ::close(static_cast<int>(handle_));
        }
        handle_ = std::exchange(other.handle_, kInvalid);
    }
    return *this;
}

Result<Listener> listen(const std::string& host, std::uint16_t port) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
    addrinfo* found = nullptr;
    const auto service = std::to_string(port);
    if (const int rc = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &found); rc != 0) {
        return fail("could not resolve `{}`: {}", host, ::gai_strerror(rc));
    }
    std::string last_error = "no address";
    for (auto* ai = found; ai != nullptr; ai = ai->ai_next) {
        Socket socket{to_handle(::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol))};
        if (!socket.valid()) {
            last_error = std::strerror(errno);
            continue;
        }
        ::fcntl(fd_of(socket), F_SETFD, FD_CLOEXEC); // not inherited by child processes
        const int yes = 1;
        ::setsockopt(fd_of(socket), SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
        if (::bind(fd_of(socket), ai->ai_addr, ai->ai_addrlen) != 0 || ::listen(fd_of(socket), 64) != 0) {
            last_error = std::strerror(errno);
            continue;
        }
        sockaddr_storage bound{};
        socklen_t length = sizeof(bound);
        ::getsockname(fd_of(socket), reinterpret_cast<sockaddr*>(&bound), &length);
        const auto actual = bound.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port
                                                        : reinterpret_cast<sockaddr_in*>(&bound)->sin_port;
        ::freeaddrinfo(found);
        return Listener{.socket = std::move(socket), .port = ntohs(actual)};
    }
    ::freeaddrinfo(found);
    return fail("could not listen on `{}:{}`: {}", host, port, last_error);
}

Result<Socket> accept(const Listener& listener, int timeout_seconds) {
    for (;;) {
        const int fd = ::accept(fd_of(listener.socket), nullptr, nullptr);
        if (fd < 0) {
            if (errno == EINTR || errno == ECONNABORTED) {
                continue;
            }
            return fail("could not accept a connection: {}", std::strerror(errno));
        }
        Socket socket{to_handle(fd)};
        ::fcntl(fd, F_SETFD, FD_CLOEXEC);
        timeval timeout{.tv_sec = timeout_seconds, .tv_usec = 0};
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
#ifdef SO_NOSIGPIPE
        const int yes = 1;
        ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
        return socket;
    }
}

Result<std::size_t> read(const Socket& socket, char* data, std::size_t size) {
    for (;;) {
        const auto n = ::recv(fd_of(socket), data, size, 0);
        if (n >= 0) {
            return static_cast<std::size_t>(n);
        }
        if (errno != EINTR) {
            return fail("could not read from the connection: {}", std::strerror(errno));
        }
    }
}

Result<void> write_all(const Socket& socket, std::string_view data) {
#ifdef MSG_NOSIGNAL
    constexpr int kFlags = MSG_NOSIGNAL; // a client that went away must not kill the server
#else
    constexpr int kFlags = 0; // SO_NOSIGPIPE was set in accept()
#endif
    while (!data.empty()) {
        const auto n = ::send(fd_of(socket), data.data(), data.size(), kFlags);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return fail("could not write to the connection: {}", std::strerror(errno));
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

} // namespace cx::net

#endif
