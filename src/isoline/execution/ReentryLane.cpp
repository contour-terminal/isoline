// SPDX-License-Identifier: Apache-2.0
#include <isoline/execution/ReentryLane.hpp>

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

std::optional<std::span<std::byte>> ReentryContext::callerMemory(uint32_t index) noexcept
{
    if (_host != nullptr)
        return _host->callerMemory(index);
    auto& record = recordOf(*_state);
    auto const* const caller = static_cast<compiler::InstanceContext const*>(_state->typedHostFrame.caller);
    ISOLINE_PRECONDITION(caller != nullptr);
    auto host = runtime::HostContext { *record.store, *record.executor, caller->moduleInstance };
    return host.callerMemory(index);
}

runtime::Store const& ReentryContext::store() const noexcept
{
    if (_host != nullptr)
        return _host->store();
    return *recordOf(*_state).store;
}

std::expected<void, runtime::Abrupt> ReentryContext::invoke(runtime::FuncAddr function,
                                                            std::span<runtime::Value const> args,
                                                            std::span<runtime::Value> results) noexcept
{
    if (_host != nullptr)
        return _host->invoke(function, args, results);
    auto& store = *recordOf(*_state).store;
    if (!_borrowed)
        _borrowed.emplace(store.innermostRootScope());
    return reenterChecked(*_state, *_borrowed, function, args, results);
}

bool ReentryContext::pinThrown(runtime::ExnAddr exception)
{
    ISOLINE_PRECONDITION(_state != nullptr);
    auto& store = *recordOf(*_state).store;
    if (!_borrowed)
        _borrowed.emplace(store.innermostRootScope());
    auto const reference = runtime::Ref { .kind = runtime::RefKind::Exn,
                                          .heap = { .kind = binary::AbstractHeapType::Exn },
                                          .address = exception };
    return _borrowed->pin(store.hostRoots(), reference, store.innermostRootScope()).has_value();
}

runtime::Abrupt ReentryLane::abandon(ReentryEntry& entry) noexcept
{
    auto& state = *_state;
    auto const& native = _store->_context->_native;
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
    if (storeOutgrewHostScratch(*_record))
        return;
    code.synchronizeThisThread();
    _generation = _store->_callableGeneration;
}

runtime::TypedHostResult replayReentry(runtime::TypedHostFrame& frame,
                                       uint64_t cost,
                                       std::optional<runtime::Abrupt> abrupt) noexcept
{
    auto replayed = Replayed { .abrupt = std::move(abrupt) };
    return frame.runContext(&frame, cost, &replayedBody, &replayed);
}

} // namespace isoline::execution
