// SPDX-License-Identifier: Apache-2.0
#pragma once

// The call instructions as rows: which callee each names, whether it returns to the instruction after it or
// is a tail call (P5b Decision D7), the operation it translates to, and whether it makes its module reload
// the InstanceContext register after every call. The translator reads a call's row instead of a case per
// opcode, so a tail call shares its call's checks and differs only in how it ends: the countdown stored,
// leaveFrame, then its terminator, where a call is followed by the context's reload.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <vector>

#include <isoline/binary/Opcode.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/machine/ContextReload.hpp>
#include <isoline/compiler/translation/BackEdgePolls.hpp>

namespace isoline::validate
{
class ValidatedModule;
} // namespace isoline::validate

namespace isoline::compiler::translation
{

/// Which callee a call instruction names.
enum class CalleeKind : uint8_t
{
    Function,  ///< A function of the function index space, by its immediate: a defined one or an import.
    Table,     ///< A table's element, by the index on the stack, checked against the type immediate.
    Reference, ///< A typed function reference on the stack.
};

/// How a call instruction ends.
enum class CallEnding : uint8_t
{
    Returns, ///< The callee returns to the instruction after it, whose context the caller reloads.
    /// A tail call: the caller's frame is released after every check of the callee, and the callee returns
    /// to the caller's caller. A terminator: nothing follows it.
    Tail,
};

/// When a call makes its module reload the InstanceContext register after every call
/// (machine::ContextReload, P5b Decision D6).
enum class ReloadCause : uint8_t
{
    Never, ///< It never leaves another instance's context behind: P5's calls, a same-module return_call.
    ImportedCallee, ///< When its callee is an import, which may be another instance's function.
    Always,         ///< Its callee may be any instance's: return_call_indirect, return_call_ref.
};

/// One call instruction.
struct CallFormRow
{
    binary::Opcode opcode;             ///< The instruction.
    CalleeKind callee;                 ///< Which callee it names.
    CallEnding ending;                 ///< Whether it returns or tail-calls.
    intermediate::Operation operation; ///< What it translates to: a call, or a tail call's terminator.
    intermediate::Operation onImport;  ///< What it translates to when it names an import (Function only).
    ReloadCause reload;                ///< Whether it makes its module reload the context.
    /// Whether its callee's entry poll is known to test the interrupt flag before it returns, so that the
    /// back edges it covers in a loop may leave the flag to it (BackEdgePolls.hpp).
    CalleeEntryPoll entryPoll;
};

/// Every call instruction, in Opcode order. P5's calls name no other instance's code but through a dispatched
/// call, which restores the context itself; only a tail call can return to its caller's caller with another
/// instance's context in the register.
inline constexpr auto CallFormTable = std::to_array<CallFormRow>({
    { .opcode = binary::Opcode::Call,
      .callee = CalleeKind::Function,
      .ending = CallEnding::Returns,
      .operation = intermediate::Operation::Call,
      .onImport = intermediate::Operation::CallImport,
      .reload = ReloadCause::Never,
      .entryPoll = CalleeEntryPoll::WhenDefined },
    { .opcode = binary::Opcode::CallIndirect,
      .callee = CalleeKind::Table,
      .ending = CallEnding::Returns,
      .operation = intermediate::Operation::CallIndirect,
      .onImport = intermediate::Operation::CallIndirect,
      .reload = ReloadCause::Never,
      .entryPoll = CalleeEntryPoll::Unknown },
    { .opcode = binary::Opcode::ReturnCall,
      .callee = CalleeKind::Function,
      .ending = CallEnding::Tail,
      .operation = intermediate::Operation::ReturnCall,
      .onImport = intermediate::Operation::ReturnCallImport,
      .reload = ReloadCause::ImportedCallee,
      .entryPoll = CalleeEntryPoll::Unknown },
    { .opcode = binary::Opcode::ReturnCallIndirect,
      .callee = CalleeKind::Table,
      .ending = CallEnding::Tail,
      .operation = intermediate::Operation::ReturnCallIndirect,
      .onImport = intermediate::Operation::ReturnCallIndirect,
      .reload = ReloadCause::Always,
      .entryPoll = CalleeEntryPoll::Unknown },
    { .opcode = binary::Opcode::CallRef,
      .callee = CalleeKind::Reference,
      .ending = CallEnding::Returns,
      .operation = intermediate::Operation::CallReference,
      .onImport = intermediate::Operation::CallReference,
      .reload = ReloadCause::Never,
      .entryPoll = CalleeEntryPoll::Unknown },
    { .opcode = binary::Opcode::ReturnCallRef,
      .callee = CalleeKind::Reference,
      .ending = CallEnding::Tail,
      .operation = intermediate::Operation::ReturnCallReference,
      .onImport = intermediate::Operation::ReturnCallReference,
      .reload = ReloadCause::Always,
      .entryPoll = CalleeEntryPoll::Unknown },
});

static_assert(
    [] {
        for (auto const index: std::views::iota(std::size_t { 1 }, CallFormTable.size()))
            if (CallFormTable[index - 1].opcode >= CallFormTable[index].opcode)
                return false;
        // A tail call ends its block; a call does not, and only a tail call may leave another context behind.
        return std::ranges::all_of(CallFormTable, [](CallFormRow const& row) {
            auto const isTail = row.ending == CallEnding::Tail;
            return intermediate::isTerminator(row.operation) == isTail
                   && intermediate::isTerminator(row.onImport) == isTail
                   && (isTail || row.reload == ReloadCause::Never)
                   && (!isTail || row.reload == ReloadCause::Always
                       || (row.callee == CalleeKind::Function && row.reload == ReloadCause::ImportedCallee))
                   && (row.callee == CalleeKind::Function || row.operation == row.onImport)
                   && (row.entryPoll == CalleeEntryPoll::Unknown
                       || (row.callee == CalleeKind::Function && !isTail));
        });
    }(),
    "CallFormTable must hold one row per call instruction, in Opcode order, a tail call's operation a "
    "terminator, one that always keeps the context naming one of the module's functions, and only a "
    "returning call of a named function guaranteeing its callee's entry poll");

/// The row of @p opcode in CallFormTable; none when it is no call.
/// @param opcode The instruction.
/// @return Its row.
[[nodiscard]] constexpr std::optional<CallFormRow> callFormOf(binary::Opcode opcode) noexcept
{
    auto const found = std::ranges::find(CallFormTable, opcode, &CallFormRow::opcode);
    if (found == CallFormTable.end())
        return std::nullopt;
    return *found;
}

/// The instructions besides the calls that make their module keep its InstanceContext in its frames' context
/// slot (P5b Decision D6): try_table, whose frames the unwinder matches catch clauses in through the instance
/// it reads from that slot (execution::unwind()).
inline constexpr auto ContextSlotReaders = std::to_array({ binary::Opcode::TryTable });

/// Whether @p module's functions reload the InstanceContext register after every call (P5b Decisions D6 and
/// D7): AfterEveryCall when any body holds a call whose row's ReloadCause says so (return_call_indirect,
/// return_call_ref, or a return_call of an import), or an instruction of ContextSlotReaders, dead code
/// included; None otherwise, which keeps P5's code. One pass over the bodies, linear.
/// @param module The validated module.
/// @return Its ContextReload.
[[nodiscard]] machine::ContextReload contextReloadOf(validate::ValidatedModule const& module);

/// Per code index of @p module, whether its function returns with the InstanceContext register it was
/// entered with (machine::ContextOnReturn): MayDiffer for a body holding a call whose row's ReloadCause says
/// it may leave another instance's context behind (return_call_indirect, return_call_ref, a return_call of an
/// import), dead code included, and for every function that reaches one by direct return_calls of the
/// module's functions; Kept for every other. Its other calls restore the register (the context slot's reload,
/// RestoreInstanceContext, the host convention's callee-saved r14/x27), so they never make it MayDiffer.
/// Linear: one pass over the bodies, then one over the direct tail-call edges.
/// @param module The validated module.
/// @return One ContextOnReturn per function of its code section.
[[nodiscard]] std::vector<machine::ContextOnReturn> contextOnReturnOf(
    validate::ValidatedModule const& module);

} // namespace isoline::compiler::translation
