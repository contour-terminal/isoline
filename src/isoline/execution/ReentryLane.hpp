// SPDX-License-Identifier: Apache-2.0
#pragma once

// Re-entry callables (docs/design/typed-host-functions.md, "Re-entry callables"; #416 milestone 2, D8 C, the
// owner's choice of 2026-12-24): a typed host function that takes a ReentryContext& first reaches only typed
// calls back into its store and its caller's memory. So its call, like a leaf's, keeps the budget lent to
// generated code, and a typed call back runs straight on the lent counters, through the re-entry lane.

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>

#include <isoline/Inline.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/garbagecollection/Roots.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/HostFunction.hpp>
#include <isoline/runtime/HostRoots.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/TypedHostFrame.hpp>
#include <isoline/runtime/Value.hpp>

namespace isoline::api
{
template <typename Signature>
class TypedCall;
} // namespace isoline::api

namespace isoline::execution
{

class CompiledModuleCode;
class ReentryEntry;

/// What a re-entry callable (runtime::TypedHostKind::Reentry) is given first: typed calls back into the store
/// that called it (api::TypedCall::call(ReentryContext&, …)) and its caller's memory, nothing else of the
/// store. A context belongs to the one host call it was made for: neither copied nor moved.
///
/// Called from compiled code, it holds the execution state, whose budget stays lent to generated code across
/// the call: a call back runs on the lent counters (the re-entry lane), and one the lane does not admit
/// takes the checked path, HostContext::invoke() inside a host call's frame opened then. Called any other
/// way (an interpreter, the generic host path), it holds the call's HostContext, and every call back takes
/// HostContext::invoke().
class ReentryContext
{
  public:
    /// A context of a call from compiled code.
    /// @param state The execution state whose code called; must outlive the context.
    explicit ReentryContext(compiler::ExecutionState& state) noexcept: _state { &state } {}

    /// A context of a call through the generic host path.
    /// @param host The call's HostContext; must outlive the context.
    explicit ReentryContext(runtime::HostContext& host) noexcept: _host { &host } {}

    ReentryContext(ReentryContext const&) = delete;
    ReentryContext(ReentryContext&&) = delete;
    ReentryContext& operator=(ReentryContext const&) = delete;
    ReentryContext& operator=(ReentryContext&&) = delete;
    ~ReentryContext() = default;

    /// The bytes of the caller's memory @p index, as HostContext::callerMemory() hands them out: valid until
    /// the next grow or call back.
    /// @param index The memory's index in the caller instance's memory index space.
    /// @return Its bytes; nullopt without a caller instance, when it has no memory @p index, or when that
    ///         memory is shared.
    [[nodiscard]] std::optional<std::span<std::byte>> callerMemory(uint32_t index) noexcept;

  private:
    template <typename Signature>
    friend class api::TypedCall;

    /// The store the context's call is in.
    [[nodiscard]] runtime::Store const& store() const noexcept;

    /// The execution state of a call from compiled code; null for one through the generic host path.
    [[nodiscard]] compiler::ExecutionState* laneState() const noexcept { return _state; }

    /// HostContext::invoke() of @p function: for a call from compiled code, inside a host call's frame
    /// opened for it (the budget settled, the exit frame parked, the call counted), an exception it throws
    /// pinned for this call (pinThrown()).
    /// @param function The function, of this context's store.
    /// @param args Its arguments.
    /// @param results Its results.
    /// @return Nothing, or how it ended, as HostContext::invoke() says it.
    [[nodiscard]] std::expected<void, runtime::Abrupt> invoke(runtime::FuncAddr function,
                                                              std::span<runtime::Value const> args,
                                                              std::span<runtime::Value> results) noexcept;

    /// Pins @p exception, a call back's, for this call, as HostContext pins one it is given (D3): a
    /// collection under a later call back reclaims it no more, and the call's end releases it.
    /// @return Whether it could: false once StoreLimits::maxHostRoots are held.
    [[nodiscard]] bool pinThrown(runtime::ExnAddr exception);

    compiler::ExecutionState* _state = nullptr; ///< The calling code's state; null through the generic path.
    runtime::HostContext* _host = nullptr;      ///< The generic path's context; null from compiled code.
    std::optional<runtime::BorrowedRoots> _borrowed {}; ///< The exceptions pinned for the call, once one is.
};

/// The re-entry lane (#416 milestone 2, D8 C): a typed call back from a re-entry callable that compiled code
/// called, run on the budget lent to that code. One per store and executor, made with its first typed target.
///
/// What a nested call needs that holds by construction is not checked: the calling invocation is compiled,
/// in progress on the store's current stack, its native stack floor the state's, and the thread synchronized
/// with every code of the store (compiled code called the callable, which reaches nothing that could change
/// the thread or the code, and every call back returns through compiled code, whose own host calls
/// synchronize the thread they return on). What may differ from call to call is: admits().
class ReentryLane
{
  public:
    /// @param store The store.
    /// @param state Its execution state.
    /// @param record The executor's record.
    /// @param invocations The executor's count of invocations in progress.
    /// @param index The code the executor runs, which each call's roots walk its frames by.
    ReentryLane(runtime::Store& store,
                compiler::ExecutionState& state,
                ExecutorRecord& record,
                uint32_t& invocations,
                CompiledCodeIndex const& index) noexcept:
        _store { &store },
        _state { &state },
        _record { &record },
        _invocations { &invocations },
        _index { &index }
    {
    }

    ReentryLane(ReentryLane const&) = delete;
    ReentryLane(ReentryLane&&) = delete;
    ReentryLane& operator=(ReentryLane const&) = delete;
    ReentryLane& operator=(ReentryLane&&) = delete;
    ~ReentryLane() = default;

    /// The bytes a call needs above the floor: the entry's saves and its largest area (D7).
    static constexpr auto EntryBytes = EntryOverheadBytes + compiler::TypedEntryAreaLimit;

    /// Whether @p state is the lane's store's: what tells a context of this store from another's.
    /// @param state An execution state.
    /// @return Whether it is this lane's.
    [[nodiscard]] bool serves(compiler::ExecutionState const& state) const noexcept
    {
        return &state == _state;
    }

    /// Whether a call back from @p stack may take the lane now (D4): a byte or word compared per condition,
    /// each of which, failing, sends the call to the checked path.
    /// @param stack The caller's stack pointer (stackPointerNow()).
    /// @return Whether it may.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool admits(std::uintptr_t stack) const noexcept
    {
        auto const& store = *_store;
        auto const& context = *store._context;
        return std::bit_cast<uint16_t>(store._frameAdmission) == LentAndIdle // lent, no observer running
               && context._invocationDepth < context._nestingLimit           // one more may nest
               && (!context._heldDepth.has_value() || *context._heldDepth != context._invocationDepth)
               && !store.isStepBudgetHeld() && !context.isUnwinding()               // P12 D13
               && store._pollObserver == nullptr && !store._pausedCause.has_value() // D11, D13
               && store._callableGeneration == _generation // D9: code and host scratch as last prepared
               && stack >= _state->nativeStackFloor + EntryBytes; // D7
    }

    /// Ends a call whose entry returned with nothing pending: restores the invocation around it.
    /// @param entry What the call keeps on its caller's frame.
    /// @return Whether it did; else abandon() ends it.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool end(ReentryEntry& entry) noexcept;

    /// Ends a call whose entry left an abrupt end pending, as CompiledExecutor::enter()'s pending path does:
    /// the depth and stack values the trap exit dropped given back, net of what other stacks gained
    /// meanwhile, and the invocation around it restored.
    /// @param entry What the call keeps on its caller's frame.
    /// @return How it ended.
    [[nodiscard]] runtime::Abrupt abandon(ReentryEntry& entry) noexcept;

    /// After a checked call back: records the calling thread as synchronized with the store's code and the
    /// host scratch as covering it, unless it does not (D9).
    /// @param code Code of the store's, which the thread synchronizes itself through.
    void prepare(CompiledModuleCode const& code) noexcept;

  private:
    friend class ReentryEntry;

    /// The admission word of a store whose budget is lent and whose observer does not run.
    static constexpr auto LentAndIdle = std::bit_cast<uint16_t>(runtime::FrameAdmission {
        .budget = runtime::BudgetState::Lent, .observation = runtime::PollObservation::Idle });

    /// Restores what the entry saved, and uncounts it.
    ISOLINE_ALWAYS_INLINE void leave(ReentryEntry const& entry) noexcept;

    runtime::Store* _store;
    compiler::ExecutionState* _state;
    ExecutorRecord* _record;
    uint32_t* _invocations;
    CompiledCodeIndex const* _index;
    uint64_t _generation =
        0; ///< The store's callable generation when a thread last synchronized; 0 for none.
};

/// What a call through the re-entry lane keeps on its caller's frame (D5 A): the fields of the invocation
/// around it that its entry overwrites, the counts it nets, and its own roots. Made by the call's begin,
/// once ReentryLane::admits() let it through; ReentryLane::end() or abandon() ends it.
class ReentryEntry
{
  public:
    /// Begins a call through @p lane: the exit frame parked for the invocation around it (what its roots and
    /// exceptions are walked from meanwhile), the growth record started afresh (D12), the invocation counted
    /// at the stack's next depth and its roots linked (D11). Nothing of the budget: it stays lent (D8 C).
    /// @param lane The lane, which admitted the call.
    ISOLINE_ALWAYS_INLINE explicit ReentryEntry(ReentryLane& lane) noexcept:
        _entryStackPointer { lane._state->entryStackPointer },
        _faultResume { lane._state->faultResume },
        _parked { .exit = { .framePointer = lane._state->exitFramePointer,
                            .returnAddress = lane._state->exitReturnAddress },
                  .depth = lane._store->_context->_native.entries,
                  .outer = lane._store->_context->_native.parked },
        _callDepth { lane._state->callDepthLeft },
        _stackValues { lane._state->stackValuesLeft },
        _foreignDepth { lane._store->_context->_native.foreignCallDepth },
        _foreignValues { lane._store->_context->_native.foreignStackValues },
        _growth { std::exchange(lane._store->_context->_growthRecord, runtime::GrowthRecord {}) },
        _roots { *lane._index, *lane._state, lane._store->_context->_native, _parked.depth + 1 },
        _registration { lane._store->_rootSources, _roots, garbagecollection::InlineLink }
    {
        auto& state = *lane._state;
        auto& context = *lane._store->_context;
        auto& native = context._native;
        native.parked = &_parked;
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        ++context._invocationDepth;
        ++native.entries;
        ++*lane._invocations;
    }

    ReentryEntry(ReentryEntry const&) = delete;
    ReentryEntry(ReentryEntry&&) = delete;
    ReentryEntry& operator=(ReentryEntry const&) = delete;
    ReentryEntry& operator=(ReentryEntry&&) = delete;
    ~ReentryEntry() = default;

  private:
    friend class ReentryLane;

    std::uintptr_t _entryStackPointer; ///< The outer invocation's.
    std::uintptr_t _faultResume;       ///< The outer invocation's.
    runtime::ParkedExit _parked;       ///< The outer invocation's exit frame, parked on the stack.
    uint32_t _callDepth;               ///< The depth left at the entry.
    uint64_t _stackValues;             ///< The stack values left at the entry.
    int64_t _foreignDepth;             ///< The stack's foreign depth at the entry.
    int64_t _foreignValues;            ///< The stack's foreign stack values at the entry.
    runtime::GrowthRecord _growth;     ///< The outer invocation's record (RefusalScope's).
    CompiledRoots _roots;              ///< The call's frames' roots, at its depth on the stack.
    garbagecollection::RootSourceRegistration _registration; ///< Their inline link, for the call.
};

ISOLINE_ALWAYS_INLINE inline void ReentryLane::leave(ReentryEntry const& entry) noexcept
{
    auto& state = *_state;
    auto& context = *_store->_context;
    auto& native = context._native;
    --*_invocations;
    --native.entries;
    --context._invocationDepth;
    native.parked = entry._parked.outer;
    state.entryStackPointer = entry._entryStackPointer;
    state.faultResume = entry._faultResume;
    state.exitFramePointer = entry._parked.exit.framePointer;
    state.exitReturnAddress = entry._parked.exit.returnAddress;
    context._growthRecord = entry._growth;
}

ISOLINE_ALWAYS_INLINE inline bool ReentryLane::end(ReentryEntry& entry) noexcept
{
    if (_state->pending.kind != compiler::PendingKind::None) [[unlikely]]
        return false;
    leave(entry);
    return true;
}

/// The execution state that holds @p frame (ExecutionState::typedHostFrame), which a thunk is given.
/// @param frame The frame.
/// @return Its state.
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline compiler::ExecutionState& stateOfFrame(
    runtime::TypedHostFrame& frame) noexcept
{
    return *reinterpret_cast<compiler::ExecutionState*>(reinterpret_cast<std::byte*>(&frame)
                                                        - offsetof(compiler::ExecutionState, typedHostFrame));
}

/// Runs the executor's frame around a re-entry callable's call that ended otherwise than plainly (the
/// thunk's out-of-line path): the frame a context callable's call runs in (TypedHostFrame::runContext),
/// around a body that ends as the call did, so that its host frame, its HostReturn poll and its abrupt end
/// (trapped, failed, or thrown and unwound from the exit frame) are exactly a context callable's.
/// @param frame The state's frame, its caller written.
/// @param cost The host frame's static cost.
/// @param abrupt How the callable ended; none for a call that returned, whose poll took the slow path.
/// @return TypedHostContextReturned, TypedHostPending or TypedHostResumed.
[[nodiscard]] ISOLINE_COLD runtime::TypedHostResult replayReentry(
    runtime::TypedHostFrame& frame, uint64_t cost, std::optional<runtime::Abrupt> abrupt) noexcept;

/// HostContext::invoke() of @p function from a re-entry callable compiled code called (the re-entry lane's
/// checked path): inside the frame a CallHost stub opens around a host call, the budget settled, the exit
/// frame parked and the thread synchronized as it returns, the call counted among the store's host calls.
/// @param state The calling code's execution state, its caller written.
/// @param borrowed Where an exception the call throws is pinned for the re-entry callable's call.
/// @param function The function, of the state's store.
/// @param args Its arguments.
/// @param results Its results.
/// @return Nothing, or how it ended, as HostContext::invoke() says it.
[[nodiscard]] ISOLINE_COLD std::expected<void, runtime::Abrupt> reenterChecked(
    compiler::ExecutionState& state,
    runtime::BorrowedRoots& borrowed,
    runtime::FuncAddr function,
    std::span<runtime::Value const> args,
    std::span<runtime::Value> results) noexcept;

/// The call of a re-entry callable from compiled code (runtime::TypedHostKind::Reentry), which reaches it
/// through the host-call path's context branch: the FunctionEntry poll taken and the host frame's room
/// checked inline, the exit frame recorded and the caller written. What it does around the callable is
/// what its call must: the host frame charged on the lent stack values, released after, the HostReturn
/// poll's fast path, and the exit frame spent. Anything else (an abrupt end, the poll's slow path) goes out
/// of line to the context callable's frame (replayReentry()).
/// @tparam Function The typed host function, which makes the bracket a dependent name.
template <typename Function>
struct ReentryBracket
{
    /// Calls @p outcome with the context of the call.
    /// @param frame The state's frame.
    /// @param cost The host frame's static cost.
    /// @param outcome Calls the callable: its results, or how it ended abruptly.
    /// @param encode Encodes the results under a status.
    /// @param fail A call that did not return its results, under a status.
    /// @return The thunk's result: TypedHostContextReturned, TypedHostPending or TypedHostResumed.
    template <typename Outcome, typename Encode, typename Fail>
    [[nodiscard]] ISOLINE_ALWAYS_INLINE static runtime::TypedHostResult run(runtime::TypedHostFrame* frame,
                                                                            uint64_t cost,
                                                                            Outcome const& outcome,
                                                                            Encode const& encode,
                                                                            Fail const& fail) noexcept
    {
        auto& state = stateOfFrame(*frame);
        // The host frame, which the adapter found room for; nothing can observe its charge but a call back.
        state.stackValuesLeft -= cost;
        auto context = ReentryContext { state };
        auto result = outcome(context);
        state.stackValuesLeft += cost;
        // The HostReturn poll's fast path, its step the one the adapter gave back: no interrupt, a step left.
        if (result.has_value() && state.interruptFlag->load(std::memory_order_relaxed) == 0
            && state.stepsLeft != 0) [[likely]]
        {
            --state.stepsLeft;
            state.exitFramePointer =
                0; // spent, as the executor's frame spends a host call's (SpentExitFrame)
            state.exitReturnAddress = 0;
            return encode(*result, runtime::TypedHostContextReturned);
        }
        auto const ran = replayReentry(
            *frame, cost, result.has_value() ? std::nullopt : std::optional { std::move(result.error()) });
        if (ran.status != runtime::TypedHostContextReturned)
            return fail(ran.status);
        return encode(*result, runtime::TypedHostContextReturned);
    }
};

} // namespace isoline::execution
