// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/intermediate/MemoryStretches.hpp>

#include <algorithm>
#include <cstddef>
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
    if (boundary == StretchBoundary::Collection)
    {
        collectionEntries(function, graph, poll, memory);
        return;
    }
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

void MemoryStretches::collectionEntries(Function const& function,
                                        ControlFlowGraph const& graph,
                                        InterruptionPoll& poll,
                                        std::pmr::memory_resource& memory)
{
    // Reverse postorder of the blocks the entry reaches: an iterative depth-first walk, each block's
    // successors pushed in order and the block listed once they are all done.
    auto order = std::pmr::vector<BlockId> { &memory };
    auto visited = std::pmr::vector<uint8_t>(function.blockCount(), 0, &memory);
    auto stack = std::pmr::vector<std::pair<BlockId, std::size_t>> { &memory };
    stack.emplace_back(BlockId { 0 }, 0);
    visited[0] = 1;
    while (!stack.empty())
    {
        auto& [block, next] = stack.back();
        auto const successors = graph.successors(block);
        if (next < successors.size())
        {
            auto const successor = successors[next++];
            if (visited[std::to_underlying(successor)] == 0)
            {
                visited[std::to_underlying(successor)] = 1;
                stack.emplace_back(successor, 0);
            }
            continue;
        }
        order.push_back(block);
        stack.pop_back();
    }
    std::ranges::reverse(order);
    // Rounds over that order until no exit changes. A block's entry is the meet of the exits of its
    // predecessors walked so far, and the function's entry edge into block 0: their stretch where all agree,
    // its own where two differ. Only a back edge's exit is unknown when its target is walked first, so each
    // entry starts from what its forward edges bring; one that changed more often than there are blocks
    // takes its own for good, which ends the rounds however the exits move.
    auto exits = std::pmr::vector<Stretch>(function.blockCount(), UnreachedStretch, &memory);
    auto changes = std::pmr::vector<uint32_t>(function.blockCount(), 0, &memory);
    for (auto changed = true; changed;)
    {
        changed = false;
        for (auto const block: order)
        {
            auto const index = std::to_underlying(block);
            auto const merged = Stretch { 1 } + function.instructionCount() + index;
            auto met = index == 0 ? Stretch { 0 } : UnreachedStretch;
            for (auto const predecessor: graph.predecessors(block))
            {
                auto const arriving = exits[std::to_underlying(predecessor)];
                if (arriving != UnreachedStretch)
                    met = met == UnreachedStretch || met == arriving ? arriving : merged;
            }
            if (changes[index] > function.blockCount())
                met = merged; // uncovered(rounds-backstop)
            if (met != _entries[index])
            {
                ++changes[index];
                _entries[index] = met;
            }
            auto exit = met;
            for (auto const instruction: function.block(block).instructions)
            {
                if (poll.take(1) == WalkControl::Stop)
                    return;
                exit = after(function, instruction, exit, StretchBoundary::Collection);
            }
            if (exit != exits[index])
            {
                exits[index] = exit;
                changed = true;
            }
        }
    }
}

} // namespace isoline::compiler::intermediate
