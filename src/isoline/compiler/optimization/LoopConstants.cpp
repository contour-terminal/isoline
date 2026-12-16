// SPDX-License-Identifier: Apache-2.0
#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <compare>
#include <cstdint>
#include <expected>
#include <limits>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

// Hoists the integer constants a loop defines out of it, so that a loop's body does not materialize them
// again on every iteration: an atomic's operand on arm64, whose LSE forms take no immediate, an x86 lock
// xadd's, a loop's step; and the interrupt flag's address, which its back edge's poll would otherwise load
// before it loads the flag. A constant is pure and depends on nothing, so it moves to the end of the block
// that immediately dominates its innermost loop's header, ahead of that block's terminator: outside the loop,
// and dominating every block of it, so every use stays dominated. Copies of one value moving to one block
// share the first, which takes one register for all of them; a constant that only edges pass on stays, as the
// edge copies it into its parameter's register anyway. One level per run: a constant of a nested
// loop leaves only the innermost loop around it, whose header then runs it once per iteration of its parent.
//
// A hoisted constant is live across the whole loop, so hoisting is limited by register pressure: a loop
// takes no more constants than keep its pressure within PassContext::loopRegisterBudget (the target's
// allocatable general registers less its margin, machine::TargetRow::loopRegisterMargin). Unlimited, a big
// loop spills what it hoisted, and shootout-ed25519's frame outgrew its limit. The pressure is the most
// general-register values live at once at any point of the loop (nested loops included), from an SSA
// liveness by path exploration: each value is walked back from its uses to its definition, so the work is
// the sum of the live ranges. Loops are decided innermost first, where a constant runs most often (a back
// edge's flag address in an inner loop runs once per inner iteration, its outer loop's once per outer one). A
// constant an inner loop hoists is live in its parent's body, and one hoisted out of an outer loop is live
// across its inner loops too, so a loop takes no more than its budget less its own pressure and the most any
// of its inner loops hoisted into its body, nor more than the room every inner loop has left.
//
// A loop that makes a call (Effect::Call, its nested loops' included) takes none: a constant live across a
// call is in a callee-saved register, saved and restored around the function, or spilled and reloaded after
// each call, which costs what materializing it again would have. shootout-ackermann's recursion, a loop
// around a call once its tail call is one, ran 12 % more instructions with its constants hoisted.
//
// The liveness is the product of values and the blocks they are live across, which a function's compile
// reservation, linear in its body, does not bound; liveness proper charges its entries (ILiveInCharge). This
// pass is an optimization: it runs only where the function has a loop, and gives up, hoisting nothing, once
// its live-in entries and the predecessors its walk pushes pass LiveInEntriesPerInstruction per instruction,
// which keeps it linear in the body (Hostile.liveInEntriesStayWithinTheReservation, whose 1'365 values live
// across 6'146 blocks, overran its reservation without either). The graph lists a block once per edge, so a
// br_table's 65'520 labels to one edge block are as many entries; the walk and the scan take each neighbour
// once (DistinctNeighbours), or 50'000 values live across such a table would push 3 × 10⁹ predecessors
// (Hostile.hostileShapesStayWithinTheBudget.locals_across_a_switch).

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
    /// What becomes of a second copy of a moved operation that moves to the same block.
    enum class Copies : uint8_t
    {
        /// The first of each value is moved and the others of that value use it: an integer constant, whose
        /// copies of one value need one register, however many the loop materializes.
        ByValue,
        Shared, ///< The first is kept and the others' uses use it: every copy is the same value.
    };

    /// What reads a value, the strongest of its readers: none, terminators alone (an edge passing it on, a
    /// branch's condition), or an instruction that computes with it.
    enum class Readers : uint8_t
    {
        None,
        EdgesOnly,
        Computing,
    };

    /// One operation the pass moves, the round it is taken in (a loop's allowance goes to the earlier rounds
    /// first), and what becomes of its copies.
    struct LoopConstantRow
    {
        Operation operation; ///< The operation.
        uint8_t round;       ///< Its round.
        Copies copies;       ///< Its copies.
    };

    /// The operations the pass moves. The interrupt flag's address, the same for the whole of an execution
    /// (Operations.def), first: hoisted, it saves its back edge's poll a load every iteration, where an
    /// integer constant often encodes as its user's immediate anyway. A loop polls once per back edge, and an
    /// observer adds an atomic's polls: one address per block they move to serves them all, in one register.
    constexpr auto LoopConstantTable = std::to_array<LoopConstantRow>({
        { .operation = Operation::I32Const, .round = 1, .copies = Copies::ByValue },
        { .operation = Operation::I64Const, .round = 1, .copies = Copies::ByValue },
        { .operation = Operation::InterruptFlagAddress, .round = 0, .copies = Copies::Shared },
    });

    static_assert(intermediate::isInOperationOrder(LoopConstantTable, &LoopConstantRow::operation),
                  "LoopConstantTable must follow Operations.def's order");

    static_assert(
        std::ranges::count(LoopConstantTable, Copies::Shared, &LoopConstantRow::copies) == 1,
        "hoistLoopConstants keeps one shared value per block: a second shared operation needs one per "
        "operation");

    static_assert(std::ranges::none_of(LoopConstantTable,
                                       [](LoopConstantRow const& row) {
                                           return row.copies == Copies::ByValue
                                                  && std::ranges::any_of(
                                                      LoopConstantTable,
                                                      [&row](LoopConstantRow const& other) {
                                                          return other.copies == Copies::Shared
                                                                 && other.round == row.round;
                                                      });
                                       }),
                  "Taking::take() pays for a shared value from the allowance its block was let in with: no "
                  "operation taken "
                  "by value may share its round, and spend that allowance first");

    /// How many rounds the pass takes constants in.
    constexpr auto LoopConstantRounds = uint8_t { 2 };

    /// The row of @p operation; none if the pass moves no such operation.
    [[nodiscard]] constexpr LoopConstantRow const* loopConstantRowOf(Operation operation) noexcept
    {
        auto const row = std::ranges::find(LoopConstantTable, operation, &LoopConstantRow::operation);
        return row == LoopConstantTable.end() ? nullptr : &*row;
    }

    /// Whether a value of @p type takes a general register: what the budget counts.
    [[nodiscard]] constexpr bool takesGeneralRegister(Type type) noexcept
    {
        return type != Type::F32 && type != Type::F64;
    }

    /// The pressure of a loop that makes a call: more than any budget.
    inline constexpr auto CallingLoopPressure = std::numeric_limits<uint32_t>::max();

    /// The live-in entries the pressure may record, with the predecessors its walk pushes, per instruction of
    /// the function before the pass gives up: what keeps its memory and its time linear in the body. Every
    /// entry but a use's own block was pushed, so the entries stay within half of it and the uses, where
    /// four per instruction bounded them before the pushes were counted.
    inline constexpr auto LiveInEntriesPerInstruction = uint64_t { 8 };

    /// Every reachable block's reachable neighbours in one direction, each once, in the order the graph first
    /// names them: the graph names a block once per edge (a br_table's labels).
    class DistinctNeighbours
    {
      public:
        /// The neighbours @p neighboursOf names, made in O(blocks + edges).
        /// @param graph The graph.
        /// @param tree Its dominator tree, which knows what is reachable.
        /// @param neighboursOf A block's neighbours in @p graph, in one direction, repeats included.
        /// @param memory What it allocates from.
        /// @param poll Stepped by the blocks and edges walked.
        /// @return The neighbours; or the cancellation.
        template <typename NeighboursOf>
        [[nodiscard]] static std::expected<DistinctNeighbours, CompileError> of(
            intermediate::ControlFlowGraph const& graph,
            intermediate::DominatorTree const& tree,
            NeighboursOf const& neighboursOf,
            std::pmr::memory_resource& memory,
            CancellationPoll& poll)
        {
            auto neighbours = DistinctNeighbours { graph.blockCount(), memory };
            // Per block, the block whose list last took it, so that no list needs clearing.
            auto takenBy = std::pmr::vector<uint32_t>(graph.blockCount(), Unnumbered, &memory);
            for (auto const index: std::views::iota(uint32_t { 0 }, graph.blockCount()))
            {
                auto const named = neighboursOf(graph, BlockId { index });
                if (tree.isReachable(BlockId { index }))
                    for (auto const neighbour: named)
                        if (tree.isReachable(neighbour) && takenBy[std::to_underlying(neighbour)] != index)
                        {
                            takenBy[std::to_underlying(neighbour)] = index;
                            neighbours._blocks.push_back(neighbour);
                        }
                neighbours._begins.push_back(static_cast<uint32_t>(neighbours._blocks.size()));
                if (auto stepped = poll.step(1 + named.size()); !stepped)
                    return std::unexpected { stepped.error() };
            }
            return neighbours;
        }

        /// The neighbours of @p block, each once; none for an unreachable block.
        [[nodiscard]] std::span<BlockId const> of(BlockId block) const noexcept
        {
            auto const index = std::to_underlying(block);
            return std::span { _blocks }.subspan(_begins[index], _begins[index + 1] - _begins[index]);
        }

      private:
        DistinctNeighbours(uint32_t blockCount, std::pmr::memory_resource& memory):
            _begins { &memory }, _blocks { &memory }
        {
            _begins.reserve(std::size_t { blockCount } + 1);
            _begins.push_back(0);
        }

        std::pmr::vector<uint32_t> _begins; ///< Block b's neighbours are _blocks[_begins[b], _begins[b + 1]).
        std::pmr::vector<BlockId> _blocks;  ///< Every block's neighbours, block after block.
    };

    /// Whether the pressure was measured, or the function is too large for it (LiveInEntriesPerInstruction).
    enum class Measurement : uint8_t
    {
        Complete, ///< Every loop's pressure is known.
        TooLarge, ///< Its live-in entries passed the limit: nothing is known.
    };

    /// The general-register pressure of every loop, by its header: the most such values live at once at any
    /// point of its blocks, nested loops' included; CallingLoopPressure where one of them makes a call.
    class LoopPressure
    {
      public:
        LoopPressure(Function const& function,
                     DistinctNeighbours const& predecessors,
                     DistinctNeighbours const& successors,
                     intermediate::DominatorTree const& tree,
                     std::pmr::memory_resource& memory):
            _function { &function },
            _predecessors { &predecessors },
            _successors { &successors },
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
        /// @return Whether it is known; or the cancellation.
        [[nodiscard]] std::expected<Measurement, CompileError> compute(intermediate::LoopNesting const& loops,
                                                                       CancellationPoll& poll)
        {
            return defineValues(poll)
                .and_then([&] { return walkUses(poll); })
                .and_then([&](Measurement walked) {
                    return walked == Measurement::TooLarge
                               ? std::expected<Measurement, CompileError> { walked }
                               : measureBlocks(loops, poll).transform([] { return Measurement::Complete; });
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
        /// adding it to the live-in set of every block on the way, up to LiveInEntriesPerInstruction entries
        /// and pushes per instruction.
        [[nodiscard]] std::expected<Measurement, CompileError> walkUses(CancellationPoll& poll)
        {
            auto const limit = LiveInEntriesPerInstruction * _function->instructionCount();
            auto entries = uint64_t { 0 };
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
                auto walked = uint64_t { 0 };
                while (!work.empty())
                {
                    auto const block = work.back();
                    work.pop_back();
                    if (block == definedIn || markedFor[block] == value)
                        continue;
                    markedFor[block] = value;
                    auto const predecessors = _predecessors->of(BlockId { block });
                    entries += 1 + predecessors.size();
                    if (entries > limit)
                        return Measurement::TooLarge;
                    _liveIn[block].push_back(ValueId { value });
                    walked += 1 + predecessors.size();
                    for (auto const predecessor: predecessors)
                        work.push_back(std::to_underlying(predecessor));
                }
                if (auto stepped = poll.step(1 + walked); !stepped)
                    return std::unexpected { stepped.error() };
            }
            return Measurement::Complete;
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
                // What it scans of its successors is what the walk pushed into it from them, which it
                // charged.
                auto scanned = uint64_t { 0 };
                for (auto const successor: _successors->of(block))
                {
                    auto const& successorLiveIn = _liveIn[std::to_underlying(successor)];
                    std::ranges::for_each(successorLiveIn, enliven);
                    scanned += successorLiveIn.size();
                }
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
                if (auto stepped = poll.step(1 + scanned + _function->block(block).instructions.size());
                    !stepped)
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
        DistinctNeighbours const* _predecessors;
        DistinctNeighbours const* _successors;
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

    /// The constants taken out of the loops, and what becomes of each: moved, or, a second copy of the
    /// Copies::Shared operation to the same block, replaced by the first.
    class Taking
    {
      public:
        Taking(Function const& function, std::pmr::memory_resource& memory):
            _function { &function },
            _hoists { &memory },
            _keptByValue { &memory },
            _sharedAt(function.blockCount(), ValueId { Unnumbered }, &memory),
            _paidShared(function.blockCount(), Payment::Unpaid, &memory),
            _substitution { function.valueCount(), memory }
        {
        }

        /// Whether the loop @p header heads may take anything more on an allowance of @p left.
        [[nodiscard]] bool takesMore(BlockId header, uint32_t left) const noexcept
        {
            return left != 0 || _paidShared[std::to_underlying(header)] == Payment::Paid;
        }

        /// Takes @p instruction, of a block of the loop @p header heads, out of it in @p round, to @p target,
        /// if its allowance @p left has room.
        /// @return Whether it was taken: its block no longer lists it.
        [[nodiscard]] bool take(
            uint32_t instruction, uint8_t round, BlockId header, BlockId target, uint32_t& left)
        {
            auto const& taken = _function->instruction(instruction);
            auto const* const row = loopConstantRowOf(taken.operation);
            if (row == nullptr || row->round != round)
                return false;
            if (row->copies == Copies::ByValue)
                return takeByValue(instruction, target, left);
            // A loop pays one register for a shared value live across it, however many copies it had.
            auto& paid = _paidShared[std::to_underlying(header)];
            if (paid == Payment::Unpaid)
            {
                // takesMore() let the block in with room, and nothing of a shared operation's round spends
                // the allowance before its first copy pays (LoopConstantTable).
                Require(left != 0);
                --left;
            }
            paid = Payment::Paid;
            auto const value = _function->operands(taken.results).front();
            if (auto& shared = _sharedAt[std::to_underlying(target)]; shared != ValueId { Unnumbered })
                _substitution.replace(value, shared);
            else
            {
                shared = value;
                _hoists.push_back(Hoist { .to = target, .instruction = instruction });
            }
            return true;
        }

        /// Takes the constant @p instruction to @p target: a copy of a value already moved there uses that
        /// one, at no cost to the allowance @p left; the first of its value is moved if the allowance has
        /// room.
        /// @return Whether it was taken.
        [[nodiscard]] bool takeByValue(uint32_t instruction, BlockId target, uint32_t& left)
        {
            auto const& taken = _function->instruction(instruction);
            auto const value = _function->operands(taken.results).front();
            auto const key = ConstantKey { .target = std::to_underlying(target),
                                           .operation = taken.operation,
                                           .bits = _function->immediates(taken.immediates).front() };
            if (auto const kept = _keptByValue.find(key); kept != _keptByValue.end())
            {
                _substitution.replace(value, kept->second);
                return true;
            }
            if (left == 0)
                return false;
            --left;
            _keptByValue.emplace(key, value);
            _hoists.push_back(Hoist { .to = target, .instruction = instruction });
            return true;
        }

        /// Places every moved constant ahead of its target's terminator, which is all an insertion there
        /// shifts, and points every use of a replaced copy at the copy kept.
        /// @return How many it moved.
        std::size_t place(Function& function)
        {
            for (auto const& hoist: _hoists)
            {
                auto& to = function.block(hoist.to).instructions;
                to.insert(to.end() - 1, hoist.instruction);
            }
            _substitution.applyTo(function);
            return _hoists.size();
        }

      private:
        /// Whether a loop's allowance paid for the shared value live across it.
        enum class Payment : uint8_t
        {
            Unpaid,
            Paid,
        };

        /// A moved constant's value at its target: what its copies there share (Copies::ByValue).
        struct ConstantKey
        {
            uint32_t target = 0;                       ///< The block it moves to.
            Operation operation = Operation::I32Const; ///< Its operation.
            uint64_t bits = 0;                         ///< Its value.

            /// The order of the map: by target, operation, then value.
            [[nodiscard]] constexpr auto operator<=>(ConstantKey const&) const noexcept = default;
        };

        Function const* _function;
        std::pmr::vector<Hoist> _hoists;
        std::pmr::map<ConstantKey, ValueId> _keptByValue; ///< The first copy of each value at each target.
        std::pmr::vector<ValueId> _sharedAt;              ///< Per target, the value of its kept shared copy.
        std::pmr::vector<Payment> _paidShared; ///< Per header, whether its loop paid for the shared value.
        Substitution _substitution;            ///< The copies replaced by the one kept.
    };
    /// What reads each value of @p function (Readers): a constant that only edges pass on stays, since an
    /// edge copies it into its parameter's register whether it is hoisted or not, and a hoisted copy costs a
    /// move where the constant cost one materialization.
    [[nodiscard]] std::pmr::vector<Readers> readersOf(Function const& function,
                                                      std::pmr::memory_resource& memory)
    {
        auto readers = std::pmr::vector<Readers>(function.valueCount(), Readers::None, &memory);
        for (auto const index: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const instruction: function.block(BlockId { index }).instructions)
            {
                auto const& read = function.instruction(instruction);
                auto const reader =
                    intermediate::isTerminator(read.operation) ? Readers::EdgesOnly : Readers::Computing;
                for (auto const operand: function.operands(read.operands))
                    readers[std::to_underlying(operand)] =
                        std::max(readers[std::to_underlying(operand)], reader);
            }
        return readers;
    }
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
    auto const blockCount = function.blockCount();
    auto const hasLoop =
        std::ranges::any_of(std::views::iota(uint32_t { 0 }, blockCount),
                            [&](uint32_t index) { return loops->isHeader(BlockId { index }); });
    if (!hasLoop)
        return {};
    auto poll = CancellationPoll { context };
    auto const predecessors = DistinctNeighbours::of(
        graph,
        *tree,
        [](intermediate::ControlFlowGraph const& of, BlockId block) { return of.predecessors(block); },
        context.memory,
        poll);
    if (!predecessors)
        return std::unexpected { predecessors.error() };
    auto const successors = DistinctNeighbours::of(
        graph,
        *tree,
        [](intermediate::ControlFlowGraph const& of, BlockId block) { return of.successors(block); },
        context.memory,
        poll);
    if (!successors)
        return std::unexpected { successors.error() };
    auto pressure = LoopPressure { function, *predecessors, *successors, *tree, context.memory };
    auto const measured = pressure.compute(*loops, poll);
    if (!measured)
        return std::unexpected { measured.error() };
    if (*measured == Measurement::TooLarge)
        return {};
    // Per header, how many constants its loop may take: innermost first, where they run most often. A loop
    // takes no more than its budget less its own pressure and what its inner loops hoisted into its body, nor
    // more than any inner loop has left, since what it hoists is live across them all.
    auto allowance = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto const unlimited = context.loopRegisterBudget;
    auto innerTaken = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto innerSlack = std::pmr::vector<uint32_t>(blockCount, unlimited, &context.memory);
    auto constantsOf = std::pmr::vector<uint32_t>(blockCount, 0, &context.memory);
    auto const readers = readersOf(function, context.memory);
    auto const isConstant = [&](uint32_t instruction) {
        auto const& constant = function.instruction(instruction);
        return loopConstantRowOf(constant.operation) != nullptr
               && std::ranges::none_of(function.operands(constant.results), [&](ValueId value) {
                      return readers[std::to_underlying(value)] == Readers::EdgesOnly;
                  });
    };
    for (auto const index: std::views::iota(uint32_t { 0 }, blockCount))
        if (auto const header = loops->innermostLoop(BlockId { index });
            header && tree->isReachable(BlockId { index }))
            constantsOf[std::to_underlying(*header)] += static_cast<uint32_t>(
                std::ranges::count_if(function.block(BlockId { index }).instructions, isConstant));
    auto const order = tree->reversePostorder();
    for (auto const header: order | std::views::reverse)
    {
        if (!loops->isHeader(header))
            continue;
        // Saturating: a calling loop's pressure is CallingLoopPressure.
        auto const own = pressure.of(header);
        auto const inner = innerTaken[std::to_underlying(header)];
        auto const ownRoom = own < context.loopRegisterBudget && inner < context.loopRegisterBudget - own
                                 ? context.loopRegisterBudget - own - inner
                                 : 0;
        auto const room = std::min(ownRoom, innerSlack[std::to_underlying(header)]);
        auto const taken = std::min(room, constantsOf[std::to_underlying(header)]);
        allowance[std::to_underlying(header)] = taken;
        if (auto const parent = loops->parentLoop(header))
        {
            auto& parentTaken = innerTaken[std::to_underlying(*parent)];
            parentTaken = std::max(parentTaken, taken);
            auto& parentSlack = innerSlack[std::to_underlying(*parent)];
            parentSlack = std::min(parentSlack, room - taken);
        }
    }
    auto taking = Taking { function, context.memory };
    // Every loop block's constants taken out first, round by round (LoopConstantTable), then placed: a target
    // in an outer loop is not scanned again with what it received, whatever the order of the blocks.
    for (auto const round: std::views::iota(uint8_t { 0 }, LoopConstantRounds))
        for (auto const index: std::views::iota(uint32_t { 0 }, blockCount))
        {
            auto const block = BlockId { index };
            auto const header = loops->innermostLoop(block);
            if (!header || !tree->isReachable(block))
                continue;
            // A natural loop's header is dominated by its immediate dominator from outside the loop; the
            // entry, which none dominates, heads no loop (a jump back to it would need a predecessor before
            // the start).
            auto const target = tree->immediateDominator(*header);
            auto& left = allowance[std::to_underlying(*header)];
            if (!target || !taking.takesMore(*header, left))
                continue;
            auto& instructions = function.block(block).instructions;
            if (auto stepped = poll.step(instructions.size()); !stepped)
                return stepped;
            std::erase_if(instructions, [&](uint32_t instruction) {
                return isConstant(instruction) && taking.take(instruction, round, *header, *target, left);
            });
        }
    context.statistics.add(PassStatistic::LoopConstantsHoisted, taking.place(function));
    return {};
}

} // namespace isoline::compiler::optimization
