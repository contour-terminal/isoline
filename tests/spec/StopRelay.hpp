// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

#include "StateTrace.hpp"
#include <isoline/binary/Module.hpp>
#include <isoline/reference/ReferenceInterpreter.hpp>
#include <isoline/runtime/DebugHook.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>

namespace isoline::spectest
{

/// Tells an IStopObserver of every instruction a guest comes to, whichever engine runs it: the
/// reference interpreter's instruction observer, and the debugger of a store of debug code that asks for
/// every stop.
class StopRelay final: public reference::IInstructionObserver, public runtime::IDebugHook
{
  public:
    /// @param stops What it tells.
    /// @param store The guest's store, which may be constructed after this: it is first used at a stop.
    /// @param atStop What it does before it tells of a stop.
    StopRelay(IStopObserver& stops, runtime::Store& store, AtStop atStop = AtStop::Read) noexcept:
        _stops { stops }, _store { store }, _atStop { atStop }
    {
    }

    void before(runtime::IDebuggedInvocation& invocation, uint32_t depth) override
    {
        tell(invocation, depth);
    }

    void ended(runtime::IDebuggedInvocation const& invocation) noexcept override { _stops.ended(invocation); }

    [[nodiscard]] runtime::InstanceDebugState const* stateOf(runtime::ModuleInstance const& instance,
                                                             uint32_t /*address*/) override
    {
        // Every stop asks for the attention flag first, but reads the breakpoints' bits as well.
        auto instructions = std::size_t { 0 };
        for (auto const& function: instance.module->code)
            instructions += function.body.size();
        auto& bits = _breakpoints.emplace_back((instructions / 64) + 1);
        return &_states.emplace_back(
            runtime::InstanceDebugState { .attention = &_attention, .breakpoints = bits.data() });
    }

    void entered(runtime::IDebuggedInvocation& /*invocation*/) noexcept override {}

    [[nodiscard]] runtime::DebugVerdict left(runtime::IDebuggedInvocation& invocation) noexcept override
    {
        _stops.ended(invocation);
        return runtime::DebugVerdict::Continue;
    }

    [[nodiscard]] runtime::DebugVerdict onStop(runtime::IDebuggedInvocation& invocation,
                                               uint32_t depth) noexcept override
    {
        tell(invocation, depth);
        return runtime::DebugVerdict::Continue;
    }

    void onTrap(runtime::IDebuggedInvocation& /*invocation*/, runtime::Trap const& /*trap*/) noexcept override
    {
        _stops.trapped();
    }

  private:
    void tell(runtime::IDebuggedInvocation& invocation, uint32_t depth)
    {
        if (_atStop == AtStop::Collect)
            collectAtStop(_store);
        _stops.stopped(_store, invocation, depth);
    }

    IStopObserver& _stops;
    runtime::Store& _store;
    AtStop _atStop;
    std::atomic<uint32_t> _attention = 1;            ///< Every stop asks.
    std::deque<std::vector<uint64_t>> _breakpoints;  ///< One per instance; none is set.
    std::deque<runtime::InstanceDebugState> _states; ///< One per instance, where its stops read it.
};

} // namespace isoline::spectest
