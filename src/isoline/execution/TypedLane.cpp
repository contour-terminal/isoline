// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/TypedLane.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <tuple>
#include <utility>

#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

TypedLane::TypedLane(runtime::Store& store,
                     compiler::ExecutionState& state,
                     ExecutorRecord& record,
                     uint32_t& invocations,
                     KnownStackBounds& known,
                     IStackBounds const& bounds,
                     CompiledCodeIndex const& index,
                     uint64_t grant,
                     runtime::ExecutionMode mode):
    _store { &store },
    _state { &state },
    _record { &record },
    _invocations { &invocations },
    _grant { grant },
    _known { &known },
    _bounds { &bounds },
    _mode { mode },
    _roots { index, state, store._threadContext._native, 1 }
{
#if defined(__unix__) || defined(__APPLE__)
    _slot = bounds.threadKeySlot().transform([](uint64_t slot) { return static_cast<pthread_key_t>(slot); });
#endif
}

void TypedLane::prepare(std::uintptr_t stack, CompiledModuleCode const& code) noexcept
{
    auto& store = *_store;
    auto const& limits = store._limits;
    // The checked call just asked the bounds: where the thread's stack is not settled no other question
    // helps, and where the window is this thread's already, something else kept the call out.
    auto const asked = _known->settledStack();
    if (asked && asked->thread == _thread && stack - _window <= _windowBytes
        && store._callableGeneration == _generation)
        return;
    _thread = 0;
    if (!asked)
        return;
    if (store._pollObserver != nullptr || store._threadContext._nestingLimit == 0
        || store._context != &store._threadContext || *_invocations != 0 || store._chargedStackValues != 0)
        return;
    // The caller's stack pointer, so that the window reaches up to it: the checked call asked from below.
    if (asked->highest < stack)
        std::ignore = _known->lowestUsableAddress(stack, _grant);
    auto const known = _known->settledStack();
    if (!known || storeOutgrewHostScratch(*_record))
        return;
    // Nothing is in progress, so the whole depth and every stack value are left. Every way out of the checked
    // path leaves the state so, but for a store that never entered compiled code.
    _state->callDepthLeft = limits.maxCallDepth;
    _state->stackValuesLeft = limits.maxStackValues;
    _generation = store._callableGeneration;
    code.synchronizeThisThread();
    // From the window's low end up, the grant's end is settled and the entry fits above the floor: its saves
    // and area in Production mode, the whole grant in Deterministic mode (CompiledExecutor::enter()).
    auto const entry = uint64_t { StubReserve } + EntryOverheadBytes + compiler::TypedEntryAreaLimit;
    auto const above = _mode == runtime::ExecutionMode::Deterministic ? std::max(entry, _grant) : entry;
    auto const low =
        std::max(uint64_t { known->settled } + _grant, uint64_t { known->lowest } + StubReserve + above);
    // A grant the entry itself does not fit in has no window, nor has a caller below it.
    if (_grant < entry || known->highest < low)
        return;
    // Up to the stack's top, where the system tells it: a later call from a frame further up than any the
    // bounds were asked from is on this thread's stack as well.
    auto const top = _bounds->highestAddress().value_or(known->highest);
    _lowest = known->lowest;
    _window = static_cast<std::uintptr_t>(low);
    _windowBytes = std::max(top, known->highest) - _window;
    _thread = known->thread;
}

TypedLane::Ending TypedLane::abandon() noexcept
{
    auto& store = *_store;
    auto& state = *_state;
    auto& context = store._threadContext;
    auto const& native = context._native;
    auto const& limits = store._limits;
    auto ending = Ending {};
    if (state.pending.kind != compiler::PendingKind::None)
    {
        // The frames the trap exit dropped gave nothing back: the entry's values are what is charged again.
        state.stackValuesLeft =
            leftAfterOthers(limits.maxStackValues, native.foreignStackValues, limits.maxStackValues);
        state.callDepthLeft = static_cast<uint32_t>(
            leftAfterOthers(limits.maxCallDepth, native.foreignCallDepth, limits.maxCallDepth));
        ending.abrupt = abruptOf(std::exchange(state.pending, compiler::PendingAbrupt {}), *_record);
    }
    ISOLINE_INVARIANT(state.callDepthLeft
                      == leftAfterOthers(limits.maxCallDepth, native.foreignCallDepth, limits.maxCallDepth));
    ISOLINE_INVARIANT(state.stepsLeft <= limits.maxSteps && state.stackValuesLeft <= limits.maxStackValues);
    store._steps = limits.maxSteps - state.stepsLeft;
    store._chargedStackValues = limits.maxStackValues - state.stackValuesLeft;
    admit(runtime::BudgetState::Settled);
    ending.refusedGrowth = std::exchange(context._growthRecord, runtime::GrowthRecord {});
    return ending;
}

TypedLane::Ending NestedTypedLane::abandon(NestedEntry& entry) noexcept
{
    auto& store = *_store;
    auto& state = *_state;
    auto const& native = entry.context->_native;
    auto const& limits = store._limits;
    auto ending = TypedLane::Ending {};
    // The frames the trap exit dropped gave nothing back: the entry's values are what is charged again, and
    // the depth is the entry's, each net of what other stacks gained meanwhile.
    state.stackValuesLeft = leftAfterOthers(
        entry.stackValues, native.foreignStackValues - entry.foreignValues, limits.maxStackValues);
    state.callDepthLeft = static_cast<uint32_t>(
        leftAfterOthers(entry.callDepth, native.foreignCallDepth - entry.foreignDepth, limits.maxCallDepth));
    _record->gate->settle(_record->lent,
                          runtime::Lease { .steps = state.stepsLeft, .stackValues = state.stackValuesLeft });
    ending.abrupt = abruptOf(std::exchange(state.pending, compiler::PendingAbrupt {}), *_record);
    ending.refusedGrowth = entry.context->_growthRecord;
    restore(entry);
    return ending;
}

void NestedTypedLane::prepare(CompiledModuleCode const& code) noexcept
{
    auto const thread = _outer->threadKey();
    if (thread == 0 || storeOutgrewHostScratch(*_record))
        return;
    code.synchronizeThisThread();
    _generation = _store->_callableGeneration;
    _thread = thread;
}

} // namespace isoline::execution
