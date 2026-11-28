#pragma once

// A minimal TCP server socket layer for `cx-registry` (roadmap 20): listen, accept,
// read and write, with timeouts. net_posix.cpp and net_win.cpp implement it.

#include "cx/support/error.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace cx::net {

/// An open socket, closed when it goes out of scope.
class Socket {
public:
    Socket() = default;
    explicit Socket(std::uintptr_t handle) : handle_(handle) {}
    ~Socket();
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;

    [[nodiscard]] bool valid() const { return handle_ != kInvalid; }
    [[nodiscard]] std::uintptr_t handle() const { return handle_; }

    static constexpr std::uintptr_t kInvalid = ~std::uintptr_t{0};

private:
    std::uintptr_t handle_ = kInvalid;
};

struct Listener {
    Socket socket;
    std::uint16_t port = 0; // the port actually bound (useful when asking for port 0)
};

/// Listens on `host` (an IPv4 or IPv6 address, or "localhost") and `port` (0: any free port).
Result<Listener> listen(const std::string& host, std::uint16_t port);

/// Waits for the next connection. `timeout_seconds` applies to its reads and writes.
Result<Socket> accept(const Listener& listener, int timeout_seconds);

/// Reads what is available, at most `size` bytes. 0 means the peer closed the connection.
Result<std::size_t> read(const Socket& socket, char* data, std::size_t size);

/// Writes everything.
Result<void> write_all(const Socket& socket, std::string_view data);

} // namespace cx::net
