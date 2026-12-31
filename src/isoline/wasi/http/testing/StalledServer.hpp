// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/async/Task.hpp>
#include <core/net/EventLoop.hpp>
#include <core/net/IListener.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/IpSocketAddress.hpp>
#include <core/net/SocketAddress.hpp>
#include <core/net/Sockets.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// An upstream that stops in the middle of its response.
namespace isoline::wasi::http::testing
{

/// A loopback server that answers every connection's first bytes with a response's start, then sends only
/// what send() is told to and never closes: the connection lasts until its client ends it.
class StalledServer
{
  public:
    /// A response's head and the first chunk of its body, `partial`.
    static constexpr auto InBody = std::string_view { "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n"
                                                      "7\r\npartial\r\n" };

    /// The same and the body's end, but not that of its trailers.
    static constexpr auto InTrailers =
        std::string_view { "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nTrailer: x-late\r\n\r\n"
                           "7\r\npartial\r\n0\r\nx-late: " };

    /// @param loop The loop it runs on (outlives it).
    /// @param start What it sends, InBody or InTrailers.
    StalledServer(core::net::EventLoop& loop, std::string_view start): _loop { &loop }, _start { start }
    {
        auto listener = core::net::listen(loop, "127.0.0.1", 0);
        REQUIRE(listener.has_value());
        _listener = std::move(*listener);
        auto const local = _listener->localEndpoint();
        REQUIRE(local.has_value());
        auto const address = core::net::toIpSocketAddress(*local);
        REQUIRE(address.has_value());
        _port = address->port;
        loop.spawn(acceptLoop(_loop, _listener.get(), _start, _connections));
    }

    StalledServer(StalledServer const&) = delete;
    StalledServer& operator=(StalledServer const&) = delete;
    StalledServer(StalledServer&&) = delete;
    StalledServer& operator=(StalledServer&&) = delete;

    ~StalledServer()
    {
        _listener->close();
        std::ignore = _loop->runOnce(std::chrono::milliseconds { 0 });
    }

    /// Its address and port, as an authority.
    [[nodiscard]] std::string authority() const { return "127.0.0.1:" + std::to_string(_port); }

    /// Sends @p more, which outlives the loop's next turns, on every connection that has not ended.
    void send(std::string_view more)
    {
        for (auto const& socket: _connections->open)
            _loop->spawn(write(socket, more));
    }

    /// The connections their client ended.
    [[nodiscard]] std::size_t ended() const noexcept { return _connections->ended; }

  private:
    /// The connections, which their flows share.
    struct Connections
    {
        std::vector<std::shared_ptr<core::net::ISocket>> open;
        std::size_t ended = 0;
    };

    [[nodiscard]] static core::async::Task<void> acceptLoop(core::net::EventLoop* loop,
                                                            core::net::IListener* listener,
                                                            std::string_view start,
                                                            std::shared_ptr<Connections> connections)
    {
        while (true)
        {
            auto accepted = co_await listener->accept();
            if (!accepted)
                co_return;
            loop->spawn(answer(connections->open.emplace_back(std::move(*accepted)), start, connections));
        }
    }

    [[nodiscard]] static core::async::Task<void> answer(std::shared_ptr<core::net::ISocket> socket,
                                                        std::string_view start,
                                                        std::shared_ptr<Connections> connections)
    {
        auto chunk = std::array<std::byte, 4096> {};
        auto rest = start;
        while (true)
        {
            auto const read = co_await socket->read(chunk);
            if (!read || *read == 0)
                break;
            co_await write(socket, std::exchange(rest, {}));
        }
        std::erase(connections->open, socket);
        ++connections->ended;
    }

    [[nodiscard]] static core::async::Task<void> write(std::shared_ptr<core::net::ISocket> socket,
                                                       std::string_view text)
    {
        auto rest = std::as_bytes(std::span { text });
        while (!rest.empty())
        {
            auto const written = co_await socket->write(rest);
            if (!written || *written == 0)
                co_return;
            rest = rest.subspan(*written);
        }
    }

    core::net::EventLoop* _loop;
    std::string_view _start;
    std::shared_ptr<Connections> _connections = std::make_shared<Connections>();
    std::unique_ptr<core::net::IListener> _listener;
    uint16_t _port = 0;
};

} // namespace isoline::wasi::http::testing
