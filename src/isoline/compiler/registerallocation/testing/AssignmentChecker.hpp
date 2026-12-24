// SPDX-License-Identifier: Apache-2.0
#pragma once

// The assignment checker: an allocation's independent proof. It re-simulates an allocated function on its
// places (registers and slots), each holding the set of values known to be there, and checks that every
// operand reads the value its definition wrote: the definition the unallocated function reaches the read
// with. It knows nothing of how the allocator decided: only the function before allocation, the function
// after (the same instructions, every register operand physical, the moves before each instruction), and the
// frame. So a dropped clobber, a forgotten reload, a misordered parallel move or a wrong edge move shows as a
// read that finds another value.
//
// A place's set is a forward dataflow fact over the control-flow graph, joined by intersection and iterated
// to a fixpoint in reverse postorder; on an edge, the places holding an argument also hold the target's
// parameter. Every definition is a value, a definition in a loop the same value on every iteration: it is
// removed from every place before it is written again. A physical register read with no definition before it
// in its block reads what it held at the function's entry (in the entry block) and is not checked elsewhere,
// but for a register the target never allocates, which is expected to hold its entry value in every block:
// a write to it is a value like any other (so a pinned register written in one block reads wrong in the
// next), except where the target discards the write (its zero register).
// Test support (reused by Task 15 on whole modules), linked into no shipped binary.

#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <iterator>
#include <limits>
#include <map>
#include <memory_resource>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/machine/CallingConvention.hpp>
#include <isoline/compiler/machine/FrameRule.hpp>
#include <isoline/compiler/machine/Linearize.hpp>
#include <isoline/compiler/machine/MachineFunction.hpp>
#include <isoline/compiler/machine/MachineVerifier.hpp>
#include <isoline/compiler/machine/Target.hpp>

namespace isoline::compiler::registerallocation::testing
{

/// What the checker found wrong with an allocation.
enum class AssignmentFaultKind : uint8_t
{
    ShapeChanged,     ///< The allocated function's instructions or operands differ beyond their registers.
    VirtualLeft,      ///< A register operand still names a virtual register.
    BadPlace,         ///< A move or an operand names a place outside the register files or the spill area.
    WrongValue,       ///< A read finds another value than the definition the function reaches it with.
    ConstraintBroken, ///< The allocated function breaks its target's constraint rows
                      ///< (verifyMachineFunction()).
    FrameRefused,     ///< The frame breaks the target's frame or stack rule (checkFrame()).
    OutgoingTooSmall, ///< The frame's outgoing area does not cover a call site (checkOutgoingArea()).
    UnsavedRegister,  ///< The function writes a callee-saved register its frame does not save.
    /// A safepoint's root cell does not hold its root there: another value wrote the cell on a way from the
    /// root's definition to the safepoint (P5b Decision D16), or the root has no cell.
    RootCellLost,
};

/// A fault, and where: the instruction and operand, when it is at one.
struct AssignmentFault
{
    AssignmentFaultKind kind = AssignmentFaultKind::ShapeChanged; ///< What is wrong.
    std::optional<uint32_t> instruction {};                       ///< The instruction, by index.
    std::optional<uint32_t> operand {};                           ///< Its operand, by position.

    /// Whether both describe the same fault.
    [[nodiscard]] bool operator==(AssignmentFault const&) const noexcept = default;
};

namespace detail
{
    /// No value, no index.
    inline constexpr auto NoValue = std::numeric_limits<uint32_t>::max();

    /// The places of the simulation: per class its MaximumRegistersPerClass registers, then the spill slots.
    inline constexpr auto RegisterPlaces =
        static_cast<uint32_t>(machine::RegisterClassCount) * machine::MaximumRegistersPerClass;

    /// The values known to be at each place, with an index from each value to the places that may hold it
    /// (lazily: a place it left stays listed until the value is killed), so a definition kills its value's
    /// earlier copies in O(copies), not O(places).
    class State
    {
      public:
        State(uint32_t places, std::pmr::memory_resource& memory):
            _memory { &memory },
            _contents(places, std::pmr::vector<uint32_t> { &memory }, &memory),
            _where { &memory }
        {
        }

        [[nodiscard]] bool holds(uint32_t place, uint32_t value) const
        {
            return std::ranges::binary_search(_contents[place], value);
        }

        void add(uint32_t place, uint32_t value)
        {
            auto& values = _contents[place];
            auto const found = std::ranges::lower_bound(values, value);
            if (found != values.end() && *found == value)
                return;
            values.insert(found, value);
            _where.try_emplace(value).first->second.push_back(place);
        }

        /// Removes @p value from every place.
        void kill(uint32_t value)
        {
            auto const listed = _where.find(value);
            if (listed == _where.end())
                return;
            for (auto const place: listed->second)
                if (auto const found = std::ranges::lower_bound(_contents[place], value);
                    found != _contents[place].end() && *found == value)
                    _contents[place].erase(found);
            _where.erase(listed);
        }

        /// @p to holds what @p from holds.
        void copy(uint32_t from, uint32_t to)
        {
            if (from == to)
                return;
            _contents[to] = _contents[from];
            for (auto const value: _contents[to])
                _where.try_emplace(value).first->second.push_back(to);
        }

        /// Removes from @p place every value @p lost says it loses: what a register a call preserves only in
        /// part keeps of what it held (machine::PreservedWidth::Low64: no vector).
        template <typename Lost>
        void lose(uint32_t place, Lost const& lost)
        {
            std::erase_if(_contents[place], lost);
        }

        /// @p place holds @p value alone.
        void set(uint32_t place, uint32_t value)
        {
            _contents[place].assign(1, value);
            _where.try_emplace(value).first->second.push_back(place);
        }

        /// The places that may hold @p value (Require: then checked with holds()).
        [[nodiscard]] std::pmr::vector<uint32_t> placesOf(uint32_t value) const
        {
            auto places = std::pmr::vector<uint32_t> { _memory };
            if (auto const listed = _where.find(value); listed != _where.end())
                for (auto const place: listed->second)
                    if (holds(place, value))
                        places.push_back(place);
            return places;
        }

        /// Keeps at each place only what @p other holds there too.
        void intersect(State const& other)
        {
            for (auto const place: std::views::iota(std::size_t { 0 }, _contents.size()))
            {
                auto kept = std::pmr::vector<uint32_t> { _memory };
                std::ranges::set_intersection(
                    _contents[place], other._contents[place], std::back_inserter(kept));
                _contents[place] = std::move(kept);
            }
        }

        /// Whether both hold the same values at every place.
        [[nodiscard]] bool operator==(State const& other) const { return _contents == other._contents; }

      private:
        std::pmr::memory_resource* _memory;
        std::pmr::vector<std::pmr::vector<uint32_t>> _contents;     ///< Per place, its values, sorted.
        std::pmr::map<uint32_t, std::pmr::vector<uint32_t>> _where; ///< Per value, the places it was put at.
    };

    /// A read of a physical register with no definition before it in a block other than the entry: no value,
    /// so the read finds none (the machine verifier refuses such a function first).
    inline constexpr auto Undefined = NoValue - 1;

    /// The checker's run over one allocation.
    class Checker
    {
      public:
        Checker(machine::MachineFunction const& before,
                machine::MachineFunction const& after,
                machine::ITarget const& target,
                machine::FrameLayout const& frame,
                machine::RegisterSet allocatable,
                std::pmr::memory_resource& memory):
            _before { before },
            _after { after },
            _target { target },
            _frame { frame },
            _allocatable { allocatable },
            _discarded { target.discardedRegisters() },
            _unallocatedClobbers { target.unallocatedClobbers() },
            _memory { memory },
            _slots { static_cast<uint32_t>(frame.spillBytes / 8) },
            _parameterBase(before.blockCount(), NoValue, &memory),
            _firstDefinition(before.instructionCount(), NoValue, &memory),
            _outValue(before.virtualRegisterCount(), NoValue, &memory),
            _local(before.virtualRegisterCount(), NoValue, &memory),
            _localStamp(before.virtualRegisterCount(), NoValue, &memory),
            _physicalLocal(RegisterPlaces, NoValue, &memory),
            _physicalStamp(RegisterPlaces, NoValue, &memory),
            _vectorValues(&memory),
            _constantValues(before.registerConstants().size(), NoValue, &memory),
            _safepointAt(after.instructionCount(), NoValue, &memory)
        {
            for (auto const [index, safepoint]: core::views::enumerate(after.safepoints()))
                _safepointAt[safepoint.instruction] = static_cast<uint32_t>(index);
            // Value ids: the registers' entry values first, then each block's parameters and each written
            // operand, in block and instruction order.
            auto next = RegisterPlaces;
            for (auto const block: std::views::iota(uint32_t { 0 }, before.blockCount()))
            {
                _parameterBase[block] = next;
                for (auto const parameter: before.parameters(machine::BlockId { block }))
                {
                    markWidth(next, before.width(parameter));
                    _outValue[std::to_underlying(parameter)] = next++;
                }
                for (auto const instruction: before.instructions(machine::BlockId { block }))
                {
                    _firstDefinition[instruction] = next;
                    for (auto const& operand: before.operands(instruction))
                        if (auto const* reg = std::get_if<machine::RegisterOperand>(&operand);
                            reg != nullptr && reg->role != machine::OperandRole::Use)
                        {
                            if (reg->name.kind == machine::RegisterKind::Virtual)
                            {
                                markWidth(next, before.width(machine::VirtualRegister { reg->name.number }));
                                _outValue[reg->name.number] = next;
                            }
                            ++next;
                        }
                        else if (auto const* clobber = std::get_if<machine::ClobberOperand>(&operand))
                            next += clobberCount(*clobber);
                }
            }
            // A constant a move emits again (LocationKind::Constant) is the value of the one definition of
            // the register it was noted for.
            for (auto const reg: std::views::iota(uint32_t { 0 }, before.virtualRegisterCount()))
                if (auto const constant = before.registerConstantOf(machine::VirtualRegister { reg }))
                    _constantValues[*constant] = _outValue[reg];
        }

        [[nodiscard]] std::expected<void, AssignmentFault> run()
        {
            auto const graph = machine::controlFlowGraphOf(_after, _memory);
            auto const order = machine::reversePostorderOf(graph, _memory);
            auto in = std::pmr::vector<std::optional<State>>(_after.blockCount(), &_memory);
            auto out = std::pmr::vector<std::optional<State>>(_after.blockCount(), &_memory);
            in[0] = entryState();
            // The fixpoint, unchecked: the sets only shrink once each block is reached.
            auto changed = true;
            while (changed)
            {
                changed = false;
                for (auto const block: order)
                {
                    auto merged = mergedInto(block, graph, out, in[0]);
                    if (!merged)
                        continue;
                    if (in[block] && *in[block] == *merged && out[block])
                        continue;
                    in[block] = *merged;
                    auto result = transfer(block, *merged, Checking::No);
                    if (!result)
                        return std::unexpected { result.error() };
                    if (!out[block] || *out[block] != *result)
                    {
                        out[block] = std::move(*result);
                        changed = true;
                    }
                }
            }
            for (auto const block: order)
                if (in[block])
                    if (auto result = transfer(block, *in[block], Checking::Yes); !result)
                        return std::unexpected { result.error() };
            return {};
        }

      private:
        enum class Checking : uint8_t
        {
            No,
            Yes,
        };

        [[nodiscard]] State entryState() const
        {
            auto state = State { RegisterPlaces + _slots, _memory };
            for (auto const place: std::views::iota(uint32_t { 0 }, RegisterPlaces))
                state.add(place, place);
            return state;
        }

        /// The place @p location names, or NoValue outside the register files and the spill area.
        [[nodiscard]] uint32_t placeOf(machine::Location const& location) const noexcept
        {
            if (location.kind == machine::LocationKind::Register)
                return location.index < machine::MaximumRegistersPerClass
                           ? (static_cast<uint32_t>(location.registerClass)
                              * machine::MaximumRegistersPerClass)
                                 + location.index
                           : NoValue;
            // A slot lies within the spill area, at a multiple of its width: 8 bytes, or a vector's 16.
            auto const bytes = machine::bytesOf(location.width);
            if (location.kind != machine::LocationKind::Slot || location.index < _frame.spillOffset
                || location.index % bytes != 0
                || uint64_t { location.index } + bytes > _frame.spillOffset + _frame.spillBytes)
                return NoValue;
            return RegisterPlaces + static_cast<uint32_t>((location.index - _frame.spillOffset) / 8);
        }

        [[nodiscard]] static uint32_t placeOf(machine::RegisterName const& name) noexcept
        {
            return (static_cast<uint32_t>(name.registerClass) * machine::MaximumRegistersPerClass)
                   + name.number;
        }

        /// The state on entry to @p block: the intersection of its reached predecessors' states, each renamed
        /// along its edge; none while no predecessor is reached.
        [[nodiscard]] std::optional<State> mergedInto(uint32_t block,
                                                      intermediate::ControlFlowGraph const& graph,
                                                      std::span<std::optional<State> const> out,
                                                      std::optional<State> const& entry) const
        {
            auto merged = std::optional<State> {};
            if (block == 0)
                merged = entry;
            for (auto const predecessor: graph.predecessors(machine::BlockId { block }))
            {
                auto const index = std::to_underlying(predecessor);
                if (!out[index])
                    continue;
                for (auto const& edge: _after.edges(predecessor))
                {
                    if (std::to_underlying(edge.target) != block)
                        continue;
                    auto renamed = rename(*out[index], edge);
                    if (!merged)
                        merged = std::move(renamed);
                    else
                        merged->intersect(renamed);
                }
            }
            return merged;
        }

        /// @p state across @p edge: the places holding an argument hold the target's parameter too.
        [[nodiscard]] State rename(State const& state, machine::MachineEdge const& edge) const
        {
            auto renamed = state;
            auto const parameters = _before.parameters(edge.target);
            auto const base = _parameterBase[std::to_underlying(edge.target)];
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
                renamed.kill(base + index);
            auto const arguments = _before.arguments(edge);
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(arguments.size())))
                for (auto const place: state.placesOf(_outValue[std::to_underlying(arguments[index])]))
                    renamed.add(place, base + index);
            return renamed;
        }

        /// The value a read of @p name in @p block expects: NoValue for a virtual register never defined (an
        /// entry value of the function's, unchecked), Undefined for a physical one no definition reaches. A
        /// register the target never allocates (a pinned context register, the stack pointer) holds its entry
        /// value throughout, in every block.
        [[nodiscard]] uint32_t expected(machine::RegisterName const& name, uint32_t block) const noexcept
        {
            if (name.kind == machine::RegisterKind::Virtual)
            {
                if (_localStamp[name.number] == _epoch)
                    return _local[name.number];
                return _outValue[name.number];
            }
            auto const place = placeOf(name);
            if (_physicalStamp[place] == _epoch)
                return _physicalLocal[place];
            return block == 0 || !_allocatable.contains(name.physicalRegister()) ? place : Undefined;
        }

        [[nodiscard]] static std::unexpected<AssignmentFault> fault(AssignmentFaultKind kind,
                                                                    std::optional<uint32_t> instruction = {},
                                                                    std::optional<uint32_t> operand = {})
        {
            return std::unexpected { AssignmentFault {
                .kind = kind, .instruction = instruction, .operand = operand } };
        }

        /// @p block's instructions over @p state: their moves, reads and writes.
        [[nodiscard]] std::expected<State, AssignmentFault> transfer(uint32_t block,
                                                                     State state,
                                                                     Checking checking)
        {
            auto const blockId = machine::BlockId { block };
            ++_epoch;
            _block = block;
            _checking = checking;
            auto const parameters = _before.parameters(blockId);
            for (auto const index: std::views::iota(uint32_t { 0 }, static_cast<uint32_t>(parameters.size())))
            {
                auto const reg = std::to_underlying(parameters[index]);
                _local[reg] = _parameterBase[block] + index;
                _localStamp[reg] = _epoch;
            }
            for (auto const instruction: _after.instructions(blockId))
            {
                for (auto const& move: _after.movesBefore(instruction))
                {
                    if (move.from.kind == machine::LocationKind::Constant)
                    {
                        auto const to = placeOf(move.to);
                        if (to == NoValue || move.from.index >= _constantValues.size()
                            || _constantValues[move.from.index] == NoValue)
                            return fault(AssignmentFaultKind::BadPlace, instruction);
                        state.set(to, _constantValues[move.from.index]);
                        continue;
                    }
                    auto const from = placeOf(move.from);
                    auto const to = placeOf(move.to);
                    if (from == NoValue || to == NoValue)
                        return fault(AssignmentFaultKind::BadPlace, instruction);
                    state.copy(from, to);
                }
                if (auto held = rootsHeld(instruction, state); !held)
                    return std::unexpected { held.error() };
                if (auto stepped = step(instruction, state); !stepped)
                    return std::unexpected { stepped.error() };
            }
            return state;
        }

        /// Checks that every root of @p instruction, when it is a safepoint, is in its root cell there: what
        /// the stack map reads and a collection forwards (P5b Decision D16), dead roots included.
        [[nodiscard]] std::expected<void, AssignmentFault> rootsHeld(uint32_t instruction,
                                                                     State const& state) const
        {
            if (_checking == Checking::No || _safepointAt[instruction] == NoValue)
                return {};
            for (auto const root: _after.roots(_after.safepoints()[_safepointAt[instruction]]))
            {
                auto const cell = _after.rootCell(root);
                if (cell == machine::NoRootCell)
                    return fault(AssignmentFaultKind::RootCellLost, instruction);
                auto const value =
                    expected(machine::RegisterName::of(root, machine::RegisterClass::General), _block);
                if (value != NoValue
                    && !state.holds(placeOf(machine::Location::slot(machine::RegisterClass::General, cell)),
                                    value))
                    return fault(AssignmentFaultKind::RootCellLost, instruction);
            }
            return {};
        }

        /// How many registers @p clobber writes: one value each, the target's unallocated clobbers among
        /// them.
        [[nodiscard]] uint32_t clobberCount(machine::ClobberOperand const& clobber) const
        {
            auto count = uint32_t { 0 };
            forEachWritten(clobber, [&](machine::PhysicalRegister) { ++count; });
            return count;
        }

        /// Visits every register @p clobber writes: its set (forEachClobbered()), then the registers the
        /// allocator never assigns that a call writes too (ITarget::unallocatedClobbers()), so that a value
        /// carried in one of those across the call reads wrong.
        template <typename Visit>
        void forEachWritten(machine::ClobberOperand const& clobber, Visit const& visit) const
        {
            machine::forEachClobbered(_target, clobber, visit);
            for (auto const registerClass: { machine::RegisterClass::General, machine::RegisterClass::Float })
                for (auto const number: std::views::iota(uint8_t { 0 }, machine::MaximumRegistersPerClass))
                    if (auto const reg =
                            machine::PhysicalRegister { .registerClass = registerClass, .number = number };
                        _unallocatedClobbers.contains(reg))
                        visit(reg);
        }

        /// Checks a read of @p was, allocated to @p now, by operand @p operand of @p instruction.
        [[nodiscard]] std::expected<void, AssignmentFault> read(State const& state,
                                                                machine::RegisterName const& was,
                                                                machine::RegisterName const& now,
                                                                uint32_t instruction,
                                                                uint32_t operand) const
        {
            if (was.kind == machine::RegisterKind::None && now.kind == machine::RegisterKind::None)
                return {};
            if (now.kind != machine::RegisterKind::Physical)
                return fault(AssignmentFaultKind::VirtualLeft, instruction, operand);
            if (now.number >= machine::MaximumRegistersPerClass)
                return fault(AssignmentFaultKind::BadPlace, instruction, operand);
            auto const value = expected(was, _block);
            if (_checking == Checking::Yes && value != NoValue && !state.holds(placeOf(now), value))
                return fault(AssignmentFaultKind::WrongValue, instruction, operand);
            return {};
        }

        /// Writes @p value, the definition of @p was, to @p now. A register whose writes the target discards
        /// (ITarget::discardedRegisters(): arm64's zero register, which a compare names as its destination)
        /// keeps its entry value; a write to any other register, a pinned or scratch one among them, changes
        /// what it holds.
        void write(State& state,
                   machine::RegisterName const& was,
                   machine::RegisterName const& now,
                   uint32_t value)
        {
            if (was.kind == machine::RegisterKind::Physical && was == now
                && _discarded.contains(was.physicalRegister()))
                return;
            state.kill(value);
            state.set(placeOf(now), value);
            if (was.kind == machine::RegisterKind::Virtual)
            {
                _local[was.number] = value;
                _localStamp[was.number] = _epoch;
            }
            else
            {
                _physicalLocal[placeOf(was)] = value;
                _physicalStamp[placeOf(was)] = _epoch;
            }
        }

        /// Checks a memory operand's registers (reads) and its unchanged addressing.
        [[nodiscard]] std::expected<void, AssignmentFault> readAddress(
            State const& state,
            machine::MemoryOperand const& was,
            machine::MachineOperand const& allocated,
            uint32_t instruction,
            uint32_t operand) const
        {
            auto const& now = std::get<machine::MemoryOperand>(allocated);
            if (was.scale != now.scale || was.displacement != now.displacement
                || was.extension != now.extension)
                return fault(AssignmentFaultKind::ShapeChanged, instruction, operand);
            // The countdown a fault site records must hold the countdown there, as the base and index must.
            return read(state, was.base, now.base, instruction, operand)
                .and_then([&] { return read(state, was.index, now.index, instruction, operand); })
                .and_then([&] { return read(state, was.countdown, now.countdown, instruction, operand); });
        }

        /// One instruction: its early definitions are written, then its uses read, then the rest written.
        [[nodiscard]] std::expected<void, AssignmentFault> step(uint32_t instruction, State& state)
        {
            auto const original = _before.operands(instruction);
            auto const allocated = _after.operands(instruction);
            if (_before.instruction(instruction).opcode != _after.instruction(instruction).opcode
                || original.size() != allocated.size())
                return fault(AssignmentFaultKind::ShapeChanged, instruction);
            auto const count = static_cast<uint32_t>(original.size());
            auto values = std::pmr::vector<uint32_t>(count, NoValue, &_memory);
            auto definition = _firstDefinition[instruction];
            auto const* clobber = static_cast<machine::ClobberOperand const*>(nullptr);
            auto clobberValue = NoValue;
            for (auto const position: std::views::iota(uint32_t { 0 }, count))
            {
                if (original[position].index() != allocated[position].index())
                    return fault(AssignmentFaultKind::ShapeChanged, instruction, position);
                auto const* reg = std::get_if<machine::RegisterOperand>(&original[position]);
                if (reg == nullptr && !(original[position] == allocated[position])
                    && !std::holds_alternative<machine::MemoryOperand>(original[position]))
                    return fault(AssignmentFaultKind::ShapeChanged, instruction, position);
                if (reg != nullptr
                    && std::get<machine::RegisterOperand>(allocated[position]).role != reg->role)
                    return fault(AssignmentFaultKind::ShapeChanged, instruction, position);
                if (reg != nullptr && reg->role != machine::OperandRole::Use)
                    values[position] = definition++;
                if (auto const* set = std::get_if<machine::ClobberOperand>(&original[position]))
                {
                    clobber = set;
                    clobberValue = definition;
                    definition += clobberCount(*set);
                }
            }
            // Early definitions (which), or the others.
            auto const writeAll = [&](machine::OperandRole which) -> std::expected<void, AssignmentFault> {
                for (auto const position: std::views::iota(uint32_t { 0 }, count))
                {
                    auto const* reg = std::get_if<machine::RegisterOperand>(&original[position]);
                    if (reg == nullptr || reg->role == machine::OperandRole::Use
                        || (reg->role == machine::OperandRole::Early)
                               != (which == machine::OperandRole::Early))
                        continue;
                    auto const& now = std::get<machine::RegisterOperand>(allocated[position]).name;
                    if (now.kind != machine::RegisterKind::Physical)
                        return fault(AssignmentFaultKind::VirtualLeft, instruction, position);
                    if (now.number >= machine::MaximumRegistersPerClass)
                        return fault(AssignmentFaultKind::BadPlace, instruction, position);
                    write(state, reg->name, now, values[position]);
                }
                return {};
            };
            if (auto written = writeAll(machine::OperandRole::Early); !written)
                return written;
            for (auto const position: std::views::iota(uint32_t { 0 }, count))
            {
                auto checked = std::expected<void, AssignmentFault> {};
                if (auto const* address = std::get_if<machine::MemoryOperand>(&original[position]))
                    checked = readAddress(state, *address, allocated[position], instruction, position);
                else if (auto const* reg = std::get_if<machine::RegisterOperand>(&original[position]);
                         reg != nullptr
                         && (reg->role == machine::OperandRole::Use
                             || reg->role == machine::OperandRole::UseDef))
                    checked = read(state,
                                   reg->name,
                                   std::get<machine::RegisterOperand>(allocated[position]).name,
                                   instruction,
                                   position);
                if (!checked)
                    return checked;
            }
            // The clobber set is written first, then the definitions, a result's register among them. A
            // register the convention preserves only in part (AAPCS64's low 64 bits of v8–v15) keeps no
            // vector across it (#210's review, S4): per value, stricter than the allocator's per-function
            // rule.
            if (clobber != nullptr)
            {
                forEachWritten(*clobber, [&](machine::PhysicalRegister reg) {
                    auto const name = machine::RegisterName::of(reg);
                    write(state, name, name, clobberValue++);
                });
                auto const& row = _target.conventionRow(clobber->convention);
                auto const whole = machine::calleeSavedFor(
                    row, machine::RegisterClass::Float, machine::bytesOf(machine::ValueWidth::Vector));
                for (auto const reg: _target.allocatable(machine::RegisterClass::Float))
                    if (row.calleeSaved.contains(reg) && !whole.contains(reg))
                        state.lose(placeOf(machine::RegisterName::of(reg)), [&](uint32_t value) {
                            return value < _vectorValues.size()
                                   && _vectorValues[value] == machine::ValueWidth::Vector;
                        });
            }
            return writeAll(machine::OperandRole::Def);
        }

        machine::MachineFunction const& _before;
        machine::MachineFunction const& _after;
        machine::ITarget const& _target;
        machine::FrameLayout const& _frame;
        machine::RegisterSet _allocatable;         ///< The registers the target allocates.
        machine::RegisterSet _discarded;           ///< The registers whose writes the target discards.
        machine::RegisterSet _unallocatedClobbers; ///< The unallocated registers a call writes.
        std::pmr::memory_resource& _memory;
        uint32_t _slots = 0;
        uint32_t _epoch = 0; ///< Counts transfers: a local value is of the transfer that wrote it.
        uint32_t _block = 0; ///< The block of the transfer running.
        Checking _checking = Checking::No;           ///< Whether the transfer running checks its reads.
        std::pmr::vector<uint32_t> _parameterBase;   ///< Per block, its first parameter's value.
        std::pmr::vector<uint32_t> _firstDefinition; ///< Per instruction, its first written operand's value.
        std::pmr::vector<uint32_t> _outValue;        ///< Per virtual register, its last definition's value.
        std::pmr::vector<uint32_t> _local;           ///< Per virtual register, its value within the block.
        std::pmr::vector<uint32_t> _localStamp;      ///< Per virtual register, the transfer _local is of.
        std::pmr::vector<uint32_t> _physicalLocal;   ///< Per register place, its value within the block.
        std::pmr::vector<uint32_t> _physicalStamp; ///< Per register place, the transfer _physicalLocal is of.
        /// Per value id, the width of the virtual register it defines (Word past its end).
        std::pmr::vector<machine::ValueWidth> _vectorValues;
        /// Per constant of the function (MachineFunction::registerConstants()), the value of the register it
        /// was noted for.
        std::pmr::vector<uint32_t> _constantValues;
        std::pmr::vector<uint32_t>
            _safepointAt; ///< Per instruction, its index among the safepoints, or NoValue.

        /// Records that value @p value is of @p width.
        void markWidth(uint32_t value, machine::ValueWidth width)
        {
            if (width != machine::ValueWidth::Vector)
                return;
            if (_vectorValues.size() <= value)
                _vectorValues.resize(std::size_t { value } + 1, machine::ValueWidth::Word);
            _vectorValues[value] = width;
        }
    };
} // namespace detail

/// Checks that @p after is a correct allocation of @p before on @p target with @p frame.
/// @param before The function as selected, before allocation.
/// @param after The same function allocated (IRegisterAllocator::allocate()).
/// @param target The target.
/// @param frame The frame the allocator laid out.
/// @param frameCost The Wasm stack values the function charges.
/// @param memory What the simulation allocates from.
/// @return Nothing; or the first fault found.
[[nodiscard]] inline std::expected<void, AssignmentFault> checkAssignment(
    machine::MachineFunction const& before,
    machine::MachineFunction const& after,
    machine::ITarget const& target,
    machine::FrameLayout const& frame,
    uint64_t frameCost,
    std::pmr::memory_resource& memory)
{
    if (before.blockCount() != after.blockCount() || before.instructionCount() != after.instructionCount())
        return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::ShapeChanged } };
    // The function as selected keeps every rule (physical registers block-local among them), the allocated
    // one its rows.
    if (!machine::verifyMachineFunction(before, target)
        || !machine::verifyAllocatedMachineFunction(after, target))
        return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::ConstraintBroken } };
    auto const& host = target.conventionRow(machine::hostConvention(target.description()));
    if (!machine::checkFrame(
            target.frameRule(), target.stackRule(), host, frameCost, after.wideValues(), frame))
        return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::FrameRefused } };
    if (!machine::checkOutgoingArea(after, frame))
        return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::OutgoingTooSmall } };
    // Every callee-saved register the function writes, by an operand or a move, is one its prologue saves.
    auto const& internal = target.conventionRow(machine::Convention::WasmInternal);
    auto const unsaved = [&](machine::PhysicalRegister reg) {
        return internal.calleeSaved.contains(reg) && !frame.calleeSaved.contains(reg);
    };
    for (auto const instruction: std::views::iota(uint32_t { 0 }, after.instructionCount()))
    {
        for (auto const& move: after.movesBefore(instruction))
            if (move.to.kind == machine::LocationKind::Register && unsaved(move.to.physicalRegister()))
                return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::UnsavedRegister,
                                                           .instruction = instruction } };
        for (auto const& operand: after.operands(instruction))
        {
            if (auto const* reg = std::get_if<machine::RegisterOperand>(&operand);
                reg != nullptr && reg->role != machine::OperandRole::Use
                && reg->name.kind == machine::RegisterKind::Physical && unsaved(reg->name.physicalRegister()))
                return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::UnsavedRegister,
                                                           .instruction = instruction } };
            auto clobbersUnsaved = false;
            if (auto const* clobber = std::get_if<machine::ClobberOperand>(&operand))
                machine::forEachClobbered(target, *clobber, [&](machine::PhysicalRegister reg) {
                    clobbersUnsaved = clobbersUnsaved || unsaved(reg);
                });
            if (clobbersUnsaved)
                return std::unexpected { AssignmentFault { .kind = AssignmentFaultKind::UnsavedRegister,
                                                           .instruction = instruction } };
        }
    }
    auto allocatable = machine::RegisterSet {};
    for (auto const registerClass: { machine::RegisterClass::General, machine::RegisterClass::Float })
        for (auto const reg: target.allocatable(registerClass))
            allocatable = allocatable.with(reg);
    return detail::Checker { before, after, target, frame, allocatable, memory }.run();
}

} // namespace isoline::compiler::registerallocation::testing
