// The Windows implementation of net.hpp, through Winsock. (Both net_*.cpp files are
// compiled everywhere when cx builds itself, so each guards its own platform.)
#ifdef _WIN32

#include "cx/support/net.hpp"

#include <utility>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif

namespace cx::net {
namespace {

SOCKET handle_of(const Socket& socket) { return static_cast<SOCKET>(socket.handle()); }

std::uintptr_t to_handle(SOCKET s) { return s == INVALID_SOCKET ? Socket::kInvalid : static_cast<std::uintptr_t>(s); }

Result<void> startup() {
    static const int rc = [] {
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data);
    }();
    if (rc != 0) {
        return fail("could not start Winsock (error {})", rc);
    }
    return {};
}

} // namespace

Socket::~Socket() {
    if (valid()) {
        ::closesocket(static_cast<SOCKET>(handle_));
    }
}

Socket::Socket(Socket&& other) noexcept : handle_(std::exchange(other.handle_, kInvalid)) {}

Socket& Socket::operator=(Socket&& other) noexcept {
    if (this != &other) {
        if (valid()) {
            ::closesocket(static_cast<SOCKET>(handle_));
        }
        handle_ = std::exchange(other.handle_, kInvalid);
    }
    return *this;
}

Result<Listener> listen(const std::string& host, std::uint16_t port) {
    if (auto started = startup(); !started) {
        return forward_error(started);
    }
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
    addrinfo* found = nullptr;
    const auto service = std::to_string(port);
    if (const int rc = ::getaddrinfo(host.c_str(), service.c_str(), &hints, &found); rc != 0) {
        return fail("could not resolve `{}` (error {})", host, rc);
    }
    int last_error = 0;
    for (auto* ai = found; ai != nullptr; ai = ai->ai_next) {
        Socket socket{to_handle(::socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol))};
        if (!socket.valid()) {
            last_error = ::WSAGetLastError();
            continue;
        }
        // Without this, another process could bind the same port.
        const BOOL yes = TRUE;
        ::setsockopt(handle_of(socket), SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&yes),
                     sizeof(yes));
        if (::bind(handle_of(socket), ai->ai_addr, static_cast<int>(ai->ai_addrlen)) != 0 ||
            ::listen(handle_of(socket), 64) != 0) {
            last_error = ::WSAGetLastError();
            continue;
        }
        sockaddr_storage bound{};
        int length = sizeof(bound);
        ::getsockname(handle_of(socket), reinterpret_cast<sockaddr*>(&bound), &length);
        const auto actual = bound.ss_family == AF_INET6 ? reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port
                                                        : reinterpret_cast<sockaddr_in*>(&bound)->sin_port;
        ::freeaddrinfo(found);
        return Listener{.socket = std::move(socket), .port = ntohs(actual)};
    }
    ::freeaddrinfo(found);
    return fail("could not listen on `{}:{}` (error {})", host, port, last_error);
}

Result<Socket> accept(const Listener& listener, int timeout_seconds) {
    const SOCKET s = ::accept(handle_of(listener.socket), nullptr, nullptr);
    if (s == INVALID_SOCKET) {
        return fail("could not accept a connection (error {})", ::WSAGetLastError());
    }
    Socket socket{to_handle(s)};
    const DWORD timeout = static_cast<DWORD>(timeout_seconds) * 1000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    return socket;
}

Result<std::size_t> read(const Socket& socket, char* data, std::size_t size) {
    const int n = ::recv(handle_of(socket), data, static_cast<int>(size), 0);
    if (n == SOCKET_ERROR) {
        return fail("could not read from the connection (error {})", ::WSAGetLastError());
    }
    return static_cast<std::size_t>(n);
}

Result<void> write_all(const Socket& socket, std::string_view data) {
    while (!data.empty()) {
        const int n = ::send(handle_of(socket), data.data(), static_cast<int>(data.size()), 0);
        if (n == SOCKET_ERROR) {
            return fail("could not write to the connection (error {})", ::WSAGetLastError());
        }
        data.remove_prefix(static_cast<std::size_t>(n));
    }
    return {};
}

} // namespace cx::net

#endif
