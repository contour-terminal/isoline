// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/ReentryLane.hpp>

#include <core/Utils.hpp>

#include <algorithm>
#include <memory>
#include <new>
#include <utility>
#include <variant>

#include <isoline/execution/CompiledModuleCode.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::execution
{

namespace
{
    /// The executor's record of @p state's store.
    [[nodiscard]] ExecutorRecord& recordOf(compiler::ExecutionState const& state) noexcept
    {
        ISOLINE_PRECONDITION(state.executorState != nullptr);
        return *static_cast<ExecutorRecord*>(state.executorState);
    }

    /// What a replayed re-entry call ends with (replayReentry()).
    struct Replayed
    {
        std::optional<runtime::Abrupt> abrupt; ///< How the callable ended; none where it returned.
    };

    /// The body the executor's frame runs for a replayed call: it ends as the callable did.
    std::expected<void, runtime::Abrupt> replayedBody(runtime::HostContext& /*context*/, void* data) noexcept
    {
        auto const& replayed = *static_cast<Replayed const*>(data);
        if (replayed.abrupt)
            return std::unexpected { *replayed.abrupt };
        return {};
    }
} // namespace

ReentryContext::ReentryContext(runtime::HostContext& host) noexcept: _host { &host }
{
}

std::optional<std::span<std::byte>> ReentryContext::callerMemory(uint32_t index) noexcept
{
    if (_host != nullptr)
        return _host->callerMemory(index);
    auto const* const caller = static_cast<compiler::InstanceContext const*>(_state->typedHostFrame.caller);
    ISOLINE_PRECONDITION(caller != nullptr);
    auto host = runtime::HostContext { *_store, *recordOf(*_state).executor, caller->moduleInstance };
    return host.callerMemory(index);
}

runtime::Store const& ReentryContext::store() const noexcept
{
    if (_host != nullptr)
        return _host->store();
    return *_store;
}

std::expected<void, runtime::Abrupt> ReentryContext::invoke(runtime::FuncAddr function,
                                                            std::span<runtime::Value const> args,
                                                            std::span<runtime::Value> results) noexcept
{
    if (_host != nullptr)
    {
        // The callable's call closed the store to calls (runtime::TypedHostFunction::call()): a call back
        // through its context is the one it may make.
        auto const open = runtime::CallsInScope { *_host, runtime::CallsIn::Open };
        return _host->invoke(function, args, results);
    }
    if (!_checked)
        _checked.emplace(*_store, *_stack);
    return reenterChecked(*_state, _checked->borrowed, function, args, results);
}

bool ReentryContext::pinThrown(runtime::ExnAddr exception)
{
    Require(_state != nullptr);
    auto& store = *_store;
    if (!_checked)
        _checked.emplace(store, *_stack);
    auto const reference = runtime::Ref { .kind = runtime::RefKind::Exn,
                                          .heap = { .kind = binary::AbstractHeapType::Exn },
                                          .address = exception };
    return _checked->borrowed.pin(store.hostRoots(), reference, store.innermostRootScope()).has_value();
}

namespace
{
    /// A root scope opened on @p stack, the innermost of it, in a store with object types; none in one
    /// without.
    [[nodiscard]] std::optional<runtime::HostRootScope> rootScopeOf(runtime::Store& store,
                                                                    runtime::ExecutionContext& stack) noexcept
    {
        if (!store.hasObjectTypes())
            return std::nullopt;
        return std::optional<runtime::HostRootScope> { std::in_place,
                                                       store.hostRoots(),
                                                       stack.innermostRootScope() };
    }
} // namespace

ReentryContext::CheckedRoots::CheckedRoots(runtime::Store& store, runtime::ExecutionContext& stack) noexcept:
    scope { rootScopeOf(store, stack) }, borrowed { stack.innermostRootScope() }
{
}

void LaneRootSlotsDelete::operator()(LaneRootSlots* slots) const noexcept
{
    std::default_delete<LaneRootSlots> {}(slots);
}

LaneRootSlots::LaneRootSlots(CompiledCodeIndex const& index,
                             compiler::ExecutionState const& state,
                             runtime::NativeStackState const& stack) noexcept:
    _index { &index }, _state { &state }, _stack { &stack }
{
    for (auto const [position, slot]: core::views::enumerate(_inlineSlots))
        make(slot, static_cast<std::size_t>(position));
}

LaneRootSlots::~LaneRootSlots()
{
    auto const registered = [](LaneRootSlot const& slot) {
        return slot.link->state() == garbagecollection::RootSourceLinkState::Linked;
    };
    ISOLINE_INVARIANT(std::ranges::none_of(_inlineSlots, registered));
    for (auto const& chunk: _chunks)
        ISOLINE_INVARIANT(std::ranges::none_of(*chunk, registered));
}

void LaneRootSlots::make(LaneRootSlot& slot, std::size_t index) noexcept
{
    // The call at index begins with the stack's entries index + 1 (the invocation that called its callable
    // among them), and runs at the next depth.
    slot.roots.emplace(*_index, *_state, *_stack, static_cast<uint32_t>(index + 2));
    slot.link.emplace(*slot.roots);
}

bool LaneRootSlots::grow(std::size_t index) noexcept
{
    while (at(index) == nullptr)
    {
        auto chunk = std::unique_ptr<std::array<LaneRootSlot, ChunkSlots>> { new (
            std::nothrow) std::array<LaneRootSlot, ChunkSlots> {} };
        if (chunk == nullptr)
            return false;
        auto const first = InlineSlots + (_chunks.size() * ChunkSlots);
        for (auto const [position, slot]: core::views::enumerate(*chunk))
            make(slot, first + static_cast<std::size_t>(position));
        try
        {
            _chunks.push_back(std::move(chunk));
        }
        catch (std::bad_alloc const&)
        {
            return false;
        }
    }
    return true;
}

LaneRootSlot* ReentryLane::growRootSlots(runtime::ExecutionContext& context, std::size_t index) noexcept
{
    // A call back begins with its caller's invocation on the stack (entries is at least 1), and nests no
    // deeper than the stack may.
    ISOLINE_PRECONDITION(context._native.entries != 0 && index < context._nestingLimit);
    if (context._laneRoots == nullptr)
    {
        auto* const made = new (std::nothrow) LaneRootSlots { *_index, *_state, context._native };
        if (made == nullptr)
            return nullptr;
        context._laneRoots.reset(made);
    }
    if (!context._laneRoots->grow(index))
        return nullptr;
    return context._laneRoots->at(index);
}

runtime::Abrupt ReentryLane::abandon(ReentryEntry& entry) noexcept
{
    auto& state = *_state;
    auto const& native = entry._context->_native;
    auto const& limits = _store->_limits;
    ISOLINE_PRECONDITION(state.pending.kind != compiler::PendingKind::None);
    // The frames the trap exit dropped gave nothing back: the entry's values are what is charged again, and
    // the depth is the entry's, each net of what other stacks gained meanwhile. The steps are shared.
    state.stackValuesLeft = leftAfterOthers(
        entry._stackValues, native.foreignStackValues - entry._foreignValues, limits.maxStackValues);
    state.callDepthLeft = static_cast<uint32_t>(leftAfterOthers(
        entry._callDepth, native.foreignCallDepth - entry._foreignDepth, limits.maxCallDepth));
    auto abrupt = abruptOf(std::exchange(state.pending, compiler::PendingAbrupt {}), *_record);
    leave(entry);
    return abrupt;
}

void ReentryLane::prepare(CompiledModuleCode const& code) noexcept
{
    // A store's poll observer is its for good (Store's services): an observed store's lane is never
    // prepared, so that admits() need not ask (D13), as the outermost lane's is not (TypedLane::prepare()).
    if (_store->_pollObserver != nullptr || storeOutgrewHostScratch(*_record))
        return;
    code.synchronizeThisThread();
    _generation = _store->_callableGeneration;
}

runtime::TypedHostResult replayReentry(runtime::TypedHostFrame& frame,
                                       uint64_t cost,
                                       std::optional<runtime::Abrupt> abrupt) noexcept
{
    auto replayed = Replayed { .abrupt = abrupt };
    return frame.runContext(&frame, cost, &replayedBody, &replayed);
}

} // namespace isoline::execution
