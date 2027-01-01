// SPDX-License-Identifier: Apache-2.0
// What a peer or a guest may make the wasi:http host hold (P14b Task 19), measured by the replaced operator
// new (AllocationCounter.cpp): a response head or trailer section past core::http's limits is refused while
// the host holds no more than twice the head limit, a guest's fields stop at the same limits however small
// its lines, a guest that starts sends until refused is refused at the client's connection caps, and a
// service echoing a large body holds a few chunks of it at a time, not the body. Loopback only, every wait
// bounded.

#include <core/async/Task.hpp>
#include <core/http/Body.hpp>
#include <core/http/Framing.hpp>
#include <core/http/Message.hpp>
#include <core/net/ISocket.hpp>
#include <core/net/Sockets.hpp>
#include <core/net/testing/CoroTestSupport.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AllocationCounter.hpp"
#include <isoline/wasi/http/HostClient.hpp>
#include <isoline/wasi/http/HttpTestRig.hpp>
#include <isoline/wasi/http/testing/ClientWorld.hpp>
#include <isoline/wasi/http/testing/ServiceWorld.hpp>
#include <isoline/wasi/testing/WasiGuest.hpp>

using isoline::testing::AllocationScope;
using namespace isoline::wasi::http;
using isoline::wasi::http::testing::ClientDeadline;
using isoline::wasi::http::testing::ClientWorld;
using isoline::wasi::http::testing::HttpRig;
using isoline::wasi::http::testing::Reply;
using isoline::wasi::http::testing::ServerMode;
using isoline::wasi::http::testing::ServiceWorld;
using isoline::wasi::http::testing::TestServer;
using namespace std::chrono_literals;

namespace
{

/// A service that echoes the request's body as the response's, a read of at most 64 KiB at a time written on
/// before the next read, so that its memory is two pages whatever the body: what an echo holds beyond that is
/// the host's. (The pinned suite's http-service-echo collects the whole body in its own memory first.)
constexpr auto StreamingEchoGuest = std::string_view { R"((component
  (import "wasi:http/types@0.3.2" (instance $types
    (export "fields" (type $fields (sub resource)))
    (export "request" (type $request (sub resource)))
    (export "response" (type $response (sub resource)))
    (type $dnsp (record (field "rcode" (option string)) (field "info-code" (option u16))))
    (export "DNS-error-payload" (type $dns-payload (eq $dnsp)))
    (type $tlsp (record (field "alert-id" (option u8)) (field "alert-message" (option string))))
    (export "TLS-alert-received-payload" (type $tls-payload (eq $tlsp)))
    (type $fsp (record (field "field-name" (option string)) (field "field-size" (option u32))))
    (export "field-size-payload" (type $field-size (eq $fsp)))
    (type $ecv (variant
      (case "DNS-timeout") (case "DNS-error" $dns-payload) (case "destination-not-found") (case "destination-unavailable")
      (case "destination-IP-prohibited") (case "destination-IP-unroutable") (case "connection-refused")
      (case "connection-terminated") (case "connection-timeout") (case "connection-read-timeout")
      (case "connection-write-timeout") (case "connection-limit-reached") (case "TLS-protocol-error")
      (case "TLS-certificate-error") (case "TLS-alert-received" $tls-payload) (case "HTTP-request-denied")
      (case "HTTP-request-length-required") (case "HTTP-request-body-size" (option u64))
      (case "HTTP-request-method-invalid") (case "HTTP-request-URI-invalid") (case "HTTP-request-URI-too-long")
      (case "HTTP-request-header-section-size" (option u32)) (case "HTTP-request-header-size" (option $field-size))
      (case "HTTP-request-trailer-section-size" (option u32)) (case "HTTP-request-trailer-size" $field-size)
      (case "HTTP-response-incomplete") (case "HTTP-response-header-section-size" (option u32))
      (case "HTTP-response-header-size" $field-size) (case "HTTP-response-body-size" (option u64))
      (case "HTTP-response-trailer-section-size" (option u32)) (case "HTTP-response-trailer-size" $field-size)
      (case "HTTP-response-transfer-coding" (option string)) (case "HTTP-response-content-coding" (option string))
      (case "HTTP-response-timeout") (case "HTTP-upgrade-failed") (case "HTTP-protocol-error") (case "loop-detected")
      (case "configuration-error") (case "internal-error" (option string))))
    (export "error-code" (type $e (eq $ecv)))
    (type $tf (future (result (option (own $fields)) (error $e))))
    (type $rf (future (result (error $e))))
    (export "[constructor]fields" (func (result (own $fields))))
    (export "[static]request.consume-body"
      (func (param "this" (own $request)) (param "res" $rf) (result (tuple (stream u8) $tf))))
    (export "[static]response.new" (func (param "headers" (own $fields)) (param "contents" (option (stream u8)))
      (param "trailers" $tf) (result (tuple (own $response) $rf))))))
  (alias export $types "fields" (type $fields))
  (alias export $types "request" (type $request))
  (alias export $types "response" (type $response))
  (alias export $types "error-code" (type $e))
  (type $s (stream u8))
  (type $tf (future (result (option (own $fields)) (error $e))))
  (type $rf (future (result (error $e))))
  (type $answer (result (own $response) (error $e)))
  (alias export $types "[constructor]fields" (func $new-fields))
  (alias export $types "[static]request.consume-body" (func $consume))
  (alias export $types "[static]response.new" (func $response-new))
  (core module $libc
    (memory (export "mem") 2)
    (global $next (mut i32) (i32.const 40960))
    (func (export "realloc") (param i32 i32 i32 i32) (result i32)
      (local $at i32)
      (local.set $at (i32.and (i32.add (global.get $next) (i32.const 7)) (i32.const -8)))
      (global.set $next (i32.add (local.get $at) (local.get 3)))
      (local.get $at)))
  (core instance $libc (instantiate $libc))
  (alias core export $libc "mem" (core memory $mem))
  (alias core export $libc "realloc" (core func $realloc))
  (core func $new-fields-l (canon lower (func $new-fields)))
  (core func $consume-l (canon lower (func $consume) (memory $mem)))
  (core func $response-new-l (canon lower (func $response-new) (memory $mem)))
  (core func $s-new (canon stream.new $s))
  (core func $s-read (canon stream.read $s async (memory $mem)))
  (core func $s-write (canon stream.write $s async (memory $mem)))
  (core func $s-drop-r (canon stream.drop-readable $s))
  (core func $s-drop-w (canon stream.drop-writable $s))
  (core func $tf-new (canon future.new $tf))
  (core func $tf-write (canon future.write $tf async (memory $mem)))
  (core func $tf-drop-r (canon future.drop-readable $tf))
  (core func $tf-drop-w (canon future.drop-writable $tf))
  (core func $rf-new (canon future.new $rf))
  (core func $rf-write (canon future.write $rf async (memory $mem)))
  (core func $rf-drop-w (canon future.drop-writable $rf))
  (core func $return (canon task.return (result $answer) (memory $mem)))
  (core func $set-new (canon waitable-set.new))
  (core func $join (canon waitable.join))
  (core func $wait (canon waitable-set.wait (memory $mem)))
  (core module $m
    (import "" "mem" (memory 2))
    (import "" "return" (func $return (param i32 i32 i32 i64 i32 i32 i32 i32)))
    (import "" "new-fields" (func $new-fields (result i32)))
    (import "" "consume" (func $consume (param i32 i32 i32)))
    (import "" "response-new" (func $response-new (param i32 i32 i32 i32 i32)))
    (import "" "s-new" (func $s-new (result i64)))
    (import "" "s-read" (func $s-read (param i32 i32 i32) (result i32)))
    (import "" "s-write" (func $s-write (param i32 i32 i32) (result i32)))
    (import "" "s-drop-r" (func $s-drop-r (param i32)))
    (import "" "s-drop-w" (func $s-drop-w (param i32)))
    (import "" "tf-new" (func $tf-new (result i64)))
    (import "" "tf-write" (func $tf-write (param i32 i32) (result i32)))
    (import "" "tf-drop-r" (func $tf-drop-r (param i32)))
    (import "" "tf-drop-w" (func $tf-drop-w (param i32)))
    (import "" "rf-new" (func $rf-new (result i64)))
    (import "" "rf-write" (func $rf-write (param i32 i32) (result i32)))
    (import "" "rf-drop-w" (func $rf-drop-w (param i32)))
    (import "" "set-new" (func $set-new (result i32)))
    (import "" "join" (func $join (param i32 i32)))
    (import "" "wait" (func $wait (param i32 i32) (result i32)))
    ;; A stream's or a future's copy: its result, waiting while it is blocked.
    (func $await (param $end i32) (param $status i32) (result i32)
      (local $set i32)
      (if (i32.ne (local.get $status) (i32.const -1))
        (then (return (local.get $status))))
      (local.set $set (call $set-new))
      (call $join (local.get $end) (local.get $set))
      (drop (call $wait (local.get $set) (i32.const 65000)))
      (call $join (local.get $end) (i32.const 0))
      (i32.load (i32.const 65004)))
    ;; Writes the $count bytes at 65536 to $out; zero once the reader stopped taking them.
    (func $write-all (param $out i32) (param $count i32) (result i32)
      (local $done i32) (local $payload i32)
      (block $finished
        (loop $more
          (br_if $finished (i32.ge_u (local.get $done) (local.get $count)))
          (local.set $payload (call $await (local.get $out)
            (call $s-write (local.get $out) (i32.add (i32.const 65536) (local.get $done))
              (i32.sub (local.get $count) (local.get $done)))))
          (local.set $done (i32.add (local.get $done) (i32.shr_u (local.get $payload) (i32.const 4))))
          (if (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0))
            (then (return (i32.const 0))))
          (br $more)))
      (i32.const 1))
    (func (export "handle") (param $request i32)
      (local $pair i64) (local $res-in i32) (local $res-out i32) (local $in i32) (local $in-trailers i32)
      (local $body-in i32) (local $body-out i32) (local $trailers-in i32) (local $trailers-out i32)
      (local $payload i32)
      (local.set $pair (call $rf-new))
      (local.set $res-in (i32.wrap_i64 (local.get $pair)))
      (local.set $res-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $consume (local.get $request) (local.get $res-in) (i32.const 64200))
      (local.set $in (i32.load (i32.const 64200)))
      (local.set $in-trailers (i32.load (i32.const 64204)))
      (local.set $pair (call $s-new))
      (local.set $body-in (i32.wrap_i64 (local.get $pair)))
      (local.set $body-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (local.set $pair (call $tf-new))
      (local.set $trailers-in (i32.wrap_i64 (local.get $pair)))
      (local.set $trailers-out (i32.wrap_i64 (i64.shr_u (local.get $pair) (i64.const 32))))
      (call $response-new (call $new-fields) (i32.const 1) (local.get $body-in) (local.get $trailers-in)
        (i32.const 64100))
      (call $return (i32.const 0) (i32.load (i32.const 64100)) (i32.const 0) (i64.const 0)
        (i32.const 0) (i32.const 0) (i32.const 0) (i32.const 0))
      (block $done
        (loop $more
          (local.set $payload
            (call $await (local.get $in) (call $s-read (local.get $in) (i32.const 65536) (i32.const 65536))))
          (br_if $done (i32.eqz (call $write-all (local.get $body-out) (i32.shr_u (local.get $payload) (i32.const 4)))))
          (br_if $done (i32.ne (i32.and (local.get $payload) (i32.const 15)) (i32.const 0)))
          (br $more)))
      (call $s-drop-r (local.get $in))
      (call $tf-drop-r (local.get $in-trailers))
      ;; ok, and ok(none): every byte of the value is zero.
      (drop (call $await (local.get $res-out) (call $rf-write (local.get $res-out) (i32.const 64400))))
      (call $rf-drop-w (local.get $res-out))
      (call $s-drop-w (local.get $body-out))
      (drop (call $await (local.get $trailers-out) (call $tf-write (local.get $trailers-out) (i32.const 64400))))
      (call $tf-drop-w (local.get $trailers-out))))
  (core instance $i (instantiate $m (with "" (instance
    (export "mem" (memory $mem))
    (export "return" (func $return))
    (export "new-fields" (func $new-fields-l))
    (export "consume" (func $consume-l))
    (export "response-new" (func $response-new-l))
    (export "s-new" (func $s-new))
    (export "s-read" (func $s-read))
    (export "s-write" (func $s-write))
    (export "s-drop-r" (func $s-drop-r))
    (export "s-drop-w" (func $s-drop-w))
    (export "tf-new" (func $tf-new))
    (export "tf-write" (func $tf-write))
    (export "tf-drop-r" (func $tf-drop-r))
    (export "tf-drop-w" (func $tf-drop-w))
    (export "rf-new" (func $rf-new))
    (export "rf-write" (func $rf-write))
    (export "rf-drop-w" (func $rf-drop-w))
    (export "set-new" (func $set-new))
    (export "join" (func $join))
    (export "wait" (func $wait))))))
  (func $handle async (param "request" (own $request)) (result $answer)
    (canon lift (core func $i "handle") async (memory $mem) (realloc $realloc)))
  (instance $handler (export "handle" (func $handle)))
  (export "wasi:http/handler@0.3.2" (instance $handler)))
)" };

/// What a hostile server answers every connection with: a prefix, one line repeated, and a suffix, written a
/// batch of lines at a time from buffers made before the test measures anything.
struct Bomb
{
    std::string prefix;      ///< Written first.
    std::string line = {};   ///< Written @c repeat times.
    std::size_t repeat = 0;  ///< How often.
    std::string suffix = {}; ///< Written last.
};

/// A loopback server that reads a request's first bytes and answers with a Bomb, whatever was asked, until
/// the client stops reading.
class BombServer
{
  public:
    /// @param loop The loop it runs on (outlives it).
    /// @param bomb What it answers.
    BombServer(core::net::EventLoop& loop, Bomb bomb): _loop { &loop }, _bomb { std::move(bomb) }
    {
        // Few, since a write that waits is measured too: Windows' completion ports send from a copy of it.
        constexpr auto BatchLines = std::size_t { 8 };
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, BatchLines))
            _batch += _bomb.line;
        _batchLines = BatchLines;
        auto listener = core::net::listen(loop, "127.0.0.1", 0);
        REQUIRE(listener.has_value());
        _listener = std::move(*listener);
        auto const local = _listener->localEndpoint();
        REQUIRE(local.has_value());
        auto const address = core::net::toIpSocketAddress(*local);
        REQUIRE(address.has_value());
        _port = address->port;
        loop.spawn(serve(this));
    }

    BombServer(BombServer const&) = delete;
    BombServer& operator=(BombServer const&) = delete;
    BombServer(BombServer&&) = delete;
    BombServer& operator=(BombServer&&) = delete;

    ~BombServer()
    {
        _listener->close();
        if (_socket)
            _socket->close();
        std::ignore = _loop->runOnce(0ms);
    }

    /// `127.0.0.1:<port>`.
    [[nodiscard]] std::string authority() const { return "127.0.0.1:" + std::to_string(_port); }

    std::size_t written = 0; ///< The bytes it wrote before the client stopped reading, or the bomb's all.

  private:
    /// How a write of the bomb ended.
    enum class Written : uint8_t
    {
        Stopped, ///< The peer stopped reading first.
        All,     ///< All of it.
    };

    /// Writes all of @p text, or until the peer stops reading.
    [[nodiscard]] static core::async::Task<Written> writeAll(BombServer* server, std::string_view text)
    {
        while (!text.empty())
        {
            auto const count = co_await server->_socket->write(std::as_bytes(std::span { text }));
            if (!count || *count == 0)
                co_return Written::Stopped;
            server->written += *count;
            text.remove_prefix(*count);
        }
        co_return Written::All;
    }

    /// Accepts one connection, reads the request's first bytes, and answers with the bomb.
    [[nodiscard]] static core::async::Task<void> serve(BombServer* server)
    {
        auto accepted = co_await server->_listener->accept();
        if (!accepted)
            co_return;
        server->_socket = std::move(*accepted);
        std::ignore = co_await server->_socket->read(server->_request);
        if (co_await writeAll(server, server->_bomb.prefix) == Written::Stopped)
            co_return;
        auto left = server->_bomb.repeat;
        while (left > 0)
        {
            auto const lines = std::min(left, server->_batchLines);
            auto const text =
                std::string_view { server->_batch }.substr(0, lines * server->_bomb.line.size());
            if (co_await writeAll(server, text) == Written::Stopped)
                co_return;
            left -= lines;
        }
        std::ignore = co_await writeAll(server, server->_bomb.suffix);
    }

    core::net::EventLoop* _loop;
    Bomb _bomb;
    std::string _batch;
    std::size_t _batchLines = 0;
    std::vector<std::byte> _request = std::vector<std::byte>(std::size_t { 4096 });
    std::unique_ptr<core::net::IListener> _listener;
    std::unique_ptr<core::net::ISocket> _socket;
    uint16_t _port = 0;
};

/// Turns @p loop for @p duration of the wall clock.
void turnFor(core::net::EventLoop& loop, std::chrono::milliseconds duration)
{
    auto const until = std::chrono::steady_clock::now() + duration;
    while (std::chrono::steady_clock::now() < until)
        std::ignore = loop.runOnce(5ms);
}

/// Turns @p loop until @p done holds, or for @p limit at most.
/// @return Whether @p done held.
template <typename Done>
[[nodiscard]] bool turnUntil(core::net::EventLoop& loop, Done const& done, std::chrono::milliseconds limit)
{
    auto const until = std::chrono::steady_clock::now() + limit;
    while (!done() && std::chrono::steady_clock::now() < until)
        std::ignore = loop.runOnce(1ms);
    return done();
}

/// @p count bytes of @p character.
[[nodiscard]] std::string repeated(std::size_t count, char character)
{
    auto text = std::string {};
    text.assign(count, character);
    return text;
}

/// The label of the error @p body (an incoming response's) ended with, reading it to its end and then its
/// trailers; "ok" when neither failed.
[[nodiscard]] std::string_view bodyOutcome(core::net::EventLoop& loop, core::http::IBodyReader& body)
{
    auto outcome = std::optional<core::http::HttpError> {};
    auto const drain = [](core::http::IBodyReader* reader,
                          std::optional<core::http::HttpError>* out) -> core::async::Task<void> {
        while (true)
        {
            auto chunk = co_await reader->read(std::size_t { 16 } * 1024);
            if (!chunk)
            {
                *out = std::move(chunk.error());
                co_return;
            }
            if (chunk->end == core::http::BodyEnd::Reached)
                break;
        }
        auto trailers = co_await reader->trailers();
        if (!trailers)
            *out = std::move(trailers.error());
    };
    REQUIRE(core::net::testing::blockOnWithin(loop, drain(&body, &outcome), ClientDeadline));
    if (!outcome)
        return "ok";
    return ClientWorld::labelOf(errorCodeOf(*outcome));
}

/// The response @p own names, taken from the store, and its incoming body.
[[nodiscard]] std::shared_ptr<core::http::IBodyReader> incomingBodyOf(
    ClientWorld& world, typed::Own<isoline::wasi::generated::http::types::IResponse>& own)
{
    auto released = world.call().release(world.host().resourceTypes().httpTypesResponse, own);
    REQUIRE(released.has_value());
    auto& response = dynamic_cast<HostResponse&>(**released);
    auto body = response.takeBody();
    auto* const incoming = std::get_if<IncomingBody>(&body);
    REQUIRE(incoming != nullptr);
    return incoming->reader;
}

/// What one GET to a BombServer came to.
struct Exchange
{
    std::string_view head;     ///< The label of the error send() failed with, or "ok".
    std::string_view trailers; ///< The label of the error the body or its trailers failed with, or "ok".
    std::size_t peak = 0;      ///< The most the host held at once, from the send to the trailers.
};

/// Sends a GET to a BombServer answering @p bomb, and reads the response's body and trailers when it has
/// one, measuring the peak.
[[nodiscard]] Exchange exchange(Bomb const& bomb)
{
    auto world = ClientWorld {};
    auto server = BombServer { world.loop, bomb };
    auto request = world.get(server.authority());
    auto outcome = Exchange { .head = "ok", .trailers = "ok" };
    auto const scope = AllocationScope {};
    auto response = world.send(std::move(request));
    if (response)
        outcome.trailers = bodyOutcome(world.loop, *incomingBodyOf(world, *response));
    else
        outcome.head = ClientWorld::labelOf(response.error());
    outcome.peak = scope.peakBytes();
    return outcome;
}

/// The label of a header-error, or "ok".
[[nodiscard]] std::string_view outcomeOf(
    typed::HostResult<std::expected<typed::Unit, HeaderError>> const& result)
{
    REQUIRE(result.has_value());
    if (result->has_value())
        return "ok";
    return std::visit(
        [](auto const& alternative) { return std::remove_cvref_t<decltype(alternative)>::Label; },
        result->error());
}

/// A request body of @p size bytes made as it is read, a chunk at a time, so that the test holds none of it.
class PatternBodyReader final: public core::http::IBodyReader
{
  public:
    explicit PatternBodyReader(std::size_t size): _size { size } {}

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> read(
        std::size_t maxBytes) override
    {
        auto const count = std::min(maxBytes, _size - _at);
        auto chunk = core::http::BodyChunk {};
        chunk.bytes.reserve(count);
        for (auto const at: std::views::iota(_at, _at + count))
            chunk.bytes.push_back(static_cast<std::byte>(at % 251));
        _at += count;
        chunk.end = _at == _size ? core::http::BodyEnd::Reached : core::http::BodyEnd::More;
        co_return chunk;
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        co_return core::http::Fields {};
    }

  private:
    std::size_t _size;
    std::size_t _at = 0;
};

/// What an echo of a pattern body came to.
struct Echoed
{
    uint16_t status = 0;      ///< The status.
    std::size_t bytes = 0;    ///< The body's bytes.
    std::size_t matching = 0; ///< Those equal to the pattern's byte at their offset.
    std::size_t peak = 0;     ///< The most the host held at once while it served the request.
};

/// Hands @p world's echo service a POST of @p size pattern bytes in-process, and reads the answer to its end
/// without keeping it, measuring the peak.
[[nodiscard]] Echoed echo(ServiceWorld& world, std::size_t size)
{
    auto echoed = Echoed {};
    auto const run =
        [](ComponentHttpHandler* handler, std::size_t bytes, Echoed* out) -> core::async::Task<void> {
        auto incoming = core::http::IncomingRequest {};
        auto method = core::http::Method::parse("POST");
        auto target = core::http::RequestTarget::parse("/echo");
        if (!method || !target)
            co_return;
        incoming.head.method = std::move(*method);
        incoming.head.target = std::move(*target);
        std::ignore = incoming.head.fields.append("host", "localhost");
        std::ignore = incoming.head.fields.append("content-length", std::to_string(bytes));
        incoming.body = std::make_unique<PatternBodyReader>(bytes);
        auto response = co_await handler->handle(std::move(incoming));
        if (!response)
            co_return;
        out->status = response->head.status;
        if (!response->body)
            co_return;
        while (true)
        {
            auto chunk = co_await response->body->next();
            if (!chunk)
                co_return;
            for (auto const byte: chunk->bytes)
            {
                if (byte == static_cast<std::byte>(out->bytes % 251))
                    ++out->matching;
                ++out->bytes;
            }
            if (chunk->end == core::http::BodyEnd::Reached)
                co_return;
        }
    };
    auto const scope = AllocationScope {};
    REQUIRE(
        core::net::testing::blockOnWithin(world.loop, run(&world.handler(), size, &echoed), ClientDeadline));
    echoed.peak = scope.peakBytes();
    return echoed;
}

/// What the network backend holds for a read that waits, beside the reader's own buffer: Windows' completion
/// ports receive into a buffer of their own, so that a reader may go away meanwhile.
/// @param readChunk The size of the reader's buffer.
[[nodiscard]] constexpr std::size_t heldByWaitingRead([[maybe_unused]] std::size_t readChunk)
{
#ifdef _WIN32
    return readChunk;
#else
    return 0;
#endif
}

} // namespace

TEST_CASE("HttpMemory.headerBomb")
{
    auto const limits = core::http::HttpLimits {};
    SECTION("an incoming response's head")
    {
        // A hundred thousand small fields, then a mebibyte of large ones: refused at maxFields and at
        // maxHeadBytes, the host holding no more than twice the head limit beyond what an ordinary response
        // costs it (the connection's read buffer and the exchange's own state).
        auto const ordinary = exchange(Bomb { .prefix = "HTTP/1.1 200 OK\r\ncontent-length: 0\r\n\r\n" });
        REQUIRE(ordinary.head == "ok");
        REQUIRE(ordinary.trailers == "ok");
        for (auto const& bomb:
             { Bomb { .prefix = "HTTP/1.1 200 OK\r\n", .line = "a: b\r\n", .repeat = 100'000 },
               Bomb { .prefix = "HTTP/1.1 200 OK\r\n",
                      .line = "x-large: " + repeated(1000, 'v') + "\r\n",
                      .repeat = 1024 } })
        {
            INFO("line: " << bomb.line.size() << " bytes, ordinary peak " << ordinary.peak);
            auto const bombed = exchange(bomb);
            CHECK(bombed.head == "HTTP-response-header-section-size");
            CHECK(bombed.peak <= ordinary.peak + (2 * limits.maxHeadBytes));
        }
    }
    SECTION("a guest's fields")
    {
        // The guest appends small lines, then large ones, until refused: size-exceeded at the head's limits,
        // the host holding no more than twice the head limit for them.
        for (auto const& value: { std::string {}, repeated(4096, 'v') })
        {
            INFO("value: " << value.size() << " bytes");
            auto rig = HttpRig { limits };
            auto own = rig.newFields();
            auto& fields = rig.fieldsOf(own);
            auto const scope = AllocationScope {};
            auto appended = std::size_t { 0 };
            auto outcome = std::string_view { "ok" };
            while (appended < 100'000)
            {
                outcome =
                    outcomeOf(fields.append(rig.call(), "a", FieldValue { value.begin(), value.end() }));
                if (outcome != "ok")
                    break;
                ++appended;
            }
            CHECK(outcome == "size-exceeded");
            CHECK(fields.data()->entries.size() <= limits.maxFields);
            CHECK(fields.data()->bytes <= limits.maxHeadBytes);
            CHECK(scope.peakBytes() <= 2 * limits.maxHeadBytes);
            // A clone is held to the same bounds: it is a copy of what passed them.
            auto const clone = fields.clone(rig.call());
            REQUIRE(clone.has_value());
            CHECK(outcomeOf(
                      rig.fieldsOf(*clone).append(rig.call(), "a", FieldValue { value.begin(), value.end() }))
                  == "size-exceeded");
        }
    }
}

TEST_CASE("HttpMemory.manyFields")
{
    // The guest fills one fields to the head's limit, then clones it until refused: each clone is within the
    // head's limits, but the store's fields, requests and responses together are held to maxHttpHostBytes,
    // and the host's allocations for them with it.
    auto const limits = core::http::HttpLimits {};
    auto wasiLimits = isoline::wasi::WasiLimits {};
    wasiLimits.maxHttpHostBytes = std::size_t { 1 } << 20U;
    auto rig = HttpRig { limits, wasiLimits };
    auto own = rig.newFields();
    auto& fields = rig.fieldsOf(own);
    auto const value = repeated(4096, 'v');
    while (outcomeOf(fields.append(rig.call(), "a", FieldValue { value.begin(), value.end() })) == "ok")
        ;
    REQUIRE(fields.data()->bytes * 2 > limits.maxHeadBytes);
    auto const scope = AllocationScope {};
    auto clones =
        std::vector<isoline::component::api::typed::Own<isoline::wasi::generated::http::types::IFields>> {};
    auto refused = false;
    while (clones.size() < 200)
    {
        auto clone = fields.clone(rig.call());
        if (!clone)
        {
            refused = true;
            break;
        }
        clones.push_back(std::move(*clone));
    }
    INFO("clones: " << clones.size());
    CHECK(refused);
    CHECK(clones.size() * fields.data()->bytes <= wasiLimits.maxHttpHostBytes);
    CHECK(scope.peakBytes() <= 2 * wasiLimits.maxHttpHostBytes);
}

// A fields whose entries a guest deleted holds no room for them: their bytes are given back to the store's
// budget, and a guest may keep as many fields as it has handles.
TEST_CASE("HttpMemory.emptiedFields")
{
    constexpr auto Fields = std::size_t { 200 };
    auto rig = HttpRig {};
    auto owns = std::vector<typed::Own<isoline::wasi::generated::http::types::IFields>> {};
    owns.reserve(Fields);
    auto const before = isoline::testing::allocationCounts().liveBytes;
    for ([[maybe_unused]] auto const each: std::views::iota(std::size_t { 0 }, Fields))
    {
        auto& fields = rig.fieldsOf(owns.emplace_back(rig.newFields()));
        for ([[maybe_unused]] auto const entry:
             std::views::iota(std::size_t { 0 }, FieldsLimits {}.maxEntries))
        {
            auto const appended = fields.append(rig.call(), "v", FieldValue {});
            REQUIRE(appended.has_value());
            REQUIRE(appended->has_value());
        }
        auto const removed = fields.deleteFunction(rig.call(), "v");
        REQUIRE(removed.has_value());
        REQUIRE(removed->has_value());
    }
    auto const held = (isoline::testing::allocationCounts().liveBytes - before) / Fields;
    CAPTURE(held);
    // Itself, its handle and its place in the store; the room of its 100 entries alone is over 5,000 bytes.
    CHECK(held <= 1'024);
}

TEST_CASE("HttpMemory.trailerBomb")
{
    // A chunked response whose trailer section is a mebibyte: its head and body are taken, the trailers are
    // refused past maxTrailerBytes, and the host holds no more than twice the trailer limit beyond what the
    // same response without trailers costs it.
    auto const limits = core::http::HttpLimits {};
    constexpr auto Chunked =
        std::string_view { "HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n" };
    auto const ordinary = exchange(Bomb { .prefix = std::string { Chunked } + "\r\n" });
    REQUIRE(ordinary.head == "ok");
    REQUIRE(ordinary.trailers == "ok");
    auto const bombed = exchange(Bomb { .prefix = std::string { Chunked },
                                        .line = "x-trailer: " + repeated(1000, 't') + "\r\n",
                                        .repeat = 1024,
                                        .suffix = "\r\n" });
    INFO("ordinary peak " << ordinary.peak);
    CHECK(bombed.head == "ok");
    CHECK(bombed.trailers == "HTTP-response-trailer-section-size");
    CHECK(bombed.peak <= ordinary.peak + (2 * limits.maxTrailerBytes));
}

TEST_CASE("HttpMemory.manyRequestsInFlight")
{
    // The guest starts sends to a server that never answers, one after another, until one is refused: it is
    // refused with connection-limit-reached at the client's per-origin cap, and at its total cap across
    // origins, at once; what the host holds for the sends in flight stays within the budget; and every send
    // ends at its first-byte timeout.
    struct Caps
    {
        std::size_t perOrigin; ///< HttpClientOptions::maxConnectionsPerOrigin.
        std::size_t total;     ///< HttpClientOptions::maxConnectionsTotal.
        std::size_t origins;   ///< The silent servers sent to, in turn.
    };
    // The per-origin cap, then the total cap over three origins each below theirs.
    for (auto const caps: { Caps { .perOrigin = 16, .total = 256, .origins = 1 },
                            Caps { .perOrigin = 16, .total = 24, .origins = 3 } })
    {
        auto const limits = core::http::HttpLimits {};
        // Longer than it takes to start all of them, which took up to 750 ms on Windows, 30 ms each: else the
        // first ends before the last is refused.
        constexpr auto FirstByteTimeout = std::chrono::nanoseconds { 2s };
        INFO("per origin " << caps.perOrigin << ", total " << caps.total << ", origins " << caps.origins);
        auto options = core::http::HttpClientOptions {};
        options.maxConnectionsPerOrigin = caps.perOrigin;
        options.maxConnectionsTotal = caps.total;
        auto world =
            ClientWorld { isoline::wasi::http::testing::policyOf({ "127.0.0.0/8:*" }), nullptr, options };
        using Outcome =
            std::expected<typed::Own<isoline::wasi::generated::http::types::IResponse>, ErrorCode>;
        // Before the servers: their destruction turns the loop, which may resume a send that writes its
        // outcome.
        auto outcomes = std::vector<std::optional<typed::HostResult<Outcome>>>(caps.total + 1);
        auto servers = std::vector<std::unique_ptr<TestServer>> {};
        for ([[maybe_unused]] auto const index: std::views::iota(std::size_t { 0 }, caps.origins))
            servers.push_back(std::make_unique<TestServer>(world.loop, Reply {}, ServerMode::Silent));
        auto const start = [](HostClient* client,
                              typed::HostCall call,
                              typed::Own<isoline::wasi::generated::http::types::IRequest> own,
                              std::optional<typed::HostResult<Outcome>>* out) -> core::async::Task<void> {
            *out = co_await client->send(call, std::move(own));
        };
        auto const expected = std::min(caps.total, caps.perOrigin * caps.origins);
        auto started = std::size_t { 0 };
        auto peak = std::size_t { 0 };
        {
            auto const scope = AllocationScope {};
            for (auto const index: std::views::iota(std::size_t { 0 }, expected + 1))
            {
                auto timeouts = std::make_shared<OptionsData>();
                timeouts->firstByte = static_cast<Duration>(FirstByteTimeout.count());
                auto const port = servers[index % caps.origins]->port();
                auto request = world.request(RequestLine { .pathWithQuery = "/",
                                                           .scheme = Scheme { std::in_place_index<0> },
                                                           .authority = "127.0.0.1:" + std::to_string(port) },
                                             std::make_shared<FieldsData>(),
                                             timeouts);
                world.loop.spawn(start(&world.client(), world.call(), std::move(request), &outcomes[index]));
                ++started;
                // Each send dials (its server accepts) before the next starts, or is refused: what it holds
                // is in flight. Bounded below the first-byte timeout, so that a loaded machine only slows it.
                auto const accepted = [&servers] {
                    auto total = std::size_t { 0 };
                    for (auto const& server: servers)
                        total += server->accepts;
                    return total;
                };
                std::ignore = turnUntil(
                    world.loop, [&] { return outcomes[index].has_value() || accepted() > index; }, 200ms);
                turnFor(world.loop, 5ms);
                if (outcomes[index].has_value())
                    break;
            }
            peak = scope.peakBytes();
        }
        CHECK(started == expected + 1);
        auto const& refused = outcomes[expected];
        REQUIRE(refused.has_value());
        REQUIRE(refused->has_value());
        CHECK(ClientWorld::caseOf(**refused) == "connection-limit-reached");
        // The sends before it are all in flight, none answered.
        CHECK(std::ranges::none_of(std::span { outcomes }.first(expected),
                                   [](auto const& outcome) { return outcome.has_value(); }));
        auto accepts = std::size_t { 0 };
        for (auto const& server: servers)
            accepts += server->accepts;
        CHECK(accepts == expected);
        // Each send in flight may hold its connection's read buffer and a response head.
        CHECK(peak
              <= expected
                     * (limits.maxReadChunk + heldByWaitingRead(limits.maxReadChunk) + limits.maxHeadBytes));
        // Every send ends at its first-byte timeout, the store and its connections released.
        std::ignore = turnUntil(
            world.loop,
            [&] {
                return std::ranges::all_of(std::span { outcomes }.first(expected),
                                           [](auto const& outcome) { return outcome.has_value(); });
            },
            10s);
        for (auto const& outcome: std::span { outcomes }.first(expected))
        {
            REQUIRE(outcome.has_value());
            REQUIRE(outcome->has_value());
            CHECK(ClientWorld::caseOf(**outcome) == "HTTP-response-timeout");
        }
    }
}

TEST_CASE("HttpMemory.serviceEchoBounded")
{
    // A service streams a request body back: what the host holds while it echoes 16 MiB is what it holds for
    // one read chunk, give or take four of the connection's read chunks.
    auto const chunk = core::http::HttpLimits {}.maxReadChunk;
    auto const guest = isoline::wasi::testing::componentBytes(StreamingEchoGuest);
    auto world = ServiceWorld { guest };
    auto const small = echo(world, chunk);
    REQUIRE(small.status == 200);
    REQUIRE(small.bytes == chunk);
    CHECK(small.matching == chunk);
    constexpr auto Large = std::size_t { 16 } * 1024 * 1024;
    auto const large = echo(world, Large);
    CHECK(large.status == 200);
    CHECK(large.bytes == Large);
    CHECK(large.matching == Large);
    INFO("small " << small.peak << ", large " << large.peak);
    CHECK(large.peak <= small.peak + (4 * chunk));
}
