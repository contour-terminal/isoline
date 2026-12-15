// SPDX-License-Identifier: Apache-2.0
#pragma once

// How a function's frame is accounted for in the execution state's counts (the stack values and the call
// depth its lease leaves): charged at entry and given back at every exit, or only checked at entry. Only a
// stub, a callee or an unwinder reads those counts while a frame lives; a trap exit resets them to the
// invocation's own. So a function that runs no other code while its frame lives (a leaf: no call, no stub,
// no polled back edge, no throw) need not store its charge at all: the check traps CallStackExhausted exactly
// where the charge would, and no reader could tell the counts apart.

#include <algorithm>
#include <array>
#include <cstdint>
#include <ranges>
#include <span>
#include <utility>

#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/runtime/Interrupt.hpp>

namespace isoline::compiler::intermediate
{

/// How a function's prologue and exits account for its frame.
enum class FrameAccounting : uint8_t
{
    Charged,     ///< Charged at entry and given back at every exit: other code may read the counts meanwhile.
    CheckedOnly, ///< Checked at entry, never stored: no other code runs while the frame lives.
};

/// The operations that run other code although their effect is not Effect::Call: the tail calls, which enter
/// their callee, and the throws, whose stub unwinds.
inline constexpr auto ControlTransfersOut = std::to_array<Operation>({
    Operation::ReturnCall,
    Operation::ReturnCallIndirect,
    Operation::ReturnCallReference,
    Operation::Throw,
    Operation::ThrowReference,
});

/// Whether @p operation, with @p immediates, may run other code (a callee, a runtime stub) while its
/// function's frame lives: every call and stub call, every atomic (conservatively), a tail call or throw, and
/// every poll but the FunctionEntry one, whose slow path runs before the frame is charged.
[[nodiscard]] constexpr bool runsOtherCode(Operation operation, std::span<uint64_t const> immediates) noexcept
{
    switch (effectOf(operation))
    {
        case Effect::Call:
        case Effect::Atomic: return true;
        case Effect::Poll:
            return (operation == Operation::Poll || operation == Operation::PollStored)
                   && (immediates.empty()
                       || immediates[0] != uint64_t { std::to_underlying(runtime::PollSite::FunctionEntry) });
        case Effect::Control: return std::ranges::contains(ControlTransfersOut, operation);
        case Effect::Pure:
        case Effect::MayTrap:
        case Effect::ReadsMemory:
        case Effect::WritesMemory:
        case Effect::ReadsContext: return false;
    }
    return true; // uncovered(exhaustive-switch)
}

/// How @p function's frame is accounted for: CheckedOnly when none of its instructions runs other code
/// (runsOtherCode()), else Charged.
[[nodiscard]] inline FrameAccounting frameAccountingOf(Function const& function) noexcept
{
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        for (auto const index: function.block(BlockId { block }).instructions)
        {
            auto const& instruction = function.instruction(index);
            if (runsOtherCode(instruction.operation, function.immediates(instruction.immediates)))
                return FrameAccounting::Charged;
        }
    return FrameAccounting::CheckedOnly;
}

} // namespace isoline::compiler::intermediate
