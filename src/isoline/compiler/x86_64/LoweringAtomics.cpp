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
    /// Whether an access of @p size bytes is narrower than a register's 32-bit write, which zero-extends.
    [[nodiscard]] constexpr bool isNarrow(uint64_t size) noexcept
    {
        return size < 4;
    }

    /// @p value wrapped to @p size bytes, zero-extended, in a new register: the width's wrap form.
    [[nodiscard]] VirtualRegister wrapped(Writer const& writer, VirtualRegister value, uint64_t size)
    {
        auto const result = writer.general();
        writer.emit(atomicWidthOf(size).wrap, { writer.def(result), writer.use(value) });
        return result;
    }

    /// A copy of @p value at the width an operation on @p size bytes writes its register at: 64 bits for 8,
    /// else 32 (a narrower form writes the register's low bytes only, and its result is wrapped after).
    [[nodiscard]] VirtualRegister copied(Writer const& writer, VirtualRegister value, uint64_t size)
    {
        auto const copy = writer.general();
        writer.emit(size == 8 ? Mnemonic::Mov64RR : Mnemonic::Mov32RR,
                    { writer.def(copy), writer.use(value) });
        return copy;
    }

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

void checkAlignment(Writer const& writer, VirtualRegister index, uint64_t offset, uint64_t span)
{
    Require(std::has_single_bit(span) && span <= 8);
    if (span == 1)
        return;
    // Only the low bits decide: the offset's modulo the span, added to the index's.
    auto const mask = span - 1;
    auto const low = offset & mask;
    auto tested = index;
    if (low != 0)
    {
        tested = writer.general();
        writer.emit(Mnemonic::Lea32RM, { writer.def(tested), writer.at(index, static_cast<int64_t>(low)) });
    }
    writer.emit(Mnemonic::Test32RI, { writer.use(tested), immediate(static_cast<int64_t>(mask)) });
    writer.emitTrap(
        Pseudo::TrapIf,
        { conditionOperand(ConditionCode::NotEqual),
          immediate(static_cast<int64_t>(std::to_underlying(runtime::TrapCode::UnalignedAtomic))) });
}

void atomicStore(Writer const& writer, MachineOperand const& access, VirtualRegister value, uint64_t size)
{
    // xchg writes what the bytes held into its register, so it exchanges a copy.
    auto const copy = copied(writer, value, size);
    writer.emit(atomicWidthOf(size).exchange, { access, writer.useDef(copy) });
}

VirtualRegister atomicReadModifyWrite(Writer const& writer,
                                      MachineOperand const& access,
                                      VirtualRegister value,
                                      binary::AtomicOperation operation,
                                      uint64_t size)
{
    auto const& row = atomicReadModifyWriteRowOf(operation);
    auto const& width = atomicWidthOf(size);
    if (row.lowering == AtomicLowering::CompareExchangeLoop)
    {
        // What the bytes hold, zero-extended, into rax (the loop's fixed UseDef), then the loop.
        auto const old = writer.general();
        writer.emit(width.load, { writer.def(old), access });
        auto const scratch = writer.general();
        writer.emit(Pseudo::AtomicLoop,
                    { immediate(static_cast<int64_t>(std::to_underlying(operation))),
                      immediate(static_cast<int64_t>(size)),
                      access,
                      writer.use(value),
                      writer.useDef(old),
                      writer.early(scratch) });
        return old;
    }
    // The rest are one locked instruction on a copy: xchg, or xadd of the operand or of its negation.
    auto const result = copied(writer, value, size);
    if (row.lowering == AtomicLowering::NegatedExchangeAdd)
        writer.emit(size == 8 ? Mnemonic::Neg64R : Mnemonic::Neg32R, { writer.useDef(result) });
    writer.emit(row.lowering == AtomicLowering::Exchange ? width.exchange : width.exchangeAdd,
                { access, writer.useDef(result) });
    // A narrow form wrote the register's low bytes only.
    return isNarrow(size) ? wrapped(writer, result, size) : result;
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

void readModifyWriteInMemory(Writer const& writer,
                             MachineOperand const& access,
                             VirtualRegister value,
                             binary::AtomicOperation operation,
                             uint64_t size,
                             Locking locking)
{
    auto const form = inMemoryFormOf(operation, locking, InMemoryOperand::Register, size);
    Require(form != Mnemonic::Ud2);
    writer.emit(form, { access, writer.use(value) });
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

void readModifyWriteInMemoryImmediate(Writer const& writer,
                                      MachineOperand const& access,
                                      int64_t operand,
                                      binary::AtomicOperation operation,
                                      uint64_t size,
                                      Locking locking)
{
    auto const form = inMemoryFormOf(operation, locking, InMemoryOperand::Immediate, size);
    Require(form != Mnemonic::Ud2);
    writer.emit(form, { access, immediate(operand) });
}

VirtualRegister atomicCompareExchange(Writer const& writer,
                                      MachineOperand const& access,
                                      VirtualRegister expected,
                                      VirtualRegister replacement,
                                      uint64_t size)
{
    // The expected value wrapped to the width straight into rax: a narrow cmpxchg compares the low bytes of
    // rax only, and on a mismatch loads only those, so a wrapped one leaves rax zero-extended either way. rax
    // is named physically rather than through a fixed virtual operand, whose copies in and out would each add
    // a move to the wrap's: the wrap is the copy in, and one move takes the result out, whole, as rax already
    // holds it zero-extended, so that the allocator drops it where it gives the result rax.
    auto const rax = physicalOperand(Gpr::Rax);
    auto const& width = atomicWidthOf(size);
    writer.emit(width.wrap, { asRole(rax, machine::OperandRole::Def), writer.use(expected) });
    writer.emit(width.compareExchange,
                { access, writer.use(replacement), asRole(rax, machine::OperandRole::UseDef) });
    auto const old = writer.general();
    writer.emit(Mnemonic::Mov64RR, { writer.def(old), rax });
    return old;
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
