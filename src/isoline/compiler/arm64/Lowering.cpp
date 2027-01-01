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

void Writer::emitTrap(Pseudo pseudo, std::span<machine::MachineOperand const> operands) const
{
    Require(pseudo == Pseudo::Trap || pseudo == Pseudo::TrapIf || pseudo == Pseudo::TrapIfSubject
            || pseudo == Pseudo::TrapIfZero || pseudo == Pseudo::TrapIfZeroSubject);
    if (!_trapCountdown)
    {
        emit(pseudo, operands);
        return;
    }
    auto withCountdown =
        std::array<machine::MachineOperand, machine::mostTrapSiteOperandsOf(PseudoContractTable)> {};
    Require(operands.size() < withCountdown.size());
    std::ranges::copy(operands, withCountdown.begin());
    withCountdown[operands.size()] = use(*_trapCountdown);
    emit(pseudo, std::span { withCountdown }.first(operands.size() + 1));
}

} // namespace isoline::compiler::arm64
