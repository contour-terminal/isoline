// SPDX-License-Identifier: Apache-2.0
#include <isoline/compiler/machine/MachineVerifier.hpp>

#include <core/Assert.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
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

    /// The alignment in bytes @p operand is proven to have: a constant-pool slot's for a constant; none for a
    /// memory operand, whose address is computed at run time and carries no proof of one.
    [[nodiscard]] constexpr uint32_t provenAlignmentOf(MachineOperand const& operand) noexcept
    {
        return std::holds_alternative<ConstantOperand>(operand) ? ConstantSlotBytes : 1;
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
                if (!keeps(operands[position], rows[std::min(position, rows.size() - 1)]))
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
                        forEachClobbered(target, clobber->convention, [&](PhysicalRegister reg) {
                            defined = defined.with(reg);
                        });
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
    return operandsKeepTheirRows(function, target, poll).and_then([&] {
        return edgesMatchTheirTargets(function, poll);
    });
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

} // namespace isoline::compiler::machine
