// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>

// The switch dispatch of debug code: the loop of SwitchDispatch.cpp with the debug stop's case, apart from
// the production one, which that case would cost on every guest.

namespace isoline::interpreter
{

// The case of every row of Operations.def, the debug stop's too, defined outside the loop so that only the
// rows are inside it.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    case OperationId::Name:                                                                \
        flow = placedOperation<OperationId::Name, &OperationFamilyRow::inSwitch>(state);   \
        break;

Exit runSwitchDebug(State const& entry) noexcept
{
    // The registers in a local of the loop's own, as runSwitch() keeps them.
    auto state = entry;
    while (true)
    {
        auto flow = Flow::Continue;
        switch (static_cast<OperationId>(*state.pc))
        {
#include <isoline/interpreter/Operations.def>
        }
        if (flow != Flow::Continue) [[unlikely]]
            return exitWith(*state.context, state.stepsLeft, flow);
    }
}

#undef ISOLINE_INTERPRETER_OPERATION

} // namespace isoline::interpreter
