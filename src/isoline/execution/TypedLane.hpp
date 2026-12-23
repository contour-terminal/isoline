// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <core/Assert.hpp>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>

#if defined(__unix__) || defined(__APPLE__)
    #include <pthread.h>
#endif

#include <isoline/Inline.hpp>
#include <isoline/compiler/ContextLayout.hpp>
#include <isoline/compiler/TypedEntry.hpp>
#include <isoline/execution/RuntimeStubs.hpp>
#include <isoline/execution/StackBounds.hpp>
#include <isoline/execution/Unwinder.hpp>
#include <isoline/runtime/Abrupt.hpp>
#include <isoline/runtime/ExecutionContext.hpp>
#include <isoline/runtime/Store.hpp>

namespace isoline::execution
{

class CompiledExecutor;
class CompiledModuleCode;

/// Where the calling thread's stack is now: the stack pointer itself, or lower. The frame's address would
/// miss what the frame took below it (an alloca, a large local), which is as gone as the rest.
/// @return The address.
[[nodiscard]] ISOLINE_ALWAYS_INLINE inline std::uintptr_t stackPointerNow() noexcept
{
#ifdef __aarch64__
    auto pointer = std::uintptr_t {};
    asm volatile("mov %0, sp" : "=r"(pointer));
    return pointer;
#elifdef __x86_64__
    auto pointer = std::uintptr_t {};
    asm volatile("movq %%rsp, %0" : "=r"(pointer));
    return pointer;
#else
    return currentStackAddress(); // a callee's frame, below all of the caller's
#endif
}

/// The fast lane of typed calls into a store's compiled code (docs/design/typed-host-calls.md): what
/// Store::call() does around a call, for the outermost call on the thread's own stack with nothing unusual,
/// its lookups made ahead. One per store and executor. admits() says whether a call may take it; every other
/// call takes the checked path, which prepares the lane for the next one (prepare()).
///
/// What cannot change while the store lives is checked when the lane is prepared: that the store has no poll
/// observer and admits an invocation. What holds for a thread for good, once its stack is settled
/// (IStackBounds::settle()), is prepared per thread: the window of addresses a call may come from, so that
/// the entry and its grant fit. That the thread has synchronized with all the store's code, and that the
/// host-call scratch covers its host functions and tags, is one count compared
/// (runtime::Store::callableGeneration()).
class TypedLane
{
  public:
    /// The lane of @p store, shut until prepare().
    /// @param store The store.
    /// @param state Its execution state.
    /// @param record The executor's record.
    /// @param invocations The executor's count of invocations in progress.
    /// @param known The kept stack bounds.
    /// @param bounds The bounds they keep.
    /// @param index The code the executor runs.
    /// @param grant The native stack an outermost invocation is granted.
    /// @param mode The executor's mode.
    TypedLane(runtime::Store& store,
              compiler::ExecutionState& state,
              ExecutorRecord& record,
              uint32_t& invocations,
              KnownStackBounds& known,
              IStackBounds const& bounds,
              CompiledCodeIndex const& index,
              uint64_t grant,
              runtime::ExecutionMode mode);

    TypedLane(TypedLane const&) = delete;
    TypedLane(TypedLane&&) = delete;
    TypedLane& operator=(TypedLane const&) = delete;
    TypedLane& operator=(TypedLane&&) = delete;
    ~TypedLane() = default;

    /// Whether a call from @p stack may take the lane now. Reads alone. A lead in the store's root sources
    /// is a typed call in progress (begin() links it with the invocation depth set, end() unlinks it), so
    /// the depth's check covers it and only the registrations made by construction are read.
    /// @param stack The caller's stack pointer (stackPointerNow()).
    /// @return Whether it may.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool admits(std::uintptr_t stack) const noexcept
    {
        auto const& store = *_store;
        auto const& context = store._threadContext;
        return stack - _window <= _windowBytes && threadKey() == _thread
               && store._callableGeneration == _generation
               && std::bit_cast<uint16_t>(store._frameAdmission) == 0 && store._context == &context
               && context._invocationDepth == 0 && !context._heldDepth.has_value()
               && !store.isStepBudgetHeld() && *_invocations == 0 && store._rootSources.emptyButForTheLead();
    }

    /// Begins a call from @p stack that admits() let through: the budget lent, the floor set, the invocation
    /// counted, its exception roots registered. Every end() or abandon() ends one.
    /// @param stack The caller's stack pointer.
    ISOLINE_ALWAYS_INLINE void begin(std::uintptr_t stack) noexcept
    {
        auto& store = *_store;
        auto& state = *_state;
        auto& context = store._threadContext;
        auto& native = context._native;
        auto const lent =
            runtime::Lease { .steps = store._limits.maxSteps, .stackValues = store._limits.maxStackValues };
        // The whole depth and every stack value are left, as the state holds them between calls (prepare()).
        state.nativeStackFloor = nativeStackFloorOf(stack, _grant, _lowest);
        native.stackFloor = state.nativeStackFloor; // what an entry nested in this one runs under
        state.stepsLeft = lent.steps;
        _record->lent = lent;
        context._invocationDepth = 1;
        native.entries = 1;
        native.foreignCallDepth = 0; // deltas, from here on: nothing waits on this stack
        native.foreignStackValues = 0;
        *_invocations = 1;
        admit(runtime::BudgetState::Lent);
        store._rootSources.linkAlone(_roots);
    }

    /// Ends a call whose entry returned: adopts what it allocated inline (runtime::GcHeapView), and settles
    /// it where nothing is pending.
    /// @return Whether it returned; else abandon() ends it and says how it ended.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool end() noexcept
    {
        auto& store = *_store;
        auto& state = *_state;
        auto& context = store._threadContext;
        Require(store._context == &context);
        store._rootSources.unlinkAlone(_roots); // checks that it held the roots alone
        // What the call allocated inline is the heap's before anything of the store's reads it, as
        // PollGate::settle() adopts it: else the heap's bytes and the collection trigger lag behind until a
        // later call settles through the store (finding B of tests/fuzz/campaigns/p20b.json).
        if (store._gcHeapView.bump != store._heap.bumpOffset())
            store.adoptInlineAllocations();
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        *_invocations = 0;
        context._native.entries = 0;
        context._invocationDepth = 0;
        // Another stack's gains show in the depth, as it has frames in progress: abandon() nets them.
        if (state.pending.kind != compiler::PendingKind::None
            || state.callDepthLeft != store._limits.maxCallDepth) [[unlikely]]
            return false;
        Require(state.stepsLeft <= store._limits.maxSteps
                && state.stackValuesLeft == store._limits.maxStackValues);
        store._steps = store._limits.maxSteps - state.stepsLeft;
        store._chargedStackValues = 0; // a stub on the way settled the frames below it, which have returned
        admit(runtime::BudgetState::Settled);
        context._growthRecord = runtime::GrowthRecord {};
        return true;
    }

    /// How a call ended that end() did not settle.
    struct Ending
    {
        std::optional<runtime::Abrupt> abrupt; ///< What ended it; none where it returned after all.
        runtime::GrowthRecord refusedGrowth;   ///< Its first refused grows.
    };

    /// Settles what end() did not: a pending abrupt end, or the counts of a call other stacks gained frames
    /// under.
    /// @return How it ended.
    [[nodiscard]] Ending abandon() noexcept;

    /// Prepares the lane for the calling thread, after a checked call from @p stack: shut where the store has
    /// a poll observer, a call is in progress, or the thread's stack is not settled.
    /// @param stack The caller's stack pointer: the highest address the lane admits a call from.
    /// @param code Code of the store's, which the thread synchronizes itself through.
    void prepare(std::uintptr_t stack, CompiledModuleCode const& code) noexcept;

  private:
    friend class NestedTypedLane; // spike (#416 m2): reads the thread key as this lane does

    /// Writes the store's admission word whole: the next call reads it whole, which a store of one of its
    /// bytes would not forward to (8 ns a call on AMD's cores).
    ISOLINE_ALWAYS_INLINE void admit(runtime::BudgetState budget) noexcept
    {
        _store->_frameAdmission =
            runtime::FrameAdmission { .budget = budget, .observation = runtime::PollObservation::Idle };
    }

    /// The calling thread's key (IStackBounds::threadKey()), 0 for none: from its slot where the bounds are
    /// the system's and keep it in one.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE uint64_t threadKey() const noexcept
    {
#if defined(__unix__) || defined(__APPLE__)
        if (_slot) [[likely]]
            return std::bit_cast<std::uintptr_t>(::pthread_getspecific(*_slot));
#endif
        return _bounds->threadKey().value_or(0);
    }

    runtime::Store* _store;
    compiler::ExecutionState* _state;
    ExecutorRecord* _record;
    uint32_t* _invocations;
    uint64_t _thread = 0;            ///< The thread the window is for; 0 for none.
    std::uintptr_t _window = 1;      ///< The lowest address a call may come from.
    std::uintptr_t _windowBytes = 0; ///< How far up from it the window reaches.
    std::uintptr_t _lowest = 0;      ///< The thread's lowest usable address.
    uint64_t _generation = 0;        ///< The store's callable generation when the thread synchronized.
    uint64_t _grant;
#if defined(__unix__) || defined(__APPLE__)
    std::optional<pthread_key_t>
        _slot {}; ///< The threadKey() slot; none for bounds that are not the system's.
#endif
    KnownStackBounds* _known;
    IStackBounds const* _bounds;
    runtime::ExecutionMode _mode;
    /// Those of an invocation at depth 1 of the thread's stack, the only one the lane opens: the store's lead
    /// root source during each call (RootSourceList::linkAlone()), off its list between calls.
    CompiledRoots _roots;
};

/// SPIKE (#416 milestone 2, Task 3; never merged): what a nested typed call keeps on its caller's frame
/// (D5 A): the fields of the invocation around it that its entry overwrites, restored on every way out.
struct NestedEntry
{
    std::uintptr_t entryStackPointer = 0;         ///< The outer invocation's.
    std::uintptr_t faultResume = 0;               ///< The outer invocation's.
    std::uintptr_t nativeStackFloor = 0;          ///< The state's, which may be another stack's.
    std::uintptr_t exitFramePointer = 0;          ///< The state's exit frame (ExitFrameScope's semantics).
    std::uintptr_t exitReturnAddress = 0;         ///< Its return address.
    uint32_t callDepth = 0;                       ///< The depth left at the entry.
    uint64_t stackValues = 0;                     ///< The stack values the entry's lease lent.
    int64_t foreignDepth = 0;                     ///< The stack's foreign depth at the entry.
    int64_t foreignValues = 0;                    ///< The stack's foreign stack values at the entry.
    runtime::GrowthRecord growth {};              ///< The record of the call around it (RefusalScope).
    runtime::ExecutionContext* context = nullptr; ///< The stack it runs on.
    std::optional<CompiledRoots> roots {};        ///< Its frames' roots, at its depth.
    std::optional<garbagecollection::RootSourceRegistration> registration {}; ///< Their inline link.
};

/// SPIKE (#416 milestone 2, Task 3; never merged): the nested lane of typed calls (D1, D4, D5 A, D7, D8 A,
/// D9): a typed call into compiled code made while a compiled invocation on the store's current stack waits
/// in a host call that parked its exit frame. It runs the same generated typed entry as TypedLane; the C++
/// around it carries the depth, the floor, the budget and the roots over from the invocation around it.
class NestedTypedLane
{
  public:
    /// @param store The store. @param state Its execution state. @param record The executor's record.
    /// @param invocations The executor's count of invocations in progress. @param index Its code.
    /// @param outer The outermost lane, whose thread key it reads.
    NestedTypedLane(runtime::Store& store,
                    compiler::ExecutionState& state,
                    ExecutorRecord& record,
                    uint32_t& invocations,
                    CompiledCodeIndex const& index,
                    TypedLane const& outer) noexcept:
        _store { &store },
        _state { &state },
        _record { &record },
        _invocations { &invocations },
        _index { &index },
        _outer { &outer }
    {
    }

    /// The bytes the entry needs above the floor: its saves and its largest area (D7).
    static constexpr auto EntryBytes = EntryOverheadBytes + compiler::TypedEntryAreaLimit;

    /// Whether a call from @p stack may take the nested lane now (D4). Reads alone.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool admits(std::uintptr_t stack) const noexcept
    {
        auto const& store = *_store;
        auto const& context = *store._context;
        auto const& native = context._native;
        auto const* const parked = native.parked;
        return std::bit_cast<uint16_t>(store._frameAdmission) == 0 // settled, no observer running
               && parked != nullptr && parked->depth == native.entries && native.entries != 0 // D1
               && context._invocationDepth < context._nestingLimit
               && (!context._heldDepth || *context._heldDepth != context._invocationDepth)
               && !store.isStepBudgetHeld() && !context.isUnwinding() && store._pollObserver == nullptr
               && !store._pausedCause.has_value() && store._callableGeneration == _generation // D9, scratch
               && _outer->threadKey() == _thread && stack >= native.stackFloor
               && stack - native.stackFloor >= EntryBytes; // D7
    }

    /// Begins a call admits() let through (D5 A, D8 A, D11, D12).
    /// @param entry What it keeps on the caller's frame.
    ISOLINE_ALWAYS_INLINE void begin(NestedEntry& entry) noexcept
    {
        auto& store = *_store;
        auto& state = *_state;
        auto& context = *store._context;
        auto& native = context._native;
        entry.entryStackPointer = state.entryStackPointer;
        entry.faultResume = state.faultResume;
        entry.nativeStackFloor = state.nativeStackFloor;
        entry.exitFramePointer = state.exitFramePointer;
        entry.exitReturnAddress = state.exitReturnAddress;
        entry.context = &context;
        entry.growth = std::exchange(context._growthRecord, runtime::GrowthRecord {});
        ++context._invocationDepth; // InvocationScope's count; the steps go on (a nested invocation)
        state.nativeStackFloor = native.stackFloor;
        entry.callDepth = state.callDepthLeft;
        auto const lent = _record->gate->lend();
        _record->lent = lent;
        state.stepsLeft = lent.steps;
        state.stackValuesLeft = lent.stackValues;
        entry.stackValues = lent.stackValues;
        state.exitFramePointer = 0;
        state.exitReturnAddress = 0;
        entry.foreignDepth = native.foreignCallDepth;
        entry.foreignValues = native.foreignStackValues;
        ++native.entries;
        ++*_invocations;
        entry.roots.emplace(*_index, state, native);
        entry.registration.emplace(store._rootSources, *entry.roots, garbagecollection::InlineLink);
    }

    /// Ends a call whose entry returned: settles it and restores the invocation around it where nothing is
    /// pending. @return Whether it did; else abandon() ends it.
    [[nodiscard]] ISOLINE_ALWAYS_INLINE bool end(NestedEntry& entry) noexcept
    {
        auto& store = *_store;
        auto& state = *_state;
        auto& native = entry.context->_native;
        entry.registration.reset();
        --*_invocations;
        --native.entries;
        Require(store._context == entry.context);
        if (state.pending.kind != compiler::PendingKind::None) [[unlikely]]
            return false;
        Require(static_cast<int64_t>(state.callDepthLeft)
                == static_cast<int64_t>(entry.callDepth) - (native.foreignCallDepth - entry.foreignDepth));
        _record->gate->settle(
            _record->lent, runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
        restore(entry);
        return true;
    }

    /// Settles a call end() did not: the pending abrupt end, as CompiledExecutor::enter()'s pending path
    /// does.
    /// @return How it ended.
    [[nodiscard]] TypedLane::Ending abandon(NestedEntry& entry) noexcept;

    /// After a checked nested call: records the calling thread as synchronized with the store's code (D9).
    /// @param code Code of the store's, which the thread synchronizes itself through.
    void prepare(CompiledModuleCode const& code) noexcept;

    /// The store.
    [[nodiscard]] runtime::Store const& store() const noexcept { return *_store; }

  private:
    /// Restores what begin() saved.
    ISOLINE_ALWAYS_INLINE void restore(NestedEntry const& entry) noexcept
    {
        auto& state = *_state;
        state.entryStackPointer = entry.entryStackPointer;
        state.faultResume = entry.faultResume;
        state.nativeStackFloor = entry.nativeStackFloor;
        state.exitFramePointer = entry.exitFramePointer;
        state.exitReturnAddress = entry.exitReturnAddress;
        --entry.context->_invocationDepth;
        entry.context->_growthRecord = entry.growth;
    }

    runtime::Store* _store;
    compiler::ExecutionState* _state;
    ExecutorRecord* _record;
    uint32_t* _invocations;
    CompiledCodeIndex const* _index;
    TypedLane const* _outer;
    uint64_t _thread = 0;     ///< The thread that synchronized; 0 for none.
    uint64_t _generation = 0; ///< The store's callable generation when it did.
};

/// A module function as a typed call reaches it: what the executor keeps for it, as long as the store lives.
struct TypedTarget
{
    TypedLane* lane = nullptr;                ///< The store's lane.
    NestedTypedLane* nested = nullptr;        ///< SPIKE: the store's nested lane.
    compiler::TypedEntryRecord record {};     ///< What its entry is called with, but for its result cells.
    void const* entry = nullptr;              ///< Its type's typed entry.
    CompiledModuleCode const* code = nullptr; ///< Its module's code.
};

} // namespace isoline::execution
