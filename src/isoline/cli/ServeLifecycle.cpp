// SPDX-License-Identifier: Apache-2.0
#include <isoline/cli/ServeLifecycle.hpp>

#include <core/net/AcceptLoop.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <system_error>
#include <utility>

#include <isoline/wasi/policy/NetworkPolicy.hpp>

namespace isoline::cli
{

namespace
{
    /// How often the serve looks again at a state it waits for: a free connection slot, the drain's end.
    constexpr auto PollInterval = std::chrono::milliseconds { 2 };

    /// One unit a duration may be given in.
    struct DurationUnitRow
    {
        std::string_view suffix; ///< What follows the count.
        uint64_t milliseconds;   ///< The unit's length.
    };

    /// The units of a duration (`500ms`, `10s`, `1m`). Adding one is adding a row.
    constexpr auto DurationUnitRows = std::to_array<DurationUnitRow>({
        { .suffix = "ms", .milliseconds = 1 },
        { .suffix = "s", .milliseconds = 1'000 },
        { .suffix = "m", .milliseconds = 60'000 },
    });

    /// One unit a size may be given in.
    struct ByteUnitRow
    {
        std::string_view suffix; ///< What follows the count.
        uint64_t bytes;          ///< The unit's size.
    };

    /// The units of a size (`64MiB`, `4GiB`). Adding one is adding a row.
    constexpr auto ByteUnitRows = std::to_array<ByteUnitRow>({
        { .suffix = "B", .bytes = 1 },
        { .suffix = "KiB", .bytes = uint64_t { 1 } << 10 },
        { .suffix = "MiB", .bytes = uint64_t { 1 } << 20 },
        { .suffix = "GiB", .bytes = uint64_t { 1 } << 30 },
    });

    /// The largest size accepted: 1 TiB, far from overflowing.
    constexpr auto MaxByteSize = uint64_t { 1 } << 40;

    /// The longest duration accepted: a day, well past any timeout serve takes, and far from overflowing.
    constexpr auto MaxDurationMilliseconds = uint64_t { 24 } * 60 * 60 * 1'000;

    /// Whether the serve still serves or drains.
    enum class ServePhase : uint8_t
    {
        Serving,  ///< Accepting, every connection kept alive.
        Draining, ///< Termination was asked: idle connections close, busy ones once their response is
                  ///< written. One accepted late closes before its first read.
    };

    /// Whether two endpoints name the same address and port.
    [[nodiscard]] bool sameEndpoint(core::net::ResolvedEndpoint const& left,
                                    core::net::ResolvedEndpoint const& right) noexcept
    {
        return left.family == right.family && left.length == right.length
               && std::ranges::equal(std::span { left.storage }.first(left.length),
                                     std::span { right.storage }.first(right.length));
    }

    /// The connections a serve holds: each with its socket, its client's address and the requests of it in
    /// flight, so that a drain can tell an idle keep-alive connection from a busy one. A request is tied to
    /// its connection by the client's address, which is unique among a listener's live TCP connections.
    /// Shared by every connection's socket and the handler, so that none outlives it.
    class ConnectionRegistry
    {
      public:
        /// One connection.
        struct Entry
        {
            uint64_t id = 0;                                 ///< Its number.
            core::net::ISocket* socket = nullptr;            ///< Its socket (the tracked socket's inner one).
            std::optional<core::net::ResolvedEndpoint> peer; ///< Its client's address, where known.
            std::size_t requests = 0;                        ///< Its requests in flight.
        };

        /// Registers @p socket. @return Its number.
        [[nodiscard]] uint64_t add(core::net::ISocket& socket)
        {
            auto peer = socket.remoteEndpoint();
            _entries.push_back(Entry { .id = ++_lastId,
                                       .socket = &socket,
                                       .peer = peer ? std::optional { *peer } : std::nullopt,
                                       .requests = 0 });
            return _lastId;
        }

        /// Forgets the connection @p id: its socket is going.
        void remove(uint64_t id) noexcept
        {
            std::erase_if(_entries, [id](Entry const& entry) { return entry.id == id; });
        }

        /// A request of the connection whose client is @p peer began. @return Its connection's number; none
        /// when no connection has that client.
        [[nodiscard]] std::optional<uint64_t> began(std::optional<core::net::ResolvedEndpoint> const& peer)
        {
            ++_inFlight;
            if (!peer)
                return std::nullopt; // uncovered(peer-unknown)
            auto const entry = std::ranges::find_if(_entries, [&peer](Entry const& candidate) {
                return candidate.peer && sameEndpoint(*candidate.peer, *peer);
            });
            if (entry == _entries.end())
                return std::nullopt; // uncovered(peer-unknown)
            ++entry->requests;
            return entry->id;
        }

        /// A request of connection @p id (none: of no known connection) ended: its response is written, or
        /// abandoned.
        void ended(std::optional<uint64_t> id) noexcept
        {
            --_inFlight;
            if (!id)
                return; // uncovered(peer-unknown)
            auto const entry = std::ranges::find(_entries, *id, &Entry::id);
            if (entry != _entries.end() && entry->requests > 0)
                --entry->requests;
        }

        /// Whether connection @p id is to close before its next read: draining, and no request of it in
        /// flight.
        [[nodiscard]] bool closesBeforeRead(uint64_t id) const noexcept
        {
            if (_phase == ServePhase::Serving)
                return false;
            auto const entry = std::ranges::find(_entries, id, &Entry::id);
            return entry != _entries.end() && entry->requests == 0;
        }

        /// Starts the drain: closes every idle connection. @return How many it closed.
        [[nodiscard]] std::size_t drain() noexcept
        {
            _phase = ServePhase::Draining;
            auto closed = std::size_t { 0 };
            for (auto const& entry: _entries)
                if (entry.requests == 0 && !entry.socket->isClosed())
                {
                    // The parked read of its next request resumes with Cancelled on a later turn, which ends
                    // the connection's flow, and with it this entry.
                    entry.socket->close();
                    ++closed;
                }
            return closed;
        }

        /// Closes every connection still open: one still to come closes itself (closesBeforeRead()).
        /// @return How many it closed.
        [[nodiscard]] std::size_t closeAll() noexcept
        {
            auto closed = std::size_t { 0 };
            for (auto const& entry: _entries)
                if (!entry.socket->isClosed())
                {
                    entry.socket->close();
                    ++closed;
                }
            return closed;
        }

        /// The connections held.
        [[nodiscard]] std::size_t connections() const noexcept { return _entries.size(); }

        /// The requests in flight, of any connection.
        [[nodiscard]] std::size_t inFlight() const noexcept { return _inFlight; }

      private:
        std::list<Entry> _entries;
        uint64_t _lastId = 0;
        std::size_t _inFlight = 0;
        ServePhase _phase = ServePhase::Serving;
    };

    /// An accepted socket the serve holds in its registry: every operation forwarded, and a read that would
    /// wait for an idle connection's next request while draining closes it first.
    class TrackedSocket final: public core::net::ISocket
    {
      public:
        TrackedSocket(std::unique_ptr<core::net::ISocket> inner,
                      std::shared_ptr<ConnectionRegistry> registry):
            _inner { std::move(inner) }, _registry { std::move(registry) }, _id { _registry->add(*_inner) }
        {
        }

        TrackedSocket(TrackedSocket const&) = delete;
        TrackedSocket& operator=(TrackedSocket const&) = delete;
        TrackedSocket(TrackedSocket&&) = delete;
        TrackedSocket& operator=(TrackedSocket&&) = delete;
        ~TrackedSocket() override { _registry->remove(_id); }

        [[nodiscard]] core::net::IoAwaitable read(std::span<std::byte> buffer) override
        {
            closeIfIdleWhileDraining();
            return _inner->read(buffer);
        }

        [[nodiscard]] core::net::IoAwaitable writeVectored(
            std::span<std::span<std::byte const> const> segments,
            std::shared_ptr<void const> keepAlive = {}) override
        {
            return _inner->writeVectored(segments, std::move(keepAlive));
        }

        [[nodiscard]] core::net::ResultAwaitable<void> handshakeIfNeeded() override
        {
            return _inner->handshakeIfNeeded();
        }

        void cancelRead() noexcept override { _inner->cancelRead(); }

        [[nodiscard]] core::net::ResultAwaitable<void> shutdownWrite() override
        {
            return _inner->shutdownWrite();
        }

        void setReceiveDeadline(std::chrono::milliseconds deadline) noexcept override
        {
            _inner->setReceiveDeadline(deadline);
        }

        [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> remoteEndpoint()
            const override
        {
            return _inner->remoteEndpoint();
        }

        // What core::http's server never asks of a connection's socket: forwarded all the same, so that the
        // socket stays the one it wraps whoever asks.
        // uncovered-begin(unasked-socket-operations)
        [[nodiscard]] core::net::ResultAwaitable<core::net::ReadWithFd> readWithFd(
            std::span<std::byte> buffer) override
        {
            closeIfIdleWhileDraining();
            return _inner->readWithFd(buffer);
        }

        [[nodiscard]] core::net::IoAwaitable write(std::span<std::byte const> buffer) override
        {
            return _inner->write(buffer);
        }

        [[nodiscard]] core::net::IoAwaitable waitReadable() override
        {
            closeIfIdleWhileDraining();
            return _inner->waitReadable();
        }

        [[nodiscard]] std::expected<void, core::net::NetError> armKeepAlive(
            core::net::KeepAliveSettings const& settings) override
        {
            return _inner->armKeepAlive(settings);
        }

        [[nodiscard]] std::string peerAddress() const override { return _inner->peerAddress(); }

        [[nodiscard]] std::expected<core::net::ResolvedEndpoint, core::net::NetError> localEndpoint()
            const override
        {
            return _inner->localEndpoint();
        }

        [[nodiscard]] std::expected<uint64_t, core::net::NetError> option(
            core::net::SocketOption option) const override
        {
            return _inner->option(option);
        }

        [[nodiscard]] std::expected<void, core::net::NetError> setOption(core::net::SocketOption option,
                                                                         uint64_t value) override
        {
            return _inner->setOption(option, value);
        }

        [[nodiscard]] core::net::ITlsSession const* tlsSession() const noexcept override
        {
            return _inner->tlsSession();
        }
        // uncovered-end(unasked-socket-operations)

        void close() noexcept override { _inner->close(); }

        [[nodiscard]] bool isClosed() const noexcept override { return _inner->isClosed(); }

      private:
        /// Closes an idle connection the drain reached between its requests, before it waits for another.
        void closeIfIdleWhileDraining() noexcept
        {
            if (_registry->closesBeforeRead(_id) && !_inner->isClosed())
                _inner->close();
        }

        std::unique_ptr<core::net::ISocket> _inner;
        std::shared_ptr<ConnectionRegistry> _registry;
        uint64_t _id;
    };

    /// One request in flight, from its handler's start until this goes, however that comes.
    class RequestInFlight
    {
      public:
        /// A request of the connection whose client is @p peer began.
        RequestInFlight(std::shared_ptr<ConnectionRegistry> registry,
                        std::optional<core::net::ResolvedEndpoint> const& peer):
            _registry { std::move(registry) }, _connection { _registry->began(peer) }
        {
        }

        RequestInFlight(RequestInFlight const&) = delete;
        RequestInFlight& operator=(RequestInFlight const&) = delete;
        RequestInFlight(RequestInFlight&&) = delete;
        RequestInFlight& operator=(RequestInFlight&&) = delete;
        ~RequestInFlight() { _registry->ended(_connection); }

      private:
        std::shared_ptr<ConnectionRegistry> _registry;
        std::optional<uint64_t> _connection;
    };

    /// A response body that ends its request in the registry once the connection is done with it.
    class TrackedBody final: public core::http::IBodySource
    {
      public:
        TrackedBody(std::unique_ptr<core::http::IBodySource> inner,
                    std::unique_ptr<RequestInFlight> request) noexcept:
            _request { std::move(request) }, _inner { std::move(inner) }
        {
        }

        [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override
        {
            return _inner->knownLength();
        }

        [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override
        {
            return _inner->trailerIntent();
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override
        {
            return _inner->next();
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
        {
            return _inner->trailers();
        }

      private:
        std::unique_ptr<RequestInFlight> _request; ///< Ends after the body (declared first).
        std::unique_ptr<core::http::IBodySource> _inner;
    };

    /// The serve's handler: the verb's, each request counted in flight on its connection until its response
    /// body is done (or, without a body, until the handler returned).
    class TrackingHandler final: public core::http::IHttpHandler
    {
      public:
        TrackingHandler(core::http::IHttpHandler& inner,
                        std::shared_ptr<ConnectionRegistry> registry) noexcept:
            _inner { &inner }, _registry { std::move(registry) }
        {
        }

        [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::OutgoingResponse>> handle(
            core::http::IncomingRequest request) override
        {
            auto inFlight = std::make_unique<RequestInFlight>(_registry, request.peer);
            auto answer = co_await _inner->handle(std::move(request));
            if (answer && answer->body)
                answer->body = std::make_unique<TrackedBody>(std::move(answer->body), std::move(inFlight));
            co_return answer;
        }

      private:
        core::http::IHttpHandler* _inner;
        std::shared_ptr<ConnectionRegistry> _registry;
    };

    /// What the accept flow shares with the serve: whether it ended.
    struct AcceptState
    {
        bool isDone = false; ///< Whether the accept loop ended (its listener closed).
    };

    /// Serves one connection; its flow holds the handler, which holds the registry.
    [[nodiscard]] core::async::Task<void> serveConnection(core::net::EventLoop* loop,
                                                          std::unique_ptr<core::net::ISocket> socket,
                                                          std::shared_ptr<TrackingHandler> handler,
                                                          core::http::HttpServerOptions options)
    {
        co_await core::http::serveHttpConnection(loop, std::move(socket), handler.get(), std::move(options));
    }

    /// Serves an accepted @p socket in a flow of its own; at @p maxConnections held, waits for one to close
    /// before the accept loop accepts again.
    [[nodiscard]] core::async::Task<void> admitted(core::net::EventLoop* loop,
                                                   std::unique_ptr<core::net::ISocket> socket,
                                                   std::shared_ptr<TrackingHandler> handler,
                                                   std::shared_ptr<ConnectionRegistry> registry,
                                                   core::http::HttpServerOptions http,
                                                   uint32_t maxConnections,
                                                   core::async::StopToken closing)
    {
        auto tracked = std::make_unique<TrackedSocket>(std::move(socket), registry);
        loop->spawn(serveConnection(loop, std::move(tracked), std::move(handler), std::move(http)));
        while (registry->connections() >= maxConnections && !closing.stop_requested())
            co_await loop->delay(PollInterval);
    }

    /// Accepts until the listener closes, one connection at a time, each served in a flow of its own; at
    /// options.maxConnections held, waits for one to close before accepting again.
    [[nodiscard]] core::async::Task<void> acceptConnections(core::net::EventLoop* loop,
                                                            core::net::IListener* listener,
                                                            std::shared_ptr<TrackingHandler> handler,
                                                            std::shared_ptr<ConnectionRegistry> registry,
                                                            ServeLifecycleOptions options,
                                                            std::shared_ptr<AcceptState> state)
    {
        auto http = options.http;
        http.admission = nullptr;
        auto const maxConnections = std::max<uint32_t>(options.maxConnections, 1);
        auto const closing = listener->closeToken();
        // The lambda is no coroutine: it hands every value to admitted(), whose frame owns its copies.
        auto onAccepted = [loop, handler, registry, http, maxConnections, closing](
                              std::unique_ptr<core::net::ISocket> socket) {
            return admitted(loop, std::move(socket), handler, registry, http, maxConnections, closing);
        };
        co_await core::net::acceptLoop(loop,
                                       listener,
                                       options.http.reporting,
                                       core::net::ConnectionFlow::Awaited,
                                       std::move(onAccepted));
        state->isDone = true;
    }

    /// Waits until @p done holds or @p deadline passes. @return Whether it held.
    template <typename Predicate>
    [[nodiscard]] core::async::Task<bool> waitUntil(core::net::EventLoop* loop,
                                                    Predicate done,
                                                    core::platform::SteadyTimePoint deadline)
    {
        while (!done())
        {
            if (loop->clock().now() >= deadline)
                co_return false;
            co_await loop->delay(PollInterval);
        }
        co_return true;
    }
} // namespace

core::async::Task<ServeEnd> serveUntilTerminated(core::net::EventLoop* loop,
                                                 core::net::IListener* listener,
                                                 core::http::IHttpHandler* handler,
                                                 core::net::ITerminationRequests* termination,
                                                 ServeLifecycleOptions options)
{
    auto const drainTimeout = options.drainTimeout;
    auto* const stores = options.stores;
    auto registry = std::make_shared<ConnectionRegistry>();
    auto const tracking = std::make_shared<TrackingHandler>(*handler, registry);
    auto accepting = std::make_shared<AcceptState>();
    loop->spawn(acceptConnections(loop, listener, tracking, registry, std::move(options), accepting));

    auto const asked = co_await termination->waitForRequest();
    auto end = ServeEnd { .request = asked.value_or(core::net::TerminationRequest::Interrupt) };
    auto const deadline = loop->clock().now() + drainTimeout;
    if (stores != nullptr)
        stores->drainWithin(drainTimeout);
    listener->close();
    end.closedIdle = registry->drain();
    // The one end of the serve, drained or not: nothing is left that uses what it was lent.
    auto const isOver = [&registry, &accepting, stores] {
        return accepting->isDone && registry->connections() == 0 && registry->inFlight() == 0
               && (stores == nullptr || stores->count() == 0);
    };
    if (!co_await waitUntil(loop, isOver, deadline))
    {
        // The connections first: a request refused or a store ended before would answer on its own.
        end.closedAtTimeout = registry->closeAll();
        if (stores != nullptr)
            stores->end();
        // No deadline: a closed connection and an interrupted store end by themselves, and returning before
        // they did would leave them what the caller destroys next.
        while (!isOver())
            co_await loop->delay(PollInterval);
    }
    if (stores != nullptr)
        end.interrupted = stores->interrupted();
    co_return end;
}

std::expected<ListenAddress, std::string> parseListenAddress(std::string_view text)
{
    auto const colon = text.rfind(':');
    if (colon == std::string_view::npos)
        return std::unexpected { std::format("'{}' is not ADDRESS:PORT", text) };
    auto host = text.substr(0, colon);
    if (host.starts_with('['))
    {
        if (!host.ends_with(']'))
            return std::unexpected { std::format("'{}': an IPv6 address is closed by ]", text) };
        host = host.substr(1, host.size() - 2);
    }
    if (!wasi::policy::parseIpAddress(host))
        return std::unexpected { std::format("'{}' is not an IP address", host) };
    auto const portText = text.substr(colon + 1);
    auto port = uint32_t { 0 };
    auto const [end, error] = std::from_chars(portText.data(), portText.data() + portText.size(), port);
    if (portText.empty() || error != std::errc {} || end != portText.data() + portText.size()
        || port > 65'535)
        return std::unexpected { std::format("'{}' is not a port (0 to 65535)", portText) };
    return ListenAddress { .host = std::string { host }, .port = static_cast<uint16_t>(port) };
}

std::expected<uint64_t, std::string> parseByteSize(std::string_view text)
{
    auto count = uint64_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
    auto const unit = text.substr(static_cast<std::size_t>(end - text.data()));
    auto const row = std::ranges::find(ByteUnitRows, unit, &ByteUnitRow::suffix);
    if (end == text.data() || error != std::errc {} || row == ByteUnitRows.end())
        return std::unexpected { std::format("'{}' is not a size: a count and B, KiB, MiB or GiB", text) };
    if (count > MaxByteSize / row->bytes)
        return std::unexpected { std::format("'{}' is too large", text) };
    return count * row->bytes;
}

std::expected<std::chrono::milliseconds, std::string> parseDuration(std::string_view text)
{
    auto count = uint64_t { 0 };
    auto const [end, error] = std::from_chars(text.data(), text.data() + text.size(), count);
    auto const unit = text.substr(static_cast<std::size_t>(end - text.data()));
    auto const row = std::ranges::find(DurationUnitRows, unit, &DurationUnitRow::suffix);
    if (end == text.data() || error != std::errc {} || row == DurationUnitRows.end())
        return std::unexpected { std::format("'{}' is not a duration: a count and ms, s or m", text) };
    if (count > MaxDurationMilliseconds / row->milliseconds)
        return std::unexpected { std::format("'{}' is too long", text) };
    return std::chrono::milliseconds { static_cast<std::chrono::milliseconds::rep>(count
                                                                                   * row->milliseconds) };
}

std::expected<ServeLifecycleOptions, std::string> serveLifecycleOptionsFrom(VerbArguments const& arguments)
{
    auto options = ServeLifecycleOptions {};
    auto const connections = arguments.value(VerbOption::MaxConnections);
    auto const [end, error] =
        std::from_chars(connections.data(), connections.data() + connections.size(), options.maxConnections);
    if (connections.empty() || error != std::errc {} || end != connections.data() + connections.size()
        || options.maxConnections == 0)
        return std::unexpected { std::format("--max-connections {}: not a count of at least 1",
                                             connections) };
    auto const drain = parseDuration(arguments.value(VerbOption::DrainTimeout));
    if (!drain)
        return std::unexpected { std::format("--drain-timeout {}", drain.error()) };
    options.drainTimeout = *drain;
    return options;
}

} // namespace isoline::cli
