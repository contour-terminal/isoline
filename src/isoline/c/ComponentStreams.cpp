// SPDX-License-Identifier: Apache-2.0
//
// async.h: byte streams between C hosts and components, over the pull model (P12 D11). A C producer serves a
// guest's reads through a Destination it writes into, a C consumer a guest's writes through a Source it reads
// out of, both on the store's thread and only inside their callbacks; one that answers PENDING keeps a Waker,
// which any thread wakes. A stream the host gives a guest is HostStream::create() handed over to a value
// being built; one a guest gives the host is HostStream::adopt() piped into the consumer.
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/c/detail/Boundary.hpp>
#include <isoline/c/detail/Callback.hpp>
#include <isoline/c/detail/ComponentStoreContext.hpp>
#include <isoline/c/detail/ComponentValues.hpp>
#include <isoline/c/detail/Error.hpp>
#include <isoline/c/isoline.h>
#include <isoline/component/api/HostStreams.hpp>
#include <isoline/meta/EnumRows.hpp>

namespace componentApi = isoline::component::api;
namespace detail = isoline::c::detail;

namespace isoline::c::detail
{
namespace
{

    /// What a producer or consumer answers, and its C constant.
    struct StreamProgressRow
    {
        componentApi::Progress progress;     ///< The answer; equal to the row's index.
        isoline_stream_progress_t cProgress; ///< Its C constant.
    };

    /// Every Progress, in enumerator order.
    constexpr auto StreamProgressRows = std::to_array<StreamProgressRow>({
        { componentApi::Progress::Pending, ISOLINE_STREAM_PENDING },
        { componentApi::Progress::Completed, ISOLINE_STREAM_COMPLETED },
        { componentApi::Progress::Dropped, ISOLINE_STREAM_DROPPED },
        { componentApi::Progress::Cancelled, ISOLINE_STREAM_CANCELLED },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<componentApi::Progress::Cancelled>(
                      StreamProgressRows, &StreamProgressRow::progress),
                  "StreamProgressRows: one row per Progress, at its enumerator's index");

    /// Whether a copy is asked to finish, and its C constant.
    struct StreamFinishRow
    {
        componentApi::Finish finish;     ///< The ask; equal to the row's index.
        isoline_stream_finish_t cFinish; ///< Its C constant.
    };

    /// Every Finish, in enumerator order.
    constexpr auto StreamFinishRows = std::to_array<StreamFinishRow>({
        { componentApi::Finish::No, ISOLINE_STREAM_GO_ON },
        { componentApi::Finish::Yes, ISOLINE_STREAM_FINISH },
    });
    static_assert(isoline::meta::rowsAtEnumeratorIndex<componentApi::Finish::Yes>(StreamFinishRows,
                                                                                  &StreamFinishRow::finish),
                  "StreamFinishRows: one row per Finish, at its enumerator's index");

} // namespace
} // namespace isoline::c::detail

/// A guest's pending read, lent to a producer's callback.
struct isoline_stream_destination_t
{
    componentApi::Destination<uint8_t>* destination; ///< The read; valid for the callback.
};

/// A guest's pending write, lent to a consumer's callback.
struct isoline_stream_source_t
{
    componentApi::Source<uint8_t>* source; ///< The write; valid for the callback.
};

/// A producer's or consumer's waker: lent to its callback, or a copy the host owns.
struct isoline_stream_waker_t
{
    componentApi::Waker waker; ///< The waker.
};

namespace
{

/// An INVALID_ARGUMENT error saying @p message.
auto invalid(std::string_view message) noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_INVALID_ARGUMENT, 0, message);
}

/// The immortal out-of-memory error.
auto outOfMemory() noexcept -> isoline_error_t*
{
    return detail::hostMemoryExhaustedError();
}

/// A STORE_DELETED error.
auto storeDeleted() noexcept -> isoline_error_t*
{
    return detail::newError(ISOLINE_ERROR_STORE_DELETED, 0, "the component store is deleted");
}

/// The host failure a stream callback ends a guest's copy with: @p error parked in @p host's store, whose
/// message the call's HOST_FAILURE trap then carries.
auto failureOf(componentApi::HostComponentContext& host, isoline_error_t* error) noexcept
    -> isoline::runtime::HostFailure
{
    auto owned = detail::ErrorPtr { error };
    auto code = uint32_t { 0 };
    if (auto* const context = detail::ComponentStoreContext::of(host.store()); context != nullptr && owned)
        code = detail::boundary([&] { return context->parkHostError(std::move(owned)); },
                                [] { return uint32_t { 0 }; });
    return isoline::runtime::HostFailure { .kind = isoline::runtime::HostFailureKind::Embedder,
                                           .code = code,
                                           .mismatch = std::nullopt };
}

/// What a stream callback answered: @p progress, unless it failed with @p error or answered no progress.
auto answerOf(componentApi::HostComponentContext& host,
              isoline_error_t* error,
              isoline_stream_progress_t progress)
    -> std::expected<componentApi::Progress, isoline::runtime::HostFailure>
{
    if (error != nullptr)
        return std::unexpected { failureOf(host, error) };
    if (progress >= detail::StreamProgressRows.size())
        return std::unexpected { failureOf(
            host, invalid("the stream callback answered no ISOLINE_STREAM_ progress constant")) };
    return detail::StreamProgressRows[progress].progress;
}

/// A byte stream's producer whose callback is C (isoline_stream_produce_callback_t).
class CallbackStreamProducer final: public componentApi::IStreamProducer<uint8_t>
{
  public:
    /// @param produce The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackStreamProducer(isoline_stream_produce_callback_t produce,
                           void* context,
                           detail::Finalizer finalizer) noexcept:
        _produce { produce, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc componentApi::IStreamProducer::produce
    [[nodiscard]] auto produce(componentApi::HostComponentContext& host,
                               componentApi::Destination<uint8_t>& destination,
                               componentApi::Finish finish,
                               componentApi::Waker const& waker) noexcept
        -> std::expected<componentApi::Progress, isoline::runtime::HostFailure> override
    {
        auto lent = isoline_stream_destination_t { .destination = &destination };
        auto const lentWaker = isoline_stream_waker_t { .waker = waker };
        auto progress = isoline_stream_progress_t { 0xFF };
        auto* const error = _produce(
            &lent, detail::StreamFinishRows[static_cast<std::size_t>(finish)].cFinish, &lentWaker, &progress);
        return answerOf(host, error, progress);
    }

  private:
    detail::Callback<isoline_error_t*,
                     isoline_stream_destination_t*,
                     isoline_stream_finish_t,
                     isoline_stream_waker_t const*,
                     isoline_stream_progress_t*>
        _produce;                 ///< The C callback.
    detail::Finalizer _finalizer; ///< Finalizes its context last.
};

/// A byte stream's consumer whose callback is C (isoline_stream_consume_callback_t).
class CallbackStreamConsumer final: public componentApi::IStreamConsumer<uint8_t>
{
  public:
    /// @param consume The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackStreamConsumer(isoline_stream_consume_callback_t consume,
                           void* context,
                           detail::Finalizer finalizer) noexcept:
        _consume { consume, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc componentApi::IStreamConsumer::consume
    [[nodiscard]] auto consume(componentApi::HostComponentContext& host,
                               componentApi::Source<uint8_t>& source,
                               componentApi::Finish finish,
                               componentApi::Waker const& waker) noexcept
        -> std::expected<componentApi::Progress, isoline::runtime::HostFailure> override
    {
        auto lent = isoline_stream_source_t { .source = &source };
        auto const lentWaker = isoline_stream_waker_t { .waker = waker };
        auto progress = isoline_stream_progress_t { 0xFF };
        auto* const error = _consume(
            &lent, detail::StreamFinishRows[static_cast<std::size_t>(finish)].cFinish, &lentWaker, &progress);
        return answerOf(host, error, progress);
    }

  private:
    detail::Callback<isoline_error_t*,
                     isoline_stream_source_t*,
                     isoline_stream_finish_t,
                     isoline_stream_waker_t const*,
                     isoline_stream_progress_t*>
        _consume;                 ///< The C callback.
    detail::Finalizer _finalizer; ///< Finalizes its context last.
};

/// A byte future's value.
using FutureBytes = std::vector<uint8_t>;

/// What a future producer answers: not yet, the value, or cancelled.
using FutureAnswer = std::variant<componentApi::FuturePending, FutureBytes, componentApi::FutureCancelled>;

/// A byte future's producer whose callback is C (isoline_future_produce_callback_t).
class CallbackFutureProducer final: public componentApi::IFutureProducer<FutureBytes>
{
  public:
    /// @param produce The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackFutureProducer(isoline_future_produce_callback_t produce,
                           void* context,
                           detail::Finalizer finalizer) noexcept:
        _produce { produce, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc componentApi::IFutureProducer::produce
    [[nodiscard]] auto produce(componentApi::HostComponentContext& host,
                               componentApi::Finish finish,
                               componentApi::Waker const& waker) noexcept
        -> std::expected<FutureAnswer, isoline::runtime::HostFailure> override
    {
        auto const lentWaker = isoline_stream_waker_t { .waker = waker };
        auto const* bytes = static_cast<uint8_t const*>(nullptr);
        auto length = std::size_t { 0 };
        auto progress = isoline_stream_progress_t { 0xFF };
        auto* const error = _produce(detail::StreamFinishRows[static_cast<std::size_t>(finish)].cFinish,
                                     &lentWaker,
                                     &bytes,
                                     &length,
                                     &progress);
        auto const answer = answerOf(host, error, progress);
        if (!answer)
            return std::unexpected { answer.error() };
        switch (*answer)
        {
            case componentApi::Progress::Pending: return FutureAnswer { componentApi::FuturePending {} };
            case componentApi::Progress::Cancelled: return FutureAnswer { componentApi::FutureCancelled {} };
            case componentApi::Progress::Completed:
            case componentApi::Progress::Dropped: break;
        }
        if (bytes == nullptr && length != 0)
            return std::unexpected { failureOf(host, invalid("the future's value is NULL")) };
        return detail::boundary(
            [&]() -> std::expected<FutureAnswer, isoline::runtime::HostFailure> {
                return FutureAnswer { FutureBytes(bytes, bytes + length) };
            },
            [&]() -> std::expected<FutureAnswer, isoline::runtime::HostFailure> {
                return std::unexpected { failureOf(host, nullptr) };
            });
    }

  private:
    detail::Callback<isoline_error_t*,
                     isoline_stream_finish_t,
                     isoline_stream_waker_t const*,
                     uint8_t const**,
                     std::size_t*,
                     isoline_stream_progress_t*>
        _produce;                 ///< The C callback.
    detail::Finalizer _finalizer; ///< Finalizes its context last.
};

/// A byte future's consumer whose callback is C (isoline_future_consume_callback_t).
class CallbackFutureConsumer final: public componentApi::IFutureConsumer<FutureBytes>
{
  public:
    /// @param consume The C callback; not null.
    /// @param context What it is called with.
    /// @param finalizer Finalizes @p context.
    CallbackFutureConsumer(isoline_future_consume_callback_t consume,
                           void* context,
                           detail::Finalizer finalizer) noexcept:
        _consume { consume, context }, _finalizer { std::move(finalizer) }
    {
    }

    /// @copydoc componentApi::IFutureConsumer::consume
    [[nodiscard]] auto consume(componentApi::HostComponentContext& host, FutureBytes value) noexcept
        -> std::expected<void, isoline::runtime::HostFailure> override
    {
        if (auto* const error = _consume(value.data(), value.size()))
            return std::unexpected { failureOf(host, error) };
        return {};
    }

  private:
    detail::Callback<isoline_error_t*, uint8_t const*, std::size_t> _consume; ///< The C callback.
    detail::Finalizer _finalizer;                                             ///< Finalizes its context last.
};

/// Whether @p store was never set, rather than outlived.
auto isUnset(std::weak_ptr<detail::ComponentStoreContext> const& store) noexcept -> bool
{
    auto const none = std::weak_ptr<detail::ComponentStoreContext> {};
    return !store.owner_before(none) && !none.owner_before(store);
}

/// The C end of @p error, an operation's on a host end of @p context's store.
auto streamError(detail::ComponentStoreContext& context, componentApi::ComponentCallError const& error)
    -> isoline_error_t*
{
    // A stream of other elements than the consumer's is the pipe's ArgumentMismatch.
    if (error.failure == componentApi::ComponentCallFailure::ArgumentMismatch)
        return detail::newError(ISOLINE_ERROR_VALUE_TYPE_MISMATCH, 0, error.message());
    return detail::endOfCall(context, error, nullptr);
}

/// Writes @p length of @p bytes into @p destination, a guest's read: in place where the host is
/// little-endian, as the guest's bytes are, else through write(). A template, so that a big-endian host never
/// instantiates the in-place branch, whose writeDirect() exists only for rows stored as the guest stores
/// them.
/// @return Null, or the error.
template <typename Destination>
isoline_error_t* writeGuestBytes(Destination& destination,
                                 uint8_t const* bytes,
                                 size_t length,
                                 uint32_t* outWritten) noexcept
{
    if constexpr (std::endian::native == std::endian::little)
    {
        // Into the guest's bytes in place: the guest's read buffer is the only copy.
        *outWritten = destination.writeDirect([&](std::span<std::byte> into) {
            auto const count = std::min(into.size(), length);
            std::memcpy(into.data(), bytes, count);
            return static_cast<uint32_t>(count);
        });
        return nullptr;
    }
    else
    {
        return detail::boundary(
            [&]() -> isoline_error_t* {
                auto written = destination.write(std::span { bytes, length });
                if (!written)
                    return invalid("the guest's read refused the bytes");
                *outWritten = *written;
                return nullptr;
            },
            outOfMemory);
    }
}

/// Reads at most @p capacity bytes of @p source, a guest's write, into @p bytes: in place where the host is
/// little-endian, else through read(); a template for the reason writeGuestBytes() is.
/// @return Null, or the error.
template <typename Source>
isoline_error_t* readGuestBytes(Source& source, uint8_t* bytes, size_t capacity, uint32_t* outRead) noexcept
{
    if constexpr (std::endian::native == std::endian::little)
    {
        // Out of the guest's bytes in place.
        *outRead = source.readDirect([&](std::span<std::byte const> from) {
            auto const count = std::min(from.size(), capacity);
            std::memcpy(bytes, from.data(), count);
            return static_cast<uint32_t>(count);
        });
        return nullptr;
    }
    else
    {
        return detail::boundary(
            [&]() -> isoline_error_t* {
                auto read = source.read(static_cast<uint32_t>(std::min<size_t>(capacity, UINT32_MAX)));
                if (!read)
                    return invalid("the guest's write refused the read");
                std::memcpy(bytes, read->data(), read->size());
                *outRead = static_cast<uint32_t>(read->size());
                return nullptr;
            },
            outOfMemory);
    }
}

} // namespace

uint32_t ISOLINE_CALL
isoline_stream_destination_remaining(isoline_stream_destination_t const* destination) noexcept
{
    return destination == nullptr ? 0 : destination->destination->remaining();
}

isoline_error_t* ISOLINE_CALL isoline_stream_destination_write(isoline_stream_destination_t* destination,
                                                               uint8_t const* bytes,
                                                               size_t length,
                                                               uint32_t* outWritten) noexcept
{
    if (destination == nullptr || outWritten == nullptr || (bytes == nullptr && length != 0))
        return invalid("isoline_stream_destination_write: an argument is NULL");
    *outWritten = 0;
    if (length == 0)
        return nullptr;
    return writeGuestBytes(*destination->destination, bytes, length, outWritten);
}

uint32_t ISOLINE_CALL isoline_stream_source_remaining(isoline_stream_source_t const* source) noexcept
{
    return source == nullptr ? 0 : source->source->remaining();
}

isoline_error_t* ISOLINE_CALL isoline_stream_source_read(isoline_stream_source_t* source,
                                                         uint8_t* bytes,
                                                         size_t capacity,
                                                         uint32_t* outRead) noexcept
{
    if (source == nullptr || outRead == nullptr || (bytes == nullptr && capacity != 0))
        return invalid("isoline_stream_source_read: an argument is NULL");
    *outRead = 0;
    if (capacity == 0)
        return nullptr;
    return readGuestBytes(*source->source, bytes, capacity, outRead);
}

isoline_stream_waker_t* ISOLINE_CALL isoline_stream_waker_copy(isoline_stream_waker_t const* waker) noexcept
{
    if (waker == nullptr)
        return nullptr;
    return detail::boundary([&] { return std::make_unique<isoline_stream_waker_t>(*waker).release(); },
                            [] { return static_cast<isoline_stream_waker_t*>(nullptr); });
}

void ISOLINE_CALL isoline_stream_waker_wake(isoline_stream_waker_t const* waker) noexcept
{
    if (waker != nullptr)
        waker->waker.wake();
}

void ISOLINE_CALL isoline_stream_waker_delete(isoline_stream_waker_t* waker) noexcept
{
    delete waker;
}

namespace
{

/// Builds the end of a host end @p Handle that @p party serves as the next value of @p builder.
template <typename Handle, typename Party>
auto buildHostEnd(isoline_component_value_builder_t& builder, std::shared_ptr<Party> party)
    -> isoline_error_t*
{
    auto const store = detail::lockContext(builder.store);
    if (!store)
        return isUnset(builder.store) ? invalid("the value builder builds values of no store")
                                      : storeDeleted();
    auto end = Handle::create(store->store(), std::move(party));
    if (!end)
        return streamError(*store, end.error());
    // Built first, handed over once the step took it: a refused step leaves the end the handle's, which drops
    // it.
    auto* const error = detail::buildStep(
        &builder, [&](isoline::component::canonical::ValueBuilder& values) { values.endValue(end->end()); });
    if (error == nullptr)
        std::ignore = end->handOver();
    return error;
}

/// Adopts the end @p value of @p values names, of @p kind, into a @p Handle and pipes it into @p party.
template <typename Handle, typename Party>
auto consumeHostEnd(isoline_component_values_t const& values,
                    isoline_component_value_t value,
                    isoline::component::types::ValueKind kind,
                    std::shared_ptr<Party> party) -> isoline_error_t*
{
    auto const view = detail::viewOf(&values, value);
    if (!view || view->kind() != kind)
        return invalid("the value is no end of that kind of the values");
    auto const store = detail::lockContext(values.store);
    if (!store)
        return isUnset(values.store) ? invalid("the values are of no store") : storeDeleted();
    auto end = Handle::adopt(store->store(), view->endValue());
    if (!end)
        return invalid(end.error().message());
    if (auto piped = Handle::pipe(*end, std::move(party)); !piped)
        return streamError(*store, piped.error());
    return nullptr;
}

} // namespace

isoline_error_t* ISOLINE_CALL
isoline_component_value_builder_stream(isoline_component_value_builder_t* builder,
                                       isoline_stream_produce_callback_t produce,
                                       void* context,
                                       void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the stream takes the producer.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (builder == nullptr || produce == nullptr)
                return invalid("isoline_component_value_builder_stream: an argument is NULL");
            return buildHostEnd<componentApi::HostStream<uint8_t>>(
                *builder, std::make_shared<CallbackStreamProducer>(produce, context, std::move(finalize)));
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_component_value_stream_consume(isoline_component_values_t const* values,
                                       isoline_component_value_t value,
                                       isoline_stream_consume_callback_t consume,
                                       void* context,
                                       void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the pipe takes the consumer.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (values == nullptr || consume == nullptr)
                return invalid("isoline_component_value_stream_consume: an argument is NULL");
            return consumeHostEnd<componentApi::HostStream<uint8_t>>(
                *values,
                value,
                isoline::component::types::ValueKind::Stream,
                std::make_shared<CallbackStreamConsumer>(consume, context, std::move(finalize)));
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_component_value_builder_future(isoline_component_value_builder_t* builder,
                                       isoline_future_produce_callback_t produce,
                                       void* context,
                                       void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the future takes the producer.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (builder == nullptr || produce == nullptr)
                return invalid("isoline_component_value_builder_future: an argument is NULL");
            return buildHostEnd<componentApi::HostFuture<FutureBytes>>(
                *builder, std::make_shared<CallbackFutureProducer>(produce, context, std::move(finalize)));
        },
        outOfMemory);
}

isoline_error_t* ISOLINE_CALL
isoline_component_value_future_consume(isoline_component_values_t const* values,
                                       isoline_component_value_t value,
                                       isoline_future_consume_callback_t consume,
                                       void* context,
                                       void(ISOLINE_CALL* finalizer)(void*)) noexcept
{
    // Finalizes the context unless the pipe takes the consumer.
    auto finalize = detail::Finalizer { finalizer, context };
    return detail::boundary(
        [&]() -> isoline_error_t* {
            if (values == nullptr || consume == nullptr)
                return invalid("isoline_component_value_future_consume: an argument is NULL");
            return consumeHostEnd<componentApi::HostFuture<FutureBytes>>(
                *values,
                value,
                isoline::component::types::ValueKind::Future,
                std::make_shared<CallbackFutureConsumer>(consume, context, std::move(finalize)));
        },
        outOfMemory);
}
