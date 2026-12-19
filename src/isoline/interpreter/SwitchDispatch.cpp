// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>

namespace isoline::interpreter
{

// The case of every row of Operations.def, defined outside the loop so that only the rows are inside it.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    case OperationId::Name:                                                                \
        flow = placedOperation<OperationId::Name, &OperationFamilyRow::inSwitch>(state);   \
        break;

Exit runSwitch(State const& entry) noexcept
{
    // The registers in a local of the loop's own, not the caller's State: through the reference Clang would
    // store pc to that memory and load pc and fp from it on every operation; a local's fields it keeps in
    // registers.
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
