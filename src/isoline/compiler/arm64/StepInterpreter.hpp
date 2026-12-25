// SPDX-License-Identifier: Apache-2.0
#pragma once

// arm64's step interpreter (#528): a row of StepRows.def emitted through the Writer, each step that applies
// under the instruction's facts in order, each operand in the role its step gives it. A temporary and the
// result are created at the step that defines them, as the C++ the rows replaced created them; the
// instruction's operands are its own registers, which the caller passes. A Bind step makes the result a
// guarded address (IndexedAddress) rather than a register.

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include <isoline/compiler/arm64/Lowering.hpp>
#include <isoline/compiler/arm64/StepRows.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Steps.hpp>

namespace isoline::compiler::arm64
{

/// What the interpreter reads of the IR instruction whose row it emits.
struct StepInputs
{
    std::span<machine::VirtualRegister const> operands;      ///< Its operands' registers, Operand0 first.
    std::span<uint64_t const> immediates;                    ///< Its immediates.
    intermediate::Type resultType = intermediate::Type::I32; ///< Its result's type: a Result register's.
};

/// What a row's steps left: the register of each register slot they defined, and the guarded address a Bind
/// step made the result.
struct StepBindings
{
    /// Each register slot's register, by machine::Slot; none for a slot no step defined.
    std::array<std::optional<machine::VirtualRegister>, machine::SlotCount> registers {};
    std::optional<IndexedAddress> address {}; ///< The result as a guarded address, where a Bind step made it.
};

/// Emits @p steps through @p writer: each step that applies under @p facts, in order.
/// @param writer Where the steps are emitted.
/// @param steps A row's steps, well formed (machine::isWellFormed()).
/// @param facts What holds of the instruction, computed once before the first step.
/// @param inputs The instruction's operands, immediates and result type.
/// @return The registers the steps defined, and the result's guarded address if a Bind step made one.
[[nodiscard]] StepBindings emitSteps(Writer const& writer,
                                     std::span<machine::Step const> steps,
                                     machine::Facts facts,
                                     StepInputs const& inputs);

} // namespace isoline::compiler::arm64
