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
#include <span>
#include <utility>
#include <variant>

#include <isoline/compiler/machine/ExpansionInterpreter.hpp>
#include <isoline/compiler/x86_64/ExpansionRows.hpp>
#include <isoline/compiler/x86_64/Lowering.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::x86_64
{

using machine::MachineOperand;

namespace
{
    /// What the atomic loop's slots are (machine/ExpansionInterpreter.hpp's trait): the pseudo's operands,
    /// and its forms by its operation (immediate 0) and width (immediate 1).
    class AtomicLoopTrait
    {
      public:
        explicit AtomicLoopTrait(std::span<MachineOperand const> operands) noexcept: _operands { operands } {}

        [[nodiscard]] std::span<MachineOperand const> operands() const noexcept { return _operands; }

        /// @return The Mnemonic of @p form.
        [[nodiscard]] Mnemonic formOf(uint16_t form) const noexcept
        {
            if (!machine::isExpansionTableForm(form))
                return static_cast<Mnemonic>(form);
            auto const size = static_cast<uint64_t>(std::get<machine::Immediate>(_operands[1]).value);
            switch (static_cast<AtomicLoopForm>(form - machine::ExpansionTableFormBase))
            {
                case AtomicLoopForm::Operation: {
                    auto const& row = atomicReadModifyWriteRowOf(static_cast<binary::AtomicOperation>(
                        std::get<machine::Immediate>(_operands[0]).value));
                    return size == 8 ? row.loop64 : row.loop32;
                } // uncovered(case-return-brace)
                case AtomicLoopForm::CompareExchange: return atomicWidthOf(size).compareExchange;
            }
            ISOLINE_INVARIANT(false); // uncovered(exhaustive-switch)
            return Mnemonic::Ud2;     // uncovered(exhaustive-switch)
        }

      private:
        std::span<MachineOperand const> _operands;
    };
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

void expandAtomicLoop(Assembler& assembler, std::span<MachineOperand const> operands)
{
    expandCompiled<ExpansionRowSteps<Pseudo::AtomicLoop>>(assembler, AtomicLoopTrait { operands });
}

} // namespace isoline::compiler::x86_64
