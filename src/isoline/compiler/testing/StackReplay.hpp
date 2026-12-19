// SPDX-License-Identifier: Apache-2.0
#pragma once

// A prologue's records replayed through UnwindStackEffectTable for the whole of the stack they move, which a
// lowered frame's layout says independently: what holds every row of the table to the prologues the targets
// emit, the rows before the frame pointer is set included (frameBodyBytes() reads only those after it). Test
// support, linked into no shipped binary.

#include <cstdint>
#include <span>
#include <utility>

#include <isoline/compiler/FrameDescription.hpp>

namespace isoline::compiler::testing
{

/// How far @p records move the stack pointer down from the frame's entry, each by its
/// UnwindStackEffectTable row.
/// @param records A frame's prologue records, in prologue order.
/// @return The bytes they push and allocate.
[[nodiscard]] constexpr uint64_t prologueStackBytes(std::span<UnwindRecord const> records) noexcept
{
    constexpr auto WordBytes = uint64_t { 8 };
    auto moved = uint64_t { 0 };
    for (auto const& record: records)
    {
        switch (UnwindStackEffectTable[std::to_underlying(record.operation)].effect)
        {
            case StackEffect::None:
            case StackEffect::SetsFramePointer: break;
            case StackEffect::PushesWord: moved += WordBytes; break;
            case StackEffect::MovesBySize: moved += record.size; break;
        }
    }
    return moved;
}

} // namespace isoline::compiler::testing
