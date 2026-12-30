// SPDX-License-Identifier: Apache-2.0
#pragma once

// Re-entry callables (docs/design/typed-host-functions.md, "Milestone 2: nested calls"; #416, D8 C, the
// owner's choice of 2026-12-24): a typed host function that takes a ReentryContext& first reaches only typed
// calls back into its store and its caller's memory. So its call, like a leaf's, keeps the budget lent to
// generated code, and a typed call back runs straight on the lent counters, through the re-entry lane.

#include <core/Assert.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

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

/// The roots of one call back through the re-entry lane, at one depth of its stack: its frames'
/// CompiledRoots, made once with the slot (the stack's, the lane's state and index, the depth: nothing of
/// them changes between calls), and their registration with the store while the call runs. A slot of the
/// stack's LaneRootSlots, so that neither lies on the C++ stack: published into the store's root list from
/// there, the registration cost a call back some 8 cycles more on Zen 5 than from a slot (#416 milestone 2's
/// go/stop measurement).
struct LaneRootSlot
{
    std::optional<CompiledRoots> roots {}; ///< The roots of the call at the slot's depth, made with the slot.
    /// Their registration while the call runs, in the store's root order (garbagecollection::RootSourceList):
    /// made with the slot, linked last as the call begins (ReentryEntry), unlinked as it ends, as a
    /// registration on the C++ stack would be.
    std::optional<garbagecollection::RootSourceLink> link {};
};

/// A stack's root slots for the re-entry lane (runtime::ExecutionContext::_laneRoots): one per depth on the
/// stack, made as deep as its calls back have gone, never moved once made (a registered slot is linked into
/// the store's root list by its address). The stack's own: its depths are its own invocations', which begin
/// and end in LIFO order on it, so a slot serves one call at a time, whatever other stacks begin and end
/// meanwhile (P12 item 13), and it moves with a fiber to any thread (P12 D7); no thread-local storage.
class LaneRootSlots
{
  public:
    /// The slots made at once, inline: the first InlineSlots depths of calls back on the stack, the
    /// nested-calls benchmark's deep row's 32 among them, each found by one compare.
    static constexpr auto InlineSlots = std::size_t { 64 };

    /// The slots each later chunk adds.
    static constexpr auto ChunkSlots = std::size_t { 16 };

    /// Slots whose roots walk the invocations of @p stack by @p index and @p state: the re-entry lane's.
    /// @param index The code the lane's executor runs; must outlive every call through a slot.
    /// @param state The lane's execution state; likewise.
    /// @param stack The stack's state (its ExecutionContext's); likewise.
    LaneRootSlots(CompiledCodeIndex const& index,
                  compiler::ExecutionState const& state,
                  runtime::NativeStackState const& stack) noexcept;

    LaneRootSlots(LaneRootSlots const&) = delete;
    LaneRootSlots(LaneRootSlots&&) = delete;
    LaneRootSlots& operator=(LaneRootSlots const&) = delete;
    LaneRootSlots& operator=(LaneRootSlots&&) = delete;
    /// Requires (checked) that no slot's roots are registered: a stack ends after its calls did.
    ~LaneRootSlots();

    /// The slot of index @p index (the stack's entries less one, as a call back begins); null past the
    /// slots made (grow()).
    /// @param index The index.
    /// @return The slot, or null.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE LaneRootSlot* at(std::size_t index) noexcept
    {
        if (index < InlineSlots) [[likely]]
            return &_inlineSlots[index];
        auto const chunk = (index - InlineSlots) / ChunkSlots;
        if (chunk >= _chunks.size())
            return nullptr;
        return &(*_chunks[chunk])[(index - InlineSlots) % ChunkSlots];
    }

    /// Makes slots up to index @p index, a chunk at a time, none of those made moving.
    /// @param index The index.
    /// @return Whether it could: false where the host has no memory for them.
    [[nodiscard]] bool grow(std::size_t index) noexcept;

  private:
    /// Makes @p slot's roots, those of the call at index @p index: the stack's entries index + 1 as it
    /// begins.
    void make(LaneRootSlot& slot, std::size_t index) noexcept;

    CompiledCodeIndex const* _index;         ///< The code the roots walk by.
    compiler::ExecutionState const* _state;  ///< The state whose exit frame a running call's walk starts at.
    runtime::NativeStackState const* _stack; ///< The stack's entries and parked exits.
    std::array<LaneRootSlot, InlineSlots> _inlineSlots {};                         ///< The first slots.
    std::vector<std::unique_ptr<std::array<LaneRootSlot, ChunkSlots>>> _chunks {}; ///< Those past them.
};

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
    /// @param store Its store; likewise.
    /// @param stack The context of the stack the call runs on, the store's current one
    /// (ReentryLane::stackOf());
    ///              likewise.
    ReentryContext(compiler::ExecutionState& state,
                   runtime::Store& store,
                   runtime::ExecutionContext& stack) noexcept:
        _state { &state }, _store { &store }, _stack { &stack }
    {
    }

    /// A context of a call through the generic host path. Out of line: such a context holds no state, store
    /// or stack, and no lane serves it (ReentryLane::serves()), which a compiler cannot know. Inlined into a
    /// callable's call back, the nulls would reach ReentryLane::admits() (GCC's -Wnull-dereference). Only the
    /// generic path (TypedHostFunction::outcomeThroughChecked()) makes this context, and so pays the call.
    /// @param host The call's HostContext; must outlive the context.
    explicit ReentryContext(runtime::HostContext& host) noexcept;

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
    friend class ReentryLane;
    friend class ReentryEntry;

    /// The store the context's call is in.
    [[nodiscard]] runtime::Store const& store() const noexcept;

    /// HostContext::invoke() of @p function: for a call from compiled code, inside a host call's frame
    /// opened for it (the budget settled, the exit frame parked, the call counted), the handles of its
    /// results in this call's root scope, and an exception it throws pinned for this call (pinThrown()).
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

    /// What a call back from compiled code reaches, found as the call begins: the calling code's state, its
    /// store, and the context of the stack the call runs on, the store's current one whenever the callable
    /// calls back, which it does from the stack it was called on. A call back reaches each with one load of
    /// the context rather than through its TypedCall's lane and the lane's store, a chain of loads that
    /// every memory access of the call back's begin waited for (#416 milestone 2: some 6 cycles a hop on
    /// Zen 5). Null through the generic path.
    compiler::ExecutionState* _state = nullptr;
    runtime::Store* _store = nullptr;            ///< See _state.
    runtime::ExecutionContext* _stack = nullptr; ///< See _state.
    runtime::HostContext* _host = nullptr;       ///< The generic path's context; null from compiled code.
    /// What a call from compiled code holds for its calls back that the lane does not take, from the first of
    /// them or the first exception pinned (pinThrown()) on, released when the call returns.
    struct CheckedRoots
    {
        /// @param store The call's store.
        /// @param stack The context of the stack the call runs on.
        CheckedRoots(runtime::Store& store, runtime::ExecutionContext& stack) noexcept;

        /// The call's own root scope, where the handles of a call back's results go (HostContext::invoke())
        /// until the call returns, as a context callable's call opens one (runtime::callTypedHost(), findings
        /// D and E of tests/fuzz/campaigns/p20b.json); none in a store without object types. A call back the
        /// lane takes has no reference among its values, so it takes no handle.
        std::optional<runtime::HostRootScope> scope;
        runtime::BorrowedRoots borrowed; ///< The exceptions pinned for the call.
    };

    /// What the call holds for its checked calls back, once one is made: one optional, so that a call whose
    /// calls back all take the lane pays for one flag.
    std::optional<CheckedRoots> _checked {};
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
    /// The executor's count of invocations in progress (CompiledExecutor's), which every reader compares with
    /// zero, is left alone: a call back runs inside the invocation that called the callable, so the count is
    /// at least 1 throughout, as counted or not.
    /// @param store The store.
    /// @param state Its execution state.
    /// @param record The executor's record.
    /// @param index The code the executor runs, which each call's roots walk its frames by.
    ReentryLane(runtime::Store& store,
                compiler::ExecutionState& state,
                ExecutorRecord& record,
                CompiledCodeIndex const& index) noexcept:
        _store { &store }, _state { &state }, _record { &record }, _index { &index }
    {
    }

    ReentryLane(ReentryLane const&) = delete;
    ReentryLane(ReentryLane&&) = delete;
    ReentryLane& operator=(ReentryLane const&) = delete;
    ReentryLane& operator=(ReentryLane&&) = delete;
    ~ReentryLane() = default;

    /// The bytes a call needs above the floor: the entry's saves and its largest area (D7).
    static constexpr auto EntryBytes = EntryOverheadBytes + compiler::TypedEntryAreaLimit;

    /// Whether a context of @p reentry's is of a call from this lane's store's compiled code: what tells a
    /// context of this store from another's, and one of a call from compiled code from one through the
    /// generic host path (which holds no state).
    /// @param reentry The context of a re-entry callable's call.
    /// @return Whether it is.
    [[nodiscard]] bool serves(ReentryContext const& reentry) const noexcept
    {
        return reentry._state == _state;
    }

    /// The context of @p store's current stack.
    /// @param store A store.
    /// @return The context.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE static runtime::ExecutionContext& stackOf(
        runtime::Store& store) noexcept
    {
        return *store._context;
    }

    /// Whether a call back from @p stack may take the lane now (D4): a byte or word compared per condition,
    /// each of which, failing, sends the call to the checked path. A poll observer (D13), a store's for good,
    /// is asked when the lane is prepared (prepare()), which an observed store's never is.
    /// @param reentry The context of the callable's call, from compiled code of this lane's (serves()).
    /// @param stack The caller's stack pointer (stackPointerNow()).
    /// @return Whether it may.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool admits(ReentryContext const& reentry,
                                                    std::uintptr_t stack) const noexcept
    {
        auto const& store = *reentry._store;
        auto const& context = *reentry._stack;
        return std::bit_cast<uint16_t>(store._frameAdmission) == LentAndIdle // lent, no observer running
               && context._invocationDepth < context._nestingLimit           // one more may nest
               && (!context._heldDepth.has_value() || *context._heldDepth != context._invocationDepth)
               && !store.isStepBudgetHeld() && !context.isUnwinding() // P12 D13
               && !store._pausedCause.has_value()                     // D11
               && store._callableGeneration == _generation // D9: code and host scratch as last prepared
               && stack >= reentry._state->nativeStackFloor + EntryBytes; // D7
    }

    /// The root slot of a call back about to begin on the store's current stack, at its next depth: the
    /// stack's slots made by its first call back, and grown past the deepest so far, out of line.
    /// @param reentry The context of the callable's call, from compiled code of this lane's (serves()).
    /// @return The slot; null where the host has no memory for it, which sends the call to the checked path.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE LaneRootSlot* rootSlot(ReentryContext const& reentry) noexcept
    {
        auto& context = *reentry._stack;
        // The invocation that called the callable is the stack's innermost: entries is at least 1, which the
        // slow path checks (0 less one is past every slot made).
        auto const index = static_cast<std::size_t>(context._native.entries) - 1;
        if (auto* const slots = context._laneRoots.get(); slots != nullptr) [[likely]]
            if (auto* const slot = slots->at(index); slot != nullptr) [[likely]]
                return slot;
        return growRootSlots(context, index);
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

    /// Counts a call back of a function with compiled code that took the checked path: on the cold path
    /// alone, so that the lane's own calls pay nothing for the count.
    void countCheckedCallBack() noexcept { ++_checkedCallsBack; }

    /// How many calls back of functions with compiled code took the checked path, the lane not admitting
    /// them, since the store's first typed target: what tells a test which way a call back went.
    /// @return The count.
    [[nodiscard]] uint64_t callsBackChecked() const noexcept { return _checkedCallsBack; }

  private:
    friend class ReentryEntry;

    /// The admission word of a store whose budget is lent and whose observer does not run.
    static constexpr auto LentAndIdle = std::bit_cast<uint16_t>(runtime::FrameAdmission {
        .budget = runtime::BudgetState::Lent, .observation = runtime::PollObservation::Idle });

    /// Restores what the entry saved, and uncounts it on its stack.
    ISOLINE_ALWAYS_INLINE void leave(ReentryEntry const& entry) noexcept;

    /// rootSlot()'s slow path: the current stack's slots made, or grown to @p index.
    /// @param index The slot's index.
    /// @return The slot; null where the host has no memory for it.
    [[nodiscard]] ISOLINE_COLD LaneRootSlot* growRootSlots(runtime::ExecutionContext& context,
                                                           std::size_t index) noexcept;

    runtime::Store* _store;           ///< The store.
    compiler::ExecutionState* _state; ///< Its execution state.
    ExecutorRecord* _record;          ///< The executor's record.
    CompiledCodeIndex const* _index;  ///< The code its calls' roots walk by.
    uint64_t _generation = 0;         ///< The store's callable generation when last prepared; 0 for none.
    uint64_t _checkedCallsBack = 0;   ///< callsBackChecked().
};

/// What a call through the re-entry lane keeps on its caller's frame (D5 A): the fields of the invocation
/// around it that its entry overwrites, the counts it nets, and the slot its own roots are registered from
/// (LaneRootSlot), off the frame. Made by the call's begin, once ReentryLane::admits() let it through and
/// ReentryLane::rootSlot() gave it a slot; ReentryLane::end() or abandon() ends it, and its end unregisters
/// the roots.
class ReentryEntry
{
  public:
    /// Begins a call through a lane that admitted it: the exit frame parked for the invocation around it
    /// (what its roots and exceptions are walked from meanwhile), the growth record started afresh (D12), the
    /// invocation counted at the stack's next depth and its roots linked (D11) from @p slot. Nothing of the
    /// budget: it stays lent (D8 C); nor of the executor's count of invocations (ReentryLane()).
    /// @param reentry The context of the callable's call, from compiled code of the lane's (serves()).
    /// @param slot The call's root slot (ReentryLane::rootSlot()), which nothing registers from now.
    ISOLINE_ALWAYS_INLINE ReentryEntry(ReentryContext const& reentry, LaneRootSlot& slot) noexcept:
        _context { reentry._stack },
        _entryStackPointer { reentry._state->entryStackPointer },
        _faultResume { reentry._state->faultResume },
        _parked { .exit = { .framePointer = reentry._state->exitFramePointer,
                            .returnAddress = reentry._state->exitReturnAddress },
                  .depth = _context->_native.entries,
                  .outer = _context->_native.parked },
        _callDepth { reentry._state->callDepthLeft },
        _stackValues { reentry._state->stackValuesLeft },
        _foreignDepth { _context->_native.foreignCallDepth },
        _foreignValues { _context->_native.foreignStackValues },
        _growth { std::exchange(_context->_growthRecord, runtime::GrowthRecord {}) },
        _slot { &slot },
        _rootSources { &reentry._store->_rootSources }
    {
        auto& state = *reentry._state;
        auto& context = *_context;
        auto& native = context._native;
        slot.link->link(*_rootSources);
        native.parked = &_parked;
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        ++context._invocationDepth;
        ++native.entries;
    }

    ReentryEntry(ReentryEntry const&) = delete;
    ReentryEntry(ReentryEntry&&) = delete;
    ReentryEntry& operator=(ReentryEntry const&) = delete;
    ReentryEntry& operator=(ReentryEntry&&) = delete;

    /// Unregisters the call's roots, on every way out (a stack that unwinds included).
    ISOLINE_ALWAYS_INLINE ~ReentryEntry() { _slot->link->unlink(*_rootSources); }

  private:
    friend class ReentryLane;

    /// The context of the store's current stack, the call's: still the store's current one as the call ends,
    /// which ends on the stack it began on. Kept so that the end reaches it with one load of the caller's
    /// frame rather than through the store, whose context the call back may have switched and switched back
    /// meanwhile (a fiber suspended and resumed inside it); non-owning.
    runtime::ExecutionContext* _context;
    std::uintptr_t _entryStackPointer; ///< The outer invocation's.
    std::uintptr_t _faultResume;       ///< The outer invocation's.
    runtime::ParkedExit _parked;       ///< The outer invocation's exit frame, parked on the stack.
    uint32_t _callDepth;               ///< The depth left at the entry.
    uint64_t _stackValues;             ///< The stack values left at the entry.
    int64_t _foreignDepth;             ///< The stack's foreign depth at the entry.
    int64_t _foreignValues;            ///< The stack's foreign stack values at the entry.
    runtime::GrowthRecord _growth;     ///< The outer invocation's record (RefusalScope's).
    LaneRootSlot* _slot;               ///< Where the call's roots are registered from; non-owning.
    garbagecollection::RootSourceList* _rootSources; ///< The store's list they are registered with.
};

ISOLINE_ALWAYS_INLINE inline void ReentryLane::leave(ReentryEntry const& entry) noexcept
{
    auto& state = *_state;
    auto& context = *entry._context;
    auto& native = context._native;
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
        auto& store = *static_cast<ExecutorRecord const*>(state.executorState)->store;
        auto context = ReentryContext { state, store, ReentryLane::stackOf(store) };
        auto result = outcome(context);
        state.stackValuesLeft += cost;
        // The HostReturn poll's fast path, its step the one the adapter left: no interrupt, a step left.
        if (result.has_value()
            && state.interruptFlag->load(std::memory_order_relaxed) == runtime::Interrupter::RunningStepWord
            && state.stepsLeft != 0) [[likely]]
        {
            --state.stepsLeft;
            state.exitFramePointer =
                0; // spent, as the executor's frame spends a host call's (SpentExitFrame)
            state.exitReturnAddress = 0;
            return encode(*result, runtime::TypedHostContextReturned);
        }
        auto const ran =
            replayReentry(*frame, cost, result.has_value() ? std::nullopt : std::optional { result.error() });
        if (ran.status != runtime::TypedHostContextReturned)
            return fail(ran.status);
        return encode(*result, runtime::TypedHostContextReturned);
    }
};

} // namespace isoline::execution
