// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <isoline/interpreter/AggregateOperations.hpp>
#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/Operations.hpp>

// The switch and threaded dispatches' cold families (SwitchPlacement::OutOfLine), in a translation unit of
// their own: their bodies stay out of the loops' frames and code.

namespace isoline::interpreter
{

template <OperationId Id>
Flow runOutOfLine(State& state) noexcept
{
    constexpr auto Family = familyRow(operationRow(Id).family);
    if constexpr (Family.inSwitch == SwitchPlacement::OutOfLine
                  || Family.inThreaded == SwitchPlacement::OutOfLine)
        return operation<Id>(state);
    else
        // The loops run every other operation inline (placedOperation()).
        core::unreachable(); // uncovered(inline-operation)
}

// The step of every row of Operations.def, instantiated here, where its body is: the loops see only the
// declaration (Backends.hpp), and call it.
#define ISOLINE_INTERPRETER_OPERATION(Name, Text, Form, Slots, Immediates, Family, Result) \
    template Flow runOutOfLine<OperationId::Name>(State & state) noexcept;
#include <isoline/interpreter/Operations.def>
#undef ISOLINE_INTERPRETER_OPERATION

} // namespace isoline::interpreter
