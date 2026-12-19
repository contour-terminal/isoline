// SPDX-License-Identifier: Apache-2.0
//
// Bounds-check elimination (basics): the two rules of intermediate/Guards.hpp, and nothing else. A check is
// removed only where a proof shows it can never trap and its clamp is kept or not needed:
//  (a) its index is a constant and its access ends within the memory's declared minimum, which every size the
//      memory can have reaches: it becomes inBoundsAddress, held to that minimum by the verifier;
//  (b) a check of the same memory and SSA index dominates it, covering its bytes (guardCovers()), and no
//      operation that may grow or move a memory (MemoryMotionTable) lies on any path between: it takes that
//      check's address, through guardAddress when it lies further on. The dominating check's select is the
//      clamp, and guardAddress keeps its 0.
// No range analysis: an index is proved only by a constant or by the very SSA value an earlier check took.
//
// Before both rules, the checks of one index and memory within a window of a block (instructions that only
// compute, load or check, or name the window's one step countdown to its trap sites (trapCountdown): no
// store, call, poll or other trap between) are widened into the first: it checks
// the bytes from the lowest offset of the window's checks to their furthest end, up to MaximumCheckSpan of
// them, and its own access moves on from there by guardAddress. A window's later checks then fall to rule
// (b). Where any check of the window would trap, the widened one traps instead, at the same trap code, with
// nothing observable between: the window holds no write and no other trap.
//
// Under guard pages both rules apply to the guards that rely on them (intermediate/Guards.hpp): rule (a) to
// checkMemoryIndex and unguardedAddress, which become inBoundsAddress and so no longer fault; rule (b) to a
// checkMemoryIndex that a dominating checkMemoryIndex of the same memory and index proved, whatever either's
// offset (the index is compared alone, and every offset lies within the guard): it becomes clampAddress
// under SpectreGuard::Enabled, its own offset on the dominating check's selected index (the index the
// dominating pointer's select left, 0 where that check trapped), or unguardedAddress under Disabled. Where
// the dominating one has the same offset too, and is at least as wide, the dominated one is removed and its
// access takes the dominating pointer itself, which is the same address and the same select; so does an
// unguardedAddress of a dominating one's memory, index and offset. One pointer for both accesses is what lets
// store forwarding see that they read the same bytes. A checkMemoryIndex never proves a checkMemory: it
// compares no end. A checkMemory proves the guard-page guard whose bytes it covered, as it proves a
// checkMemory: where a store that may tear kept its explicit check (runtime::StoreFaultAtomicity), the
// accesses it dominates take its pointer rather than their own, so that store forwarding sees one address.
// Where that check is checkMemoryContained, which selects nothing, it proves only the guards that need no
// select either (intermediate::PointerClamp): an unguardedAddress or another contained check, never a
// checkMemory or a checkMemoryIndex, whose select it could not stand in for.
//
// Rule (b)'s "no motion between" is intermediate/MemoryStretches.hpp's numbering, which the verifier holds
// every use of a guarded pointer to as well: the dominator-tree walk keeps, per index value, every check of
// the current stretch in scope that no earlier one covers, and a check reads the newest FactsReadPerIndex of
// them for one that covers it.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CompileError.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/intermediate/Function.hpp>
#include <isoline/compiler/intermediate/Guards.hpp>
#include <isoline/compiler/intermediate/Interruption.hpp>
#include <isoline/compiler/intermediate/MemoryStretches.hpp>
#include <isoline/compiler/intermediate/Operation.hpp>
#include <isoline/compiler/optimization/PassTable.hpp>
#include <isoline/compiler/optimization/Rewrite.hpp>

namespace isoline::compiler::optimization
{

namespace
{
    using intermediate::BlockId;
    using intermediate::Operation;
    using intermediate::Unnumbered;
    using intermediate::ValueId;

    using intermediate::Stretch;

    /// How many facts of one index a lookup reads, newest first: a bound on its work, so that the walk stays
    /// linear however many memories or widths one index is checked at. A fact past it is not found, and its
    /// check is kept.
    constexpr auto FactsReadPerIndex = 4U;

    /// A check that dominates the rest of its subtree within its stretch: what rule (b) proves by.
    struct Fact
    {
        uint64_t memory = 0;        ///< Its memory.
        Stretch stretch = 0;        ///< The stretch it was made in.
        ValueId address {};         ///< The address it returned, its select applied, if it has one.
        uint64_t offset = 0;        ///< Its static offset.
        uint64_t size = 0;          ///< Its width.
        uint32_t next = Unnumbered; ///< The fact of the same index it shadows; Unnumbered if none.
        /// The check it is: checkMemory (bytes covered; checkMemoryContained's too), checkMemoryIndex (the
        /// index below the bound, a proved one's clampAddress included) or unguardedAddress (no proof; only
        /// its address is shared).
        Operation check = Operation::CheckMemory;
        /// Whether its address carries a select: a checkMemoryContained's does not, so it proves only guards
        /// that need none (provesClampOf()).
        intermediate::PointerClamp clamp = intermediate::PointerClamp::Selected;
    };

    /// Whether a fact whose address carries @p factClamp may stand in for a guard of @p guardClamp: a fact
    /// with a select stands in for any guard, one without only for a guard that needs none either. The
    /// guard's address then lies within the same memory, index and end as the fact's, which the layout or
    /// the minimum contains by the same proof (intermediate/Guards.hpp).
    [[nodiscard]] constexpr bool provesClampOf(intermediate::PointerClamp factClamp,
                                               intermediate::PointerClamp guardClamp) noexcept
    {
        return factClamp == intermediate::PointerClamp::Selected
               || guardClamp != intermediate::PointerClamp::Selected;
    }

    /// What a block's walk changed, to undo when its subtree is done.
    struct Undo
    {
        ValueId index {};           ///< The index whose newest fact changed.
        uint32_t head = Unnumbered; ///< Its newest fact before.
    };

    /// One block of the explicit-stack walk of the dominator tree.
    struct Frame
    {
        BlockId block {};         ///< The block.
        uint32_t nextChild = 0;   ///< Its next child to walk, among its children.
        std::size_t undoMark = 0; ///< The undo log's size when the block was entered.
    };

    /// One run of the pass over one function.
    class Elimination
    {
      public:
        Elimination(intermediate::Function& function, PassContext& context):
            _function { function },
            _context { context },
            _memory { context.memory },
            _builder { function },
            _graph { intermediate::controlFlowGraphOf(function, context.memory) },
            _tree { _graph, context.memory },
            _definitions { definitionsOf(function, context.memory) },
            _walkPoll { &context.interruption },
            _stretches { function, _graph, _walkPoll, context.memory },
            _heads(function.valueCount(), Unnumbered, &context.memory),
            _facts(&context.memory),
            _undo(&context.memory),
            _substitution { function.valueCount(), context.memory },
            _cancellation { context }
        {
        }

        [[nodiscard]] PassOutcome run()
        {
            // The stretches' walk polls the cancellation as it goes; stopped, they are incomplete.
            if (_walkPoll.control() == intermediate::WalkControl::Stop)
                return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled,
                                                        .function = _context.codeIndex } };
            if (auto walked = walk(); !walked)
                return walked;
            if (!_substitution.isEmpty())
                _substitution.applyTo(_function);
            return {};
        }

      private:
        /// The children of every reachable block in the dominator tree, block after block:
        /// children[begins[b], begins[b + 1]).
        struct Children
        {
            std::pmr::vector<uint32_t> begins;
            std::pmr::vector<BlockId> blocks;
        };

        [[nodiscard]] Children childrenOf() const
        {
            auto const count = _function.blockCount();
            auto children = Children { .begins = std::pmr::vector<uint32_t>(count + 1, 0, &_memory),
                                       .blocks = std::pmr::vector<BlockId>(&_memory) };
            for (auto const block: _tree.reversePostorder())
                if (auto const parent = _tree.immediateDominator(block))
                    ++children.begins[std::to_underlying(*parent) + 1];
            for (auto const index: std::views::iota(uint32_t { 0 }, count))
                children.begins[index + 1] += children.begins[index];
            children.blocks.resize(children.begins[count]);
            auto cursors =
                std::pmr::vector<uint32_t>(children.begins.begin(), children.begins.end() - 1, &_memory);
            for (auto const block: _tree.reversePostorder())
                if (auto const parent = _tree.immediateDominator(block))
                    children.blocks[cursors[std::to_underlying(*parent)]++] = block;
            return children;
        }

        /// The walk: each block in dominator-tree preorder, its facts undone when its subtree is done.
        [[nodiscard]] PassOutcome walk()
        {
            auto const children = childrenOf();
            auto stack = std::pmr::vector<Frame> { &_memory };
            stack.push_back(Frame { .block = BlockId { 0 }, .undoMark = _undo.size() });
            if (auto visited = visit(BlockId { 0 }); !visited)
                return visited;
            while (!stack.empty())
            {
                auto& frame = stack.back();
                auto const parent = std::to_underlying(frame.block);
                if (children.begins[parent] + frame.nextChild < children.begins[parent + 1])
                {
                    auto const child = children.blocks[children.begins[parent] + frame.nextChild++];
                    stack.push_back(Frame { .block = child, .undoMark = _undo.size() });
                    if (auto visited = visit(child); !visited)
                        return visited;
                    continue;
                }
                while (_undo.size() > frame.undoMark)
                {
                    _heads[std::to_underlying(_undo.back().index)] = _undo.back().head;
                    _undo.pop_back();
                }
                stack.pop_back();
            }
            return {};
        }

        /// Applies both rules to the checks of @p block, in order.
        [[nodiscard]] PassOutcome visit(BlockId block)
        {
            auto stretch = _stretches.entryOf(block);
            for (auto const index: _function.block(block).instructions)
            {
                if (auto stepped = _cancellation.step(1); !stepped)
                    return stepped;
                if (auto const row = intermediate::strategyGuardRowOf(_function.instruction(index).operation))
                    (this->*EliminationRules[std::to_underlying(row->elimination)])(index, stretch);
                stretch = intermediate::MemoryStretches::after(_function, index, stretch);
            }
            return {};
        }

        /// Applies rule (a), else rule (b), to the checkMemory at @p index, made in @p stretch; records it as
        /// a fact when it stays.
        void eliminate(uint32_t index, Stretch stretch)
        {
            auto const& instruction = _function.instruction(index);
            auto const operands = _function.operands(instruction.operands);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const checked = operands[0];
            auto const base = operands[1];
            auto const memory = immediates[0];
            auto const offset = immediates[1];
            auto const size = immediates[2];
            auto const address = _function.operands(instruction.results)[0];
            // checkMemory's or checkMemoryContained's, read before a rewrite moves the instruction on.
            auto const clamp = intermediate::guardRowOf(instruction.operation)->clamp;
            if (auto const effective = provedByMinimum(checked, memory, offset, size))
            {
                rewrite(index,
                        Operation::InBoundsAddress,
                        std::array { base },
                        std::array { memory, *effective, size });
                _context.statistics.add(PassStatistic::ChecksProvedByMinimum);
                return;
            }
            if (takeCoveringCheck(index, stretch))
                return;
            // Kept: a fact for what it dominates, as no fact in scope covers it, whatever their reach.
            // Translation never emits an end past 2^64 - 1 (staticEndOverflows()).
            if (intermediate::staticEndOverflows(offset, size))
                return;
            record(checked,
                   Fact { .memory = memory,
                          .stretch = stretch,
                          .address = address,
                          .offset = offset,
                          .size = size,
                          .clamp = clamp });
        }

        /// Rule (a), else rule (b), to the checkMemoryIndex at @p index, made in @p stretch; records it as a
        /// fact when it stays. A dominating checkMemoryIndex proves its index below the bound, which every
        /// size the memory grows to keeps: its own address, clamped (clampAddress) or not (unguardedAddress).
        void eliminateIndexCheck(uint32_t index, Stretch stretch)
        {
            if (proveByMinimum(index))
                return;
            auto const& instruction = _function.instruction(index);
            auto const operands = _function.operands(instruction.operands);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const checked = operands[0];
            auto const memory = immediates[0];
            if (takeCoveringCheck(index, stretch)
                || shareAddress(index, stretch, Operation::CheckMemoryIndex))
                return;
            // Read before rewrite(), which may move the function's operand and immediate storage.
            auto const fact = Fact { .memory = memory,
                                     .stretch = stretch,
                                     .address = _function.operands(instruction.results)[0],
                                     .offset = immediates[1],
                                     .size = immediates[2],
                                     .check = Operation::CheckMemoryIndex };
            if (auto const dominating = factOf(checked, memory, stretch, Operation::CheckMemoryIndex))
            {
                auto const own = std::array { immediates[0], immediates[1], immediates[2] };
                // Under the Spectre guard it takes the dominating guard's selected index (clampAddress): no
                // compare and no select of its own.
                if (_context.config.spectre == SpectreGuard::Enabled)
                    rewrite(index,
                            Operation::ClampAddress,
                            std::array { operands[0], operands[1], dominating->address },
                            own);
                else
                    rewrite(index, Operation::UnguardedAddress, std::array { operands[0], operands[1] }, own);
                _context.statistics.add(PassStatistic::IndexChecksProvedByDominator);
            }
            // Kept or proved, its pointer is base + index + offset, 0 under misspeculation where the index
            // was past the end: what a later check of the same offset shares (shareAddress()).
            record(checked, fact);
        }

        /// Rule (a), else the address of a dominating unguardedAddress of the same memory, index and offset,
        /// for the guard at @p index (StrategyElimination::MinimumOnly); records it as a fact when it stays.
        void proveMinimumOnly(uint32_t index, Stretch stretch)
        {
            if (proveByMinimum(index) || takeCoveringCheck(index, stretch)
                || shareAddress(index, stretch, Operation::UnguardedAddress))
                return;
            auto const& instruction = _function.instruction(index);
            auto const immediates = _function.immediates(instruction.immediates);
            record(_function.operands(instruction.operands)[0],
                   Fact { .memory = immediates[0],
                          .stretch = stretch,
                          .address = _function.operands(instruction.results)[0],
                          .offset = immediates[1],
                          .size = immediates[2],
                          .check = Operation::UnguardedAddress });
        }

        /// Rule (b) for the checkMemory or guard-page guard at @p index whose bytes a dominating checkMemory
        /// of the same memory and index in @p stretch covered: its access takes that check's pointer, at the
        /// same offset, else moved on by guardAddress, and the check's select is the clamp. A guard-page
        /// guard is covered where a store that may tear kept its explicit check
        /// (runtime::StoreFaultAtomicity): its access then no longer faults, and one pointer for the store
        /// and the accesses after it is what lets store forwarding see them. A check without a select
        /// (checkMemoryContained) covers only guards that need none (provesClampOf()).
        /// @return Whether it did.
        bool takeCoveringCheck(uint32_t index, Stretch stretch)
        {
            auto const& instruction = _function.instruction(index);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const covering = coveringFactOf(_function.operands(instruction.operands)[0],
                                                 immediates[0],
                                                 stretch,
                                                 immediates[1],
                                                 immediates[2],
                                                 intermediate::guardRowOf(instruction.operation)->clamp);
            if (!covering)
                return false;
            auto const& [fact, delta] = *covering;
            if (delta == 0)
            {
                _substitution.replace(_function.operands(instruction.results)[0], fact.address);
                _function.remove(index);
                _context.statistics.add(PassStatistic::ChecksSharingDominatingAddress);
                return true;
            }
            rewrite(index, Operation::GuardAddress, std::array { fact.address }, std::array { delta });
            _context.statistics.add(PassStatistic::ChecksMovedFromDominatingAddress);
            return true;
        }

        /// Rule (b) for a guard-page guard at @p index whose pointer a dominating @p check of the same
        /// memory, index and offset in @p stretch already computed: base + index + offset, and under
        /// SpectreGuard::Enabled its select already leaves 0 wherever this one's would (the index was
        /// compared with a bound no larger). The guard is removed, and its uses take that pointer. The
        /// dominating one is at least as wide, as the verifier holds every use of a guarded pointer to its
        /// guard's span.
        /// @return Whether it was.
        bool shareAddress(uint32_t index, Stretch stretch, Operation check)
        {
            auto const& instruction = _function.instruction(index);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const shared = factAt(_function.operands(instruction.operands)[0],
                                       immediates[0],
                                       stretch,
                                       check,
                                       immediates[1],
                                       immediates[2]);
            if (!shared)
                return false;
            _substitution.replace(_function.operands(instruction.results)[0], shared->address);
            _function.remove(index);
            _context.statistics.add(PassStatistic::ChecksSharingDominatingAddress);
            return true;
        }

        /// Per StrategyElimination, at its enumerator's index, the rule a guard of its rows is eliminated by.
        static constexpr auto EliminationRules = std::to_array<void (Elimination::*)(uint32_t, Stretch)>({
            &Elimination::eliminate,
            &Elimination::eliminateIndexCheck,
            &Elimination::proveMinimumOnly,
        });
        static_assert(
            EliminationRules.size()
                == std::size_t { std::to_underlying(intermediate::StrategyElimination::MinimumOnly) } + 1,
            "EliminationRules holds one rule per StrategyElimination");

        /// Rule (a) for a guard-page guard at @p index (checkMemoryIndex, unguardedAddress): a constant index
        /// whose access ends within the memory's declared minimum becomes inBoundsAddress.
        /// @return Whether it did.
        bool proveByMinimum(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const operands = _function.operands(instruction.operands);
            auto const immediates = _function.immediates(instruction.immediates);
            auto const memory = immediates[0];
            auto const size = immediates[2];
            auto const effective = provedByMinimum(operands[0], memory, immediates[1], size);
            if (!effective)
                return false;
            rewrite(index,
                    Operation::InBoundsAddress,
                    std::array { operands[1] },
                    std::array { memory, *effective, size });
            _context.statistics.add(PassStatistic::ChecksProvedByMinimum);
            return true;
        }

        /// Rule (a): the offset of the access when @p checked is a constant and the access ends within the
        /// memory's declared minimum (intermediate::guardMemoryAccess() against it); none otherwise.
        [[nodiscard]] std::optional<uint64_t> provedByMinimum(ValueId checked,
                                                              uint64_t memory,
                                                              uint64_t offset,
                                                              uint64_t size) const noexcept
        {
            auto const minimums = _context.memoryMinimumBytes;
            if (memory >= minimums.size())
                return std::nullopt;
            auto const bits = constantOf(_function, _definitions, checked);
            if (!bits)
                return std::nullopt;
            return intermediate::guardMemoryAccess(
                _function.typeOf(checked), *bits, offset, size, minimums[static_cast<std::size_t>(memory)]);
        }

        /// A checkMemory fact of @p checked for @p memory in @p stretch that covers the access of @p offset
        /// and @p size and gives a guard of @p clamp what it needs (provesClampOf()), the newest among the
        /// first FactsReadPerIndex, and how far into its address the access lies; the facts of a stretch are
        /// always the newest, so the first of another stretch ends the search.
        [[nodiscard]] std::optional<std::pair<Fact, uint64_t>> coveringFactOf(
            ValueId checked,
            uint64_t memory,
            Stretch stretch,
            uint64_t offset,
            uint64_t size,
            intermediate::PointerClamp clamp) const noexcept
        {
            auto position = _heads[std::to_underlying(checked)];
            for ([[maybe_unused]] auto const read: std::views::iota(0U, FactsReadPerIndex))
            {
                if (position == Unnumbered || _facts[position].stretch != stretch)
                    return std::nullopt;
                auto const& fact = _facts[position];
                if (fact.memory == memory && fact.check == Operation::CheckMemory
                    && provesClampOf(fact.clamp, clamp))
                    if (auto const delta = intermediate::guardCovers(fact.offset, fact.size, offset, size))
                        return std::pair { fact, *delta };
                position = fact.next;
            }
            return std::nullopt;
        }

        /// The newest fact of @p checked for @p memory made by a @p check in @p stretch, among the first
        /// FactsReadPerIndex; the facts of a stretch are always the newest, so the first of another stretch
        /// ends the search.
        [[nodiscard]] std::optional<Fact> factOf(ValueId checked,
                                                 uint64_t memory,
                                                 Stretch stretch,
                                                 Operation check) const noexcept
        {
            auto position = _heads[std::to_underlying(checked)];
            for ([[maybe_unused]] auto const read: std::views::iota(0U, FactsReadPerIndex))
            {
                if (position == Unnumbered || _facts[position].stretch != stretch)
                    return std::nullopt;
                if (_facts[position].memory == memory && _facts[position].check == check)
                    return _facts[position];
                position = _facts[position].next;
            }
            return std::nullopt;
        }

        /// The newest fact of @p checked for @p memory made by a @p check of @p offset and at least @p size
        /// bytes in @p stretch, among the first FactsReadPerIndex, as factOf() reads them.
        [[nodiscard]] std::optional<Fact> factAt(ValueId checked,
                                                 uint64_t memory,
                                                 Stretch stretch,
                                                 Operation check,
                                                 uint64_t offset,
                                                 uint64_t size) const noexcept
        {
            auto position = _heads[std::to_underlying(checked)];
            for ([[maybe_unused]] auto const read: std::views::iota(0U, FactsReadPerIndex))
            {
                if (position == Unnumbered || _facts[position].stretch != stretch)
                    return std::nullopt;
                auto const& fact = _facts[position];
                if (fact.memory == memory && fact.check == check && fact.offset == offset
                    && fact.size >= size)
                    return fact;
                position = fact.next;
            }
            return std::nullopt;
        }

        /// Makes @p fact the newest of @p checked, until the walk leaves the current block's subtree.
        void record(ValueId checked, Fact fact)
        {
            auto& head = _heads[std::to_underlying(checked)];
            _undo.push_back(Undo { .index = checked, .head = head });
            fact.next = head;
            head = static_cast<uint32_t>(_facts.size());
            _facts.push_back(fact);
        }

        /// Turns the instruction at @p index into @p operation over @p operands and @p immediates, keeping
        /// its result: a Pointer either way.
        void rewrite(uint32_t index,
                     Operation operation,
                     std::span<ValueId const> operands,
                     std::span<uint64_t const> immediates)
        {
            _builder.replaceOperands(index, operands);
            _builder.replaceImmediates(index, immediates);
            _function.instruction(index).operation = operation;
        }

        intermediate::Function& _function;
        PassContext& _context;
        std::pmr::memory_resource& _memory;
        intermediate::Builder _builder;
        intermediate::ControlFlowGraph _graph;
        intermediate::DominatorTree _tree;
        std::pmr::vector<uint32_t> _definitions;
        intermediate::InterruptionPoll
            _walkPoll; ///< The stretches' walk's poll of the compile's cancellation.
        intermediate::MemoryStretches _stretches; ///< The stretches no memory motion interrupts.
        std::pmr::vector<uint32_t> _heads; ///< Per value, its newest fact as an index; Unnumbered if none.
        std::pmr::vector<Fact> _facts;     ///< Every fact recorded, in order; at most one per check.
        std::pmr::vector<Undo> _undo;      ///< The changes to _heads not yet undone, oldest first.
        Substitution _substitution;        ///< The checks that share a dominating address.
        CancellationPoll _cancellation;
    };

    /// Whether an instruction keeps a window of checks open (widening, above): a checkMemory, or one that
    /// only computes, loads or reads the context. A checkMemoryContained closes it: widened, its bytes
    /// might pass what the layout contains, and its access is a store, which closes the window anyway.
    [[nodiscard]] constexpr bool keepsWindowOpen(Operation operation) noexcept
    {
        if (operation == Operation::CheckMemory)
            return true;
        auto const effect = intermediate::effectOf(operation);
        return effect == intermediate::Effect::Pure || effect == intermediate::Effect::ReadsMemory
               || effect == intermediate::Effect::ReadsContext;
    }

    /// How many indices one window widens checks of at most: a bound on the work per check, so that the
    /// walk stays linear; a window's further indices keep their checks.
    constexpr auto WidenedIndicesPerWindow = std::size_t { 8 };

    /// The checks of one index and memory in a window.
    struct Group
    {
        ValueId index {};    ///< The index.
        uint64_t memory = 0; ///< The memory.
        uint32_t first = 0;  ///< Its first check, the one widened.
        uint64_t lowest = 0; ///< The lowest offset of its checks.
        /// The furthest end of its checks; none once one's passes 2^64 - 1 (staticEndOverflows()), which
        /// keeps the group's checks as they are.
        std::optional<uint64_t> end;
    };

    /// The widening of every block's windows (the file's comment), before the elimination: one walk of each
    /// block, the checks it adds placed in one rebuild of the block's list.
    class Widening
    {
      public:
        Widening(intermediate::Function& function, PassContext& context):
            _function { function },
            _context { context },
            _builder { function },
            _groups { &context.memory },
            _inserted { &context.memory },
            _cancellation { context }
        {
        }

        [[nodiscard]] PassOutcome run()
        {
            for (auto const block: std::views::iota(uint32_t { 0 }, _function.blockCount()))
            {
                _inserted.clear();
                // By position over the block's list as it was: widen() appends to it, which may reallocate.
                auto const count = _function.block(BlockId { block }).instructions.size();
                for (auto const position: std::views::iota(std::size_t { 0 }, count))
                {
                    auto const index = _function.block(BlockId { block }).instructions[position];
                    if (auto stepped = _cancellation.step(1 + _groups.size()); !stepped)
                        return stepped;
                    auto const operation = _function.instruction(index).operation;
                    if (operation == Operation::TrapCountdown)
                        nameCountdown(BlockId { block }, index);
                    else if (!keepsWindowOpen(operation))
                        close(BlockId { block });
                    else if (operation == Operation::CheckMemory)
                        add(index);
                }
                close(BlockId { block });
                placeInserted(BlockId { block });
            }
            return {};
        }

      private:
        /// Counts the check at @p index into its group, or opens one.
        void add(uint32_t index)
        {
            auto const& instruction = _function.instruction(index);
            auto const checked = _function.operands(instruction.operands)[0];
            auto const immediates = _function.immediates(instruction.immediates);
            auto const memory = immediates[0];
            auto const offset = immediates[1];
            auto const size = immediates[2];
            auto const end = intermediate::staticEndOverflows(offset, size) ? std::nullopt
                                                                            : std::optional { offset + size };
            auto const group = std::ranges::find_if(_groups, [&](Group const& entry) {
                return entry.index == checked && entry.memory == memory;
            });
            if (group == _groups.end())
            {
                if (_groups.size() < WidenedIndicesPerWindow)
                    _groups.push_back(Group {
                        .index = checked, .memory = memory, .first = index, .lowest = offset, .end = end });
                return;
            }
            group->lowest = std::min(group->lowest, offset);
            group->end = group->end.and_then([&](uint64_t furthest) {
                return end.transform([&](uint64_t reached) { return std::max(furthest, reached); });
            });
        }

        /// The trapCountdown at @p index, which names the step countdown to the trap sites after it: one of
        /// the countdown the window's sites already name keeps it open, since a widened check that traps for
        /// a later one stores the same countdown on its trap path; another closes it.
        void nameCountdown(BlockId block, uint32_t index)
        {
            auto const countdown = _function.operands(_function.instruction(index).operands)[0];
            if (_countdown && *_countdown != countdown)
                close(block);
            _countdown = countdown;
        }

        /// Widens the first check of each group of the window that ends, then empties it.
        void close(BlockId block)
        {
            for (auto const& group: _groups)
                if (group.end && *group.end - group.lowest <= intermediate::MaximumCheckSpan)
                    widen(block, group);
            _groups.clear();
            _countdown.reset();
        }

        /// Widens @p group's first check to [lowest, end): in place when it starts at the lowest offset, else
        /// by a new check before it, which it takes its address from through guardAddress.
        void widen(BlockId block, Group const& group)
        {
            auto const first = group.first;
            auto const immediates = _function.immediates(_function.instruction(first).immediates);
            auto const offset = immediates[1];
            auto const size = *group.end - group.lowest;
            if (offset == group.lowest && immediates[2] == size)
                return;
            auto const widened = std::array { group.memory, group.lowest, size };
            _context.statistics.add(PassStatistic::ChecksWidened);
            if (offset == group.lowest)
            {
                _builder.replaceImmediates(first, widened);
                return;
            }
            auto const operands = _function.operands(_function.instruction(first).operands);
            auto const copied = std::array { operands[0], operands[1], operands[2] };
            _builder.switchTo(block);
            auto const address = _builder.emit(
                Operation::CheckMemory, std::array { intermediate::Type::Pointer }, copied, widened)[0];
            _inserted.emplace_back(first, _function.instructionCount() - 1);
            _builder.replaceOperands(first, std::array { address });
            _builder.replaceImmediates(first, std::array { offset - group.lowest });
            _function.instruction(first).operation = Operation::GuardAddress;
        }

        /// Moves each check widen() appended to the block's end to just before the check it widens.
        void placeInserted(BlockId block)
        {
            if (_inserted.empty())
                return;
            auto& instructions = _function.block(block).instructions;
            auto const kept = instructions.size() - _inserted.size();
            auto placed = std::pmr::vector<uint32_t> { &_context.memory };
            placed.reserve(instructions.size());
            auto next = _inserted.begin();
            for (auto const index: std::span { instructions }.first(kept))
            {
                if (next != _inserted.end() && next->first == index)
                    placed.push_back((next++)->second);
                placed.push_back(index);
            }
            instructions.assign(placed.begin(), placed.end());
        }

        intermediate::Function& _function;
        PassContext& _context;
        intermediate::Builder _builder;
        std::pmr::vector<Group> _groups;      ///< The current window's groups.
        std::optional<ValueId> _countdown {}; ///< The step countdown the current window's trap sites name.
        /// The checks added in the current block: (the check widened, the one added before it), in order.
        std::pmr::vector<std::pair<uint32_t, uint32_t>> _inserted;
        CancellationPoll _cancellation;
    };

    /// Whether a function has a guard the pass may remove (checkMemory, checkMemoryIndex, unguardedAddress).
    enum class MemoryChecks : uint8_t
    {
        None, ///< It has none: the pass has nothing to do.
        Some, ///< It has one at least.
    };

    /// Whether @p function has a guard the pass may remove, a step of the cancellation's poll per instruction
    /// looked at.
    /// @return It; or Cancelled.
    [[nodiscard]] std::expected<MemoryChecks, CompileError> memoryChecksOf(
        intermediate::Function const& function, PassContext const& context) noexcept
    {
        auto cancellation = CancellationPoll { context };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            if (auto stepped = cancellation.step(1); !stepped)
                return std::unexpected { stepped.error() };
            if (intermediate::strategyGuardRowOf(function.instruction(index).operation).has_value())
                return MemoryChecks::Some;
        }
        return MemoryChecks::None;
    }
} // namespace

PassOutcome eliminateBoundsChecks(intermediate::Function& function, PassContext& context)
{
    auto const checks = memoryChecksOf(function, context);
    if (!checks)
        return std::unexpected { checks.error() };
    if (*checks == MemoryChecks::None)
        return {};
    if (auto widened = Widening { function, context }.run(); !widened)
        return widened;
    return Elimination { function, context }.run();
}

} // namespace isoline::compiler::optimization
