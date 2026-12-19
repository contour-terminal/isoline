// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/intermediate/MemoryStretches.hpp>

#include <cstdint>
#include <memory_resource>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/HeapAddresses.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>

namespace isoline::compiler::intermediate
{

bool endsStretch(StretchBoundary boundary, Operation operation) noexcept
{
    switch (boundary)
    {
        case StretchBoundary::MemoryMotion: return memoryMotionOf(operation) == MemoryMotion::MayMove;
        case StretchBoundary::Collection: return mayCollect(operation);
    }
    return true; // uncovered(stretch-boundary-without-case)
}

Stretch MemoryStretches::after(Function const& function,
                               uint32_t index,
                               Stretch current,
                               StretchBoundary boundary) noexcept
{
    if (endsStretch(boundary, function.instruction(index).operation))
        return Stretch { 1 } + index;
    return current;
}

MemoryStretches::MemoryStretches(Function const& function,
                                 ControlFlowGraph const& graph,
                                 InterruptionPoll& poll,
                                 std::pmr::memory_resource& memory,
                                 StretchBoundary boundary):
    _entries(function.blockCount(), UnreachedStretch, &memory)
{
    if (function.blockCount() == 0)
        return;
    auto worklist = std::pmr::vector<BlockId> { &memory };
    _entries[0] = 0;
    worklist.push_back(BlockId { 0 });
    while (!worklist.empty())
    {
        auto const block = worklist.back();
        worklist.pop_back();
        auto exit = _entries[std::to_underlying(block)];
        for (auto const index: function.block(block).instructions)
        {
            if (poll.take(1) == WalkControl::Stop)
                return;
            exit = after(function, index, exit, boundary);
        }
        for (auto const successor: graph.successors(block))
        {
            auto& entry = _entries[std::to_underlying(successor)];
            auto const merged = Stretch { 1 } + function.instructionCount() + std::to_underlying(successor);
            if (entry == exit || entry == merged)
                continue;
            entry = entry == UnreachedStretch ? exit : merged;
            worklist.push_back(successor);
        }
    }
}

} // namespace isoline::compiler::intermediate
