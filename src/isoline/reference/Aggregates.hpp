// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <expected>
#include <vector>

#include <isoline/binary/Module.hpp>
#include <isoline/binary/Opcode.hpp>
#include <isoline/runtime/Store.hpp>
#include <isoline/runtime/Trap.hpp>
#include <isoline/runtime/Value.hpp>

// The reference interpreter's garbage collection instructions (P20 Task 12): structs, arrays, i31, casts and
// the conversions, written out plainly from the GC proposal's text, as the oracle every other engine is
// checked against. Objects live in the store's GC heap (runtime::Store::allocateStruct()), whose collector
// may move them at every allocation: an instruction allocates before it pops its operands, or moves them into
// a span of its own that it hands the allocation, so that every reference it holds is a root while the
// allocation collects (D18); it keeps no reference in a C++ local across an allocation.

namespace isoline::reference
{

/// Where execution goes after a GC instruction.
enum class AggregateFlow : uint8_t
{
    Next,   ///< On to the next instruction.
    Branch, ///< To the label the instruction's first immediate names: a br_on_cast that matched, or a
            ///< br_on_cast_fail that did not.
};

/// What a GC instruction works on: the store, the instance whose code it is, and the operand stack.
struct AggregateMachine
{
    runtime::Store& store;                   ///< The store holding the heap.
    runtime::ModuleInstance const& instance; ///< The instance whose code executes.
    /// The operand stack: a root source registered with the store (D18), so a collection the instruction's
    /// allocation runs rewrites the operands it has not popped yet in place.
    std::vector<runtime::Value>& operands;
};

/// Whether @p opcode is a GC instruction executeAggregate() executes: every instruction of the GC proposal.
/// @param opcode Any opcode.
/// @return Whether it is one.
[[nodiscard]] bool isAggregate(binary::Opcode opcode) noexcept;

/// Executes the GC instruction @p instruction, its operands on top of @p machine's operand stack, as the GC
/// proposal's execution rules say: it pops them and pushes its results.
///
/// Precondition (checked): isAggregate(), and the operands are of the types validation gave them.
/// @param machine The store, the instance and the operand stack.
/// @param instruction The instruction.
/// @return Where execution goes next; or its trap: a null reference, an index or a segment range out of
///         bounds, a failed cast, an allocation the heap has no room for (AllocationLimitExceeded), or a
///         poll's (Interrupted, StepLimitExceeded).
[[nodiscard]] std::expected<AggregateFlow, runtime::Trap> executeAggregate(
    AggregateMachine const& machine, binary::Instruction const& instruction);

} // namespace isoline::reference
