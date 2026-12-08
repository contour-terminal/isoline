// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <cstdint>
#include <limits>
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
//
// A hoisted constant is live across the whole loop, so hoisting is limited by register pressure: a loop
// takes no more constants than keep its pressure within PassContext::loopRegisterBudget (the target's
// allocatable general registers less its margin, machine::TargetRow::loopRegisterMargin). Unlimited, a big
// loop spills what it hoisted, and shootout-ed25519's frame outgrew its limit. The pressure is the most
// general-register values live at once at any point of the loop (nested loops included), from an SSA
// liveness by path exploration: each value is walked back from its uses to its definition, so the work is
// the sum of the live ranges. A constant hoisted out of an outer loop is live across its inner loops too, so
// loops are decided outermost first, each starting from what its parents already hoisted; an outer loop's
// pressure bounds its inner loops', so an outer loop's hoists never push an inner loop past the budget.
//
// A loop that makes a call (Effect::Call, its nested loops' included) takes none: a constant live across a
// call is in a callee-saved register, saved and restored around the function, or spilled and reloaded after
// each call, which costs what materializing it again would have. shootout-ackermann's recursion, a loop
// around a call once its tail call is one, ran 12 % more instructions with its constants hoisted.

namespace isoline::compiler::optimization
{

using intermediate::BlockId;
using intermediate::Function;
using intermediate::Operation;
using intermediate::Type;
using intermediate::Unnumbered;
using intermediate::ValueId;

namespace
{
    /// Whether @p operation is an integer constant: what the pass moves.
    [[nodiscard]] constexpr bool isIntegerConstant(Operation operation) noexcept
    {
        return operation == Operation::I32Const || operation == Operation::I64Const;
    }

    /// Whether a value of @p type takes a general register: what the budget counts.
    [[nodiscard]] constexpr bool takesGeneralRegister(Type type) noexcept
    {
        return type != Type::F32 && type != Type::F64;
    }

    /// The pressure of a loop that makes a call: more than any budget.
    inline constexpr auto CallingLoopPressure = std::numeric_limits<uint32_t>::max();

    /// The general-register pressure of every loop, by its header: the most such values live at once at any
    /// point of its blocks, nested loops' included; CallingLoopPressure where one of them makes a call.
    class LoopPressure
    {
      public:
        LoopPressure(Function const& function,
                     intermediate::ControlFlowGraph const& graph,
                     intermediate::DominatorTree const& tree,
                     std::pmr::memory_resource& memory):
            _function { &function },
            _graph { &graph },
            _tree { &tree },
            _definedIn(function.valueCount(), Unnumbered, &memory),
            _liveIn(function.blockCount(), std::pmr::vector<ValueId> { &memory }, &memory),
            _pressure(function.blockCount(), 0, &memory),
            _memory { &memory }
        {
        }

        /// Computes every loop's pressure.
        /// @param loops The function's loops.
        /// @param poll Stepped by the blocks, instructions and live-range blocks walked.
        [[nodiscard]] PassOutcome compute(intermediate::LoopNesting const& loops, CancellationPoll& poll)
        {
            return defineValues(poll).and_then([&] { return walkUses(poll); }).and_then([&] {
                return measureBlocks(loops, poll);
            });
        }

        /// The pressure of the loop @p header heads.
        [[nodiscard]] uint32_t of(BlockId header) const noexcept
        {
            return _pressure[std::to_underlying(header)];
        }

      private:
        /// Whether @p value is one the pressure counts.
        [[nodiscard]] bool counts(ValueId value) const noexcept
        {
            return takesGeneralRegister(_function->typeOf(value));
        }

        /// The instructions of @p block a pass has not removed.
        [[nodiscard]] auto liveInstructions(BlockId block) const
        {
            return _function->block(block).instructions | std::views::filter([this](uint32_t index) {
                       return _function->instruction(index).operation != Operation::Removed;
                   });
        }

        /// Per value, the block that defines it.
        [[nodiscard]] PassOutcome defineValues(CancellationPoll& poll)
        {
            for (auto const index: std::views::iota(uint32_t { 0 }, _function->blockCount()))
            {
                auto const block = BlockId { index };
                if (!_tree->isReachable(block))
                    continue;
                for (auto const parameter: _function->operands(_function->block(block).parameters))
                    _definedIn[std::to_underlying(parameter)] = index;
                for (auto const instruction: liveInstructions(block))
                    for (auto const result: _function->operands(_function->instruction(instruction).results))
                        _definedIn[std::to_underlying(result)] = index;
                if (auto stepped = poll.step(1 + _function->block(block).instructions.size()); !stepped)
                    return stepped;
            }
            return {};
        }

        /// Walks each counted value back from every block that uses it to the block that defines it,
        /// adding it to the live-in set of every block on the way.
        [[nodiscard]] PassOutcome walkUses(CancellationPoll& poll)
        {
            // The uses grouped by value (a counting sort), so that one value is walked at a time and a block
            // marked for it is recognized by the value it was last marked for.
            auto const valueCount = _function->valueCount();
            auto begins = std::pmr::vector<uint32_t>(std::size_t { valueCount } + 1, 0, _memory);
            auto const forEachUse = [&](auto const& visit) {
                for (auto const index: std::views::iota(uint32_t { 0 }, _function->blockCount()))
                {
                    if (!_tree->isReachable(BlockId { index }))
                        continue;
                    for (auto const instruction: liveInstructions(BlockId { index }))
                        for (auto const operand:
                             _function->operands(_function->instruction(instruction).operands))
                            if (counts(operand) && _definedIn[std::to_underlying(operand)] != index)
                                visit(operand, index);
                }
            };
            forEachUse([&](ValueId value, uint32_t) { ++begins[std::to_underlying(value) + 1]; });
            for (auto const index: std::views::iota(uint32_t { 0 }, valueCount))
                begins[index + 1] += begins[index];
            auto useBlocks = std::pmr::vector<uint32_t>(begins.back(), 0, _memory);
            auto filled = std::pmr::vector<uint32_t>(begins.begin(), begins.end() - 1, _memory);
            forEachUse([&](ValueId value, uint32_t block) {
                useBlocks[filled[std::to_underlying(value)]++] = block;
            });
            auto markedFor = std::pmr::vector<uint32_t>(_function->blockCount(), Unnumbered, _memory);
            auto work = std::pmr::vector<uint32_t> { _memory };
            for (auto const value: std::views::iota(uint32_t { 0 }, valueCount))
            {
                auto const definedIn = _definedIn[value];
                if (definedIn == Unnumbered)
                    continue;
                work.assign(useBlocks.begin() + begins[value], useBlocks.begin() + begins[value + 1]);
                auto walked = std::size_t { 0 };
                while (!work.empty())
                {
                    auto const block = work.back();
                    work.pop_back();
                    if (block == definedIn || markedFor[block] == value)
                        continue;
                    markedFor[block] = value;
                    _liveIn[block].push_back(ValueId { value });
                    ++walked;
                    for (auto const predecessor: _graph->predecessors(BlockId { block }))
                        if (_tree->isReachable(predecessor))
                            work.push_back(std::to_underlying(predecessor));
                }
                if (auto stepped = poll.step(1 + walked); !stepped)
                    return stepped;
            }
            return {};
        }

        /// Each loop block's peak, scanned backward from its live-out set, maximized into its loops.
        [[nodiscard]] PassOutcome measureBlocks(intermediate::LoopNesting const& loops,
                                                CancellationPoll& poll)
        {
            // Per value, the scan it is live in (1 + the block's index), so that a set needs no clearing.
            auto liveIn = std::pmr::vector<uint32_t>(_function->valueCount(), 0, _memory);
            for (auto const index: std::views::iota(uint32_t { 0 }, _function->blockCount()))
            {
                auto const block = BlockId { index };
                auto const header = loops.innermostLoop(block);
                if (!header || !_tree->isReachable(block))
                    continue;
                auto const scan = index + 1;
                auto live = uint32_t { 0 };
                auto const enliven = [&](ValueId value) {
                    if (counts(value) && liveIn[std::to_underlying(value)] != scan)
                    {
                        liveIn[std::to_underlying(value)] = scan;
                        ++live;
                    }
                };
                for (auto const successor: _graph->successors(block))
                    std::ranges::for_each(_liveIn[std::to_underlying(successor)], enliven);
                auto peak = live;
                for (auto const instruction: liveInstructions(block) | std::views::reverse)
                {
                    auto const& row = _function->instruction(instruction);
                    for (auto const result: _function->operands(row.results))
                        if (liveIn[std::to_underlying(result)] == scan)
                        {
                            liveIn[std::to_underlying(result)] = 0;
                            --live;
                        }
                    std::ranges::for_each(_function->operands(row.operands), enliven);
                    peak = intermediate::effectOf(row.operation) == intermediate::Effect::Call
                               ? CallingLoopPressure
                               : std::max(peak, live);
                }
                auto& pressure = _pressure[std::to_underlying(*header)];
                pressure = std::max(pressure, peak);
                if (auto stepped = poll.step(1 + _function->block(block).instructions.size()); !stepped)
                    return stepped;
            }
            // Inner loops into their parents: an inner header follows its parent's in reverse postorder.
            for (auto const header: _tree->reversePostorder() | std::views::reverse)
                if (loops.isHeader(header))
                    if (auto const parent = loops.parentLoop(header))
                    {
                        auto& outer = _pressure[std::to_underlying(*parent)];
                        outer = std::max(outer, _pressure[std::to_underlying(header)]);
                    }
            return {};
        }

        Function const* _function;
        intermediate::ControlFlowGraph const* _graph;
        intermediate::DominatorTree const* _tree;
        std::pmr::vector<uint32_t> _definedIn;               ///< Per value, its block; Unnumbered if none.
        std::pmr::vector<std::pmr::vector<ValueId>> _liveIn; ///< Per block, the counted values live into it.
        std::pmr::vector<uint32_t> _pressure;                ///< Per header, its loop's pressure.
        std::pmr::memory_resource* _memory;
    };

    /// A constant to move: the constant, and the block it moves to.
    struct Hoist
    {
        BlockId to;           ///< The block that immediately dominates its innermost loop's header.
        uint32_t instruction; ///< The constant.
    };
} // namespace

PassOutcome hoistLoopConstants(Function& function, PassContext& context)
{
    if (context.loopRegisterBudget == 0)
        return {};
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
    auto pressure = LoopPressure { function, graph, *tree, context.memory };
    if (auto computed = pressure.compute(*loops, poll); !computed)
        return computed;
    // Per header, how many constants its loop may still take: outermost first, each loop's budget less its
    // own pressure and what its parents hoisted across it.
    auto const blockCount = function.blockCount();
    auto allowance = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto hoistedAcross = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto constantsOf = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto const isConstant = [&](uint32_t instruction) {
        return isIntegerConstant(function.instruction(instruction).operation);
    };
    for (auto const index: std::views::iota(uint32_t { 0 }, blockCount))
        if (auto const header = loops->innermostLoop(BlockId { index });
            header && tree->isReachable(BlockId { index }))
            constantsOf[std::to_underlying(*header)] += static_cast<uint32_t>(
                std::ranges::count_if(function.block(BlockId { index }).instructions, isConstant));
    for (auto const header: tree->reversePostorder())
    {
        if (!loops->isHeader(header))
            continue;
        auto const parent = loops->parentLoop(header);
        auto const across = parent ? hoistedAcross[std::to_underlying(*parent)] : 0;
        // Saturating: a calling loop's pressure is CallingLoopPressure.
        auto const own = pressure.of(header);
        auto const room = own < context.loopRegisterBudget && across < context.loopRegisterBudget - own
                              ? context.loopRegisterBudget - own - across
                              : 0;
        auto const taken = std::min(room, constantsOf[std::to_underlying(header)]);
        allowance[std::to_underlying(header)] = taken;
        hoistedAcross[std::to_underlying(header)] = across + taken;
    }
    auto hoists = std::pmr::vector<Hoist> { &context.memory };
    // Every loop block's constants taken out first, then placed: a target in an outer loop is not scanned
    // again with what it received, whatever the order of the blocks.
    for (auto const index: std::views::iota(uint32_t { 0 }, blockCount))
    {
        auto const block = BlockId { index };
        auto const header = loops->innermostLoop(block);
        if (!header || !tree->isReachable(block))
            continue;
        // A natural loop's header is dominated by its immediate dominator from outside the loop; the entry,
        // which none dominates, heads no loop (a jump back to it would need a predecessor before the start).
        auto const target = tree->immediateDominator(*header);
        auto& left = allowance[std::to_underlying(*header)];
        if (!target || left == 0)
            continue;
        auto& instructions = function.block(block).instructions;
        if (auto stepped = poll.step(instructions.size()); !stepped)
            return stepped;
        auto const takes = [&](uint32_t instruction) {
            if (left == 0 || !isConstant(instruction))
                return false;
            --left;
            hoists.push_back(Hoist { .to = *target, .instruction = instruction });
            return true;
        };
        std::erase_if(instructions, takes);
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
