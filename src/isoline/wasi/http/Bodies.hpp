// SPDX-License-Identifier: Apache-2.0
#pragma once
// wasi:http's bodies and trailers (P14b D6, Task 12): streams in, body sources out, trailers by future.
//
// A guest's body (`request.new`, `response.new`) is its `contents` stream and `trailers` future, adopted by
// the host and held by the message (GuestBody). Sent, they become a core::http body source (GuestBodySource)
// fed by a rendezvous channel: the guest's write completes only once the connection took its chunk, so at
// most one chunk per body is in host memory. Consumed by the guest again (`consume-body`, a middleware's
// echo), they are handed back as they are. An incoming body (core::http's IBodyReader, held by share) is
// pumped to the guest's stream a chunk at a time as the guest reads, and its trailers resolve the trailers
// future.

#include <core/async/Task.hpp>
#include <core/async/WhenAny.hpp>
#include <core/http/Body.hpp>
#include <core/net/EventLoop.hpp>

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/HostStreams.hpp>
#include <isoline/wasi/Pump.hpp>
#include <isoline/wasi/SlotQueue.hpp>
#include <isoline/wasi/generated/http/types.hpp>
#include <isoline/wasi/http/ErrorMapping.hpp>
#include <isoline/wasi/http/HostFields.hpp>

namespace isoline::wasi::http
{

/// What a body's trailers future carries: `result<option<trailers>, error-code>`.
using TrailersResult = std::expected<std::optional<typed::Own<generated::http::types::IFields>>, ErrorCode>;

/// What a message's result future carries: `result<_, error-code>`.
using BodyResult = std::expected<typed::Unit, ErrorCode>;

/// Which message a body belongs to: selects its body-size error code.
enum class BodyOf : uint8_t
{
    Request,  ///< `HTTP-request-body-size`.
    Response, ///< `HTTP-response-body-size`.
};

/// The length a guest's headers declare: their one `content-length`, a decimal (D5). None when absent,
/// repeated with different values, or not a number (the body is then chunked).
[[nodiscard]] std::optional<uint64_t> declaredLength(FieldsData const& headers);

/// @p headers as a message head's fields: every framing field (core::http::isFramingField:
/// `content-length`, `te`, …) left out, as the connection writes its own (D5), and every forbidden one
/// (ForbiddenFieldRows: `host` and the hop-by-hop fields), which only an incoming message a middleware
/// forwards carries, and which are the connection's too (D9).
[[nodiscard]] core::http::Fields headFieldsOf(FieldsData const& headers);

/// The state of a message's result future (D6): resolved once, by the send's writeBody, by the guest's `res`
/// future at `consume-body`, or ok when the message is dropped unsent. Thread-safe.
class BodyResultState
{
  public:
    /// Resolves it with @p value, unless it already was; wakes a waiting read.
    void resolve(BodyResult value);

    /// Its value, or none while pending; keeps @p waker when pending.
    [[nodiscard]] std::optional<BodyResult> poll(component::api::Waker const& waker);

    /// Its value, or none while pending.
    [[nodiscard]] std::optional<BodyResult> peek();

  private:
    std::mutex _mutex;
    std::optional<BodyResult> _value;
    std::optional<component::api::Waker> _waker;
};

/// A message's result future, held until it is resolved: resolves it ok when dropped unresolved (a message
/// dropped unsent, D6). Move-only.
class PendingBodyResult
{
  public:
    /// @param state The state.
    explicit PendingBodyResult(std::shared_ptr<BodyResultState> state) noexcept: _state { std::move(state) }
    {
    }
    PendingBodyResult(PendingBodyResult const&) = delete;
    PendingBodyResult& operator=(PendingBodyResult const&) = delete;
    PendingBodyResult(PendingBodyResult&& other) noexcept = default;
    PendingBodyResult& operator=(PendingBodyResult&& other) noexcept;
    ~PendingBodyResult();

    /// Takes the state: whoever takes it resolves it.
    [[nodiscard]] std::shared_ptr<BodyResultState> take() noexcept { return std::move(_state); }

  private:
    std::shared_ptr<BodyResultState> _state;
};

/// The future a guest reads a message's result from.
/// @return It; or the store's refusal.
[[nodiscard]] std::expected<component::api::HostFuture<BodyResult>, component::api::ComponentCallError>
bodyResultFuture(component::api::ComponentStore& store, std::shared_ptr<BodyResultState> state);

/// A guest's body, as `request.new`/`response.new` adopted it.
struct GuestBody
{
    std::optional<component::api::HostStream<uint8_t>> contents; ///< None for no body.
    component::api::HostFuture<TrailersResult> trailers;         ///< The trailers.
    PendingBodyResult result;                                    ///< The result future's state.
};

/// An incoming body: core::http's reader, by share (D6).
struct IncomingBody
{
    std::shared_ptr<core::http::IBodyReader> reader; ///< The body.
    std::shared_ptr<BodyResultState> result {};      ///< Where the guest's `res` goes; none ignores it.
};

/// A body the guest consumed: a second `consume-body` cannot reach it (the own is gone).
struct ConsumedBody
{
};

/// A message's body.
using MessageBody = std::variant<GuestBody, IncomingBody, ConsumedBody>;

/// What the pump of a body counts for, in place of PumpHeldBytes: a guest's body waits on both sides of its
/// channel, a peer's in a race with its cut-off, and both carry HTTP's errors, which are large.
inline constexpr auto BodyHeldBytes = std::size_t { 7168 } + (2 * ReservedChunkBytes);

/// What a sent guest body shares between its stream's pump (the guest's side) and the body source (the
/// connection's): a rendezvous of one chunk, and the trailers.
class GuestBodyChannel
{
  public:
    /// The outcome of the guest's trailers future: its fields, none, or its error.
    using Trailers = std::expected<std::optional<FieldsData>, ErrorCode>;

    /// @param loop The loop both sides run on.
    explicit GuestBodyChannel(core::net::EventLoop& loop);

    /// The guest wrote @p chunk: hands it to the source, its charge with it, and completes once it took it.
    /// @return How many it took (all); or the end of the channel (the source went away).
    [[nodiscard]] core::async::Task<std::expected<std::size_t, ErrorCode>> write(HeldBytes chunk);

    /// The guest closed its stream.
    void finish();

    /// The guest's trailers future resolved with @p trailers.
    void resolveTrailers(Trailers trailers);

    /// The next chunk the guest wrote; empty at the end, none when the channel closed.
    [[nodiscard]] core::async::Task<std::optional<HeldBytes>> next();

    /// The trailers; none when the channel closed first.
    [[nodiscard]] core::async::Task<std::optional<Trailers>> trailers();

    /// The source is gone: a waiting write ends.
    void close();

  private:
    SlotQueue<HeldBytes> _chunks;
    SlotQueue<uint8_t> _taken;
    SlotQueue<Trailers> _trailers;
};

/// The guest's contents and trailers as a core::http body source (D6): its length the declared one, else
/// chunked; trailers possible only without a declared length (a length-framed body cannot carry them, and
/// the guest's are then dropped). A stream that ends short of, or runs past, its declared length fails with
/// the body-size code of its message, carrying the actual size.
class GuestBodySource final: public core::http::IBodySource
{
  public:
    /// @param channel The channel the guest's pump feeds.
    /// @param knownLength The declared length (declaredLength()).
    /// @param of Which message it is the body of.
    GuestBodySource(std::shared_ptr<GuestBodyChannel> channel,
                    std::optional<uint64_t> knownLength,
                    BodyOf of);
    ~GuestBodySource() override;
    GuestBodySource(GuestBodySource const&) = delete;
    GuestBodySource& operator=(GuestBodySource const&) = delete;
    GuestBodySource(GuestBodySource&&) = delete;
    GuestBodySource& operator=(GuestBodySource&&) = delete;

    [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override { return _knownLength; }
    [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override;
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override;
    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override;

  private:
    /// The body-size error for @p size bytes.
    [[nodiscard]] core::http::HttpError sizeError(uint64_t size) const;

    std::shared_ptr<GuestBodyChannel> _channel;
    std::optional<uint64_t> _knownLength;
    BodyOf _of;
    uint64_t _sent = 0;
    HeldBytes _charged {}; ///< What the chunk next() gave last counts for, its bytes the connection's.
};

/// Cuts off the reads of an incoming body, which wait for a peer that may never send: core::http's
/// IBodyReader has no cancel, but a read ends once its flow is asked to stop. On the loop's thread.
class BodyCutOff
{
  public:
    /// @param loop The loop the reads run on.
    explicit BodyCutOff(core::net::EventLoop& loop): _wakes { loop } {}

    /// Ends the read that waits, on the loop's next turns, and every later one at once.
    void cut() noexcept { _wakes.close(); }

    /// Runs @p read, one at a time, until it ends or is cut off; none of it is left then. A read cut off
    /// leaves its connection unusable: the reader is to be let go.
    /// @return What it read, or nothing: it was cut off.
    template <typename T>
    [[nodiscard]] core::async::Task<std::optional<T>> orCut(core::async::Task<T> read)
    {
        auto result = std::optional<T> {};
        if (_wakes.isClosed())
            co_return result;
        std::ignore = co_await core::async::whenAny(readInto(std::move(read), &result), untilWoken());
        co_return result;
    }

  private:
    /// Runs @p read into @p result, then wakes untilWoken(): the race's end alone would end that by an
    /// exception, once a chunk.
    template <typename T>
    [[nodiscard]] core::async::Task<void> readInto(core::async::Task<T> read, std::optional<T>* result)
    {
        result->emplace(co_await std::move(read));
        _wakes.push(uint8_t { 1 });
    }

    /// Completes once the read ended, or was cut off.
    [[nodiscard]] core::async::Task<void> untilWoken() { std::ignore = co_await _wakes.pop(); }

    SlotQueue<uint8_t> _wakes; ///< The read's end; closed: cut off.
};

/// An incoming body as a body source (D9: a middleware forwards the request it was handed, or the response it
/// received): chunked, its trailers the reader's, a chunk of at most @p maxChunk bytes at a time, each
/// counted against the forwarding store's budget until the connection asks for the next.
class IncomingBodySource final: public core::http::IBodySource
{
  public:
    /// @param reader The body (its share).
    /// @param maxChunk The most bytes of one chunk.
    /// @param reserve What it holds of the store's budget; null: there was no room, and the body fails.
    IncomingBodySource(std::shared_ptr<core::http::IBodyReader> reader,
                       std::size_t maxChunk,
                       PumpReserve reserve) noexcept:
        _reader { std::move(reader) }, _maxChunk { maxChunk }, _reserve { std::move(reserve) }
    {
    }

    [[nodiscard]] std::optional<uint64_t> knownLength() const noexcept override { return std::nullopt; }

    [[nodiscard]] core::http::TrailerIntent trailerIntent() const noexcept override
    {
        return core::http::TrailerIntent::Possible;
    }

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::BodyChunk>> next() override;

    [[nodiscard]] core::async::Task<core::http::HttpResult<core::http::Fields>> trailers() override
    {
        return _reader->trailers();
    }

  private:
    std::shared_ptr<core::http::IBodyReader> _reader;
    std::size_t _maxChunk;
    PumpReserve _reserve;
    HeldBytes _charged {}; ///< What the chunk next() gave last counts for, its bytes the connection's.
};

/// Whether a guest's body is sent.
enum class BodyFeed : uint8_t
{
    Refused = 0, ///< The store's streams hold too many bytes: the channel is closed, and the body fails.
    Started,     ///< It is.
};

/// Feeds @p channel from @p body: pipes its stream (none: ends at once) and its trailers future. Called on
/// the store's thread; the stream's pump runs on @p loop, a chunk of at most @p maxChunk bytes at a time.
/// @param fieldsType `wasi:http/types#fields`, the trailers' type.
/// @param budget The store's WasiContext::streamBytes(), which a stream's pump counts against.
/// @return Whether it is fed; or the store's refusal.
[[nodiscard]] std::expected<BodyFeed, component::api::ComponentCallError> feedChannel(
    core::net::EventLoop& loop,
    GuestBody& body,
    std::shared_ptr<GuestBodyChannel> channel,
    component::api::HostResourceType const& fieldsType,
    std::size_t maxChunk,
    std::shared_ptr<HostByteBudget> budget);

/// The state an incoming body's trailers future reads: its trailers once its reader reached the end, or its
/// error. Thread-safe.
class IncomingTrailersState
{
  public:
    /// The outcome: the fields (empty for none), or the error.
    using Outcome = std::expected<core::http::Fields, ErrorCode>;

    /// Resolves it with @p outcome, unless it already was.
    void resolve(Outcome outcome);

    /// Its outcome, or none while pending; keeps @p waker when pending.
    [[nodiscard]] std::optional<Outcome> poll(component::api::Waker const& waker);

    /// Its outcome, or none while pending.
    [[nodiscard]] std::optional<Outcome> peek();

  private:
    std::mutex _mutex;
    std::optional<Outcome> _outcome;
    std::optional<component::api::Waker> _waker;
};

/// core::http's body reader as a pump source: one read per demand, and at its end the trailers, which
/// resolve @p trailers (an error does too). Dropped before the end (the guest dropped the stream), it
/// resolves them with `internal-error`, and a read that waits for the peer ends then.
class BodyReaderSource final: public IByteSource<ErrorCode>
{
  public:
    /// @param loop The loop it is read on.
    /// @param reader The body (its share).
    /// @param trailers Where its trailers go.
    BodyReaderSource(core::net::EventLoop& loop,
                     std::shared_ptr<core::http::IBodyReader> reader,
                     std::shared_ptr<IncomingTrailersState> trailers);
    ~BodyReaderSource() override;
    BodyReaderSource(BodyReaderSource const&) = delete;
    BodyReaderSource& operator=(BodyReaderSource const&) = delete;
    BodyReaderSource(BodyReaderSource&&) = delete;
    BodyReaderSource& operator=(BodyReaderSource&&) = delete;

    [[nodiscard]] core::async::Task<std::expected<ByteChunk, ErrorCode>> read(std::size_t maxBytes) override;
    void unread(std::vector<std::byte> bytes) noexcept override;
    void abandon() noexcept override { _cutOff.cut(); }

  private:
    std::shared_ptr<core::http::IBodyReader> _reader;
    std::shared_ptr<IncomingTrailersState> _trailers;
    BodyCutOff _cutOff;
};

/// What `consume-body` hands the guest.
using ConsumedStreams =
    std::tuple<component::api::HostStream<uint8_t>, component::api::HostFuture<TrailersResult>>;

/// Hands @p body to the guest (`consume-body`, D6): a guest body as it is, an incoming one pumped from its
/// reader (chunks of @p maxChunk bytes) with its trailers future (immutable fields of @p fields); the guest's
/// @p res resolves the body's result. Called on the store's thread.
/// @param budget The store's WasiContext::streamBytes(), which the pump counts against; with no room for it,
///        the stream ends at once and the trailers fail with `internal-error`.
/// @return The stream and the trailers future; or the store's refusal.
[[nodiscard]] std::expected<ConsumedStreams, component::api::ComponentCallError> consumeBody(
    component::api::ComponentStore& store,
    core::net::EventLoop& loop,
    MessageBody body,
    typed::PassedFuture<BodyResult> const& res,
    FieldsEnvironment const& fields,
    std::size_t maxChunk,
    std::shared_ptr<HostByteBudget> budget);

} // namespace isoline::wasi::http
