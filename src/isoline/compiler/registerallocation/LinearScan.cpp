// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/registerallocation/LinearScan.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/CancellationPoll.hpp>
#include <isoline/compiler/CountingSort.hpp>
#include <isoline/compiler/intermediate/Dominators.hpp>
#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/Liveness.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/registerallocation/ParallelMoves.hpp>
#include <isoline/compiler/registerallocation/SpillSlots.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::registerallocation
{

using machine::BlockId;
using machine::BlockOrder;
using machine::ClobberOperand;
using machine::FrameLayout;
using machine::LiveIntervals;
using machine::LiveRange;
using machine::LocationKind;
using machine::MachineFunction;
using machine::MachineOperand;
using machine::MemoryOperand;
using machine::OperandConstraint;
using machine::OperandRole;
using machine::PhysicalRegister;
using machine::RegisterClass;
using machine::RegisterKind;
using machine::RegisterName;
using machine::RegisterOperand;
using machine::RegisterSet;
using machine::RegisterSubset;
using machine::VirtualRegister;

namespace
{
    /// No position, no child, no index.
    constexpr auto None = std::numeric_limits<uint32_t>::max();

    /// The bytes of one spill slot: a 64-bit word of any class.
    constexpr auto SlotBytes = uint32_t { 8 };

    /// The refusal of a function the allocator cannot take: a compiler bug.
    [[nodiscard]] std::unexpected<CompileError> refused() noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "register-allocation" } };
    }

    /// Cancelled, where a walk the poll told to stop made nothing.
    [[nodiscard]] std::unexpected<CompileError> cancelledAllocation() noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
    }

    /// A dense index per physical register: its class's block of MaximumRegistersPerClass, then its number.
    [[nodiscard]] uint32_t registerIndex(PhysicalRegister reg) noexcept
    {
        return (static_cast<uint32_t>(reg.registerClass) * machine::MaximumRegistersPerClass) + reg.number;
    }

    /// How many register indices there are.
    constexpr auto RegisterIndexCount =
        static_cast<uint32_t>(machine::RegisterClassCount) * machine::MaximumRegistersPerClass;

    /// @p value rounded up to a multiple of @p alignment (non-zero).
    [[nodiscard]] constexpr uint64_t alignUp(uint64_t value, uint64_t alignment) noexcept
    {
        return ((value + alignment - 1) / alignment) * alignment;
    }

    /// A compressed table: per key, a run of one pool.
    template <typename Entry>
    class Runs
    {
      public:
        explicit Runs(std::pmr::memory_resource& memory): _begins { &memory }, _entries { &memory } {}

        /// Builds the table from @p keyed, (key, entry) pairs sorted by key, for keys below @p keys, each
        /// pair and key counted on @p poll.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] std::expected<void, CompileError> build(
            std::span<std::pair<uint32_t, Entry> const> keyed, uint32_t keys, CancellationPoll& poll)
        {
            _begins.assign(std::size_t { keys } + 1, 0);
            _entries.clear();
            _entries.reserve(keyed.size());
            for (auto const& [key, entry]: keyed)
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                ++_begins[std::size_t { key } + 1];
                _entries.push_back(entry);
            }
            for (auto const key: std::views::iota(uint32_t { 0 }, keys))
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                _begins[std::size_t { key } + 1] += _begins[key];
            }
            return {};
        }

        /// Builds the table from what @p walk gives its sink, (key, entry) pairs of keys below @p keys, each
        /// key's entries in the order given: the walk runs twice, the first time to count each key's entries,
        /// the second to place them, so that the table takes one allocation of its exact size, and no sort.
        /// @param walk Gives each pair to the sink it is passed (a callable of a key and an entry), the same
        ///             pairs both times; returns nothing, or why it stopped.
        /// @param poll Counts each key's count summed.
        /// @return Nothing; or what stopped the walk, or Cancelled.
        template <typename Walk>
        [[nodiscard]] std::expected<void, CompileError> buildByCounting(uint32_t keys,
                                                                        Walk const& walk,
                                                                        CancellationPoll& poll)
        {
            _begins.assign(std::size_t { keys } + 1, 0);
            _entries.clear();
            if (auto counted = walk([&](uint32_t key, Entry const&) { ++_begins[std::size_t { key } + 1]; });
                !counted)
                return counted;
            for (auto const key: std::views::iota(uint32_t { 0 }, keys))
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                _begins[std::size_t { key } + 1] += _begins[key];
            }
            _entries.resize(_begins[keys]);
            // Each key's begin moves on past its entries as they are placed, to the next key's begin: so
            // the begins are the next ones', shifted back by one once every entry is in its place.
            if (auto placed =
                    walk([&](uint32_t key, Entry const& entry) { _entries[_begins[key]++] = entry; });
                !placed)
                return placed;
            for (auto const key: std::views::iota(uint32_t { 0 }, keys) | std::views::reverse)
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                _begins[std::size_t { key } + 1] = _begins[key];
            }
            _begins[0] = 0;
            return {};
        }

        /// How many entries there are, of every key.
        [[nodiscard]] std::size_t size() const noexcept { return _entries.size(); }

        [[nodiscard]] std::span<Entry const> of(uint32_t key) const noexcept
        {
            return std::span { _entries }.subspan(_begins[key],
                                                  _begins[std::size_t { key } + 1] - _begins[key]);
        }

        [[nodiscard]] std::span<Entry> of(uint32_t key) noexcept
        {
            return std::span { _entries }.subspan(_begins[key],
                                                  _begins[std::size_t { key } + 1] - _begins[key]);
        }

      private:
        std::pmr::vector<uint32_t> _begins;
        std::pmr::vector<Entry> _entries;
    };

    /// The positions of the laid-out blocks, and the split points between them: where an interval may end
    /// and the next begin. A split point is a block's entry (resolved on its incoming edges) or a gap within
    /// a block that an instruction follows (where its moves go).
    class Layout
    {
      public:
        Layout(BlockOrder const& order,
               LiveIntervals const& live,
               intermediate::LoopNesting const& loops,
               std::pmr::memory_resource& memory):
            _blocks { &memory },
            _starts { &memory },
            _ends { &memory },
            _depths { &memory },
            _heads { &memory },
            _parentHeads { &memory }
        {
            // Per block, how many loops hold it: a header's is its parent's and one, and a parent's header
            // comes first in the layout (contiguous loops, each from its header on).
            auto headerDepths = std::pmr::vector<uint32_t>(live.blockRanges.size(), 0, &memory);
            // Per block, its layout slot once laid out: a header's is known before any block of its loop.
            auto slots = std::pmr::vector<uint32_t>(live.blockRanges.size(), None, &memory);
            auto const slotOfBlock = [&](std::optional<BlockId> block) {
                return block ? slots[std::to_underlying(*block)] : None;
            };
            for (auto const block: order.blocks())
            {
                auto const range = live.blockRanges[std::to_underlying(block)];
                slots[std::to_underlying(block)] = static_cast<uint32_t>(_blocks.size());
                _blocks.push_back(block);
                _starts.push_back(range.start);
                _ends.push_back(range.end);
                auto const isHeader = loops.isHeader(block);
                if (isHeader)
                {
                    auto const parent = loops.parentLoop(block);
                    headerDepths[std::to_underlying(block)] =
                        1 + (parent ? headerDepths[std::to_underlying(*parent)] : 0);
                }
                auto const loop = loops.innermostLoop(block);
                _depths.push_back(loop ? headerDepths[std::to_underlying(*loop)] : 0);
                _heads.push_back(slotOfBlock(loop));
                _parentHeads.push_back(isHeader ? slotOfBlock(loops.parentLoop(block)) : None);
            }
        }

        [[nodiscard]] uint32_t blockCount() const noexcept { return static_cast<uint32_t>(_blocks.size()); }
        [[nodiscard]] BlockId block(uint32_t slot) const noexcept { return _blocks[slot]; }
        [[nodiscard]] uint32_t start(uint32_t slot) const noexcept { return _starts[slot]; }
        [[nodiscard]] std::span<uint32_t const> starts() const noexcept { return _starts; }

        /// How many loops hold the block at @p slot: 0 outside every loop.
        [[nodiscard]] uint32_t loopDepth(uint32_t slot) const noexcept { return _depths[slot]; }

        /// The layout slot of the header of the innermost loop holding the block at @p slot; None outside
        /// every loop. A loop is contiguous from its header on.
        [[nodiscard]] uint32_t loopHead(uint32_t slot) const noexcept { return _heads[slot]; }

        /// The layout slot of the header of the loop around the one whose header is at @p head; None for an
        /// outermost loop.
        [[nodiscard]] uint32_t parentLoopHead(uint32_t head) const noexcept { return _parentHeads[head]; }

        /// The position of the block's terminator, or its entry for a block without instructions.
        [[nodiscard]] uint32_t terminator(uint32_t slot) const noexcept
        {
            return _ends[slot] - _starts[slot] > 2 ? _ends[slot] - 2 : _starts[slot];
        }

        [[nodiscard]] uint32_t end() const noexcept { return _ends.empty() ? 0 : _ends.back(); }

        /// The layout slot of the block holding @p position (Require: within the layout).
        [[nodiscard]] uint32_t slotOf(uint32_t position) const noexcept
        {
            auto const after = std::ranges::upper_bound(_starts, position);
            ISOLINE_INVARIANT(after != _starts.begin());
            return static_cast<uint32_t>(after - _starts.begin()) - 1;
        }

        /// The last split point at or before @p position (Require: within the layout).
        [[nodiscard]] uint32_t splitBefore(uint32_t position) const noexcept
        {
            ISOLINE_PRECONDITION(position < end());
            auto const slot = slotOf(position);
            auto const start = _starts[slot];
            auto const last = terminator(slot);
            if (position == start || last == start)
                return start;
            ISOLINE_INVARIANT(position
                              <= last); // no interval starts or meets another past a block's terminator
            return position % 2 == 1 ? position : position - 1;
        }

        /// The first split point at or after @p position (Require: within the layout); a block's end is the
        /// next block's entry.
        [[nodiscard]] uint32_t splitAfter(uint32_t position) const noexcept
        {
            ISOLINE_PRECONDITION(position < end());
            auto const slot = slotOf(position);
            if (position >= terminator(slot))
                return _ends[slot];
            return position % 2 == 1 ? position : position + 1;
        }

        /// Whether @p position is an instruction's.
        [[nodiscard]] bool isInstruction(uint32_t position) const noexcept
        {
            return position % 2 == 0 && position < end() && position != _starts[slotOf(position)];
        }

        /// Whether @p position is a gap within a block that an instruction follows.
        [[nodiscard]] bool isGap(uint32_t position) const noexcept
        {
            if (position % 2 == 0 || position >= end())
                return false;
            return position < terminator(slotOf(position));
        }

      private:
        std::pmr::vector<BlockId> _blocks;
        std::pmr::vector<uint32_t> _starts;
        std::pmr::vector<uint32_t> _ends;
        std::pmr::vector<uint32_t> _depths;      ///< Per slot, loopDepth().
        std::pmr::vector<uint32_t> _heads;       ///< Per slot, loopHead().
        std::pmr::vector<uint32_t> _parentHeads; ///< Per header slot, parentLoopHead(); None elsewhere.
    };

    /// What an instruction does with a value it needs in a register.
    enum class UseKind : uint8_t
    {
        Read,  ///< Only reads it: the value may leave the register in the gap before, as long as it stays.
        Write, ///< Writes it (and may read it too): the register holds the new value from the instruction on.
    };

    /// A position where a value must be in a register.
    struct UseSite
    {
        uint32_t position = 0;
        UseKind kind = UseKind::Read;
        /// The registers of its class the operand may take (P5b D26): the narrowest of the instruction's
        /// operands that name the value.
        RegisterSubset subset = RegisterSubset::All;
    };

    /// A copy between a value and the fixed register an operand asks for: into it before the instruction
    /// (a use), or out of it after (a definition).
    struct FixedCopy
    {
        uint32_t gap = 0;          ///< The gap the copy runs in.
        uint32_t reg = 0;          ///< The virtual register.
        PhysicalRegister fixed {}; ///< The fixed register.
    };

    /// What the allocator reads off the function before the scan: per virtual register its live ranges and
    /// the positions where it must be in a register; per physical register where it is taken (pre-coloured);
    /// the copies fixed operands need; and the registers written by fixed and physical operands.
    struct Facts
    {
        explicit Facts(std::pmr::memory_resource& memory):
            ranges { memory },
            uses { memory },
            narrowUses { memory },
            fixed { memory },
            copiesIn { &memory },
            copiesOut { &memory },
            copiesInOf { memory },
            classes { &memory },
            widths { &memory },
            partners { &memory },
            loopPartners { &memory },
            loopPartnerDepths { &memory },
            edgePartners { &memory },
            edgePartnerDepths { &memory },
            fixedWhileLive { &memory },
            rootSites { memory }
        {
        }

        Runs<LiveRange> ranges; ///< Per virtual register, its live ranges.
        Runs<UseSite> uses;     ///< Per virtual register, where it needs a register.
        /// Per virtual register, its uses whose operand takes only part of its class (RegisterSubset): where
        /// a register outside it must give the value up, to one inside it (P5b D26).
        Runs<UseSite> narrowUses;
        Runs<LiveRange> fixed;                        ///< Per register index, where it is taken.
        std::pmr::vector<FixedCopy> copiesIn;         ///< Before an instruction, sorted by gap.
        std::pmr::vector<FixedCopy> copiesOut;        ///< After an instruction, sorted by (register, gap).
        Runs<FixedCopy> copiesInOf;                   ///< Per virtual register, its copiesIn, by gap.
        std::pmr::vector<RegisterClass> classes;      ///< Per virtual register, its class.
        std::pmr::vector<machine::ValueWidth> widths; ///< Per virtual register, its values' width.
        /// Per virtual register, the one it is copied from or to (a register copy, or an edge's argument and
        /// its parameter), or None: the register it prefers when it has taken none itself. Of several, the
        /// first.
        std::pmr::vector<uint32_t> partners;
        /// Per virtual register, of the ones it is copied from or to, the one copied in the most deeply
        /// nested loop, where a copy that stays costs the most (the first among equals); or None. A register
        /// this one cannot keep is one to avoid.
        std::pmr::vector<uint32_t> loopPartners;
        std::pmr::vector<uint32_t>
            loopPartnerDepths; ///< Per virtual register, its loop partner's copy's depth.
        /// Per virtual register, of the ones an edge copies it to or from (an argument and its parameter),
        /// the one on the most deeply nested edge (the first among equals), or None: the one whose spill slot
        /// it shares where their lifetimes allow, so that the edge moves nothing between slots. A register
        /// copy is left out: its two halves are usually live at once.
        std::pmr::vector<uint32_t> edgePartners;
        std::pmr::vector<uint32_t> edgePartnerDepths; ///< Per virtual register, its edge partner's depth.
        /// Per virtual register with a loop partner, the registers of the partner's class a fixed range takes
        /// somewhere the partner is live inside the loops their copy runs in; empty for the others. A fixed
        /// range past those loops (a call the partner lives across once the loop has exited) costs a move
        /// once per exit, not one per iteration, so it does not make the register one to avoid (#42). The
        /// scan ranks a register by it once per candidate of every placement, so it is read off once here,
        /// not walked over the partner's ranges each time.
        std::pmr::vector<RegisterSet> fixedWhileLive;
        RegisterSet written {}; ///< Physical registers fixed and physical operands write.
        /// Per virtual register, the positions of the safepoints it is a root of, in order, where a
        /// collection may move what the roots hold (RootMotion::Moving): past each one it is live past, its
        /// value is its root cell's, so no register holds it across (P20 Decision D6, readRootSites()). Empty
        /// for every register of a function whose roots never move (SafepointRoots::Fixed).
        Runs<uint32_t> rootSites;
    };

    /// The constraint row of operand @p position among @p rows: the last row for a variadic tail.
    [[nodiscard]] OperandConstraint const& rowOf(std::span<OperandConstraint const> rows,
                                                 std::size_t position)
    {
        Require(!rows.empty());
        return rows[std::min(position, rows.size() - 1)];
    }

    /// How two virtual registers come to be copied.
    enum class Pairing : uint8_t
    {
        Copy, ///< By a register copy within a block.
        Edge, ///< By an edge: an argument and its parameter.
    };

    /// Reads a function's facts under its liveness and layout: one pass over the laid-out instructions.
    class FactsReader
    {
      public:
        FactsReader(MachineFunction const& function,
                    machine::ITarget const& target,
                    LiveIntervals const& live,
                    Layout const& layout,
                    intermediate::IInterruption const& interruption,
                    std::pmr::memory_resource& memory):
            _function { function },
            _target { target },
            _live { live },
            _layout { layout },
            _poll { interruption },
            _memory { memory },
            _facts { memory },
            _uses { &memory },
            _fixed { &memory },
            _trims { &memory }
        {
        }

        /// The facts; or InternalVerificationFailed for a fixed definition no instruction follows; or
        /// Cancelled, each instruction, and each entry and key value the orders after the walk look at,
        /// counted on the poll.
        [[nodiscard]] std::expected<Facts, CompileError> read()
        {
            auto const registers = _function.virtualRegisterCount();
            _facts.classes.reserve(registers);
            _facts.widths.reserve(registers);
            for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
            {
                _facts.classes.push_back(_function.registerClass(machine::VirtualRegister { reg }));
                _facts.widths.push_back(_function.width(machine::VirtualRegister { reg }));
            }
            _facts.partners.assign(registers, None);
            _facts.loopPartners.assign(registers, None);
            _facts.loopPartnerDepths.assign(registers, 0);
            _facts.edgePartners.assign(registers, None);
            _facts.edgePartnerDepths.assign(registers, 0);
            for (auto const slot: std::views::iota(uint32_t { 0 }, _layout.blockCount()))
            {
                _depth = _layout.loopDepth(slot);
                _openSince.fill(None);
                _lastRead.fill(None);
                _blockStart = _layout.start(slot);
                for (auto const instruction: _function.instructions(_layout.block(slot)))
                {
                    if (auto polled = _poll.step(1).and_then([&] {
                            return _poll.growAhead(_uses, _fixed, _trims, _facts.copiesIn, _facts.copiesOut);
                        });
                        !polled)
                        return std::unexpected { polled.error() };
                    if (!readInstruction(instruction))
                        return refused();
                }
                for (auto const& edge: _function.edges(_layout.block(slot)))
                {
                    auto const arguments = _function.arguments(edge);
                    auto const parameters = _function.parameters(edge.target);
                    if (auto polled = _poll.step(1 + arguments.size()); !polled)
                        return std::unexpected { polled.error() };
                    for (auto const index:
                         std::views::iota(std::size_t { 0 }, std::min(arguments.size(), parameters.size())))
                        pair(std::to_underlying(arguments[index]),
                             std::to_underlying(parameters[index]),
                             Pairing::Edge);
                }
                for (auto const index: std::views::iota(uint32_t { 0 }, RegisterIndexCount))
                    if (_openSince[index] != None)
                        close(index);
            }
            if (auto finished = finishFixed()
                                    .and_then([&] { return finishUses(); })
                                    .and_then([&] { return finishRanges(); })
                                    .and_then([&] { return finishFixedWhileLive(); });
                !finished)
                return std::unexpected { finished.error() };
            return std::move(_facts);
        }

      private:
        void block(PhysicalRegister reg, uint32_t from, uint32_t to)
        {
            _fixed.emplace_back(registerIndex(reg), LiveRange { .start = from, .end = to });
        }

        /// Ends the physical register at @p index's open range: from its definition (or the block's entry) to
        /// its last read, or one position for a definition nothing reads.
        void close(uint32_t index)
        {
            auto const from = _openSince[index];
            auto const to = _lastRead[index] != None && _lastRead[index] > from ? _lastRead[index] : from + 1;
            _fixed.emplace_back(index, LiveRange { .start = from, .end = to });
            _openSince[index] = None;
        }

        void physicalRead(PhysicalRegister reg, uint32_t position)
        {
            auto const index = registerIndex(reg);
            if (_openSince[index] == None)
                _openSince[index] = _blockStart;
            _lastRead[index] = position;
        }

        void physicalWrite(PhysicalRegister reg, uint32_t from)
        {
            auto const index = registerIndex(reg);
            if (_openSince[index] != None)
                close(index);
            _openSince[index] = from;
            _lastRead[index] = None;
            _facts.written = _facts.written.with(reg);
        }

        /// Reads @p name at @p position: a use of a virtual register, or a read of a physical one.
        void readName(RegisterName const& name, uint32_t position)
        {
            if (name.kind == RegisterKind::Virtual)
                _uses.emplace_back(name.number, UseSite { .position = position, .kind = UseKind::Read });
            else if (name.kind == RegisterKind::Physical)
                physicalRead(name.physicalRegister(), position);
        }

        /// Makes @p a and @p b, copied in the current block, each other's partner where neither has one yet
        /// (the first pairing stays), and each other's loop partner where the copy is deeper in loops than
        /// their loop partner's (the first among equals); and, copied by an edge (@p pairing), each other's
        /// edge partner by the same rule.
        void pair(uint32_t a, uint32_t b, Pairing pairing) noexcept
        {
            if (a == b)
                return;
            auto const deepen = [&](std::pmr::vector<uint32_t>& partners,
                                    std::pmr::vector<uint32_t>& depths,
                                    uint32_t reg,
                                    uint32_t other) {
                if (partners[reg] == None || depths[reg] < _depth)
                {
                    partners[reg] = other;
                    depths[reg] = _depth;
                }
            };
            for (auto const& [reg, other]: { std::pair { a, b }, std::pair { b, a } })
            {
                if (_facts.partners[reg] == None)
                    _facts.partners[reg] = other;
                deepen(_facts.loopPartners, _facts.loopPartnerDepths, reg, other);
                if (pairing == Pairing::Edge)
                    deepen(_facts.edgePartners, _facts.edgePartnerDepths, reg, other);
            }
        }

        /// Pairs a register copy's virtual result with its virtual source.
        void readCopy(uint32_t instruction)
        {
            auto const operands = _function.operands(instruction);
            if (operands.size() < 2 || !_target.copiesRegister(_function.instruction(instruction).opcode))
                return;
            // holds_alternative and get, not get_if: GCC 14 at -O2 reads get_if of a span's element as a
            // possible null dereference (-Wnull-dereference).
            if (!std::holds_alternative<RegisterOperand>(operands[0])
                || !std::holds_alternative<RegisterOperand>(operands[1]))
                return;
            auto const& to = std::get<RegisterOperand>(operands[0]).name;
            auto const& from = std::get<RegisterOperand>(operands[1]).name;
            if (to.kind == RegisterKind::Virtual && from.kind == RegisterKind::Virtual)
                pair(to.number, from.number, Pairing::Copy);
        }

        /// Reads one instruction: its reads first, then its writes, as it does them.
        [[nodiscard]] bool readInstruction(uint32_t instruction)
        {
            readCopy(instruction);
            auto const position = _live.instructionPositions[instruction];
            auto const operands = _function.operands(instruction);
            auto const rows = _target.constraints(_function.instruction(instruction).opcode);
            for (auto const& operand: operands)
                if (auto const* address = std::get_if<MemoryOperand>(&operand))
                    for (auto const& part: address->registers())
                        readName(part, position);
            for (auto const index: std::views::iota(std::size_t { 0 }, operands.size()))
            {
                auto const* reg = std::get_if<RegisterOperand>(&operands[index]);
                if (reg == nullptr)
                    continue;
                auto const& row = rowOf(rows, index);
                if (reg->name.kind == RegisterKind::Physical)
                {
                    if (reg->role == OperandRole::Use || reg->role == OperandRole::UseDef)
                        physicalRead(reg->name.physicalRegister(), position);
                }
                else if (reg->name.kind == RegisterKind::Virtual && !row.fixed)
                    _uses.emplace_back(
                        reg->name.number,
                        UseSite { .position = position,
                                  .kind = reg->role == OperandRole::Use ? UseKind::Read : UseKind::Write,
                                  .subset = row.subset });
                else if (reg->name.kind == RegisterKind::Virtual && !readFixed(*reg, row, position))
                    return false;
            }
            // A clobber set is written before the physical definitions (none of which names one of its
            // registers: a call's results are virtual, fixed to their registers).
            for (auto const& operand: operands)
                if (auto const* clobber = std::get_if<ClobberOperand>(&operand))
                {
                    machine::forEachClobbered(
                        _target, *clobber, [&](PhysicalRegister reg) { physicalWrite(reg, position); });
                    // A Float register the convention preserves only in part (AAPCS64's low 64 bits of
                    // v8–v15) keeps no vector across the call: in a function of vectors, it is clobbered for
                    // every value (calleeSavedFor(), P5b Decision D4).
                    if (_function.wideValues() == machine::WideValues::Yes)
                        forEachPartlyPreserved(clobber->convention,
                                               [&](PhysicalRegister reg) { physicalWrite(reg, position); });
                }
            for (auto const& operand: operands)
                if (auto const* reg = std::get_if<RegisterOperand>(&operand);
                    reg != nullptr && reg->role != OperandRole::Use
                    && reg->name.kind == RegisterKind::Physical)
                    physicalWrite(reg->name.physicalRegister(),
                                  reg->role == OperandRole::Early ? position - 1 : position);
            return true;
        }

        /// Visits every allocatable Float register @p convention preserves, but not a vector's 16 bytes of.
        template <typename Visit>
        void forEachPartlyPreserved(machine::Convention convention, Visit const& visit) const
        {
            auto const& row = _target.conventionRow(convention);
            auto const whole = machine::calleeSavedFor(
                row, RegisterClass::Float, machine::bytesOf(machine::ValueWidth::Vector));
            for (auto const reg: _target.allocatable(RegisterClass::Float))
                if (row.calleeSaved.contains(reg) && !whole.contains(reg))
                    visit(reg);
        }

        /// Reads a virtual operand fixed to a register: the copies into and out of it, and where the copies
        /// take it. A definition's value starts after its copy out.
        [[nodiscard]] bool readFixed(RegisterOperand const& reg,
                                     OperandConstraint const& row,
                                     uint32_t position)
        {
            auto const fixed = PhysicalRegister { .registerClass = row.registerClass, .number = *row.fixed };
            auto const reads = reg.role == OperandRole::Use || reg.role == OperandRole::UseDef;
            auto const from = reg.role == OperandRole::Early ? position - 1 : position;
            if (reads)
            {
                _facts.copiesIn.push_back(
                    FixedCopy { .gap = position - 1, .reg = reg.name.number, .fixed = fixed });
                block(fixed, position - 1, position);
            }
            if (reg.role == OperandRole::Use)
                return true;
            // The copy out runs in the gap after, among its splits, which read before they write: so the
            // register is taken up to that gap only. An instruction must follow in the block.
            if (!_layout.isGap(position + 1))
                return false;
            _facts.copiesOut.push_back(
                FixedCopy { .gap = position + 1, .reg = reg.name.number, .fixed = fixed });
            block(fixed, reads ? position - 1 : from, position + 1);
            _facts.written = _facts.written.with(fixed);
            if (!reads)
                _trims.emplace_back(reg.name.number, from);
            return true;
        }

        /// The fixed ranges per register, merged.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] std::expected<void, CompileError> finishFixed()
        {
            using Keyed = std::pair<uint32_t, LiveRange>;
            if (auto sorted = countingSort<Keyed>(
                    _fixed,
                    { { .count = RegisterIndexCount, .of = [](Keyed const& entry) { return entry.first; } },
                      { .count = positions(), .of = [](Keyed const& entry) { return entry.second.start; } } },
                    _poll);
                !sorted)
                return sorted;
            auto merged = std::pmr::vector<std::pair<uint32_t, LiveRange>> { &_memory };
            for (auto const& [index, range]: _fixed)
            {
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                if (!merged.empty() && merged.back().first == index
                    && merged.back().second.end >= range.start)
                    merged.back().second.end = std::max(merged.back().second.end, range.end);
                else
                    merged.emplace_back(index, range);
            }
            if (auto built = _facts.fixed.build(merged, RegisterIndexCount, _poll); !built)
                return built;
            // Total orders: the copies of one gap come in operand order, which must not decide the code.
            auto const gap = CountingKey<FixedCopy> { .count = positions(),
                                                      .of = [](FixedCopy const& copy) { return copy.gap; } };
            auto const fixed =
                CountingKey<FixedCopy> { .count = RegisterIndexCount, .of = [](FixedCopy const& copy) {
                                            return registerIndex(copy.fixed);
                                        } };
            auto const reg = CountingKey<FixedCopy> { .count = _function.virtualRegisterCount(),
                                                      .of = [](FixedCopy const& copy) { return copy.reg; } };
            return countingSort(_facts.copiesIn, { gap, fixed, reg }, _poll)
                .and_then([&] { return countingSort(_facts.copiesOut, { reg, gap, fixed }, _poll); })
                .and_then([&] {
                    return _facts.copiesInOf.buildByCounting(
                        _function.virtualRegisterCount(),
                        [&](auto const& sink) -> std::expected<void, CompileError> {
                            for (auto const& copy: _facts.copiesIn)
                                sink(copy.reg, copy);
                            return {};
                        },
                        _poll);
                });
        }

        /// How many positions the layout numbers: what a position lies below.
        [[nodiscard]] uint64_t positions() const noexcept { return uint64_t { _layout.end() } + 1; }

        /// The use sites by register, one per position: a write if any operand there writes. The sites were
        /// found in layout order, so each register's are in position order already: a (stable) count by
        /// register orders them, polled, where a sort of millions of sites would take n log n without a poll.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] std::expected<void, CompileError> finishUses()
        {
            using Keyed = std::pair<uint32_t, UseSite>;
            auto const registers = _function.virtualRegisterCount();
            if (auto sorted = countingSort<Keyed>(
                    _uses,
                    { { .count = registers, .of = [](Keyed const& entry) { return entry.first; } } },
                    _poll);
                !sorted)
                return sorted;
            auto sorted = std::move(_uses);
            // Merged in place: kept trails the site read, so each write lands behind it.
            auto kept = std::size_t { 0 };
            for (auto const index: std::views::iota(std::size_t { 0 }, sorted.size()))
            {
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                auto const [reg, site] = sorted[index];
                if (kept != 0 && sorted[kept - 1].first == reg)
                {
                    auto& last = sorted[kept - 1].second;
                    Require(last.position <= site.position); // the layout order the count relies on
                    if (last.position == site.position)
                    {
                        last.kind = std::max(last.kind, site.kind);
                        last.subset = machine::narrowerOf(last.subset, site.subset);
                        continue;
                    }
                }
                sorted[kept++] = std::pair { reg, site };
            }
            sorted.resize(kept);
            return _facts.narrowUses
                .buildByCounting(
                    registers,
                    [&](auto const& sink) -> std::expected<void, CompileError> {
                        for (auto const& [reg, site]: sorted)
                            if (site.subset != RegisterSubset::All)
                                sink(reg, site);
                        return {};
                    },
                    _poll)
                .and_then([&] { return _facts.uses.build(sorted, registers, _poll); });
        }

        /// The live ranges, a fixed definition's starting after its copy out.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] std::expected<void, CompileError> finishRanges()
        {
            using Trim = std::pair<uint32_t, uint32_t>;
            if (auto sorted = countingSort<Trim>(
                    _trims,
                    { { .count = _function.virtualRegisterCount(),
                        .of = [](Trim const& trim) { return trim.first; } },
                      { .count = positions(), .of = [](Trim const& trim) { return trim.second; } } },
                    _poll);
                !sorted)
                return sorted;
            auto ranges = std::pmr::vector<std::pair<uint32_t, LiveRange>> { &_memory };
            for (auto const reg: std::views::iota(uint32_t { 0 }, _function.virtualRegisterCount()))
                for (auto range: _live.intervals[reg].ranges)
                {
                    if (auto polled = _poll.step(1); !polled)
                        return polled;
                    if (std::ranges::binary_search(_trims, std::pair { reg, range.start }))
                        range.start += range.start % 2 == 0 ? 1 : 2;
                    if (range.start < range.end)
                        ranges.emplace_back(reg, range);
                }
            return _facts.ranges.build(ranges, _function.virtualRegisterCount(), _poll);
        }

        /// Per register with a loop partner, the registers of the partner's class a fixed range takes
        /// somewhere the partner is live inside the loops of their copy: the partner's ranges walked once per
        /// register of its class and copy depth, a binary search each and the fixed ranges they meet, counted
        /// on the poll.
        /// @return Nothing; or Cancelled.
        [[nodiscard]] std::expected<void, CompileError> finishFixedWhileLive()
        {
            auto const registers = _function.virtualRegisterCount();
            _facts.fixedWhileLive.assign(registers, RegisterSet {});
            // Per partner and copy depth, its set once read off: two registers copied to or from one
            // partner at the same depth share it.
            auto known = std::pmr::map<std::pair<uint32_t, uint32_t>, RegisterSet> { &_memory };
            for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
            {
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                auto const partner = _facts.loopPartners[reg];
                if (partner == None)
                    continue;
                auto const depth = _facts.loopPartnerDepths[reg];
                if (auto const found = known.find({ partner, depth }); found != known.end())
                {
                    _facts.fixedWhileLive[reg] = found->second;
                    continue;
                }
                auto const ranges = _facts.ranges.of(partner);
                auto set = RegisterSet {};
                for (auto const candidate: _target.allocatable(_facts.classes[partner]))
                {
                    if (auto polled = _poll.step(ranges.size()); !polled)
                        return polled;
                    auto const fixed = _facts.fixed.of(registerIndex(candidate));
                    auto walked = std::size_t { 0 };
                    // A fixed range lies in one block: where it meets the partner tells the loops it is in.
                    auto const taken = std::ranges::any_of(ranges, [&](LiveRange range) {
                        for (auto met = std::ranges::partition_point(
                                 fixed, [&](LiveRange held) { return held.end <= range.start; });
                             met != fixed.end() && met->start < range.end;
                             ++met)
                        {
                            ++walked;
                            if (_layout.loopDepth(_layout.slotOf(std::max(range.start, met->start))) >= depth)
                                return true;
                        }
                        return false;
                    });
                    if (auto polled = _poll.step(walked); !polled)
                        return polled;
                    if (taken)
                        set = set.with(candidate);
                }
                known.emplace(std::pair { partner, depth }, set);
                _facts.fixedWhileLive[reg] = set;
            }
            return {};
        }

        MachineFunction const& _function;
        machine::ITarget const& _target;
        LiveIntervals const& _live;
        Layout const& _layout;
        CancellationPoll _poll;
        std::pmr::memory_resource& _memory;
        Facts _facts;
        std::pmr::vector<std::pair<uint32_t, UseSite>> _uses;    ///< (register, where it needs one)
        std::pmr::vector<std::pair<uint32_t, LiveRange>> _fixed; ///< (register index, range)
        std::pmr::vector<std::pair<uint32_t, uint32_t>> _trims;  ///< (register, definition's start)
        std::array<uint32_t, RegisterIndexCount> _openSince {};  ///< Per register index, in the block.
        std::array<uint32_t, RegisterIndexCount> _lastRead {};   ///< Per register index, in the block.
        uint32_t _blockStart = 0;
        uint32_t _depth = 0; ///< The current block's loop depth (Layout::loopDepth()).
    };

    /// Where a child of an interval lives.
    enum class Placement : uint8_t
    {
        Unplaced, ///< Not yet decided: in the scan's queue.
        Register, ///< In a register.
        Slot,     ///< In its virtual register's spill slot.
    };

    /// What a child is: a part of the interval that may be evicted, or a window around one use that may not.
    enum class ChildKind : uint8_t
    {
        Part,   ///< A part of its interval: the whole of it, a prefix or a remainder.
        Window, ///< The window of one use of an evicted interval, never evicted itself.
    };

    /// Whether a value is live past a position.
    enum class Across : uint8_t
    {
        No,  ///< It is not: dead there, or read there for the last time.
        Yes, ///< It is.
    };

    /// What is left of a child to place after a safepoint took the value out of its register.
    enum class Remains : uint8_t
    {
        Nothing, ///< Nothing: the child rests in its slot whole.
        Part,    ///< Its part before the safepoint, placed as any child is.
    };

    /// A child of a virtual register's interval: its positions [from, to), split at split points.
    struct Child
    {
        uint32_t reg = 0;  ///< The virtual register.
        uint32_t from = 0; ///< Its first position.
        uint32_t to = 0;   ///< One past its last.
        Placement placement = Placement::Unplaced;
        PhysicalRegister physical {}; ///< Its register, when placed in one.
        ChildKind kind = ChildKind::Part;
    };

    /// One range a register holds: its end and the child it is of.
    struct HeldRange
    {
        uint32_t end = 0;
        uint32_t child = 0;
    };

    /// What a register holds: per range start, its end and the child.
    using Holding = std::pmr::map<uint32_t, HeldRange>;

    /// What becomes of an Abandonable's object when it goes.
    enum class Teardown : uint8_t
    {
        Destroy, ///< Its destructor runs, as any object's.
        Abandon, ///< Its destructor is skipped: its memory goes back with the function arena's chunks.
    };

    /// An object a cancelled compile abandons rather than destroys. Destroying a tree of millions of nodes
    /// walks every one of them to free it, and at CompileLimits::maxFunctionInstructions that walk is most
    /// of a cancelled compile's unwinding (P5 Task 18: 76 % of it, ~150 ms, measured with perf), while the
    /// function arena gives the same memory back chunk by chunk anyway. Skipping a destructor is defined
    /// behaviour when nothing depends on its effects (C++23 [basic.life]/5): so T must hold nothing but
    /// memory of the FunctionArena the allocation is given (IRegisterAllocator::allocate() takes no other
    /// resource), and values that own nothing.
    template <typename T>
    class Abandonable
    {
      public:
        /// Constructs the object from @p arguments.
        template <typename... Arguments>
        explicit Abandonable(Arguments&&... arguments): value(std::forward<Arguments>(arguments)...)
        {
        }

        Abandonable(Abandonable const&) = delete;
        Abandonable(Abandonable&&) = delete;
        Abandonable& operator=(Abandonable const&) = delete;
        Abandonable& operator=(Abandonable&&) = delete;

        ~Abandonable()
        {
            if (_teardown == Teardown::Destroy)
                std::destroy_at(&value); // uncovered(abandonable-destroyed)
        }

        /// The object.
        /// @return It.
        [[nodiscard]] T& operator*() noexcept { return value; }

        /// The object.
        /// @return It.
        [[nodiscard]] T const& operator*() const noexcept { return value; }

        /// Leaves the object to its arena: its destructor will not run.
        void abandon() noexcept { _teardown = Teardown::Abandon; }

      private:
        // An anonymous union's member, whose lifetime the class ends itself, or leaves to the arena.
        union {
            T value;
        };
        Teardown _teardown = Teardown::Destroy;
    };

    /// The scan: the intervals' children by start, and what each register holds.
    class Scan
    {
      public:
        Scan(MachineFunction const& function,
             machine::ITarget const& target,
             Facts const& facts,
             Layout const& layout,
             intermediate::IInterruption const& interruption,
             std::pmr::memory_resource& memory):
            _target { target },
            _facts { facts },
            _layout { layout },
            _interruption { interruption },
            _children { &memory },
            _queue { &memory },
            _holdings { &memory },
            _hints(function.virtualRegisterCount(), None, &memory),
            // Every child the scan makes consumes a use, or ends its interval's work: the bound it is held
            // to.
            _childBound { (8 * (std::size_t { function.virtualRegisterCount() } + facts.uses.size())) + 16 }
        {
            (*_holdings).reserve(RegisterIndexCount);
            for ([[maybe_unused]] auto const index: std::views::iota(uint32_t { 0 }, RegisterIndexCount))
                (*_holdings).emplace_back();
        }

        /// Leaves what the registers hold to the function arena instead of freeing it node by node: the arena
        /// gives it back whole once the function's compile ends, however it ends.
        void abandonHoldings() noexcept { _holdings.abandon(); }

        /// Runs the scan to its end: queues each register's first child, each counted on a poll (a push onto
        /// a heap of millions), then places the children in order.
        [[nodiscard]] std::expected<void, CompileError> run()
        {
            // Asked once before anything, as the scan always has: a cancelled compile allocates no function.
            if (_interruption.control() == intermediate::WalkControl::Stop)
                return std::unexpected { CompileError { .code = CompileErrorCode::Cancelled } };
            auto poll = CancellationPoll { _interruption };
            for (auto const reg: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_hints.size())))
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                auto const ranges = _facts.ranges.of(reg);
                if (ranges.empty())
                    continue;
                enqueue(
                    newChild(Child { .reg = reg, .from = ranges.front().start, .to = ranges.back().end }));
            }
            auto reached = uint32_t { 0 };
            auto counted = _steps; // the work counted on the poll so far
            while (!_queue.empty())
            {
                // The work of the child placed before, its ranges visited and holders ranked included.
                if (auto polled = poll.step(1 + _steps - counted); !polled)
                    return polled;
                counted = _steps;
                ++_steps;
                std::ranges::pop_heap(_queue, std::greater {});
                auto const [position, child] = _queue.back();
                _queue.pop_back();
                // The scan only moves forward: every child it makes starts at or after the one it places, so
                // what a register holds is only ever of children placed at or before here.
                if (position < reached)
                    return refused(); // uncovered(allocator-invariant)
                reached = position;
                if (auto placed = place(child, position); !placed)
                    return placed;
                if (_children.size() > _childBound)
                    return refused(); // uncovered(allocator-invariant)
            }
            return {};
        }

        [[nodiscard]] std::span<Child const> children() const noexcept { return _children; }

        /// The work done: children taken, ranges visited and holders ranked.
        [[nodiscard]] uint64_t steps() const noexcept { return _steps; }

      private:
        [[nodiscard]] uint32_t newChild(Child child)
        {
            auto const index = static_cast<uint32_t>(_children.size());
            _children.push_back(child);
            return index;
        }

        /// The live ranges of @p child, clipped to it.
        template <typename Visit>
        void forEachRange(uint32_t child, Visit const& visit) const
        {
            auto const part = _children[child]; // a copy: a visit may add children, which moves them
            auto const ranges = _facts.ranges.of(part.reg);
            auto const first =
                std::ranges::partition_point(ranges, [&](LiveRange range) { return range.end <= part.from; });
            for (auto const& range: std::span { first, ranges.end() })
            {
                ++_steps;
                if (range.start >= part.to)
                    return;
                if (!visit(LiveRange { .start = std::max(range.start, part.from),
                                       .end = std::min(range.end, part.to) }))
                    return;
            }
        }

        /// The first position of @p child at which its register is live; None if never.
        [[nodiscard]] uint32_t firstLive(uint32_t child) const
        {
            auto first = None;
            forEachRange(child, [&](LiveRange range) {
                first = range.start;
                return false;
            });
            return first;
        }

        void enqueue(uint32_t child)
        {
            auto const position = firstLive(child);
            Require(position != None); // every child the scan makes holds a live position of its value
            _queue.emplace_back(position, child);
            std::ranges::push_heap(_queue, std::greater {});
        }

        /// The first use of @p reg in [from, to]: a child [from, to) reads a use at its end, to, from to − 1.
        [[nodiscard]] uint32_t firstUse(uint32_t reg, uint32_t from, uint32_t to) const noexcept
        {
            auto const uses = _facts.uses.of(reg);
            auto const found = std::ranges::lower_bound(uses, from, {}, &UseSite::position);
            return found == uses.end() || found->position > to ? None : found->position;
        }

        /// Whether @p reg's use at @p position only reads it.
        [[nodiscard]] bool onlyReadsAt(uint32_t reg, uint32_t position) const noexcept
        {
            auto const uses = _facts.uses.of(reg);
            auto const found = std::ranges::lower_bound(uses, position, {}, &UseSite::position);
            return found != uses.end() && found->position == position && found->kind == UseKind::Read;
        }

        /// The first position where @p child's ranges meet what @p reg holds; None if they never do.
        [[nodiscard]] uint32_t heldConflict(uint32_t child, PhysicalRegister reg) const
        {
            auto const& holding = (*_holdings)[registerIndex(reg)];
            auto conflict = None;
            forEachRange(child, [&](LiveRange range) {
                auto const after = holding.upper_bound(range.start);
                if (after != holding.begin() && std::prev(after)->second.end > range.start)
                    conflict = range.start;
                else if (after != holding.end() && after->first < range.end)
                    conflict = after->first;
                return conflict == None;
            });
            return conflict;
        }

        /// The first position before @p limit where @p child's ranges meet a fixed range of @p reg.
        [[nodiscard]] uint32_t fixedConflict(uint32_t child,
                                             PhysicalRegister reg,
                                             uint32_t limit = None) const
        {
            auto const fixed = _facts.fixed.of(registerIndex(reg));
            auto conflict = None;
            forEachRange(child, [&](LiveRange range) {
                if (range.start >= limit)
                    return false;
                auto const found = std::ranges::partition_point(
                    fixed, [&](LiveRange taken) { return taken.end <= range.start; });
                if (found != fixed.end() && found->start < range.end)
                    conflict = std::max(range.start, found->start);
                return conflict == None;
            });
            return conflict < limit ? conflict : None;
        }

        /// The first position before @p limit from which @p child may not hold @p reg, for a use of its whose
        /// operand takes a subset of the class without it (P5b D26: xmm16 to xmm31 at a row without an EVEX
        /// form): the gap before the use, where the value moves into a register of the subset, or the child's
        /// start; None if none of its uses up to its end asks so. A child [from, to) reads a use at its end.
        [[nodiscard]] uint32_t subsetConflict(uint32_t child,
                                              PhysicalRegister reg,
                                              uint32_t limit = None) const
        {
            auto const& part = _children[child];
            auto const narrow = _facts.narrowUses.of(part.reg);
            for (auto const& site: std::span {
                     std::ranges::lower_bound(narrow, part.from, {}, &UseSite::position), narrow.end() })
            {
                ++_steps;
                if (site.position > part.to)
                    break;
                if (machine::holds(site.subset, reg.number))
                    continue;
                auto const conflict = std::max(site.position - 1, part.from);
                return conflict < limit ? conflict : None;
            }
            return None;
        }

        /// The register index of @p reg's first copy into a fixed operand in [@p from, @p to); None if none.
        [[nodiscard]] uint32_t nextCopyTarget(uint32_t reg, uint32_t from, uint32_t to) const noexcept
        {
            auto const copies = _facts.copiesInOf.of(reg);
            auto const found = std::ranges::lower_bound(copies, from, {}, &FixedCopy::gap);
            return found != copies.end() && found->gap < to ? registerIndex(found->fixed) : None;
        }

        /// fixedConflict() for @p reg, past the gaps where @p child's value is copied into @p reg for a fixed
        /// operand: a fixed range met only within such a gap [g, g + 1) is the copy's own, which the register
        /// then makes a no-op, so the child may hold @p reg through it. A range that goes on past the gap
        /// (the instruction writes or clobbers the register) still conflicts where the child meets it outside
        /// the gap.
        [[nodiscard]] uint32_t fixedConflictPastOwnCopies(uint32_t child, PhysicalRegister reg) const
        {
            auto const fixed = _facts.fixed.of(registerIndex(reg));
            auto const copies = _facts.copiesInOf.of(_children[child].reg);
            auto const ownCopyAt = [&](uint32_t gap) {
                return std::ranges::any_of(std::ranges::equal_range(copies, gap, {}, &FixedCopy::gap),
                                           [&](FixedCopy const& copy) { return copy.fixed == reg; });
            };
            auto conflict = None;
            forEachRange(child, [&](LiveRange range) {
                for (auto found = std::ranges::partition_point(
                         fixed, [&](LiveRange taken) { return taken.end <= range.start; });
                     found != fixed.end() && found->start < range.end;
                     ++found)
                {
                    ++_steps;
                    auto const from = std::max(range.start, found->start);
                    auto const to = std::min(range.end, found->end);
                    if (to == from + 1 && ownCopyAt(from))
                        continue;
                    conflict = from;
                    return false;
                }
                return true;
            });
            return conflict;
        }

        /// Splits @p child at split point @p at: it keeps [from, at), and the new child takes [at, to).
        [[nodiscard]] uint32_t split(uint32_t child, uint32_t at)
        {
            auto rest = _children[child];
            rest.from = at;
            rest.kind = ChildKind::Part;
            _children[child].to = at;
            return newChild(rest);
        }

        void assign(uint32_t child, PhysicalRegister reg)
        {
            auto& holding = (*_holdings)[registerIndex(reg)];
            forEachRange(child, [&](LiveRange range) {
                holding.emplace(range.start, HeldRange { .end = range.end, .child = child });
                return true;
            });
            _children[child].placement = Placement::Register;
            _children[child].physical = reg;
            _hints[_children[child].reg] = registerIndex(reg);
        }

        void spill(uint32_t child) { _children[child].placement = Placement::Slot; }

        /// Where an eviction at @p position cuts @p holder: the split point before its first live position at
        /// or after @p position; or, where that is inside loops the holder enters with its value and reads or
        /// writes nowhere in from their headers up to the cut, the entry of the outermost of them. A value a
        /// loop carries through without touching then rests in its slot for the whole loop, stored once on
        /// the way in, not stored in every iteration and reloaded at its back edge.
        [[nodiscard]] uint32_t evictionCut(uint32_t holder, uint32_t position) const
        {
            auto resume = None;
            forEachRange(holder, [&](LiveRange range) {
                if (range.end <= position)
                    return true;
                resume = std::max(range.start, position);
                return false;
            });
            Require(resume != None);
            return loopEntryCut(holder, std::max(_layout.splitBefore(resume), _children[holder].from));
        }

        /// @p cut, a split point of @p holder; or, where that is inside loops the holder is live at the entry
        /// of and reads or writes nowhere in from their headers up to @p cut, the entry of the outermost of
        /// them. That is the holder's own start where it begins at such a loop's header (a parameter the loop
        /// carries through untouched): it then holds no register in the loop at all.
        [[nodiscard]] uint32_t loopEntryCut(uint32_t holder, uint32_t cut) const
        {
            auto const& child = _children[holder];
            auto const uses = _facts.uses.of(child.reg);
            for (auto head = _layout.loopHead(_layout.slotOf(cut)); head != None;
                 head = _layout.parentLoopHead(head))
            {
                auto const entry = _layout.start(head);
                if (entry < child.from || entry >= cut)
                    break;
                auto const first = std::ranges::lower_bound(uses, entry, {}, &UseSite::position);
                if (first != uses.end() && first->position < cut)
                    break;
                cut = entry;
            }
            return cut;
        }

        /// Takes @p reg from @p holder from @p cut on: that part goes to the stack slot, with a window child
        /// around each of its uses after @p cut. @p cut is a split point, or the position of an instruction
        /// that only reads the holder, which keeps its register up to that read.
        void evict(uint32_t holder, PhysicalRegister reg, uint32_t cut)
        {
            auto const original = _children[holder];

            auto& holding = (*_holdings)[registerIndex(reg)];
            forEachRange(holder, [&](LiveRange range) {
                if (range.end <= cut)
                    return true;
                if (range.start >= cut)
                    holding.erase(range.start);
                else
                    holding[range.start].end = cut;
                return true;
            });
            _children[holder].to = cut;
            spillWithWindows(original.reg, cut, original.to);
        }

        /// Places [@p cut, @p end) of @p reg in its slot, with a window child around each of its uses after
        /// @p cut: a read's ends at the read (the value leaves the register there), a write's in the gap
        /// after.
        void spillWithWindows(uint32_t reg, uint32_t cut, uint32_t end)
        {
            auto const original = Child { .reg = reg, .from = cut, .to = end };
            auto next = cut;
            auto const uses = _facts.uses.of(original.reg);
            for (auto const& site:
                 std::span { std::ranges::upper_bound(uses, cut, {}, &UseSite::position), uses.end() })
            {
                auto const use = site.position;
                if (use > original.to)
                    break;
                // A read needs the register up to the read, and may leave it there; a write from the write
                // on, to the gap after.
                auto const from = std::max(use - 1, next);
                auto const to = site.kind == UseKind::Read && _layout.isInstruction(use)
                                    ? std::min(use, original.to)
                                    : std::min(_layout.splitAfter(use), original.to);
                Require(from < to); // uses are two apart, so windows never overlap
                if (from > next)
                    spill(newChild(Child { .reg = original.reg, .from = next, .to = from }));
                enqueue(newChild(
                    Child { .reg = original.reg, .from = from, .to = to, .kind = ChildKind::Window }));
                next = to;
            }
            if (next < original.to)
                spill(newChild(Child { .reg = original.reg, .from = next, .to = original.to }));
        }

        /// The loop depth of the block where @p reg is first live: its definition's, or a parameter's
        /// block's.
        [[nodiscard]] uint32_t definitionDepth(uint32_t reg) const noexcept
        {
            auto const ranges = _facts.ranges.of(reg);
            return ranges.empty() ? 0 : _layout.loopDepth(_layout.slotOf(ranges.front().start));
        }

        /// Whether @p partner, @p reg's loop partner, is joined to it by a loop's back edge: the copy between
        /// them in a loop, and both defined as deep in loops as it, as a value made in a loop and its
        /// header's parameter are. A copy out of a loop, into a parameter of a block after it, runs once per
        /// exit.
        [[nodiscard]] bool isBackEdgePartner(uint32_t reg, uint32_t partner) const noexcept
        {
            auto const copyDepth = partner != None ? _facts.loopPartnerDepths[reg] : 0;
            return copyDepth > 0 && std::min(definitionDepth(reg), definitionDepth(partner)) >= copyDepth;
        }

        /// The first safepoint within @p child that its value is a root of and live past, where a collection
        /// may move it (Facts::rootSites); None if there is none.
        [[nodiscard]] uint32_t movingCrossing(uint32_t child) const
        {
            auto const part = _children[child];
            auto const sites = _facts.rootSites.of(part.reg);
            for (auto const site: std::span { std::ranges::lower_bound(sites, part.from), sites.end() })
            {
                ++_steps;
                if (site >= part.to)
                    break;
                // Live past it: a range of the child that holds it and goes on after it. One that ends at it
                // is a read there, the value's last within the child.
                auto across = Across::No;
                forEachRange(child, [&](LiveRange range) {
                    if (range.end <= site)
                        return true;
                    across = range.start <= site ? Across::Yes : Across::No;
                    return false;
                });
                if (across == Across::Yes)
                    return site;
            }
            return None;
        }

        /// Takes @p child out of any register across @p crossing, a safepoint a collection at may move what
        /// the child's value refers to (movingCrossing()): the child keeps up to the gap before it, the value
        /// rests in its root cell from there (with a window for a read at the safepoint itself) up to the gap
        /// before its next use past it, and a new child, placed afresh, takes it from there, reloaded from
        /// the cell the collection updated. So no register, callee-saved or not, holds a reference across a
        /// safepoint (P20 Decision D6).
        /// @return Whether the child itself is still to be placed: Part; or Nothing, now in its slot whole.
        [[nodiscard]] Remains leaveAcross(uint32_t child, uint32_t crossing)
        {
            auto const original = _children[child]; // a copy: newChild() moves the children
            auto const resume = firstUse(original.reg, crossing + 1, original.to);
            auto const end = resume == None ? original.to : resume - 1;
            if (end < original.to)
                enqueue(newChild(Child { .reg = original.reg, .from = end, .to = original.to }));
            auto const cut = std::max(_layout.splitBefore(crossing), original.from);
            if (cut > original.from)
            {
                _children[child].to = cut;
                spillWithWindows(original.reg, cut, end);
                return Remains::Part;
            }
            // The child starts in the safepoint's own gap: it keeps a register up to a read at the safepoint,
            // if there is one, and the slot from there.
            auto const read = firstUse(original.reg, original.from, crossing);
            if (read == None)
            {
                _children[child].to = end;
                spill(child);
                return Remains::Nothing;
            }
            _children[child].to = read;
            spillWithWindows(original.reg, read, end);
            return Remains::Part;
        }

        /// Places @p child, first live at @p position.
        [[nodiscard]] std::expected<void, CompileError> place(uint32_t child, uint32_t position)
        {
            if (auto const crossing = movingCrossing(child); crossing != None)
            {
                if (leaveAcross(child, crossing) == Remains::Nothing)
                    return {};
                // Live before the safepoint only from its own gap on: what is left holds no live position.
                // That takes a range across the safepoint that begins at its split point or at the safepoint
                // itself while the child began before, in a hole of the value: a second definition, as a root
                // has none (verifyRootCells()).
                if (firstLive(child) == None)
                // uncovered-begin(root-defined-once)
                {
                    spill(child);
                    return {};
                }
                // uncovered-end(root-defined-once)
            }
            auto const reg = _children[child].reg;
            auto const registers = _target.allocatable(_facts.classes[reg]);
            auto const use = firstUse(reg, position, _children[child].to);
            auto const partner = _facts.partners[reg];
            // The register it took before; else the one its next copy into a fixed operand goes to, which
            // that copy then need not move; else its partner's.
            auto const hint = [&] {
                if (_hints[reg] != None)
                    return _hints[reg];
                if (auto const copied = nextCopyTarget(reg, position, _children[child].to); copied != None)
                    return copied;
                if (partner == None || _hints[partner] != None)
                    return partner != None ? _hints[partner] : None;
                // A partner not placed yet: the register its next copy into a fixed operand goes to, so that
                // the copy between them and that copy both vanish.
                return nextCopyTarget(partner, position, None);
            }();
            auto best = std::optional<PhysicalRegister> {};
            auto bestFree = uint32_t { 0 };
            auto bestRank = 0;
            auto whole = std::optional<PhysicalRegister> {};
            auto wholeRank = 0;
            auto const loopPartner = _facts.loopPartners[reg];
            auto const loopPartnerRegister = isBackEdgePartner(reg, loopPartner) ? _hints[loopPartner] : None;
            for (auto const candidate: registers)
            {
                auto const free = std::min({ heldConflict(child, candidate),
                                             fixedConflictPastOwnCopies(child, candidate),
                                             subsetConflict(child, candidate) });
                // The register this one took before; then one its loop partner can keep too (no fixed operand
                // takes it while the partner lives), so that the copy between them in the loop vanishes;
                // among those, the one a back-edge partner took (isBackEdgePartner()), which makes the copy
                // between them one onto itself, before the hint (one it is copied into, or the partner's):
                // the back edge's copy runs on every iteration, and a loop-carried value copied into a fixed
                // operand at the exit no longer crosses its parameter's register, a swap cycle on the back
                // edge.
                auto const rank =
                    (_hints[reg] != None && registerIndex(candidate) == hint ? 8 : 0)
                    + (loopPartner != None && !_facts.fixedWhileLive[reg].contains(candidate) ? 4 : 0)
                    + (registerIndex(candidate) == loopPartnerRegister ? 2 : 0)
                    + (registerIndex(candidate) == hint ? 1 : 0);
                // Free throughout, but for the child's own copies into it, which it makes no-ops: the best
                // ranked.
                if (free == None && (!whole || rank > wholeRank))
                {
                    whole = candidate;
                    wholeRank = rank;
                }
                // Else free the longest; among those free as long, the best ranked too: a loop header's
                // parameter live past a call after the loop (a countdown a leaf's call takes on, #42) is free
                // nowhere throughout, and the register its poll's copy can keep still spares the loop two
                // copies.
                if (!best || free > bestFree || (free == bestFree && rank > bestRank))
                {
                    best = candidate;
                    bestFree = free;
                    bestRank = rank;
                }
            }
            if (whole)
            {
                assign(child, *whole);
                return {};
            }
            if (!best)
                return refused(); // a class without registers
            if (use == None)
            {
                // Nothing needs a register: keep one while it is free, then the slot.
                auto const at = _layout.splitBefore(bestFree);
                if (at > position)
                {
                    auto const rest = split(child, at);
                    assign(child, *best);
                    spill(rest);
                }
                else
                    spill(child);
                return {};
            }
            auto const need = _layout.splitAfter(use);
            if (bestFree >= need)
            {
                auto const rest = split(child, _layout.splitBefore(bestFree));
                assign(child, *best);
                enqueue(rest);
                return {};
            }
            if (leavesAtRead(reg, use) && bestFree >= use)
            {
                // Free up to the read, which is all it needs: keep the register for it, then the slot.
                keepUpToTheRead(child, *best, use);
                return {};
            }
            return placeBlocked(child, position, use, need);
        }

        /// The child holding @p reg somewhere in [@p range.start, @p range.end), the first by position; None.
        [[nodiscard]] uint32_t holderIn(PhysicalRegister reg, LiveRange range) const
        {
            auto const& holding = (*_holdings)[registerIndex(reg)];
            auto after = holding.upper_bound(range.start);
            if (after != holding.begin() && std::prev(after)->second.end > range.start)
                return std::prev(after)->second.child;
            return after != holding.end() && after->first < range.end ? after->second.child : None;
        }

        /// Whether an eviction at @p position, for a child whose first use @p use is a definition there, may
        /// leave @p holder its register up to its read at @p position (it leaves for its slot in the gap
        /// before, and the instruction still reads the register).
        [[nodiscard]] bool leavesAtTheRead(uint32_t holder, uint32_t position, uint32_t use) const noexcept
        {
            auto const& held = _children[holder];
            return use == position && held.from < position
                   && firstUse(held.reg, position, held.to) == position && leavesAtRead(held.reg, position);
        }

        /// When the holders of @p reg that @p child meets before @p reach next need it: the soonest of them,
        /// a window's never (it is never evicted), None if no holder is met. The walk stops at the first
        /// holder needing it no later than @p bound, where the register can no longer win: it then returns
        /// that need.
        [[nodiscard]] uint32_t holdersNeed(uint32_t child,
                                           PhysicalRegister reg,
                                           uint32_t position,
                                           uint32_t use,
                                           uint32_t reach,
                                           uint32_t bound) const
        {
            auto const& holding = (*_holdings)[registerIndex(reg)];
            auto soonest = None;
            forEachRange(child, [&](LiveRange range) {
                if (range.start >= reach)
                    return false;
                auto entry = holding.upper_bound(range.start);
                if (entry != holding.begin() && std::prev(entry)->second.end > range.start)
                    --entry;
                while (entry != holding.end() && entry->first < std::min(range.end, reach))
                {
                    ++_steps;
                    auto const holder = entry->second.child;
                    ++entry;
                    auto next = nextUseOf(holder, position);
                    if (leavesAtTheRead(holder, position, use))
                        next = firstUse(_children[holder].reg, position + 1, _children[holder].to);
                    soonest = std::min(soonest, next);
                    if (soonest <= bound)
                        return false;
                }
                return true;
            });
            return soonest;
        }

        /// When @p holder next needs its register, for ranking it against an eviction: a window never.
        [[nodiscard]] uint32_t nextUseOf(uint32_t holder, uint32_t position) const noexcept
        {
            auto const& held = _children[holder];
            return held.kind == ChildKind::Window ? 0 : firstUse(held.reg, position, held.to);
        }

        /// Whether @p reg's use at @p position may be its last in a register for now: an instruction that
        /// only reads it, which it may leave the register at.
        [[nodiscard]] bool leavesAtRead(uint32_t reg, uint32_t position) const noexcept
        {
            return _layout.isInstruction(position) && onlyReadsAt(reg, position);
        }

        /// Gives @p child @p reg up to its read at @p use, and the slot from there, with windows for its
        /// later uses.
        void keepUpToTheRead(uint32_t child, PhysicalRegister reg, uint32_t use)
        {
            auto const to = _children[child].to;
            _children[child].to = use;
            assign(child, reg);
            if (use < to)
                spillWithWindows(_children[child].reg, use, to);
        }

        /// Places @p child, first live at @p position, when no register is free up to its first use @p use.
        [[nodiscard]] std::expected<void, CompileError> placeBlocked(uint32_t child,
                                                                     uint32_t position,
                                                                     uint32_t use,
                                                                     uint32_t need)
        {
            auto const reg = _children[child].reg;
            // How far the child needs the register: to the read, which it may leave the register at, or past
            // the use.
            auto const reach = leavesAtRead(reg, use) ? use : need;
            auto best = std::optional<PhysicalRegister> {};
            auto bestNext = uint32_t { 0 };
            for (auto const candidate: _target.allocatable(_facts.classes[reg]))
            {
                if (fixedConflict(child, candidate, reach) != None
                    || subsetConflict(child, candidate, reach) != None)
                    continue;
                // Ranked by the soonest need of every holder met up to the reach (Wimmer and Franz's next-use
                // position); free up to it (the first conflict a fixed range past it), the register ranks
                // above all. A register whose holders need it by the use, or by the best one's need, loses
                // whatever else it holds: its ranking stops there.
                auto const next =
                    holdersNeed(child, candidate, position, use, reach, std::max(use, bestNext));
                if (!best || next > bestNext)
                {
                    best = candidate;
                    bestNext = next;
                }
            }
            if (!best || bestNext <= use)
            {
                // Every holder needs its register first: wait in the slot until the gap before the use.
                auto const at = use - 1;
                if (at <= position)
                    return refused(); // the instruction asks for more registers than there are
                auto const rest = split(child, at);
                spill(child);
                enqueue(rest);
                return {};
            }
            // The child keeps the register up to its next fixed range, or up to its read when that range
            // starts at the read itself; or up to a later use the register lies outside the subset of.
            auto const fixed = std::min(fixedConflict(child, *best), subsetConflict(child, *best));
            auto const original = _children[child].to;
            auto const keepsToTheRead = fixed != None && fixed < need;
            if (keepsToTheRead)
                _children[child].to = use;
            else if (fixed != None && _layout.splitBefore(fixed) < original)
                enqueue(split(child, _layout.splitBefore(fixed)));
            // Evict every holder the child meets, range by range, resuming where the last eviction left off:
            // each takes the holder's ranges from its cut on, so a holder met twice in a row is a bug,
            // refused rather than looped on.
            auto previous = None;
            auto intact = true;
            forEachRange(child, [&](LiveRange range) {
                while (intact)
                {
                    auto const holder = holderIn(*best, range);
                    if (holder == None)
                        break;
                    intact =
                        _children[holder].kind != ChildKind::Window && holder != child && holder != previous;
                    if (intact)
                        evict(holder,
                              *best,
                              leavesAtTheRead(holder, position, use) ? position
                                                                     : evictionCut(holder, position));
                    previous = holder;
                }
                return intact;
            });
            if (!intact)
                return refused(); // uncovered(allocator-invariant)
            assign(child, *best);
            if (keepsToTheRead && use < original)
                spillWithWindows(reg, use, original);
            return {};
        }

        machine::ITarget const& _target;
        Facts const& _facts;
        Layout const& _layout;
        intermediate::IInterruption const& _interruption;
        std::pmr::vector<Child> _children;
        std::pmr::vector<std::pair<uint32_t, uint32_t>> _queue; ///< (first live position, child), a min-heap.
        /// Per register index; abandoned by every allocation (abandonHoldings()).
        Abandonable<std::pmr::vector<Holding>> _holdings;
        std::pmr::vector<uint32_t> _hints; ///< Per virtual register, the register index it last took.
        std::size_t _childBound = 0;
        mutable uint64_t _steps = 0; ///< The work counter, bumped by the const walks too.
    };

    /// A use one loop deeper weighs this many times more, as a power of two: a loop runs about 8 times.
    constexpr auto DepthWeightShift = uint32_t { 3 };
    /// The deepest loop told apart from a shallower one, so that a weight stays far within 64 bits.
    constexpr auto MaxWeighedDepth = uint32_t { 6 };

    /// Where each root is defined, the store into its root cell running in the gap after (P5b Decision D16):
    /// at its instruction's write; at the instruction a fixed register defines it at, which the copy out of
    /// that register follows; or at its block's entry, a block's parameter. Found by the definition itself,
    /// never by the first live range, which the layout may put before it (a cold landing pad's parameter
    /// lives on in the label block laid out before it, P5b Decision D15).
    class RootDefinitions
    {
      public:
        RootDefinitions(MachineFunction const& function,
                        Facts const& facts,
                        Layout const& layout,
                        BlockOrder const& order,
                        std::pmr::memory_resource& memory):
            _facts { facts },
            _layout { layout },
            _order { order },
            _parameterBlocks(function.virtualRegisterCount(), None, &memory)
        {
            for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
                for (auto const parameter: function.parameters(BlockId { block }))
                    _parameterBlocks[std::to_underlying(parameter)] = block;
        }

        /// The position @p reg is defined at; none for a block's parameter the layout leaves out, or a
        /// register defined nowhere.
        [[nodiscard]] std::optional<uint32_t> positionOf(uint32_t reg) const
        {
            auto const uses = _facts.uses.of(reg);
            if (auto const write =
                    std::ranges::find(uses, UseKind::Write, [](UseSite const& use) { return use.kind; });
                write != uses.end())
                return write->position;
            if (auto const fixedOut = std::ranges::equal_range(_facts.copiesOut, reg, {}, &FixedCopy::reg);
                !fixedOut.empty())
                return fixedOut.front().gap - 1;
            if (auto const block = parameterBlockOf(reg))
                if (auto const slot = _order.position(*block))
                    return _layout.start(*slot);
            return std::nullopt;
        }

        /// The block whose parameter @p reg is; none for any other register.
        [[nodiscard]] std::optional<BlockId> parameterBlockOf(uint32_t reg) const noexcept
        {
            if (_parameterBlocks[reg] == None)
                return std::nullopt;
            return BlockId { _parameterBlocks[reg] };
        }

      private:
        Facts const& _facts;
        Layout const& _layout;
        BlockOrder const& _order;
        std::pmr::vector<uint32_t>
            _parameterBlocks; ///< Per virtual register, the block it is a parameter of.
    };

    /// What rootCellLifetimes() reads: the function after its scan, and where its blocks were laid out.
    struct RootCellFacts
    {
        MachineFunction const& function;             ///< The function.
        Facts const& facts;                          ///< Its values' live ranges, uses and fixed copies.
        Layout const& layout;                        ///< The positions of its blocks.
        LiveIntervals const& live;                   ///< Its instructions' and blocks' positions.
        BlockOrder const& order;                     ///< Its blocks' order.
        intermediate::ControlFlowGraph const& graph; ///< Its blocks' predecessors.
    };

    /// Gathers per root, by its index among the roots (per virtual register, or None), where its cell must be
    /// its own: the layout positions, sorted, disjoint and not adjacent, from where the cell may be written
    /// for it to where it may be read. Its writes are the store after its definition and, for a block's
    /// parameter, the moves of the edges into the block (at a predecessor's end, or at the block's entry).
    /// Its reads are every live range of the value, and every safepoint that lists it, with every block on a
    /// way from the definition to that safepoint: a root dead past its definition but kept in the maps
    /// (DeadRoots::Kept) has no live range there, yet its cell must hold it wherever the way runs, through a
    /// cold block laid out far away or around a loop. Kept as ranges, not one span: an allocation's slow
    /// path, a cold block laid out at the function's end, lists the roots of the block it came from. So two
    /// roots whose ranges do not meet never need the one cell at once, and share it (packRootCells()).
    class RootCellRanges
    {
      public:
        RootCellRanges(RootCellFacts const& in,
                       std::span<uint32_t const> roots,
                       uint32_t rootCount,
                       CancellationPoll& poll,
                       std::pmr::memory_resource& memory):
            _in { in },
            _roots { roots },
            _poll { poll },
            _lifetimes(rootCount, &memory),
            _definedAt(rootCount, None, &memory),
            _definedIn(rootCount, None, &memory),
            _walked(in.function.blockCount(), None, &memory),
            _pending(&memory),
            _memory { memory }
        {
        }

        /// The ranges of every root, sorted and joined; or Cancelled.
        [[nodiscard]] std::expected<std::pmr::vector<std::pmr::vector<LiveRange>>, CompileError> gather() &&
        {
            if (auto covered = coverDefinitions().and_then([&] { return coverListings(); }); !covered)
                return std::unexpected { covered.error() };
            for (auto& ranges: _lifetimes)
            {
                if (auto polled = _poll.step(1 + ranges.size()); !polled)
                    return std::unexpected { polled.error() };
                join(ranges);
            }
            return std::move(_lifetimes);
        }

      private:
        void cover(uint32_t root, uint32_t from, uint32_t to)
        {
            _lifetimes[root].push_back(LiveRange { .start = from, .end = to });
        }

        /// Each root's live ranges, its definition's store, and a parameter's edge moves.
        [[nodiscard]] std::expected<void, CompileError> coverDefinitions()
        {
            auto const& layout = _in.layout;
            auto const definitions = RootDefinitions { _in.function, _in.facts, layout, _in.order, _memory };
            for (auto const reg: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(_roots.size())))
            {
                auto const root = _roots[reg];
                if (root == None)
                    continue;
                auto const ranges = _in.facts.ranges.of(reg);
                if (auto polled = _poll.step(1 + ranges.size()); !polled)
                    return polled;
                for (auto const& range: ranges)
                    cover(root, range.start, range.end);
                // Defined nowhere laid out: a root of a laid-out safepoint (narrowToLiveRoots()) defined
                // nowhere at all, or where no path from the entry runs, which no definition that dominates
                // its listing is.
                auto const position = definitions.positionOf(reg);
                if (!position)
                    return refused();
                _definedAt[root] = *position;
                _definedIn[root] = std::to_underlying(layout.block(layout.slotOf(*position)));
                cover(root, *position, *position + 2); // the store, in the gap after the definition
                if (auto const block = definitions.parameterBlockOf(reg))
                    if (auto covered = coverEdgesInto(root, *block); !covered)
                        return covered;
            }
            return {};
        }

        /// The moves of the edges into @p block, whose parameter @p root is: in the gap before each laid-out
        /// predecessor's terminator, up to its end (or at the block's entry, which its definition covers).
        [[nodiscard]] std::expected<void, CompileError> coverEdgesInto(uint32_t root, BlockId block)
        {
            auto const& layout = _in.layout;
            for (auto const predecessor: _in.graph.predecessors(block))
            {
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                auto const slot = _in.order.position(predecessor);
                if (!slot)
                    continue; // left out: it never runs
                auto const terminator = layout.terminator(*slot);
                cover(root,
                      terminator > layout.start(*slot) ? terminator - 1 : terminator,
                      _in.live.blockRanges[std::to_underlying(predecessor)].end);
            }
            return {};
        }

        /// Every safepoint's listing of a root, with the blocks on every way to it from the root's
        /// definition.
        [[nodiscard]] std::expected<void, CompileError> coverListings()
        {
            auto const& function = _in.function;
            // By root, so that each root's walks take a block once.
            auto listings = std::pmr::vector<std::pair<uint32_t, uint32_t>> { &_memory };
            for (auto const& safepoint: function.safepoints())
                if (auto const position = _in.live.instructionPositions[safepoint.instruction];
                    position != intermediate::Unnumbered)
                    for (auto const root: function.roots(safepoint))
                    {
                        if (auto polled = _poll.step(1); !polled)
                            return polled;
                        listings.emplace_back(_roots[std::to_underlying(root)], position);
                    }
            if (auto polled = _poll.step(listings.size()); !polled)
                return polled;
            std::ranges::sort(listings);
            for (auto const& [root, position]: listings)
            {
                cover(root, position, position + 2);
                auto const defined = _definedAt[root]; // every root's, or coverDefinitions() refused
                auto const block = _in.layout.block(_in.layout.slotOf(position));
                if (std::to_underlying(block) == _definedIn[root] && defined <= position)
                {
                    // Within the block, from the definition on: a root dead past its definition has no live
                    // range there, and another's store in between would overwrite its cell.
                    cover(root, defined, position + 2);
                    continue;
                }
                cover(root, _in.live.blockRanges[std::to_underlying(block)].start, position + 2);
                if (auto walked = walkBack(root, block); !walked)
                    return walked;
            }
            return {};
        }

        /// Every block on a way from @p root's definition to @p block's entry: walked back over the
        /// predecessors to the definition's block, each taken once per root; a block left out never runs.
        [[nodiscard]] std::expected<void, CompileError> walkBack(uint32_t root, BlockId block)
        {
            auto const predecessors = _in.graph.predecessors(block);
            _pending.assign(predecessors.begin(), predecessors.end());
            while (!_pending.empty())
            {
                auto const at = std::to_underlying(_pending.back());
                _pending.pop_back();
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                auto const range = _in.live.blockRanges[at];
                if (range.start == range.end || _walked[at] == root)
                    continue;
                if (at == _definedIn[root])
                {
                    cover(root, _definedAt[root], range.end);
                    continue;
                }
                _walked[at] = root;
                cover(root, range.start, range.end);
                for (auto const predecessor: _in.graph.predecessors(BlockId { at }))
                    _pending.push_back(predecessor);
            }
            return {};
        }

        /// Sorts @p ranges and joins those that meet or touch.
        static void join(std::pmr::vector<LiveRange>& ranges)
        {
            std::ranges::sort(ranges, {}, &LiveRange::start);
            auto joined = std::size_t { 0 };
            for (auto const& range: ranges)
            {
                if (joined != 0 && range.start <= ranges[joined - 1].end)
                    ranges[joined - 1].end = std::max(ranges[joined - 1].end, range.end);
                else
                    ranges[joined++] = range;
            }
            ranges.resize(joined);
        }

        RootCellFacts const& _in;
        std::span<uint32_t const> _roots; ///< Per virtual register, its index among the roots, or None.
        CancellationPoll& _poll;
        std::pmr::vector<std::pmr::vector<LiveRange>> _lifetimes; ///< Per root, its ranges as gathered.
        /// Per root, its definition's position and block; None for one the layout places nowhere, whose
        /// cell is its own for the whole function.
        std::pmr::vector<uint32_t> _definedAt;
        std::pmr::vector<uint32_t> _definedIn;
        std::pmr::vector<uint32_t> _walked; ///< Per block, the root whose walk last took it.
        std::pmr::vector<BlockId> _pending; ///< The blocks a walk is still to take.
        std::pmr::memory_resource& _memory;
    };

    /// Per root, by its index among @p roots, where its cell must be its own (RootCellRanges).
    /// @return The ranges; or Cancelled.
    [[nodiscard]] std::expected<std::pmr::vector<std::pmr::vector<LiveRange>>, CompileError>
    rootCellLifetimes(RootCellFacts const& in,
                      std::span<uint32_t const> roots,
                      uint32_t rootCount,
                      CancellationPoll& poll,
                      std::pmr::memory_resource& memory)
    {
        return RootCellRanges { in, roots, rootCount, poll, memory }.gather();
    }

    /// The cells packRootCells() gives the roots.
    struct RootCells
    {
        std::pmr::vector<uint32_t> cells; ///< Per root, its cell's index.
        uint32_t count = 0;               ///< How many cells there are.
    };

    /// The cells a root may try before it takes a new one: the most recently opened, so that the search stays
    /// linear in the roots whatever their ranges, and a function of many roots alive at once keeps a cell per
    /// root, as before cells were shared.
    constexpr auto RootCellCandidates = uint32_t { 64 };

    /// A cell for each root of @p lifetimes (rootCellLifetimes()), shared by roots whose ranges do not meet:
    /// the roots taken by their first position, then by index, each into the first of the last
    /// RootCellCandidates cells that none of its ranges meets there, else into a new one. Deterministic.
    /// @return The cells; or Cancelled.
    [[nodiscard]] std::expected<RootCells, CompileError> packRootCells(
        std::span<std::pmr::vector<LiveRange> const> lifetimes,
        CancellationPoll& poll,
        std::pmr::memory_resource& memory)
    {
        auto const count = static_cast<uint32_t>(lifetimes.size());
        auto order = std::pmr::vector<uint32_t>(count, &memory);
        for (auto const root: std::views::iota(uint32_t { 0 }, count))
            order[root] = root;
        if (auto polled = poll.step(1 + count); !polled)
            return std::unexpected { polled.error() };
        auto const firstOf = [&](uint32_t root) {
            return lifetimes[root].empty() ? uint32_t { 0 } : lifetimes[root].front().start;
        };
        std::ranges::stable_sort(order, {}, firstOf);
        // Per cell, the ranges its roots take: start to end, disjoint.
        using Taken = std::pmr::map<uint32_t, uint32_t>;
        auto taken = std::pmr::vector<Taken>(&memory);
        auto result = RootCells { .cells = std::pmr::vector<uint32_t>(count, None, &memory), .count = 0 };
        auto const meets = [](Taken const& cell, LiveRange range) {
            auto const after = cell.upper_bound(range.start);
            if (after != cell.end() && after->first < range.end)
                return true;
            return after != cell.begin() && std::prev(after)->second > range.start;
        };
        for (auto const root: order)
        {
            auto const& ranges = lifetimes[root];
            auto chosen = None;
            auto const first = taken.size() > RootCellCandidates ? taken.size() - RootCellCandidates : 0;
            for (auto const cell: std::views::iota(first, taken.size()))
            {
                if (auto polled = poll.step(1 + ranges.size()); !polled)
                    return std::unexpected { polled.error() };
                if (std::ranges::none_of(ranges, [&](LiveRange range) { return meets(taken[cell], range); }))
                {
                    chosen = static_cast<uint32_t>(cell);
                    break;
                }
            }
            if (chosen == None)
            {
                chosen = static_cast<uint32_t>(taken.size());
                taken.emplace_back();
            }
            for (auto const& range: ranges)
                taken[chosen].emplace(range.start, range.end);
            result.cells[root] = chosen;
        }
        result.count = static_cast<uint32_t>(taken.size());
        return result;
    }

    /// The scan's result as locations: per virtual register its children in order, and their places.
    class Placements
    {
      public:
        /// The placements of @p children, @p registers virtual registers' under @p facts, their spill slots
        /// from @p slotsFrom on.
        /// @param positions What the layout's positions lie below.
        /// @param roots Per virtual register, its index among the roots, or None.
        /// @param constants Per virtual register, the index of the constant it is emitted again as where it
        ///                  is spilled (rematerializableOf()), or None: such a register takes no slot.
        /// @param loopEnds Per virtual register, the end of the loop whose header takes it as a parameter
        ///                 (loopEndsOfParameters()), or 0: its slot stays reserved to there.
        /// @param layout The blocks in their order, which weighs each use by its loop depth (useWeight()).
        /// @param rootCells Per root, its cell (packRootCells()).
        /// @param poll The allocation's cancellation: each child, register and lifetime is counted on it, and
        ///             so is the count that orders the children.
        /// @return The placements; or Cancelled.
        [[nodiscard]] static std::expected<Placements, CompileError> of(std::span<Child const> children,
                                                                        Facts const& facts,
                                                                        uint32_t registers,
                                                                        uint32_t slotsFrom,
                                                                        uint64_t positions,
                                                                        std::span<uint32_t const> roots,
                                                                        std::span<uint32_t const> constants,
                                                                        std::span<uint32_t const> loopEnds,
                                                                        Layout const& layout,
                                                                        RootCells const& rootCells,
                                                                        CancellationPoll& poll,
                                                                        std::pmr::memory_resource& memory)
        {
            auto placements = Placements { facts, registers, memory };
            placements._roots.assign(roots.begin(), roots.end());
            placements._constants.assign(constants.begin(), constants.end());
            using Keyed = std::pair<uint32_t, Child>;
            auto keyed = std::pmr::vector<Keyed> { &memory };
            for (auto const& child: children)
            {
                if (auto polled = poll.step(1); !polled)
                    return std::unexpected { polled.error() };
                if (child.from < child.to && child.placement != Placement::Unplaced)
                    keyed.emplace_back(child.reg, child);
            }
            if (auto sorted = countingSort<Keyed>(
                    keyed,
                    { { .count = registers, .of = [](Keyed const& entry) { return entry.first; } },
                      { .count = positions, .of = [](Keyed const& entry) { return entry.second.from; } } },
                    poll);
                !sorted)
                return std::unexpected { sorted.error() };
            if (auto built = placements._children.build(keyed, registers, poll); !built)
                return std::unexpected { built.error() };

            // One slot per spilled register, reused once the register's lifetime is over (packSpillSlots()),
            // and shared with its edge partner's where their lifetimes do not meet: the move between the two
            // on the edge vanishes.
            auto spilled = std::pmr::vector<uint32_t> { &memory };
            auto lifetimes = std::pmr::vector<SlotLifetime> { &memory };
            auto lifetimeOf = std::pmr::vector<uint32_t>(registers, NoSlotPartner, &memory);
            for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
            {
                auto const parts = placements._children.of(reg);
                if (auto polled = poll.step(1 + parts.size()); !polled)
                    return std::unexpected { polled.error() };
                auto const ranges = facts.ranges.of(reg);
                // A root's slot is its root cell, laid out past the packed slots; a constant takes none.
                if (roots[reg] != None || constants[reg] != None || ranges.empty()
                    || std::ranges::none_of(
                        parts, [](Child const& part) { return part.placement == Placement::Slot; }))
                    continue;
                lifetimeOf[reg] = static_cast<uint32_t>(lifetimes.size());
                spilled.push_back(reg);
                lifetimes.push_back(SlotLifetime { .start = ranges.front().start,
                                                   .end = ranges.back().end,
                                                   .size = facts.widths[reg] == machine::ValueWidth::Vector
                                                               ? SlotSize::Bytes16
                                                               : SlotSize::Bytes8,
                                                   .reservedUntil = loopEnds[reg],
                                                   .weight = useWeight(facts.uses.of(reg), layout) });
            }
            if (auto polled = poll.step(spilled.size()); !polled)
                return std::unexpected { polled.error() };
            for (auto const index: std::views::iota(std::size_t { 0 }, spilled.size()))
                if (auto const partner = facts.edgePartners[spilled[index]]; partner != None)
                    lifetimes[index].partner = lifetimeOf[partner];
            auto const packing = packSpillSlots(lifetimes, poll, memory);
            if (!packing)
                return std::unexpected { packing.error() };
            placements._slotBytes = packing->bytes;
            for (auto const index: std::views::iota(std::size_t { 0 }, spilled.size()))
                placements._slots[spilled[index]] = slotsFrom + packing->offsets[index];
            // The roots' cells, one word each, past the packed slots, which no other value reuses (P5b
            // Decision D16): a root's cell is its own wherever it may be written or read for it, and shared
            // with another root's only where their ranges do not meet (rootCellLifetimes(), packRootCells()).
            for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
                if (roots[reg] != None)
                    placements._slots[reg] = static_cast<uint32_t>(
                        slotsFrom + packing->bytes + (uint64_t { rootCells.cells[roots[reg]] } * SlotBytes));
            placements._slotBytes += uint64_t { rootCells.count } * SlotBytes;
            return placements;
        }

        /// How hot a spilled value's slot is: its uses, each weighed by its loop depth
        /// (SlotLifetime::weight).
        [[nodiscard]] static uint64_t useWeight(std::span<UseSite const> uses, Layout const& layout) noexcept
        {
            auto weight = uint64_t { 0 };
            for (auto const& use: uses)
                weight += uint64_t { 1 }
                          << (DepthWeightShift
                              * std::min(layout.loopDepth(layout.slotOf(use.position)), MaxWeighedDepth));
            return weight;
        }

        /// The bytes the spill slots take together, the root cells included.
        [[nodiscard]] uint64_t slotBytes() const noexcept { return _slotBytes; }

        /// The root cell of @p reg, its slot from its definition on (P5b Decision D16); none for a register
        /// that is no safepoint's root.
        [[nodiscard]] std::optional<uint32_t> cellOf(uint32_t reg) const noexcept
        {
            if (_roots[reg] == None)
                return std::nullopt;
            return _slots[reg];
        }

        /// Where @p reg lives at @p position; kind None where it has no child.
        [[nodiscard]] Location at(uint32_t reg, uint32_t position) const noexcept
        {
            auto const parts = _children.of(reg);
            auto const after = std::ranges::upper_bound(parts, position, {}, &Child::from);
            if (after == parts.begin() || position >= std::prev(after)->to)
                return {};
            return locationOf(*std::prev(after));
        }

        /// Where @p part lives.
        [[nodiscard]] Location locationOf(Child const& part) const noexcept
        {
            if (part.placement == Placement::Register)
                return Location::of(part.physical, _facts.widths[part.reg]);
            if (_constants[part.reg] != None)
                return Location::constant(_constants[part.reg], _facts.widths[part.reg]);
            return Location::slot(_facts.classes[part.reg], _slots[part.reg], _facts.widths[part.reg]);
        }

        [[nodiscard]] std::span<Child const> children(uint32_t reg) const noexcept
        {
            return _children.of(reg);
        }

      private:
        Placements(Facts const& facts, uint32_t registers, std::pmr::memory_resource& memory):
            _facts { facts },
            _children { memory },
            _slots(registers, None, &memory),
            _roots(&memory),
            _constants(&memory)
        {
        }

        Facts const& _facts;
        Runs<Child> _children;
        std::pmr::vector<uint32_t> _slots; ///< Per virtual register, its slot's offset, or None.
        std::pmr::vector<uint32_t> _roots; ///< Per virtual register, its index among the roots, or None.
        /// Per virtual register, the index of the constant its Slot children are (LocationKind::Constant), or
        /// None.
        std::pmr::vector<uint32_t> _constants;
        uint64_t _slotBytes = 0; ///< The bytes the spill slots take together (SlotPacking::bytes).
    };

    /// Where each register is taken after the scan: the live ranges of the values placed in it (clipped to
    /// their children), and the fixed ranges. A register taken nowhere around a gap may carry a value from
    /// one slot to another there.
    class Occupancy
    {
      public:
        /// The occupancy of @p placements' @p registers virtual registers under @p facts.
        /// @param positions What the layout's positions lie below.
        /// @param poll The allocation's cancellation: each child and range is counted on it, and so is the
        ///             count that orders them.
        /// @return The occupancy; or Cancelled.
        [[nodiscard]] static std::expected<Occupancy, CompileError> of(Placements const& placements,
                                                                       Facts const& facts,
                                                                       uint32_t registers,
                                                                       uint64_t positions,
                                                                       CancellationPoll& poll,
                                                                       std::pmr::memory_resource& memory)
        {
            using Keyed = std::pair<uint32_t, LiveRange>;
            auto keyed = std::pmr::vector<Keyed> { &memory };
            for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
            {
                auto const ranges = facts.ranges.of(reg);
                for (auto const& part: placements.children(reg))
                {
                    if (auto polled = poll.step(1); !polled)
                        return std::unexpected { polled.error() };
                    if (part.placement != Placement::Register)
                        continue;
                    auto const first = std::ranges::partition_point(
                        ranges, [&](LiveRange range) { return range.end <= part.from; });
                    for (auto const& range: std::span { first, ranges.end() })
                    {
                        if (auto polled = poll.step(1); !polled)
                            return std::unexpected { polled.error() };
                        if (range.start >= part.to)
                            break;
                        keyed.emplace_back(registerIndex(part.physical),
                                           LiveRange { .start = std::max(range.start, part.from),
                                                       .end = std::min(range.end, part.to) });
                    }
                }
            }
            if (auto sorted = countingSort<Keyed>(
                    keyed,
                    { { .count = RegisterIndexCount, .of = [](Keyed const& entry) { return entry.first; } },
                      { .count = positions, .of = [](Keyed const& entry) { return entry.second.start; } } },
                    poll);
                !sorted)
                return std::unexpected { sorted.error() };
            auto occupancy = Occupancy { facts, memory };
            if (auto built = occupancy._held.build(keyed, RegisterIndexCount, poll); !built)
                return std::unexpected { built.error() };
            return occupancy;
        }

        /// The first of @p candidates outside @p named that no value holds and no fixed range takes from the
        /// instruction before @p gap to the one after it; none if each is taken.
        /// @param named The registers the gap's moves read or write: a value an edge move brings in or takes
        ///              out lives in its register only past the gap's block, not around the gap.
        [[nodiscard]] std::optional<PhysicalRegister> freeAround(uint32_t gap,
                                                                 std::span<PhysicalRegister const> candidates,
                                                                 RegisterSet named) const noexcept
        {
            auto const window = LiveRange { .start = gap == 0 ? 0 : gap - 1, .end = gap + 2 };
            auto const meets = [&](std::span<LiveRange const> ranges) {
                auto const found = std::ranges::partition_point(
                    ranges, [&](LiveRange range) { return range.end <= window.start; });
                return found != ranges.end() && found->start < window.end;
            };
            for (auto const candidate: candidates)
                if (!named.contains(candidate) && !meets(_held.of(registerIndex(candidate)))
                    && !meets(_facts.fixed.of(registerIndex(candidate))))
                    return candidate;
            return std::nullopt;
        }

      private:
        Occupancy(Facts const& facts, std::pmr::memory_resource& memory): _facts { facts }, _held { memory }
        {
        }

        Facts const& _facts;
        Runs<LiveRange> _held; ///< Per register index, the ranges of the values placed in it, by start.
    };

    /// Whether @p reg is live at @p position.
    [[nodiscard]] bool isLiveAt(Facts const& facts, uint32_t reg, uint32_t position) noexcept
    {
        auto const ranges = facts.ranges.of(reg);
        auto const found =
            std::ranges::partition_point(ranges, [&](LiveRange range) { return range.end <= position; });
        return found != ranges.end() && found->start <= position;
    }

    /// The phases of one gap's moves, in the order they run.
    enum class Phase : uint8_t
    {
        EdgeIn, ///< The moves of an edge into a block with one predecessor, at its first gap.
        Split,  ///< Where intervals change place, and the copies out of fixed registers.
        /// The stores of exception roots into their root cells at their definitions (P5b Decision D16), from
        /// where the split left them; one whose value dies at its definition stores in Split instead.
        RootStores,
        Reads,   ///< The copies into fixed registers, and the stores of values leaving a register at a read.
        EdgeOut, ///< The moves of an edge out of a block with one successor, before its terminator.
    };

    /// How many Phases there are.
    constexpr auto PhaseCount = uint64_t { std::to_underlying(Phase::EdgeOut) } + 1;

    /// One move of a gap, before the gap's moves are sequentialized.
    struct GapMove
    {
        uint32_t gap = 0;
        Phase phase = Phase::Split;
        Move move {};
    };

    /// Whether @p instruction names a register: a register operand, or a memory operand (conservatively, with
    /// or without registers).
    [[nodiscard]] bool namesARegister(MachineFunction const& function, uint32_t instruction) noexcept
    {
        return std::ranges::any_of(function.operands(instruction), [](MachineOperand const& operand) {
            return std::holds_alternative<RegisterOperand>(operand)
                   || std::holds_alternative<MemoryOperand>(operand);
        });
    }

    /// Every gap's moves: where intervals change place, the fixed copies and the edges.
    class GapMoves
    {
      public:
        GapMoves(MachineFunction const& function,
                 Facts const& facts,
                 Layout const& layout,
                 Placements const& placements,
                 BlockOrder const& order,
                 CancellationPoll& poll,
                 ScanWork* work,
                 std::pmr::memory_resource& memory):
            _function { function },
            _facts { facts },
            _layout { layout },
            _placements { placements },
            _order { order },
            _poll { poll },
            _work { work },
            _memory { memory },
            _moves { &memory }
        {
        }

        /// The moves, sorted by gap and phase; or InternalVerificationFailed for a critical edge, an edge
        /// out of a block whose terminator names a register, or a value without a place where it is live; or
        /// Cancelled, each copy, edge and register's split counted on the poll.
        [[nodiscard]] std::expected<std::pmr::vector<GapMove>, CompileError> collect() &&
        {
            return fixedCopies()
                .and_then([&] { return edges(); })
                .and_then([&] { return splits(); })
                .and_then([&] { return rootStores(); })
                .and_then([&] {
                    return countingSort(
                        _moves,
                        { CountingKey<GapMove> { .count = uint64_t { _layout.end() } + 1,
                                                 .of = [](GapMove const& move) { return move.gap; } },
                          CountingKey<GapMove> { .count = PhaseCount,
                                                 .of =
                                                     [](GapMove const& move) {
                                                         return uint32_t { std::to_underlying(move.phase) };
                                                     } } },
                        _poll);
                })
                .transform([&] { return std::move(_moves); });
        }

      private:
        /// Adds the move of @p from to @p to at @p gap in @p phase: none where both are one place, nor into a
        /// constant, which is emitted again where it is read, so that nothing stores it.
        void add(uint32_t gap, Phase phase, Location from, Location to)
        {
            if (!from.samePlace(to) && to.kind != LocationKind::Constant)
                _moves.push_back(
                    GapMove { .gap = gap, .phase = phase, .move = Move { .from = from, .to = to } });
        }

        [[nodiscard]] std::expected<void, CompileError> fixedCopies()
        {
            // Counted up front, a copy each: neither walk does more per copy than a lookup and a move.
            if (auto polled = _poll.step(_facts.copiesOut.size() + _facts.copiesIn.size()); !polled)
                return polled;
            for (auto const& copy: _facts.copiesOut)
                if (auto const to = _placements.at(copy.reg, copy.gap); to.kind != LocationKind::None)
                    add(copy.gap, Phase::Split, Location::of(copy.fixed, to.width), to);
            for (auto const& copy: _facts.copiesIn)
            {
                auto const from = _placements.at(copy.reg, copy.gap);
                if (from.kind == LocationKind::None)
                    return refused(); // uncovered(allocator-invariant)
                add(copy.gap, Phase::Reads, from, Location::of(copy.fixed, from.width));
            }
            return {};
        }

        /// Where a register's consecutive children meet at a gap within a block and it is live on both sides,
        /// its value moves; not where a copy out of a fixed register writes it.
        [[nodiscard]] std::expected<void, CompileError> splits()
        {
            for (auto const reg: std::views::iota(uint32_t { 0 }, _function.virtualRegisterCount()))
            {
                auto const parts = _placements.children(reg);
                if (auto polled = _poll.step(1 + parts.size()); !polled)
                    return polled;
                auto const copied = std::ranges::equal_range(_facts.copiesOut, reg, {}, &FixedCopy::reg);
                for (auto const index: std::views::iota(std::min<std::size_t>(1, parts.size()), parts.size()))
                {
                    auto const& before = parts[index - 1];
                    auto const& after = parts[index];
                    // A root's cell holds its value from the store after its definition on (rootStores()):
                    // moving it there again would be a store at a safepoint, which adds none (P5b Decision
                    // D16).
                    if (after.placement == Placement::Slot && _placements.cellOf(reg))
                        continue;
                    auto const handover = handoverOf(reg, copied, before, after);
                    if (!handover)
                        continue;
                    auto const refills = refillsItsSlot(reg, copied, parts, index);
                    if (!refills)
                        return std::unexpected { refills.error() };
                    if (!*refills)
                        add(handover->gap,
                            handover->phase,
                            _placements.locationOf(before),
                            _placements.locationOf(after));
                }
            }
            return {};
        }

        /// Each root's store into its root cell, in the gap after its definition, so that every safepoint
        /// finds it there and adds no store of its own (P5b Decision D16): from where its child is after the
        /// gap's split; for a value that dies at its definition, or whose split there lands in its cell, from
        /// where it was defined, in the split, before any other value takes that place; for one copied out of
        /// its fixed register into its cell, by that copy alone.
        [[nodiscard]] std::expected<void, CompileError> rootStores()
        {
            auto const definitions = RootDefinitions { _function, _facts, _layout, _order, _memory };
            for (auto const reg: std::views::iota(uint32_t { 0 }, _function.virtualRegisterCount()))
            {
                auto const cell = _placements.cellOf(reg);
                if (!cell)
                    continue;
                if (auto polled = _poll.step(1); !polled)
                    return polled;
                // A definition at an instruction p (its one write; an early one's range starts at the gap
                // before it), or a block's parameter at the block's entry: the store runs in the gap after.
                auto const fixedOut = std::ranges::equal_range(_facts.copiesOut, reg, {}, &FixedCopy::reg);
                // A root no instruction reads has no live range but its definition's; a fixed definition's
                // (a call's result, dead but for the safepoints that list it) has none at all once its copy
                // out trims it: it is stored from its fixed register, in the gap of that copy.
                if (_facts.ranges.of(reg).empty() && fixedOut.empty())
                    return refused(); // uncovered(allocator-invariant)
                auto const defined = definitions.positionOf(reg);
                if (!defined)
                    return refused(); // uncovered(allocator-invariant)
                auto const start = *defined;
                auto const gap = start + 1U;
                if (!_layout.isGap(gap))
                    return refused(); // uncovered(allocator-invariant)
                auto const to = Location::slot(_facts.classes[reg], *cell);
                // Live past the gap in a register: stored from there once the split placed it. Split into
                // its slot right there, the child is the cell itself, and splits() moves nothing into it:
                // like a value that dies at its definition, it is stored from where it was defined.
                if (auto const after = _placements.at(reg, gap);
                    after.kind != LocationKind::None && !after.samePlace(to))
                {
                    add(gap, Phase::RootStores, after, to);
                    continue;
                }
                auto const out = std::ranges::find(fixedOut, gap, &FixedCopy::gap);
                // Copied out of its fixed register straight into its cell, the copy (fixedCopies()) is the
                // store already: a second move into the cell would be two writes of one place in a gap.
                if (out != fixedOut.end() && _placements.at(reg, gap).samePlace(to))
                    continue;
                auto const from =
                    out != fixedOut.end() ? Location::of(out->fixed) : _placements.at(reg, start);
                if (from.kind == LocationKind::None)
                    return refused(); // uncovered(allocator-invariant)
                add(gap, Phase::Split, from, to);
            }
            return {};
        }

        /// Where one child of a register hands its value to the next within a block.
        struct Handover
        {
            uint32_t gap = 0;           ///< The gap the move runs in.
            Phase phase = Phase::Split; ///< Its phase there.
        };

        /// The move from @p before to @p after, the next child of @p reg: none unless they meet at a gap
        /// within a block (or at a read the value leaves its register at), the value live on both sides and
        /// no copy out of a fixed register (in @p copied) writing it there.
        [[nodiscard]] std::optional<Handover> handoverOf(uint32_t reg,
                                                         std::span<FixedCopy const> copied,
                                                         Child const& before,
                                                         Child const& after) const
        {
            auto const boundary = after.from;
            // A value an instruction only reads may leave its register at the read (Scan::evict()): it is
            // stored in the gap before, and the instruction reads the register still.
            auto const atRead = _layout.isInstruction(boundary);
            auto const gap = atRead ? boundary - 1 : boundary;
            // That store runs after the gap's splits and copies out, which may write the register.
            auto const isCopiedOut = !atRead && std::ranges::binary_search(copied, gap, {}, &FixedCopy::gap);
            if (before.to != boundary || !(atRead || _layout.isGap(boundary))
                || !isLiveAt(_facts, reg, boundary - 1) || !isLiveAt(_facts, reg, boundary) || isCopiedOut)
                return std::nullopt;
            return Handover { .gap = gap, .phase = atRead ? Phase::Reads : Phase::Split };
        }

        /// Whether the store of @p reg from its register child parts[@p index − 1] into its slot child
        /// parts[@p index] would write what the slot holds already: the child before the register one was in
        /// the same slot and was reloaded from it in the same block (a window around a use, typically), and
        /// nothing from that reload up to the store writes the value: no use that writes it, and no copy out
        /// of a fixed register (in @p copied), which a fixed definition writes it with. The slot is the
        /// value's alone over its lifetime (Placements), so it still holds the value. Only the uses and
        /// copies in between are looked at, each counted on the poll: the children's spans are disjoint, so a
        /// register's walks look at each of them about once.
        /// @return Whether the store is left out; or Cancelled.
        [[nodiscard]] std::expected<bool, CompileError> refillsItsSlot(uint32_t reg,
                                                                       std::span<FixedCopy const> copied,
                                                                       std::span<Child const> parts,
                                                                       std::size_t index)
        {
            if (index < 2)
                return false;
            auto const& earlier = parts[index - 2];
            auto const& held = parts[index - 1];
            auto const& after = parts[index];
            if (earlier.placement != Placement::Slot || held.placement != Placement::Register
                || after.placement != Placement::Slot || !handoverOf(reg, copied, earlier, held))
                return false;
            if (_layout.slotOf(held.from) != _layout.slotOf(after.from))
                return false;
            auto const uses = _facts.uses.of(reg);
            auto const between =
                std::ranges::subrange { std::ranges::lower_bound(uses, held.from - 1, {}, &UseSite::position),
                                        std::ranges::upper_bound(uses, after.from, {}, &UseSite::position) };
            auto const copiedBetween =
                std::ranges::subrange { std::ranges::lower_bound(copied, held.from, {}, &FixedCopy::gap),
                                        std::ranges::upper_bound(copied, after.from, {}, &FixedCopy::gap) };
            auto const looked = 1 + between.size() + copiedBetween.size();
            if (_work != nullptr)
                _work->moveSteps += looked;
            if (auto polled = _poll.step(looked); !polled)
                return std::unexpected { polled.error() };
            return copiedBetween.empty() && std::ranges::none_of(between, [](UseSite const& use) {
                       return use.kind == UseKind::Write;
                   });
        }

        /// Per laid-out block, the values live into it, its parameters left out: counted by block, then
        /// placed, so that the table is one allocation of 4 bytes an entry, each block's in register order
        /// (P5 Task 18: a vector of pairs grown by doubling, then sorted, took 24 bytes an entry at its peak,
        /// past what liveness charged for them, and an unpolled sort of millions).
        [[nodiscard]] std::expected<Runs<uint32_t>, CompileError> liveIns()
        {
            auto const registers = _function.virtualRegisterCount();
            auto parameterOf = std::pmr::vector<uint32_t>(registers, None, &_memory);
            for (auto const slot: std::views::iota(uint32_t { 0 }, _layout.blockCount()))
            {
                auto const parameters = _function.parameters(_layout.block(slot));
                if (auto polled = _poll.step(1 + parameters.size()); !polled)
                    return std::unexpected { polled.error() };
                for (auto const parameter: parameters)
                    parameterOf[std::to_underlying(parameter)] = slot;
            }
            auto const starts = _layout.starts();
            auto const walk = [&](auto const& sink) -> std::expected<void, CompileError> {
                for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
                    for (auto const& range: _facts.ranges.of(reg))
                    {
                        auto const first = std::ranges::lower_bound(starts, range.start) - starts.begin();
                        auto const last = std::ranges::lower_bound(starts, range.end) - starts.begin();
                        if (auto polled = _poll.step(1 + static_cast<uint64_t>(last - first)); !polled)
                            return polled;
                        for (auto const slot:
                             std::views::iota(static_cast<uint32_t>(first), static_cast<uint32_t>(last)))
                            if (parameterOf[reg] != slot)
                                sink(slot, reg);
                    }
                return {};
            };
            auto runs = Runs<uint32_t> { _memory };
            if (auto built = runs.buildByCounting(_layout.blockCount(), walk, _poll); !built)
                return std::unexpected { built.error() };
            return runs;
        }

        /// Where the moves of an edge out of the block at layout slot @p slot go: before its terminator when
        /// it has one successor and its terminator reads no register, else in the target's first gap, which
        /// then has one predecessor (a switch whose every entry takes one edge reads its index).
        [[nodiscard]] std::optional<std::pair<uint32_t, Phase>> edgeGap(
            uint32_t slot, machine::MachineEdge const& edge, std::span<uint32_t const> predecessors) const
        {
            auto const block = _layout.block(slot);
            auto const instructions = _function.instructions(block);
            // An exception edge's moves run where the unwinder resumes: its landing pad's entry, the pad's
            // only way in (P5b Decision D15).
            if (edge.kind == machine::EdgeKind::Exceptional)
            {
                if (predecessors[std::to_underlying(edge.target)] != 1
                    || !machine::exceptionSourceOf(_function, block))
                    return std::nullopt; // uncovered(allocator-invariant)
                return std::pair { _layout.start(*_order.position(edge.target)) + 1, Phase::EdgeIn };
            }
            if (_function.edges(block).size() == 1 && !instructions.empty()
                && !namesARegister(_function, instructions.back()))
                return std::pair { _layout.terminator(slot) - 1, Phase::EdgeOut };
            if (predecessors[std::to_underlying(edge.target)] != 1
                || _function.instructions(edge.target).empty())
                return std::nullopt; // a critical edge: the selector splits them
            return std::pair { _layout.start(*_order.position(edge.target)) + 1, Phase::EdgeIn };
        }

        /// Every edge's moves: each value live into its target from its place at the source's end to its
        /// place at the target's entry, and each argument to its parameter's place.
        [[nodiscard]] std::expected<void, CompileError> edges()
        {
            auto const found = liveIns();
            if (!found)
                return std::unexpected { found.error() };
            auto const& live = *found;
            auto predecessors = std::pmr::vector<uint32_t>(_function.blockCount(), 0, &_memory);
            for (auto const slot: std::views::iota(uint32_t { 0 }, _layout.blockCount()))
                for (auto const& edge: _function.edges(_layout.block(slot)))
                    ++predecessors[std::to_underlying(edge.target)];
            for (auto const slot: std::views::iota(uint32_t { 0 }, _layout.blockCount()))
                for (auto const& edge: _function.edges(_layout.block(slot)))
                {
                    if (auto polled = _poll.step(1 + live.of(*_order.position(edge.target)).size()); !polled)
                        return polled;
                    auto const gap = edgeGap(slot, edge, predecessors);
                    if (!gap || !edgeMoves(slot, edge, live, *gap))
                        return refused();
                }
            return {};
        }

        [[nodiscard]] bool edgeMoves(uint32_t slot,
                                     machine::MachineEdge const& edge,
                                     Runs<uint32_t> const& live,
                                     std::pair<uint32_t, Phase> gap)
        {
            // An exception edge leaves from its block's call or throw (machine::exceptionSourceOf()): what
            // each value held where that instruction was made, which its every-register clobber left in a
            // slot (P5b Decision D15); the instructions and moves between it and the terminator never ran on
            // the way to the pad. An instruction's position is its block's start, then two per instruction
            // before it.
            auto const source = edge.kind == machine::EdgeKind::Exceptional
                                    ? machine::exceptionSourceOf(_function, _layout.block(slot))
                                    : std::nullopt;
            auto const end = source ? _layout.start(slot) + (2 * (static_cast<uint32_t>(*source) + 1))
                                    : _layout.terminator(slot);
            auto const target = *_order.position(edge.target);
            auto const entry = _layout.start(target);
            // No register survives the clobber of an exception edge's call: a value it reads from one is
            // lost.
            auto const lost = [&](Location const& from) {
                return edge.kind == machine::EdgeKind::Exceptional && from.kind == LocationKind::Register;
            };
            for (auto const reg: live.of(target))
            {
                auto const from = _placements.at(reg, end);
                auto const to = _placements.at(reg, entry);
                if (from.kind == LocationKind::None || to.kind == LocationKind::None || lost(from))
                    return false; // uncovered(allocator-invariant)
                // A root's cell holds its value from the store after its definition on (rootStores()), as in
                // splits(): moving it there again would be a store before the target's first instruction,
                // which may be a safepoint, and a safepoint adds none (P5b Decision D16).
                if (to.kind == LocationKind::Slot && _placements.cellOf(reg))
                    continue;
                add(gap.first, gap.second, from, to);
            }
            auto const arguments = _function.arguments(edge);
            auto const parameters = _function.parameters(edge.target);
            for (auto const index: std::views::iota(std::size_t { 0 }, arguments.size()))
            {
                auto const to = _placements.at(std::to_underlying(parameters[index]), entry);
                auto const from = _placements.at(std::to_underlying(arguments[index]), end);
                if (from.kind == LocationKind::None || to.kind == LocationKind::None || lost(from))
                    return false; // uncovered(allocator-invariant)
                add(gap.first, gap.second, from, to);
            }
            return true;
        }

        MachineFunction const& _function;
        Facts const& _facts;
        Layout const& _layout;
        Placements const& _placements;
        BlockOrder const& _order;
        CancellationPoll& _poll;
        ScanWork* _work; ///< Where the work of leaving out stores is counted, if anywhere.
        std::pmr::memory_resource& _memory;
        std::pmr::vector<GapMove> _moves;
    };

    /// Whether the moves need the scratch slot, which the frame then reserves.
    enum class ScratchSlot : uint8_t
    {
        Unused, ///< No cycle was broken through it.
        Used,   ///< A cycle was broken through it.
    };

    /// Per instruction, the moves before it: each gap's phases in order, each phase's parallel moves
    /// sequentialized through @p scratch.
    struct SequentialMoves
    {
        std::pmr::vector<std::pair<uint32_t, std::pmr::vector<Move>>> runs; ///< (instruction, its moves)
        ScratchSlot scratch = ScratchSlot::Unused; ///< Whether a cycle was broken through the scratch slot.
        RegisterSet carriers {}; ///< The free registers slot-to-slot moves and broken cycles went through.
    };

    /// The register a cycle among @p parallel, the moves of one phase of @p gap, is broken through: one no
    /// value holds around the gap and none of its moves names (@p named), where every move is of a General
    /// value and there is one; none, and the scratch slot takes the cycle (a store and a load, not two
    /// register moves).
    [[nodiscard]] std::optional<PhysicalRegister> cycleCarrierOf(std::span<Move const> parallel,
                                                                 uint32_t gap,
                                                                 Occupancy const& occupancy,
                                                                 std::span<PhysicalRegister const> carriers,
                                                                 RegisterSet named) noexcept
    {
        if (!std::ranges::all_of(
                parallel, [](Move const& each) { return each.from.registerClass == RegisterClass::General; }))
            return std::nullopt;
        return occupancy.freeAround(gap, carriers, named);
    }

    /// The register @p move goes through, where it is from one slot to another around @p gap: a General
    /// one no value holds there and @p taken does not name; else, for a word, a Float one likewise, which
    /// carries its bits as a float's, loaded and stored whole. A loop that keeps every General register busy
    /// seldom touches the Float ones, and a push and a pop of memory operands took 5.8 cycles of chacha20's
    /// rounds loop's back edge (#42). None where @p move is not between slots, or each register is taken.
    [[nodiscard]] std::optional<PhysicalRegister> slotToSlotCarrier(
        Move const& move,
        uint32_t gap,
        Occupancy const& occupancy,
        std::span<PhysicalRegister const> carriers,
        std::span<PhysicalRegister const> floatCarriers,
        RegisterSet taken) noexcept
    {
        if (move.from.kind != LocationKind::Slot || move.to.kind != LocationKind::Slot
            || move.from.registerClass != RegisterClass::General)
            return std::nullopt;
        if (auto const carrier = occupancy.freeAround(gap, carriers, taken))
            return carrier;
        if (move.from.width != machine::ValueWidth::Word)
            return std::nullopt; // uncovered(general-is-word)
        return occupancy.freeAround(gap, floatCarriers, taken);
    }

    /// @return The moves; or Cancelled, each move counted on @p poll.
    [[nodiscard]] std::expected<SequentialMoves, CompileError> sequentialize(
        std::span<GapMove const> moves,
        std::span<uint32_t const> instructionAt,
        Location scratch,
        Occupancy const& occupancy,
        std::span<PhysicalRegister const> carriers,
        std::span<PhysicalRegister const> floatCarriers,
        CancellationPoll& poll,
        std::pmr::memory_resource& memory)
    {
        auto result = SequentialMoves { .runs = decltype(SequentialMoves::runs) { &memory } };
        auto parallel = std::pmr::vector<Move> { &memory };
        auto named = RegisterSet {}; // the registers the moves of the current gap, every phase, read or write
        for (auto const index: std::views::iota(std::size_t { 0 }, moves.size()))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            auto const& move = moves[index];
            if (index == 0 || moves[index - 1].gap != move.gap)
            {
                named = RegisterSet {};
                for (auto const& sameGap: moves.subspan(index))
                {
                    if (sameGap.gap != move.gap)
                        break;
                    for (auto const place: { sameGap.move.from, sameGap.move.to })
                        if (place.kind == LocationKind::Register)
                            named = named.with(place.physicalRegister());
                }
            }
            parallel.push_back(move.move);
            if (index + 1 != moves.size() && moves[index + 1].gap == move.gap
                && moves[index + 1].phase == move.phase)
                continue;
            auto const instruction = instructionAt[(move.gap + 1) / 2];
            Require(instruction != None); // every move's gap is followed by an instruction (Layout::isGap())
            if (result.runs.empty() || result.runs.back().first != instruction)
                result.runs.emplace_back(instruction, std::pmr::vector<Move> { &memory });
            auto const cycleCarrier = cycleCarrierOf(parallel, move.gap, occupancy, carriers, named);
            auto const through = cycleCarrier ? Location::of(*cycleCarrier) : scratch;
            // A slot-to-slot move's carrier is not the cycle's, which may hold a saved value meanwhile.
            auto const taken = cycleCarrier ? named.with(*cycleCarrier) : named;
            for (auto const& sequential: sequentializeParallelMoves(parallel, through, memory))
            {
                if (cycleCarrier && (sequential.from.samePlace(through) || sequential.to.samePlace(through)))
                    result.carriers = result.carriers.with(*cycleCarrier);
                if (sequential.from.samePlace(scratch) || sequential.to.samePlace(scratch))
                    result.scratch = ScratchSlot::Used;
                // A move from one slot to another goes through a register no value holds around the gap,
                // where there is one: a load and a store, not a push and a pop of memory operands.
                auto const carrier =
                    slotToSlotCarrier(sequential, move.gap, occupancy, carriers, floatCarriers, taken);
                if (!carrier)
                {
                    result.runs.back().second.push_back(sequential);
                    continue;
                }
                auto const carrierRegister = *carrier;
                auto const asCarried = [&](Location slot) {
                    slot.registerClass = carrierRegister.registerClass;
                    return slot;
                };
                result.carriers = result.carriers.with(carrierRegister);
                result.runs.back().second.push_back(
                    Move { .from = asCarried(sequential.from), .to = Location::of(carrierRegister) });
                result.runs.back().second.push_back(
                    Move { .from = Location::of(carrierRegister), .to = asCarried(sequential.to) });
            }
            parallel.clear();
        }
        return result;
    }

    /// The frame from its bottom: the outgoing area, the spill slots, the saved registers (by the internal
    /// convention row of @p reload, P5b Decision D7) and the context slot of @p contextSlotBytes (the
    /// function's own, MachineFunction::contextSlotBytes(): a module that reloads its context, a function
    /// with handlers, or one made to keep the slot without reloading), the caller's frame pointer, the return
    /// address.
    [[nodiscard]] FrameLayout frameOf(machine::ITarget const& target,
                                      RegisterSet written,
                                      uint64_t outgoing,
                                      uint64_t spillBytes,
                                      machine::ContextReload reload,
                                      uint64_t contextSlotBytes)
    {
        auto const& host = target.conventionRow(machine::hostConvention(target.description()));
        // The module's internal convention: the context-reload row preserves no InstanceContext register,
        // which such a function keeps in its context slot instead.
        auto const& internal = target.internalConventionRow(reload);
        auto const stack = target.stackRule();
        auto saved = RegisterSet {};
        for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
            for (auto const number: std::views::iota(uint8_t { 0 }, machine::MaximumRegistersPerClass))
                if (auto const reg = PhysicalRegister { .registerClass = registerClass, .number = number };
                    written.contains(reg) && internal.calleeSaved.contains(reg))
                    saved = saved.with(reg);
        // The frame pointer's save counts before the frame is aligned: a prologue's push of it keeps every
        // call aligned.
        // The context slot rounds with the saves, as one area: arm64's prologue lays it out first among them.
        auto const above =
            stack.saveAreaBytes(saved, contextSlotBytes) + stack.framePointerBytes + stack.returnAddressBytes;
        auto const alignment = std::max<uint64_t>({ stack.alignment, host.stackAlignment, 1 });
        return FrameLayout {
            .totalBytes = alignUp(outgoing + spillBytes + above, alignment),
            .calleeSaved = saved,
            .outgoingBytes = outgoing,
            .spillOffset = outgoing,
            .spillBytes = spillBytes,
            .contextSlotBytes = contextSlotBytes,
        };
    }

    /// Rewrites every register operand of @p function's laid-out instructions to its place: a fixed one to
    /// its fixed register, a read to where its value is in the gap before, a write to where it goes.
    /// @return Nothing; InternalVerificationFailed should an operand find its value in no register; or
    ///         Cancelled, each instruction and its operands counted on @p poll.
    [[nodiscard]] std::expected<void, CompileError> rewriteOperands(MachineFunction& function,
                                                                    machine::ITarget const& target,
                                                                    LiveIntervals const& live,
                                                                    Placements const& placements,
                                                                    CancellationPoll& poll)
    {
        auto placed = true; // whether every operand found its value in a register: an allocator invariant
        auto const place = [&](RegisterName& name, uint32_t at) {
            if (name.kind != RegisterKind::Virtual)
                return;
            auto const location = placements.at(name.number, at);
            placed = placed && location.kind == LocationKind::Register;
            name = RegisterName::of(location.physicalRegister());
        };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const position = live.instructionPositions[index];
            if (position == intermediate::Unnumbered)
                continue; // a block linearize() left out: unreachable, never encoded
            auto const rows = target.constraints(function.instruction(index).opcode);
            auto const operands = function.operands(index);
            if (auto polled = poll.step(1 + operands.size()); !polled)
                return polled;
            for (auto const operandIndex: std::views::iota(std::size_t { 0 }, operands.size()))
            {
                if (auto* address = std::get_if<MemoryOperand>(&operands[operandIndex]))
                {
                    place(address->base, position - 1);
                    place(address->index, position - 1);
                    place(address->countdown, position - 1);
                    continue;
                }
                auto* reg = std::get_if<RegisterOperand>(&operands[operandIndex]);
                if (reg == nullptr || reg->name.kind != RegisterKind::Virtual)
                    continue;
                auto const& row = rowOf(rows, operandIndex);
                auto const reads = reg->role == OperandRole::Use || reg->role == OperandRole::UseDef;
                if (row.fixed)
                    reg->name = RegisterName::of(
                        PhysicalRegister { .registerClass = row.registerClass, .number = *row.fixed });
                else
                    place(reg->name, reads ? position - 1 : position);
            }
        }
        if (placed)
            return {};
        return refused(); // uncovered(allocator-invariant)
    }
    /// Records in @p work, when there is one, that the allocation entered @p phase.
    void enterPhase(ScanWork* work, AllocationPhase phase) noexcept
    {
        if (work != nullptr)
            work->phase = phase;
    }

    /// Per virtual register of @p function, the index of the constant it holds (MachineFunction::
    /// registerConstants()) where it is emitted again rather than spilled, else None: a word-wide General
    /// register noted to hold one (noteRegisterConstant()), set by one instruction alone (one write, no copy
    /// out of a fixed register, no block parameter), and no safepoint's root, whose cell a stack map reads.
    /// Its Slot children take no slot and store nothing; a reload, or an edge that reads it there, emits the
    /// constant (LocationKind::Constant). A loop's value defined at its top and read only past its exits is
    /// then stored nowhere, where it was stored on every iteration (shootout-base64's decoder, #42).
    /// @param roots Per virtual register, its index among the roots, or None.
    /// @return The indices; or Cancelled, each register counted on @p poll.
    [[nodiscard]] std::expected<std::pmr::vector<uint32_t>, CompileError> rematerializableOf(
        MachineFunction const& function,
        Facts const& facts,
        std::span<uint32_t const> roots,
        CancellationPoll& poll,
        std::pmr::memory_resource& memory)
    {
        auto const registers = function.virtualRegisterCount();
        auto constants = std::pmr::vector<uint32_t>(registers, None, &memory);
        if (function.registerConstants().empty())
            return constants;
        auto isParameter = std::pmr::vector<uint8_t>(registers, 0, &memory);
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const parameter: function.parameters(BlockId { block }))
                isParameter[std::to_underlying(parameter)] = 1;
        for (auto const reg: std::views::iota(uint32_t { 0 }, registers))
        {
            auto const constant = function.registerConstantOf(VirtualRegister { reg });
            if (!constant)
                continue;
            auto const uses = facts.uses.of(reg);
            if (auto polled = poll.step(1 + uses.size()); !polled)
                return std::unexpected { polled.error() };
            auto const writes =
                std::ranges::count(uses, UseKind::Write, [](UseSite const& use) { return use.kind; });
            if (writes == 1 && roots[reg] == None && isParameter[reg] == 0
                && facts.classes[reg] == RegisterClass::General
                && facts.widths[reg] == machine::ValueWidth::Word
                && std::ranges::equal_range(facts.copiesOut, reg, {}, &FixedCopy::reg).empty())
                constants[reg] = *constant;
        }
        return constants;
    }

    /// Per virtual register, the end of the loop whose header takes it as a parameter: the loop's back edges
    /// write it there, past its last read. 0 for every other register.
    [[nodiscard]] std::pmr::vector<uint32_t> loopEndsOfParameters(MachineFunction const& function,
                                                                  Layout const& layout,
                                                                  std::pmr::memory_resource& memory)
    {
        auto headEnds = std::pmr::vector<uint32_t>(layout.blockCount(), 0, &memory);
        for (auto const slot: std::views::iota(uint32_t { 0 }, layout.blockCount()))
        {
            auto const blockEnd = slot + 1 < layout.blockCount() ? layout.start(slot + 1) : layout.end();
            for (auto head = layout.loopHead(slot); head != None; head = layout.parentLoopHead(head))
                headEnds[head] = std::max(headEnds[head], blockEnd);
        }
        auto loopEnds = std::pmr::vector<uint32_t>(function.virtualRegisterCount(), 0, &memory);
        for (auto const slot: std::views::iota(uint32_t { 0 }, layout.blockCount()))
            if (layout.loopHead(slot) == slot)
                for (auto const parameter: function.parameters(layout.block(slot)))
                    loopEnds[std::to_underlying(parameter)] = headEnds[slot];
        return loopEnds;
    }

    /// Whether @p ranges, a register's live ranges in order, hold its value past @p position: a range that
    /// holds it and goes on after it. One that ends at @p position is a read there, the last.
    [[nodiscard]] Across livePast(std::span<LiveRange const> ranges, uint32_t position) noexcept
    {
        auto const found =
            std::ranges::partition_point(ranges, [&](LiveRange range) { return range.end <= position; });
        return found != ranges.end() && found->start <= position ? Across::Yes : Across::No;
    }

    /// Narrows every safepoint's roots of @p function to those live past it where its SafepointRoots counts
    /// the dead ones (DeadRoots::Counted: RootPolicy::Live, P20 Decision D6), each dropped one counted as an
    /// opaque item (MachineFunction::narrowRoots()); leaves them all where it keeps them. A safepoint the
    /// layout left out, which never runs, keeps none under every SafepointRoots: no root takes a cell for a
    /// listing that never runs, such as a parameter of a block no edge reaches, which no edge delivers to its
    /// cell (verifyRootCells()). Selection lays out every block it makes, so no compile has one.
    /// @return Nothing; or Cancelled.
    [[nodiscard]] std::expected<void, CompileError> narrowToLiveRoots(MachineFunction& function,
                                                                      Facts const& facts,
                                                                      LiveIntervals const& live,
                                                                      CancellationPoll& poll,
                                                                      std::pmr::memory_resource& memory)
    {
        auto const deadRoots = safepointRootsRow(function.safepointRoots()).deadRoots;
        auto kept = std::pmr::vector<VirtualRegister> { &memory };
        for (auto const index: std::views::iota(std::size_t { 0 }, function.safepoints().size()))
        {
            auto const& safepoint = function.safepoints()[index];
            auto const position = live.instructionPositions[safepoint.instruction];
            if (position != intermediate::Unnumbered && deadRoots == DeadRoots::Kept)
                continue;
            kept.clear();
            for (auto const root: function.roots(safepoint))
            {
                if (auto polled = poll.step(1); !polled)
                    return polled;
                if (position != intermediate::Unnumbered
                    && livePast(facts.ranges.of(std::to_underlying(root)), position) == Across::Yes)
                    kept.push_back(root);
            }
            function.narrowRoots(index, kept);
        }
        return {};
    }

    /// Reads Facts::rootSites off @p function: per virtual register, the positions of the safepoints it is a
    /// root of, in order, where a collection may move what they hold (RootMotion::Moving); none for any
    /// register otherwise.
    /// @return Nothing; or Cancelled.
    [[nodiscard]] std::expected<void, CompileError> readRootSites(Facts& facts,
                                                                  MachineFunction const& function,
                                                                  LiveIntervals const& live,
                                                                  CancellationPoll& poll,
                                                                  std::pmr::memory_resource& memory)
    {
        // The laid-out safepoints by position, so that each register's sites come out in order.
        auto ordered = std::pmr::vector<std::pair<uint32_t, uint32_t>> { &memory };
        if (safepointRootsRow(function.safepointRoots()).motion == RootMotion::Moving)
            for (auto const [index, safepoint]: core::views::enumerate(function.safepoints()))
                if (auto const position = live.instructionPositions[safepoint.instruction];
                    position != intermediate::Unnumbered)
                    ordered.emplace_back(position, static_cast<uint32_t>(index));
        if (auto polled = poll.step(1 + ordered.size()); !polled)
            return polled;
        std::ranges::sort(ordered);
        return facts.rootSites.buildByCounting(
            function.virtualRegisterCount(),
            [&](auto const& sink) -> std::expected<void, CompileError> {
                for (auto const& [position, index]: ordered)
                    for (auto const root: function.roots(function.safepoints()[index]))
                    {
                        if (auto polled = poll.step(1); !polled)
                            return polled;
                        sink(std::to_underlying(root), position);
                    }
                return {};
            },
            poll);
    }

    /// What the allocation reads from its scan on: the function and what was computed of it.
    struct AfterScan
    {
        MachineFunction& function;                   ///< The function allocated.
        machine::ITarget const& target;              ///< Its target.
        CompileLimits const& limits;                 ///< The compile's caps (maxRootCells).
        uint64_t frameCost = 0;                      ///< The Wasm stack values its frame is bounded by.
        Facts const& facts;                          ///< What the scan read.
        Layout const& layout;                        ///< The positions of its blocks.
        machine::LiveIntervals const& live;          ///< Its live intervals.
        machine::BlockOrder const& order;            ///< Its blocks' order.
        intermediate::ControlFlowGraph const& graph; ///< Its blocks' predecessors.
        CancellationPoll& poll;                      ///< The count of the work, polled.
        std::pmr::memory_resource& memory;           ///< What the temporaries allocate from.
        ScanWork* work = nullptr;                    ///< Where the phase is reported, if anywhere.
    };

    /// The allocation after its scan: the children placed, the gap moves collected and made sequential, the
    /// frame laid out and checked, and the operands rewritten.
    /// @return The frame; FrameTooLarge, Cancelled or what rewriteOperands() refuses.
    [[nodiscard]] std::expected<FrameLayout, CompileError> placeAndRewrite(Scan const& scan,
                                                                           AfterScan const& in)
    {
        auto& function = in.function;
        auto const& target = in.target;
        auto const frameCost = in.frameCost;
        // A function of any vector takes the wide rate for its whole frame (P5b Decision D5), one of words
        // only the narrow one: a sound bound beside its module's (CompiledCode::wideValues), which is wide
        // whenever one of its functions is.
        auto const functionValues = function.wideValues();
        // Its slots are a vector's 16 bytes or a word's 8, and its scratch slot holds the widest value a
        // cycle of moves may save: the spill area and the scratch slot start at a multiple of their width.
        auto const slotAlignment = uint64_t { functionValues == machine::WideValues::Yes
                                                  ? machine::bytesOf(machine::ValueWidth::Vector)
                                                  : SlotBytes };
        auto const& facts = in.facts;
        auto const& layout = in.layout;
        auto const& live = in.live;
        auto const& order = in.order;
        auto& poll = in.poll;
        auto& memory = in.memory;
        auto* const work = in.work;

        auto const tooLarge = [&](uint64_t requested) {
            return std::unexpected { CompileError {
                .code = CompileErrorCode::FrameTooLarge,
                .requested = requested,
                .limit = machine::maximumFrameBytes(target.frameRule(), frameCost, functionValues) } };
        };
        auto outgoing =
            uint64_t { target.conventionRow(machine::hostConvention(target.description())).shadowSpaceBytes };
        for (auto const& site: function.callSites())
            outgoing = std::max(outgoing, uint64_t { site.outgoingBytes });
        outgoing = alignUp(outgoing, slotAlignment);
        if (outgoing > std::numeric_limits<uint32_t>::max())
            return tooLarge(outgoing);
        enterPhase(work, AllocationPhase::Placement);
        // The safepoints' roots, each once, in register order: each takes a root cell of its own (P5b
        // Decision D16), within CompileLimits::maxRootCells.
        auto roots = std::pmr::vector<uint32_t>(function.virtualRegisterCount(), None, &memory);
        for (auto const& safepoint: function.safepoints())
            for (auto const root: function.roots(safepoint))
                roots[std::to_underlying(root)] = 0;
        auto rootCount = uint32_t { 0 };
        for (auto& root: roots)
            if (root != None)
                root = rootCount++;
        if (rootCount > in.limits.maxRootCells)
            return std::unexpected { CompileError { .code = CompileErrorCode::TooManyRootCells,
                                                    .requested = rootCount,
                                                    .limit = in.limits.maxRootCells } };
        auto const constants = rematerializableOf(function, facts, roots, poll, memory);
        if (!constants)
            return std::unexpected { constants.error() };
        auto const loopEnds = loopEndsOfParameters(function, layout, memory);
        auto const rootLifetimes = rootCellLifetimes(RootCellFacts { .function = function,
                                                                     .facts = facts,
                                                                     .layout = layout,
                                                                     .live = live,
                                                                     .order = order,
                                                                     .graph = in.graph },
                                                     roots,
                                                     rootCount,
                                                     poll,
                                                     memory);
        if (!rootLifetimes)
            return std::unexpected { rootLifetimes.error() };
        auto const rootCells = packRootCells(*rootLifetimes, poll, memory);
        if (!rootCells)
            return std::unexpected { rootCells.error() };
        auto const placed = Placements::of(scan.children(),
                                           facts,
                                           function.virtualRegisterCount(),
                                           static_cast<uint32_t>(outgoing),
                                           uint64_t { layout.end() } + 1,
                                           roots,
                                           *constants,
                                           loopEnds,
                                           layout,
                                           *rootCells,
                                           poll,
                                           memory);
        if (!placed)
            return std::unexpected { placed.error() };
        auto const& placements = *placed;
        // The spill slots' offsets, and the scratch slot's past them, are 32 bits wide: past that no frame
        // keeps a frame rule anyway.
        auto const scratchOffset = alignUp(outgoing + placements.slotBytes(), slotAlignment);
        if (scratchOffset + slotAlignment > std::numeric_limits<uint32_t>::max())
            return tooLarge(scratchOffset + slotAlignment);
        auto const scratch = Location::slot(RegisterClass::General, static_cast<uint32_t>(scratchOffset));

        enterPhase(work, AllocationPhase::GapMoves);
        auto moves = GapMoves { function, facts, layout, placements, order, poll, work, memory }.collect();
        if (!moves)
            return std::unexpected { moves.error() };
        enterPhase(work, AllocationPhase::Sequentialization);
        auto instructionAt = std::pmr::vector<uint32_t>((layout.end() / 2) + 1, None, &memory);
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            if (auto const position = live.instructionPositions[index]; position != intermediate::Unnumbered)
                instructionAt[position / 2] = index;
        }
        auto const occupancy = Occupancy::of(
            placements, facts, function.virtualRegisterCount(), uint64_t { layout.end() } + 1, poll, memory);
        if (!occupancy)
            return std::unexpected { occupancy.error() };
        auto const sequentialized = sequentialize(*moves,
                                                  instructionAt,
                                                  scratch,
                                                  *occupancy,
                                                  target.allocatable(RegisterClass::General),
                                                  target.allocatable(RegisterClass::Float),
                                                  poll,
                                                  memory);
        if (!sequentialized)
            return std::unexpected { sequentialized.error() };
        auto const& sequential = *sequentialized;

        enterPhase(work, AllocationPhase::Rewrite);
        auto written = facts.written;
        for (auto const registerClass: { RegisterClass::General, RegisterClass::Float })
            for (auto const reg: target.allocatable(registerClass))
                if (sequential.carriers.contains(reg))
                    written = written.with(reg);
        for (auto const& child: scan.children())
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            if (child.placement == Placement::Register && child.from < child.to)
                written = written.with(child.physical);
        }
        auto const spillBytes = sequential.scratch == ScratchSlot::Used
                                    ? scratchOffset + slotAlignment - outgoing
                                    : placements.slotBytes();
        auto const frame = frameOf(
            target, written, outgoing, spillBytes, function.contextReload(), function.contextSlotBytes());
        auto const& host = target.conventionRow(machine::hostConvention(target.description()));
        if (auto checked = machine::checkFrame(
                               target.frameRule(), target.stackRule(), host, frameCost, functionValues, frame)
                               .and_then([&] { return machine::checkOutgoingArea(function, frame); });
            !checked)
            return std::unexpected { checked.error() };

        for (auto const& [instruction, run]: sequential.runs)
        {
            if (auto polled = poll.step(1); !polled)
                return std::unexpected { polled.error() };
            function.setMovesBefore(instruction, run);
        }
        for (auto const reg: std::views::iota(uint32_t { 0 }, function.virtualRegisterCount()))
            if (auto const cell = placements.cellOf(reg))
                function.setRootCell(VirtualRegister { reg }, *cell);
        // Every root's cell written at its definition and at no safepoint, checked while the operands still
        // name the virtual registers.
        if (!function.safepoints().empty())
            if (auto checked = machine::verifyRootCells(function); !checked)
                return std::unexpected { checked.error() }; // uncovered(allocator-invariant)
        return rewriteOperands(function, target, live, placements, poll).transform([&] { return frame; });
    }

} // namespace

std::expected<FrameLayout, CompileError> LinearScanAllocator::allocate(
    MachineFunction& function,
    machine::ITarget const& target,
    uint64_t frameCost,
    intermediate::IInterruption const& interruption,
    FunctionArena& memory) const
{
    // One count of the work for the walks before liveness and after the scan, which poll by their own.
    auto poll = CancellationPoll { interruption };
    if (auto verified = machine::verifyMachineFunction(function, target, poll); !verified)
        return std::unexpected { verified.error() };
    auto const graph = machine::controlFlowGraphOf(function, memory);
    auto const dominators = intermediate::DominatorTree::of(graph, memory, poll.interruption());
    if (!dominators)
        return cancelledAllocation();
    auto const loops = intermediate::LoopNesting::of(graph, *dominators, memory, poll.interruption());
    if (!loops)
        return cancelledAllocation();
    auto order = machine::linearize(function, *loops, memory, poll.interruption());
    if (!order)
        return std::unexpected { order.error() };
    auto none = NoLiveInCharge {};
    // The intervals go back with the function arena's chunks, as the scan's holdings do: destroyed interval
    // by interval at the cap, they took tens of milliseconds with no poll before the encoder's first (P5 Task
    // 19).
    auto liveOrRefusal =
        Abandonable<std::expected<LiveIntervals, CompileError>> { machine::computeLiveIntervals(
            function, *order, *loops, _limits, interruption, memory, _charge != nullptr ? *_charge : none) };
    liveOrRefusal.abandon();
    if (!*liveOrRefusal)
        return std::unexpected { (*liveOrRefusal).error() };
    auto const& live = **liveOrRefusal;
    auto const layout = Layout { *order, live, *loops, memory };
    auto facts = FactsReader { function, target, live, layout, interruption, memory }.read();
    if (!facts)
        return std::unexpected { facts.error() };
    // The roots as the policy keeps them (P20 Decision D6), and where a collection may move what they hold.
    if (auto rooted = narrowToLiveRoots(function, *facts, live, poll, memory).and_then([&] {
            return readRootSites(*facts, function, live, poll, memory);
        });
        !rooted)
        return std::unexpected { rooted.error() };

    auto scan = Scan { function, target, *facts, layout, interruption, memory };
    // Everything from the scan on, so that one place sees every way it ends: the allocation, from the scan's
    // own polls or any after it, abandons what the registers hold to the function arena.
    auto const allocated = [&]() -> std::expected<FrameLayout, CompileError> {
        enterPhase(_work, AllocationPhase::Scan);
        auto ran = scan.run();
        if (_work != nullptr)
            _work->steps += scan.steps();
        if (!ran)
            return std::unexpected { ran.error() };

        return placeAndRewrite(scan,
                               AfterScan { .function = function,
                                           .target = target,
                                           .limits = _limits,
                                           .frameCost = frameCost,
                                           .facts = *facts,
                                           .layout = layout,
                                           .live = live,
                                           .order = *order,
                                           .graph = graph,
                                           .poll = poll,
                                           .memory = memory,
                                           .work = _work });
    }();
    // However it ends, the registers' trees of held ranges go back with the function arena's chunks:
    // destroyed node by node, millions of them at the cap, they would take over 100 ms with no poll between
    // the allocation's last question and the encoder's first (P5 Task 19), or past a cancellation.
    scan.abandonHoldings();
    return allocated;
}

} // namespace isoline::compiler::registerallocation
