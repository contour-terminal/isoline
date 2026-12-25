// SPDX-License-Identifier: Apache-2.0
// arm64's selection-time sequences (P6 Task 10): Lowering.hpp's float, conversion and division lowerings.
#include <isoline/compiler/arm64/Lowering.hpp>

#include <core/Assert.hpp>

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <utility>

#include <isoline/compiler/arm64/Immediates.hpp>
#include <isoline/meta/Check.hpp>

namespace isoline::compiler::arm64
{

namespace
{
    using machine::MachineOperand;
    using machine::RegisterClass;
    using machine::VirtualRegister;
    using runtime::TrapCode;

    /// Whether every value fmov's 8-bit immediate stands for is a float as well as a double: ±(16 … 31) / 16
    /// × 2^(−3 … 4) needs 5 significant bits and a small exponent, so a float constant's
    /// encodeFloatImmediate() of its value widened is exact at 32 bits too.
    constexpr bool EveryFloatImmediateIsAFloat = [] {
        for (auto const encoded: std::views::iota(0, 256))
        {
            auto const value = decodeFloatImmediate(static_cast<uint8_t>(encoded));
            if (static_cast<double>(static_cast<float>(value)) != value)
                return false;
        }
        return true;
    }();
    static_assert(EveryFloatImmediateIsAFloat, "every fmov immediate must be a float exactly");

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

    /// The zero register, read or written (a comparison's discarded result).
    [[nodiscard]] MachineOperand zeroRegister(machine::OperandRole role) noexcept
    {
        return machine::RegisterOperand { .name = machine::RegisterName::of(physical(GeneralRegister::Zero)),
                                          .role = role };
    }
} // namespace

FloatWidth floatWidthOf(intermediate::Type type) noexcept
{
    ISOLINE_PRECONDITION(type == intermediate::Type::F32 || type == intermediate::Type::F64);
    return type == intermediate::Type::F32 ? FloatWidth::Single : FloatWidth::Double;
}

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

void floatConstant(Writer const& writer, FloatWidth width, uint64_t bits, VirtualRegister result)
{
    auto const& forms = floatFormsOf(width);
    auto const masked = bits & maskOf(forms.bits);
    auto const value = width == FloatWidth::Single
                           ? static_cast<double>(std::bit_cast<float>(static_cast<uint32_t>(masked)))
                           : std::bit_cast<double>(masked);
    // encodeFloatImmediate() matches the double bit for bit, and every immediate is a float too
    // (EveryFloatImmediateIsAFloat), so an encoding is exact at either width.
    if (auto const encoded = encodeFloatImmediate(value))
    {
        writer.emit(forms.fromImmediate, { writer.def(result), immediate(*encoded) });
        return;
    }
    if (masked == 0)
    {
        writer.emit(forms.toFloat, { writer.def(result), zeroRegister(machine::OperandRole::Use) });
        return;
    }
    auto const general = writer.create(RegisterClass::General);
    writer.emit(Pseudo::MoveConstant,
                { writer.def(general),
                  immediate(static_cast<int64_t>(masked)),
                  immediate(std::to_underlying(forms.bits)) });
    writer.emit(forms.toFloat, { writer.def(result), writer.use(general) });
}

VirtualRegister canonicalizeNan(Writer const& writer, FloatWidth width, VirtualRegister value)
{
    auto const& forms = floatFormsOf(width);
    auto const canonical = writer.create(RegisterClass::Float);
    floatConstant(writer, width, forms.canonicalNan, canonical);
    // fcmp of a value with itself is unordered (V set) exactly for a NaN.
    writer.emit(forms.compare, { writer.use(value), writer.use(value) });
    auto const result = writer.create(RegisterClass::Float);
    writer.emit(forms.select,
                { writer.def(result),
                  writer.use(canonical),
                  writer.use(value),
                  conditionOperand(ConditionCode::Overflow) });
    return result;
}

VirtualRegister copySign(Writer const& writer,
                         FloatWidth width,
                         VirtualRegister magnitude,
                         VirtualRegister sign)
{
    auto const& forms = floatFormsOf(width);
    auto const toGeneral = [&](VirtualRegister value) {
        auto const bits = writer.create(RegisterClass::General);
        writer.emit(forms.toGeneral, { writer.def(bits), writer.use(value) });
        return bits;
    };
    auto const masked = [&](VirtualRegister bits, uint64_t mask) {
        auto const result = writer.create(RegisterClass::General);
        writer.emit(forms.andImmediate,
                    { writer.def(result), writer.use(bits), immediate(static_cast<int64_t>(mask)) });
        return result;
    };
    auto const magnitudeBits = toGeneral(magnitude);
    auto const signBits = toGeneral(sign);
    auto const cleared = masked(magnitudeBits, ~forms.signMask & maskOf(forms.bits));
    auto const signOnly = masked(signBits, forms.signMask);
    auto const combined = writer.create(RegisterClass::General);
    writer.emit(forms.orr, { writer.def(combined), writer.use(cleared), writer.use(signOnly) });
    auto const result = writer.create(RegisterClass::Float);
    writer.emit(forms.toFloat, { writer.def(result), writer.use(combined) });
    return result;
}

VirtualRegister truncateChecked(Writer const& writer,
                                CheckedTruncation const& truncation,
                                VirtualRegister value)
{
    auto const& forms = floatFormsOf(truncation.source);
    // A NaN first, then each bound: under fcmp, ls (at or below) and ge (at or above) are false on an
    // unordered pair, so the bounds' checks hold for the numbers they are given alone.
    writer.emit(forms.compare, { writer.use(value), writer.use(value) });
    trapIf(writer, ConditionCode::Overflow, TrapCode::InvalidConversionToInteger);
    auto const bounds = std::to_array({ std::pair { truncation.lowerBits, ConditionCode::LowerOrSame },
                                        std::pair { truncation.upperBits, ConditionCode::GreaterOrEqual } });
    for (auto const& [bits, outside]: bounds)
    {
        auto const bound = writer.create(RegisterClass::Float);
        floatConstant(writer, truncation.source, bits, bound);
        writer.emit(forms.compare, { writer.use(value), writer.use(bound) });
        trapIf(writer, outside, TrapCode::IntegerOverflow);
    }
    auto const result = writer.create(RegisterClass::General);
    writer.emit(truncation.convert, { writer.def(result), writer.use(value) });
    return result;
}

} // namespace isoline::compiler::arm64
