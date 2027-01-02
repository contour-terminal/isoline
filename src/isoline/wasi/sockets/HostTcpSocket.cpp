// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/sockets/HostTcpSocket.hpp>

#include <core/net/AcceptPolicy.hpp>
#include <core/net/SocketAddress.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <expected>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/SlotQueue.hpp>
#include <isoline/wasi/WasiContext.hpp>
#include <isoline/wasi/sockets/Addresses.hpp>
#include <isoline/wasi/sockets/ErrorMapping.hpp>
#include <isoline/wasi/sockets/HostUdpSocket.hpp>
#include <isoline/wasi/sockets/SocketOptions.hpp>

namespace isoline::wasi::sockets
{

namespace
{
    namespace types = generated::sockets::types;
    namespace api = component::api;
    using core::net::AddressFamily;
    using Unit = typed::Unit;
    using SocketOwn = typed::Own<types::ITcpSocket>;

    /// What a fallible function without a value answers.
    using UnitAnswer = std::expected<Unit, types::ErrorCode>;

    /// How long the accept coroutine waits before it accepts again, after the process or the system ran out
    /// of something (core-cpp's AcceptDisposition::Exhausted) or a failure nothing classified.
    constexpr auto AcceptBackoff = std::chrono::milliseconds { 10 };

    /// @return The error-code of @p error, without words.
    [[nodiscard]] types::ErrorCode codeOf(SocketError error)
    {
        return socketErrorCodeOf(error);
    }

    /// @return Ok, or the error-code of @p result's failure.
    [[nodiscard]] UnitAnswer unitOf(std::expected<void, core::net::NetError> const& result)
    {
        if (!result)
            return std::unexpected { socketErrorCodeOf(result.error()) };
        return Unit {};
    }

    /// The failure of a call the host had no memory for.
    [[nodiscard]] isoline::api::HostFailure outOfMemory() noexcept
    // uncovered-begin(out-of-memory)
    {
        return hostFailure(WasiHostFailure::HostMemoryExhausted);
    }
    // uncovered-end(out-of-memory)

    /// The failure of a call whose stream or future the store refused.
    [[nodiscard]] isoline::api::HostFailure endRefused() noexcept
    // uncovered-begin(store-refused-end)
    {
        return hostFailure(WasiHostFailure::HostEndRefused);
    }
    // uncovered-end(store-refused-end)

    /// What the pumps of a connection's streams count against.
    [[nodiscard]] PumpBudget<types::ErrorCode> budgetOf(typed::HostCall& call)
    {
        return PumpBudget<types::ErrorCode> { .bytes = call.state<WasiContext>().streamBytes(),
                                              .refused = codeOf(SocketError::OutOfMemory) };
    }

    /// Reads the connection into the guest's receive stream: a chunk per demand (Pump.hpp), the end at the
    /// peer's FIN.
    class TcpSource final: public IByteSource<types::ErrorCode>
    {
      public:
        explicit TcpSource(std::shared_ptr<core::net::ISocket> socket) noexcept: _socket { std::move(socket) }
        {
        }

        [[nodiscard]] core::async::Task<std::expected<ByteChunk, types::ErrorCode>> read(
            std::size_t maxBytes) override
        {
            auto const socket = _socket;
            auto bytes = std::vector<std::byte>(maxBytes);
            auto const count = co_await socket->read(bytes);
            if (!count && count.error().code != core::net::NetErrorCode::Eof)
                co_return std::unexpected { socketErrorCodeOf(count.error()) };
            bytes.resize(count.value_or(0));
            auto const end = bytes.empty() ? ChunkEnd::Reached : ChunkEnd::More;
            co_return ByteChunk { .bytes = std::move(bytes), .end = end };
        }

        /// receive is called once ever, so nothing reads on: what the guest left is discarded, as a
        /// `shutdown(SHUT_RD)` discards the receive queue (WIT).
        void unread(std::vector<std::byte> /*bytes*/) noexcept override {}

        /// A read waits until the peer sends or closes: it is retired, so that the pump ends and its share
        /// of the connection goes now.
        void abandon() noexcept override { _socket->cancelRead(); }

      private:
        std::shared_ptr<core::net::ISocket> _socket;
    };

    /// Writes the guest's send stream into the connection, each chunk through; at the stream's end, shuts the
    /// write side down (the FIN, WIT).
    class TcpSink final: public IByteSink<types::ErrorCode>
    {
      public:
        explicit TcpSink(std::shared_ptr<core::net::ISocket> socket) noexcept: _socket { std::move(socket) }
        {
        }

        [[nodiscard]] core::async::Task<std::expected<std::size_t, types::ErrorCode>> write(
            HeldBytes chunk) override
        {
            auto const socket = _socket;
            auto const written = co_await socket->write(chunk.bytes);
            if (!written)
                co_return std::unexpected { socketErrorCodeOf(written.error()) };
            co_return *written;
        }

        [[nodiscard]] core::async::Task<std::expected<void, types::ErrorCode>> finish() override
        {
            auto const socket = _socket;
            auto const shut = co_await socket->shutdownWrite();
            if (!shut)
                co_return std::unexpected { socketErrorCodeOf(shut.error()) }; // uncovered(shutdown-refused)
            co_return std::expected<void, types::ErrorCode> {};
        }

      private:
        std::shared_ptr<core::net::ISocket> _socket;
    };

    /// Calls @p function with the object a socket's options are now asked of: the connection, the listener,
    /// or the unconnected socket.
    template <typename Function>
    [[nodiscard]] auto withOptionObject(TcpCore& core, Function&& function)
    {
        if (core.connection)
            return std::forward<Function>(function)(*core.connection);
        if (core.listener)
            return std::forward<Function>(function)(*core.listener->listener());
        return std::forward<Function>(function)(*core.unconnected);
    }

    /// Whether @p core's state admits the option function @p prefix of @p row (`get-`, `set-`).
    [[nodiscard]] bool admitsOption(TcpCore const& core, std::string_view prefix, WitOptionRow const& row)
    {
        return admits(std::string { prefix } + std::string { row.stem }, core.state);
    }

    /// Reads @p stem's option of @p core as @p Value, saturated to its range.
    template <typename Value>
    [[nodiscard]] std::expected<Value, types::ErrorCode> getOption(TcpCore& core, std::string_view stem)
    {
        auto const& row = optionRow(TcpOptionRows, stem);
        if (!admitsOption(core, "get-", row))
            return std::unexpected { codeOf(SocketError::InvalidState) };
        return withOptionObject(core, [&row](auto const& object) { return readOption(object, row); })
            .transform([](uint64_t value) {
                return static_cast<Value>(
                    std::min<uint64_t>(value, static_cast<uint64_t>(std::numeric_limits<Value>::max())));
            });
    }

    /// Sets @p stem's option of @p core to @p value.
    [[nodiscard]] UnitAnswer setOption(TcpCore& core, std::string_view stem, uint64_t value)
    {
        auto const& row = optionRow(TcpOptionRows, stem);
        if (!admitsOption(core, "set-", row))
            return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
        auto set =
            withOptionObject(core, [&row, value](auto& object) { return writeOption(object, row, value); });
        if (!set)
            return UnitAnswer { std::unexpect, std::move(set.error()) };
        return Unit {};
    }

    /// The connection of @p core, shared with the core: the core, and its place in the socket quota, live as
    /// long as the stream that holds it.
    [[nodiscard]] std::shared_ptr<core::net::ISocket> sharedConnection(std::shared_ptr<TcpCore> const& core)
    {
        return std::shared_ptr<core::net::ISocket> { core, core->connection.get() };
    }

    /// The listener's share of @p core, shared with the core, as sharedConnection().
    [[nodiscard]] std::shared_ptr<ListenerShare> sharedListener(std::shared_ptr<TcpCore> const& core)
    {
        return std::shared_ptr<ListenerShare> { core, core->listener.get() };
    }

    /// A failed connect leaves the socket Closed; so does one cancelled (its subtask's stop) while in flight.
    class ConnectAttempt
    {
      public:
        explicit ConnectAttempt(std::shared_ptr<TcpCore> core) noexcept: _core { std::move(core) } {}
        ConnectAttempt(ConnectAttempt const&) = delete;
        ConnectAttempt& operator=(ConnectAttempt const&) = delete;
        ConnectAttempt(ConnectAttempt&&) = delete;
        ConnectAttempt& operator=(ConnectAttempt&&) = delete;
        ~ConnectAttempt()
        {
            if (_core->state != TcpState::Connecting)
                return;
            _core->state = TcpState::Closed;
            _core->unconnected.reset();
        }

      private:
        std::shared_ptr<TcpCore> _core;
    };

    /// What the accept stream shares between the guest's reads (the store's thread) and its coroutine (the
    /// loop's).
    struct AcceptState
    {
        explicit AcceptState(core::net::EventLoop& eventLoop): loop { &eventLoop }, demand { eventLoop } {}

        core::net::EventLoop* loop;                ///< Where the coroutine runs.
        std::mutex mutex;                          ///< Guards everything below but the queue.
        std::shared_ptr<core::net::ISocket> ready; ///< Accepted, not yet taken by the guest; or null.
        detail::PumpPhase phase = detail::PumpPhase::Running; ///< Ended: the listener is gone.
        std::optional<api::Waker> streamWaker;                ///< The guest's read waiting for a connection.
        detail::SourceRead read = detail::SourceRead::Idle;   ///< Whether an accept is wanted or runs.
        SlotQueue<uint8_t> demand;                            ///< An accept is wanted; closed when abandoned.
    };

    /// Asks the accept coroutine for one more connection, unless it was asked already. Under the lock.
    void wantAccept(AcceptState& state)
    {
        if (state.read != detail::SourceRead::Idle)
            return; // uncovered(accept-read-cancelled)
        state.read = detail::SourceRead::Wanted;
        state.demand.push(uint8_t { 1 });
    }

    /// The accept coroutine: one accept per demand, until the listener closes (its last share went) or the
    /// guest drops the stream. A failure of one connection is skipped, as the WIT's implementors note allows;
    /// the stream stays operational.
    [[nodiscard]] core::async::Task<void> runAccept(std::shared_ptr<AcceptState> state,
                                                    std::shared_ptr<core::net::IListener> listener)
    {
        while (co_await state->demand.pop())
        {
            while (true)
            {
                auto accepted = co_await listener->accept();
                if (accepted)
                {
                    auto const lock = std::scoped_lock { state->mutex };
                    state->read = detail::SourceRead::Idle;
                    if (state->phase != detail::PumpPhase::Running)
                        break; // uncovered(accept-after-drop)
                    state->ready = std::move(*accepted);
                    if (auto const& waker = state->streamWaker)
                        waker->wake();
                    break;
                }
                auto const disposition = core::net::acceptDispositionOf(accepted.error().code);
                if (disposition == core::net::AcceptDisposition::Closed
                    || disposition == core::net::AcceptDisposition::Dead) // uncovered(accept-failed)
                {
                    auto const lock = std::scoped_lock { state->mutex };
                    if (state->phase == detail::PumpPhase::Running)
                        state->phase = detail::PumpPhase::Ended; // uncovered(accept-failed)
                    if (auto const& waker = state->streamWaker)
                        waker->wake(); // uncovered(accept-failed)
                    co_return;
                }
                // uncovered-begin(accept-failed)
                if (disposition == core::net::AcceptDisposition::Exhausted
                    || disposition == core::net::AcceptDisposition::Unclassified)
                    co_await state->loop->delay(AcceptBackoff);
            }
            // uncovered-end(accept-failed)
        }
    }

    /// The guest's accept stream: each connection the coroutine accepted becomes a Connected tcp-socket of
    /// the reading context, counted against its socket quota (a connection beyond it is closed and skipped).
    /// It holds a share of the listener through the socket's core (and with it the socket's place in the
    /// quota), the socket handle another.
    class AcceptProducer final: public api::IStreamProducer<SocketOwn>
    {
      public:
        AcceptProducer(std::shared_ptr<AcceptState> state,
                       std::shared_ptr<ListenerShare> listener,
                       SocketEnvironment environment,
                       AddressFamily family) noexcept:
            _state { std::move(state) },
            _listener { std::move(listener) },
            _environment { std::move(environment) },
            _family { family }
        {
        }
        AcceptProducer(AcceptProducer const&) = delete;
        AcceptProducer& operator=(AcceptProducer const&) = delete;
        AcceptProducer(AcceptProducer&&) = delete;
        AcceptProducer& operator=(AcceptProducer&&) = delete;

        /// The guest dropped the stream (or the store ended): the coroutine stops at its next demand.
        ~AcceptProducer() override
        {
            auto const lock = std::scoped_lock { _state->mutex };
            _state->phase = detail::PumpPhase::Abandoned;
            _state->streamWaker.reset();
            _state->ready.reset();
            _state->demand.close();
        }

        [[nodiscard]] std::expected<api::Progress, isoline::runtime::HostFailure> produce(
            api::HostComponentContext& context,
            api::Destination<SocketOwn>& destination,
            api::Finish finish,
            api::Waker const& waker) noexcept override
        {
            try
            {
                auto const lock = std::scoped_lock { _state->mutex };
                if (finish == api::Finish::Yes)
                { // uncovered(accept-read-cancelled)
                    // uncovered-begin(accept-read-cancelled)
                    _state->streamWaker.reset();
                    return api::Progress::Cancelled;
                }
                // uncovered-end(accept-read-cancelled)
                if (!_owned.empty() || _state->ready != nullptr)
                {
                    if (destination.remaining() == 0)
                        return api::Progress::Completed; // uncovered(accept-read-of-none)
                    if (_owned.empty())
                    {
                        auto adopted = adopt(context);
                        if (!adopted)
                            return std::unexpected { adopted.error() }; // uncovered(store-refused-own)
                    }
                    if (!_owned.empty())
                    {
                        if (destination.write(std::span<SocketOwn> { _owned }).value_or(0) > 0)
                            _owned.clear();
                        return api::Progress::Completed;
                    }
                }
                if (_state->phase != detail::PumpPhase::Running)
                    return api::Progress::Dropped; // uncovered(accept-failed)
                _state->streamWaker = waker;
                wantAccept(*_state);
                return api::Progress::Pending;
            }
            catch (std::bad_alloc const&)
            {
                // uncovered-begin(out-of-memory)
                return std::unexpected { outOfMemory() };
            }
            // uncovered-end(out-of-memory)
        }

      private:
        /// Makes the accepted connection the guest's, unless its context holds every socket it may
        /// (then the connection closes, skipped). Under the lock.
        /// @return Nothing; or the store's refusal of the object.
        [[nodiscard]] typed::HostResult<void> adopt(api::HostComponentContext& context)
        {
            auto connection = std::exchange(_state->ready, nullptr);
            auto call = typed::HostCall { context };
            auto place =
                enterQuota(_environment.sockets, &call.state<WasiContext>(), _environment.limits.maxSockets);
            if (place == nullptr)
                return {};
            auto own = call.adopt<types::ITcpSocket>(
                _environment.types->socketsTypesTcpSocket,
                std::make_unique<HostTcpSocket>(
                    _family, std::move(connection), _environment, std::move(place)));
            if (!own)
                return std::unexpected { own.error() }; // uncovered(store-refused-own)
            _owned.push_back(std::move(*own));
            return {};
        }

        std::shared_ptr<AcceptState> _state;
        std::shared_ptr<ListenerShare> _listener;
        SocketEnvironment _environment;
        AddressFamily _family;
        std::vector<SocketOwn> _owned; ///< Adopted, not yet taken by the guest (its write trapped).
    };
} // namespace

SocketEnvironment socketEnvironment(WasiServices const& services,
                                    WasiLimits const& limits,
                                    generated::ResourceTypes const& types)
{
    return SocketEnvironment { .loop = &services.loop,
                               .factory = &services.sockets,
                               .types = &types,
                               .limits = limits,
                               .sockets = std::make_shared<ContextQuota>() };
}

HostTcpSocket::HostTcpSocket(AddressFamily family,
                             std::shared_ptr<core::net::ITcpSocket> socket,
                             SocketEnvironment environment,
                             std::unique_ptr<QuotaPlace> place):
    _core { std::make_shared<TcpCore>(
        TcpCore { .family = family,
                  .state = TcpState::Unbound,
                  .unconnected = std::move(socket),
                  .connection = nullptr,
                  .listener = nullptr,
                  .backlog = std::min(DefaultListenBacklog, environment.limits.maxListenBacklog),
                  .send = StreamUse::Unused,
                  .receive = StreamUse::Unused,
                  .place = std::move(place) }) },
    _environment { std::move(environment) }
{
}

HostTcpSocket::HostTcpSocket(AddressFamily family,
                             std::shared_ptr<core::net::ISocket> accepted,
                             SocketEnvironment environment,
                             std::unique_ptr<QuotaPlace> place):
    _core { std::make_shared<TcpCore>(TcpCore { .family = family,
                                                .state = TcpState::Connected,
                                                .unconnected = nullptr,
                                                .connection = std::move(accepted),
                                                .listener = nullptr,
                                                .backlog = DefaultListenBacklog,
                                                .send = StreamUse::Unused,
                                                .receive = StreamUse::Unused,
                                                .place = std::move(place) }) },
    _environment { std::move(environment) }
{
}

typed::HostResult<UnitAnswer> HostTcpSocket::bind(typed::HostCall& /*call*/,
                                                  types::IpSocketAddress localAddress) noexcept
{
    if (!admits("bind", _core->state))
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    auto const address = addressOf(localAddress);
    if (!checkAddress(AddressUse::TcpBind, _core->family, address))
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
    auto bound = unitOf(_core->unconnected->bind(core::net::toEndpoint(address)));
    if (bound)
        _core->state = TcpState::Bound;
    return bound;
}

core::async::Task<typed::HostResult<UnitAnswer>> HostTcpSocket::connect(typed::HostCall /*call*/,
                                                                        types::IpSocketAddress remoteAddress)
{
    // The core is shared: the socket may be dropped while the connect is in flight.
    auto const core = _core;
    if (!admits("connect", core->state))
        co_return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    auto const address = addressOf(remoteAddress);
    if (!checkAddress(AddressUse::TcpRemote, core->family, address))
        co_return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
    auto const socket = core->unconnected;
    core->state = TcpState::Connecting;
    auto const attempt = ConnectAttempt { core };
    // The task is made in a statement of its own, so that the endpoint temporary is gone before the
    // `co_await`: MSVC at /O2 cannot emit a symmetric transfer's tail call with a destructor still pending in
    // the awaiting full-expression (C4737, which /WX makes fatal; core-cpp's ReadinessDial.cpp says the
    // same).
    auto connecting = socket->connect(core::net::toEndpoint(address));
    auto connected = co_await std::move(connecting);
    if (!connected)
        co_return UnitAnswer { std::unexpect, socketErrorCodeOf(connected.error()) };
    core->connection = std::shared_ptr<core::net::ISocket> { std::move(*connected) };
    core->unconnected.reset();
    core->state = TcpState::Connected;
    co_return Unit {};
}

typed::HostResult<std::expected<api::HostStream<SocketOwn>, types::ErrorCode>> HostTcpSocket::listen(
    typed::HostCall& call) noexcept
{
    using Answer = std::expected<api::HostStream<SocketOwn>, types::ErrorCode>;
    if (!admits("listen", _core->state))
        return Answer { std::unexpect, codeOf(SocketError::InvalidState) };
    try
    {
        // An unbound socket is bound by the policed socket, checked as ImplicitBindRows says (D2).
        auto listening = _core->unconnected->listen(_core->backlog);
        if (!listening)
        {
            if (_core->unconnected->localEndpoint())
                _core->state = TcpState::Bound;
            return Answer { std::unexpect, socketErrorCodeOf(listening.error()) };
        }
        auto const listener = std::shared_ptr<core::net::IListener> { std::move(*listening) };
        _core->unconnected.reset();
        _core->listener = std::make_shared<ListenerShare>(listener);
        _core->state = TcpState::Listening;
        auto state = std::make_shared<AcceptState>(*_environment.loop);
        auto stream = api::HostStream<SocketOwn>::create(
            call.context().store(),
            std::make_shared<AcceptProducer>(state, sharedListener(_core), _environment, _core->family));
        if (!stream)
            return std::unexpected { endRefused() }; // uncovered(store-refused-end)
        detail::spawnOn(*_environment.loop, runAccept(std::move(state), listener));
        return Answer { std::move(*stream) };
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { outOfMemory() };
    }
    // uncovered-end(out-of-memory)
}

typed::HostResult<api::HostFuture<UnitAnswer>> HostTcpSocket::send(
    typed::HostCall& call, api::typed::PassedStream<uint8_t> data) noexcept
{
    try
    {
        auto& store = call.context().store();
        // "invalid-state: The socket is not in the connected state. / send has already been called on this
        // socket." (WIT) The guest's stream is dropped with the call.
        if (!admits("send", _core->state) || std::exchange(_core->send, StreamUse::Used) == StreamUse::Used)
        {
            auto failed =
                failedFuture<types::ErrorCode>(store, *_environment.loop, codeOf(SocketError::InvalidState));
            if (!failed)
                return std::unexpected { endRefused() }; // uncovered(store-refused-end)
            return std::move(*failed);
        }
        auto future = pumpFromGuest<types::ErrorCode>(store,
                                                      *_environment.loop,
                                                      data,
                                                      std::make_shared<TcpSink>(sharedConnection(_core)),
                                                      _environment.limits.maxReadChunk,
                                                      budgetOf(call));
        if (!future)
            return std::unexpected { endRefused() }; // uncovered(store-refused-end)
        return std::move(*future);
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { outOfMemory() };
    }
    // uncovered-end(out-of-memory)
}

typed::HostResult<std::tuple<api::HostStream<uint8_t>, api::HostFuture<UnitAnswer>>> HostTcpSocket::receive(
    typed::HostCall& call) noexcept
{
    try
    {
        auto& store = call.context().store();
        // "receive may be called only once per socket. Subsequent calls return a closed stream and a future
        // resolved to err(invalid-state)." (WIT)
        if (!admits("receive", _core->state)
            || std::exchange(_core->receive, StreamUse::Used) == StreamUse::Used)
        {
            auto failed =
                failedToGuest<types::ErrorCode>(store, *_environment.loop, codeOf(SocketError::InvalidState));
            if (!failed)
                return std::unexpected { endRefused() }; // uncovered(store-refused-end)
            return std::move(*failed);
        }
        auto streams = pumpToGuest<types::ErrorCode>(store,
                                                     *_environment.loop,
                                                     std::make_shared<TcpSource>(sharedConnection(_core)),
                                                     _environment.limits.maxReadChunk,
                                                     budgetOf(call));
        if (!streams)
            return std::unexpected { endRefused() }; // uncovered(store-refused-end)
        return std::move(*streams);
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { outOfMemory() };
    }
    // uncovered-end(out-of-memory)
}

typed::HostResult<std::expected<types::IpSocketAddress, types::ErrorCode>> HostTcpSocket::getLocalAddress(
    typed::HostCall& /*call*/) noexcept
{
    using Answer = std::expected<types::IpSocketAddress, types::ErrorCode>;
    auto const& core = *_core;
    if (!admits("get-local-address", core.state))
        return Answer { std::unexpect, codeOf(SocketError::InvalidState) };
    if (core.connection)
        return witEndpointOf(core.connection->localEndpoint());
    if (core.listener)
        return witEndpointOf(core.listener->listener()->localEndpoint());
    return witEndpointOf(core.unconnected->localEndpoint());
}

typed::HostResult<std::expected<types::IpSocketAddress, types::ErrorCode>> HostTcpSocket::getRemoteAddress(
    typed::HostCall& /*call*/) noexcept
{
    using Answer = std::expected<types::IpSocketAddress, types::ErrorCode>;
    if (!admits("get-remote-address", _core->state))
        return Answer { std::unexpect, codeOf(SocketError::InvalidState) };
    // After a reset or a full close getpeername answers ENOTCONN: invalid-state by the system rows.
    return witEndpointOf(_core->connection->remoteEndpoint());
}

typed::HostResult<bool> HostTcpSocket::getIsListening(typed::HostCall& /*call*/) noexcept
{
    return _core->state == TcpState::Listening;
}

typed::HostResult<types::IpAddressFamily> HostTcpSocket::getAddressFamily(typed::HostCall& /*call*/) noexcept
{
    return witFamilyOf(_core->family);
}

typed::HostResult<UnitAnswer> HostTcpSocket::setListenBacklogSize(typed::HostCall& /*call*/,
                                                                  uint64_t value) noexcept
{
    if (value == 0)
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidArgument) };
    if (!admits("set-listen-backlog-size", _core->state))
        return UnitAnswer { std::unexpect, codeOf(SocketError::InvalidState) };
    // core-cpp takes the backlog at listen only: once listening, the WIT's not-supported (the P13 map).
    if (_core->state == TcpState::Listening)
        return UnitAnswer { std::unexpect, codeOf(SocketError::NotSupported) };
    _core->backlog = static_cast<uint32_t>(std::min<uint64_t>(value, _environment.limits.maxListenBacklog));
    return Unit {};
}

// The options, by TcpOptionRows.

typed::HostResult<std::expected<bool, types::ErrorCode>> HostTcpSocket::getKeepAliveEnabled(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<bool>(*_core, "keep-alive-enabled");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setKeepAliveEnabled(typed::HostCall& /*call*/,
                                                                 bool value) noexcept
{
    return setOption(*_core, "keep-alive-enabled", value ? 1 : 0);
}

typed::HostResult<std::expected<types::Duration, types::ErrorCode>> HostTcpSocket::getKeepAliveIdleTime(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<types::Duration>(*_core, "keep-alive-idle-time");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setKeepAliveIdleTime(typed::HostCall& /*call*/,
                                                                  types::Duration value) noexcept
{
    return setOption(*_core, "keep-alive-idle-time", value);
}

typed::HostResult<std::expected<types::Duration, types::ErrorCode>> HostTcpSocket::getKeepAliveInterval(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<types::Duration>(*_core, "keep-alive-interval");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setKeepAliveInterval(typed::HostCall& /*call*/,
                                                                  types::Duration value) noexcept
{
    return setOption(*_core, "keep-alive-interval", value);
}

typed::HostResult<std::expected<uint32_t, types::ErrorCode>> HostTcpSocket::getKeepAliveCount(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<uint32_t>(*_core, "keep-alive-count");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setKeepAliveCount(typed::HostCall& /*call*/,
                                                               uint32_t value) noexcept
{
    return setOption(*_core, "keep-alive-count", value);
}

typed::HostResult<std::expected<uint8_t, types::ErrorCode>> HostTcpSocket::getHopLimit(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<uint8_t>(*_core, "hop-limit");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setHopLimit(typed::HostCall& /*call*/, uint8_t value) noexcept
{
    return setOption(*_core, "hop-limit", value);
}

typed::HostResult<std::expected<uint64_t, types::ErrorCode>> HostTcpSocket::getReceiveBufferSize(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<uint64_t>(*_core, "receive-buffer-size");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setReceiveBufferSize(typed::HostCall& /*call*/,
                                                                  uint64_t value) noexcept
{
    return setOption(*_core, "receive-buffer-size", value);
}

typed::HostResult<std::expected<uint64_t, types::ErrorCode>> HostTcpSocket::getSendBufferSize(
    typed::HostCall& /*call*/) noexcept
{
    return getOption<uint64_t>(*_core, "send-buffer-size");
}

typed::HostResult<UnitAnswer> HostTcpSocket::setSendBufferSize(typed::HostCall& /*call*/,
                                                               uint64_t value) noexcept
{
    return setOption(*_core, "send-buffer-size", value);
}

typed::HostResult<std::expected<SocketOwn, types::ErrorCode>> HostSockets::tcpSocketCreate(
    typed::HostCall& call, types::IpAddressFamily addressFamily) noexcept
{
    using Answer = std::expected<SocketOwn, types::ErrorCode>;
    try
    {
        auto place =
            enterQuota(_environment.sockets, &call.state<WasiContext>(), _environment.limits.maxSockets);
        if (place == nullptr)
            return Answer { std::unexpect, codeOf(SocketError::OutOfMemory) };
        auto const family = familyOf(addressFamily);
        auto socket = _environment.factory->openTcp(family);
        if (!socket)
            return Answer { std::unexpect, socketErrorCodeOf(socket.error()) };
        return call
            .adopt<types::ITcpSocket>(
                _environment.types->socketsTypesTcpSocket,
                std::make_unique<HostTcpSocket>(family, std::move(*socket), _environment, std::move(place)))
            .transform([](SocketOwn own) { return Answer { std::move(own) }; });
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { outOfMemory() };
    }
    // uncovered-end(out-of-memory)
}

typed::HostResult<std::expected<typed::Own<types::IUdpSocket>, types::ErrorCode>> HostSockets::
    udpSocketCreate(typed::HostCall& call, types::IpAddressFamily addressFamily) noexcept
{
    using Answer = std::expected<typed::Own<types::IUdpSocket>, types::ErrorCode>;
    try
    {
        auto place =
            enterQuota(_environment.sockets, &call.state<WasiContext>(), _environment.limits.maxSockets);
        if (place == nullptr)
            return Answer { std::unexpect, codeOf(SocketError::OutOfMemory) };
        auto const family = familyOf(addressFamily);
        auto socket = _environment.factory->openUdp(family);
        if (!socket)
            return Answer { std::unexpect, socketErrorCodeOf(socket.error()) };
        return call
            .adopt<types::IUdpSocket>(
                _environment.types->socketsTypesUdpSocket,
                std::make_unique<HostUdpSocket>(family, std::move(*socket), _environment, std::move(place)))
            .transform([](typed::Own<types::IUdpSocket> own) { return Answer { std::move(own) }; });
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(out-of-memory)
        return std::unexpected { outOfMemory() };
    }
    // uncovered-end(out-of-memory)
}

} // namespace isoline::wasi::sockets
