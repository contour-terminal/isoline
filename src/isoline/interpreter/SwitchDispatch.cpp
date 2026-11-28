// SPDX-License-Identifier: Apache-2.0
#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/PlacedOperation.hpp>

namespace isoline::interpreter
{

// The case of every row of Operations.def, defined outside the loop so that only the rows are inside it.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    case OperationId::Name: flow = placedOperation<OperationId::Name>(state); break;

Exit runSwitch(State state) noexcept
{
    while (true)
    {
        auto flow = Flow::Continue;
        switch (static_cast<OperationId>(*state.pc))
        {
#include <isoline/interpreter/Operations.def>
        }
        if (flow != Flow::Continue) [[unlikely]]
            return exitOf(flow);
    }
}

#undef ISOLINE_INTERPRETER_OPERATION

} // namespace isoline::interpreter
