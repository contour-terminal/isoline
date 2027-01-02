// SPDX-License-Identifier: Apache-2.0
#include <isoline/wasi/compat/HostIo.hpp>

#include <core/Utils.hpp>
#include <core/async/Cancellation.hpp>
#include <core/async/ResumeOn.hpp>
#include <core/async/WhenAny.hpp>

#include <algorithm>
#include <limits>
#include <new>
#include <ranges>
#include <tuple>
#include <utility>

#include <isoline/wasi/HostFailures.hpp>
#include <isoline/wasi/StoreThread.hpp>

namespace isoline::wasi::compat
{

namespace
{
    using io::streams::StreamError;

    /// The failure of a call that broke a precondition wasi:io traps on.
    [[nodiscard]] isoline::api::HostFailure contractBroken() noexcept
    {
        return hostFailure(WasiHostFailure::IoContractBroken);
    }

    /// The failure of a call the host had no memory for.
    [[nodiscard]] isoline::api::HostFailure memoryExhausted() noexcept
    {
        return hostFailure(WasiHostFailure::HostMemoryExhausted);
    }

    /// The stream-error `closed`.
    [[nodiscard]] StreamError closed() noexcept
    {
        return StreamError { typed::Case<"closed", typed::Unit> {} };
    }

    /// The stream-error of a stream that met @p failure: last-operation-failed with an error resource the
    /// first time, closed after (@p report).
    [[nodiscard]] typed::HostResult<StreamError> failedOnce(typed::HostCall& call,
                                                            generated::ResourceTypes const& types,
                                                            StreamReport& report,
                                                            core::net::NetError const& failure) noexcept
    {
        if (std::exchange(report, StreamReport::Reported) == StreamReport::Reported)
            return closed();
        try
        {
            auto own = call.adopt<io::error::IError>(types.ioErrorError,
                                                     std::make_unique<HostError>(failure.toString()));
            if (!own)
                return std::unexpected { own.error() };
            return StreamError { typed::Case<"last-operation-failed", typed::Own<io::error::IError>> {
                .value = std::move(*own) } };
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { memoryExhausted() };
        }
    }

    /// failedOnce() as a stream result of @p T.
    template <typename T>
    [[nodiscard]] typed::HostResult<StreamResult<T>> failedResult(typed::HostCall& call,
                                                                  StreamShares const& shares,
                                                                  core::net::NetError const& failure) noexcept
    {
        return failedOnce(call, *shares.types, *shares.report, failure).transform([](StreamError error) {
            return StreamResult<T> { std::unexpect, std::move(error) };
        });
    }

    /// failedResult() after a wait: back on the loop's thread, which is the store's (Task 17 ruling), and
    /// only while the call stands (a store that let go of it requested its stop), in the store of @p context.
    template <typename T>
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<T>>> failedAfterWait(
        component::api::HostComponentContext context, StreamShares shares, core::net::NetError failure)
    {
        co_await core::async::ResumeOn { *shares.loop };
        // Awaited apart: GCC 14 cannot parse `(co_await …).stop_requested()` in a template.
        auto const stop = co_await core::async::thisCoroStopToken();
        if (stop.stop_requested())
            throw core::async::OperationCancelled {};
        auto resumed = typed::HostCall { context };
        co_return failedResult<T>(resumed, shares, failure);
    }

    /// @p bytes as a guest's list<u8>.
    [[nodiscard]] std::vector<uint8_t> guestBytesOf(std::vector<std::byte> const& bytes)
    {
        auto list = std::vector<uint8_t>(bytes.size());
        std::ranges::transform(
            bytes, list.begin(), [](std::byte byte) { return static_cast<uint8_t>(byte); });
        return list;
    }

    /// A guest's list<u8> as bytes.
    [[nodiscard]] std::vector<std::byte> bytesOf(std::vector<uint8_t> const& list)
    {
        auto bytes = std::vector<std::byte>(list.size());
        std::ranges::transform(
            list, bytes.begin(), [](uint8_t value) { return static_cast<std::byte>(value); });
        return bytes;
    }

    /// The most a guest's length asks for, clamped to @p limit.
    [[nodiscard]] std::size_t clamped(uint64_t length, std::size_t limit) noexcept
    {
        return static_cast<std::size_t>(std::min<uint64_t>(length, limit));
    }

    /// check-write's permit of @p output.
    [[nodiscard]] uint64_t permitOf(OrderedOutput const& output) noexcept
    {
        return output.pending() < output.capacity() ? output.capacity() - output.pending() : 0;
    }

    /// Queues at most MaxBlockingWrite bytes on @p output (IoContractBroken past them) once it has room, then
    /// waits until they are written: a blocking write-and-flush. So however many threads of a guest call it,
    /// one of them at most takes the queue past its capacity.
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> queueAndFlush(
        typed::HostCall call,
        std::shared_ptr<OrderedOutput> output,
        StreamShares shares,
        std::vector<std::byte> bytes)
    {
        using Result = StreamResult<typed::Unit>;
        if (bytes.size() > MaxBlockingWrite)
            co_return std::unexpected { contractBroken() };
        if (*shares.report == StreamReport::Reported)
            co_return Result { std::unexpect, closed() };
        if (auto const& failure = output->failure())
            co_return failedResult<typed::Unit>(call, shares, *failure);
        requireStoreOnLoopThread(*shares.loop);
        auto context = call.context();
        // Only the writer makes room, and it waits for nothing of the guest's.
        if (!output->hasRoom())
            co_await output->room();
        auto written = co_await output->written(output->enqueue(std::move(bytes)));
        if (!written)
            co_return co_await failedAfterWait<typed::Unit>(context, shares, written.error());
        co_return Result { typed::Unit {} };
    }

    /// What a non-blocking read of @p reader gives: at most @p maxBytes kept, closed at the end, the failure;
    /// none (an empty list) while the input is open and nothing is kept.
    [[nodiscard]] typed::HostResult<StreamResult<std::vector<uint8_t>>> readNow(typed::HostCall& call,
                                                                                StandardInputReader& reader,
                                                                                StreamShares const& shares,
                                                                                std::size_t maxBytes) noexcept
    {
        using Result = StreamResult<std::vector<uint8_t>>;
        try
        {
            if (*shares.report == StreamReport::Reported)
                return Result { std::unexpect, closed() };
            if (auto bytes = reader.take(maxBytes); !bytes.empty())
                return Result { guestBytesOf(bytes) };
            switch (reader.phase())
            {
                case InputPhase::Open: return Result { std::vector<uint8_t> {} };
                case InputPhase::Ended: return Result { std::unexpect, closed() };
                case InputPhase::Failed: break;
            }
            return failedResult<std::vector<uint8_t>>(call, shares, *reader.failure());
        }
        catch (std::bad_alloc const&)
        {
            return std::unexpected { memoryExhausted() };
        }
    }

    /// A blocking read of @p reader: readNow() once it is settled, after as many fills as that takes.
    [[nodiscard]] core::async::Task<typed::HostResult<StreamResult<std::vector<uint8_t>>>> readSettled(
        typed::HostCall call,
        std::shared_ptr<StandardInputReader> reader,
        StreamShares shares,
        std::size_t maxBytes)
    {
        if (reader->isSettled())
            co_return readNow(call, *reader, shares, maxBytes);
        requireStoreOnLoopThread(*shares.loop);
        auto context = call.context();
        while (!reader->isSettled())
            co_await reader->fill();
        co_await core::async::ResumeOn { *shares.loop };
        // Awaited apart: GCC 14 cannot parse `(co_await …).stop_requested()` in a template.
        auto const stop = co_await core::async::thisCoroStopToken();
        if (stop.stop_requested())
            throw core::async::OperationCancelled {};
        auto resumed = typed::HostCall { context };
        co_return readNow(resumed, *reader, shares, maxBytes);
    }

    /// A read's result as a skip's: the count of bytes read.
    [[nodiscard]] typed::HostResult<StreamResult<uint64_t>> skipped(
        typed::HostResult<StreamResult<std::vector<uint8_t>>> read) noexcept
    {
        return std::move(read).transform([](StreamResult<std::vector<uint8_t>> bytes) {
            return std::move(bytes).transform(
                [](std::vector<uint8_t> const& list) { return static_cast<uint64_t>(list.size()); });
        });
    }
} // namespace

bool TimerReadiness::isReady() const
{
    return clocks::markOf(_loop->clock().now()) >= _deadline;
}

core::async::Task<void> TimerReadiness::becomeReady()
{
    co_await clocks::waitUntil(_loop, _deadline);
}

bool OutputReadiness::isReady() const
{
    return _output->hasRoom();
}

core::async::Task<void> OutputReadiness::becomeReady()
{
    co_await _output->room();
}

bool InputReadiness::isReady() const
{
    return _reader->isSettled();
}

core::async::Task<void> InputReadiness::becomeReady()
{
    co_await _reader->fill();
}

typed::HostResult<std::string> HostError::toDebugString(typed::HostCall& /*call*/) noexcept
{
    try
    {
        return _message;
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

typed::HostResult<typed::Own<io::poll::IPollable>> adoptPollable(
    typed::HostCall& call,
    generated::ResourceTypes const& types,
    std::shared_ptr<IReadiness> readiness) noexcept
{
    try
    {
        return call.adopt<io::poll::IPollable>(types.ioPollPollable,
                                               std::make_unique<HostPollable>(std::move(readiness)));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

typed::HostResult<bool> HostPollable::ready(typed::HostCall& /*call*/) noexcept
{
    return _readiness->isReady();
}

core::async::Task<typed::HostResult<void>> HostPollable::block(typed::HostCall /*call*/)
{
    auto const readiness = _readiness;
    while (!readiness->isReady())
        co_await readiness->becomeReady();
    co_return typed::HostResult<void> {};
}

core::async::Task<typed::HostResult<std::vector<uint32_t>>> HostPoll::poll(
    typed::HostCall call, std::vector<typed::Borrow<io::poll::IPollable>> in)
{
    if (in.empty() || in.size() > std::numeric_limits<uint32_t>::max())
        co_return std::unexpected { contractBroken() };
    auto readiness = std::vector<std::shared_ptr<IReadiness>> {};
    readiness.reserve(in.size());
    for (auto const& pollable: in)
    {
        auto const* const object = dynamic_cast<HostPollable const*>(
            call.object<io::poll::IPollable>(_types->ioPollPollable, pollable));
        if (object == nullptr)
            co_return std::unexpected { typed::bindingFailure(typed::BindingFailureCode::NoObject) };
        readiness.push_back(object->readiness());
    }
    while (true)
    {
        auto ready = std::vector<uint32_t> {};
        for (auto const [index, each]: core::views::enumerate(readiness))
            if (each->isReady())
                ready.push_back(static_cast<uint32_t>(index));
        if (!ready.empty())
            co_return ready;
        auto waits = std::vector<core::async::Task<void>> {};
        waits.reserve(readiness.size());
        for (auto const& each: readiness)
            waits.push_back(each->becomeReady());
        std::ignore = co_await core::async::whenAny(std::move(waits));
    }
}

typed::HostResult<StreamResult<uint64_t>> HostOutputStream::checkWrite(typed::HostCall& call) noexcept
{
    if (*_shares.report == StreamReport::Reported)
        return StreamResult<uint64_t> { std::unexpect, closed() };
    if (auto const& failure = _output->failure())
        return failedResult<uint64_t>(call, _shares, *failure);
    return StreamResult<uint64_t> { permitOf(*_output) };
}

typed::HostResult<StreamResult<typed::Unit>> HostOutputStream::queue(typed::HostCall& call,
                                                                     std::vector<std::byte> bytes) noexcept
{
    if (*_shares.report == StreamReport::Reported)
        return StreamResult<typed::Unit> { std::unexpect, closed() };
    if (auto const& failure = _output->failure())
        return failedResult<typed::Unit>(call, _shares, *failure);
    if (bytes.size() > permitOf(*_output))
        return std::unexpected { contractBroken() };
    try
    {
        std::ignore = _output->enqueue(std::move(bytes));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
    return StreamResult<typed::Unit> { typed::Unit {} };
}

typed::HostResult<StreamResult<typed::Unit>> HostOutputStream::write(typed::HostCall& call,
                                                                     std::vector<uint8_t> contents) noexcept
{
    try
    {
        return queue(call, bytesOf(contents));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> HostOutputStream::blockingWriteAndFlush(
    typed::HostCall call, std::vector<uint8_t> contents)
{
    return queueAndFlush(call, _output, _shares, bytesOf(contents));
}

typed::HostResult<StreamResult<typed::Unit>> HostOutputStream::flush(typed::HostCall& call) noexcept
{
    // The writer drains whatever is queued without being asked: a flush requested is one under way.
    return queue(call, {});
}

core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> HostOutputStream::blockingFlush(
    typed::HostCall call)
{
    return queueAndFlush(call, _output, _shares, {});
}

typed::HostResult<typed::Own<io::poll::IPollable>> HostOutputStream::subscribe(typed::HostCall& call) noexcept
{
    try
    {
        return adoptPollable(call, *_shares.types, std::make_shared<OutputReadiness>(_output));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

typed::HostResult<StreamResult<typed::Unit>> HostOutputStream::writeZeroes(typed::HostCall& call,
                                                                           uint64_t len) noexcept
{
    if (len > permitOf(*_output) && !_output->failure() && *_shares.report == StreamReport::Unreported)
        return std::unexpected { contractBroken() };
    try
    {
        return queue(call, std::vector<std::byte>(clamped(len, _output->capacity())));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

core::async::Task<typed::HostResult<StreamResult<typed::Unit>>> HostOutputStream::blockingWriteZeroesAndFlush(
    typed::HostCall call, uint64_t len)
{
    // One zero past the most a blocking write takes is enough for queueAndFlush() to refuse it.
    return queueAndFlush(call, _output, _shares, std::vector<std::byte>(clamped(len, MaxBlockingWrite + 1)));
}

typed::HostResult<StreamResult<uint64_t>> HostOutputStream::splice(
    typed::HostCall& call, typed::Borrow<io::streams::IInputStream> src, uint64_t len) noexcept
{
    auto* const source = call.object<io::streams::IInputStream>(_shares.types->ioStreamsInputStream, src);
    if (source == nullptr)
        return std::unexpected { typed::bindingFailure(typed::BindingFailureCode::NoObject) };
    auto permit = checkWrite(call);
    if (!permit || !*permit)
        return permit;
    auto read = source->read(call, std::min<uint64_t>({ len, **permit, _shares.limits.maxReadChunk }));
    if (!read)
        return std::unexpected { read.error() };
    if (!*read)
        return StreamResult<uint64_t> { std::unexpect, std::move(read->error()) };
    auto const count = static_cast<uint64_t>((*read)->size());
    try
    {
        auto queued = queue(call, bytesOf(**read));
        if (!queued)
            return std::unexpected { queued.error() };
        if (!*queued)
            return StreamResult<uint64_t> { std::unexpect, std::move(queued->error()) };
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
    return StreamResult<uint64_t> { count };
}

core::async::Task<typed::HostResult<StreamResult<uint64_t>>> HostOutputStream::blockingSplice(
    typed::HostCall call, typed::Borrow<io::streams::IInputStream> src, uint64_t len)
{
    using Result = StreamResult<uint64_t>;
    if (call.object<io::streams::IInputStream>(_shares.types->ioStreamsInputStream, src) == nullptr)
        co_return std::unexpected { typed::bindingFailure(typed::BindingFailureCode::NoObject) };
    auto const output = _output;
    auto const shares = _shares;
    if (*shares.report == StreamReport::Reported)
        co_return Result { std::unexpect, closed() };
    if (auto const& failure = output->failure())
        co_return failedResult<uint64_t>(call, shares, *failure);
    // blocking-splice blocks until the output-stream is ready for writing, then reads no more than it
    // permits: a guest that splices standard input into a slow output never grows its backlog past
    // maxOutputBacklog.
    auto context = call.context();
    if (!output->hasRoom())
    {
        requireStoreOnLoopThread(*shares.loop);
        co_await output->room();
        co_await core::async::ResumeOn { *shares.loop };
        // Awaited apart: GCC 14 cannot parse `(co_await …).stop_requested()` in a coroutine body.
        auto const stop = co_await core::async::thisCoroStopToken();
        if (stop.stop_requested())
            throw core::async::OperationCancelled {};
    }
    auto resumed = typed::HostCall { context };
    if (auto const& failure = output->failure())
        co_return failedResult<uint64_t>(resumed, shares, *failure);
    auto* const source = resumed.object<io::streams::IInputStream>(shares.types->ioStreamsInputStream, src);
    if (source == nullptr)
        co_return std::unexpected { typed::bindingFailure(typed::BindingFailureCode::NoObject) };
    auto read = co_await source->blockingRead(
        resumed, std::min<uint64_t>({ len, permitOf(*output), shares.limits.maxReadChunk }));
    if (!read)
        co_return std::unexpected { read.error() };
    if (!*read)
        co_return Result { std::unexpect, std::move(read->error()) };
    auto const count = static_cast<uint64_t>((*read)->size());
    std::ignore = output->enqueue(bytesOf(**read));
    co_return Result { count };
}

typed::HostResult<StreamResult<std::vector<uint8_t>>> HostInputStream::read(typed::HostCall& call,
                                                                            uint64_t len) noexcept
{
    return readNow(call, *_reader, _shares, clamped(len, _shares.limits.maxReadChunk));
}

core::async::Task<typed::HostResult<StreamResult<std::vector<uint8_t>>>> HostInputStream::blockingRead(
    typed::HostCall call, uint64_t len)
{
    return readSettled(call, _reader, _shares, clamped(len, _shares.limits.maxReadChunk));
}

typed::HostResult<StreamResult<uint64_t>> HostInputStream::skip(typed::HostCall& call, uint64_t len) noexcept
{
    return skipped(read(call, len));
}

core::async::Task<typed::HostResult<StreamResult<uint64_t>>> HostInputStream::blockingSkip(
    typed::HostCall call, uint64_t len)
{
    co_return skipped(
        co_await readSettled(call, _reader, _shares, clamped(len, _shares.limits.maxReadChunk)));
}

typed::HostResult<typed::Own<io::poll::IPollable>> HostInputStream::subscribe(typed::HostCall& call) noexcept
{
    try
    {
        return adoptPollable(call, *_shares.types, std::make_shared<InputReadiness>(_reader));
    }
    catch (std::bad_alloc const&)
    {
        return std::unexpected { memoryExhausted() };
    }
}

} // namespace isoline::wasi::compat
