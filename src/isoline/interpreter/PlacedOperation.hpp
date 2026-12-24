// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <isoline/interpreter/Backends.hpp>
#include <isoline/interpreter/Code.hpp>
#include <isoline/interpreter/Context.hpp>
#include <isoline/interpreter/Operations.hpp>

// What the dispatches that run every operation in one function share, the switch loops (SwitchDispatch.cpp,
// SwitchDebugDispatch.cpp) and the threaded functions (ThreadedFunction.inc): each operation's step, its body
// inline, or a call out of line for a family whose row places it there (OperationFamilyTable's
// SwitchPlacement). Internal to the interpreter.

namespace isoline::interpreter
{

/// Runs operation @p Id at State::pc, from a loop that runs every operation in one function: its body inline,
/// or a call of runOutOfLine<Id>() for a family placed out of line (SwitchPlacement::OutOfLine).
/// @tparam Id The operation.
/// @tparam Placement The calling dispatch's column of OperationFamilyTable.
/// @param state The registers; pc is left at the operation that runs next.
/// @return Flow::Continue to go on, or how execution stops.
template <OperationId Id, SwitchPlacement OperationFamilyRow::* Placement>
[[nodiscard]] ISOLINE_INTERPRETER_BODY Flow placedOperation(State& state) noexcept
{
    if constexpr (familyRow(operationRow(Id).family).*Placement == SwitchPlacement::Inline)
        return operation<Id>(state);
    else
        return runStep(state, runOutOfLine<Id>);
}

} // namespace isoline::interpreter
