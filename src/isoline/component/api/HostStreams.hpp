// SPDX-License-Identifier: Apache-2.0
#pragma once
// Host streams and futures (P12 Task 7b, D11): the host's producers and consumers of the ends a guest reads
// or writes, after Wasmtime 51's StreamProducer, StreamConsumer, FutureProducer and FutureConsumer, without
// Rust's Future. The host is asked on the store's thread, inside a guest's copy (or the drain its Waker
// posts), and moves elements only then, through the guest's own buffer: no late write reaches guest memory.

#include <core/Assert.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/CallError.hpp>
#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/Typed.hpp>
#include <isoline/component/canonical/Trap.hpp>
#include <isoline/component/canonical/Values.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/HostEnds.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/runtime/Streams.hpp>
#include <isoline/runtime/Abrupt.hpp>

namespace isoline::component::api
{

/// What a producer or a consumer answers a copy it is asked to serve (D11): Pending carries no result.
using Progress = runtime::HostProgress;

/// Whether the host is asked to finish a copy now: a guest cancels it.
using Finish = runtime::HostFinish;

/// What a producer or a consumer that answered Pending keeps, to have the store ask it again once it can go
/// on. Copyable; wake() may be called from any thread, any number of times, after the store too, where it
/// does nothing. One preallocated record per host end: a wake allocates nothing.
class Waker
{
  public:
    /// @param record The end's completion record.
    explicit Waker(runtime::CompletionHandle record) noexcept: _record { std::move(record) } {}

    /// Has the store ask again, in the next turn of its loop (ComponentStore::tick(), runUntil(), or a
    /// waiting call's loop).
    void wake() const noexcept { _record.post(); }

  private:
    runtime::CompletionHandle _record;
};

namespace detail
{
    /// Whether @p T is an integer whose guest bytes are its host bytes: a byte on every host, which has no
    /// byte order, and a wider one on a little-endian host (the canonical ABI's byte order). Only such a row
    /// offers direct buffers: a float's NaNs are canonicalized as they cross (T6a's byte path keeps them off
    /// it too), which bytes copied in place would skip.
    template <typename T>
    concept IsDirectRow =
        typed::detail::IsIntegerRow<T> && (sizeof(T) == 1 || std::endian::native == std::endian::little);

    /// Whether @p T may be the elements of a host stream or future: a typed row, owns among it too (as
    /// Wasmtime 51's Resource<T> items), or none.
    template <typename T>
    concept IsHostElement = std::is_same_v<T, typed::Unit> || requires { typed::TypeOf<T>::HoldsOwn; };

    /// Whether @p T's elements may hold owns, which move between the host's table and the guest's.
    template <typename T>
    concept HoldsOwns = !std::is_same_v<T, typed::Unit> && typed::TypeOf<T>::HoldsOwn;

    /// The owns of the elements a producer writes leave the host for the guest, before they are lowered:
    /// the host must hold each (as often as it occurs), and holds it no more.
    /// @param state The store's state.
    /// @param owns The owns.
    /// @return Nothing; or HostEndFailed when the host does not hold one of them, nothing released.
    [[nodiscard]] std::expected<void, canonical::Trap> releaseHostOwns(
        StoreState& state, std::span<canonical::ResourceValue const> owns);

    /// The owns of a write whose lowering trapped, which left the guest's table again: the host holds them
    /// again (StoreState::returned()), so each is given back or destroyed once.
    /// @param state The store's state.
    /// @param owns The owns.
    void returnHostOwns(StoreState& state, std::span<canonical::ResourceValue const> owns) noexcept;

    /// The owns of the elements a consumer reads, which left the guest's table: the host holds them, within
    /// maxHostOwns and the live-bytes budget; past either, the store destroys them as it locks down (D13).
    /// @param state The store's state.
    /// @param owns The owns.
    /// @return Nothing; or HostOwns or LiveValueBytes, which the guest's copy ends in.
    [[nodiscard]] std::expected<void, canonical::Trap> holdHostOwns(
        StoreState& state, std::span<canonical::ResourceValue const> owns);

    /// Empties the owns among @p elements: the guest took them.
    template <typename T>
    void consumeOwns(std::span<T> elements) noexcept
    {
        auto const consume = [](auto& own) {
            typed::detail::HandleAccess::consume(own);
        };
        for (auto& element: elements)
            typed::detail::forEachOwn<T>(element, consume);
    }

    /// The failure of an operation on an end the host does not hold as asked: ArgumentMismatch.
    /// @param why What is amiss.
    /// @return The error.
    [[nodiscard]] inline ComponentCallError notHeldEnd(std::string why)
    {
        return callError(ComponentCallFailure::ArgumentMismatch,
                         canonical::ValueError { .code = canonical::ValueErrorCode::TypeMismatch,
                                                 .path = {},
                                                 .detail = std::move(why) });
    }

    /// The guest buffer a host serves, which every host-served buffer is (a host end's other end is a
    /// guest's).
    /// @param buffer The buffer (checked).
    /// @return It.
    [[nodiscard]] inline runtime::GuestBuffer& guestBufferOf(runtime::IElementBuffer& buffer) noexcept
    {
        auto* const guest = dynamic_cast<runtime::GuestBuffer*>(&buffer);
        Require(guest != nullptr);
        return *guest;
    }
} // namespace detail

/// The guest's pending read a producer writes into: at most remaining() elements.
template <typename T>
    requires detail::IsHostElement<T>
class Destination
{
  public:
    /// @param state The store's state, whose table the owns of written elements leave.
    /// @param buffer The guest's buffer, valid while the producer is asked.
    Destination(StoreState& state, runtime::IWritableBuffer& buffer) noexcept:
        _state { &state }, _buffer { &buffer }
    {
    }

    /// @return The elements the guest still takes.
    [[nodiscard]] uint32_t remaining() const noexcept { return _buffer->remain(); }

    /// Writes the first elements of @p elements the guest takes, at most remaining(); the producer keeps
    /// the rest.
    /// @param elements The elements.
    /// @return How many the guest took; or the trap their lowering ended in, which the guest's copy then
    ///         ends in too (the producer's answer no longer counts).
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> write(std::span<T const> elements)
        requires(!detail::HoldsOwns<T>)
    {
        auto const count = static_cast<uint32_t>(std::min<std::size_t>(elements.size(), remaining()));
        if (count == 0)
            return 0;
        auto built = build(elements.first(count));
        auto written =
            built.and_then([&](canonical::Values const& values) { return _buffer->write(values, count); });
        if (!written)
            return fail(std::move(written.error()));
        return count;
    }

    /// Writes the first elements of @p elements the guest takes, at most remaining(), and moves their owns
    /// to the guest: each element taken is left with empty owns; the producer keeps the rest. When their
    /// lowering traps, the guest takes none: the owns are the host's again, and the elements keep them.
    /// @param elements The elements (each own not empty: an empty one is the trap HostEndFailed).
    /// @return How many the guest took; or the trap their lowering ended in, which the guest's copy then
    ///         ends in too (the producer's answer no longer counts).
    [[nodiscard]] std::expected<uint32_t, canonical::Trap> write(std::span<T> elements)
        requires detail::HoldsOwns<T>
    {
        auto const count = static_cast<uint32_t>(std::min<std::size_t>(elements.size(), remaining()));
        if (count == 0)
            return 0;
        auto const taken = elements.first(count);
        if (std::ranges::any_of(taken,
                                [](T const& element) { return typed::detail::holdsEmptyOwn(element); }))
            return fail(canonical::trapOf(canonical::TrapCode::HostEndFailed));
        auto built = build(std::span<T const> { taken });
        if (!built)
            return fail(std::move(built.error()));
        auto const owns = runtime::ownsOf(*built);
        if (auto released = detail::releaseHostOwns(*_state, owns); !released)
            return fail(std::move(released.error()));
        if (auto written = _buffer->write(*built, count); !written)
        {
            // The lowering took the owns out of the guest's table again: they are the host's once more.
            detail::returnHostOwns(*_state, owns);
            return fail(std::move(written.error()));
        }
        detail::consumeOwns(taken);
        return count;
    }

    /// Writes in place: @p fill is given the guest's bytes of the remaining() elements and answers how many
    /// elements it wrote into them, at most remaining() (checked). The bytes are those of @p fill's call
    /// only, and cannot go stale in it: guest code could grow and move the memory, but the store may not be
    /// entered while @p fill runs (a contract violation: runtime::NoStoreEntry).
    /// @param fill `uint32_t(std::span<std::byte>)`.
    /// @return The elements it wrote, now moved.
    template <typename Fill>
        requires detail::IsDirectRow<T> && std::is_invocable_r_v<uint32_t, Fill, std::span<std::byte>>
    uint32_t writeDirect(Fill&& fill)
    {
        auto& guest = detail::guestBufferOf(*_buffer);
        auto count = uint32_t { 0 };
        {
            auto const noEntry = runtime::NoStoreEntry { guest.store() };
            count = std::invoke(std::forward<Fill>(fill), guest.directBytes());
        }
        guest.advance(count);
        return count;
    }

    /// @return The trap a write() ended in, if one did.
    [[nodiscard]] std::optional<canonical::Trap> const& failure() const noexcept { return _failure; }

  private:
    /// Records @p trap as the write's failure.
    /// @return It, as the write's error.
    [[nodiscard]] std::unexpected<canonical::Trap> fail(canonical::Trap trap)
    {
        _failure = trap;
        return std::unexpected { std::move(trap) };
    }

    /// @p elements as the guest's element values.
    [[nodiscard]] std::expected<canonical::Values, canonical::Trap> build(std::span<T const> elements)
    {
        auto& guest = detail::guestBufferOf(*_buffer);
        auto const& type = guest.elementType();
        if constexpr (std::is_same_v<T, typed::Unit>)
        {
            // A payload of none carries no value: no roots, the count travels apart.
            auto none =
                canonical::ValueBuilder { *guest.site().side.arena, {}, guest.store().liveBytes() }.finish();
            Require(none.has_value());
            return std::move(*none);
        }
        else
        {
            Require(type.arena != nullptr && type.element.has_value());
            auto const roots = std::vector<types::TypeId>(elements.size(), *type.element);
            auto builder = canonical::ValueBuilder { *type.arena, roots, guest.store().liveBytes() };
            for (auto const& element: elements)
                typed::TypeOf<T>::write(builder, element);
            auto built = builder.finish();
            if (!built)
                return std::unexpected { canonical::trapOf(canonical::TrapCode::HostEndFailed) };
            return std::move(*built);
        }
    }

    StoreState* _state;
    runtime::IWritableBuffer* _buffer;
    std::optional<canonical::Trap> _failure {};
};

/// The guest's pending write a consumer reads out of: at most remaining() elements.
template <typename T>
    requires detail::IsHostElement<T>
class Source
{
  public:
    /// @param state The store's state, whose table the owns of read elements join.
    /// @param buffer The guest's buffer, valid while the consumer is asked.
    Source(StoreState& state, runtime::IReadableBuffer& buffer) noexcept:
        _state { &state }, _buffer { &buffer }
    {
    }

    /// @return The elements the guest still offers.
    [[nodiscard]] uint32_t remaining() const noexcept { return _buffer->remain(); }

    /// Reads at most @p count elements, at most remaining(). The owns among them are the host's: the
    /// consumer drops them, passes them on or leaves them to the store's end.
    /// @return Them; or the trap their lift ended in (or HostOwns or LiveValueBytes when the host cannot
    ///         hold their owns), which the guest's copy then ends in too.
    [[nodiscard]] std::expected<std::vector<T>, canonical::Trap> read(uint32_t count)
    {
        count = std::min(count, remaining());
        auto read = _buffer->read(count);
        if (!read)
            return fail(std::move(read.error()));
        if constexpr (detail::HoldsOwns<T>)
            if (auto held = detail::holdHostOwns(*_state, runtime::ownsOf(*read)); !held)
                return fail(std::move(held.error()));
        auto elements = std::vector<T> {};
        if constexpr (std::is_same_v<T, typed::Unit>)
            elements.resize(count);
        else
        {
            elements.reserve(read->rootCount());
            for (auto const index: std::views::iota(std::size_t { 0 }, read->rootCount()))
            {
                auto element = typed::TypeOf<T>::read(read->root(index));
                // The end's elements matched T when it was piped: a mismatch here is a bug of ours.
                Require(element.has_value());
                elements.push_back(std::move(*element));
            }
        }
        return elements;
    }

    /// Reads in place: @p take is given the guest's bytes of the remaining() elements and answers how many
    /// elements it read out of them, at most remaining() (checked). The bytes are those of @p take's call
    /// only, as Destination::writeDirect()'s are: the store may not be entered while it runs.
    /// @param take `uint32_t(std::span<std::byte const>)`.
    /// @return The elements it read, now moved.
    template <typename Take>
        requires detail::IsDirectRow<T> && std::is_invocable_r_v<uint32_t, Take, std::span<std::byte const>>
    uint32_t readDirect(Take&& take)
    {
        auto& guest = detail::guestBufferOf(*_buffer);
        auto count = uint32_t { 0 };
        {
            auto const noEntry = runtime::NoStoreEntry { guest.store() };
            count = std::invoke(std::forward<Take>(take), std::span<std::byte const> { guest.directBytes() });
        }
        guest.advance(count);
        return count;
    }

    /// @return The trap a read() ended in, if one did.
    [[nodiscard]] std::optional<canonical::Trap> const& failure() const noexcept { return _failure; }

  private:
    /// Records @p trap as the read's failure.
    /// @return It, as the read's error.
    [[nodiscard]] std::unexpected<canonical::Trap> fail(canonical::Trap trap)
    {
        _failure = trap;
        return std::unexpected { std::move(trap) };
    }

    StoreState* _state;
    runtime::IReadableBuffer* _buffer;
    std::optional<canonical::Trap> _failure {};
};

/// The host's producer of a stream it gives a guest to read (Wasmtime 51's StreamProducer).
template <typename T>
class IStreamProducer
{
  public:
    virtual ~IStreamProducer() = default;

    /// Serves a guest's read: writes what it can into @p destination, at most its remaining(), and answers.
    /// A remaining() of 0 is a readiness probe: Completed when elements are ready, else Pending. Completed
    /// and Dropped report what was written; Dropped ends the stream. Pending keeps @p waker, whose wake()
    /// asks again; under Finish::Yes the guest's read ends Cancelled at once with what was written, and a
    /// later wake asks nothing for it. Cancelled answers Finish::Yes only.
    /// @return The answer; or the producer's failure, which the guest's copy traps on and the call reports.
    [[nodiscard]] virtual std::expected<Progress, isoline::runtime::HostFailure> produce(
        HostComponentContext& context,
        Destination<T>& destination,
        Finish finish,
        Waker const& waker) noexcept = 0;

  protected:
    IStreamProducer() = default;
    IStreamProducer(IStreamProducer const&) = default;
    IStreamProducer& operator=(IStreamProducer const&) = default;
    IStreamProducer(IStreamProducer&&) = default;
    IStreamProducer& operator=(IStreamProducer&&) = default;
};

/// The host's consumer of a stream a guest writes (Wasmtime 51's StreamConsumer).
template <typename T>
class IStreamConsumer
{
  public:
    virtual ~IStreamConsumer() = default;

    /// Serves a guest's write: reads what it can out of @p source and answers, as IStreamProducer::produce().
    [[nodiscard]] virtual std::expected<Progress, isoline::runtime::HostFailure> consume(
        HostComponentContext& context, Source<T>& source, Finish finish, Waker const& waker) noexcept = 0;

  protected:
    IStreamConsumer() = default;
    IStreamConsumer(IStreamConsumer const&) = default;
    IStreamConsumer& operator=(IStreamConsumer const&) = default;
    IStreamConsumer(IStreamConsumer&&) = default;
    IStreamConsumer& operator=(IStreamConsumer&&) = default;
};

/// A future producer's answer: not yet.
struct FuturePending
{
};

/// A future producer's answer to Finish::Yes: no value.
struct FutureCancelled
{
};

/// The host's producer of a future it gives a guest to read (Wasmtime 51's FutureProducer).
template <typename T>
class IFutureProducer
{
  public:
    virtual ~IFutureProducer() = default;

    /// Serves the guest's read: the value, FuturePending (keeping @p waker), or under Finish::Yes
    /// FutureCancelled.
    [[nodiscard]] virtual std::expected<std::variant<FuturePending, T, FutureCancelled>,
                                        isoline::runtime::HostFailure>
    produce(HostComponentContext& context, Finish finish, Waker const& waker) noexcept = 0;

  protected:
    IFutureProducer() = default;
    IFutureProducer(IFutureProducer const&) = default;
    IFutureProducer& operator=(IFutureProducer const&) = default;
    IFutureProducer(IFutureProducer&&) = default;
    IFutureProducer& operator=(IFutureProducer&&) = default;
};

/// The host's consumer of a future a guest writes (Wasmtime 51's FutureConsumer).
template <typename T>
class IFutureConsumer
{
  public:
    virtual ~IFutureConsumer() = default;

    /// Takes the value the guest wrote.
    [[nodiscard]] virtual std::expected<void, isoline::runtime::HostFailure> consume(
        HostComponentContext& context, T value) noexcept = 0;

  protected:
    IFutureConsumer() = default;
    IFutureConsumer(IFutureConsumer const&) = default;
    IFutureConsumer& operator=(IFutureConsumer const&) = default;
    IFutureConsumer(IFutureConsumer&&) = default;
    IFutureConsumer& operator=(IFutureConsumer&&) = default;
};

/// A readable end the host holds, as one handle claims it: the end, and the hold the end carries
/// for it (0 for none: the store holds the end, no handle does).
struct HostEndClaim
{
    canonical::EndValue end {}; ///< The end.
    uint64_t hold = 0;          ///< The claim's hold; never 0 for a handle's.
};

/// What the host-end templates need of a ComponentStore: its state, and the untyped half of create, adopt,
/// pipe, close and the handles' destruction. Not for embedders.
class HostEndAccess
{
  public:
    /// @return @p store's state; null when it is gone.
    [[nodiscard]] static StoreState* stateOf(ComponentStore& store) noexcept { return store._state.get(); }

    /// Makes a stream or a future the host holds the readable end of, its writable end in the host's place,
    /// served by @p endpoint.
    /// @param store The store.
    /// @param readable WaitableKind::ReadableStream or ReadableFuture.
    /// @param endpoint The producer's adapter.
    /// @return The readable end's claim; or StoreDeleted, LockedDown, or ResourceExhausted past
    ///         maxHostOwns or the live-bytes budget, nothing made.
    /// @throws std::bad_alloc When the heap has no room for the host's side, nothing made.
    [[nodiscard]] static std::expected<HostEndClaim, ComponentCallError> create(
        ComponentStore& store,
        runtime::WaitableKind readable,
        std::shared_ptr<runtime::IHostEndpoint> endpoint);

    /// Claims the readable end @p end the store holds for no handle: one a host function was passed.
    /// @return Its claim; or StoreDeleted, LockedDown, or ArgumentMismatch when the store does not hold
    ///         @p end idle, of @p readable kind, for no handle.
    [[nodiscard]] static std::expected<HostEndClaim, ComponentCallError> adopt(
        ComponentStore& store, canonical::EndValue end, runtime::WaitableKind readable);

    /// Puts the host in the place of the readable end @p claim holds: @p endpoint consumes what the guest
    /// writes from then on, and the host holds the end no more.
    /// @return Nothing; or StoreDeleted, LockedDown, ArgumentMismatch when @p claim holds no idle readable
    ///         end of @p readable kind whose writer is a guest of @p endpoint's elements (a host's own stream
    ///         is refused: no host serves another), ResourceExhausted when the budget has no room for its
    ///         record.
    [[nodiscard]] static std::expected<void, ComponentCallError> pipe(
        ComponentStore& store,
        HostEndClaim const& claim,
        runtime::WaitableKind readable,
        std::shared_ptr<runtime::IHostEndpoint> endpoint);

    /// Drops the readable end @p claim holds: its writer is told the stream or future dropped.
    /// @return Nothing; or StoreDeleted, LockedDown, ArgumentMismatch when @p claim holds no idle end.
    [[nodiscard]] static std::expected<void, ComponentCallError> close(ComponentStore& store,
                                                                       HostEndClaim const& claim,
                                                                       runtime::WaitableKind readable);

    /// A handle's destruction: drops the end @p claim still holds, as close() but quietly; nothing when the
    /// store is locked down (it ends what is left) or the claim holds nothing any more.
    static void abandon(StoreState& state, HostEndClaim const& claim) noexcept;

    /// Hands the end @p claim holds on to a value being built for a guest: the store holds it for no handle
    /// until a guest takes it, or it ends.
    /// @return The end.
    static canonical::EndValue handOver(StoreState& state, HostEndClaim const& claim) noexcept;

    /// handOver() of @p handle's claim, for the typed rows, which write a handle they see as const.
    /// @param handle A handle (checked: not empty).
    /// @return Its end.
    template <typename Handle>
    [[nodiscard]] static canonical::EndValue handOverOf(Handle const& handle) noexcept
    {
        Require(!handle.isEmpty());
        if (handle._alive.expired())
            return handle._claim.end;
        return handOver(*handle._state, handle._claim);
    }

    /// The answer a producer's or a consumer's serve() gives the runtime: @p answer, unless a write or read
    /// trapped (@p failure), it failed, or it answered Cancelled to Finish::No or Completed to a copy that
    /// moved nothing, over all its asks, when asked for something (ResultMismatch both, as Wasmtime 51): then
    /// the failure is recorded for the call to report (StoreState::pendingFailure).
    /// @param buffer The guest's buffer it served; its progress() counts the whole copy, every ask of it.
    [[nodiscard]] static std::expected<Progress, isoline::runtime::HostFailure> settle(
        StoreState& state,
        std::expected<Progress, isoline::runtime::HostFailure> answer,
        std::optional<canonical::Trap> const& failure,
        Finish finish,
        runtime::IElementBuffer const& buffer) noexcept;
};

namespace detail
{
    /// An IStreamProducer as the runtime's endpoint.
    template <typename T>
    class StreamProducerEndpoint final: public runtime::IHostEndpoint
    {
      public:
        StreamProducerEndpoint(StoreState& state, std::shared_ptr<IStreamProducer<T>> producer) noexcept:
            _state { &state }, _producer { std::move(producer) }
        {
        }

        [[nodiscard]] std::expected<Progress, isoline::runtime::HostFailure> serve(
            runtime::IElementBuffer& buffer,
            Finish finish,
            runtime::CompletionHandle const& record) noexcept override
        {
            auto* const writable = dynamic_cast<runtime::IWritableBuffer*>(&buffer);
            Require(writable != nullptr);
            auto destination = Destination<T> { *_state, *writable };
            auto context = HostComponentContext { *_state->owner };
            auto answer = _producer->produce(context, destination, finish, Waker { record });
            return HostEndAccess::settle(*_state, std::move(answer), destination.failure(), finish, buffer);
        }

        [[nodiscard]] bool accepts(types::TypeArena const& arena,
                                   std::optional<types::TypeId> element) const noexcept override
        {
            return typed::detail::payloadMatches<T>(typed::StructuralMatch { arena }, element);
        }

      private:
        StoreState* _state;
        std::shared_ptr<IStreamProducer<T>> _producer;
    };

    /// An IStreamConsumer as the runtime's endpoint.
    template <typename T>
    class StreamConsumerEndpoint final: public runtime::IHostEndpoint
    {
      public:
        StreamConsumerEndpoint(StoreState& state, std::shared_ptr<IStreamConsumer<T>> consumer) noexcept:
            _state { &state }, _consumer { std::move(consumer) }
        {
        }

        [[nodiscard]] std::expected<Progress, isoline::runtime::HostFailure> serve(
            runtime::IElementBuffer& buffer,
            Finish finish,
            runtime::CompletionHandle const& record) noexcept override
        {
            auto* const readable = dynamic_cast<runtime::IReadableBuffer*>(&buffer);
            Require(readable != nullptr);
            auto source = Source<T> { *_state, *readable };
            auto context = HostComponentContext { *_state->owner };
            auto answer = _consumer->consume(context, source, finish, Waker { record });
            return HostEndAccess::settle(*_state, std::move(answer), source.failure(), finish, buffer);
        }

        [[nodiscard]] bool accepts(types::TypeArena const& arena,
                                   std::optional<types::TypeId> element) const noexcept override
        {
            return typed::detail::payloadMatches<T>(typed::StructuralMatch { arena }, element);
        }

      private:
        StoreState* _state;
        std::shared_ptr<IStreamConsumer<T>> _consumer;
    };

    /// An IFutureProducer as the runtime's endpoint.
    template <typename T>
    class FutureProducerEndpoint final: public runtime::IHostEndpoint
    {
      public:
        FutureProducerEndpoint(StoreState& state, std::shared_ptr<IFutureProducer<T>> producer) noexcept:
            _state { &state }, _producer { std::move(producer) }
        {
        }

        [[nodiscard]] std::expected<Progress, isoline::runtime::HostFailure> serve(
            runtime::IElementBuffer& buffer,
            Finish finish,
            runtime::CompletionHandle const& record) noexcept override
        {
            auto* const writable = dynamic_cast<runtime::IWritableBuffer*>(&buffer);
            Require(writable != nullptr);
            auto destination = Destination<T> { *_state, *writable };
            auto context = HostComponentContext { *_state->owner };
            auto produced = _producer->produce(context, finish, Waker { record });
            auto answer = produced.transform([&](std::variant<FuturePending, T, FutureCancelled>& value) {
                if (std::holds_alternative<FuturePending>(value))
                    return Progress::Pending;
                if (std::holds_alternative<FutureCancelled>(value))
                    return Progress::Cancelled;
                // A failed write is recorded in the destination; the value's owns are the host's still.
                std::ignore = destination.write(std::span { &std::get<T>(value), 1 });
                return Progress::Completed;
            });
            return HostEndAccess::settle(*_state, std::move(answer), destination.failure(), finish, buffer);
        }

        [[nodiscard]] bool accepts(types::TypeArena const& arena,
                                   std::optional<types::TypeId> element) const noexcept override
        {
            return typed::detail::payloadMatches<T>(typed::StructuralMatch { arena }, element);
        }

      private:
        StoreState* _state;
        std::shared_ptr<IFutureProducer<T>> _producer;
    };

    /// An IFutureConsumer as the runtime's endpoint.
    template <typename T>
    class FutureConsumerEndpoint final: public runtime::IHostEndpoint
    {
      public:
        FutureConsumerEndpoint(StoreState& state, std::shared_ptr<IFutureConsumer<T>> consumer) noexcept:
            _state { &state }, _consumer { std::move(consumer) }
        {
        }

        [[nodiscard]] std::expected<Progress, isoline::runtime::HostFailure> serve(
            runtime::IElementBuffer& buffer,
            Finish finish,
            runtime::CompletionHandle const&) noexcept override
        {
            // A consumer never answers Pending, so it is asked to finish only first: the guest cancelled a
            // write its pipe found waiting before the serve the pipe posted ran. It takes nothing.
            if (finish == Finish::Yes)
                return Progress::Cancelled;
            auto* const readable = dynamic_cast<runtime::IReadableBuffer*>(&buffer);
            Require(readable != nullptr);
            auto source = Source<T> { *_state, *readable };
            auto context = HostComponentContext { *_state->owner };
            auto answer = std::expected<Progress, isoline::runtime::HostFailure> { Progress::Completed };
            if (auto values = source.read(1); values && !values->empty())
                answer = _consumer->consume(context, std::move(values->front())).transform([] {
                    return Progress::Completed;
                });
            return HostEndAccess::settle(*_state, std::move(answer), source.failure(), finish, buffer);
        }

        [[nodiscard]] bool accepts(types::TypeArena const& arena,
                                   std::optional<types::TypeId> element) const noexcept override
        {
            return typed::detail::payloadMatches<T>(typed::StructuralMatch { arena }, element);
        }

      private:
        StoreState* _state;
        std::shared_ptr<IFutureConsumer<T>> _consumer;
    };

    /// HostStream's and HostFuture's shared half: a move-only handle on a readable end the host holds, which
    /// drops the end when it is destroyed still holding it (RAII, as PendingCall). It refers to its store
    /// without keeping it alive: once the store is gone it does nothing, the store having ended the end.
    template <runtime::WaitableKind Readable>
    class HostEnd
    {
      public:
        HostEnd(HostEnd const&) = delete;
        HostEnd& operator=(HostEnd const&) = delete;

        /// Takes @p other's claim; @p other is left empty.
        HostEnd(HostEnd&& other) noexcept:
            _alive { std::move(other._alive) },
            _state { other._state },
            _claim { std::exchange(other._claim, {}) }
        {
        }

        /// Drops the end this handle holds, then takes @p other's claim; @p other is left empty.
        HostEnd& operator=(HostEnd&& other) noexcept
        {
            if (this != &other)
            {
                abandon();
                _alive = std::move(other._alive);
                _state = other._state;
                _claim = std::exchange(other._claim, {});
            }
            return *this;
        }

        /// Drops the end this handle still holds: its writer is told it dropped.
        ~HostEnd() { abandon(); }

        /// Drops the end now: its writer is told it dropped; the handle is empty after it either way.
        /// @return Nothing; or StoreDeleted, LockedDown, or ArgumentMismatch when it holds no idle end
        ///         (empty, or the end was handed on).
        [[nodiscard]] std::expected<void, ComponentCallError> close()
        {
            auto const claim = std::exchange(_claim, {});
            if (claim.hold == 0 || _alive.expired())
                return std::unexpected { claim.hold == 0 ? notHeldEnd("an empty handle")
                                                         : callError(ComponentCallFailure::StoreDeleted) };
            return HostEndAccess::close(*_state->owner, claim, Readable);
        }

        /// Hands the end on to a value being built for a guest (canonical::ValueBuilder::endValue()): the
        /// store holds it until a guest takes it, or it ends. The handle is empty after it.
        /// @return The end (checked: not empty).
        [[nodiscard]] canonical::EndValue handOver() noexcept
        {
            auto const end = HostEndAccess::handOverOf(*this);
            _claim = {};
            return end;
        }

        /// @return The end it names (checked: not empty).
        [[nodiscard]] canonical::EndValue end() const noexcept
        {
            Require(!isEmpty());
            return _claim.end;
        }

        /// Whether it names no end: moved from, closed, piped or handed on.
        [[nodiscard]] bool isEmpty() const noexcept { return _claim.hold == 0; }

      protected:
        /// A handle on the end @p claim holds in @p state's store.
        HostEnd(StoreState& state, HostEndClaim claim) noexcept:
            _alive { state.alive }, _state { &state }, _claim { claim }
        {
        }

        /// HostEndAccess::create() of @p Endpoint over @p party.
        template <typename Handle, typename Endpoint, typename Party>
        [[nodiscard]] static std::expected<Handle, ComponentCallError> make(ComponentStore& store,
                                                                            std::shared_ptr<Party> party)
        {
            Require(party != nullptr);
            auto* const state = HostEndAccess::stateOf(store);
            if (state == nullptr)
                return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
            return HostEndAccess::create(
                       store, Readable, std::make_shared<Endpoint>(*state, std::move(party)))
                .transform([state](HostEndClaim claim) { return Handle { *state, claim }; });
        }

        /// HostEndAccess::adopt() of @p end.
        template <typename Handle>
        [[nodiscard]] static std::expected<Handle, ComponentCallError> claim(ComponentStore& store,
                                                                             canonical::EndValue end)
        {
            auto* const state = HostEndAccess::stateOf(store);
            if (state == nullptr)
                return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
            return HostEndAccess::adopt(store, end, Readable).transform([state](HostEndClaim claim) {
                return Handle { *state, claim };
            });
        }

        /// HostEndAccess::pipe() of @p Endpoint over @p party, emptying @p readable when it succeeds.
        template <typename Endpoint, typename Party>
        [[nodiscard]] static std::expected<void, ComponentCallError> attach(HostEnd& readable,
                                                                            std::shared_ptr<Party> party)
        {
            Require(party != nullptr);
            if (readable.isEmpty())
                return std::unexpected { notHeldEnd("an empty handle") };
            if (readable._alive.expired())
                return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
            auto& state = *readable._state;
            auto piped = HostEndAccess::pipe(
                *state.owner, readable._claim, Readable, std::make_shared<Endpoint>(state, std::move(party)));
            if (piped)
                readable._claim = {};
            return piped;
        }

      private:
        friend class api::HostEndAccess;

        /// Drops the end the handle still holds (HostEndAccess::abandon()), leaving it empty.
        void abandon() noexcept
        {
            auto const claim = std::exchange(_claim, {});
            if (claim.hold != 0 && !_alive.expired())
                HostEndAccess::abandon(*_state, claim);
        }

        std::weak_ptr<void const> _alive; ///< The store's alive-token; expired once the store is gone.
        StoreState* _state;               ///< The store's state, read only while _alive holds.
        HostEndClaim _claim;              ///< What it holds; hold 0 when empty.
    };
} // namespace detail

/// A `stream<T>`'s readable end the host holds: one it made with a producer, to hand a guest, or one a guest
/// passed it, to pipe into a consumer. A move-only handle: the end stays the host's until it is handed to a
/// guest, piped or closed, or the handle or the store ends, which drops it; it counts against
/// ComponentLimits::maxHostOwns. Used, moved and destroyed on the store's thread only (its destruction drops
/// the end in the store), unlike the Waker its producer or consumer keeps.
template <typename T>
    requires detail::IsHostElement<T>
class HostStream: public detail::HostEnd<runtime::WaitableKind::ReadableStream>
{
    using Base = detail::HostEnd<runtime::WaitableKind::ReadableStream>;

  public:
    /// A stream @p producer writes, the host holding its readable end.
    /// @return It; or as HostEndAccess::create().
    [[nodiscard]] static std::expected<HostStream, ComponentCallError> create(
        ComponentStore& store, std::shared_ptr<IStreamProducer<T>> producer)
    {
        return Base::make<HostStream, detail::StreamProducerEndpoint<T>>(store, std::move(producer));
    }

    /// Claims the stream end @p end a host function was passed (canonical::ValueView::endValue()). One it
    /// neither claims nor returns is dropped when it returns, its writer told. An end among the results of
    /// ComponentInstance::call() or PendingCall::takeResults() is claimed alike: the store holds it for no
    /// handle until then, counted against ComponentLimits::maxHostOwns (past which that call failed and the
    /// store locked down), and to the store's end when nothing claims it.
    /// @return It; or as HostEndAccess::adopt().
    [[nodiscard]] static std::expected<HostStream, ComponentCallError> adopt(ComponentStore& store,
                                                                             canonical::EndValue end)
    {
        return Base::claim<HostStream>(store, end);
    }

    /// Has @p consumer read what the guest writes into @p readable, which is empty after it unless it fails.
    /// The elements match @p consumer's by structure: an own is read by its kind, not its resource type,
    /// which is the guest's stream's.
    /// @return Nothing; or as HostEndAccess::pipe().
    [[nodiscard]] static std::expected<void, ComponentCallError> pipe(
        HostStream& readable, std::shared_ptr<IStreamConsumer<T>> consumer)
    {
        return Base::attach<detail::StreamConsumerEndpoint<T>>(readable, std::move(consumer));
    }

  private:
    friend Base;
    using Base::Base;
};

/// A `future<T>`'s readable end the host holds, as HostStream: on the store's thread only.
template <typename T>
    requires detail::IsHostElement<T>
class HostFuture: public detail::HostEnd<runtime::WaitableKind::ReadableFuture>
{
    using Base = detail::HostEnd<runtime::WaitableKind::ReadableFuture>;

  public:
    /// A future @p producer resolves, the host holding its readable end.
    /// @return It; or as HostEndAccess::create().
    [[nodiscard]] static std::expected<HostFuture, ComponentCallError> create(
        ComponentStore& store, std::shared_ptr<IFutureProducer<T>> producer)
    {
        return Base::make<HostFuture, detail::FutureProducerEndpoint<T>>(store, std::move(producer));
    }

    /// Claims the future end @p end a host function was passed, as HostStream::adopt().
    [[nodiscard]] static std::expected<HostFuture, ComponentCallError> adopt(ComponentStore& store,
                                                                             canonical::EndValue end)
    {
        return Base::claim<HostFuture>(store, end);
    }

    /// Has @p consumer take the value the guest writes into @p readable, as HostStream::pipe().
    [[nodiscard]] static std::expected<void, ComponentCallError> pipe(
        HostFuture& readable, std::shared_ptr<IFutureConsumer<T>> consumer)
    {
        return Base::attach<detail::FutureConsumerEndpoint<T>>(readable, std::move(consumer));
    }

  private:
    friend Base;
    using Base::Base;
};

} // namespace isoline::component::api

namespace isoline::component::api::typed
{

namespace detail
{
    /// The typed rows of HostStream and HostFuture, for a host function's result: writing hands the handle's
    /// end on (HostEndAccess::handOverOf()). There is no read: a handle is bound to its store, which a row's
    /// read does not see, so a host function takes an end by the Values route and adopt().
    template <typename Handle, typename T, types::ValueKind Kind>
    struct HostEndRow
    {
        static constexpr bool HoldsOwn = false;

        template <typename Context>
        [[nodiscard]] static std::expected<TypeId, LinkerError> type(Context& context)
        {
            // A stream or a future of no payload has no child (types::TypeArena::intern()).
            if constexpr (std::is_same_v<T, Unit>)
                return context.intern(types::DefinedType { .kind = Kind });
            else
                return compoundType<T>(context, Kind);
        }

        static void write(canonical::ValueBuilder& builder, Handle const& value)
        {
            builder.endValue(HostEndAccess::handOverOf(value));
        }

        template <typename Match>
        [[nodiscard]] static bool matches(Match const& arena, TypeId type)
        {
            if constexpr (std::is_same_v<T, Unit>)
                return arena[type].kind == Kind && arena[type].children.empty();
            else
                return compoundMatches<T>(arena, type, Kind);
        }
    };
} // namespace detail

// clang-format off
template <typename T> struct TypeOf<HostStream<T>>: detail::HostEndRow<HostStream<T>, T, types::ValueKind::Stream> {};
template <typename T> struct TypeOf<HostFuture<T>>: detail::HostEndRow<HostFuture<T>, T, types::ValueKind::Future> {};
// clang-format on

namespace detail
{
    template <typename Handle, typename T, types::ValueKind Kind>
    struct PassedEndRow;
} // namespace detail

/// A `stream<T>`'s or a `future<T>`'s readable end passed to a host function, not claimed yet (P14a Task 9):
/// what a generated binding's parameter of that type is. The host claims it in the call
/// (HostStream<T>::adopt() or HostFuture<T>::adopt() with value()); one it leaves is dropped when the call
/// returns, its writer told.
template <typename T, types::ValueKind Kind>
class PassedEnd
{
  public:
    /// The end.
    [[nodiscard]] canonical::EndValue const& value() const noexcept { return _value; }

  private:
    template <typename, typename, types::ValueKind>
    friend struct detail::PassedEndRow;

    explicit PassedEnd(canonical::EndValue value) noexcept: _value { value } {}

    canonical::EndValue _value;
};

/// A passed `stream<T>` end.
template <typename T>
using PassedStream = PassedEnd<T, types::ValueKind::Stream>;

/// A passed `future<T>` end.
template <typename T>
using PassedFuture = PassedEnd<T, types::ValueKind::Future>;

namespace detail
{
    /// The typed row of a PassedEnd: read only, as the end is the guest's until the host claims it.
    template <typename Handle, typename T, types::ValueKind Kind>
    struct PassedEndRow: HostEndRow<HostStream<Unit>, T, Kind>
    {
        static void write(canonical::ValueBuilder& builder, Handle const& value)
        {
            builder.endValue(value.value());
        }

        [[nodiscard]] static std::optional<Handle> read(canonical::ValueView view)
        {
            if (view.kind() != Kind)
                return std::nullopt;
            return Handle { view.endValue() };
        }
    };
} // namespace detail

template <typename T, types::ValueKind Kind>
struct TypeOf<PassedEnd<T, Kind>>: detail::PassedEndRow<PassedEnd<T, Kind>, T, Kind>
{
};

} // namespace isoline::component::api::typed
