// SPDX-License-Identifier: Apache-2.0
// wasi:http's bodies and trailers (P14b Task 12, D6): a guest's body as a core::http body source, written by
// a core::http connection onto an in-memory socket and read back by one; an incoming body pumped to the guest
// on demand only; and the headers that outlive their message.

#include <core/async/AsyncQueue.hpp>
#include <core/async/Task.hpp>
#include <core/http/Connection.hpp>
#include <core/http/Framing.hpp>
#include <core/net/testing/InMemorySocket.hpp>
#include <core/net/testing/TestLoop.hpp>
#include <core/platform/Clock.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <isoline/component/api/HostStreams.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/wasi/HostBytes.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/http/Bodies.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>

using namespace isoline::wasi::http;
using isoline::wasi::ChunkEnd;
using isoline::wasi::http::testing::bytesOf;
using isoline::wasi::http::testing::HttpRig;
using isoline::wasi::http::testing::textOf;

namespace
{

/// @p text as bytes.
[[nodiscard]] std::vector<std::byte> chunkOf(std::string_view text)
{
    auto bytes = std::vector<std::byte> {};
    for (auto const character: text)
        bytes.push_back(static_cast<std::byte>(character));
    return bytes;
}

/// What the server end of a connection read: the head's fields, the body and its trailers.
struct Received
{
    core::http::Fields head;     ///< The head's fields.
    std::string body;            ///< The body.
    core::http::Fields trailers; ///< The trailers.
    bool complete = false;       ///< Whether it read to the end.
};

/// Reads one request from @p connection into @p received.
[[nodiscard]] core::async::Task<void> receive(core::http::Connection* connection, Received* received)
{
    auto head = co_await connection->readRequestHead();
    if (!head)
        co_return;
    received->head = head->fields;
    auto const framing = core::http::requestFraming(head->version, head->fields);
    if (!framing)
        co_return;
    auto reader = connection->bodyReader(*framing);
    while (true)
    {
        auto chunk = co_await reader->read(1024);
        if (!chunk)
            co_return;
        for (auto const byte: chunk->bytes)
            received->body.push_back(static_cast<char>(byte));
        if (chunk->end == core::http::BodyEnd::Reached)
            break;
    }
    auto trailers = co_await reader->trailers();
    if (trailers)
        received->trailers = std::move(*trailers);
    received->complete = true;
}

/// Writes a POST of @p headers and @p source's body on @p connection.
[[nodiscard]] core::async::Task<void> send(core::http::Connection* connection,
                                           core::http::Fields headers,
                                           GuestBodySource* source,
                                           std::optional<core::http::HttpResult<void>>* result)
{
    auto const method = core::http::Method::parse("POST");
    auto head = core::http::RequestHead { .method = *method,
                                          .target = core::http::RequestTarget {},
                                          .version = core::http::HttpVersion::Http11,
                                          .fields = std::move(headers) };
    std::ignore = head.fields.append("Host", "example.test");
    auto const framing = core::http::framingFor(source);
    auto written = co_await connection->writeRequestHead(std::move(head), framing);
    if (!written)
    {
        *result = std::move(written);
        co_return;
    }
    *result = co_await connection->writeBody(source, framing);
}

/// Writes what a guest would: each of @p chunks, then (with @p finish) the end of the stream.
[[nodiscard]] core::async::Task<void> guestWrites(std::shared_ptr<GuestBodyChannel> channel,
                                                  std::vector<std::string> chunks,
                                                  ChunkEnd finish)
{
    for (auto const& chunk: chunks)
        if (!co_await channel->write({ .bytes = chunkOf(chunk) }))
            co_return;
    if (finish == ChunkEnd::Reached)
        channel->finish();
}

/// A wire: a client connection and a server connection over an in-memory pair, on a test loop.
struct Wire
{
    explicit Wire(std::size_t maxBytesInFlight = 0):
        pair { core::net::testing::InMemorySocketPair::create(maxBytesInFlight) },
        client { loop, std::move(pair.client), core::http::MessageRole::Response, {}, {} },
        server { loop, std::move(pair.server), core::http::MessageRole::Request, {}, {} }
    {
    }

    core::platform::ManualClock clock;
    core::net::testing::TestLoop loop { clock };
    core::net::testing::InMemorySocketPair pair;
    core::http::Connection client;
    core::http::Connection server;
};

/// The values @p fields hold for @p name, compared without regard to case.
[[nodiscard]] std::size_t countOf(core::http::Fields const& fields, std::string_view name)
{
    return fields.get(name).size();
}

/// A body reader of @p total bytes in chunks of what is asked, then @p trailers; counts its reads.
class ScriptedReader final: public core::http::IBodyReader
{
  public:
    ScriptedReader(std::string body, core::http::Fields trailers):
        _body { std::move(body) }, _trailers { std::move(trailers) }
    {
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t maxBytes) override
    {
        ++reads;
        auto const count = std::min(maxBytes, _body.size() - _offset);
        auto chunk =
            core::http::BodyChunk { .bytes = chunkOf(std::string_view { _body }.substr(_offset, count)),
                                    .end = core::http::BodyEnd::More };
        _offset += count;
        if (_offset == _body.size())
            chunk.end = core::http::BodyEnd::Reached;
        co_return chunk;
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return _trailers;
    }

    std::size_t reads = 0; ///< The reads asked for.

  private:
    std::string _body;
    std::size_t _offset = 0;
    core::http::Fields _trailers;
};

/// A body reader that never ends: 2^30 bytes, counted as they are read.
class EndlessReader final: public core::http::IBodyReader
{
  public:
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t maxBytes) override
    {
        ++reads;
        co_return core::http::BodyChunk { .bytes = std::vector<std::byte>(maxBytes),
                                          .end = core::http::BodyEnd::More };
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return core::http::Fields {};
    }

    std::size_t reads = 0; ///< The reads asked for.
};

/// An HttpError of @p code, no payload.
[[nodiscard]] core::http::HttpError httpErrorOf(core::http::HttpErrorCode code)
{
    auto error = core::http::HttpError {};
    error.code = code;
    return error;
}

/// A completion's work that does nothing: what a waker's record runs.
class IdleWork final: public isoline::component::runtime::ICompletionWork
{
  public:
    [[nodiscard]] std::expected<void, isoline::component::runtime::CallError> complete(
        isoline::component::runtime::ComponentStore& /*store*/) noexcept override
    {
        return {};
    }
};

/// A completion queue and a waker on one of its records: whether a wake reached it is whether the queue has
/// it posted.
struct WakeProbe
{
    std::shared_ptr<isoline::component::runtime::CompletionQueue> queue =
        isoline::component::runtime::CompletionQueue::create(
            std::make_shared<isoline::component::canonical::LiveBytesBudget>(uint64_t { 1 } << 20U));
    isoline::component::api::Waker waker { queue->open(std::make_shared<IdleWork>()).value() };
};

/// A body reader of no bytes whose trailers fail.
class TrailerlessReader final: public core::http::IBodyReader
{
  public:
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t /*maxBytes*/) override
    {
        co_return core::http::BodyChunk { .bytes = {}, .end = core::http::BodyEnd::Reached };
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return std::unexpected { httpErrorOf(core::http::HttpErrorCode::ConnectionTerminated) };
    }
};

/// A body reader whose peer goes away after the first chunk, which is as large as is asked; counts its reads.
class BrokenReader final: public core::http::IBodyReader
{
  public:
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t maxBytes) override
    {
        if (++reads > 1)
            co_return std::unexpected { httpErrorOf(core::http::HttpErrorCode::ConnectionTerminated) };
        co_return core::http::BodyChunk { .bytes = std::vector<std::byte>(maxBytes),
                                          .end = core::http::BodyEnd::More };
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return core::http::Fields {};
    }

    std::size_t reads = 0; ///< The reads asked for.
};

} // namespace

TEST_CASE("Bodies.guestBodyWithTrailers")
{
    auto wire = Wire {};
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, std::nullopt, BodyOf::Request };
    CHECK(source.trailerIntent() == core::http::TrailerIntent::Possible);
    auto result = std::optional<core::http::HttpResult<void>> {};
    auto received = Received {};
    wire.loop.spawn(receive(&wire.server, &received));
    wire.loop.spawn(send(&wire.client, {}, &source, &result));
    wire.loop.spawn(guestWrites(channel, { "a", "bc" }, ChunkEnd::Reached));
    auto trailers = FieldsData {};
    trailers.entries.push_back(FieldEntry { .name = "x", .value = bytesOf("1") });
    channel->resolveTrailers(std::optional<FieldsData> { std::move(trailers) });
    wire.loop.drain();
    REQUIRE(result.has_value());
    CHECK(result->has_value());
    REQUIRE(received.complete);
    CHECK(received.body == "abc");
    CHECK(countOf(received.head, "transfer-encoding") == 1);
    REQUIRE(received.trailers.get("x").size() == 1);
    CHECK(received.trailers.get("x").front() == "1");
}

TEST_CASE("Bodies.declaredLengthHonoured")
{
    auto headers = FieldsData {};
    headers.entries.push_back(FieldEntry { .name = "Content-Length", .value = bytesOf("3") });
    headers.entries.push_back(FieldEntry { .name = "te", .value = bytesOf("trailers") });
    headers.entries.push_back(FieldEntry { .name = "x-kept", .value = bytesOf("yes") });
    REQUIRE(declaredLength(headers) == 3);
    auto wire = Wire {};
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, declaredLength(headers), BodyOf::Request };
    CHECK(source.trailerIntent() == core::http::TrailerIntent::None);
    auto result = std::optional<core::http::HttpResult<void>> {};
    auto received = Received {};
    wire.loop.spawn(receive(&wire.server, &received));
    wire.loop.spawn(send(&wire.client, headFieldsOf(headers), &source, &result));
    wire.loop.spawn(guestWrites(channel, { "abc" }, ChunkEnd::Reached));
    wire.loop.drain();
    REQUIRE(result.has_value());
    CHECK(result->has_value());
    REQUIRE(received.complete);
    CHECK(received.body == "abc");
    REQUIRE(countOf(received.head, "content-length") == 1);
    CHECK(received.head.get("content-length").front() == "3");
    CHECK(countOf(received.head, "transfer-encoding") == 0);
    CHECK(countOf(received.head, "te") == 0);
    CHECK(countOf(received.head, "x-kept") == 1);
}

TEST_CASE("Bodies.declaredLengthRows")
{
    auto const lengthOf = [](std::vector<std::string> const& values) {
        auto headers = FieldsData {};
        for (auto const& value: values)
            headers.entries.push_back(FieldEntry { .name = "content-length", .value = bytesOf(value) });
        return declaredLength(headers);
    };
    CHECK(lengthOf({}) == std::nullopt);
    CHECK(lengthOf({ "0" }) == 0);
    CHECK(lengthOf({ "7", "7" }) == 7);
    CHECK(lengthOf({ "7", "8" }) == std::nullopt);
    CHECK(lengthOf({ "x" }) == std::nullopt);
    CHECK(lengthOf({ "" }) == std::nullopt);
    // The field's optional whitespace (RFC 9110 section 5.5) is no part of the value: trimmed, not dropped.
    CHECK(lengthOf({ "1 " }) == 1);
    CHECK(lengthOf({ " 10" }) == 10);
    CHECK(lengthOf({ "\t7\t", "7" }) == 7);
    CHECK(lengthOf({ "1 0" }) == std::nullopt);
    CHECK(lengthOf({ " " }) == std::nullopt);
}

TEST_CASE("Bodies.lyingLengthIsBodySize")
{
    auto wire = Wire {};
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, 5, BodyOf::Request };
    auto result = std::optional<core::http::HttpResult<void>> {};
    auto received = Received {};
    wire.loop.spawn(receive(&wire.server, &received));
    wire.loop.spawn(send(&wire.client, {}, &source, &result));
    wire.loop.spawn(guestWrites(channel, { "abc" }, ChunkEnd::Reached));
    wire.loop.drain();
    REQUIRE(result.has_value());
    REQUIRE_FALSE(result->has_value());
    auto const error = errorCodeOf(result->error());
    REQUIRE(error.index() == caseIndexOf<ErrorCode>("HTTP-request-body-size"));
    CHECK(std::get<caseIndexOf<ErrorCode>("HTTP-request-body-size")>(error).value == uint64_t { 3 });
    // A response's body runs past its length: its own code, the size so far.
    auto longer = std::make_shared<GuestBodyChannel>(wire.loop);
    auto response = GuestBodySource { longer, 2, BodyOf::Response };
    auto chunk = std::optional<core::http::HttpResult<core::http::BodyChunk>> {};
    wire.loop.spawn(
        [](GuestBodySource* source,
           std::optional<core::http::HttpResult<core::http::BodyChunk>>* out) -> core::async::Task<void> {
            *out = co_await source->next();
        }(&response, &chunk));
    wire.loop.spawn(guestWrites(longer, { "abc" }, ChunkEnd::More));
    wire.loop.drain();
    REQUIRE(chunk.has_value());
    REQUIRE_FALSE(chunk->has_value());
    CHECK(chunk->error().code == core::http::HttpErrorCode::ResponseBodySize);
    CHECK(chunk->error().size == 3);
}

TEST_CASE("Bodies.guestTrailersError")
{
    auto wire = Wire {};
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, std::nullopt, BodyOf::Request };
    auto trailers = std::optional<core::http::HttpResult<core::http::Fields>> {};
    channel->resolveTrailers(
        std::unexpected { errorCodeOf(httpErrorOf(core::http::HttpErrorCode::ConnectionTerminated)) });
    wire.loop.spawn(
        [](GuestBodySource* source,
           std::optional<core::http::HttpResult<core::http::Fields>>* out) -> core::async::Task<void> {
            *out = co_await source->trailers();
        }(&source, &trailers));
    wire.loop.drain();
    REQUIRE(trailers.has_value());
    REQUIRE_FALSE(trailers->has_value());
    CHECK(trailers->error().code == core::http::HttpErrorCode::ConnectionTerminated);
}

TEST_CASE("Bodies.consumeIncomingWithTrailers")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto trailerFields = core::http::Fields {};
    REQUIRE(trailerFields.append("t", "v").has_value());
    auto reader = std::make_shared<ScriptedReader>("hello", trailerFields);
    auto trailers = std::make_shared<IncomingTrailersState>();
    auto source = BodyReaderSource { loop, reader, trailers };
    auto body = std::string {};
    auto ended = false;
    loop.spawn([](BodyReaderSource* source, std::string* body, bool* ended) -> core::async::Task<void> {
        while (true)
        {
            auto chunk = co_await source->read(2);
            if (!chunk)
                co_return;
            for (auto const byte: chunk->bytes)
                body->push_back(static_cast<char>(byte));
            if (chunk->end == ChunkEnd::Reached)
            {
                *ended = true;
                co_return;
            }
        }
    }(&source, &body, &ended));
    loop.drain();
    CHECK(ended);
    CHECK(body == "hello");
    CHECK(reader->reads == 3);
    auto const outcome = trailers->peek();
    REQUIRE(outcome.has_value());
    REQUIRE(outcome->has_value());
    REQUIRE((*outcome)->get("t").size() == 1);
    CHECK((*outcome)->get("t").front() == "v");
}

TEST_CASE("Messages.headersSurviveConsumeBody")
{
    auto rig = HttpRig {};
    auto headers = std::make_shared<FieldsData>();
    headers->entries.push_back(FieldEntry { .name = "a", .value = bytesOf("1") });
    headers->entries.push_back(FieldEntry { .name = "b", .value = bytesOf("2") });
    auto request = rig.newRequest({}, headers);
    auto headersOwn =
        rig.objectOf<HostRequest>(rig.resourceTypes().httpTypesRequest, request).getHeaders(rig.call());
    REQUIRE(headersOwn.has_value());
    headers.reset();
    // consume-body moves the request out of the store (release) and takes its body; the request is gone.
    auto released = rig.call().release(rig.resourceTypes().httpTypesRequest, request);
    REQUIRE(released.has_value());
    auto* const host = dynamic_cast<HostRequest*>(released->get());
    REQUIRE(host != nullptr);
    std::ignore = host->takeBody();
    released->reset();
    auto& fields = rig.fieldsOf(*headersOwn);
    auto const all = fields.copyAll(rig.call());
    REQUIRE(all.has_value());
    REQUIRE(all->size() == 2);
    CHECK(textOf(std::get<1>(all->at(1))) == "2");
}

TEST_CASE("Bodies.neverReadIsBounded")
{
    auto rig = HttpRig {};
    auto& loop = rig.fixture().loop();
    auto reader = std::make_shared<EndlessReader>();
    auto trailers = std::make_shared<IncomingTrailersState>();
    auto made =
        isoline::wasi::pumpToGuest<ErrorCode>(rig.store(),
                                              loop,
                                              std::make_shared<BodyReaderSource>(loop, reader, trailers),
                                              1024,
                                              { .bytes = {}, .refused = {} });
    REQUIRE(made.has_value());
    auto pumped = std::optional<isoline::wasi::GuestReadable<ErrorCode>> { std::move(*made) };
    loop.drain();
    // Nothing is read for a guest that does not read: no host memory for the body at all.
    CHECK(reader->reads == 0);
    CHECK(reader.use_count() == 2);
    // The guest drops the stream: the pump ends, the reader's share goes, and the trailers fail.
    pumped.reset();
    loop.drain();
    CHECK(reader.use_count() == 1);
    auto const outcome = trailers->peek();
    REQUIRE(outcome.has_value());
    CHECK_FALSE(outcome->has_value());
}

TEST_CASE("Bodies.endlessGuestBodyToSlowServer")
{
    constexpr auto Chunk = std::size_t { 4096 };
    auto wire = Wire { 1024 };
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, std::nullopt, BodyOf::Request };
    auto result = std::optional<core::http::HttpResult<void>> {};
    auto written = std::size_t { 0 };
    wire.loop.spawn(send(&wire.client, {}, &source, &result));
    wire.loop.spawn(
        [](std::shared_ptr<GuestBodyChannel> channel, std::size_t* written) -> core::async::Task<void> {
            // Endless as far as the host can tell; bounded here, so that a broken rendezvous fails the case
            // instead of hanging it.
            for ([[maybe_unused]] auto const attempt: std::views::iota(0, 64))
            {
                if (!co_await channel->write({ .bytes = std::vector<std::byte>(Chunk) }))
                    co_return;
                ++*written;
            }
        }(channel, &written));
    wire.loop.drain();
    // The server reads nothing: the connection holds the one chunk it took, and the guest's next write waits
    // (a rendezvous), so the guest got no further than that chunk.
    CHECK(written == 1);
    CHECK_FALSE(result.has_value());
    wire.loop.drain();
    CHECK(written == 1);
    // The send ends while what it writes its result into still lives: closing the connection fails it.
    wire.client.close();
    wire.loop.drain();
    CHECK(result.has_value());
}

TEST_CASE("Bodies.consumeTwiceTraps")
{
    auto rig = HttpRig {};
    auto request = rig.newRequest();
    auto first = rig.call().release(rig.resourceTypes().httpTypesRequest, request);
    REQUIRE(first.has_value());
    auto second = rig.call().release(rig.resourceTypes().httpTypesRequest, request);
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().code
          == static_cast<uint32_t>(isoline::component::api::typed::BindingFailureCode::ReleaseRefused));
}

TEST_CASE("Bodies.droppedUnsentResolvesOk")
{
    auto state = std::make_shared<BodyResultState>();
    {
        auto pending = PendingBodyResult { state };
        CHECK_FALSE(state->peek().has_value());
    }
    REQUIRE(state->peek().has_value());
    CHECK(state->peek().value().has_value());
    // A taken one is its taker's to resolve.
    auto taken = std::make_shared<BodyResultState>();
    {
        auto pending = PendingBodyResult { taken };
        auto const kept = pending.take();
        CHECK(kept == taken);
    }
    CHECK_FALSE(taken->peek().has_value());
}

TEST_CASE("Bodies.resultStateWakesItsReader")
{
    auto probe = WakeProbe {};
    auto state = BodyResultState {};
    CHECK_FALSE(state.poll(probe.waker).has_value());
    CHECK_FALSE(probe.queue->hasPosted());
    state.resolve(isoline::component::api::typed::Unit {});
    CHECK(probe.queue->hasPosted());
    // The first resolution stands.
    state.resolve(std::unexpected { errorCodeOf(httpErrorOf(core::http::HttpErrorCode::InternalError)) });
    auto const value = state.poll(probe.waker);
    REQUIRE(value.has_value());
    CHECK(value->has_value());
}

TEST_CASE("Bodies.incomingTrailersStateWakesItsReader")
{
    auto probe = WakeProbe {};
    auto state = IncomingTrailersState {};
    CHECK_FALSE(state.poll(probe.waker).has_value());
    state.resolve(core::http::Fields {});
    CHECK(probe.queue->hasPosted());
    state.resolve(std::unexpected { errorCodeOf(httpErrorOf(core::http::HttpErrorCode::InternalError)) });
    auto const outcome = state.poll(probe.waker);
    REQUIRE(outcome.has_value());
    CHECK(outcome->has_value());
}

TEST_CASE("Bodies.pendingResultAssignedOverResolvesTheOld")
{
    auto old = std::make_shared<BodyResultState>();
    auto next = std::make_shared<BodyResultState>();
    auto pending = PendingBodyResult { old };
    pending = PendingBodyResult { next };
    REQUIRE(old->peek().has_value());
    CHECK(old->peek().value().has_value());
    CHECK_FALSE(next->peek().has_value());
    CHECK(pending.take() == next);
    // Its state taken, it has none to resolve when it is assigned over again.
    auto last = std::make_shared<BodyResultState>();
    pending = PendingBodyResult { last };
    CHECK_FALSE(next->peek().has_value());
    CHECK_FALSE(last->peek().has_value());
}

TEST_CASE("Bodies.incomingTrailersFailure")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto trailers = std::make_shared<IncomingTrailersState>();
    auto source = BodyReaderSource { loop, std::make_shared<TrailerlessReader>(), trailers };
    // What the guest left unread goes with its stream.
    source.unread(chunkOf("left"));
    auto ended = false;
    loop.spawn([](BodyReaderSource* source, bool* ended) -> core::async::Task<void> {
        auto const chunk = co_await source->read(16);
        *ended = chunk && chunk->end == ChunkEnd::Reached;
    }(&source, &ended));
    loop.drain();
    CHECK(ended);
    auto const outcome = trailers->peek();
    REQUIRE(outcome.has_value());
    CHECK_FALSE(outcome->has_value());
}

// A forwarded body fails as its peer's did, and without a read where the store had no room for it; what its
// last chunk counted for is given back either way.
TEST_CASE("Bodies.forwardedBodyFailures")
{
    auto clock = core::platform::ManualClock {};
    auto loop = core::net::testing::TestLoop { clock };
    auto const nextOf = [&loop](IncomingBodySource& source) {
        auto result = std::optional<core::http::HttpResult<core::http::BodyChunk>> {};
        loop.spawn(
            [](IncomingBodySource* source,
               std::optional<core::http::HttpResult<core::http::BodyChunk>>* out) -> core::async::Task<void> {
                *out = co_await source->next();
            }(&source, &result));
        loop.drain();
        REQUIRE(result.has_value());
        return std::move(*result);
    };
    auto const budget = std::make_shared<isoline::wasi::HostByteBudget>(4 * BodyHeldBytes);
    auto const reader = std::make_shared<BrokenReader>();
    auto source = IncomingBodySource { reader, 1'024, isoline::wasi::reservePump(budget, BodyHeldBytes) };
    auto const first = nextOf(source);
    REQUIRE(first.has_value());
    CHECK(first->bytes.size() == 1'024);
    CHECK(budget->held() > BodyHeldBytes);
    auto const second = nextOf(source);
    REQUIRE_FALSE(second.has_value());
    CHECK(second.error().code == core::http::HttpErrorCode::ConnectionTerminated);
    CHECK(budget->held() == BodyHeldBytes);

    auto refused = IncomingBodySource { reader, 1'024, nullptr };
    auto const none = nextOf(refused);
    REQUIRE_FALSE(none.has_value());
    CHECK(none.error().code == core::http::HttpErrorCode::InternalError);
    CHECK(reader->reads == 2);
}

TEST_CASE("Bodies.guestTrailersGone")
{
    auto wire = Wire {};
    auto channel = std::make_shared<GuestBodyChannel>(wire.loop);
    auto source = GuestBodySource { channel, std::nullopt, BodyOf::Request };
    auto trailers = std::optional<core::http::HttpResult<core::http::Fields>> {};
    // The guest's side closed before it resolved its trailers.
    channel->close();
    wire.loop.spawn(
        [](GuestBodySource* source,
           std::optional<core::http::HttpResult<core::http::Fields>>* out) -> core::async::Task<void> {
            *out = co_await source->trailers();
        }(&source, &trailers));
    wire.loop.drain();
    REQUIRE(trailers.has_value());
    REQUIRE_FALSE(trailers->has_value());
    CHECK(trailers->error().code == core::http::HttpErrorCode::InternalError);
}

// A body cut off before anything read it: no read starts, so none waits for the peer.
TEST_CASE("Bodies.cutOffBeforeTheFirstRead")
{
    auto wire = Wire {};
    auto cutOff = BodyCutOff { wire.loop };
    auto reads = 0;
    auto ended = 0;
    cutOff.cut();
    wire.loop.spawn([](BodyCutOff* cutOff, int* reads, int* ended) -> core::async::Task<void> {
        auto const read = [](int* reads) -> core::async::Task<int> {
            co_return ++*reads;
        };
        auto const result = co_await cutOff->orCut(read(reads));
        CHECK_FALSE(result.has_value());
        ++*ended;
    }(&cutOff, &reads, &ended));
    wire.loop.drain();
    CHECK(ended == 1);
    CHECK(reads == 0);
}

// A read that finished in the turn of the cut keeps its chunk; the next one is cut off.
TEST_CASE("Bodies.cutOffKeepsAFinishedRead")
{
    auto wire = Wire {};
    auto cutOff = BodyCutOff { wire.loop };
    auto peer = core::async::AsyncQueue<int> { wire.loop, core::async::AsyncQueueOptions { .capacity = 1 } };
    auto results = std::vector<std::optional<int>> {};
    wire.loop.spawn([](BodyCutOff* cutOff,
                       core::async::AsyncQueue<int>* peer,
                       std::vector<std::optional<int>>* results) -> core::async::Task<void> {
        auto const read = [](core::async::AsyncQueue<int>* peer) -> core::async::Task<int> {
            auto const chunk = co_await peer->pop();
            co_return chunk.value_or(0);
        };
        while (results->empty() || results->back().has_value())
        {
            auto const result = co_await cutOff->orCut(read(peer));
            results->push_back(result);
        }
    }(&cutOff, &peer, &results));
    wire.loop.drain();
    REQUIRE(results.empty());
    // Both before the loop turns again: the read's end, then the cut.
    CHECK(peer.push(7).admission == core::async::AsyncQueueAdmission::Accepted);
    cutOff.cut();
    wire.loop.drain();
    CHECK(results == std::vector<std::optional<int>> { 7, std::nullopt });
}
