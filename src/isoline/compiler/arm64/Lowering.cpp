// SPDX-License-Identifier: Apache-2.0
// arm64's selection-time sequences (P6 Task 10): Lowering.hpp's trap sites (the float lowerings are steps,
// #538).
#include <isoline/compiler/arm64/Lowering.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <utility>

#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using runtime::TrapCode;

    [[nodiscard]] MachineOperand immediate(int64_t value) noexcept
    {
        return machine::Immediate { .value = value };
    }

    [[nodiscard]] MachineOperand conditionOperand(ConditionCode condition) noexcept
    {
        return immediate(std::to_underlying(condition));
    }

    [[nodiscard]] MachineOperand codeOperand(TrapCode code) noexcept
    {
        return immediate(std::to_underlying(code));
    }
} // namespace

void Writer::emitTrap(Pseudo pseudo, std::initializer_list<machine::MachineOperand> operands) const
{
    emitTrap(pseudo, std::span { operands.begin(), operands.size() });
}

void Writer::emitTrap(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const
{
    Require(pseudo == Pseudo::Trap || pseudo == Pseudo::TrapIf || pseudo == Pseudo::TrapIfSubject
            || pseudo == Pseudo::TrapIfZero || pseudo == Pseudo::TrapIfZeroSubject);
    if (!_trapCountdown)
    {
        emit(pseudo, operands);
        return;
    }
    auto withCountdown = std::array<machine::MachineOperand, 4> {};
    Require(operands.size() < withCountdown.size());
    std::ranges::copy(operands, withCountdown.begin());
    withCountdown[operands.size()] = use(*_trapCountdown);
    emit(pseudo, std::span { withCountdown }.first(operands.size() + 1));
}

void trapIf(Writer const& writer, ConditionCode condition, TrapCode code)
{
    writer.emitTrap(Pseudo::TrapIf, { conditionOperand(condition), codeOperand(code) });
}

} // namespace isoline::compiler::arm64
