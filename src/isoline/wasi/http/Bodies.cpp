// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/http/Bodies.hpp>

#include <core/http/Framing.hpp>

#include <algorithm>
#include <charconv>
#include <new>
#include <string>
#include <string_view>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/WasiContext.hpp>

namespace isoline::wasi::http
{

namespace
{
    namespace api = component::api;
    namespace types = generated::http::types;

    /// Whether @p name is `content-length`, without regard to case.
    [[nodiscard]] bool isContentLength(std::string_view name) noexcept
    {
        constexpr auto ContentLength = std::string_view { "content-length" };
        return name.size() == ContentLength.size()
               && std::ranges::equal(name, ContentLength, [](char a, char b) {
                      return (a >= 'A' && a <= 'Z' ? static_cast<char>(a - 'A' + 'a') : a) == b;
                  });
    }

    /// The internal-error of @p detail.
    [[nodiscard]] ErrorCode internalError(std::string detail)
    {
        auto error = core::http::HttpError {};
        error.code = core::http::HttpErrorCode::InternalError;
        error.detail = std::move(detail);
        return errorCodeOf(error);
    }

    /// The result future a guest reads.
    class BodyResultProducer final: public api::IFutureProducer<BodyResult>
    {
      public:
        explicit BodyResultProducer(std::shared_ptr<BodyResultState> state) noexcept:
            _state { std::move(state) }
        {
        }

        [[nodiscard]] std::expected<std::variant<api::FuturePending, BodyResult, api::FutureCancelled>,
                                    isoline::runtime::HostFailure>
        produce(api::HostComponentContext& /*context*/,
                api::Finish finish,
                api::Waker const& waker) noexcept override
        {
            if (auto value = _state->poll(waker))
                return std::move(*value);
            // uncovered-begin(result-read-early)
            if (finish == api::Finish::Yes)
                return api::FutureCancelled {};
            return api::FuturePending {};
        }
        // uncovered-end(result-read-early)

      private:
        std::shared_ptr<BodyResultState> _state;
    };

    /// The guest's `res` future, resolving a message's result (none: ignored).
    class BodyResultConsumer final: public api::IFutureConsumer<BodyResult>
    {
      public:
        explicit BodyResultConsumer(std::shared_ptr<BodyResultState> state) noexcept:
            _state { std::move(state) }
        {
        }

        [[nodiscard]] std::expected<void, isoline::runtime::HostFailure> consume(
            api::HostComponentContext& /*context*/, BodyResult value) noexcept override
        {
            if (_state != nullptr)
                _state->resolve(std::move(value)); // uncovered(guest-consumes-own-body)
            return {};
        }

      private:
        std::shared_ptr<BodyResultState> _state;
    };

    /// A stream that ends at once: a body of none.
    class EndedProducer final: public api::IStreamProducer<uint8_t>
    {
      public:
        [[nodiscard]] std::expected<api::Progress, isoline::runtime::HostFailure> produce(
            api::HostComponentContext& /*context*/,
            api::Destination<uint8_t>& /*destination*/,
            api::Finish /*finish*/,
            api::Waker const& /*waker*/) noexcept override
        // uncovered-begin(guest-consumes-own-body)
        {
            return api::Progress::Dropped;
        }
        // uncovered-end(guest-consumes-own-body)
    };

    /// The guest's stream's sink: the channel.
    class ChannelSink final: public IByteSink<ErrorCode>
    {
      public:
        explicit ChannelSink(std::shared_ptr<GuestBodyChannel> channel) noexcept:
            _channel { std::move(channel) }
        {
        }

        [[nodiscard]] core::async::Task<std::expected<std::size_t, ErrorCode>> write(HeldBytes chunk) override
        {
            co_return co_await _channel->write(std::move(chunk));
        }

        [[nodiscard]] core::async::Task<std::expected<void, ErrorCode>> finish() override
        {
            _channel->finish();
            co_return std::expected<void, ErrorCode> {};
        }

      private:
        std::shared_ptr<GuestBodyChannel> _channel;
    };

    /// The guest's trailers future, into the channel.
    class TrailersConsumer final: public api::IFutureConsumer<TrailersResult>
    {
      public:
        TrailersConsumer(std::shared_ptr<GuestBodyChannel> channel, api::HostResourceType fieldsType) noexcept
            :
            _channel { std::move(channel) }, _fieldsType { std::move(fieldsType) }
        {
        }

        [[nodiscard]] std::expected<void, isoline::runtime::HostFailure> consume(
            api::HostComponentContext& context, TrailersResult value) noexcept override
        {
            try
            {
                if (!value)
                {
                    _channel->resolveTrailers(std::unexpected { std::move(value.error()) });
                    return {};
                }
                if (!value->has_value())
                {
                    _channel->resolveTrailers(std::optional<FieldsData> {});
                    return {};
                }
                auto call = typed::HostCall { context };
                auto released = call.release<types::IFields>(_fieldsType, **value);
                if (!released)
                    return std::unexpected { released.error() }; // uncovered(own-argument-held)
                // The entries go to the wire: a copy for the channel, uncharged (one per body).
                auto const& data = *dynamic_cast<HostFields const&>(**released).data();
                _channel->resolveTrailers(std::optional<FieldsData> {
                    FieldsData { .entries = data.entries, .bytes = data.bytes } });
                return {};
            }
            catch (std::bad_alloc const&)
            {
                // uncovered-begin(out-of-memory)
                return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
            }
            // uncovered-end(out-of-memory)
        }

      private:
        std::shared_ptr<GuestBodyChannel> _channel;
        api::HostResourceType _fieldsType;
    };

    /// An incoming body's trailers future: immutable fields, adopted when the guest reads them.
    class IncomingTrailersProducer final: public api::IFutureProducer<TrailersResult>
    {
      public:
        IncomingTrailersProducer(std::shared_ptr<IncomingTrailersState> state,
                                 FieldsEnvironment environment) noexcept:
            _state { std::move(state) }, _environment { std::move(environment) }
        {
        }

        [[nodiscard]] std::expected<std::variant<api::FuturePending, TrailersResult, api::FutureCancelled>,
                                    isoline::runtime::HostFailure>
        produce(api::HostComponentContext& context,
                api::Finish finish,
                api::Waker const& waker) noexcept override
        {
            try
            {
                auto outcome = _state->poll(waker);
                if (!outcome)
                { // uncovered(trailers-read-early)
                    // uncovered-begin(trailers-read-early)
                    if (finish == api::Finish::Yes)
                        return api::FutureCancelled {};
                    return api::FuturePending {};
                }
                // uncovered-end(trailers-read-early)
                if (!*outcome)
                    // uncovered-begin(trailers-failed-read)
                    return TrailersResult { std::unexpect, std::move(outcome->error()) };
                // uncovered-end(trailers-failed-read)
                if ((*outcome)->entries().empty())
                    return TrailersResult { std::optional<typed::Own<types::IFields>> {} };
                auto call = typed::HostCall { context };
                auto trailers =
                    chargedFieldsData(fieldsDataOf(**outcome), call.state<WasiContext>().httpBytes());
                if (trailers == nullptr)
                    return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
                auto own = call.adopt<types::IFields>(
                    _environment.type,
                    std::make_unique<HostFields>(
                        std::move(trailers), FieldsMutability::Immutable, _environment));
                if (!own)
                    return std::unexpected { own.error() }; // uncovered(store-refused-own)
                return TrailersResult { std::optional<typed::Own<types::IFields>> { std::move(*own) } };
            }
            catch (std::bad_alloc const&)
            {
                // uncovered-begin(out-of-memory)
                return std::unexpected { hostFailure(WasiHostFailure::HostMemoryExhausted) };
            }
            // uncovered-end(out-of-memory)
        }

      private:
        std::shared_ptr<IncomingTrailersState> _state;
        FieldsEnvironment _environment;
    };

    /// Pipes the guest's @p res future into @p state (none: ignored).
    [[nodiscard]] std::expected<void, api::ComponentCallError> pipeResult(
        api::ComponentStore& store,
        typed::PassedFuture<BodyResult> const& res,
        std::shared_ptr<BodyResultState> state)
    {
        auto future = api::HostFuture<BodyResult>::adopt(store, res.value());
        if (!future)
            return std::unexpected { std::move(future.error()) }; // uncovered(store-refused-end)
        return api::HostFuture<BodyResult>::pipe(*future,
                                                 std::make_shared<BodyResultConsumer>(std::move(state)));
    }
} // namespace

std::optional<uint64_t> declaredLength(FieldsData const& headers)
{
    auto length = std::optional<uint64_t> {};
    for (auto const& entry: headers.entries)
    {
        if (!isContentLength(entry.name))
            continue;
        auto value = uint64_t { 0 };
        // The value as a head carries it: its optional whitespace (RFC 9110 section 5.5) trimmed, as the
        // field is sent, never the reason to drop the length.
        auto const text = wireValueOf(entry.value);
        auto const* const first = text.data();
        auto const* const last = first + text.size();
        auto const [end, error] = std::from_chars(first, last, value);
        if (text.empty() || error != std::errc {} || end != last || (length && *length != value))
            return std::nullopt;
        length = value;
    }
    return length;
}

core::http::Fields headFieldsOf(FieldsData const& headers)
{
    auto fields = core::http::Fields {};
    for (auto const& entry: headers.entries)
        if (!core::http::isFramingField(entry.name) && !isForbiddenField(entry.name))
            std::ignore = fields.append(entry.name, wireValueOf(entry.value));
    return fields;
}

// ----- the result future -----

void BodyResultState::resolve(BodyResult value)
{
    auto const lock = std::scoped_lock { _mutex };
    if (_value)
        return;
    _value = std::move(value);
    if (_waker)
        _waker->wake();
}

std::optional<BodyResult> BodyResultState::poll(component::api::Waker const& waker)
{
    auto const lock = std::scoped_lock { _mutex };
    if (!_value)
        _waker = waker;
    return _value;
}

std::optional<BodyResult> BodyResultState::peek()
{
    auto const lock = std::scoped_lock { _mutex };
    return _value;
}

PendingBodyResult& PendingBodyResult::operator=(PendingBodyResult&& other) noexcept
{
    if (this != &other)
    {
        if (_state != nullptr)
            _state->resolve(typed::Unit {});
        _state = std::move(other._state);
    }
    return *this;
}

PendingBodyResult::~PendingBodyResult()
{
    if (_state != nullptr)
        _state->resolve(typed::Unit {});
}

std::expected<component::api::HostFuture<BodyResult>, component::api::ComponentCallError> bodyResultFuture(
    component::api::ComponentStore& store, std::shared_ptr<BodyResultState> state)
{
    return api::HostFuture<BodyResult>::create(store, std::make_shared<BodyResultProducer>(std::move(state)));
}

// ----- the channel -----

GuestBodyChannel::GuestBodyChannel(core::net::EventLoop& loop):
    _chunks { loop }, _taken { loop }, _trailers { loop }
{
}

core::async::Task<std::expected<std::size_t, ErrorCode>> GuestBodyChannel::write(HeldBytes chunk)
{
    auto const size = chunk.bytes.size();
    _chunks.push(std::move(chunk));
    if (!co_await _taken.pop())
        co_return std::unexpected { internalError("the body's connection went away") };
    co_return size;
}

void GuestBodyChannel::finish()
{
    _chunks.push(HeldBytes {});
}

void GuestBodyChannel::resolveTrailers(Trailers trailers)
{
    _trailers.push(std::move(trailers));
}

core::async::Task<std::optional<HeldBytes>> GuestBodyChannel::next()
{
    auto chunk = co_await _chunks.pop();
    if (chunk && !chunk->bytes.empty())
        _taken.push(uint8_t { 1 });
    co_return chunk;
}

core::async::Task<std::optional<GuestBodyChannel::Trailers>> GuestBodyChannel::trailers()
{
    co_return co_await _trailers.pop();
}

void GuestBodyChannel::close()
{
    _chunks.close();
    _taken.close();
    _trailers.close();
}

// ----- the guest's body as a source -----

GuestBodySource::GuestBodySource(std::shared_ptr<GuestBodyChannel> channel,
                                 std::optional<uint64_t> knownLength,
                                 BodyOf of):
    _channel { std::move(channel) }, _knownLength { knownLength }, _of { of }
{
}

GuestBodySource::~GuestBodySource()
{
    _channel->close();
}

core::http::TrailerIntent GuestBodySource::trailerIntent() const noexcept
{
    return _knownLength ? core::http::TrailerIntent::None : core::http::TrailerIntent::Possible;
}

core::http::HttpError GuestBodySource::sizeError(uint64_t size) const
{
    auto error = core::http::HttpError {};
    error.code = _of == BodyOf::Request ? core::http::HttpErrorCode::RequestBodySize
                                        : core::http::HttpErrorCode::ResponseBodySize;
    error.size = size;
    return error;
}

core::async::Task<core::http::HttpResult<core::http::BodyChunk>> GuestBodySource::next()
{
    // The connection asks for the next chunk once the last one is written.
    _charged = {};
    auto chunk = co_await _channel->next();
    if (!chunk)
        co_return std::unexpected { httpErrorOf(internalError("the guest's body went away")) };
    if (chunk->bytes.empty())
    {
        if (_knownLength && *_knownLength != _sent)
            co_return std::unexpected { sizeError(_sent) };
        co_return core::http::BodyChunk { .bytes = {}, .end = core::http::BodyEnd::Reached };
    }
    _sent += chunk->bytes.size();
    if (_knownLength && _sent > *_knownLength)
        co_return std::unexpected { sizeError(_sent) };
    auto bytes = std::exchange(chunk->bytes, {});
    _charged = std::move(*chunk);
    co_return core::http::BodyChunk { .bytes = std::move(bytes), .end = core::http::BodyEnd::More };
}

core::async::Task<core::http::HttpResult<core::http::Fields>> GuestBodySource::trailers()
{
    auto trailers = co_await _channel->trailers();
    if (!trailers)
        co_return std::unexpected { httpErrorOf(internalError("the guest's trailers went away")) };
    if (!*trailers)
        co_return std::unexpected { httpErrorOf(trailers->error()) };
    if (!**trailers)
        co_return core::http::Fields {};
    co_return headFieldsOf(***trailers);
}

core::async::Task<core::http::HttpResult<core::http::BodyChunk>> IncomingBodySource::next()
{
    _charged = {};
    if (_reserve == nullptr)
        co_return std::unexpected { httpErrorOf(internalError("the store's streams hold too many bytes")) };
    auto room = roomForChunk(_reserve, _maxChunk);
    auto chunk = co_await _reader->read(room.bytes);
    if (!chunk)
        co_return std::unexpected { std::move(chunk.error()) };
    _charged = heldIn(std::move(room), std::move(chunk->bytes));
    chunk->bytes = std::exchange(_charged.bytes, {});
    co_return std::move(*chunk);
}

std::expected<BodyFeed, component::api::ComponentCallError> feedChannel(
    core::net::EventLoop& loop,
    GuestBody& body,
    std::shared_ptr<GuestBodyChannel> channel,
    component::api::HostResourceType const& fieldsType,
    std::size_t maxChunk,
    std::shared_ptr<HostByteBudget> budget)
{
    auto reserve = body.contents ? reservePump(std::move(budget), BodyHeldBytes) : nullptr;
    if (body.contents && reserve == nullptr)
    {
        channel->close();
        return BodyFeed::Refused;
    }
    if (auto piped = api::HostFuture<TrailersResult>::pipe(
            body.trailers, std::make_shared<TrailersConsumer>(channel, fieldsType));
        !piped)
        return std::unexpected { std::move(piped.error()) }; // uncovered(store-refused-end)
    if (!body.contents)
    {
        channel->finish();
        return BodyFeed::Started;
    }
    auto state = std::make_shared<wasi::detail::FromGuestState<ErrorCode>>(loop);
    if (auto piped =
            api::HostStream<uint8_t>::pipe(*body.contents,
                                           std::make_shared<wasi::detail::FromGuestConsumer<ErrorCode>>(
                                               state, reserve, std::max<std::size_t>(maxChunk, 1)));
        !piped)
        return std::unexpected { std::move(piped.error()) }; // uncovered(store-refused-end)
    wasi::detail::spawnOn(loop,
                          wasi::detail::runFromGuest<ErrorCode>(
                              state, std::make_shared<ChannelSink>(std::move(channel)), std::move(reserve)));
    return BodyFeed::Started;
}

// ----- an incoming body -----

void IncomingTrailersState::resolve(Outcome outcome)
{
    auto const lock = std::scoped_lock { _mutex };
    if (_outcome)
        return;
    _outcome = std::move(outcome);
    if (_waker)
        _waker->wake();
}

std::optional<IncomingTrailersState::Outcome> IncomingTrailersState::poll(component::api::Waker const& waker)
{
    auto const lock = std::scoped_lock { _mutex };
    if (!_outcome)
        _waker = waker;
    return _outcome;
}

std::optional<IncomingTrailersState::Outcome> IncomingTrailersState::peek()
{
    auto const lock = std::scoped_lock { _mutex };
    return _outcome;
}

BodyReaderSource::BodyReaderSource(core::net::EventLoop& loop,
                                   std::shared_ptr<core::http::IBodyReader> reader,
                                   std::shared_ptr<IncomingTrailersState> trailers):
    _reader { std::move(reader) }, _trailers { std::move(trailers) }, _cutOff { loop }
{
}

BodyReaderSource::~BodyReaderSource()
{
    _trailers->resolve(std::unexpected { internalError("the body's stream was dropped before its end") });
}

core::async::Task<std::expected<ByteChunk, ErrorCode>> BodyReaderSource::read(std::size_t maxBytes)
{
    auto const cutOff = [] {
        return internalError("the body's stream was dropped");
    };
    auto read = co_await _cutOff.orCut(_reader->read(maxBytes));
    if (!read)
        co_return std::unexpected { cutOff() };
    auto& chunk = *read;
    if (!chunk)
    {
        auto error = errorCodeOf(chunk.error());
        _trailers->resolve(std::unexpected { error });
        co_return std::unexpected { std::move(error) };
    }
    if (chunk->end == core::http::BodyEnd::More)
        co_return ByteChunk { .bytes = std::move(chunk->bytes), .end = ChunkEnd::More };
    auto trailers = co_await _cutOff.orCut(_reader->trailers());
    if (!trailers)
        co_return std::unexpected { cutOff() }; // uncovered(trailers-cut-off)
    if (!*trailers)
        _trailers->resolve(std::unexpected { errorCodeOf(trailers->error()) });
    else
        _trailers->resolve(std::move(**trailers));
    co_return ByteChunk { .bytes = std::move(chunk->bytes), .end = ChunkEnd::Reached };
}

void BodyReaderSource::unread(std::vector<std::byte> /*bytes*/) noexcept
{
    // The body is the guest's alone: what it left unread is gone with its stream.
}

std::expected<ConsumedStreams, component::api::ComponentCallError> consumeBody(
    component::api::ComponentStore& store,
    core::net::EventLoop& loop,
    MessageBody body,
    typed::PassedFuture<BodyResult> const& res,
    FieldsEnvironment const& fields,
    std::size_t maxChunk,
    std::shared_ptr<HostByteBudget> budget)
{
    if (auto* guest = std::get_if<GuestBody>(&body))
    { // uncovered(guest-consumes-own-body)
        // uncovered-begin(guest-consumes-own-body)
        auto contents = guest->contents
                            ? std::expected<api::HostStream<uint8_t>, api::ComponentCallError> { std::move(
                                  *guest->contents) }
                            : api::HostStream<uint8_t>::create(store, std::make_shared<EndedProducer>());
        if (!contents)
            return std::unexpected { std::move(contents.error()) };
        if (auto piped = pipeResult(store, res, guest->result.take()); !piped)
            return std::unexpected { std::move(piped.error()) }; // uncovered(store-refused-end)
        return ConsumedStreams { std::move(*contents), std::move(guest->trailers) };
    }
    // uncovered-end(guest-consumes-own-body)
    auto& incoming = std::get<IncomingBody>(body);
    if (auto piped = pipeResult(store, res, incoming.result); !piped)
        return std::unexpected { std::move(piped.error()) }; // uncovered(store-refused-end)
    auto trailers = std::make_shared<IncomingTrailersState>();
    auto future = api::HostFuture<TrailersResult>::create(
        store, std::make_shared<IncomingTrailersProducer>(trailers, fields));
    if (!future)
        return std::unexpected { std::move(future.error()) }; // uncovered(store-refused-end)
    auto pumped = pumpToGuest<ErrorCode>(
        store,
        loop,
        std::make_shared<BodyReaderSource>(loop, std::move(incoming.reader), std::move(trailers)),
        maxChunk,
        PumpBudget<ErrorCode> { .bytes = std::move(budget),
                                .refused = internalError("the store's streams hold too many bytes"),
                                .held = BodyHeldBytes });
    if (!pumped)
        return std::unexpected { std::move(pumped.error()) }; // uncovered(store-refused-end)
    return ConsumedStreams { std::move(std::get<0>(*pumped)), std::move(*future) };
}

} // namespace isoline::wasi::http
