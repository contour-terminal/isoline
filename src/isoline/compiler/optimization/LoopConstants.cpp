// SPDX-License-Identifier: Apache-2.0
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

// Hoists the integer constants a loop defines out of it, so that a loop's body does not materialize them
// again on every iteration: an atomic's operand on arm64, whose LSE forms take no immediate, an x86 lock
// xadd's, a loop's step. A constant is pure and depends on nothing, so it moves to the end of the block that
// immediately dominates its innermost loop's header, ahead of that block's terminator: outside the loop, and
// dominating every block of it, so every use stays dominated. One level per run: a constant of a nested loop
// leaves only the innermost loop around it, whose header then runs it once per iteration of its parent.

namespace isoline::compiler::optimization
{

using intermediate::BlockId;
using intermediate::Function;
using intermediate::Operation;

namespace
{
    /// Whether @p operation is an integer constant: what the pass moves.
    [[nodiscard]] constexpr bool isIntegerConstant(Operation operation) noexcept
    {
        return operation == Operation::I32Const || operation == Operation::I64Const;
    }

    /// A constant to move: the constant, and the block it moves to.
    struct Hoist
    {
        BlockId to;           ///< The block that immediately dominates its innermost loop's header.
        uint32_t instruction; ///< The constant.
    };
} // namespace

PassOutcome hoistLoopConstants(Function& function, PassContext& context)
{
    auto const graph = intermediate::controlFlowGraphOf(function, context.memory);
    auto const tree = intermediate::DominatorTree::of(graph, context.memory, context.interruption);
    auto const cancelled = std::unexpected { CompileError { .code = CompileErrorCode::Cancelled,
                                                            .function = context.codeIndex } };
    if (!tree)
        return cancelled;
    auto const loops = intermediate::LoopNesting::of(graph, *tree, context.memory, context.interruption);
    if (!loops)
        return cancelled;
    auto poll = CancellationPoll { context };
    auto hoists = std::pmr::vector<Hoist> { &context.memory };
    // Every loop block's constants taken out first, then placed: a target in an outer loop is not scanned
    // again with what it received, whatever the order of the blocks.
    for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
    {
        auto const block = BlockId { index };
        auto const header = loops->innermostLoop(block);
        if (!header || !tree->isReachable(block))
            continue;
        // A natural loop's header is dominated by its immediate dominator from outside the loop; the entry,
        // which none dominates, heads no loop (a jump back to it would need a predecessor before the start).
        auto const target = tree->immediateDominator(*header);
        if (!target)
            continue;
        auto& instructions = function.block(block).instructions;
        if (auto stepped = poll.step(instructions.size()); !stepped)
            return stepped;
        auto const isConstant = [&](uint32_t instruction) {
            return isIntegerConstant(function.instruction(instruction).operation);
        };
        for (auto const instruction: instructions | std::views::filter(isConstant))
            hoists.push_back(Hoist { .to = *target, .instruction = instruction });
        std::erase_if(instructions, isConstant);
    }
    // Each ahead of its target's terminator, which is all an insertion there shifts.
    for (auto const& hoist: hoists)
    {
        auto& to = function.block(hoist.to).instructions;
        to.insert(to.end() - 1, hoist.instruction);
    }
    context.statistics.add(PassStatistic::LoopConstantsHoisted, hoists.size());
    return {};
}

} // namespace isoline::compiler::optimization
