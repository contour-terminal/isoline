// SPDX-License-Identifier: Apache-2.0
// x86-64's atomics of a shared memory (Lowering.hpp's atomic section; the threads proposal, D3): the
// C++11 sequentially consistent mapping, a load plain and a store locked, which V8, SpiderMonkey and
// Cranelift emit too.

#include <core/Assert.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <utility>
#include <variant>

#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::x86_64
{

using machine::MachineOperand;
using machine::VirtualRegister;

namespace
{
    /// The physical register operand @p operand is, as a register operand of @p role.
    [[nodiscard]] MachineOperand asRole(MachineOperand const& operand, machine::OperandRole role) noexcept
    {
        auto reg = std::get<machine::RegisterOperand>(operand);
        reg.role = role;
        return reg;
    }
} // namespace

AtomicReadModifyWriteRow const& atomicReadModifyWriteRowOf(binary::AtomicOperation operation) noexcept
{
    auto const row =
        std::ranges::find(AtomicReadModifyWriteTable, operation, &AtomicReadModifyWriteRow::operation);
    ISOLINE_PRECONDITION(row != AtomicReadModifyWriteTable.end());
    return *row;
}

AtomicWidthRow const& atomicWidthOf(uint64_t size) noexcept
{
    ISOLINE_PRECONDITION(std::has_single_bit(size) && size <= 8);
    return AtomicWidthTable[static_cast<std::size_t>(std::countr_zero(size))];
}

Mnemonic inMemoryFormOf(binary::AtomicOperation operation,
                        Locking locking,
                        InMemoryOperand operand,
                        uint64_t size) noexcept
{
    // Each column by Locking, then by InMemoryOperand.
    using Column = std::array<Mnemonic, 4> AtomicReadModifyWriteRow::*;
    static constexpr auto Columns = std::to_array<std::array<Column, 2>>({
        { &AtomicReadModifyWriteRow::plain, &AtomicReadModifyWriteRow::plainImmediate },
        { &AtomicReadModifyWriteRow::unused, &AtomicReadModifyWriteRow::unusedImmediate },
    });
    auto const column = Columns[std::to_underlying(locking)][std::to_underlying(operand)];
    return (atomicReadModifyWriteRowOf(operation).*column)[static_cast<std::size_t>(std::countr_zero(size))];
}

std::optional<int64_t> inMemoryImmediateOf(uint64_t value, uint64_t size) noexcept
{
    if (size == 1)
        return static_cast<int64_t>(static_cast<int8_t>(static_cast<uint8_t>(value)));
    auto const bits = size * 8;
    auto const shift = 64 - bits;
    // The value wrapped to the width, sign-extended from its top bit.
    auto const wrapped = static_cast<int64_t>(value << shift) >> shift;
    if (wrapped < std::numeric_limits<int8_t>::min() || wrapped > std::numeric_limits<int8_t>::max())
        return std::nullopt;
    return wrapped;
}

void atomicLoop(FunctionEmitter& emitter, uint32_t instruction)
{
    auto& assembler = emitter.assembler();
    auto const operands = emitter.function().operands(instruction);
    auto const operation =
        static_cast<binary::AtomicOperation>(std::get<machine::Immediate>(operands[0]).value);
    auto const size = static_cast<uint64_t>(std::get<machine::Immediate>(operands[1]).value);
    auto const& row = atomicReadModifyWriteRowOf(operation);
    auto const& access = operands[2];
    auto const& value = operands[3];
    auto const& old = operands[4];
    auto const& scratch = operands[5];
    auto const again = assembler.label();
    assembler.bind(again);
    assembler.emit(Mnemonic::Mov64RR,
                   { asRole(scratch, machine::OperandRole::Def), asRole(old, machine::OperandRole::Use) });
    assembler.emit(
        size == 8 ? row.loop64 : row.loop32,
        { asRole(scratch, machine::OperandRole::UseDef), asRole(value, machine::OperandRole::Use) });
    assembler.emit(atomicWidthOf(size).compareExchange,
                   { access, asRole(scratch, machine::OperandRole::Use) });
    assembler.jumpTo(again, ConditionCode::NotEqual);
}

} // namespace isoline::compiler::x86_64
