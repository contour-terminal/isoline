// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/runtime/HostCalls.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <new>
#include <optional>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::runtime
{

namespace
{

    /// HostSettlement's flags: what was handed over, and asked for. Each is set once and never cleared.
    constexpr auto Claimed = uint8_t { 0b00'0001 };         ///< Somebody settles the call.
    constexpr auto Settled = uint8_t { 0b00'0010 };         ///< The outcome is there.
    constexpr auto CallbackClaimed = uint8_t { 0b00'0100 }; ///< Somebody registers the callback.
    constexpr auto CallbackSet = uint8_t { 0b00'1000 };     ///< The callback is there.
    constexpr auto CancelRequested = uint8_t { 0b01'0000 }; ///< The caller asked for a cancellation.
    constexpr auto Ended = uint8_t { 0b10'0000 };           ///< The store let go of the call.

    /// Whether @p flags hold every one of @p wanted.
    [[nodiscard]] constexpr bool hasAll(uint8_t flags, uint8_t wanted) noexcept
    {
        return (flags & wanted) == wanted;
    }

} // namespace

void HostSettlement::settle(HostOutcome outcome) noexcept
{
    auto const before = _flags.fetch_or(Claimed, std::memory_order_acq_rel);
    // A cancellation request races the host's own answer, a worker's resolve with the callback's
    // cancelled(), at a time the guest picks: the first one wins, and the rest do nothing.
    if (hasAll(before, Claimed | CancelRequested))
        return;
    ISOLINE_PRECONDITION(!hasAll(before, Claimed));
    publish(std::move(outcome));
}

void HostSettlement::settleCancelled() noexcept
{
    ISOLINE_PRECONDITION(hasAll(_flags.load(std::memory_order_acquire), CancelRequested));
    settle(HostCancelled {});
}

void HostSettlement::abandon() noexcept
{
    if (!hasAll(_flags.fetch_or(Claimed, std::memory_order_acq_rel), Claimed))
        publish(HostAbandoned {});
}

void HostSettlement::publish(HostOutcome outcome) noexcept
{
    _outcome.emplace(std::move(outcome));
    if (hasAll(_flags.fetch_or(Settled, std::memory_order_acq_rel), Ended))
    {
        // The store let go first: nobody takes it. Out of the field before it is dropped, as its end may run
        // the host's code.
        std::ignore = std::exchange(_outcome, std::nullopt);
        return;
    }
    _record.post();
}

void HostSettlement::onCancel(std::function<void()> callback) noexcept
{
    auto const claimed = _flags.fetch_or(CallbackClaimed, std::memory_order_acq_rel);
    ISOLINE_PRECONDITION(!hasAll(claimed, CallbackClaimed));
    _callback = std::move(callback);
    auto const before = _flags.fetch_or(CallbackSet, std::memory_order_acq_rel);
    if (hasAll(before, Ended))
        std::ignore = std::exchange(_callback, nullptr);
    else if (hasAll(before, CancelRequested))
        _record.post(); // asked for before it was registered: the store's thread runs it
}

void HostSettlement::requestCancel() noexcept
{
    _flags.fetch_or(CancelRequested, std::memory_order_acq_rel);
    runDueCallback();
}

void HostSettlement::runDueCallback() noexcept
{
    if (!hasAll(_flags.load(std::memory_order_acquire), CancelRequested | CallbackSet))
        return;
    if (auto const callback = std::exchange(_callback, nullptr))
        callback();
}

std::optional<HostOutcome> HostSettlement::takeOutcome() noexcept
{
    if (!hasAll(_flags.load(std::memory_order_acquire), Settled))
        return std::nullopt;
    return std::exchange(_outcome, std::nullopt);
}

bool HostSettlement::isAwaited() const noexcept
{
    // The outcome is read only once Settled published it.
    return !hasAll(_flags.load(std::memory_order_acquire), Settled) || _outcome.has_value();
}

void HostSettlement::end() noexcept
{
    auto const before = _flags.fetch_or(Ended, std::memory_order_acq_rel);
    if (hasAll(before, Settled))
        std::ignore = std::exchange(_outcome, std::nullopt);
    if (hasAll(before, CallbackSet))
        std::ignore = std::exchange(_callback, nullptr);
}

HostCall::HostCall(HostCallId id,
                   std::shared_ptr<IAsyncHostCallee> callee,
                   InstanceSide const& side,
                   types::FunctionTypeId type,
                   ITaskCaller& caller) noexcept:
    _id { id }, _callee { std::move(callee) }, _side { side }, _type { type }, _caller { &caller }
{
}

std::expected<void, CallError> HostCall::complete(ComponentStore& store) noexcept
{
    _settlement->runDueCallback();
    return deliverSettlement(store);
}

std::expected<void, CallError> HostCall::deliverSettlement(ComponentStore& store) noexcept
{
    if (auto checked = recheckStore(store); !checked)
    {
        // The store locked down under the host's code, a nested failure swallowed there: a failure the host
        // settled with is still why the call ended, as a synchronous host function's is, not CannotEnter.
        if (auto outcome = _settlement->takeOutcome())
            if (auto* const failure = std::get_if<isoline::api::HostFailure>(&*outcome))
                return std::unexpected { CallError { *failure } };
        return checked;
    }
    auto outcome = _settlement->takeOutcome();
    if (!outcome)
        return {};
    // Nothing more arrives for it: no longer outstanding while its producer and its caller run, which may
    // call an export that waits for this very call, and deadlocks rather than parks for ever.
    _settlement->record().release();
    // The table's reference goes with the call; its caller here holds one of its own.
    auto delivered = deliver(store, std::move(*outcome));
    settleArgumentEnds(store);
    store.hostCalls().end(_id);
    return delivered;
}

void HostCall::settleArgumentEnds(ComponentStore& store) noexcept
{
    auto const ends = std::exchange(_argumentEnds, {});
    if (!ends.empty())
        _callee->argumentEndsSettled(store, ends);
}

std::expected<void, CallError> HostCall::deliver(ComponentStore& store, HostOutcome outcome)
{
    return std::visit(core::Overloaded {
                          [&](ResultProducer& produce) -> std::expected<void, CallError> {
                              if (_caller == nullptr)
                                  return {};
                              auto results = hostResults(store, *_callee, _side, _type, produce);
                              if (!results)
                                  return std::unexpected { std::move(results.error()) };
                              // The producer is host code too, under which the caller may have gone:
                              // undelivered, the owns go back to the host (PassedValues).
                              if (_caller == nullptr)
                                  return {};
                              removeReturnedEnds(_argumentEnds, results->values());
                              return _caller->resolve(std::move(*results));
                          },
                          [&](isoline::api::HostFailure& failure) -> std::expected<void, CallError> {
                              if (_caller == nullptr && _detachedFailure == DetachedFailure::Dropped)
                                  return {};
                              return std::unexpected { CallError { failure } };
                          },
                          [&](HostCancelled) -> std::expected<void, CallError> {
                              return _caller == nullptr ? std::expected<void, CallError> {}
                                                        : _caller->resolve(std::nullopt);
                          },
                          [](HostAbandoned) -> std::expected<void, CallError> { return {}; },
                      },
                      outcome);
}

std::expected<std::shared_ptr<HostCall>, canonical::Trap> HostCallTable::begin(
    std::shared_ptr<IAsyncHostCallee> callee,
    InstanceSide const& side,
    types::FunctionTypeId type,
    ITaskCaller& caller)
{
    auto call =
        std::make_shared<HostCall>(HostCallId { .value = _next }, std::move(callee), side, type, caller);
    auto record = _completions->open(call);
    if (!record)
        return std::unexpected { std::move(record.error()) };
    try
    {
        // Every allocation of the call here, its host end's too: none is left for when the host starts.
        call->_settlement = std::make_shared<HostSettlement>(*record);
        call->_hostEnd = std::make_shared<HostCompletion>(call->_settlement);
        _calls.emplace(_next, call);
    }
    catch (std::bad_alloc const&)
    {
        // uncovered-begin(host-memory)
        call->_hostEnd.reset();
        record->release();
        throw;
    }
    // uncovered-end(host-memory)
    ++_next;
    return call;
}

std::shared_ptr<HostCall> HostCallTable::find(HostCallId id) const noexcept
{
    auto const found = _calls.find(id.value);
    return found == _calls.end() ? nullptr : found->second;
}

void HostCallTable::end(HostCallId id) noexcept
{
    auto const found = _calls.find(id.value);
    if (found == _calls.end())
        return;
    // Out of the table first: dropping what the host handed over may run its code.
    auto const call = std::move(found->second);
    _calls.erase(found);
    call->settlement().end();
    call->settlement().record().release();
}

uint32_t HostCallTable::outstandingOf(uint32_t instance) const noexcept
{
    return static_cast<uint32_t>(std::ranges::count_if(_calls, [instance](auto const& entry) {
        return entry.second->_side.instance == instance && entry.second->settlement().isAwaited();
    }));
}

void HostCallTable::abandonNew() noexcept
{
    for (auto const& [id, call]: _calls)
        if (id >= _firstNew)
            call->dropFailure();
}

void HostCallTable::endAll() noexcept
{
    auto const calls = std::exchange(_calls, {});
    for (auto const& [id, call]: calls)
    {
        call->detachCaller();
        call->settlement().end();
        call->settlement().record().release();
    }
}

} // namespace isoline::component::runtime
