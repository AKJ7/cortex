#include <popular_libs/popular_libs.hpp>

#ifdef CX_FEATURE_POPULAR_LIBS_NET
#include <asio.hpp>

#include <array>
#include <thread>
#endif

namespace popular_libs {

#ifdef CX_FEATURE_POPULAR_LIBS_NET
std::optional<std::string> echo(std::string_view text) {
    using asio::ip::tcp;
    asio::io_context io;
    // Port 0: the system picks a free one.
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::address_v4::loopback(), 0));
    std::thread server([&acceptor] {
        auto peer = acceptor.accept();
        std::array<char, 256> buffer{};
        const auto n = peer.read_some(asio::buffer(buffer));
        asio::write(peer, asio::buffer(buffer.data(), n));
    });

    tcp::socket client(io);
    client.connect(acceptor.local_endpoint());
    asio::write(client, asio::buffer(text));
    std::string reply(text.size(), '\0');
    asio::read(client, asio::buffer(reply));
    server.join();
    return reply;
}
#else
std::optional<std::string> echo(std::string_view) {
    return std::nullopt;
}
#endif

} // namespace popular_libs
