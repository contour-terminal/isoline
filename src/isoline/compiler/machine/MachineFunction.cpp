// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/MachineFunction.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/intermediate/PolledGrowth.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::machine
{

namespace
{
    /// @p value as an index of one of a function's pools, which stays below 2^32 (Require).
    [[nodiscard]] uint32_t narrow(std::size_t value) noexcept
    {
        ISOLINE_PRECONDITION(value < intermediate::Unnumbered);
        return static_cast<uint32_t>(value);
    }
} // namespace

MachineFunction::MachineFunction(std::pmr::memory_resource& memory,
                                 ContextReload contextReload,
                                 SpeculationBarrier speculationBarrier):
    MachineFunction { memory, contextReload, contextSlotOf(contextReload), speculationBarrier }
{
}

MachineFunction::MachineFunction(std::pmr::memory_resource& memory,
                                 ContextReload contextReload,
                                 ContextSlot contextSlot,
                                 SpeculationBarrier speculationBarrier,
                                 RowContextEntry rowContextEntry,
                                 SafepointRoots safepointRoots):
    _memory { &memory },
    _contextReload { contextReload },
    _contextSlot { contextSlot },
    _speculationBarrier { speculationBarrier },
    _rowContextEntry { rowContextEntry },
    _safepointRoots { safepointRoots },
    _safepoints { &memory },
    _rootCells { &memory },
    _registerClasses { &memory },
    _registerWidths { &memory },
    _blocks { &memory },
    _instructions { &memory },
    _operands { &memory },
    _registers { &memory },
    _edges { &memory },
    _constants { &memory },
    _registerConstants { &memory },
    _registerConstantOf { &memory },
    _vectorConstants { &memory },
    _callSites { &memory },
    _movesBefore { &memory },
    _moves { &memory }
{
}

void MachineFunction::addSafepoint(MachineSafepoint safepoint, std::span<VirtualRegister const> roots)
{
    Require(safepoint.instruction < _instructions.size());
    Require(std::ranges::none_of(_safepoints, [&](MachineSafepoint const& recorded) {
        return recorded.instruction == safepoint.instruction;
    }));
    for (auto const root: roots)
        Require(std::to_underlying(root) < _registerClasses.size());
    safepoint.roots = appendRegisters(roots);
    _safepoints.push_back(safepoint);
}

std::span<VirtualRegister const> MachineFunction::roots(MachineSafepoint const& safepoint) const noexcept
{
    return std::span { _registers }.subspan(safepoint.roots.begin, safepoint.roots.count);
}

void MachineFunction::narrowRoots(std::size_t index, std::span<VirtualRegister const> kept) noexcept
{
    ISOLINE_PRECONDITION(index < _safepoints.size());
    auto& safepoint = _safepoints[index];
    auto const roots = std::span { _registers }.subspan(safepoint.roots.begin, safepoint.roots.count);
    ISOLINE_PRECONDITION(kept.size() <= roots.size());
    // A subsequence: each kept root found after the one before, so writing it in place never overwrites one
    // still to be found.
    auto next = std::size_t { 0 };
    for (auto const [position, root]: core::views::enumerate(kept))
    {
        while (next < roots.size() && roots[next] != root)
            ++next;
        ISOLINE_INVARIANT(next < roots.size());
        roots[static_cast<std::size_t>(position)] = root;
        ++next;
    }
    safepoint.opaqueCount += static_cast<uint32_t>(roots.size() - kept.size());
    safepoint.roots.count = static_cast<uint32_t>(kept.size());
}

void MachineFunction::setRootCell(VirtualRegister reg, uint32_t offset)
{
    Require(std::to_underlying(reg) < _registerClasses.size());
    if (_rootCells.size() < _registerClasses.size())
        _rootCells.resize(_registerClasses.size(), NoRootCell);
    _rootCells[std::to_underlying(reg)] = offset;
}

uint32_t MachineFunction::rootCell(VirtualRegister reg) const noexcept
{
    auto const index = std::size_t { std::to_underlying(reg) };
    return index < _rootCells.size() ? _rootCells[index] : NoRootCell;
}

VirtualRegister MachineFunction::createVirtualRegister(RegisterClass registerClass)
{
    return createVirtualRegister(registerClass, ValueWidth::Word);
}

VirtualRegister MachineFunction::createVirtualRegister(RegisterClass registerClass, ValueWidth width)
{
    // A vector is a Float register's value (P5b Decision D4).
    Require(width == ValueWidth::Word || registerClass == RegisterClass::Float);
    auto const reg = VirtualRegister { narrow(_registerClasses.size()) };
    _registerClasses.push_back(registerClass);
    _registerWidths.push_back(width);
    if (width == ValueWidth::Vector)
        ++_vectorRegisters;
    return reg;
}

ValueWidth MachineFunction::width(VirtualRegister reg) const noexcept
{
    auto const index = std::to_underlying(reg);
    ISOLINE_INVARIANT(index < _registerWidths.size());
    return _registerWidths[index];
}

WideValues MachineFunction::wideValues() const noexcept
{
    return _vectorRegisters != 0 ? WideValues::Yes : WideValues::No;
}

RegisterClass MachineFunction::registerClass(VirtualRegister reg) const noexcept
{
    auto const index = std::to_underlying(reg);
    ISOLINE_INVARIANT(index < _registerClasses.size());
    return _registerClasses[index];
}

BlockId MachineFunction::createBlock(Hotness hotness)
{
    auto const block = BlockId { narrow(_blocks.size()) };
    auto& created = _blocks.emplace_back();
    created.hotness = hotness;
    return block;
}

MachineBlock const& MachineFunction::block(BlockId block) const noexcept
{
    auto const index = std::to_underlying(block);
    ISOLINE_INVARIANT(index < _blocks.size());
    return _blocks[index];
}

PoolRange MachineFunction::appendRegisters(std::span<VirtualRegister const> registers)
{
    auto const begin = narrow(_registers.size());
    for (auto const reg: registers)
        Require(std::to_underlying(reg) < _registerClasses.size());
    _registers.insert(_registers.end(), registers.begin(), registers.end());
    return PoolRange { .begin = begin, .count = narrow(registers.size()) };
}

void MachineFunction::setParameters(BlockId block, std::span<VirtualRegister const> parameters)
{
    Require(this->block(block).parameters.count == 0);
    _blocks[std::to_underlying(block)].parameters = appendRegisters(parameters);
}

std::span<VirtualRegister const> MachineFunction::parameters(BlockId block) const noexcept
{
    auto const range = this->block(block).parameters;
    return std::span { _registers }.subspan(range.begin, range.count);
}

void MachineFunction::requireRegister(RegisterName const& name) const noexcept
{
    if (name.kind == RegisterKind::Virtual)
        ISOLINE_INVARIANT(registerClass(name.virtualRegister()) == name.registerClass);
    else if (name.kind == RegisterKind::Physical)
        ISOLINE_INVARIANT(name.number < MaximumRegistersPerClass);
}

uint32_t MachineFunction::append(BlockId block, uint16_t opcode, std::span<MachineOperand const> operands)
{
    return append(block, opcode, operands, 0);
}

uint32_t MachineFunction::append(BlockId block,
                                 uint16_t opcode,
                                 std::span<MachineOperand const> operands,
                                 uint8_t options)
{
    Require(std::to_underlying(block) < _blocks.size());
    for (auto const& operand: operands)
    {
        if (auto const* reg = std::get_if<RegisterOperand>(&operand))
        {
            Require(reg->name.kind != RegisterKind::None);
            requireRegister(reg->name);
        }
        else if (auto const* address = std::get_if<MemoryOperand>(&operand))
        {
            for (auto const& part: address->registers())
            {
                Require(part.kind == RegisterKind::None || part.registerClass == RegisterClass::General);
                requireRegister(part);
            }
        }
    }
    auto const index = narrow(_instructions.size());
    auto const begin = narrow(_operands.size());
    _operands.insert(_operands.end(), operands.begin(), operands.end());
    _instructions.push_back(MachineInstruction {
        .opcode = opcode,
        .options = options,
        .operands = PoolRange { .begin = begin, .count = narrow(operands.size()) },
    });
    _blocks[std::to_underlying(block)].instructions.push_back(index);
    return index;
}

intermediate::WalkControl MachineFunction::growAhead(BlockId block, intermediate::InterruptionPoll& poll)
{
    using intermediate::WalkControl;
    if (intermediate::growAhead(_instructions, poll) == WalkControl::Stop
        || intermediate::growAhead(_operands, poll) == WalkControl::Stop)
        return WalkControl::Stop;
    return intermediate::growAhead(_blocks[std::to_underlying(block)].instructions, poll);
}

std::span<uint32_t const> MachineFunction::instructions(BlockId block) const noexcept
{
    return this->block(block).instructions;
}

MachineInstruction const& MachineFunction::instruction(uint32_t index) const noexcept
{
    ISOLINE_PRECONDITION(index < _instructions.size());
    return _instructions[index];
}

std::span<MachineOperand const> MachineFunction::operands(uint32_t index) const noexcept
{
    auto const range = instruction(index).operands;
    return std::span { _operands }.subspan(range.begin, range.count);
}

std::span<MachineOperand> MachineFunction::operands(uint32_t index) noexcept
{
    auto const range = instruction(index).operands;
    return std::span { _operands }.subspan(range.begin, range.count);
}

void MachineFunction::setEdges(BlockId block, std::span<EdgeTo const> edges)
{
    Require(this->block(block).edges.count == 0);
    auto const begin = narrow(_edges.size());
    for (auto const& edge: edges)
    {
        Require(std::to_underlying(edge.target) < _blocks.size());
        _edges.push_back(MachineEdge {
            .target = edge.target, .arguments = appendRegisters(edge.arguments), .kind = edge.kind });
    }
    _blocks[std::to_underlying(block)].edges = PoolRange { .begin = begin, .count = narrow(edges.size()) };
}

std::span<MachineEdge const> MachineFunction::edges(BlockId block) const noexcept
{
    auto const range = this->block(block).edges;
    return std::span { _edges }.subspan(range.begin, range.count);
}

std::span<VirtualRegister const> MachineFunction::arguments(MachineEdge const& edge) const noexcept
{
    return std::span { _registers }.subspan(edge.arguments.begin, edge.arguments.count);
}

ConstantOperand MachineFunction::addConstant(uint64_t bits)
{
    auto const slot = narrow(_constants.size());
    _constants.push_back(bits);
    return ConstantOperand { .slot = slot };
}

void MachineFunction::noteRegisterConstant(VirtualRegister reg, uint64_t bits)
{
    auto const index = std::to_underlying(reg);
    Require(index < _registerClasses.size() && _registerClasses[index] == RegisterClass::General);
    if (_registerConstantOf.size() <= index)
        _registerConstantOf.resize(index + 1, NoRegisterConstant);
    Require(_registerConstantOf[index] == NoRegisterConstant); // one definition, one note
    _registerConstantOf[index] = narrow(_registerConstants.size());
    _registerConstants.push_back(bits);
}

std::optional<uint32_t> MachineFunction::registerConstantOf(VirtualRegister reg) const noexcept
{
    auto const index = std::to_underlying(reg);
    if (index >= _registerConstantOf.size() || _registerConstantOf[index] == NoRegisterConstant)
        return std::nullopt;
    return _registerConstantOf[index];
}

ConstantOperand MachineFunction::addVectorConstant(VectorConstant constant)
{
    // By a predicate, not std::ranges::find: MSVC's STL hands a trivially comparable element to its
    // vectorized find, which knows no 16-byte element and fails a static assertion under clang-cl.
    auto const found = std::ranges::find_if(_vectorConstants,
                                            [&](VectorConstant const& entry) { return entry == constant; });
    auto const slot = narrow(static_cast<std::size_t>(found - _vectorConstants.begin()));
    if (found == _vectorConstants.end())
        _vectorConstants.push_back(constant);
    return ConstantOperand { .slot = slot, .pool = ConstantPool::Module };
}

void MachineFunction::addCallSite(uint32_t instruction, uint32_t outgoingBytes)
{
    Require(instruction < _instructions.size());
    _callSites.push_back(CallSite { .instruction = instruction, .outgoingBytes = outgoingBytes });
}

void MachineFunction::setMovesBefore(uint32_t instruction, std::span<Move const> moves)
{
    Require(instruction < _instructions.size());
    if (_movesBefore.size() < _instructions.size())
        _movesBefore.resize(_instructions.size());
    Require(_movesBefore[instruction].count == 0);
    auto const begin = narrow(_moves.size());
    _moves.insert(_moves.end(), moves.begin(), moves.end());
    _movesBefore[instruction] = PoolRange { .begin = begin, .count = narrow(moves.size()) };
}

std::span<Move const> MachineFunction::movesBefore(uint32_t instruction) const noexcept
{
    ISOLINE_PRECONDITION(instruction < _instructions.size());
    if (instruction >= _movesBefore.size())
        return {};
    auto const range = _movesBefore[instruction];
    return std::span { _moves }.subspan(range.begin, range.count);
}

std::optional<std::size_t> exceptionSourceOf(MachineFunction const& function, BlockId block)
{
    auto source = std::optional<std::size_t> {};
    for (auto const [position, instruction]: core::views::enumerate(function.instructions(block)))
        for (auto const& operand: function.operands(instruction))
            if (auto const* clobber = std::get_if<ClobberOperand>(&operand);
                clobber != nullptr && clobber->scope == ClobberScope::Everything)
                source = static_cast<std::size_t>(position);
    return source;
}

intermediate::ControlFlowGraph controlFlowGraphOf(MachineFunction const& function,
                                                  std::pmr::memory_resource& memory)
{
    auto begins = std::pmr::vector<uint32_t> { &memory };
    auto successors = std::pmr::vector<BlockId> { &memory };
    begins.reserve(std::size_t { function.blockCount() } + 1);
    for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
    {
        begins.push_back(narrow(successors.size()));
        for (auto const& edge: function.edges(BlockId { block }))
            successors.push_back(edge.target);
    }
    begins.push_back(narrow(successors.size()));
    return intermediate::ControlFlowGraph { std::move(begins), std::move(successors), memory };
}

} // namespace isoline::compiler::machine
