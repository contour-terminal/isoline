// SPDX-License-Identifier: Apache-2.0
#include <isoline/component/api/AsyncHost.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/component/api/ComponentStore.hpp>
#include <isoline/component/api/StoreDetail.hpp>
#include <isoline/component/runtime/Calls.hpp>
#include <isoline/component/runtime/Completions.hpp>
#include <isoline/component/runtime/ComponentStore.hpp>
#include <isoline/component/runtime/PassedValues.hpp>
#include <isoline/component/runtime/Threads.hpp>
#include <isoline/component/runtime/Waitables.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::component::api
{

using detail::fromRuntime;
using detail::isBusyState;
using detail::pendingOr;

/// Who takes what a call the embedder started resolves with (PendingRecord).
namespace
{
    enum class Taker : uint8_t
    {
        Handle, ///< Its PendingCall: the record keeps the results until they are taken.
        Nobody, ///< Its PendingCall ended first: the record discards what the call resolves with, and ends.
    };
} // namespace

/// What the store keeps of one call the embedder started (ComponentStore::callAsync()): its caller, to which
/// the callee reports (definitions.py's on_start and on_resolve). It holds the arguments until the callee
/// takes them and the results until the embedder does, both in flight (runtime::PassedValues), so that a call
/// that never gets that far gives each own back to who passed it, once. The store owns it, its PendingCall
/// names it by id: so it ends with the store, wherever the handle is then, or once nobody takes what its call
/// resolves with (abandon()).
class PendingRecord final: public runtime::ITaskCaller
{
  public:
    /// @param state The store's state; outlives this.
    /// @param id Its id in the store's table (StoreState::pendingCalls).
    /// @param args The arguments, the call's own.
    /// @param handles The handles the results' types may hold.
    PendingRecord(StoreState& state,
                  uint64_t id,
                  runtime::PassedValues args,
                  types::HandleContent handles) noexcept:
        _state { &state }, _id { id }, _args { std::move(args) }, _handles { handles }
    {
    }
    PendingRecord(PendingRecord const&) = delete;
    PendingRecord& operator=(PendingRecord const&) = delete;
    PendingRecord(PendingRecord&&) = delete;
    PendingRecord& operator=(PendingRecord&&) = delete;
    /// Detaches itself from the call, which is resolved by nobody from then on.
    ~PendingRecord() override
    {
        if (_callee)
            runtime::detachCaller(_state->runtime, *_callee);
    }

    /// Its PendingCall ended: nobody takes what the call resolves with, and the call runs on (D12 As built),
    /// as Wasmtime's task runs on once its call_concurrent future is dropped. The record of a call that
    /// resolved, or of an asynchronous host function's, leaves the store's table at once: the host call,
    /// detached, never builds its results. The record of a lifted callee's task stays in the table as a sink
    /// until the task resolves, since the task reports to its caller and traps without one
    /// (runtime::Task::start(), returnResult(), cancel()); it starts the task with the arguments it keeps,
    /// and discards what the task resolves with (resolve()). Precondition: its caller holds it while this
    /// runs.
    void abandon() noexcept
    {
        _taker = Taker::Nobody;
        if (state() == PendingState::Running && _callee
            && std::holds_alternative<runtime::TaskId>(_callee->callee))
            return;
        if (_results)
            dropResultEnds(*_results);
        leaveTable();
    }

    void callBegun(runtime::CancelHandle handle) noexcept override { _callee = handle; }

    [[nodiscard]] std::expected<runtime::PassedValues, runtime::CallError> start() noexcept override
    {
        // definitions.py's on_start runs once: the arguments go to the callee.
        ISOLINE_PRECONDITION(_args.has_value());
        auto args = std::move(*_args);
        _args.reset();
        return args;
    }

    [[nodiscard]] std::expected<void, runtime::CallError> resolve(
        std::optional<runtime::PassedValues> results) override
    {
        if (_taker == Taker::Nobody)
        {
            // A sink (abandon()): what the call resolved with ends here, each own among it back to who passed
            // it, once (PassedValues), each end among it dropped, before the record leaves the table, which
            // ends it. Nothing of it is read after that.
            if (results)
                dropResultEnds(*results);
            results.reset();
            leaveTable();
            return {};
        }
        if (!results)
        {
            // Cancelled: before the callee took its arguments, or after.
            _subtask.resolve(_args ? runtime::Subtask::State::CancelledBeforeStarted
                                   : runtime::Subtask::State::CancelledBeforeReturned,
                             {});
            return {};
        }
        // In flight until the embedder takes them: they go back to who passed them if it never does.
        _results.emplace(std::move(*results));
        _subtask.resolve(runtime::Subtask::State::Returned, {});
        return {};
    }

    /// What runUntil() waits for.
    /// @return The call resolved.
    [[nodiscard]] runtime::ReadyPredicate resolved() const noexcept
    {
        return runtime::SubtaskResolved { .subtask = &_subtask };
    }

    /// @return Where the call stands, as far as it knows: Running until it resolved.
    [[nodiscard]] PendingState state() const noexcept
    {
        switch (_subtask.state())
        {
            case runtime::Subtask::State::Returned: return PendingState::Returned;
            case runtime::Subtask::State::CancelledBeforeStarted:
            case runtime::Subtask::State::CancelledBeforeReturned: return PendingState::Cancelled;
            case runtime::Subtask::State::Starting:
            case runtime::Subtask::State::Started: return PendingState::Running;
        }
        return PendingState::Running; // uncovered(exhaustive-switch)
    }

    /// @return The call's cancel handle; none before it began.
    [[nodiscard]] std::optional<runtime::CancelHandle> callee() const noexcept { return _callee; }

    /// The results, once, still in flight.
    /// @return Them; none before the call returned, and once taken.
    [[nodiscard]] std::optional<runtime::PassedValues> takeResults() noexcept
    {
        auto results = std::move(_results);
        _results.reset();
        return results;
    }

    /// @return The handles the results' types may hold.
    [[nodiscard]] types::HandleContent handles() const noexcept { return _handles; }

  private:
    /// Drops the ends among @p results, which nobody takes: their peers are told they dropped (DROPPED), as
    /// the ends of a host function's arguments the host never adopted are (detail::dropUnclaimed()), so that
    /// none lives on beside maxHostOwns, held by nobody. Nothing in a store locked down, whose release ends
    /// them.
    /// @param results What the call resolved with.
    void dropResultEnds(runtime::PassedValues const& results) noexcept
    {
        if (!types::holds(_handles, types::HandleContent::End) || _state->owner == nullptr
            || _state->owner->isLockedDown())
            return;
        for (auto const end: results.values().ends())
            detail::dropEnd(*_state, end);
    }

    /// Takes it out of the store's table, which ends it unless someone else holds it: nothing of it is read
    /// after this returns. Nothing when the table no longer holds it (the store ends).
    void leaveTable() noexcept
    {
        auto& table = _state->pendingCalls;
        auto const found = table.find(_id);
        if (found == table.end())
            return; // uncovered(pending-record-left): the store's end moved its table out
        // Out of the table first: its end may run host code (a destructor), which may reach the table.
        auto const self = std::move(found->second);
        table.erase(found);
    }

    StoreState* _state;
    uint64_t _id;                                     ///< Its id in the store's table.
    Taker _taker = Taker::Handle;                     ///< Who takes what the call resolves with.
    std::optional<runtime::PassedValues> _args;       ///< Until the callee takes them.
    std::optional<runtime::PassedValues> _results {}; ///< From its return until the embedder takes them.
    types::HandleContent _handles;
    runtime::Subtask _subtask {};                    ///< How the call resolved, as a caller's subtask tells.
    std::optional<runtime::CancelHandle> _callee {}; ///< The call, once it began: detached when this goes.
};

namespace
{

    /// The runtime's view of a linker's asynchronous host function in one store.
    class LinkedAsyncFunction final: public runtime::IAsyncHostCallee
    {
      public:
        LinkedAsyncFunction(StoreState& state,
                            std::shared_ptr<IAsyncHostComponentFunction> function,
                            std::optional<uint64_t> maxCallBytes,
                            HostContextPermit permit) noexcept:
            _permit { permit },
            _state { &state },
            _function { std::move(function) },
            _maxCallBytes { maxCallBytes }
        {
        }

        [[nodiscard]] std::optional<uint64_t> maxArgumentBytes() const noexcept override
        {
            return _maxCallBytes;
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> start(
            runtime::ComponentStore&,
            canonical::Values args,
            std::shared_ptr<runtime::HostCompletion> completion) noexcept override
        {
            // The owns lifted into the arguments left the guest's table: the host holds them (R12), as a
            // synchronous host function's.
            if (auto held = detail::holdArguments(*_state, args); !held)
                return held;
            auto context = HostComponentContext { *_state, _permit };
            return _function->start(context, std::move(args), std::move(completion));
        }

        [[nodiscard]] std::expected<void, isoline::api::HostFailure> checkResults(
            runtime::ComponentStore&, canonical::Values const& results) noexcept override
        {
            return detail::releaseResults(*_state, results);
        }

        void argumentEndsSettled(runtime::ComponentStore&,
                                 std::span<canonical::EndValue const> unreturned) noexcept override
        {
            // As a synchronous host function's, once the call settled: the host may adopt an argument's end
            // until then, from its start or a later turn.
            detail::dropUnclaimed(*_state, unreturned);
        }

      private:
        HostContextPermit _permit; ///< What lets it make its calls' contexts from the state.
        StoreState* _state;
        std::shared_ptr<IAsyncHostComponentFunction> _function;
        std::optional<uint64_t> _maxCallBytes; ///< Its FunctionTypeSpec::maxCallBytes.
    };

    /// A host's work deferred to the store's next turn (HostComponentContext::deferToNextTurn()): a record of
    /// the store's completion queue, posted at once, that runs the work once.
    class DeferredWork final: public runtime::ICompletionWork
    {
      public:
        DeferredWork(
            StoreState& state,
            std::function<std::expected<void, isoline::api::HostFailure>(HostComponentContext&)> work,
            HostContextPermit permit) noexcept:
            _permit { permit }, _state { &state }, _work { std::move(work) }
        {
        }

        /// Hands it its record, opened for it, once, before the record is posted: the queue needs the work to
        /// open the record (the cyclic wiring of the guidelines).
        /// @param record Its record.
        void attach(runtime::CompletionHandle record) noexcept { _record = std::move(record); }

        [[nodiscard]] std::expected<void, runtime::CallError> complete(
            runtime::ComponentStore&) noexcept override
        {
            // Released first: nothing more arrives for it, so a loop under the work's calls into the store
            // does not wait for it (ICompletionWork).
            _record->release();
            auto context = HostComponentContext { *_state, _permit };
            // A failure is the host's, as a host function's: the loop's turn returns it, and the store locks
            // down.
            if (auto ran = _work(context); !ran)
                return std::unexpected { runtime::CallError { ran.error() } };
            return {};
        }

      private:
        HostContextPermit _permit; ///< What lets it make its work's context from the state.
        StoreState* _state; ///< Lives while the queue does, which runs the work only while the store lives.
        std::function<std::expected<void, isoline::api::HostFailure>(HostComponentContext&)> _work;
        std::optional<runtime::CompletionHandle> _record {}; ///< Its record, once attached.
    };

    /// @p run inside the store as one entry (an ActiveCall, so that a call it makes is nested, D12) with one
    /// invocation (D6's step budget); a failure locks the store down, and the outermost entry unwinds what
    /// the trap left blocked once it no longer counts (D13).
    /// @param state The store's state.
    /// @param run `std::expected<T, runtime::CallError>()`.
    template <typename Run>
    [[nodiscard]] auto enter(StoreState& state, Run run)
    {
        auto& store = state.runtime;
        auto outcome = [&] {
            auto const active = runtime::ActiveCall { store };
            auto const scope = store.coreStore().openInvocation();
            return run();
        }();
        return std::move(outcome).transform_error([&](runtime::CallError error) {
            store.lockDown();
            store.unwindIfLockedDown();
            return pendingOr(state, fromRuntime(std::move(error)));
        });
    }

} // namespace

PendingCall::PendingCall(StoreState& state, uint64_t id) noexcept:
    _alive { state.alive }, _state { &state }, _id { id }
{
}

PendingCall::PendingCall(PendingCall&& other) noexcept:
    _alive { std::move(other._alive) }, _state { other._state }, _id { std::exchange(other._id, 0) }
{
}

PendingCall& PendingCall::operator=(PendingCall&& other) noexcept
{
    if (this == &other)
        return *this;
    reset();
    _alive = std::move(other._alive);
    _state = other._state;
    _id = std::exchange(other._id, 0);
    return *this;
}

PendingCall::~PendingCall()
{
    reset();
}

StoreState* PendingCall::live() const noexcept
{
    return _id == 0 || _alive.expired() ? nullptr : _state;
}

void PendingCall::reset() noexcept
{
    auto* const state = live();
    auto const id = std::exchange(_id, 0);
    if (state == nullptr)
        return;
    auto const found = state->pendingCalls.find(id);
    if (found == state->pendingCalls.end())
        return; // uncovered(pending-call-unknown)
    // Held while it lets go: what its end gives back may run host code (a destructor).
    auto const record = found->second;
    record->abandon();
}

PendingState PendingCall::state() const noexcept
{
    auto* const state = live();
    if (state == nullptr)
        return PendingState::Failed;
    auto const found = state->pendingCalls.find(_id);
    if (found == state->pendingCalls.end())
        return PendingState::Failed; // uncovered(pending-call-unknown)
    auto const resolved = found->second->state();
    if (resolved == PendingState::Running && state->runtime.state() == runtime::StoreState::LockedDown)
        return PendingState::Failed;
    return resolved;
}

std::expected<canonical::Values, ComponentCallError> PendingCall::takeResults() noexcept
{
    if (_id == 0)
        return std::unexpected { callError(ComponentCallFailure::NotResolved) };
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& store = state->runtime;
    store.requireOutsideCallerCode();
    auto const found = state->pendingCalls.find(_id);
    if (found == state->pendingCalls.end())
        // uncovered-begin(pending-call-unknown)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    // uncovered-end(pending-call-unknown)
    auto& record = *found->second;
    switch (record.state())
    {
        case PendingState::Cancelled: return std::unexpected { callError(ComponentCallFailure::Cancelled) };
        case PendingState::Running:
            return std::unexpected { callError(store.state() == runtime::StoreState::LockedDown
                                                   ? ComponentCallFailure::LockedDown
                                                   : ComponentCallFailure::NotResolved) };
        case PendingState::Returned:
        case PendingState::Failed: break;
    }
    auto results = record.takeResults();
    if (!results)
        return std::unexpected { callError(ComponentCallFailure::NotResolved) };
    // The owns and the ends returned left the guest's table: the host holds them (R12, P12 D11), or, past its
    // caps, the store locks down, as the row says, and destroys their host resources with the records it
    // releases (D13), as a ComponentInstance::call()'s.
    if (types::holds(record.handles(), types::HandleContent::Own | types::HandleContent::End))
        if (auto held = detail::holdResults(*state, results->values(), record.handles()); !held)
        {
            results.reset();
            store.lockDown();
            if (!isBusyState(*state))
                store.unwindIfLockedDown();
            return std::unexpected { callError(ComponentCallFailure::ResourceExhausted,
                                               std::move(held.error())) };
        }
    return results->take();
}

std::expected<void, ComponentCallError> PendingCall::cancel() noexcept
{
    if (_id == 0)
        return {};
    auto* const state = live();
    if (state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& store = state->runtime;
    store.requireOutsideCallerCode();
    auto const found = state->pendingCalls.find(_id);
    if (found == state->pendingCalls.end())
        // uncovered-begin(pending-call-unknown)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    // uncovered-end(pending-call-unknown)
    // Held while the request runs: the host's cancel callback may drop this handle.
    auto const record = found->second;
    if (record->state() != PendingState::Running)
        return {};
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    auto const callee = record->callee();
    if (!callee)
        return {}; // uncovered(pending-call-unbegun): callAsync() returns no call that did not begin
    return enter(*state, [&] { return runtime::requestCancellation(store, *callee); });
}

std::expected<PendingCall, ComponentCallError> ComponentStore::callAsync(
    ComponentFunction const& function, canonical::Values const& args) noexcept
{
    if (_state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& state = *_state;
    auto& store = state.runtime;
    store.requireOutsideCallerCode();
    if (function._serial != state.serial)
        return std::unexpected { callError(ComponentCallFailure::ForeignFunction) };
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    if (auto checked =
            detail::checkArguments(state, store, state.limits, function._side, function._type, args);
        !checked)
        return std::unexpected { std::move(checked.error()) };
    auto const handles = (*function._side.arena)[function._type].handles;
    // The owns passed go to the callee: the host must hold each, and holds it no more.
    if (types::holds(handles, types::HandleContent::Own))
        if (auto released = detail::release(state, runtime::ownsOf(args)); !released)
            return std::unexpected { callError(ComponentCallFailure::ArgumentMismatch,
                                               std::move(released.error())) };
    // In flight from here: a copy the call keeps, as the embedder keeps what it lent. A copy the budget has
    // no room for gives the owns back to the host (PassedValues), and is refused, nothing having run: call()
    // would lend them.
    auto kept = runtime::PassedValues { store, std::cref(args), handles, runtime::OwnHolder::Host }.keep(
        store.liveBytes());
    if (!kept)
        return std::unexpected { callError(ComponentCallFailure::NoRoomForArguments,
                                           std::move(kept.error())) };
    auto const id = state.nextPendingCall++;
    auto const record = std::make_shared<PendingRecord>(
        state,
        id,
        runtime::PassedValues { store, std::move(*kept), handles, runtime::OwnHolder::Host },
        handles);
    state.pendingCalls.emplace(id, record);
    auto begun = enter(state, [&]() -> std::expected<void, runtime::CallError> {
        return std::visit(
            core::Overloaded {
                [&](runtime::LiftedRef lifted) -> std::expected<void, runtime::CallError> {
                    return runtime::liftCall(store, store.lifted(lifted), *record).transform([](auto) {});
                },
                [&](std::shared_ptr<runtime::IAsyncHostCallee> const& callee)
                    -> std::expected<void, runtime::CallError> {
                    return runtime::startHostCall(store, callee, function._side, function._type, *record)
                        .transform([](auto) {});
                },
                [&](std::shared_ptr<runtime::IHostCallee> const&) -> std::expected<void, runtime::CallError> {
                    // A host function an instance re-exports returns before its call ends: called and done.
                    auto start = [&] {
                        return record->start();
                    };
                    auto resolve = [&](runtime::PassedValues values) {
                        return record->resolve(std::move(values));
                    };
                    return runtime::callComponentFunction(
                        store, function._function, function._side, function._type, start, resolve);
                },
            },
            function._function);
    });
    if (!begun)
    {
        // Nobody takes the call: its record goes, what it holds back to who passed it.
        state.pendingCalls.erase(id);
        return std::unexpected { std::move(begun.error()) };
    }
    return PendingCall { state, id };
}

std::expected<TickResult, ComponentCallError> ComponentStore::tick() noexcept
{
    if (_state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& state = *_state;
    auto& store = state.runtime;
    store.requireOutsideCallerCode();
    if (isBusyState(state))
        return std::unexpected { callError(ComponentCallFailure::LoopReentered) };
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    return enter(state, [&] { return store.scheduler().tick(); });
}

std::expected<RunOutcome, ComponentCallError> ComponentStore::runUntil(PendingCall const& call) noexcept
{
    return runUntil(call, isoline::runtime::MonotonicForever);
}

std::expected<RunOutcome, ComponentCallError> ComponentStore::runUntil(
    PendingCall const& call, std::chrono::nanoseconds timeout) noexcept
{
    if (_state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto const now = _state->runtime.loopWaitEnvironment().clock().now();
    // Clamped as a duration: its count is a long long, which is not int64_t (a long) under libc++ on Linux.
    auto const wait = std::max(timeout, std::chrono::nanoseconds::zero());
    return runUntil(call, isoline::runtime::waitDeadline(now, wait.count()));
}

std::expected<RunOutcome, ComponentCallError> ComponentStore::runUntil(
    PendingCall const& call, isoline::runtime::MonotonicTime deadline) noexcept
{
    if (_state == nullptr)
        return std::unexpected { callError(ComponentCallFailure::StoreDeleted) };
    auto& state = *_state;
    auto& store = state.runtime;
    store.requireOutsideCallerCode();
    if (call.live() != &state)
        return std::unexpected { callError(ComponentCallFailure::ForeignFunction) };
    if (isBusyState(state))
        return std::unexpected { callError(ComponentCallFailure::LoopReentered) };
    auto const found = state.pendingCalls.find(call._id);
    if (found == state.pendingCalls.end())
        // uncovered-begin(pending-call-unknown)
        return std::unexpected { callError(ComponentCallFailure::ForeignFunction) };
    // uncovered-end(pending-call-unknown)
    // Held while the loop runs: a work may drop the PendingCall, and the record's subtask is what it waits
    // for.
    auto const record = found->second;
    if (record->state() != PendingState::Running)
        return RunOutcome::Done;
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { callError(ComponentCallFailure::LockedDown) };
    return enter(state, [&] { return store.scheduler().runUntil(record->resolved(), deadline); });
}

std::shared_ptr<runtime::IAsyncHostCallee> ComponentStore::asyncHostCallee(
    StoreState& state,
    std::shared_ptr<IAsyncHostComponentFunction> function,
    std::optional<uint64_t> maxCallBytes)
{
    return std::make_shared<LinkedAsyncFunction>(
        state, std::move(function), maxCallBytes, HostContextPermit {});
}

std::expected<void, canonical::Trap> HostComponentContext::deferToNextTurn(
    std::function<std::expected<void, isoline::api::HostFailure>(HostComponentContext&)> work) const
{
    auto& store = _state->runtime;
    if (store.state() == runtime::StoreState::LockedDown)
        return std::unexpected { canonical::trapOf(canonical::TrapCode::CannotEnter) };
    auto deferred = std::make_shared<DeferredWork>(*_state, std::move(work), HostContextPermit {});
    auto record = store.completions().open(deferred);
    if (!record)
        return std::unexpected { std::move(record.error()) };
    deferred->attach(*record);
    record->post();
    return {};
}

} // namespace isoline::component::api
