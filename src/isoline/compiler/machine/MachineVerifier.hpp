// SPDX-License-Identifier: Apache-2.0
#pragma once

// The machine verifier: what a selected function must be for the layers below selection to take it. Each
// register operand has the role and class its opcode's constraint row gives, and a fixed physical register
// where the row fixes one; a memory operand stands only where the row allows one, and where the row asks for
// a 16-byte-aligned one only if its alignment is proven (a constant-pool slot's, ConstantSlotBytes); every
// edge passes one argument of the right class per parameter of its target; no value is defined in two
// blocks; and every physical register read outside the entry block follows a definition of it in its block
// (physical registers are block-local). A failure is a compiler bug (in the selector, or a pass after it),
// refused as InternalVerificationFailed, never run.
// The layout's contiguity is checked by verifyContiguousLoops(), which linearize() and computeLiveIntervals()
// run.

#include <expected>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/Target.hpp>

namespace isoline::compiler::machine
{

/// Checks @p function against @p target's constraints and the machine function's rules.
/// @param function The function, as selection built it.
/// @param target The target whose opcodes it uses.
/// @return Nothing; or InternalVerificationFailed (pass "machine-verifier").
[[nodiscard]] std::expected<void, CompileError> verifyMachineFunction(MachineFunction const& function,
                                                                      ITarget const& target);

/// verifyMachineFunction(function, target), counting each instruction and its operands, and each edge and its
/// arguments, on @p poll.
/// @return Nothing; InternalVerificationFailed (pass "machine-verifier"); or Cancelled.
[[nodiscard]] std::expected<void, CompileError> verifyMachineFunction(MachineFunction const& function,
                                                                      ITarget const& target,
                                                                      CancellationPoll& poll);

/// Checks an allocated @p function against @p target's rows: its operands' roles, classes, fixed registers
/// and register subsets, every register its operands and moves name within the target's file (a Float one
/// it allocates), and its edges. The rules about virtual and physical registers' blocks are not checked:
/// allocation rewrote every operand to a physical register, across blocks by design.
/// @return Nothing; or InternalVerificationFailed (pass "machine-verifier").
[[nodiscard]] std::expected<void, CompileError> verifyAllocatedMachineFunction(
    MachineFunction const& function, ITarget const& target);

/// Checks that @p function, allocated but its operands not yet rewritten (the register allocator runs it
/// between its moves and its rewrite), keeps every safepoint's roots in their root cells as P5b Decision D16
/// has it: each root defined once and given a cell, the cell written in the gap right after an instruction's
/// definition of it (a parameter's by the store at its block's first gap, or by the moves of every edge that
/// delivers it, but an edge passing the parameter on to itself, which finds it there), and no move right
/// before a safepoint writing a root cell of its, but the store of a definition that comes right before it.
/// So a local is stored at its local.set or local.tee and the entry, an operand where it is made, and a
/// safepoint adds no stores.
/// @return Nothing; or InternalVerificationFailed (pass "machine-verifier").
[[nodiscard]] std::expected<void, CompileError> verifyRootCells(MachineFunction const& function);

} // namespace isoline::compiler::machine
