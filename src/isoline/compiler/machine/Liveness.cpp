// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/Liveness.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::machine
{

using intermediate::Unnumbered;

namespace
{
    /// Whether every virtual register is defined in one block, as the allocator's SSA form needs.
    enum class Definitions : uint8_t
    {
        InOneBlock,  ///< Every one is.
        InTwoBlocks, ///< One is defined in two blocks: the function is ill-formed.
    };

    /// The registers live at a point of the backward walk: a dense slot per register, and the list of the
    /// live ones, so that adding, removing and walking them are O(1) per register.
    class LiveSet
    {
      public:
        LiveSet(uint32_t registerCount, std::pmr::memory_resource& memory):
            _slots(registerCount, Unnumbered, &memory), _members { &memory }
        {
        }

        void add(uint32_t reg)
        {
            if (_slots[reg] != Unnumbered)
                return;
            _slots[reg] = static_cast<uint32_t>(_members.size());
            _members.push_back(reg);
        }

        void remove(uint32_t reg) noexcept
        {
            auto const slot = _slots[reg];
            if (slot == Unnumbered)
                return;
            auto const last = _members.back();
            _members[slot] = last;
            _slots[last] = slot;
            _members.pop_back();
            _slots[reg] = Unnumbered;
        }

        [[nodiscard]] bool contains(uint32_t reg) const noexcept { return _slots[reg] != Unnumbered; }

        void clear() noexcept
        {
            for (auto const reg: _members)
                _slots[reg] = Unnumbered;
            _members.clear();
        }

        [[nodiscard]] std::span<uint32_t const> members() const noexcept { return _members; }

      private:
        std::pmr::vector<uint32_t> _slots; ///< Per register, its index in _members, or Unnumbered.
        std::pmr::vector<uint32_t> _members;
    };

    /// The intervals under construction. The walk goes backwards, so each interval's ranges are kept in
    /// descending order (the earliest last) and every new range starts at or before the earliest one: it
    /// merges with the ranges it overlaps or touches by popping them, O(1) amortized.
    class IntervalBuilder
    {
      public:
        explicit IntervalBuilder(std::pmr::vector<LiveInterval>& intervals): _intervals { intervals } {}

        /// Makes @p reg live over [from, to).
        void addRange(uint32_t reg, uint32_t from, uint32_t to)
        {
            auto& ranges = _intervals[reg].ranges;
            while (!ranges.empty() && ranges.back().start <= to)
            {
                from = std::min(from, ranges.back().start);
                to = std::max(to, ranges.back().end);
                ranges.pop_back();
            }
            ranges.push_back(LiveRange { .start = from, .end = to });
        }

        /// Starts @p reg's earliest range at its definition, @p from (Require: it is live there).
        void setFrom(uint32_t reg, uint32_t from) noexcept
        {
            auto& ranges = _intervals[reg].ranges;
            ISOLINE_INVARIANT(!ranges.empty());
            auto& earliest = ranges.back();
            ISOLINE_INVARIANT(earliest.start <= from && from < earliest.end);
            earliest.start = from;
        }

        /// Records that the instruction at @p position reads or writes @p reg. The walk goes backwards, so
        /// the positions come in descending order (Require), an instruction's repeats of one register
        /// together: each is kept once.
        void addUse(uint32_t reg, uint32_t position)
        {
            auto& uses = _intervals[reg].usePositions;
            Require(uses.empty() || uses.back() >= position);
            if (uses.empty() || uses.back() != position)
                uses.push_back(position);
        }

      private:
        std::pmr::vector<LiveInterval>& _intervals;
    };

    /// The virtual register @p name names, if it names one.
    [[nodiscard]] std::optional<uint32_t> virtualOf(RegisterName const& name) noexcept
    {
        if (name.kind != RegisterKind::Virtual)
            return std::nullopt;
        return name.number;
    }

    /// The empty intervals of @p function's registers, and the positions of @p order: two per block entry
    /// and per instruction, each register, block and instruction counted on @p poll.
    /// @return The intervals; or Cancelled.
    [[nodiscard]] std::expected<LiveIntervals, CompileError> numbered(MachineFunction const& function,
                                                                      BlockOrder const& order,
                                                                      CancellationPoll& poll,
                                                                      std::pmr::memory_resource& memory)
    {
        auto result = LiveIntervals {
            .intervals = std::pmr::vector<LiveInterval> { &memory },
            .instructionPositions =
                std::pmr::vector<uint32_t>(function.instructionCount(), Unnumbered, &memory),
            .blockRanges = std::pmr::vector<LiveRange>(function.blockCount(), LiveRange {}, &memory),
        };
        result.intervals.reserve(function.virtualRegisterCount());
        for (auto const reg: std::views::iota(uint32_t { 0 }, function.virtualRegisterCount()))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            result.intervals.push_back(
                LiveInterval { .reg = VirtualRegister { reg },
                               .ranges = std::pmr::vector<LiveRange> { &memory },
                               .usePositions = std::pmr::vector<uint32_t> { &memory } });
        }
        auto next = uint64_t { 0 };
        for (auto const block: order.blocks())
        {
            if (auto polled = poll.step(1 + function.instructions(block).size()); !polled)
                return std::unexpected { polled.error() };
            auto const start = next;
            next += 2;
            for (auto const instruction: function.instructions(block))
            {
                result.instructionPositions[instruction] = static_cast<uint32_t>(next);
                next += 2;
            }
            Require(next < std::numeric_limits<uint32_t>::max());
            result.blockRanges[std::to_underlying(block)] =
                LiveRange { .start = static_cast<uint32_t>(start), .end = static_cast<uint32_t>(next) };
        }
        return result;
    }

    /// The refusal of a function liveness cannot take: a compiler bug.
    [[nodiscard]] std::unexpected<CompileError> illFormed() noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "liveness" } };
    }

    /// Calls @p visit with each register @p operand reads: a Use or UseDef register, a memory operand's base
    /// and index.
    template <typename Visit>
    void forEachRead(MachineOperand const& operand, Visit const& visit)
    {
        if (auto const* reg = std::get_if<RegisterOperand>(&operand))
        {
            if (reg->role == OperandRole::Use || reg->role == OperandRole::UseDef)
                if (auto const read = virtualOf(reg->name))
                    visit(*read);
        }
        else if (auto const* address = std::get_if<MemoryOperand>(&operand))
        {
            for (auto const& part: { address->base, address->index })
                if (auto const read = virtualOf(part))
                    visit(*read);
        }
    }

    /// The virtual register @p operand writes, if it writes one.
    [[nodiscard]] std::optional<uint32_t> writtenBy(MachineOperand const& operand) noexcept
    {
        auto const* reg = std::get_if<RegisterOperand>(&operand);
        if (reg == nullptr || reg->role == OperandRole::Use)
            return std::nullopt;
        return virtualOf(reg->name);
    }

    /// What each laid-out block reads before it writes (gen) and writes (kill), over the values live across
    /// block boundaries only: those some block reads before it, or without, defining them. Each such value
    /// has a dense index, its bit in the live-in sets.
    class BlockFacts
    {
      public:
        /// The facts of @p function's laid-out blocks, counting a block and each of its instructions on
        /// @p poll.
        /// @return The facts; or Cancelled.
        [[nodiscard]] static std::expected<BlockFacts, CompileError> of(MachineFunction const& function,
                                                                        BlockOrder const& order,
                                                                        CancellationPoll& poll,
                                                                        std::pmr::memory_resource& memory)
        {
            auto facts = BlockFacts { function, order, memory };
            if (auto read = facts.read(function, order, poll, memory); !read)
                return std::unexpected { read.error() };
            return facts;
        }

        /// Whether a value is defined in two blocks.
        [[nodiscard]] bool isIllFormed() const noexcept { return _definitions == Definitions::InTwoBlocks; }

        /// How many values live across block boundaries.
        [[nodiscard]] uint32_t globalCount() const noexcept { return static_cast<uint32_t>(_globals.size()); }

        /// The register of global value @p index.
        [[nodiscard]] uint32_t registerOf(uint32_t index) const noexcept { return _globals[index]; }

        /// The global values the block at layout slot @p slot reads before it defines them.
        [[nodiscard]] std::span<uint32_t const> gen(uint32_t slot) const noexcept
        {
            return std::span { _genPool }.subspan(_gen[slot].begin, _gen[slot].count);
        }

        /// What the block at layout slot @p slot defines, as global indices (Unnumbered for a local value).
        [[nodiscard]] std::span<uint32_t const> kill(uint32_t slot) const noexcept
        {
            return std::span { _killPool }.subspan(_kill[slot].begin, _kill[slot].count);
        }

      private:
        BlockFacts(MachineFunction const& function,
                   BlockOrder const& order,
                   std::pmr::memory_resource& memory):
            _globalIndex(function.virtualRegisterCount(), Unnumbered, &memory),
            _globals { &memory },
            _gen(order.blocks().size(), PoolRange {}, &memory),
            _kill(order.blocks().size(), PoolRange {}, &memory),
            _genPool { &memory },
            _killPool { &memory }
        {
        }

        [[nodiscard]] std::expected<void, CompileError> read(MachineFunction const& function,
                                                             BlockOrder const& order,
                                                             CancellationPoll& poll,
                                                             std::pmr::memory_resource& memory)
        {
            auto const registers = function.virtualRegisterCount();
            auto definingBlock = std::pmr::vector<uint32_t>(registers, Unnumbered, &memory);
            auto definedHere = std::pmr::vector<uint32_t>(registers, Unnumbered, &memory);
            auto exposedHere = std::pmr::vector<uint32_t>(registers, Unnumbered, &memory);
            auto const blocks = order.blocks();
            for (auto const slot: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(blocks.size())))
            {
                auto const block = blocks[slot];
                auto const genBegin = static_cast<uint32_t>(_genPool.size());
                auto const killBegin = static_cast<uint32_t>(_killPool.size());
                auto const read = [&](uint32_t reg) {
                    if (definedHere[reg] != slot && exposedHere[reg] != slot)
                    {
                        exposedHere[reg] = slot;
                        _genPool.push_back(reg);
                    }
                };
                auto const write = [&](uint32_t reg) {
                    if (definingBlock[reg] != Unnumbered && definingBlock[reg] != slot)
                        _definitions = Definitions::InTwoBlocks;
                    definingBlock[reg] = slot;
                    if (definedHere[reg] != slot)
                    {
                        definedHere[reg] = slot;
                        _killPool.push_back(reg);
                    }
                };
                if (auto polled = poll.step(1); !polled)
                    return polled;
                for (auto const parameter: function.parameters(block))
                    write(std::to_underlying(parameter));
                for (auto const instruction: function.instructions(block))
                {
                    if (auto polled = poll.step(1); !polled)
                        return polled;
                    auto const operands = function.operands(instruction);
                    for (auto const& operand: operands)
                        forEachRead(operand, read);
                    for (auto const& operand: operands)
                        if (auto const written = writtenBy(operand))
                            write(*written);
                }
                for (auto const& edge: function.edges(block))
                    for (auto const argument: function.arguments(edge))
                        read(std::to_underlying(argument));
                _gen[slot] = PoolRange { .begin = genBegin,
                                         .count = static_cast<uint32_t>(_genPool.size()) - genBegin };
                _kill[slot] = PoolRange { .begin = killBegin,
                                          .count = static_cast<uint32_t>(_killPool.size()) - killBegin };
            }
            // A value read before its definition anywhere is live across a boundary: number them, and keep in
            // the kill lists only those.
            for (auto const reg: _genPool)
                if (_globalIndex[reg] == Unnumbered)
                {
                    _globalIndex[reg] = static_cast<uint32_t>(_globals.size());
                    _globals.push_back(reg);
                }
            for (auto& reg: _genPool)
                reg = _globalIndex[reg];
            for (auto& reg: _killPool)
                reg = _globalIndex[reg];
            return {};
        }

        std::pmr::vector<uint32_t> _globalIndex; ///< Per register, its global index, or Unnumbered.
        std::pmr::vector<uint32_t> _globals;     ///< Per global index, its register.
        std::pmr::vector<PoolRange> _gen;
        std::pmr::vector<PoolRange> _kill;
        std::pmr::vector<uint32_t> _genPool;
        std::pmr::vector<uint32_t> _killPool;
        Definitions _definitions = Definitions::InOneBlock; ///< Whether a value is defined in two blocks.
    };

    /// The live-in set of every laid-out block, sparse: per block the global values live into it, ascending.
    /// Its size is the liveness itself, not values × blocks.
    class LiveSets
    {
      public:
        /// The sets: per layout slot where its entries start in @p values (and one past the last), and the
        /// entries.
        LiveSets(std::pmr::vector<uint32_t> offsets, std::pmr::vector<uint32_t> values) noexcept:
            _offsets { std::move(offsets) }, _values { std::move(values) }
        {
        }

        /// The global values live into the block at layout slot @p slot, ascending.
        [[nodiscard]] std::span<uint32_t const> of(uint32_t slot) const noexcept
        {
            return std::span { _values }.subspan(_offsets[slot], _offsets[slot + 1] - _offsets[slot]);
        }

      private:
        std::pmr::vector<uint32_t>
            _offsets;                       ///< Per slot, where its set starts in _values; one past the last.
        std::pmr::vector<uint32_t> _values; ///< Every set, slot by slot.
    };

    /// Per global value, the block defining it and the blocks reading it first, in value order.
    struct ValueReaders
    {
        std::pmr::vector<uint32_t> definingSlot;  ///< Per value, its defining block's slot, or Unnumbered.
        std::pmr::vector<uint32_t> readerOffsets; ///< Per value, where its readers start; one past the last.
        std::pmr::vector<uint32_t> readers;       ///< Every value's reading slots, value by value.

        /// The slots reading the value of @p index first.
        [[nodiscard]] std::span<uint32_t const> of(uint32_t index) const noexcept
        {
            return std::span { readers }.subspan(readerOffsets[index],
                                                 readerOffsets[index + 1] - readerOffsets[index]);
        }
    };

    /// The readers of @p facts' global values, counting a block and each of its facts, and a value, on
    /// @p poll.
    /// @return The readers; or Cancelled.
    [[nodiscard]] std::expected<ValueReaders, CompileError> readersOf(uint32_t blockCount,
                                                                      BlockFacts const& facts,
                                                                      CancellationPoll& poll,
                                                                      std::pmr::memory_resource& memory)
    {
        auto const globals = facts.globalCount();
        auto result = ValueReaders {
            .definingSlot = std::pmr::vector<uint32_t>(globals, Unnumbered, &memory),
            .readerOffsets = std::pmr::vector<uint32_t>(std::size_t { globals } + 1, 0, &memory),
            .readers = std::pmr::vector<uint32_t> { &memory },
        };
        for (auto const slot: std::views::iota(uint32_t { 0 }, blockCount))
        {
            if (auto polled = poll.step(1 + facts.kill(slot).size() + facts.gen(slot).size()); !polled)
                return std::unexpected { polled.error() };
            for (auto const index: facts.kill(slot))
                if (index != Unnumbered)
                    result.definingSlot[index] = slot;
            for (auto const index: facts.gen(slot))
                ++result.readerOffsets[index + 1];
        }
        for (auto const index: std::views::iota(uint32_t { 0 }, globals))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            result.readerOffsets[index + 1] += result.readerOffsets[index];
        }
        result.readers.assign(result.readerOffsets.back(), 0);
        auto next =
            std::pmr::vector<uint32_t>(result.readerOffsets.begin(), result.readerOffsets.end() - 1, &memory);
        for (auto const slot: std::views::iota(uint32_t { 0 }, blockCount))
        {
            if (auto polled = poll.step(1 + facts.gen(slot).size()); !polled)
                return std::unexpected { polled.error() };
            for (auto const index: facts.gen(slot))
                result.readers[next[index]++] = slot;
        }
        return result;
    }

    /// The live-in sets by block, from their entries by value: @p byValue, value by value from
    /// @p valueOffsets, and @p counts, per slot one past its index the entries it has. Each block and each
    /// value's entries are counted on @p poll.
    /// @return The sets; or Cancelled.
    [[nodiscard]] std::expected<LiveSets, CompileError> setsByBlock(std::span<uint32_t const> byValue,
                                                                    std::span<uint32_t const> valueOffsets,
                                                                    std::pmr::vector<uint32_t> counts,
                                                                    CancellationPoll& poll,
                                                                    std::pmr::memory_resource& memory)
    {
        auto offsets = std::move(counts);
        for (auto const slot: std::views::iota(std::size_t { 1 }, offsets.size()))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            offsets[slot] += offsets[slot - 1];
        }
        auto values = std::pmr::vector<uint32_t>(byValue.size(), 0, &memory);
        auto next = std::pmr::vector<uint32_t>(offsets.begin(), offsets.end() - 1, &memory);
        for (auto const index: std::views::iota(std::size_t { 0 }, valueOffsets.size() - 1))
        {
            auto const slots =
                byValue.subspan(valueOffsets[index], valueOffsets[index + 1] - valueOffsets[index]);
            if (auto polled = poll.step(1 + slots.size()); !polled)
                return std::unexpected { polled.error() };
            for (auto const slot: slots)
                values[next[slot]++] = static_cast<uint32_t>(index);
        }
        return LiveSets { std::move(offsets), std::move(values) };
    }

    /// The live-in sets of every laid-out block, value by value (Brandner et al., "Computing Liveness Sets
    /// for SSA-Form Programs", 2011): a value is live into each block that reads it before (or without)
    /// defining it, and from there into each predecessor's block up to the one that defines it, which it is
    /// live out of but not into. The work is the sets' size plus the edges into their blocks, all of it
    /// polled. Each entry is charged against CompileLimits::maxLiveInEntries as it is found, refused
    /// LiveSetTooLarge past it, and on @p charge a batch ahead of it, before it is stored.
    [[nodiscard]] std::expected<LiveSets, CompileError> liveIns(MachineFunction const& function,
                                                                BlockOrder const& order,
                                                                BlockFacts const& facts,
                                                                CompileLimits const& limits,
                                                                CancellationPoll& poll,
                                                                std::pmr::memory_resource& memory,
                                                                ILiveInCharge& charge)
    {
        auto const blockCount = static_cast<uint32_t>(order.blocks().size());
        auto const globals = facts.globalCount();
        // The entries' offsets are 32-bit: nothing larger is honoured.
        auto const cap = std::min(limits.maxLiveInEntries, uint64_t { std::numeric_limits<uint32_t>::max() });
        auto const readers = readersOf(blockCount, facts, poll, memory);
        if (!readers)
            return std::unexpected { readers.error() };
        // Per value, the blocks it is live into, found from its readers up; then the same entries by block.
        auto const graph = controlFlowGraphOf(function, memory);
        auto marked = std::pmr::vector<uint32_t>(blockCount, Unnumbered, &memory);
        auto worklist = std::pmr::vector<uint32_t> { &memory };
        auto byValue = std::pmr::vector<uint32_t> { &memory };
        auto valueOffsets = std::pmr::vector<uint32_t>(std::size_t { globals } + 1, 0, &memory);
        auto counts = std::pmr::vector<uint32_t>(std::size_t { blockCount } + 1, 0, &memory);
        auto charged = uint64_t { 0 }; // the entries charged so far: a batch ahead of those stored
        for (auto const index: std::views::iota(uint32_t { 0 }, globals))
        {
            valueOffsets[index] = static_cast<uint32_t>(byValue.size());
            auto const mark = [&](uint32_t slot) -> std::expected<void, CompileError> {
                if (marked[slot] == index)
                    return {};
                if (byValue.size() >= cap)
                    return std::unexpected { CompileError { .code = CompileErrorCode::LiveSetTooLarge,
                                                            .requested = byValue.size() + 1,
                                                            .limit = cap } };
                if (byValue.size() == charged)
                {
                    if (auto charging = charge.charge(LiveInChargeBatch); !charging)
                        return charging;
                    charged += LiveInChargeBatch;
                }
                marked[slot] = index;
                byValue.push_back(slot);
                ++counts[slot + 1];
                worklist.push_back(slot);
                return {};
            };
            for (auto const slot: readers->of(index))
                if (auto marking = mark(slot); !marking)
                    return std::unexpected { marking.error() };
            while (!worklist.empty())
            {
                auto const slot = worklist.back();
                worklist.pop_back();
                auto const predecessors = graph.predecessors(order.blocks()[slot]);
                if (auto polled = poll.step(predecessors.size() + 1); !polled)
                    return std::unexpected { polled.error() };
                for (auto const predecessor: predecessors)
                    if (auto const position = order.position(predecessor);
                        position && *position != readers->definingSlot[index])
                        if (auto marking = mark(*position); !marking)
                            return std::unexpected { marking.error() };
            }
        }
        valueOffsets[globals] = static_cast<uint32_t>(byValue.size());
        return setsByBlock(byValue, valueOffsets, std::move(counts), poll, memory);
    }

    /// The backward walk over a numbered layout: per block its live-out (the successors' live-ins and the
    /// edges' arguments), its instructions in reverse, its parameters.
    class BackwardWalk
    {
      public:
        BackwardWalk(MachineFunction const& function,
                     BlockOrder const& order,
                     BlockFacts const& facts,
                     LiveSets const& sets,
                     LiveIntervals& result,
                     std::pmr::memory_resource& memory):
            _function { function },
            _order { order },
            _facts { facts },
            _sets { sets },
            _result { result },
            _live { function.virtualRegisterCount(), memory },
            _builder { result.intervals }
        {
        }

        /// Walks @p block backwards, counting each instruction on @p poll, and each value live out of it as
        /// it starts (values × blocks of them in all, however few the instructions).
        /// @return Nothing; or Cancelled, polled midway through the block.
        [[nodiscard]] std::expected<void, CompileError> walk(BlockId block, CancellationPoll& poll)
        {
            auto const range = _result.blockRanges[std::to_underlying(block)];
            if (auto polled = poll.step(startAtLiveOut(block, range)); !polled)
                return polled;
            for (auto const instruction: _function.instructions(block) | std::views::reverse)
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                walkInstruction(instruction, range);
            }
            for (auto const parameter: _function.parameters(block))
                define(std::to_underlying(parameter), range.start, range.start);
            return {};
        }

      private:
        /// Live out: the successors' live-ins, and the arguments the edges pass, read at the terminator; all
        /// live over the whole block to start with.
        /// @return The work: each live-in and argument of an edge, and each value live out.
        [[nodiscard]] uint64_t startAtLiveOut(BlockId block, LiveRange range)
        {
            auto work = uint64_t { 1 };
            _live.clear();
            for (auto const& edge: _function.edges(block))
            {
                auto const liveIn = _sets.of(*_order.position(edge.target));
                work += liveIn.size() + _function.arguments(edge).size();
                for (auto const index: liveIn)
                    _live.add(_facts.registerOf(index));
            }
            auto const instructions = _function.instructions(block);
            auto const terminator =
                instructions.empty() ? range.start : _result.instructionPositions[instructions.back()];
            for (auto const& edge: _function.edges(block))
                for (auto const argument: _function.arguments(edge))
                {
                    _live.add(std::to_underlying(argument));
                    _builder.addUse(std::to_underlying(argument), terminator);
                }
            for (auto const reg: _live.members())
                _builder.addRange(reg, range.start, range.end);
            return work + _live.members().size();
        }

        /// Definitions end the value's liveness above the instruction (an early one a position sooner); uses
        /// make it live from the block's start to the instruction.
        void walkInstruction(uint32_t instruction, LiveRange range)
        {
            auto const position = _result.instructionPositions[instruction];
            auto const operands = _function.operands(instruction);
            for (auto const& operand: operands)
                if (auto const defined = writtenBy(operand))
                {
                    auto const early = std::get<RegisterOperand>(operand).role == OperandRole::Early;
                    define(*defined, early ? position - 1 : position, position);
                }
            for (auto const& operand: operands)
                forEachRead(operand, [&](uint32_t reg) {
                    _builder.addRange(reg, range.start, position);
                    _live.add(reg);
                    _builder.addUse(reg, position);
                });
        }

        /// @p reg is written from @p from by the instruction at @p position; a value never read lives
        /// [from, position + 1).
        void define(uint32_t reg, uint32_t from, uint32_t position)
        {
            if (_live.contains(reg))
                _builder.setFrom(reg, from);
            else
                _builder.addRange(reg, from, position + 1);
            _live.remove(reg);
            _builder.addUse(reg, position);
        }

        MachineFunction const& _function;
        BlockOrder const& _order;
        BlockFacts const& _facts;
        LiveSets const& _sets;
        LiveIntervals& _result;
        LiveSet _live;
        IntervalBuilder _builder;
    };
} // namespace

namespace
{
    /// Reverses @p values, each swap counted on @p poll.
    /// @return Nothing; or Cancelled, the values half reversed.
    template <typename Value>
    [[nodiscard]] std::expected<void, CompileError> reverseOn(std::pmr::vector<Value>& values,
                                                              CancellationPoll& poll)
    {
        for (auto const index: std::views::iota(std::size_t { 0 }, values.size() / 2))
        {
            if (auto polled = poll.step(1); !polled)
                return polled;
            std::swap(values[index], values[values.size() - 1 - index]);
        }
        return {};
    }
} // namespace

std::expected<LiveIntervals, CompileError> computeLiveIntervals(
    MachineFunction const& function,
    BlockOrder const& order,
    intermediate::LoopNesting const& loops,
    CompileLimits const& limits,
    intermediate::IInterruption const& interruption,
    std::pmr::memory_resource& memory)
{
    auto none = NoLiveInCharge {};
    return computeLiveIntervals(function, order, loops, limits, interruption, memory, none);
}

std::expected<LiveIntervals, CompileError> computeLiveIntervals(
    MachineFunction const& function,
    BlockOrder const& order,
    intermediate::LoopNesting const& loops,
    CompileLimits const& limits,
    intermediate::IInterruption const& interruption,
    std::pmr::memory_resource& memory,
    ILiveInCharge& charge)
{
    // Every position this reads is of a laid-out block: the layout covers every block a laid-out one jumps
    // to, and with it every reachable one.
    auto const contiguous = verifyContiguousLoops(order, loops, interruption);
    if (!contiguous && contiguous.error().code == CompileErrorCode::Cancelled)
        return std::unexpected { contiguous.error() };
    if (!contiguous || !verifyLayoutCoversItsSuccessors(function, order))
        return illFormed();
    // One count of the work for the facts (a block and each instruction), the live-in sets (a block and each
    // edge into it) and the walk (an instruction).
    auto poll = CancellationPoll { interruption };
    auto const facts = BlockFacts::of(function, order, poll, memory);
    if (!facts)
        return std::unexpected { facts.error() };
    if (facts->isIllFormed())
        return illFormed();
    auto sets = liveIns(function, order, *facts, limits, poll, memory, charge);
    if (!sets)
        return std::unexpected { sets.error() };
    auto numberedIntervals = numbered(function, order, poll, memory);
    if (!numberedIntervals)
        return std::unexpected { numberedIntervals.error() };
    auto result = std::move(*numberedIntervals);
    auto walk = BackwardWalk { function, order, *facts, *sets, result, memory };
    // The walk polls per instruction: every block ends with its terminator, so none goes uncounted.
    for (auto const block: order.blocks() | std::views::reverse)
        if (auto walked = walk.walk(block, poll); !walked)
            return std::unexpected { walked.error() };

    // Built backwards, each in descending order and without repeats: put each in ascending order, a swap at a
    // time, so that one register's millions of uses are polled too.
    for (auto& interval: result.intervals)
    {
        if (auto polled = poll.step(1); !polled)
            return std::unexpected { polled.error() };
        if (auto reversed = reverseOn(interval.ranges, poll).and_then([&] {
                return reverseOn(interval.usePositions, poll);
            });
            !reversed)
            return std::unexpected { reversed.error() };
    }
    return result;
}

} // namespace isoline::compiler::machine
