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

    /// The forms of a division's overflow check, by its width.
    struct OverflowCheckForms
    {
        OperandWidth width;        ///< The width; equal to the row's index.
        Mnemonic compareNegated;   ///< adds into the zero register: cmn.
        Mnemonic select;           ///< csel.
        Mnemonic compareImmediate; ///< subs into the zero register: cmp.
    };

    constexpr auto OverflowCheckFormTable = std::to_array<OverflowCheckForms>({
        { .width = OperandWidth::W32,
          .compareNegated = Mnemonic::AddsImmediateW,
          .select = Mnemonic::CselW,
          .compareImmediate = Mnemonic::SubsImmediateW },
        { .width = OperandWidth::X64,
          .compareNegated = Mnemonic::AddsImmediateX,
          .select = Mnemonic::CselX,
          .compareImmediate = Mnemonic::SubsImmediateX },
    });

    static_assert(std::to_underlying(OverflowCheckFormTable[0].width) == 0
                      && std::to_underlying(OverflowCheckFormTable[1].width) == 1,
                  "OverflowCheckFormTable must hold W32's forms, then X64's");

    /// The flags of @p value compared with @p constant (an add/sub immediate, unshifted) by @p form, into the
    /// zero register.
    void compareImmediate(Writer const& writer, Mnemonic form, VirtualRegister value, int64_t constant)
    {
        writer.emit(form,
                    { zeroRegister(machine::OperandRole::Def),
                      writer.use(value),
                      immediate(constant),
                      immediate(0) });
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

void trapIfZero(Writer const& writer, OperandWidth width, VirtualRegister value, TrapCode code)
{
    writer.emitTrap(Pseudo::TrapIfZero,
                    { writer.use(value), codeOperand(code), immediate(std::to_underlying(width)) });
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

VirtualRegister divide(Writer const& writer, Division const& division, VirtualRegister a, VirtualRegister b)
{
    trapIfZero(writer, division.width, b, TrapCode::IntegerDivideByZero);
    if (division.overflow == DivisionOverflow::Trapped)
    {
        // b == −1 sets Z (cmn b, #1); then t = a there and 0 elsewhere, and t − 1 overflows exactly for t the
        // minimum: one trap on V for the one overflowing quotient.
        auto const& forms = OverflowCheckFormTable[std::to_underlying(division.width)];
        compareImmediate(writer, forms.compareNegated, b, 1);
        auto const dividend = writer.create(RegisterClass::General);
        writer.emit(forms.select,
                    { writer.def(dividend),
                      writer.use(a),
                      zeroRegister(machine::OperandRole::Use),
                      conditionOperand(ConditionCode::Equal) });
        compareImmediate(writer, forms.compareImmediate, dividend, 1);
        trapIf(writer, ConditionCode::Overflow, TrapCode::IntegerOverflow);
    }
    auto const quotient = writer.create(RegisterClass::General);
    writer.emit(division.divide, { writer.def(quotient), writer.use(a), writer.use(b) });
    if (!division.remainder)
        return quotient;
    auto const remainder = writer.create(RegisterClass::General);
    writer.emit(*division.remainder,
                { writer.def(remainder), writer.use(quotient), writer.use(b), writer.use(a) });
    return remainder;
}

VirtualRegister divideUnsignedByConstant(Writer const& writer,
                                         machine::UnsignedDivision32 const& plan,
                                         DivisionResult result,
                                         VirtualRegister a)
{
    using machine::UnsignedDivisionKind;
    auto const constant = [&](uint32_t value) {
        auto const reg = writer.create(RegisterClass::General);
        writer.emit(Pseudo::MoveConstant,
                    { writer.def(reg), immediate(value), immediate(std::to_underlying(OperandWidth::W32)) });
        return reg;
    };
    // lsr #shift of a 64-bit value: ubfm #shift, #63.
    auto const shiftedRight = [&](VirtualRegister value, uint8_t shift) {
        auto const shifted = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::UbfmX,
                    { writer.def(shifted), writer.use(value), immediate(shift), immediate(63) });
        return shifted;
    };
    if (plan.kind == UnsignedDivisionKind::Shift)
    {
        // x % 1 is 0, a mask no logical immediate encodes.
        if (result == DivisionResult::Remainder && plan.divisor == 1)
            return constant(0);
        auto const shifted = writer.create(RegisterClass::General);
        if (result == DivisionResult::Remainder)
            writer.emit(Mnemonic::AndImmediateW,
                        { writer.def(shifted), writer.use(a), immediate(plan.divisor - 1) });
        else // lsr w #shift: ubfm #shift, #31 (a W copy for a divisor of 1).
            writer.emit(Mnemonic::UbfmW,
                        { writer.def(shifted), writer.use(a), immediate(plan.shift), immediate(31) });
        return shifted;
    }
    auto const multiplier = constant(plan.multiplier);
    auto const product = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::UmaddlX,
                { writer.def(product),
                  writer.use(a),
                  writer.use(multiplier),
                  zeroRegister(machine::OperandRole::Use) });
    auto dividend = product;
    if (plan.kind == UnsignedDivisionKind::MultiplyAdd)
    {
        // a + (a · m) / 2^32 fits 33 bits: a is added zero-extended from its W register.
        auto const high = shiftedRight(product, 32);
        dividend = writer.create(RegisterClass::General);
        writer.emit(Mnemonic::AddExtendedX,
                    { writer.def(dividend), writer.use(high), writer.use(a), immediate(UnsignedExtendWord) });
    }
    auto const quotient = shiftedRight(dividend, plan.shift);
    if (result == DivisionResult::Quotient)
        return quotient;
    auto const divisor = constant(plan.divisor);
    auto const remainder = writer.create(RegisterClass::General);
    writer.emit(Mnemonic::MsubW,
                { writer.def(remainder), writer.use(quotient), writer.use(divisor), writer.use(a) });
    return remainder;
}

} // namespace isoline::compiler::arm64
