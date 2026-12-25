// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/MachineVerifier.hpp>

#include <core/Assert.hpp>
#include <core/Utils.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include <isoline/compiler/intermediate/Function.hpp>

namespace isoline::compiler::machine
{

namespace
{
    /// Whether every virtual register is defined in one block, as the allocator's SSA form needs.
    enum class Definitions : uint8_t
    {
        InOneBlock,  ///< Every one is.
        InTwoBlocks, ///< One is defined in two blocks: the function is ill-formed.
    };

    /// Where a virtual register is defined: what verifyRootCells() expects to write its root cell.
    enum class DefinitionSite : uint8_t
    {
        Instruction, ///< By an instruction: its store runs in the gap after it.
        Parameter,   ///< As a block's parameter: its edges deliver it, or the store at the block's first gap.
    };

    /// The refusal of a function that breaks a rule: a compiler bug.
    [[nodiscard]] std::unexpected<CompileError> broken() noexcept
    {
        return std::unexpected { CompileError { .code = CompileErrorCode::InternalVerificationFailed,
                                                .pass = "machine-verifier" } };
    }

    /// The alignment in bytes a memory operand must be proven to have where @p memory stands.
    [[nodiscard]] constexpr uint32_t alignmentAskedBy(AllowsMemory memory) noexcept
    {
        return memory == AllowsMemory::Aligned16 ? 16 : 1;
    }

    /// The alignment in bytes @p operand is proven to have: its pool's slot's for a constant (a V128 one of
    /// the module's pool 16); none for a memory operand, whose address is computed at run time and carries no
    /// proof of one.
    [[nodiscard]] constexpr uint32_t provenAlignmentOf(MachineOperand const& operand) noexcept
    {
        if (auto const* constant = std::get_if<ConstantOperand>(&operand))
            return constant->pool == ConstantPool::Module ? VectorConstantBytes : ConstantSlotBytes;
        return 1;
    }

    /// Whether @p operand keeps @p row.
    [[nodiscard]] bool keeps(MachineOperand const& operand, OperandConstraint const& row) noexcept
    {
        // A clobber row takes a clobber set, and a clobber set only a clobber row.
        if ((row.role == OperandRole::Clobber) != std::holds_alternative<ClobberOperand>(operand))
            return false;
        if (auto const* reg = std::get_if<RegisterOperand>(&operand))
        {
            if (reg->role != row.role || reg->name.registerClass != row.registerClass)
                return false;
            // A physical register its encoding cannot name (P5b D26: xmm16-31 in a VEX-only row).
            if (reg->name.kind == RegisterKind::Physical && !holds(row.subset, reg->name.number))
                return false;
            return !row.fixed || reg->name.kind != RegisterKind::Physical || reg->name.number == *row.fixed;
        }
        // A memory operand, or a constant's rip-relative one, where the row allows memory at an alignment
        // the operand is proven to have.
        if (std::holds_alternative<MemoryOperand>(operand))
            return row.memory != AllowsMemory::No
                   && provenAlignmentOf(operand) >= alignmentAskedBy(row.memory);
        if (std::holds_alternative<ConstantOperand>(operand))
            return provenAlignmentOf(operand) >= alignmentAskedBy(row.memory);
        return true; // immediates, labels and stubs: the row at their position is not read
    }

    /// What a check of the verifier comes to: kept, broken, or stopped by the poll.
    using Checked = std::expected<void, CompileError>;

    /// Whether @p reg lies in @p target's register file for its features: a Float register one it allocates
    /// (P5b D26: xmm16 to xmm31 only under the features that have them, so code for a target without AVX-512
    /// names none), a General one any, whose pinned registers it does not allocate.
    [[nodiscard]] bool inFile(PhysicalRegister reg, ITarget const& target) noexcept
    {
        return reg.registerClass != RegisterClass::Float
               || std::ranges::contains(target.allocatable(RegisterClass::Float), reg);
    }

    /// Whether every instruction's operands keep their constraint rows.
    [[nodiscard]] Checked operandsKeepTheirRows(MachineFunction const& function,
                                                ITarget const& target,
                                                CancellationPoll& poll)
    {
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
        {
            auto const operands = function.operands(index);
            if (auto polled = poll.step(1 + operands.size()); !polled)
                return polled;
            auto const rows = target.constraints(function.instruction(index).opcode);
            Require(!rows.empty() || operands.empty()); // a target's table gives every opcode its rows
            for (auto const position: std::views::iota(std::size_t { 0 }, operands.size()))
            {
                if (!keeps(operands[position], rows[std::min(position, rows.size() - 1)]))
                    return broken();
                // holds_alternative and get, not get_if: GCC 14 at -O2 reads get_if of a span's element as a
                // possible null dereference (-Wnull-dereference).
                if (std::holds_alternative<RegisterOperand>(operands[position]))
                    if (auto const& name = std::get<RegisterOperand>(operands[position]).name;
                        name.kind == RegisterKind::Physical && !inFile(name.physicalRegister(), target))
                        return broken();
            }
        }
        return {};
    }

    /// Whether every register the allocator's moves name lies in the target's file (inFile()), and every
    /// constant they name is a word-wide General source among the function's registerConstants(). Unpolled:
    /// only verifyAllocatedMachineFunction() runs it, which no compile cancels.
    [[nodiscard]] Checked movesStayInTheFile(MachineFunction const& function, ITarget const& target)
    {
        auto const isConstant = [](Location const& location) {
            return location.kind == LocationKind::Constant;
        };
        auto const isWellFormedConstant = [&](Location const& location) {
            return location.registerClass == RegisterClass::General && location.width == ValueWidth::Word
                   && location.index < function.registerConstants().size();
        };
        for (auto const index: std::views::iota(uint32_t { 0 }, function.instructionCount()))
            for (auto const& move: function.movesBefore(index))
            {
                if (isConstant(move.to) || (isConstant(move.from) && !isWellFormedConstant(move.from)))
                    return broken();
                for (auto const& location: { move.from, move.to })
                    if (location.kind == LocationKind::Register
                        && !inFile(location.physicalRegister(), target))
                        return broken();
            }
        return {};
    }

    /// Whether every edge passes one argument of the right class per parameter of its target.
    [[nodiscard]] Checked edgesMatchTheirTargets(MachineFunction const& function, CancellationPoll& poll)
    {
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
            for (auto const& edge: function.edges(BlockId { block }))
            {
                auto const arguments = function.arguments(edge);
                if (auto polled = poll.step(1 + arguments.size()); !polled)
                    return polled;
                auto const parameters = function.parameters(edge.target);
                if (arguments.size() != parameters.size())
                    return broken();
                for (auto const position: std::views::iota(std::size_t { 0 }, arguments.size()))
                    if (function.registerClass(arguments[position])
                        != function.registerClass(parameters[position]))
                        return broken();
            }
        return {};
    }

    /// Whether no virtual register is defined in two blocks.
    [[nodiscard]] Checked definedInOneBlock(MachineFunction const& function, CancellationPoll& poll)
    {
        auto definingBlock = std::pmr::vector<uint32_t>(
            function.virtualRegisterCount(), intermediate::Unnumbered, &function.memory());
        auto definitions = Definitions::InOneBlock;
        auto const define = [&](uint32_t reg, uint32_t block) {
            if (definingBlock[reg] != intermediate::Unnumbered && definingBlock[reg] != block)
                definitions = Definitions::InTwoBlocks;
            definingBlock[reg] = block;
        };
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        {
            for (auto const parameter: function.parameters(BlockId { block }))
                define(std::to_underlying(parameter), block);
            for (auto const instruction: function.instructions(BlockId { block }))
            {
                if (auto polled = poll.step(1 + function.operands(instruction).size()); !polled)
                    return polled;
                for (auto const& operand: function.operands(instruction))
                {
                    auto const* reg = std::get_if<RegisterOperand>(&operand);
                    if (reg != nullptr && reg->role != OperandRole::Use
                        && reg->name.kind == RegisterKind::Virtual)
                        define(reg->name.number, block);
                }
            }
        }
        if (definitions == Definitions::InTwoBlocks)
            return broken();
        return {};
    }
    /// Whether @p target's allocator may assign @p reg.
    [[nodiscard]] bool isAllocatable(ITarget const& target, PhysicalRegister reg) noexcept
    {
        auto const allocatable = target.allocatable(reg.registerClass);
        return std::ranges::find(allocatable, reg) != allocatable.end();
    }

    /// Whether every physical register read outside the entry block follows a definition of it in its own
    /// block. Physical registers are block-local: what liveness and the allocator know of one is from its
    /// definition (or, in the entry block, the function's entry, where the convention's arguments arrive) to
    /// its last read within the block, so a value carried in one across an edge is nothing they protect.
    /// A register the allocator never assigns (a pinned context register, the stack pointer) holds the same
    /// value throughout the function, which every convention preserves, so it may be read anywhere.
    [[nodiscard]] Checked physicalRegistersAreBlockLocal(MachineFunction const& function,
                                                         ITarget const& target,
                                                         CancellationPoll& poll)
    {
        for (auto const block:
             std::views::iota(uint32_t { 1 }, std::max(function.blockCount(), uint32_t { 1 })))
        {
            auto defined = RegisterSet {};
            auto isLocal = true;
            auto const read = [&](RegisterName const& name) {
                if (name.kind == RegisterKind::Physical && !defined.contains(name.physicalRegister())
                    && isAllocatable(target, name.physicalRegister()))
                    isLocal = false;
            };
            for (auto const instruction: function.instructions(BlockId { block }))
            {
                auto const operands = function.operands(instruction);
                if (auto polled = poll.step(1 + operands.size()); !polled)
                    return polled;
                for (auto const& operand: operands)
                    if (auto const* reg = std::get_if<RegisterOperand>(&operand);
                        reg != nullptr && (reg->role == OperandRole::Use || reg->role == OperandRole::UseDef))
                        read(reg->name);
                    else if (auto const* address = std::get_if<MemoryOperand>(&operand))
                        for (auto const& part: address->registers())
                            read(part);
                for (auto const& operand: operands)
                    if (auto const* reg = std::get_if<RegisterOperand>(&operand);
                        reg != nullptr && reg->role != OperandRole::Use
                        && reg->name.kind == RegisterKind::Physical)
                        defined = defined.with(reg->name.physicalRegister());
                    else if (auto const* clobber = std::get_if<ClobberOperand>(&operand))
                        forEachClobbered(
                            target, *clobber, [&](PhysicalRegister reg) { defined = defined.with(reg); });
            }
            if (!isLocal)
                return broken();
        }
        return {};
    }

    /// A compile never cancelled: what the checks poll when their caller has no cancellation.
    CompileCancellation const neverCancelled {};
    CancellationInterruption const neverInterrupted { neverCancelled };
} // namespace

std::expected<void, CompileError> verifyAllocatedMachineFunction(MachineFunction const& function,
                                                                 ITarget const& target)
{
    auto poll = CancellationPoll { neverInterrupted };
    return operandsKeepTheirRows(function, target, poll)
        .and_then([&] { return movesStayInTheFile(function, target); })
        .and_then([&] { return edgesMatchTheirTargets(function, poll); });
}

std::expected<void, CompileError> verifyMachineFunction(MachineFunction const& function,
                                                        ITarget const& target)
{
    auto poll = CancellationPoll { neverInterrupted };
    return verifyMachineFunction(function, target, poll);
}

std::expected<void, CompileError> verifyMachineFunction(MachineFunction const& function,
                                                        ITarget const& target,
                                                        CancellationPoll& poll)
{
    return operandsKeepTheirRows(function, target, poll)
        .and_then([&] { return edgesMatchTheirTargets(function, poll); })
        .and_then([&] { return definedInOneBlock(function, poll); })
        .and_then([&] { return physicalRegistersAreBlockLocal(function, target, poll); });
}

namespace
{
    /// No instruction: a definition its block's last, or a block without instructions.
    constexpr auto NoDefinition = std::numeric_limits<uint32_t>::max();

    /// Where a virtual register is defined: what verifyRootCells() expects its root cell's store after.
    struct RootDefinition
    {
        uint32_t next = NoDefinition; ///< The instruction after the definition, in its block.
        uint32_t count = 0;           ///< How many definitions it has.
        DefinitionSite site = DefinitionSite::Instruction; ///< By an instruction, or as a parameter.
        uint32_t block = 0;                                ///< A parameter's block.
        /// A parameter's position among its block's: the argument of each edge into the block that it takes.
        uint32_t position = 0;
    };

    /// Every virtual register's definition in @p function.
    [[nodiscard]] std::pmr::vector<RootDefinition> definitionsOf(MachineFunction const& function)
    {
        auto definitions = std::pmr::vector<RootDefinition>(
            function.virtualRegisterCount(), RootDefinition {}, &function.memory());
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        {
            auto const id = BlockId { block };
            auto const instructions = function.instructions(id);
            for (auto const [position, parameter]: core::views::enumerate(function.parameters(id)))
            {
                auto& definition = definitions[std::to_underlying(parameter)];
                ++definition.count;
                definition.site = DefinitionSite::Parameter;
                definition.block = block;
                definition.position = static_cast<uint32_t>(position);
                definition.next = instructions.empty() ? NoDefinition : instructions.front();
            }
            for (auto const [position, index]: core::views::enumerate(instructions))
                for (auto const& operand: function.operands(index))
                {
                    auto const* reg = std::get_if<RegisterOperand>(&operand);
                    if (reg == nullptr || reg->role == OperandRole::Use
                        || reg->name.kind != RegisterKind::Virtual)
                        continue;
                    auto& definition = definitions[reg->name.number];
                    ++definition.count;
                    auto const after = static_cast<std::size_t>(position) + 1;
                    definition.next = after < instructions.size() ? instructions[after] : NoDefinition;
                }
        }
        return definitions;
    }

    /// An edge into a block, as verifyRootCells() asks it whether it delivers a parameter to its cell.
    struct IncomingEdge
    {
        uint32_t terminator = 0; ///< Its block's terminator: where the moves of an edge out of a block with
                                 ///< one successor run.
        std::span<VirtualRegister const> arguments; ///< What it passes, one per parameter of its target.
    };

    /// Per block of @p function, the edges into it.
    [[nodiscard]] std::pmr::vector<std::pmr::vector<IncomingEdge>> incomingEdgesOf(
        MachineFunction const& function)
    {
        auto incoming = std::pmr::vector<std::pmr::vector<IncomingEdge>>(
            function.blockCount(), std::pmr::vector<IncomingEdge> { &function.memory() }, &function.memory());
        for (auto const block: std::views::iota(uint32_t { 0 }, function.blockCount()))
        {
            auto const instructions = function.instructions(BlockId { block });
            for (auto const& edge: function.edges(BlockId { block }))
                if (!instructions.empty())
                    incoming[std::to_underlying(edge.target)].push_back(IncomingEdge {
                        .terminator = instructions.back(), .arguments = function.arguments(edge) });
        }
        return incoming;
    }
} // namespace

std::expected<void, CompileError> verifyRootCells(MachineFunction const& function)
{
    // Where each virtual register is defined: the instruction after which its store must run, or its block's
    // entry for a parameter (whose edges deliver it to its cell or the store at the block's first gap).
    auto const definitions = definitionsOf(function);
    auto const writes = [&](uint32_t instruction, uint32_t cell) {
        return std::ranges::any_of(function.movesBefore(instruction), [cell](Move const& move) {
            return move.to.kind == LocationKind::Slot && move.to.index == cell;
        });
    };
    auto const incoming = incomingEdgesOf(function);
    // A parameter's cell is written by the store at its block's first gap, or by every edge that delivers it
    // there (an edge's moves into the parameter's place, which is its cell). An edge that passes the
    // parameter on to itself, as a loop's back edge does a local the loop leaves alone, finds it in its cell
    // already: the cell is the root's own, so nothing else wrote it since.
    auto const delivered = [&](VirtualRegister root, RootDefinition const& definition, uint32_t cell) {
        if (definition.next != NoDefinition && writes(definition.next, cell))
            return true;
        auto const& predecessors = incoming[definition.block];
        return !predecessors.empty() && std::ranges::all_of(predecessors, [&](IncomingEdge const& edge) {
            return writes(edge.terminator, cell)
                   || (definition.position < edge.arguments.size()
                       && edge.arguments[definition.position] == root);
        });
    };
    for (auto const& safepoint: function.safepoints())
        for (auto const root: function.roots(safepoint))
        {
            auto const cell = function.rootCell(root);
            auto const& definition = definitions[std::to_underlying(root)];
            // One definition, whose cell the store after it writes: a local's at its local.set or local.tee
            // or the entry, an operand's where it is made.
            if (cell == NoRootCell || definition.count != 1)
                return broken();
            if (definition.site == DefinitionSite::Instruction
                && (definition.next == NoDefinition || !writes(definition.next, cell)))
                return broken();
            if (definition.site == DefinitionSite::Parameter && !delivered(root, definition, cell))
                return broken();
            // And no safepoint stores it: right before one, only a definition's own store writes a cell.
            if (definition.next != safepoint.instruction && writes(safepoint.instruction, cell))
                return broken();
        }
    return {};
}

} // namespace isoline::compiler::machine
